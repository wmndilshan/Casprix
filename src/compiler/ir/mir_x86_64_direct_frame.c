/*
 * Casprix Compiler — Direct x86-64 ABI, Layout, and Frame Planning
 *
 * Extracted from mir_x86_64_direct.c. Defines the host integer ABI descriptor,
 * outgoing call area computation, supported object/pointer layout checks,
 * struct field offset calculation, call-argument marshal slot count, and
 * linear-scan frame layout planning.
 */

#include "compiler/ir/mir_x86_64_direct_internal.h"

#include <string.h>

#if defined(_WIN32)
static const MirX86_64DirectAbi DIRECT_HOST_ABI = {
    "win64", 4, {"rcx", "rdx", "r8", "r9", NULL, NULL}, 32, 48
};
#else
static const MirX86_64DirectAbi DIRECT_HOST_ABI = {
    "sysv", 6, {"rdi", "rsi", "rdx", "rcx", "r8", "r9"}, 0, 16
};
#endif

const MirX86_64DirectAbi* mir_x86_64_direct_host_abi(void) {
    return &DIRECT_HOST_ABI;
}

bool mir_x86_64_direct_needs_failure_call(const MirFunction* func) {
    if (!func) return false;
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->opcode == MIR_DIV || inst->opcode == MIR_MOD ||
                inst->opcode == MIR_SHL || inst->opcode == MIR_SHR ||
                inst->opcode == MIR_USHR)
                return true;
        }
    }
    return false;
}

bool mir_x86_64_direct_compute_frame_with_outgoing(size_t slot_bytes,
                                                   size_t outgoing,
                                                   size_t* frame_out) {
    size_t need;
    size_t aligned;
    if (frame_out) *frame_out = 0;
    if (outgoing == SIZE_MAX || slot_bytes > SIZE_MAX - outgoing) {
        if (frame_out) *frame_out = SIZE_MAX;
        return false;
    }
    need = slot_bytes + outgoing;
    if (need > SIZE_MAX - 15u) {
        if (frame_out) *frame_out = SIZE_MAX;
        return false;
    }
    aligned = (need + 15u) & ~(size_t)15u;
    if (frame_out) *frame_out = aligned;
    return slot_bytes <= (size_t)MIR_X86_64_DIRECT_FRAME_LIMIT &&
           aligned <= (size_t)MIR_X86_64_DIRECT_FRAME_LIMIT;
}

bool mir_x86_64_direct_compute_frame(size_t slot_bytes, bool reserve_call,
                                     size_t* frame_out) {
    return mir_x86_64_direct_compute_frame_with_outgoing(
        slot_bytes,
        reserve_call ? (size_t)MIR_X86_64_DIRECT_CALL_RESERVE : 0,
        frame_out);
}

size_t mir_x86_64_direct_outgoing_bytes(const MirFunction* func) {
    const MirX86_64DirectAbi* abi = &DIRECT_HOST_ABI;
    int max_stack = 0;
    bool user_call = false;
    bool failure;
    size_t bytes;
    if (!func) return 0;
    failure = mir_x86_64_direct_needs_failure_call(func);
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            int stack;
            if (inst->opcode == MIR_OBJ_ALLOC || inst->opcode == MIR_CONST_STRING ||
                inst->opcode == MIR_ARC_RETAIN || inst->opcode == MIR_ARC_RELEASE ||
                inst->opcode == MIR_DROP) {
                user_call = true;
                continue;
            }
            if (inst->opcode != MIR_CALL || inst->as.call.n_args <= abi->reg_arg_count)
                continue;
            user_call = true;
            stack = inst->as.call.n_args - abi->reg_arg_count;
            if (stack > max_stack) max_stack = stack;
        }
    }
    for (const MirBlock* bb = func->block_list; bb && !user_call; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->opcode == MIR_CALL || inst->opcode == MIR_OBJ_ALLOC ||
                inst->opcode == MIR_CONST_STRING ||
                inst->opcode == MIR_ARC_RETAIN || inst->opcode == MIR_ARC_RELEASE ||
                inst->opcode == MIR_DROP)
                user_call = true;
        }
    }
    if (!user_call && !failure) return 0;
    if ((size_t)max_stack > (SIZE_MAX / 8u)) return SIZE_MAX;
    if ((size_t)abi->shadow_bytes > SIZE_MAX - (size_t)max_stack * 8u) return SIZE_MAX;
    bytes = (size_t)abi->shadow_bytes + (size_t)max_stack * 8u;
    if (failure && bytes < (size_t)MIR_X86_64_DIRECT_CALL_RESERVE)
        bytes = (size_t)MIR_X86_64_DIRECT_CALL_RESERVE;
    if (bytes > SIZE_MAX - 15u) return SIZE_MAX;
    if (bytes == 0) return 0;
    return (bytes + 15u) & ~(size_t)15u;
}

