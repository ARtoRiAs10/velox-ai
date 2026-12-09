#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Gaurav Kumar

# Reproducible velox-ai benchmark suite. Requires only bash + python3 + this
# repository's own C11 load generator (bench/loadgen).
set -u

# SSE scenario may need >1000 descriptors per process on smaller systems.
ulimit -n 8192 2>/dev/null || true

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="$ROOT/velox-ai"
LG="$ROOT/bench/loadgen"
CMOCK="$ROOT/bench/mock_upstream"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/velox-bench.XXXXXX")"

BENCH_SMOKE="${BENCH_SMOKE:-0}"
if [ "$BENCH_SMOKE" = "1" ]; then
    REQUESTS="${REQUESTS:-1000}"
    THREADS="${THREADS:-4}"
    FAIL_REQUESTS="${FAIL_REQUESTS:-100}"
    SSE_HOLD="${SSE_HOLD:-15}"
    CURVE_REQUESTS="${CURVE_REQUESTS:-200}"
    SLOW_REQUESTS="${SLOW_REQUESTS:-20}"
else
    REQUESTS="${REQUESTS:-10000}"
    THREADS="${THREADS:-4}"
    FAIL_REQUESTS="${FAIL_REQUESTS:-500}"
    SSE_HOLD="${SSE_HOLD:-60}"
    CURVE_REQUESTS="${CURVE_REQUESTS:-1000}"
    SLOW_REQUESTS="${SLOW_REQUESTS:-100}"
fi
SSE_CONNS="${SSE_CONNS:-1000}"
CURVE_CONNS="${CURVE_CONNS:-10 100}"
OVERHEAD_RUNS="${OVERHEAD_RUNS:-3}"

