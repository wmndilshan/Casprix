/*
 * Internal interface shared by the files that lower the syntax tree to MIR.
 * Not part of the public compiler API.
 */
#ifndef MIR_LOWER_INTERNAL_H
#define MIR_LOWER_INTERNAL_H

#include "mir_lower.h"

/* ── Shared expression/statement lowering (mir_lower.c) ─────────────── */

MirValueId mir_lower_expr(MirLowerCtx* ctx, Expr* expr);
void mir_lower_stmt(MirLowerCtx* ctx, Stmt* stmt);
MirValueId mir_lower_runtime_call(MirLowerCtx* ctx, const char* name, MirType* ret_type,
                                  MirType** param_types, int n_params, MirValueId* args);

/* mir_lower_closure.c: function values */
MirValueId mir_lower_lambda(MirLowerCtx* ctx, Expr* expr);
/* True for a named function used as a value; the value is a fresh object. */
bool mir_lower_is_function_reference(MirLowerCtx* ctx, const Expr* expr);
MirValueId mir_lower_function_reference(MirLowerCtx* ctx, const Expr* expr);
MirValueId mir_lower_closure_call(MirLowerCtx* ctx, Expr* expr);

/* Return `value` (NULL for none) from the current function at +1, releasing
 * every local first. */
void mir_lower_return_value(MirLowerCtx* ctx, Expr* value);
/* Terminate a body that can fall off its end. */
void mir_lower_finish_function(MirLowerCtx* ctx);

/* mir_lower_strbuf.c */
bool mir_lower_is_strbuf_constructor(MirLowerCtx* ctx, const Expr* expr);
MirValueId mir_lower_strbuf_constructor(MirLowerCtx* ctx, Expr* expr);
MirValueId mir_lower_strbuf_method(MirLowerCtx* ctx, Expr* expr);

void mir_lower_error(MirLowerCtx* ctx, const char* format, ...);
MirType* mir_lower_type(MirLowerCtx* ctx, DataType dt);
/* Use this wherever the declared type name is known. */
MirType* mir_lower_named_type(MirLowerCtx* ctx, DataType dt, const char* class_name);

/* mir_lower_enums.c */
/* The type of the values if they are numbers, NULL if they are references or
 * `name` is not an enum. */
MirType* mir_lower_enum_type(MirLowerCtx* ctx, const char* name);
/* What tells which variant a value is, and what it is for `variant`. Stops the
 * program if the value is empty. */
MirValueId mir_lower_enum_code(MirLowerCtx* ctx, MirValueId value, ClassSymbol* type);
MirValueId mir_lower_variant_code(MirLowerCtx* ctx, ClassSymbol* variant);
/* A value made without an object, or MIR_VALUE_NONE if `variant` needs one.
 * `values` have the types of the fields. */
MirValueId mir_lower_variant_word(MirLowerCtx* ctx, ClassSymbol* variant,
                                  const MirValueId* values);
/* Payload number `index` of a value that is known to be `variant`. */
MirValueId mir_lower_variant_value(MirLowerCtx* ctx, MirValueId value, ClassSymbol* variant,
                                   int index);

MirType* mir_lower_declaration_storage_type(MirLowerCtx* ctx,
                                            DeclarationStmt* decl,
                                            Symbol* symbol);
void mir_lower_common_type(MirLowerCtx* ctx, MirValueId* lhs, MirValueId* rhs);
MirValueId mir_lower_coerce(MirLowerCtx* ctx, MirValueId val,
                                      MirType* target_ty);

/* True for element types stored inline (packed) in heap arrays. */
bool mir_lower_scalar_elem_type(DataType dt);

bool mir_lower_expr_is_slice_range(Expr* expr);
/* A slice value, and the heap array object it points into (MIR_VALUE_NONE for
 * a stack array or an existing slice binding). Whoever uses the slice decides
 * how long `object`, the value of `array`, has to be kept alive. */
