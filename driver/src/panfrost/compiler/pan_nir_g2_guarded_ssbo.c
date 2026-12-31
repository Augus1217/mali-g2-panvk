#include "nir_builder.h"
#include "pan_nir.h"

struct vec2_offset {
   nir_scalar index;
   unsigned stride;
   unsigned constant;
};

static bool
vec2_offset(nir_def *def, struct vec2_offset *out)
{
   if (def->bit_size != 32 || def->num_components != 1)
      return false;

   nir_scalar s = nir_scalar_chase_movs(nir_get_scalar(def, 0));
   uint64_t constant = 0;
   while (nir_scalar_is_alu(s) && nir_scalar_alu_op(s) == nir_op_iadd) {
      nir_scalar a = nir_scalar_chase_alu_src(s, 0);
      nir_scalar b = nir_scalar_chase_alu_src(s, 1);
      if (nir_scalar_is_const(a)) {
         nir_scalar tmp = a;
         a = b;
         b = tmp;
      }
      if (!nir_scalar_is_const(b) || nir_scalar_as_uint(b) > 127)
         return false;
      constant += nir_scalar_as_uint(b);
      if (constant > 127)
         return false;
      s = nir_scalar_chase_movs(a);
   }

   if (!nir_scalar_is_alu(s))
      return false;
   nir_op op = nir_scalar_alu_op(s);
   if (op != nir_op_ishl && op != nir_op_imul)
      return false;

   nir_scalar index = nir_scalar_chase_alu_src(s, 0);
   nir_scalar factor = nir_scalar_chase_alu_src(s, 1);
   unsigned stride;
   if (op == nir_op_ishl && nir_scalar_is_const(factor)) {
      unsigned shift = nir_scalar_as_uint(factor);
      if (shift < 3 || shift > 7)
         return false;
      stride = 1u << shift;
   } else if (op == nir_op_imul) {
      if (nir_scalar_is_const(index)) {
         nir_scalar tmp = index;
         index = factor;
         factor = tmp;
      }
      if (!nir_scalar_is_const(factor))
         return false;
      uint64_t value = nir_scalar_as_uint(factor);
      if (value < 8 || value > 128 || !util_is_power_of_two_nonzero(value))
         return false;
      stride = value;
   } else {
      return false;
   }

   if (index.def->bit_size != 32 || (constant & 3) || constant + 4 > stride)
      return false;
   *out = (struct vec2_offset){index, stride, constant};
   return true;
}

static bool
vec2_load(const nir_intrinsic_instr *intr)
{
   if (intr->intrinsic != nir_intrinsic_load_ssbo || intr->num_components != 1 ||
       intr->def.bit_size != 32 || intr->src[1].ssa->bit_size != 32 ||
       intr->src[0].ssa->bit_size != 32 ||
       intr->src[0].ssa->num_components != 2 ||
       nir_intrinsic_offset_shift(intr) != 0 ||
       nir_intrinsic_align_mul(intr) < 4 || (nir_intrinsic_align_offset(intr) & 3))
      return false;

   const unsigned access = nir_intrinsic_access(intr);
   const unsigned allowed = ACCESS_RESTRICT | ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER |
                            ACCESS_NON_TEMPORAL | ACCESS_CAN_SPECULATE;
   return !(access & ~allowed);
}

static bool
vec2_pair(nir_intrinsic_instr *a, nir_intrinsic_instr *b,
          struct vec2_offset *oa, struct vec2_offset *ob)
{
   if (!vec2_load(a) || !vec2_load(b) ||
       nir_intrinsic_access(a) != nir_intrinsic_access(b) ||
       !nir_srcs_equal(a->src[0], b->src[0]) ||
       !vec2_offset(a->src[1].ssa, oa) || !vec2_offset(b->src[1].ssa, ob) ||
       !nir_scalar_equal(oa->index, ob->index) || oa->stride != ob->stride)
      return false;

   unsigned low = MIN2(oa->constant, ob->constant);
   unsigned high = MAX2(oa->constant, ob->constant);
   return high - low == 4 && low + 8 <= oa->stride;
}

