/* CFG liveness, linear-scan allocation, and independent verifier fixtures.
 * These modules are built by hand. Expected live sets are written here. */

#include "compiler/ir/mir.h"
#include "compiler/ir/mir_liveness.h"
#include "compiler/ir/mir_regalloc.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } else { \
        passes++; \
    } \
} while (0)

static int passes;
static int failures;

static int block_index_named(const MirLiveness* live, const char* label) {
    for (uint32_t i = 0; i < live->n_blocks; i++) {
        if (live->blocks[i]->label && strcmp(live->blocks[i]->label, label) == 0)
            return (int)i;
    }
    return -1;
}

static void test_straight_line(void) {
    MirModule* module = mir_module_create("line");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder b;
    MirValueId a, sum;
    MirLiveness live;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    a = mir_build_const_int(&b, 7, i64);
    sum = mir_build_add(&b, a, mir_build_const_int(&b, 1, i64));
    mir_build_ret(&b, sum);
    CHECK(mir_liveness_compute(func, &live));
    CHECK(!mir_liveness_is_live_in(&live, 0, a));
    CHECK(!mir_liveness_is_live_out(&live, 0, a));
    CHECK(!mir_liveness_is_live_out(&live, 0, sum));
    mir_liveness_release(&live);
    mir_module_destroy(module);
}

static void test_diamond(void) {
    MirModule* module = mir_module_create("diamond");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* left = mir_function_add_block(func, "left");
    MirBlock* right = mir_function_add_block(func, "right");
    MirBlock* merge = mir_function_add_block(func, "merge");
    MirBuilder b;
    MirValueId held, left_v, right_v, phi;
    MirLiveness live;
    int entry_i, left_i, right_i, merge_i;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    held = mir_build_const_int(&b, 9, i64);
    mir_build_condbr(&b, mir_build_const_bool(&b, true), left, right);
    mir_builder_set_block(&b, left);
    left_v = mir_build_const_int(&b, 1, i64);
    mir_build_br(&b, merge);
    mir_builder_set_block(&b, right);
    right_v = mir_build_const_int(&b, 2, i64);
    mir_build_br(&b, merge);
    mir_builder_set_block(&b, merge);
    phi = mir_build_phi(&b, i64);
    mir_phi_add_edge(merge->first, left, left_v);
    mir_phi_add_edge(merge->first, right, right_v);
    mir_build_ret(&b, mir_build_add(&b, phi, held));
    CHECK(mir_liveness_compute(func, &live));
    entry_i = block_index_named(&live, "entry");
    left_i = block_index_named(&live, "left");
    right_i = block_index_named(&live, "right");
    merge_i = block_index_named(&live, "merge");
    CHECK(entry_i >= 0 && left_i >= 0 && right_i >= 0 && merge_i >= 0);
    CHECK(mir_liveness_is_live_out(&live, (uint32_t)entry_i, held));
    CHECK(mir_liveness_is_live_in(&live, (uint32_t)left_i, held));
    CHECK(mir_liveness_is_live_in(&live, (uint32_t)right_i, held));
    CHECK(mir_liveness_is_live_in(&live, (uint32_t)merge_i, held));
    CHECK(!mir_liveness_is_live_in(&live, (uint32_t)merge_i, left_v));
    CHECK(!mir_liveness_is_live_in(&live, (uint32_t)merge_i, right_v));
    CHECK(mir_liveness_is_live_out(&live, (uint32_t)left_i, left_v));
    CHECK(mir_liveness_is_live_out(&live, (uint32_t)right_i, right_v));
    mir_liveness_release(&live);
    mir_module_destroy(module);
}

