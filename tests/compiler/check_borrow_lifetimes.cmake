# When a borrow ends, what it is a borrow of, and where it cannot go. A borrow is over
# when nothing that can still run uses it; docs/architecture/memory-safety.md has the rules.

include("${CMAKE_CURRENT_LIST_DIR}/managed_harness.cmake")

# A program of managed_case that is valid in safe mode too, where MIR is checked as well.
function(borrow_case name source expect)
    managed_case(${name} "${source}" ${expect} ${ARGN})
    if(EXISTS "${OUTPUT_DIR}/${name}.cpx")
        foreach(level IN ITEMS 0 2)
            test_step(60 "${CASPRIX_EXE}" --execute --safe-mode --opt-level=${level}
                "${OUTPUT_DIR}/${name}.cpx")
            managed_check_run("${name} safe mode O${level}" "" "${expect}")
        endforeach()
    endif()
endfunction()

# Each function gives a number; main returns 42, or which one was wrong.
borrow_case(borrows_end_0
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func if_last_use() -> int { mut k: K = new K(1)
 let r = &k
 if r.v == 1 { k.v = 2 } else { k.v = 3 }
 k = new K(6)
 return k.v }
func branch_loan() -> int { mut k: K = new K(1)
 mut r: K = new K(7)
 if r.v == 8 { r = &k
 print(r.v) }
 k = new K(3)
 return k.v }
func phi_rebound() -> int { mut k: K = new K(1)
 mut r: K = &k
 if r.v == 1 { r = new K(4) } else { r = new K(5) }
 k = new K(3)
 return r.v + k.v }
func loop_carry() -> int { mut k: K = new K(1)
 mut r: K = new K(0)
 mut t: int = 0
 for i in 0..3 { t += r.v
 k = new K(i)
 r = &k }
 return t }
func loop_local() -> int { mut k: K = new K(1)
 mut t: int = 0
 for i in 0..3 { let r = &k
 t += r.v
 k = new K(i) }
 return t + 1 }
func early_return() -> int { mut k: K = new K(1)
 let r = &k
 if r.v == 1 { k = new K(4)
 return 1 }
 return r.v }
func match_value_ok() -> int { mut k: K = new K(1)
 let j = new K(2)
 let r = match j.v { 2 => &k, _ => &j }
 return r.v }
func main() -> int {
 if if_last_use() != 6 { return 1 }
 if branch_loan() != 3 { return 2 }
 if phi_rebound() != 7 { return 3 }
 if loop_carry() != 1 { return 4 }
 if loop_local() != 3 { return 5 }
 if early_return() != 1 { return 6 }
 if match_value_ok() != 1 { return 7 }
 return 42 }"
42)

borrow_case(borrows_end_1
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func scope_end_ok() -> int { mut r: K = new K(0)
 mut t: int = 0
 { let k = new K(2)
 r = &k
 t = r.v }
 r = new K(0)
 return t }
func shadow() -> int { let k = new K(1)
 let r = &k
 { mut k: K = new K(2)
 k = new K(2) }
 return r.v + 2 }
func disjoint() -> int { mut h: H = new H()
 let a = &mut h.k
 let b = &mut h.j
 a.v = 50
 b.v += 1
 return a.v + b.v }
func other_field_replace() -> int { mut h: H = new H()
 let a = &h.k
 h.j = new K(5)
 return a.v }
func const_elems() -> int { mut a: Array<K> = [new K(1), new K(2)]
 let x = &mut a[0]
 let y = &mut a[1]
 x.v = 7
 return x.v + y.v }
func elem_replace_other() -> int { mut a: Array<K> = [new K(1), new K(2)]
 let x = &a[0]
 a[1] = new K(5)
 return x.v }
func slice_elem_write() -> int { mut a: Array<int> = [1,2]
 let s = a[0..2]
 a[0] = 9
 return s[0] }
func main() -> int {
 if scope_end_ok() != 2 { return 1 }
 if shadow() != 3 { return 2 }
 if disjoint() != 53 { return 3 }
 if other_field_replace() != 1 { return 4 }
 if const_elems() != 9 { return 5 }
 if elem_replace_other() != 1 { return 6 }
 if slice_elem_write() != 9 { return 7 }
 return 42 }"
42)

