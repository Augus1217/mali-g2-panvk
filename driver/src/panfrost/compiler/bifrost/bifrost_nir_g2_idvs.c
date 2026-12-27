/*
 * SPDX-License-Identifier: MIT
 */

/* PAN_G2_IDVS_MERGE: position and varyings of one unified vertex program share what both compute.
 *
 * g2_idvs_share() runs on the final NIR of the separate form, after the last pass that looks at how
 * often a value is used. What the varyings compute once more is taken from the position copy; what is
 * taken moves in front of it. The instructions of the position copy are moved and never changed, so it
 * computes the same bits as without this. The varyings adapt: a product and a sum fused in one copy
 * and not in the other count as equal when the varyings' instructions allow that. */

#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_control_flow.h"
#include "util/half_float.h"
#include "bifrost_nir.h"
#include "valhall/valhall.h"
#include "compiler.h"

#define XXH_INLINE_ALL
#include "util/xxhash.h"

/* The value of a scalar that depends on nothing but the output mask */
static bool
g2_idvs_eval_mask(nir_scalar s, uint32_t mask, uint64_t *value)
{
   if (nir_scalar_is_const(s)) {
      *value = nir_scalar_as_uint(s);
      return true;
   }
   if (nir_scalar_is_intrinsic(s)) {
      *value = mask;
      return nir_scalar_intrinsic_op(s) == nir_intrinsic_load_shader_output_pan;
   }
   if (!nir_scalar_is_alu(s))
      return false;

   const nir_op op = nir_scalar_alu_op(s);
   uint64_t a, b;
   if ((op != nir_op_iand && op != nir_op_ine_pan && op != nir_op_ieq_pan) ||
       !g2_idvs_eval_mask(nir_scalar_chase_alu_src(s, 0), mask, &a) ||
       !g2_idvs_eval_mask(nir_scalar_chase_alu_src(s, 1), mask, &b))
      return false;
   *value = op == nir_op_iand ? (a & b) : (a == b) == (op == nir_op_ieq_pan);
   return true;
}

static bool
g2_idvs_has_side_effect(nir_instr *instr)
{
   return instr->type == nir_instr_type_intrinsic &&
          !(nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic].flags &
            NIR_INTRINSIC_CAN_ELIMINATE);
}

static bool
g2_idvs_is_inside(const nir_block *block, const nir_cf_node *node)
{
   const nir_cf_node *at = &block->cf_node;
   while (at != node && at->type != nir_cf_node_function)
      at = at->parent;
   return at == node;
}

static bool
g2_idvs_reads_outside(nir_src *src, const nir_cf_node *node)
{
   return !g2_idvs_is_inside(nir_src_get_block(src), node);
}

/* Whether something behind an if or loop reads a value from inside it, other than phis */
static bool
g2_idvs_used_outside(nir_def *def, const nir_cf_node *node)
{
   nir_foreach_use_including_if(src, def) {
      if (g2_idvs_reads_outside(src, node))
         return true;
   }
   return false;
}

/* The ifs of the output kinds in a unified shader. False if this is not one, or if it has side
 * effects other than its outputs or anything else that must not move. */
static bool
g2_idvs_find_ifs(nir_shader *nir, nir_if *ifs[VA_SHADER_OUTPUT_COUNT])
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);

   if (nir->xfb_info || nir->info.per_view_outputs || nir->scratch_size ||
       nir->info.uses_memory_barrier || nir->info.uses_control_barrier)
      return false;

   memset(ifs, 0, sizeof(*ifs) * VA_SHADER_OUTPUT_COUNT);
   foreach_list_typed(nir_cf_node, node, node, &impl->body) {
      nir_if *nif = node->type == nir_cf_node_if ? nir_cf_node_as_if(node) : NULL;
      int output = -1;

      if (nif) {
         unsigned outputs = 0;
         for (unsigned out = 0; out < VA_SHADER_OUTPUT_COUNT; out++) {
            uint64_t value;
            if (!g2_idvs_eval_mask(nir_get_scalar(nif->condition.ssa, 0), BITFIELD_BIT(out),
                                   &value)) {
               outputs = 0;
               break;
            }
            outputs |= value ? BITFIELD_BIT(out) : 0;
         }
         if (util_bitcount(outputs) == 1) {
            output = ffs(outputs) - 1;
            nir_block *after = nir_cf_node_as_block(nir_cf_node_next(node));
            nir_instr *first = nir_block_first_instr(after);
            if (ifs[output] || !nir_cf_list_is_empty_block(&nif->else_list) ||
                (first && first->type == nir_instr_type_phi))
               return false;
            ifs[output] = nif;
         }
      }

      nir_foreach_block_in_cf_node(block, node) {
         nir_foreach_instr(instr, block) {
            switch (instr->type) {
            case nir_instr_type_alu:
            case nir_instr_type_tex:
            case nir_instr_type_phi:
            case nir_instr_type_load_const:
            case nir_instr_type_undef:
               break;
            case nir_instr_type_jump:
               if (nir_instr_as_jump(instr)->type != nir_jump_break &&
                   nir_instr_as_jump(instr)->type != nir_jump_continue)
                  return false;
               break;
            case nir_instr_type_intrinsic: {
               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

               if (nir_intrinsic_has_semantic(intr, NIR_INTRINSIC_SUBGROUP |
                                                    NIR_INTRINSIC_QUADGROUP) ||
                   (nir_intrinsic_has_access(intr) &&
                    (nir_intrinsic_access(intr) & ACCESS_VOLATILE)))
                  return false;
               if (!g2_idvs_has_side_effect(instr))
                  break;
               /* pan_nir_lower_vs_outputs() tags the shader's own outputs with a stream hint */
               if (output < 0 ||
                   (intr->intrinsic != nir_intrinsic_store_global &&
                    intr->intrinsic != nir_intrinsic_store_global_psiz_pan) ||
                   !(nir_intrinsic_access(intr) & (ACCESS_ESTREAM_PAN | ACCESS_ISTREAM_PAN)))
                  return false;
               break;
            }
            default:
               return false;
            }
         }
      }
   }
   return ifs[VA_SHADER_OUTPUT_POSITION] && ifs[VA_SHADER_OUTPUT_VARY];
}

/* Conditions that hold together, as numbers, sorted. One that is the iand of others is there as those
 * others. */
#define G2_VN_MAX_FACTS 24
struct g2_vn_facts {
   bool never; /* they contradict each other */
   unsigned num;
   uint32_t fact[G2_VN_MAX_FACTS];
};

/* Where a value is computed: what holds there. The same facts have the same id. */
struct g2_vn_path {
   uint32_t id;
   struct g2_vn_facts facts;
};

/* One component of a value of the position copy (or from in front of it) */
struct g2_vn_source {
   struct g2_vn_source *next;
   const struct g2_vn_path *path;
   nir_scalar scalar;
   bool neg;
};

/* facts ? a : b */
struct g2_vn_select {
   uint32_t a, b;
   struct g2_vn_facts facts;
};

struct g2_vn_value {
   uint8_t const_bits; /* 16 or 32: a constant, `raw` is its bits without the sign */
   uint8_t bool_bits;  /* 16 or 32: 0 or ~0 of that size, 1: only good as a condition */
   bool inexact;       /* two values with this number may differ by rounding */
   uint32_t raw;
   uint32_t opposite;              /* number of this with all bits flipped, if there is one */
   const struct g2_vn_facts *all;  /* true when all of these are */
   const struct g2_vn_select *select;
   struct g2_vn_source *sources;
};

/* A loop that is left by breaks only. Early returns end up as breaks from one that never runs again:
 * what is in there is like any other code, only that some of it is behind the breaks. */
#define G2_VN_MAX_BREAKS 8
struct g2_vn_loop {
   nir_loop *loop;
   unsigned num_breaks;
   struct {
      nir_block *block;
      uint32_t path;
   } breaks[G2_VN_MAX_BREAKS];

   /* For one that runs again: the path around it, its own one, and its phis */
   bool repeats;
   const struct g2_vn_path *outside, *inside;
   unsigned num_phis;
   struct {
      uint32_t number, back; /* of the phi, and of what it gets for the next round */
   } *phis;
};

/* A number stands for one scalar value. Bit 0 set is that value with its sign bit flipped. */
struct g2_vn {
   void *mem_ctx;
   struct hash_table *table;
   struct util_dynarray values;
   unsigned *first; /* of a def, in numbers */
   uint32_t *numbers;
   uint32_t key[512];
   unsigned words;

   /* What walks the shader */
   const struct g2_vn_path *path;
   bool inexact; /* what has been read since this was reset */
   bool trial;   /* of a loop, to see what its phis are */
   nir_if *pos;
   bool from_pos, from_vary;
   bool moves;         /* the if or loop in front of this block may move */
   bool stays;         /* in an if or loop that must stay in the position copy */
   BITSET_WORD *fixed; /* values that must stay there */
   struct set *between; /* ifs and loops that must stay too, see g2_idvs_find_between() */
   struct g2_vn_loop *loop; /* around this block, if it is one that is known */
   struct g2_vn_loop *last; /* gone through last */
   struct util_dynarray loops; /* of the position copy, those that repeat */
   nir_loop *same;             /* among the varyings, taken for one of these */
   struct util_dynarray replace;
   unsigned *taken; /* where a def is in there */
};

#define G2_VN_NONE UINT32_MAX
#define G2_VN_TAG(tag, bits) ((tag) << 16 | (bits))
enum {
   G2_VN_KEY_CONST = nir_num_opcodes,
   G2_VN_KEY_UNDEF,
   G2_VN_KEY_ADD,
   G2_VN_KEY_MUL,
   G2_VN_KEY_SELECT,
   G2_VN_KEY_INTRINSIC,
   G2_VN_KEY_TEX,
   G2_VN_KEY_PATH,
   G2_VN_KEY_TEST,
   G2_VN_KEY_EXACT,
   G2_VN_KEY_ROUNDED,
   G2_VN_KEY_BREAK,
   G2_VN_KEY_HEADER,
};

static uint32_t
g2_vn_key_hash(const void *key)
{
   const uint32_t *words = key;
   return XXH32(words + 1, words[0] * 4, 0);
}

static bool
g2_vn_key_equal(const void *a, const void *b)
{
   return !memcmp(a, b, (*(const uint32_t *)a + 1) * 4);
}

static struct g2_vn_value *
g2_vn_value(struct g2_vn *vn, uint32_t number)
{
   return util_dynarray_element(&vn->values, struct g2_vn_value, number >> 1);
}

static uint32_t
g2_vn_fresh(struct g2_vn *vn)
{
   struct g2_vn_value value = {.inexact = vn->inexact};
   util_dynarray_append(&vn->values, value);
   return (util_dynarray_num_elements(&vn->values, struct g2_vn_value) - 1) << 1;
}

