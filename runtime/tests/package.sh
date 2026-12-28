#!/usr/bin/env bash
# POORIA package-manager end-to-end tests.
# Builds a LOCAL mock registry from `por publish` artifacts and exercises
# init/install/list/search/info/update/remove/verify/validate/publish plus
# integrity, offline and conflict handling. No network, no real registry,
# and no GitHub token is ever required or used.
set -u
cd "$(dirname "$0")/.."

POR="$PWD/por"
[ -x "$POR" ] || POR="$PWD/por.exe"   # Windows links produce por.exe
TMP=$(mktemp -d)
# Windows/MSYS2: use one path form everywhere. Native por.exe sees argv
# paths converted by the MSYS2 runtime but does NOT convert env values or
# file:// URLs embedded in registry JSON — so normalize $TMP once to the
# m-form (C:/...) which bash, the native CRT and echo-comparisons all
# agree on. Byte-identical to the old value on Linux (no cygpath).
if command -v cygpath >/dev/null 2>&1; then
  TMP="$(cygpath -m "$TMP")"
fi
trap 'rm -rf "$TMP"' EXIT
export POORIA_HOME="$TMP/home"
# make sure no ambient credentials or registry overrides leak in
unset GITHUB_TOKEN GH_TOKEN POORIA_TOKEN POORIA_REGISTRY POORIA_OFFLINE 2>/dev/null || true

REG="$TMP/registry"
SRC="$TMP/src"
pass=0
fail=0

# check NAME EXPECTED_STATUS EXPECTED_OUTPUT COMMAND...
check() {
  local name="$1" want_status="$2" want_out="$3"
  shift 3
  local out status
  out=$("$@" 2>"$TMP/err")
  status=$?
  if [ "$status" != "$want_status" ]; then
    echo "FAIL $name: status $status, want $want_status"
    echo "  stderr: $(head -3 "$TMP/err")"
    fail=$((fail+1)); return
  fi
  if [ "$want_out" != "(ignore)" ] && [ "$out" != "$want_out" ]; then
    echo "FAIL $name: output mismatch"
    echo "  want: $(printf '%q' "$want_out")"
    echo "  got:  $(printf '%q' "$out")"
    fail=$((fail+1)); return
  fi
  pass=$((pass+1))
}

# check_msg NAME EXPECTED_STATUS PATTERN COMMAND...  (pattern -> grep -E on stderr)
check_msg() {
  local name="$1" want_status="$2" pat="$3"
  shift 3
  local status
  "$@" >"$TMP/out" 2>"$TMP/err"
  status=$?
  cat "$TMP/out" "$TMP/err" > "$TMP/all"
  if [ "$status" != "$want_status" ]; then
    echo "FAIL $name: status $status, want $want_status"
    echo "  output: $(head -3 "$TMP/all")"
    fail=$((fail+1)); return
  fi
  if ! grep -Eq "$pat" "$TMP/all"; then
    echo "FAIL $name: output does not match '$pat'"
    echo "  output: $(head -5 "$TMP/all")"
    fail=$((fail+1)); return
  fi
  pass=$((pass+1))
}

# assert_file NAME PATH
assert_file() {
  if [ -f "$2" ]; then pass=$((pass+1)); else
    echo "FAIL $1: missing file $2"; fail=$((fail+1)); fi
}
# assert_no NAME PATH
assert_no() {
  if [ -e "$2" ]; then echo "FAIL $1: $2 still exists"; fail=$((fail+1))
  else pass=$((pass+1)); fi
}
# assert_grep NAME PATTERN FILE
assert_grep() {
  if grep -Eq "$2" "$3" 2>/dev/null; then pass=$((pass+1)); else
    echo "FAIL $1: '$2' not found in $3"; fail=$((fail+1)); fi
}

# --- source packages ------------------------------------------------------
mkdir -p "$SRC/hello/src" "$SRC/greet/src" "$SRC/c/src" \
         "$SRC/c1/src" "$SRC/c2/src"

