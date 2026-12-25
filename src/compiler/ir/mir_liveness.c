#include "compiler/ir/mir_liveness.h"

#include <stdlib.h>
#include <string.h>

static uint32_t bit_words(uint32_t n_values) {
    return (n_values + 63u) / 64u;
}

static void bit_set(uint64_t* bits, uint32_t words, MirValueId id) {
    if (!bits || id == MIR_VALUE_NONE) return;
    if ((id / 64u) >= words) return;
    bits[id / 64u] |= UINT64_C(1) << (id % 64u);
}

static bool bit_get(const uint64_t* bits, uint32_t words, MirValueId id) {
    if (!bits || id == MIR_VALUE_NONE) return false;
    if ((id / 64u) >= words) return false;
    return (bits[id / 64u] & (UINT64_C(1) << (id % 64u))) != 0;
}

static void bit_clear(uint64_t* bits, uint32_t words, MirValueId id) {
    if (!bits || id == MIR_VALUE_NONE) return;
    if ((id / 64u) >= words) return;
    bits[id / 64u] &= ~(UINT64_C(1) << (id % 64u));
}

static bool bit_union(uint64_t* dst, const uint64_t* src, uint32_t words) {
    bool changed = false;
    for (uint32_t i = 0; i < words; i++) {
        uint64_t next = dst[i] | src[i];
        if (next != dst[i]) {
            dst[i] = next;
            changed = true;
        }
    }
    return changed;
}

static void note_use(uint64_t* use, uint64_t* def, uint32_t words, MirValueId id) {
    if (id == MIR_VALUE_NONE) return;
    if (!bit_get(def, words, id)) bit_set(use, words, id);
}

static void note_def(uint64_t* def, uint32_t words, MirValueId id) {
    bit_set(def, words, id);
}

static bool collect_inst(MirInst* inst, uint64_t* use, uint64_t* def, uint32_t words) {
    if (!inst) return true;
    switch (inst->opcode) {
        case MIR_PHI:
            note_def(def, words, inst->result);
            return true;
        case MIR_BR:
        case MIR_RET_VOID:
        case MIR_NOP:
        case MIR_DEBUGLOC:
        case MIR_CONST_INT:
        case MIR_CONST_BOOL:
        case MIR_CONST_STRING:
        case MIR_CONST_FUNC:
        case MIR_ALLOCA:
        case MIR_GLOBAL_ADDR:
            break;
        case MIR_CONDBR:
            note_use(use, def, words, inst->as.condbr.cond);
            break;
        case MIR_RET:
            note_use(use, def, words, inst->as.ret.value);
            break;
        case MIR_CALL_INDIRECT:
            note_use(use, def, words, inst->as.call.callee);
            for (int i = 0; i < inst->as.call.n_args; i++)
                note_use(use, def, words, inst->as.call.args[i]);
            break;
        case MIR_CALL:
            for (int i = 0; i < inst->as.call.n_args; i++)
                note_use(use, def, words, inst->as.call.args[i]);
            break;
        case MIR_STORE:
            note_use(use, def, words, inst->as.mem.ptr);
            note_use(use, def, words, inst->as.mem.value);
            break;
        case MIR_LOAD:
            note_use(use, def, words, inst->as.mem.ptr);
            break;
        case MIR_GET_ELEM_PTR:
            note_use(use, def, words, inst->as.gep.base);
            note_use(use, def, words, inst->as.gep.index);
            break;
        case MIR_METHOD_ADDR:
        case MIR_GET_FIELD_PTR:
            note_use(use, def, words, inst->as.gep.base);
            break;
        case MIR_COPY:
        case MIR_MOVE:
        case MIR_BORROW:
        case MIR_BORROW_MUT:
            note_use(use, def, words, inst->as.transfer.source);
            break;
        case MIR_ARC_RETAIN:
        case MIR_ARC_RELEASE:
        case MIR_DROP:
            note_use(use, def, words, inst->as.refop.ptr);
            break;
        case MIR_OBJ_ALLOC:
        case MIR_CONST_NULL:
            break;
        case MIR_ZEXT:
        case MIR_SEXT:
        case MIR_TRUNC:
        case MIR_NEG:
        case MIR_BNOT:
        case MIR_LOGIC_NOT:
            note_use(use, def, words, inst->as.unary.operand);
            break;
        case MIR_ADD: case MIR_SUB: case MIR_MUL: case MIR_DIV: case MIR_MOD:
        case MIR_BAND: case MIR_BOR: case MIR_BXOR:
        case MIR_SHL: case MIR_SHR: case MIR_USHR:
        case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT:
        case MIR_CMP_LE: case MIR_CMP_GT: case MIR_CMP_GE:
            note_use(use, def, words, inst->as.binary.lhs);
            note_use(use, def, words, inst->as.binary.rhs);
            break;
        default:
            return false;
    }
    if (inst->result != MIR_VALUE_NONE) note_def(def, words, inst->result);
    return true;
}

