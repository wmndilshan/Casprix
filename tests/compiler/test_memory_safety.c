/* Memory safety below the language: what the checks do with values that no
 * checked program can produce, and the MIR passes that remove or make them.
 * check_invalid_enum.cmake does the enum part for the native backends. */
#include "compiler/frontend/lexer.h"
#include "compiler/frontend/parser.h"
#include "compiler/ir/mir.h"
#include "compiler/ir/mir_borrow.h"
#include "compiler/middle/borrow_flow.h"
#include "compiler/ir/mir_opt.h"
#include "compiler/ir/mir_pipeline.h"
#include "compiler/sema/semantic.h"
#include "memory/arc.h"
#include "support/error.h"
#include "vm/cvm_engine.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); failures++; } } while (0)

static const char PROGRAM[] =
    "enum E { A(int), B(string), C, D(i64) }\n"
    "class N { mut v: int\n mut next: N }\n"
    "enum Small { P(int), Q(bool), R }\n"
    "func make(n: int) -> E { return E.A(n) }\n"
    "func text(n: int) -> E { return E.B(\"text\") }\n"
    "func wide(n: int) -> E { return E.D(5i64) }\n"
    "func small(n: int) -> Small { return Small.P(n) }\n"
    "func use_small(e: Small) -> int { return match e { P(x) => x, Q(y) => 2, R => 3 } }\n"
    "func use(e: E) -> int { match e { A(x) => { return x } B(s) => { return 2 } C => { return 3 } D(y) => { return 4 } } }\n"
    "func read(n: N) -> int { return n.v }\n"
    "func node() -> N { return new N() }\n"
    "func main() -> int { return 0 }\n";

static MirModule* compile(int opt_level) {
    char* source = malloc(sizeof(PROGRAM));
    Lexer lexer;
    Parser parser;
    SemanticAnalyzer sema;
    MirPipelineOptions options;
    MirPipelineResult result;
    Stmt** program;
    int count = 0;
    if (!source) abort();
    memcpy(source, PROGRAM, sizeof(PROGRAM));
    had_error = false;
    init_lexer(&lexer, source);
    init_parser(&parser, &lexer);
    program = parse(&parser, &count);
    parser_destroy(&parser);
    init_semantic_analyzer(&sema);
    memset(&result, 0, sizeof(result));
    if (program && analyze_program(&sema, program, count) && !had_error) {
        mir_pipeline_options_init(&options);
        options.optimize = opt_level > 0;
        options.opt_level = opt_level;
        result = mir_pipeline_prepare(program, count, sema.symbols, &options);
    }
    free_semantic_analyzer(&sema);
    for (int i = 0; i < count; i++) free_stmt(program[i]);
    free(program);
    free(source);
    return result.module;
}

static CvmReg call(CvmState* vm, const char* name, CvmReg argument) {
    vm->trap_code = 0;
    return cvm_call_function(vm, mir_module_find_function(vm->module, name), &argument, 1);
}

/* Two machines at once: the failure of one must not reach the other. */
static void test_spoiled_values(int opt_level) {
    MirModule* module = compile(opt_level);
    CvmState* vm;
    CvmState* other;
    CvmReg value, kept, tagged;
    CHECK(module != NULL);
    if (!module) return;
    vm = cvm_state_create(module, NULL);
    other = cvm_state_create(module, NULL);
    value = call(vm, "wide", 0);
    tagged = call(vm, "text", 0);
    kept = call(other, "make", -7);
    CHECK(vm->trap_code == 0 && arc_object((void*)(uintptr_t)value) == (void*)(uintptr_t)value);
    CHECK((tagged & 7) == 2 && strcmp(arc_object((void*)(uintptr_t)tagged), "text") == 0);
    CHECK(other->trap_code == 0 && !arc_object((void*)(uintptr_t)kept) && kept != 0);

    /* A tag that names no variant, or one that is never an object. */
    for (int i = 0; i < 9; i++) {
        static const int64_t tags[] = { 0, 1, 2, 4, 5, 8, -8, INT64_MAX, INT64_MIN };
        int64_t* tag = (int64_t*)((char*)(uintptr_t)value + 8);
        const int64_t valid = *tag;
        *tag = tags[i];
        (void)call(vm, "use", value);
        CHECK(vm->trap_code == CVM_TRAP_INVALID_ENUM);
        *tag = valid;
    }
    /* The same beside the address of a payload, which stays alive. */
    for (CvmReg tag = 4; tag <= 6; tag += 2) {
        (void)call(vm, "use", (tagged & ~(CvmReg)6) | tag);
        CHECK(vm->trap_code == CVM_TRAP_INVALID_ENUM);
    }
    CHECK(arc_strong_count(arc_object((void*)(uintptr_t)tagged)) == 1);
    CHECK(call(vm, "use", tagged) == 2 && vm->trap_code == 0);
    /* A number whose variant does not exist, or is never a number. */
    for (int i = 0; i < 3; i++) {
        static const CvmReg words[] = { 7, 3, 255 };
        (void)call(vm, "use", words[i]);
        CHECK(vm->trap_code == CVM_TRAP_INVALID_ENUM);
        (void)call(vm, "use_small", words[i] == 3 ? 2 : words[i]);
        CHECK(vm->trap_code == CVM_TRAP_INVALID_ENUM);
    }
    CHECK(call(vm, "use_small", call(vm, "small", -42)) == -42 && vm->trap_code == 0);
    (void)call(vm, "use_small", 0);
    CHECK(vm->trap_code != 0);
    (void)call(vm, "use", 0);
    CHECK(vm->trap_code == CVM_TRAP_NULL_OBJECT);
    (void)call(vm, "read", 0);
    CHECK(vm->trap_code == CVM_TRAP_NULL_OBJECT);
    CHECK(other->trap_code == 0 && call(other, "use", kept) == -7 && other->trap_code == 0);
    cvm_state_destroy(vm);
    cvm_state_destroy(other);
    mir_module_destroy(module);
}

