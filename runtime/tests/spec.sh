#!/usr/bin/env bash
# Spec-conformance suite for docs/language-spec.md (Phase 1).
#
# Every case cites the normative section it exercises. Positive cases
# must run with exit 0 and byte-exact stdout; "must-reject" cases are
# compile-time errors (`por check` non-zero); "must-fault" cases are
# runtime errors (exit 1, pattern on stderr). Expectations were taken
# from the specification and verified against the implementation — if a
# case fails, the spec and the compiler must be reconciled, never the
# test weakened.
set -u
POR=${POR:-./por}
if [ ! -x "$POR" ]; then echo "spec: $POR not built" >&2; exit 2; fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
pass=0; fail=0

# run_ok SECTION EXPECTED_STDOUT SOURCE
run_ok() {
  local sec="$1" want="$2" src="$3"
  printf '%s\n' "$src" > "$TMP/case.pooria"
  local got rc
  got=$("$POR" run "$TMP/case.pooria" 2>&1); rc=$?
  if [ "$rc" -eq 0 ] && [ "$got" = "$want" ]; then
    pass=$((pass+1))
  else
    fail=$((fail+1))
    echo "FAIL run [$sec] rc=$rc"
    printf '  want: %s\n  got:  %s\n' "$want" "$got"
  fi
}

# run_match SECTION GREP_PATTERN SOURCE  (exit 0 and stdout+stderr match)
run_match() {
  local sec="$1" pat="$2" src="$3"
  printf '%s\n' "$src" > "$TMP/case.pooria"
  local out rc
  out=$("$POR" run "$TMP/case.pooria" 2>&1); rc=$?
  if [ "$rc" -eq 0 ] && printf '%s' "$out" | grep -qF -- "$pat"; then
    pass=$((pass+1))
  else
    fail=$((fail+1))
    echo "FAIL match [$sec] rc=$rc pattern '$pat'"
    printf '  got: %s\n' "$out"
  fi
}

# reject SECTION SOURCE  — must be a compile error
reject() {
  local sec="$1" src="$2"
  printf '%s\n' "$src" > "$TMP/bad.pooria"
  if "$POR" check "$TMP/bad.pooria" >/dev/null 2>&1; then
    fail=$((fail+1))
    echo "FAIL reject [$sec]: accepted but must be rejected"
  else
    pass=$((pass+1))
  fi
}

# reject_msg SECTION STDERR_PATTERN SOURCE — compile error matching pattern
reject_msg() {
  local sec="$1" pat="$2" src="$3"
  printf '%s\n' "$src" > "$TMP/bad.pooria"
  local err rc
  err=$("$POR" check "$TMP/bad.pooria" 2>&1 >/dev/null); rc=$?
  if [ "$rc" -ne 0 ] && printf '%s' "$err" | grep -qF -- "$pat"; then
    pass=$((pass+1))
  else
    fail=$((fail+1))
    echo "FAIL reject_msg [$sec] rc=$rc pattern '$pat'"
    printf '  err: %s\n' "$err"
  fi
}

# fault_msg SECTION STDERR_PATTERN SOURCE — runs, exits 1, pattern on stderr
fault_msg() {
  local sec="$1" pat="$2" src="$3"
  printf '%s\n' "$src" > "$TMP/fault.pooria"
  local err rc
  err=$("$POR" run "$TMP/fault.pooria" 2>&1 >/dev/null); rc=$?
  if [ "$rc" -eq 1 ] && printf '%s' "$err" | grep -qF -- "$pat"; then
    pass=$((pass+1))
  else
    fail=$((fail+1))
    echo "FAIL fault [$sec] rc=$rc pattern '$pat'"
    printf '  err: %s\n' "$err"
  fi
}

# --- §2.5 literals: `5.5` is Num, `5.` is Int --------------------------
run_ok "2.5" "Num
Int" 'let a be 5.5.
let b be 5.
print(type_of(a)).
print(type_of(b)).'

# --- §5.2/§5.3 compatibility and widening ------------------------------
run_ok "5.3" "Num" 'let n as Num be 42.
print(type_of(n)).'
reject "5.3 nil->Text" 'let x as Text be nil.'
reject "5.3 Num->Int" 'let x as Int be 1.5.'
reject "5.3 List[Int]<-[1,2.5]" 'let l as List[Int] be [1, 2.5].'
run_ok "5.2 literal join" "List" 'print(type_of([1, 2.5])).'
run_ok "5.2 empty list" "List" 'print(type_of([])).'

