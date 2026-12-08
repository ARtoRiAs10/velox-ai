#!/usr/bin/env bash
# velox-ai end-to-end integration test (offline, no real API keys).
# Requires: bash, curl, python3.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="$ROOT/velox-ai"
CONF="$ROOT/gateway.conf"
MOCK="$ROOT/tests/mock_upstream.py"
LOGDIR="$ROOT/tests"
mkdir -p "$LOGDIR"

PRIMARY_PORT=9001
FALLBACK_PORT=9002
GATEWAY_PORT=8080

pass=0
fail=0

ok()   { echo "  [pass] $*"; pass=$((pass+1)); }
no()   { echo "  [FAIL] $*"; fail=$((fail+1)); }

cleanup() {
    for p in "${VPID:-}" "${VPID2:-}" "${VPID3:-}" "${VPID4:-}" \
             "${MPID1:-}" "${MPID2:-}" "${MPID3:-}" "${MPID4:-}"; do
        [ -n "$p" ] && kill "$p" 2>/dev/null
    done
}
trap cleanup EXIT

wait_for() {  # wait_for <port>
    local p=$1 i
    for i in $(seq 1 50); do
        if curl -s --max-time 12 -o /dev/null --max-time 1 "http://127.0.0.1:$p/" 2>/dev/null; then
            return 0
        fi
        sleep 0.1
    done
    return 1
}

echo "== build debug =="
make -C "$ROOT" clean >/dev/null 2>&1
make -C "$ROOT" debug >"$LOGDIR/build.log" 2>&1 || {
    echo "BUILD FAILED:"; cat "$LOGDIR/build.log"; exit 1;
}
ok "debug build (ASan/UBSan) clean"

echo "== start mock upstreams =="
MODE=normal python3 "$MOCK" "$PRIMARY_PORT" >"$LOGDIR/mock1.log" 2>&1 &
MPID1=$!
MODE=normal python3 "$MOCK" "$FALLBACK_PORT" >"$LOGDIR/mock2.log" 2>&1 &
MPID2=$!
sleep 0.8

echo "== start velox-ai =="
"$BIN" "$CONF" >"$LOGDIR/gateway.log" 2>&1 &
VPID=$!
sleep 1.0
if ! kill -0 "$VPID" 2>/dev/null; then
    echo "gateway exited early:"; cat "$LOGDIR/gateway.log"; exit 1;
fi
ok "gateway running on :$GATEWAY_PORT"

GW="http://127.0.0.1:$GATEWAY_PORT"
BODY='{"model":"mock-model","messages":[{"role":"user","content":"hello"}],"temperature":0}'

echo "== Test 1: normal request proxied =="
HTTP=$(curl -s --max-time 12 -o "$LOGDIR/t1.body" -w "%{http_code}" \
    -H "Content-Type: application/json" -d "$BODY" "$GW/v1/chat/completions")
if [ "$HTTP" = "200" ] && grep -q "mock reply" "$LOGDIR/t1.body"; then ok "normal 200"; else no "normal 200 (got $HTTP)"; cat "$LOGDIR/t1.body"; fi

echo "== Test 2: exact-match cache hit (temperature 0) =="
curl -s --max-time 12 -o /dev/null -H "Content-Type: application/json" -d "$BODY" "$GW/v1/chat/completions" >/dev/null
curl -s --max-time 12 -D "$LOGDIR/t2.headers" -o /dev/null -H "Content-Type: application/json" -d "$BODY" "$GW/v1/chat/completions" >/dev/null
if grep -qi "X-Velox-Cache: HIT" "$LOGDIR/t2.headers"; then ok "cache HIT on second request"; else no "cache HIT"; cat "$LOGDIR/t2.headers"; fi

echo "== Test 3: SSE streaming pass-through =="
: > "$LOGDIR/t3.headers"
SBODY='{"model":"mock-model","messages":[{"role":"user","content":"hello"}],"temperature":0.7,"stream":true}'
HTTP=$(curl -s --max-time 12 -D "$LOGDIR/t3.headers" -o "$LOGDIR/t3.body" -w "%{http_code}" \
    -H "Content-Type: application/json" \
    -d "$SBODY" "$GW/v1/chat/completions")
if [ "$HTTP" = "200" ] && grep -qi "text/event-stream" "$LOGDIR/t3.headers" \
   && grep -q "Hello" "$LOGDIR/t3.body" && grep -q "DONE" "$LOGDIR/t3.body"; then
    ok "SSE stream pass-through"
