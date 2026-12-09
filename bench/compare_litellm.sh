#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 Gaurav Kumar

# Optional apples-to-apples load comparison against a local LiteLLM proxy.
# Skips cleanly when LiteLLM or the repository load generator is absent.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LG="$ROOT/bench/loadgen"
TARGET="${LITELLM_URL:-http://127.0.0.1:4000}"
REQUESTS="${REQUESTS:-2000}"
THREADS="${THREADS:-16}"

if ! command -v litellm >/dev/null 2>&1; then
    echo "compare_litellm: litellm not on PATH; skipping"
    exit 0
fi
if [ ! -x "$LG" ]; then
    echo "compare_litellm: $LG not built; run 'make bench' first"
    exit 0
fi

hostport="${TARGET#http://}"
hostport="${hostport#https://}"
hostport="${hostport%%/*}"
host="${hostport%%:*}"
port="${hostport##*:}"
[ "$port" = "$host" ] && port=4000

BODY='{"model":"mock-model","messages":[{"role":"user","content":"bench"}],"temperature":0.7}'
echo "== LiteLLM comparison target $TARGET ($REQUESTS requests, $THREADS threads) =="
"$LG" -H "$host" -p "$port" -t "$THREADS" -n "$REQUESTS" -b "$BODY"
