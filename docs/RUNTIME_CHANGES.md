# Runtime changes (delta against upstream POORIA)

`runtime/vendor/pooria/` is a pristine snapshot of upstream
`xpoorib/pooria-language` at commit `b52ee81`. `runtime/src/` is the same
tree plus the instrumentation described here. The exact diff is
`patches/upstream-debug-hooks.patch` (17 `src/` files plus
`tools/embed.py`); CI applies it to a pristine copy of
the snapshot and checks that the instrumented tree matches byte for byte
(`scripts/verify-upstream.sh` diffs both `src/` and `tools/`).

The instrumentation is **behaviour-neutral when no debugger is attached**:
all hooks are gated on `vm->dbg != NULL`, and the unmodified upstream test
suites (unit, package, integration, spec, examples) pass against the
instrumented runtime.

## Design constraints

1. **Zero-cost when detached.** One `vm->dbg` pointer test per
   instruction in the interpreter loop; every other hook sits behind that
   pointer.
2. **No separate interpreter.** The debugger runs the real VM, the real
   compiler and the real bytecode. Breakpoints are resolved against the
   real proto line tables; evaluation compiles with the real type checker
   and executes on the real VM.
3. **Small, auditable surface.** The upstream delta is a single patch
   (≈940 lines, 18 files) that can be carried forward or upstreamed. It
   also carries three `.por` → `.pooria` rename fixes the snapshot was
   missing (see the `fmt.c`/`compile.c`/`embed.py` entries below) and
   the `vm_call_value` pending-error restore.

## File-by-file summary

### `src/dbg_hooks.h` / `src/dbg_hooks.c` (new)

The contract between the runtime and a debugger:

- `DbgHooks` — optional callbacks (`tick`, `unwind`, `output`) plus a
  user pointer, stored in `VM.dbg`.
- `DbgCollectFn` — collector called by the compiler for each compiled
  unit right after codegen with the annotated AST, module info and image.
- Helpers used by the debugger: `dbg_proto_line` (binary search over the
  proto line table), `dbg_insn_next` (instruction length including the
  `MAKE_CLOSURE` payload), `vm_dbg_root_push` /
  `vm_dbg_roots_clear` (GC roots owned by the debugger) and
  `dbg_vm_output` (routes program output through the hook when
  attached).

### `src/vm.h` / `src/vm.c`

- `VM` gains `dbg` (hooks), `dbg_roots` / `n_dbg_roots` /
  `cap_dbg_roots` (debugger GC roots, freed in `vm_destroy`).
- Interpreter loop calls `dbg_vm_tick(vm)` before fetching each
  instruction. After the hook, the frame/proto pointers are re-fetched:
  an evaluation may append a proto to the image, which can move the
  `Proto` array. The loop checks `vm->has_error` (the hook may have
  raised) and then re-reads `f->proto`.
- Unwind path calls `dbg_vm_unwind(vm)` with frames intact before looking
  for a handler, so exception breakpoints see the raising frame; the hook
  may clear the error (handled exception) and the loop continues.
- `vm_call_value()` — call any runtime value (closure or native) with
  interpreter semantics: pushes args, `setup_frame`, `run`, returns the
  result or a malloc'd error message with `vm->has_error` cleared and
  tracing suppressed. Used by the debugger to execute compiled
  evaluation snippets without disturbing the paused program. If an
  error is *already pending* on entry (evaluation at an exception stop),
  it is saved (rooted in the VM temp roots), cleared for the call, and
  restored on every exit path — previously the call was aborted by the
  pending error and then cleared it, corrupting the resumed program.

### `src/gc.c`

Marks `vm->dbg_roots` so values held by the debugger (variable reference
children, evaluation arguments and results) stay alive across GC cycles.

### `src/natives.c`

`print` and `input` (prompt) write through `dbg_vm_output(...)` instead of
direct `fwrite`/`fputc`/`fflush` on `vm->out`. When no debugger is
attached the helper writes to `vm->out`/`stderr` exactly as before; when
attached, output is delivered to the debugger's output callback (DAP
`output` events, terminal passthrough).