static void
vec2_rewrite(nir_builder *b, nir_intrinsic_instr *a, nir_intrinsic_instr *other,
             const struct vec2_offset *oa, const struct vec2_offset *ob)
{
   nir_intrinsic_instr *lo = oa->constant < ob->constant ? a : other;
   nir_intrinsic_instr *hi = lo == a ? other : a;
   b->cursor = nir_before_instr(&a->instr);
   nir_def *size = nir_get_ssbo_size(b, 32, a->src[0].ssa);
   nir_def *full = nir_ieq_imm(b, nir_iand_imm(b, size, oa->stride - 1), 0);
   nir_if *nif = nir_push_if(b, full);
   nif->control = nir_selection_control_dont_flatten;
   nir_def *wide = nir_load_ssbo(b, 2, 32, lo->src[0].ssa, lo->src[1].ssa,
                                .access = nir_intrinsic_access(lo),
                                .align_mul = nir_intrinsic_align_mul(lo),
                                .align_offset = nir_intrinsic_align_offset(lo));
   nir_push_else(b, nif);
   nir_intrinsic_instr *ca = nir_instr_as_intrinsic(nir_instr_clone(b->shader, &a->instr));
   nir_intrinsic_instr *cb = nir_instr_as_intrinsic(nir_instr_clone(b->shader, &other->instr));
   nir_intrinsic_set_access(ca, nir_intrinsic_access(ca) | ACCESS_KEEP_SCALAR);
   nir_intrinsic_set_access(cb, nir_intrinsic_access(cb) | ACCESS_KEEP_SCALAR);
   nir_builder_instr_insert(b, &ca->instr);
   nir_builder_instr_insert(b, &cb->instr);
   nir_def *narrow = lo == a ? nir_vec2(b, &ca->def, &cb->def) : nir_vec2(b, &cb->def, &ca->def);
   nir_pop_if(b, nif);
   nir_def *result = nir_if_phi(b, wide, narrow);
   nir_def *low = nir_channel(b, result, 0);
   nir_def *high = nir_channel(b, result, 1);
   nir_def_rewrite_uses(&lo->def, low);
   nir_def_rewrite_uses(&hi->def, high);
   nir_instr_remove(&a->instr);
   nir_instr_remove(&other->instr);
}

bool
pan_nir_g2_guarded_ssbo_vec2(nir_shader *shader)
{
   unsigned count = 0;
   nir_foreach_function_impl(impl, shader) {
      for (unsigned pairs = 0; pairs < 32; ++pairs) {
         nir_metadata_require(impl, nir_metadata_instr_index);
         nir_intrinsic_instr *first = NULL, *second = NULL;
         struct vec2_offset oa, ob;
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type != nir_instr_type_intrinsic)
                  continue;
               nir_intrinsic_instr *a = nir_instr_as_intrinsic(instr);
               if (!vec2_load(a))
                  continue;
               nir_instr *next = nir_instr_next(instr);
               for (unsigned gap = 0; next && gap <= 6; next = nir_instr_next(next), ++gap) {
                  if (next->type == nir_instr_type_intrinsic) {
                     nir_intrinsic_instr *candidate = nir_instr_as_intrinsic(next);
                     if (!vec2_pair(a, candidate, &oa, &ob))
                        break;
                     bool ready = true;
                     for (unsigned i = 0; i < 2; ++i) {
                        nir_instr *parent = nir_def_instr(candidate->src[i].ssa);
                        if (parent->block == block && parent->index >= instr->index)
                           ready = false;
                     }
                     if (ready) {
                        first = a;
                        second = candidate;
                     }
                     break;
                  }
                  if (next->type != nir_instr_type_alu && next->type != nir_instr_type_load_const)
                     break;
               }
               if (first)
                  break;
            }
            if (first)
               break;
         }
         if (!first)
            break;
         nir_builder b = nir_builder_create(impl);
         vec2_rewrite(&b, first, second, &oa, &ob);
         nir_progress(true, impl, nir_metadata_none);
         ++count;
      }
   }
   return count != 0;
}
