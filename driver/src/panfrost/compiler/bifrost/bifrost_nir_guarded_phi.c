/*
 * Copyright (C) 2026 Mali G2 PanVK contributors
 * SPDX-License-Identifier: MIT
 */

/* if (c) { x = f(); }  ...  if (c && d) { use(x); }
 *
 * In SSA the merge after the first if is x1 = phi(f(), x0), and the second if uses x1. x0, the value
 * x had before, never gets there: when the second condition holds, the first one did. But it is
 * live up to the merge, and in a loop it goes all the way around it. Shaders that come from another
 * GPU's predicated instructions, or from gotos that became flags, have dozens of these, and they
 * spill.
 *
 * This replaces a source of such a phi with undef when no use can see it, and a select with one of
 * its values when no use can see the other one. A use can see it unless
 * what has to hold for the use to matter contradicts the edge the source comes from. What has to
 * hold ("facts") are the conditions of the ifs around the use, the condition of a select, or the
 * other operand of an and / or. A value also counts as seen when it might be used after another phi
 * or ALU instruction passed it on, so these are followed to their own uses, and the facts are
 * brought back step by step (hop_facts()).
 *
 * A fact is about the last value a definition had before the use. If the definition's block
 * dominates the block of the phi, and that dominates the use, the last run of the definition comes
 * before the last run of the phi. So the fact also holds there, in loops too. */

#include "bifrost_nir.h"

#define MAX_FACTS 48
#define MAX_HOPS  12
#define MAX_STEPS 100

struct fact {
   nir_def *def;
   uint64_t value;
   bool equal; /* def == value or def != value. Booleans are always "==". */
};

struct facts {
   uint64_t defs[4]; /* One bit for each def in f, by a hash of the pointer. Says what is not in f */
   unsigned n;
   struct fact f[MAX_FACTS];
};

static unsigned
def_bit(const nir_def *def)
{
   const uintptr_t p = (uintptr_t)def;
   return ((p >> 4) ^ (p >> 11)) & 255;
}

static bool
may_have_fact(const struct facts *facts, const nir_def *def)
{
   const unsigned bit = def_bit(def);
   return facts->defs[bit / 64] & BITFIELD64_BIT(bit % 64);
}

struct hop {
   nir_block *block;
   nir_block *pred;  /* The value came through a phi, along this edge. NULL: an ALU instruction */
   nir_def *cond;    /* The value only mattered if this boolean was cond_value, or NULL */
   bool cond_value;
};

/* Can a use see what this phi or select got from this source? */
struct query {
   nir_instr *instr;
   nir_block *pred; /* phi */
   unsigned src;    /* select: 1 or 2 */
   struct hop hops[MAX_HOPS];
   unsigned n_hops, steps;
};

/* The if that ends right before this block, if both of its sides get here. */
static nir_if *
merged_if(nir_block *block)
{
   nir_cf_node *prev = nir_cf_node_prev(&block->cf_node);
   if (!prev || prev->type != nir_cf_node_if)
      return NULL;

   nir_if *nif = nir_cf_node_as_if(prev);
   nir_block *t = nir_if_last_then_block(nif), *e = nir_if_last_else_block(nif);
   return t->successors[0] == block && e->successors[0] == block && !nir_block_ends_in_jump(t) &&
                !nir_block_ends_in_jump(e)
             ? nif
             : NULL;
}

/* Whether a source, if it is constant, rules the fact out */
static bool
src_contradicts(nir_src src, const struct fact *f)
{
   return nir_src_is_const(src) && (nir_src_as_uint(src) == f->value) != f->equal;
}

static void
add_fact(struct facts *facts, nir_def *def, uint64_t value, bool equal)
{
   if (def->num_components != 1 || facts->n == MAX_FACTS)
      return;
   if (def->bit_size == 1 && !equal) {
      value = !value;
      equal = true;
   }
   if (may_have_fact(facts, def)) {
      for (unsigned i = 0; i < facts->n; ++i) {
         if (facts->f[i].def == def && facts->f[i].value == value && facts->f[i].equal == equal)
            return;
      }
   }

   struct fact f = {def, value, equal};
   facts->f[facts->n++] = f;
   facts->defs[def_bit(def) / 64] |= BITFIELD64_BIT(def_bit(def) % 64);

   nir_instr *instr = nir_def_instr(def);
   if (instr->type == nir_instr_type_phi) {
      /* One side of the if does not give this value, so the other one ran. */
      nir_if *nif = merged_if(instr->block);
      if (!nif)
         return;
      nir_foreach_phi_src(src, nir_instr_as_phi(instr)) {
         if (src_contradicts(src->src, &f))
            add_fact(facts, nif->condition.ssa, src->pred != nir_if_last_then_block(nif), true);
      }
      return;
   }

   if (instr->type != nir_instr_type_alu || def->bit_size != 1)
      return;

   nir_alu_instr *alu = nir_instr_as_alu(instr);
   for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; ++i) {
      if (alu->src[i].src.ssa->num_components != 1)
         return;
   }

   switch (alu->op) {
   case nir_op_mov:
   case nir_op_inot:
      add_fact(facts, alu->src[0].src.ssa, value ^ (alu->op == nir_op_inot), true);
      break;
   case nir_op_iand:
   case nir_op_ior:
      if (value == (alu->op == nir_op_iand)) {
         add_fact(facts, alu->src[0].src.ssa, value, true);
         add_fact(facts, alu->src[1].src.ssa, value, true);
      }
      break;
   case nir_op_ieq:
   case nir_op_ine:
      for (unsigned i = 0; i < 2; ++i) {
         if (nir_src_is_const(alu->src[i].src)) {
            add_fact(facts, alu->src[1 - i].src.ssa, nir_src_as_uint(alu->src[i].src),
                     value == (alu->op == nir_op_ieq));
         }
      }
      break;
   default:
      break;
   }
}