cat > "$SRC/hello/pooria.json" <<'EOF'
{
  "name": "hello",
  "version": "1.0.0",
  "description": "greetings",
  "license": "MIT",
  "repository": "https://github.com/example/hello",
  "main": "src/main.pooria",
  "pooria": ">=0.1.0"
}
EOF
cat > "$SRC/hello/src/main.pooria" <<'EOF'
function greet(name as Text) as Text
  return "hello, " + name + "!".
end
EOF

cat > "$SRC/greet/pooria.json" <<'EOF'
{
  "name": "greet",
  "version": "1.0.0",
  "description": "greet helpers",
  "repository": "https://github.com/example/greet",
  "main": "src/main.pooria",
  "dependencies": { "hello": "^1.0.0" }
}
EOF
cat > "$SRC/greet/src/main.pooria" <<'EOF'
function wave() as Text
  return "wave from greet".
end
EOF

cat > "$SRC/c/pooria.json" <<'EOF'
{ "name": "c", "version": "1.5.0",
  "repository": "https://github.com/example/c" }
EOF
cat > "$SRC/c/src/main.pooria" <<'EOF'
function c_one() as Text
  return "c-1.5.0".
end
EOF
# second version of c, built by bumping the manifest
mkdir -p "$SRC/c2v/src"
sed 's/1.5.0/2.5.0/' "$SRC/c/pooria.json" > "$SRC/c2v/pooria.json"
cp "$SRC/c/src/main.pooria" "$SRC/c2v/src/main.pooria"

cat > "$SRC/c1/pooria.json" <<'EOF'
{ "name": "c1", "version": "1.0.0",
  "repository": "https://github.com/example/c1",
  "dependencies": { "c": "<2.0.0" } }
EOF
cat > "$SRC/c1/src/main.pooria" <<'EOF'
function c1_fn() as Text
  return "c1".
end
EOF
cat > "$SRC/c2/pooria.json" <<'EOF'
{ "name": "c2", "version": "1.0.0",
  "repository": "https://github.com/example/c2",
  "dependencies": { "c": ">=2.0.0" } }
EOF
cat > "$SRC/c2/src/main.pooria" <<'EOF'
function c2_fn() as Text
  return "c2".
end
EOF

# --- publish (validates by compiling) ------------------------------------
check "publish hello" 0 "(ignore)" bash -c "cd '$SRC/hello' && '$POR' publish"
assert_file "publish artifact" "$SRC/hello/dist/hello-1.0.0.ppkg"
assert_file "publish sha256" "$SRC/hello/dist/hello-1.0.0.ppkg.sha256"
assert_file "publish release.json" "$SRC/hello/dist/release.json"
assert_grep "release.json tag" '"tag": "hello-1.0.0"' "$SRC/hello/dist/release.json"
check "publish greet" 0 "(ignore)" bash -c "cd '$SRC/greet' && '$POR' publish"
check "publish c 1.5.0" 0 "(ignore)" bash -c "cd '$SRC/c' && '$POR' publish"
check "publish c 2.5.0" 0 "(ignore)" bash -c "cd '$SRC/c2v' && '$POR' publish"
check "publish c1" 0 "(ignore)" bash -c "cd '$SRC/c1' && '$POR' publish"
check "publish c2" 0 "(ignore)" bash -c "cd '$SRC/c2' && '$POR' publish"

# publish must refuse a package without a repository
mkdir -p "$SRC/norepo/src"
echo '{ "name": "norepo", "version": "1.0.0" }' > "$SRC/norepo/pooria.json"
echo 'function f() as Text
  return "x".
end' > "$SRC/norepo/src/main.pooria"
check_msg "publish requires repository" 1 "repository" \
  bash -c "cd '$SRC/norepo' && '$POR' publish"

# --- build the local mock registry ---------------------------------------
mkdir -p "$REG/releases/hello" "$REG/releases/greet" \
         "$REG/releases/c" "$REG/releases/c1" "$REG/releases/c2"
cp "$SRC/hello/dist/hello-1.0.0.ppkg"      "$REG/releases/hello/"
cp "$SRC/greet/dist/greet-1.0.0.ppkg"      "$REG/releases/greet/"
cp "$SRC/c/dist/c-1.5.0.ppkg"              "$REG/releases/c/"
cp "$SRC/c2v/dist/c-2.5.0.ppkg"            "$REG/releases/c/"
cp "$SRC/c1/dist/c1-1.0.0.ppkg"            "$REG/releases/c1/"
cp "$SRC/c2/dist/c2-1.0.0.ppkg"            "$REG/releases/c2/"

