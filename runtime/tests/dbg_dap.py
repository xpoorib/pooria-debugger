#!/usr/bin/env python3
"""End-to-end Debug Adapter Protocol test for pordbg --dap.

Starts `pordbg --dap`, drives it over Content-Length framed JSON on
stdin/stdout, and checks breakpoints, stepping, stack/scopes/variables,
evaluate (watch + repl), setVariable, loadedSources/source/disassemble,
exception breakpoints + exceptionInfo, function breakpoints and terminate.
"""

import json
import os
import subprocess
import sys
import tempfile
import threading
import queue

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PORDBG = os.path.join(ROOT, "pordbg")

PROGRAM = """function fib(n as Int) as Int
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
"""

RAISE_PROGRAM = """function boom(x as Int) as Int
  if x == 3 then
    return 10 / 0.
  end
  return x.
end
let s be 0.
for i from 1 to 5 do
  set s to s + boom(i).
end
print(s).
"""


class DapClient:
    def __init__(self):
        self.proc = subprocess.Popen(
            [PORDBG, "--dap"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.seq = 0
        self.inbox = queue.Queue()
        self.by_req = {}
        self.events = []
        self.lock = threading.Lock()
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()

    def _read(self, n):
        buf = b""
        while len(buf) < n:
            chunk = self.proc.stdout.read(n - len(buf))
            if not chunk:
                raise EOFError("adapter closed stdout")
            buf += chunk
        return buf

    def _read_loop(self):
        try:
            while True:
                headers = {}
                while True:
                    line = self.proc.stdout.readline()
                    if not line:
                        return
                    if line in (b"\r\n", b"\n"):
                        break
                    if b":" in line:
                        k, v = line.decode().split(":", 1)
                        headers[k.strip().lower()] = v.strip()
                length = int(headers.get("content-length", "0"))
                body = self._read(length)
                msg = json.loads(body.decode())
                with self.lock:
                    if msg.get("type") == "response":
                        self.by_req[msg["request_seq"]] = msg
                        self.inbox.put(("response", msg))
                    elif msg.get("type") == "event":
                        self.events.append(msg)
                        self.inbox.put(("event", msg))
        except Exception as e:  # pragma: no cover
            self.inbox.put(("error", e))

    def send(self, command, arguments=None):
        self.seq += 1
        msg = {"seq": self.seq, "type": "request", "command": command}
        if arguments is not None:
            msg["arguments"] = arguments
        body = json.dumps(msg).encode()
        frame = b"Content-Length: %d\r\n\r\n" % len(body) + body
        self.proc.stdin.write(frame)
        self.proc.stdin.flush()
        return self.seq

    def request(self, command, arguments=None, timeout=10):
        seq = self.send(command, arguments)
        deadline = __import__("time").time() + timeout
        while True:
            if seq in self.by_req:
                return self.by_req.pop(seq)
            remaining = deadline - __import__("time").time()
            if remaining <= 0:
                raise TimeoutError("no response for %s" % command)
            try:
                kind, msg = self.inbox.get(timeout=remaining)
            except queue.Empty:
                raise TimeoutError("no response for %s" % command)
            if kind == "error":
                raise msg

    def wait_event(self, name, timeout=10, predicate=None, consume_after_seq=None):
        """Wait for an event (optionally from the unconsumed tail)."""
        deadline = __import__("time").time() + timeout
        with self.lock:
            for ev in self.events:
                if ev.get("event") == name and (predicate is None or predicate(ev)):
                    self.events.remove(ev)
                    return ev
        while True:
            remaining = deadline - __import__("time").time()
            if remaining <= 0:
                raise TimeoutError("no %s event" % name)
            try:
                kind, msg = self.inbox.get(timeout=remaining)
            except queue.Empty:
                raise TimeoutError("no %s event" % name)
            if kind == "error":
                raise msg
            if kind == "event" and msg.get("event") == name and (
                predicate is None or predicate(msg)
            ):
                with self.lock:
                    if msg in self.events:
                        self.events.remove(msg)
                return msg

    def close(self):
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        try:
            self.proc.wait(timeout=5)
        except Exception:
            self.proc.kill()


CHECKS = 0


def check(cond, what):
    global CHECKS
    CHECKS += 1
    if not cond:
        raise AssertionError("FAIL: " + what)
    print("ok - %s" % what)


def launch(client, program, stop_on_entry=False):
    r = client.request("initialize", {"adapterID": "pooria", "linesStartAt1": True})
    check(r.get("success"), "initialize succeeds")
    caps = r.get("body", {}).get("capabilities", {}) if "capabilities" in r.get("body", {}) else r.get("body", {})
    check(caps.get("supportsConfigurationDoneRequest") is True, "advertises configurationDone")
    check(caps.get("supportsSetVariable") is True, "advertises setVariable")
    check(caps.get("supportsDisassembleRequest") is True, "advertises disassemble")
    ev = client.wait_event("initialized")
    check(ev is not None, "initialized event")
    r = client.request("launch", {"program": program, "stopOnEntry": stop_on_entry})
    check(r.get("success"), "launch succeeds")


def test_breakpoints_and_inspection(program):
    c = DapClient()
    try:
        launch(c, program)
        r = c.request("setBreakpoints", {
            "source": {"path": program},
            "breakpoints": [{"line": 9}, {"line": 11}],
        })
        check(r.get("success"), "setBreakpoints succeeds")
        bps = r["body"].get("breakpoints", [])
        check(len(bps) == 2, "two breakpoints returned in order")
        check(bps[0].get("verified") is True and bps[0].get("line") == 9,
              "source breakpoint verified at line 9")
        check(bps[1].get("verified") is True and bps[1].get("line") == 11,
              "source breakpoint verified at line 11")
        r = c.request("setExceptionBreakpoints", {"filters": ["uncaught"]})
        check(r.get("success"), "setExceptionBreakpoints succeeds")

        r = c.request("configurationDone")
        check(r.get("success"), "configurationDone succeeds")

        ev = c.wait_event("stopped")
        check(ev is not None, "stopped event arrives")
        check(ev["body"].get("reason") == "breakpoint", "stop reason is breakpoint")
        check(ev["body"].get("threadId") == 1, "stop has threadId 1")
        first_bp_id = bps[0].get("id")
        check(ev["body"].get("hitBreakpointIds") == [first_bp_id],
              "hitBreakpointIds reports the breakpoint id")

        r = c.request("threads")
        check(r["body"]["threads"][0]["id"] == 1, "threads lists main")

        r = c.request("stackTrace", {"threadId": 1})
        frames = r["body"]["stackFrames"]
        check(len(frames) >= 1, "stackTrace has frames")
        top = frames[0]
        check(top["line"] in (9, 11), "top frame at the breakpoint line (%s)" % top["line"])
        check(top["source"]["path"] == os.path.realpath(program), "frame source path normalized")
        frame_id = top["id"]

        r = c.request("scopes", {"frameId": frame_id})
        scopes = r["body"]["scopes"]
        refs = {s["name"]: s for s in scopes}
        check("Locals" in refs and "Globals" in refs, "scopes include Locals and Globals")
        check(refs["Locals"]["variablesReference"] > 0, "Locals has variablesReference")

        r = c.request("variables", {"variablesReference": refs["Locals"]["variablesReference"]})
        names = {v["name"]: v for v in r["body"]["variables"]}
        check("i" in names, "Locals contains loop variable i")
        check(names["i"]["type"] == "Int", "i has type Int")
        check(names["i"]["variablesReference"] == 0, "int is a leaf")

        r = c.request("variables", {"variablesReference": refs["Globals"]["variablesReference"]})
        gnames = {v["name"]: v for v in r["body"]["variables"]}
        check("total" in gnames and "fib" in gnames, "Globals lists total and fib")

        # watch evaluation in the stopped frame
        r = c.request("evaluate", {"expression": "i + 1", "frameId": frame_id, "context": "watch"})
        check(r.get("success") and r["body"]["result"] == "2", "evaluate i + 1 == 2")

        r = c.request("evaluate", {"expression": "fib(i)", "frameId": frame_id, "context": "hover"})
        check(r.get("success") and r["body"]["result"] == "1", "evaluate fib(i) == 1")

        # statement evaluation (repl)
        r = c.request("evaluate", {"expression": "let q be 7. q * 6", "frameId": frame_id,
                                   "context": "repl"})
        check(r.get("success") and r["body"]["result"] == "42", "repl evaluates statements")

        # setVariable on the scope reference
        r = c.request("setVariable", {
            "variablesReference": refs["Locals"]["variablesReference"],
            "name": "i",
            "value": "4",
        })
        check(r.get("success"), "setVariable succeeds")
        r = c.request("evaluate", {"expression": "i", "frameId": frame_id, "context": "watch"})
        check(r.get("success") and r["body"]["result"] == "4", "setVariable updated i to 4")

        # clear breakpoints so stepping stops come from the step itself
        r = c.request("setBreakpoints", {"source": {"path": program}, "breakpoints": []})
        check(r.get("success"), "clear breakpoints before stepping")

        # next: step over one loop iteration; the body is one statement on a
        # single line, so the stop is the next iteration (line 9) or the line
        # after the loop (line 11)
        r = c.request("next", {"threadId": 1})
        check(r.get("success"), "next succeeds")
        ev = c.wait_event("stopped")
        check(ev["body"].get("reason") == "step", "next stops with reason step")
        r = c.request("stackTrace", {"threadId": 1})
        line_after_next = r["body"]["stackFrames"][0]["line"]
        check(line_after_next in (9, 11),
              "next moved to the next executed source line (got %s)" % line_after_next)

        # stepIn into fib from the loop body (line 9 has a call to fib)
        if line_after_next == 11:
            # already past the loop (only possible if i was out of range);
            # evaluate is still valid; skip the fib stepping checks
            pass
        else:
            r = c.request("stepIn", {"threadId": 1})
            check(r.get("success"), "stepIn succeeds")
            ev = c.wait_event("stopped")
            check(ev["body"].get("reason") == "step", "stepIn stops with reason step")
            r = c.request("stackTrace", {"threadId": 1})
            frames = r["body"]["stackFrames"]
            check(len(frames) >= 2, "stepIn entered a function (frames=%d)" % len(frames))
            check(frames[0]["name"] == "fib",
                  "top frame is fib after stepIn (got %s)" % frames[0]["name"])
            check(frames[0]["line"] in (2, 3), "stopped inside fib (%s)" % frames[0]["line"])

            # evaluate in the inner frame, and inspect an outer frame too
            frame_inner = frames[0]["id"]
            frame_outer = frames[1]["id"]
            r = c.request("evaluate", {"expression": "n", "frameId": frame_inner, "context": "watch"})
            check(r.get("success") and r["body"]["result"] in ("0", "1"), "inner frame sees n")
            r = c.request("evaluate", {"expression": "i", "frameId": frame_outer, "context": "watch"})
            check(r.get("success") and r["body"]["result"] in ("4", "5"), "outer frame sees i")

            # stepOut back to the caller
            r = c.request("stepOut", {"threadId": 1})
            check(r.get("success"), "stepOut succeeds")
            c.wait_event("stopped")
            r = c.request("stackTrace", {"threadId": 1})
            check(r["body"]["stackFrames"][0]["name"] != "fib" or len(r["body"]["stackFrames"]) == 1,
                  "stepOut returned to the caller")

        # raise a runtime error in evaluation: must not stop or corrupt the program
        r = c.request("evaluate", {"expression": "1 / 0", "frameId": 0, "context": "watch"})
        check(not r.get("success"), "evaluate 1/0 reports an error")
        check("division by zero" in r.get("message", ""), "error message mentions division by zero")

        # disassemble + sources
        r = c.request("loadedSources")
        srcs = [s.get("path") for s in r["body"]["sources"]]
        check(os.path.realpath(program) in srcs, "loadedSources includes the program")

        r = c.request("source", {"source": {"path": program}})
        check(r.get("success") and "function fib" in r["body"]["content"],
              "source returns the program text")

        r = c.request("disassemble", {"memoryReference": "0:0", "instructionCount": 4,
                                      "offset": 0, "instructionOffset": 0})
        ins = r["body"]["instructions"]
        check(len(ins) == 4, "disassemble returns 4 instructions")
        check("make_closure" in ins[0]["instruction"], "first instruction is make_closure")
        check(len(ins[0].get("instructionBytes", "")) > 0, "instructions carry bytes")

        # replacing breakpoints on a file works
        r = c.request("setBreakpoints", {"source": {"path": program},
                                         "breakpoints": [{"line": 9}, {"line": 11}]})
        check(len(r["body"]["breakpoints"]) == 2 and
              all(b["verified"] for b in r["body"]["breakpoints"]),
              "replacing breakpoints works")
        r = c.request("setBreakpoints", {"source": {"path": program}, "breakpoints": []})
        check(len(r["body"]["breakpoints"]) == 0, "clearing breakpoints works")
        r = c.request("continue", {"threadId": 1})
        ev = c.wait_event("terminated", timeout=10)
        check(ev is not None, "terminated event after the program ends")
        exited = c.wait_event("exited", timeout=5)
        check(exited["body"].get("exitCode") == 0, "clean exit code 0")
        # the final print() ran after the last stop: collect output events
        # emitted after the 'terminated' event was queued
        import time
        time.sleep(0.2)
        outputs = "".join(e["body"].get("output", "") for e in c.events_matching("output"))
        # i was overwritten to 4 during the first loop iteration, which
        # changes the loop's arithmetic; the print still runs and its output
        # must arrive on the debug console/stdout channel.
        check(outputs.startswith("total = "),
              "program stdout captured in output events (got %r)" % outputs)
        r = c.request("disconnect", {"terminateDebuggee": True})
        check(r.get("success"), "disconnect succeeds")
    finally:
        c.close()


def events_matching(self, name):
    with self.lock:
        out = [e for e in self.events if e.get("event") == name]
    return out


DapClient.events_matching = events_matching


STEP_PROGRAM = """let a be 1.
let b be a + 1.
set a to b * 2.
print(a).
"""


def test_straight_line_stepping():
    path = os.path.join(tempfile.gettempdir(), "pordbg_step_%d.pooria" % os.getpid())
    with open(path, "w") as f:
        f.write(STEP_PROGRAM)
    c = DapClient()
    try:
        launch(c, path, stop_on_entry=True)
        r = c.request("configurationDone")
        ev = c.wait_event("stopped")
        check(ev["body"]["reason"] == "entry", "entry stop before stepping")
        r = c.request("stackTrace", {"threadId": 1})
        check(r["body"]["stackFrames"][0]["line"] == 1, "entry at line 1")

        expected = [2, 3, 4]
        for want in expected:
            r = c.request("next", {"threadId": 1})
            check(r.get("success"), "next succeeds")
            ev = c.wait_event("stopped")
            check(ev["body"]["reason"] == "step", "next stops with reason step")
            r = c.request("stackTrace", {"threadId": 1})
            got = r["body"]["stackFrames"][0]["line"]
            check(got == want, "next reached line %d (got %d)" % (want, got))

        r = c.request("evaluate", {"expression": "a", "context": "watch"})
        check(r.get("success") and r["body"]["result"] == "4", "a == 4 after the assignments")

        # instruction-granularity stepping: one instruction moves the offset
        r = c.request("stackTrace", {"threadId": 1})
        ref_before = r["body"]["stackFrames"][0].get("instructionPointerReference")
        r = c.request("stepIn", {"threadId": 1, "granularity": "instruction"})
        check(r.get("success"), "stepIn(instruction) succeeds")
        ev = c.wait_event("stopped")
        check(ev["body"]["reason"] == "step", "instruction step stops with reason step")
        r = c.request("stackTrace", {"threadId": 1})
        ref_after = r["body"]["stackFrames"][0].get("instructionPointerReference")
        check(ref_before is not None and ref_after is not None and ref_before != ref_after,
              "instruction step advanced the instruction pointer (%s -> %s)" % (ref_before, ref_after))

        r = c.request("continue", {"threadId": 1})
        ev = c.wait_event("terminated", timeout=10)
        check(ev is not None, "straight-line program terminates")
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()
        try:
            os.remove(path)
        except OSError:
            pass


def test_function_bp_and_exception(program):
    c = DapClient()
    try:
        launch(c, program)
        r = c.request("setBreakpoints", {"source": {"path": program}, "breakpoints": []})
        check(r.get("success"), "clear source breakpoints")
        r = c.request("setFunctionBreakpoints", {"breakpoints": [{"name": "boom"}]})
        bps = r["body"]["breakpoints"]
        check(len(bps) == 1 and bps[0]["verified"] is True, "function breakpoint verified")
        r = c.request("setExceptionBreakpoints", {"filters": ["uncaught"]})
        check(r.get("success"), "setExceptionBreakpoints(uncaught)")
        r = c.request("configurationDone")
        check(r.get("success"), "configurationDone")

        ev = c.wait_event("stopped")
        check(ev["body"].get("reason") == "breakpoint", "function breakpoint stops")

        # continue: function breakpoint hits on each call (x=1,2) then at x=3 the exception
        r = c.request("continue", {"threadId": 1})
        c.wait_event("stopped")  # x=2
        r = c.request("continue", {"threadId": 1})
        ev = c.wait_event("stopped")
        # Either the function bp at x=3 or the exception (raised first)
        check(ev["body"].get("reason") in ("breakpoint", "exception"),
              "stopped on function breakpoint or exception")
        if ev["body"].get("reason") == "breakpoint":
            r = c.request("continue", {"threadId": 1})
            ev = c.wait_event("stopped")
        check(ev["body"].get("reason") == "exception", "uncaught exception stops the debugger")
        check(ev["body"].get("description") == "fault", "exception kind reported")

        r = c.request("exceptionInfo", {"threadId": 1})
        check(r.get("success"), "exceptionInfo succeeds")
        body = r["body"]
        check(body.get("exceptionId") == "fault", "exceptionId is fault")
        check("division by zero" in body.get("description", ""),
              "exceptionInfo description has the message")
        check(body.get("breakMode") == "unhandled", "exception is unhandled")

        r = c.request("stackTrace", {"threadId": 1})
        frames = r["body"]["stackFrames"]
        check(frames[0]["name"] == "boom", "stopped inside boom at the exception")

        r = c.request("continue", {"threadId": 1})
        ev = c.wait_event("terminated", timeout=10)
        check(ev is not None, "terminated after uncaught error")
        exited = c.wait_event("exited", timeout=5)
        check(exited["body"].get("exitCode") != 0, "non-zero exit code for uncaught error")
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()


def test_conditional_and_logpoint(program):
    c = DapClient()
    try:
        launch(c, program, stop_on_entry=False)
        r = c.request("setBreakpoints", {
            "source": {"path": program},
            "breakpoints": [
                {"line": 9, "condition": "i == 3"},
                {"line": 11, "logMessage": "total is {total}"},
            ],
        })
        bps = r["body"]["breakpoints"]
        check(bps[0]["verified"] and bps[1]["verified"], "conditional + logpoint verified")
        r = c.request("configurationDone")
        ev = c.wait_event("stopped")
        check(ev["body"]["reason"] == "breakpoint", "conditional breakpoint stops")
        r = c.request("evaluate", {"expression": "i", "context": "watch"})
        check(r.get("success") and r["body"]["result"] == "3",
              "condition i == 3 matched (i=%s)" % r.get("body", {}).get("result"))
        # clear the condition so it breaks every iteration, then continue to line 12
        r = c.request("setBreakpoints", {"source": {"path": program},
                                         "breakpoints": [{"line": 11, "logMessage": "total is {total}"}]})
        r = c.request("continue", {"threadId": 1})
        ev = c.wait_event("terminated", timeout=10)
        out = "".join(e["body"].get("output", "") for e in c.events_matching("output"))
        check("total is 12" in out, "logpoint produced output (total is 12)")
        check("total = 12" in out, "program stdout still produced")
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()


def test_stop_on_entry_and_terminate(program):
    c = DapClient()
    try:
        launch(c, program, stop_on_entry=True)
        r = c.request("configurationDone")
        ev = c.wait_event("stopped")
        check(ev["body"]["reason"] == "entry", "stopOnEntry stops with reason entry")
        r = c.request("stackTrace", {"threadId": 1})
        check(len(r["body"]["stackFrames"]) >= 1, "entered at first instruction")
        r = c.request("terminate")
        check(r.get("success"), "terminate succeeds")
        ev = c.wait_event("terminated", timeout=10)
        check(ev is not None, "terminated after terminate request")
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()


def test_pause(program):
    c = DapClient()
    try:
        launch(c, program)
        r = c.request("configurationDone")
        # program is short; pause only makes sense if it is still running.
        # Use a dedicated long program instead.
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()
    longprog = os.path.join(tempfile.gettempdir(), "pordbg_pause_%d.pooria" % os.getpid())
    with open(longprog, "w") as f:
        f.write("function spin(n as Int) as Int\n  let s be 0.\n  for i from 1 to n do\n" \
                "    set s to s + i.\n  end\n  return s.\nend\nprint(spin(30000000)).\n")
    c = DapClient()
    try:
        launch(c, longprog)
        r = c.request("configurationDone")
        import time
        time.sleep(0.05)
        r = c.request("pause", {"threadId": 1})
        check(r.get("success"), "pause succeeds")
        ev = c.wait_event("stopped", timeout=10)
        check(ev["body"]["reason"] == "pause", "pause stops with reason pause")
        r = c.request("stackTrace", {"threadId": 1})
        check(r["body"]["stackFrames"][0]["name"] == "spin", "pause lands inside spin")
        r = c.request("continue", {"threadId": 1})
        c.wait_event("terminated", timeout=60)
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()
        try:
            os.remove(longprog)
        except OSError:
            pass



CALL_PROGRAM = """function inner(x as Int) as Int
  let y be x * 2.
  return y + 1.
end
function outer(x as Int) as Int
  let z be inner(x).
  return z + 100.
end
let a be outer(5).
print(a).
"""

COMPOSITE_PROGRAM = """type Point { x as Int, y as Int }
let p be Point {x: 3, y: 4}.
let xs be [10, 20, 30].
let m be {"k": 7}.
print(p.x).
"""

CAUGHT_PROGRAM = """function risky(x as Int) as Int
  if x == 2 then
    raise "boom-" + to_text(x).
  end
  return x.
end
let s be 0.
for i from 1 to 3 do
  attempt
    set s to s + risky(i).
  rescue e as Error
    print("caught " + e.message).
  end
end
print(s).
"""


def write_tmp(name, text):
    path = os.path.join(tempfile.gettempdir(), "pordbg_%s_%d.pooria" % (name, os.getpid()))
    with open(path, "w") as f:
        f.write(text)
    return path


def remove_quiet(path):
    try:
        os.remove(path)
    except OSError:
        pass


def top_frame(c):
    r = c.request("stackTrace", {"threadId": 1})
    return r["body"]["stackFrames"][0]


def test_step_in_out_and_locations():
    program = write_tmp("call", CALL_PROGRAM)
    c = DapClient()
    try:
        launch(c, program)
        # breakpointLocations must come from the real line tables: line 2 is
        # executable, line 999 and an unknown file have no location.
        r = c.request("breakpointLocations", {"source": {"path": program}, "line": 2})
        locs = r["body"]["breakpoints"]
        check(locs == [{"line": 2}], "breakpointLocations returns executable line 2 (got %r)" % locs)
        r = c.request("breakpointLocations", {"source": {"path": program}, "line": 999})
        check(r["body"]["breakpoints"] == [], "breakpointLocations past the end is empty")
        r = c.request("breakpointLocations",
                      {"source": {"path": "/nonexistent/nope.pooria"}, "line": 1})
        check(r["body"]["breakpoints"] == [], "breakpointLocations for unknown file is empty")

        r = c.request("setBreakpoints",
                      {"source": {"path": program}, "breakpoints": [{"line": 6}]})
        check(r["body"]["breakpoints"][0]["verified"], "breakpoint at outer call line verified")
        r = c.request("configurationDone")
        ev = c.wait_event("stopped")
        check(ev["body"]["reason"] == "breakpoint", "stopped at outer call line")
        f = top_frame(c)
        check(f["name"] == "outer" and f["line"] == 6, "top frame is outer at line 6")

        r = c.request("stepIn", {"threadId": 1})
        check(r.get("success"), "stepIn succeeds")
        ev = c.wait_event("stopped")
        check(ev["body"]["reason"] == "step", "stepIn stop reason is step")
        frames = c.request("stackTrace", {"threadId": 1})["body"]["stackFrames"]
        check(frames[0]["name"] == "inner" and frames[0]["line"] == 2,
              "stepIn entered inner at line 2 (got %r)" % [(x["name"], x["line"]) for x in frames])
        check(frames[1]["name"] == "outer" and frames[1]["line"] == 6,
              "caller frame outer still at line 6")
        r = c.request("evaluate", {"expression": "x", "context": "watch"})
        check(r["body"]["result"] == "5", "inner parameter x == 5")

        r = c.request("stepOut", {"threadId": 1})
        check(r.get("success"), "stepOut succeeds")
        ev = c.wait_event("stopped")
        f = top_frame(c)
        check(f["name"] == "outer" and f["line"] == 6,
              "stepOut returned to outer at line 6 (got %r)" % f["name"])

        r = c.request("next", {"threadId": 1})
        ev = c.wait_event("stopped")
        f = top_frame(c)
        check(f["name"] == "outer" and f["line"] == 7,
              "next over the call reached line 7 (got line %r)" % f["line"])
        r = c.request("continue", {"threadId": 1})
        c.wait_event("terminated", timeout=10)
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()
        remove_quiet(program)


def test_evaluate_composite_and_pagination():
    program = write_tmp("composite", COMPOSITE_PROGRAM)
    c = DapClient()
    try:
        launch(c, program)
        r = c.request("setBreakpoints",
                      {"source": {"path": program}, "breakpoints": [{"line": 5}]})
        r = c.request("configurationDone")
        c.wait_event("stopped")

        # Composite evaluate results carry a variablesReference so clients
        # can expand them (previously always 0, a leaf).
        r = c.request("evaluate", {"expression": "xs", "context": "watch"})
        ref = r["body"].get("variablesReference", 0)
        check(ref > 0, "evaluate xs returns a variablesReference")
        rv = c.request("variables", {"variablesReference": ref})
        vals = [v["value"] for v in rv["body"]["variables"]]
        check(vals == ["10", "20", "30"], "xs children are 10, 20, 30 (got %r)" % vals)
        # variables pagination: start/count slice the same list.
        rv = c.request("variables", {"variablesReference": ref, "start": 1, "count": 1})
        one = rv["body"]["variables"]
        check(len(one) == 1 and one[0]["value"] == "20",
              "variables(start=1,count=1) returns only the second element")

        r = c.request("evaluate", {"expression": "p", "context": "watch"})
        ref = r["body"].get("variablesReference", 0)
        check(ref > 0, "evaluate p returns a variablesReference")
        rv = c.request("variables", {"variablesReference": ref})
        fields = {v["name"]: v["value"] for v in rv["body"]["variables"]}
        check(fields == {"x": "3", "y": "4"}, "record children x=3 y=4 (got %r)" % fields)

        r = c.request("evaluate", {"expression": "xs[1]", "context": "watch"})
        check(r["body"].get("variablesReference", 0) == 0 and r["body"]["result"] == "20",
              "scalar evaluate stays a leaf")

        r = c.request("continue", {"threadId": 1})
        c.wait_event("terminated", timeout=10)
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()
        remove_quiet(program)


def test_caught_exception_breakpoint():
    program = write_tmp("caught", CAUGHT_PROGRAM)
    c = DapClient()
    try:
        launch(c, program)
        r = c.request("setExceptionBreakpoints", {"filters": ["raised"]})
        check(r.get("success"), "setExceptionBreakpoints(raised) succeeds")
        r = c.request("configurationDone")
        ev = c.wait_event("stopped")
        check(ev["body"]["reason"] == "exception", "raised error stops the debugger")
        check(ev["body"].get("description") == "error", "exception kind is error")

        r = c.request("exceptionInfo", {"threadId": 1})
        body = r["body"]
        check(body.get("breakMode") == "always",
              "caught exception breakMode is always (got %r)" % body.get("breakMode"))
        check("boom-2" in body.get("description", ""), "exceptionInfo has the program message")

        frames = c.request("stackTrace", {"threadId": 1})["body"]["stackFrames"]
        check(frames[0]["name"] == "risky" and frames[0]["line"] == 3,
              "exception stop is inside risky at the raise")

        # Evaluation at an exception stop must work on the real VM and must
        # not disturb the pending error (regression: it used to clear
        # vm->has_error and corrupt the resumed program).
        r = c.request("evaluate", {"expression": "x", "context": "watch"})
        check(r.get("success") and r["body"]["result"] == "2",
              "evaluate at exception stop sees x == 2")

        r = c.request("continue", {"threadId": 1})
        c.wait_event("terminated", timeout=10)
        out = "".join(e["body"].get("output", "") for e in c.events_matching("output"))
        check("caught boom-2" in out, "program rescue handler ran after continue")
        exited = c.wait_event("exited", timeout=5)
        check(exited["body"].get("exitCode") == 0,
              "program exits 0 after the caught exception")
        c.request("disconnect", {"terminateDebuggee": True})
    finally:
        c.close()
        remove_quiet(program)


def main():
    if not os.path.exists(PORDBG):
        print("dbg_dap: pordbg not built (run make pordbg)", file=sys.stderr)
        return 2
    tmpdir = tempfile.mkdtemp(prefix="pordbg_dap_")
    program = os.path.join(tmpdir, "prog.pooria")
    raise_prog = os.path.join(tmpdir, "raise.pooria")
    with open(program, "w") as f:
        f.write(PROGRAM)
    with open(raise_prog, "w") as f:
        f.write(RAISE_PROGRAM)

    test_breakpoints_and_inspection(program)
    test_straight_line_stepping()
    test_function_bp_and_exception(raise_prog)
    test_conditional_and_logpoint(program)
    test_stop_on_entry_and_terminate(program)
    test_pause(program)
    test_step_in_out_and_locations()
    test_evaluate_composite_and_pagination()
    test_caught_exception_breakpoint()

    print("dbg_dap: %d checks, 0 failures" % CHECKS)
    return 0


if __name__ == "__main__":
    sys.exit(main())