# --- §5.7 numeric behavior (checked overflow, truncation, signs) --------
run_ok "5.7" "3
-3
-1
1
-1" 'print(7 / 2).
print(-7 / 2).
print(-7 % 3).
print(7 % -3).
print(-7 % -3).'
run_ok "5.7 overflow caught" "fault: integer overflow in +" 'attempt
  let big as Int be 9223372036854775807.
  let x be big + 1.
rescue e as Error
  print(e.kind + ": " + e.message).
end'
run_ok "5.7 div by zero caught" "fault: division by zero" 'attempt
  let x be 1 / 0.
rescue e as Error
  print(e.kind + ": " + e.message).
end'
run_ok "5.7 mod by zero caught" "fault: modulo by zero" 'attempt
  let x be 1 % 0.
rescue e as Error
  print(e.kind + ": " + e.message).
end'
run_ok "5.7 INT64_MIN/-1" "fault: integer overflow in /" 'attempt
  let min as Int be -9223372036854775807 - 1.
  let x be min / -1.
rescue e as Error
  print(e.kind + ": " + e.message).
end'

# --- §5.5 Text indexing is code-point based ----------------------------
run_ok "5.5 text index" "5
é" 'let t be "héllo".
print(len(t)).
print(t[1]).'
run_ok "5.5 text OOB" "fault: text index 5 out of bounds (length 2)" 'attempt
  let t be "ab".
  let c be t[5].
rescue e as Error
  print(e.kind + ": " + e.message).
end'
run_ok "5.5 list OOB" "fault: index 2 out of bounds (length 2)" 'attempt
  let l be [1, 2].
  let x be l[2].
rescue e as Error
  print(e.kind + ": " + e.message).
end'

# --- §5.6 truthiness: conditions must be exactly Bool -------------------
reject "5.6 if cond Int" 'if 1 then
  print("x").
end'
reject "5.6 while cond Text" 'while "yes" do
  break.
end'

# --- §5.8 scope: closures capture by reference --------------------------
run_ok "5.8 closure by ref" "3" 'function make() as Func
  let n be 0.
  return function() as Int
    set n to n + 1.
    return n.
  end.
end
let f be make().
f().
f().
print(to_text(f())).'

# --- §4.2 signatures hoisted; mutual recursion --------------------------
run_ok "4.2 mutual recursion" "true
true" 'function is_even(n as Int) as Bool
  if n == 0 then
    return true.
  end
  return is_odd(n - 1).
end
function is_odd(n as Int) as Bool
  if n == 0 then
    return false.
  end
  return is_even(n - 1).
end
print(to_text(is_even(10))).
print(to_text(is_odd(7))).'

# --- §4 declarations are enforced ---------------------------------------
reject "4.1 fix assignment" 'fix x be 1.
set x to 2.'
reject "4.1 undeclared set" 'set nope to 1.'
reject_msg "4.2 wrong arity" "expects 1 argument" 'function f(a as Int) as Int
  return a.
end
print(to_text(f())).'
reject "4.2 fall off non-Void" 'function f() as Int
  print("x").
end'
reject_msg "4.3 unknown field" "y" 'type P { x as Int }
let p be P { x: 1 }.
print(to_text(p.y)).'

# --- §6 control flow -----------------------------------------------------
run_ok "6.2 range inclusive" "1
2
3" 'for i from 1 to 3 do
  print(to_text(i)).
end'
run_ok "6.2 range by -1" "3
2
1" 'for i from 3 to 1 by -1 do
  print(to_text(i)).
end'
run_ok "6.2 by 0 is an error" "error: loop step cannot be zero" 'attempt
  for i from 1 to 3 by 0 do
    print("x").
  end
rescue e as Error
  print(e.kind + ": " + e.message).
end'
run_ok "6.3 break/continue" "8" 'let total be 0.
for i from 1 to 10 do
  if i == 2 then
    continue.
  end
  if i == 5 then
    break.
  end
  set total to total + i.
end
print(to_text(total)).'
run_ok "6 else-if single end" "B" 'let n be 2.
if n == 1 then
  print("A").