sha_of() { cut -d' ' -f1 "$1"; }
SHA_HELLO=$(sha_of "$SRC/hello/dist/hello-1.0.0.ppkg.sha256")
SHA_GREET=$(sha_of "$SRC/greet/dist/greet-1.0.0.ppkg.sha256")
SHA_C15=$(sha_of "$SRC/c/dist/c-1.5.0.ppkg.sha256")
SHA_C25=$(sha_of "$SRC/c2v/dist/c-2.5.0.ppkg.sha256")
SHA_C1=$(sha_of "$SRC/c1/dist/c1-1.0.0.ppkg.sha256")
SHA_C2=$(sha_of "$SRC/c2/dist/c2-1.0.0.ppkg.sha256")

cat > "$REG/index.json" <<EOF
{
  "registryVersion": 1,
  "name": "pooria-e2e-mock",
  "updated": "2026-12-13T00:00:00Z",
  "packages": [
    { "name": "hello", "description": "greetings", "latest": "1.0.0", "versions": ["1.0.0"] },
    { "name": "greet", "description": "greet helpers", "latest": "1.0.0", "versions": ["1.0.0"] },
    { "name": "c", "description": "conflict target", "latest": "2.5.0", "versions": ["1.5.0", "2.5.0"] },
    { "name": "c1", "description": "needs old c", "latest": "1.0.0", "versions": ["1.0.0"] },
    { "name": "c2", "description": "needs new c", "latest": "1.0.0", "versions": ["1.0.0"] }
  ]
}
EOF

reg_pkg() { # name description latest versions_json_body
  mkdir -p "$REG/packages/$1"
  cat > "$REG/packages/$1/package.json" <<EOF
{ "name": "$1", "description": "$2", "latest": "$3", "versions": $4 }
EOF
}
reg_pkg hello "greetings" "1.0.0" '["1.0.0"]'
reg_pkg greet "greet helpers" "1.0.0" '["1.0.0"]'
reg_pkg c "conflict target" "2.5.0" '["1.5.0", "2.5.0"]'
reg_pkg c1 "needs old c" "1.0.0" '["1.0.0"]'
reg_pkg c2 "needs new c" "1.0.0" '["1.0.0"]'

cat > "$REG/packages/hello/versions.json" <<EOF
{ "name": "hello", "versions": [
  { "version": "1.0.0", "sha256": "$SHA_HELLO",
    "url": "file://$REG/releases/hello/hello-1.0.0.ppkg",
    "repository": "https://github.com/example/hello" } ] }
EOF
cat > "$REG/packages/greet/versions.json" <<EOF
{ "name": "greet", "versions": [
  { "version": "1.0.0", "sha256": "$SHA_GREET",
    "url": "file://$REG/releases/greet/greet-1.0.0.ppkg",
    "repository": "https://github.com/example/greet",
    "dependencies": { "hello": "^1.0.0" } } ] }
EOF
cat > "$REG/packages/c/versions.json" <<EOF
{ "name": "c", "versions": [
  { "version": "2.5.0", "sha256": "$SHA_C25",
    "url": "file://$REG/releases/c/c-2.5.0.ppkg",
    "repository": "https://github.com/example/c" },
  { "version": "1.5.0", "sha256": "$SHA_C15",
    "url": "file://$REG/releases/c/c-1.5.0.ppkg",
    "repository": "https://github.com/example/c" } ] }
EOF
cat > "$REG/packages/c1/versions.json" <<EOF
{ "name": "c1", "versions": [
  { "version": "1.0.0", "sha256": "$SHA_C1",
    "url": "file://$REG/releases/c1/c1-1.0.0.ppkg",
    "repository": "https://github.com/example/c1",
    "dependencies": { "c": "<2.0.0" } } ] }
