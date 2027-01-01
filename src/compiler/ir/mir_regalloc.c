#include "compiler/ir/mir_regalloc.h"

#include <stdlib.h>
#include <string.h>

/* Scratch registers stay out of the pool: rax is the emitter accumulator,
 * rcx and rdx are fixed by shifts and division, r10 and r11 are emitter
 * temporaries. rsp and rbp are never allocated. */
#if defined(_WIN32)
static const char* const POOL[] = {
    "rbx", "rsi", "rdi", "r12", "r13", "r14", "r15", "r8", "r9"
};
static const bool POOL_CALLEE[] = {
    true, true, true, true, true, true, true, false, false
};
#else
static const char* const POOL[] = {
    "rbx", "r12", "r13", "r14", "r15", "r8", "r9"
};
static const bool POOL_CALLEE[] = {
    true, true, true, true, true, false, false
};
#endif

enum { POOL_N = (int)(sizeof(POOL) / sizeof(POOL[0])) };

typedef struct Interval {
    MirValueId value;
    int start;
    int end;
    int crosses_call;
} Interval;

const char* mir_regalloc_reg_name(int reg) {
    if (reg < 0 || reg >= POOL_N) return NULL;
    return POOL[reg];
}

bool mir_regalloc_reg_callee_saved(int reg) {
    if (reg < 0 || reg >= POOL_N) return false;
    return POOL_CALLEE[reg];
}

int mir_regalloc_pool_size(void) {
    return POOL_N;
}

void mir_regalloc_release(MirRegAlloc* alloc) {
    if (!alloc) return;
    free(alloc->loc);
    memset(alloc, 0, sizeof(*alloc));
}

const MirLoc* mir_regalloc_loc(const MirRegAlloc* alloc, MirValueId value) {
    if (!alloc || !alloc->loc || value == MIR_VALUE_NONE || value >= alloc->n_values)
        return NULL;
    return &alloc->loc[value];
}

bool mir_regalloc_is_call(MirOpcode op) {
    switch (op) {
        case MIR_CALL: case MIR_CALL_INDIRECT:
        case MIR_OBJ_ALLOC: case MIR_CONST_STRING:
        case MIR_ARC_RETAIN: case MIR_ARC_RELEASE: case MIR_DROP:
            return true;
        default:
            return false;
    }
}

static void extend_use(Interval* iv, uint32_t n, MirValueId id, int pos) {
    if (!iv || id == MIR_VALUE_NONE || id >= n) return;
    if (iv[id].start == 0x3fffffff) iv[id].start = pos;
    if (pos > iv[id].end) iv[id].end = pos;
}

static void extend_inst_uses(Interval* iv, uint32_t n, MirInst* inst, int pos) {
    if (!inst) return;
    switch (inst->opcode) {
        case MIR_CONDBR:
            extend_use(iv, n, inst->as.condbr.cond, pos);
            break;
        case MIR_RET:
            extend_use(iv, n, inst->as.ret.value, pos);
            break;
        case MIR_CALL_INDIRECT:
            extend_use(iv, n, inst->as.call.callee, pos);
            /* fallthrough */
        case MIR_CALL:
            for (int i = 0; i < inst->as.call.n_args; i++)
                extend_use(iv, n, inst->as.call.args[i], pos);
            break;
        case MIR_STORE:
            extend_use(iv, n, inst->as.mem.ptr, pos);
            extend_use(iv, n, inst->as.mem.value, pos);
            break;
        case MIR_LOAD:
            extend_use(iv, n, inst->as.mem.ptr, pos);
            break;
        case MIR_GET_ELEM_PTR:
            extend_use(iv, n, inst->as.gep.base, pos);
            extend_use(iv, n, inst->as.gep.index, pos);
            break;
        case MIR_METHOD_ADDR:
        case MIR_GET_FIELD_PTR:
            extend_use(iv, n, inst->as.gep.base, pos);
            break;
        case MIR_COPY:
        case MIR_MOVE:
        case MIR_BORROW:
        case MIR_BORROW_MUT:
            extend_use(iv, n, inst->as.transfer.source, pos);
            break;
        case MIR_ARC_RETAIN:
        case MIR_ARC_RELEASE:
        case MIR_DROP:
            extend_use(iv, n, inst->as.refop.ptr, pos);
            break;
        case MIR_ADD: case MIR_SUB: case MIR_MUL: case MIR_DIV: case MIR_MOD:
        case MIR_BAND: case MIR_BOR: case MIR_BXOR:
        case MIR_SHL: case MIR_SHR: case MIR_USHR:
        case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT:
        case MIR_CMP_LE: case MIR_CMP_GT: case MIR_CMP_GE:
            extend_use(iv, n, inst->as.binary.lhs, pos);
            extend_use(iv, n, inst->as.binary.rhs, pos);
            break;
        case MIR_NEG: case MIR_BNOT: case MIR_LOGIC_NOT:
        case MIR_BITCAST: case MIR_ZEXT: case MIR_SEXT: case MIR_TRUNC:
            extend_use(iv, n, inst->as.unary.operand, pos);
            break;
        default:
            break;
    }
}