borrow_case(borrows_end_2
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func reborrow() -> int { mut k: K = new K(4)
 let a = &mut k
 let b = &mut a
 b.v = 5
 a.v += 1
 return k.v }
func call_mut_then() -> int { mut k: K = new K(4)
 let r = &k
 let y = r.v
 bump(&mut k)
 return k.v }
func cursor() -> int { mut h: H = new H()
 mut c: K = &h.k
 let y = c.v
 c = &h.j
 h.k = new K(9)
 return c.v + y }
func lambda_ok() -> int { let f = |z: int| -> int { mut k: K = new K(z)
 let r = &k
 let y = r.v
 k = new K(2)
 return y + k.v }
 return f(1) }
func num_copy() -> int { mut x: int = 1
 let r = &x
 let y = r
 x = 2
 return y + x }
func num_rebind() -> int { mut x: int = 1
 mut y: int = 2
 mut r: int = &x
 r = &y
 x = 5
 return r }
func buf_ok() -> int { mut b: strbuf = strbuf_from(\"x\")
 let r = &b
 print(r.to_string())
 b.append(\"y\")
 print(b.to_string())
 return 0 }
func main() -> int {
 if reborrow() != 6 { return 1 }
 if call_mut_then() != 5 { return 2 }
 if cursor() != 3 { return 3 }
 if lambda_ok() != 3 { return 4 }
 if num_copy() != 3 { return 5 }
 if num_rebind() != 2 { return 6 }
 if buf_ok() != 0 { return 7 }
 return 42 }"
42)

borrow_case(borrows_end_3
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func drop_after() -> int { let k = new K(1)
 let r = &k
 let y = r.v
 drop(k)
 return y }
func main() -> int {
 if drop_after() != 1 { return 1 }
 return 42 }"
42)

borrow_case(short_circuit_ok
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func eat(k: K) -> bool { return k.v == 1 }
func main() -> int { let k = new K(1)
 let r = &k
 if r.v == 1 && eat(move k) { print(1) }
 return 0 }"
0)

borrow_case(param_pass
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func twice(k: &mut K) -> int { bump(k)
 bump(k)
 return get(k) }
func main() -> int { mut k: K = new K(4)
 return twice(&mut k) }"
6)

borrow_case(call_read_first
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func f(b: int, a: &mut K) { a.v = b }
func main() -> int { mut k: K = new K(4)
 f(k.v, &mut k)
 return k.v }"
4)

borrow_case(ret_inner
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func f(h: &H) -> K { return h.k }
func main() -> int { let h = new H()
 return f(&h).v }"
1)

borrow_case(enum_payload
"enum Option<T> { None, Some(T) }
class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut o: Option<K> = Option<K>.Some(new K(4))
 let r = &o
 let x = match r { Option<K>.Some(k) => k, Option<K>.None => new K(0) }
 o = Option<K>.None
 return x.v }"
4)

borrow_case(enum_int
"enum Option<T> { None, Some(T) }
func main() -> int { mut o: Option<int> = Option<int>.Some(4)
 let r = &o
 let x = match r { Option<int>.Some(k) => k, Option<int>.None => 0 }
 o = Option<int>.None
 return x }"
4)

borrow_case(enum_param
"enum Option<T> { None, Some(T) }
class K { mut v: int
 func K(v: int) { this.v = v } }
func f(o: &Option<K>) -> int { return match o { Option<K>.Some(k) => k.v, Option<K>.None => 0 } }
func main() -> int { return f(&Option<K>.Some(new K(5))) }"
5)

borrow_case(question
"enum Option<T> { None, Some(T) }
class K { mut v: int
 func K(v: int) { this.v = v } }
func g(o: &Option<K>) -> Option<int> { return Option<int>.Some(5) }
func f(o: Option<K>) -> Option<int> { let r = &o
 let x = g(&r)?
 return Option<int>.Some(x) }
func main() -> int { return 5 }"
5)

borrow_case(list_cursor
"enum Option<T> { None, Some(T) }
class N { mut v: int
 mut next: Option<N>
 func N(v: int) { this.v = v
 this.next = Option<N>.None } }
func main() -> int { mut c: N = new N(3)
 c.next = Option<N>.Some(new N(1))
 mut r: N = &c
 mut t: int = r.v
 return t }"
3)

borrow_case(nested_path
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
class W { mut h: H
 mut g: H
 func W() { this.h = new H()
 this.g = new H() } }
func main() -> int { mut w: W = new W()
 let r = &w.h.k
 w.g.k = new K(7)
 w.h.j = new K(8)
 return r.v }"
1)

borrow_case(this_field_ok
"class K { mut v: int
 func K(v: int) { this.v = v } }
class W { mut k: K
 func W() { this.k = new K(1) }
 func f() -> int { let r = &this.k
 let y = r.v
 this.k = new K(2)
 return y + this.k.v } }
func main() -> int { return new W().f() }"
3)