bool mir_direct_align_up_size(size_t value, size_t align, size_t* out) {
    size_t mask;
    if (!out || align == 0 || (align & (align - 1u)) != 0) return false;
    mask = align - 1u;
    if (value > SIZE_MAX - mask) return false;
    *out = (value + mask) & ~mask;
    return true;
}

static bool object_scalar(MirType* type) {
    return type && (type->kind == MIR_TYPE_BOOL || mir_type_is_integer(type));
}

bool mir_x86_64_direct_supported_object(MirType* type) {
    int i;
    if (!type) return false;
    if (object_scalar(type)) return mir_type_size(type) > 0 && mir_type_align(type) > 0;
    /* Class values are ptr i8. A class local is an alloca of that pointer,
     * so the slot itself is a supported object. A borrow of the local is a
     * reference to the slot address, which is already a supported pointer. */
    if (type->kind == MIR_TYPE_PTR && type->as.ptr.pointee &&
        (type->as.ptr.pointee->kind == MIR_TYPE_I8 ||
         type->as.ptr.pointee->kind == MIR_TYPE_U8))
        return mir_type_size(type) > 0 && mir_type_align(type) > 0;
    if ((type->kind == MIR_TYPE_REF || type->kind == MIR_TYPE_MUT_REF) &&
        mir_x86_64_direct_supported_pointer(type->as.ref.pointee))
        return true;
    if (type->kind == MIR_TYPE_ARRAY) {
        if (type->as.array.count < 1 || !object_scalar(type->as.array.elem)) return false;
        if (mir_type_size(type->as.array.elem) <= 0) return false;
        if ((size_t)mir_type_size(type->as.array.elem) >
            SIZE_MAX / (size_t)type->as.array.count) return false;
        return true;
    }
    if (type->kind != MIR_TYPE_STRUCT || type->as.strct.n_fields < 1 ||
        !type->as.strct.fields) return false;
    for (i = 0; i < type->as.strct.n_fields; i++) {
        MirType* field = type->as.strct.fields[i];
        if (!object_scalar(field) &&
            !(field && field->kind == MIR_TYPE_ARRAY &&
              field->as.array.count >= 1 && object_scalar(field->as.array.elem)))
            return false;
    }
    return type->as.strct.size > 0 && type->as.strct.align > 0;
}

bool mir_x86_64_direct_supported_pointer(MirType* type) {
    return type && type->kind == MIR_TYPE_PTR &&
           mir_x86_64_direct_supported_object(type->as.ptr.pointee);
}

bool mir_direct_object_measure(MirType* type, int count,
                               size_t* size_out, size_t* align_out) {
    size_t bytes;
    size_t align;
    if (!mir_x86_64_direct_supported_object(type) || count < 1) return false;
    if (type->kind == MIR_TYPE_ARRAY) {
        size_t elem = (size_t)mir_type_size(type->as.array.elem);
        align = (size_t)mir_type_align(type->as.array.elem);
        if (elem == 0 || (size_t)type->as.array.count > SIZE_MAX / elem) return false;
        bytes = elem * (size_t)type->as.array.count;
    } else {
        bytes = (size_t)mir_type_size(type);
        align = (size_t)mir_type_align(type);
    }
    if (bytes == 0 || align == 0 || align > 16u || (align & (align - 1u)) != 0)
        return false;
    if (bytes > SIZE_MAX / (size_t)count) return false;
    if (size_out) *size_out = bytes * (size_t)count;
    if (align_out) *align_out = align;
    return true;
}

static int count_phis_local(const MirBlock* block) {
    int n = 0;
    for (const MirInst* inst = block ? block->first : NULL;
         inst && inst->opcode == MIR_PHI; inst = inst->next) n++;
    return n;
}