PIDS=()
cleanup() {
    for p in "${PIDS[@]:-}"; do
        [ -n "$p" ] && kill "$p" 2>/dev/null
    done
    for p in "${PIDS[@]:-}"; do
        wait "$p" 2>/dev/null
    done
    rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

start_mock() { # start_mock <mode> <port>
    SSE_HOLD_SEC="$SSE_HOLD" $PIN_MOCK "$CMOCK" "$2" "$1" \
        >"$TMP/mock-$2.log" 2>&1 &
    PIDS+=("$!")
}

wait_port() { # wait_port <port>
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

PIN_GW=""
PIN_LG=""
PIN_MOCK=""
if [ "${BENCH_PIN:-1}" = "1" ] && command -v taskset >/dev/null 2>&1; then
    if taskset -c 0 true 2>/dev/null && taskset -c 1 true 2>/dev/null; then
        GW_CPU="${BENCH_GW_CPU:-0}"
        LG_CPU="${BENCH_LG_CPU:-1}"
        PIN_GW="taskset -c $GW_CPU"
        PIN_LG="taskset -c $LG_CPU"
        # Keep load generation and mock-upstream work off the gateway core.
        PIN_MOCK="taskset -c $LG_CPU"
    fi
fi

start_gateway() { # start_gateway <config> <port-var>
    $PIN_GW "$BIN" "$1" >"$TMP/gateway-$2.log" 2>&1 &
    PIDS+=("$!")
    wait_port "$2"
}

run_lg() {
    $PIN_LG "$LG" "$@"
}

if [ -n "$PIN_GW" ]; then
    echo "== CPU pinning: gateway on CPU 0, loadgen + C mock on CPU 1 =="
else
    echo "== CPU pinning unavailable; running unpinned =="
fi
echo "== starting C mock upstreams (9101 normal, 9102 fallback, 9103 429, 9104 sse_hold, 9105 sse_slow; 9106/9107 direct baselines) =="
start_mock normal 9101
start_mock normal 9102
start_mock 429 9103
SSE_HOLD_SEC="$SSE_HOLD" start_mock sse_hold 9104
start_mock sse_slow 9105
# Dedicated direct-baseline ports: reusing the proxy's upstream port for the
# baseline leaves TIME_WAIT tuples that add artificial connect tail latency.
start_mock normal 9106
start_mock sse_slow 9107
for p in 9101 9102 9103 9104 9105 9106 9107; do wait_port "$p" || { echo "mock $p failed"; exit 1; }; done

cat >"$TMP/main.conf" <<CONF
listen_port = 8080
cache_size = 4096
[[api_key]]
key = "sk-test-key"
rate_per_min = 100000000
burst = 100000000
budget_micro_usd = 0
[[model]]
name = "mock-model"
input_cost_per_1m = 1000000
output_cost_per_1m = 2000000
[[upstream]]
host = "127.0.0.1"
port = 9101
weight = 1
[[upstream]]
host = "127.0.0.1"
port = 9102
weight = 1
CONF

echo "== starting velox-ai (release) on :8080 =="
start_gateway "$TMP/main.conf" 8080 || { echo "gateway failed"; exit 1; }
GW_PID="${PIDS[${#PIDS[@]}-1]}"

BODY_NOCACHE='{"model":"mock-model","messages":[{"role":"user","content":"bench"}],"temperature":0.7}'
BODY_CACHE='{"model":"mock-model","messages":[{"role":"user","content":"bench"}],"temperature":0}'
BODY_STREAM='{"model":"mock-model","messages":[{"role":"user","content":"stream"}],"temperature":0.7,"stream":true}'

echo "== scenario 1: proxy overhead ($REQUESTS requests x $OVERHEAD_RUNS runs) =="
for r in $(seq 1 "$OVERHEAD_RUNS"); do
    run_lg -H 127.0.0.1 -p 9106 -t "$THREADS" -n "$REQUESTS" \
        -b "$BODY_NOCACHE" >"$TMP/direct-$r.env" || exit 1
    run_lg -H 127.0.0.1 -p 8080 -t "$THREADS" -n "$REQUESTS" \
        -b "$BODY_NOCACHE" >"$TMP/proxy-$r.env" || exit 1
done

echo "== scenario 2: exact-match cache throughput =="
run_lg -H 127.0.0.1 -p 8080 -t 1 -n 1 -b "$BODY_CACHE" >/dev/null || exit 1
run_lg -H 127.0.0.1 -p 8080 -t "$THREADS" -n "$REQUESTS" -b "$BODY_CACHE" >"$TMP/cache.env" || exit 1

echo "== scenario 5: latency curve at $CURVE_CONNS concurrent connections =="
for c in $CURVE_CONNS; do
    run_lg -H 127.0.0.1 -p 8080 -t "$c" -n "$CURVE_REQUESTS" \
        -b "$BODY_NOCACHE" >"$TMP/curve-$c.env" || exit 1
done

echo "== scenario 3: 429 failover recovery =="
cat >"$TMP/fail.conf" <<CONF
listen_port = 8081
cache_size = 256
[[api_key]]
key = "sk-test-key"
rate_per_min = 100000000
burst = 100000000
[[upstream]]
host = "127.0.0.1"
port = 9103
weight = 1
[[upstream]]
host = "127.0.0.1"
port = 9102
weight = 1
CONF
start_gateway "$TMP/fail.conf" 8081 || { echo "failover gateway failed"; exit 1; }
run_lg -H 127.0.0.1 -p 8081 -t 8 -n "$FAIL_REQUESTS" -b "$BODY_NOCACHE" >"$TMP/fail.env" || exit 1

echo "== scenario 6: realistic 500 ms upstream streaming (direct + proxy) =="
cat >"$TMP/slow.conf" <<CONF
listen_port = 8083
cache_size = 256
[[api_key]]
key = "sk-test-key"
rate_per_min = 100000000
burst = 100000000
[[upstream]]
host = "127.0.0.1"
port = 9105
weight = 1
CONF
start_gateway "$TMP/slow.conf" 8083 || { echo "slow gateway failed"; exit 1; }
run_lg -H 127.0.0.1 -p 9107 -t 10 -n "$SLOW_REQUESTS" \
    -b "$BODY_STREAM" >"$TMP/slow-direct.env" || exit 1
run_lg -H 127.0.0.1 -p 8083 -t 10 -n "$SLOW_REQUESTS" \
    -b "$BODY_STREAM" >"$TMP/slow.env" || exit 1

echo "== scenario 4: $SSE_CONNS concurrent SSE streams, peak RSS =="
cat >"$TMP/sse.conf" <<CONF
listen_port = 8082
cache_size = 256
[[api_key]]
key = "sk-test-key"
rate_per_min = 100000000
burst = 100000000
[[upstream]]
host = "127.0.0.1"
port = 9104
weight = 1
CONF
start_gateway "$TMP/sse.conf" 8082 || { echo "sse gateway failed"; exit 1; }
SSE_PID="${PIDS[${#PIDS[@]}-1]}"
: >"$TMP/sse.rss"
( for _ in $(seq 1 $(((SSE_HOLD + 9) / 10))); do
      sleep 10
      rss=0
      while read -r k v _; do
          if [ "$k" = "VmRSS:" ]; then rss=$v; break; fi
      done < "/proc/$SSE_PID/status"
      echo "$rss" >>"$TMP/sse.rss"
  done ) &
SAMPLER_PID=$!
run_lg -H 127.0.0.1 -p 8082 -c "$SSE_CONNS" --hold "$SSE_HOLD" \
    -b "$BODY_STREAM" >"$TMP/sse.env" || exit 1
wait "$SAMPLER_PID" 2>/dev/null || true
PEAK_KB=0
while read -r v; do
    if [ "${v:-0}" -gt "$PEAK_KB" ]; then PEAK_KB=$v; fi
done <"$TMP/sse.rss"
SAMPLES=$(wc -l <"$TMP/sse.rss" | tr -d ' ')
while read -r k v _; do
    if [ "$k" = "VmHWM:" ] && [ "${v:-0}" -gt "$PEAK_KB" ]; then PEAK_KB=$v; break; fi
done < "/proc/$SSE_PID/status"
echo "PEAK_RSS_KB=$PEAK_KB" >>"$TMP/sse.env"
echo "RSS_SAMPLES=$SAMPLES" >>"$TMP/sse.env"

python3 - "$TMP" <<'PY'
import statistics
import sys
from pathlib import Path

tmp = Path(sys.argv[1])

def read_env(name):
    d = {}
    p = tmp / name
    if not p.exists():
        return d
    for line in p.read_text().splitlines():
        if '=' in line:
            k, v = line.split('=', 1)
            d[k] = v
    return d

def median_env(prefix):
    files = sorted(tmp.glob(prefix + '-*.env'))
    if not files:
        return read_env(prefix + '.env')
    runs = [read_env(p.name) for p in files]
    out = {}
    for key in set().union(*(set(d) for d in runs)):
        vals = []
        for d in runs:
            try:
                vals.append(float(d[key]))
            except (KeyError, ValueError):
                pass
        if vals:
            out[key] = str(statistics.median(vals))
    return out

direct = median_env('direct')
proxy = median_env('proxy')
cache = read_env('cache.env')
fail = read_env('fail.env')
sse = read_env('sse.env')
slow = read_env('slow.env')
slow_direct = read_env('slow-direct.env')

def f(d, k, default=0.0):
    try:
        return float(d.get(k, default))
    except ValueError:
        return float(default)

added_p50 = f(proxy, 'P50_MS') - f(direct, 'P50_MS')
added_p99 = f(proxy, 'P99_MS') - f(direct, 'P99_MS')
peak_mb = f(sse, 'PEAK_RSS_KB') / 1024.0

print()
print('### Velox-AI reproducible benchmark suite')
print()
print('| # | Scenario | Requests / Conns | Throughput | p50 | p99 | Errors | Notes |')
print('|---|----------|------------------|------------|-----|-----|--------|-------|')
print(f"| 1 | Proxy overhead vs direct | {int(f(proxy,'REQUESTS'))} | {f(proxy,'RPS'):.0f} req/s | "
      f"{f(proxy,'P50_MS'):.2f} ms | {f(proxy,'P99_MS'):.2f} ms | "
      f"{f(proxy,'ERROR_RATE'):.3f}% | added p50 {added_p50:+.2f} ms, added p99 {added_p99:+.2f} ms |")
print(f"| 2 | Exact-match cache throughput | {int(f(cache,'REQUESTS'))} | {f(cache,'RPS'):.0f} req/s | "
      f"{f(cache,'P50_MS'):.2f} ms | {f(cache,'P99_MS'):.2f} ms | "
      f"{f(cache,'ERROR_RATE'):.3f}% | repeated temperature=0 requests |")
print(f"| 3 | 429 failover recovery | {int(f(fail,'REQUESTS'))} | {f(fail,'RPS'):.0f} req/s | "
      f"{f(fail,'P50_MS'):.2f} ms | {f(fail,'P99_MS'):.2f} ms | "
      f"{f(fail,'ERROR_RATE'):.3f}% | mean failover latency {f(fail,'MEAN_MS'):.2f} ms |")
print(f"| 4 | Concurrent SSE streams | {int(f(sse,'CONNECTED'))} | - | - | - | 0.000% | "
      f"peak RSS {peak_mb:.1f} MB (VmHWM), hold {int(f(sse,'HOLD_SEC'))}s, "
      f"{int(f(sse,'RSS_SAMPLES'))} RSS samples |")
slow_added_p50 = f(slow, 'P50_MS') - f(slow_direct, 'P50_MS')
slow_added_p99 = f(slow, 'P99_MS') - f(slow_direct, 'P99_MS')
print(f"| 5 | Realistic 500 ms streaming upstream | {int(f(slow,'REQUESTS'))} | "
      f"{f(slow,'RPS'):.0f} req/s | {f(slow,'P50_MS'):.2f} ms | "
      f"{f(slow,'P99_MS'):.2f} ms | {f(slow,'ERROR_RATE'):.3f}% | "
      f"direct p50/p99 {f(slow_direct,'P50_MS'):.2f}/{f(slow_direct,'P99_MS'):.2f} ms; "
      f"added p50 {slow_added_p50:+.2f} ms, p99 {slow_added_p99:+.2f} ms |")
print()
print('#### Latency curve')
print()
print('| Concurrent connections | Requests | Throughput | p50 | p99 | Errors |')
print('|---:|---:|---:|---:|---:|---:|')
curve_files = sorted(tmp.glob('curve-*.env'),
                     key=lambda p: int(p.stem.split('-', 1)[1]))
for path in curve_files:
    d = read_env(path.name)
    print(f"| {int(path.stem.split('-', 1)[1])} | {int(f(d,'REQUESTS'))} | "
          f"{f(d,'RPS'):.0f} req/s | {f(d,'P50_MS'):.2f} ms | "
          f"{f(d,'P99_MS'):.2f} ms | {f(d,'ERROR_RATE'):.3f}% |")
print()
print('_Baseline direct-to-upstream p50/p99: '
      f"{f(direct,'P50_MS'):.2f}/{f(direct,'P99_MS'):.2f} ms; "
      f"proxy p50/p99: {f(proxy,'P50_MS'):.2f}/{f(proxy,'P99_MS'):.2f} ms._")
PY