typedef struct {
    MirValueId data;
    MirValueId length;
    MirValueId object;
    Expr* array;
} MirSlice;
MirSlice mir_lower_slice_expr(MirLowerCtx* ctx, Expr* expr);
/* The same for any slice-typed expression: a range or a slice variable. */
MirSlice mir_lower_slice_value(MirLowerCtx* ctx, Expr* expr);
/* The expression a (possibly repeated) range index is applied to. */
Expr* mir_lower_slice_base(Expr* expr);

/* Lexical name → storage map. Inner bindings shadow outer ones. */
void mir_lower_var_set(MirLowerCtx* ctx, const char* name,
                       MirValueId alloca_id, MirType* type);
MirValueId mir_lower_var_get(MirLowerCtx* ctx, const char* name, MirType** out_type);
bool mir_lower_var_get_elem_type(MirLowerCtx* ctx, const char* name, DataType* out_dt);
void mir_lower_var_set_elem_type(MirLowerCtx* ctx, MirValueId alloca_id, DataType elem_dt);
void mir_lower_var_set_slice_len(MirLowerCtx* ctx, MirValueId alloca_id,
                                 MirValueId slice_len_id);
MirValueId mir_lower_var_get_slice_len(MirLowerCtx* ctx, const char* name);

/* ── Arrays and slices (mir_lower_arrays.c) ─────────────────────────── */

/* The address of one element, bounds checked, and the heap array object it is
 * in, if any (see MirSlice). */
typedef struct {
    MirValueId ptr;
    MirValueId object;
    Expr* array;
} MirElement;

bool mir_lower_index_uses_length_slot(DataType dt);
MirType* mir_lower_elem_ptr_type(MirLowerCtx* ctx, DataType elem_dt, const char* class_name);
bool mir_lower_expr_heap_array_elem_type(MirLowerCtx* ctx, Expr* expr, DataType* out_dt);
MirType* mir_lower_heap_array_data_ptr_type(MirLowerCtx* ctx, Expr* arr_expr,
                                            DataType fallback_dt, const char* class_name);
MirValueId mir_lower_cast_to_i64(MirLowerCtx* ctx, MirValueId val);
/* A fixed array in a variable or an object field: a pointer to the array type.
 * `object` is the object a field is in, the value of `owner`; it follows the
 * rules of MirSlice. */
typedef struct {
    MirValueId ptr;
    const MirType* type;
    MirValueId object;
    Expr* owner;
} MirStaticArray;
MirStaticArray mir_lower_static_array(MirLowerCtx* ctx, Expr* array);
MirType* mir_lower_static_array_type(MirLowerCtx* ctx, const TypeInfo* info);
/* Stops the program if the value is null. A reference is empty until a field or
 * module variable gets a value, and after a move; so the check is where an
 * object is used, not where a reference is copied. */
void mir_lower_require_object(MirLowerCtx* ctx, const Expr* expr, MirValueId object);
MirValueId mir_lower_field_ptr(MirLowerCtx* ctx, const Expr* object, MirValueId object_value,
                               const char* member_name, MirType* ptr_type);
/* The same for a field that is already known. ptr_type NULL is a plain pointer. */
MirValueId mir_lower_class_field(MirLowerCtx* ctx, MirValueId object, const FieldSymbol* field,
                                 MirType* ptr_type);
MirElement mir_lower_element_place(MirLowerCtx* ctx, Expr* array, MirValueId index,
                                   DataType elem_dt, const char* class_name);
MirValueId mir_lower_index(MirLowerCtx* ctx, Expr* expr);
MirValueId mir_lower_array_literal(MirLowerCtx* ctx, Expr* expr);
void mir_lower_static_array_store(MirLowerCtx* ctx, MirValueId slot,
                                  const MirType* type, Expr* value);
MirValueId mir_lower_static_array_slot(MirLowerCtx* ctx, MirType* type);
void mir_lower_static_array_copy(MirLowerCtx* ctx, MirValueId to, MirValueId from,
                                 const MirType* type);
void mir_lower_slice_declaration(MirLowerCtx* ctx, DeclarationStmt* decl,
                                 MirValueId data_slot);
void mir_lower_slice_assignment(MirLowerCtx* ctx, const char* name, MirValueId data_slot,
                                Expr* value);