EOF
cat > "$REG/packages/c2/versions.json" <<EOF
{ "name": "c2", "versions": [
  { "version": "1.0.0", "sha256": "$SHA_C2",
    "url": "file://$REG/releases/c2/c2-1.0.0.ppkg",
    "repository": "https://github.com/example/c2",
    "dependencies": { "c": ">=2.0.0" } } ] }
EOF

# --- registry document validation ----------------------------------------
check "validate registry dir" 0 "(ignore)" "$POR" validate "$REG"

# --- init -----------------------------------------------------------------
check "init" 0 "$(printf 'created %s/pooria.json\ncreated %s/src/main.pooria\ncreated %s/pooria.lock' "$TMP/app" "$TMP/app" "$TMP/app")" \
  "$POR" init "$TMP/app"
assert_file "init manifest" "$TMP/app/pooria.json"
assert_file "init main" "$TMP/app/src/main.pooria"
assert_file "init lock" "$TMP/app/pooria.lock"
check "init refuses overwrite" 1 "" "$POR" init "$TMP/app"

# --- install / list / verify / run ---------------------------------------
cat > "$TMP/app/src/main.pooria" <<'EOF'
use hello.
print(hello.greet("world")).
EOF
check "install hello" 0 "$(printf '+ hello 1.0.0\n1 package(s) installed, 0 already up to date')" \
  bash -c "cd '$TMP/app' && '$POR' install hello --registry '$REG'"
assert_file "installed manifest" "$TMP/app/.pooria/packages/hello/1.0.0/pooria.json"
assert_file "installed integrity" "$TMP/app/.pooria/packages/hello/1.0.0/.integrity.json"
assert_file "cached artifact" "$POORIA_HOME/cache/packages/hello/1.0.0/hello-1.0.0.ppkg"

check "list" 0 "hello 1.0.0" bash -c "cd '$TMP/app' && '$POR' list"
check "verify" 0 "$(printf 'ok hello@1.0.0\nverified 1 package(s)')" \
  bash -c "cd '$TMP/app' && '$POR' verify"
check "run with package module" 0 "hello, world!" \
  bash -c "cd '$TMP/app' && '$POR' run src/main.pooria"

assert_grep "lock name" '"name": "hello"' "$TMP/app/pooria.lock"
assert_grep "lock version" '"version": "1.0.0"' "$TMP/app/pooria.lock"
assert_grep "lock artifact" 'file:.*hello-1.0.0.ppkg' "$TMP/app/pooria.lock"
assert_grep "lock sha256" "\"sha256\": \"$SHA_HELLO\"" "$TMP/app/pooria.lock"
assert_grep "lock registry" "\"registry\": \"$REG\"" "$TMP/app/pooria.lock"
assert_grep "lock resolved repo" '"resolved": "https://github.com/example/hello"' "$TMP/app/pooria.lock"

# --- F-9: installed-package import containment ---------------------------
# Third-party package code must not import files outside its own package
# directory; a file that exists just outside the package is still refused.
mkdir -p "$TMP/f9/src"
cat > "$TMP/f9/pooria.json" <<'EOF'
{ "name": "f9app", "version": "0.1.0",
  "dependencies": { "hello": "1.0.0" } }
EOF
cat > "$TMP/f9/src/main.pooria" <<'EOF'
use hello.
print(hello.greet("world")).
EOF
check "f9 install" 0 "(ignore)" \
  bash -c "cd '$TMP/f9' && '$POR' install --registry '$REG'"
check "f9 baseline run" 0 "hello, world!" \
  bash -c "cd '$TMP/f9' && '$POR' run src/main.pooria"

# a file that escape would resolve to, if containment did not exist
cat > "$TMP/f9/.pooria/escape.pooria" <<'EOF'
function greet(name as Text) as Text
  return "ESCAPED".
end
EOF
cat > "$TMP/f9/.pooria/packages/hello/1.0.0/src/main.pooria" <<'EOF'
use "../../../../escape.pooria".
function greet(name as Text) as Text
  return "hello, " + name + "!".
end
EOF
check_msg "f9 escape refused" 1 "escapes package 'hello'" \
  bash -c "cd '$TMP/f9' && '$POR' run src/main.pooria"

