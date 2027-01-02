# Cross-backend regression for ARC-managed mutable strbuf.
# Verifies creation, append, growth, clear, to_string snapshot independence,
# function args/returns, class fields, aliasing, cyclic leaf cleanup, drop(sb),
# and compile-time safety rejections across CVM (no unreclaimed objects), direct native
# (regalloc + spill-all), and --native at O0 and O2.

include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

managed_case(strbuf_basic_growth
"func main() -> int {
    mut sb: strbuf = strbuf_new()
    sb.append(\"hello \")
    sb.append(\"casprix \")
    sb.append(\"strbuf!\")
    let snap = sb.to_string()
    let ln = sb.len()
    sb.clear()
    if sb.len() == 0i64 {
        if ln == 21i64 {
            if snap == \"hello casprix strbuf!\" {
                return 7
            }
        }
    }
    return 1
}"
7)

managed_case(strbuf_with_cap_and_from
"func make_buf() -> strbuf {
    mut b: strbuf = strbuf_from(\"ab\")
    b.append(\"cd\")
    return b
}
func main() -> int {
    mut sb: strbuf = strbuf_with_cap(4)
    let other: strbuf = make_buf()
    sb.append(other)
    sb.append(\"efghijklmnop\")
    if sb.len() == 16i64 {
        if sb.cap() >= 16i64 {
            if sb.to_string() == \"abcdefghijklmnop\" {
                return 11
            }
        }
    }
    return 2
}"
11)

managed_case(strbuf_in_cycle_and_field
"class Node {
    mut next: Node
    mut buf: strbuf
}
func main() -> int {
    let a: Node = new Node()
    let b: Node = new Node()
    a.buf = strbuf_from(\"alpha\")
    b.buf = strbuf_from(\"beta\")
    a.next = b
    b.next = a
    if a.buf.to_string() != b.buf.to_string() {
        return 13
    }
    return 3
}"
13)

managed_case(strbuf_drop_and_reinit
"func main() -> int {
    mut sb: strbuf = strbuf_from(\"first\")
    drop(sb)
    sb = strbuf_from(\"second\")
    if sb.to_string() == \"second\" {
        return 17
    }
    return 4
}"
17)

managed_reject(neg_strbuf_slice
"func main() -> int {
    mut sb: strbuf = strbuf_from(\"abc\")
    let s = sb[0..2]
    return 0
}"
"Cannot index or slice mutable strbuf")

managed_reject(neg_strbuf_index
"func main() -> int {
    mut sb: strbuf = strbuf_from(\"abc\")
    let c = sb[0]
    return 0
}"
"Cannot index or slice mutable strbuf")

managed_reject(neg_strbuf_mutate_immutable
"func main() -> int {
    let sb: strbuf = strbuf_from(\"abc\")
    sb.append(\"x\")
    return 0
}"
"Cannot mutate immutable strbuf")

managed_reject(neg_strbuf_mutate_borrowed
"func main() -> int {
    mut sb: strbuf = strbuf_from(\"abc\")
    let r = &sb
    sb.append(\"x\")
    print(r.to_string())
    return 0
}"
"Cannot mutate strbuf .* while borrowed")

managed_reject(neg_strbuf_implicit_from_string
"func main() -> int {
    let sb: strbuf = \"abc\"
    return 0
}"
"mismatch|incompatible|strbuf")

message("managed strbuf cross-backend regression passed")
