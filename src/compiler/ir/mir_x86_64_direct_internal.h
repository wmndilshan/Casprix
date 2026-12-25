/*
 * Internal ABI, object-layout, and frame-planning interface shared between
 * mir_x86_64_direct_frame.c and mir_x86_64_direct.c.
 * Not part of the public compiler API.
 */
#ifndef CASPRIX_MIR_X86_64_DIRECT_INTERNAL_H
#define CASPRIX_MIR_X86_64_DIRECT_INTERNAL_H

#include "compiler/ir/mir_x86_64_direct.h"
#include "compiler/ir/mir_regalloc.h"

bool mir_direct_align_up_size(size_t value, size_t align, size_t* out);
bool mir_direct_object_measure(MirType* type, int count,
                               size_t* size_out, size_t* align_out);
bool mir_direct_field_byte_offset(MirType* st, int index, size_t* offset_out);
int mir_direct_call_marshal_slots(const MirFunction* func);
bool mir_direct_plan_allocated_frame(MirFunction* func, MirRegAlloc* alloc,
                                     size_t* end_out, size_t* alloca_disp);

#endif /* CASPRIX_MIR_X86_64_DIRECT_INTERNAL_H */
