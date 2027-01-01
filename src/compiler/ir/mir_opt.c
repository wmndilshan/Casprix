/*
 * Casprix Compiler — MIR Optimization Passes Implementation
 *
 * This file implements the core optimization pipeline for the MIR.
 * All passes operate on the SSA-form MIR in-place.
 *
 * Pass ordering rationale:
 *   - Constant folding first: creates dead code.
 *   - Copy propagation: simplifies value chains.
 *   - DCE: removes instructions with unused results.
 *   - Strength reduction: replaces expensive ops (mul→shl, div→shr).
 *   - CFG simplification: merges blocks, removes unreachable code.
 *   - ARC elision: removes redundant retain/release pairs.
 *
 * Fixed-point iteration: the pipeline repeats until no pass makes changes.
 * Typical convergence: 2-3 iterations for well-structured code.
 */

#include "mir_opt.h"
#include "integer_semantics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

/* ================================================================
 * Helper: the instruction that defines each value
 * ================================================================ */

typedef struct {
    MirInst** defs;     /* by value */
    uint32_t  count;
} DefTable;

/* A pass may change the instructions in the table, but not remove them. */
static DefTable build_defs(MirFunction* func) {
    DefTable table;
    table.count = func->next_value_id + 1;
    table.defs = (MirInst**)calloc(table.count, sizeof(*table.defs));
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block)
        for (MirInst* inst = bb->first; inst; inst = inst->next)
            if (inst->result != MIR_VALUE_NONE) table.defs[inst->result] = inst;
    return table;
}

static MirInst* find_def(const DefTable* table, MirValueId value) {
    return value < table->count ? table->defs[value] : NULL;
}

/* ================================================================
 * Helper: replace all uses of values
 *
 * Replacements are recorded first and applied to the whole function in one
 * walk. Until then an instruction has to be brought up to date before a pass
 * looks at its operands.
 * ================================================================ */

typedef struct {
    MirValueId* now;    /* by value; itself unless replaced */
    uint32_t    count;
    bool        any;
} Replacements;

static Replacements begin_replacing(MirFunction* func) {
    Replacements r;
    r.count = func->next_value_id + 1;
    r.now = (MirValueId*)malloc(r.count * sizeof(*r.now));
    r.any = false;
    for (uint32_t i = 0; i < r.count; i++) r.now[i] = i;
    return r;
}

static MirValueId replacement_of(Replacements* r, MirValueId value) {
    MirValueId root = value;
    if (value >= r->count) return value;
    while (r->now[root] != root) root = r->now[root];
    while (r->now[value] != root) {
        MirValueId next = r->now[value];
        r->now[value] = root;
        value = next;
    }
    return root;
}

static void replace_uses(Replacements* r, MirValueId old_val, MirValueId new_val) {
    new_val = replacement_of(r, new_val);
    if (new_val == old_val) return;
    r->now[old_val] = new_val;
    r->any = true;
}

static void update_operand(MirValueId* operand, void* data) {
    *operand = replacement_of((Replacements*)data, *operand);
}

static void finish_replacing(MirFunction* func, Replacements* r) {
    for (MirBlock* bb = r->any ? func->block_list : NULL; bb; bb = bb->next_block)
        for (MirInst* inst = bb->first; inst; inst = inst->next)
            mir_visit_operands(inst, update_operand, r);
    free(r->now);
}

/* ================================================================
 * Helper: remove instruction from its block
 * ================================================================ */

static void remove_inst(MirBlock* block, MirInst* inst) {
    if (inst->prev) inst->prev->next = inst->next;
    else block->first = inst->next;

    if (inst->next) inst->next->prev = inst->prev;
    else block->last = inst->prev;

    block->inst_count--;
}

/* ================================================================
 * Pass 1: Constant Folding (SCCP-lite)
 *
 * Evaluates arithmetic on constants at compile time.
 * Handles integer arithmetic, comparisons, and boolean logic.
 * ================================================================ */

