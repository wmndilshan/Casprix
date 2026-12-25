#ifndef CASPRIX_MIR_REGALLOC_H
#define CASPRIX_MIR_REGALLOC_H

#include "compiler/ir/mir.h"
#include "compiler/ir/mir_liveness.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MIR_LOC_NONE = 0,
    MIR_LOC_REG,
    MIR_LOC_SPILL
} MirLocKind;

typedef struct MirLoc {
    MirLocKind kind;
    int reg;          /* index into the allocator register table */
    int spill;        /* spill slot index, or -1 */
    uint32_t disp;    /* rbp displacement of a spill slot, filled by the frame planner */
} MirLoc;

typedef struct MirRegAlloc {
    MirFunction* func;
    MirLoc* loc;              /* indexed by MirValueId */
    uint32_t n_values;
    int spill_count;
    int save_count;
    int save_reg[8];
    const char* save_name[8];
    int interval_count;
} MirRegAlloc;

const char* mir_regalloc_reg_name(int reg);
bool mir_regalloc_reg_callee_saved(int reg);
int mir_regalloc_pool_size(void);

bool mir_regalloc_run(MirFunction* func, MirRegAlloc* out);
void mir_regalloc_release(MirRegAlloc* alloc);
const MirLoc* mir_regalloc_loc(const MirRegAlloc* alloc, MirValueId value);

/* Does this instruction become a call and so clobber caller-saved registers? */
bool mir_regalloc_is_call(MirOpcode op);

/* Independent checks. Does not rerun allocation. */
bool mir_regalloc_verify(MirFunction* func, const MirLiveness* live,
                         const MirRegAlloc* alloc, const char** why);

#endif
