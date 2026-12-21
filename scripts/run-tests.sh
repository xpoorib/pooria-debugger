#!/usr/bin/env bash
# Build everything and run the complete test matrix:
#   - upstream runtime suites (unit, package, integration, spec, examples)
#   - debugger suites (unit, terminal CLI, DAP)
set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT/runtime"

if ! command -v gcc >/dev/null 2>&1 && [ -z "${CC:-}" ]; then
  echo "run-tests: no C compiler found (set CC)" >&2
  exit 2
fi

make -j"$(nproc 2>/dev/null || echo 2)" por pordbg tests/unit tests/pkg
echo "== upstream runtime suites =="
make test-runtime
echo "== debugger suites =="
make test-debugger
echo "run-tests: all suites passed"