int mir_pass_constant_fold(MirFunction* func) {
    int changes = 0;
    DefTable defs = build_defs(func);
    Replacements replaced = begin_replacing(func);

    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (replaced.any) mir_visit_operands(inst, update_operand, &replaced);
            /* Integer binary constant folding */
            if (inst->opcode >= MIR_ADD && inst->opcode <= MIR_MOD) {
                MirInst* lhs_def = find_def(&defs, inst->as.binary.lhs);
                MirInst* rhs_def = find_def(&defs, inst->as.binary.rhs);
                if (lhs_def && lhs_def->opcode == MIR_CONST_INT &&
                    rhs_def && rhs_def->opcode == MIR_CONST_INT) {
                    MirType* operand_type = mir_function_value_type(func, inst->as.binary.lhs);
                    unsigned width = (unsigned)mir_type_size(operand_type) * 8;
                    bool is_unsigned = mir_type_is_unsigned(operand_type);
                    uint64_t l = (uint64_t)lhs_def->as.imm_i64;
                    uint64_t r = (uint64_t)rhs_def->as.imm_i64;
                    uint64_t result = 0;
                    bool valid = cpx_int_width_valid(width);
                    if (valid) {
                        switch (inst->opcode) {
                            case MIR_ADD: result = cpx_int_add(l, r, width); break;
                            case MIR_SUB: result = cpx_int_sub(l, r, width); break;
                            case MIR_MUL: result = cpx_int_mul(l, r, width); break;
                            case MIR_DIV: case MIR_MOD: {
                                CpxIntResult folded = cpx_int_divmod(l, r, width, !is_unsigned,
                                    inst->opcode == MIR_MOD);
                                valid = folded.status == CPX_INT_OK;
                                result = folded.bits;
                                break;
                            }
                            default: valid = false; break;
                        }
                        result = cpx_int_normalize(result, width, !is_unsigned);
                    }
                    if (valid) {
                        inst->opcode = MIR_CONST_INT;
                        inst->as.imm_i64 = cpx_int_bits_to_i64(result);
                        changes++;
                    }
                }
            }

            if (inst->opcode == MIR_BAND || inst->opcode == MIR_BOR || inst->opcode == MIR_BXOR) {
                MirInst* lhs_def = find_def(&defs, inst->as.binary.lhs);
                MirInst* rhs_def = find_def(&defs, inst->as.binary.rhs);
                if (lhs_def && lhs_def->opcode == MIR_CONST_INT &&
                    rhs_def && rhs_def->opcode == MIR_CONST_INT) {
                    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
                    unsigned width = (unsigned)mir_type_size(type) * 8;
                    if (cpx_int_width_valid(width)) {
                        char op = inst->opcode == MIR_BAND ? '&' :
                                  inst->opcode == MIR_BOR ? '|' : '^';
                        uint64_t result = cpx_int_bitwise((uint64_t)lhs_def->as.imm_i64,
                            (uint64_t)rhs_def->as.imm_i64, width, op);
                        result = cpx_int_normalize(result, width, !mir_type_is_unsigned(type));
                        inst->opcode = MIR_CONST_INT;
                        inst->as.imm_i64 = cpx_int_bits_to_i64(result);
                        changes++;
                    }
                }
            }

            if (inst->opcode == MIR_NEG || inst->opcode == MIR_BNOT) {
                MirInst* operand_def = find_def(&defs, inst->as.unary.operand);
                if (operand_def && operand_def->opcode == MIR_CONST_INT) {
                    MirType* type = mir_function_value_type(func, inst->as.unary.operand);
                    unsigned width = (unsigned)mir_type_size(type) * 8;
                    if (cpx_int_width_valid(width)) {
                        uint64_t operand = (uint64_t)operand_def->as.imm_i64;
                        uint64_t result = inst->opcode == MIR_NEG
                            ? cpx_int_negate(operand, width)
                            : cpx_int_bitwise(operand, 0, width, '~');
                        result = cpx_int_normalize(result, width, !mir_type_is_unsigned(type));
                        inst->opcode = MIR_CONST_INT;
                        inst->as.imm_i64 = cpx_int_bits_to_i64(result);
                        changes++;
                    }
                }
            }

            /* Conversions between numeric types */
            if (inst->opcode == MIR_TRUNC || inst->opcode == MIR_ZEXT || inst->opcode == MIR_SEXT ||
                inst->opcode == MIR_CAST || inst->opcode == MIR_SITOFP || inst->opcode == MIR_FPTOSI) {
                MirInst* def = find_def(&defs, inst->as.unary.operand);
                MirType* from = mir_function_value_type(func, inst->as.unary.operand);
                MirType* to = inst->type;
                bool to_signed = !mir_type_is_unsigned(to);
                unsigned width = (unsigned)mir_type_size(to) * 8;
                bool from_int = def && def->opcode == MIR_CONST_INT && mir_type_is_integer(from);
                bool from_float = def && def->opcode == MIR_CONST_FLOAT;
                /* The constant of an f32 may still have the digits of the source. */
                double real = !from_float ? 0.0 : from && from->kind == MIR_TYPE_F32
                    ? (double)(float)def->as.imm_f64 : def->as.imm_f64;
                if ((from_int || from_float) && mir_type_is_integer(to) && cpx_int_width_valid(width)) {
                    /* sext and zext name the extension themselves. */
                    uint64_t bits = from_int ? cpx_int_normalize(cpx_int_i64_to_bits(def->as.imm_i64),
                                                   (unsigned)mir_type_size(from) * 8,
                                                   inst->opcode == MIR_SEXT ||
                                                   (inst->opcode != MIR_ZEXT && !mir_type_is_unsigned(from)))
                                             : cpx_int_from_double(real, width, to_signed);
                    inst->opcode = MIR_CONST_INT;
                    inst->as.imm_i64 = cpx_int_bits_to_i64(cpx_int_normalize(bits, width, to_signed));
                    changes++;
                } else if ((from_int || from_float) && mir_type_is_float(to)) {
                    bool single = to->kind == MIR_TYPE_F32;
                    double value = from_int
                        ? cpx_int_to_double(cpx_int_i64_to_bits(def->as.imm_i64),
                                            !mir_type_is_unsigned(from), single)
                        : single ? (double)(float)real : real;
                    inst->opcode = MIR_CONST_FLOAT;
                    inst->as.imm_f64 = value;
                    changes++;
                }
            }

            /* Fold valid constant shifts with the same width checks as execution. */
            if (inst->opcode == MIR_SHL || inst->opcode == MIR_SHR || inst->opcode == MIR_USHR) {
                MirInst* lhs_def = find_def(&defs, inst->as.binary.lhs);
                MirInst* rhs_def = find_def(&defs, inst->as.binary.rhs);
                if (lhs_def && lhs_def->opcode == MIR_CONST_INT &&
                    rhs_def && rhs_def->opcode == MIR_CONST_INT) {
                    MirType* type = mir_function_value_type(func, inst->as.binary.lhs);
                    unsigned width = (unsigned)mir_type_size(type) * 8;
                    CpxIntResult folded = cpx_int_shift((uint64_t)lhs_def->as.imm_i64,
                        rhs_def->as.imm_i64, width,
                        inst->opcode == MIR_SHR && !mir_type_is_unsigned(type),
                        inst->opcode == MIR_SHL);
                    if (folded.status == CPX_INT_OK) {
                        uint64_t normalized = cpx_int_normalize(folded.bits, width,
                                                               !mir_type_is_unsigned(type));
                        inst->opcode = MIR_CONST_INT;
                        inst->as.imm_i64 = cpx_int_bits_to_i64(normalized);
                        changes++;
                    }
                }
            }

            /* Comparison constant folding */
            if (inst->opcode >= MIR_CMP_EQ && inst->opcode <= MIR_CMP_GE) {
                MirInst* lhs_def = find_def(&defs, inst->as.binary.lhs);
                MirInst* rhs_def = find_def(&defs, inst->as.binary.rhs);
                if (lhs_def && lhs_def->opcode == MIR_CONST_INT &&
                    rhs_def && rhs_def->opcode == MIR_CONST_INT) {
                    int64_t l = lhs_def->as.imm_i64;
                    int64_t r = rhs_def->as.imm_i64;
                    bool result = false;
                    MirType* operand_type = mir_function_value_type(
                        func, inst->as.binary.lhs);
                    unsigned width = (unsigned)mir_type_size(operand_type) * 8;
                    bool is_unsigned = mir_type_is_unsigned(operand_type);
                    bool valid = cpx_int_width_valid(width);
                    switch (inst->opcode) {
                        case MIR_CMP_EQ: result = cpx_int_normalize((uint64_t)l, width, !is_unsigned) == cpx_int_normalize((uint64_t)r, width, !is_unsigned); break;
                        case MIR_CMP_NE: result = cpx_int_normalize((uint64_t)l, width, !is_unsigned) != cpx_int_normalize((uint64_t)r, width, !is_unsigned); break;
                        case MIR_CMP_LT: result = valid && cpx_int_compare((uint64_t)l, (uint64_t)r, width, !is_unsigned) < 0; break;
                        case MIR_CMP_LE: result = valid && cpx_int_compare((uint64_t)l, (uint64_t)r, width, !is_unsigned) <= 0; break;
                        case MIR_CMP_GT: result = valid && cpx_int_compare((uint64_t)l, (uint64_t)r, width, !is_unsigned) > 0; break;
                        case MIR_CMP_GE: result = valid && cpx_int_compare((uint64_t)l, (uint64_t)r, width, !is_unsigned) >= 0; break;
                        default: break;
                    }
                    if (!valid) continue;
                    inst->opcode = MIR_CONST_BOOL;
                    inst->as.imm_bool = result;
                    changes++;
                }
            }

            /* Algebraic identities:
             *   x + 0 → x,  x * 1 → x,  x * 0 → 0,
             *   x - 0 → x,  x / 1 → x  */
            if (inst->opcode == MIR_ADD || inst->opcode == MIR_SUB) {
                MirInst* rhs_def = find_def(&defs, inst->as.binary.rhs);
                if (rhs_def && rhs_def->opcode == MIR_CONST_INT &&
                    rhs_def->as.imm_i64 == 0) {
                    /* Replace with copy of lhs */
                    replace_uses(&replaced, inst->result, inst->as.binary.lhs);
                    inst->opcode = MIR_NOP;
                    changes++;
                }
            }
            if (inst->opcode == MIR_MUL) {
                MirInst* rhs_def = find_def(&defs, inst->as.binary.rhs);
                if (rhs_def && rhs_def->opcode == MIR_CONST_INT) {
                    if (rhs_def->as.imm_i64 == 1) {
                        replace_uses(&replaced, inst->result, inst->as.binary.lhs);
                        inst->opcode = MIR_NOP;
                        changes++;
                    } else if (rhs_def->as.imm_i64 == 0) {
                        inst->opcode = MIR_CONST_INT;
                        inst->as.imm_i64 = 0;
                        changes++;
                    }
                }
            }
        }
    }
    finish_replacing(func, &replaced);
    free(defs.defs);
    return changes;
}

