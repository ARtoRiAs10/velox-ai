# Security model

Velox-AI is a small OpenAI-compatible reverse proxy. It is designed to sit in
front of trusted upstream APIs and behind a trusted network boundary, not to be
an internet-facing WAF.

## Trust boundaries

**Trusted**

- `gateway.conf` and the process environment containing provider credentials.
- The operating system, CA trust store, and upstream TLS endpoints when
  `USE_TLS=1` is built and certificate verification is left enabled.
- The local network path to loopback or private upstreams.

**Untrusted**

- Client connections, request lines, headers, bodies, and query strings.
- SSE chunks, JSON fields, and `usage` data returned by upstreams.
- Client-provided model names, prompts, API keys, and token counts.
- Provider error bodies and headers that are proxied to clients.

The gateway validates HTTP framing and bounds every input buffer, but it does
not attempt to sanitize arbitrary JSON semantics or provider content.

## API key hygiene

- Client API keys are compared in memory and are **not written to logs**.
- `/metrics` exports a stable FNV-1a fingerprint such as
  `key_id="4f9c..."`, never the raw key.
- `/dashboard` and `/api/stats` expose aggregate counters only.
- Provider authorization headers come from configuration or environment
  expansion and are never echoed to clients.
- Treat `/metrics`, `/dashboard`, `/api/stats`, and the proxy port as
  administrative surfaces. Put them behind your network policy or a fronting
  proxy if the host is reachable from untrusted networks.

## Input and resource limits

| Limit | Value |
|---|---:|
| Concurrent connections | 4,096 |
| Listen backlog | 4,096 |
| Request/header line buffer | 511 bytes |
| Request path buffer | 1,024 bytes |
| Headers per request | 64 |
| Header name / value | 63 / 511 bytes |
| Request body accepted | 2,048 bytes |
| Upstream response-head buffer | 4,096 bytes |
| Cached response buffer | 16 KiB |
| SSE usage tail retained | 4,096 bytes |
| Per-connection rings | 64 KiB client-in, client-out, upstream-out |
| Connect/TLS timeout | 5 seconds |
| Slow client read timeout | 10 seconds (`VELOX_CLIENT_TIMEOUT_MS` override) |
| Shutdown drain timeout | 5 seconds |

Oversized request headers return `431 Request Header Fields Too Large`.
Ambiguous framing (`Content-Length` plus `Transfer-Encoding`, or unsupported
transfer coding) returns `400 Bad Request`. Request bodies over the accepted
limit return `413 Payload Too Large`. A client that does not complete its
request before the read timeout receives `408 Request Timeout`.

## TLS

Default builds use plaintext upstream connections unless `USE_TLS=1`. With TLS
enabled, Velox-AI uses OpenSSL TLS 1.2+, SNI, hostname verification, and the
system CA store. Never set `tls_insecure_skip_verify = true` outside local
testing.

## Guardrail limitations

The Aho-Corasick guardrail is **best-effort pattern detection and redaction**,
not a DLP, compliance, or security boundary. It can miss:

- secrets split across JSON escapes, concatenation, or field boundaries;
- Unicode homoglyphs, normalization tricks, and encoded payloads;
- secrets split across upstream SSE chunks (only a bounded response tail is
  retained for usage extraction);
- novel secret formats not present in the built-in or configured patterns;
- semantic prompt injection that avoids the configured signatures.

`redact` preserves byte length so framing stays valid; it does not guarantee
that the redacted value is unrecoverable from logs or upstream copies.

## Reporting

Report suspected vulnerabilities privately to the maintainers before public
disclosure. Include the affected version or commit, a minimal reproducer, and
whether TLS was enabled.
