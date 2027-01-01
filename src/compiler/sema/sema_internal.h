/* Shared between the semantic analysis modules. Code outside
 * src/compiler/sema uses semantic.h. */
#ifndef SEMA_INTERNAL_H
#define SEMA_INTERNAL_H

#include "compiler/sema/semantic.h"
#include "compiler/sema/drop_planner.h"
#include "compiler/sema/escape_analysis.h"
#include "compiler/sema/linear_view.h"
#include "compiler/sema/ownership_check.h"
#include "compiler/sema/type_compat.h"
#include "support/error.h"

/* What the memory-model checks know about the function being analyzed. */
struct SemaMemory {
    EscapeAnalyzer   escape;
    DropPlanner      drops;
    OwnershipChecker ownership;
    /* StringView bindings of the function. Escape promotion runs after the
     * local scopes are gone and recovers the view/parent pairs from here. */
    LinearViewLog    views;
};

/* Capture / restore / merge definite-initialization flags across CFG joins.
 * A local is usable after a join only if every reaching path initialized it
 * (or it was already initialized before the split). */
typedef struct {
    Symbol** syms;
    bool*    flags;
    uint64_t* bits;
    uint8_t** extra;
    int*     extra_n;
    int      count;
} InitFlagSnap;

/* Constant-index tracking covers every element up to this bound. Larger
 * arrays stay untracked: only a whole-object initializer marks them. */
#define STATIC_ARRAY_TRACK_MAX 4096

/* The state in which the paths of a statement that end normally meet. Starts
 * as zero. */
typedef struct {
    bool             reached;
    OwnStateSnapshot moves;   /* moved on any of them */
    InitFlagSnap     init;    /* initialized on all of them */
} SemaJoin;

/* === functions === */

/* sema_types.c */
bool sema_reject_unsupported_integer_type(DataType type, int line, int column);
bool sema_reject_unsupported_type_info(const TypeInfo* info, int line, int column);
DataType sema_get_result_type(DataType t1, DataType t2);
bool sema_dyn_packable_type(DataType type);
TypeInfo* sema_function_type(const Parameter* params, int param_count, TypeInfo* return_type);
TypeInfo* sema_symbol_function_type(const Symbol* symbol);
void sema_apply_fn_signature_to_symbol(Symbol* symbol, const TypeInfo* fn_info);
void sema_record_function_signature(Symbol* symbol, const FunctionStmt* func);
const TypeInfo* sema_array_element_info(SemanticAnalyzer* analyzer, const Expr* array);
bool sema_check_value_type(SemanticAnalyzer* analyzer, Expr* value, const TypeInfo* target);
void sema_bind_array_element(SemanticAnalyzer* analyzer, Symbol* symbol, const Expr* value);
void sema_apply_element_to_symbol(SemanticAnalyzer* analyzer, Symbol* symbol,
                                  const TypeInfo* element);
TypeInfo* sema_expression_type_info(const Expr* expr);
void sema_declare_array_element(Symbol* symbol, const char* class_name, const TypeInfo* type);
void sema_set_function_result_type(Expr* expr, const MethodSymbol* method);
void sema_coerce_static_array_literal(const TypeInfo* declared, Expr* value);
void sema_check_assigned_type(SemanticAnalyzer* analyzer, const Expr* target, Expr* value);
bool sema_is_printable(SemanticAnalyzer* analyzer, const Expr* expr);
DataType sema_range_element_type(const Expr* iterable);

/* sema_flow.c */
int sema_static_array_track_len(const Symbol* symbol);
bool sema_static_array_elem_set(const Symbol* symbol, int index);
void sema_static_array_mark_elem(Symbol* symbol, int index);
void sema_static_array_fill_elems(Symbol* symbol);
bool sema_static_array_elems_complete(const Symbol* symbol);
bool sema_literal_index(const Expr* index, int64_t* out);
void sema_init_flags_capture(SymbolTable* table, InitFlagSnap* snap);
void sema_init_flags_restore(const InitFlagSnap* snap);
void sema_init_flags_merge(const InitFlagSnap* pre,
                           const InitFlagSnap* then_s,
                           const InitFlagSnap* else_s,
                           bool has_else);