/* ================================================================
 * Pass 2: Copy Propagation
 *
 * If %a = copy %b, replace all uses of %a with %b.
 * Also handles phi nodes with all-same operands.
 * ================================================================ */

int mir_pass_copy_propagate(MirFunction* func) {
    int changes = 0;
    Replacements replaced = begin_replacing(func);

    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (replaced.any) mir_visit_operands(inst, update_operand, &replaced);
            /* Trivial copy propagation */
            if (inst->opcode == MIR_COPY && inst->result != MIR_VALUE_NONE) {
                replace_uses(&replaced, inst->result, inst->as.transfer.source);
                changes++;
            }

            /* Phi with all-same operands → copy */
            if (inst->opcode == MIR_PHI && inst->as.phi.n_edges > 0) {
                MirValueId first = inst->as.phi.edges[0].value;
                bool all_same = true;
                for (int i = 1; i < inst->as.phi.n_edges; i++) {
                    if (inst->as.phi.edges[i].value != first) {
                        all_same = false;
                        break;
                    }
                }
                if (all_same && first != inst->result) {
                    replace_uses(&replaced, inst->result, first);
                    inst->opcode = MIR_NOP;
                    changes++;
                }
            }
        }
    }
    finish_replacing(func, &replaced);
    return changes;
}

