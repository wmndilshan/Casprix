/* Moves and borrows in MIR; see mir_borrow.h. */
#include "mir_borrow.h"
#include "compiler/middle/borrow_flow.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_PATH = 16 };

void mir_borrow_init(MirBorrowChecker* bc, MirModule* module) {
    memset(bc, 0, sizeof(*bc));
    bc->module = module;
}

void mir_borrow_destroy(MirBorrowChecker* bc) {
    memset(bc, 0, sizeof(*bc));
}

static void emit_error(MirBorrowChecker* bc, MirBorrowErrorKind kind, const char* message,
                       const MirInst* inst, MirValueId value, MirValueId conflict) {
    const MirBorrowError error = { kind, message, inst->src_line, inst->src_col, value, conflict };
    if (bc->error_count < MIR_MAX_ERRORS) bc->errors[bc->error_count] = error;
    bc->error_count++;
}

void mir_borrow_print_errors(MirBorrowChecker* bc, FILE* out) {
    static const char* const kinds[] = {
        "use after move", "double move", "borrow conflict", "mutable alias", "borrow outlives value"
    };
    const int shown = bc->error_count < MIR_MAX_ERRORS ? bc->error_count : MIR_MAX_ERRORS;
    for (int i = 0; i < shown; i++) {
        const MirBorrowError* e = &bc->errors[i];
        fprintf(out, "  [BORROW] line %d: %s — %s (%%%u", e->line, kinds[e->kind], e->message, e->value);
        if (e->conflicting != MIR_VALUE_NONE) fprintf(out, " conflicts with %%%u", e->conflicting);
        fprintf(out, ")\n");
    }
    if (shown < bc->error_count) fprintf(out, "  [BORROW] and %d more\n", bc->error_count - shown);
}

static void* zeroed(size_t count, size_t size) {
    void* memory = calloc(count ? count : 1, size);
    if (!memory) abort();
    return memory;
}

/* The ids of the blocks are below this. */
static size_t block_limit(const MirFunction* func) {
    size_t limit = 0;
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block)
        if (bb->id >= limit) limit = (size_t)bb->id + 1;
    return limit;
}

/* ── Moves ───────────────────────────────────────────────────────────── */

typedef struct {
    MirBorrowChecker* bc;
    const MirInst*    inst;
    const int*        number; /* by value: its bit, or -1 if nothing moves it */
    size_t            values;
    uint64_t*         moved;
} Moves;

static uint64_t* moved_word(const Moves* moves, MirValueId value, uint64_t* bit) {
    const int number = value < moves->values ? moves->number[value] : -1;
    if (number < 0) return NULL;
    *bit = (uint64_t)1 << (number % 64);
    return &moves->moved[number / 64];
}

static void set_moved(const Moves* moves, MirValueId value, bool moved) {
    uint64_t bit;
    uint64_t* word = moved_word(moves, value, &bit);
    if (!word) return;
    if (moved) *word |= bit;
    else *word &= ~bit;
}

static bool is_moved(const Moves* moves, MirValueId value) {
    uint64_t bit;
    const uint64_t* word = moved_word(moves, value, &bit);
    return word && (*word & bit);
}

static void check_operand(MirValueId* operand, void* data) {
    const Moves* moves = (const Moves*)data;
    if (!is_moved(moves, *operand)) return;
    emit_error(moves->bc,
               moves->inst->opcode == MIR_MOVE ? MIR_BERR_DOUBLE_MOVE : MIR_BERR_USE_AFTER_MOVE,
               moves->inst->opcode == MIR_MOVE ? "value moved more than once" : "value used after move",
               moves->inst, *operand, MIR_VALUE_NONE);
}

/* A phi reads each value at the end of the block it comes from. */
static void check_edges(Moves* moves, const MirBlock* from) {
    for (int s = 0; s < from->succ_count; s++)
        for (MirInst* inst = from->successors[s]->first; inst; inst = inst->next) {
            if (inst->opcode != MIR_PHI) continue;
            moves->inst = inst;
            for (int i = 0; i < inst->as.phi.n_edges; i++)
                if (inst->as.phi.edges[i].block == from) check_operand(&inst->as.phi.edges[i].value, moves);
        }
}