/* Marks what is initialized in `snap` as initialized now as well. */
void sema_init_flags_add(const InitFlagSnap* snap);
void sema_init_flags_free(InitFlagSnap* snap);
/* Adds the current state to the join, unless `body` never ends normally. */
void sema_join_add(SemanticAnalyzer* analyzer, SemaJoin* join, const InitFlagSnap* before,
                   Stmt* body);
void sema_join_free(SemaJoin* join);
bool sema_branch_diverges(Stmt* s);
void sema_require_return(const char* name, DataType return_type, Stmt* body,
                         int line, int column);
bool sema_stmt_has_move(Stmt* s);

/* sema_exprs.c */
void sema_analyze_expr(SemanticAnalyzer* analyzer, Expr* expr);

/* sema_calls.c */
void sema_analyze_call_expr(SemanticAnalyzer* analyzer, Expr* expr);
void sema_analyze_method_call(SemanticAnalyzer* analyzer, Expr* expr, ClassSymbol* cls,
                              const MethodSymbol* method, Expr** arguments, int arg_count);
void sema_analyze_new_expr(SemanticAnalyzer* analyzer, Expr* expr);

/* sema_members.c */
bool sema_is_module_alias(const SemanticAnalyzer* analyzer, const char* name);
bool sema_can_access_member(SemanticAnalyzer* analyzer, ClassSymbol* target_class,
                            AccessModifier access, int line, int col, const char* member_name);
void sema_analyze_this_expr(SemanticAnalyzer* analyzer, Expr* expr);
void sema_analyze_super_expr(SemanticAnalyzer* analyzer, Expr* expr);
void sema_analyze_member_access_expr(SemanticAnalyzer* analyzer, Expr* expr);
void sema_analyze_static_access_expr(SemanticAnalyzer* analyzer, Expr* expr);
void sema_validate_assignment_target_mutability(SemanticAnalyzer* analyzer, Stmt* stmt);

/* sema_lambda.c */
void sema_record_reassigned_captures(SemanticAnalyzer* analyzer, const Expr* target);
void sema_analyze_lambda_expr(SemanticAnalyzer* analyzer, Expr* expr);

/* sema_enums.c */
void sema_preregister_enum(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_analyze_enum_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);
ClassSymbol* sema_variant_class(SemanticAnalyzer* analyzer, const ClassSymbol* type,
                                const char* variant);
void sema_make_variant(Expr* expr, const ClassSymbol* variant, Expr** arguments, int arg_count);
bool sema_check_variant_arity(const Expr* expr, const ClassSymbol* variant, int arg_count);
void sema_analyze_variant_access(SemanticAnalyzer* analyzer, Expr* expr, ClassSymbol* type);

/* sema_match.c */
void sema_analyze_match_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_analyze_match_expr(SemanticAnalyzer* analyzer, Expr* expr);
/* The assignment without a target that gives a match its value. */
void sema_analyze_match_value(SemanticAnalyzer* analyzer, Stmt* stmt);
/* `operand?` for an enum like Result or Option. */
bool sema_is_open_type(SemanticAnalyzer* analyzer, const TypeInfo* type);
void sema_analyze_propagation(SemanticAnalyzer* analyzer, Expr* expr, ClassSymbol* type);

/* sema_stmts.c */
void sema_analyze_block_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_analyze_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);

/* sema_exceptions.c */
void sema_analyze_throw_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_analyze_try_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);

/* sema_decls.c */
bool sema_declare_parameter(SemanticAnalyzer* analyzer, const Parameter* param);
void sema_analyze_function_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_analyze_class_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_analyze_extern_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_preregister_union(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_analyze_union_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_preregister_trait(SemanticAnalyzer* analyzer, Stmt* stmt);
void sema_analyze_trait_stmt(SemanticAnalyzer* analyzer, Stmt* stmt);

#endif