/* ================================================================
 * Pass 3: Dead Code Elimination
 *
 * Removes instructions whose results are never used.
 * Preserves side-effecting instructions (stores, calls, branches,
 * ARC ops, drops).
 * ================================================================ */

static bool has_side_effects(const MirInst* inst) {
    switch (inst->opcode) {
        case MIR_GET_FIELD_PTR:
            return inst->as.gep.checked;
        case MIR_STORE:
        case MIR_CALL: case MIR_CALL_INDIRECT:
        case MIR_BR: case MIR_CONDBR: case MIR_SWITCH:
        case MIR_RET: case MIR_RET_VOID: case MIR_UNREACHABLE:
        case MIR_ARC_RETAIN: case MIR_ARC_RELEASE:
        case MIR_DROP: case MIR_OBJ_ALLOC:
        case MIR_DEBUGLOC:
        /* These operations can trap; unused results do not make them pure. */
        case MIR_DIV: case MIR_MOD: case MIR_SHL: case MIR_SHR: case MIR_USHR:
            return true;
        default:
            return false;
    }
}

int mir_pass_dead_code_eliminate(MirFunction* func) {
    int changes = 0;
    int* uses = mir_count_uses(func);

    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        MirInst* inst = bb->first;
        while (inst) {
            MirInst* next = inst->next;

            if (inst->opcode == MIR_NOP) {
                remove_inst(bb, inst);
                changes++;
            } else if (inst->result != MIR_VALUE_NONE &&
                       !has_side_effects(inst) &&
                       uses[inst->result] == 0) {
                mir_drop_uses(inst, uses);
                remove_inst(bb, inst);
                changes++;
            }

            inst = next;
        }
    }
    free(uses);
    return changes;
}

