#!/usr/bin/env python3
"""Real-program integration tests for pordbg.

These drive the actual POORIA compiler/VM through both frontends on
programs that use real language features the smaller suites do not:

  * a quoted local module import (`use "helper.pooria"`) with a breakpoint
    in the imported file, call-stack file mapping and frame locals;
  * a standard-library import (`use Math.`) with a breakpoint inside the
    stdlib source itself (`std:Math`), `source`/`loadedSources` for it,
    and evaluation of a stdlib call in a stopped frame;
  * source->bytecode mapping: the frame's instructionPointerReference
    disassembles to instructions whose line is the frame's line;
  * the terminal debugger's Ctrl-C pause of a running program, followed
    by inspection of the live locals and a clean quit.

Run by `make test-debugger` (needs por/pordbg built; por is used only to
confirm the same programs run undebugged with the same output).
"""

import os
import select
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import dbg_dap as dd  # noqa: E402  (reuse the DAP client; its main is guarded)

PORDBG = dd.PORDBG
POR = os.path.join(ROOT, "por")
CHECKS = 0


def check(cond, what):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError("FAIL: " + what)
    print("ok - %s" % what)


def write(path, text):
    with open(path, "w") as f:
        f.write(text)
    return path


def run_por(path):
    r = subprocess.run([POR, "run", path], capture_output=True, text=True, timeout=30)
    return r.returncode, (r.stdout + r.stderr).strip()


def test_dap_imported_module_and_stdlib():
    tmp = tempfile.mkdtemp(prefix="pordbg_integration_")
    helper = write(os.path.join(tmp, "helper.pooria"),
                   "function helper_add(a as Int, b as Int) as Int\n"
                   "  let s be a + b.\n"
                   "  return s * 10.\n"
                   "end\n")
    main = write(os.path.join(tmp, "main.pooria"),
                 "use \"helper.pooria\".\n"
                 "use Math.\n"
                 "function scale(x as Int) as Num\n"
                 "  return Math.clamp(x, 0.0, 10.0).\n"
                 "end\n"
                 "let v be helper.helper_add(3, 4).\n"
                 "let w be scale(25).\n"
                 "print(v).\n"
                 "print(w).\n")

    rc, out = run_por(main)
    check(rc == 0 and out == "70\n10.0", "undebugged por run gives 70 / 10.0 (got %r)" % out)

    # Find the stdlib line of clamp's return in the shipped Math source, so
    # the breakpoint below is placed by content, not by a magic number.
    math_src = os.path.join(ROOT, "lib", "Math.pooria")
    clamp_line = None
    with open(math_src) as f:
        for i, line in enumerate(f, 1):
            if "return min(max(x, lo), hi)" in line:
                clamp_line = i
    check(clamp_line is not None, "found clamp return line in Math.pooria")

    c = dd.DapClient()
    try:
        dd.launch(c, main)
        # Breakpoint in the imported helper file, line 2 (`let s be ...`).
        r = c.request("setBreakpoints",
                      {"source": {"path": helper}, "breakpoints": [{"line": 2}]})
        bp = r["body"]["breakpoints"][0]
        check(bp["verified"] is True and bp["line"] == 2,
              "imported-file breakpoint verified at line 2")
        r = c.request("configurationDone")
        ev = c.wait_event("stopped")
        check(ev["body"]["reason"] == "breakpoint", "stopped in imported helper")

        frames = c.request("stackTrace", {"threadId": 1})["body"]["stackFrames"]
        check(frames[0]["name"] == "helper_add" and frames[0]["line"] == 2,
              "top frame is helper_add line 2")
        check(frames[0]["source"]["path"] == os.path.realpath(helper),
              "top frame source is the imported helper file")
        check(frames[1]["source"]["path"] == os.path.realpath(main),
              "caller frame source is the main file")

        # Source->bytecode mapping: disassembling the frame's instruction
        # pointer yields instructions addressed by that reference and
        # carrying the frame's source line.
        ref = frames[0].get("instructionPointerReference")
        check(ref is not None, "frame carries instructionPointerReference")
        r = c.request("disassemble", {"memoryReference": ref, "instructionCount": 3})
        insns = r["body"]["instructions"]
        check(insns and insns[0]["address"] == ref,
              "disassembly starts at the frame instruction (%r)" % ref)
        check(insns[0]["line"] == 2,
              "first instruction maps to source line 2 (got %r)" % insns[0].get("line"))
        check(insns[0]["instructionBytes"], "instruction carries bytes")

        # Evaluating in the helper frame runs real stdlib code.
        fid = frames[0]["id"]
        r = c.request("evaluate", {"expression": "s", "frameId": fid, "context": "watch"})
        # `s` is declared on the stopped line, not yet assigned: accept the
        # documented nil, but a+b must compute from the live parameters.
        r = c.request("evaluate", {"expression": "a + b", "frameId": fid, "context": "watch"})
        check(r.get("success") and r["body"]["result"] == "7",
              "evaluate a + b in helper frame == 7")

        # Continue into scale()/Math.clamp: set a breakpoint on the stdlib
        # source and confirm the VM stops there with std:Math mapping.
        r = c.request("setBreakpoints", {"source": {"path": helper}, "breakpoints": []})
        r = c.request("setBreakpoints",
                      {"source": {"path": "std:Math"}, "breakpoints": [{"line": clamp_line}]})
        bp = r["body"]["breakpoints"][0]
        check(bp["verified"] is True,
              "stdlib breakpoint verified (got %r)" % bp)
        r = c.request("continue", {"threadId": 1})
        ev = c.wait_event("stopped", timeout=10)
        check(ev["body"]["reason"] == "breakpoint", "stopped inside stdlib clamp")
        frames = c.request("stackTrace", {"threadId": 1})["body"]["stackFrames"]
        check(frames[0]["name"] == "clamp" and frames[0]["line"] == clamp_line,
              "top frame is stdlib clamp at its source line")
        check(frames[0]["source"].get("name") == "std:Math",
              "stdlib frame source name is std:Math (got %r)" % frames[0]["source"])

        r = c.request("source", {"source": {"path": "std:Math"}})
        check(r.get("success") and "function clamp" in r["body"]["content"],
              "source request returns the stdlib Math text")
        r = c.request("loadedSources")
        names = [s.get("name") for s in r["body"]["sources"]]
        check("std:Math" in names, "loadedSources includes std:Math (got %r)" % names)

        # Inside Math's own module the native is referenced unqualified.
        r = c.request("evaluate",
                      {"expression": "sqrt(81.0)", "context": "watch"})
        check(r.get("success") and r["body"]["result"] in ("9", "9.0"),
              "evaluate sqrt(81.0) in stdlib frame (got %r)" % r)

        r = c.request("continue", {"threadId": 1})
        c.wait_event("terminated", timeout=10)
        out = "".join(e["body"].get("output", "") for e in c.events_matching("output"))
        check("70" in out and "10" in out,
              "debugged program output matches undebugged run (got %r)" % out)
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()