/* What holds whenever this block runs */
static void
add_block_facts(struct facts *facts, nir_block *block)
{
   for (nir_cf_node *node = &block->cf_node; node->parent; node = node->parent) {
      if (node->parent->type != nir_cf_node_if)
         continue;
      nir_if *nif = nir_cf_node_as_if(node->parent);
      add_fact(facts, nif->condition.ssa,
               block->index <= nir_if_last_then_block(nif)->index, true);
   }
}

/* Whether the facts say what this boolean is */
static bool
known_bool(const struct facts *facts, nir_def *def, bool *value, unsigned depth)
{
   if (def->bit_size != 1 || def->num_components != 1)
      return false;
   if (may_have_fact(facts, def)) {
      for (unsigned i = 0; i < facts->n; ++i) {
         if (facts->f[i].def == def) {
            *value = facts->f[i].value;
            return true;
         }
      }
   }

   nir_instr *instr = nir_def_instr(def);
   if (instr->type != nir_instr_type_alu || !depth)
      return false;

   nir_alu_instr *alu = nir_instr_as_alu(instr);
   bool v[2], known[2];
   switch (alu->op) {
   case nir_op_inot:
      if (!known_bool(facts, alu->src[0].src.ssa, &v[0], depth - 1))
         return false;
      *value = !v[0];
      return true;
   case nir_op_iand:
   case nir_op_ior: {
      const bool wins = alu->op == nir_op_ior;
      for (unsigned i = 0; i < 2; ++i) {
         known[i] = known_bool(facts, alu->src[i].src.ssa, &v[i], depth - 1);
         if (known[i] && v[i] == wins) {
            *value = wins;
            return true;
         }
      }
      *value = !wins;
      return known[0] && known[1];
   }
   default:
      return false;
   }
}

/* Whether the last run of the block cannot have come from this predecessor */
static bool
edge_impossible(const struct facts *facts, nir_block *block, nir_block *pred)
{
   nir_if *nif = merged_if(block);
   bool cond;
   if (nif && known_bool(facts, nif->condition.ssa, &cond, 4) &&
       cond != (pred == nir_if_last_then_block(nif)))
      return true;

   for (unsigned i = 0; i < facts->n; ++i) {
      const struct fact *f = &facts->f[i];
      nir_instr *instr = nir_def_instr(f->def);
      if (instr->type != nir_instr_type_phi || instr->block != block)
         continue;
      if (src_contradicts(nir_phi_get_src_from_block(nir_instr_as_phi(instr), pred)->src, f))
         return true;
   }
   return false;
}

/* Starts without facts. The array stays as it is: it is large, and most of it is not used. */
static void
init_facts(struct facts *facts)
{
   facts->n = 0;
   memset(facts->defs, 0, sizeof(facts->defs));
}

/* Turns facts that hold after a hop into facts that hold before it. Returns false if the hop is
 * impossible, so the value never came this way. */
static bool
hop_facts(struct facts *facts, struct facts *before, const struct hop *hop)
{
   init_facts(before);

   if (hop->cond)
      add_fact(facts, hop->cond, hop->cond_value, true);
   if (hop->pred && edge_impossible(facts, hop->block, hop->pred))
      return false;

   for (unsigned i = 0; i < facts->n; ++i) {
      const struct fact *f = &facts->f[i];
      nir_instr *instr = nir_def_instr(f->def);
      if (instr->block != hop->block) {
         if (nir_block_dominates(instr->block, hop->block))
            add_fact(before, f->def, f->value, f->equal);
      } else if (!hop->pred) {
         add_fact(before, f->def, f->value, f->equal);
      } else if (instr->type == nir_instr_type_phi) {
         nir_phi_src *src = nir_phi_get_src_from_block(nir_instr_as_phi(instr), hop->pred);
         add_fact(before, src->src.ssa, f->value, f->equal);
      }
   }
   add_block_facts(before, hop->pred ? hop->pred : hop->block);
   return true;
}