static int cmp_interval(const void* a, const void* b) {
    const Interval* ia = (const Interval*)a;
    const Interval* ib = (const Interval*)b;
    if (ia->start != ib->start) return ia->start - ib->start;
    if (ia->value != ib->value) return ia->value < ib->value ? -1 : 1;
    return 0;
}

static bool build_intervals(MirFunction* func, const MirLiveness* live,
                            Interval** out, int* count_out, int** call_pos, int* n_calls) {
    int pos = 1;
    int n = 0;
    int calls = 0;
    Interval* iv;
    int* calls_at;
    if (!func || !live || !out || !count_out) return false;
    iv = (Interval*)calloc(func->next_value_id, sizeof(Interval));
    calls_at = (int*)calloc(8u, sizeof(int));
    if (!iv || !calls_at) {
        free(iv);
        free(calls_at);
        return false;
    }
    int call_cap = 8;
    for (MirValueId v = 1; v < func->next_value_id; v++) {
        iv[v].value = v;
        iv[v].start = 0x3fffffff;
        iv[v].end = 0;
    }
    for (uint32_t bi = 0; bi < live->n_blocks; bi++) {
        MirBlock* bb = live->blocks[bi];
        int block_start = pos;
        for (MirValueId v = 1; v < func->next_value_id; v++) {
            if (mir_liveness_is_live_in(live, bi, v)) {
                if (block_start < iv[v].start) iv[v].start = block_start;
                if (block_start > iv[v].end) iv[v].end = block_start;
            }
        }
        /* What is live into a block starts before its first instruction. If that
         * one is a call, the value has to survive it. */
        pos++;
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (mir_regalloc_is_call(inst->opcode)) {
                if (calls == call_cap) {
                    int* grown = (int*)realloc(calls_at, (size_t)(call_cap + 8) * sizeof(int));
                    if (!grown) {
                        free(iv);
                        free(calls_at);
                        return false;
                    }
                    calls_at = grown;
                    call_cap += 8;
                }
                calls_at[calls++] = pos;
            }
            extend_inst_uses(iv, func->next_value_id, inst, pos);
            if (inst->result != MIR_VALUE_NONE && inst->result < func->next_value_id) {
                if (pos < iv[inst->result].start) iv[inst->result].start = pos;
                if (pos > iv[inst->result].end) iv[inst->result].end = pos;
            }
            pos++;
        }
        for (MirValueId v = 1; v < func->next_value_id; v++) {
            if (mir_liveness_is_live_out(live, bi, v)) {
                if (pos < iv[v].start) iv[v].start = pos;
                if (pos > iv[v].end) iv[v].end = pos;
            }
        }
        /* PHI operands are live on the edge even when the successor's
         * live-in omits the PHI result. Mark them at the block end. */
        for (int s = 0; s < bb->succ_count; s++) {
            MirBlock* succ = bb->successors[s];
            for (MirInst* phi = succ->first; phi && phi->opcode == MIR_PHI; phi = phi->next) {
                for (int e = 0; e < phi->as.phi.n_edges; e++) {
                    MirValueId operand;
                    if (phi->as.phi.edges[e].block != bb) continue;
                    operand = phi->as.phi.edges[e].value;
                    if (operand == MIR_VALUE_NONE || operand >= func->next_value_id) continue;
                    if (pos < iv[operand].start) iv[operand].start = pos;
                    if (pos > iv[operand].end) iv[operand].end = pos;
                }
            }
        }
    }
    for (MirValueId v = 1; v < func->next_value_id; v++) {
        if (iv[v].start == 0x3fffffff) continue;
        for (int c = 0; c < calls; c++) {
            if (iv[v].start < calls_at[c] && calls_at[c] < iv[v].end)
                iv[v].crosses_call = 1;
        }
        n++;
    }
    {
        Interval* compact = (Interval*)calloc((size_t)n, sizeof(Interval));
        int w = 0;
        if (n > 0 && !compact) {
            free(iv);
            free(calls_at);
            return false;
        }
        for (MirValueId v = 1; v < func->next_value_id; v++) {
            if (iv[v].start == 0x3fffffff) continue;
            compact[w++] = iv[v];
        }
        free(iv);
        qsort(compact, (size_t)w, sizeof(Interval), cmp_interval);
        *out = compact;
        *count_out = w;
    }
    if (call_pos) *call_pos = calls_at;
    if (n_calls) *n_calls = calls;
    if (!call_pos) free(calls_at);
    return true;
}