int mir_direct_call_marshal_slots(const MirFunction* func) {
    const MirX86_64DirectAbi* abi = &DIRECT_HOST_ABI;
    int max_regs = 0;
    if (!func) return 0;
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            int regs;
            if (inst->opcode == MIR_OBJ_ALLOC) regs = 4;
            else if (inst->opcode == MIR_CONST_STRING ||
                     inst->opcode == MIR_ARC_RETAIN || inst->opcode == MIR_ARC_RELEASE ||
                     inst->opcode == MIR_DROP)
                regs = 1;
            else if (inst->opcode != MIR_CALL) continue;
            else regs = inst->as.call.n_args < abi->reg_arg_count
                ? inst->as.call.n_args : abi->reg_arg_count;
            if (regs > max_regs) max_regs = regs;
        }
    }
    return max_regs;
}

bool mir_direct_plan_allocated_frame(MirFunction* func, MirRegAlloc* alloc,
                                     size_t* end_out, size_t* alloca_disp) {
    int max_phis = 0;
    int marshal;
    size_t end;
    if (end_out) *end_out = 0;
    if (!func || !alloc) return false;
    if (!mir_regalloc_run(func, alloc)) return false;
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        int n = count_phis_local(bb);
        if (n > max_phis) max_phis = n;
    }
    marshal = mir_direct_call_marshal_slots(func);
    if (alloc->save_count < 0 || alloc->spill_count < 0 || max_phis < 0 || marshal < 0) {
        mir_regalloc_release(alloc);
        return false;
    }
    if ((size_t)alloc->save_count > SIZE_MAX / 8u ||
        (size_t)alloc->spill_count > SIZE_MAX / 8u ||
        (size_t)max_phis > SIZE_MAX / 8u ||
        (size_t)marshal > SIZE_MAX / 8u)
        return false;
    end = ((size_t)alloc->save_count + (size_t)alloc->spill_count +
           (size_t)max_phis + (size_t)marshal) * 8u;
    for (MirValueId v = 1; v < alloc->n_values; v++) {
        if (alloc->loc[v].kind == MIR_LOC_SPILL) {
            uint32_t disp = (uint32_t)(alloc->save_count + 1 + alloc->loc[v].spill) * 8u;
            alloc->loc[v].disp = disp;
        }
    }
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            size_t size = 0;
            size_t align = 0;
            size_t top = 0;
            if (inst->opcode != MIR_ALLOCA) continue;
            if (bb != func->entry_block) return false;
            if (!mir_direct_object_measure(inst->as.alloca.alloc_type, inst->as.alloca.count,
                                           &size, &align))
                return false;
            if (size > SIZE_MAX - end) return false;
            if (!mir_direct_align_up_size(end + size, align, &top)) return false;
            if (alloca_disp && inst->result < func->next_value_id)
                alloca_disp[inst->result] = top;
            end = top;
        }
    }
    if (end_out) *end_out = end;
    return true;
}

bool mir_x86_64_direct_local_end(const MirFunction* func, size_t* end_out) {
    MirRegAlloc alloc;
    bool ok;
    if (end_out) *end_out = 0;
    if (!func) return false;
    memset(&alloc, 0, sizeof(alloc));
    ok = mir_direct_plan_allocated_frame((MirFunction*)func, &alloc, end_out, NULL);
    mir_regalloc_release(&alloc);
    return ok;
}

bool mir_direct_field_byte_offset(MirType* st, int index, size_t* offset_out) {
    size_t cursor = 0;
    int i;
    if (!st || st->kind != MIR_TYPE_STRUCT || index < 0 || index >= st->as.strct.n_fields)
        return false;
    for (i = 0; i <= index; i++) {
        size_t align = (size_t)mir_type_align(st->as.strct.fields[i]);
        size_t size = (size_t)mir_type_size(st->as.strct.fields[i]);
        size_t aligned = 0;
        if (!mir_direct_align_up_size(cursor, align, &aligned)) return false;
        if (i == index) {
            if (offset_out) *offset_out = aligned;
            return true;
        }
        if (size > SIZE_MAX - aligned) return false;
        cursor = aligned + size;
    }
    return false;
}