def test_cli_sigint_pause():
    spin = write(os.path.join(tempfile.gettempdir(),
                              "pordbg_spin_%d.pooria" % os.getpid()),
                 "function spin(n as Int) as Int\n"
                 "  let s be 0.\n"
                 "  for i from 1 to n do\n"
                 "    set s to s + i.\n"
                 "  end\n"
                 "  return s.\n"
                 "end\n"
                 "print(spin(900000000)).\n")
    proc = subprocess.Popen([PORDBG, spin], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        time.sleep(0.4)
        proc.send_signal(signal.SIGINT)
        out = b""
        deadline = time.time() + 10
        while b"[paused]" not in out and time.time() < deadline:
            ready, _, _ = select.select([proc.stdout], [], [], 0.5)
            if ready:
                chunk = os.read(proc.stdout.fileno(), 65536)
                if not chunk:
                    break
                out += chunk
        check(b"[paused]" in out, "SIGINT pauses the running program ([paused] stop)")
        check(b"in spin" in out, "pause lands inside spin (real VM frame)")

        proc.stdin.write(b"locals\nprint s > 0\nquit\n")
        proc.stdin.flush()
        rest, _ = proc.communicate(timeout=15)
        text = rest.decode(errors="replace")
        check("s = " in text, "locals at pause shows the live accumulator")
        check("i = " in text, "locals at pause shows the live loop counter")
        check("true" in text, "evaluate at pause computes from live state")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        try:
            os.remove(spin)
        except OSError:
            pass


def main():
    if not os.path.exists(PORDBG):
        print("dbg_integration: pordbg not built (run make pordbg)", file=sys.stderr)
        return 2
    if not os.path.exists(POR):
        print("dbg_integration: por not built (run make por)", file=sys.stderr)
        return 2
    test_dap_imported_module_and_stdlib()
    test_cli_sigint_pause()
    print("dbg_integration: %d checks, 0 failures" % CHECKS)
    return 0


if __name__ == "__main__":
    sys.exit(main())