static void check_moves(MirBorrowChecker* bc, MirFunction* func) {
    Moves moves = { bc, NULL, NULL, func->next_value_id, NULL };
    const size_t blocks = block_limit(func);
    int* number = zeroed(moves.values, sizeof(int));
    int count = 0;
    size_t words;
    uint64_t* before; /* by block: what may be moved at its start */
    bool changed = true;
    memset(number, -1, moves.values * sizeof(int));
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block)
        for (MirInst* inst = bb->first; inst; inst = inst->next)
            if (inst->opcode == MIR_MOVE && inst->as.transfer.source != MIR_VALUE_NONE &&
                inst->as.transfer.source < moves.values && number[inst->as.transfer.source] < 0)
                number[inst->as.transfer.source] = count++;
    if (count == 0) {
        free(number);
        return;
    }
    words = ((size_t)count + 63) / 64;
    before = zeroed(blocks * words, sizeof(uint64_t));
    moves.number = number;
    moves.moved = zeroed(words, sizeof(uint64_t));
    /* The last round finds nothing new, and reports. Sets only grow, so there is one. */
    for (bool report = false; changed || !report;) {
        report = !changed;
        changed = false;
        for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
            memcpy(moves.moved, before + bb->id * words, words * sizeof(uint64_t));
            for (MirInst* inst = bb->first; inst; inst = inst->next) {
                moves.inst = inst;
                if (report && inst->opcode != MIR_PHI) mir_visit_operands(inst, check_operand, &moves);
                if (inst->opcode == MIR_MOVE) set_moved(&moves, inst->as.transfer.source, true);
                /* In a loop, every round computes the value again. */
                if (inst->result != MIR_VALUE_NONE) set_moved(&moves, inst->result, false);
            }
            if (report) check_edges(&moves, bb);
            for (int s = 0; s < bb->succ_count; s++) {
                uint64_t* next = before + bb->successors[s]->id * words;
                for (size_t w = 0; w < words; w++) {
                    if ((moves.moved[w] & ~next[w]) == 0) continue;
                    next[w] |= moves.moved[w];
                    changed = true;
                }
            }
        }
    }
    free(moves.moved);
    free(before);
    free(number);
}

/* ── Borrows ─────────────────────────────────────────────────────────── */

/* The variables of the analysis are the values of the function; the one of an alloca
 * stands for the variable in it. Behind them, one for each phi carries its value from
 * the end of a block into the next. */
typedef struct {
    MirBorrowChecker* bc;
    MirFunction*      func;
    BorrowFlow*       flow;
    MirInst**         defs;   /* by value */
    const MirInst**   at;     /* by position */
    int               at_count;
    int               at_capacity;
    int               block;
} Borrows;

typedef struct {
    int var;
    int path[MAX_PATH];
    int length;
} Place;

static const MirInst* def_of(const Borrows* b, MirValueId value) {
    return value < b->func->next_value_id ? b->defs[value] : NULL;
}

static bool is_slot(const Borrows* b, MirValueId value) {
    const MirInst* def = def_of(b, value);
    return def && def->opcode == MIR_ALLOCA;
}

/* What `value` refers to: the variable, field or element it was read from. With
 * `is_address`, `value` is the address of the place itself. */
static Place place_of(const Borrows* b, MirValueId value, bool is_address) {
    int reversed[MAX_PATH];
    Place place = { (int)value, { 0 }, 0 };
    int length = 0;
    for (;;) {
        const MirInst* def = def_of(b, value);
        const MirInst* index;
        place.var = (int)value;
        if (!def || def->opcode == MIR_ALLOCA) break;
        if (!is_address) {
            if (def->opcode != MIR_LOAD) break;
            value = def->as.mem.ptr;
            is_address = true;
            continue;
        }
        if (def->opcode != MIR_GET_FIELD_PTR && def->opcode != MIR_GET_ELEM_PTR) break;
        /* Without its beginning a path means something else, so nothing is known. */
        if (length == MAX_PATH) {
            place.var = (int)def->result;
            length = 0;
            break;
        }
        index = def_of(b, def->as.gep.index);
        reversed[length++] = def->opcode == MIR_GET_FIELD_PTR ? def->as.gep.field_index
            : index && index->opcode == MIR_CONST_INT && index->as.imm_i64 >= 0 &&
              index->as.imm_i64 < INT32_MAX - 2 ? borrow_path_index((int)index->as.imm_i64)
                                                : BORROW_PATH_ANY;
        value = def->as.gep.base;
        is_address = false;
    }
    for (int i = 0; i < length; i++) place.path[i] = reversed[length - 1 - i];
    place.length = length;
    return place;
}

