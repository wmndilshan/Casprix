# CASPRIX v1 Syntax Grammar (EBNF Draft)

This grammar defines the normalized CASPRIX surface syntax for parser
implementation and syntax governance.

Status: this is a drafting document. The grammar tracks the intended v1 surface;
the implemented parser is close but not identical. Where this file and the
compiler disagree, the compiler is authoritative. Known implemented features not
fully reflected below include `async` / `await` (state-machine lowering is in
`src/compiler/middle/async.c`) and range patterns in `match`.

## 1. Lexical Notes

- Keywords are reserved: `import`, `as`, `public`, `private`, `let`, `mut`, `const`, `func`, `struct`, `class`, `trait`, `impl`, `for`, `in`, `if`, `else`, `while`, `loop`, `match`, `return`, `throw`, `try`, `catch`, `finally`.
- Statement terminator is `;` except for block-terminated declarations and control-flow blocks.
- Line comments: `// ...`
- Block comments: `/* ... */`

Implemented but not fully specified below:
- `async` / `await` — parsed and checked; `await` is only valid inside an
  `async func`. No backend implements them, so compiling an `async func` is an
  error.

Parsed but not yet implemented (compiler emits a "not implemented yet"
diagnostic):
- `spawn`

Not yet supported at all:
- `where` clauses on generic declarations
- `scope` blocks
- `union` — parsed, then rejected with "Unions are not supported yet"

## 2. Top-Level

```ebnf
Program          = { TopDecl } EOF ;

TopDecl          = ImportDecl
                 | ConstDecl
                 | FuncDecl
                 | StructDecl
                 | ClassDecl
                 | TraitDecl
                 | ImplDecl ;

ImportDecl       = "import" StringLit [ "as" Ident ] ";" ;

QualifiedIdent   = Ident { "." Ident } ;
Ident            = Letter { Letter | Digit | "_" } ;
```

## 3. Visibility and Modifiers

```ebnf
Visibility       = "public" | "private" | "protected" ;
OptVisibility    = [ Visibility ] ;

MemberModifier   = [ Visibility ] [ "static" ] ;
MethodModifier   = MemberModifier [ "abstract" ] ;
FieldBinding     = "let" | "mut" | "const" ;
```

Constraints:
- `static` is valid only inside `class`.
- Canonical class fields use `let`, `mut`, or `const`; legacy `field name: T` and bare `name: T` forms remain compatibility syntax only.

## 4. Declarations

```ebnf
ConstDecl        = "const" Ident [ ":" Type ] "=" Expr ";" ;

LetDecl          = "let" Ident [ ":" Type ] "=" Expr ";" ;
MutDecl          = "mut" Ident ":" Type [ "=" Expr ] ";" ;
InferMutDecl     = Ident ":=" Expr ";" ;

FuncDecl         = OptVisibility "func" Ident
                   GenericParams?
                   "(" ParamList? ")"
                   ReturnType?
                   FuncBody ;

ReturnType       = "->" Type ;
FuncBody         = Block | "=>" Expr ";" ;

ParamList        = Param { "," Param } ;
Param            = Ident ":" Type ;
```

## 5. Structs, Classes, Traits, Impls

```ebnf
StructDecl       = OptVisibility "struct" Ident GenericParams? StructBody ;
StructBody       = "{" { StructMember } "}" ;
StructMember     = FieldDecl ;

EnumDecl         = OptVisibility "enum" Ident GenericParams?
                   "{" Variant { "," Variant } [ "," ] "}" ;
Variant          = Ident [ "(" Payload { "," Payload } ")" ] ;
Payload          = [ Ident ":" ] Type ;

ClassDecl        = OptVisibility "class" Ident GenericParams? ClassBody ;
ClassBody        = "{" { ClassMember } "}" ;
ClassMember      = ClassFieldDecl | MethodDecl ;

FieldDecl        = Ident ":" Type ";" ;
ClassFieldDecl   = MemberModifier FieldBinding Ident ":" Type
                   [ "=" Expr ] ";" ;

MethodDecl       = MethodModifier "func" Ident
                   GenericParams?
                   "(" ReceiverOrParamList? ")"
                   ReturnType?
                   FuncBody ;

ReceiverOrParamList = Receiver [ "," ParamList ] | ParamList ;
Receiver         = "self" ":" ( "&" | "&mut" ) Type ;

TraitDecl        = OptVisibility "trait" Ident GenericParams? TraitBody ;
TraitBody        = "{" { TraitItem } "}" ;
TraitItem        = [ "func" ] Ident GenericParams?
                   "(" ParamList? ")"
                   ReturnType?
                   ";" ;

ImplDecl         = "impl" GenericParams? Type [ "for" Type ]
                   "{" { MethodDecl } "}" ;
```