else if n == 2 then
  print("B").
else
  print("C").
end'
run_ok "6.4 raise Text wraps" "error: boom" 'attempt
  raise "boom".
rescue e as Error
  print(e.kind + ": " + e.message).
end'

# --- §7.1 prelude assert -------------------------------------------------
run_ok "7.1 assert passes" "ok" 'assert(1 + 1 == 2, "math works").
print("ok").'
run_ok "7.1 assert caught" "assertion
assertion failed: msg" 'attempt
  assert(false, "msg").
rescue e as Error
  print(e.kind).
  print(e.message).
end'
fault_msg "7.1 assert uncaught" "assertion failed: uncaught message" 'assert(false, "uncaught message").'

# --- §7.2 precedence -----------------------------------------------------
run_ok "7.2 precedence" "false
7
true" 'print(to_text(not true and false)).
print(to_text(1 + 2 * 3)).
print(to_text(not false or true)).'

# --- §7.4 short circuit --------------------------------------------------
run_ok "7.4 short circuit" "false
true" 'function boom() as Bool
  raise "boom".
end
let r1 be false and boom().
let r2 be true or boom().
print(to_text(r1)).
print(to_text(r2)).'

# --- §7.5 evaluation order ----------------------------------------------
run_ok "7.5 left to right" "12" 'let log be "".
function note(t as Text) as Text
  set log to log + t.
  return t.
end
let a be note("1") + note("2").
print(log).'
run_ok "7.5 record decl order" "AB" 'let log be "".
function note(t as Text) as Text
  set log to log + t.
  return t.
end
type Pair { a as Text, b as Text }
let p be Pair { b: note("B"), a: note("A") }.
print(log).'

# --- §8 modules ----------------------------------------------------------
run_ok "8 qualified module call" "2.0" 'use Math.
print(Math.sqrt(4.0)).'
reject "8 unresolved name" 'print(to_text(undefined_name)).'

# --- §9 depth-limited formatting (self-referential value) ---------------
run_match "9 depth limit" "[...]" 'use Collections.
let a be [].
Collections.push(a, a).
print(to_text(a)).'

# --- §12 stdlib contracts ------------------------------------------------
run_ok "12.2 Strings" "HI" 'use Strings.
print(Strings.upper("hi")).'
run_ok "12.1 Math" "4.0" 'use Math.
print(to_text(Math.pow(2.0, 2.0))).'

# --- §5.4 inference and operator typing errors ---------------------------
reject "5.4 mixed add" 'print(to_text(1 + "a")).'
reject "5.5 and on non-Bool" 'print(to_text(1 and true)).'
reject "5.4 annotation mismatch" 'let x as Int be "text".'

# --- §5.3 type safety: assignability, invariance, adaptation ------------
reject_msg "5.3 List[Num]<-List[Int] alias" "cannot assign List[Int] to List[Num]" \
  'let ints as List[Int] be [1].
let nums as List[Num] be ints.'
reject_msg "5.3 List[Any]->List[Int]" "cannot assign List[Any] to List[Int]" \
  'let ia as List[Any] be [].
let ii as List[Int] be ia.'
reject_msg "5.3 Any->Int" "cannot assign Any to Int" \
  'let a as Any be "s".
let i as Int be a.'
reject_msg "5.3 return Any->Text" "cannot assign Any to Text" \
  'function f() as Text
  let a as Any be "x".
  return a.
end'
reject_msg "5.3 set Num->Int" "cannot assign Num to Int" \
  'let i as Int be 1.
set i to 2.5.'
reject_msg "5.3 Map[Text,Num]<-Map[Text,Int]" "cannot assign" \
  'let mi as Map[Text, Int] be { "a": 1 }.
let mn as Map[Text, Num] be mi.'
reject_msg "5.3 push element check" "element of 'push': expected Int, got Text" \
  'use Collections.
let xs as List[Int] be [1].
Collections.push(xs, "text").'
reject_msg "5.3 insert element check" "element of 'insert': expected Int, got Text" \
  'use Collections.
let xs as List[Int] be [1].
Collections.insert(xs, 0, "text").'
reject_msg "5.3 Num map key annotation" "map keys must be Text, Int, Bool or Nil" \
  'let m as Map[Num, Text] be { 1.0: "one" }.'
