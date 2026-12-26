#ifndef MIR_ARC_REPORT_H
#define MIR_ARC_REPORT_H

#include "mir.h"

/* What a reference counting pass that looks at one basic block at a time could
 * do about each retain. The analysis changes nothing, and a candidate is not
 * yet proven safe: see docs/research/arc-optimization-roadmap.md. */
typedef struct {
    int retains;
    int releases;
    int adjacent;     /* released again before anything can notice */
    int handover;     /* released after its only use, an argument of a call */
    int guard;        /* held during a call that only looks at it: mostly needed */
    int borrow;       /* only read until it is released, across stores or calls */
    int kept;         /* released in the block, but used in another way */
    int throwing;     /* the block ends to test for an exception first */
    int crossing;     /* released in another block, or by somebody else */
} MirArcCandidates;

MirArcCandidates mir_arc_candidates(const MirFunction* func);

/* One line for each function with retains, and a total. */
void mir_arc_report(const MirModule* module, FILE* out);

#endif
