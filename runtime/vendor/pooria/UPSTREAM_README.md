# POORIA

**POORIA** is a general-purpose, statically-typed programming language with its
own compiler and execution engine — implemented from scratch in C11, with no
foreign compiler frameworks, parser generators, or embedded runtimes.

```pooria
# FizzBuzz, in POORIA
for i from 1 to 100 do
  if i % 15 == 0 then
    print("FizzBuzz").
  else if i % 3 == 0 then
    print("Fizz").
  else if i % 5 == 0 then
    print("Buzz").
  else
    print(to_text(i)).
  end
end
```

Statements end with `.`, blocks open with an intro word (`then` / `do`) and
close with `end`, there is no `=` operator (`let x be 1.` / `set x to 2.`), and
the prelude exposes exactly seven names: `print input len type_of to_text
to_int to_num`.

## Quick start

```sh
make                    # builds ./por with gcc
./por run examples/fizzbuzz.pooria
./por repl              # interactive REPL (declarations persist)
```

```sh
por run   <file.pooria>    # compile and execute
por run   <file.pbc>    # execute verified bytecode
por build <file.pooria>    # compile to a .pbc file (verifies on load)
por check <file.pooria>    # parse + analyze + verify, don't run
por test  [paths...]    # run *_test.pooria programs (see --help)
por fmt   [--check] <p> # format source in place; comments preserved
por dis   <file>        # disassemble .pooria or .pbc
por repl                 # REPL
por version
```

```sh
por init my-app         # new project (pooria.json, src/main.pooria, lock)
por install hello       # add a dependency (SHA-256 verified, lockfile updated)
por list / por verify   # what's installed / re-check every file's checksum
por search <query>      # registry search
por publish [--upload]  # pack dist/<name>-<ver>.ppkg (+ upload via gh)
por validate <path>     # validate manifests, lockfiles, registry docs, .ppkg
```

## What's in the box

| Component | Status |
|---|---|
| Spec (`docs/language-spec.md`) | ✅ normative v0.1 with full grammar (EBNF §11) + compatibility policy §13 |
| Source reader, lexer, tokens | ✅ |
| Recursive-descent parser → AST | ✅ |
| Symbol table, scope resolver, type checker | ✅ static types, records, closures |
| IR + custom bytecode ISA | ✅ ~60 opcodes, stack machine |
| Bytecode verifier | ✅ structure, control-flow, stack dataflow |
| `.pbc` file format | ✅ CRC32-protected, verified on load |
| Custom VM | ✅ frames, cells/upvalues, try/unwind, overflow guards |
| Runtime values + GC | ✅ tagged values, mark-sweep collector |
| Standard library | ✅ 15 modules (`lib/*.pooria`, embedded): IO, Files, Strings, Collections, Conversion, Math, Time, JSON, Binary, Encoding, Net, HTTP + the application stack **Web / API / DB** |
| CLI (`por`) + REPL | ✅ |
| Package manager | ✅ `init/install/remove/update/list/search/info/verify/publish/validate`, lockfile, SHA-256 integrity, offline cache, local+remote registries |
| Automated tests | ✅ 659 language unit + 149 package unit checks; 112 integration + 69 package-manager E2E + 21 examples + 124 spec tests; 8-target fuzz smoke |
| Platforms | ✅ Linux (Ubuntu) + Windows (MSYS2 UCRT64/MinGW-w64) — both green in CI on every push; macOS expected (POSIX paths) but untested; MSVC not supported |
| VS Code extension | ✅ syntax grammar, diagnostics, completion, hover, go-to-definition/references, snippets — 89 tests, own CI job |
| Standalone LSP (`por lsp`), debugger, language-level networking | ❌ not yet (see ROADMAP.md) |
| Self-hosting | ❌ not yet (staged plan in ROADMAP.md — never claimed before demonstrated) |

## Examples

