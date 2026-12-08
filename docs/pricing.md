# Pricing and budget accounting

Velox-AI does not fetch provider price lists at runtime. Prices are explicit
configuration values, expressed in **micro-dollars per 1M tokens** (1 USD =
1,000,000 micro-USD).

```ini
[[model]]
name = "anthropic/claude-3.5-sonnet"
input_cost_per_1m = 3000000
output_cost_per_1m = 15000000
```

## Where the rates come from

Copy the public list price from the provider whose upstream you actually call,
then convert dollars to micro-dollars by multiplying by 1,000,000. Keep the
model name **exactly** as it appears in the client request and provider
response. Re-check prices when a provider changes its rate card.

## Updating rates

1. Edit the `[[model]]` blocks in `gateway.conf` (or the file passed on the
   command line).
2. Send `SIGHUP` to the gateway to hot-reload configuration.
3. Verify `/metrics` after the reload. Existing spend counters are reset only
   when the process restarts; a reload reinitializes the budget table.

## Unknown models and missing usage

- If a response model has no matching `[[model]]` entry and at least one model
  is configured, Velox-AI uses the **first configured model's prices**.
- If no model is configured, no cost is charged.
- If a provider omits `usage` in a streamed response, Velox-AI charges a
  deterministic byte estimate: `completion_tokens = response_body_bytes / 4`
  (rounded up to at least 1 token), priced as output tokens. This increments
  `velox_budget_estimated_total`.
- If the upstream disconnects mid-stream before a final usage chunk arrives,
  the bytes already forwarded are charged with the same estimate.

## Concurrency bound

`budget_check()` atomically reserves one micro-dollar of admission capacity
per in-flight request. The reservation is converted into actual spend when the
response completes, or released on cache hits, local rejections, and failed
requests. With per-request cost `C`, the aggregate counter can exceed the
configured cap by at most:

```text
budget_micro_usd + (in_flight_requests * max(0, C - 1))
```

For the common case where each completed request costs at least one
micro-dollar, concurrent admission cannot push the counter past the cap. The
multi-threaded test in `tests/test_budget.c` exercises this bound.

The cap is a **local accounting guardrail**, not an upstream billing control.
Provider-side billing remains authoritative.