/* ================================================================
 * Pass 4: Strength Reduction
 *
 * Replaces expensive operations with cheaper equivalents:
 *   x * 2^n  →  x << n
 *   x / 2^n  →  x >> n  (unsigned)
 *   x % 2^n  →  x & (2^n - 1)
 * ================================================================ */

static bool is_power_of_two(int64_t v) {
    return v > 0 && (v & (v - 1)) == 0;
}

static int log2_int(int64_t v) {
    int n = 0;
    while (v > 1) { v >>= 1; n++; }
    return n;
}

/* Insert a new instruction immediately before `before` in `bb`. */
static void inst_insert_before(MirBlock* bb, MirInst* before, MirInst* inst) {
    inst->next = before;
    inst->prev = before->prev;
    if (before->prev)
        before->prev->next = inst;
    else
        bb->first = inst;
    before->prev = inst;
    bb->inst_count++;
}

int mir_pass_strength_reduce(MirFunction* func) {
    int changes = 0;
    DefTable defs = build_defs(func);
    MirArena* arena = func->parent->arena;

    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->opcode == MIR_MUL) {
                MirInst* rhs_def = find_def(&defs, inst->as.binary.rhs);
                if (rhs_def && rhs_def->opcode == MIR_CONST_INT &&
                    is_power_of_two(rhs_def->as.imm_i64)) {
                    int shift = log2_int(rhs_def->as.imm_i64);
                    /* Emit a fresh constant for the shift amount so we don't
                     * corrupt other uses of rhs_def. */
                    MirInst* sc = (MirInst*)mir_arena_alloc(arena, sizeof(MirInst));
                    memset(sc, 0, sizeof(MirInst));
                    sc->opcode     = MIR_CONST_INT;
                    sc->type       = rhs_def->type;
                    sc->result     = mir_function_new_value(func, rhs_def->type);
                    sc->as.imm_i64 = shift;
                    inst_insert_before(bb, inst, sc);
                    inst->opcode = MIR_SHL;
                    inst->as.binary.rhs = sc->result;
                    changes++;
                }
            }

            if (inst->opcode == MIR_MOD && mir_type_is_unsigned(
                    mir_function_value_type(func, inst->as.binary.lhs))) {
                MirInst* rhs_def = find_def(&defs, inst->as.binary.rhs);
                if (rhs_def && rhs_def->opcode == MIR_CONST_INT &&
                    is_power_of_two(rhs_def->as.imm_i64)) {
                    /* x % 2^n → x & (2^n - 1): emit fresh mask constant. */
                    int64_t mask = rhs_def->as.imm_i64 - 1;
                    MirInst* mc = (MirInst*)mir_arena_alloc(arena, sizeof(MirInst));
                    memset(mc, 0, sizeof(MirInst));
                    mc->opcode     = MIR_CONST_INT;
                    mc->type       = rhs_def->type;
                    mc->result     = mir_function_new_value(func, rhs_def->type);
                    mc->as.imm_i64 = mask;
                    inst_insert_before(bb, inst, mc);
                    inst->opcode = MIR_BAND;
                    inst->as.binary.rhs = mc->result;
                    changes++;
                }
            }
        }
    }
    free(defs.defs);
    return changes;
}