/* The machine finds its objects by a hash table. Free many of them in an order
 * that is neither the one of their creation nor its reverse. */
static void test_object_list(void) {
    enum { COUNT = 3000, STEP = 1237 };
    static CvmReg objects[COUNT];
    MirModule* module = compile(0);
    MirFunction* drop;
    MirParam param = { 0 };
    MirBuilder b;
    CvmState* vm;
    if (!module) return;
    param.name = "object";
    param.type = mir_type_ptr(module, mir_type_i8(module));
    drop = mir_module_add_function(module, "give_back", mir_type_void(module), &param, 1);
    mir_builder_init(&b, module, drop);
    mir_builder_set_block(&b, mir_function_add_block(drop, "entry"));
    mir_build_arc_release(&b, drop->params[0].value_id);
    mir_build_ret_void(&b);

    vm = cvm_state_create(module, NULL);
    for (int i = 0; i < COUNT; i++) objects[i] = call(vm, "node", 0);
    CHECK(vm->live_alloc_count == COUNT && vm->trap_code == 0);
    for (int i = 0; i < COUNT / 2; i++) (void)call(vm, "give_back", objects[i * STEP % COUNT]);
    CHECK(vm->live_alloc_count == COUNT - COUNT / 2 && vm->trap_code == 0);
    for (int i = COUNT / 2; i < COUNT; i++) /* a function releases its arguments */
        CHECK(call(vm, "read", objects[i * STEP % COUNT]) == 0 && vm->trap_code == 0);
    CHECK(vm->live_alloc_count == 0);
    cvm_state_destroy(vm);
    mir_module_destroy(module);
}

static MirFunction* new_function(MirModule* module, MirBuilder* b) {
    MirParam params[2] = { { 0 }, { 0 } };
    MirFunction* f;
    params[0].name = "object";
    params[0].type = mir_type_ptr(module, mir_type_i8(module));
    params[1].name = "flag";
    params[1].type = mir_type_bool(module);
    f = mir_module_add_function(module, "f", mir_type_void(module), params, 2);
    mir_builder_init(b, module, f);
    mir_builder_set_block(b, mir_function_add_block(f, "entry"));
    return f;
}

static MirValueId checked_field(MirBuilder* b, MirValueId object) {
    return mir_build_checked(b, mir_build_get_field_ptr(b, object, 1));
}

/* A check on one branch says nothing about the other one or the join. */
static void test_null_check_removal(void) {
    MirModule* module = mir_module_create("checks");
    MirBuilder b;
    MirFunction* f = new_function(module, &b);
    const MirValueId object = f->params[0].value_id;
    MirBlock* yes = mir_function_add_block(f, "yes");
    MirBlock* no = mir_function_add_block(f, "no");
    MirBlock* join = mir_function_add_block(f, "join");
    mir_build_condbr(&b, f->params[1].value_id, yes, no);
    mir_builder_set_block(&b, yes);
    (void)checked_field(&b, object);
    (void)checked_field(&b, object); /* the only one that is not needed */
    mir_build_br(&b, join);
    mir_builder_set_block(&b, no);
    (void)checked_field(&b, object);
    mir_build_br(&b, join);
    mir_builder_set_block(&b, join);
    (void)checked_field(&b, object);
    mir_build_ret_void(&b);
    CHECK(mir_pass_null_checks(f) == 1);
    CHECK(!yes->last->prev->as.gep.checked && yes->first->as.gep.checked);
    CHECK(no->first->as.gep.checked && join->first->as.gep.checked);
    mir_module_destroy(module);
}

