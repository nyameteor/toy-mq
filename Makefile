# toy-mq
#
#   make                 build the server (debug mode, with sanitizers)
#   make MODE=release    build with optimization and without assertions
#   make unit            build and run the C unit tests
#   make itest           run the Python integration tests (needs uv)
#   make test            unit + integration tests
#   make check-py        ruff and ty on the integration tests
#   make clean
#
# Add WERROR=1 to turn warnings into errors.

MODE ?= debug
CC   ?= gcc

BUILD := build/$(MODE)

WARN    := -Wall -Wextra -Wpedantic -Wshadow -Wconversion
CFLAGS  += -std=c17 -D_GNU_SOURCE $(WARN) -MMD -MP -Isrc
ifeq ($(WERROR),1)
CFLAGS  += -Werror
endif

ifeq ($(MODE),debug)
CFLAGS  += -O0 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
else ifeq ($(MODE),release)
CFLAGS  += -O2 -g -DNDEBUG
else
$(error MODE must be debug or release)
endif

# Everything except main.c and server.c: what the unit tests link against.
CORE_SRC := src/mem.c src/buf.c src/broker.c src/parser.c src/conn.c
CORE_OBJ := $(CORE_SRC:src/%.c=$(BUILD)/%.o)
SRV_OBJ  := $(BUILD)/server.o $(BUILD)/main.o

SERVER := $(BUILD)/mq-server

UNIT_SRC := $(wildcard tests/unit/test_*.c)
UNIT_BIN := $(UNIT_SRC:tests/unit/%.c=$(BUILD)/tests/%)

.PHONY: all unit itest test check-py clean

all: $(SERVER)

$(SERVER): $(CORE_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^

$(BUILD)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/tests/%: tests/unit/%.c $(CORE_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Itests/unit $(LDFLAGS) -o $@ $< $(CORE_OBJ)

unit: $(UNIT_BIN)
	@set -e; for t in $(UNIT_BIN); do echo "== $$t"; $$t; done

itest: $(SERVER)
	MQ_SERVER=$(abspath $(SERVER)) uv run --project tests/integration pytest tests/integration

check-py:
	uv run --project tests/integration ruff check tests/integration
	uv run --project tests/integration ruff format --check tests/integration
	uv run --project tests/integration ty check tests/integration

test: unit itest

clean:
	rm -rf build

-include $(wildcard $(BUILD)/*.d $(BUILD)/tests/*.d)