reject_msg "5.3 Num map literal key" "map keys must be Text, Int, Bool or Nil" \
  'let m be { 1.0: "one" }.'
run_ok "5.3 list literal adapts to List[Num]" "2.0" \
  'use Math.
let ns as List[Num] be [1, 4].
print(to_text(Math.sqrt(ns[1]))).'
run_ok "5.3 empty list literal typed" "0" \
  'let xs as List[Int] be [].
print(to_text(len(xs))).'
run_ok "5.3 empty map literal typed" "0" \
  'let m as Map[Text, Int] be {}.
print(to_text(len(m))).'
run_ok "5.3 push widens Int into List[Num]" "1" \
  'use Collections.
let ns as List[Num] be [].
Collections.push(ns, 2).
print(to_text(len(ns))).'
run_ok "5.3 List[Any] parameter view" "3" \
  'use Collections.
let xs as List[Int] be [3, 1, 2].
print(to_text(len(Collections.sort(xs)))).'
run_ok "5.5 Any equality stays permissive" "true" \
  'let a as Any be 5.
print(to_text(a == 5)).'

# --- §12.7 Conversion: explicit checked conversions ---------------------
run_ok "12.7 expect_int ok" "50" \
  'use Conversion.
let a as Any be 42.
print(to_text(Conversion.expect_int(a) + 8)).'
run_ok "12.7 expect_num widens Int" "2.5" \
  'use Conversion.
let a as Any be 2.
print(to_text(Conversion.expect_num(a) + 0.5)).'
run_ok "12.7 expect_bool ok" "true" \
  'use Conversion.
let a as Any be true.
print(to_text(Conversion.expect_bool(a))).'
fault_msg "12.7 expect_int fault" "expected Int, got Text" \
  'use Conversion.
let a as Any be "boom".
print(to_text(Conversion.expect_int(a))).'
fault_msg "12.7 expect_text fault" "expected Text, got Int" \
  'use Conversion.
let a as Any be 7.
print(to_text(Conversion.expect_text(a))).'

# --- 5.9 generic declarations ------------------------------------------
run_ok "5.9 generic function inference" "$(printf '42\nhi')"   'function id[T](x as T) as T
  return x.
end
print(to_text(id(42))).
print(id("hi")).'
run_ok "5.9 generic record inference and members" "$(printf '5\n1\nx')"   'type Box[T] { v as T }
type Pair[A, B] { left as A, right as B }
let b be Box { v: 5 }.
let p be Pair { left: 1, right: "x" }.
print(to_text(b.v)).
print(to_text(p.left)).
print(p.right).'
run_ok "5.9 parametric body rejects nothing it should accept" "9"   'type Box[T] { v as T }
let x as Box[Int] be Box { v: 1 }.
set x.v to 9.
print(to_text(x.v)).'
reject_msg "5.9 type argument arity" "expects 1 type argument"   'type Box[T] { v as T }
let x as Box be Box { v: 1 }.'
reject_msg "5.9 record invariance" "cannot assign Box[Int] to Box[Text]"   'type Box[T] { v as T }
let a as Box[Int] be Box { v: 1 }.
let b as Box[Text] be a.'
reject_msg "5.9 inference conflict" "inferred as both Int and Text"   'function two[T](a as T, b as T) as T
  return a.
end
let z be two(1, "s").'
reject_msg "5.9 no arithmetic on T" "requires two Int"   'function f[T](x as T) as Int
  return x + 1.
end
let y be f(1).'
reject_msg "5.9 ret-only parameter cannot be inferred" "cannot infer type parameter"   'function e[T]() as List[T]
  return [].
end
let z be e().'
reject_msg "5.9 parameters may not shadow built-ins" "shadows a built-in"   'function f[Int](x as Int) as Int
  return x.
end'

