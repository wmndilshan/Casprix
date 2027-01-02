#ifndef SYMTABLE_H
#define SYMTABLE_H

#include "casprix/common.h"
#include "compiler/frontend/ast.h"

typedef enum {
    SYMBOL_VARIABLE,
    SYMBOL_FUNCTION,
    SYMBOL_PARAMETER,
    SYMBOL_CLASS,
    SYMBOL_TRAIT
} SymbolKind;

// Forward declarations
typedef struct FieldSymbol FieldSymbol;
typedef struct MethodSymbol MethodSymbol;
typedef struct ClassSymbol ClassSymbol;
typedef struct TraitMethodSymbol TraitMethodSymbol;
typedef struct TraitSymbol TraitSymbol;

// Field symbol for class members
struct FieldSymbol {
    char* name;
    DataType type;
    char* class_name;  // For TYPE_CLASS fields, the specific class name
    struct TypeInfo* type_info; // Full declared type; borrowed from the AST, may be NULL
    int offset;  // Byte offset from object base (after VTable pointer)
    bool is_const;     // True for const/read-only fields
    bool is_mutable;   // True for mut fields and legacy mutable fields
    bool is_static;    // True for static fields (class-level, not instance)
    AccessModifier access;  // Access control (Public/Private/Protected)
};

// Method symbol for class methods
struct MethodSymbol {
    char* name;
    DataType return_type;
    char* return_class_name;  // For return_type == TYPE_CLASS, the specific class name
    DataType* param_types;
    OwnershipMode* param_ownerships;  // Parallel to param_types
    struct TypeInfo* fn_type;  // Complete signature. Owned, may be NULL
    int param_count;
    bool is_constructor;
    bool is_static;    // True for static methods (no 'this' parameter)
    bool is_abstract;  // True for abstract methods (no implementation)
    int vtable_index;  // Index in VTable (-1 for constructors/static methods)
    AccessModifier access;  // Access control (Public/Private/Protected)
};

// Class symbol
struct ClassSymbol {
    char* name;
    char* parent_class;  // Name of parent class (NULL for base classes)
    struct ClassSymbol* parent;  // Pointer to parent ClassSymbol (NULL for base classes)
    bool is_abstract;  // True if class is abstract (cannot be instantiated)
    FieldSymbol* fields;
    int field_count;
    MethodSymbol* methods;
    int method_count;
    const struct Stmt* decl; // The declaration, NULL for types that are not classes
    int instance_size;  // Total size in bytes (VTable pointer + all fields)
    char* return_class_name;  // For methods that return a class type
    bool is_enum;      // An enum whose values are plain integers
    /* An enum with payloads is a class with the field ENUM_TAG_FIELD, and each
     * of its variants a subclass "Enum.Variant" with the values as fields. */
    bool has_payloads;
    bool is_variant;
    int variant_index; // Tag of an is_variant class
    char** enum_variants;
    int enum_variant_count;
    /* Chosen by mir_lower_enums.c for enums with payloads and their variants. */
    enum { ENUM_STORAGE_UNKNOWN, ENUM_STORAGE_OBJECT, ENUM_STORAGE_WORD,
           ENUM_STORAGE_TAGGED } storage;
    int word_bits;     // Bits in use if the enum is ENUM_STORAGE_WORD
    int reference_tag; // Bits beside the address if the variant is ENUM_STORAGE_TAGGED
    bool is_template;  // Declared with type parameters: only its instances are types
    const char* template_name; // `Option` for an instance of Option<T>; borrowed from the AST
};

#define ENUM_TAG_FIELD ".tag" /* not a name a program can write */

// Trait method signature (required-method contract)
struct TraitMethodSymbol {
    char* name;
    DataType return_type;
    char* return_class_name;  // For return_type == TYPE_CLASS
    DataType* param_types;
    int param_count;
    bool has_default;         // True if the trait provides a default implementation
};

// Trait symbol
struct TraitSymbol {
    char* name;
    TraitMethodSymbol* methods;
    int method_count;
};

