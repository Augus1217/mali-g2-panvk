/*
 * Copyright (C) 2026 Mali G2 fork contributors
 * SPDX-License-Identifier: MIT
 */

#include "pan_compiler.h"
#include "pan_nir.h"
#include "nir_builder.h"
#include "util/ralloc.h"
#include "util/u_math.h"

/* PAN_G2_PREAMBLE: what a compute or fragment shader computes from FAU words, uniform buffers and
 * constants alone moves to a compute shader of its own that runs once, as a single thread, before
 * the dispatch or draw and stores the results in further words of the FAU buffer. The vendor
 * driver has such a pilot shader in front of nearly every dispatch and render pass: camera
 * matrices multiplied with constants, texel sizes and their reciprocals, the sines and cosines of
 * a noise rotation. With fau_only it reads nothing but FAU words.
 *
 * Runs on the shader panvk is about to compile, when every push constant and system value is a
 * load_push_constant of a FAU word already and uniform buffers are still read with load_ubo. */

/* is_only_used_by_fadd() of the algebraic pass that fuses them */
static bool
g2_preamble_only_added(const nir_alu_instr *alu)
{
   nir_foreach_use_including_if(use, &alu->def) {
      if (nir_src_is_if(use) || nir_src_use_instr(use)->type != nir_instr_type_alu)
         return false;
      const nir_alu_instr *user = nir_instr_as_alu(nir_src_use_instr(use));
      if (user->op == nir_op_fneg || user->op == nir_op_fabs) {
         if (!g2_preamble_only_added(user))
            return false;
      } else if (user->op != nir_op_fadd || nir_alu_instr_no_contract(user)) {
         return false;
      }
   }

   return true;
}

/* A multiply that the backend is going to fuse into the addition using it costs nothing. */
static bool
g2_preamble_fused_mul(const nir_alu_instr *alu)
{
   return alu->op == nir_op_fmul && g2_preamble_only_added(alu);
}

/* In shader instructions. */
static float
g2_preamble_instr_cost(nir_instr *instr, UNUSED const void *data)
{
   if (instr->type == nir_instr_type_intrinsic) {
      const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

      switch (intr->intrinsic) {
      case nir_intrinsic_load_push_constant:
         return 0.0f;
      case nir_intrinsic_load_ubo:
      case nir_intrinsic_load_global_constant:
         return 3.0f;
      default:
         return 1.0f;
      }
   }

   if (instr->type != nir_instr_type_alu)
      return 0.0f;

   const nir_alu_instr *alu = nir_instr_as_alu(instr);
   const float n = alu->def.bit_size == 64 ? 2.0f : alu->def.num_components;

   if (nir_op_is_vec_or_mov(alu->op))
      return 0.0f;

   switch (alu->op) {
   case nir_op_fneg:
   case nir_op_fabs:
   case nir_op_fsat:
   case nir_op_inot:
   case nir_op_b2b1:
   case nir_op_b2b32:
   case nir_op_pack_64_2x32:
   case nir_op_pack_64_2x32_split:
   case nir_op_unpack_64_2x32:
   case nir_op_unpack_64_2x32_split_x:
   case nir_op_unpack_64_2x32_split_y:
   case nir_op_pack_32_2x16:
   case nir_op_pack_32_2x16_split:
   case nir_op_unpack_32_2x16:
   case nir_op_unpack_32_2x16_split_x:
   case nir_op_unpack_32_2x16_split_y:
   case nir_op_u2u64:
   case nir_op_i2i64:
      return 0.0f;
   case nir_op_frcp:
   case nir_op_frsq:
      return 3.0f * n;
   case nir_op_fdiv:
   case nir_op_fsqrt:
      return 4.0f * n;
   case nir_op_fsin:
   case nir_op_fcos:
   case nir_op_fexp2:
   case nir_op_flog2:
      return 6.0f * n;
   case nir_op_fpow:
      return 12.0f * n;
   case nir_op_idiv:
   case nir_op_udiv:
   case nir_op_umod:
   case nir_op_imod:
   case nir_op_irem:
      return 15.0f * n;
   case nir_op_fmul:
      return g2_preamble_fused_mul(alu) ? 0.0f : n;
   default:
      return n;
   }
}

/* A FAU word is a source like any other. A boolean has to be compared with zero again, except
 * where a branch or a select tests the word itself. */
static float
g2_preamble_rewrite_cost(nir_def *def, UNUSED const void *data)
{
   if (def->bit_size == 1) {
      nir_foreach_use_including_if(use, def) {
         if (nir_src_is_if(use))
            continue;
         const nir_instr *user = nir_src_use_instr(use);
         if (user->type != nir_instr_type_alu ||
             nir_instr_as_alu((nir_instr *)user)->op != nir_op_bcsel)
            return 1.5f;
      }
   }

   return 0.5f;
}

