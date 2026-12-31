# pooria-debugger

A source-level debugger for the **POORIA** language
([xpoorib/pooria-language](https://github.com/xpoorib/pooria-language)).

It runs the real POORIA compiler and the real VM: breakpoints, stepping,
variable inspection, expression evaluation and assignments are executed by
the language runtime itself (with a small, behaviour-neutral set of
instrumentation hooks), not simulated.

```
runtime/          instrumented POORIA runtime + the debugger (pordbg)
  src/            upstream sources + debug hooks (delta: patches/upstream-debug-hooks.patch)
  dbg/            the debugger: session engine, evaluator, DAP adapter, terminal UI
  vendor/pooria/  pristine upstream snapshot (b52ee81) for diffing and CI
  tests/          upstream suites + debugger unit/CLI/DAP suites
  examples/       upstream example programs
docs/             DEBUGGER.md, RUNTIME_CHANGES.md, LIMITATIONS.md
patches/          upstream-debug-hooks.patch (the exact runtime delta)
examples/         debug demo program, sample CLI session, DAP smoke client
scripts/          verify-upstream.sh, run-tests.sh, dap-session.py
vscode/           VS Code extension (launches `pordbg --dap`)
.github/          CI workflow (build + all suites + patch verification + examples)
```

## Build

Requires a C11 compiler (`gcc` or `clang`), `make`, `python3` (only for
the DAP/CLI test scripts and the stdlib embedding).

```sh
cd runtime
make                    # builds ./por, ./pordbg, ./libpor.a
make test               # every suite: upstream runtime + debugger
make test-runtime       # upstream suites only (unit, pkg, integration, spec, examples)
make test-debugger      # debugger suites (dbg_unit, dbg_cli.sh, dbg_dap.py)
```

From the repository root: `bash scripts/run-tests.sh` does the same and
`bash scripts/verify-upstream.sh` checks that `runtime/src` is exactly the
upstream snapshot plus `patches/upstream-debug-hooks.patch`.

## Use the debugger

Terminal:

```sh
cd runtime
./pordbg ../examples/debug_demo.pooria          # interactive
./pordbg -b 28 ../examples/debug_demo.pooria    # break at line 28
printf 'bt\nlocals\nprint fib(5)\nnext\ncontinue\n' | ./pordbg -b 28 ../examples/debug_demo.pooria
```

Debug Adapter Protocol (VS Code, or any DAP client):

```sh
./pordbg --dap
python3 ../examples/dap_smoke.py ../examples/debug_demo.pooria
```

The VS Code extension lives in `vscode/` (see `vscode/README.md`).

## What the debugger does

- **Breakpoints**: source (with conditions, hit conditions and logpoints),
  function breakpoints, instruction breakpoints, exception breakpoints
  (`uncaught`, `raised`).
- **Stepping**: `next`, `step`, `finish`, instruction granularity
  (`stepi`, DAP `steppingGranularity: "instruction"`), pause, restart.
- **Inspection**: call stack with source locations, locals/globals/
  modules, values with children for lists, maps, records, modules,
  closures and errors, bytecode disassembly, loaded sources.
- **Evaluation**: watch/hover/console expressions and statements compiled
  by the real type checker with the frame's variables bound at their
  recorded types; calls into program functions work (`fib(i)`), errors are
  reported without corrupting the paused program.
- **Assignments**: `set <var> to <expr>` / DAP `setVariable` /
  `setExpression`, written back into live slots (locals, captured
  upvalues, globals) with type checking.

## Documentation

- [docs/AUDIT.md](docs/AUDIT.md) — audit of the debugger's connection to
  the real VM, bugs found and fixed, and the VM interfaces that missing
  capabilities (columns, `.pbc` debugging, data breakpoints, reverse
  execution) would require.
- [docs/DEBUGGER.md](docs/DEBUGGER.md) — user guide (commands, DAP
  support, evaluation semantics).
- [docs/RUNTIME_CHANGES.md](docs/RUNTIME_CHANGES.md) — the delta against
  upstream, file by file.
- [docs/LIMITATIONS.md](docs/LIMITATIONS.md) — known limits and
  deliberate non-goals.

## Regression guarantee

The instrumentation is a no-op when no debugger is attached
(`vm->dbg == NULL`). The unmodified upstream test suites
(unit 659 checks, package 149 checks, integration 112, spec 124,
examples 21) run against the instrumented runtime in `make test-runtime`
and in CI.
