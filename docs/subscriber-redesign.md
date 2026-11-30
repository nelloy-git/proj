# Subscriber / dispatch redesign

Status: agreed design, implementation in progress.

This document records the decisions taken while stress-testing the subscriber and dispatch
design. It is the reference for the refactor of `Subscriber.hpp`, `SubscriberRoutes.hpp`,
`SubscriberRegistry.hpp`, `EventBus.hpp`, the C API and the tests.

## Goals

- One exclusive-access primitive per subscriber (no reader/writer split).
- Per-subscriber FIFO mailboxes instead of one global queue.
- Caller-driven workers; no internal thread pool.
- One-shot subscriptions driven by the callback result.
- Keep the hot path free of registry lookups.

## Subscriber

- **Single callback** `ProcessVarFn = Result (*)(void*, EventId, Payload)`.
  `ProcessConstFn`, `ReadCapture`, `captureWrite()` and the 28-bit reader counter are removed.
- **Only `tryCaptureWrite()` -> `WriteCapture`** (RAII, held for the whole batch).
  `WriteCapture::process()` returns `Result`.
- **State** is `std::atomic<std::uint8_t>` with bits `ALIVE | LOCKED`.
  `tryLock` is a single CAS `ALIVE -> ALIVE|LOCKED`; `static_assert(is_always_lock_free)`.
- **Ownership** is hybrid: `onDestroy == nullptr` means `userData` is borrowed; otherwise the
  `Subscriber` owns it and calls `onDestroy(userData)` exactly once.
- **`Storage` / `storage_`** intrusive refcount is kept; `create()` returns `optional<Storage>`.
- `Result { COMPLETE, REJECTED, UNSUBSCRIBE }`.
- `SubscriberProcessFn` is an alias of `ProcessVarFn` for the C API and tests.

## Records, mailboxes and routes

- **`Record`** = `{ Storage storage, Mailbox mailbox, atomic<bool> queued }`.
  The registry stores `shared_ptr<Record>`.
- **`Mailbox`** is per subscriber: unbounded `mutex + deque<PublishData>`, no drops.
- **`Route`** = `{ EventId, SubscriberId, weak_ptr<Record>, atomic<bool> dead }`.
  A mailbox entry holds `shared_ptr<const Route>`.
- **`SubscriberRoutes`** keeps
  `unordered_map<EventId, shared_ptr<const vector<shared_ptr<Route>>>>` plus the reverse
  `unordered_map<SubscriberId, vector<shared_ptr<Route>>>`. The event -> routes entry is a
  copy-on-write snapshot: `publish()` takes a `shared_ptr` to it and iterates without holding the
  routing mutex, while subscribe/unsubscribe replace the entry instead of mutating it in place.
- **`PublishData`** = `{ EventId, shared_ptr<const Route>, inline 64B / shared_ptr<const vector> }`.
  The inline buffer is not zero-initialised; `publish()` writes exactly `size` bytes.

## Publishing

- `publish` goes `Route -> weak_ptr<Record>::lock()`; no registry lookup.
- The route snapshot is cached per thread (`routesVersion_` + a `thread_local` cache), so the routing
  mutex and hash lookup are off the hot path. subscribe/unsubscribe bump the version; a cached
  snapshot is reused until then. On a cache miss the table is read under a shared lock, so concurrent
  publishers do not serialise.
- It pushes into the subscriber mailbox; no rollback is needed because the worker checks
  `route->dead` before invoking the callback.
- `PublishReport { queued, skipped, rejected }`:
  - `skipped` - route dead / record gone / subscriber dead (benign race);
  - `rejected` - invalid payload (null with non-zero size, or larger than `uint32_t`).

## Execution

- **Caller-driven**: N threads call `executeNext(WorkerContext&)`; no work stealing.
  A worker takes `shared_ptr<Record>` from the **lock-free MPMC injection queue**
  (`detail::MpmcQueue`, capacity 4096) with a mutex-protected overflow deque for the rare case where
  more than 4096 subscribers have pending work at the same time.
- **Drain**: under the mailbox lock swap the pending batch, process it without the mailbox;
  time slice via `steady_clock::now()` every N events; the unprocessed tail is swapped back to the
  **front** of the mailbox, followed by anything published during the slice, so per-subscriber FIFO
  is kept and the cost is proportional to the entries processed, not to the size of the remainder.
- **Duplicate suppression**: `queued` flag. A producer does a relaxed load first and only pays for
  the `exchange` when the flag is clear. After a batch the worker clears the flag while holding the
  mailbox lock and re-queues the record if the mailbox is non-empty, so a producer that pushes after
  the check observes `queued == false` and wakes the record itself.
- **Busy**: `tryLock` failed -> push the `shared_ptr<Record>` back to injection + yield/backoff.
- **Dead**: `mark dead -> die() (waits for the lock) -> remove record + discard mailbox`.
  A worker that sees dead clears the flag and skips.
- **One-shot**: `Result::UNSUBSCRIBE` -> remove the route, set `route->dead = true`,
  purge the mailbox of that event id under the mailbox lock, drop the remaining batch entries
  of that event id.
- `BatchReport { processed, rejected, unsubscribed, skipped }`.
- `executeNext` returns an empty `BatchReport` when injection is empty; the caller decides
  whether to spin, yield or sleep.
- `pendingCount()` is removed.
- `executeAll()` aggregates batches (single-threaded drain).

## Lock ordering

`subscriber -> routes -> mailbox`. The registry lock is never held while waiting for a
subscriber lock (`die()` is called outside the registry lock).

## Known limitations

- Unbounded mailboxes: memory grows without bound under sustained overload. A watermark/metric is a
  follow-up. The injection queue itself is bounded (at most one entry per subscriber, capacity 4096)
  with a mutex-protected overflow.
- `vector` in the routes maps: removing a route is O(fan-out).
- One `shared_ptr<Route>` per mailbox entry: an atomic refcount per event.
- The thread-local route cache keeps one snapshot alive per thread until the next route change.