static bool
g2_preamble_avoid(const nir_instr *instr, UNUSED const void *data)
{
   nir_def *def = nir_instr_def((nir_instr *)instr);

   /* A FAU word already, or a constant. */
   if (instr->type == nir_instr_type_load_const || instr->type == nir_instr_type_undef)
      return true;
   if (instr->type == nir_instr_type_intrinsic &&
       nir_instr_as_intrinsic((nir_instr *)instr)->intrinsic == nir_intrinsic_load_push_constant)
      return true;

   /* An addition that stays needs the factors and not the product: it is one instruction either
    * way, and rounding the product first would make the result depend on whether there is a
    * preamble. A product whose addition moves as well still goes with it. */
   if (instr->type == nir_instr_type_alu) {
      const nir_alu_instr *alu = nir_instr_as_alu((nir_instr *)instr);
      const nir_alu_instr *mul = alu;

      while (mul && (mul->op == nir_op_fneg || mul->op == nir_op_fabs))
         mul = nir_src_as_alu(mul->src[0].src);
      if (mul && mul->op == nir_op_fmul && g2_preamble_only_added(alu))
         return true;
   }

   /* g2_preamble_load() has no layout for them. */
   return def->bit_size == 8;
}

/* Texels are read by the shader itself: the driver looks at what that reads when it decides on
 * cache invalidations. */
static bool
g2_preamble_keep(const nir_instr *instr, const void *data)
{
   const bool fau_only = *(const bool *)data;

   if (instr->type == nir_instr_type_tex)
      return true;
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   switch (nir_instr_as_intrinsic((nir_instr *)instr)->intrinsic) {
   case nir_intrinsic_load_push_constant:
      return false;
   case nir_intrinsic_image_load:
   case nir_intrinsic_bindless_image_load:
   case nir_intrinsic_image_heap_load:
   case nir_intrinsic_image_samples_identical:
      return true;
   default:
      return fau_only;
   }
}

/* In 32-bit words. */
static void
g2_preamble_def_size(nir_def *def, unsigned *size, unsigned *align, nir_preamble_class *class_)
{
   const unsigned bits = def->bit_size == 1 ? 32 : def->bit_size;

   *size = DIV_ROUND_UP(def->num_components * bits, 32);
   *align = bits == 64 ? 2 : 1;
   *class_ = nir_preamble_class_general;
}

static nir_def *
g2_preamble_load(nir_builder *b, const nir_def *def, unsigned word)
{
   const unsigned bits = def->bit_size == 1 ? 32 : def->bit_size;
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];

   for (unsigned c = 0; c < def->num_components; c++) {
      const unsigned bit = c * bits;
      nir_def *w = nir_load_push_constant(b, 1, 32, nir_imm_int(b, (word + bit / 32) * 4),
                                          .base = 0, .range = 0);
      if (def->bit_size == 1) {
         w = nir_ine_imm(b, w, 0);
      } else if (bits == 16) {
         w = bit % 32 ? nir_unpack_32_2x16_split_y(b, w) : nir_unpack_32_2x16_split_x(b, w);
      } else if (bits == 64) {
         nir_def *hi = nir_load_push_constant(b, 1, 32, nir_imm_int(b, (word + bit / 32 + 1) * 4),
                                              .base = 0, .range = 0);
         w = nir_pack_64_2x32_split(b, w, hi);
      }
      comps[c] = w;
   }

   return nir_vec(b, comps, def->num_components);
}

static bool
g2_preamble_lower_load(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const unsigned first_word = *(const unsigned *)data;

   if (intr->intrinsic != nir_intrinsic_load_preamble)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def,
                   g2_preamble_load(b, &intr->def, first_word + nir_intrinsic_base(intr)));
   return true;
}

/* Stores of the outermost block run whatever happens and are put together to vec4s at its end;
 * those that were left in a conditional are rare. */