# --- 12.10 Binary -------------------------------------------------------
run_ok "12.10 u32 little-endian round trip" "305419896 78563412"   'use Binary.
let e be Binary.encode_int(305419896, 4, false, true).
print(to_text(Binary.decode_int(e, 0, 4, false, true)) + " " + Binary.to_hex(e)).'
run_ok "12.10 u32 big-endian round trip" "305419896 12345678"   'use Binary.
let e be Binary.encode_int(305419896, 4, false, false).
print(to_text(Binary.decode_int(e, 0, 4, false, false)) + " " + Binary.to_hex(e)).'
run_ok "12.10 signed i16 round trip" "-2 feff"   'use Binary.
let e be Binary.encode_int(-2, 2, true, true).
print(to_text(Binary.decode_int(e, 0, 2, true, true)) + " " + Binary.to_hex(e)).'
run_ok "12.10 crc32 IEEE vector" "3421780262"   'use Binary.
print(to_text(Binary.crc32(Binary.str_bytes("123456789")))).'
run_ok "12.10 hex round trip" "deadbeef"   'use Binary.
print(Binary.to_hex(Binary.from_hex("deadbeef"))).'
run_ok "12.10 utf8 round trip" "héllo"   'use Binary.
print(Binary.bytes_str(Binary.str_bytes("héllo"))).'
run_ok "12.10 f64 and f32 round trip" "3.5 0000003f"   'use Binary.
let a be Binary.encode_float(3.5, 8, true).
let b be Binary.encode_float(0.5, 4, true).
print(to_text(Binary.decode_float(a, 0, 8, true)) + " " + Binary.to_hex(b)).'
run_ok "12.10 file handle round trip" "5 104 101"   'use Binary.
use Files.
let p be "/tmp/spec_bin.dat".
let h be Binary.open(p, "write").
Binary.write(h, Binary.str_bytes("hello")).
Binary.close(h).
let r be Binary.open(p, "read").
print(to_text(Binary.size(r)) + " " + to_text(Binary.read(r, 1)[0]) + " " + to_text(Binary.read(r, 1)[0])).
Binary.close(r).
Files.remove(p).'
fault_msg "12.10 encode range fault" "does not fit"   'use Binary.
let x be Binary.encode_int(300, 1, false, true).'
fault_msg "12.10 decode bounds fault" "need 4 byte(s)"   'use Binary.
let x be Binary.decode_int([1, 2], 0, 4, false, true).'
fault_msg "12.10 invalid utf8 fault" "invalid UTF-8"   'use Binary.
let x be Binary.bytes_str([255]).'
fault_msg "12.10 odd hex fault" "odd-length"   'use Binary.
let x be Binary.from_hex("abc").'
fault_msg "12.10 closed handle fault" "invalid handle"   'use Binary.
let h be Binary.open("/tmp/spec_bin2.dat", "write").
Binary.close(h).
let x be Binary.read(h, 1).'

# --- 12.10 buffers -----------------------------------------------------
run_ok "12.10 buffer zeros/slice/concat" "0000000102 0102 00000001020102"   'use Binary.
let a be Binary.zeros(3).
Binary.append(a, 1).
Binary.append(a, 2).
let s be Binary.slice(a, 3, 2).
print(Binary.to_hex(a) + " " + Binary.to_hex(s) + " " + Binary.to_hex(Binary.concat(a, s))).'
run_ok "12.10 buffer equal/copy/compare" "true true 1 0 1"   'use Binary.
let a be [1, 2, 3].
let b be Binary.copy(a).
print(to_text(Binary.equal(a, b)) + " " + to_text(Binary.equal(a, [1, 2, 3])) + " " + to_text(Binary.compare(a, [1, 2])) + " " + to_text(Binary.compare(a, a)) + " " + to_text(Binary.compare([2], [1]))).'
fault_msg "12.10 slice out of range" "exceeds length"   'use Binary.
let x be Binary.slice([1, 2], 1, 5).'
fault_msg "12.10 append non-byte" "byte must be 0..255"   'use Binary.
let a be [].
let x be Binary.append(a, 300).'
fault_msg "12.10 zeros oversize" "length must be 0.."   'use Binary.
let x be Binary.zeros(-1).'

# --- 12.11 Encoding ----------------------------------------------------
run_ok "12.11 base64 RFC vectors" "aGVsbG8= Zm9vYmFy "   'use Encoding.
use Binary.
print(Encoding.base64_encode(Binary.str_bytes("hello")) + " " + Encoding.base64_encode(Binary.str_bytes("foobar")) + " " + Encoding.base64_encode([])).'
run_ok "12.11 base64 binary round trip" "true true"   'use Encoding.
use Binary.
let b be Binary.zeros(0).
let i be 0.
while i < 256 do
  Binary.append(b, i).
  set i to i + 1.