static MirValueId phi_operand(const MirInst* phi, const MirBlock* pred) {
    if (!phi || !pred) return MIR_VALUE_NONE;
    for (int i = 0; i < phi->as.phi.n_edges; i++) {
        if (phi->as.phi.edges[i].block == pred) return phi->as.phi.edges[i].value;
    }
    return MIR_VALUE_NONE;
}

int mir_liveness_block_index(const MirLiveness* live, const MirBlock* block) {
    if (!live || !block) return -1;
    for (uint32_t i = 0; i < live->n_blocks; i++) {
        if (live->blocks[i] == block) return (int)i;
    }
    return -1;
}

bool mir_liveness_is_live_in(const MirLiveness* live, uint32_t block, MirValueId value) {
    if (!live || block >= live->n_blocks) return false;
    return bit_get(live->live_in + (size_t)block * live->words, live->words, value);
}

bool mir_liveness_is_live_out(const MirLiveness* live, uint32_t block, MirValueId value) {
    if (!live || block >= live->n_blocks) return false;
    return bit_get(live->live_out + (size_t)block * live->words, live->words, value);
}

void mir_liveness_release(MirLiveness* live) {
    if (!live) return;
    free(live->live_in);
    free(live->live_out);
    free(live->use);
    free(live->def);
    free(live->blocks);
    memset(live, 0, sizeof(*live));
}

bool mir_liveness_compute(MirFunction* func, MirLiveness* out) {
    uint32_t n_blocks = 0;
    uint32_t words;
    int rounds = 0;
    int limit;
    bool changed = true;
    if (!func || !out) return false;
    memset(out, 0, sizeof(*out));
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) n_blocks++;
    if (n_blocks == 0 || func->next_value_id == 0) return false;
    words = bit_words(func->next_value_id);
    if (words == 0) return false;
    out->func = func;
    out->n_values = func->next_value_id;
    out->n_blocks = n_blocks;
    out->words = words;
    out->blocks = (MirBlock**)calloc(n_blocks, sizeof(MirBlock*));
    out->live_in = (uint64_t*)calloc((size_t)n_blocks * words, sizeof(uint64_t));
    out->live_out = (uint64_t*)calloc((size_t)n_blocks * words, sizeof(uint64_t));
    out->use = (uint64_t*)calloc((size_t)n_blocks * words, sizeof(uint64_t));
    out->def = (uint64_t*)calloc((size_t)n_blocks * words, sizeof(uint64_t));
    if (!out->blocks || !out->live_in || !out->live_out || !out->use || !out->def) {
        mir_liveness_release(out);
        return false;
    }
    n_blocks = 0;
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        uint64_t* use = out->use + (size_t)n_blocks * words;
        uint64_t* def = out->def + (size_t)n_blocks * words;
        out->blocks[n_blocks] = bb;
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            if (!collect_inst(inst, use, def, words)) {
                mir_liveness_release(out);
                return false;
            }
        }
        n_blocks++;
    }
    limit = (int)out->n_blocks * (int)out->n_blocks + 2;
    while (changed && rounds < limit) {
        changed = false;
        rounds++;
        for (int bi = (int)out->n_blocks - 1; bi >= 0; bi--) {
            uint64_t* in = out->live_in + (size_t)bi * words;
            uint64_t* outb = out->live_out + (size_t)bi * words;
            uint64_t* use = out->use + (size_t)bi * words;
            uint64_t* def = out->def + (size_t)bi * words;
            uint64_t* next_out = (uint64_t*)calloc(words, sizeof(uint64_t));
            uint64_t* next_in = (uint64_t*)calloc(words, sizeof(uint64_t));
            MirBlock* bb = out->blocks[bi];
            if (!next_out || !next_in) {
                free(next_out);
                free(next_in);
                mir_liveness_release(out);
                return false;
            }
            for (int s = 0; s < bb->succ_count; s++) {
                int si = mir_liveness_block_index(out, bb->successors[s]);
                uint64_t* succ_in;
                if (si < 0) continue;
                succ_in = out->live_in + (size_t)si * words;
                for (uint32_t w = 0; w < words; w++) next_out[w] |= succ_in[w];
                for (MirInst* phi = bb->successors[s]->first;
                     phi && phi->opcode == MIR_PHI; phi = phi->next) {
                    MirValueId operand;
                    bit_clear(next_out, words, phi->result);
                    operand = phi_operand(phi, bb);
                    bit_set(next_out, words, operand);
                }
            }
            for (uint32_t w = 0; w < words; w++) {
                next_in[w] = use[w] | (next_out[w] & ~def[w]);
            }
            if (memcmp(outb, next_out, (size_t)words * sizeof(uint64_t)) != 0 ||
                memcmp(in, next_in, (size_t)words * sizeof(uint64_t)) != 0) {
                memcpy(outb, next_out, (size_t)words * sizeof(uint64_t));
                memcpy(in, next_in, (size_t)words * sizeof(uint64_t));
                changed = true;
            }
            free(next_out);
            free(next_in);
        }
    }
    if (changed) {
        mir_liveness_release(out);
        return false;
    }
    (void)bit_union;
    return true;
}
