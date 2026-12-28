#!/usr/bin/env bash
# POORIA integration tests: golden runs through the real `por` binary.
set -u
cd "$(dirname "$0")/.."

POR=./por
[ -x "$POR" ] || POR=./por.exe   # Windows links produce por.exe
# portable python (the CRC-corruption step) and a native-friendly temp
# form for paths embedded inside generated .pooria sources (MSYS2 converts
# argv paths itself, but not text inside files)
PYTHON=${PYTHON:-python3}
command -v "$PYTHON" >/dev/null 2>&1 || PYTHON=python
TMP=$(mktemp -d)
# Files.temp_file/temp_dir (and any POORIA code under test) resolve
# $TMPDIR first: keep every scratch entry inside the suite's temp dir.
export TMPDIR="$TMP"
# one path form everywhere: m-form on MSYS2 (native por.exe does not
# convert env values or text embedded in generated .pooria sources),
# unchanged on Linux
if command -v cygpath >/dev/null 2>&1; then
  TMP="$(cygpath -m "$TMP")"
fi
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0

# check NAME EXPECTED_STATUS EXPECTED_OUTPUT COMMAND...
check() {
  local name="$1" want_status="$2" want_out="$3"
  shift 3
  local out status
  out=$("$@" 2>"$TMP/err")
  status=$?
  if [ "$status" != "$want_status" ]; then
    echo "FAIL $name: status $status, want $want_status"
    echo "  stderr: $(head -3 "$TMP/err")"
    fail=$((fail+1)); return
  fi
  if [ "$want_out" != "(ignore)" ] && [ "$out" != "$want_out" ]; then
    echo "FAIL $name: output mismatch"
    echo "  want: $(printf '%q' "$want_out")"
    echo "  got:  $(printf '%q' "$out")"
    fail=$((fail+1)); return
  fi
  pass=$((pass+1))
}

# --- hello ---------------------------------------------------------------
cat > "$TMP/hello.pooria" <<'EOF'
print("Hello, POORIA!").
EOF
check "hello" 0 "Hello, POORIA!" $POR run "$TMP/hello.pooria"

# --- arithmetic, control flow -------------------------------------------
cat > "$TMP/basics.pooria" <<'EOF'
let x be 10.
let y as Int be 3.
print(x + y).
print(x * y).
print(x / y).
print(x % y).
if x > y then print("gt"). else print("le"). end
let i as Int be 0.
while i < 3 do
  set i to i + 1.
end
print(i).
let acc be 0.
for k from 1 to 4 do
  set acc to acc + k.
end
print(acc).
EOF
check "basics" 0 "$(printf '13\n30\n3\n1\ngt\n3\n10')" $POR run "$TMP/basics.pooria"

# --- functions, closures, recursion -------------------------------------
cat > "$TMP/funcs.pooria" <<'EOF'
function add(a as Int, b as Int) as Int
  return a + b.
end
print(add(2, 3)).
function make_counter() as Func
  let n be 0.
  return function() as Int
    set n to n + 1.
    return n.
  end.
end
let c be make_counter().
print(c()).
print(c()).
function fib(n as Int) as Int
  if n < 2 then return n. end
  return fib(n - 1) + fib(n - 2).
end
print(fib(15)).
EOF
check "funcs" 0 "$(printf '5\n1\n2\n610')" $POR run "$TMP/funcs.pooria"

# --- records, lists, maps ------------------------------------------------
cat > "$TMP/data.pooria" <<'EOF'
use Collections.
type Point { x as Int, y as Int }
let p be Point { x: 3, y: 4 }.
print(p.x + p.y).
let xs be [1, 2, 3].
Collections.list_push(xs, 4).
print(len(xs)).
print(xs[3]).
let m be { "a": 5 }.
set m["b"] to 6.
print(m["a"] + m["b"]).
print(len(Collections.map_keys(m))).
EOF
check "data" 0 "$(printf '7\n4\n4\n11\n2')" $POR run "$TMP/data.pooria"

# --- strings and standard library ---------------------------------------
cat > "$TMP/std.pooria" <<'EOF'
use Strings.
use Math.
use Time.
print(Strings.upper("hi")).
print(Strings.slice("abcdef", 1, 3)).
print(Math.sqrt(9.0)).
print(Math.floor(2.7)).
print(to_text(1 + 2)).
print(type_of(1.5)).
print(len([1, 2, 3])).
EOF
check "stdlib" 0 "$(printf 'HI\nbc\n3.0\n2\n3\nNum\n3')" $POR run "$TMP/std.pooria"

# --- errors: attempt/rescue and uncaught --------------------------------
cat > "$TMP/err1.pooria" <<'EOF'
attempt
  let d be 1 / 0.
rescue e as Error
  print(e.message).
end
print("after").
EOF
check "rescue" 0 "$(printf 'division by zero\nafter')" $POR run "$TMP/err1.pooria"

cat > "$TMP/err2.pooria" <<'EOF'
print("before").
raise "boom".
EOF
check "uncaught" 1 "(ignore)" $POR run "$TMP/err2.pooria"
# trace must mention the raise
if grep -q "boom" "$TMP/err" && grep -q "at " "$TMP/err"; then
  pass=$((pass+1))
else
  echo "FAIL uncaught: stderr missing trace"; fail=$((fail+1))
fi

# --- compile errors ------------------------------------------------------
cat > "$TMP/bad.pooria" <<'EOF'
let x be "text" + 1.
EOF
check "type-error" 1 "(ignore)" $POR check "$TMP/bad.pooria"
if grep -q "error" "$TMP/err"; then pass=$((pass+1)); else
  echo "FAIL type-error: no diagnostic"; fail=$((fail+1)); fi

cat > "$TMP/bad2.pooria" <<'EOF'
print(undefined_name).
EOF
check "undef-name" 1 "(ignore)" $POR check "$TMP/bad2.pooria"
if grep -q "undefined name" "$TMP/err"; then pass=$((pass+1)); else
  echo "FAIL undef-name: wrong diagnostic"; fail=$((fail+1)); fi

# --- por test runner + prelude assert -----------------------------------
PT="$TMP/pt"
mkdir -p "$PT/sub"
cat > "$PT/good_test.pooria" <<'EOF'
assert(1 + 1 == 2, "math still works").
print("noise from a passing test").
EOF
cat > "$PT/sub/also_test.pooria" <<'EOF'
assert(len("abcd") == 4, "len works").
EOF
cat > "$PT/bad_test.pooria" <<'EOF'
assert(2 + 2 == 5, "deliberate failure").
EOF
cat > "$PT/broken_test.pooria" <<'EOF'
let x be
EOF
if $POR test "$PT" > "$TMP/pt.out" 2>&1; then pt_rc=0; else pt_rc=$?; fi
if [ "$pt_rc" = 1 ] \
   && grep -q "PASS.*good_test.pooria" "$TMP/pt.out" \
   && grep -q "PASS.*sub/also_test.pooria" "$TMP/pt.out" \
   && grep -q "FAIL.*bad_test.pooria.*\[run\]" "$TMP/pt.out" \
   && grep -q "FAIL.*broken_test.pooria.*\[compile\]" "$TMP/pt.out" \
   && grep -q "assertion failed: deliberate failure" "$TMP/pt.out" \
   && grep -q "2 passed, 2 failed" "$TMP/pt.out"; then
  pass=$((pass+1))
