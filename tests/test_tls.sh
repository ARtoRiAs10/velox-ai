#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Gaurav Kumar

# Local HTTPS upstream test: self-signed cert, non-blocking TLS proxy, JSON+SSE.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="$ROOT/velox-ai"
MOCK="$ROOT/tests/mock_tls_upstream.py"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/velox-tls.XXXXXX")"
TLS_PORT=9443
GW_PORT=8090
MPID=""
GPID=""
pass=0
fail=0

ok() { echo "  [pass] $*"; pass=$((pass+1)); }
no() { echo "  [FAIL] $*"; fail=$((fail+1)); }

cleanup() {
    [ -n "$GPID" ] && kill "$GPID" 2>/dev/null
    [ -n "$MPID" ] && kill "$MPID" 2>/dev/null
    [ -n "$GPID" ] && wait "$GPID" 2>/dev/null
    [ -n "$MPID" ] && wait "$MPID" 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

wait_port() {
    local port=$1 i
    for i in $(seq 1 100); do
        if (exec 3<>"/dev/tcp/127.0.0.1/$port") 2>/dev/null; then
            exec 3>&- 2>/dev/null || true
            return 0
        fi
        sleep 0.05
    done
    return 1
}

command -v openssl >/dev/null 2>&1 || { echo "openssl is required"; exit 1; }
command -v python3 >/dev/null 2>&1 || { echo "python3 is required"; exit 1; }
command -v curl >/dev/null 2>&1 || { echo "curl is required"; exit 1; }

echo "== generate self-signed TLS certificate =="
openssl req -x509 -newkey rsa:2048 -sha256 -nodes \
    -keyout "$TMP/key.pem" -out "$TMP/cert.pem" -days 1 \
    -subj "/CN=localhost" \
    -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" \
    >"$TMP/openssl.log" 2>&1 || { cat "$TMP/openssl.log"; exit 1; }
ok "certificate generated"

echo "== start local HTTPS mock =="
python3 "$MOCK" "$TLS_PORT" "$TMP/cert.pem" "$TMP/key.pem" \
    >"$TMP/mock.log" 2>&1 &
MPID=$!
wait_port "$TLS_PORT" || { cat "$TMP/mock.log"; exit 1; }
ok "HTTPS mock listening on :$TLS_PORT"

cat >"$TMP/gateway.conf" <<CONF
listen_port = $GW_PORT
cache_size = 64
tls_insecure_skip_verify = true
[[api_key]]
key = "sk-tls-test"
rate_per_min = 100000
burst = 1000
budget_micro_usd = 0
[[model]]
name = "mock-model"
input_cost_per_1m = 1000000
output_cost_per_1m = 2000000
[[upstream]]
url = "https://localhost:$TLS_PORT"
weight = 1
CONF

echo "== start velox-ai (TLS enabled) =="
"$BIN" "$TMP/gateway.conf" >"$TMP/gateway.log" 2>&1 &
GPID=$!
sleep 0.8
if ! kill -0 "$GPID" 2>/dev/null; then
    cat "$TMP/gateway.log"
    exit 1
fi
ok "gateway running on :$GW_PORT"

GW="http://127.0.0.1:$GW_PORT"
JSON_BODY='{"model":"mock-model","messages":[{"role":"user","content":"tls"}],"temperature":0.7}'
SSE_BODY='{"model":"mock-model","messages":[{"role":"user","content":"tls"}],"temperature":0.7,"stream":true}'

echo "== TLS JSON proxy =="
HTTP=$(curl -s --max-time 15 -o "$TMP/json.body" -w "%{http_code}" \
    -H "Content-Type: application/json" -H "Authorization: Bearer sk-tls-test" \
    -d "$JSON_BODY" "$GW/v1/chat/completions")
if [ "$HTTP" = "200" ] && grep -q "mock TLS reply" "$TMP/json.body"; then
    ok "JSON over upstream TLS"
else
    no "JSON over upstream TLS (got $HTTP)"; cat "$TMP/json.body"
fi

echo "== TLS SSE proxy =="
HTTP=$(curl -s --max-time 15 -o "$TMP/sse.body" -w "%{http_code}" \
    -H "Content-Type: application/json" -H "Authorization: Bearer sk-tls-test" \
    -d "$SSE_BODY" "$GW/v1/chat/completions")
if [ "$HTTP" = "200" ] && grep -q "Hello" "$TMP/sse.body" \
   && grep -q "DONE" "$TMP/sse.body"; then
    ok "SSE over upstream TLS"
else
    no "SSE over upstream TLS (got $HTTP)"; cat "$TMP/sse.body"
fi

echo "== TLS teardown / sanitizer check =="
kill "$GPID" 2>/dev/null
wait "$GPID" 2>/dev/null
GPID=""
kill "$MPID" 2>/dev/null
wait "$MPID" 2>/dev/null
MPID=""
if grep -Eq "LeakSanitizer|AddressSanitizer|runtime error" "$TMP/gateway.log"; then
    no "sanitizer reports clean teardown"; grep -E "Sanitizer|runtime error" "$TMP/gateway.log" | head -20
else
    ok "sanitizer reports clean teardown"
fi

echo
echo "================ TLS RESULTS ================"
echo "passed: $pass"
echo "failed: $fail"
[ "$fail" -eq 0 ] && exit 0
exit 1