borrow_case(generic
"class K { mut v: int
 func K(v: int) { this.v = v } }
func first<T>(a: &T, b: &T) -> int { let r = &a
 return 4 }
func main() -> int { let a = new K(1)
 let b = new K(2)
 return first<K>(&a, &b) }"
4)

borrow_case(recursive
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f(k: &mut K, n: int) { if n == 0 { return; }
 k.v += 1
 f(k, n - 1) }
func main() -> int { mut k: K = new K(0)
 f(&mut k, 3)
 return k.v }"
3)

borrow_case(move_moved_reinit
"class K { mut v: int
 func K(v: int) { this.v = v } }
func eat(k: K) -> int { return k.v }
func main() -> int { mut k: K = new K(1)
 let r = &k
 let a = eat(move k)
 k = new K(3)
 return k.v + a }"
4)

# What is lent stays valid during the call, whatever the callee replaces.
borrow_case(lent_field
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 func H() { this.k = new K(1) } }
func f(k: &K, h: H) -> int { h.k = new K(50)
 return k.v }
func main() -> int { let h = new H()
 return f(&h.k, h) }"
1)

borrow_case(lent_global
"class K { mut v: int
 func K(v: int) { this.v = v } }
mut g: K = new K(3)
func f(k: &K) -> int { g = new K(50)
 return k.v }
func main() -> int { return f(&g) }"
3)

borrow_case(lent_elem
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f(k: &K, a: Array<K>) -> int { a[0] = new K(50)
 return k.v }
func main() -> int { mut a: Array<K> = [new K(1)]
 return f(&a[0], a) }"
1)

borrow_case(lent_enum
"class K { mut v: int
 func K(v: int) { this.v = v } }
enum O { S(K), N }
class Q { mut o: O = O.S(new K(7)) }
func f(o: &O, q: Q) -> int { q.o = O.N
 return match o { S(k) => k.v, N => 0 } }
func main() -> int { let q = new Q()
 return f(&q.o, q) }"
7)

borrow_case(lent_recv_field
"class K { mut v: int
 func K(v: int) { this.v = v }
 func m(h: H) -> int { h.k = new K(9)
 return this.v } }
class H { mut k: K
 func H() { this.k = new K(1) } }
func main() -> int { let h = new H()
 return h.k.m(h) }"
1)

# A temporary that is lent is given back afterwards.
borrow_case(lent_temp
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f(k: &K) -> int { return k.v }
func main() -> int { return f(&new K(3)) }"
3)

borrow_case(lent_temp_field
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 func H() { this.k = new K(1) } }
func mk() -> H { return new H() }
func f(k: &K) -> int { return k.v }
func main() -> int { return f(&mk().k) }"
1)

