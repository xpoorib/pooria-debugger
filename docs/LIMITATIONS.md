# Limitations and known issues

These are the deliberate limits of the debugger as implemented. They are
properties of the approach (line-table and type-directed debugging over
the real VM), not unfinished features hidden behind stubs.

## Scope visibility

- Block-local scopes are approximated by the line range of the block
  (`scope_lo..scope_hi` from the AST's `end_line`). A local declared in a
  block is shown from its declaration line to the closing `end` line.
  This matches lexical scope for all normal control flow; it can differ
  when a line holds code from two nested blocks.
- A variable declared on the stopped line (e.g. `let x be ...` is the
  instruction *about to run*) is not yet initialised when you inspect it;
  its slot shows the previous value (`nil`). Step once to see it set.
- Upvalues are listed as the closure's captured cells (`upvalue N`) and
  by name where the debug info recorded them. They are read and written
  through their cell.

## Deletion / modification of storage

- `set <local> to <expr>` writes back into the live local slot (or the
  boxed cell / upvalue cell / module global). It is rejected for `fix`
  bindings and for variables that are not visible in the frame.
- Locals of *outer* frames can be read and evaluated, but `setVariable`
  on an outer frame's local only writes the value into that frame's slot
  while the frame is still live; once that frame returns, the slot is
  gone as usual.
- `setVariable` on a function value only lists parameters/upvalues; they
  are not assignable ("function is not running").

## Evaluation

- A snippet cannot contain `use` (imports are module-level and only legal
  in the module scope). The modules the program already imported are in
  scope.
- A snippet cannot declare a global; declarations inside a snippet are
  local to the synthetic evaluation function and vanish when it returns.
- Type annotation text must be a simple type (`Int`, `List[Text]`,
  `Map[K, V]`, `mod.Type`, generic record types); a variable whose
  recorded type cannot be parsed/resolved in the module is bound as `Any`
  (calls on `Any` are still dynamic at runtime; member access on `Any` is
  a type error in POORIA and stays one).
- Evaluation is not available while the program is running (only while
  stopped). Breakpoint conditions and logpoints are evaluated at stop
  time in the hitting frame.
- `Any` arithmetic yields `Num` (`3.0`) at runtime; display shows the
  runtime value.

## Breakpoints

- Source breakpoints bind to executable lines. A request on a blank or
  comment line snaps **forward** to the next executable line in the same
  function; a line past the last executable line is left unverified with
  a message. A breakpoint on a declaration line with no code (`end`,
  type declarations) snaps forward or stays unverified for the same
  reason.
- Breakpoints in code that has not been compiled yet (an imported module
  compiled later, or after `restart` re-reads edited source) are
  re-resolved when the program compiles/restarts and verified then
  (`pending` until then).
- Instruction breakpoints address `proto:offset`; an evaluation proto
  appended at a stop is dropped on resume, but breakpoints cannot target
  evaluation code.
- Conditional breakpoints evaluate their condition on every hit; a
  condition that raises or is not `Bool` is reported once per breakpoint
  and treated as false.
- Hit conditions support `N`, `=N`, `>N`, `>=N`, `%N` (hit count modulo).
- Logpoints interpolate `{expr}` and never stop.

## Exception breakpoints

- "uncaught" stops before an error that no active `attempt` block will
  catch; "raised" stops on every raised error (including ones that will
  be caught; `will_be_caught` is reported via `exceptionInfo.breakMode` =
  `always` vs `unhandled`).
- The two filters can be combined; catching the error in the debugger is
  not supported (continuing lets the program's own handler run, or
  terminates when uncaught). At a `raised` stop the rescue binding (`e`)
  is not bound yet — the VM binds it when the handler is entered; use
  `exceptionInfo` or step into the rescue block to inspect it.
  Evaluation at an exception stop is safe: the pending VM error is
  saved/restored around the evaluation call (`vm_call_value`).

## Terminal pause and exception breakpoints

- The terminal debugger reads commands only while stopped. Pause a
  *running* program with Ctrl-C (SIGINT) — it stops before the next
  instruction with live frame state — and enable exception stops with
  `--catch <filter>` before running or the `catch` command at any stop.
  In DAP mode use the `pause` request / `setExceptionBreakpoints`.

## Columns and `.pbc` debugging

- Source positions have lines but no columns: `Proto`/`IRInst` carry
  line tables only, so DAP frames report column 1. The interface the VM
  would need (IR column + parallel column table, persisted in `.pbc`)
  is documented in `docs/AUDIT.md`.
- Debugging `.pbc` files is rejected explicitly (see below); the loader
  has no per-proto source/variable debug info to bind breakpoints or
  locals against. Required interface: a `.pbc` debug section — see
  `docs/AUDIT.md`.

## Platform / build

- The DAP transport uses stdin/stdout pipes; Windows uses console
  handles via `dbg_wire.c`. No named pipes or TCP transport is provided.
- The debugger links the runtime into the `pordbg` process: the debuggee
  is not a separate OS process, so there is no multi-process attach,
  no core files, and `disconnect` of a `launch` session terminates the
  debuggee (as DAP specifies).
- Debugging `.pbc` bytecode files is not supported (debug info is
  produced from source by the compiler); the debugger reports this and
  asks for the `.pooria` source.

## Unsupported DAP features

- `dataBreakpoints`, `goto` / `gotoTargets`, `readMemory` /
  `writeMemory`, reverse execution (`stepBack*`, `reverseContinue`),
  `runInTerminal`, `startDebugging`, single-thread execution requests,
  and `terminateThreads`. Capability flags for these are false/absent;
  unsupported requests get `success: false` with a message.
- Multi-threading: POORIA programs are single-threaded; one thread with
  id 1 is reported.

## Tooling

- No source-level `watch` or `hover` is built into the terminal
  debugger; use `print <expr>` at a stop. Hover/watch are provided by
  DAP clients through `evaluate`.
- The terminal debugger's command line is intentionally small (no
  history file, no line editing beyond the terminal's own).

## Regression guard

All upstream suites (`make test-runtime`) must stay green: the
instrumentation is a no-op when `vm->dbg == NULL`, and CI runs the
upstream unit, package, integration, spec and example suites unmodified.