static int choose_reg(const int* taken, int crosses_call) {
    for (int pass = 0; pass < 2; pass++) {
        for (int r = 0; r < POOL_N; r++) {
            if (taken[r]) continue;
            if (crosses_call && !POOL_CALLEE[r]) continue;
            if (pass == 0 && !POOL_CALLEE[r]) continue;
            return r;
        }
    }
    return -1;
}

bool mir_regalloc_run(MirFunction* func, MirRegAlloc* out) {
    MirLiveness live;
    Interval* intervals = NULL;
    int n = 0;
    int* active = NULL;
    int active_n = 0;
    int taken[16];
    int spill = 0;
    if (!func || !out) return false;
    memset(out, 0, sizeof(*out));
    if (!mir_liveness_compute(func, &live)) return false;
    if (!build_intervals(func, &live, &intervals, &n, NULL, NULL)) {
        mir_liveness_release(&live);
        return false;
    }
    out->func = func;
    out->n_values = func->next_value_id;
    out->loc = (MirLoc*)calloc(func->next_value_id, sizeof(MirLoc));
    active = (int*)calloc((size_t)n + 1u, sizeof(int));
    if (!out->loc || !active) {
        free(intervals);
        free(active);
        mir_liveness_release(&live);
        mir_regalloc_release(out);
        return false;
    }
    for (MirValueId v = 0; v < func->next_value_id; v++) {
        out->loc[v].kind = MIR_LOC_NONE;
        out->loc[v].spill = -1;
    }
    memset(taken, 0, sizeof(taken));
    {
        const char* spill_all = getenv("CASPRIX_DIRECT_SPILL_ALL");
        int force_spill = spill_all && spill_all[0] && spill_all[0] != '0';
        for (int i = 0; i < n; i++) {
            int kept = 0;
            int reg;
            for (int a = 0; a < active_n; a++) {
                Interval* other = &intervals[active[a]];
                if (other->end < intervals[i].start) {
                    const MirLoc* loc = &out->loc[other->value];
                    if (loc->kind == MIR_LOC_REG) taken[loc->reg] = 0;
                } else {
                    active[kept++] = active[a];
                }
            }
            active_n = kept;
            reg = force_spill ? -1 : choose_reg(taken, intervals[i].crosses_call);
            if (reg < 0) {
                int victim = -1;
                for (int a = 0; a < active_n; a++) {
                    Interval* other = &intervals[active[a]];
                    const MirLoc* loc = &out->loc[other->value];
                    if (loc->kind != MIR_LOC_REG) continue;
                    if (intervals[i].crosses_call && !POOL_CALLEE[loc->reg]) continue;
                    if (victim < 0 || other->end > intervals[active[victim]].end) victim = a;
                }
                if (victim >= 0 && intervals[active[victim]].end > intervals[i].end) {
                    MirValueId spilled = intervals[active[victim]].value;
                    reg = out->loc[spilled].reg;
                    out->loc[spilled].kind = MIR_LOC_SPILL;
                    out->loc[spilled].spill = spill++;
                    out->loc[spilled].reg = -1;
                    taken[reg] = 0;
                    active[victim] = active[--active_n];
                }
            }
            if (reg < 0) {
                out->loc[intervals[i].value].kind = MIR_LOC_SPILL;
                out->loc[intervals[i].value].spill = spill++;
                out->loc[intervals[i].value].reg = -1;
            } else {
                out->loc[intervals[i].value].kind = MIR_LOC_REG;
                out->loc[intervals[i].value].reg = reg;
                out->loc[intervals[i].value].spill = -1;
                taken[reg] = 1;
                active[active_n++] = i;
                if (POOL_CALLEE[reg]) {
                    int seen = 0;
                    for (int s = 0; s < out->save_count; s++) {
                        if (out->save_reg[s] == reg) seen = 1;
                    }
                    if (!seen && out->save_count < 8) {
                        out->save_reg[out->save_count] = reg;
                        out->save_name[out->save_count] = POOL[reg];
                        out->save_count++;
                    }
                }
            }
        }
    }
    /* Emission still materializes every parameter and instruction result,
     * including values that liveness never marks live. Give those a slot. */
    for (MirValueId v = 1; v < func->next_value_id; v++) {
        if (out->loc[v].kind != MIR_LOC_NONE) continue;
        out->loc[v].kind = MIR_LOC_SPILL;
        out->loc[v].spill = spill++;
        out->loc[v].reg = -1;
    }
    out->spill_count = spill;
    out->interval_count = n;
    free(intervals);
    free(active);
    mir_liveness_release(&live);
    return mir_regalloc_verify(func, NULL, out, NULL);
}