# quoted imports inside the package (own directory) still work
cat > "$TMP/f9/.pooria/packages/hello/1.0.0/src/side.pooria" <<'EOF'
function side_greet(name as Text) as Text
  return "hello, " + name + "!".
end
EOF
cat > "$TMP/f9/.pooria/packages/hello/1.0.0/src/main.pooria" <<'EOF'
use "./side.pooria".
function greet(name as Text) as Text
  return side.side_greet(name).
end
EOF
check "f9 same-package import" 0 "hello, world!" \
  bash -c "cd '$TMP/f9' && '$POR' run src/main.pooria"

# --- search / info --------------------------------------------------------
check "search" 0 "$(printf '%-32s %-12s %s' hello 1.0.0 greetings)" \
  bash -c "cd '$TMP/app' && '$POR' search greetings --registry '$REG'"
check "search miss" 0 "no packages match" \
  bash -c "cd '$TMP/app' && '$POR' search zzz --registry '$REG'"
check "info" 0 "(ignore)" \
  bash -c "cd '$TMP/app' && '$POR' info hello --registry '$REG'"
check_msg "info mentions versions" 0 "versions" \
  bash -c "cd '$TMP/app' && '$POR' info hello --registry '$REG'"
check "info unknown" 1 "" \
  bash -c "cd '$TMP/app' && '$POR' info nope --registry '$REG'"

# --- determinism: unchanged lock after re-install -------------------------
cp "$TMP/app/pooria.lock" "$TMP/lock.before"
check "re-install is a no-op" 0 "0 package(s) installed, 1 already up to date" \
  bash -c "cd '$TMP/app' && '$POR' install --registry '$REG'"
if cmp -s "$TMP/lock.before" "$TMP/app/pooria.lock"; then
  pass=$((pass+1))
else
  echo "FAIL determinism: lock changed on re-install"; fail=$((fail+1))
fi

# --- transitive dependency ------------------------------------------------
check "install greet (pulls hello)" 0 "(ignore)" \
  bash -c "cd '$TMP/app' && '$POR' install greet --registry '$REG'"
check "list after greet" 0 "$(printf 'greet 1.0.0\nhello 1.0.0')" \
  bash -c "cd '$TMP/app' && '$POR' list"
cat > "$TMP/app/src/main.pooria" <<'EOF'
use hello.
use greet.
print(hello.greet("world")).
print(greet.wave()).
EOF
check "run transitive" 0 "$(printf 'hello, world!\nwave from greet')" \
  bash -c "cd '$TMP/app' && '$POR' run src/main.pooria"
check "update (nothing to do)" 0 "all 2 package(s) already up to date" \
  bash -c "cd '$TMP/app' && '$POR' update"

# --- integrity: tamper detection ------------------------------------------
echo "-- tampered" >> "$TMP/app/.pooria/packages/hello/1.0.0/src/main.pooria"
check "verify detects tamper" 1 "ok greet@1.0.0" \
  bash -c "cd '$TMP/app' && '$POR' verify"
# repair by reinstalling the package from cache/registry
rm -rf "$TMP/app/.pooria/packages/hello"
check "reinstall repairs" 0 "(ignore)" \
  bash -c "cd '$TMP/app' && '$POR' install --registry '$REG'"
check "verify after repair" 0 "(ignore)" \
  bash -c "cd '$TMP/app' && '$POR' verify"

# --- corrupted cache artifact self-heals ----------------------------------
printf 'garbage' >> "$POORIA_HOME/cache/packages/hello/1.0.0/hello-1.0.0.ppkg"
check "install heals corrupt cache" 0 "0 package(s) installed, 2 already up to date" \
  bash -c "cd '$TMP/app' && '$POR' install --registry '$REG'"
check "verify after cache heal" 0 "(ignore)" \
  bash -c "cd '$TMP/app' && '$POR' verify"

