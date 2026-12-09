# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Gaurav Kumar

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
           -Wall -Wextra -Wconversion -Werror -Wshadow -Wpedantic
LDFLAGS ?=
USE_TLS ?= 0
LDLIBS  := -lpthread -lm
ifeq ($(USE_TLS),1)
CFLAGS  += -DVELOX_USE_TLS
LDLIBS  += -lssl -lcrypto
endif

OPTFLAGS ?=
RELFLAGS := -O2 -DNDEBUG $(OPTFLAGS)
DBGFLAGS := -g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer -DDEBUG
TSANFLAGS := -g -O1 -fsanitize=thread -fno-omit-frame-pointer -DDEBUG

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
HOSTILE_BIN := tests/test_hostile
TSAN_BIN := tests/test_tsan
FUZZ_BINS := fuzz/fuzz_http_parser fuzz/fuzz_json_usage fuzz/fuzz_sse_tail
FUZZ_CFLAGS := -std=c11 -D_POSIX_C_SOURCE=200809L -g -O1 -Iinclude \
               -fsanitize=fuzzer,address,undefined
FUZZ_TIME ?= 15

.PHONY: all release debug clean install test test-sanitize test-tsan test-tls \
        unit hostile bench static fuzz-smoke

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
unit: $(UNIT_BINS) $(HOSTILE_BIN)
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

tests/test_hostile: tests/test_hostile.c src/http_parser.c $(HDRS)
	$(CC) $(CFLAGS) -Iinclude -o $@ tests/test_hostile.c src/http_parser.c $(LDLIBS)

hostile: $(HOSTILE_BIN)
	@./$(HOSTILE_BIN) ./velox-ai

tests/test_tsan: tests/test_tsan.c src/budget.c src/ratelimit.c src/velox.c $(HDRS)
	$(CC) $(CFLAGS) $(TSANFLAGS) -Iinclude -o $@ tests/test_tsan.c \
		src/budget.c src/ratelimit.c src/velox.c $(LDLIBS)

test-tsan: clean
	@$(MAKE) --no-print-directory $(TSAN_BIN)
	@if command -v setarch >/dev/null 2>&1; then \
		setarch "$$(uname -m)" -R ./$(TSAN_BIN); \
	else \
		./$(TSAN_BIN); \
	fi

test: debug
	@$(MAKE) --no-print-directory unit hostile
	@VELOX_TEST_SKIP_BUILD=1 bash $(TESTS)

test-sanitize: debug
	@$(MAKE) --no-print-directory unit hostile
	@VELOX_TEST_SKIP_BUILD=1 bash $(TESTS)

fuzz/fuzz_http_parser: fuzz/fuzz_http_parser.c src/http_parser.c $(HDRS)
	clang $(FUZZ_CFLAGS) -o $@ fuzz/fuzz_http_parser.c src/http_parser.c

fuzz/fuzz_json_usage: fuzz/fuzz_json_usage.c src/budget.c $(HDRS)
	clang $(FUZZ_CFLAGS) -o $@ fuzz/fuzz_json_usage.c src/budget.c

fuzz/fuzz_sse_tail: fuzz/fuzz_sse_tail.c src/budget.c $(HDRS)
	clang $(FUZZ_CFLAGS) -o $@ fuzz/fuzz_sse_tail.c src/budget.c

fuzz-smoke: $(FUZZ_BINS)
	@set -eu; for h in $(FUZZ_BINS); do \
		name=$$(basename $$h); log=/tmp/fuzz_$$name.log; \
		start=$$(date +%s); \
		timeout $$(( $(FUZZ_TIME) + 20 )) $$h -max_total_time=$(FUZZ_TIME) \
			-print_final_stats=1 -artifact_prefix=/tmp/ >$$log 2>&1 || { \
			status=$$?; echo "fuzz $$name failed (exit $$status)"; \
			tail -n 40 $$log; exit $$status; }; \
		end=$$(date +%s); \
		runs=$$(grep -o 'stat::number_of_executed_units: [0-9]*' $$log | tail -1 | awk '{print $$2}'); \
		[ -n "$$runs" ] || runs=$$(grep -oE '[0-9]+ runs' $$log | tail -1 | awk '{print $$1}'); \
		echo "$$name: $$((end-start))s, $${runs:-?} executions, 0 crashes"; \
	done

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
	@$(MAKE) --no-print-directory bench/loadgen bench/mock_upstream
	@bash bench/run_bench.sh

bench/loadgen: bench/loadgen.c
	$(CC) $(CFLAGS) -O2 -Iinclude -o $@ bench/loadgen.c -lpthread

bench/mock_upstream: bench/mock_upstream.c
	$(CC) $(CFLAGS) -O2 -o $@ bench/mock_upstream.c -lpthread

clean:
	rm -f $(OBJ) $(BIN) $(UNIT_BINS) $(HOSTILE_BIN) $(TSAN_BIN) $(FUZZ_BINS) \
		bench/loadgen bench/mock_upstream velox-ai-linux-* \
		tests/*.log tests/*.out tests/*.sock \
		2>/dev/null
	find src tests -name '*.o' -delete 2>/dev/null || true
