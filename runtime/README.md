# POORIA runtime (instrumented)

This directory is the POORIA language runtime (`src/`, `lib/`, `tools/`)
plus the debugger integration layer. It builds three artifacts with
`make`:

| artifact | purpose |
|----------|---------|
| `por`    | upstream-compatible compiler / CLI (`run`, `build`, `check`, `dis`, `repl`, package manager) |
| `pordbg` | the POORIA debugger (CLI debugger + DAP adapter) |
| `libpor.a` | the runtime and debug-hook layer as a static library |

`vendor/pooria/` is the pristine upstream snapshot this tree is derived
from (see `UPSTREAM.md`). The delta against upstream is documented in
`docs/RUNTIME_CHANGES.md` and captured in
`patches/upstream-debug-hooks.patch`.

```pooria
let greeting be "hello".
print(greeting + ", world!").
```

## Build and test

```sh
make                 # builds por and pordbg
make test            # upstream suites + debugger suites
make test-runtime    # upstream unit/integration/spec/example suites only
make test-debugger   # debugger unit + CLI + DAP tests
```

The upstream test suites under `tests/`, `examples/` and the stdlib under
`lib/` are unchanged from upstream; running them against the instrumented
runtime proves the hooks are behaviour-neutral when no debugger is
attached (`vm->dbg == NULL`).
