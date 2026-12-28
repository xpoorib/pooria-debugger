#!/usr/bin/env python3
"""Minimal DAP client for pordbg --dap: a smoke test you can run by hand.

    python3 examples/dap_smoke.py ../examples/debug_demo.pooria

Starts `pordbg --dap`, sets a breakpoint on the loop body, runs to it,
prints locals/globals, evaluates an expression, steps, and continues.
"""

import json
import os
import subprocess
import sys


class Dap:
    def __init__(self, pordbg):
        self.p = subprocess.Popen(
            [pordbg, "--dap"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.seq = 0

    def send(self, command, arguments=None):
        self.seq += 1
        msg = {"seq": self.seq, "type": "request", "command": command}
        if arguments is not None:
            msg["arguments"] = arguments
        body = json.dumps(msg).encode()
        self.p.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.p.stdin.flush()
        return self.seq

    def read(self):
        headers = {}
        while True:
            line = self.p.stdout.readline()
            if not line:
                raise EOFError("adapter closed stdout")
            if line in (b"\r\n", b"\n"):
                break
            k, v = line.decode().split(":", 1)
            headers[k.strip().lower()] = v.strip()
        body = b""
        n = int(headers["content-length"])
        while len(body) < n:
            body += self.p.stdout.read(n - len(body))
        return json.loads(body.decode())

    def wait_response(self, seq):
        while True:
            m = self.read()
            if m.get("type") == "response" and m.get("request_seq") == seq:
                return m

    def request(self, command, arguments=None):
        return self.wait_response(self.send(command, arguments))

    def wait_event(self, name):
        while True:
            m = self.read()
            if m.get("type") == "event" and m.get("event") == name:
                return m
            if m.get("type") == "event" and m.get("event") == "output":
                sys.stdout.write(m["body"].get("output", ""))
                sys.stdout.flush()


def main():
    if len(sys.argv) < 2:
        print("usage: dap_smoke.py <program.pooria>", file=sys.stderr)
        return 2
    program = os.path.realpath(sys.argv[1])
    here = os.path.dirname(os.path.abspath(__file__))
    pordbg = os.path.join(os.path.dirname(here), "runtime", "pordbg")
    if not os.path.exists(pordbg):
        print("pordbg not built: run `make` in runtime/", file=sys.stderr)
        return 2
    d = Dap(pordbg)
    print(d.request("initialize", {"adapterID": "pooria"})["success"], "initialize")
    d.wait_event("initialized")
    print(d.request("launch", {"program": program})["success"], "launch")
    line = 28  # `set total to total + fib(i).` in debug_demo.pooria
    r = d.request("setBreakpoints", {
        "source": {"path": program},
        "breakpoints": [{"line": line, "condition": "i == 5"}],
    })
    print("breakpoint:", r["body"]["breakpoints"])
    d.request("setExceptionBreakpoints", {"filters": ["uncaught"]})
    d.request("configurationDone")
    ev = d.wait_event("stopped")
    print("stopped:", ev["body"])
    st = d.request("stackTrace", {"threadId": 1})
    frame = st["body"]["stackFrames"][0]
    print("frame:", frame["name"], "at line", frame["line"])
    sc = d.request("scopes", {"frameId": frame["id"]})
    for scope in sc["body"]["scopes"]:
        vs = d.request("variables", {"variablesReference": scope["variablesReference"]})
        print(" ", scope["name"] + ":",
              ", ".join("%s=%s" % (v["name"], v["value"]) for v in vs["body"]["variables"]))
    r = d.request("evaluate", {"expression": "fib(i)", "frameId": frame["id"], "context": "watch"})
    print("evaluate fib(i) =", r["body"]["result"])
    d.request("next", {"threadId": 1})
    ev = d.wait_event("stopped")
    st = d.request("stackTrace", {"threadId": 1})
    print("after next: line", st["body"]["stackFrames"][0]["line"], ev["body"]["reason"])
    d.request("continue", {"threadId": 1})
    d.wait_event("terminated")
    d.request("disconnect", {"terminateDebuggee": True})
    return 0


if __name__ == "__main__":
    sys.exit(main())
