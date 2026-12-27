/*
 * Copyright (C) 2026 Mali G2 fork contributors
 * SPDX-License-Identifier: MIT
 */

#include "nir_builder.h"
#include "pan_compiler.h"
#include "pan_nir.h"

/* PAN_G2_NO_ATEST bit 7: in a fragment shader that can discard, ATEST comes as early as the
 * discards allow (bits 3, 4 and 6), and this pass moves everything ATEST does not need behind it.
 *
 * The depth and stencil of such a draw are written at ATEST, and until then fragments on top of
 * these cannot be tested against them for good. What runs before ATEST also runs for pixels that
 * are then thrown away, and it is what an HSR prepass has to execute.
 *
 * Only code in the block of ATEST moves, and only instructions whose result does not depend on
 * where they are: a demoted pixel goes on as a helper, so derivatives stay right. */

static bool
is_atest_or_emit(const nir_instr *instr)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;
   const nir_intrinsic_op op = nir_instr_as_intrinsic(instr)->intrinsic;
   return op == nir_intrinsic_atest_pan || op == nir_intrinsic_zs_emit_pan;
}

static bool
can_follow_atest(const nir_shader *nir, nir_instr *instr)
{
   switch (instr->type) {
   case nir_instr_type_alu:
   case nir_instr_type_load_const:
   case nir_instr_type_undef:
   case nir_instr_type_tex:
      return true;
   case nir_instr_type_intrinsic: {
      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

      switch (intr->intrinsic) {
      case nir_intrinsic_load_cumulative_coverage_pan:
      case nir_intrinsic_load_helper_invocation:
      case nir_intrinsic_is_helper_invocation:
      case nir_intrinsic_load_sample_mask_in:
         return false;
      case nir_intrinsic_ddx:
      case nir_intrinsic_ddy:
      case nir_intrinsic_ddx_fine:
      case nir_intrinsic_ddy_fine:
      case nir_intrinsic_ddx_coarse:
      case nir_intrinsic_ddy_coarse:
      case nir_intrinsic_load_ssbo:
      case nir_intrinsic_load_global:
         return true;
      default:
         return nir_intrinsic_can_reorder(intr);
      }
   }
   default:
      return false;
   }
}

static bool
mark_needed(nir_src *src, void *data)
{
   nir_instr *def = nir_def_instr(src->ssa);

   if (def->block == data)
      def->pass_flags = 1;
   return true;
}

bool
pan_nir_g2_coverage_first(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT || !nir->info.fs.uses_discard ||
       nir->info.writes_memory || nir->info.uses_control_barrier || nir->info.uses_memory_barrier ||
       nir->info.uses_wide_subgroup_intrinsics)
      return false;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_instr *last = NULL;
   bool several = false;

   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         instr->pass_flags = 0;
         if (!is_atest_or_emit(instr))
            continue;
         several |= last && last->block != block;
         last = instr;
      }
   }
   if (!last || several)
      return nir_no_progress(impl);

   nir_block *block = last->block;
   last->pass_flags = 1;
   for (nir_instr *i = last; i; i = nir_instr_prev(i)) {
      if (!i->pass_flags && !is_atest_or_emit(i) && can_follow_atest(nir, i))
         continue;
      i->pass_flags = 1;
      nir_foreach_src(i, mark_needed, block);
   }

   bool progress = false;
   nir_cursor cursor = nir_after_instr(last);
   for (nir_instr *i = nir_block_first_instr(block), *next; i != last; i = next) {
      next = nir_instr_next(i);
      if (i->pass_flags)
         continue;
      nir_instr_move(cursor, i);
      cursor = nir_after_instr(i);
      progress = true;
   }
   return nir_progress(progress, impl, nir_metadata_control_flow);
}