static bool ranges_overlap(int a0, int a1, int b0, int b1) {
    return a0 <= b1 && b0 <= a1;
}

bool mir_regalloc_verify(MirFunction* func, const MirLiveness* live,
                         const MirRegAlloc* alloc, const char** why) {
    Interval* intervals = NULL;
    int n = 0;
    MirLiveness local;
    const MirLiveness* use_live = live;
    if (why) *why = NULL;
    if (!func || !alloc || !alloc->loc || alloc->n_values != func->next_value_id) {
        if (why) *why = "allocation table is missing";
        return false;
    }
    if (!use_live) {
        if (!mir_liveness_compute(func, &local)) {
            if (why) *why = "liveness could not be recomputed";
            return false;
        }
        use_live = &local;
    }
    if (!build_intervals(func, use_live, &intervals, &n, NULL, NULL)) {
        if (!live) mir_liveness_release(&local);
        if (why) *why = "intervals could not be rebuilt";
        return false;
    }
    for (MirValueId v = 1; v < func->next_value_id; v++) {
        const MirLoc* loc = &alloc->loc[v];
        int found = 0;
        for (int i = 0; i < n; i++) if (intervals[i].value == v) found = 1;
        if (!found) continue;
        if (loc->kind == MIR_LOC_REG) {
            if (loc->reg < 0 || loc->reg >= POOL_N || !mir_regalloc_reg_name(loc->reg)) {
                if (why) *why = "register index is outside the pool";
                free(intervals);
                if (!live) mir_liveness_release(&local);
                return false;
            }
        } else if (loc->kind == MIR_LOC_SPILL) {
            if (loc->spill < 0 || loc->spill >= alloc->spill_count) {
                if (why) *why = "spill slot is outside the allocated range";
                free(intervals);
                if (!live) mir_liveness_release(&local);
                return false;
            }
        } else {
            if (why) *why = "live value has no location";
            free(intervals);
            if (!live) mir_liveness_release(&local);
            return false;
        }
    }
    for (int i = 0; i < n; i++) {
        const MirLoc* a = &alloc->loc[intervals[i].value];
        if (intervals[i].crosses_call && a->kind == MIR_LOC_REG &&
            !POOL_CALLEE[a->reg]) {
            if (why) *why = "caller-saved register is live across a call";
            free(intervals);
            if (!live) mir_liveness_release(&local);
            return false;
        }
        for (int j = i + 1; j < n; j++) {
            const MirLoc* b = &alloc->loc[intervals[j].value];
            if (!ranges_overlap(intervals[i].start, intervals[i].end,
                                intervals[j].start, intervals[j].end))
                continue;
            if (a->kind == MIR_LOC_REG && b->kind == MIR_LOC_REG && a->reg == b->reg) {
                if (why) *why = "overlapping values share a register";
                free(intervals);
                if (!live) mir_liveness_release(&local);
                return false;
            }
            if (a->kind == MIR_LOC_SPILL && b->kind == MIR_LOC_SPILL &&
                a->spill == b->spill) {
                if (why) *why = "overlapping values share a spill slot";
                free(intervals);
                if (!live) mir_liveness_release(&local);
                return false;
            }
        }
    }
    for (int s = 0; s < alloc->save_count; s++) {
        if (!mir_regalloc_reg_callee_saved(alloc->save_reg[s])) {
            if (why) *why = "saved register is not callee-saved";
            free(intervals);
            if (!live) mir_liveness_release(&local);
            return false;
        }
    }
    free(intervals);
    if (!live) mir_liveness_release(&local);
    return true;
}
