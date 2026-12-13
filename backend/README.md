# chat-microservice (C)

C port of the `chat-microservice` from scalable-nodejs-backend-for-leaderboard-sphere.
Same REST API, same Socket.IO events, same Postgres tables, same Redis -> Kafka -> Postgres pipeline.

Run the commands below from this folder. For a ready-made database and Kafka, use `docker compose up` in the project root.

## Build & run (Docker, recommended)
    docker build -t chat-c .
    docker run --env-file .env -p 3001:3001 chat-c

Local build on Ubuntu 24.04: `apt install build-essential pkg-config libpq-dev librdkafka-dev libhiredis-dev libcurl4-openssl-dev libcjson-dev libssl-dev && make && ./build/chat-server`
(Debian 12's hiredis has no TLS, so use Ubuntu 24.04 / Debian 13 for `rediss://`.)

Copy `.env.example` to `.env`. Create tables with `psql "$DATABASE_URL" -f sql/schema.sql` (not needed if the Node service's migrations already ran).

## API
- `GET /` health text
- `GET /api/messages/room/:roomName` (newest 200), `/room/:roomName/last`, `/room/:roomId/info`
- `GET /api/stats` pipeline counters of every running instance
- `GET /api/messages/room/:roomName/search?q=words` messages containing all the words, newest 50
- `POST /api/cloudinary/upload` (multipart, field `file`, 100 MB, same MIME whitelist)
- Socket.IO: `join:room`, `leave:room`, `event:message` -> `room:joined`, `room:error`, `message`, `spam:timeout` `{room, reason, seconds}` (blocked phrases: `spam_patterns.txt`)

## Differences from the Node service
- Bounded queues: 503 when 1024 requests are waiting. When Redis/Kafka fall behind, the server stops reading chat sockets instead of dropping messages.
- 100 rooms (`room1`..`room100`) unless `CHAT_ROOMS` is set. Messages are saved in batches, keyed in Kafka by room.
- **WebSocket transport only.** Client: `io(url, { transports: ['websocket'] })`. EIO=4 only.
- Secrets come from env (the Node source hardcoded the Redis URL; rotate it).
- Failed Kafka->DB saves are retried 3x (10 s apart) instead of pausing the consumer.
- No `REDIS_URL`: local broadcast only. No `KAFKA_BROKERS`: nothing is persisted.
- Unsupported upload type -> 400 JSON, oversize -> 413 (Node returned a generic 500).

## Layout
`server.c` edge-triggered epoll loop, HTTP, WebSocket framing, worker pool | `sio.c` Engine.IO/Socket.IO | `routes.c` REST + multipart |
`db.c` libpq | `redis.c` hiredis pub/sub | `kafka.c` librdkafka | `outbound.c` Redis+Kafka publish thread fed by `ring.h` (lock-free) | `affinity.c` core pinning | `cloudinary.c` libcurl

## OS concepts
See [OS_CONCEPTS.md](OS_CONCEPTS.md). Tests: `make test`, `make tsan`, `node tests/smoke.js` (server running).

## DAA concepts
Rabin-Karp spam filter and inverted-index search: see [DAA_CONCEPTS.md](DAA_CONCEPTS.md). Benchmark: `make bench`.