static void
g2_vn_begin(struct g2_vn *vn, uint32_t tag)
{
   vn->words = 0;
   vn->key[++vn->words] = tag;
}

static void
g2_vn_add(struct g2_vn *vn, uint32_t word)
{
   assert(vn->words + 1 < ARRAY_SIZE(vn->key));
   vn->key[++vn->words] = word;
}

/* The number of the key put together last */
static uint32_t
g2_vn_end(struct g2_vn *vn)
{
   vn->key[0] = vn->words;
   const uint32_t hash = g2_vn_key_hash(vn->key);
   struct hash_entry *entry = _mesa_hash_table_search_pre_hashed(vn->table, hash, vn->key);
   if (entry)
      return (uintptr_t)entry->data;

   const uint32_t number = g2_vn_fresh(vn);
   _mesa_hash_table_insert_pre_hashed(vn->table, hash,
                                      ralloc_memdup(vn->mem_ctx, vn->key, (vn->words + 1) * 4),
                                      (void *)(uintptr_t)number);
   return number;
}

static uint32_t
g2_vn_const(struct g2_vn *vn, unsigned bits, uint64_t raw)
{
   const uint64_t sign = bits == 32 || bits == 16 ? BITFIELD64_BIT(bits - 1) : 0;

   g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_CONST, bits));
   g2_vn_add(vn, raw & ~sign);
   g2_vn_add(vn, (raw & ~sign) >> 32);
   const uint32_t number = g2_vn_end(vn);
   struct g2_vn_value *value = g2_vn_value(vn, number);
   value->inexact = false;
   if (sign) {
      value->const_bits = bits;
      value->raw = raw & ~sign;
   }
   return number | (raw & sign ? 1 : 0);
}

static uint32_t
g2_vn_float(struct g2_vn *vn, unsigned bits, double x)
{
   return g2_vn_const(vn, bits, bits == 32 ? fui(x) : _mesa_float_to_half(x));
}

static bool
g2_vn_is_const(struct g2_vn *vn, uint32_t number, double *x)
{
   const struct g2_vn_value *value = g2_vn_value(vn, number);
   *x = value->const_bits == 16 ? _mesa_half_to_float(value->raw) : uif(value->raw);
   if (number & 1)
      *x = -*x;
   return value->const_bits != 0;
}

static uint32_t
g2_vn_pair(struct g2_vn *vn, uint32_t tag, uint32_t a, uint32_t b)
{
   g2_vn_begin(vn, tag);
   g2_vn_add(vn, MIN2(a, b));
   g2_vn_add(vn, MAX2(a, b));
   return g2_vn_end(vn);
}

/* Sums and products as if they did not round */
static uint32_t
g2_vn_loose(struct g2_vn *vn, uint32_t key, unsigned bits, uint32_t a, uint32_t b)
{
   double x, y, z;
   if (g2_vn_is_const(vn, a, &x) && g2_vn_is_const(vn, b, &y)) {
      const double exact = key == G2_VN_KEY_ADD ? x + y : x * y;
      const uint32_t number = g2_vn_float(vn, bits, exact);
      if (g2_vn_is_const(vn, number, &z) && z == exact)
         return number;
   }
   const uint32_t number = g2_vn_pair(vn, G2_VN_TAG(key, bits), a, b);
   g2_vn_value(vn, number)->inexact = true;
   return number;
}

static uint32_t
g2_vn_sum(struct g2_vn *vn, unsigned bits, uint32_t a, uint32_t b)
{
   /* -(a + b) */
   const uint32_t neg = MIN2(a, b) & 1;
   return g2_vn_loose(vn, G2_VN_KEY_ADD, bits, a ^ neg, b ^ neg) ^ neg;
}

static uint32_t
g2_vn_product(struct g2_vn *vn, unsigned bits, uint32_t a, uint32_t b)
{
   return g2_vn_loose(vn, G2_VN_KEY_MUL, bits, a & ~1u, b & ~1u) ^ ((a ^ b) & 1);
}

/* Whether this is 0 or ~0, or another condition */
static bool
g2_vn_is_bool(struct g2_vn *vn, uint32_t number)
{
   const struct g2_vn_value *value = g2_vn_value(vn, number);
   if (value->const_bits)
      return value->raw == (number & 1 ? BITFIELD_MASK(value->const_bits - 1) : 0);
   return !(number & 1) && value->bool_bits;
}

static uint8_t
g2_vn_bool_bits(struct g2_vn *vn, uint32_t number)
{
   const struct g2_vn_value *value = g2_vn_value(vn, number);
   return !g2_vn_is_bool(vn, number) ? 0 : value->const_bits ? value->const_bits : value->bool_bits;
}

/* All bits flipped. For a condition, that is its opposite. */
static uint32_t
g2_vn_not(struct g2_vn *vn, uint32_t number)
{
   const struct g2_vn_value value = *g2_vn_value(vn, number);
   if (value.const_bits)
      return g2_vn_const(vn, value.const_bits,
                         ~(value.raw | (number & 1) << (value.const_bits - 1)) &
                            BITFIELD_MASK(value.const_bits));
   if (!(number & 1) && value.opposite)
      return value.opposite;

   g2_vn_begin(vn, G2_VN_TAG(nir_op_inot, 0));
   g2_vn_add(vn, number);
   const uint32_t other = g2_vn_end(vn);
   g2_vn_value(vn, other)->bool_bits = g2_vn_bool_bits(vn, number);
   g2_vn_value(vn, other)->inexact = value.inexact;
   g2_vn_value(vn, other)->opposite = number;
   if (!(number & 1))
      g2_vn_value(vn, number)->opposite = other;
   return other;
}

/* Whether a condition, or its opposite, follows from others. Makes no new numbers. */
static bool
g2_vn_implied(struct g2_vn *vn, const struct g2_vn_facts *facts, uint32_t fact, bool opposite,
              unsigned depth)
{
   const struct g2_vn_value *value = g2_vn_value(vn, fact);
   const uint32_t is = opposite ? value->opposite : fact;

   for (unsigned i = 0; is && i < facts->num; i++) {
      if (facts->fact[i] == is)
         return true;
   }
   if (facts->never || !depth)
      return facts->never;

   /* All of these conditions, or one that is not */
   if (value->all) {
      for (unsigned i = 0; i < value->all->num; i++) {
         if (g2_vn_implied(vn, facts, value->all->fact[i], opposite, depth - 1) == opposite)
            return opposite;
      }
      return !opposite;
   }
   return value->opposite && g2_vn_value(vn, value->opposite)->all &&
          g2_vn_implied(vn, facts, value->opposite, !opposite, depth);
}
#define G2_VN_DEPTH 6

/* A number that is true when all these conditions are */
static uint32_t
g2_vn_all(struct g2_vn *vn, unsigned bits, const struct g2_vn_facts *facts)
{
   if (facts->never || !facts->num)
      return g2_vn_const(vn, bits, facts->never ? 0 : BITFIELD_MASK(bits));
   if (facts->num == 1)
      return facts->fact[0];

   g2_vn_begin(vn, G2_VN_TAG(nir_op_iand, 0));
   for (unsigned i = 0; i < facts->num; i++)
      g2_vn_add(vn, facts->fact[i]);
   const uint32_t number = g2_vn_end(vn);
   struct g2_vn_value *value = g2_vn_value(vn, number);
   if (!value->all) {
      value->all = ralloc_memdup(vn->mem_ctx, facts, sizeof(*facts));
      value->bool_bits = g2_vn_bool_bits(vn, facts->fact[0]);
      value->inexact = false;
      for (unsigned i = 0; i < facts->num; i++)
         value->inexact |= g2_vn_value(vn, facts->fact[i])->inexact;
   }
   return number;
}

static void
g2_vn_insert(struct g2_vn *vn, struct g2_vn_facts *facts, uint32_t fact)
{
   const struct g2_vn_value *value = g2_vn_value(vn, fact);
   const struct g2_vn_facts *all = value->all;
   if (value->const_bits) {
      facts->never |= value->raw == 0;
      return;
   }
   for (unsigned i = 0; all && i < all->num; i++)
      g2_vn_insert(vn, facts, all->fact[i]);
   if (all || g2_vn_implied(vn, facts, fact, false, 0))
      return;
   if (g2_vn_implied(vn, facts, fact, true, G2_VN_DEPTH)) {
      facts->never = true;
      return;
   }
   if (facts->num == G2_VN_MAX_FACTS) {
      /* Too many to know them all: this one is like no other. */
      facts->num--;
      fact = g2_vn_fresh(vn);
      g2_vn_value(vn, fact)->bool_bits = 1;
   }
   unsigned i = facts->num++;
   for (; i && facts->fact[i - 1] > fact; i--)
      facts->fact[i] = facts->fact[i - 1];
   facts->fact[i] = fact;
}

/* Adds a condition to those that hold. What follows from the others goes away, and !(a & b) where a
 * holds becomes !b, so that ifs in ifs and a single if with an iand come out the same. */
static void
g2_vn_learn(struct g2_vn *vn, struct g2_vn_facts *facts, uint32_t fact)
{
   if (g2_vn_implied(vn, facts, fact, false, G2_VN_DEPTH))
      return;
   g2_vn_insert(vn, facts, fact);

   for (unsigned i = 0; i < facts->num && !facts->never; i++) {
      const uint32_t old = facts->fact[i], other = g2_vn_value(vn, old)->opposite;
      const struct g2_vn_facts *all = other ? g2_vn_value(vn, other)->all : NULL;
      if (!all)
         continue;

      struct g2_vn_facts rest = *facts, open = {0};
      memmove(&rest.fact[i], &rest.fact[i + 1], (--rest.num - i) * sizeof(rest.fact[0]));
      if (!g2_vn_implied(vn, &rest, old, false, G2_VN_DEPTH)) {
         for (unsigned j = 0; j < all->num; j++) {
            if (!g2_vn_implied(vn, &rest, all->fact[j], false, G2_VN_DEPTH))
               g2_vn_insert(vn, &open, all->fact[j]);
         }
         if (open.num == all->num)
            continue;
         g2_vn_insert(vn, &rest, g2_vn_not(vn, g2_vn_all(vn, 32, &open)));
      }
      *facts = rest;
      i = -1;
   }
}

/* That a value counts as true, or that it does not */
static uint32_t
g2_vn_fact(struct g2_vn *vn, uint32_t number, bool other)
{
   if (!g2_vn_is_bool(vn, number)) {
      const bool inexact = g2_vn_value(vn, number)->inexact;
      g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_TEST, 0));
      g2_vn_add(vn, number);
      number = g2_vn_end(vn);
      g2_vn_value(vn, number)->bool_bits = 1;
      g2_vn_value(vn, number)->inexact = inexact;
   }
   return other ? g2_vn_not(vn, number) : number;
}

