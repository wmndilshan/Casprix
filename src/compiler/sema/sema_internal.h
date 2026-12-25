/* Shared between the semantic analysis modules. Code outside
 * src/compiler/sema uses semantic.h. */
#ifndef SEMA_INTERNAL_H
#define SEMA_INTERNAL_H

#include "compiler/sema/semantic.h"
#include "compiler/sema/drop_planner.h"
#include "compiler/sema/escape_analysis.h"
#include "compiler/sema/linear_view.h"
#include "compiler/sema/ownership_check.h"

/* What the memory-model checks know about the function being analyzed. */
struct SemaMemory {
    EscapeAnalyzer   escape;
    DropPlanner      drops;
    OwnershipChecker ownership;
    /* StringView bindings of the function. Escape promotion runs after the
     * local scopes are gone and recovers the view/parent pairs from here. */
    LinearViewLog    views;
};

#endif
