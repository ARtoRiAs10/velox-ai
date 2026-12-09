# velox-ai

**A sub-millisecond, small-footprint OpenAI-compatible LLM reverse proxy in pure C11.**

[![CI](https://github.com/ARtoRiAs10/velox-ai/actions/workflows/ci.yml/badge.svg)](https://github.com/ARtoRiAs10/velox-ai/actions/workflows/ci.yml)
[![License: AGPLv3](https://img.shields.io/badge/license-AGPLv3-blue.svg)](LICENSE)
[![Commercial License](https://img.shields.io/badge/license-Commercial-green.svg)](COMMERCIAL-LICENSE.md)
[![C11](https://img.shields.io/badge/language-C11-blue.svg)](#build-and-test)
[![Zero deps](https://img.shields.io/badge/runtime-libc%20%2B%20pthread-success.svg)](#build-and-test)

Route OpenRouter, OpenAI-compatible gateways, vLLM, or Ollama traffic through a
single C binary with `epoll`/`EPOLLET`, exact-match caching, 429/5xx failover,
rate limits, atomic budget caps, best-effort secret-pattern guardrails,
optional TLS, Prometheus metrics, and an embedded live dashboard.

![Velox-AI demo: boot, SSE failover, guardrail, budget cap](docs/demo.gif)

> Offline terminal demo recorded from `demo/run_demo.sh` with VHS. No network,
> real providers, or API keys required. Regenerate with
> `make release && vhs docs/demo.tape`.

## Scope

Velox-AI is an **OpenAI-compatible passthrough with failover and operational
controls — not a format translator**. It forwards request bodies to upstream
endpoints that speak the same OpenAI-style chat-completions API. It does not
translate Anthropic Messages, Gemini, or other native request formats into
OpenAI JSON. Provider-specific HTTP details such as base paths, `Host`, and
upstream `Authorization` headers are rewritten by configuration.

## Quickstart (60 seconds)

```sh
make USE_TLS=1
export OPENROUTER_API_KEY="sk-or-v1-..."
export VELOX_CLIENT_KEY="sk-local-agent-key"
./velox-ai examples/openrouter.conf
```

Point an OpenAI-compatible client at `http://127.0.0.1:8080/v1` with
`Authorization: Bearer $VELOX_CLIENT_KEY`, or test it directly:

```sh
curl -s http://127.0.0.1:8080/v1/chat/completions \
  -H "Authorization: Bearer $VELOX_CLIENT_KEY" \
  -H "Content-Type: application/json" \
  -d '{"model":"openai/gpt-4o","messages":[{"role":"user","content":"hello"}],"temperature":0}'
```

Open the live dashboard at <http://localhost:8080/dashboard>. Prometheus metrics
are at `/metrics`; a compact JSON snapshot is at `/api/stats`.

For a local zero-provider-key setup, start Ollama and use:

```sh
./velox-ai examples/ollama.conf
```

## Features

- **Pure C11 runtime** — default build needs only libc + pthread; `USE_TLS=1`
  adds OpenSSL only for upstream HTTPS and mTLS-capable CA verification.
- **Preallocated hot path** — connection rings, request buffers, cache storage,
  usage tails, and guardrail state are sized at startup. Forwarding performs
  **no allocations in the hot path outside OpenSSL** TLS calls.
- **Epoll edge-triggered event loop** with incremental HTTP/1.1 parsing,
  chunked framing, SSE pass-through, and bounded buffers.
- **Exact-match LRU cache** for deterministic `temperature: 0` completions.
- **Failover** across healthy upstreams on `429`/`5xx`, with circuit-breaker
  cooldown and pre-first-byte failover only.
- **Rate limits and atomic budgets** — token buckets per client key, per-model
  pricing, usage extraction, byte-estimate fallback, and `402` cutoff.
- **Best-effort guardrails** — Aho-Corasick secret/prompt-injection signatures,
  Luhn/SSN checks, and in-place length-preserving redaction. This is not a compliance or DLP control.
- **Observability** — Prometheus `/metrics`, `/api/stats`, `/dashboard`, active
  SSE/RSS counters, failover and budget-rejection counters.
- **Hostile-input hardening** — bounded headers/bodies, `431`/`413`/`408`
  rejection, `Content-Length` + `Transfer-Encoding` smuggling rejection, and
  libFuzzer + ASan/UBSan/TSan coverage.

## Build and test

```sh
make                    # release, libc + pthread only
make USE_TLS=1          # add verified upstream HTTPS
make debug              # ASan + UBSan
make test-sanitize      # sanitizer unit + hostile-input + integration suite
make test-tsan          # TSan concurrency tests
make fuzz-smoke         # 15s per libFuzzer harness, logs in /tmp
make bench              # reproducible benchmark suite
make static CC=musl-gcc LDFLAGS="-static"
```

The compiler policy is strict: `-Wall -Wextra -Wconversion -Wshadow -Werror
-Wpedantic`.

Latest `make fuzz-smoke` run on the reference machine (15-second budget per
harness, timings include sanitizer startup/shutdown):

| Harness | Wall time | Executions | Crashes |
|---|---:|---:|---:|
| `fuzz_http_parser` | 16 s | 207,168 | 0 |
| `fuzz_json_usage` | 17 s | 2,866,210 | 0 |
| `fuzz_sse_tail` | 16 s | 931,071 | 0 |

The default `make` binary is about **86 KB** because it links the system libc
dynamically. Tagged releases also publish static musl binaries for x86_64 and
arm64; those are several megabytes because OpenSSL is linked in (measured
sizes are in [`docs/benchmarks.md`](docs/benchmarks.md)).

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

- `${ENV_VAR}` expands at config load time.
- `url = "https://host[/base/path]"` sets TLS, port 443, and the path prefix.
- `authorization` overrides the client's `Authorization` header per upstream.
- TLS verification is on by default. Only use
  `tls_insecure_skip_verify = true` for local self-signed testing.
- Prices are explicit micro-dollars per 1M tokens. See
  [`docs/pricing.md`](docs/pricing.md) for updates, unknown-model fallback, and
  the concurrency bound.

Guardrail rules support `block` and `redact`:

```ini
[[guardrail]]
pattern = "my-internal-secret-prefix"
rule = "internal_secret"
action = "block"
```

## Observability

- `GET /metrics` — Prometheus exposition with request, cache, failover, budget,
  estimated-usage, guardrail, active SSE, provider latency, and process metrics.
- `GET /api/stats` — JSON snapshot with uptime, RPS, cache hit ratio, active
  connections/SSE, fallback count, guardrail blocks, budget rejections,
  per-provider percentiles, and RSS.
- `GET /dashboard` — embedded dark-mode dashboard with KPI cards and SVG
  sparklines; polls every 1000 ms.
- Client API keys are never emitted raw by the metrics/dashboard surfaces; the
  budget metric uses a stable fingerprint.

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

## Limitations and non-goals

- **OpenAI-compatible pass-through only** — no request/response schema
  translation between provider formats.
- **Not a DLP or compliance system** — guardrails are best-effort pattern matching and
  redaction. They can miss escaped, split, encoded, or homoglyph secrets, and
  secrets split across upstream SSE chunks. Only a bounded response tail is
  retained for usage extraction, so a split secret can cross that boundary.
- **Budget estimates when usage is missing** — if a provider omits `usage` in a
  streamed response, or disconnects mid-stream, Velox-AI charges a deterministic
  byte estimate (`response bytes / 4`). That keeps budgets bounded but is
  approximate; provider-side billing remains authoritative. See
  [`docs/pricing.md`](docs/pricing.md).
- **No multi-process sharding** — one process owns one event loop and one
  in-memory cache/budget table. Hot reload is supported; scale horizontally by
  running multiple processes behind a fronting load balancer.
- **No persistence** — cache and budget counters reset on restart.
- **No built-in authentication server** — client keys come from
  `gateway.conf`/environment; TLS termination for clients is expected from a
  fronting proxy.
- **No provider price auto-discovery** — pricing is explicit configuration.
- **No upstream WebSocket or non-HTTP transports.**

## Security and benchmarks

- [Security model, limits, and guardrail caveats](SECURITY.md)
- [Reproducible benchmarks and captured environment](docs/benchmarks.md)
- [Pricing and budget accounting](docs/pricing.md)

Quick benchmark shape on the repository's own loopback suite: proxy overhead
is measured against a direct upstream, cache throughput is measured separately,
and 1,000 concurrent SSE streams are sampled for peak RSS. All published
numbers are captured from `make release && make bench`; competitor numbers that
we did not measure ourselves are not published.

## Docker

```sh
docker build -t velox-ai .
docker run --rm -p 8080:8080 -v "$PWD/examples:/etc/velox-ai" velox-ai /etc/velox-ai/ollama.conf

# HTTPS upstream support (larger image because static OpenSSL is linked):
docker build --build-arg USE_TLS=1 -t velox-ai:tls .
```

The default image is a multi-stage Alpine build copied into `scratch` and stays
under 2 MB. System CA certificates are always included; pass
`--build-arg USE_TLS=1` to enable verified upstream HTTPS.

## License

Velox-AI is dual-licensed under **AGPL-3.0-only** or a **commercial license**.
AGPLv3 is suitable for open-source projects and services that can meet its
source-disclosure obligations. A commercial license is available for
proprietary SaaS, embedding in closed products, and deployments that cannot
accept AGPLv3 obligations. See [`LICENSE`](LICENSE) and
[`COMMERCIAL-LICENSE.md`](COMMERCIAL-LICENSE.md).

SPDX identifier:

```text
AGPL-3.0-only
```

Outside code contributions are not accepted until a CLA process exists; see
[`CONTRIBUTING.md`](CONTRIBUTING.md). Issues, bug reports, and benchmark
results are welcome. The Velox-AI name and logo are not licensed under the
AGPL; see [`TRADEMARK.md`](TRADEMARK.md). Third-party notices are in
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

## More documents

- [`docs/benchmarks.md`](docs/benchmarks.md) — benchmark environment and output
- [`docs/pricing.md`](docs/pricing.md) — pricing and budget accounting
- [`docs/demo.tape`](docs/demo.tape) — reproducible VHS recording
- [`examples/openrouter.conf`](examples/openrouter.conf) — hosted provider example
- [`examples/ollama.conf`](examples/ollama.conf) — zero-provider-key local example
- [`SECURITY.md`](SECURITY.md) — threat model and limits
- [`COMMERCIAL-LICENSE.md`](COMMERCIAL-LICENSE.md) — commercial terms overview
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — contribution policy
- [`TRADEMARK.md`](TRADEMARK.md) — name and logo policy
- [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) — third-party components
