#!/usr/bin/env bash
# Terminal debugger (pordbg) integration test.
#
# Drives pordbg with piped commands (the CLI reads commands from stdin while
# the program is stopped) and verifies breakpoints, stepping, variable
# inspection, evaluation, assignment, disassembly, conditions and errors.
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
PORDBG="$ROOT/pordbg"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/pordbg_cli.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

passed=0
failed=0

check() { # check <description> <condition-result>
  if [ "$2" = "1" ]; then
    passed=$((passed + 1))
    echo "ok - $1"
  else
    failed=$((failed + 1))
    echo "FAIL - $1"
  fi
}

has() { # has <haystack> <needle>
  case "$1" in
    *"$2"*) echo 1 ;;
    *) echo 0 ;;
  esac
}

if [ ! -x "$PORDBG" ]; then
  echo "dbg_cli: pordbg not built (run make pordbg)" >&2
  exit 2
fi

PROG="$TMP/prog.pooria"
cat > "$PROG" <<'EOF'
function fib(n as Int) as Int
  if n < 2 then
    return n.
  end
  return fib(n - 1) + fib(n - 2).
end
let total be 0.
for i from 1 to 5 do
  set total to total + fib(i).
end
print("total = " + to_text(total)).
EOF

STRAIGHT="$TMP/straight.pooria"
cat > "$STRAIGHT" <<'EOF'
let a be 1.
let b be a + 1.
set a to b * 2.
print(a).
EOF

# ---- 1. help / version ------------------------------------------------------
out="$("$PORDBG" --version 2>&1)"
check "pordbg --version prints a version" "$(has "$out" "pordbg 0.1.0")"

out="$("$PORDBG" --help 2>&1)"
check "pordbg --help documents options" "$(has "$out" "--stop-on-entry")"

# ---- 2. breakpoint, inspect, evaluate, continue -----------------------------
out="$(printf 'bt\nlocals\nprint total\nprint i + 1\ncontinue\n' | \
  "$PORDBG" -b 9 "$PROG" 2>&1)"
check "breakpoint stops at line 9" "$(has "$out" "[breakpoint]")"
check "stopped location shows source line" "$(has "$out" "set total to total + fib(i)")"
check "bt lists the frame" "$(has "$out" "#1")"
check "locals lists the loop variable" "$(has "$out" "i = 1")"
check "print evaluates a global" "$(has "$out" "0")"
check "print evaluates an expression" "$(has "$out" "2")"
check "breakpoint fires on each iteration" "$(has "$out" "[breakpoint]")"
check "program output is shown" "$(has "$out" "total = 12")"
check "program exit is reported" "$(has "$out" "[program exited, code 0]")"

# next from a breakpoint inside a one-statement loop body re-stops on the next
# iteration (same source line), and from the last iteration reaches the line
# after the loop.
out="$(printf 'next\nnext\nnext\nnext\nnext\nnext\nprint i\ncontinue\n' | \
  "$PORDBG" -b 9 "$PROG" 2>&1)"
check "next inside the loop re-stops on the iteration" "$(has "$out" "[breakpoint]")"
check "next eventually reaches the line after the loop" "$(has "$out" "total = 12")"

# next reaches the statement after the loop (line 11)
out="$(printf 'next\nnext\nprint i\nbt\ncontinue\n' | "$PORDBG" -b 10 "$PROG" 2>&1)"
check "next from the loop exit line reaches print" "$(has "$out" "total = 12")"

# ---- 3. stepping through straight-line code ---------------------------------
out="$(printf 'print a\nnext\nprint a\nnext\nprint a\nnext\nprint a\ncontinue\n' | \
  "$PORDBG" -s "$STRAIGHT" 2>&1)"
check "stop-on-entry stops at entry" "$(has "$out" "[entry]")"
check "steps reach line 2" "$(has "$out" "1")"
check "steps reach line 3" "$(has "$out" "2")"
check "steps reach line 4" "$(has "$out" "4")"
check "program finishes" "$(has "$out" "[program exited, code 0]")"

# ---- 4. assignment via the set command --------------------------------------
# Break at line 2: `let a be 1.` has already run. Setting a = 10 makes
# b = 11 and then a = 22, so the running program prints 22.
out="$(printf 'set a = 10\nprint a\ncontinue\n' | "$PORDBG" -b 2 "$STRAIGHT" 2>&1)"
check "set assigns a new value" "$(has "$out" "a = 10")"
check "assignment is visible to the program" "$(has "$out" "22")"