static uint32_t
g2_vn_logic(struct g2_vn *vn, nir_op op, unsigned bits, uint32_t a, uint32_t b)
{
   if (op == nir_op_ior) /* !(!a & !b) */
      return g2_vn_not(vn, g2_vn_logic(vn, nir_op_iand, bits, g2_vn_not(vn, a), g2_vn_not(vn, b)));

   struct g2_vn_facts facts = {0};
   if (!g2_vn_is_bool(vn, a) || !g2_vn_is_bool(vn, b))
      return g2_vn_pair(vn, G2_VN_TAG(nir_op_iand, bits), a, b);
   g2_vn_learn(vn, &facts, a);
   g2_vn_learn(vn, &facts, b);
   return g2_vn_all(vn, bits, &facts);
}

/* A value where these conditions hold. Only what is the same to the bit counts. */
static uint32_t
g2_vn_given(struct g2_vn *vn, const struct g2_vn_facts *facts, uint32_t number)
{
   while (!(number & 1) && facts->num) {
      const struct g2_vn_select *sel = g2_vn_value(vn, number)->select;
      bool all = true, none = false;
      if (!sel)
         break;
      for (unsigned i = 0; i < sel->facts.num; i++) {
         const uint32_t fact = sel->facts.fact[i];
         const bool exact = !g2_vn_value(vn, fact)->inexact;
         all &= exact && g2_vn_implied(vn, facts, fact, false, G2_VN_DEPTH);
         none |= exact && g2_vn_implied(vn, facts, fact, true, G2_VN_DEPTH);
      }
      if (!all && !none)
         break;
      number = none ? sel->b : sel->a;
   }
   return number;
}

static uint32_t
g2_vn_def(struct g2_vn *vn, nir_def *def, unsigned comp)
{
   uint32_t number = vn->numbers[vn->first[def->index] + comp];
   if (vn->path)
      number = g2_vn_given(vn, &vn->path->facts, number);
   vn->inexact |= g2_vn_value(vn, number)->inexact;
   return number;
}

static uint32_t
g2_vn_alu_src(struct g2_vn *vn, nir_alu_instr *alu, unsigned src, unsigned comp)
{
   return g2_vn_def(vn, alu->src[src].src.ssa, alu->src[src].swizzle[comp]);
}

/* c ? a : b to !c ? b : a */
static void
g2_vn_swap(struct g2_vn *vn, struct g2_vn_select *sel)
{
   const uint32_t other = g2_vn_not(vn, g2_vn_all(vn, 32, &sel->facts));
   memset(&sel->facts, 0, sizeof(sel->facts));
   g2_vn_learn(vn, &sel->facts, other);
   SWAP(sel->a, sel->b);
}

/* cond ? a : b, the same number however it is written: with ifs, selections or logic operations */
static uint32_t
g2_vn_select(struct g2_vn *vn, unsigned bits, uint32_t cond, uint32_t a, uint32_t b)
{
   struct g2_vn_select sel = {.a = a, .b = b};

   g2_vn_learn(vn, &sel.facts, g2_vn_fact(vn, cond, false));
   for (unsigned side = 0; side < 2 && sel.a != sel.b; side++) {
      if (sel.facts.never || !sel.facts.num)
         return sel.facts.never ? sel.b : sel.a;
      sel.a = g2_vn_given(vn, &sel.facts, sel.a);

      /* c ? d : 0 is c & d */
      bool logic = g2_vn_bool_bits(vn, sel.a) == bits;
      for (unsigned i = 0; i < sel.facts.num; i++)
         logic &= g2_vn_bool_bits(vn, sel.facts.fact[i]) == bits;
      const struct g2_vn_value *other = g2_vn_value(vn, sel.b);
      if (logic && other->const_bits && g2_vn_is_bool(vn, sel.b)) {
         const bool flip = sel.b & 1;
         g2_vn_learn(vn, &sel.facts, flip ? g2_vn_not(vn, sel.a) : sel.a);
         const uint32_t number = g2_vn_all(vn, bits, &sel.facts);
         return flip ? g2_vn_not(vn, number) : number;
      }
      g2_vn_swap(vn, &sel);
   }
   if (sel.a == sel.b)
      return sel.a;
   if (sel.facts.num == 1) {
      const uint32_t other = g2_vn_not(vn, sel.facts.fact[0]);
      if (other < sel.facts.fact[0] || g2_vn_value(vn, other)->all)
         g2_vn_swap(vn, &sel);
   }

   g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_SELECT, bits));
   g2_vn_add(vn, sel.a);
   g2_vn_add(vn, sel.b);
   for (unsigned i = 0; i < sel.facts.num; i++)
      g2_vn_add(vn, sel.facts.fact[i]);
   const uint32_t number = g2_vn_end(vn);
   struct g2_vn_value *value = g2_vn_value(vn, number);
   if (!value->select) {
      value->select = ralloc_memdup(vn->mem_ctx, &sel, sizeof(sel));
      if (g2_vn_bool_bits(vn, sel.a) == bits && g2_vn_bool_bits(vn, sel.b) == bits)
         value->bool_bits = bits;
      value->inexact = g2_vn_value(vn, sel.a)->inexact || g2_vn_value(vn, sel.b)->inexact;
      for (unsigned i = 0; i < sel.facts.num; i++)
         value->inexact |= g2_vn_value(vn, sel.facts.fact[i])->inexact;
   }
   return number;
}

/* The back end rounds a conversion to 16 bits together with the operation in front of it, if that has
 * no other reader. */
static bool
g2_idvs_is_f2f16(nir_op op)
{
   return op == nir_op_f2f16 || op == nir_op_f2f16_rtne || op == nir_op_f2f16_rtz ||
          op == nir_op_f2fmp;
}

static uint32_t
g2_vn_alu(struct g2_vn *vn, nir_alu_instr *alu, unsigned comp)
{
   const nir_op_info *info = &nir_op_infos[alu->op];
   const unsigned bits = alu->def.bit_size;
   const bool loose = !nir_alu_instr_is_exact(alu) && !nir_alu_instr_is_signed_zero_preserve(alu) &&
                      (bits == 32 || bits == 16);

   if (nir_op_is_vec(alu->op))
      return g2_vn_alu_src(vn, alu, comp, 0);

   bool scalar = info->output_size == 0;
   for (unsigned i = 0; i < info->num_inputs; i++)
      scalar &= info->input_sizes[i] == 0;
   if (!scalar) {
      g2_vn_begin(vn, G2_VN_TAG(alu->op, bits));
      g2_vn_add(vn, comp << 8 | alu->def.num_components);
      for (unsigned i = 0; i < info->num_inputs; i++) {
         for (unsigned c = 0; c < nir_ssa_alu_instr_src_components(alu, i); c++)
            g2_vn_add(vn, g2_vn_alu_src(vn, alu, i, c));
      }
      return g2_vn_end(vn);
   }

   uint32_t src[NIR_ALU_MAX_INPUTS];
   for (unsigned i = 0; i < info->num_inputs; i++)
      src[i] = g2_vn_alu_src(vn, alu, i, comp);

   /* The two copies may test the opposite of each other. flt and fge are no opposites, with a NaN
    * neither is true. */
   nir_op op = alu->op;
   bool opposite = true, compares = true;
   switch (alu->op) {
   case nir_op_ige_pan:
      op = nir_op_ilt_pan;
      break;
   case nir_op_uge_pan:
      op = nir_op_ult_pan;
      break;
   case nir_op_ine_pan:
      op = nir_op_ieq_pan;
      break;
   case nir_op_fneu_pan:
      op = nir_op_feq_pan;
      break;
   case nir_op_ilt_pan:
   case nir_op_ult_pan:
   case nir_op_ieq_pan:
   case nir_op_feq_pan:
   case nir_op_flt_pan:
   case nir_op_fge_pan:
      opposite = false;
      break;
   default:
      opposite = compares = false;
      break;
   }

   switch (alu->op) {
   case nir_op_inot:
      return g2_vn_not(vn, src[0]);
   case nir_op_iand:
   case nir_op_ior:
      return g2_vn_logic(vn, op, bits, src[0], src[1]);
   case nir_op_mov:
      return src[0];
   case nir_op_fneg:
      if (bits == 32 || bits == 16)
         return src[0] ^ 1;
      break;
   case nir_op_fabs:
      if (bits == 32 || bits == 16)
         src[0] &= ~1u;
      break;
   case nir_op_fmul:
      if (loose)
         return g2_vn_product(vn, bits, src[0], src[1]);
      break;
   case nir_op_fadd:
      if (loose)
         return g2_vn_sum(vn, bits, src[0], src[1]);
      break;
   case nir_op_ffma:
      if (loose)
         return g2_vn_sum(vn, bits, g2_vn_product(vn, bits, src[0], src[1]), src[2]);
      break;
   case nir_op_bcsel_pan:
      return g2_vn_select(vn, bits, src[0], src[1], src[2]);
   default:
      break;
   }

   if ((nir_op_infos[op].algebraic_properties & NIR_OP_IS_2SRC_COMMUTATIVE) && src[0] > src[1])
      SWAP(src[0], src[1]);
   g2_vn_begin(vn, G2_VN_TAG(op, bits));
   for (unsigned i = 0; i < info->num_inputs; i++) {
      g2_vn_add(vn, src[i]);
      g2_vn_add(vn, nir_src_bit_size(alu->src[i].src));
   }
   const uint32_t number = g2_vn_end(vn);
   if (compares)
      g2_vn_value(vn, number)->bool_bits = bits;
   if (g2_idvs_is_f2f16(op))
      g2_vn_value(vn, number)->inexact = true;
   return opposite ? g2_vn_not(vn, number) : number;
}

static void
g2_vn_add_def(struct g2_vn *vn, nir_def *def)
{
   g2_vn_add(vn, def->num_components << 8 | def->bit_size);
   for (unsigned c = 0; c < def->num_components; c++)
      g2_vn_add(vn, g2_vn_def(vn, def, c));
}

static uint32_t
g2_vn_intrinsic(struct g2_vn *vn, nir_intrinsic_instr *intr, unsigned comp)
{
   const nir_intrinsic_info *info = &nir_intrinsic_infos[intr->intrinsic];

   /* How much is read from there does not matter for what one component is */
   g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_INTRINSIC, intr->def.bit_size));
   g2_vn_add(vn, intr->intrinsic);
   g2_vn_add(vn, comp);
   for (unsigned i = 0; i < info->num_indices; i++) {
      switch (info->indices[i]) {
      case NIR_INTRINSIC_ALIGN_MUL:
      case NIR_INTRINSIC_ALIGN_OFFSET:
      case NIR_INTRINSIC_RANGE_BASE:
      case NIR_INTRINSIC_RANGE:
         break;
      default:
         g2_vn_add(vn, intr->const_index[i]);
      }
   }
   for (unsigned i = 0; i < info->num_srcs; i++)
      g2_vn_add_def(vn, intr->src[i].ssa);
   return g2_vn_end(vn);
}

