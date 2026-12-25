# Permanent cross-backend regression for managed ARC strings.
# Verifies empty strings, literals, aliasing, concatenation, equality,
# function args/returns, and strings stored in managed class fields across
# CVM (no unreclaimed objects), direct native (regalloc + spill-all), and --native.

include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(str_empty
"func main() -> int {
    let s = \"\"
    if s == \"\" {
        return 3
    }
    return 0
}"
3)

managed_case(str_concat_eq
"func main() -> int {
    let a = \"hello \"
    let b = \"world\"
    let c = a + b
    let alias = c
    if alias == \"hello world\" {
        if a != b {
            return 7
        }
    }
    return 1
}"
7)

managed_case(str_return_and_field
"class Label {
    mut text: string
}
func make_greeting() -> string {
    let g = \"hi \" + \"cpx\"
    return g
}
func main() -> int {
    let lbl = new Label()
    lbl.text = make_greeting()
    if lbl.text == \"hi cpx\" {
        return 11
    }
    return 2
}"
11)

managed_case(str_in_cycle
"class Node {
    mut next: Node
    mut name: string
}
func main() -> int {
    let a = new Node()
    let b = new Node()
    a.name = \"alpha\"
    b.name = \"beta\"
    a.next = b
    b.next = a
    if a.name != b.name {
        return 13
    }
    return 3
}"
13)

# Legacy AST backend regression (previously crashed with 0xC0000005 on string concat).
managed_legacy(legacy_str_concat
"func main() -> int {
    let a = \"hi \"
    let b = \"cpx\"
    let c = a + b
    if c == \"wrong\" {
        return 99
    }
    if c == \"hi cpx\" {
        if a != b {
            return 11
        }
    }
    return 0
}"
11)

message("managed strings cross-backend regression passed")
