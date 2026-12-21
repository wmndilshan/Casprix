/*
 * Internal interface shared between mir_lower.c and mir_lower_ownership.c.
 * Not part of the public compiler API.
 */
#ifndef MIR_LOWER_INTERNAL_H
#define MIR_LOWER_INTERNAL_H

#include "mir_lower.h"

/* Returns true if (dt, class_name) represents an ARC-managed heap slot.
 * Enum classes are excluded. */
bool mir_lower_type_is_arc_class(MirLowerCtx* ctx, DataType dt,
                                 const char* class_name);

/* Track an owned ARC slot in the current lexical scope for cleanup. */
void mir_lower_arc_owned_push(MirLowerCtx* ctx, MirValueId alloca_id);
void mir_lower_arc_owned_mark_moved(MirLowerCtx* ctx, MirValueId alloca_id);
void mir_lower_arc_owned_mark_unmoved(MirLowerCtx* ctx, MirValueId alloca_id);

/* Release a single owned slot or all unmoved owned slots at scope_depth >= min_depth.
 * skip_alloca is omitted when ownership is transferred (e.g., return). */
void mir_lower_emit_arc_release_slot(MirLowerCtx* ctx, MirValueId alloca_id);
void mir_lower_emit_arc_releases_from(MirLowerCtx* ctx, int min_depth,
                                      MirValueId skip_alloca);

/* Pop tracked ownership entries deeper than new_depth and update arc_scope_depth. */
void mir_lower_arc_scope_pop_to(MirLowerCtx* ctx, int new_depth);

/* True when evaluating expr yields a fresh strong reference (+1) without
 * requiring an additional retain at the destination store. */
bool mir_lower_expr_transfers_fresh_arc(Expr* expr);

/* Store value into an ARC-managed slot (local or field), retaining first
 * when !value_is_fresh, then releasing the previous occupant. */
void mir_lower_store_arc_owned(MirLowerCtx* ctx, MirValueId slot_ptr,
                               MirValueId value, bool value_is_fresh);

#endif /* MIR_LOWER_INTERNAL_H */
