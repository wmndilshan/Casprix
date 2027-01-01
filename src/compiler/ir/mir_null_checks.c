/* Removes the null check of a field pointer where the object cannot be null:
 * it was created here, or an earlier check on every path has passed. */
#include <stdlib.h>
#include "compiler/ir/mir_mem2reg.h"
#include "compiler/ir/mir_opt.h"

typedef struct {
    MirBlock* block;
    int       child;
    int       proven_before; /* entries of `proven` when the block was entered */
} Visit;

static MirValueId origin(MirInst* const* defs, MirValueId value) {
    const MirInst* def = defs[value];
    while (def && (def->opcode == MIR_COPY || def->opcode == MIR_MOVE)) {
        value = def->as.transfer.source;
        def = defs[value];
    }
    return value;
}

int mir_pass_null_checks(MirFunction* func) {
    int removed = 0, depth = 0, proven_count = 0;
    MirInst** defs;
    bool* known;
    MirValueId* proven; /* in the order of discovery, to forget them on the way up */
    Visit* path;
    if (func->is_extern || !func->entry_block) return 0;

    mir_remove_unreachable_blocks(func);
    mir_compute_dominators(func);
    defs = calloc(func->next_value_id + 1, sizeof(*defs));
    known = calloc(func->next_value_id + 1, sizeof(*known));
    proven = calloc(func->next_value_id + 1, sizeof(*proven));
    path = calloc((size_t)func->block_count + 1, sizeof(*path));
    if (!defs || !known || !proven || !path) abort();
    for (MirBlock* bb = func->block_list; bb; bb = bb->next_block)
        for (MirInst* inst = bb->first; inst; inst = inst->next)
            if (inst->result != MIR_VALUE_NONE) defs[inst->result] = inst;

    path[depth++].block = func->entry_block;
    while (depth > 0) {
        Visit* at = &path[depth - 1];
        if (at->child == 0) {
            at->proven_before = proven_count;
            for (MirInst* inst = at->block->first; inst; inst = inst->next) {
                MirValueId object;
                if (inst->opcode != MIR_GET_FIELD_PTR || !inst->as.gep.checked) continue;
                object = origin(defs, inst->as.gep.base);
                if (known[object] || (defs[object] && defs[object]->opcode == MIR_OBJ_ALLOC)) {
                    inst->as.gep.checked = false;
                    removed++;
                } else {
                    known[object] = true;
                    proven[proven_count++] = object;
                }
            }
        }
        if (at->child < at->block->dom_child_count) {
            path[depth] = (Visit){ at->block->dom_children[at->child++], 0, 0 };
            depth++;
        } else {
            while (proven_count > at->proven_before) known[proven[--proven_count]] = false;
            depth--;
        }
    }
    free(defs);
    free(known);
    free(proven);
    free(path);
    return removed;
}
