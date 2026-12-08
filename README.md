# velox-ai

**Sub-millisecond, zero-allocation OpenAI-compatible LLM gateway in pure C11.**

[![CI](https://github.com/ARtoRiAs10/velox-ai/actions/workflows/ci.yml/badge.svg)](https://github.com/ARtoRiAs10/velox-ai/actions/workflows/ci.yml)
[![License: AGPLv3](https://img.shields.io/badge/license-AGPLv3-blue.svg)](LICENSE)
[![Commercial License](https://img.shields.io/badge/license-Commercial-green.svg)](COMMERCIAL_LICENSE.md)
[![C11](https://img.shields.io/badge/language-C11-blue.svg)](#architecture)
[![Zero deps](https://img.shields.io/badge/runtime-libc%20%2B%20pthread-success.svg)](#build-and-test)

Route OpenRouter, OpenAI, Anthropic, vLLM, or Ollama traffic through a single
small C binary with `epoll`/`EPOLLET`, exact-match caching, 429/5xx failover,
rate limits, atomic budget caps, an Aho-Corasick PII/secret guardrail, optional
non-blocking TLS, Prometheus metrics, and an embedded live dashboard.

![Velox-AI demo: boot, SSE failover, guardrail, budget cap](docs/demo.gif)

> Offline terminal demo recorded from `demo/run_demo.sh` with VHS. No network,
> real providers, or API keys required. Regenerate the GIF with
> `make release && vhs docs/demo.tape`.

## Why Velox-AI

- **Pure C11, no runtime surprises** — default build uses only libc + pthread.
- **Zero-allocation forwarding path** — connection rings, request bodies, cache
  buffers, usage tails, budget tables, and guardrail state are preallocated.
- **Single small binary** — dynamic release measured at **86,520 bytes**;
  static musl builds for x86_64 and arm64 are published on tags.
- **Production provider support** — HTTPS with SNI, hostname verification,
  system CA roots, and env-backed upstream authorization.
- **Operational features built in** — failover, quotas, guardrails, metrics,
  `/api/stats`, and `/dashboard` without a sidecar.

## Benchmarks

### Measured on this machine

Run captured on **2026-12-08** with the repository's own `make bench` suite:

- **CPU:** AMD EPYC 9V74 80-Core Processor, **2 vCPU** exposed to the VM
- **OS:** Ubuntu 24.04.5 LTS (Noble Numbat)
- **Kernel:** Linux 6.8.0-1070-azure, x86_64
- **RAM:** 7.8 GiB
- **Build:** release `-O2 -DNDEBUG`
- **Load generator:** bundled C11 `bench/loadgen`, loopback mock upstreams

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

Additional startup/memory measurements on the same machine:

| Metric | Velox-AI measured |
|---|---:|
| Cold start to accepting TCP connections | **6 ms** (6,054 µs) |
| Idle RSS after boot | **2.2 MB** (2,244 KB) |
| 1,000 concurrent SSE peak RSS | **61.9 MB** (`VmHWM`) |
| Dynamic release binary | **86,520 bytes** |
| Runtime dependencies | libc + pthread; optional OpenSSL with `USE_TLS=1` |

### Comparison context

| Metric | Velox-AI (measured) | Typical Python/FastAPI LLM gateway |
|---|---:|---|
| Idle RSS | **2.2 MB** | Not measured here* |
| 1k concurrent SSE peak RSS | **61.9 MB** | Not measured here* |
| Added p99 proxy overhead | **+2.23 ms** | Not measured here* |
| Exact-match cache throughput | **7,249 req/s** | Not measured here* |
| Cold start | **6 ms** | Not measured here* |
| Binary size / runtime deps | **86,520 B / libc + pthread** | Python runtime + ASGI server + LiteLLM dependency tree |

\* We intentionally do not publish competitor numbers that we did not measure
ourselves. The architectural difference is still concrete: a Python/FastAPI
gateway carries an interpreter, ASGI server, dependency graph, and application
framework overhead; Velox-AI runs the entire proxy, cache, guardrail, quota,
metrics, and dashboard path inside one preallocated C event loop. Run the same
request mix and load generator against your LiteLLM deployment for a fair
apples-to-apples comparison.

### Reproduce with one command

```sh
make release && make bench
```

Full captured output and environment details: [`docs/benchmarks.md`](docs/benchmarks.md).

## Architecture

- **`epoll` + `EPOLLET` worker loop** (`src/worker.c`) with edge-triggered
  socket state, incremental HTTP parsing, and upstream failover.
- **Zero-malloc connection slabs and fixed rings** — connection context,
  request body, output rings, usage tail, and cache buffers are allocated at
  startup, not during request forwarding or SSE streaming.
- **Exact-match LRU cache** for deterministic `temperature: 0` completions.
- **Upstream pool** with round-robin selection, circuit breaker cooldown, and
  `429`/`5xx` fallback to the next healthy provider.
- **Aho-Corasick guardrail** built once at startup for secret prefixes and
  prompt-injection signatures, plus linear Luhn card and SSN detection.
  Supports `block` (`400`) and in-place `redact` without changing byte length.
- **Atomic micro-dollar budgets** — per-key `_Atomic uint64_t` spend counters,
  per-model pricing, usage extraction from final JSON or SSE chunks, and
  `402 Payment Required` cutoff.
- **Non-blocking upstream HTTPS** with `USE_TLS=1`: OpenSSL TLS 1.2+,
  `SSL_set_tlsext_host_name`, `SSL_set1_host`, system CA verification, and
  `WANT_READ`/`WANT_WRITE` epoll interest toggling.
- **Observability** — Prometheus `/metrics`, compact `/api/stats`, and an
  embedded zero-CDN `/dashboard` with live SVG sparklines.

## Quickstart

### Static binary

```sh
curl -L https://github.com/ARtoRiAs10/velox-ai/releases/latest/download/velox-ai-linux-x86_64 -o velox-ai
chmod +x velox-ai
```

### Build with upstream HTTPS

```sh
make USE_TLS=1
export OPENROUTER_API_KEY="sk-or-v1-..."
export VELOX_CLIENT_KEY="sk-local-agent-key"
./velox-ai examples/openrouter.conf
```

Then point your coding agent at:

```text
Base URL: http://localhost:8080/v1
API key:  $VELOX_CLIENT_KEY
```

Open the live dashboard:

<http://localhost:8080/dashboard>

`examples/openrouter.conf` uses OpenRouter over verified HTTPS as primary and a
local vLLM/Ollama endpoint at `http://127.0.0.1:8000/v1` as fallback.

### Zero-dependency build

```sh
make            # release, libc + pthread only
make debug      # ASan + UBSan
make test       # sanitizer unit tests + live integration suite
make bench      # release build + reproducible benchmarks
make static CC=musl-gcc LDFLAGS="-static"
```

## Configuration

```ini
listen_port = 8080
cache_size = 1024
tls_insecure_skip_verify = false

[[api_key]]
key = "${VELOX_CLIENT_KEY}"
rate_per_min = 600
burst = 60
budget_micro_usd = 100000000   # 0 = unlimited

[[model]]
name = "anthropic/claude-3.5-sonnet"
input_cost_per_1m = 3000000
output_cost_per_1m = 15000000

[[upstream]]
url = "https://openrouter.ai/api/v1"
authorization = "Bearer ${OPENROUTER_API_KEY}"
weight = 1

[[upstream]]
url = "http://127.0.0.1:8000/v1"
weight = 1
```

- `${ENV_VAR}` is expanded at config load time.
- `url = "https://host[/base/path]"` sets TLS, port 443, and the path prefix.
- `authorization` overrides the client's `Authorization` header per upstream.
- `Host:` is rewritten for the selected provider.
- TLS verification is on by default; only use
  `tls_insecure_skip_verify = true` for local self-signed testing.

Guardrail rules support `block` and `redact`:

```ini
[[guardrail]]
pattern = "my-internal-secret-prefix"
rule = "internal_secret"
action = "block"
```

## Observability

- `GET /metrics` — Prometheus exposition with request, cache, failover, budget,
  guardrail, active SSE, and per-provider latency metrics.
- `GET /api/stats` — compact JSON snapshot including uptime, RPS, cache hit %,
  active connections/SSE streams, fallback count, guardrail blocks, budget
  rejections, per-provider p50/p99, and process RSS.
- `GET /dashboard` — embedded dark-mode dashboard, polls every 1000 ms, renders
  KPI cards and inline SVG sparklines.

## Testing

```sh
make test                 # default build: zero external libraries
make test USE_TLS=1      # TLS-enabled build + integration suite
make test-tls USE_TLS=1  # local self-signed HTTPS upstream JSON + SSE test
```

The test suite covers parser edge cases, cache LRU behavior, rate limits,
budgets, overlapping Aho-Corasick matches, Luhn/SSN detection, redaction, live
`402`/`400` responses, metrics, dashboard/stats, and TLS JSON/SSE proxying.

## Demo

```sh
./demo/run_demo.sh
```

The offline demo shows startup latency/RSS, live SSE streaming with
primary-`429` → fallback recovery, guardrail blocking of a leaked `sk-proj-`
key, and a daily budget cap returning `402 Payment Required`.

Regenerate the README GIF from the repository root (requires VHS and ffmpeg):

```sh
make release && vhs docs/demo.tape
```

## License

Velox-AI is **dual-licensed**:

- **GNU Affero General Public License v3.0 only (AGPL-3.0-only)** — for
  open-source projects, internal evaluation, and services that comply with
  AGPLv3 source-disclosure obligations. See [`LICENSE`](LICENSE).
- **Commercial License** — for proprietary or closed-source SaaS, embedding in
  commercial products, enterprise deployments, and SLAs without AGPLv3
  source-disclosure obligations. See
  [`COMMERCIAL_LICENSE.md`](COMMERCIAL_LICENSE.md).

SPDX identifier for the dual-licensed source:

```text
AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
```

For commercial licensing: `licensing@your-domain.com` or open a GitHub
Discussions thread.

## More documents

- [`docs/benchmarks.md`](docs/benchmarks.md) — exact benchmark environment and
  captured output
- [`docs/demo.tape`](docs/demo.tape) — reproducible VHS recording of the
  terminal demo
- [`docs/show_hn.md`](docs/show_hn.md) — launch draft
- [`examples/openrouter.conf`](examples/openrouter.conf) — production provider
  example
- [`COMMERCIAL_LICENSE.md`](COMMERCIAL_LICENSE.md) — commercial terms overview