typedef struct {
    char* name;
    SymbolKind kind;
    DataType type;
    int scope_depth;
    bool is_template; /* a function with type parameters */
    bool is_initialized;
    bool is_mutable;
    bool is_const;
    /* Borrowed static-array type. elem_init tracks constant indexes 0..63.
     * elem_extra tracks indexes 64..n-1. A single element store does not
     * mark the whole object initialized. */
    struct TypeInfo* array_type_info;
    uint64_t elem_init;
    uint8_t* elem_extra;
    int array_len;

    // For functions
    DataType* param_types;
    OwnershipMode* param_ownerships;
    int param_count;
    OwnershipMode param_ownership; /* For SYMBOL_PARAMETER: OWNED, BORROW, BORROW_MUT */
    DataType return_type;
    /* When this symbol's callable type has a structured signature that the flat
     * DataType fields cannot express (e.g. `-> lambda(int) -> int`, or a
     * lambda-typed parameter), this holds the full function TypeInfo. Owned by
     * the AST (a borrowed pointer into a Stmt/Parameter); not freed here. */
    struct TypeInfo* return_type_info;
    /* Complete signature of a function or function-typed binding. Owned. */
    struct TypeInfo* fn_type;
    /* Lambdas that captured this binding by value. A later assignment would
     * not reach them, so it is recorded on the lambda. Borrowed from the AST. */
    struct Expr** captured_by;
    int captured_by_count;
    bool is_extern;
    bool is_async;         // True for async functions
    bool is_closure_value; // Function-valued binding backed by a closure handle
    int closure_capture_count;
    DataType* closure_capture_types;
    int closure_lambda_id;
    bool is_heap_allocated;
    bool has_heap_array_elem_type;
    DataType heap_array_elem_type;
    /* Full element type of a heap array or slice binding: carries the class
     * name or function signature that heap_array_elem_type cannot. Owned. */
    struct TypeInfo* heap_elem_info;
    bool is_enum_variant;
    int64_t const_int_value;
    char* enum_name;

    // For classes
    ClassSymbol* class_info;

    // For traits
    TraitSymbol* trait_info;

    // Ownership tracking (Casprix)
    void* ownership_data;  // Points to OwnershipInfo structure
} Symbol;

typedef struct {
    Symbol** symbols;
    int count;
    int capacity;
    bool uses_exceptions; /* The program contains a throw statement */
} SymbolTable;

// Symbol table operations
void init_symbol_table(SymbolTable* table);
void free_symbol_table(SymbolTable* table);

bool add_symbol(SymbolTable* table, const char* name, SymbolKind kind, 
                DataType type, int scope_depth);
bool add_function(SymbolTable* table, const char* name, DataType return_type,
                  DataType* param_types, int param_count, int scope_depth);
bool add_extern_function(SymbolTable* table, const char* name, DataType return_type,
                         DataType* param_types, int param_count, int scope_depth);

Symbol* lookup_symbol(SymbolTable* table, const char* name);
void enter_scope(SymbolTable* table, int* scope_depth);
void exit_scope(SymbolTable* table, int* scope_depth);

void print_symbol_table(SymbolTable* table);

// Class-specific operations
bool add_class(SymbolTable* table, const char* name, const char* parent_name, int scope_depth);
ClassSymbol* lookup_class(SymbolTable* table, const char* name);
bool add_field_to_class(ClassSymbol* class_sym, const char* name, DataType type,
                        const char* class_name, bool is_static, AccessModifier access,
                        bool is_const, bool is_mutable);
bool add_method_to_class(ClassSymbol* class_sym, const char* name, DataType return_type,
                         DataType* param_types, const OwnershipMode* param_ownerships,
                         int param_count, bool is_constructor, bool is_static, AccessModifier access);
FieldSymbol* find_field(ClassSymbol* class_sym, const char* name);
/* The class "Enum.Variant", or NULL. */
ClassSymbol* lookup_variant(SymbolTable* table, const ClassSymbol* type, const char* variant);
MethodSymbol* find_method(ClassSymbol* class_sym, const char* name);
/* True if the class itself declares the method. */
bool class_own_method(const ClassSymbol* class_sym, const char* name);
/* Like find_method, and reports the class whose declaration was found. */
MethodSymbol* find_method_owner(ClassSymbol* class_sym, const char* name, ClassSymbol** owner);
/* Virtual slots of a class, inherited ones included. Slot numbers are
 * MethodSymbol.vtable_index; an override shares the slot of its base method. */
int class_vtable_size(const ClassSymbol* class_sym);
MethodSymbol* class_vtable_method(ClassSymbol* class_sym, int slot, ClassSymbol** owner);
bool is_subclass_of(ClassSymbol* child, ClassSymbol* parent);

// Trait-specific operations
bool add_trait(SymbolTable* table, const char* name, int scope_depth);
TraitSymbol* lookup_trait(SymbolTable* table, const char* name);
bool add_method_to_trait(TraitSymbol* trait_sym, const char* name, DataType return_type,
                         const char* return_class_name, DataType* param_types,
                         int param_count, bool has_default);
TraitMethodSymbol* find_trait_method(TraitSymbol* trait_sym, const char* name);

#endif // SYMTABLE_H
