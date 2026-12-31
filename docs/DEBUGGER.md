# POORIA debugger

`pordbg` is a source-level debugger for the POORIA language. It runs the
real compiler and the real VM — breakpoints, stepping, variables and
evaluation are all executed by the instrumented runtime, not simulated.

It ships as one binary with two frontends:

| mode | command | use |
|------|---------|-----|
| terminal debugger | `pordbg prog.pooria` | interactive or scripted (piped) debugging |
| DAP adapter | `pordbg --dap` | VS Code and any Debug Adapter Protocol client |

Everything is built from `runtime/` with `make` (produces `por`, `pordbg`
and `libpor.a`).

## Quick start

```sh
cd runtime
make
./pordbg examples/stats.pooria          # interactive terminal debugger
printf 'continue\n' | ./pordbg -b 9 prog.pooria   # scripted
```

```
$ ./pordbg -b 9 /tmp/settest.pooria
breakpoint 1 at /tmp/settest.pooria:9
[breakpoint] /tmp/settest.pooria:9 in /tmp/settest.pooria
    9	  set total to total + fib(i).
(pordbg) locals
  i = 1	(Int)
(pordbg) print fib(i)
1
(pordbg) next
(pordbg) continue
total = 12
```

## Terminal debugger

Command-line options:

```
pordbg [options] <program.pooria>
  -s, --stop-on-entry     stop before the first instruction executes
  -b, --break <spec>      break at <line>, <file>:<line> or <function>
                          (may be repeated)
  -i, --input <file>      feed <file> to the program's input()/read_line()
      --catch <filter>    stop on exceptions: uncaught, raised, all, none
      --dap               run as a Debug Adapter Protocol server
      --version, -h       version / help
```

Commands (type `help`):

| command | meaning |
|---------|---------|
| `continue`, `c` | resume execution |
| `next`, `n` | step over one source line |
| `step`, `s` | step into a call |
| `finish`, `f` | run until the current function returns |
| `si`, `stepi` | step one bytecode instruction |
| `break <line>` / `b` | break at a line of the program |
| `break <file>:<line>` | break at file:line |
| `break <function>` | break at the entry of a function |
| `condition <id> <expr>` | stop only when `<expr>` is true (empty clears) |
| `catch [filter]`      | stop on exceptions (`uncaught`/`raised`/`all`/`none`); no argument shows the current setting |
| `delete <id>` | delete a breakpoint |
| `info breakpoints`, `bps` | list breakpoints |
| `bt`, `backtrace`, `where` | print the call stack |
| `frame <id>` | select a stack frame for evaluation |
| `print <expr>`, `p <expr>` | evaluate an expression in the selected frame |
| `set <var> = <expr>` | assign to a variable |
| `locals` | list local variables of the selected frame |
| `globals` | list module globals |
| `list`, `l` | show source around the current line |
| `dis` | disassemble at the stopped location |
| `restart` | restart the program (re-reads the source) |
| `quit`, `q` | quit |

The terminal frontend is scriptable: when stdin is not a TTY, commands
are read line by line, so tests pipe command scripts into `pordbg`.

Pausing a running program in the terminal debugger is done with Ctrl-C
(SIGINT): the hook poll turns it into a real pause before the next
instruction, exactly like the DAP `pause` request. Exception stops can
be enabled before running with `--catch`, or at any stop with `catch`.

## DAP adapter

`pordbg --dap` speaks the Debug Adapter Protocol (Content-Length framed
JSON) on stdin/stdout. `pordbg --dap prog.pooria` preloads a program, though
a DAP client normally sends `launch` with `program`.

### Supported requests

- Lifecycle: `initialize`, `launch`, `attach` (same as launch),
  `configurationDone`, `disconnect`, `terminate`, `restart`
- Breakpoints: `setBreakpoints` (source; condition, hitCondition,
  logMessage), `setFunctionBreakpoints`, `setInstructionBreakpoints`,
  `setExceptionBreakpoints` (filters `uncaught`, `raised`; also
  `filterOptions`), `breakpointLocations`
- Execution: `continue`, `next`, `stepIn`, `stepOut`, `pause`,
  `steppingGranularity: "instruction"` on `stepIn`/`next`
