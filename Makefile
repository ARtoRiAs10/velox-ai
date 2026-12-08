# velox-ai — production-grade OpenAI-compatible LLM reverse proxy (pure C11)
#
#   make            # release build
#   make debug      # ASan + UBSan debug build
#   make bench      # release build + run benchmarks
#   make test       # run integration tests
#   make clean

CC      ?= cc
CFLAGS  := -std=c11 -D_POSIX_C_SOURCE=200809L \
           -Wall -Wextra -Werror -Wshadow -Wpedantic
RELFLAGS := -O2 -DNDEBUG
DBGFLAGS := -g -O0 -fsanitize=address,undefined -DDEBUG

PREFIX   ?= /usr/local
BINDIR   := $(PREFIX)/bin

SRC      := src/main.c src/config.c src/http_parser.c src/ratelimit.c \
            src/cache.c src/slab.c src/ring.c src/upstream.c \
            src/worker.c src/metrics.c src/velox.c
OBJ      := $(SRC:.c=.o)
LIB_SRC  := $(filter-out src/main.c,$(SRC))
HDRS     := include/velox.h include/config.h include/http_parser.h \
            include/ratelimit.h include/cache.h include/slab.h include/ring.h \
            include/upstream.h include/worker.h include/metrics.h

BIN      := velox-ai
TESTS    := tests/integration.sh
UNIT_BIN := tests/unit_test

.PHONY: all release debug clean install test unit bench

all: release

release: clean
release: CFLAGS += $(RELFLAGS)
release: $(BIN)

debug: clean
debug: CFLAGS += $(DBGFLAGS)
debug: $(BIN)

$(BIN): $(OBJ) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(OBJ) -lpthread -lm

src/%.o: src/%.c $(HDRS)
	$(CC) $(CFLAGS) -Iinclude -c $< -o $@

install: release
	install -D -m 0755 $(BIN) $(DESTDIR)$(BINDIR)/$(BIN)

unit: CFLAGS += $(DBGFLAGS)
unit: $(UNIT_BIN)
	@./$(UNIT_BIN)

$(UNIT_BIN): tests/unit_test.c $(LIB_SRC) $(HDRS)
	$(CC) $(CFLAGS) -Iinclude -o $@ tests/unit_test.c $(LIB_SRC) -lpthread -lm

test: debug
	@$(MAKE) --no-print-directory unit
	@bash $(TESTS)

bench: release
	@bash tests/bench.sh

clean:
	rm -f $(OBJ) $(BIN) $(UNIT_BIN) tests/*.log tests/*.out tests/*.sock 2>/dev/null
	find src tests -name '*.o' -delete 2>/dev/null || true
