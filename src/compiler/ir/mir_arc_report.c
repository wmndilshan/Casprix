#include "mir_arc_report.h"

#include <string.h>

static bool can_release_objects(MirOpcode op) {
    return op == MIR_CALL || op == MIR_CALL_INDIRECT || op == MIR_STORE ||
           op == MIR_OBJ_ALLOC || op == MIR_ARC_RELEASE || op == MIR_DROP;
}

static bool is_exception_test(const MirInst* inst) {
    return inst->opcode == MIR_GLOBAL_ADDR && inst->as.global_name &&
           strcmp(inst->as.global_name, "__casprix.exception_id") == 0;
}

static void classify(const MirInst* retain, MirArcCandidates* count) {
    const MirValueId object = retain->as.refop.ptr;
    int calls_with_object = 0, other_uses = 0, uses_after_call = 0, barriers = 0;
    bool tests_exception = false;

    for (MirInst* inst = retain->next; inst; inst = inst->next) {
        if (inst->opcode == MIR_ARC_RELEASE && inst->as.refop.ptr == object) {
            if (calls_with_object == 0 && other_uses == 0 && barriers == 0) count->adjacent++;
            else if (calls_with_object == 1 && other_uses == 0 && uses_after_call == 0) {
                if (retain->as.refop.for_callee) count->handover++;
                else count->guard++;
            }
            else if (calls_with_object == 0 && other_uses == 0) count->borrow++;
            else count->kept++;
            return;
        }
        if (is_exception_test(inst)) tests_exception = true;
        if (can_release_objects(inst->opcode)) barriers++;
        if (!mir_inst_uses(inst, object)) continue;
        if (calls_with_object > 0) uses_after_call++;
        if (inst->opcode == MIR_CALL || inst->opcode == MIR_CALL_INDIRECT) calls_with_object++;
        else if (inst->opcode != MIR_GET_FIELD_PTR && inst->opcode != MIR_GET_ELEM_PTR &&
                 inst->opcode != MIR_LOAD)
            other_uses++; /* Stored, returned, retained again, compared. */
    }
    if (tests_exception && calls_with_object > 0) count->throwing++;
    else count->crossing++;
}

MirArcCandidates mir_arc_candidates(const MirFunction* func) {
    MirArcCandidates count = {0};
    if (!func || func->is_extern) return count;
    for (const MirBlock* bb = func->block_list; bb; bb = bb->next_block) {
        for (const MirInst* inst = bb->first; inst; inst = inst->next) {
            if (inst->opcode == MIR_ARC_RELEASE) count.releases++;
            if (inst->opcode != MIR_ARC_RETAIN) continue;
            count.retains++;
            classify(inst, &count);
        }
    }
    return count;
}

static void print_line(FILE* out, const char* name, const MirArcCandidates* c) {
    fprintf(out, "ARC %s: retains=%d releases=%d adjacent=%d handover=%d guard=%d borrow=%d "
                 "kept=%d throwing=%d crossing=%d\n",
            name, c->retains, c->releases, c->adjacent, c->handover, c->guard, c->borrow,
            c->kept, c->throwing, c->crossing);
}

void mir_arc_report(const MirModule* module, FILE* out) {
    MirArcCandidates total = {0};
    if (!module || !out) return;
    for (const MirFunction* func = module->func_list; func; func = func->next_func) {
        const MirArcCandidates one = mir_arc_candidates(func);
        if (one.retains > 0) print_line(out, func->name, &one);
        total.retains += one.retains;
        total.releases += one.releases;
        total.adjacent += one.adjacent;
        total.handover += one.handover;
        total.guard += one.guard;
        total.borrow += one.borrow;
        total.kept += one.kept;
        total.throwing += one.throwing;
        total.crossing += one.crossing;
    }
    print_line(out, "total", &total);
}
