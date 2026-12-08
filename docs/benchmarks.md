# Velox-AI Benchmarks

These are captured results from the repository's own `make bench` suite. No
numbers in the Velox-AI column are estimates.

## Environment

- **CPU:** AMD EPYC 9V74 80-Core Processor, 2 vCPU exposed to the VM
- **Architecture:** x86_64
- **OS:** Ubuntu 24.04.5 LTS (Noble Numbat)
- **Kernel:** Linux 6.8.0-1070-azure
- **RAM:** 7.8 GiB
- **Compiler/build:** `cc` with `-O2 -DNDEBUG`
- **Network path:** loopback only; Python mock upstreams run locally
- **Load generator:** bundled `bench/loadgen` C11 pthread generator
- **Run date:** 2026-12-08

## Reproduction

```sh
make release && make bench
```

The suite starts local mock upstreams, runs the four scenarios, and prints a
Markdown table. It does not require `wrk`, `oha`, or any external load tool.

## Captured results

```markdown
| # | Scenario | Requests / Conns | Throughput | p50 | p99 | Errors | Notes |
|---|----------|------------------|------------|-----|-----|--------|-------|
| 1 | Proxy overhead vs direct | 10000 | 1733 req/s | 4.64 ms | 13.26 ms | 0.000% | added p50 +1.80 ms, added p99 +2.23 ms |
| 2 | Exact-match cache throughput | 10000 | 7249 req/s | 1.82 ms | 7.03 ms | 0.000% | repeated temperature=0 requests |
| 3 | 429 failover recovery | 500 | 450 req/s | 2.90 ms | 9.56 ms | 0.000% | mean failover latency 6.97 ms |
| 4 | Concurrent SSE streams | 1000 | - | - | - | 0.000% | peak RSS 61.9 MB (VmHWM), hold 3s |
```

Baseline direct-to-upstream p50/p99: **2.84 / 11.03 ms**  
Proxy p50/p99: **4.64 / 13.26 ms**

## Additional startup/memory measurements

Measured separately on the same machine with the release binary and an idle
config:

| Metric | Measured |
|---|---:|
| Cold start to accepting TCP connections | 6 ms (6,054 µs) |
| Idle RSS after boot | 2.2 MB (2,244 KB) |
| Idle VmHWM after boot | 2.2 MB (2,244 KB) |
| Dynamic release binary size | 86,520 bytes |
| Runtime dependencies | libc + pthread (optional OpenSSL only with `USE_TLS=1`) |

## Notes on competitor numbers

This repository does not publish benchmark numbers for LiteLLM/FastAPI that it
did not measure itself. To compare fairly, run your Python/FastAPI gateway with
the same request mix, upstream mocks, hardware, and load generator. The Velox
column above is exactly reproducible with the command shown.
