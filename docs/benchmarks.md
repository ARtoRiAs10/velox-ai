# Velox-AI Benchmarks

Captured from the repository's own `make bench` suite. No published Velox-AI
number is an estimate; competitor numbers that this repository has not measured
are not published.

## Environment

- **CPU:** AMD EPYC 9V74 80-Core Processor, 2 vCPU exposed to the VM
- **Architecture:** x86_64
- **OS:** Ubuntu 24.04.5 LTS (Noble Numbat)
- **Kernel:** Linux 6.8.0-1070-azure
- **RAM:** 7.8 GiB
- **Compiler/build:** `cc -O2 -DNDEBUG`, strict C11 warnings enabled
- **Network path:** loopback only; Python mock upstreams run locally
- **Load generator:** bundled `bench/loadgen` C11 pthread generator
- **CPU pinning:** gateway on CPU 0, load generator on CPU 1 via `taskset`
- **Run date:** 2026-12-08

## Reproduction

```sh
make release && make bench
```

The default suite uses 10,000 requests for the main HTTP scenarios, a 60-second
1,000-stream SSE hold, and a 500 ms chunked-streaming upstream. Use
`BENCH_SMOKE=1 make bench` for a shorter run (1,000 requests, 15-second SSE).

## Captured results

```markdown
| # | Scenario | Requests / Conns | Throughput | p50 | p99 | Errors | Notes |
|---|----------|------------------|------------|-----|-----|--------|-------|
| 1 | Proxy overhead vs direct | 10000 | 1613 req/s | 5.15 ms | 17.21 ms | 0.000% | added p50 +2.22 ms, added p99 +5.93 ms |
| 2 | Exact-match cache throughput | 10000 | 7566 req/s | 1.59 ms | 8.39 ms | 0.000% | repeated temperature=0 requests |
| 3 | 429 failover recovery | 500 | 439 req/s | 3.83 ms | 8.72 ms | 0.000% | mean failover latency 7.97 ms |
| 4 | Concurrent SSE streams | 1000 | - | - | - | 0.000% | peak RSS 67.5 MB (VmHWM), hold 60s, 6 RSS samples |
| 5 | Realistic 500 ms streaming upstream | 100 | 14 req/s | 628.63 ms | 1631.22 ms | 0.000% | chunked SSE, 4 x 125 ms server delays |
```

Baseline direct-to-upstream p50/p99: **2.94 / 11.28 ms**

Proxy p50/p99: **5.15 / 17.21 ms**

### Latency curve

```markdown
| Concurrent connections | Requests | Throughput | p50 | p99 | Errors |
|---:|---:|---:|---:|---:|---:|
| 10 | 1000 | 712 req/s | 5.99 ms | 18.38 ms | 0.000% |
| 100 | 1000 | 224 req/s | 5.84 ms | 2734.98 ms | 0.000% |
| 1000 | 1000 | 8 req/s | 1036.99 ms | 119541.31 ms | 4.100% |
```

The 100/1,000-connection curve is intentionally left as measured. At these
levels the local Python mock upstream and 1,000-thread load generator become
the bottleneck; the 1,000-connection row includes failed/non-2xx requests and
very long tail latency. Do not read that row as a clean proxy-capacity limit.
The main scenarios above are the fairer proxy comparison because they use a
fixed thread pool.

## Additional startup/memory measurements

Measured separately on the same machine with the release binary and an idle
configuration:

| Metric | Measured |
|---|---:|
| Cold start to accepting TCP connections | 5.5 ms (5,541 µs) |
| Idle RSS after boot | 2.0 MB (2,092 KB) |
| Idle VmHWM after boot | 2.0 MB (2,092 KB) |
| Dynamic release binary size | 86,752 bytes |
| Runtime dependencies | libc + pthread (optional OpenSSL only with `USE_TLS=1`) |

## Comparison context

This repository does not publish LiteLLM/FastAPI numbers it did not measure.
`bench/compare_litellm.sh` is provided as an optional apples-to-apples runner
and exits cleanly when LiteLLM is not installed. The architectural difference
is concrete: a Python gateway carries an interpreter, ASGI server, dependency
graph, and framework overhead; Velox-AI runs the proxy, cache, guardrail,
quota, metrics, and dashboard path inside one preallocated C event loop.