static uint32_t
g2_vn_tex(struct g2_vn *vn, nir_tex_instr *tex, unsigned comp)
{
   g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_TEX, tex->def.bit_size));
   g2_vn_add(vn, comp << 8 | tex->def.num_components);
   g2_vn_add(vn, tex->op << 16 | tex->sampler_dim << 8 | tex->num_srcs);
   g2_vn_add(vn, tex->dest_type);
   g2_vn_add(vn, tex->is_array | tex->is_shadow << 1 | tex->is_new_style_shadow << 2 |
                    tex->is_sparse << 3 | tex->texture_non_uniform << 4 |
                    tex->sampler_non_uniform << 5 | tex->array_is_lowered_cube << 6 |
                    tex->is_gather_implicit_lod << 7 | tex->skip_helpers << 8 |
                    tex->embedded_sampler << 9 | tex->component << 10 |
                    tex->coord_components << 12);
   g2_vn_add(vn, tex->texture_index);
   g2_vn_add(vn, tex->sampler_index);
   g2_vn_add(vn, tex->backend_flags);
   for (unsigned i = 0; i < 8; i++)
      g2_vn_add(vn, (uint8_t)tex->tg4_offsets[i / 2][i % 2]);
   for (unsigned i = 0; i < tex->num_srcs; i++) {
      g2_vn_add(vn, tex->src[i].src_type);
      g2_vn_add_def(vn, tex->src[i].src.ssa);
   }
   return g2_vn_end(vn);
}

/* After an if, a phi is a selection. After a loop, it goes by the break that was taken. Those a loop
 * starts with have got their numbers from g2_vn_walk_repeating(). */
static uint32_t
g2_vn_phi(struct g2_vn *vn, nir_phi_instr *phi)
{
   nir_block *block = phi->instr.block;
   nir_cf_node *prev = nir_cf_node_prev(&block->cf_node);

   if (vn->loop && vn->loop->repeats && block == nir_loop_first_block(vn->loop->loop))
      return g2_vn_def(vn, &phi->def, 0);

   if (prev && prev->type == nir_cf_node_if && exec_list_length(&phi->srcs) == 2) {
      nir_if *nif = nir_cf_node_as_if(prev);
      uint32_t then = G2_VN_NONE, other = G2_VN_NONE;
      nir_foreach_phi_src(src, phi) {
         if (src->pred == nir_if_last_then_block(nif))
            then = g2_vn_def(vn, src->src.ssa, 0);
         else if (src->pred == nir_if_last_else_block(nif))
            other = g2_vn_def(vn, src->src.ssa, 0);
      }
      if (then != G2_VN_NONE && other != G2_VN_NONE)
         return g2_vn_select(vn, phi->def.bit_size, g2_vn_def(vn, nif->condition.ssa, 0), then,
                             other);
   }
   if (prev && prev->type == nir_cf_node_loop && vn->last &&
       vn->last->loop == nir_cf_node_as_loop(prev)) {
      unsigned found = 0;
      bool is_bool = true;
      uint32_t number;
      g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_BREAK, phi->def.bit_size));
      for (unsigned i = 0; i < vn->last->num_breaks; i++) {
         nir_foreach_phi_src(src, phi) {
            if (src->pred == vn->last->breaks[i].block) {
               number = g2_vn_def(vn, src->src.ssa, 0);
               g2_vn_add(vn, vn->last->breaks[i].path);
               g2_vn_add(vn, number);
               is_bool &= g2_vn_is_bool(vn, number);
               found++;
            }
         }
      }
      if (found == exec_list_length(&phi->srcs)) {
         number = g2_vn_end(vn);
         g2_vn_value(vn, number)->bool_bits = is_bool ? phi->def.bit_size : 0;
         return number;
      }
   }
   return g2_vn_fresh(vn);
}

static void
g2_vn_number(struct g2_vn *vn, nir_instr *instr, nir_def *def)
{
   uint32_t *numbers = &vn->numbers[vn->first[def->index]];

   for (unsigned c = 0; c < def->num_components; c++) {
      vn->inexact = false;
      switch (instr->type) {
      case nir_instr_type_alu:
         numbers[c] = g2_vn_alu(vn, nir_instr_as_alu(instr), c);
         break;
      case nir_instr_type_intrinsic:
         numbers[c] = g2_vn_intrinsic(vn, nir_instr_as_intrinsic(instr), c);
         break;
      case nir_instr_type_tex:
         numbers[c] = g2_vn_tex(vn, nir_instr_as_tex(instr), c);
         break;
      case nir_instr_type_load_const:
         numbers[c] = g2_vn_const(vn, def->bit_size,
                                  nir_const_value_as_uint(nir_instr_as_load_const(instr)->value[c],
                                                          def->bit_size));
         break;
      case nir_instr_type_undef:
         g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_UNDEF, def->bit_size));
         numbers[c] = g2_vn_end(vn);
         break;
      case nir_instr_type_phi:
         numbers[c] = def->num_components == 1 ? g2_vn_phi(vn, nir_instr_as_phi(instr))
                                               : g2_vn_fresh(vn);
         break;
      default:
         numbers[c] = g2_vn_fresh(vn);
         break;
      }

      /* c & !c is 0, but not when rounding makes a difference between the two c. */
      if (vn->inexact && !g2_vn_value(vn, numbers[c])->inexact) {
         g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_ROUNDED, 0));
         g2_vn_add(vn, numbers[c]);
         numbers[c] = g2_vn_end(vn);
      }
   }
}

/* Constants and FAU words are cheapest where they are used, and what only renames or negates a value
 * costs nothing. */
static bool
g2_vn_is_free(nir_instr *instr)
{
   switch (instr->type) {
   case nir_instr_type_load_const:
   case nir_instr_type_undef:
      return true;
   case nir_instr_type_alu:
      return nir_op_is_vec_or_mov(nir_instr_as_alu(instr)->op) ||
             nir_instr_as_alu(instr)->op == nir_op_fneg;
   case nir_instr_type_intrinsic:
      return nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_load_push_constant;
   default:
      return false;
   }
}

static bool
g2_idvs_is_minmax(nir_instr *instr)
{
   return instr->type == nir_instr_type_alu && (nir_instr_as_alu(instr)->op == nir_op_fmin ||
                                                nir_instr_as_alu(instr)->op == nir_op_fmax);
}

/* What the back end folds into the one reader of a value, so that a second reader would change the
 * result: a conversion to 16 bits rounds together with the operation in front of it, and three
 * values have one minimum or maximum. (What it folds without rounding, such as clamps and the kind
 * of a comparison's result, may come out as another instruction, but not as another value.) */
static bool
g2_idvs_folds_into_reader(nir_def *def)
{
   const bool minmax = g2_idvs_is_minmax(nir_def_instr(def));

   if (nir_def_instr(def)->type != nir_instr_type_alu || def->bit_size != 32)
      return false;
   while (list_is_singular(&def->uses)) {
      nir_src *use = list_first_entry(&def->uses, nir_src, use_link);
      if (nir_src_is_if(use) || nir_src_use_instr(use)->type != nir_instr_type_alu)
         return false;

      nir_alu_instr *reader = nir_instr_as_alu(nir_src_use_instr(use));
      if (g2_idvs_is_f2f16(reader->op))
         return true;
      switch (reader->op) {
      case nir_op_fmin:
      case nir_op_fmax:
         return minmax;
      case nir_op_mov:
      case nir_op_vec2:
      case nir_op_vec3:
      case nir_op_vec4:
      case nir_op_fsat:
      case nir_op_fsat_signed:
      case nir_op_fclamp_pos:
         def = &reader->def;
         break;
      default:
         return false;
      }
   }
   return false;
}

/* The fmin or fmax that another one reads */
static nir_instr *
g2_idvs_minmax_src(nir_instr *instr, unsigned src)
{
   nir_alu_src *from = &nir_instr_as_alu(instr)->src[src];
   nir_instr *found = nir_def_instr(nir_scalar_resolved(from->src.ssa, from->swizzle[0]).def);
   return g2_idvs_is_minmax(found) ? found : NULL;
}

/* The back end joins two fmin or fmax of one block. When an if or loop leaves the position copy, what
 * is in front of it and behind it becomes one block, so it has to stay if that has such two. */
static struct set *
g2_idvs_find_between(void *mem_ctx, nir_if *pos)
{
   struct set *between = _mesa_pointer_set_create(mem_ctx);

   foreach_list_typed(nir_cf_node, node, node, &pos->then_list) {
      if (node->type != nir_cf_node_block)
         continue;
      nir_foreach_instr(instr, nir_cf_node_as_block(node)) {
         for (unsigned i = 0; i < 2 && g2_idvs_is_minmax(instr); i++) {
            nir_instr *from = g2_idvs_minmax_src(instr, i);
            if (!from || from->block->cf_node.parent != &pos->cf_node)
               continue;
            for (nir_cf_node *n = &from->block->cf_node; n != node; n = nir_cf_node_next(n))
               _mesa_set_add(between, n);
         }
      }
   }
   return between;
}

static bool
g2_idvs_src_is_fixed(nir_src *src, void *data)
{
   return !BITSET_TEST((const BITSET_WORD *)data, src->ssa->index);
}

/* Whether an instruction right in the position copy can move in front of it. Two fmin or fmax that are
 * in different blocks must not get into the same one there either. */
static bool
g2_idvs_may_move(struct g2_vn *vn, nir_instr *instr)
{
   if (g2_idvs_has_side_effect(instr) || !nir_foreach_src(instr, g2_idvs_src_is_fixed, vn->fixed))
      return false;
   for (unsigned i = 0; i < 2 && g2_idvs_is_minmax(instr); i++) {
      nir_instr *from = g2_idvs_minmax_src(instr, i);
      if (from && from->block != instr->block)
         return false;
   }
   return true;
}

/* The same for a whole if or loop */
static bool
g2_idvs_node_may_move(struct g2_vn *vn, nir_cf_node *node)
{
   nir_foreach_block_in_cf_node(block, node) {
      nir_foreach_instr(instr, block) {
         if (g2_idvs_has_side_effect(instr) ||
             !nir_foreach_src(instr, g2_idvs_src_is_fixed, vn->fixed))
            return false;
      }
      nir_if *nif = nir_block_get_following_if(block);
      if (nif && BITSET_TEST(vn->fixed, nif->condition.ssa->index))
         return false;
   }
   return node->type != nir_cf_node_if ||
          !BITSET_TEST(vn->fixed, nir_cf_node_as_if(node)->condition.ssa->index);
}

