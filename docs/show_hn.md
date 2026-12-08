# Show HN: Velox-AI – OpenAI-compatible LLM gateway in C11 (86 KB, 2 MB idle)

I built Velox-AI because most LLM gateways sit behind an interpreter, an ASGI
server, and a dependency tree before they forward a request. It is a single
C11 `epoll`/`EPOLLET` process with preallocated rings, an exact-match cache,
429/5xx failover, token buckets, atomic budget caps, best-effort secret-pattern
guardrails, optional verified upstream TLS, Prometheus metrics, and an embedded
dashboard.

Measured on the repository's own loopback suite: **2.0 MB idle RSS**, **~5.5 ms
cold start to accepting TCP**, 1,000 concurrent SSE streams around **67 MB peak
RSS**, and a **86,752-byte dynamic release binary**. The forwarding path makes
no allocations in the hot path outside OpenSSL TLS calls. The caches, rings,
request bodies, usage tails, and guardrail state are sized at startup.

It is not just a happy-path proxy. CI runs ASan/UBSan and TSan suites, the
parser/JSON/SSE code has libFuzzer harnesses, hostile input is covered by live
tests (`431` oversized headers, `408` Slowloris timeout, `413` oversized body,
`Content-Length` + `Transfer-Encoding` smuggling), and release builds are
static musl for x86_64 and arm64. Guardrails are deliberately described as
**best-effort pattern blocking/redaction**, not a compliance or DLP control.

Scope: this is an **OpenAI-compatible passthrough with failover**, not a format
translator. If your provider speaks OpenAI-style chat completions, it can sit
in front of it. If you need Anthropic Messages ↔ OpenAI translation, use a
translator or ask me for the planned adapter work.

Benchmarks: https://github.com/ARtoRiAs10/velox-ai/blob/main/docs/benchmarks.md  
Security model: https://github.com/ARtoRiAs10/velox-ai/blob/main/SECURITY.md

Feedback question: what would make you comfortable putting a small C proxy in
front of your LLM traffic — more conformance tests, observability, or deployment
examples?

---

## Author-only FAQ

**Why not Envoy or NGINX + Lua?** Those are excellent general-purpose proxies,
but LLM traffic adds SSE framing, usage extraction, per-key budgets, provider
failover, and cache semantics. I wanted those in one small process with a
predictable memory ceiling and no Lua/JIT or sidecar stack.

**Why not Rust?** Rust is a great fit for this problem. I chose C11 to keep the
binary and runtime model minimal and to make the allocation/ownership rules
explicit in one event loop. The tradeoff is that safety depends on fuzzing,
sanitizers, static analysis, and strict compiler warnings, all of which are in
CI.

**Is C safe on the internet?** The parser and protocol states are bounded and
fuzzed, but this is still a small C codebase and should sit behind your normal
network boundary, TLS terminator, and monitoring. Security reports are welcome.

**Why AGPL?** AGPL keeps improvements to the proxy available when it is offered
as a service. Teams that cannot meet those obligations can buy a commercial
license without source-disclosure requirements.