### `src/compile.h` / `src/compile.c`

`CompileSession` gains `dbg_info` and `dbg_collect`. `compile_unit` calls
`cs->dbg_collect(cs->dbg_info, &cs->a, prog, mod, im, init_proto,
src->name)` right after codegen. The `por` CLI leaves both fields zero, so
the `por` binary never collects debug info.

### `src/sema.h` / `src/sema.c` — debugger evaluation support

- `DbgEvalVar` — a variable visible to an evaluation: name, recorded type
  text, `is_local`, `is_fix`, `slot`.
- `sema_type_from_text(Arena*, const char*)` — parse type annotation
  text (`Int`, `List[Text]`, `Map[Text, Int]`, `Geometry.Point`) into an
  unresolved `Type`.
- `sema_eval_snippet(env, program, mod, from_dir, vars, nvars, &fn)` —
  type-check a parsed statement list as the body of a synthetic
  zero-argument function belonging to `mod`:
  - the module's globals, functions, types and imports are re-seeded
    into a fresh module scope (as in a REPL round), so expressions see
    exactly what the module sees;
  - frame locals become parameters of the synthetic function with their
    recorded types, so the program's own type rules apply (assigning
    `Text` to an `Int` variable is a compile error, `Int` widens to
    `Num`, `fib(i)` resolves, etc.);
  - the last expression statement is marked (`flag = 2`) for its value
    to be returned;
  - module symbol tables are **not** modified (a snippet cannot leak
    declarations into the program).
  - Diagnostics go to `env->errs`; nothing is printed.

### `src/codegen.h` / `src/codegen.c`

- `emit_closure` split into `cg_emit_function_proto` (emit a proto for a
  function node, recording `n->proto_idx`) + `emit_closure`.
- `cg_emit_eval_proto(env, fn, mod, img)` — emit the synthetic evaluation
  function as a proto in the live image; returns its proto index.
- `N_EXPRSTMT` with `flag == 2` emits the expression and returns its
  value (the evaluation function's result).
- `proto_add` grows `im->protos` by doubling and honours `cap_protos`
  headroom (`bc.c`/`bc.h` `image_reserve_protos`), so an evaluation proto
  can be appended without reallocating the array that running frames
  point into. The evaluator still fixes up frame pointers if a growth
  happens.
- Implicit function/module epilogues (`push_nil; ret`) carry the line of
  the last body instruction instead of the declaration line, so stepping
  never reports a phantom line.

### `.pooria` rename fixes carried in the patch

The snapshot renamed `.por` to `.pooria` but left a few length assumptions
behind; the patch fixes them so the instrumented runtime behaves:

- `src/compile.c` — the quoted-import `.pooria` fallback allocated
  `strlen(cand)+5` before `sprintf("%s.pooria")` (needs 8): a heap
  overflow on every extension-less quoted import, found with ASan.
- `src/fmt.c` — the directory walk compared the last 4 chars of a name
  against `".pooria"` (7 chars), so `por fmt <dir>` found no files.
- `tools/embed.py` — `fn[:-4]` registered stdlib modules as `Math.po`
  instead of `Math`, breaking every `use Math.` in `por` and `pordbg`.

### `src/ast.h` / `src/parser.c`

- `Node.proto_idx` — proto emitted for `N_PROGRAM` / `N_FUNCDECL` /
  `N_FUNCEXPR`, set by codegen (used by the debug info collector).
- `Node.end_line` for blocks — set to the line of the closing keyword
  (`end`), used by the debug info collector to bound block-local scopes.

### `src/bc.h` / `src/bc.c`

`Image.cap_protos` and `image_reserve_protos(Image*, int extra)` — reserve
capacity for additional protos without moving existing ones.

## What is *not* changed

- No new bytecode instructions, no changed encodings, no changed `.pbc`
  format.
- No changes to the parser grammar, to `lib/` (the POORIA standard
  library) or to `tools/embed.py`.
- No changes to `src/cli.c` / `src/repl.c`; the `por` CLI is unchanged.