/* ================================================================
 * Pass 5: Control Flow Simplification
 *
 * - Conditional branch on constant → unconditional branch.
 * - Remove empty blocks (just a br to another block).
 * - Merge blocks with single predecessor/successor.
 * ================================================================ */


/* Remove `succ` from `pred`'s successor list. */
static void cfg_remove_succ(MirBlock* pred, MirBlock* succ) {
    for (int i = 0; i < pred->succ_count; i++) {
        if (pred->successors[i] == succ) {
            pred->successors[i] = pred->successors[pred->succ_count - 1];
            pred->succ_count--;
            return;
        }
    }
}

/* Appends a block to its only predecessor if that one goes nowhere else.
 * Inlining and exceptions leave chains of such blocks, and the passes that look
 * at one block at a time would stop at each of them. */
static int join_chains(MirFunction* func) {
    Replacements repl = begin_replacing(func);
    int changes = 0;
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        while (bb->last && bb->last->opcode == MIR_BR && bb->succ_count == 1) {
            MirBlock* next = bb->last->as.br.target;
            if (next == bb || next == func->entry_block || next->pred_count != 1 || !next->first)
                break;
            while (next->first && next->first->opcode == MIR_PHI) {
                MirInst* phi = next->first;
                if (phi->as.phi.n_edges != 1) break;
                replace_uses(&repl, phi->result, phi->as.phi.edges[0].value);
                remove_inst(next, phi);
            }
            if (!next->first || next->first->opcode == MIR_PHI) break;
            remove_inst(bb, bb->last);
            next->first->prev = bb->last;
            if (bb->last) bb->last->next = next->first;
            else bb->first = next->first;
            bb->last = next->last;
            bb->inst_count += next->inst_count;
            bb->succ_count = 0;
            for (int i = 0; i < next->succ_count; i++) {
                MirBlock* succ = next->successors[i];
                mir_block_add_successor(bb, succ);
                for (int k = 0; k < succ->pred_count; k++)
                    if (succ->predecessors[k] == next) succ->predecessors[k] = bb;
                for (MirInst* phi = succ->first; phi && phi->opcode == MIR_PHI; phi = phi->next)
                    for (int k = 0; k < phi->as.phi.n_edges; k++)
                        if (phi->as.phi.edges[k].block == next) phi->as.phi.edges[k].block = bb;
            }
            /* Unreachable now, and removed with the other blocks like it. */
            next->first = next->last = NULL;
            next->inst_count = 0;
            next->pred_count = next->succ_count = 0;
            changes++;
        }
    }
    finish_replacing(func, &repl);
    return changes;
}

