/*
 * Casprix Compiler — MIR Constant Evaluation Engine Implementation
 *
 * Interprets MIR instructions to evaluate constexpr functions
 * at compile time. Produces MirConstValue results that can be
 * folded back into the MIR as constants.
 */

#include "mir_consteval.h"
#include "integer_semantics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================================================================
 * Utility constructors
 * ================================================================ */

MirConstValue mir_cval_int(int64_t v) {
    return (MirConstValue){ .kind = MIR_CVAL_INT, .type = NULL, .as.i64 = v };
}

MirConstValue mir_cval_float(double v) {
    return (MirConstValue){ .kind = MIR_CVAL_FLOAT, .type = NULL, .as.f64 = v };
}

MirConstValue mir_cval_bool(bool v) {
    return (MirConstValue){ .kind = MIR_CVAL_BOOL, .type = NULL, .as.b = v };
}

MirConstValue mir_cval_void(void) {
    return (MirConstValue){ .kind = MIR_CVAL_VOID, .type = NULL };
}

/* ================================================================
 * Init / Destroy
 * ================================================================ */

void mir_consteval_init(MirConstEval* ce, MirModule* module) {
    memset(ce, 0, sizeof(MirConstEval));
    ce->module = module;
    ce->max_steps = MIR_CONSTEVAL_MAX_STEPS;
    ce->max_call_depth = 32;
    ce->slot_capacity = 256;
    ce->slots = calloc(ce->slot_capacity, sizeof(MirConstValue));
    ce->slot_count = 0;
}

void mir_consteval_destroy(MirConstEval* ce) {
    free(ce->slots);
    memset(ce, 0, sizeof(MirConstEval));
}

/* ================================================================
 * Eligibility check
 * ================================================================ */

bool mir_consteval_eligible(MirFunction* func) {
    if (!func || func->is_extern) return false;

    /* Walk all instructions looking for disqualifying ops */
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (MirInst* inst = bb->first; inst; inst = inst->next) {
            switch (inst->opcode) {
                /* Heap / I/O / extern — not constexpr */
                case MIR_OBJ_ALLOC:
                case MIR_ARC_RETAIN:
                case MIR_ARC_RELEASE:
                case MIR_CALL_INDIRECT:
                case MIR_METHOD_ADDR:
                    return false;

                /* Direct calls: only constexpr-eligible callees allowed */
                case MIR_CALL: {
                    MirModule* mod = func->parent;
                    MirFunction* callee = mir_module_find_function(mod, inst->as.call.func_name);
                    if (!callee || (!callee->is_constexpr && !mir_consteval_eligible(callee))) {
                        return false;
                    }
                    break;
                }

                default:
                    break;
            }
        }
    }
    return true;
}

/* ================================================================
 * Slot management
 * ================================================================ */

static void ensure_slot(MirConstEval* ce, MirValueId id) {
    if ((int)id >= ce->slot_capacity) {
        int new_cap = ce->slot_capacity * 2;
        if ((int)id >= new_cap) new_cap = (int)id + 64;
        ce->slots = realloc(ce->slots, new_cap * sizeof(MirConstValue));
        memset(ce->slots + ce->slot_capacity, 0,
               (new_cap - ce->slot_capacity) * sizeof(MirConstValue));
        ce->slot_capacity = new_cap;
    }
}

static MirConstValue* get_slot(MirConstEval* ce, MirValueId id) {
    ensure_slot(ce, id);
    return &ce->slots[id];
}

static void set_slot(MirConstEval* ce, MirValueId id, MirConstValue val) {
    ensure_slot(ce, id);
    ce->slots[id] = val;
}

/* ================================================================
 * Interpret a single instruction
 * ================================================================ */