end
let e be Encoding.base64_encode(b).
print(to_text(Binary.equal(Encoding.base64_decode(e), b)) + " " + to_text(len(e) == 344)).'
run_ok "12.11 hex via Encoding" "0fff hello"   'use Encoding.
use Binary.
print(Encoding.hex_encode([15, 255]) + " " + Binary.bytes_str(Encoding.hex_decode("68656c6c6f"))).'
fault_msg "12.11 base64 bad length" "multiple of 4"   'use Encoding.
let x be Encoding.base64_decode("abc").'
fault_msg "12.11 base64 bad alphabet" "invalid base64 character"   'use Encoding.
let x be Encoding.base64_decode("ab!d").'
fault_msg "12.11 base64 non-canonical" "non-canonical"   'use Encoding.
let x be Encoding.base64_decode("Zh==").'

# --- 7 closure capture order (regression: use BEFORE capture) ----------
run_ok "7 capture order params" $'first=7\nsecond=7'   'use Conversion.
type Req { path as Text }
function chain(mws as List[Any], i as Int, handler as Func, req as Req) as Int
  if i >= len(mws) then
    return Conversion.expect_int(handler(req)).
  end
  let next be function(r as Req) as Int
    return chain(mws, i + 1, handler, r).
  end.
  return Conversion.expect_int(next(req)).
end
let mws as List[Any] be [].
let h be function(req as Req) as Int
  return 7.
end.
let rq be Req { path: "/" }.
print("first=" + to_text(chain(mws, 0, h, rq))).
let mws2 as List[Any] be [1].
print("second=" + to_text(chain(mws2, 0, h, rq))).'
run_ok "7 capture param-local box" "*y"   'function mk(origin as Text) as Func
  let o as Text be origin.
  if o == "" then
    set o to "*".
  end
  return function(x as Text) as Text
    return o + x.
  end.
end
let f be mk("").
print(f("y")).'
run_ok "7 capture order locals" "20"   'use Conversion.
function f() as Int
  let x as Int be 10.
  let before as Int be x.
  let g be function() as Int
    return x.
  end.
  return before + Conversion.expect_int(g()).
end
print(to_text(f())).'
run_ok "7 capture order set" "11 11"   'use Conversion.
function f() as Int
  let x as Int be 1.
  let r as Int be x.
  let g be function() as Int
    set x to x + 10.
    return x.
  end.
  set r to Conversion.expect_int(g()).
  return r.
end
print(to_text(f()) + " " + to_text(f())).'

# --- 12.12 Web framework ------------------------------------------------
run_ok "12.12 percent decode" "a b+c%"   'use Web.
print(Web.percent_decode("a%20b%2Bc%25")).'
run_ok "12.12 query parse" "1|two words|"   'use Web.
let q be Web.parse_query("a=1&b=two%20words&flag").
print(q["a"] + "|" + q["b"] + "|" + q["flag"]).'
run_ok "12.12 request parse" "GET /x n=1 hi"   'use Web.
use Conversion.
let p be Web.parse_request("GET /x?n=1 HTTP/1.1\r\nHost: localhost\r\nContent-Length: 2\r\n\r\nhi").
print(Conversion.expect_text(p["method"]) + " " + Conversion.expect_text(p["path"]) + " " + Conversion.expect_text(p["query"]) + " " + Conversion.expect_text(p["body"])).'
run_ok "12.12 malformed request" "false malformed header line"   'use Web.
use Conversion.
let p be Web.parse_request("GET /x HTTP/1.1\r\nbad\r\n\r\n").
print(to_text(Conversion.expect_bool(p["ok"])) + " " + Conversion.expect_text(p["error"])).'
run_ok "12.12 route params" "42 GET"   'use Web.
use Conversion.
let a be Web.app().
Web.get(a, "/items/:id", function(req as Request) as Map[Any, Any]
  return Web.text(req.params["id"]).
end).
let m be Web.match_route(a, "/items/42", "GET").
let rt as Map[Any, Any] be Conversion.expect_map(m["route"]).
let params as Map[Any, Any] be Conversion.expect_map(m["params"]).
print(Conversion.expect_text(params["id"]) + " " + Conversion.expect_text(rt["method"])).'
run_ok "12.12 method miss allow" "405 POST"   'use Web.
use Conversion.
let a be Web.app().
Web.post(a, "/x", function(req as Request) as Map[Any, Any]
  return Web.text("ok").
end).
let m be Web.match_route(a, "/x", "GET").
print(to_text(Conversion.expect_int(Web.response(405, "")["status"])) + " " + Conversion.expect_text(m["allow"])).'
run_ok "12.12 method miss" "0"   'use Web.
use Conversion.
let a be Web.app().
Web.get(a, "/x", function(req as Request) as Map[Any, Any]
  return Web.text("ok").
end).
let m be Web.match_route(a, "/y", "GET").
print(to_text(len(m))).'