int mir_pass_simplify_cfg(MirFunction* func) {
    int changes = 0;
    DefTable defs = build_defs(func);

    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        if (!bb->last) continue;

        /* condbr on constant → br; fully repair CFG and phi edges. */
        if (bb->last->opcode == MIR_CONDBR) {
            MirInst* cond_def = find_def(&defs, bb->last->as.condbr.cond);
            if (cond_def && cond_def->opcode == MIR_CONST_BOOL) {
                MirBlock* target   = cond_def->as.imm_bool
                                     ? bb->last->as.condbr.true_bb
                                     : bb->last->as.condbr.false_bb;
                MirBlock* dead_bb  = cond_def->as.imm_bool
                                     ? bb->last->as.condbr.false_bb
                                     : bb->last->as.condbr.true_bb;
                /* Rewrite terminator. */
                bb->last->opcode       = MIR_BR;
                bb->last->as.br.target = target;
                /* Repair CFG: remove the edge to the dead successor. */
                cfg_remove_succ(bb, dead_bb);
                mir_block_remove_pred(dead_bb, bb);
                changes++;
            }
        }

        /* Trivial forwarder block (only a br): thread predecessors through.
         * Skip entry block and blocks with phis in the target (phi requires
         * stable pred lists — merging them would need phi-edge rewriting
         * which we defer to a separate CFG canonicalise pass). */
        if (bb->first && bb->first == bb->last &&
            bb->first->opcode == MIR_BR &&
            bb != func->entry_block) {
            MirBlock* target = bb->first->as.br.target;
            /* Only thread if target has no phis (safe heuristic). */
            bool target_has_phi = (target->first &&
                                   target->first->opcode == MIR_PHI);
            if (!target_has_phi) {
                for (int i = 0; i < bb->pred_count; i++) {
                    MirBlock* pred = bb->predecessors[i];
                    /* Redirect pred's terminator from bb → target. */
                    for (MirInst* t = pred->last; t; t = t->prev) {
                        if (t->opcode == MIR_BR && t->as.br.target == bb)
                            t->as.br.target = target;
                        else if (t->opcode == MIR_CONDBR) {
                            if (t->as.condbr.true_bb  == bb)
                                t->as.condbr.true_bb  = target;
                            if (t->as.condbr.false_bb == bb)
                                t->as.condbr.false_bb = target;
                        }
                    }
                    /* Update succ/pred lists. */
                    cfg_remove_succ(pred, bb);
                    if (target != bb) {
                        mir_block_add_successor(pred, target);
                        mir_block_add_predecessor(target, pred);
                    }
                }
                mir_block_remove_pred(target, bb);
                bb->pred_count = 0;
                /* The forwarder is now detached and will be removed by the
                 * unreachable-block sweep. Clear its outgoing edge as well
                 * so CFG validation remains symmetric between passes. */
                bb->succ_count = 0;
                changes++;
            }
        }
    }
    free(defs.defs);
    if (mir_pass_enabled("join-blocks")) changes += join_chains(func);
    /* Constant-folded branches leave unreachable blocks in the list. Their
     * stale dominators make the later intersection walk fail to terminate,
     * so drop them before the next dominator rebuild. */
    {
        int before = func->block_count;
        mir_remove_unreachable_blocks(func);
        if (func->block_count != before) changes++;
    }
    return changes;
}

bool mir_pass_enabled(const char* name) {
    const char* at = getenv("CASPRIX_SKIP_PASSES");
    const size_t length = strlen(name);
    while (at && *at) {
        const size_t word = strcspn(at, ",");
        if (word == length && strncmp(at, name, length) == 0) return false;
        at += word;
        if (*at == ',') at++;
    }
    return true;
}

/* ================================================================
 * Pipeline: run all passes to fixed point
 * ================================================================ */