/* The path where one more thing holds */
static const struct g2_vn_path *
g2_vn_path(struct g2_vn *vn, uint32_t fact)
{
   struct g2_vn_path *path = rzalloc(vn->mem_ctx, struct g2_vn_path);
   if (vn->path)
      path->facts = vn->path->facts;
   g2_vn_learn(vn, &path->facts, fact);
   g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_PATH, path->facts.never));
   for (unsigned i = 0; i < path->facts.num; i++)
      g2_vn_add(vn, path->facts.fact[i]);
   path->id = g2_vn_end(vn);
   return path;
}

static bool
g2_vn_reaches(struct g2_vn *vn, const struct g2_vn_path *from, const struct g2_vn_path *to)
{
   if (!from || from == to)
      return true;
   if (!to || from->facts.never)
      return to && to->facts.never;
   for (unsigned i = 0; i < from->facts.num; i++) {
      if (!g2_vn_implied(vn, &to->facts, from->facts.fact[i], false, G2_VN_DEPTH))
         return false;
   }
   return true;
}

static void
g2_vn_offer(struct g2_vn *vn, nir_def *def)
{
   /* From under an if it comes through a phi, and the back end has none of 64 bits. */
   if (def->bit_size == 64 && vn->path)
      return;

   for (unsigned c = 0; c < def->num_components; c++) {
      const uint32_t number = g2_vn_def(vn, def, c);
      struct g2_vn_source *source = ralloc(vn->mem_ctx, struct g2_vn_source);
      struct g2_vn_source **last = &g2_vn_value(vn, number)->sources;

      source->next = NULL;
      source->path = vn->path;
      source->scalar = nir_get_scalar(def, c);
      source->neg = number & 1;
      while (*last)
         last = &(*last)->next;
      *last = source;
   }
}

struct g2_vn_replacement {
   nir_def *def;
   nir_loop *loop; /* only for what reads it behind this loop */
   nir_scalar from[NIR_MAX_VEC_COMPONENTS];
   uint16_t neg, opposite;
};

static const struct g2_vn_source *
g2_vn_find(struct g2_vn *vn, uint32_t number)
{
   const struct g2_vn_source *source = g2_vn_value(vn, number)->sources;
   while (source && !g2_vn_reaches(vn, source->path, vn->path))
      source = source->next;
   return source;
}

static bool
g2_vn_take(struct g2_vn *vn, nir_def *def)
{
   struct g2_vn_replacement r = {.def = def, .loop = vn->same};

   u_foreach_bit(c, nir_def_components_read(def)) {
      uint32_t number = g2_vn_def(vn, def, c);
      const struct g2_vn_source *source = g2_vn_find(vn, number);
      if (!source && !(number & 1) && g2_vn_value(vn, number)->opposite) {
         number = g2_vn_value(vn, number)->opposite;
         source = g2_vn_find(vn, number);
         r.opposite |= BITFIELD_BIT(c);
      }
      if (!source)
         return false;
      assert(source->scalar.def->bit_size == def->bit_size);
      r.from[c] = source->scalar;
      if (source->neg != (number & 1))
         r.neg |= BITFIELD_BIT(c);
   }
   vn->taken[def->index] = util_dynarray_num_elements(&vn->replace, struct g2_vn_replacement);
   util_dynarray_append(&vn->replace, r);
   return true;
}

static const struct g2_vn_replacement *
g2_vn_taken(struct g2_vn *vn, nir_def *def)
{
   const unsigned i = vn->taken[def->index];
   if (i >= util_dynarray_num_elements(&vn->replace, struct g2_vn_replacement))
      return NULL;
   const struct g2_vn_replacement *r =
      util_dynarray_element(&vn->replace, struct g2_vn_replacement, i);
   return r->def == def ? r : NULL;
}

static void g2_vn_walk(struct g2_vn *vn, struct exec_list *list);

/* The number of a condition for a path. If it may differ by rounding, equal is not enough to read
 * something from inside an if: then it stands for this very instruction. The varyings go by what they
 * have taken. */
static uint32_t
g2_vn_exact(struct g2_vn *vn, nir_scalar s, unsigned depth)
{
   const uint32_t number = g2_vn_def(vn, s.def, s.comp);
   if (!g2_vn_value(vn, number)->inexact)
      return number;

   const struct g2_vn_replacement *r = g2_vn_taken(vn, s.def);
   if (r && !(r->neg & BITFIELD_BIT(s.comp))) {
      const uint32_t from = g2_vn_exact(vn, r->from[s.comp], depth);
      return r->opposite & BITFIELD_BIT(s.comp) ? g2_vn_not(vn, from) : from;
   }
   if (depth && nir_scalar_is_alu(s)) {
      const nir_op logic = nir_scalar_alu_op(s);
      if (logic == nir_op_inot)
         return g2_vn_not(vn, g2_vn_exact(vn, nir_scalar_chase_alu_src(s, 0), depth - 1));
      if (logic == nir_op_iand || logic == nir_op_ior) {
         const uint32_t a = g2_vn_exact(vn, nir_scalar_chase_alu_src(s, 0), depth - 1);
         const uint32_t b = g2_vn_exact(vn, nir_scalar_chase_alu_src(s, 1), depth - 1);
         return g2_vn_logic(vn, logic, s.def->bit_size, a, b);
      }
   }
   g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_EXACT, 0));
   g2_vn_add(vn, vn->first[s.def->index] + s.comp);
   const uint32_t own = g2_vn_end(vn);
   g2_vn_value(vn, own)->bool_bits = g2_vn_bool_bits(vn, number);
   g2_vn_value(vn, own)->inexact = false;
   return own;
}

static void
g2_vn_walk_instr(struct g2_vn *vn, nir_instr *instr, bool top)
{
   nir_def *def = nir_instr_def(instr);
   if (!def) {
      if (vn->loop && instr->type == nir_instr_type_jump) {
         vn->loop->breaks[vn->loop->num_breaks].block = instr->block;
         vn->loop->breaks[vn->loop->num_breaks++].path = vn->path ? vn->path->id : G2_VN_NONE;
      }
      return;
   }

   const bool free = g2_vn_is_free(instr);
   g2_vn_number(vn, instr, def);
   if (vn->trial)
      return;
   if (vn->from_vary) {
      if (!free || vn->same)
         g2_vn_take(vn, def);
      return;
   }
   if (top && !(instr->type == nir_instr_type_phi ? vn->moves : g2_idvs_may_move(vn, instr)))
      BITSET_SET(vn->fixed, def->index);
   if (!free && !vn->stays && !BITSET_TEST(vn->fixed, def->index) &&
       !g2_idvs_folds_into_reader(def))
      g2_vn_offer(vn, def);
}

static struct g2_vn_loop *
g2_vn_loop(struct g2_vn *vn, nir_loop *loop)
{
   const unsigned preds = nir_block_num_preds(nir_loop_first_block(loop));
   unsigned jumps = 0;

   if (nir_loop_has_continue_construct(loop) || preds > 2)
      return NULL;
   nir_foreach_block_in_cf_node(block, &loop->cf_node) {
      nir_loop *in = nir_block_get_following_loop(block);
      if (nir_block_ends_in_jump(block)) {
         jumps++;
         if (nir_instr_as_jump(nir_block_last_instr(block))->type != nir_jump_break)
            return NULL;
      }
      if (preds > 1 && in && nir_block_num_preds(nir_loop_first_block(in)) > 1)
         return NULL;
   }
   if (jumps > G2_VN_MAX_BREAKS)
      return NULL;

   struct g2_vn_loop *l = rzalloc(vn->mem_ctx, struct g2_vn_loop);
   l->loop = loop;
   l->repeats = preds > 1;
   return l;
}

/* Phis taken for the same have to get the same for the next round, and what else has been said about
 * them has to be true for that too. */
static bool
g2_vn_phis_agree(struct g2_vn *vn, const struct g2_vn_loop *a, const struct g2_vn_loop *b)
{
   for (unsigned i = 0; i < a->num_phis; i++) {
      const uint32_t number = a->phis[i].number, back = a->phis[i].back;
      const struct g2_vn_value *value = g2_vn_value(vn, number);
      if (value->const_bits ? back != number
                            : (value->bool_bits && !g2_vn_is_bool(vn, back)) ||
                                 (!value->inexact && g2_vn_value(vn, back)->inexact))
         return false;
      for (unsigned j = 0; j < b->num_phis; j++) {
         if (a->phis[i].number == b->phis[j].number && a->phis[i].back != b->phis[j].back)
            return false;
      }
   }
   return true;
}

/* Whether the varyings find everything they read from inside or right behind a loop */
static bool
g2_vn_loop_is_taken(struct g2_vn *vn, struct g2_vn_loop *l)
{
   nir_foreach_block_in_cf_node(block, &l->loop->cf_node) {
      nir_foreach_instr(instr, block) {
         nir_def *def = nir_instr_def(instr);
         if (def && !g2_vn_taken(vn, def) && g2_idvs_used_outside(def, &l->loop->cf_node))
            return false;
      }
   }
   vn->last = l;
   vn->inexact = false;
   nir_foreach_phi(phi, nir_cf_node_as_block(nir_cf_node_next(&l->loop->cf_node))) {
      if (!nir_def_is_unused(&phi->def) && !g2_vn_find(vn, g2_vn_phi(vn, phi)))
         return false;
   }
   return true;
}

/* Goes through a loop that repeats, taking it for the one of the position copy, `like`, or as it is.
 *
 * What a phi is in each round depends on the other phis. At first all that start with the same value
 * count as equal, and as constant if that is one. Then those are told apart that get something else
 * for the next round, and so on. If in the end equal ones get equal values, they are equal in every
 * round by induction, and so is all that is computed from them. When the loops are also left by the
 * same breaks under the same conditions, they end in the same round, with the same values. */
