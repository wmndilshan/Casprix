# throw, try, catch and finally: docs/architecture/exceptions.md.
#
# Each program runs on CVM, --native and direct native (register allocated and
# spill-all) at -O0 and -O2. Checked are its exit code, its output, and that it
# released everything it allocated. The expected values follow from the rules.
include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

function(exception_run cell tag expect output error)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env ${ARGN}
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 60)
    managed_check_run("${cell}" ${tag} "${rc}" "${expect}" "${errv}")
    string(REPLACE "\r" "" outv "${outv}")
    string(REGEX REPLACE "  Prepared MIR:[^\n]*\n" "" outv "${outv}")
    string(REPLACE "\n" "," outv "${outv}")
    string(REGEX REPLACE ",$" "" outv "${outv}")
    if(NOT outv STREQUAL "${output}")
        message(FATAL_ERROR "${cell} printed '${outv}', expected '${output}'")
    endif()
    if(NOT error STREQUAL "" AND NOT errv MATCHES "${error}")
        message(FATAL_ERROR "${cell} does not report '${error}':\n${errv}")
    endif()
endfunction()

# exception_case(<name> <exit code> <printed lines, joined by commas>
#                <text on the error stream> <source> [NO_DIRECT])
function(exception_case name expect output error source)
    managed_shard_gate()
    set(input "${OUTPUT_DIR}/${name}.cpx")
    file(WRITE "${input}" "${source}\n")
    set(modes native direct spill)
    if("NO_DIRECT" IN_LIST ARGN)
        set(modes native)
    endif()
    foreach(level IN ITEMS 0 2)
        exception_run("${name} CVM O${level}" CVM_ARC_STATS "${expect}" "${output}" "${error}"
            CASPRIX_CVM_ARC_STATS=1 "${CASPRIX_EXE}" --execute --opt-level=${level} "${input}")
        foreach(mode IN LISTS modes)
            set(cell "${name} ${mode} O${level}")
            set(base "${OUTPUT_DIR}/${name}_${mode}${level}")
            set(option --mir-native-direct)
            set(spill_all 0)
            if(mode STREQUAL "native")
                set(option --native)
            elseif(mode STREQUAL "spill")
                set(spill_all 1)
            endif()
            execute_process(COMMAND "${CMAKE_COMMAND}" -E env "CASPRIX_DIRECT_SPILL_ALL=${spill_all}"
                    "${CASPRIX_EXE}" ${option} --opt-level=${level} -o "${base}" "${input}"
                WORKING_DIRECTORY "${SOURCE_ROOT}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE outv ERROR_VARIABLE errv TIMEOUT 180)
            if(NOT rc EQUAL 0)
                message(FATAL_ERROR "${cell} failed to compile (${rc}):\n${errv}\n${outv}")
            endif()
            exception_run("${cell}" NATIVE_ARC_STATS "${expect}" "${output}" "${error}"
                CASPRIX_NATIVE_ARC_STATS=1 "${base}${EXE_SUFFIX}")
        endforeach()
    endforeach()
endfunction()

# Calls that can throw but do not.
exception_case(none 3 "" "" [==[
class E { mut c: int }
func f(x: int) -> int { if x > 100 { throw new E() } return x }
func main() -> int { mut r: int = 0
 try { r = f(3) } catch (e: E) { r = 9 }
 return r }]==])

# Thrown and caught in one function.
exception_case(local 9 "1,3" "" [==[
class E { mut c: int
 func E(v: int) { this.c = v } }
func main() -> int { mut r: int = 0
 try { print(1) throw new E(9) print(2) } catch (e: E) { print(3) r = e.c }
 return r }]==])

# Through two callers, each of which owns a string.
exception_case(cross 42 "" "" [==[
class E { mut c: int
 func E(v: int) { this.c = v } }
func a(x: int) -> int { let s: string = "a" + "b" if x > 0 { throw new E(x) } return 1 }
func b(x: int) -> int { let t: string = "c" + "d" let r: int = a(x) return r + 1 }
func main() -> int {
 try { return b(42) } catch (e: E) { return e.c }
 }]==])

# The first clause that takes the class wins, a superclass included.
exception_case(order 21 "base,other,derived" "" [==[
class A { mut c: int }
class B extends A { mut d: int }
class C { mut z: int }
func t(k: int) -> void { if k == 0 { throw new A() } if k == 1 { throw new C() } throw new B() }
func one(k: int) -> int {
 try { t(k) } catch (b: B) { print("derived") return 10 } catch (a: A) { print("base") return 1 } catch () { print("other") return 10 }
 return 0 }
func main() -> int { return one(0) + one(1) + one(2) }]==])

# The exact class survives a rethrow through a variable of the base class.
exception_case(rethrow 7 "in,out" "" [==[
class A { mut c: int }
class B extends A { mut d: int }
func f() -> void { let x: A = new B() throw x }
func main() -> int {
 try { try { f() } catch (e: A) { print("in") throw e } } catch (b: B) { print("out") return 7 }
 return 1 }]==])

# Nothing catches it: reported, exit code 1, everything released.
exception_case(unhandled 1 "5" "Unhandled exception: Oops" [==[
class Oops { mut c: string
 func Oops(s: string) { this.c = s } }
func f(n: int) -> int { let q: string = "x" + "y" if n == 0 { throw new Oops("a" + "b") } return f(n - 1) }
func main() -> int { print(5) return f(4) }]==])

# The same for module statements, which have no main.
exception_case(unhandled_top 1 "5" "Unhandled exception: Oops" [==[
class Oops { mut c: int }
let g: string = "a" + "b"
print(5)
throw new Oops()]==])

exception_case(top_then_main 1 "5" "Unhandled exception: Oops" [==[
class Oops { mut c: int }
let g: string = "a" + "b"
func main() -> void { print(5) throw new Oops() }]==])

# finally after a normal end, an unused clause and a used one.
exception_case(fin 0 "1,f,2,f,c,f,end" "" [==[
class E { mut c: int }
func main() -> int {
 try { print(1) } finally { print("f") }
 try { print(2) } catch (e: E) { print("no") } finally { print("f") }
 try { throw new E() } catch (e: E) { print("c") } finally { print("f") }
 print("end")
 return 0 }]==])

exception_case(fin_return 5 "f1,f2" "" [==[
class E { mut c: int }
func f() -> int { try { try { return 5 } finally { print("f1") } } finally { print("f2") } return 6 }
func main() -> int { return f() }]==])

# The result is owned while finally runs.
exception_case(fin_ret_managed 2 "f,ab" "" [==[
class E { mut c: int }
func f(k: int) -> string { let l: string = "z" + "z"
 try { if k == 1 { throw new E() } return "a" + "b" } catch () { return "c" + "d" } finally { let m: string = l + "!" print("f") } }
func main() -> int { print(f(0))
 return 2 }]==])

# break and continue run it, too.
exception_case(fin_loop 6 "f0,f1,f2,f3" "" [==[
class E { mut c: int }
func main() -> int { mut n: int = 0
 for i in 0..10 {
  let s: string = "a" + "b"
  try { let t: string = s + "c" if i == 1 { continue } if i == 3 { break } n = n + 3 } finally { print("f" + (match_name(i))) }
 }
 return n }
func match_name(i: int) -> string { if i == 0 { return "0" } if i == 1 { return "1" } if i == 2 { return "2" } return "3" }]==])

# An exception from finally replaces the one in flight.
exception_case(fin_replaces 2 "f" "" [==[
class A { mut s: string
 func A() { this.s = "x" + "y" } }
class B { mut s: string
 func B() { this.s = "x" + "z" } }
func main() -> int {
 try { try { throw new A() } finally { print("f") throw new B() } } catch (a: A) { return 1 } catch (b: B) { return 2 }
 return 3 }]==])

# It also replaces a result.
exception_case(fin_replaces_ret 4 "" "" [==[
class A { mut s: string
 func A() { this.s = "x" + "y" } }
func g() -> string { try { return "q" + "r" } finally { throw new A() } }
func main() -> int { try { print(g()) } catch (a: A) { return 4 }
 return 3 }]==])

# A constructor that throws: its object goes, with the fields it has set.
exception_case(ctor 8 "" "" [==[
class E { mut c: int }
class Box { mut a: string
 mut b: string
 func Box(n: int) { this.a = "a" + "b" if n > 0 { throw new E() } this.b = "c" + "d" } }
func main() -> int { mut r: int = 0
 try { let b: Box = new Box(0) let c: Box = new Box(1) r = 1 } catch (e: E) { r = 8 }
 return r }]==])

# Arguments evaluated before the one that throws.
exception_case(args 11 "" "" [==[
class E { mut c: int }
class P { mut v: int }
func bad(n: int) -> P { if n > 0 { throw new E() } return new P() }
func take(a: P, b: P, c: string) -> int { return a.v + b.v }
func main() -> int { mut r: int = 0
 let keep: P = new P()
 try { r = take(new P(), bad(1), "s" + "t") } catch (e: E) { r = r + 1 }
 try { r = r + take(keep, bad(1), "s" + "t") } catch (e: E) { r = r + 10 }
 return r + keep.v }]==])

# Elements, operands and stored values in the same position.
exception_case(lists 12 "" "" [==[
class E { mut c: int }
class P { mut v: int }
func bad(n: int) -> P { if n > 0 { throw new E() } return new P() }
func str(n: int) -> string { if n > 0 { throw new E() } return "k" + "j" }
func main() -> int { mut r: int = 0
 try { let a = [new P(), bad(0), bad(1)] r = 100 } catch (e: E) { r = r + 1 }
 try { let s: string = "a" + "b" + str(0) + str(1) r = 100 } catch (e: E) { r = r + 1 }
 try { mut xs: Array<string> = ["a" + "b", "c"] xs[idx(1)] = "d" + "e" r = 100 } catch (e: E) { r = r + 10 }
 return r }
func idx(n: int) -> int { if n > 0 { throw new E() } return 0 }]==])

exception_case(closure 33 "" "" [==[
class E { mut c: int
 func E(c: int) { this.c = c } }
func apply(f: lambda(int) -> int, x: int) -> int { return f(x) }
func main() -> int { let s: string = "a" + "b"
 let f = |x: int| -> int { let t: string = s + "c" if x > 1 { throw new E(x) } return x }
 mut r: int = 0
 try { r = apply(f, 1) r = r + apply(f, 32) } catch (e: E) { r = r + e.c }
 return r }]==])

exception_case(virt 15 "" "" [==[
class E { mut c: int }
class S { func area(n: int) -> int { return n } }
class T extends S { func area(n: int) -> int { let q: string = "u" + "v" throw new E() } }
func go(s: S) -> int { try { return s.area(5) } catch (e: E) { return 10 } }
func main() -> int { return go(new S()) + go(new T()) }]==])

# The iterated array and the loop variable are owned by the loops.
exception_case(loopthrow 45 "" "" [==[
class E { mut c: int
 func E(c: int) { this.c = c } }
func main() -> int { mut n: int = 0
 let names = ["a" + "b", "c", "d"]
 for i in 0..10 { try { for s in names { let z: string = s + "!" if i >= 0 { throw new E(i) } } } catch (e: E) { n = n + e.c } }
 return n }]==])

# What was moved or dropped is not released again.
exception_case(moved 3 "" "" [==[
class E { mut c: int }
class P { mut v: int }
func eat(p: P) -> int { throw new E() }
func main() -> int { mut r: int = 0
 let p: P = new P() let q: P = new P()
 try { r = eat(move p) } catch (e: E) { r = 1 }
 try { drop(q) throw new E() } catch (e: E) { r = r + 2 }
 return r }]==])

# A program without throw.
exception_case(nofinthrow 3 "t,f" "" [==[
func f() -> int { try { print("t") return 3 } finally { print("f") } }
func main() -> int { return f() }]==])

exception_case(generic 4 "" "" [==[
class E { mut c: int }
class Bx<T> { mut v: T
 func Bx(v: T) { this.v = v }
 func get(k: int) -> T { if k > 0 { throw new E() } return this.v } }
func main() -> int { let b: Bx<string> = new Bx<string>("a" + "b")
 try { print(b.get(1)) } catch (e: E) { return 4 }
 return 1 }]==])

# The value waits while the place it goes to is evaluated.
exception_case(places 111 "" "" [==[
class E { mut c: int }
class P { mut v: string
 func P(v: string) { this.v = v } }
func at(n: int) -> P { if n > 0 { throw new E() } return new P("a" + "b") }
func str(n: int) -> string { if n > 0 { throw new E() } return "k" + "j" }
func main() -> int { mut r: int = 0
 let p: P = new P("x" + "y")
 try { at(1).v = "q" + "r" } catch () { r = r + 1 }
 try { p.v = str(1) } catch () { r = r + 10 }
 try { p.v = p.v + str(0) + str(1) } catch () { r = r + 100 }
 return r }]==])

# Static methods, super calls and temporary receivers.
exception_case(staticm 6 "" "" [==[
class E { mut c: int }
class M { static func go(n: int, s: string) -> int { if n > 1 { throw new E() } return n } }
class N extends M { mut z: int
 func N(z: int) { this.z = z }
 func hop(n: int) -> int { return n + this.z } }
class O extends N { func hop(n: int) -> int { if n > 2 { throw new E() } return super.hop(n) } }
func mk(z: int) -> N { return new O() }
func main() -> int { mut r: int = 0
 try { r = M.go(1, "a" + "b") r = M.go(2, "a" + "b") } catch () { r = r + 2 }
 try { r = r + mk(0).hop(1) + mk(0).hop(3) } catch () { r = r + 3 }
 return r }]==])

# A named function used as a value.
exception_case(fnref 9 "" "" [==[
class E { mut c: int }
func risky(n: int) -> int { if n > 2 { throw new E() } return n }
func call(f: lambda(int) -> int, n: int) -> int { let s: string = "a" + "b" return f(n) }
func main() -> int { mut r: int = 0
 try { r = call(risky, 2) r = call(risky, 3) } catch (e: E) { r = r + 7 }
 return r }]==])

# break and continue across two finally blocks.
exception_case(twofin 7 "a0,b0,a1,b1,a2,b2" "" [==[
class E { mut c: int }
func name(i: int) -> string { if i == 0 { return "0" } if i == 1 { return "1" } return "2" }
func main() -> int { mut n: int = 1
 mut i: int = 0
 while i < 9 {
  let me: int = i
  i = i + 1
  try { try { if me == 0 { continue } if me == 2 { break } n = n + 6 } finally { let k: string = "a" + name(me) print(k) } } finally { print("b" + name(me)) }
 }
 return n }]==])

exception_case(catch_throws 5 "f,f2" "" [==[
class E { mut s: string
 func E(s: string) { this.s = s } }
class F extends E { mut q: int
 func F(q: int) { this.q = q this.s = "u" + "v" } }
func go() -> void { try { throw new E("a" + "b") } catch (e: E) { throw new F(5) } finally { print("f") } }
func main() -> int { try { go() } catch (f: F) { return f.q } finally { print("f2") } return 0 }]==])

# The exception in flight is set aside while finally handles another one.
exception_case(try_in_finally 3 "i,o" "" [==[
class E { mut c: int }
func main() -> int { mut r: int = 0
 try { try { throw new E() } finally { try { throw new E() } catch () { print("i") r = r + 1 } } } catch () { print("o") r = r + 2 }
 return r }]==])

exception_case(whilecond 4 "" "" [==[
class E { mut c: int }
func more(n: int) -> bool { let s: string = "a" + "b" if n == 4 { throw new E() } return true }
func main() -> int { mut n: int = 0
 try { while more(n) { n = n + 1 } } catch () { return n }
 return 0 }]==])

exception_case(iterfresh 3 "" "" [==[
class E { mut c: int }
func names() -> Array<string> { return ["a" + "b", "c" + "d", "e" + "f"] }
func pick(n: int) -> int { if n == 2 { throw new E() } return 1 }
func main() -> int { mut n: int = 0
 try { for s in names() { let z: string = s + "." n = n + 1 let q: int = pick(n) } } catch () { n = n + 1 }
 return n }]==])

exception_case(strbufs 2 "ab" "" [==[
class E { mut c: int }
func str(n: int) -> string { if n > 0 { throw new E() } return "a" + "b" }
class H { mut b: strbuf
 func H() { this.b = strbuf_new() } }
func main() -> int { let h: H = new H() mut r: int = 0
 try { h.b.append(str(0)) h.b.append(str(1)) } catch () { r = 2 }
 print(h.b.to_string())
 return r }]==])

# An exception that carries a cycle.
exception_case(cyc 50 "" "" [==[
class Node { mut next: Node
 mut n: int }
class E { mut a: Node }
func f(i: int) -> void { let a: Node = new Node() let b: Node = new Node() a.next = b b.next = a a.n = i
 let e: E = new E() e.a = a throw e }
func main() -> int { mut k: int = 0
 for i in 0..50 { try { f(i) } catch (e: E) { if e.a.n == i { k = k + 1 } } }
 return k }]==])

# Static fields are initialized before main.
exception_case(statics 1 "" "Unhandled exception: E" [==[
class E { mut c: int }
func boom() -> string { throw new E() }
class S { static mut s: string = "a" + "b"
 static mut t: string = boom() }
func main() -> int { return 0 }]==])

exception_case(early 12 "" "" [==[
class E { mut c: int }
func f(k: int) -> int { let s: string = "a" + "b"
 try { let t: string = s + "c" if k == 0 { return 5 } throw new E() } catch (e: E) { let u: string = s + "d" return 7 } }
func main() -> int { return f(0) + f(1) }]==])

exception_case(matchthrow 6 "" "" [==[
class E { mut c: int
 func E(c: int) { this.c = c } }
func f(k: int) -> int { match k { 0 => { return 1 } 1 => { throw new E(2) } _ => { throw new E(3) } } }
func main() -> int { mut r: int = 0
 for i in 0..3 { try { r = r + f(i) } catch (e: E) { r = r + e.c } }
 return r }]==])

exception_case(and_or 3 "" "" [==[
class E { mut c: int }
func b(n: int) -> bool { let s: string = "a" + "b" if n == 1 { throw new E() } return n == 2 }
func main() -> int { mut r: int = 0
 try { if b(0) && b(1) { r = 100 } r = r + 1 if b(2) || b(1) { r = r + 1 } if b(0) || b(1) { r = 100 } } catch () { r = r + 1 }
 return r }]==])

exception_case(slices 6 "" "" [==[
class E { mut c: int }
func sum(xs: [int], n: int) -> int { if n > 0 { throw new E() } return xs[0] + xs[1] }
func mk() -> Array<int> { return [1, 2, 3] }
func main() -> int { mut r: int = 0
 try { r = sum(mk()[0..2], 0) r = r + sum(mk()[0..2], 1) } catch () { r = r + 3 }
 return r }]==])

# A lambda in a finally block may return.
exception_case(lambdafin 9 "f" "" [==[
class E { mut c: int }
func main() -> int { let s: string = "a" + "b"
 mut r: int = 0
 try { r = 1 } finally { let f = |x: int| -> int { let k: string = s + "x" if x == 0 { return 8 } return 1 } r = r + f(0) print("f") }
 return r }]==])

# Every path gives the moved variable a new value.
exception_case(reinit 7 "" "" [==[
class E { mut c: int }
class P { mut v: int
 func P(v: int) { this.v = v } }
func eat(p: P) -> void { throw new E() }
func main() -> int { mut p: P = new P(1)
 try { eat(move p) p = new P(3) } catch () { p = new P(7) }
 return p.v }]==])

exception_case(deep 1 "" "Unhandled exception: E" [==[
class E { mut c: int }
func f(n: int) -> string { if n == 0 { throw new E() } return "a" + f(n - 1) + "b" }
func main() -> int { print(f(200)) return 0 }]==])

# Floating point results; direct native has no floats.
exception_case(floats 3 "1.500000" "" [==[
class E { mut c: int }
func f(n: int) -> f64 { if n > 0 { throw new E() } return 1.5 }
func main() -> int { try { print(f(0)) print(f(1)) } catch () { return 3 } return 0 }]==] NO_DIRECT)

# ── Refused programs ─────────────────────────────────────────────────────

set(TYPES "class E { mut c: int }\nclass F extends E { mut d: int }\n")

managed_reject(throw_int "func main() -> int { throw 5 }"
    "Only an object of a class can be thrown, not i")
managed_reject(throw_string "func main() -> int { throw \"text\" }"
    "Only an object of a class can be thrown, not string")
managed_reject(throw_enum "enum C { Red, Green }\nfunc main() -> int { throw C.Red }"
    "Only an object of a class can be thrown, not C")
managed_reject(throw_borrowed "${TYPES}func f(e: &E) -> int { throw e }
func main() -> int { return f(&new E()) }"
    "Cannot throw borrowed parameter")
managed_reject(catch_untyped "${TYPES}func main() -> int { try { throw new E() } catch (e) { return 1 } }"
    "catch \\(e\\) needs a type")
managed_reject(catch_unknown "func main() -> int { try { print(1) } catch (e: Nope) { return 1 }\n return 0 }"
    "'Nope' is not a class")
managed_reject(catch_shadowed "${TYPES}func main() -> int {
 try { throw new F() } catch (e: E) { return 1 } catch (f: F) { return 2 } }"
    "This catch clause never runs")
