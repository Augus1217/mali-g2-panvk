/*
 * Copyright (C) 2026 Mali G2 fork contributors
 * SPDX-License-Identifier: MIT
 */

#include "pan_compiler.h"
#include "pan_nir.h"
#include "nir_builder.h"

/* x, or x with something that is the same for all threads added to it */
static bool
g2_get_addend(nir_scalar s, nir_op add, nir_scalar *x, nir_scalar *k)
{
   if (!nir_scalar_is_alu(s) || nir_scalar_alu_op(s) != add || !list_is_singular(&s.def->uses) ||
       nir_alu_instr_is_exact(nir_def_as_alu(s.def)))
      return false;

   for (unsigned i = 0; i < 2; i++) {
      *k = nir_scalar_chase_alu_src(s, i);
      *x = nir_scalar_chase_alu_src(s, 1 - i);
      if (x->def->divergent && (nir_scalar_is_const(*k) || !k->def->divergent))
         return true;
   }
   return false;
}

/* c ? x : x + k is x + (c ? 0 : k). With c and k the same for all threads that leaves one addition
 * for each thread, the select goes to the preamble. A blur that gets its direction from a constant
 * does this twice for each sample. */
static bool
g2_select_addend(nir_builder *b, nir_alu_instr *sel, UNUSED void *data)
{
   if (sel->op != nir_op_bcsel || sel->def.num_components != 1 || !sel->def.divergent ||
       sel->src[0].src.ssa->divergent)
      return false;

   const unsigned bits = sel->def.bit_size;
   const nir_scalar s = nir_get_scalar(&sel->def, 0);
   const nir_scalar src[2] = {nir_scalar_chase_alu_src(s, 1), nir_scalar_chase_alu_src(s, 2)};

   for (unsigned fp = 0; fp < 2; fp++) {
      const nir_op add = fp ? nir_op_fadd : nir_op_iadd;
      nir_scalar x[2], k[2];
      bool has[2];

      if (fp && nir_is_denorm_preserve(b->shader->info.float_controls_execution_mode, bits))
         break;

      for (unsigned i = 0; i < 2; i++) {
         has[i] = g2_get_addend(src[i], add, &x[i], &k[i]);
         if (!has[i])
            x[i] = src[i];
      }
      if ((!has[0] && !has[1]) || !nir_scalar_equal(x[0], x[1]))
         continue;

      b->cursor = nir_before_instr(&sel->instr);
      nir_def *off[2];
      for (unsigned i = 0; i < 2; i++) {
         /* x + -0.0 is x for every x */
         off[i] = has[i] ? nir_mov_scalar(b, k[i])
                  : fp   ? nir_imm_floatN_t(b, -0.0, bits)
                         : nir_imm_intN_t(b, 0, bits);
      }

      nir_def *cond = nir_mov_scalar(b, nir_scalar_chase_alu_src(s, 0));
      nir_def *sum = nir_build_alu2(b, add, nir_mov_scalar(b, x[0]),
                                    nir_bcsel(b, cond, off[0], off[1]));
      nir_def_replace(&sel->def, sum);
      return true;
   }
   return false;
}

/* PAN_G2_REASSOC: sums and products are put into another order, the operands that are the same for
 * the whole draw or dispatch first. In M * vec4(x, y, z0, 1) with a constant z0 the columns z0 and
 * 1 are then added up only once, and a chain of scales becomes one factor. Pairs that several
 * expressions share are computed first, so that one computation is enough. nir_opt_reassociate()
 * leaves alone what the shader declares precise. */
bool
pan_nir_g2_reassociate(nir_shader *nir)
{
   nir_reassociate_options opts = nir_reassociate_cse_heuristic | nir_reassociate_scalar_math |
                                  nir_reassociate_only_arithmetic;
   bool progress = false, cleanup;

   /* The long sums of filters are in compute shaders. In fragment shaders it is rather the inputs
    * of a sum that take the registers, so there the usual order is better. */
   if (nir->info.stage == MESA_SHADER_COMPUTE)
      opts |= nir_reassociate_early;
   if (pan_g2_reassoc() & 8)
      opts |= nir_reassociate_longer_global;

   NIR_PASS(progress, nir, nir_lower_alu_to_scalar, NULL, NULL);
   NIR_PASS(progress, nir, nir_lower_phis_to_scalar, NULL, NULL);

   do {
      cleanup = false;
      NIR_PASS(cleanup, nir, nir_opt_copy_prop);
      NIR_PASS(cleanup, nir, nir_opt_dce);
      NIR_PASS(cleanup, nir, nir_opt_cse);
      NIR_PASS(cleanup, nir, nir_opt_constant_folding);
      NIR_PASS(cleanup, nir, nir_opt_algebraic);
      progress |= cleanup;
   } while (cleanup);

   nir_foreach_function_impl(impl, nir)
      nir_metadata_require(impl, nir_metadata_divergence);
   cleanup = false;
   NIR_PASS(cleanup, nir, nir_shader_alu_pass, g2_select_addend, nir_metadata_control_flow, NULL);
   if (cleanup) {
      NIR_PASS(_, nir, nir_opt_copy_prop);
      NIR_PASS(_, nir, nir_opt_cse);
      NIR_PASS(_, nir, nir_opt_dce);
      progress = true;
   }

   NIR_PASS(progress, nir, nir_opt_reassociate_loop, opts);
   /* Where a product can go into an addition of the new order */
   NIR_PASS(progress, nir, nir_opt_reassociate_for_fma);
   NIR_PASS(progress, nir, nir_opt_dce);
   return progress;
}
