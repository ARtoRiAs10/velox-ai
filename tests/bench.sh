#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Gaurav Kumar

# Lightweight local benchmark: cache-friendly deterministic requests through
# the gateway against the offline mock upstream. Requires curl + python3.
set -eu
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
N="${N:-1000}"
MODE=normal python3 "$ROOT/tests/mock_upstream.py" 9001 >/tmp/velox_bench_mock.log 2>&1 &
MPID=$!
cleanup() { kill "${VPID:-}" "$MPID" 2>/dev/null || true; }
trap cleanup EXIT
sleep 0.5
"$ROOT/velox-ai" "$ROOT/gateway.conf" >/tmp/velox_bench_gw.log 2>&1 &
VPID=$!
sleep 0.7
BODY='{"model":"mock-model","messages":[{"role":"user","content":"hello"}],"temperature":0}'
# Warm the exact-match cache.
curl -s -o /dev/null -H 'Content-Type: application/json' -d "$BODY" \
    http://127.0.0.1:8080/v1/chat/completions
start=$(date +%s%N)
for _ in $(seq 1 "$N"); do
    curl -s -o /dev/null -H 'Content-Type: application/json' -d "$BODY" \
        http://127.0.0.1:8080/v1/chat/completions
done
end=$(date +%s%N)
elapsed_ns=$((end - start))
rps=$(( N * 1000000000 / (elapsed_ns > 0 ? elapsed_ns : 1) ))
echo "bench: $N requests in $((elapsed_ns / 1000000)) ms (~$rps req/s, cache hits)"
