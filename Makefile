# velox-ai — production-grade OpenAI-compatible LLM reverse proxy (pure C11)
#
#   make                    # zero-dependency release build
#   make USE_TLS=1          # optional OpenSSL upstream HTTPS
#   make debug              # ASan + UBSan debug build
#   make test               # sanitizer unit + integration tests
#   make test-tls USE_TLS=1 # local HTTPS upstream test
#   make bench              # release build + benchmarks
#   make static             # static binary (use CC=musl-gcc for musl)
#   make clean

CC      ?= cc
CFLAGS  := -std=c11 -D_POSIX_C_SOURCE=200809L \
           -Wall -Wextra -Werror -Wshadow -Wpedantic
LDFLAGS ?=
USE_TLS ?= 0
LDLIBS  := -lpthread -lm
ifeq ($(USE_TLS),1)
CFLAGS  += -DVELOX_USE_TLS
LDLIBS  += -lssl -lcrypto
endif

RELFLAGS := -O2 -DNDEBUG
DBGFLAGS := -g -O0 -fsanitize=address,undefined -DDEBUG

PREFIX   ?= /usr/local
BINDIR   := $(PREFIX)/bin

SRC      := src/main.c src/config.c src/http_parser.c src/ratelimit.c \
            src/cache.c src/slab.c src/ring.c src/upstream.c \
            src/worker.c src/metrics.c src/budget.c src/guardrail.c \
            src/exporter.c src/tls.c src/velox.c
OBJ      := $(SRC:.c=.o)
LIB_SRC  := $(filter-out src/main.c,$(SRC))
HDRS     := include/velox.h include/config.h include/http_parser.h \
            include/ratelimit.h include/cache.h include/slab.h include/ring.h \
            include/upstream.h include/worker.h include/metrics.h \
            include/budget.h include/guardrail.h include/exporter.h \
            include/tls.h include/ui_assets.h

BIN      := velox-ai
ARCH     ?= $(shell uname -m)
STATIC_BIN := velox-ai-linux-$(ARCH)
TESTS    := tests/integration.sh
UNIT_BINS := tests/unit_test tests/test_budget tests/test_guardrail

.PHONY: all release debug clean install test test-tls unit bench static

all: release

release: clean
release: CFLAGS += $(RELFLAGS)
release: $(BIN)

debug: clean
debug: CFLAGS += $(DBGFLAGS)
debug: $(BIN)

$(BIN): $(OBJ) $(HDRS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

src/%.o: src/%.c $(HDRS)
	$(CC) $(CFLAGS) -Iinclude -c $< -o $@

install: release
	install -D -m 0755 $(BIN) $(DESTDIR)$(BINDIR)/$(BIN)

unit: CFLAGS += $(DBGFLAGS)
unit: $(UNIT_BINS)
	@for t in $(UNIT_BINS); do \
		echo "== $$t =="; \
		./$$t || exit $$?; \
	done

$(UNIT_BINS): CFLAGS += $(DBGFLAGS)

tests/unit_test: tests/unit_test.c $(LIB_SRC) $(HDRS)
	$(CC) $(CFLAGS) -Iinclude -o $@ tests/unit_test.c $(LIB_SRC) $(LDLIBS)

tests/test_budget: tests/test_budget.c src/budget.c $(HDRS)
	$(CC) $(CFLAGS) -Iinclude -o $@ tests/test_budget.c src/budget.c $(LDLIBS)

tests/test_guardrail: tests/test_guardrail.c src/guardrail.c $(HDRS)
	$(CC) $(CFLAGS) -Iinclude -o $@ tests/test_guardrail.c src/guardrail.c $(LDLIBS)

test: debug
	@$(MAKE) --no-print-directory unit
	@bash $(TESTS)

ifeq ($(USE_TLS),1)
test-tls: debug
	@bash tests/test_tls.sh
else
test-tls:
	@echo "error: run 'make test-tls USE_TLS=1'"; exit 1
endif

static:
	@$(MAKE) --no-print-directory clean
	@$(MAKE) --no-print-directory release CC="$(CC)" USE_TLS="$(USE_TLS)" \
		LDFLAGS="$(LDFLAGS) -static"
	cp $(BIN) $(STATIC_BIN)
	@echo "built $(STATIC_BIN)"

bench:
	@$(MAKE) --no-print-directory release
	@$(MAKE) --no-print-directory bench/loadgen
	@bash bench/run_bench.sh

bench/loadgen: bench/loadgen.c
	$(CC) $(CFLAGS) -O2 -Iinclude -o $@ bench/loadgen.c -lpthread

clean:
	rm -f $(OBJ) $(BIN) $(UNIT_BINS) bench/loadgen velox-ai-linux-* \
		tests/*.log tests/*.out tests/*.sock 2>/dev/null
	find src tests -name '*.o' -delete 2>/dev/null || true