## 6. Generics and Constraints

```ebnf
GenericParams    = "<" GenericParam { "," GenericParam } ">" ;
GenericParam     = Ident [ ":" TypeBoundList ] ;
TypeBoundList    = TypeBound { "+" TypeBound } ;
TypeBound        = QualifiedIdent [ TypeArgs ] ;

TypeArgs         = "<" Type { "," Type } ">" ;
```

## 7. Types

```ebnf
Type             = RefType | PrimaryType ;
RefType          = "&" [ "mut" ] Type ;

PrimaryType      = NamedType
                 | ArrayType
                 | SliceType
                 | TupleType
                 | LambdaType ;

NamedType        = QualifiedIdent [ TypeArgs ] ;
ArrayType        = "[" Type ";" Expr "]" ;
SliceType        = "[" Type "]" ;
TupleType        = "(" Type { "," Type } [ "," ] ")" ;
LambdaType       = "lambda" "(" [ Type { "," Type } ] ")" "->" Type ;
```

## 8. Statements and Blocks

```ebnf
Block            = "{" { Stmt } "}" ;

Stmt             = LetDecl
                 | MutDecl
                 | InferMutDecl
                 | ConstDecl
                 | ExprStmt
                 | ReturnStmt
                 | ThrowStmt
                 | IfStmt
                 | WhileStmt
                 | ForStmt
                 | LoopStmt
                 | MatchStmt
                 | TryStmt ;

ExprStmt         = Expr ";" ;
ReturnStmt       = "return" [ Expr ] ";" ;
ThrowStmt        = "throw" Expr ";" ;

IfStmt           = "if" Expr Block [ "else" ( IfStmt | Block ) ] ;
WhileStmt        = "while" Expr Block ;
ForStmt          = "for" Ident "in" Expr Block ;
LoopStmt         = "loop" Block ;
TryStmt          = "try" Block { CatchClause } [ FinallyClause ] ;   (* at least one of them *)
CatchClause      = "catch" "(" [ Ident ":" Ident ] ")" Block ;       (* a class; none: everything *)
FinallyClause    = "finally" Block ;
```

## 9. Match and Patterns

```ebnf
MatchStmt        = "match" Expr "{" MatchArm { MatchArm } "}" ;
MatchArm         = Pattern "=>" ( Block | Stmt ) [ "," ] ;

Pattern          = "_"
                 | RangePattern
                 | VariantPattern
                 | Expr ;                              (* compared with "==" *)

RangePattern     = Expr ( ".." | "..=" ) Expr ;
VariantPattern   = [ Ident "." ] Ident [ "(" SubPattern { "," SubPattern } ")" ] ;
SubPattern       = "_" | Ident | VariantPattern
                 | [ "-" ] Literal [ ( ".." | "..=" ) [ "-" ] Literal ] ;
```

An `Ident` inside a variant gives the value a name. Arms, coverage and the
types of `match` are described in [Enums](architecture/enums.md).

## 10. Expressions