borrow_case(lent_local_temp
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 func H() { this.k = new K(1) } }
func mk() -> H { return new H() }
func main() -> int { let r = &mk().k
 return r.v }"
1)

# A borrowed number is its value.
borrow_case(borrowed_numbers
"func add(a: &int, b: &int) -> int { return a + b }
func main() -> int { mut x: int = 5
 let r = &x
 let y = r + 1
 x = 7
 mut b: bool = true
 let c = &b
 if !c { return 1 }
 return add(&x, &y) }"
13)

borrow_case(borrowed_floats
"func main() -> int { mut f: f64 = 1.5
 let g = &f
 let z = g + 1.0
 f = 9.0
 return (z * 2.0) as int }"
5 NO_DIRECT)

# Far more borrows, names and branches than any table starts with.
set(_many "")
set(_uses "")
foreach(i RANGE 399)
    string(APPEND _many " mut r${i}: K = &k
 if x % 3 == 1 { r${i} = new K(1) }
")
    string(APPEND _uses " x = (x + r${i}.v) % 1000
")
endforeach()
borrow_case(many_borrows
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 mut x: int = 1
${_many}${_uses} k = new K(2)
 return x % 100 + k.v }"
3 NO_SPILL)
managed_reject(many_borrows_bad
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 mut x: int = 1
${_many} k = new K(2)
${_uses} return x }"
"Cannot assign to .k. while borrowed")

# With exceptions, calls of every kind, loops over an array that is replaced, and tagged enums.
borrow_case(throw_in_call_lent
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func f(k: &K, h: H) -> int { h.k = new K(50)
 throw new K(k.v + 3) }
func main() -> int { let h = new H()
 try { return f(&h.k, h) } catch (e: K) { return e.v } }"
4)

borrow_case(throw_temp_lent
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f(k: &K) -> int { throw new K(k.v + 3) }
func main() -> int { try { return f(&new K(1)) } catch (e: K) { return e.v } }"
4)

borrow_case(temp_then_throw_arg
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f(a: &K, n: int) -> int { return a.v + n }
func g() -> int { throw new K(7) }
func main() -> int { try { return f(&new K(1), g()) } catch (e: K) { return e.v } }"
7)

borrow_case(method_lent
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
class S { func S() { }
 func f(k: &K, h: H) -> int { h.k = new K(50)
 return k.v + 4 } }
func main() -> int { let h = new H()
 return new S().f(&h.k, h) }"
5)

borrow_case(ctor_lent
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
class S { mut n: int
 func S(k: &K, h: H) { h.k = new K(50)
 this.n = k.v } }
func main() -> int { let h = new H()
 return new S(&h.k, h).n }"
1)

borrow_case(recv_global
"class K { mut v: int
 func K(v: int) { this.v = v }
 func m() -> int { set()
 return this.v } }
mut g: K = new K(3)
func set() { g = new K(9) }
func main() -> int { return g.m() }"
3)

borrow_case(forin_global
"mut a: Array<int> = [1,2,3]
func f() { a = [5] }
func main() -> int { mut t: int = 0
 for x in a { f()
 t += x }
 return t }"
6)

borrow_case(forin_field
"class K { mut v: int
 func K(v: int) { this.v = v } }
class Q { mut a: Array<K> }
func f(q: Q) { q.a = [new K(5)] }
func main() -> int { let q = new Q()
 q.a = [new K(1), new K(2)]
 mut t: int = 0
 for x in q.a { f(q)
 t += x.v }
 return t }"
3)

borrow_case(cycle
"class N { mut v: int
 mut o: O
 func N(v: int) { this.v = v
 this.o = O.E } }
enum O { E, S(N) }
func main() -> int { let a = new N(1)
 let b = new N(2)
 let r = &mut a
 r.o = O.S(b)
 let s = &mut b
 s.o = O.S(a)
 let t = match a.o { O.S(n) => n.v, O.E => 0 }
 a.o = O.E
 return t + 1 }"