# --- 12.13 API ----------------------------------------------------------
run_ok "12.13 success envelope" "200 {\"data\":42,\"ok\":true}"   'use API.
use Conversion.
let r be API.ok(42).
print(to_text(Conversion.expect_int(r["status"])) + " " + Conversion.expect_text(r["body"])).'
run_ok "12.13 error envelope" '404 {"error":{"code":"not_found","message":"gone"},"ok":false}'   'use API.
use Conversion.
let r be API.not_found("gone").
print(to_text(Conversion.expect_int(r["status"])) + " " + Conversion.expect_text(r["body"])).'
run_ok "12.13 missing fields" "b,c"   'use API.
use Strings.
use Conversion.
let m as Map[Any, Any] be {"a": 1, "b": nil}.
let miss be API.missing_fields(m, ["a", "b", "c"]).
print(Strings.join(miss, ",")).'
run_ok "12.13 query_int lenient" "5 0"   'use Web.
use API.
let req be Request { method: "GET", path: "/", query: {"n": "5", "bad": "x"}, params: {}, headers: {}, body: "" }.
print(to_text(API.query_int(req, "n", 99)) + " " + to_text(API.query_int(req, "bad", 0))).'
run_ok "12.13 errors middleware json" "400"   'use Web.
use API.
use Conversion.
let mw be API.errors().
let req be Request { method: "POST", path: "/", query: {}, params: {}, headers: {}, body: "{oops" }.
let next be function(r as Request) as Map[Any, Any]
  let ignored be API.body_object(r).
  return API.ok(1).
end.
let resp as Map[Any, Any] be Conversion.expect_map(mw(req, next)).
print(to_text(Conversion.expect_int(resp["status"]))).'
run_ok "12.13 errors middleware shape" "400"   'use Web.
use API.
use Conversion.
let mw be API.errors().
let req be Request { method: "POST", path: "/", query: {}, params: {}, headers: {}, body: "[1,2]" }.
let next be function(r as Request) as Map[Any, Any]
  let ignored be API.body_object(r).
  return API.ok(1).
end.
let resp as Map[Any, Any] be Conversion.expect_map(mw(req, next)).
print(to_text(Conversion.expect_int(resp["status"]))).'
fault_msg "12.13 errors middleware reraise" "boom"   'use Web.
use API.
let mw be API.errors().
let req be Request { method: "GET", path: "/", query: {}, params: {}, headers: {}, body: "" }.
let next be function(r as Request) as Map[Any, Any]
  raise "boom".
end.
let ignored be mw(req, next).
print("unreachable").'
run_ok "12.13 body_array" "2 9"   'use Web.
use API.
use Conversion.
let req be Request { method: "POST", path: "/", query: {}, params: {}, headers: {}, body: "[7, 9]" }.
let xs as List[Any] be API.body_array(req).
print(to_text(len(xs)) + " " + to_text(Conversion.expect_int(xs[1]))).'