static BorrowPlace flow_place(const Place* place) {
    const BorrowPlace out = { place->var, place->path, place->length };
    return out;
}

static int position(Borrows* b, const MirInst* inst) {
    if (b->at_count == b->at_capacity) {
        b->at_capacity = b->at_capacity ? b->at_capacity * 2 : 64;
        b->at = realloc((void*)b->at, (size_t)b->at_capacity * sizeof(*b->at));
        if (!b->at) abort();
    }
    b->at[b->at_count] = inst;
    return b->at_count++;
}

static void use_operand(MirValueId* operand, void* data) {
    const Borrows* b = (const Borrows*)data;
    if (*operand != MIR_VALUE_NONE && *operand < b->func->next_value_id)
        borrow_flow_use(b->flow, b->block, (int)*operand);
}

static void describe(Borrows* b, MirInst* inst) {
    const int result = (int)inst->result;
    Place place;
    switch (inst->opcode) {
        case MIR_LOAD:
            if (!is_slot(b, inst->as.mem.ptr)) break;
            borrow_flow_copy(b->flow, b->block, result, (int)inst->as.mem.ptr, false, 0);
            return;
        case MIR_STORE:
            place = place_of(b, inst->as.mem.ptr, true);
            if (!is_slot(b, inst->as.mem.ptr)) {
                use_operand(&inst->as.mem.ptr, b);
                borrow_flow_escape(b->flow, b->block, (int)inst->as.mem.value, position(b, inst));
            }
            borrow_flow_access(b->flow, b->block, ACCESS_WRITE, flow_place(&place), position(b, inst));
            if (is_slot(b, inst->as.mem.ptr))
                borrow_flow_copy(b->flow, b->block, (int)inst->as.mem.ptr,
                                 (int)inst->as.mem.value, false, 0);
            return;
        case MIR_BORROW:
        case MIR_BORROW_MUT:
            place = place_of(b, inst->as.transfer.source, is_slot(b, inst->as.transfer.source));
            borrow_flow_loan(b->flow, b->block, result,
                             inst->opcode == MIR_BORROW ? LOAN_SHARED : LOAN_MUT,
                             flow_place(&place), position(b, inst));
            return;
        case MIR_MOVE:
            place = place_of(b, inst->as.transfer.source, false);
            borrow_flow_access(b->flow, b->block, ACCESS_MOVE, flow_place(&place), position(b, inst));
            borrow_flow_copy(b->flow, b->block, result, (int)inst->as.transfer.source, false, 0);
            return;
        case MIR_COPY:
            borrow_flow_copy(b->flow, b->block, result, (int)inst->as.transfer.source, false, 0);
            return;
        case MIR_BITCAST:
            borrow_flow_copy(b->flow, b->block, result, (int)inst->as.unary.operand, false, 0);
            return;
        case MIR_GET_FIELD_PTR:
        case MIR_GET_ELEM_PTR:
            if (is_slot(b, inst->as.gep.base)) break;
            use_operand(&inst->as.gep.index, b);
            borrow_flow_copy(b->flow, b->block, result, (int)inst->as.gep.base, false, 0);
            return;
        case MIR_RET:
            if (inst->as.ret.value != MIR_VALUE_NONE)
                borrow_flow_escape(b->flow, b->block, (int)inst->as.ret.value, position(b, inst));
            return;
        /* A variable that borrows keeps its object, and gives it back when its scope
         * ends. Neither needs what the variable was made from. */
        case MIR_ARC_RETAIN: case MIR_ARC_RELEASE: case MIR_DROP:
        case MIR_PHI:
            return;
        default:
            break;
    }
    mir_visit_operands(inst, use_operand, b);
}