bool mir_consteval_step(MirConstEval* ce, MirInst* inst) {
    ce->steps++;
    if (ce->steps > ce->max_steps) {
        ce->error_msg = "consteval: step limit exceeded (possible infinite loop)";
        return false;
    }

    MirValueId r = inst->result;

    switch (inst->opcode) {
        case MIR_CONST_INT:
        {
            MirConstValue value = mir_cval_int(inst->as.imm_i64);
            value.type = mir_function_value_type(ce->current_func, r);
            set_slot(ce, r, value);
            return true;
        }

        case MIR_CONST_FLOAT:
            set_slot(ce, r, mir_cval_float(inst->type && inst->type->kind == MIR_TYPE_F32
                ? (double)(float)inst->as.imm_f64 : inst->as.imm_f64));
            return true;

        case MIR_CONST_BOOL:
            set_slot(ce, r, mir_cval_bool(inst->as.imm_bool));
            return true;

        case MIR_CONST_STRING: {
            MirConstValue v = { .kind = MIR_CVAL_STRING, .as.str = inst->as.imm_string };
            set_slot(ce, r, v);
            return true;
        }

        case MIR_CONST_FUNC:
            ce->error_msg = "consteval: function addresses are not supported as compile-time values";
            return false;

        case MIR_CONST_NULL:
            set_slot(ce, r, (MirConstValue){ .kind = MIR_CVAL_NULL });
            return true;

        /* Integer arithmetic */
        case MIR_ADD: case MIR_SUB: case MIR_MUL: case MIR_DIV: case MIR_MOD: {
            MirConstValue* l = get_slot(ce, inst->as.binary.lhs);
            MirConstValue* rv = get_slot(ce, inst->as.binary.rhs);
            if (l->kind != MIR_CVAL_INT || rv->kind != MIR_CVAL_INT) {
                ce->error_msg = "consteval: integer arithmetic on non-integer";
                return false;
            }
            MirType* operand_type = mir_function_value_type(
                ce->current_func, inst->as.binary.lhs);
            unsigned width = (unsigned)mir_type_size(operand_type) * 8;
            bool is_unsigned = mir_type_is_unsigned(operand_type);
            uint64_t bits = 0;
            CpxIntStatus status = CPX_INT_OK;
            if (!cpx_int_width_valid(width)) status = CPX_INT_UNSUPPORTED_WIDTH;
            else if (inst->opcode == MIR_ADD) bits = cpx_int_add((uint64_t)l->as.i64, (uint64_t)rv->as.i64, width);
            else if (inst->opcode == MIR_SUB) bits = cpx_int_sub((uint64_t)l->as.i64, (uint64_t)rv->as.i64, width);
            else if (inst->opcode == MIR_MUL) bits = cpx_int_mul((uint64_t)l->as.i64, (uint64_t)rv->as.i64, width);
            else {
                CpxIntResult checked = cpx_int_divmod((uint64_t)l->as.i64,
                    (uint64_t)rv->as.i64, width, !is_unsigned, inst->opcode == MIR_MOD);
                status = checked.status;
                bits = checked.bits;
            }
            if (status != CPX_INT_OK) {
                ce->error_msg = status == CPX_INT_DIVISION_BY_ZERO ? "consteval: division by zero" :
                    status == CPX_INT_REMAINDER_BY_ZERO ? "consteval: modulo by zero" :
                    status == CPX_INT_SIGNED_OVERFLOW ? "consteval: signed division overflow" :
                    "consteval: unsupported or invalid integer operation";
                return false;
            }
            bits = cpx_int_normalize(bits, width, !is_unsigned);
            int64_t result = cpx_int_bits_to_i64(bits);
            MirConstValue value = mir_cval_int(result);
            value.type = mir_function_value_type(ce->current_func, r);
            set_slot(ce, r, value);
            return true;
        }

        /* Float arithmetic */
        case MIR_FADD: case MIR_FSUB: case MIR_FMUL: case MIR_FDIV: {
            MirConstValue* l = get_slot(ce, inst->as.binary.lhs);
            MirConstValue* rv = get_slot(ce, inst->as.binary.rhs);
            if (l->kind != MIR_CVAL_FLOAT || rv->kind != MIR_CVAL_FLOAT) {
                ce->error_msg = "consteval: float arithmetic on non-float";
                return false;
            }
            double result = 0;
            switch (inst->opcode) {
                case MIR_FADD: result = l->as.f64 + rv->as.f64; break;
                case MIR_FSUB: result = l->as.f64 - rv->as.f64; break;
                case MIR_FMUL: result = l->as.f64 * rv->as.f64; break;
                case MIR_FDIV: result = l->as.f64 / rv->as.f64; break;
                default: break;
            }
            set_slot(ce, r, mir_cval_float(result));
            return true;
        }

        /* Comparisons */
        case MIR_CMP_EQ: case MIR_CMP_NE: case MIR_CMP_LT:
        case MIR_CMP_LE: case MIR_CMP_GT: case MIR_CMP_GE: {
            MirConstValue* l = get_slot(ce, inst->as.binary.lhs);
            MirConstValue* rv = get_slot(ce, inst->as.binary.rhs);
            if (l->kind != MIR_CVAL_INT || rv->kind != MIR_CVAL_INT) {
                ce->error_msg = "consteval: comparison on non-integer";
                return false;
            }
            bool result = false;
            MirType* operand_type = mir_function_value_type(ce->current_func, inst->as.binary.lhs);
            unsigned width = (unsigned)mir_type_size(operand_type) * 8;
            bool is_unsigned = mir_type_is_unsigned(operand_type);
            if (!cpx_int_width_valid(width)) {
                ce->error_msg = "consteval: unsupported integer width";
                return false;
            }
            uint64_t lhs_bits = cpx_int_zero_extend(cpx_int_i64_to_bits(l->as.i64), width);
            uint64_t rhs_bits = cpx_int_zero_extend(cpx_int_i64_to_bits(rv->as.i64), width);
            switch (inst->opcode) {
                case MIR_CMP_EQ: result = lhs_bits == rhs_bits; break;
                case MIR_CMP_NE: result = lhs_bits != rhs_bits; break;
                case MIR_CMP_LT: result = cpx_int_compare(lhs_bits, rhs_bits, width, !is_unsigned) < 0; break;
                case MIR_CMP_LE: result = cpx_int_compare(lhs_bits, rhs_bits, width, !is_unsigned) <= 0; break;
                case MIR_CMP_GT: result = cpx_int_compare(lhs_bits, rhs_bits, width, !is_unsigned) > 0; break;
                case MIR_CMP_GE: result = cpx_int_compare(lhs_bits, rhs_bits, width, !is_unsigned) >= 0; break;
                default: break;
            }
            set_slot(ce, r, mir_cval_bool(result));
            return true;
        }

        /* Unary */
        case MIR_NEG: {
            MirConstValue* op = get_slot(ce, inst->as.unary.operand);
            if (op->kind == MIR_CVAL_INT) {
                MirType* type = mir_function_value_type(ce->current_func, inst->as.unary.operand);
                unsigned width = (unsigned)mir_type_size(type) * 8;
                if (!cpx_int_width_valid(width)) { ce->error_msg = "consteval: unsupported integer width"; return false; }
                uint64_t bits = cpx_int_normalize(cpx_int_negate((uint64_t)op->as.i64, width),
                    width, !mir_type_is_unsigned(type));
                int64_t result = cpx_int_bits_to_i64(bits);
                set_slot(ce, r, mir_cval_int(result));
            } else { ce->error_msg = "consteval: neg on non-integer"; return false; }
            return true;
        }
        case MIR_FNEG: {
            MirConstValue* op = get_slot(ce, inst->as.unary.operand);
            if (op->kind == MIR_CVAL_FLOAT) set_slot(ce, r, mir_cval_float(-op->as.f64));
            else { ce->error_msg = "consteval: fneg on non-float"; return false; }
            return true;
        }
        case MIR_LOGIC_NOT: {
            MirConstValue* op = get_slot(ce, inst->as.unary.operand);
            if (op->kind == MIR_CVAL_BOOL) set_slot(ce, r, mir_cval_bool(!op->as.b));
            else { ce->error_msg = "consteval: not on non-bool"; return false; }
            return true;
        }

        /* Bitwise */
        case MIR_BAND: case MIR_BOR: case MIR_BXOR: case MIR_SHL: case MIR_SHR: case MIR_USHR: {
            MirConstValue* l = get_slot(ce, inst->as.binary.lhs);
            MirConstValue* rv = get_slot(ce, inst->as.binary.rhs);
            if (l->kind != MIR_CVAL_INT || rv->kind != MIR_CVAL_INT) {
                ce->error_msg = "consteval: bitwise on non-integer";
                return false;
            }
            uint64_t lhs_bits = cpx_int_i64_to_bits(l->as.i64);
            uint64_t rhs_bits = cpx_int_i64_to_bits(rv->as.i64);
            MirType* operand_type = mir_function_value_type(ce->current_func, inst->as.binary.lhs);
            unsigned width = (unsigned)mir_type_size(operand_type) * 8;
            if (!cpx_int_width_valid(width)) {
                ce->error_msg = "consteval: unsupported integer width";
                return false;
            }
            bool is_unsigned = mir_type_is_unsigned(operand_type);
            uint64_t result_bits = 0;
            switch (inst->opcode) {
                case MIR_BAND: result_bits = cpx_int_bitwise(lhs_bits, rhs_bits, width, '&'); break;
                case MIR_BOR:  result_bits = cpx_int_bitwise(lhs_bits, rhs_bits, width, '|'); break;
                case MIR_BXOR: result_bits = cpx_int_bitwise(lhs_bits, rhs_bits, width, '^'); break;
                case MIR_SHL: case MIR_SHR: case MIR_USHR: {
                    bool arithmetic = inst->opcode == MIR_SHR && !is_unsigned;
                    CpxIntResult shifted = cpx_int_shift((uint64_t)l->as.i64, rv->as.i64,
                        width, arithmetic, inst->opcode == MIR_SHL);
                    if (shifted.status != CPX_INT_OK) {
                        ce->error_msg = "consteval: invalid shift count or width";
                        return false;
                    }
                    result_bits = cpx_int_normalize(shifted.bits, width, !is_unsigned);
                    break;
                }
                default: break;
            }
            result_bits = cpx_int_normalize(result_bits, width, !is_unsigned);
            int64_t result = cpx_int_bits_to_i64(result_bits);
            set_slot(ce, r, mir_cval_int(result));
            return true;
        }

        case MIR_BNOT: {
            MirConstValue* operand = get_slot(ce, inst->as.unary.operand);
            if (operand->kind != MIR_CVAL_INT) {
                ce->error_msg = "consteval: bitwise not on non-integer";
                return false;
            }
            MirType* type = mir_function_value_type(ce->current_func, inst->as.unary.operand);
            unsigned width = (unsigned)mir_type_size(type) * 8;
            if (!cpx_int_width_valid(width)) {
                ce->error_msg = "consteval: unsupported integer width";
                return false;
            }
            uint64_t bits = cpx_int_bitwise(cpx_int_i64_to_bits(operand->as.i64), 0, width, '~');
            bits = cpx_int_normalize(bits, width, !mir_type_is_unsigned(type));
            set_slot(ce, r, mir_cval_int(cpx_int_bits_to_i64(bits)));
            return true;
        }

        /* Type conversions */
        case MIR_SITOFP: case MIR_FPTOSI: case MIR_ZEXT: case MIR_SEXT:
        case MIR_TRUNC: case MIR_CAST: {
            MirConstValue* op = get_slot(ce, inst->as.unary.operand);
            MirType* from = mir_function_value_type(ce->current_func, inst->as.unary.operand);
            MirType* to = inst->as.unary.target_type;
            unsigned width = (unsigned)mir_type_size(to) * 8;
            MirConstValue number;
            if (op->kind == MIR_CVAL_BOOL) {
                number = mir_cval_int(op->as.b);
                op = &number;
            }
            if (op->kind == MIR_CVAL_INT && mir_type_is_float(to)) {
                set_slot(ce, r, mir_cval_float(cpx_int_to_double(cpx_int_i64_to_bits(op->as.i64),
                    !mir_type_is_unsigned(from), to->kind == MIR_TYPE_F32)));
            } else if (op->kind == MIR_CVAL_FLOAT && mir_type_is_float(to)) {
                set_slot(ce, r, mir_cval_float(to->kind == MIR_TYPE_F32
                    ? (double)(float)op->as.f64 : op->as.f64));
            } else if (mir_type_is_integer(to) && cpx_int_width_valid(width) &&
                       (op->kind == MIR_CVAL_INT || op->kind == MIR_CVAL_FLOAT)) {
                uint64_t bits = op->kind == MIR_CVAL_FLOAT
                    ? cpx_int_from_double(op->as.f64, width, !mir_type_is_unsigned(to))
                    : cpx_int_i64_to_bits(op->as.i64);
                if (inst->opcode == MIR_ZEXT && mir_type_is_integer(from))
                    bits = cpx_int_normalize(bits, (unsigned)mir_type_size(from) * 8, false);
                else if (inst->opcode == MIR_SEXT && mir_type_is_integer(from))
                    bits = cpx_int_normalize(bits, (unsigned)mir_type_size(from) * 8, true);
                bits = cpx_int_normalize(bits, width, !mir_type_is_unsigned(to));
                set_slot(ce, r, mir_cval_int(cpx_int_bits_to_i64(bits)));
            } else { ce->error_msg = "consteval: unsupported conversion"; return false; }
            return true;
        }

        /* Memory: alloca → create an aggregate slot */
        case MIR_ALLOCA:
            /* Consteval allocas are simulated as value slots */
            set_slot(ce, r, (MirConstValue){ .kind = MIR_CVAL_INT, .as.i64 = 0 });
            return true;

        /* Memory: load/store — simplified: treat value IDs as addresses */
        case MIR_LOAD: {
            MirConstValue* ptr = get_slot(ce, inst->as.mem.ptr);
            /* In consteval, "loading" from an alloca slot just copies the value */
            set_slot(ce, r, *ptr);
            return true;
        }
        case MIR_STORE: {
            MirConstValue* val = get_slot(ce, inst->as.mem.value);
            /* Store into the alloca slot */
            set_slot(ce, inst->as.mem.ptr, *val);
            return true;
        }

        /* Copy / move */
        case MIR_COPY: case MIR_MOVE: {
            MirConstValue* src = get_slot(ce, inst->as.transfer.source);
            set_slot(ce, r, *src);
            return true;
        }

        /* NOP / debugloc — skip */
        case MIR_NOP:
        case MIR_DEBUGLOC:
            return true;

        /* Unsupported in consteval */
        default:
            ce->error_msg = "consteval: unsupported instruction";
            return false;
    }
}