else
  echo "FAIL por-test: rc=$pt_rc"; cat "$TMP/pt.out"; fail=$((fail+1))
fi
# JSON report
if $POR test "$PT" --json > "$TMP/pt.json" 2>/dev/null; then pt_rc=0; else pt_rc=$?; fi
if [ "$pt_rc" = 1 ] \
   && grep -q '"status": "fail"' "$TMP/pt.json" \
   && grep -q '"stage": "compile"' "$TMP/pt.json" \
   && grep -q '"passed": 2' "$TMP/pt.json" \
   && grep -q '"failed": 2' "$TMP/pt.json"; then
  pass=$((pass+1))
else
  echo "FAIL por-test-json: rc=$pt_rc"; cat "$TMP/pt.json"; fail=$((fail+1))
fi
# a suite with only passing tests exits 0
PTOK="$TMP/ptok"
mkdir -p "$PTOK"
cp "$PT/good_test.pooria" "$PT/sub/also_test.pooria" "$PTOK/"
if $POR test "$PTOK" > "$TMP/ptok.out" 2>&1 \
   && grep -q "2 passed, 0 failed" "$TMP/ptok.out"; then
  pass=$((pass+1))
else
  echo "FAIL por-test-pass: "; cat "$TMP/ptok.out"; fail=$((fail+1))
fi
# no tests found -> exit 2
PTNONE="$TMP/ptnone"
mkdir -p "$PTNONE"
if $POR test "$PTNONE" >/dev/null 2>&1; then
  echo "FAIL por-test-none: expected exit 2"; fail=$((fail+1))
else
  pass=$((pass+1))
fi

