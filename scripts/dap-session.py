#!/usr/bin/env python3
"""Drive pordbg --dap through a scripted session (used by CI and docs).

    python3 scripts/dap-session.py <pordbg> <program.pooria> <line>

Runs: initialize -> launch -> setBreakpoints(line) -> configurationDone ->
stopped -> stackTrace -> scopes -> variables -> evaluate -> next -> continue
and exits non-zero if any step fails.
"""
import json
import os
import subprocess
import sys


def main():
    if len(sys.argv) < 4:
        print(__doc__, file=sys.stderr)
        return 2
    pordbg, program, line = sys.argv[1], os.path.realpath(sys.argv[2]), int(sys.argv[3])
    p = subprocess.Popen([pordbg, "--dap"], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    seq = 0

    def send(cmd, args=None):
        nonlocal seq
        seq += 1
        m = {"seq": seq, "type": "request", "command": cmd}
        if args is not None:
            m["arguments"] = args
        b = json.dumps(m).encode()
        p.stdin.write(b"Content-Length: %d\r\n\r\n" % len(b) + b)
        p.stdin.flush()
        return seq

    def read():
        hdr = {}
        while True:
            ln = p.stdout.readline()
            if not ln:
                raise EOFError
            if ln in (b"\r\n", b"\n"):
                break
            k, v = ln.decode().split(":", 1)
            hdr[k.strip().lower()] = v.strip()
        body = b""
        n = int(hdr["content-length"])
        while len(body) < n:
            body += p.stdout.read(n - len(body))
        return json.loads(body.decode())

    events = []

    def read_msg():
        m = read()
        if m.get("type") == "event":
            events.append(m)
        return m

    def req(cmd, args=None):
        s = send(cmd, args)
        while True:
            m = read_msg()
            if m.get("type") == "response" and m.get("request_seq") == s:
                if not m.get("success"):
                    raise SystemExit("%s failed: %s" % (cmd, m.get("message")))
                return m

    def event(name):
        for i, m in enumerate(events):
            if m.get("event") == name:
                return events.pop(i)
        while True:
            m = read_msg()
            if m.get("event") == name:
                events.remove(m)
                return m

    req("initialize", {"adapterID": "pooria"})
    event("initialized")
    req("launch", {"program": program})
    bp = req("setBreakpoints", {"source": {"path": program},
                                "breakpoints": [{"line": line}]})
    bp = bp["body"]["breakpoints"][0]
    if not bp["verified"]:
        raise SystemExit("breakpoint not verified")
    req("setExceptionBreakpoints", {"filters": ["uncaught"]})
    req("configurationDone")
    ev = event("stopped")
    assert ev["body"]["reason"] == "breakpoint", ev
    st = req("stackTrace", {"threadId": 1})["body"]["stackFrames"][0]
    assert st["line"] == line, st
    scopes = req("scopes", {"frameId": st["id"]})["body"]["scopes"]
    assert scopes, "no scopes"
    for sc in scopes:
        req("variables", {"variablesReference": sc["variablesReference"]})
    ev = req("evaluate", {"expression": "1 + 1", "frameId": st["id"], "context": "watch"})
    assert ev["body"]["result"] == "2", ev
    req("next", {"threadId": 1})
    event("stopped")
    # the breakpoint would fire again on the next loop iteration: clear it
    req("setBreakpoints", {"source": {"path": program}, "breakpoints": []})
    req("continue", {"threadId": 1})
    event("terminated")
    req("disconnect", {"terminateDebuggee": True})
    print("dap-session: ok (breakpoint line %d, evaluate 1+1=2, step, terminated)" % line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