# --- 12.14 DB -----------------------------------------------------------
run_ok "12.14 kv round trip + reopen" $'42 0\n0\n0'   'use DB.
use Files.
use Conversion.
use Binary.
let path as Text be Files.join(Files.temp_dir(), "spec-db-kv").
if Files.exists(path) then Files.remove(path). end
if Files.exists(path + ".wal") then Files.remove(path + ".wal"). end
if Files.exists(path + ".idx") then Files.remove(path + ".idx"). end
if Files.exists(path + ".lock") then Files.remove(path + ".lock"). end
let db be DB.open(path).
DB.put(db, "answer", Binary.encode_int(42, 4, false, true)).
let g be DB.get(db, "answer").
print(to_text(Conversion.expect_int(Binary.decode_int(Conversion.expect_list(g[1]), 0, 4, false, true))) + " " + to_text(Conversion.expect_int(DB.get(db, "missing")[0]))).
DB.delete(db, "answer").
print(to_text(Conversion.expect_int(DB.get(db, "answer")[0]))).
DB.close(db).
let db2 be DB.open(path).
print(to_text(Conversion.expect_int(DB.get(db2, "answer")[0]))).
DB.close(db2).'
run_ok "12.14 tx rollback" "true true"   'use DB.
use Files.
use Conversion.
use Binary.
let path as Text be Files.join(Files.temp_dir(), "spec-db-tx").
if Files.exists(path) then Files.remove(path). end
if Files.exists(path + ".wal") then Files.remove(path + ".wal"). end
if Files.exists(path + ".idx") then Files.remove(path + ".idx"). end
if Files.exists(path + ".lock") then Files.remove(path + ".lock"). end
let db be DB.open(path).
DB.begin(db).
DB.put(db, "k", [1, 2, 3]).
DB.rollback(db).
print(to_text(Conversion.expect_int(DB.get(db, "k")[0]) == 0) + " " + to_text(Conversion.expect_int(DB.integrity(db)[0]) >= 1)).
DB.close(db).'
run_ok "12.14 corrupt record rejected" "true false"   'use DB.
use Collections.
use Files.
use Conversion.
use Binary.
let path as Text be Files.join(Files.temp_dir(), "spec-db-corrupt").
if Files.exists(path) then Files.remove(path). end
if Files.exists(path + ".wal") then Files.remove(path + ".wal"). end
if Files.exists(path + ".idx") then Files.remove(path + ".idx"). end
if Files.exists(path + ".lock") then Files.remove(path + ".lock"). end
let r be DB.make_record("k", [9]).
let bad as List[Any] be [].
let i as Int be 0.
while i < len(r) do
  Collections.push(bad, r[i]).
  set i to i + 1.
end
set bad[6] to 255.
print(to_text(DB.record_ok(r)) + " " + to_text(DB.record_ok(bad))).'
fault_msg "12.14 double open" "already open"   'use DB.
use Files.
let path as Text be Files.join(Files.temp_dir(), "spec-db-double").
if Files.exists(path) then Files.remove(path). end
if Files.exists(path + ".wal") then Files.remove(path + ".wal"). end
if Files.exists(path + ".idx") then Files.remove(path + ".idx"). end
if Files.exists(path + ".lock") then Files.remove(path + ".lock"). end
let a be DB.open(path).
let b be DB.open(path).
DB.close(a).'
run_ok "12.14 siblings survive update and delete" $'va vc\nva vc\n2'   'use DB.
use Binary.
use Conversion.
use Files.
let path as Text be Files.join(Files.temp_dir(), "db_sib.db").
let db be DB.open(path).
DB.put(db, "a", Binary.str_bytes("va")).
DB.put(db, "b", Binary.str_bytes("vb")).
DB.put(db, "c", Binary.str_bytes("vc")).
DB.put(db, "b", Binary.str_bytes("vb2")).
print(Conversion.expect_text(Binary.bytes_str(Conversion.expect_list(DB.get(db, "a")[1]))) + " " + Conversion.expect_text(Binary.bytes_str(Conversion.expect_list(DB.get(db, "c")[1])))).
DB.delete(db, "b").
print(Conversion.expect_text(Binary.bytes_str(Conversion.expect_list(DB.get(db, "a")[1]))) + " " + Conversion.expect_text(Binary.bytes_str(Conversion.expect_list(DB.get(db, "c")[1])))).
print(to_text(len(DB.keys(db)))).
DB.close(db).
Files.remove(path).'
fault_msg "12.14 tx guards" "no open transaction"   'use DB.
use Files.
let path as Text be Files.join(Files.temp_dir(), "spec-db-guard").
if Files.exists(path) then Files.remove(path). end
if Files.exists(path + ".wal") then Files.remove(path + ".wal"). end
if Files.exists(path + ".idx") then Files.remove(path + ".idx"). end
if Files.exists(path + ".lock") then Files.remove(path + ".lock"). end
let db be DB.open(path).
DB.commit(db).
DB.close(db).'

echo "spec: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