/* ── Branches, loops and matches (mir_lower_control.c) ──────────────── */

/* Continues in `block` if anything branches to it, otherwise removes it. */
bool mir_lower_continue_in(MirLowerCtx* ctx, MirBlock* block);
void mir_lower_if(MirLowerCtx* ctx, Stmt* stmt);
void mir_lower_while(MirLowerCtx* ctx, Stmt* stmt);
void mir_lower_for(MirLowerCtx* ctx, Stmt* stmt);
void mir_lower_for_in(MirLowerCtx* ctx, Stmt* stmt);
void mir_lower_match(MirLowerCtx* ctx, Stmt* stmt);
/* A match expression. A managed value is a fresh reference. */
MirValueId mir_lower_match_value(MirLowerCtx* ctx, Expr* expr);
/* In an arm of it: `value` is the value of the match. */
void mir_lower_give_match_value(MirLowerCtx* ctx, Expr* value);

/* ── Module variables and static fields (mir_lower_globals.c) ───────── */

MirValueId mir_lower_global_addr(MirLowerCtx* ctx, const char* name,
                                 MirType* value_type, bool is_const);
void mir_lower_own_global(MirLowerCtx* ctx, const char* name);
void mir_lower_release_globals(MirLowerCtx* ctx);
MirValueId mir_lower_static_field_slot(MirLowerCtx* ctx, const Expr* expr, MirType** type);
bool mir_lower_register_static_fields(MirLowerCtx* ctx, const Stmt* stmt);
void mir_lower_initialize_static_fields(MirLowerCtx* ctx, const Stmt* stmt);
/* Makes `main` the start of the program if more has to happen than running one
 * function. `toplevel` holds the module statements; either can be NULL. */
void mir_lower_finish_program(MirLowerCtx* ctx, MirFunction* toplevel, MirFunction* user_main);
void mir_lower_register_global_declaration(MirLowerCtx* ctx, Stmt* stmt);

/* ── Exceptions (mir_lower_exceptions.c) ────────────────────────────── */

void mir_lower_throw(MirLowerCtx* ctx, Stmt* stmt);
void mir_lower_try(MirLowerCtx* ctx, Stmt* stmt);
/* Leaves the function with a value at +1 (or none), or the current loop. All
 * finally blocks on the way run, and what the scopes own is released. */
void mir_lower_leave_function(MirLowerCtx* ctx, MirValueId value, bool managed);
void mir_lower_leave_loop(MirLowerCtx* ctx, bool next_round);

/* Emitted right after a call that can throw: continue only if it did not. */
void mir_lower_check_call(MirLowerCtx* ctx);
/* Values that the expression being lowered owns and an unwinding call has to
 * release. Whoever pushes one pops it before giving it away. */
void mir_lower_temp_push(MirLowerCtx* ctx, MirValueId value);
int mir_lower_temp_mark(const MirLowerCtx* ctx);
void mir_lower_temp_pop_to(MirLowerCtx* ctx, int mark);

/* Around the body of every function. */
MirUnwind mir_lower_begin_unwind(MirLowerCtx* ctx);
void mir_lower_end_unwind(MirLowerCtx* ctx, MirUnwind outer);

/* Around the whole program. Pruning finds out which functions can throw. */
void mir_lower_begin_exceptions(MirLowerCtx* ctx);
void mir_lower_prune_exceptions(MirLowerCtx* ctx);
void mir_lower_free_exceptions(MirLowerCtx* ctx);
bool mir_lower_function_throws(MirLowerCtx* ctx, const MirFunction* func);
/* Is an exception in flight? */
MirValueId mir_lower_exception_pending(MirLowerCtx* ctx);
/* Prints and releases the exception in flight. */
void mir_lower_report_unhandled(MirLowerCtx* ctx);

/* Method table slots in front of the methods of the program. */
int mir_lower_reserved_slots(const MirLowerCtx* ctx);
const char* mir_lower_class_number_method(MirLowerCtx* ctx, const ClassSymbol* cls);

/* mir_extern.c: true if the extern is a C library function. Reports a
 * declaration that does not agree with the C one. */
