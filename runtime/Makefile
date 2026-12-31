# POORIA runtime + debugger build
#
# Produces three artifacts from one source tree:
#   por      - the upstream-compatible compiler/CLI (instrumentation is a
#              no-op when no debugger is attached)
#   pordbg   - the POORIA debugger: CLI debugger and DAP adapter
#   libpor.a - the runtime + hook layer as a static library
CC      ?= gcc
AR      ?= ar
PYTHON  ?= python3

EXEEXT  :=
IS_WINDOWS := $(filter Windows_NT,$(OS))
ifneq (,$(IS_WINDOWS)$(findstring _NT,$(shell uname -s 2>/dev/null)))
EXEEXT  := .exe
LDFLAGS += -Wl,--stack,33554432
LDFLAGS += -lws2_32
endif

CFLAGS  ?= -std=c11 -Wall -Wextra -O2 -g
CFLAGS  += -Isrc -Idbg
LDFLAGS ?= -lm

# core language runtime (upstream sources + the hook layer)
CORE_SRC = src/common.c src/source.c src/lexer.c src/type.c src/parser.c \
           src/sema.c src/codegen.c src/lower.c src/bc.c \
           src/format.c src/verify.c src/value.c src/gc.c src/vm.c \
           src/natives.c src/stdlib_gen.c src/compile.c src/disasm.c \
           src/cmd_test.c src/fmt.c src/net.c src/binio.c \
           src/dbg_hooks.c
CLI_SRC  = src/cli.c src/repl.c
PKG_SRC  = src/fs.c src/sha256.c src/json.c src/semver.c src/manifest.c \
           src/lockfile.c src/zip.c src/http.c src/registry.c \
           src/resolver.c src/pkgman.c src/publish.c src/cmd_pkg.c

# debugger layer (runtime/dbg/)
DBG_SRC  = dbg/dbg_info.c dbg/dbg_eval.c dbg/dbg_session.c \
           dbg/dbg_wire.c dbg/dbg_dap.c dbg/dbg_cli.c
DBG_MAIN_SRC = dbg/pordbg.c

HDRS     = $(wildcard src/*.h) $(wildcard dbg/*.h)

all: por$(EXEEXT) pordbg$(EXEEXT)

# Embedded standard-library sources: stdlib_gen.c is generated from
# lib/*.pooria by tools/embed.py; stdlib_gen.h is a checked-in header.
GEN_SRC = src/stdlib_gen.c

$(GEN_SRC): lib/*.pooria tools/embed.py
	$(PYTHON) tools/embed.py lib $(GEN_SRC)

por$(EXEEXT): $(CORE_SRC) $(CLI_SRC) $(PKG_SRC) $(HDRS) $(GEN_SRC)
	$(CC) $(CFLAGS) -o $@ $(CORE_SRC) $(CLI_SRC) $(PKG_SRC) $(LDFLAGS)

# pordbg has its own main() and does not link the `por` CLI (src/cli.c).
pordbg$(EXEEXT): $(CORE_SRC) $(PKG_SRC) $(DBG_SRC) $(DBG_MAIN_SRC) $(HDRS) $(GEN_SRC)
	$(CC) $(CFLAGS) -o $@ $(CORE_SRC) $(PKG_SRC) $(DBG_SRC) $(DBG_MAIN_SRC) $(LDFLAGS)

libpor.a: $(CORE_SRC) $(CLI_SRC) $(PKG_SRC) $(HDRS) $(GEN_SRC)
	@rm -rf build/lib && mkdir -p build/lib
	@for f in $(CORE_SRC) $(CLI_SRC) $(PKG_SRC); do \
	   o=build/lib/$$(basename $$f .c).o; \
	   $(CC) $(CFLAGS) -c -o $$o $$f || exit 1; \
	 done
	$(AR) rcs $@ build/lib/*.o
	@rm -rf build/lib

# Upstream unit + integration suites (run unmodified to prove that the
# instrumentation is behaviour-neutral when no debugger is attached).
tests/unit$(EXEEXT): $(CORE_SRC) $(PKG_SRC) tests/unit.c $(HDRS) $(GEN_SRC)
	$(CC) $(CFLAGS) -o $@ $(CORE_SRC) $(PKG_SRC) tests/unit.c $(LDFLAGS) -lpthread

tests/pkg$(EXEEXT): $(CORE_SRC) $(PKG_SRC) tests/pkg.c $(HDRS) $(GEN_SRC)
	$(CC) $(CFLAGS) -o $@ $(CORE_SRC) $(PKG_SRC) tests/pkg.c $(LDFLAGS)

test-runtime: por$(EXEEXT) tests/unit$(EXEEXT) tests/pkg$(EXEEXT)
	./tests/unit$(EXEEXT)
	./tests/pkg$(EXEEXT)
	bash tests/integration.sh
	bash tests/spec.sh
	bash tests/examples.sh

# Debugger test suite (unit + CLI + DAP integration).
test-debugger: pordbg$(EXEEXT) por$(EXEEXT) $(GEN_SRC)
	@mkdir -p build
	$(CC) $(CFLAGS) -o build/dbg_unit$(EXEEXT) $(CORE_SRC) $(PKG_SRC) $(DBG_SRC) tests/dbg_unit.c $(LDFLAGS)
	./build/dbg_unit$(EXEEXT)
	bash tests/dbg_cli.sh
	$(PYTHON) tests/dbg_dap.py
	$(PYTHON) tests/dbg_integration.py

test: test-runtime test-debugger

clean:
	rm -f por$(EXEEXT) pordbg$(EXEEXT) libpor.a tests/unit$(EXEEXT) tests/pkg$(EXEEXT) src/stdlib_gen.c
	rm -rf build

.PHONY: all test test-runtime test-debugger clean
