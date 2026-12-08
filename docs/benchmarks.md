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
- **Network path:** loopback only
- **Upstream:** bundled C11 `bench/mock_upstream` (not the Python test mock)
- **Load generator:** bundled `bench/loadgen` C11 pthread generator
- **CPU pinning:** gateway on CPU 0; load generator and C mock on CPU 1 via
  `taskset`
- **Run date:** 2026-12-08

## Reproduction

```sh
make release && make bench
```

The default suite uses 10,000 requests for the main HTTP scenarios, three
overhead runs aggregated by median, a 60-second 1,000-stream SSE hold, and a
500 ms chunked-streaming upstream. Use `BENCH_SMOKE=1 make bench` for a shorter
run (1,000 requests, 15-second SSE).

## Captured results

```markdown
| # | Scenario | Requests / Conns | Throughput | p50 | p99 | Errors | Notes |
|---|----------|------------------|------------|-----|-----|--------|-------|
| 1 | Proxy overhead vs direct | 10000 | 3297 req/s | 0.83 ms | 5.66 ms | 0.000% | added p50 +0.14 ms, added p99 +4.06 ms; median of 3 runs |
| 2 | Exact-match cache throughput | 10000 | 9110 req/s | 0.32 ms | 2.82 ms | 0.000% | repeated temperature=0 requests |
| 3 | 429 failover recovery | 500 | 1818 req/s | 3.25 ms | 13.18 ms | 0.000% | mean failover latency 3.86 ms |
| 4 | Concurrent SSE streams | 1000 | - | - | - | 0.000% | peak RSS 79.9 MB (VmHWM), hold 60s, 6 RSS samples |
| 5 | Realistic 500 ms streaming upstream | 100 | 20 req/s | 502.83 ms | 509.47 ms | 0.000% | direct p50/p99 502.34/507.47 ms; added p50 +0.49 ms, p99 +2.00 ms |
```

Baseline direct-to-upstream p50/p99: **0.69 / 1.60 ms**

Proxy p50/p99: **0.83 / 5.66 ms**

### Latency curve

```markdown
| Concurrent connections | Requests | Throughput | p50 | p99 | Errors |
|---:|---:|---:|---:|---:|---:|
| 10 | 1000 | 3541 req/s | 2.27 ms | 12.41 ms | 0.000% |
| 100 | 1000 | 3695 req/s | 23.76 ms | 43.93 ms | 0.000% |
```

The curve intentionally stops at 100 concurrent load-generator threads. On a
two-vCPU runner, 1,000 client threads plus a thread per connection in the mock
oversubscribe the load-generator core; that measurement describes the harness,
not proxy capacity. The 1,000-connection figure that remains in this suite is
the SSE hold in scenario 4, which measures peak RSS rather than request
latency.

## Method notes

- The benchmark path uses `bench/mock_upstream.c`, a C11 mock, instead of the
  Python test mock. The Python mock's GIL made the upstream, rather than the
  proxy, the dominant source of overhead variance.
- Direct baselines use dedicated mock ports (9106 for HTTP, 9107 for the slow
  stream). Reusing the proxy's upstream port for the baseline leaves loopback
  `TIME_WAIT` tuples that add artificial connect-tail latency.
- The overhead scenario uses four load-generator threads, which keeps the
  single pinned load-generator/mock core from being oversubscribed. Across
  repeated runs, added p50 stayed below 0.6 ms and added p99 stayed in the
  low-single-digit millisecond range. p50 is stable; p99 on a two-vCPU loopback
  VM is the noisier statistic, which is why the table reports the median of
  three runs.
- The slow-stream scenario writes five SSE chunks with four 125 ms gaps
  (~500 ms total). Its direct baseline confirms the ~500 ms is upstream time,
  not proxy-added latency.

## Additional startup/memory measurements

Measured separately on the same machine with the release binary and an idle
configuration:

| Metric | Measured |
|---|---:|
| Cold start to accepting TCP connections | 7.3 ms (median of 5 runs; range 6.0-8.8 ms) |
| Idle RSS after boot | 2.2 MB (2,252 KB) |
| Idle VmHWM after boot | 2.2 MB (2,252 KB) |
| Dynamic release binary size | 86,752 bytes |
| Static musl release, x86_64, TLS + stripped | 4,517,144 bytes |
| Static musl release, arm64, TLS + stripped | 4,218,792 bytes |
| Runtime dependencies | libc + pthread (optional OpenSSL only with `USE_TLS=1`) |

The 86 KB number is the default dynamic glibc build. Tagged releases build
static musl binaries with OpenSSL enabled; those are several megabytes because
OpenSSL is linked statically. The two static sizes above were produced with the
same commands as `.github/workflows/release.yml`.

## Comparison context

This repository does not publish LiteLLM/FastAPI numbers it did not measure.
`bench/compare_litellm.sh` is provided as an optional apples-to-apples runner
and exits cleanly when LiteLLM is not installed. The architectural difference
is concrete: a Python gateway carries an interpreter, ASGI server, dependency
graph, and framework overhead; Velox-AI runs the proxy, cache, guardrail,
quota, metrics, and dashboard path inside one preallocated C event loop.
