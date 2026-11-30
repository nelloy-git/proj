# Benchmarks

Three binaries, all buildable in any preset:

| Target | What it measures |
|---|---|
| `EventBusBench` | Throughput and delivery latency of the bus itself (raw and FlatBuffers payloads, 1..8 workers) |
| `EventBusComparison` | The same bus next to workloads that are easy to picture: a function call, `memcpy`, an atomic, a hand-written queue |
| `MultiSubscriberBench` | Scaling with independent subscribers drained by independent workers |

## Running

```bash
cmake --preset release
cmake --build --preset release --target EventBusComparison

./build/release/bench/EventBusComparison           # full: 200k events per workload, 5 runs
./build/release/bench/EventBusComparison --smoke   # smoke: 20k events, 3 runs
ctest --preset release -R EventBusComparison
```

Use the `release` preset. A Debug build is several times slower and the ratios do not describe the library;
`EventBusComparison` prints a warning when `NDEBUG` is not defined.

## EventBusComparison

Every workload moves the same number of events and returns a checksum, so a row is only meaningful when
`check` is `OK`. The table is sorted by throughput and each row carries a ratio against
`EventBus raw-32B (1 thread)`:

| Column | Meaning |
|---|---|
| `events/s` | events divided by the median elapsed time |
| `ns/event` | `1e9 / events_per_second` |
| `vs bus` | row throughput divided by the bus throughput. `> 1x` — the workload is faster than the bus, `< 1x` — slower |
| `MB/s` | `events/s * payload size` |
| `check` | `OK` when the checksum matches the expected value and nothing was rejected, otherwise `INVALID` |

The footnote block translates the bus result into human units: events per frame at 60/120/144 Hz, time for one
million events, payload bandwidth and its share of a 10 GbE link.

### Workloads

| Workload | Model | Why it is there |
|---|---|---|
| `direct call` | one thread | upper bound: a plain call per event |
| `std::function` | one thread | cost of type erasure |
| `atomic fetch_add` | one thread | cost of the queue bookkeeping alone |
| `memcpy 32B`, `memcpy 4KiB` | one thread | cost of copying the payload |
| `mutex queue (batch)` | one thread | lock-based ring, filled and drained in batches |
| `mutex+condvar queue` | producer + consumer | the bounded queue most people write by hand |
| `EventBus raw-32B (1 thread)` | one thread | the bus filling and draining its own queue |
| `EventBus raw-32B (1 worker)` | publisher + worker | the bus in its two-thread configuration |

`EventBus raw-32B (1 worker)` is slower than the single-threaded row on purpose: the publisher and the worker
have to hand entries to each other. That is the same trade the `mutex+condvar queue` row makes, which is why
those two are the honest pair.

### Method notes

- One warm-up run plus the median of `repetitions` runs, selected by elapsed time. Latency of individual events
  is not measured here; `EventBusBench` does that.
- The payload cursor advances with the event index. A loop that always reads byte 0 is folded into
  `N * byte` by the optimiser and would report absurd rates.
- `memcpy` is followed by a compiler barrier: without it the optimiser forwards the reads to the source buffer
  and drops the copy entirely.
- `events/s` counts the target number of events, not the delivered ones. For the bus rows the `check` column is
  what tells the two apart.

### Reading `EventBus raw-32B (1 worker)`

`0.45x` of the single-threaded row is expected, not a regression: one subscriber serialises its callbacks
through its own lock, so a second thread adds hand-off cost without adding parallelism. To measure scaling,
register several independent subscribers instead of adding workers to one subscriber.

## MultiSubscriberBench

Measures the configuration that can actually scale: independent subscribers drained by independent
workers. Each producer owns a contiguous sequence range and publishes it to its own subscriber; the
workers drain whichever subscriber they pick from the injection queue. The callback runs under the
subscriber's exclusive write capture, so it updates its sink without atomics.

```bash
cmake --build --preset release --target MultiSubscriberBench
./build/release/bench/MultiSubscriberBench --subscribers 8 --workers 6 --producers 8 --events 400000
./build/release/bench/MultiSubscriberBench --smoke
```

| Option | Default | Meaning |
|---|---|---|
| `--subscribers N` | 8 | independent (event, subscriber) pairs |
| `--producers N` | min(subscribers, hardware threads) | producer threads |
| `--workers N` | 8 | worker threads calling `execute_next_batch` |
| `--events N` | 200000 | total events across all producers |
| `--mode burst\|round-robin` | `burst` | how a producer walks its subscribers |
| `--burst N` | 64 | events per subscriber before switching (burst mode) |
| `--repetitions N` | 5 | median of N runs |

The output also reports the median setup time (registering all events and subscribers) and the
process peak RSS.

`check=OK` means every event was delivered exactly once and the checksum matches. Adding workers to a
single subscriber cannot scale (its write capture is exclusive); this benchmark uses one subscriber
per producer so the workers process different mailboxes in parallel. On an 8-core/16-thread socket,
8 subscribers with 6 workers and 8 producers is a good starting point; more workers than physical
cores oversubscribe and reduce throughput.

The access pattern matters at scale. In `burst` mode a producer stays on one subscriber for `--burst`
events, so the per-thread route cache hits and the mailbox builds a large batch. In `round-robin` mode
a producer publishes one event per subscriber per cycle; with tens of thousands of subscribers the
route cache misses on every publish and the batches stay tiny. Measured on this machine:

| Subscribers | burst | round-robin |
|---|---|---|
| 10 000 | ~48M events/s | ~15M events/s |
| 50 000 | ~54M events/s | ~12M events/s |
| 100 000 | ~54M events/s | ~11M events/s |

Setup is ~6 ms for 10k and ~120 ms for 100k subscribers; peak RSS is dominated by the mailboxes and
grows with the number of queued events.

## EventBusBench

Prints per-scenario `events/s`, `p50/p95/p99` latency in microseconds, `dropped`, `rejected` and a `checksum`.

- `dropped` is not a loss: the benchmark retries the publish, so the sequence number is only advanced once the
  entry is queued.
- `rejected` is a loss: the entry was dequeued but the subscriber did not run (it returned `REJECTED` or was
  `BUSY`), so the checksum falls short by the sum of the lost sequence numbers.
- A correct run has `rejected == 0` and `checksum == N * (N - 1) / 2` (20 000 events -> `199 990 000`).
- `4` and `8` workers with one subscriber measure lock contention, not scaling; expect rejections there.