```ebnf
Expr             = AssignExpr ;

AssignExpr       = LogicalOrExpr [ AssignOp AssignExpr ] ;
AssignOp         = "=" | "+=" | "-=" | "*=" | "/=" ;

LogicalOrExpr    = LogicalAndExpr { "||" LogicalAndExpr } ;
LogicalAndExpr   = EqualityExpr { "&&" EqualityExpr } ;
EqualityExpr     = RelExpr { ( "==" | "!=" ) RelExpr } ;
RelExpr          = AddExpr { ( "<" | "<=" | ">" | ">=" ) AddExpr } ;
AddExpr          = MulExpr { ( "+" | "-" ) MulExpr } ;
MulExpr          = CastExpr { ( "*" | "/" | "%" ) CastExpr } ;
CastExpr         = UnaryExpr { "as" Type } ;

UnaryExpr        = ( "!" | "-" | "&" | "*" ) UnaryExpr
                 | PostfixExpr ;

PostfixExpr      = PrimaryExpr { PostfixOp } ;
PostfixOp        = CallOp | IndexOp | SliceOp | FieldOp ;
CallOp           = "(" ArgList? ")" ;
IndexOp          = "[" Expr "]" ;
SliceOp          = "[" Expr? ".." Expr? "]" ;
FieldOp          = "." Ident ;

ArgList          = Expr { "," Expr } ;

PrimaryExpr      = Literal
                 | Ident
                 | QualifiedIdent
                 | "(" Expr ")"
                 | ArrayLiteral
                 | StructLiteral
                 | ClosureExpr
                 | MatchExpr ;

MatchExpr        = "match" Expr "{" MatchArm { MatchArm } "}" ;   (* an arm is an Expr, or leaves *)

ArrayLiteral     = "[" [ Expr { "," Expr } [ "," ] ] "]" ;
StructLiteral    = Ident [ TypeArgs ] "{" InitFieldList? "}" ;
InitFieldList    = InitField { "," InitField } [ "," ] ;
InitField        = Ident ":" Expr ;

ClosureExpr      = "|" ClosureParams? "|" ClosureTail ;
ClosureParams    = ClosureParam { "," ClosureParam } ;
ClosureParam     = Ident [ ":" Type ] ;
ClosureTail      = ( "->" Type )? ( Block | "=>" Expr ) ;
```

### 10.1 Conversions with `as`

`as` converts between `i8`..`i64`, `u8`..`u64`, `f32` and `f64` (and their
aliases). Everything else is an error: `bool`, `char`, strings, objects, enums,
pointers, `i128`, `u128`, `f16` and `bf16`. It binds tighter than `*` and looser
than a prefix operator: `-1 as u8` is `(-1) as u8`, which is 255.

| From | To | Result |
|---|---|---|
| integer | narrower, or other sign | The low bits are kept |
| integer | wider | The value is kept: sign-extended if the *source* is signed, zero-extended if not |
| integer | float | The nearest value, ties to even |
| float | integer | Cut off toward zero; out of range gives the nearest limit, NaN gives 0 |
| `f32` | `f64` | Exact |
| `f64` | `f32` | The nearest value, ties to even; too large gives infinity |

No conversion traps, and every backend and optimization level gives the same
result, also for constants.

### 10.2 Struct literals

`Name { field: value, ... }` creates an object like `new Name()`. A struct is a
class with public members, so the result is a reference and has the same lifetime.

- The `{` is on the same line as the name.
- The values are computed in the order in which they are written. Then the
  object is created and all field initializers run, as with `new`. Then the
  values are stored.
- Every field without an initializer has to be named, inherited ones too. A
  field that is unknown, named twice, static, `const` or not accessible here is
  an error, and so is a value of another type.
- A class with a constructor has no literals: they would go around it.
- In the head of `if`, `while`, `for` and `match` a literal needs parentheses,
  because `{` starts the block there.

### 10.3 Fixed arrays in fields

A field of type `[T; n]`, with a numeric or `bool` `T`, is stored inside the object.
Assigning it copies the elements. An index outside a fixed array stops the program.

## 11. Literals

```ebnf
Literal          = IntLit | FloatLit | BoolLit | CharLit | StringLit | NullLit ;
BoolLit          = "true" | "false" ;
NullLit          = "null" ;
```

Lexical constraints (semantic phase):
- integer suffixes allowed: `i8/i16/i32/i64/u8/u16/u32/u64/int`
- float suffixes allowed: `f32/f64/float`
- `int` and `float` are target-profile aliases resolved in type checking

## 12. Governance Constraints (Non-grammar)

- No implicit dynamic typing
- No syntax that implies hidden heap allocation
- No user-defined operator precedence or custom operator tokens in v1
- Trait-based operator overloading only

## 13. Parser Notes

- Preferred strategy: recursive descent + Pratt expression parser.
- `match` at the start of a statement is a statement, and an expression everywhere else.
- `Receiver` requires lookahead on `self :` in method parameter list.
- Legacy class field spellings like `field name: T;` and bare `name: T;` remain
  parser-compatible for migration, but they are not part of the normalized v1
  surface.
- `async` / `await` are implemented (parser productions plus state-machine
  lowering in `src/compiler/middle/async.c`). `spawn` parses but is rejected
  with a "not implemented yet" diagnostic.
- Closure literals parse and compile. Non-capturing lambdas and read-only
  captures work as values and calls; mutable captures work for non-escaping
  closures (bound to a local, called, passed to a plain-function parameter).
  Returning a capturing closure from a function is rejected with a diagnostic.