#define G2_VN_ROUNDS 3
static bool
g2_vn_walk_repeating(struct g2_vn *vn, struct g2_vn_loop *l, const struct g2_vn_loop *like)
{
   nir_block *first = nir_loop_first_block(l->loop), *last = nir_loop_last_block(l->loop);
   const struct g2_vn_path *path = vn->path;
   const unsigned size = vn->replace.size;

   vn->loop = l;
   vn->path = like->inside;
   for (unsigned round = 0; round < G2_VN_ROUNDS; round++) {
      unsigned n = 0;
      vn->trial = round < G2_VN_ROUNDS - 1;
      l->num_breaks = 0;
      nir_foreach_phi(phi, first) {
         uint32_t number = l->phis[n].number, next = l->phis[n].back;
         if (!round) {
            nir_foreach_phi_src(src, phi) {
               if (src->pred != last)
                  number = next = g2_vn_def(vn, src->src.ssa, 0);
            }
         }

         /* What starts as a constant may stay that. */
         const bool is_const = g2_vn_value(vn, number)->const_bits;
         if (!is_const || next != number) {
            const uint8_t bool_bits =
               g2_vn_is_bool(vn, number) ? g2_vn_bool_bits(vn, next) : 0;
            const bool inexact =
               g2_vn_value(vn, number)->inexact || g2_vn_value(vn, next)->inexact;
            if (!round || is_const) {
               g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_HEADER, phi->def.bit_size));
               g2_vn_add(vn, like->inside->id);
               g2_vn_add(vn, number);
               number = g2_vn_end(vn);
            }
            if (round) {
               g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_HEADER, phi->def.bit_size));
               g2_vn_add(vn, number);
               g2_vn_add(vn, next);
               number = g2_vn_end(vn);
            }
            g2_vn_value(vn, number)->bool_bits = bool_bits;
            g2_vn_value(vn, number)->inexact = inexact;
         }
         l->phis[n++].number = number;
      }
      n = 0;
      nir_foreach_phi(phi, first)
         vn->numbers[vn->first[phi->def.index]] = l->phis[n++].number;
      g2_vn_walk(vn, &l->loop->body);
      n = 0;
      nir_foreach_phi(phi, first)
         l->phis[n++].back = g2_vn_def(vn, nir_phi_get_src_from_block(phi, last)->src.ssa, 0);
   }
   vn->path = path;

   bool same = g2_vn_phis_agree(vn, l, l) && g2_vn_phis_agree(vn, l, like) &&
               l->num_breaks == like->num_breaks;
   for (unsigned i = 0; same && i < l->num_breaks; i++)
      same = l->breaks[i].path == like->breaks[i].path;
   if (same && l != like)
      same = g2_vn_loop_is_taken(vn, l);
   if (!same)
      vn->replace.size = size;
   return same;
}

static void
g2_vn_walk_loop(struct g2_vn *vn, nir_loop *loop)
{
   const struct g2_vn_path *path = vn->path;
   struct g2_vn_loop *around = vn->loop, *l = g2_vn_loop(vn, loop);
   bool known = false, scalar = true;

   if (l && l->repeats) {
      nir_foreach_phi(phi, nir_loop_first_block(loop)) {
         l->num_phis++;
         scalar &= phi->def.num_components == 1;
      }
      l = scalar ? l : NULL;
   }
   if (l && l->repeats) {
      l->outside = path;
      l->phis = rzalloc_size(vn->mem_ctx, l->num_phis * sizeof(*l->phis));
      if (vn->from_vary) {
         vn->same = loop;
         util_dynarray_foreach(&vn->loops, struct g2_vn_loop *, like) {
            known = g2_vn_reaches(vn, (*like)->outside, path) && g2_vn_walk_repeating(vn, l, *like);
            if (known)
               break;
         }
         vn->same = NULL;
      } else {
         l->inside = g2_vn_path(vn, g2_vn_fresh(vn));
         known = g2_vn_walk_repeating(vn, l, l);
         if (known && !vn->stays)
            util_dynarray_append(&vn->loops, l);
      }
   } else if (l) {
      known = true;
      vn->loop = l;
      g2_vn_walk(vn, &loop->body);
   }
   if (!known) {
      vn->loop = l = NULL;
      vn->path = g2_vn_path(vn, g2_vn_fresh(vn));
      g2_vn_walk(vn, &loop->body);
      vn->path = path;
   }
   vn->last = l;
   vn->loop = around;
}

static void
g2_vn_walk_node(struct g2_vn *vn, nir_cf_node *node)
{
   const struct g2_vn_path *path = vn->path;
   const bool top = vn->from_pos && node->parent == &vn->pos->cf_node;

   if (node->type == nir_cf_node_block) {
      nir_foreach_instr(instr, nir_cf_node_as_block(node))
         g2_vn_walk_instr(vn, instr, top);
      return;
   }

   if (top) {
      vn->moves = g2_idvs_node_may_move(vn, node) && !_mesa_set_search(vn->between, node);
      vn->stays = !vn->moves;
   }
   if (node->type == nir_cf_node_if) {
      nir_if *nif = nir_cf_node_as_if(node);
      const uint32_t cond =
         g2_vn_exact(vn, nir_get_scalar(nif->condition.ssa, 0), G2_VN_DEPTH);

      /* Values from inside an if are taken only under the very same conditions. */
      for (unsigned side = 0; side < 2; side++) {
         vn->path = g2_vn_path(vn, g2_vn_fact(vn, cond, side));
         g2_vn_walk(vn, side ? &nif->else_list : &nif->then_list);
         vn->path = path;
      }
   } else {
      g2_vn_walk_loop(vn, nir_cf_node_as_loop(node));
   }
   if (top)
      vn->stays = false;
}

static void
g2_vn_walk(struct g2_vn *vn, struct exec_list *list)
{
   const struct g2_vn_path *path = vn->path;

   foreach_list_typed(nir_cf_node, node, node, list) {
      const unsigned breaks = vn->loop ? vn->loop->num_breaks : 0;
      g2_vn_walk_node(vn, node);

      /* What follows is behind these breaks. */
      if (vn->loop && vn->loop->num_breaks != breaks) {
         g2_vn_begin(vn, G2_VN_TAG(G2_VN_KEY_PATH, 2));
         for (unsigned i = breaks; i < vn->loop->num_breaks; i++)
            g2_vn_add(vn, vn->loop->breaks[i].path);
         vn->path = g2_vn_path(vn, g2_vn_end(vn));
      }
   }
   vn->path = path;
}

static void
g2_vn_replace(const struct g2_vn_replacement *r)
{
   nir_def *full = NULL;

   nir_foreach_use_including_if_safe(src, r->def) {
      if (r->loop && !g2_idvs_reads_outside(src, &r->loop->cf_node))
         continue;
      if (!nir_src_is_if(src) && nir_src_use_instr(src)->type == nir_instr_type_alu) {
         nir_alu_instr *alu = nir_instr_as_alu(nir_src_use_instr(src));
         nir_alu_src *alu_src = container_of(src, nir_alu_src, src);
         const unsigned comps = nir_ssa_alu_instr_src_components(alu, alu_src - alu->src);
         nir_def *from = r->from[alu_src->swizzle[0]].def;
         bool direct = true;
         for (unsigned c = 0; c < comps; c++) {
            const unsigned swz = alu_src->swizzle[c];
            direct &= r->from[swz].def == from && !((r->neg | r->opposite) & BITFIELD_BIT(swz));
         }
         if (direct) {
            for (unsigned c = 0; c < comps; c++)
               alu_src->swizzle[c] = r->from[alu_src->swizzle[c]].comp;
            nir_src_rewrite(src, from);
            continue;
         }
      }

      if (!full) {
         nir_def *chans[NIR_MAX_VEC_COMPONENTS];
         nir_builder b = nir_builder_at(r->loop ? nir_after_cf_node_and_phis(&r->loop->cf_node)
                                                : nir_after_instr_and_phis(nir_def_instr(r->def)));
         const unsigned comps = r->def->num_components;
         bool same = !r->neg && !r->opposite && r->from[0].def &&
                     r->from[0].def->num_components == comps;
         for (unsigned c = 0; c < comps; c++)
            same &= r->from[c].def == r->from[0].def && r->from[c].comp == c;
         if (same) {
            full = r->from[0].def;
         } else {
            for (unsigned c = 0; c < comps; c++) {
               chans[c] = r->from[c].def ? nir_channel(&b, r->from[c].def, r->from[c].comp)
                                         : nir_undef(&b, 1, r->def->bit_size);
               if (r->neg & BITFIELD_BIT(c))
                  chans[c] = nir_fneg(&b, chans[c]);
               if (r->opposite & BITFIELD_BIT(c))
                  chans[c] = nir_inot(&b, chans[c]);
            }
            full = nir_vec(&b, chans, comps);
         }
      }
      nir_src_rewrite(src, full);
   }
}

/* What has to move in front of the position copy: instructions of its top level and whole ifs and
 * loops, those with the phis that follow */
struct g2_idvs_moves {
   nir_if *pos;
   struct set *set;
   struct util_dynarray work;
};

static bool g2_idvs_move_src(nir_src *src, void *moves);

static void
g2_idvs_move_def(nir_def *def, struct g2_idvs_moves *moves)
{
   nir_instr *instr = nir_def_instr(def);
   nir_cf_node *node = &instr->block->cf_node;

   while (node->parent != &moves->pos->cf_node) {
      if (node->parent->type == nir_cf_node_function)
         return;
      node = node->parent;
   }
   if (node->type == nir_cf_node_block && instr->type == nir_instr_type_phi)
      node = nir_cf_node_prev(node);

   const void *unit = node->type == nir_cf_node_block ? (void *)instr : (void *)node;
   bool found;
   _mesa_set_search_or_add(moves->set, unit, &found);
   if (found)
      return;
   if (node->type == nir_cf_node_block) {
      util_dynarray_append(&moves->work, instr);
      return;
   }

   nir_foreach_block_in_cf_node(block, node) {
      nir_foreach_instr(inner, block)
         util_dynarray_append(&moves->work, inner);
      nir_if *nif = nir_block_get_following_if(block);
      if (nif)
         g2_idvs_move_def(nif->condition.ssa, moves);
   }
   if (node->type == nir_cf_node_if)
      g2_idvs_move_def(nir_cf_node_as_if(node)->condition.ssa, moves);
   nir_foreach_phi(phi, nir_cf_node_as_block(nir_cf_node_next(node)))
      util_dynarray_append(&moves->work, &phi->instr);
}

static bool
g2_idvs_move_src(nir_src *src, void *moves)
{
   g2_idvs_move_def(src->ssa, moves);
   return true;
}

/* The test of the output mask goes behind what moved, for the register it takes. */
static bool
g2_idvs_move_test(nir_src *src, void *data)
{
   nir_if *pos = data;
   nir_instr *instr = nir_def_instr(src->ssa);

   if (instr->type != nir_instr_type_load_const) {
      nir_foreach_src(instr, g2_idvs_move_test, pos);
      nir_instr_move(nir_before_cf_node(&pos->cf_node), instr);
   }
   return true;
}

