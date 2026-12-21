#!/usr/bin/env bash
# Verify that runtime/src is the pristine upstream snapshot plus exactly
# patches/upstream-debug-hooks.patch, and that the patch applies cleanly to
# the pristine snapshot.
set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VENDOR="$ROOT/runtime/vendor/pooria"
SRC="$ROOT/runtime/src"
PATCH="$ROOT/patches/upstream-debug-hooks.patch"

tmp="$(mktemp -d "${TMPDIR:-/tmp}/por_patchcheck.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT

cp -r "$VENDOR" "$tmp/tree"
( cd "$tmp/tree" && patch -p1 --silent < "$PATCH" )

# The patched snapshot must equal runtime/src (ignoring generated files).
diff -r -x stdlib_gen.c -x stdlib_gen.h "$tmp/tree/src" "$SRC"
echo "verify-upstream: runtime/src == vendor/pooria/src + upstream-debug-hooks.patch"
