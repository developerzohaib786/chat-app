# Build stage
FROM ubuntu:24.04 AS builder
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential pkg-config libpq-dev librdkafka-dev libhiredis-dev \
        libcurl4-openssl-dev libcjson-dev libssl-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY Makefile ./
COPY src ./src
RUN make

# Production stage
FROM ubuntu:24.04 AS production
RUN apt-get update && apt-get install -y --no-install-recommends \
        libpq5 librdkafka1 libhiredis1.1.0 libcurl4t64 libcjson1 libssl3t64 ca-certificates \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 1001 chat
WORKDIR /app
COPY --from=builder /app/build/chat-server ./chat-server
COPY ca.pem ./ca.pem
COPY spam_patterns.txt ./spam_patterns.txt
USER chat
EXPOSE 3001
CMD ["./chat-server"]