void mir_optimize_function(MirFunction* func, MirOptLevel level, MirOptStats* stats) {
    if (level == MIR_OPT_NONE) return;
    if (func->is_extern) return;

    mir_assert_ssa_valid(func, "pre-optimize");
    mir_assert_ownership_valid(func, "pre-optimize");

    int max_iterations = 10;
    for (int iter = 0; iter < max_iterations; iter++) {
        int total_changes = 0;

        /* Phase 1: constant folding */
        {
            int c = mir_pass_constant_fold(func);
            if (stats) stats->constants_folded += c;
            total_changes += c;
            mir_assert_ssa_valid(func, "constant_fold");
            mir_assert_ownership_valid(func, "constant_fold");
        }

        /* Phase 2: copy propagation */
        if (level >= MIR_OPT_STANDARD) {
            int c = mir_pass_copy_propagate(func);
            if (stats) stats->copies_propagated += c;
            total_changes += c;
            mir_assert_ssa_valid(func, "copy_propagate");
            mir_assert_ownership_valid(func, "copy_propagate");
        }

        /* Phase 3: dead code elimination */
        {
            int c = mir_pass_dead_code_eliminate(func);
            if (stats) stats->dead_insts_eliminated += c;
            total_changes += c;
            mir_assert_ssa_valid(func, "dead_code_eliminate");
            mir_assert_ownership_valid(func, "dead_code_eliminate");
        }

        /* Phase 4: strength reduction */
        if (level >= MIR_OPT_STANDARD) {
            int c = mir_pass_strength_reduce(func);
            if (stats) stats->strength_reductions += c;
            total_changes += c;
            mir_assert_ssa_valid(func, "strength_reduce");
            mir_assert_ownership_valid(func, "strength_reduce");
        }

        /* Phase 5: CFG simplification */
        if (level >= MIR_OPT_STANDARD) {
            int c = mir_pass_simplify_cfg(func);
            if (stats) stats->branches_simplified += c;
            total_changes += c;
            mir_assert_ssa_valid(func, "simplify_cfg");
            mir_assert_ownership_valid(func, "simplify_cfg");
        }

        /* Phase 6: ARC elision */
        if (level >= MIR_OPT_BASIC && mir_pass_enabled("arc-elision")) {
            int c = mir_pass_arc_elision(func);
            if (stats) stats->arc_pairs_elided += c;
            total_changes += c;
            mir_assert_ssa_valid(func, "arc_elision");
            mir_assert_ownership_valid(func, "arc_elision");
        }

        if (stats) stats->total_passes++;
        if (total_changes == 0) break; /* Fixed point reached */
    }

    (void)mir_validate_function(func);
}

void mir_remove_unreachable_blocks(MirFunction* func) {
    if (!func || func->is_extern || !func->entry_block) return;

    int num_blocks = 0;
    for (MirBlock* b = func->block_list; b; b = b->next_block) {
        num_blocks++;
    }
    if (num_blocks <= 1) return;

    /* Find max block ID to size seen array safely */
    uint32_t max_id = 0;
    for (MirBlock* b = func->block_list; b; b = b->next_block) {
        if (b->id > max_id) max_id = b->id;
    }

    bool* seen = (bool*)calloc(max_id + 1, sizeof(bool));
    if (!seen) return;

    MirBlock** q = (MirBlock**)malloc((max_id + 1) * sizeof(MirBlock*));
    if (!q) {
        free(seen);
        return;
    }

    int qh = 0, qt = 0;
    q[qt++] = func->entry_block;
    seen[func->entry_block->id] = true;

    while (qh < qt) {
        MirBlock* cur = q[qh++];
        for (int i = 0; i < cur->succ_count; i++) {
            MirBlock* s = cur->successors[i];
            if (s && s->id <= max_id && !seen[s->id]) {
                seen[s->id] = true;
                q[qt++] = s;
            }
        }
    }
    free(q);

    /* Unlink unreachable blocks and remove them from predecessor lists of their successors */
    MirBlock* prev = NULL;
    MirBlock* curr = func->block_list;
    while (curr) {
        if (curr != func->entry_block && !seen[curr->id]) {
            /* Remove this dead block from predecessor lists of its successors */
            for (int s = 0; s < curr->succ_count; s++) {
                if (curr->successors[s]) {
                    mir_block_remove_pred(curr->successors[s], curr);
                }
            }
            /* Unlink from list */
            if (prev) {
                prev->next_block = curr->next_block;
            } else {
                func->block_list = curr->next_block;
            }
            /* Move to next block, do not update prev */
            curr = curr->next_block;
        } else {
            prev = curr;
            curr = curr->next_block;
        }
    }
    free(seen);

    /* Renumber remaining blocks sequentially */
    int new_id = 0;
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        bb->id = new_id++;
    }
    func->block_count = new_id;
}

void mir_optimize_module(MirModule* module, MirOptLevel level, MirOptStats* stats) {
    if (stats) memset(stats, 0, sizeof(MirOptStats));
    for (MirFunction* f = module->func_list; f; f = f->next_func) {
        mir_optimize_function(f, level, stats);
        mir_remove_unreachable_blocks(f);
    }
}