static void
g2_preamble_lower_stores(nir_shader *nir, unsigned addr_word, unsigned first_word, unsigned words)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);
   nir_def **value = calloc(words, sizeof(*value));

   b.cursor = nir_before_impl(impl);
   nir_def *addr = nir_pack_64_2x32_split(
      &b, nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, addr_word * 4), .base = 0, .range = 0),
      nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, addr_word * 4 + 4), .base = 0,
                             .range = 0));

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         if (intr->intrinsic != nir_intrinsic_store_preamble)
            continue;

         const unsigned word = nir_intrinsic_base(intr);
         nir_def *v = intr->src[0].ssa;
         const bool top = block->cf_node.parent->type == nir_cf_node_function;

         b.cursor = nir_before_instr(instr);
         if (v->bit_size == 1)
            v = nir_b2i32(&b, v);

         unsigned size, align;
         nir_preamble_class class_;
         g2_preamble_def_size(v, &size, &align, &class_);
         for (unsigned w = 0; w < size; w++) {
            nir_def *x;
            if (v->bit_size == 32) {
               x = nir_channel(&b, v, w);
            } else if (v->bit_size == 64) {
               nir_def *c = nir_channel(&b, v, w / 2);
               x = w % 2 ? nir_unpack_64_2x32_split_y(&b, c) : nir_unpack_64_2x32_split_x(&b, c);
            } else {
               assert(v->bit_size == 16);
               nir_def *lo = nir_channel(&b, v, w * 2);
               nir_def *hi = w * 2 + 1 < v->num_components ? nir_channel(&b, v, w * 2 + 1)
                                                           : nir_imm_intN_t(&b, 0, 16);
               x = nir_pack_32_2x16_split(&b, lo, hi);
            }

            if (top)
               value[word + w] = x;
            else
               nir_store_global(&b, x, nir_iadd_imm(&b, addr, (first_word + word + w) * 4),
                                .align_mul = 4,
                                .write_mask = 1);
         }
         nir_instr_remove(instr);
      }
   }

   b.cursor = nir_after_impl(impl);
   for (unsigned w = 0; w < words;) {
      nir_def *comps[4];
      unsigned n = 0;
      while (w + n < words && n < 4 && value[w + n]) {
         comps[n] = value[w + n];
         n++;
      }
      if (!n) {
         w++;
         continue;
      }
      nir_store_global(&b, nir_vec(&b, comps, n), nir_iadd_imm(&b, addr, (first_word + w) * 4),
                       .align_mul = 4, .write_mask = BITFIELD_MASK(n));
      w += n;
   }

   free(value);
   nir_progress(true, impl, nir_metadata_none);
}

static float
g2_preamble_shader_cost(nir_function_impl *impl, unsigned *instrs)
{
   float cost = 0.0f;

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         const float c = instr->type == nir_instr_type_alu ||
                               instr->type == nir_instr_type_intrinsic
                            ? g2_preamble_instr_cost(instr, NULL)
                            : 0.0f;
         cost += c;
         *instrs += c > 0.0f;
      }
   }

   return cost;
}

static void
g2_preamble_cleanup(nir_shader *nir)
{
   bool progress;

   do {
      progress = false;
      NIR_PASS(progress, nir, nir_opt_copy_prop);
      NIR_PASS(progress, nir, nir_opt_dce);
      NIR_PASS(progress, nir, nir_opt_cse);
      NIR_PASS(progress, nir, nir_opt_constant_folding);
      NIR_PASS(progress, nir, nir_opt_algebraic);
   } while (progress);
}

/* A read of a buffer that is bound can be done for nothing. Tables without a bit in the mask may
 * have descriptors that nobody wrote, for reads the shader leaves out then. */
struct g2_preamble_ubo {
   uint32_t bound_tables;
   bool mark;
};

static bool
g2_preamble_mark_ubo(UNUSED nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct g2_preamble_ubo *u = data;

   if (intr->intrinsic != nir_intrinsic_load_ubo || !nir_src_is_const(intr->src[0]) ||
       !nir_src_is_const(intr->src[1]))
      return false;

   const unsigned table = nir_src_as_uint(intr->src[0]) >> 24;
   if (table >= 32 || !(u->bound_tables & BITFIELD_BIT(table)))
      return false;

   const unsigned access = nir_intrinsic_access(intr);
   nir_intrinsic_set_access(intr, u->mark ? access | ACCESS_CAN_SPECULATE
                                          : access & ~ACCESS_CAN_SPECULATE);
   return true;
}

nir_shader *
pan_nir_g2_preamble(nir_shader *nir, bool fau_only, unsigned base_word, unsigned max_words,
                    unsigned min_gain, uint32_t bound_tables, unsigned *words,
                    struct pan_g2_preamble_stats *stats)
{
   *words = 0;
   memset(stats, 0, sizeof(*stats));

   assert(base_word % 2 == 0);
   const unsigned first_word = ALIGN_POT(base_word + 2, PAN_G2_PREAMBLE_ALIGN / 4);

   /* Derivatives need the other threads. */
   if (max_words <= first_word - base_word ||
       nir->info.derivative_group != DERIVATIVE_GROUP_NONE)
      return NULL;