bool mir_lower_check_c_function(MirLowerCtx* ctx, const ExternStmt* ext);

/* ── Calling convention (mir_lower_abi.c) ───────────────────────────── */

/* What the caller knows about a callee's source-level parameters. Missing
 * ownership means every parameter is owned. */
typedef struct {
    const DataType*      types;
    const OwnershipMode* owns;
    int                  count;
    bool                 is_extern;
} MirCallSig;

/* args includes any hidden leading arguments. temps are fresh references
 * that no callee consumed; release them after the call. */
typedef struct {
    MirValueId* args;
    int         count;
    MirValueId* temps;
    int         temp_count;
    int         temp_mark;  /* see mir_lower_temp_mark */
    bool        is_extern;
} MirCallArgs;

int mir_lower_param_slots(const Parameter* params, int count);
void mir_lower_fill_params(MirLowerCtx* ctx, const Parameter* params, int count,
                           MirParam* out);
/* Give each source parameter a local home, starting at func->params[first]. */
void mir_lower_bind_params(MirLowerCtx* ctx, const Parameter* params, int count,
                           MirFunction* func, int first);

/* Lower arguments left to right, reserving `hidden` leading slots that the
 * caller fills in. */
void mir_lower_call_args(MirLowerCtx* ctx, Expr** exprs, int count,
                         const MirCallSig* sig, int hidden, MirCallArgs* out);
/* Right after the call: handles an exception and releases the temporaries. */
void mir_lower_finish_call(MirLowerCtx* ctx, const MirCallArgs* args);

/* Integer widening of one signedness, integer to float and f32 to f64 are
 * implicit language conversions that canonical MIR has to carry. Narrowing and
 * signedness changes are left unchanged so the backends still reject them. */
MirValueId mir_lower_implicit_convert(MirLowerCtx* ctx, MirValueId value,
                                   DataType from, DataType to);

/* ── Ownership (mir_lower_ownership.c) ──────────────────────────────── */

/* Returns true if (dt, class_name) represents an ARC-managed heap slot.
 * Enum classes are excluded. */
bool mir_lower_type_is_arc_class(MirLowerCtx* ctx, DataType dt,
                                 const char* class_name);

/* Mark a variable slot as holding one strong reference and schedule its
 * release at the end of the current lexical scope. */
void mir_lower_own_slot(MirLowerCtx* ctx, MirValueId alloca_id);
bool mir_lower_slot_is_owned(MirLowerCtx* ctx, MirValueId alloca_id);

/* Release every owned slot at scope_depth >= min_depth. Moving out of or
 * dropping a slot stores null, so the release is a no-op on exactly the
 * paths where ownership already left; no static "moved" state is needed. */
void mir_lower_emit_arc_releases_from(MirLowerCtx* ctx, int min_depth);

/* Pop tracked ownership entries deeper than new_depth and update arc_scope_depth. */
void mir_lower_arc_scope_pop_to(MirLowerCtx* ctx, int new_depth);

/* True when evaluating expr yields a fresh strong reference (+1) without
 * requiring an additional retain at the destination store. */
bool mir_lower_expr_transfers_fresh_arc(MirLowerCtx* ctx, Expr* expr);

/* Release value if expr produced a fresh managed reference that nothing
 * else took ownership of (discarded results, borrowed temporaries). */
void mir_lower_release_if_fresh(MirLowerCtx* ctx, Expr* expr, MirValueId value);

/* Keep a lent managed value alive while other code runs: a call may overwrite
 * the field, element or global it was read from. Returns true when the caller
 * must release it afterwards (it was retained here, or was already fresh). */
bool mir_lower_hold(MirLowerCtx* ctx, Expr* expr, MirValueId value);

/* True when evaluating expr can run user code. */
bool mir_lower_expr_may_call(const Expr* expr);

/* Store value into an ARC-managed slot (local or field), retaining first
 * when !value_is_fresh, then releasing the previous occupant. */
void mir_lower_store_arc_owned(MirLowerCtx* ctx, MirValueId slot_ptr,
                               MirValueId value, bool value_is_fresh);

#endif /* MIR_LOWER_INTERNAL_H */