3)

borrow_case(tagged_field
"class K { mut v: int
 func K(v: int) { this.v = v } }
enum O { E, S(K), T(int) }
class Q { mut o: O = O.E }
func w(o: &O) -> int { return match o { O.E => 1, O.S(k) => k.v, O.T(n) => n } }
func main() -> int { let q = new Q()
 mut t: int = w(&q.o)
 q.o = O.S(new K(2))
 t += w(&q.o)
 q.o = O.T(4)
 t += w(&q.o)
 return t }"
7)

borrow_case(enum_elem
"class K { mut v: int
 func K(v: int) { this.v = v } }
enum O { E, S(K) }
func w(o: &O, a: Array<O>) -> int { a[0] = O.E
 return match o { O.E => 1, O.S(k) => k.v } }
func main() -> int { let a = [O.S(new K(5)), O.E]
 return w(&a[0], a) }"
5)

# A borrow is no object: these make the three they name.
set(MANAGED_ALLOCATIONS 3)
managed_case(borrows_allocate_nothing
"class K { mut v: int
 func K(v: int) { this.v = v } }
enum O { E, S(K), T(int) }
class Q { mut o: O = O.E }
func w(o: &O) -> int { return match o { O.E => 1, O.S(k) => k.v, O.T(n) => n } }
func f(k: &mut K) -> int { k.v = k.v + 1
 return k.v }
func main() -> int { mut k: K = new K(1)
 let r = &mut k
 let s = &mut r
 mut t: int = f(&mut s)
 k = new K(5)
 let q = new Q()
 for i in 0..3 { let p = &q.o
 t += w(&p)
 q.o = O.T(i) }
 return t + k.v }"
9)

unset(MANAGED_ALLOCATIONS)
# ── Not valid ──
managed_reject(if_use_after
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 let r = &k
 if k.v == 1 { k = new K(3) }
 return r.v }"
"Cannot assign to .k. while borrowed")

managed_reject(if_use_one_side
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 let r = &k
 k = new K(2)
 if k.v == 1 { return r.v }
 return 0 }"
"Cannot assign to .k. while borrowed")

managed_reject(branch_loan_live
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 mut r: K = new K(7)
 if r.v == 8 { r = &k }
 k = new K(3)
 return r.v }"
"Cannot assign to .k. while borrowed")

managed_reject(loop_break
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(5)
 mut r: K = &k
 while true { if r.v == 5 { break }
 k = new K(1) }
 return r.v }"
"Cannot assign to .k. while borrowed")

managed_reject(loop_break_bad
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(5)
 mut r: K = &k
 while true { k = new K(1)
 if k.v == 5 { continue }
 break }
 return r.v }"
"Cannot assign to .k. while borrowed")

managed_reject(loop_continue
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(5)
 let r = &k
 mut i: int = 0
 while i < 3 { i += 1
 if i == 1 { k = new K(2)
 continue }
 print(r.v) }
 return 0 }"
"Cannot assign to .k. while borrowed")

managed_reject(nested_loop
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(5)
 mut r: K = new K(0)
 for i in 0..2 { for j in 0..2 { print(r.v)
 k.v = 3 }
 r = &k }
 return 0 }"
"Cannot assign to .k.v. while borrowed")

managed_reject(short_circuit
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func eat(k: K) -> bool { return k.v == 1 }
func main() -> int { let k = new K(1)
 let r = &k
 if k.v == 1 && eat(move k) { print(r.v) }
 return 0 }"
"Cannot move .k. while borrowed")

managed_reject(match_arm
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 let r = &k
 match k.v { 1 => { k = new K(2) } _ => {} }
 return r.v }"
"Cannot assign to .k. while borrowed")

managed_reject(match_value
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 let j = new K(2)
 let r = match j.v { 2 => &k, _ => &j }
 k = new K(2)
 return r.v }"
