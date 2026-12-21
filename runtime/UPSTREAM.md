# Upstream snapshot

`runtime/vendor/pooria/` is a pristine snapshot of the POORIA language
runtime used as the integration target for the debugger:

- Repository: https://github.com/xpoorib/pooria-language
- Commit: `b52ee819d0db11346a1edef8ec707cb721896152` (2026-12-20, `main`)
- License: MIT (see `runtime/vendor/pooria/LICENSE`)

`runtime/src/`, `runtime/lib/` and `runtime/tools/embed.py` are the same
files **plus** the debugger instrumentation documented in
`docs/RUNTIME_CHANGES.md`. The exact delta is captured by
`patches/upstream-debug-hooks.patch` and verified in CI.

`runtime/tests/` and `runtime/examples/` are the upstream test suites and
example programs, run unmodified in CI to prove the instrumentation does
not change runtime behaviour when no debugger is attached.
