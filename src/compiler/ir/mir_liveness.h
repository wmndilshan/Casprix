#ifndef CASPRIX_MIR_LIVENESS_H
#define CASPRIX_MIR_LIVENESS_H

#include "compiler/ir/mir.h"
#include <stdbool.h>
#include <stdint.h>

/* CFG liveness for one MIR function. Bitsets are indexed by MirValueId.
 * PHI results are defined in their block. PHI operands are uses on the
 * predecessor edge, not uses inside the successor. */
typedef struct MirLiveness {
    MirFunction* func;
    uint32_t n_values;
    uint32_t n_blocks;
    uint32_t words;
    uint64_t* live_in;
    uint64_t* live_out;
    uint64_t* use;
    uint64_t* def;
    MirBlock** blocks;
} MirLiveness;

bool mir_liveness_compute(MirFunction* func, MirLiveness* out);
void mir_liveness_release(MirLiveness* live);
bool mir_liveness_is_live_in(const MirLiveness* live, uint32_t block, MirValueId value);
bool mir_liveness_is_live_out(const MirLiveness* live, uint32_t block, MirValueId value);
int mir_liveness_block_index(const MirLiveness* live, const MirBlock* block);

#endif