"Cannot assign to .k. while borrowed")

managed_reject(try_handler
"class K { mut v: int
 func K(v: int) { this.v = v } }
func boom() { throw new K(1) }
func main() -> int { mut k: K = new K(1)
 let r = &k
 try { boom() } catch (e: K) { k = new K(2) }
 return r.v }"
"Cannot assign to .k. while borrowed")

managed_reject(try_loan_in_handler
"class K { mut v: int
 func K(v: int) { this.v = v } }
func boom() { throw new K(1) }
func main() -> int { mut k: K = new K(1)
 mut r: K = new K(0)
 try { r = &k
 boom()
 r = new K(3) } catch (e: K) { k = new K(2) }
 return r.v }"
"Cannot assign to .k. while borrowed")

managed_reject(finally_use
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 let r = &k
 try { k = new K(2)
 return 1 } finally { print(r.v) } }"
"Cannot assign to .k. while borrowed")

managed_reject(scope_end
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut r: K = new K(0)
 { let k = new K(2)
 r = &k }
 return r.v }"
".k. does not live long enough")

managed_reject(same_field
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func main() -> int { mut h: H = new H()
 let a = &mut h.k
 let b = &mut h.k
 a.v = 50
 return b.v }"
"Cannot borrow .h.k. mutably while borrowed")

managed_reject(field_replace
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func main() -> int { mut h: H = new H()
 let a = &h.k
 h.k = new K(5)
 return a.v }"
"Cannot assign to .h.k. while borrowed")

managed_reject(parent_replace
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func main() -> int { mut h: H = new H()
 let a = &h.k
 h = new H()
 return a.v }"
"Cannot assign to .h. while borrowed")

managed_reject(dyn_elems
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut a: Array<K> = [new K(1), new K(2)]
 let i = 1
 let x = &mut a[0]
 let y = &mut a[i]
 x.v = 7
 return x.v + y.v }"
"Cannot borrow .a.*. mutably while borrowed")

managed_reject(elem_replace
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut a: Array<K> = [new K(1), new K(2)]
 let x = &a[0]
 a[0] = new K(5)
 return x.v }"
"Cannot assign to .a.*. while borrowed")

managed_reject(reborrow_bad
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func main() -> int { mut k: K = new K(4)
 let a = &mut k
 let b = &mut a
 a.v = 5
 return b.v }"
"Cannot assign to .a.v. while borrowed")

managed_reject(copy_mut_bad
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func main() -> int { mut k: K = new K(4)
 let a = &mut k
 let b = a
 a.v = 5
 return b.v }"
"Cannot assign to .a.v. while borrowed")

managed_reject(upgrade
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func main() -> int { mut k: K = new K(4)
 let a = &k
 let b = &mut a
 b.v = 5
 return 0 }"
"Cannot borrow .a. mutably through an immutable borrow")

managed_reject(write_shared
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func main() -> int { mut k: K = new K(4)
 let a = &k
 a.v = 5
 return 0 }"
"Cannot mutate .a.v. through an immutable borrow")

managed_reject(param_upgrade
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func f(k: &K) { bump(&mut k) }
func main() -> int { mut k: K = new K(4)
 f(&k)
 return 0 }"
"Cannot borrow .k. mutably through an immutable borrow")

managed_reject(call_conflict
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func f(a: &mut K, b: &K) { a.v = b.v }
func main() -> int { mut k: K = new K(4)
 f(&mut k, &k)
 return 0 }"
"Cannot borrow .k. immutably while mutably borrowed")

managed_reject(call_read_conflict
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func f(a: &mut K, b: int) { a.v = b }
func main() -> int { mut k: K = new K(4)
 f(&mut k, k.v)
 return 0 }"
"Cannot use .k.v. while mutably borrowed")

managed_reject(call_mut_live
"class K { mut v: int
 func K(v: int) { this.v = v } }