/* Whether a use in this block, after all the hops, can see the source the query is about */
static bool
use_sees(const struct query *q, nir_block *block)
{
   struct facts buf[2], *facts = &buf[0], *before = &buf[1];
   init_facts(facts);
   if (block)
      add_block_facts(facts, block);

   for (unsigned i = q->n_hops; i-- > 0;) {
      if (!hop_facts(facts, before, &q->hops[i]))
         return false;
      SWAP(facts, before);
   }
   if (q->instr->type == nir_instr_type_phi)
      return !edge_impossible(facts, q->instr->block, q->pred);

   bool cond;
   return !known_bool(facts, nir_instr_as_alu(q->instr)->src[0].src.ssa, &cond, 4) ||
          cond == (q->src == 1);
}

static bool uses_see(struct query *q, nir_def *def);

static bool
follow(struct query *q, nir_def *def, struct hop hop)
{
   if (q->n_hops == MAX_HOPS)
      return true;

   q->hops[q->n_hops++] = hop;
   /* Most of the time what holds here is enough, and there is no need to go on. */
   bool seen = use_sees(q, NULL) && uses_see(q, def);
   q->n_hops--;
   return seen;
}

static bool
passes_on(const nir_alu_instr *alu)
{
   return alu->def.num_components == 1;
}

static bool
uses_see(struct query *q, nir_def *def)
{
   nir_foreach_use_including_if(src, def) {
      if (++q->steps > MAX_STEPS)
         return true;

      if (nir_src_is_if(src)) {
         if (use_sees(q, nir_cf_node_as_block(nir_cf_node_prev(&nir_src_use_if(src)->cf_node))))
            return true;
         continue;
      }

      nir_instr *user = nir_src_use_instr(src);
      if (user->type == nir_instr_type_phi) {
         nir_phi_instr *phi = nir_instr_as_phi(user);
         nir_block *pred = list_entry(src, nir_phi_src, src)->pred;

         if (user == q->instr) {
            /* The source the query is about. Whoever sees it sees this phi after its last run, and
             * that is one of the other uses. */
            if (pred == q->pred)
               continue;
            return true;
         }
         for (unsigned i = 0; i < q->n_hops; ++i) {
            if (q->hops[i].pred && q->hops[i].block == user->block)
               return true;
         }
         if (follow(q, &phi->def, (struct hop){.block = user->block, .pred = pred}))
            return true;
         continue;
      }

      if (user->type == nir_instr_type_alu && passes_on(nir_instr_as_alu(user))) {
         nir_alu_instr *alu = nir_instr_as_alu(user);
         const unsigned s = container_of(src, nir_alu_src, src) - alu->src;
         struct hop hop = {.block = user->block};

         if (user == q->instr) {
            if (s == q->src)
               continue;
            return true;
         }

         if (alu->op == nir_op_bcsel && s > 0) {
            hop.cond = alu->src[0].src.ssa;
            hop.cond_value = s == 1;
         } else if (alu->def.bit_size == 1 && (alu->op == nir_op_iand || alu->op == nir_op_ior)) {
            hop.cond = alu->src[1 - s].src.ssa;
            hop.cond_value = alu->op == nir_op_iand;
         }
         if (hop.cond && hop.cond->num_components != 1)
            hop.cond = NULL;
         if (follow(q, &alu->def, hop))
            return true;
         continue;
      }

      if (use_sees(q, user->block))
         return true;
   }
   return false;
}

static bool
opt_guarded_phis_impl(nir_function_impl *impl)
{
   bool progress = false;
   nir_metadata_require(impl, nir_metadata_control_flow);

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         if (instr->type != nir_instr_type_alu)
            continue;
         nir_alu_instr *alu = nir_instr_as_alu(instr);
         if (alu->op != nir_op_bcsel || alu->def.num_components != 1)
            continue;

         for (unsigned s = 1; s < 3; ++s) {
            struct query q = {.instr = instr, .src = s};
            if (uses_see(&q, &alu->def))
               continue;

            nir_builder b = nir_builder_at(nir_before_instr(instr));
            nir_def_replace(&alu->def, nir_mov_alu(&b, alu->src[3 - s], 1));
            progress = true;
            break;
         }
      }

      if (!merged_if(block))
         continue;

      nir_foreach_phi(phi, block) {
         nir_foreach_phi_src(src, phi) {
            /* A constant takes no register before the merge, and the facts need it. */
            if (nir_src_is_const(src->src) || nir_src_is_undef(src->src))
               continue;

            struct query q = {.instr = &phi->instr, .pred = src->pred};
            if (uses_see(&q, &phi->def))
               continue;

            nir_builder b = nir_builder_at(nir_before_impl(impl));
            nir_src_rewrite(&src->src, nir_undef(&b, phi->def.num_components, phi->def.bit_size));
            progress = true;
         }
      }
   }

   return nir_progress(progress, impl, nir_metadata_control_flow);
}

bool
bifrost_nir_opt_guarded_phis(nir_shader *shader)
{
   bool progress = false;
   nir_foreach_function_impl(impl, shader) {
      progress |= opt_guarded_phis_impl(impl);
   }
   return progress;
}
