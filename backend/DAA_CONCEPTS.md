# Design and Analysis of Algorithms in this project

## 1. Rabin-Karp spam detection (`src/spam.c`)

**Problem.** Does a chat message contain any of *k* blocked phrases?

**Idea.** Compare hashes of fixed-length windows instead of characters, and update
the hash in O(1) as the window slides:

    H(i)   = s[i]*B^(m-1) + ... + s[i+m-1]                    (mod M)
    H(i+1) = (H(i) - s[i]*B^(m-1)) * B + s[i+m]               (mod M)
    B = 257, M = 1,000,000,007

**Multi-pattern.** Phrases are sorted by (length, hash). The text is scanned once
per distinct length and each window hash is binary-searched. A hash hit is verified
with `memcmp`, so collisions cost time but never give a wrong answer.

**Normalising.** Lower-case, punctuation becomes one space, both ends padded. So
`FREE...money` matches `free money`, and `winner` does not match `winners`.

**Complexity** (n = text length, m = phrase length, k = phrases, L = distinct lengths)

| | Time | Space |
|---|---|---|
| Expected | O(L * n * log k) | O(n + total phrase length) |
| Worst case (every window collides) | O(n * m * k) | |
| Naive matching | O(n * m * k) | |

**Repeated messages.** The same hash is used as a fingerprint of the whole message.
5 identical messages within 10 s is spam (`SPAM_REPEAT_LIMIT`). Here a collision
could count two different messages as equal; with M about 10^9 and the length also
compared, this is very unlikely.

**Timeouts.** First offence 60 s, doubling each time, at most 1 h. Users are kept in
a fixed-size open-addressing hash table (8192 slots, 8 probes, least recently seen
slot reused): O(1) per message and bounded memory.

## 2. Inverted index search (`src/invindex.c`, `src/search.c`)

**Structure.** A hash table (FNV-1a, chaining, doubles when full) from each word to
a **posting list**: the sorted numbers of the messages containing it.

    "pizza"  -> [3, 17, 90]
    "tonight"-> [17, 41, 90, 205]
    query "pizza tonight" -> [17, 90]

**Build.** O(T) expected for T characters of text. Numbers only grow, so appending
keeps each list sorted.

**Query** (all words must be present). Start from the rarest word and look each of
its messages up in the other lists with galloping + binary search:
O(s * q * log(l / s)) for shortest list s, longest l and q words, plus
O(r log r) to sort r results by time. A linear scan is O(T) for every query.

**Trade-off.** Memory O(total words) and a copy of each message, in exchange for
query time that depends on the matches rather than on the size of the history.

**Keeping it current.** Before a search, rows added since the last one are read from
PostgreSQL (60 s overlap for late commits, duplicates skipped by id).

**Limits.** Whole words only (no prefixes or typos); non-English punctuation stays
attached to words; the index lives in RAM and is rebuilt after a restart; messages
are searchable only if Kafka persistence is on.

## 3. Measurements (`make bench`)

One run in Docker on a 4-core machine; times vary between runs.

Spam check of a 2000-byte message, microseconds:

| phrases | Rabin-Karp | naive | libc `strstr` per phrase |
|---:|---:|---:|---:|
| 16 | 75 | 62 | 3 |
| 64 | 126 | 232 | 7 |
| 256 | 205 | 763 | 43 |
| 1024 | 148 | 3161 | 158 |
| 4096 | 181 | 15261 | 698 |

Rabin-Karp stays nearly flat as phrases are added, while the others grow linearly.
With few phrases it is **not** the fastest: `strstr` is hand-optimised with vector
instructions and each rolling-hash step needs modulo arithmetic. It overtakes
`strstr` only at around a thousand phrases.

Two-word search, microseconds:

| messages | inverted index | linear scan |
|---:|---:|---:|
| 1,000 | 0.2 | 16 |
| 10,000 | 0.3 | 180 |
| 100,000 | 3.4 | 2524 |

## Security note

`userId` is sent by the client and there is no login. A timeout applies to both the
connection and the `userId`, but someone who reconnects with a new `userId` gets
around it. Real enforcement needs authentication.