func get(k: &K) -> int { return k.v }
func bump(k: &mut K) { k.v += 1 }
func main() -> int { mut k: K = new K(4)
 let r = &k
 bump(&mut k)
 return r.v }"
"Cannot borrow .k. mutably while borrowed")

managed_reject(ret_param
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f(k: &K) -> K { return k }
func main() -> int { return 0 }"
"Cannot return borrowed parameter .k.")

managed_reject(ret_param_alias
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f(k: &K) -> K { let r = k
 return r }
func main() -> int { return 0 }"
"Cannot return borrowed value .r.")

managed_reject(ret_local
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f() -> K { let k = new K(1)
 let r = &k
 return r }
func main() -> int { return 0 }"
"Cannot return borrowed value .r.")

managed_reject(store_field
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func f(k: &K, h: H) { let r = k
 h.k = r }
func main() -> int { return 0 }"
"Cannot store borrowed value .r.")

managed_reject(store_global
"class K { mut v: int
 func K(v: int) { this.v = v } }
mut g: K = new K(1)
func f(k: &K) { let r = k
 g = r }
func main() -> int { return 0 }"
"Cannot store borrowed value .r.")

managed_reject(store_elem
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { let k = new K(1)
 let r = &k
 let a = [r]
 return a[0].v }"
"Cannot store borrowed value .r.")

managed_reject(store_enum
"enum Option<T> { None, Some(T) }
class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { let k = new K(1)
 let r = &k
 let o = Option<K>.Some(r)
 return 0 }"
"Cannot pass to an owning parameter the borrowed value .r.")

managed_reject(store_enum_param
"enum Option<T> { None, Some(T) }
class K { mut v: int
 func K(v: int) { this.v = v } }
func f(k: &K) -> Option<K> { return Option<K>.Some(k) }
func main() -> int { return 0 }"
"Cannot move or transfer borrowed reference .k.")

managed_reject(pass_owned
"class K { mut v: int
 func K(v: int) { this.v = v } }
func eat(k: K) -> int { return k.v }
func main() -> int { let k = new K(1)
 let r = &k
 return eat(r) }"
"Cannot pass to an owning parameter the borrowed value .r.")

managed_reject(capture
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { let k = new K(1)
 let r = &k
 let f = |z: int| -> int { return z + r.v }
 return f(1) }"
"Cannot capture borrowed value .r.")

managed_reject(capture_param
"class K { mut v: int
 func K(v: int) { this.v = v } }
func f(k: &K) -> int { let g = |z: int| -> int { return z + k.v }
 return g(1) }
func main() -> int { return 0 }"
"Cannot capture borrowed value .k. in a closure")

managed_reject(throw_borrowed
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { let k = new K(1)
 let r = &k
 try { throw r } catch (e: K) { return e.v }
 return 0 }"
"Cannot throw borrowed value .r.")

managed_reject(global_init
"class K { mut v: int
 func K(v: int) { this.v = v } }
let a: K = new K(1)
let b: K = &a
func main() -> int { return b.v }"
"Cannot store borrowed value")

managed_reject(enum_replace
"enum Option<T> { None, Some(T) }
class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut o: Option<K> = Option<K>.Some(new K(4))
 let r = &o
 o = Option<K>.None
 return match r { Option<K>.Some(k) => k.v, Option<K>.None => 0 } }"
"Cannot assign to .o. while borrowed")

managed_reject(cursor_live
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
func main() -> int { mut h: H = new H()
 mut c: K = &h.k
 c = &h.j
 h.j = new K(9)
 return c.v }"
"Cannot assign to .h.j. while borrowed")

managed_reject(nested_path_bad
"class K { mut v: int
 func K(v: int) { this.v = v } }
class H { mut k: K
 mut j: K
 func H() { this.k = new K(1)
 this.j = new K(2) } }
class W { mut h: H
 mut g: H
 func W() { this.h = new H()
 this.g = new H() } }