- Inspection: `threads`, `stackTrace`, `scopes` (Locals / Globals /
  Modules), `variables` (with `start`/`count` paging), `evaluate`
  (watch, hover, repl — repl allows statements; composite results carry a
  `variablesReference` so clients can expand them), `setVariable`,
  `setExpression`, `exceptionInfo`
- Sources/bytecode: `source`, `loadedSources`, `disassemble`

Capabilities advertised: `supportsConfigurationDoneRequest`,
`supportsFunctionBreakpoints`, `supportsConditionalBreakpoints`,
`supportsHitConditionalBreakpoints`, `supportsLogPoints`,
`supportsEvaluateForHovers`, `supportsSetVariable`,
`supportsSetExpression`, `supportsExceptionInfoRequest`,
`supportsExceptionFilterOptions`, `supportsBreakpointLocationsRequest`,
`supportsTerminateRequest`, `supportsRestartRequest`,
`supportsDisassembleRequest`, `supportsInstructionBreakpoints`,
`supportsSteppingGranularity`, `supportsLoadedSourcesRequest`.

### Not supported

Data breakpoints, `goto`/`gotoTargets`, `readMemory`/`writeMemory`,
reverse stepping (`stepBack*`, `reverseContinue`), single-thread execution
requests. The adapter answers `success: false` with a message for unknown
requests.

### Events

`initialized`, `stopped` (reasons `breakpoint`, `step`, `exception`,
`pause`, `entry`; `hitBreakpointIds` for breakpoints), `continued`,
`output` (program stdout/stderr/warnings on their own categories),
`exited`, `terminated`, plus breakpoint events.

### Example session

See `examples/dap_smoke.py` for a runnable Python client that launches
`pordbg --dap`, sets breakpoints, steps, inspects variables and
evaluates expressions, and `runtime/tests/dbg_integration.py` for
breakpoints inside imported modules and inside the standard library.
`vscode/` contains a VS Code extension manifest and a launch
configuration that starts `pordbg --dap`.

## Evaluation semantics

Evaluation follows the program's own semantics because it is compiled by
the program's own compiler:

- **Expressions** (watch, hover, conditions): one expression statement,
  type-checked with the frame's locals bound as typed parameters and the
  module's globals/functions/types in scope. `fib(i)`, `xs[1]`,
  `len(xs)`, `p.x`, `to_text(n)` all work; a type error is reported as an
  evaluation error, not a crash.
- **Statements** (repl / console / `set`): any statement list.
- **Assignments**:
  - `set <local> to <expr>` as a single statement is type-checked against
    the variable's recorded type, executed, and the result written back
    into the live slot (boxed cells, upvalues and globals are updated in
    place; a `fix` binding is rejected).
  - Heap mutations (`set p.x to ...`, `set xs[0] to ...`) persist
    naturally.
  - `setVariable` in DAP takes the same path, addressed by the variable's
    expression path (`i`, `xs[2]`, `p.x`).
- **Errors**: a runtime error raised by an evaluation is returned as an
  error result; the paused program is untouched and the VM is still
  usable (the trace is suppressed).
- **Isolation**: evaluation never adds globals, types or functions to the
  program's module; evaluation protos are appended to the image and
  dropped when execution resumes.

### Type handling

The evaluator binds each visible variable with its recorded declared type
(`Int`, `Num`, `Text`, `List[Int]`, `Point`, ...) when that type resolves
in the module, and `Any` otherwise. That is what makes `fib(i)` type-check
and `set i to "x"` fail with the same message the program would produce.

## Stepping

- `next` / `step` stop on the first instruction of a new source line in
  the appropriate frame (over: same depth or after a return; in: enter
  called functions). A one-statement loop body has one source line, so
  stepping over it lands on the next iteration's execution of that line
  (or the line after the loop) — the same behaviour as a line-granular
  debugger over the compiled program.
- Instruction granularity (`steppingGranularity: "instruction"`,
  `stepi`) stops at every bytecode instruction; `instructionPointerReference`
  / `instructionReference` is `<proto_idx>:<offset>`, the same address
  format `disassemble` uses.
- Stepping never reports the implicit function epilogue as a phantom line
  of the declaration line.

## Limitations

See `docs/LIMITATIONS.md`.