static void test_loop_phi(void) {
    MirModule* module = mir_module_create("loop");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* header = mir_function_add_block(func, "header");
    MirBlock* body = mir_function_add_block(func, "body");
    MirBlock* exit_bb = mir_function_add_block(func, "exit");
    MirBuilder b;
    MirValueId seed, phi, next, limit, cond;
    MirLiveness live;
    int header_i, body_i, exit_i;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    seed = mir_build_const_int(&b, 0, i64);
    mir_build_br(&b, header);
    mir_builder_set_block(&b, header);
    phi = mir_build_phi(&b, i64);
    limit = mir_build_const_int(&b, 3, i64);
    cond = mir_build_cmp_lt(&b, phi, limit);
    mir_build_condbr(&b, cond, body, exit_bb);
    mir_builder_set_block(&b, body);
    next = mir_build_add(&b, phi, mir_build_const_int(&b, 1, i64));
    mir_build_br(&b, header);
    mir_builder_set_block(&b, exit_bb);
    mir_build_ret(&b, phi);
    mir_phi_add_edge(header->first, entry, seed);
    mir_phi_add_edge(header->first, body, next);
    CHECK(mir_liveness_compute(func, &live));
    header_i = block_index_named(&live, "header");
    body_i = block_index_named(&live, "body");
    exit_i = block_index_named(&live, "exit");
    CHECK(header_i >= 0 && body_i >= 0 && exit_i >= 0);
    CHECK(mir_liveness_is_live_in(&live, (uint32_t)body_i, phi));
    CHECK(mir_liveness_is_live_out(&live, (uint32_t)body_i, next));
    CHECK(mir_liveness_is_live_in(&live, (uint32_t)exit_i, phi));
    CHECK(!mir_liveness_is_live_in(&live, (uint32_t)header_i, next) ||
          mir_liveness_is_live_out(&live, (uint32_t)body_i, next));
    mir_liveness_release(&live);
    mir_module_destroy(module);
}

static MirModule* call_crossing_module(MirValueId* held_out) {
    MirModule* module = mir_module_create("cross");
    MirType* i64 = mir_type_i64(module);
    MirFunction* callee = mir_module_add_function(module, "one", i64, NULL, 0);
    MirFunction* mainf = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* centry = mir_function_add_block(callee, "entry");
    MirBlock* mentry = mir_function_add_block(mainf, "entry");
    MirBuilder b;
    MirValueId held, got;
    mir_builder_init(&b, module, callee);
    mir_builder_set_block(&b, centry);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    mir_builder_init(&b, module, mainf);
    mir_builder_set_block(&b, mentry);
    held = mir_build_const_int(&b, 40, i64);
    got = mir_build_call(&b, "one", NULL, 0, i64);
    mir_build_ret(&b, mir_build_add(&b, held, got));
    if (held_out) *held_out = held;
    return module;
}

static void test_allocation_and_verifier(void) {
    MirValueId held = MIR_VALUE_NONE;
    MirModule* module = call_crossing_module(&held);
    MirFunction* func = NULL;
    MirRegAlloc alloc;
    const MirLoc* loc;
    const char* why = NULL;
    int caller = -1;
    for (MirFunction* cursor = module->func_list; cursor; cursor = cursor->next_func) {
        if (cursor->name && strcmp(cursor->name, "main") == 0) func = cursor;
    }
    CHECK(func && func->name && strcmp(func->name, "main") == 0);
    CHECK(mir_regalloc_run(func, &alloc));
    CHECK(mir_regalloc_verify(func, NULL, &alloc, &why));
    loc = mir_regalloc_loc(&alloc, held);
    CHECK(loc != NULL);
    if (loc && loc->kind == MIR_LOC_REG)
        CHECK(mir_regalloc_reg_callee_saved(loc->reg));
    for (int r = 0; r < mir_regalloc_pool_size(); r++) {
        if (!mir_regalloc_reg_callee_saved(r)) caller = r;
    }
    CHECK(caller >= 0);
    if (loc) {
        MirLoc saved = *loc;
        alloc.loc[held].kind = MIR_LOC_REG;
        alloc.loc[held].reg = caller;
        alloc.loc[held].spill = -1;
        CHECK(!mir_regalloc_verify(func, NULL, &alloc, &why));
        CHECK(why && strstr(why, "call"));
        alloc.loc[held] = saved;
        alloc.loc[held].kind = MIR_LOC_NONE;
        CHECK(!mir_regalloc_verify(func, NULL, &alloc, &why));
        alloc.loc[held] = saved;
        if (saved.kind == MIR_LOC_REG) {
            MirValueId other = held + 1;
            if (other < alloc.n_values && alloc.loc[other].kind != MIR_LOC_NONE) {
                alloc.loc[other].kind = MIR_LOC_REG;
                alloc.loc[other].reg = saved.reg;
                CHECK(!mir_regalloc_verify(func, NULL, &alloc, &why));
            }
        }
    }
    mir_regalloc_release(&alloc);
    mir_module_destroy(module);
}