# --- por fmt: format, idempotency, comments, check mode -----------------
FM="$TMP/fm"
FM_POR="$(cd "$(dirname "$POR")" && pwd)/por"
mkdir -p "$FM"
cp examples/*.pooria "$FM/"
if $POR fmt "$FM" > "$TMP/fm.out" 2>&1; then fm_rc=0; else fm_rc=$?; fi
fm_ok=1
[ "$fm_rc" = 0 ] || fm_ok=0
# every formatted example still checks and is already canonical
for f in "$FM"/*.pooria; do
  $POR check "$f" >/dev/null 2>&1 || { echo "fmt: check failed for $f"; fm_ok=0; }
done
$POR fmt --check "$FM" >/dev/null 2>&1 || { echo "fmt: not idempotent"; fm_ok=0; }
# run output must be unchanged by formatting
for name in fizzbuzz showcase stats wordcount; do
  a="$TMP/fm_orig_$name.txt"; b="$TMP/fm_new_$name.txt"
  ( cd examples && "../$POR" run $name.pooria ) > "$a" 2>&1 || true
  ( cd "$FM" && "$FM_POR" run $name.pooria ) > "$b" 2>&1 || true
  cmp -s "$a" "$b" || { echo "fmt: run output changed for $name"; fm_ok=0; }
done
if [ "$fm_ok" = 1 ]; then pass=$((pass+1)); else fail=$((fail+1)); fi

# comments are preserved
CF="$TMP/fmc.pooria"
cat > "$CF" <<'EOF'
# header
let x be 1.  # trailing
function f(a as Int) as Int
  # inside
  return a.
end
EOF
$POR fmt "$CF" >/dev/null 2>&1 \
  && grep -q "# header" "$CF" \
  && grep -q "# trailing" "$CF" \
  && grep -q "# inside" "$CF" \
  && $POR fmt --check "$CF" >/dev/null 2>&1 \
  && $POR check "$CF" >/dev/null 2>&1 \
  && pass=$((pass+1)) || { echo "FAIL fmt comments"; fail=$((fail+1)); }

# --check flags a non-canonical file with exit 1; syntax errors exit 2
NF="$TMP/fmn.pooria"
printf 'let    x   be\t1+2*3.\n' > "$NF"
$POR fmt --check "$NF" >/dev/null 2>&1; nf_rc=$?
[ "$nf_rc" = 1 ] && pass=$((pass+1)) || { echo "FAIL fmt-check rc=$nf_rc"; fail=$((fail+1)); }
BF="$TMP/fmb.pooria"
printf 'let x be .\n' > "$BF"
cp "$BF" "$BF.expect"
$POR fmt "$BF" >/dev/null 2>&1; bf_rc=$?
if [ "$bf_rc" = 2 ] && cmp -s "$BF" "$BF.expect"; then
  pass=$((pass+1))
else
  echo "FAIL fmt-syntax: rc=$bf_rc (want 2, file must be untouched)"; fail=$((fail+1))
fi

# --- GC stress: collect on every allocation (root tracking) -------------
cat > "$TMP/gcstress.pooria" <<'EOF'
use Collections.
type Box { n as Int, label as Text }
function add_up(xs as List[Int]) as Int
  let total be 0.
  for x in xs do
    set total to total + x.
  end
  return total.
end
let xs as List[Int] be [1, 2, 3, 4].
let m as Map[Text, Int] be { "a": 1, "b": 2 }.
let b be Box { n: 7, label: "seven" }.
let msgs be [].
let i be 0.
while i < 50 do
  Collections.push(msgs, "item " + to_text(i)).
  set i to i + 1.
end
attempt
  let z be 10 / 0.
rescue e as Error
  print(e.message).
end
print(add_up(xs)).
print(len(msgs) + len(m) + b.n).
print(b.label + " " + to_text(msgs[49])).
EOF
expected=$($POR run "$TMP/gcstress.pooria" 2>&1)
actual=$(POR_GC_STRESS=1 $POR run "$TMP/gcstress.pooria" 2>&1)
if [ "$expected" = "$actual" ] && printf '%s' "$actual" | grep -q "division by zero"; then
  pass=$((pass+1))
else
  echo "FAIL gc-stress: mismatch or wrong output"
  echo "expected: $expected"
  echo "actual:   $actual"
  fail=$((fail+1))
fi

# --- cyclic value printing (Phase 3: was a SIGSEGV) ---------------------
cat > "$TMP/cycle.pooria" <<'EOF'
use Collections.
let l be [].
Collections.push(l, l).
print("built").
print(l).
EOF
if $POR run "$TMP/cycle.pooria" > "$TMP/cyc.out" 2>&1 \
   && grep -q "^built$" "$TMP/cyc.out" \
   && grep -q "\.\.\." "$TMP/cyc.out"; then
  pass=$((pass+1))
else
  echo "FAIL cycle-print: expected bounded output, got:"; cat "$TMP/cyc.out"
  fail=$((fail+1))
fi

# --- .pbc build / verify / run / dis ------------------------------------
cat > "$TMP/prog.pooria" <<'EOF'
function square(n as Int) as Int
  return n * n.
end
print(square(9)).
EOF
check "build" 0 "(ignore)" $POR build "$TMP/prog.pooria" -o "$TMP/prog.pbc"
check "pbc-run" 0 "81" $POR run "$TMP/prog.pbc"
$POR dis "$TMP/prog.pbc" > "$TMP/dis.txt" 2>"$TMP/err"
if [ $? -eq 0 ] && grep -q "square" "$TMP/dis.txt"; then pass=$((pass+1))
else echo "FAIL pbc-dis: no proto in listing"; fail=$((fail+1)); fi
# corrupt the CRC and expect rejection
"$PYTHON" - "$TMP/prog.pbc" <<'PY'
import sys
p = sys.argv[1]
b = bytearray(open(p, 'rb').read())
b[14] ^= 0xFF  # crc32 field
open(p, 'wb').write(b)
PY
check "pbc-corrupt" 1 "(ignore)" $POR run "$TMP/prog.pbc"

# malformed .pbc files: bad magic and truncation must be rejected cleanly
printf 'NOPE-not-bytecode' > "$TMP/bad.pbc"
check "pbc-bad-magic" 1 "(ignore)" $POR run "$TMP/bad.pbc"
head -c 10 "$TMP/prog.pbc" > "$TMP/trunc.pbc"
check "pbc-truncated" 1 "(ignore)" $POR run "$TMP/trunc.pbc"

# parser error recovery: several syntax errors are reported at once,
# and the file still fails as a whole
cat > "$TMP/multi.pooria" <<'EOF'
let x be .
let y be .
use 123.
print(1).
EOF
check "syntax-multi-error" 1 "(ignore)" $POR check "$TMP/multi.pooria"
nerr=$($POR check "$TMP/multi.pooria" 2>&1 | grep -c "error:")
if [ "$nerr" -ne 3 ]; then
  echo "syntax-multi-error-diagnostics FAIL: want 3, got $nerr"
  exit 1
fi
echo "syntax-multi-error-diagnostics 3"

# --- multi-module programs ----------------------------------------------
mkdir -p "$TMP/mods"
cat > "$TMP/mods/helpers.pooria" <<'EOF'
function triple(n as Int) as Int
  return n * 3.
end
fix VERSION be "1.0".
EOF
cat > "$TMP/mods/main.pooria" <<'EOF'
use "helpers".
print(helpers.triple(14)).
print(helpers.VERSION).
EOF
check "modules" 0 "$(printf '42\n1.0')" $POR run "$TMP/mods/main.pooria"

# --- cycle detection -----------------------------------------------------
cat > "$TMP/mods/a.pooria" <<'EOF'
use "b".
EOF
cat > "$TMP/mods/b.pooria" <<'EOF'
use "a".
EOF
check "import-cycle" 1 "(ignore)" $POR check "$TMP/mods/a.pooria"
if grep -qi "cyclic" "$TMP/err"; then pass=$((pass+1)); else
  echo "FAIL import-cycle: no cyclic diagnostic"; fail=$((fail+1)); fi

# --- REPL session (declarations persist) ---------------------------------
printf 'let a be 20.\na + 22.\n:q\n' | $POR repl > "$TMP/repl.txt" 2>"$TMP/repl.err"
if grep -q "42" "$TMP/repl.txt"; then pass=$((pass+1))
else
  echo "FAIL repl: expected 42, got: $(cat "$TMP/repl.txt")"; fail=$((fail+1))
fi

# --- REPL multi-line input ----------------------------------------------
printf 'function double(n as Int) as Int\n  return n * 2.\nend\ndouble(21).\n:q\n' | $POR repl > "$TMP/repl2.txt" 2>"$TMP/repl2.err"
if grep -q "42" "$TMP/repl2.txt"; then pass=$((pass+1))
else
  echo "FAIL repl-multiline: expected 42, got: $(cat "$TMP/repl2.txt")"; fail=$((fail+1))
fi

# --- exit codes ----------------------------------------------------------
cat > "$TMP/exit9.pooria" <<'EOF'
use IO.
IO.exit(9).
EOF
check "exit-code" 9 "(ignore)" $POR run "$TMP/exit9.pooria"

# --- Int -> Num widening (runtime conversion) ---------------------------
cat > "$TMP/widen.pooria" <<'EOF'
use Math.
use Collections.
let n as Num be 7.
print(n * 2.0).
print(Math.sqrt(4)).
function mean(xs as List[Int]) as Num
  let t as Num be Collections.sum(xs).
  let c as Num be len(xs).
  return t / c.
end
print(mean([1, 2, 3, 4])).
EOF
check "widening" 0 "$(printf '14.0\n2.0\n2.5')" $POR run "$TMP/widen.pooria"

# --- GC stress: heavy allocation forces collections ----------------------
cat > "$TMP/gc.pooria" <<'EOF'
use Collections.
function make_list(n as Int) as List[Any]
  let out be [].
  let i as Int be 0.
  while i < n do
    Collections.list_push(out, [i, i, i]).
    set i to i + 1.
  end
  return out.
end
let total be 0.
let round be 0.
while round < 50 do
  let xs be make_list(200).
  set total to total + len(xs).
  set round to round + 1.
end
print(total).
EOF
check "gc-stress" 0 "10000" $POR run "$TMP/gc.pooria"

# --- resource limits: deep input fails with a diagnostic, not a crash ----
{ i=0; while [ $i -lt 12001 ]; do printf 'print('; i=$((i+1)); done
  printf '1'
  i=0; while [ $i -lt 12001 ]; do printf ')'; i=$((i+1)); done
  printf '.\n'; } > "$TMP/deepexpr.pooria"
check "limit-expr-nesting" 1 "(ignore)" $POR check "$TMP/deepexpr.pooria"
cp "$TMP/err" "$TMP/last.err"
check "limit-expr-nesting-msg" 0 "1" grep -c "expression too deeply nested" "$TMP/last.err"

{ printf 'let x be '; i=1
  while [ $i -le 16001 ]; do if [ $i -gt 1 ]; then printf '+'; fi; printf '1'; i=$((i+1)); done
  printf '.\n'; } > "$TMP/deepchain.pooria"
check "limit-chain" 1 "(ignore)" $POR check "$TMP/deepchain.pooria"
cp "$TMP/err" "$TMP/last.err"
check "limit-chain-msg" 0 "1" grep -c "expression too deeply nested" "$TMP/last.err"

{ i=0; while [ $i -lt 10001 ]; do printf 'while true do\n'; i=$((i+1)); done
  printf 'print(1).\n'
  i=0; while [ $i -lt 10001 ]; do printf 'end\n'; i=$((i+1)); done; } > "$TMP/deepblock.pooria"
check "limit-block-nesting" 1 "(ignore)" $POR check "$TMP/deepblock.pooria"
cp "$TMP/err" "$TMP/last.err"
check "limit-block-nesting-msg" 0 "1" grep -c "nested too deeply" "$TMP/last.err"

# --- import paths: ../ segments must not disable the .pooria fallback ------
mkdir -p "$TMP/pkg/lib" "$TMP/imp"
printf 'function twice(n as Int) as Int\n  return n * 2.\nend\n' > "$TMP/pkg/lib/util.pooria"
printf 'use "../pkg/lib/util".\nprint(util.twice(21)).\n' > "$TMP/imp/main.pooria"
check "import-parent-por-ext" 0 "42" $POR run "$TMP/imp/main.pooria"

# --- stdlib edge semantics (spec section 12) -----------------------------
# Slice clamping, find/count edge cases, sort, higher-order functions,
# catchable native faults. count("", "") must return instantly (it used
# to loop forever).
cat > "$TMP/stdlib_edges.pooria" <<'EOF'
use Strings.
use Collections.
use Math.
use Files.
use Time.

print(Strings.slice("hello", 10, 20)).
print(Strings.slice("hello", -3, 99)).
print(Strings.slice("hello", 3, 1)).
print(Strings.find("hello", "zz")).
print(Strings.find("hello", "")).
print(Strings.replace("abc", "", "x")).
print(Strings.count("abc", "")).
print(Strings.count("aaa", "aa")).
print(Strings.join(Strings.split("a,b,c", ","), "|")).
print(Strings.split("abc", "")).
print(Strings.capitalize("hi there")).
print(Strings.reverse("abc")).

print(Collections.sort([3,1,2])).
print(Collections.reverse([1,2,3])).
print(Collections.cmp(1, 2)).
print(Collections.eq("a", "a")).
print(Collections.sum([1,2,3])).
print(Collections.map_list([1,2,3], function(x as Int) as Int
  return x * 2.
end)).
print(Collections.filter([1,2,3,4], function(x as Int) as Bool
  return x / 2 * 2 == x.
end)).
print(Collections.reduce([1,2,3], 0, function(a as Int, b as Int) as Int
  return a + b.
end)).
print(Collections.any([1,3], function(x as Int) as Bool
  return x > 2.
end)).
print(Collections.all([1,3], function(x as Int) as Bool
  return x > 2.
end)).

print(Math.sign(-2)).
print(Math.sign(0)).
print(Math.clamp(5, 1, 3)).
print(Math.floor(1.9)).
print(Math.log(Math.exp(2.0))).

attempt
  let xs be [1, 2].
  let v be Collections.remove_at(xs, 5).
rescue e as Error
  print("caught " + e.message).
end

attempt
  let t be Strings.repeat("x", 1000000000).
rescue e as Error
  print("caught " + e.message).
end

attempt
  let t be Files.read("no-such-file-here-xyz").
rescue e as Error
  print("caught " + e.message).
end

let t0 be Time.clock().
print(Time.elapsed(t0) >= 0.0).
EOF
check "stdlib-edges" 0 "$(printf '\nhello\n\n-1\n0\nabc\n0\n1\na|b|c\n[a, b, c]\nHi there\ncba\n[1, 2, 3]\n[3, 2, 1]\n-1\ntrue\n6\n[2, 4, 6]\n[2, 4]\n6\ntrue\nfalse\n-1\n0\n3.0\n1\n2.0\ncaught list_remove_at: index 5 out of bounds (length 2)\ncaught str_repeat: result too large\ncaught read_file: cannot read \"no-such-file-here-xyz\"\ntrue')" \
  $POR run "$TMP/stdlib_edges.pooria"

# --- Files module roundtrip (regression: read_lines used a bare,        ---
# --- unresolved `split` name, so `use Files.` failed for every program) --
cat > "$TMP/files.pooria" <<EOF
use Files.
Files.write("$TMP/f.txt", "a\nb\nc").
print(Files.exists("$TMP/f.txt")).
print(Files.read_lines("$TMP/f.txt")).
print(Files.is_file("$TMP/f.txt")).
print(Files.is_dir("$TMP")).
Files.append("$TMP/f.txt", "\nd").
print(len(Files.read_lines("$TMP/f.txt"))).
Files.mkdir("$TMP/newdir").
print(Files.is_dir("$TMP/newdir")).
Files.remove("$TMP/f.txt").
print(Files.exists("$TMP/f.txt")).
attempt
  let t be Files.read("$TMP/missing.txt").
rescue e as Error
  print("caught-io").
end
EOF
check "files-roundtrip" 0 "$(printf 'true\n[a, b, c]\ntrue\ntrue\n4\ntrue\nfalse\ncaught-io')" \
  $POR run "$TMP/files.pooria"

# --- Phase 2: top-level function hoisting (mutual recursion) -----------
cat > "$TMP/mr.pooria" <<'EOF'
function even(n as Int) as Bool
  if n == 0 then return true. end
  return odd(n - 1).
end
function odd(n as Int) as Bool
  if n == 0 then return false. end
  return even(n - 1).
end
print(even(10)).
print(odd(10)).
EOF
check "mutual-recursion" 0 "$(printf 'true\nfalse')" $POR run "$TMP/mr.pooria"

# --- Phase 2: arithmetic/comparison through Any (spec 5.3) --------------
cat > "$TMP/any.pooria" <<'EOF'
let a as Any be 1.
let b be a + 2.5.
print(b).
let c be a + 3.
print(c).
let d as Any be 9.
print(d < 10).
EOF
check "any-arithmetic" 0 "$(printf '3.5\n4.0\ntrue')" $POR run "$TMP/any.pooria"

# --- T-1: literal element join (spec 5.2) -------------------------------
cat > "$TMP/join.pooria" <<'EOF'
let l as List[Num] be [1, 2.5].
print(l[0] + l[1]).
let empty as List[Int] be [].
print(len(empty)).
EOF
check "literal-join" 0 "$(printf '3.5\n0')" $POR run "$TMP/join.pooria"

# --- Milestone 2: symlink-safe traversal, atomic fmt writes, pbc errors --
SY="$TMP/symproj"; OUTDIR="$TMP/symout"
mkdir -p "$SY/sub" "$OUTDIR"
printf 'print("in").\n' > "$SY/sub/inner_test.pooria"
printf 'print( "keep" ).\n' > "$OUTDIR/external_test.pooria"
if ln -s "$OUTDIR" "$SY/evil" 2>/dev/null && ln -s "$TMP" "$SY/cycle" 2>/dev/null; then
  # fmt walks the project but must never modify files reached via symlinks
  check "fmt-symlink-walk" 0 "(ignore)" $POR fmt "$SY"
  if grep -qF 'print( "keep" )' "$OUTDIR/external_test.pooria"; then
    pass=$((pass+1))
  else
    fail=$((fail+1)); echo "FAIL fmt-symlink-walk: external file was modified"
  fi
  # test discovery must not escape the project either
  out=$("$POR" test "$SY" 2>&1); st=$?
  if printf '%s' "$out" | grep -q "external_test"; then
    fail=$((fail+1)); echo "FAIL test-symlink-walk: discovered external test"
  elif [ "$st" != 0 ]; then
    fail=$((fail+1)); echo "FAIL test-symlink-walk: status $st: $out"
  else
    pass=$((pass+1))
  fi
  # explicit symlinked-directory arguments are refused, not followed
  check "fmt-refuse-symlink-dir" 2 "(ignore)" $POR fmt "$SY/evil"
else
  echo "SKIP symlink traversal tests (ln -s not supported here)"
fi

# atomic format write: a failed write must leave the source intact.
# (POSIX-only: directory write-permission is not enforced the same way
# through the Windows CRT.)
case "$(uname -s)" in
Linux*|Darwin*)
  RO="$TMP/rofmt"; mkdir -p "$RO"
  printf 'print( 1 ).\n' > "$RO/x.pooria"
  chmod 555 "$RO"
  check "fmt-atomic-readonly" 2 "(ignore)" $POR fmt "$RO/x.pooria"
  chmod 755 "$RO"
  if grep -qF 'print( 1 )' "$RO/x.pooria"; then
    pass=$((pass+1))
  else
    fail=$((fail+1)); echo "FAIL fmt-atomic-readonly: source damaged"
  fi
  nleft=$(ls -A "$RO" | wc -l | tr -d " ")  # BSD wc pads with spaces
  if [ "$nleft" = "1" ]; then
    pass=$((pass+1))
  else
    fail=$((fail+1)); echo "FAIL fmt-atomic-readonly: leftover files ($nleft)"
  fi
  ;;
esac

# .pbc loading: every failure mode exits 1 with a message, never a crash
PB="$TMP/pbcerr"; mkdir -p "$PB"
: > "$PB/empty.pbc"
check "pbc-empty" 1 "(ignore)" $POR run "$PB/empty.pbc"
printf 'NOPE-not-pooria-bytecode-0123456789' > "$PB/bad.pbc"
check "pbc-bad-magic" 1 "(ignore)" $POR run "$PB/bad.pbc"
mkdir -p "$PB/dir.pbc"
check "pbc-dir-suffix" 1 "(ignore)" $POR run "$PB/dir.pbc"
check "pbc-dir-suffix-dis" 1 "(ignore)" $POR dis "$PB/dir.pbc"
"$POR" build examples/fizzbuzz.pooria -o "$PB/real.pbc" >/dev/null 2>&1
head -c 8 "$PB/real.pbc" > "$PB/cut8.pbc"
check "pbc-truncated8" 1 "(ignore)" $POR run "$PB/cut8.pbc"
head -c 20 "$PB/real.pbc" > "$PB/cut20.pbc"
check "pbc-truncated20" 1 "(ignore)" $POR run "$PB/cut20.pbc"
check "pbc-empty-dis" 1 "(ignore)" $POR dis "$PB/empty.pbc"
# oversized: sparse file just beyond the 256 MiB read cap
dd if=/dev/zero of="$PB/big.pbc" bs=1 count=0 seek=$((257 * 1024 * 1024)) 2>/dev/null
check "pbc-oversized" 1 "(ignore)" $POR run "$PB/big.pbc"

# --- JSON module (spec 12.8) ---------------------------------------------
cat > "$TMP/json1.pooria" <<'EOF'
use JSON.
print(JSON.stringify([1, 2, 3])).
print(JSON.stringify("a\"b")).
print(JSON.stringify(JSON.parse("[1, null, \"two\"]"))).
print(JSON.stringify(JSON.parse("\"\\u00e9\""))).
print(JSON.stringify_pretty([1])).
EOF
check "json-core" 0 "$(printf '[1,2,3]\n"a\\"b"\n[1,null,"two"]\n"\xc3\xa9"\n[\n  1\n]')" $POR run "$TMP/json1.pooria"

cat > "$TMP/json2.pooria" <<'EOF'
use JSON.
use Conversion.
let d as Any be JSON.parse("{\"n\": 42, \"f\": 2.5, \"s\": \"hi\"}").
print(to_text(d["n"])).
print(to_text(d["f"])).
print(d["s"]).
print(to_text(type_of(d["s"]))).
let m be Conversion.expect_map(JSON.parse("{\"k\": 7}")).
print(to_text(Conversion.expect_int(m["k"]))).
print(to_text(JSON.valid("{1: 2 }"))).
print(to_text(JSON.valid("[1, 2]"))).
EOF
check "json-dynamic" 0 "$(printf '42\n2.5\nhi\nText\n7\nfalse\ntrue')" $POR run "$TMP/json2.pooria"

cat > "$TMP/json3.pooria" <<'EOF'
use JSON.
use Collections.
attempt
  let bad be JSON.parse("{\"x\"").
  print("no fault").
rescue e as Error
  print("caught " + e.kind).
end
attempt
  let f be function(x as Int) as Int
    return x.
  end.
  let bad2 be JSON.stringify(f).
  print("no fault2").
rescue e2 as Error
  print("caught " + e2.kind).
end
let cyc be [].
Collections.push(cyc, cyc).
attempt
  let s be JSON.stringify(cyc).
  print("no fault3").
rescue e3 as Error
  print("caught " + e3.kind).
end
EOF
check "json-errors" 0 "$(printf 'caught json\ncaught json\ncaught json')" $POR run "$TMP/json3.pooria"

# --- Net module (spec 12.9): loopback behaviour a single-threaded
# --- program can observe deterministically ------------------------------
cat > "$TMP/net1.pooria" <<'EOF'
use Net.
let srv be Net.tcp_listen("127.0.0.1", 0, 4).
let p be Net.tcp_local_port(srv).
print("port " + to_text(p > 0)).
print(to_text(Net.tcp_close(srv))).
attempt
  let s be Net.tcp_connect("127.0.0.1", 1, 500).
  print("connected").
rescue e as Error
  print("caught " + e.kind).
end
let srv2 be Net.tcp_listen("127.0.0.1", 0, 4).
attempt
  let c be Net.tcp_accept(srv2, 250).
  print("accepted").
rescue e2 as Error
  print("caught " + e2.kind).
end
print(to_text(Net.tcp_close(srv2))).
attempt
  let n be Net.tcp_send(99999, "x").
  print("sent").
rescue e3 as Error
  print("caught " + e3.kind).
end
EOF
check "net-loopback" 0 "$(printf 'port true\ntrue\ncaught net\ncaught net\ntrue\ncaught net')" $POR run "$TMP/net1.pooria"

# --- HTTP module (spec 12.9): file target + response map + scheme guard
printf 'hello from fixture' > "$TMP/http_body.txt"
cat > "$TMP/httpf.pooria" <<EOF
use HTTP.
use Conversion.
let r be HTTP.get("file://$TMP/http_body.txt").
print(to_text(Conversion.expect_int(r["status"]))).
print(r["body"]).
print(to_text(type_of(r["headers"]))).
EOF
check "http-file" 0 "$(printf '200\nhello from fixture\nMap')" $POR run "$TMP/httpf.pooria"

cat > "$TMP/httpscheme.pooria" <<'EOF'
use HTTP.
attempt
  let r be HTTP.get("ftp://example.com/x").
  print("fetched").
rescue e as Error
  print("caught " + e.kind).
end
EOF
check "http-scheme" 0 "$(printf 'caught http')" $POR run "$TMP/httpscheme.pooria"

# --- Files expansion (spec 12.5): paths, copy/move, temp, env, cwd -----
cat > "$TMP/filesx.pooria" <<EOF
use Files.
print(Files.join("a", "b")).
print(Files.normalize("x/./y//z/../w")).
print(Files.normalize("")).
let tf be Files.temp_file().
Files.write(tf, "abc").
print(to_text(Files.size(tf))).
print(to_text(Files.mtime(tf) > 0)).
let td be Files.temp_dir().
Files.mkdir(td + "/sub").
Files.copy(tf, td + "/sub/c.txt").
print(Files.read(td + "/sub/c.txt")).
Files.move(td + "/sub/c.txt", td + "/sub/m.txt").
print(to_text(Files.exists(td + "/sub/c.txt"))).
Files.remove(td + "/sub/m.txt").
Files.rmdir(td + "/sub").
print(to_text(Files.exists(td + "/sub"))).
Files.remove_all(td).
Files.remove(tf).
Files.set_env("POR_IT_X", "7").
print(Files.env_or("POR_IT_X", "no")).
print(Files.env_or("POR_IT_MISSING", "nope")).
print(to_text(Files.cwd() != "")).
EOF
check "files-expansion" 0 "$(printf 'a/b\nx/y/w\n.\n3\ntrue\nabc\nfalse\nfalse\n7\nnope\ntrue')" $POR run "$TMP/filesx.pooria"

# --- framework readiness PoC: live server (config/router/middleware/JSON)
if command -v curl >/dev/null 2>&1; then
  POR_APP_PORT=0 POR_APP_MAX=7 $POR run examples/framework-readiness/app.pooria \
    > "$TMP/poc.log" 2>&1 &
  POC_PID=$!
  poc_port=""
  for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 \
           21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40; do
    poc_port=$(sed -n 's/^LISTEN //p' "$TMP/poc.log" 2>/dev/null | tr -d '\r')
    [ -n "$poc_port" ] && break
    sleep 0.1
  done
  if [ -n "$poc_port" ]; then
    check "poc-health" 0 '{"items":2,"service":"pooria-demo","ok":true}' \
      curl -s "http://127.0.0.1:$poc_port/health"
    check "poc-items" 0 '[{"id":1,"name":"alpha"},{"id":2,"name":"beta"}]' \
      curl -s "http://127.0.0.1:$poc_port/items"
    check "poc-item-404" 0 '{"error":"no item"}' \
      curl -s "http://127.0.0.1:$poc_port/items/99"
    check "poc-create" 0 '{"id":3,"name":"gamma"}' \
      curl -s -X POST -d '{"name":"gamma"}' "http://127.0.0.1:$poc_port/items"
    check "poc-405" 0 '{"error":"method not allowed"}' \
      curl -s -X PUT -d '{}' "http://127.0.0.1:$poc_port/health"
    check "poc-404" 0 '{"error":"not found"}' \
      curl -s "http://127.0.0.1:$poc_port/nope"
    check "poc-middleware-header" 0 "x-powered-by: POORIA" \
      sh -c "curl -s -D - -o /dev/null 'http://127.0.0.1:$poc_port/health' | tr -d '\\r' | grep -i x-powered-by"
  else
    echo "FAIL poc-server: never printed LISTEN"; fail=$((fail+1))
  fi
  wait "$POC_PID"
  if [ "$?" -ne 0 ]; then
    echo "FAIL poc-server-exit: server rc != 0"; fail=$((fail+1))
  fi
  check "poc-served" 0 "served 7" grep "served 7" "$TMP/poc.log"
else
  echo "SKIP poc-server: curl not available"
fi

# config precedence: file overlay, environment wins
mkdir -p "$TMP/poccfg"
cp examples/framework-readiness/config.pooria "$TMP/poccfg/config.pooria"
printf 'host=0.0.0.0\nport=9999\nmax_requests=5\n' > "$TMP/poccfg/app.cfg"
cat > "$TMP/poccfg/cfgtest.pooria" <<'EOF'
use "config".
let c as Config be config.load().
print(c.host).
print(to_text(c.pooriat)).
print(to_text(c.max_requests)).
EOF
POR_APP_CONFIG="$TMP/poccfg/app.cfg"
POR_APP_PORT=7777
export POR_APP_CONFIG POR_APP_PORT
check "poc-config" 0 "$(printf '0.0.0.0\n7777\n5')" $POR run "$TMP/poccfg/cfgtest.pooria"
unset POR_APP_CONFIG POR_APP_PORT

# --- por lint / por doc / por clean (real implementations) -------------
mkdir -p "$TMP/cli"
printf '# Good.\nfunction cli_ok(x as Int) as Int\n  return x.\nend\n' > "$TMP/cli/ok.pooria"
check "lint-clean" 0 "lint: 1 file(s), 0 finding(s)" $POR lint "$TMP/cli/ok.pooria"
printf '# W.\nfunction w() as Int\n  return 1. \nend\n' > "$TMP/cli/ws.pooria"
check "lint-findings" 1 "(ignore)" $POR lint "$TMP/cli/ws.pooria"
printf 'function broken(\n' > "$TMP/cli/broken.pooria"
check "lint-syntax" 1 "(ignore)" $POR lint "$TMP/cli/broken.pooria"
check "doc-generate" 0 "1" \
  sh -c "'$POR' doc '$TMP/cli/ok.pooria' | grep -c '### cli_ok'"
check "doc-module-comment" 0 "1" \
  sh -c "'$POR' doc '$TMP/cli/ok.pooria' | grep -c 'Good.'"
mkdir -p "$TMP/cli/build"
touch "$TMP/cli/build/a.pbc" "$TMP/cli/build/b.pbc" "$TMP/cli/keep.pooria"
check "clean-artifacts" 0 "2" \
  sh -c "'$POR' clean '$TMP/cli' | grep -c '^removed '"
check "clean-pbc-gone" 0 "" sh -c "[ ! -e '$TMP/cli/build/a.pbc' ] && [ ! -e '$TMP/cli/build/b.pbc' ]"
check "clean-keeps-sources" 0 "keep.pooria" sh -c "cd '$TMP/cli' && ls keep.pooria"

# --- generics (spec 5.9): inference, substitution, invariance ----------
cat > "$TMP/gen.pooria" <<'EOF'
function id[T](x as T) as T
  return x.
end
type Box[T] { v as T }
let a be id(42).
let b be id("hi").
let bx be Box { v: 7 }.
set bx.v to 8.
print(a).
print(b).
print(bx.v).
EOF
check "generics" 0 "$(printf '42\nhi\n8')" $POR run "$TMP/gen.pooria"
cat > "$TMP/gen2.pooria" <<'EOF'
type Pair[A, B] { left as A, right as B }
function make[A, B](a as A, b as B) as Pair[A, B]
  return Pair { left: a, right: b }.
end
let p be make(1, "two").
print(to_text(p.left)).
print(p.right).
EOF
check "generics-pair" 0 "$(printf '1\ntwo')" $POR run "$TMP/gen2.pooria"
cat > "$TMP/genbad.pooria" <<'EOF'
type Box[T] { v as T }
let a as Box[Int] be Box { v: 1 }.
let b as Box[Text] be a.
EOF
check "generics-invariance-reject" 1 "(ignore)" $POR check "$TMP/genbad.pooria"
cat > "$TMP/genbad2.pooria" <<'EOF'
function two[T](a as T, b as T) as T
  return a.
end
let z be two(1, "s").
EOF
check "generics-conflict-reject" 1 "(ignore)" $POR check "$TMP/genbad2.pooria"
if grep -q "cannot assign Box[Int] to Box[Text]" "$TMP/genbad.pooria" 2>/dev/null; then :; fi
out=$($POR check "$TMP/genbad.pooria" 2>&1 || true)
case "$out" in
  *"cannot assign Box[Int] to Box[Text]"*) pass=$((pass+1)) ;;
  *) fail=$((fail+1)); echo "FAIL generics-invariance-message: $out" ;;
esac

# --- binary I/O (spec 12.10) -------------------------------------------
cat > "$TMP/bin1.pooria" <<EOF
use Binary.
let path be "$TMP/bin.dat".
let h be Binary.open(path, "write").
let pat be "".
let i be 0.
while i < 256 do
  set pat to pat + Binary.to_hex([i]).
  set i to i + 1.
end
let w be Binary.write(h, Binary.from_hex(pat)).
Binary.sync(h).
Binary.close(h).
let r be Binary.open(path, "read").
let a be Binary.read_at(r, 0, 64).
print(Binary.to_hex(a)).
let b be Binary.read(r, 8).
print(Binary.to_hex(b)).
print("tell=" + to_text(Binary.tell(r))).
let e be Binary.encode_int(305419896, 4, false, true).
print(Binary.to_hex(e)).
print(to_text(Binary.decode_int(e, 0, 4, false, true))).
let be2 be Binary.encode_int(305419896, 4, false, false).
print(Binary.to_hex(be2)).
let s16 be Binary.encode_int(-2, 2, true, true).
print(Binary.to_hex(s16)).
print(to_text(Binary.decode_int(s16, 0, 2, true, true))).
print(to_text(Binary.crc32(Binary.str_bytes("123456789")))).
let f8 be Binary.encode_float(3.5, 8, true).
print(to_text(Binary.decode_float(f8, 0, 8, true))).
let f4 be Binary.encode_float(0.5, 4, true).
print(Binary.to_hex(f4)).
print(to_text(Binary.bytes_str(Binary.str_bytes("héllo")) == "héllo")).
let u be Binary.open(path, "update").
Binary.truncate(u, 10).
print("trunc=" + to_text(Binary.size(u))).
let ap be Binary.open(path, "append").
Binary.write(ap, Binary.from_hex("fffe")).
Binary.close(ap).
print("final=" + to_text(Binary.size(u))).
Binary.close(u).
EOF
check "binary-io" 0 "$(printf '000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f\n0001020304050607\ntell=8\n78563412\n305419896\n12345678\nfeff\n-2\n3421780262\n3.5\n0000003f\ntrue\ntrunc=10\nfinal=12')" $POR run "$TMP/bin1.pooria"

# persistence across processes: a second invocation reopens and verifies
cat > "$TMP/bin2.pooria" <<EOF
use Binary.
let h be Binary.open("$TMP/bin.dat", "read").
print(to_text(Binary.size(h))).
print(Binary.to_hex(Binary.read_at(h, 8, 4))).
print(Binary.to_hex(Binary.read_at(h, 10, 2))).
Binary.close(h).
let bad be "".
attempt
  let c be Binary.open("$TMP/bin.dat", "read").
  Binary.close(c).
  Binary.close(c).
rescue e as Error
  set bad to e.message.
end
print(bad).
EOF
check "binary-persistence" 0 "$(printf '12\n0809fffe\nfffe\nbin_close: invalid or closed handle')" $POR run "$TMP/bin2.pooria"

# uncaught faults: odd hex and encode range -> exit 1
cat > "$TMP/binbad1.pooria" <<'EOF'
use Binary.
let x be Binary.from_hex("abc").
EOF
check "binary-hex-fault" 1 "(ignore)" $POR run "$TMP/binbad1.pooria"
cat > "$TMP/binbad2.pooria" <<'EOF'
use Binary.
let x be Binary.encode_int(300, 1, false, true).
EOF
check "binary-encode-range-fault" 1 "(ignore)" $POR run "$TMP/binbad2.pooria"
cat > "$TMP/binbad3.pooria" <<'EOF'
use Binary.
let x be Binary.bytes_str([255, 254]).
EOF
check "binary-utf8-fault" 1 "(ignore)" $POR run "$TMP/binbad3.pooria"

# --- database readiness (examples/database-readiness) ------------------
check "db-readiness" 0 "$(printf '1 create: 4096 bytes\n2 page: 1 row-one\n3 record: ok=true value=v\n4 reopen: alice counter=42\n5 index: page=1 slot=1\n6 tx: commit=true rollback_absent=true\n7 recovery: replayed=2 crashkey=survived\n7b torn tail: replayed=0 crashkey=survived\n8 integrity: ok=2 bad_before=0 bad_after_corrupt=1\nALL OK')" $POR run "examples/database-readiness/demo.pooria"
# every file in the example must compile on its own too
for f in examples/database-readiness/*.pooria; do
  if $POR check "$f" >/dev/null 2>&1; then
    pass=$((pass+1))
  else
    fail=$((fail+1)); echo "FAIL db-check $(basename "$f")"
  fi
done

# --- buffers + encoding (spec 12.10/12.11) ----------------------------
cat > "$TMP/buf.pooria" <<'EOF'
use Binary.
use Encoding.
let a be Binary.zeros(0).
let i be 0.
while i < 512 do
  Binary.append(a, i % 256).
  set i to i + 1.
end
print(to_text(len(a)) + " " + to_text(Binary.equal(a, Binary.copy(a))) + " " + to_text(Binary.compare(a, Binary.slice(a, 0, 512)))).
let e be Encoding.base64_encode(a).
print(to_text(len(e)) + " " + to_text(Binary.equal(Encoding.base64_decode(e), a))).
print(Encoding.hex_encode(Binary.slice(a, 0, 4))).
EOF
check "buffers-encoding" 0 "$(printf '512 true 0\n684 true\n00010203')" $POR run "$TMP/buf.pooria"
cat > "$TMP/bufbad.pooria" <<'EOF'
use Encoding.
let x be Encoding.base64_decode("Zh==").
EOF
check "buffers-b64-noncanonical" 1 "(ignore)" $POR run "$TMP/bufbad.pooria"
cat > "$TMP/bufbad2.pooria" <<'EOF'
use Binary.
let x be Binary.slice([1, 2, 3], 2, 9).
EOF
check "buffers-slice-range" 1 "(ignore)" $POR run "$TMP/bufbad2.pooria"

# --- database persistence across PROCESSES -----------------------------
export POR_DB_TMP="$TMP"
check "db-persist-write" 0 "wrote 3 records" $POR run examples/database-readiness/persist_write.pooria
check "db-persist-read" 0 "$(printf 'alpha=first record\nbeta=second record\ngamma=tx record\nintegrity ok=2 bad=0\nALL OK')" $POR run examples/database-readiness/persist_read.pooria

# --- Web framework: live HTTP round trip (background server) -----------
cat > "$TMP/web_server.pooria" <<'POR_EOF'
use Web.
let a be Web.app().
Web.get(a, "/hello", function(req as Request) as Map[Any, Any]
  return Web.json(200, {"msg": "hi", "name": Web.query_get(req, "name", "world")}).
end).
Web.get(a, "/items/:id", function(req as Request) as Map[Any, Any]
  return Web.text("item " + req.params["id"]).
end).
Web.post(a, "/echo", function(req as Request) as Map[Any, Any]
  return Web.json(200, Web.json_body(req)).
end).
Web.serve(a, "127.0.0.1", 0).
POR_EOF
cat > "$TMP/web_client.pooria" <<'POR_EOF'
use HTTP.
use Conversion.
use Files.
let base as Text be "http://127.0.0.1:" + Files.env_or("POR_WEB_PORT", "0").
let r1 be HTTP.get(base + "/hello?name=pooria").
let r2 be HTTP.get(base + "/items/42").
let r3 be HTTP.post(base + "/echo", "{\"k\": 7}").
let r4 be HTTP.get(base + "/nope").
let r5 be HTTP.post(base + "/hello", "").
print(to_text(Conversion.expect_int(r1["status"])) + " " + Conversion.expect_text(r1["body"])).
print(to_text(Conversion.expect_int(r2["status"])) + " " + Conversion.expect_text(r2["body"])).
print(to_text(Conversion.expect_int(r3["status"])) + " " + Conversion.expect_text(r3["body"])).
print(to_text(Conversion.expect_int(r4["status"]))).
print(to_text(Conversion.expect_int(r5["status"]))).
POR_EOF
"$POR" run "$TMP/web_server.pooria" > "$TMP/web_server.log" 2>&1 &
WEB_PID=$!
web_port=""
for _ in $(seq 1 50); do
  web_port=$(tr -d '\r' < "$TMP/web_server.log" 2>/dev/null | sed -n 's/.*127\.0\.0\.1:\([0-9][0-9]*\)$/\1/p' | head -1)
  if [ -n "$web_port" ]; then break; fi
  sleep 0.1
done
if [ -z "$web_port" ]; then
  fail=$((fail+1))
  echo "FAIL web-live: server never printed a port"
  sed -n 1,5p "$TMP/web_server.log"
else
  export POR_WEB_PORT="$web_port"
  check "web-live-roundtrip" 0 "$(printf '200 {"msg":"hi","name":"pooria"}\n200 item 42\n200 {"k":7}\n404\n405')" $POR run "$TMP/web_client.pooria"
  unset POR_WEB_PORT
fi
kill "$WEB_PID" 2>/dev/null
wait "$WEB_PID" 2>/dev/null

# --- api-readiness: full CRUD stack (Web + API + DB), bg server ------
API_DB_DIR="$TMP/apidb"
rm -rf "$API_DB_DIR"; mkdir -p "$API_DB_DIR"
export POR_API_DB="$API_DB_DIR"
nohup "$POR" run examples/api-readiness/server.pooria > "$TMP/api-server.log" 2>&1 &
APISRV=$!
for _ in $(seq 1 60); do
  grep -q listening "$TMP/api-server.log" 2>/dev/null && break
  sleep 0.2
done
if ! grep -q listening "$TMP/api-server.log" 2>/dev/null; then
  echo "FAIL server (api-crud) start"; cat "$TMP/api-server.log"; fail=$((fail+1))
else
  API_PORT=$(tr -d '\r' < "$TMP/api-server.log" | sed -n 's/.*127\.0\.0\.1:\([0-9][0-9]*\)$/\1/p' | head -1)
  if POR_API_PORT="$API_PORT" "$POR" run examples/api-readiness/client.pooria > "$TMP/api-crud.out" 2>&1; then
    if [ "$(cat "$TMP/api-crud.out")" = "$(printf '201 1\n201 2\n200 2\n200 Keyboard\n200 69\n200 69\n204\n404\n400\n400\n404\n200 up')" ]; then
      echo "ok server (api-crud, full CRUD lifecycle)"; pass=$((pass+1))
    else
      echo "FAIL transcript (api-crud)"; cat "$TMP/api-crud.out"
      echo "--- api server log:"; cat "$TMP/api-server.log"; fail=$((fail+1))
    fi
  else
    echo "FAIL run client (api-crud)"; cat "$TMP/api-crud.out"
    echo "--- api server log:"; cat "$TMP/api-server.log"; fail=$((fail+1))
  fi
fi
kill "$APISRV" 2>/dev/null; wait "$APISRV" 2>/dev/null
unset POR_API_DB POR_API_PORT

# --- cross-process file lock (spec 12.5) -------------------------------
cat > "$TMP/lock_holder.pooria" <<'POR_EOF'
use Files.
use Time.
let p as Text be Files.env_or("POR_LOCK_PATH", ".").
if Files.lock(p, 0) then
  print("held").
else
  print("failed").
end
Time.sleep(8000).
Files.unlock(p).
print("released").
POR_EOF
cat > "$TMP/lock_try.pooria" <<'POR_EOF'
use Files.
let p as Text be Files.env_or("POR_LOCK_PATH", ".").
print(to_text(Files.lock(p, 0))).
POR_EOF
export POR_LOCK_PATH="$TMP/lockprobe"
"$POR" run "$TMP/lock_holder.pooria" > "$TMP/lock_holder.log" 2>&1 &
LOCK_PID=$!
held=""
for _ in $(seq 1 50); do
  held=$(head -1 "$TMP/lock_holder.log" 2>/dev/null)
  if [ -n "$held" ]; then break; fi
  sleep 0.1
done
check "fs-lock-holder" 0 "held" cat "$TMP/lock_holder.log" /dev/null
if [ "$held" = "held" ]; then
  check "fs-lock-cross-process" 0 "false" $POR run "$TMP/lock_try.pooria"
fi
kill "$LOCK_PID" 2>/dev/null
wait "$LOCK_PID" 2>/dev/null
if [ "$held" = "held" ]; then
  check "fs-lock-after-release" 0 "true" $POR run "$TMP/lock_try.pooria"
fi
unset POR_LOCK_PATH

echo "integration: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