- `examples/fizzbuzz.pooria` — control flow
- `examples/wordcount.pooria` — strings, maps, sorting
- `examples/stats.pooria` — functions, lists, `Int → Num` widening
- `examples/framework-readiness/` — Web framework proof (spec §12.12)
- `examples/database-readiness/` — storage engine proof (spec §12.14)
- `examples/api-readiness/` — full JSON CRUD API on Web + API + DB

```sh
./por run examples/wordcount.pooria
```

## The application stack

POORIA ships its own **framework + REST layer + database** — a web
service runs with no Node, Python, or external server:

```sh
./por run examples/api-readiness/server.pooria
# listening on http://127.0.0.1:<port>
```

| layer | module | guide |
|---|---|---|
| HTTP server (routing, middleware, static) | `Web` | [docs/FRAMEWORK.md](docs/FRAMEWORK.md) |
| JSON REST envelopes + validation | `API` | [docs/API.md](docs/API.md) |
| Persistent key-value DB (pages, index, WAL, tx, file lock) | `DB` | [docs/DATABASE.md](docs/DATABASE.md) |

Start with **[docs/GETTING_STARTED.md](docs/GETTING_STARTED.md)**.
All three layers are exercised end-to-end by `api-crud` in
`tests/integration.sh`.

## Releases

