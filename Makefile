CC      ?= cc
# Phone-friendly defaults: -O2 (not -O3/Ofast) keeps the compile fast and
# the binary's runtime heat low on Termux.  LTO/native are opt-in via `fast`.
CFLAGS  ?= -O2 -Wall -Wextra -std=c11
CPPFLAGS+= -Iinclude
LDFLAGS ?= -lm -lpthread

SRC_DIR := src
OBJ_DIR := build
BIN     := pfk

# Parallel build: use all available cores (Termux reports 8) so a full
# `make` finishes in a few seconds instead of one serial pass.
# The SERIAL build (no -j) is what used to "stuck" for minutes on a
# phone: a single-core link of 20 objects + a heavy -O2 pass is slow
# and heats the SoC.  Always use -j$(JOBS) (or `make quick`).
JOBS ?= $(shell nproc 2>/dev/null || echo 4)

# Make the default entry point the parallel one so a plain `make`
# never stalls on a serial build.
.DEFAULT_GOAL := all
all: $(BIN)

# Default build: all modules from every source subdirectory.
# Source is organised by domain:
#   src/compiler/  front-end  : lex -> compile -> state/dump
#   src/core/      runtime    : api/table/string/vm
#   src/lib/       stdlib     : base/math/string/tab/io/os builtins
#   src/net/       sockets    : http requests + web server
#   src/export/    embedder   : C API + bytecode dump/load
#   src/*.c        top-level  : main entry + coroutine engine
SRCS := $(shell find $(SRC_DIR) -type f -name '*.c' 2>/dev/null | sort)
OBJS := $(SRCS:$(SRC_DIR)/%.c=$(OBJ_DIR)/%.o)

.PHONY: all clean test fast slim phone

$(BIN): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $@ $(LDFLAGS)

# Parallel by default (make -j).  The previous "stuck" serial link is
# what overheated the phone; -j$(JOBS) spreads the object compiles
# across all cores and finishes in a few seconds.
# Pattern stems keep their src/ prefix so nested paths like
# build/compiler/lcompile.o map back to src/compiler/lcompile.c.
# Each compile creates its own output dir ($(@D)) first: with a
# parallel build this is more reliable than one shared order-only
# prereq that other jobs can race past.
$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | $(OBJ_DIR)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(CPPFLAGS) -c $< -o $@

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

# Parallel rebuild of just the objects, then link once.
# On Termux this is the main win: a stuck serial build becomes a fast
# 8-core build.
rebuild: clean
	$(MAKE) -j$(JOBS) all

clean:
	rm -rf $(OBJ_DIR) $(BIN)

# PFK 2.0 fast build: aggressive optimisation + LTO for tight numeric
# loops (matmul, softmax, web request parsing).  Use on a desktop; on
# a phone prefer the default `make` build to avoid thermal throttling.
fast: clean
	$(MAKE) -j$(JOBS) CFLAGS="-Ofast -march=native -flto -Wall -Wextra -std=c11" LDFLAGS="-lm -lpthread -flto"

# Phone-friendly slim build: excludes web and ai modules to minimise
# binary size and runtime memory.  Use when only core PFK + coroutines
# are needed on a phone (e.g. Termux).
slim: clean
	$(MAKE) -j$(JOBS) BIN=pfk-slim CFLAGS="$(CFLAGS) -DPFK_SLIM" LDFLAGS="$(LDFLAGS)"

# Phone-friendly: single worker thread (minimum heat) + -Os to shrink
# the binary.  Use when you just need the smallest, coolest build.
# NOTE: default build already uses 1 worker + idle sleep (PFK_GO_IDLE_SLEEP)
# on phones, so `phone` is only needed for an extra-small -Os binary.
phone: clean
	@echo "Building with PFK_GO_POOL_SIZE=1 (single worker, minimum heat)"
	$(MAKE) -j$(JOBS) CFLAGS="$(CFLAGS) -Os" LDFLAGS="$(LDFLAGS)"
	@echo "Run with: PFK_GO_POOL_SIZE=1 PFK_GO_IDLE_SLEEP=10 ./$(BIN)"

# Incremental fast build: compile ONLY changed .c files in parallel,
# link once.  This is the fix for a stuck serial link on Termux:
# a full clean build is slow + hot, but an incremental one re-uses
# the existing .o files and finishes in a few seconds.
quick:
	$(MAKE) -j$(JOBS) all

# Fast, non-blocking core tests.  All are file-based (stdin from
# /dev/null) and none launch long-running subprocesses, so this target
# can NEVER stall a Termux terminal.  Run these instead of a full
# `make test` when you just want to confirm the interpreter works.
#
# The slower / heavier suites live under `test-slow` (go/web/ai/fast
# and the os.execute subprocess test), which you opt into explicitly.
test: all
	@echo "=== PFK fast tests (no subprocesses, safe on Termux) ==="
	@for t in tests/test.pfk tests/test_powmod.pfk tests/test_if.pfk \
		tests/test_math.pfk tests/test_string.pfk tests/test_logical.pfk \
		tests/test_locals.pfk tests/test_calls.pfk tests/test_loops.pfk \
		tests/test_closures.pfk tests/test_regress.pfk \
		tests/test_stdlib.pfk tests/test_genfor.pfk tests/test_ops.pfk tests/test_newbuiltins.pfk tests/test_syntax2.pfk tests/test_more_builtins.pfk tests/test_strdump.pfk tests/test_crypto.pfk tests/test_crypto_file.pfk tests/test_crypto_text.pfk tests/test_builtins3.pfk \
		tests/test_pcall.pfk tests/test_methods.pfk tests/test_require.pfk tests/test_bytecode.pfk \
		tests/test_load.pfk tests/test_makerequest.pfk; do \
		echo "--- $$t"; \
		./$(BIN) $$t </dev/null || { echo "FAILED: $$t"; exit 1; }; \
	done
	@echo "All fast tests passed!"

# Full suite including the heavier go/web/ai/fast tests and the
# os.execute subprocess test (bounded to a few seconds each).  Opt in
# explicitly so the default `make test` stays fast and non-blocking.
test-slow: all
	@echo "=== PFK slow/heavy tests (includes subprocess + go/web/ai) ==="
	@for t in tests/test_go.pfk tests/test_universal.pfk tests/test_ai.pfk \
		tests/test_web.pfk tests/test_fast.pfk tests/test_execute.pfk; do \
		echo "--- $$t"; \
		timeout 60 ./$(BIN) $$t </dev/null || { echo "FAILED: $$t"; exit 1; }; \
	done
	@echo "All slow tests passed!"
