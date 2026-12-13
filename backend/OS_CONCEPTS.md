# Operating System concepts in this project

## Thread map

    io-epoll (core 0)          all sockets, HTTP parsing, WebSocket / Socket.IO
       |  |
       |  +-- job queue (mutex + condvar) --> worker-0..N (cores 2, 3, ...)  PostgreSQL, Cloudinary
       |                                          |
       |  <------- mailbox (mutex + eventfd) -----+
       |
       +-- lock-free SPSC ring + semaphore --> kafka-producer (core 1)  Redis PUBLISH, Kafka
    redis subscriber, kafka consumer: unpinned

Core numbers wrap around when there are fewer cores than threads.

## 1. I/O multiplexing: edge-triggered epoll (`src/server.c`)

- One thread watches every descriptor with `epoll_wait`.
- Sockets are registered **once**, with `EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET`.
  There is no `EPOLL_CTL_MOD` afterwards, which saves a system call per request.
- Edge-triggered rule: an event means "something changed", not "data is still there".
  So `accept`, `read` and `send` loop until `EAGAIN`.
- **Starvation:** draining one busy socket could stall all others. `on_readable`
  stops after `READ_BUDGET` reads and puts the connection on a pending list;
  `run_pending` resumes it, and `epoll_wait` uses timeout 0 while the list is not empty.
- **Backpressure:** while a worker handles a request the socket is not read, so the
  kernel receive buffer fills and TCP slows the client down.
- `io_uring` was the alternative. epoll was chosen because it works on older kernels
  and is not blocked by Docker's default seccomp profile.

### Backpressure, and a starvation bug we fixed

When the ring is three quarters full, the I/O thread stops reading chat sockets, so
TCP slows the senders and nothing is dropped. Paused connections wait in the pending
list and are resumed **round robin**.

The first version always resumed from the head of the list. The same connections
refilled the ring every time, the others never got a turn, and after 20 s they were
closed as dead: a load test lost 155,010 of 1,000,000 messages. Taking turns, and not
timing out a connection that the server itself paused, brought the loss to zero.

## 2. Thread pool and CPU affinity (`src/server.c`, `src/affinity.c`)

- `WORKERS` threads are created once with `pthread_create` and joined at shutdown.
- `pthread_setaffinity_np` pins the I/O, producer and worker threads. The core list
  comes from `sched_getaffinity`, so it respects `docker --cpuset-cpus`.
- New threads inherit their creator's mask. That is why the Kafka producer is created
  before any pinning, and the I/O thread pins itself only after the others exist.
- Threads share one address space, so there is one copy of the code, config and
  connection table (a process-per-core Node cluster would have one heap per process).
- `PIN_THREADS=0` turns pinning off, to compare the two.
- Workers make blocking database calls, so more workers than cores is reasonable.

## 3. Synchronization

| Where | Pattern | Primitive |
|---|---|---|
| I/O -> workers | one producer, many consumers, bounded (503 when full) | `pthread_mutex_t` + `pthread_cond_t` |
| workers, producer, Redis -> I/O | many producers, one consumer | mutex list + `eventfd` (wakes epoll) |
| I/O -> Kafka producer | one producer, one consumer | **lock-free ring** (`<stdatomic.h>`) + `sem_t` |

The ring (`src/ring.h`):

- Only the producer writes `tail`; only the consumer writes `head`.
- `memory_order_release` on the writer and `memory_order_acquire` on the reader
  guarantee a slot's contents are visible before the slot is used.
- `head` and `tail` are on separate cache lines to avoid false sharing.
- The I/O thread must never block: backpressure (above) keeps the ring from filling
  (65536 messages), and a message that still finds it full is dropped and counted.
- The semaphore is only for sleeping when the ring is empty.

It is safe only with exactly one producer and one consumer. If a second I/O thread
were added, each would need its own ring.

## 4. Graceful shutdown (`src/main.c`)

`SIGTERM` sets a flag. Then: drain the ring and flush Kafka, close the Kafka consumer,
`pthread_cond_broadcast` and `pthread_join` the workers. Kafka offsets are stored only
after a message is handled.

## Show it in a demo

    make test                      # 5,000,000 items through the ring, checked for order
    make tsan                      # same under ThreadSanitizer (use `setarch -R` if it aborts)
    node tests/smoke.js            # running server: pipelining, 500 clients, large frames
    ps -L -o tid,psr,comm -p PID   # threads and the core each one is on
    strace -f -e trace=epoll_wait,epoll_ctl -p PID