else
    no "SSE stream (got $HTTP)"; cat "$LOGDIR/t3.body"
fi

echo "== Test 4: 429 fallback (primary 429, fallback healthy) =="
MODE=429 python3 "$MOCK" 9003 >"$LOGDIR/mock3.log" 2>&1 &
MPID3=$!
sleep 0.7
cat > "$LOGDIR/conf_429.conf" <<EOF
listen_port = 8081
cache_size = 64
[[api_key]]
key = "sk-test-key"
rate_per_min = 1000
burst = 100
[[upstream]]
host = "127.0.0.1"
port = 9003
weight = 1
[[upstream]]
host = "127.0.0.1"
port = 9002
weight = 1
EOF
"$BIN" "$LOGDIR/conf_429.conf" >"$LOGDIR/gateway429.log" 2>&1 &
VPID2=$!
sleep 1.0
HTTP=$(curl -s --max-time 12 -o "$LOGDIR/t4.body" -w "%{http_code}" \
    -H "Content-Type: application/json" -d "$BODY" "http://127.0.0.1:8081/v1/chat/completions")
if [ "$HTTP" = "200" ] && grep -q "mock reply" "$LOGDIR/t4.body"; then ok "429 fallback"; else no "429 fallback (got $HTTP)"; cat "$LOGDIR/t4.body"; fi
kill "$VPID2" 2>/dev/null; kill "$MPID3" 2>/dev/null

echo "== Test 5: 503 fallback =="
MODE=503 python3 "$MOCK" 9003 >"$LOGDIR/mock4.log" 2>&1 &
MPID4=$!
sleep 0.7
cat > "$LOGDIR/conf_503.conf" <<EOF
listen_port = 8082
cache_size = 64
[[api_key]]
key = "sk-test-key"
rate_per_min = 1000
burst = 100
[[upstream]]
host = "127.0.0.1"
port = 9003
weight = 1
[[upstream]]
host = "127.0.0.1"
port = 9002
weight = 1
EOF
"$BIN" "$LOGDIR/conf_503.conf" >"$LOGDIR/gateway503.log" 2>&1 &
VPID3=$!
sleep 1.0
HTTP=$(curl -s --max-time 12 -o "$LOGDIR/t5.body" -w "%{http_code}" \
    -H "Content-Type: application/json" -d "$BODY" "http://127.0.0.1:8082/v1/chat/completions")
if [ "$HTTP" = "200" ] && grep -q "mock reply" "$LOGDIR/t5.body"; then ok "503 fallback"; else no "503 fallback (got $HTTP)"; cat "$LOGDIR/t5.body"; fi
kill "$VPID3" 2>/dev/null; kill "$MPID4" 2>/dev/null

echo "== Test 6: /metrics =="
HTTP=$(curl -s --max-time 12 -o "$LOGDIR/t6.body" -w "%{http_code}" "$GW/metrics")
if [ "$HTTP" = "200" ] && grep -q "velox_requests_total" "$LOGDIR/t6.body" \
   && grep -q "velox_cache_hit_ratio" "$LOGDIR/t6.body"; then ok "metrics endpoint"; else no "metrics endpoint (got $HTTP)"; cat "$LOGDIR/t6.body"; fi

echo "== Test 7: gateway rate limit 429 =="
cat > "$LOGDIR/conf_rl.conf" <<EOF
listen_port = 8083
cache_size = 64
[[api_key]]
key = "sk-rl-key"
rate_per_min = 0
burst = 0
[[upstream]]
host = "127.0.0.1"
port = 9002
weight = 1
EOF
"$BIN" "$LOGDIR/conf_rl.conf" >"$LOGDIR/gatewayrl.log" 2>&1 &
VPID4=$!
sleep 1.0
HTTP=$(curl -s --max-time 12 -o /dev/null -w "%{http_code}" \
    -H "Content-Type: application/json" -d "$BODY" "http://127.0.0.1:8083/v1/chat/completions")
if [ "$HTTP" = "429" ]; then ok "gateway 429 rate limit"; else no "gateway 429 (got $HTTP)"; fi
kill "$VPID4" 2>/dev/null

echo
echo "================ RESULTS ================"
echo "passed: $pass"
echo "failed: $fail"
if [ "$fail" -gt 0 ]; then exit 1; fi
exit 0
