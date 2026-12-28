#!/usr/bin/env bash
# Examples gate: every examples/*.pooria and the README's opening snippet
# must compile and run (documentation-as-test).
set -u
cd "$(dirname "$0")/.."

POR=./por
[ -x "$POR" ] || POR=./por.exe

TMP=$(mktemp -d)
if command -v cygpath >/dev/null 2>&1; then
  TMP="$(cygpath -m "$TMP")"
fi
trap 'rm -rf "$TMP"' EXIT

pass=0
fail=0
ok() { pass=$((pass + 1)); }
bad() { echo "FAIL $1"; fail=$((fail + 1)); }

for f in examples/*.pooria; do
  if "$POR" check "$f" >"$TMP/out" 2>"$TMP/err"; then
    ok
  else
    bad "check $f: $(head -2 "$TMP/err" | tr '\n' ' ')"
  fi
  if "$POR" run "$f" >"$TMP/out" 2>"$TMP/err"; then
    ok
  else
    bad "run $f: $(head -2 "$TMP/err" | tr '\n' ' ')"
  fi
done

# content sanity: FizzBuzz must actually print FizzBuzz at i=15
if "$POR" run examples/fizzbuzz.pooria 2>/dev/null | grep -q '^FizzBuzz$'; then
  ok
else
  bad "fizzbuzz output missing FizzBuzz line"
fi

# framework readiness PoC: every file must type-check (the live server
# behaviour is covered by the poc-* cases in integration.sh)
for f in examples/framework-readiness/*.pooria; do
  if "$POR" check "$f" >"$TMP/out" 2>"$TMP/err"; then
    ok
  else
    bad "check $f: $(head -2 "$TMP/err" | tr '\n' ' ')"
  fi
done

# database readiness: every file must type-check and the demo must
# run its full proof sequence (cross-process persistence is covered
# by db-persist-* in integration.sh)
for f in examples/database-readiness/*.pooria; do
  if "$POR" check "$f" >"$TMP/out" 2>"$TMP/err"; then
    ok
  else
    bad "check $f: $(head -2 "$TMP/err" | tr '\n' ' ')"
  fi
done
if "$POR" run examples/database-readiness/demo.pooria 2>/dev/null | grep -q '^ALL OK$'; then
  ok
else
  bad "database-readiness demo did not print ALL OK"
fi

# README's opening ```pooria block must compile (it is the first code
# a reader sees)
awk '/^```pooria/{f=1;next} /^```/{if(f)exit} f' README.md >"$TMP/readme.pooria"
if [ -s "$TMP/readme.pooria" ] &&
   "$POR" check "$TMP/readme.pooria" >"$TMP/out" 2>"$TMP/err"; then
  ok
else
  bad "README opening snippet: $(head -2 "$TMP/err" | tr '\n' ' ')"
fi

for f in examples/api-readiness/*.pooria; do
  [ -e "$f" ] || continue
  if "$POR" check "$f" > "$TMP/ex.out" 2>&1; then
    echo "ok example: $(basename "$f") (type-check)"; pass=$((pass+1))
  else
    echo "FAIL example: $(basename "$f")"; cat "$TMP/ex.out"; fail=$((fail+1))
  fi
done

echo "examples: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