managed_reject(catch_after_all "${TYPES}func main() -> int {
 try { throw new F() } catch () { return 1 } catch (f: F) { return 2 } }"
    "This catch clause never runs")
managed_reject(try_alone "func main() -> int { try { print(1) }\n return 0 }"
    "try needs a catch or finally block")
managed_reject(finally_return "func main() -> int { try { print(1) } finally { return 2 }\n return 0 }"
    "'return' cannot leave a finally block")
managed_reject(finally_break "func main() -> int {
 for i in 0..3 { try { print(1) } finally { break } }\n return 0 }"
    "'break' cannot leave a finally block")
# The move happened before the exception.
managed_reject(use_after_move_in_try "${TYPES}func eat(e: E) -> int { throw new F() }
func main() -> int { let p: E = new E()
 try { eat(move p) } catch (f: F) { return p.c }
 return 0 }"
    "Use of moved value 'p'")
# So did this one, although the block makes up for it later.
managed_reject(move_then_assign_in_try "${TYPES}func eat(e: E) -> int { throw new F() }
func main() -> int { mut p: E = new E()
 try { eat(move p) p = new E() } catch (f: F) { return p.c }
 return 0 }"
    "Use of moved value 'p'")
managed_reject(moved_before_finally "${TYPES}func eat(e: E) -> int { return 1 }
func main() -> int { let p: E = new E()
 try { eat(move p) } finally { print(p.c) }
 return 0 }"
    "Use of moved value 'p'")