   nir_shader *clone = nir_shader_clone(NULL, nir);

   if (pan_g2_reassoc() & (nir->info.stage == MESA_SHADER_FRAGMENT ? 2 : 1)) {
      NIR_PASS(_, clone, pan_nir_g2_reassociate);
   } else {
      NIR_PASS(_, clone, nir_lower_alu_to_scalar, NULL, NULL);
      NIR_PASS(_, clone, nir_lower_phis_to_scalar, NULL, NULL);
   }
   g2_preamble_cleanup(clone);

   const nir_opt_preamble_options options = {
      .subgroup_size_uniform = true,
      .def_size = g2_preamble_def_size,
      .preamble_storage_size[nir_preamble_class_general] =
         max_words - (first_word - base_word),
      .instr_cost_cb = g2_preamble_instr_cost,
      .rewrite_cost_cb = g2_preamble_rewrite_cost,
      .avoid_instr_cb = g2_preamble_avoid,
      .keep_instr_cb = g2_preamble_keep,
      .cb_data = &fau_only,
   };
   unsigned size[nir_preamble_num_classes] = {0};
   unsigned before = 0, after = 0, moved = 0;

   nir_index_ssa_defs(nir_shader_get_entrypoint(clone));
   const float cost = g2_preamble_shader_cost(nir_shader_get_entrypoint(clone), &before);
   bool progress = false;
   struct g2_preamble_ubo ubo = {.bound_tables = bound_tables, .mark = true};
   if (pan_g2_preamble() & 4)
      nir_shader_intrinsics_pass(clone, g2_preamble_mark_ubo, nir_metadata_all, &ubo);
   NIR_PASS(progress, clone, nir_opt_preamble, &options, size);

   const unsigned nwords = size[nir_preamble_class_general];
   if (!progress || !nwords) {
      ralloc_free(clone);
      return NULL;
   }

   nir_function_impl *preamble = nir_shader_get_preamble(clone);
   nir_shader *pilot = nir_shader_create(NULL, MESA_SHADER_COMPUTE, nir->options);
   if (nir->info.stage == MESA_SHADER_COMPUTE) {
      pilot->info = nir->info;
      pilot->info.label = NULL;
   } else {
      memcpy(pilot->info.source_blake3, nir->info.source_blake3,
             sizeof(pilot->info.source_blake3));
      pilot->info.float_controls_execution_mode = nir->info.float_controls_execution_mode;
   }
   pilot->info.name = ralloc_strdup(pilot, "g2 preamble");
   pilot->info.workgroup_size[0] = 1;
   pilot->info.workgroup_size[1] = 1;
   pilot->info.workgroup_size[2] = 1;
   pilot->info.workgroup_size_variable = false;
   pilot->info.shared_size = 0;
   pilot->scratch_size = 0;
   nir_function *func = nir_function_create(pilot, "main");
   func->is_entrypoint = true;
   nir_function_set_impl(func, nir_function_impl_clone(pilot, preamble));

   /* The preamble function goes away again. */
   nir_function *main_func = nir_shader_get_entrypoint(clone)->function;
   main_func->impl->preamble = NULL;
   nir_foreach_function_safe(f, clone) {
      if (f != main_func)
         exec_node_remove(&f->node);
   }

   /* Those that stay do not get read for nothing. */
   ubo.mark = false;
   if ((pan_g2_preamble() & 4) && !(pan_g2_ubo_spec() & 2))
      nir_shader_intrinsics_pass(clone, g2_preamble_mark_ubo, nir_metadata_all, &ubo);
   NIR_PASS(_, clone, nir_shader_intrinsics_pass, g2_preamble_lower_load,
            nir_metadata_control_flow, (void *)&first_word);
   g2_preamble_cleanup(clone);

   const float cost_after = g2_preamble_shader_cost(nir_shader_get_entrypoint(clone), &after);
   stats->before = before;
   stats->after = after;
   stats->gain = MAX2(cost - cost_after, 0.0f);
   stats->words = nwords;
   if (cost - cost_after < min_gain) {
      ralloc_free(pilot);
      ralloc_free(clone);
      return NULL;
   }

   g2_preamble_lower_stores(pilot, base_word, first_word, nwords);
   g2_preamble_cleanup(pilot);
   nir_shader_gather_info(pilot, nir_shader_get_entrypoint(pilot));
   g2_preamble_shader_cost(nir_shader_get_entrypoint(pilot), &moved);
   stats->pilot = moved;
   nir_validate_shader(pilot, "g2 preamble");

   nir_shader_replace(nir, clone);
   *words = first_word - base_word + nwords;
   return pilot;
}