# --- corrupted REGISTRY artifact is rejected ------------------------------
printf 'garbage' >> "$REG/releases/hello/hello-1.0.0.ppkg"
rm -rf "$TMP/bad" && mkdir -p "$TMP/bad/src"
echo '{ "name": "bad", "version": "0.1.0", "main": "src/main.pooria" }' > "$TMP/bad/pooria.json"
echo 'print("x").' > "$TMP/bad/src/main.pooria"
check_msg "corrupt registry artifact rejected" 1 "checksum|rejected|sha256" \
  bash -c "cd '$TMP/bad' && POORIA_HOME='$TMP/home2' '$POR' install hello --registry '$REG'"
# restore the good artifact
cp "$SRC/hello/dist/hello-1.0.0.ppkg" "$REG/releases/hello/"

# --- remove ---------------------------------------------------------------
check "remove greet (persisted registry)" 0 "removed greet" \
  bash -c "cd '$TMP/app' && '$POR' remove greet"
check "list after remove" 0 "hello 1.0.0" \
  bash -c "cd '$TMP/app' && '$POR' list"
assert_no "greet dir pruned" "$TMP/app/.pooria/packages/greet"
check "remove unknown" 1 "" \
  bash -c "cd '$TMP/app' && '$POR' remove ghost"

# --- conflicts ------------------------------------------------------------
mkdir -p "$TMP/conf/src"
echo '{ "name": "conf", "version": "0.1.0", "main": "src/main.pooria" }' > "$TMP/conf/pooria.json"
echo 'print("x").' > "$TMP/conf/src/main.pooria"
check "install c1" 0 "(ignore)" \
  bash -c "cd '$TMP/conf' && '$POR' install c1 --registry '$REG'"
check "list c1" 0 "$(printf 'c 1.5.0\nc1 1.0.0')" \
  bash -c "cd '$TMP/conf' && '$POR' list"
check_msg "conflicting c2 rejected" 1 "version conflict for 'c'" \
  bash -c "cd '$TMP/conf' && '$POR' install c2 --registry '$REG'"

# --- offline (cache only) -------------------------------------------------
mkdir -p "$TMP/off/src"
echo '{ "name": "off", "version": "0.1.0", "main": "src/main.pooria" }' > "$TMP/off/pooria.json"
echo 'print("x").' > "$TMP/off/src/main.pooria"
check "offline install from cache" 0 "(ignore)" \
  bash -c "cd '$TMP/off' && POORIA_OFFLINE=1 '$POR' install hello --registry '$REG'"
check "offline list" 0 "hello 1.0.0" \
  bash -c "cd '$TMP/off' && '$POR' list"
check "offline verify" 0 "(ignore)" \
  bash -c "cd '$TMP/off' && '$POR' verify"

# --- module not installed --------------------------------------------------
mkdir -p "$TMP/noinst/src"
echo '{ "name": "noinst", "version": "0.1.0", "main": "src/main.pooria" }' > "$TMP/noinst/pooria.json"
printf 'use hello.\nprint(hello.greet("x")).\n' > "$TMP/noinst/src/main.pooria"
check_msg "missing package module points to install" 1 "por install hello" \
  bash -c "cd '$TMP/noinst' && '$POR' run src/main.pooria"

# --- validate -------------------------------------------------------------
check "validate manifest" 0 "$(printf 'ok %s/pooria.json (app 0.1.0)\nall 1 path(s) valid' "$TMP/app")" \
  "$POR" validate "$TMP/app/pooria.json"
check "validate lock" 0 "(ignore)" "$POR" validate "$TMP/app/pooria.lock"
echo 'not json' > "$TMP/bad.json"
check "validate rejects garbage" 1 "" "$POR" validate "$TMP/bad.json"
check "validate missing path" 1 "" "$POR" validate "$TMP/does-not-exist"
check "validate ppkg" 0 "(ignore)" "$POR" validate "$REG/releases/hello/hello-1.0.0.ppkg"

# --- publish --upload requires explicit auth (no token in this shell) -----
check_msg "upload requires auth" 1 "authenticated|GitHub CLI" \
  bash -c "cd '$SRC/hello' && '$POR' publish --upload"

# --- no ambient credentials were needed ----------------------------------
check "public install needs no auth" 0 "(ignore)" \
  bash -c "cd '$TMP/off' && '$POR' install --registry '$REG'"

echo "package: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