/* A value made and moved in each round is a new one; one from before the loop
 * is not. */
static int loop_move_errors(bool made_in_loop) {
    MirModule* module = mir_module_create("loop");
    MirBuilder b;
    MirFunction* f = new_function(module, &b);
    MirBlock* loop = mir_function_add_block(f, "loop");
    MirBlock* end = mir_function_add_block(f, "end");
    MirValueId value = MIR_VALUE_NONE;
    MirBorrowChecker checker;
    int errors;
    if (!made_in_loop) value = mir_build_obj_alloc(&b, "T", 16);
    mir_build_br(&b, loop);
    mir_builder_set_block(&b, loop);
    if (made_in_loop) value = mir_build_obj_alloc(&b, "T", 16);
    (void)mir_build_move(&b, value);
    mir_build_condbr(&b, f->params[1].value_id, loop, end);
    mir_builder_set_block(&b, end);
    mir_build_ret_void(&b);
    mir_borrow_init(&checker, module);
    errors = mir_borrow_check_module(&checker, module);
    mir_borrow_destroy(&checker);
    mir_module_destroy(module);
    return errors;
}

/* The list of borrows has no limit behind which conflicts go unseen. */
static int many_borrow_errors(bool conflict) {
    MirModule* module = mir_module_create("borrows");
    MirBuilder b;
    MirFunction* f = new_function(module, &b);
    MirValueId object = mir_build_obj_alloc(&b, "T", 16);
    MirValueId first, second;
    MirBorrowChecker checker;
    int errors;
    for (int i = 0; i < 600; i++) (void)mir_build_borrow(&b, f->params[0].value_id);
    first = mir_build_borrow_mut(&b, object);
    second = conflict ? mir_build_borrow_mut(&b, object) : first;
    (void)mir_build_load(&b, first, mir_type_i64(module));
    (void)mir_build_load(&b, second, mir_type_i64(module));
    mir_build_ret_void(&b);
    mir_borrow_init(&checker, module);
    errors = mir_borrow_check_module(&checker, module);
    mir_borrow_destroy(&checker);
    mir_module_destroy(module);
    return errors;
}

/* One borrow and something after it, in the shapes that only MIR has. Returns the number
 * of errors; with `later`, the borrow is used at the end. */
typedef enum {
    OTHER_BLOCK,     /* a second exclusive borrow on one branch, the use behind the join */
    THROUGH_PHI,     /* the use is of a phi that may be the borrow */
    NEXT_ROUND,      /* the borrow comes from the previous round of a loop */
    SAME_FIELD,
    OTHER_FIELD,
    ANY_ELEMENT,     /* an element with an unknown index, and the first one */
    SLOT_WRITTEN,    /* the variable gets another object */
    BORROW_STORED,   /* in a field of an object */
    BORROW_RETURNED
} Shape;

