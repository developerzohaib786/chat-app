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

## Load test (through Kafka)

Writes messages straight into Kafka, then waits until they are all in PostgreSQL:

    sh backend/tests/kafka-load.sh 1000000

On the server: `cd /opt/os-chat && COMPOSE_FILE=docker-compose.prod.yml sh backend/tests/kafka-load.sh`.

This tests the saving path (Kafka -> backends -> PostgreSQL) only. It skips the
WebSockets, the spam filter and Redis, so nobody in a room sees these messages
arrive live.

## Horizontal scaling

    docker compose up -d --scale backend=5

A new replica connects to Redis, Kafka and PostgreSQL by itself; nginx finds it
within seconds and Kafka hands it some of the 12 partitions. Redis carries each
message to the replicas that have users in that room. Spam timeouts are kept per
replica, so a user who reconnects may land on one that does not know about them.

## Subject write-ups

- Operating Systems: [backend/OS_CONCEPTS.md](backend/OS_CONCEPTS.md)
- Design and Analysis of Algorithms: [backend/DAA_CONCEPTS.md](backend/DAA_CONCEPTS.md)

## Free Compilers
- If you want to try the Free Cpp compiler then i will suggest [AI Powered Cpp Compiler](https://devoracamp.com/compilers/cpp)
- In the same way i will suggest the [Linux Compiler](https://devoracamp.com/compilers/linux)
- For JavaScript you should use the [JavaScript Compiler](http://devoracamp.com/compilers/javascript)
- For Java i will recommend the [Java Compiler](http://devoracamp.com/compilers/java)
- For Python and SQL I will recommend [Python Compiler](http://devoracamp.com/compilers/python) and [SQL Compiler](https://devoracamp.com/compilers/sql)