static void
g2_idvs_move_used(nir_function_impl *impl, nir_if *pos)
{
   void *mem_ctx = ralloc_context(NULL);
   struct g2_idvs_moves moves = {.pos = pos, .set = _mesa_pointer_set_create(mem_ctx)};
   util_dynarray_init(&moves.work, mem_ctx);

   nir_foreach_block_in_cf_node(block, &pos->cf_node) {
      nir_foreach_instr(instr, block) {
         nir_def *def = nir_instr_def(instr);
         if (!def)
            continue;
         if (g2_idvs_used_outside(def, &pos->cf_node))
            g2_idvs_move_def(def, &moves);
      }
   }
   while (util_dynarray_contains(&moves.work, nir_instr *))
      nir_foreach_src(util_dynarray_pop(&moves.work, nir_instr *), g2_idvs_move_src, &moves);

   struct util_dynarray nodes, instrs;
   util_dynarray_init(&nodes, mem_ctx);
   util_dynarray_init(&instrs, mem_ctx);
   foreach_list_typed(nir_cf_node, node, node, &pos->then_list) {
      if (node->type != nir_cf_node_block) {
         if (_mesa_set_search(moves.set, node)) {
            nir_instr *none = NULL;
            util_dynarray_append(&nodes, node);
            util_dynarray_append(&instrs, none);
         }
         continue;
      }
      nir_foreach_instr(instr, nir_cf_node_as_block(node)) {
         if (_mesa_set_search(moves.set, instr))
            util_dynarray_append(&instrs, instr);
      }
   }

   unsigned next = 0;
   util_dynarray_foreach(&instrs, nir_instr *, instr) {
      nir_cursor in_front = nir_before_cf_node(&pos->cf_node);
      if (*instr) {
         nir_instr_move(in_front, *instr);
         continue;
      }
      nir_cf_node *node = *util_dynarray_element(&nodes, nir_cf_node *, next++);
      nir_cf_list list;
      nir_cf_extract(&list, nir_before_cf_node(node), nir_after_cf_node_and_phis(node));
      nir_cf_reinsert(&list, nir_before_cf_node(&pos->cf_node));
   }
   ralloc_free(mem_ctx);
   g2_idvs_move_test(&pos->condition, pos);
}

/* Take out the ifs and loops of the varyings that nothing needs any more. */
static bool
g2_idvs_drop_dead(struct exec_list *list)
{
   bool progress = false;

   for (nir_cf_node *node = exec_node_data_head(nir_cf_node, list, node); node;
        node = nir_cf_node_next(node)) {
      if (node->type == nir_cf_node_block)
         continue;

      bool dead = nir_block_first_instr(nir_cf_node_as_block(nir_cf_node_next(node))) == NULL ||
                  nir_block_first_instr(nir_cf_node_as_block(nir_cf_node_next(node)))->type !=
                     nir_instr_type_phi;
      if (node->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node);
         progress |= g2_idvs_drop_dead(&nif->then_list);
         progress |= g2_idvs_drop_dead(&nif->else_list);
         dead &= nir_cf_list_is_empty_block(&nif->then_list) &&
                 nir_cf_list_is_empty_block(&nif->else_list);
      } else {
         progress |= g2_idvs_drop_dead(&nir_cf_node_as_loop(node)->body);
         nir_foreach_block_in_cf_node(block, node) {
            nir_foreach_instr(instr, block) {
               nir_def *def = nir_instr_def(instr);
               dead &= !g2_idvs_has_side_effect(instr) && !(def && g2_idvs_used_outside(def, node));
            }
         }
      }
      if (dead) {
         nir_cf_node *before = nir_cf_node_prev(node);
         nir_cf_node_remove(node);
         node = before;
         progress = true;
      }
   }
   return progress;
}

/* A conversion to 16 bits or a minimum may already read a value from in front of the copies that the
 * varyings read as well. Taking that reader away would let the back end fold it. */
static bool
g2_idvs_common_folds(nir_function_impl *impl, nir_if *pos)
{
   foreach_list_typed(nir_cf_node, node, node, &impl->body) {
      if (node == &pos->cf_node)
         return false;
      nir_foreach_block_in_cf_node(block, node) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu && nir_instr_as_alu(instr)->def.bit_size == 32 &&
                nir_alu_type_get_base_type(
                   nir_op_infos[nir_instr_as_alu(instr)->op].output_type) == nir_type_float)
               return true;
         }
      }
   }
   return true;
}

/* How many registers hold values for the varyings while the position is computed */
static unsigned
g2_idvs_held(nir_function_impl *impl, nir_if *vary)
{
   unsigned held = 0;

   foreach_list_typed(nir_cf_node, node, node, &impl->body) {
      if (node == &vary->cf_node)
         break;
      nir_foreach_block_in_cf_node(block, node) {
         nir_foreach_instr(instr, block) {
            nir_def *def = nir_instr_def(instr);
            bool read = false;
            if (!def || g2_vn_is_free(instr))
               continue;
            nir_foreach_use_including_if(src, def)
               read |= !g2_idvs_reads_outside(src, &vary->cf_node);
            if (read)
               held += DIV_ROUND_UP(
                  util_bitcount(nir_def_components_read(def)) * def->bit_size, 32);
         }
      }
   }
   return held;
}

/* Whether a result follows this source without a jump, so that a rounding error stays one */
static bool
g2_idvs_is_smooth(nir_alu_instr *alu, unsigned src)
{
   switch (alu->op) {
   case nir_op_fneg:
   case nir_op_fabs:
   case nir_op_fsat:
   case nir_op_fsat_signed:
   case nir_op_fclamp_pos:
   case nir_op_fadd:
   case nir_op_fmul:
   case nir_op_ffma:
   case nir_op_fmin:
   case nir_op_fmax:
      return true;
   case nir_op_bcsel_pan:
      return src > 0;
   default:
      return nir_op_is_vec_or_mov(alu->op);
   }
}

/* What the varyings read, back to where it comes from */
struct g2_idvs_read {
   nir_def *def;
   bool jumps; /* something on the way jumps, see g2_idvs_is_smooth() */
};

struct g2_idvs_slice {
   BITSET_WORD *seen; /* two bits for each def, the second one with `jumps` */
   bool jumps;
   struct util_dynarray work;
};

static bool
g2_idvs_slice_src(nir_src *src, void *data)
{
   struct g2_idvs_slice *s = data;
   const struct g2_idvs_read read = {src->ssa, s->jumps};
   const unsigned i = read.def->index * 2 + read.jumps;

   if (!BITSET_TEST(s->seen, i))
      util_dynarray_append(&s->work, read);
   BITSET_SET(s->seen, i);
   return true;
}

static void
g2_idvs_slice_instr(struct g2_idvs_slice *s, nir_instr *instr, bool jumps)
{
   if (instr->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(instr);
      for (unsigned i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
         s->jumps = jumps || !g2_idvs_is_smooth(alu, i);
         g2_idvs_slice_src(&alu->src[i].src, s);
      }
      return;
   }
   s->jumps = jumps || instr->type == nir_instr_type_tex;
   nir_foreach_src(instr, g2_idvs_slice_src, s);
   if (instr->type != nir_instr_type_phi)
      return;

   /* The if in front of a phi selects its value, or what ends the loop does. */
   nir_cf_node *node = nir_cf_node_prev(&instr->block->cf_node);
   node = node ? node : instr->block->cf_node.parent;
   s->jumps = true;
   if (node->type == nir_cf_node_if) {
      g2_idvs_slice_src(&nir_cf_node_as_if(node)->condition, s);
      return;
   }
   nir_foreach_block_in_cf_node(block, node) {
      nir_if *nif = nir_block_get_following_if(block);
      if (nif)
         g2_idvs_slice_src(&nif->condition, s);
   }
}

/* Whether a condition of the varyings and one behind a value they have taken hang on the same sum or
 * product, computed once in each copy. Rounded differently, the two could contradict each other: the
 * varyings would get one value from each side of a branch. The same goes for all else that jumps. */
static bool
g2_idvs_rounds_twice(struct g2_vn *vn, nir_function_impl *impl, nir_if *vary, unsigned num_defs)
{
   const unsigned num_values = util_dynarray_num_elements(&vn->values, struct g2_vn_value);
   struct g2_idvs_slice s = {
      .seen = rzalloc_array(vn->mem_ctx, BITSET_WORD, BITSET_WORDS(impl->ssa_alloc * 2)),
   };
   BITSET_WORD *rounded[2]; /* numbers from outside, and of the varyings */
   for (unsigned i = 0; i < 2; i++)
      rounded[i] = rzalloc_array(vn->mem_ctx, BITSET_WORD, BITSET_WORDS(num_values));
   util_dynarray_init(&s.work, vn->mem_ctx);

   nir_foreach_block_in_cf_node(block, &vary->cf_node) {
      nir_foreach_instr(instr, block)
         g2_idvs_slice_instr(&s, instr, false);
      nir_if *nif = nir_block_get_following_if(block);
      s.jumps = true;
      if (nif)
         g2_idvs_slice_src(&nif->condition, &s);
   }

   bool twice = false;
   while (util_dynarray_contains(&s.work, struct g2_idvs_read)) {
      const struct g2_idvs_read read = util_dynarray_pop(&s.work, struct g2_idvs_read);
      nir_instr *instr = nir_def_instr(read.def);
      g2_idvs_slice_instr(&s, instr, read.jumps);

      /* Everything else gives the same result for the same sources. */
      const nir_op op =
         instr->type == nir_instr_type_alu ? nir_instr_as_alu(instr)->op : nir_op_mov;
      if (!read.jumps || read.def->index >= num_defs ||
          (op != nir_op_fadd && op != nir_op_fmul && op != nir_op_ffma && !g2_idvs_is_f2f16(op)))
         continue;
      const bool own = g2_idvs_is_inside(instr->block, &vary->cf_node);
      for (unsigned c = 0; c < read.def->num_components; c++) {
         const uint32_t number = vn->numbers[vn->first[read.def->index] + c];
         if (g2_vn_value(vn, number)->inexact) {
            twice |= BITSET_TEST(rounded[!own], number >> 1);
            BITSET_SET(rounded[own], number >> 1);
         }
      }
   }
   return twice;
}

