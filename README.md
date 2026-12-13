# Chat application (OS + DAA semester project)

| Folder | What it is |
|---|---|
| [`backend/`](backend/README.md) | Chat server in C: REST API and Socket.IO |
| `frontend/` | Next.js web client |

## Run

    docker compose up --build              # :3001 - load balancer, 3 backends, PostgreSQL, Redis, Kafka
    cd frontend && npm install && npm run dev   # web app on http://localhost:3000

Open two browser tabs with different names to chat between them.

- File attachments need Cloudinary keys: copy `backend/.env.example` to `backend/.env`
  and keep only the `CLOUDINARY_*` lines.
- To point the web app elsewhere, copy `frontend/.env.example` to `frontend/.env.local`.
- `docker compose down` stops everything; add `-v` to also delete the saved messages.

## Load test

Open http://localhost:3000/test, type a message and press the button. It sends that
message (numbered) 1,000,000 times over 12 WebSockets, spread across 100 rooms, and
shows how far it has got: accepted -> Redis -> Kafka -> PostgreSQL.

From the command line, which pushes harder than a browser tab:

    docker run --rm --network chat-microservice-c_default -v "$PWD/backend/tests:/t:ro" \
      node:24-alpine node /t/loadgen.js lb:80 1000000

**Measured** on a 4-core, 8 GB laptop with everything (3 replicas, Redis, Kafka,
PostgreSQL and the generator) on it: all 1,000,000 messages delivered and saved,
none lost; accepted at about **25,000/s** (39 s) and saved at about **9,300/s**
(108 s). This is **not** 1,000,000 messages per second. That would need many
machines, a Redis and Kafka cluster, and a database built for that write rate.

## Horizontal scaling

    docker compose up -d --scale backend=5

A new replica connects to Redis, Kafka and PostgreSQL by itself; nginx finds it
within seconds and Kafka hands it some of the 12 partitions. Redis carries each
message to the replicas that have users in that room. Spam timeouts are kept per
replica, so a user who reconnects may land on one that does not know about them.

## Subject write-ups

- Operating Systems: [backend/OS_CONCEPTS.md](backend/OS_CONCEPTS.md)
- Design and Analysis of Algorithms: [backend/DAA_CONCEPTS.md](backend/DAA_CONCEPTS.md)
