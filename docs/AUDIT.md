# Debugger audit: is `pordbg` connected to the real POORIA VM?

**Verdict: yes.** The debugger does not simulate execution. `pordbg` links
the real compiler and the real interpreter (`runtime/src/`, upstream plus
`patches/upstream-debug-hooks.patch`), attaches three hooks to the VM, and
makes every decision from live VM state. There is no second interpreter, no
replayed values and no canned results anywhere in `runtime/dbg/`.

This audit was produced by tracing each advertised capability to the VM
state it reads, then by running real programs (including programs that use
quoted module imports and the embedded standard library) under both
frontends. The bugs it found are listed below; some were in the debugger,
three were `.por` → `.pooria` rename leftovers in the runtime that stopped
real programs from running at all under either binary.

## Evidence per capability

| Capability | Real mechanism (not simulated) |
|---|---|
| Breakpoints | Resolved against the compiled protos' line tables (`Proto.line_off/line_val`, built by `lower.c`) and checked in the tick hook before each fetch (`bp_check` in `dbg_session.c`). Conditions/logpoints are compiled by the real parser/sema and run as protos on the real VM. |
| Step over / in / out | Tick-hook state machine over live frame depth, module and line (`step_should_stop`): `next` stops on the first instruction of a new line at the same depth, `stepIn` also at `ip==0` of a deeper frame, `stepOut` when depth drops. Instruction granularity stops every tick. |
| Pause / resume | DAP: `pause` sets a flag the tick hook polls (every 1024 instructions the DAP frontend drains the protocol pipe). Terminal: Ctrl-C sets an async-signal-safe flag turned into the same pause request by the poll callback. Resume clears step/breakpoint state and returns into the interpreter loop, which re-fetches the frame/proto after any evaluation. |
| Call stack | Built from `vm->frames[]` at the stop: top frame reports `f->ip`, callers report `ret_ip-1`; names/files come from the compile-time collector (`dbg_info.c`), lines from the same line tables the VM uses for its own traces. |
| Locals / globals / upvalues | Slot numbers, captured flags and declared types are recorded by the collector from the sema-annotated AST (the compiler's own assignments). Values are read from the live operand stack (`stack[base+slot]`), from boxed cells, from closure upvalue cells, or from module global tables — never from a snapshot taken earlier. |
| Evaluation & assignment | The expression is parsed by the real parser, type-checked by the real sema against the frame's variables bound at their recorded types, codegenned to a proto appended to the live image, and executed by `vm_call_value` on the real VM. Assignment writes back into the live slot/cell/global. |
| Runtime errors | The unwind hook runs before the VM searches for a handler, with frames intact; the debugger reads `vm->error_val` (kind/message) and whether any frame has an installed `attempt` handler (`will_be_caught`). Continuing unwinds for real. |
| Source→bytecode mapping | `dbg_proto_line` binary-searches the same line table `vm.c`/`disasm.c` use; `disassemble` walks instruction boundaries with `dbg_insn_next` (including the variable-length `MAKE_CLOSURE`) and reports each instruction's line from that table. DAP `breakpointLocations` now returns the first executable line ≥ the requested line from those tables (it previously echoed the request). |
| Program I/O | `print`/`input` route through `dbg_vm_output`, so in DAP mode program stdout appears as `output` events instead of corrupting the protocol channel. |

When no debugger hooks are attached the instrumentation is a no-op
(`vm->dbg == NULL`); the unmodified upstream suites (unit 659, pkg 149,
integration 112, spec 124, examples 21) pass against the instrumented
runtime, which is the regression evidence for that claim.

## Bugs found by the audit (all fixed, with tests)

1. **Standard library unreachable.** `tools/embed.py` stripped 4 chars
   (`fn[:-4]`, correct for the old `.por` names) from `Math.pooria`,
   registering the module as `Math.po`. Every `use Math.` (and
   Collections, Files, Web, …) failed in both `por` and `pordbg`, and DAP
   `source` for `std:Math` returned nothing. Runtime integration was at
   71/112 checks before this fix; it is 112/112 now.
2. **Heap overflow in quoted-import fallback** (`compile.c`): allocating
   `strlen(cand)+5` then `sprintf("%s.pooria")` writes 3 bytes past the
   allocation (`.pooria`+NUL is 8). Found with AddressSanitizer; it
   corrupted the heap so any program importing `use "file"` without an
   extension aborted with a malloc error.
3. **`por fmt <dir>` found no files** (`fmt.c`): suffix test compared the
   last 4 chars against the 7-char `".pooria"`.
4. **Blind rename corruption**: `cfg.port` had become `cfg.pooriat` in
   `examples/framework-readiness/app.pooria` and `tests/integration.sh`
   (a `.por`→`.pooria` textual replace over member accesses).
5. **Evaluation at an exception stop destroyed the pending error.**
   `vm_call_value` assumed no error was pending; at an exception stop
   (`vm->has_error` set) the evaluator's call was aborted by the pending
   error and then *cleared* it, so continuing resumed mid-expression with
   a corrupted stack and a wrong exit code. `vm_call_value` now saves,
   roots and restores a pending error on every exit path.
6. **DAP `breakpointLocations` echoed the request** (any line, any file).
   It now derives locations from the protos' line tables.
7. **DAP `evaluate` of a composite returned `variablesReference: 0`**
   (shown as a leaf). Composite results now carry a real reference whose
   children are read from the live value. `variables` also honours
   `start`/`count` paging.
8. **Terminal debugger could not pause a running program and had no
   exception breakpoints.** Added Ctrl-C pause (see table) and
   `catch uncaught|raised|all|none` plus `--catch <filter>`, backed by the
   existing session filters the DAP adapter already used.
9. **VS Code extension ignored `pordbgPath`** (it read a misspelled
   `pooriadbgPath`).

Regression coverage: `runtime/tests/dbg_cli.sh` (catch, stdlib program,
`.pbc` rejection), `runtime/tests/dbg_dap.py` (stepIn/stepOut, locations,
composite evaluate, caught-exception stop + evaluate), and the new
`runtime/tests/dbg_integration.py` (quoted-import + stdlib breakpoints
including inside `std:Math`, frame→instruction line mapping, CLI
SIGINT pause).

## Capabilities the current VM cannot support (required interfaces)

These are reported honestly (`success: false` / unverified / rejected)
rather than faked. Each entry names the VM/compiler interface that would
unblock it:

- **Source columns.** `IRInst` and `Proto` carry lines only; codegen
  discards `Node.col`. Frames therefore report column 1. Required:
  a column in `IRInst`, a parallel `col_off/col_val` table on `Proto`
  (and a `.pbc` format bump or a separate debug section to persist it),
  populated by `lower.c` from the node that emitted each instruction.
- **Debugging `.pbc` files.** The loader rebuilds names from the const
  pool and the line tables, but no `DbgInfo` collector runs for loaded
  images, so per-proto source files, locals, types and upvalues do not
  exist. `pordbg` rejects `.pbc` explicitly. Required: an optional
  debug section in the `.pbc` format (per-proto source file, columns,
  variable name/type/slot/scope tables, upvalue names) written by
  `por build` from the collector output and read by the loader.
- **Data breakpoints (watchpoints).** The hook surface has no
  store notifications. Required: a `store` hook (or new hook points)
  fired by `OP_STORE_LOCAL/CELL/UPVAL/GLOBAL`, `OP_INDEX_SET` and
  `OP_FIELD_SET` with the target slot/object and value, so the debugger
  can watch a live address rather than re-reading stacks each tick.
- **Reverse execution** (`stepBack*`, `reverseContinue`). The VM is
  forward-only with no recording. Required: a trace mode in the tick
  hook recording (proto, ip, operand-stack and heap-cell diffs) or
  periodic snapshots plus deterministic replay from a recorded input
  stream.
- **Multiple threads.** POORIA programs are single-threaded; one thread
  (id 1) is reported. Required: a threaded VM (per-thread stacks,
  safepoints at the tick hook) before any multi-thread DAP surface
  (`threads` beyond id 1, `setThread` execution requests) can be real.
- **Rescue binding at a raised stop.** `rescue e` is bound by the VM only
  when the handler is entered, so at a `raised` stop in the raising frame
  `e` correctly reads as not-yet-bound; it becomes inspectable in the
  handler frame after continuing/stepping into the rescue block. No VM
  change is needed — the error object itself is available via
  `exceptionInfo` and the raising frame's locals.