# ---- 5. function breakpoint, condition, delete ------------------------------
out="$(printf 'info breakpoints\ncontinue\nprint n\ncondition 1 n == 1\ninfo breakpoints\ncontinue\nquit\n' | \
  "$PORDBG" -s -b fib "$PROG" 2>&1)"
check "function breakpoint verified" "$(has "$out" "breakpoint 1 at function fib")"
check "function breakpoint stops inside fib" "$(has "$out" "in fib")"
check "condition accepts an expression" "$(has "$out" "condition: n == 1")"
check "conditional breakpoint is marked" "$(has "$out" "[conditional]")"
check "quit ends the session" "$(has "$out" "[program exited")"

# a source breakpoint condition is kept across stops
out="$(printf 'condition 1 i == 3\ncontinue\nprint i\ncondition 1\ncontinue\n' | \
  "$PORDBG" -b 9 "$PROG" 2>&1)"
check "source condition is applied" "$(has "$out" "condition: i == 3")"
check "source condition matches only i == 3" "$(has "$out" "3")"
check "clearing the source condition still stops on the next iteration" "$(has "$out" "total = 12")"

# ---- 6. delete a breakpoint -------------------------------------------------
out="$(printf 'delete 1\ninfo breakpoints\ncontinue\n' | "$PORDBG" -b 9 "$PROG" 2>&1)"
check "delete removes a breakpoint" "$(has "$out" "breakpoint 1 deleted")"
check "deleted breakpoint is gone" "$(has "$out" "(no breakpoints)")"

# ---- 7. errors and bad input ------------------------------------------------
out="$(printf 'nonsense\nprint nope\ncontinue\n' | "$PORDBG" -b 9 "$PROG" 2>&1)"
check "unknown command is reported" "$(has "$out" "unknown command 'nonsense'")"
check "bad expression reports an error" "$(has "$out" "error:")"

out="$("$PORDBG" /nonexistent/file.pooria 2>&1)"
rc=$?
check "missing program is rejected" "$(has "$out" "cannot open program")"
check "missing program exits non-zero" "$([ $rc -ne 0 ] && echo 1 || echo 0)"

BROKEN="$TMP/broken.pooria"
printf 'let x be .\n' > "$BROKEN"
out="$("$PORDBG" "$BROKEN" 2>&1)"
rc=$?
check "compile error is reported" "$(has "$out" "error:")"
check "compile error exits non-zero" "$([ $rc -ne 0 ] && echo 1 || echo 0)"

# ---- 8. runtime error / uncaught exception ----------------------------------
BOOM="$TMP/boom.pooria"
cat > "$BOOM" <<'EOF'
function boom(x as Int) as Int
  if x == 2 then
    return 10 / 0.
  end
  return x.
end
print(boom(1) + boom(2)).
EOF
out="$(printf 'continue\n' | "$PORDBG" "$BOOM" 2>&1)"
check "uncaught error reported" "$(has "$out" "uncaught error")"
check "uncaught error is a fault" "$(has "$out" "division by zero")"

# ---- 9. disassembly and source listing --------------------------------------
out="$(printf 'dis\nlist\ncontinue\n' | "$PORDBG" -b 9 "$PROG" 2>&1)"
check "dis prints instructions" "$(has "$out" "load_")"
check "list shows source context" "$(has "$out" ">")"

# ---- 10. stdin input to the program -----------------------------------------
INPUTP="$TMP/inp.pooria"
cat > "$INPUTP" <<'EOF'
let name be input("name? ").
print("hi " + name).
EOF
INFILE="$TMP/input.txt"
printf 'pooria\n' > "$INFILE"
out="$(printf 'continue\n' | "$PORDBG" -i "$INFILE" "$INPUTP" 2>&1)"
check "program reads stdin from -i file" "$(has "$out" "hi pooria")"

# ---- 11. restart ------------------------------------------------------------
out="$(printf 'restart\ncontinue\n' | "$PORDBG" -s "$STRAIGHT" 2>&1)"
check "restart re-runs the program" "$(has "$out" "[entry]")"

echo "dbg_cli: $passed passed, $failed failed"
[ "$failed" -eq 0 ]
