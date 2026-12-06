CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -std=c11
CPPFLAGS+= -Iinclude
LDFLAGS ?= -lm

SRC_DIR := src
OBJ_DIR := build
BIN     := pfk

SRCS := $(wildcard $(SRC_DIR)/*.c)
OBJS := $(patsubst $(SRC_DIR)/%.c,$(OBJ_DIR)/%.o,$(SRCS))

.PHONY: all clean test

all: $(BIN)

$(BIN): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $@ $(LDFLAGS) -lm

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) -c $< -o $@

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

clean:
	rm -rf $(OBJ_DIR) $(BIN)

# Asserted tests: each stable-core test must produce correct output and exit 0.
# All tests are file-based (stdin from /dev/null) so no terminal input is needed.
test: all
	@echo "=== PFK Test Suite (file-based, no terminal input needed) ==="
	@for t in tests/test.pfk tests/test_powmod.pfk tests/test_if.pfk \
		tests/test_math.pfk tests/test_string.pfk tests/test_logical.pfk \
		tests/test_locals.pfk tests/test_calls.pfk; do \
		echo "--- $$t"; \
		./$(BIN) $$t </dev/null || { echo "FAILED: $$t"; exit 1; }; \
	done
	@echo "All tests passed!"