managed_reject(init_in_try "${TYPES}func go() -> int { throw new E() }
func main() -> int { mut n: int
 try { n = go() } catch (e: E) { print(1) }
 return n }"
    "[Uu]ninitialized|before.*initialized|not initialized")
managed_reject(try_may_fall_through "${TYPES}func f() -> int { try { return 1 } catch (e: E) { print(1) } }
func main() -> int { return f() }"
    "Function 'f' may complete without returning")

# The legacy backend does not know what a frame owns and cannot unwind.
managed_reject_legacy(legacy_throw "${TYPES}func main() -> int { throw new E() }"
    "try and throw are not supported by the legacy backend")
managed_reject_legacy(legacy_try "func main() -> int { try { print(1) } catch () { print(2) }\n return 0 }"
    "try and throw are not supported by the legacy backend")

# ── Accepted by the flow rules ───────────────────────────────────────────

managed_case(assigned_on_all_paths "${TYPES}func go(k: int) -> int { if k > 0 { throw new E() }\n return 4 }
func f(k: int) -> int { mut n: int
 try { n = go(k) } catch (e: E) { n = 5 }
 return n }
func main() -> int { return f(0) * 10 + f(1) }" 45)
managed_case(moved_only_where_it_returns "${TYPES}func eat(e: E) -> int { return e.c }
func main() -> int { let p: E = new E()
 try { throw new F() } catch (f: F) { print(1) } catch (e: E) { return eat(move p) }
 return p.c + 6 }" 6)
managed_case(assigned_in_finally "${TYPES}func eat(e: E) -> int { return e.c }
func main() -> int { mut p: E = new E()
 mut n: int
 try { eat(move p) } finally { p = new E() n = 8 }
 return p.c + n }" 8)

message("exception regression passed")