/* The block after a loop comes first in the list and starts with a call. The
 * loop value it returns has to survive that call. */
static void test_live_into_a_block_that_starts_with_a_call(void) {
    MirModule* module = mir_module_create("early_exit");
    MirType* i64 = mir_type_i64(module);
    MirFunction* one = mir_module_add_function(module, "one", i64, NULL, 0);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* one_entry = mir_function_add_block(one, "entry");
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBlock* exit_bb = mir_function_add_block(func, "exit");
    MirBlock* header = mir_function_add_block(func, "header");
    MirBlock* body = mir_function_add_block(func, "body");
    MirBuilder b;
    MirValueId seed, sum, next;
    MirRegAlloc alloc;
    const char* why = NULL;
    mir_builder_init(&b, module, one);
    mir_builder_set_block(&b, one_entry);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    seed = mir_build_const_int(&b, 0, i64);
    mir_build_br(&b, header);
    mir_builder_set_block(&b, header);
    sum = mir_build_phi(&b, i64);
    mir_build_condbr(&b, mir_build_cmp_lt(&b, sum, mir_build_const_int(&b, 3, i64)),
                     body, exit_bb);
    mir_builder_set_block(&b, body);
    next = mir_build_add(&b, sum, mir_build_const_int(&b, 1, i64));
    mir_build_br(&b, header);
    mir_builder_set_block(&b, exit_bb);
    mir_build_call(&b, "one", NULL, 0, i64);
    mir_build_ret(&b, sum);
    mir_phi_add_edge(header->first, entry, seed);
    mir_phi_add_edge(header->first, body, next);
    CHECK(mir_regalloc_run(func, &alloc));
    CHECK(mir_regalloc_verify(func, NULL, &alloc, &why));
    for (int r = 0; r < mir_regalloc_pool_size(); r++) {
        if (mir_regalloc_reg_callee_saved(r)) continue;
        alloc.loc[sum].kind = MIR_LOC_REG;
        alloc.loc[sum].reg = r;
        alloc.loc[sum].spill = -1;
        why = NULL;
        CHECK(!mir_regalloc_verify(func, NULL, &alloc, &why));
        CHECK(why && strstr(why, "across a call"));
    }
    mir_regalloc_release(&alloc);
    mir_module_destroy(module);
}

static void test_unknown_opcode_fails_closed(void) {
    MirModule* module = mir_module_create("badop");
    MirType* i64 = mir_type_i64(module);
    MirFunction* func = mir_module_add_function(module, "main", i64, NULL, 0);
    MirBlock* entry = mir_function_add_block(func, "entry");
    MirBuilder b;
    MirLiveness live;
    mir_builder_init(&b, module, func);
    mir_builder_set_block(&b, entry);
    mir_build_ret(&b, mir_build_const_int(&b, 1, i64));
    entry->first->opcode = MIR_CONST_FLOAT;
    CHECK(!mir_liveness_compute(func, &live));
    mir_module_destroy(module);
}

int main(void) {
    test_straight_line();
    test_diamond();
    test_loop_phi();
    test_allocation_and_verifier();
    test_live_into_a_block_that_starts_with_a_call();
    test_unknown_opcode_fails_closed();
    printf("direct regalloc tests: %d passed, %d failed\n", passes, failures);
    return failures ? 1 : 0;
}
