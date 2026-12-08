# syntax=docker/dockerfile:1
FROM alpine:3.20 AS build

# Default image is plaintext-upstream and stays under 2 MB. Build with
# --build-arg USE_TLS=1 to link static OpenSSL and enable upstream HTTPS.
ARG USE_TLS=0
RUN apk add --no-cache gcc musl-dev make ca-certificates \
    && if [ "$USE_TLS" = "1" ]; then \
         apk add --no-cache openssl-dev openssl-libs-static; \
       fi
WORKDIR /src
COPY Makefile ./
COPY include ./include
COPY src ./src
COPY examples ./examples

RUN make static CC=gcc USE_TLS="$USE_TLS" LDFLAGS="-static -Wl,--gc-sections" \
        OPTFLAGS="-ffunction-sections -fdata-sections" \
    && strip velox-ai-linux-*

FROM scratch

COPY --from=build /etc/ssl/certs/ca-certificates.crt \
                  /etc/ssl/certs/ca-certificates.crt
COPY --from=build /src/velox-ai-linux-* /velox-ai
COPY examples/ollama.conf /etc/velox-ai/gateway.conf

EXPOSE 8080
ENTRYPOINT ["/velox-ai"]
CMD ["/etc/velox-ai/gateway.conf"]