static void report(void* context, const BorrowConflict* conflict) {
    const Borrows* b = (const Borrows*)context;
    const MirInst* inst = b->at[conflict->at];
    const MirValueId loan = b->at[conflict->loan_at]->result;
    const MirValueId value = inst->result != MIR_VALUE_NONE ? inst->result
        : inst->opcode == MIR_STORE ? inst->as.mem.value : inst->as.ret.value;
    if (conflict->access == ACCESS_ESCAPE)
        emit_error(b->bc, MIR_BERR_BORROW_OUTLIVES, inst->opcode == MIR_RET
                       ? "borrowed value is returned" : "borrowed value is stored", inst, value, loan);
    else if (conflict->access != ACCESS_BORROW)
        emit_error(b->bc, MIR_BERR_BORROW_CONFLICT, conflict->access == ACCESS_MOVE
                       ? "cannot move while borrowed" : "cannot write while borrowed",
                   inst, value, loan);
    else if (conflict->loan == LOAN_MUT && conflict->borrow == LOAN_MUT)
        emit_error(b->bc, MIR_BERR_MUT_ALIAS, "cannot create second mutable borrow",
                   inst, value, loan);
    else
        emit_error(b->bc, MIR_BERR_BORROW_CONFLICT, conflict->borrow == LOAN_MUT
                       ? "cannot create mutable borrow while shared borrows exist"
                       : "cannot create shared borrow while mutable borrow exists",
                   inst, value, loan);
}

static bool borrows_anything(const MirFunction* func) {
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block)
        for (const MirInst* inst = bb->first; inst; inst = inst->next)
            if (inst->opcode == MIR_BORROW || inst->opcode == MIR_BORROW_MUT) return true;
    return false;
}

static void check_borrows(MirBorrowChecker* bc, MirFunction* func) {
    Borrows b = { 0 };
    const size_t limit = block_limit(func);
    int* carrier; /* by value of a phi: the variable that carries it */
    if (!borrows_anything(func)) return;
    b.bc = bc;
    b.func = func;
    b.flow = borrow_flow_new();
    b.defs = zeroed(func->next_value_id, sizeof(*b.defs));
    carrier = zeroed(func->next_value_id, sizeof(int));
    for (MirValueId v = 0; v < func->next_value_id; v++) (void)borrow_flow_var(b.flow);
    for (size_t i = 0; i < limit; i++) (void)borrow_flow_block(b.flow);
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block)
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->result != MIR_VALUE_NONE) b.defs[inst->result] = inst;
            if (inst->opcode == MIR_PHI) carrier[inst->result] = borrow_flow_var(b.flow);
        }
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        b.block = (int)bb->id;
        for (MirInst* inst = bb->first; inst; inst = inst->next)
            if (inst->opcode == MIR_PHI)
                borrow_flow_copy(b.flow, b.block, (int)inst->result, carrier[inst->result], false, 0);
        for (MirInst* inst = bb->first; inst; inst = inst->next) describe(&b, inst);
        for (int s = 0; s < bb->succ_count; s++) {
            borrow_flow_edge(b.flow, b.block, (int)bb->successors[s]->id);
            for (MirInst* inst = bb->successors[s]->first; inst; inst = inst->next) {
                if (inst->opcode != MIR_PHI) continue;
                for (int i = 0; i < inst->as.phi.n_edges; i++)
                    if (inst->as.phi.edges[i].block == bb)
                        borrow_flow_copy(b.flow, b.block, carrier[inst->result],
                                         (int)inst->as.phi.edges[i].value, false, 0);
            }
        }
    }
    (void)borrow_flow_solve(b.flow, report, &b);
    borrow_flow_free(b.flow);
    free(b.defs);
    free((void*)b.at);
    free(carrier);
}

int mir_borrow_check_function(MirBorrowChecker* bc, MirFunction* func) {
    const int before = bc->error_count;
    if (func->is_extern || !func->block_list) return 0;
    check_moves(bc, func);
    check_borrows(bc, func);
    return bc->error_count - before;
}

int mir_borrow_check_module(MirBorrowChecker* bc, MirModule* module) {
    const int before = bc->error_count;
    for (MirFunction* f = module->func_list; f; f = f->next_func) mir_borrow_check_function(bc, f);
    return bc->error_count - before;
}