/* ================================================================
 * Evaluate a function call
 * ================================================================ */

bool mir_consteval_call(MirConstEval* ce, MirFunction* func,
                        MirConstValue* args, int n_args,
                        MirConstValue* out_result) {
    if (!func || func->is_extern) {
        ce->error_msg = "consteval: cannot evaluate extern function";
        return false;
    }
    if (ce->call_depth >= ce->max_call_depth) {
        ce->error_msg = "consteval: maximum call depth exceeded";
        return false;
    }

    MirFunction* previous_func = ce->current_func;
    ce->current_func = func;
    ce->call_depth++;

    /* Set up parameter slots */
    for (int i = 0; i < n_args && i < func->param_count; i++) {
        ensure_slot(ce, func->params[i].value_id);
        ce->slots[func->params[i].value_id] = args[i];
        ce->slots[func->params[i].value_id].type =
            mir_function_value_type(func, func->params[i].value_id);
    }

    /* Interpret basic blocks: follow the CFG */
    MirBlock* current = func->entry_block;
    while (current) {
        for (MirInst* inst = current->first; inst; inst = inst->next) {
            /* Handle control flow specially */
            if (inst->opcode == MIR_BR) {
                current = inst->as.br.target;
                goto next_block;
            }
            if (inst->opcode == MIR_CONDBR) {
                MirConstValue* cond = get_slot(ce, inst->as.condbr.cond);
                if (cond->kind != MIR_CVAL_BOOL) {
                    ce->error_msg = "consteval: condbr on non-bool";
                    ce->call_depth--;
                    ce->current_func = previous_func;
                    return false;
                }
                current = cond->as.b ? inst->as.condbr.true_bb : inst->as.condbr.false_bb;
                goto next_block;
            }
            if (inst->opcode == MIR_RET) {
                MirConstValue* val = get_slot(ce, inst->as.ret.value);
                *out_result = *val;
                ce->call_depth--;
                ce->current_func = previous_func;
                return true;
            }
            if (inst->opcode == MIR_RET_VOID) {
                *out_result = mir_cval_void();
                ce->call_depth--;
                ce->current_func = previous_func;
                return true;
            }

            /* Handle nested calls */
            if (inst->opcode == MIR_CALL) {
                MirFunction* callee = mir_module_find_function(ce->module, inst->as.call.func_name);
                if (!callee) {
                    ce->error_msg = "consteval: unknown function in call";
                    ce->call_depth--;
                    ce->current_func = previous_func;
                    return false;
                }
                int nca = inst->as.call.n_args;
                MirConstValue* call_args = (MirConstValue*)malloc(
                    (size_t)(nca > 0 ? nca : 1) * sizeof(*call_args));
                for (int i = 0; i < nca; i++) {
                    call_args[i] = *get_slot(ce, inst->as.call.args[i]);
                }
                MirConstValue call_result;
                bool known = mir_consteval_call(ce, callee, call_args, nca, &call_result);
                free(call_args);
                if (!known) {
                    ce->call_depth--;
                    ce->current_func = previous_func;
                    return false;
                }
                if (inst->result != MIR_VALUE_NONE) {
                    set_slot(ce, inst->result, call_result);
                }
                continue;
            }

            /* Regular instruction */
            if (!mir_consteval_step(ce, inst)) {
                ce->call_depth--;
                ce->current_func = previous_func;
                return false;
            }
        }
        /* Block fell through without terminator — shouldn't happen */
        ce->error_msg = "consteval: block without terminator";
        ce->call_depth--;
        ce->current_func = previous_func;
        return false;

    next_block:
        continue;
    }

    ce->error_msg = "consteval: reached null block";
    ce->call_depth--;
    ce->current_func = previous_func;
    return false;
}