func main() -> int { mut w: W = new W()
 let r = &w.h.k
 w.h = new H()
 return r.v }"
"Cannot assign to .w.h. while borrowed")

managed_reject(this_field
"class K { mut v: int
 func K(v: int) { this.v = v } }
class W { mut k: K
 func W() { this.k = new K(1) }
 func f() -> int { let r = &this.k
 this.k = new K(2)
 return r.v } }
func main() -> int { return new W().f() }"
"Cannot assign to .this.k. while borrowed")

managed_reject(generic_escape
"class K { mut v: int
 func K(v: int) { this.v = v } }
func keep<T>(a: &T) -> T { let r = &a
 return r }
func main() -> int { let a = new K(1)
 return keep<K>(&a).v }"
"Cannot return borrowed value .r.")

managed_reject(ctor
"class K { mut v: int
 func K(v: int) { this.v = v } }
class W { mut k: K
 func W(k: &K) { let r = k
 this.k = r } }
func main() -> int { return 0 }"
"Cannot store borrowed value .r.")

managed_reject(lambda_body
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { let f = |z: int| -> int { mut k: K = new K(z)
 let r = &k
 k = new K(2)
 return r.v }
 return f(1) }"
"Cannot assign to .k. while borrowed")

managed_reject(num_live
"func main() -> int { mut x: int = 1
 let r = &x
 x = 2
 return r }"
"Cannot assign to .x. while borrowed")

managed_reject(num_mut_read
"func main() -> int { mut x: int = 1
 let r = &mut x
 let y = x
 return r + y }"
"Cannot use .x. while mutably borrowed")

managed_reject(str
"func main() -> int { mut s: string = \"a\" + \"b\"
 let r = &s
 s = \"c\"
 print(r)
 return 0 }"
"Cannot assign to .s. while borrowed")

managed_reject(buf
"func main() -> int { mut b: strbuf = strbuf_from(\"x\")
 let r = &b
 b.append(\"y\")
 return r.len() as int }"
"Cannot mutate strbuf .b. while borrowed")

managed_reject(borrow_moved
"class K { mut v: int
 func K(v: int) { this.v = v } }
func eat(k: K) -> int { return k.v }
func main() -> int { mut k: K = new K(1)
 let a = eat(move k)
 let r = &k
 return r.v }"
"Use of moved value .k.")

managed_reject(move_holder
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { mut k: K = new K(1)
 let r = &k
 let s = move r
 k = new K(2)
 return s.v }"
"Cannot assign to .k. while borrowed")

managed_reject(drop_live
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { let k = new K(1)
 let r = &k
 drop(k)
 return r.v }"
"Cannot drop .k. while borrowed")

managed_reject(field_default
"class K { mut v: int
 func K(v: int) { this.v = v } }
let g: K = new K(1)
class Q { mut k: K = &g }
func main() -> int { return 0 }"
"Cannot store borrowed value")

managed_reject(static_default
"class K { mut v: int
 func K(v: int) { this.v = v } }
let g: K = new K(1)
class Q { static mut k: K = &g }
func main() -> int { return 0 }"
"Cannot store borrowed value")

managed_reject(forin_var_borrow_out
"class K { mut v: int
 func K(v: int) { this.v = v } }
func main() -> int { let a = [new K(1), new K(2)]
 mut r: K = new K(0)
 mut t: int = 0
 for x in a { t += r.v
 r = &x }
 return t }"
".x. does not live long enough")

managed_reject(receiver_moved
"class K { mut v: int
 func K(v: int) { this.v = v }
 func eat(k: K) -> int { drop(k)
 return this.v } }
func main() -> int { let k = new K(3)
 return k.eat(move k) }"
"Cannot move .k. while borrowed")

managed_reject(number_assigned
"func main() -> int { mut x: int = 5
 mut r: int = &mut x
 r = 9
 return x }"
"Cannot assign to .r.: it borrows the number .x., which would not change")