static int shape_errors(Shape shape, bool later) {
    MirModule* module = mir_module_create("shapes");
    MirType* object_type = mir_type_ptr(module, mir_type_i8(module));
    MirBuilder b;
    MirFunction* f = new_function(module, &b);
    MirBlock* yes = mir_function_add_block(f, "yes");
    MirBlock* no = mir_function_add_block(f, "no");
    MirBlock* join = mir_function_add_block(f, "join");
    const MirValueId flag = f->params[1].value_id;
    const MirValueId slot = mir_build_alloca(&b, object_type);
    MirValueId object = mir_build_obj_alloc(&b, "T", 32);
    MirValueId borrow = MIR_VALUE_NONE;
    MirBorrowChecker checker;
    int errors;
    mir_build_store(&b, slot, object);
    object = mir_build_load(&b, slot, object_type);
    if (shape == SAME_FIELD || shape == OTHER_FIELD || shape == ANY_ELEMENT) {
        const MirValueId index = mir_build_const_int(&b, 0, mir_type_i64(module));
        for (int i = 0; i < 2; i++) {
            const MirValueId place = shape == ANY_ELEMENT
                ? mir_build_get_elem_ptr(&b, object, i ? index : flag)
                : mir_build_get_field_ptr(&b, object, shape == OTHER_FIELD ? 1 + i : 1);
            const MirValueId made = mir_build_borrow_mut(&b, mir_build_load(&b, place, object_type));
            if (i == 0) borrow = made;
        }
    } else if (shape != NEXT_ROUND) {
        borrow = mir_build_borrow_mut(&b, object);
    }
    if (shape == SLOT_WRITTEN) mir_build_store(&b, slot, mir_build_obj_alloc(&b, "T", 32));
    if (shape == BORROW_STORED) mir_build_store(&b, mir_build_get_field_ptr(&b, f->params[0].value_id, 1), borrow);
    if (shape == BORROW_RETURNED) {
        mir_build_ret(&b, borrow);
    } else if (shape == NEXT_ROUND) {
        /* yes: uses what the phi has, then borrows again, which is the next value of it */
        MirBlock* entry = b.current_block;
        const MirValueId first = object;
        mir_build_br(&b, yes);
        mir_builder_set_block(&b, yes);
        borrow = mir_build_phi(&b, object_type);
        object = mir_build_borrow_mut(&b, mir_build_load(&b, slot, object_type));
        mir_phi_add_edge(yes->first, entry, first);
        mir_phi_add_edge(yes->first, yes, object);
        if (later) (void)mir_build_load(&b, borrow, mir_type_i64(module));
        mir_build_condbr(&b, flag, yes, no);
        mir_builder_set_block(&b, no);
        mir_build_ret_void(&b);
    } else {
        mir_build_condbr(&b, flag, yes, no);
        mir_builder_set_block(&b, yes);
        if (shape == OTHER_BLOCK)
            (void)mir_build_borrow_mut(&b, mir_build_load(&b, slot, object_type));
        mir_build_br(&b, join);
        mir_builder_set_block(&b, no);
        mir_build_br(&b, join);
        mir_builder_set_block(&b, join);
        if (shape == THROUGH_PHI) {
            const MirValueId phi = mir_build_phi(&b, object_type);
            mir_phi_add_edge(join->first, yes, borrow);
            mir_phi_add_edge(join->first, no, object);
            borrow = phi;
            (void)mir_build_borrow(&b, mir_build_load(&b, slot, object_type));
        }
        if (later) (void)mir_build_load(&b, borrow, mir_type_i64(module));
        mir_build_ret_void(&b);
    }
    mir_borrow_init(&checker, module);
    errors = mir_borrow_check_module(&checker, module);
    mir_borrow_destroy(&checker);
    mir_module_destroy(module);
    return errors;
}

/* Thousands of borrows that live at the same time, each in a block of its own, with a loop
 * around. What is known about one block must not depend on how many there are. */
static void test_many_live_borrows(void) {
    enum { COUNT = 2000 };
    BorrowFlow* flow = borrow_flow_new();
    const int first = borrow_flow_block(flow);
    const int place = borrow_flow_var(flow);
    int block = first;
    for (int i = 0; i < COUNT; i++) {
        const int path[] = { i };
        const BorrowPlace field = { place, path, 1 };
        const int next = borrow_flow_block(flow);
        borrow_flow_loan(flow, block, borrow_flow_var(flow), LOAN_MUT, field, i);
        borrow_flow_edge(flow, block, next);
        block = next;
    }
    for (int i = 0; i < COUNT; i++) borrow_flow_use(flow, block, place + 1 + i);
    CHECK(borrow_flow_solve(flow, NULL, NULL) == 0);
    /* In the next round each is a second borrow of its field, and the first is not used. */
    borrow_flow_edge(flow, block, first + 1);
    CHECK(borrow_flow_solve(flow, NULL, NULL) == 0);
    borrow_flow_free(flow);
}

int main(void) {
    test_spoiled_values(0);
    test_spoiled_values(2);
    test_object_list();
    test_null_check_removal();
    CHECK(loop_move_errors(true) == 0);
    CHECK(loop_move_errors(false) > 0);
    CHECK(many_borrow_errors(false) == 0);
    CHECK(many_borrow_errors(true) > 0);
    for (int shape = OTHER_BLOCK; shape <= SLOT_WRITTEN; shape++) {
        CHECK(shape_errors((Shape)shape, false) == 0);
        CHECK((shape_errors((Shape)shape, true) > 0) == (shape != OTHER_FIELD));
    }
    CHECK(shape_errors(BORROW_STORED, false) > 0);
    CHECK(shape_errors(BORROW_RETURNED, false) > 0);
    test_many_live_borrows();
    printf("memory safety: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