| release | contents |
|---|---|
| [`packages-0.1.0`](https://github.com/xpoorib/pooria-language/releases/tag/packages-0.1.0) | installable **`framework`**, **`pooriadb`**, **`ecosystem`** packages — packed with `por publish`, installed and verified before publication |

The packages are built from the component repositories:
[pooria-framework](https://github.com/xpoorib/pooria-framework) ·
[pooria-db](https://github.com/xpoorib/pooria-db) ·
[pooria-ecosystem](https://github.com/xpoorib/pooria-ecosystem)
(each carries its own release notes and toolchain build).

## Packages

The official registry tree ships **in this repository** at
[`registry/`](registry/) — `index.json` + package metadata + `.ppkg`
artifacts, the static layout documented in `docs/registry.md`, served
via `raw.githubusercontent.com`:

```sh
REG=https://raw.githubusercontent.com/xpoorib/pooria-language/main/registry
por install framework --registry $REG
por install pooriadb  --registry $REG
por install ecosystem --registry $REG
por verify
```

| package | version | from | on the stock `por` toolchain |
|---|---|---|---|
| `framework` | 0.1.0 | pooria-framework | **runs**: `framework.config()` → `framework.create()`, security-header middleware; DB/auth paths need the framework build (`bin/por-pf`) |
| `pooriadb` | 0.1.0 | pooria-db | installs + verifies; **importing** needs a PooriaDB-linked runtime (repo `make`) |
| `ecosystem` | 0.1.0 | pooria-ecosystem | installs + verifies; **importing** needs the ecosystem toolchain build (native extension) |

Evidence: `por publish` → `por validate` → fresh-project
install/verify/run all green (`make test`, including the 69-check
package suite). Experimental, pre-1.0 — not production-certified.

## Testing

```sh
make test               # tests/unit.c + tests/pkg.c + integration + package
make test-asan          # everything again under ASan/UBSan with leak detection
make bench              # reproducible micro-benchmarks (bench/README.md)
```

The integration suite drives the real `por` binary over golden programs:
language features, standard library, error traces, `.pbc` round-trips
(including corruption rejection), multi-module imports with cycle detection,
REPL sessions, exit codes, and a GC stress test. `tests/package.sh` runs the
full package-manager lifecycle against a **local mock registry** built from
`por publish` output — no network and no GitHub token — covering install,
transitive dependencies, verification, tamper detection, offline mode,
conflicts and validation.

## Project layout

```
docs/language-spec.md  normative language specification (EBNF grammar in §11)
spec/POORIA.md    pointer stub — the spec moved to docs/language-spec.md
src/              compiler + runtime (C11, no dependencies beyond libc/libm)
  source lexer parser sema        front end
  ir lower codegen bc verify      middle end (bytecode)
  format                           .pbc writer/reader
  value gc vm natives             execution engine
  compile cli repl disasm         driver, CLI, REPL
  fs sha256 json semver           package-manager foundations
  manifest lockfile zip           manifest, lockfile, .ppkg archives
  http registry resolver          fetching, metadata, dependency resolution
  pkgman publish cmd_pkg          commands: init/install/…/publish/validate
lib/*.pooria         standard library, embedded at build time via tools/embed.py
tests/            unit + integration suites
examples/         runnable example programs
docs/             architecture notes, roadmap
```

## Documentation

- **[docs/GETTING_STARTED.md](docs/GETTING_STARTED.md)** — build, hello
  world, syntax in 30 seconds, stdlib map.
- **[docs/language-spec.md](docs/language-spec.md)** — the language:
  grammar, types, semantics, stdlib surface, compatibility policy.
- **[docs/architecture.md](docs/architecture.md)** — how the compiler and VM
  are put together.
- **[docs/package-manager.md](docs/package-manager.md)** — commands, layout,
  ranges, resolution, offline mode, module integration, platform support.
- **[docs/package-format.md](docs/package-format.md)** — the `.ppkg` archive
  format and its safe-extraction rules.
- **[docs/registry.md](docs/registry.md)** — registry document schemas and
  how to run one (including a local mock).
- **[docs/package-security.md](docs/package-security.md)** — threat model,
  guarantees, and the honest list of residual risks.
- **[SECURITY.md](SECURITY.md)** — project threat model, enforced properties
  with test evidence, and explicit non-claims.
- **[docs/FRAMEWORK_READINESS_AUDIT.md](docs/FRAMEWORK_READINESS_AUDIT.md)** —
  32 subsystems classified (Implemented / Partial / Missing / …) against
  source and tests.
- **[docs/FRAMEWORK_COMPATIBILITY.md](docs/FRAMEWORK_COMPATIBILITY.md)** —
  15 framework capabilities with API, coverage, limits, and a verified
  POORIA example each.
- **Stack guides**: [Web framework](docs/FRAMEWORK.md) ·
  [REST API layer](docs/API.md) · [Database](docs/DATABASE.md).
- **Subsystem guides**: [JSON](docs/JSON.md) ·
  [Filesystem](docs/FILESYSTEM.md) · [Networking](docs/NETWORKING.md) ·
  [Developer tooling](docs/DEVELOPER_TOOLING.md) — plus the honest
  non-claims: [Async runtime](docs/ASYNC_RUNTIME.md) (staged) ·
  [Database connectivity](docs/DATABASE_CONNECTIVITY.md) (blocked).
- **[CHANGELOG.md](CHANGELOG.md)** — notable changes with test evidence
  (pre-1.0; no releases published).
- **[bench/README.md](bench/README.md)** — micro-benchmark harness: measure
  before optimizing; machine-dependent numbers, no cross-language claims.
- **[docs/CONTRIBUTING.md](docs/CONTRIBUTING.md)** — build, test, style and
  the ground rules for changes (no fake features, no weakened tests).
- **[ROADMAP.md](ROADMAP.md)** — staged plan toward self-hosting and the tool
  ecosystem (only shipped things are claimed).

## Design highlights

- **Static types with a dynamic escape hatch**: `Any` for FFI-ish code; every
  value is still tagged at runtime.
- **Exactly one implicit conversion**: `Int → Num`, applied by the compiler at
  every widening site (an explicit `tonum` opcode) so runtime tags match
  static types.
- **Verified bytecode**: every `.pbc` is decoded within bounds and
  stack-verified before it can execute; loads re-verify after CRC checks.
- **REPL-safe image growth**: protos/records/modules are referenced by index,
  so live objects survive image reallocation between snippets.
- **Honest self-hosting roadmap**: Stage 1 is this C compiler; self-hosting is
  only claimed once POORIA compiles its own source (see ROADMAP.md).
