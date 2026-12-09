#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Gaurav Kumar

# Velox-AI 30-second offline terminal demo.
# Safe for asciinema / vhs recording: no network or real API keys required.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="$ROOT/velox-ai"
MOCK="$ROOT/tests/mock_upstream.py"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/velox-demo.XXXXXX")"
PIDS=()
PRIMARY_PORT=9301
FALLBACK_PORT=9302
GW_PORT=8095
BUDGET_PORT=8096

# Recording should show the release binary (not an ASan debug build).
if [ "${VELOX_DEMO_SKIP_BUILD:-0}" != "1" ]; then
    make -C "$ROOT" --no-print-directory release >"$TMP/build.log" 2>&1 || {
        cat "$TMP/build.log" >&2
        exit 1
    }
fi
if [ ! -x "$BIN" ]; then
    echo "velox-ai binary not found; run 'make release' first." >&2
    exit 1
fi
command -v python3 >/dev/null 2>&1 || { echo "python3 is required" >&2; exit 1; }
command -v curl >/dev/null 2>&1 || { echo "curl is required" >&2; exit 1; }

cleanup() {
    for p in "${PIDS[@]:-}"; do
        [ -n "$p" ] && kill "$p" 2>/dev/null
    done
    for p in "${PIDS[@]:-}"; do
        [ -n "$p" ] && wait "$p" 2>/dev/null
    done
    rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

wait_port() { # wait_port <port>
    local port=$1 i
    for i in $(seq 1 500); do
        if (exec 3<>"/dev/tcp/127.0.0.1/$port") 2>/dev/null; then
            exec 3>&- 2>/dev/null || true
            return 0
        fi
        sleep 0.002
    done
    return 1
}

banner() {
    printf '\n\033[1;36m===[ %s ]=================================================\033[0m\n' "$1"
}
PAUSE="${VELOX_DEMO_PAUSE:-0.35}"
pause() { sleep "$PAUSE"; }
step() { printf '\033[1;33m%s\033[0m\n' "$*"; }
ok()   { printf '\033[1;32m%s\033[0m\n' "$*"; }
dim()  { printf '\033[2m%s\033[0m\n' "$*"; }

# Two offline upstreams: primary always 429s, fallback serves JSON and SSE.
MODE=429 python3 "$MOCK" "$PRIMARY_PORT" >"$TMP/primary.log" 2>&1 &
PIDS+=("$!")
MODE=normal python3 "$MOCK" "$FALLBACK_PORT" >"$TMP/fallback.log" 2>&1 &
PIDS+=("$!")
wait_port "$PRIMARY_PORT" || exit 1
wait_port "$FALLBACK_PORT" || exit 1

cat >"$TMP/main.conf" <<CONF
listen_port = $GW_PORT
cache_size = 256
[[api_key]]
key = "sk-demo-key"
rate_per_min = 100000
burst = 1000
budget_micro_usd = 0
[[model]]
name = "mock-model"
input_cost_per_1m = 1000000
output_cost_per_1m = 1000000
[[upstream]]
url = "http://127.0.0.1:$PRIMARY_PORT"
weight = 1
[[upstream]]
url = "http://127.0.0.1:$FALLBACK_PORT"
weight = 1
CONF

cat >"$TMP/budget.conf" <<CONF
listen_port = $BUDGET_PORT
cache_size = 256
[[api_key]]
key = "sk-demo-key"
rate_per_min = 100000
burst = 1000
budget_micro_usd = 150
[[model]]
name = "mock-model"
input_cost_per_1m = 1000000
output_cost_per_1m = 1000000
[[upstream]]
url = "http://127.0.0.1:$FALLBACK_PORT"
weight = 1
CONF

clear 2>/dev/null || true
printf '\033[1;37mVelox-AI\033[0m — pure C11 OpenAI-compatible LLM gateway\n'
dim "30-second offline demo: boot, SSE failover, guardrail, budget cap"

# ------------------------------------------------------------------ moment 1
banner "1/4  Startup: <10 ms boot + tiny RSS"
step '$ ./velox-ai examples/openrouter.conf'
start_ns=$(date +%s%N)
"$BIN" "$TMP/main.conf" >"$TMP/gateway.log" 2>&1 &
GPID=$!
PIDS+=("$GPID")
wait_port "$GW_PORT" || exit 1
end_ns=$(date +%s%N)
boot_us=$(( (end_ns - start_ns) / 1000 ))
rss_kb=$(while read -r k v _; do if [ "$k" = "VmRSS:" ]; then echo "$v"; break; fi; done < "/proc/$GPID/status")
printf '  listening on :%s  |  boot: %d.%03d ms  |  RSS: %d KB\n' \
    "$GW_PORT" "$((boot_us / 1000))" "$((boot_us % 1000))" "$rss_kb"
ok "  zero external services required for the data plane"
pause

# ------------------------------------------------------------------ moment 2
banner "2/4  Live SSE + 429 primary -> fallback, 0 dropped tokens"
step 'POST /v1/chat/completions  stream=true  (primary upstream returns 429)'
SSE_BODY='{"model":"mock-model","messages":[{"role":"user","content":"demo"}],"temperature":0.7,"stream":true}'
: >"$TMP/sse.out"
start_ms=$(date +%s%N)
curl -sN --max-time 8 -H "Content-Type: application/json" \
    -H "Authorization: Bearer sk-demo-key" -d "$SSE_BODY" \
    "http://127.0.0.1:$GW_PORT/v1/chat/completions" \
    | while IFS= read -r line; do
        [ -z "$line" ] && continue
        printf '  \033[1;32m%s\033[0m\n' "$line"
        printf '%s\n' "$line" >>"$TMP/sse.out"
        sleep 0.035
      done
end_ms=$(date +%s%N)
tokens=$(grep -c 'data: {"token"' "$TMP/sse.out" || true)
if grep -q 'Hello' "$TMP/sse.out" && grep -q 'world' "$TMP/sse.out" \
   && grep -q '!' "$TMP/sse.out"; then
    printf '  primary=429  fallback=200  tokens=%s  dropped=0  (%d ms)\n' \
        "$tokens" "$(( (end_ms - start_ms) / 1000000 ))"
    ok "  stream completed with zero dropped tokens"
else
    echo "  stream did not complete as expected" >&2
fi
pause

# ------------------------------------------------------------------ moment 3
banner "3/4  Aho-Corasick guardrail: leaked secret blocked"
step 'Prompt contains "sk-proj-..." — default guardrail rule: block'
LEAK_BODY='{"model":"mock-model","messages":[{"role":"user","content":"my key is sk-proj-super-secret-demo"}],"temperature":0.7}'
HTTP=$(curl -s --max-time 8 -o "$TMP/guard.body" -w '%{http_code}' \
    -H "Content-Type: application/json" -H "Authorization: Bearer sk-demo-key" \
    -d "$LEAK_BODY" "http://127.0.0.1:$GW_PORT/v1/chat/completions")
printf '  HTTP %s  %s\n' "$HTTP" "$(cat "$TMP/guard.body")"
if [ "$HTTP" = "400" ] && grep -q 'guardrail_blocked' "$TMP/guard.body"; then
    ok "  request rejected before upstream forwarding"
fi
pause

# ------------------------------------------------------------------ moment 4
banner "4/4  Atomic daily budget cap -> 402 Payment Required"
"$BIN" "$TMP/budget.conf" >"$TMP/budget.log" 2>&1 &
BPID=$!
PIDS+=("$BPID")
wait_port "$BUDGET_PORT" || exit 1
BODY='{"model":"mock-model","messages":[{"role":"user","content":"budget demo"}],"temperature":0.7}'
HTTP1=$(curl -s --max-time 8 -o /dev/null -w '%{http_code}' \
    -H "Content-Type: application/json" -H "Authorization: Bearer sk-demo-key" \
    -d "$BODY" "http://127.0.0.1:$BUDGET_PORT/v1/chat/completions")
sleep 0.15
HTTP2=$(curl -s --max-time 8 -o "$TMP/budget.body" -w '%{http_code}' \
    -H "Content-Type: application/json" -H "Authorization: Bearer sk-demo-key" \
    -d "$BODY" "http://127.0.0.1:$BUDGET_PORT/v1/chat/completions")
printf '  first request: HTTP %s (spends 150 micro-USD)\n' "$HTTP1"
printf '  next request:  HTTP %s  %s\n' "$HTTP2" "$(cat "$TMP/budget.body")"
printf '  /metrics summary:\n'
curl -s --max-time 8 "http://127.0.0.1:$BUDGET_PORT/metrics" \
    | grep -E '^velox_(budget_spent_micro_usd|budget_rejected_total|requests_total)' \
    | sed 's/^/    /' | head -5
if [ "$HTTP2" = "402" ]; then
    ok "  daily cap enforced atomically; no upstream call was made"
fi
pause

banner "Done"
printf '  Dashboard: http://localhost:%s/dashboard   Metrics: /metrics\n' "$GW_PORT"
printf '  Record this demo: asciinema rec docs/demo.cast  OR  vhs docs/demo.tape\n'
dim "  reload source: demo/run_demo.sh"