/* `held` tells what it costs, see g2_idvs_held(). UINT_MAX if the varyings must not share after all. */
bool
g2_idvs_share(nir_shader *nir, unsigned *held)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_if *ifs[VA_SHADER_OUTPUT_COUNT];

   if (!g2_idvs_find_ifs(nir, ifs))
      return nir_no_progress(impl);
   nir_if *pos = ifs[VA_SHADER_OUTPUT_POSITION], *vary = ifs[VA_SHADER_OUTPUT_VARY];
   if (g2_idvs_common_folds(impl, pos))
      return nir_no_progress(impl);

   nir_index_ssa_defs(impl);
   const unsigned num_defs = impl->ssa_alloc;
   struct g2_vn vn = {.mem_ctx = ralloc_context(NULL), .pos = pos};
   vn.table = _mesa_hash_table_create(vn.mem_ctx, g2_vn_key_hash, g2_vn_key_equal);
   vn.first = rzalloc_array(vn.mem_ctx, unsigned, impl->ssa_alloc);
   vn.fixed = rzalloc_array(vn.mem_ctx, BITSET_WORD, BITSET_WORDS(impl->ssa_alloc));
   vn.taken = rzalloc_array(vn.mem_ctx, unsigned, impl->ssa_alloc);
   vn.between = g2_idvs_find_between(vn.mem_ctx, pos);
   util_dynarray_init(&vn.values, vn.mem_ctx);
   util_dynarray_init(&vn.replace, vn.mem_ctx);
   util_dynarray_init(&vn.loops, vn.mem_ctx);
   g2_vn_fresh(&vn); /* 0 is no number */
   unsigned count = 0;
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         nir_def *def = nir_instr_def(instr);
         if (def) {
            vn.first[def->index] = count;
            count += def->num_components;
         }
      }
   }
   vn.numbers = ralloc_array(vn.mem_ctx, uint32_t, count);

   foreach_list_typed(nir_cf_node, node, node, &impl->body) {
      nir_if *attrib = ifs[VA_SHADER_OUTPUT_ATTRIB];
      if (attrib && node == &attrib->cf_node)
         continue;
      vn.from_pos = node == &pos->cf_node;
      vn.from_vary = node == &vary->cf_node;
      if (vn.from_pos || vn.from_vary)
         g2_vn_walk(&vn, &nir_cf_node_as_if(node)->then_list);
      else
         g2_vn_walk_node(&vn, node);
   }

   const bool progress = util_dynarray_num_elements(&vn.replace, struct g2_vn_replacement);
   util_dynarray_foreach(&vn.replace, struct g2_vn_replacement, r)
      g2_vn_replace(r);
   if (!progress) {
      ralloc_free(vn.mem_ctx);
      return nir_no_progress(impl);
   }

   /* No pass that repairs the SSA form may run before the values are in place: it would put undefined
    * phis between the copies. */
   nir_progress(true, impl, nir_metadata_control_flow);
   do {
      nir_opt_dce(nir);
   } while (g2_idvs_drop_dead(&vary->then_list));
   const bool twice = g2_idvs_rounds_twice(&vn, impl, vary, num_defs);
   ralloc_free(vn.mem_ctx);
   g2_idvs_move_used(impl, pos);
   nir_progress(true, impl, nir_metadata_none);

   /* A value from inside an if gets to the same side of the same if among the varyings through phis
    * that are undefined on the other side. */
   nir_repair_ssa_impl(impl);
   nir_lower_undef_to_zero(nir, NULL);
   *held = twice ? UINT_MAX : g2_idvs_held(impl, vary);
   return true;
}

/* What it takes to compute a value once more, 0 if that is out of the question */
static unsigned
g2_idvs_cost(nir_instr *instr)
{
   if (instr->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(instr);

      /* The second one may round differently, see g2_idvs_rounds_twice(). */
      if (g2_idvs_is_f2f16(alu->op))
         return 0;

      switch (alu->op) {
      case nir_op_frcp:
      case nir_op_frsq:
      case nir_op_fsqrt:
      case nir_op_fdiv:
         return 4 * alu->def.num_components;
      case nir_op_fsin:
      case nir_op_fcos:
      case nir_op_fexp2:
      case nir_op_flog2:
      case nir_op_fpow:
         return 12 * alu->def.num_components;
      default:
         return alu->def.num_components;
      }
   }

   if (instr->type == nir_instr_type_intrinsic) {
      nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

      if (intr->intrinsic == nir_intrinsic_load_ubo ||
          (intr->intrinsic == nir_intrinsic_load_ssbo && nir_intrinsic_can_reorder(intr)))
         return 8;
   }
   return 0;
}

struct g2_idvs_group {
   int gain;
   unsigned cost;
};

static bool
g2_idvs_better(const struct g2_idvs_group *a, const struct g2_idvs_group *b)
{
   return a->gain > 0 &&
          (b->gain <= 0 || a->gain * (int)b->cost > b->gain * (int)a->cost ||
           (a->gain * (int)b->cost == b->gain * (int)a->cost && a->cost < b->cost));
}

/* PAN_G2_IDVS_MERGE: the values that only the varyings take from the common part stay in registers
 * while the position is computed. Computes the cheapest of them once more among the varyings,
 * from other values that are there or from one that replaces several, until about `save`
 * registers are free. No value gets a second reader that the back end folds into the one it has. */
bool
g2_idvs_recompute(nir_shader *nir, unsigned save)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_if *ifs[VA_SHADER_OUTPUT_COUNT];

   if (!g2_idvs_find_ifs(nir, ifs))
      return nir_no_progress(impl);
   nir_block *vary = nir_if_first_then_block(ifs[VA_SHADER_OUTPUT_VARY]);

   nir_index_blocks(impl);
   nir_index_ssa_defs(impl);
   const unsigned pos_start = nir_if_first_then_block(ifs[VA_SHADER_OUTPUT_POSITION])->index;
   const unsigned vary_start = vary->index;
   const unsigned num_defs = impl->ssa_alloc;
   void *mem_ctx = ralloc_context(NULL);
   BITSET_WORD *to_vary = rzalloc_array(mem_ctx, BITSET_WORD, BITSET_WORDS(num_defs));
   BITSET_WORD *to_pos = rzalloc_array(mem_ctx, BITSET_WORD, BITSET_WORDS(num_defs));
   BITSET_WORD *again = rzalloc_array(mem_ctx, BITSET_WORD, BITSET_WORDS(num_defs));
   nir_def **clones = rzalloc_array(mem_ctx, nir_def *, num_defs);
   /* Candidates by the one value the varyings would have to take instead, num_defs: none */
   struct g2_idvs_group *groups = ralloc_array(mem_ctx, struct g2_idvs_group, num_defs + 1);
   unsigned *missing = ralloc_array(mem_ctx, unsigned, num_defs);
   struct util_dynarray defs;
   util_dynarray_init(&defs, mem_ctx);

   foreach_list_typed(nir_cf_node, node, node, &impl->body) {
      if (node->type != nir_cf_node_block || nir_cf_node_as_block(node)->index >= pos_start)
         continue;
      nir_foreach_instr(instr, nir_cf_node_as_block(node)) {
         nir_def *def = nir_instr_def(instr);
         if (!def)
            continue;
         nir_foreach_use_including_if(src, def) {
            const unsigned use = nir_src_get_block(src)->index;
            if (use >= pos_start)
               BITSET_SET(use >= vary_start ? to_vary : to_pos, def->index);
         }
         util_dynarray_append(&defs, def);
      }
   }

   bool progress = false;
   for (int saved = 0; saved < (int)save;) {
      nir_def *single = NULL;
      memset(groups, 0, sizeof(*groups) * (num_defs + 1));

      util_dynarray_foreach(&defs, nir_def *, it) {
         nir_def *def = *it;
         nir_instr *instr = nir_def_instr(def);
         const unsigned cost = g2_idvs_cost(instr);

         missing[def->index] = UINT32_MAX;
         if (!cost || !BITSET_TEST(to_vary, def->index) || BITSET_TEST(to_pos, def->index))
            continue;

         nir_def *lacks = NULL;
         bool possible = true;
         const bool alu = instr->type == nir_instr_type_alu;
         const unsigned num_srcs =
            alu ? nir_op_infos[nir_instr_as_alu(instr)->op].num_inputs
                : nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic].num_srcs;
         for (unsigned i = 0; i < num_srcs; i++) {
            nir_def *src = alu ? nir_instr_as_alu(instr)->src[i].src.ssa
                               : nir_instr_as_intrinsic(instr)->src[i].ssa;
            nir_instr *from = nir_def_instr(src);
            /* Constants and FAU words take no register */
            if (from->type == nir_instr_type_load_const || from->type == nir_instr_type_undef ||
                (from->type == nir_instr_type_intrinsic &&
                 nir_instr_as_intrinsic(from)->intrinsic == nir_intrinsic_load_push_constant) ||
                BITSET_TEST(to_vary, src->index) || BITSET_TEST(again, src->index) ||
                src == lacks)
               continue;
            possible &= !lacks;
            lacks = src;
         }
         if (!possible || (lacks && g2_idvs_folds_into_reader(lacks)))
            continue;

         const int width = def->num_components * DIV_ROUND_UP(def->bit_size, 32);
         if (lacks) {
            struct g2_idvs_group *g = &groups[lacks->index];
            if (!g->cost)
               g->gain = -(int)(lacks->num_components * DIV_ROUND_UP(lacks->bit_size, 32));
            g->gain += width;
            g->cost += cost;
            missing[def->index] = lacks->index;
         } else {
            const struct g2_idvs_group g = {width, cost};
            if (g2_idvs_better(&g, &groups[num_defs])) {
               groups[num_defs] = g;
               single = def;
            }
         }
      }

      unsigned best = num_defs;
      for (unsigned i = 0; i < num_defs; i++) {
         if (g2_idvs_better(&groups[i], &groups[best]))
            best = i;
      }
      if (groups[best].gain <= 0)
         break;

      util_dynarray_foreach(&defs, nir_def *, it) {
         if (best == num_defs ? *it == single : missing[(*it)->index] == best) {
            BITSET_SET(again, (*it)->index);
            BITSET_CLEAR(to_vary, (*it)->index);
         }
      }
      if (best != num_defs)
         BITSET_SET(to_vary, best);
      saved += groups[best].gain;
      progress = true;
   }

   if (progress) {
      nir_cursor cursor = nir_before_block(vary);

      util_dynarray_foreach(&defs, nir_def *, it) {
         if (!BITSET_TEST(again, (*it)->index))
            continue;
         nir_instr *instr = nir_def_instr(*it), *clone = nir_instr_clone(nir, instr);
         nir_instr_insert(cursor, clone);
         cursor = nir_after_instr(clone);
         clones[(*it)->index] = nir_instr_def(clone);
      }
      /* The clones read each other through this too */
      util_dynarray_foreach(&defs, nir_def *, it) {
         if (!clones[(*it)->index])
            continue;
         nir_foreach_use_including_if_safe(src, *it) {
            if (nir_src_get_block(src)->index >= vary_start)
               nir_src_rewrite(src, clones[(*it)->index]);
         }
      }
   }

   ralloc_free(mem_ctx);
   return nir_progress(progress, impl, nir_metadata_control_flow);
}
