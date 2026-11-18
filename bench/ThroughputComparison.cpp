// Compares the throughput of the EventBus with workloads that are easy to picture.
//
// Every workload moves the same number of "events" (N) through the system and returns a checksum, so the
// comparison is meaningless unless `check == OK`. Results are printed as one table sorted by throughput plus a
// short "what this means" block in human units.
//
// Build in Release: a Debug build is several times slower and the ratios would not describe the library.
#include "ebe_c_api.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr std::size_t kPayloadBytes  = 32;
constexpr std::size_t kLargeBytes    = 4096;
constexpr std::size_t kQueueCapacity = 4096;

#if defined(_MSC_VER)
#  define EBE_NOINLINE __declspec(noinline)
#  define EBE_COMPILER_BARRIER(pointer) _ReadWriteBarrier()
#else
#  define EBE_NOINLINE __attribute__((noinline))
#  define EBE_COMPILER_BARRIER(pointer) __asm__ __volatile__("" : : "r"(pointer) : "memory")
#endif

std::uint64_t nowNanos() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

double secondsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

/// One measured workload. `expected` is the checksum a correct run must produce.
struct Measurement {
    std::string   name;
    double        seconds{0.0};
    std::uint64_t checksum{0};
    std::uint64_t expected{0};
    std::uint64_t rejected{0};
    std::size_t   payloadBytes{kPayloadBytes};

    bool correct() const { return seconds > 0.0 and checksum == expected and rejected == 0; }
    double perSecond(std::size_t events) const { return seconds > 0.0 ? static_cast<double>(events) / seconds : 0.0; }
};

/// Sequence numbers run 0..events-1, so a correct delivery sums to events*(events-1)/2.
std::uint64_t expectedSequenceChecksum(std::size_t events) {
    return static_cast<std::uint64_t>(events) * static_cast<std::uint64_t>(events - 1) / 2;
}

/// Sum of the bytes a workload reads when it walks the payload one byte per event.
///
/// The payload cursor advances with the event index on purpose: a loop that always reads byte 0 can be folded
/// into `N * byte` by the optimiser, which makes the measurement meaningless.
std::uint64_t expectedByteChecksum(std::size_t events, const std::vector<std::uint8_t>& payload) {
    std::uint64_t checksum = 0;
    for (std::size_t i = 0; i < events; ++i) {
        checksum += payload[i % payload.size()];
    }
    return checksum;
}

std::vector<std::uint8_t> makeRawPayload(std::size_t size) {
    std::vector<std::uint8_t> payload(size);
    for (std::size_t i = 0; i < size; ++i) {
        payload[i] = static_cast<std::uint8_t>((i + 1) & 0xFFu);
    }
    return payload;
}
// --- bus plumbing -------------------------------------------------------------------------------

struct Sink {
    std::atomic<std::uint64_t> count{0};
    std::atomic<std::uint64_t> checksum{0};
};

ebe_result EBE_CALL onEvent(void* user, ebe_event_id, ebe_buffer payload) {
    auto* sink = static_cast<Sink*>(user);
    sink->count.fetch_add(1, std::memory_order_relaxed);

    std::uint64_t sequence = 0;
    if (payload.size >= sizeof(sequence)) {
        std::memcpy(&sequence, payload.data, sizeof(sequence));
    }
    sink->checksum.fetch_add(sequence, std::memory_order_relaxed);
    return EBE_RESULT_COMPLETE;
}

struct BusHandle {
    ebe_bus* handle{ebe_bus_create()};

    BusHandle() = default;

    ~BusHandle() {
        if (handle != nullptr) {
            ebe_bus_destroy(handle);
        }
    }

    BusHandle(const BusHandle&)            = delete;
    BusHandle& operator=(const BusHandle&) = delete;
};

void stampPayload(std::vector<std::uint8_t>& payload, std::uint64_t sequence) {
    std::memcpy(payload.data(), &sequence, sizeof(sequence));
}

ebe_buffer asBuffer(const std::vector<std::uint8_t>& payload) {
    return ebe_buffer{payload.data(), static_cast<std::uint64_t>(payload.size())};
}

/// Registers a schema-less event.
ebe_event_id registerRawEvent(ebe_bus* bus, const char* name) {
    ebe_event_id event = 0;
    if (ebe_register_event(bus, name, EBE_SCHEMA_NONE, &event) != EBE_STATUS_OK) {
        return 0;
    }
    return event;
}

/// Subscribes `sink` to `event`; returns 0 on failure.
ebe_subscriber_id subscribe(ebe_bus* bus, ebe_event_id event, Sink& sink) {
    ebe_subscriber_id subscriber = 0;
    if (ebe_register_subscriber(bus, &onEvent, &sink, &subscriber) != EBE_STATUS_OK) {
        return 0;
    }
    if (ebe_subscribe(bus, event, subscriber) != EBE_STATUS_OK) {
        ebe_unregister_subscriber(bus, subscriber);
        return 0;
    }
    return subscriber;
}

void unsubscribe(ebe_bus* bus, ebe_event_id event, ebe_subscriber_id subscriber) {
    ebe_unsubscribe(bus, event, subscriber);
    ebe_unregister_subscriber(bus, subscriber);
}

// --- reference workloads ------------------------------------------------------------------------

/// Stops the optimiser from folding the consume loop away.
EBE_NOINLINE std::uint64_t consumeByte(const std::uint8_t* data) {
    return data[0];
}

/// Upper bound: one plain function call per event, no queue, no threads.
Measurement runDirectCall(std::size_t events, const std::vector<std::uint8_t>& payload) {
    std::uint64_t checksum = 0;

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < events; ++i) {
        checksum += consumeByte(payload.data() + (i % payload.size()));
    }
    const auto elapsed = secondsSince(start);

    return {"direct call", elapsed, checksum, expectedByteChecksum(events, payload), 0, payload.size()};
}

/// Cost of type erasure: the same loop through std::function.
Measurement runStdFunction(std::size_t events, const std::vector<std::uint8_t>& payload) {
    std::uint64_t checksum = 0;
    std::function<std::uint64_t(const std::uint8_t*)> consume = [](const std::uint8_t* data) {
        return static_cast<std::uint64_t>(data[0]);
    };

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < events; ++i) {
        checksum += consume(payload.data() + (i % payload.size()));
    }
    const auto elapsed = secondsSince(start);

    return {"std::function", elapsed, checksum, expectedByteChecksum(events, payload), 0, payload.size()};
}
/// One relaxed atomic read-modify-write per event: the cost of the queue's bookkeeping alone.
Measurement runAtomicFetchAdd(std::size_t events) {
    std::atomic<std::uint64_t> counter{0};

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < events; ++i) {
        counter.fetch_add(1, std::memory_order_relaxed);
    }
    const auto elapsed = secondsSince(start);

    return {"atomic fetch_add", elapsed, counter.load(std::memory_order_relaxed), events, 0, sizeof(std::uint64_t)};
}

/// Cost of copying the payload, without any queue.
Measurement runMemcpy(std::size_t events, const std::vector<std::uint8_t>& payload, const char* name) {
    std::vector<std::uint8_t> buffer(payload.size());
    std::uint64_t             checksum = 0;

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < events; ++i) {
        std::memcpy(buffer.data(), payload.data(), payload.size());
        // Without the barrier the optimiser forwards the reads to `payload` and drops the copy entirely.
        EBE_COMPILER_BARRIER(buffer.data());
        checksum += consumeByte(buffer.data() + (i % buffer.size()));
    }
    const auto elapsed = secondsSince(start);

    return {name, elapsed, checksum, expectedByteChecksum(events, payload), 0, payload.size()};
}

/// Hand-written bounded queue protected by std::mutex, filled and drained in batches by one thread.
Measurement runMutexQueue(std::size_t events, const std::vector<std::uint8_t>& payload) {
    std::mutex                             mutex;
    std::vector<std::vector<std::uint8_t>> queue;
    queue.reserve(kQueueCapacity);

    std::uint64_t checksum = 0;

    const auto start = std::chrono::steady_clock::now();

    std::size_t published = 0;
    while (published < events) {
        {
            std::lock_guard lg{mutex};
            while (queue.size() < kQueueCapacity and published < events) {
                queue.push_back(payload);
                ++published;
            }
        }
        {
            std::lock_guard lg{mutex};
            for (const auto& entry : queue) {
                checksum += consumeByte(entry.data());
            }
            queue.clear();
        }
    }
    const auto elapsed = secondsSince(start);

    return {"mutex queue (batch)", elapsed, checksum, events, 0, payload.size()};
}

/// The queue most people write by hand: bounded ring + std::mutex + two condition variables,
/// one producer thread and one consumer thread.
Measurement runMutexCondvarQueue(std::size_t events, const std::vector<std::uint8_t>& payload) {
    struct Entry {
        std::uint8_t bytes[kPayloadBytes];
    };

    std::array<Entry, kQueueCapacity> ring{};
    std::mutex                        mutex;
    std::condition_variable           notFull;
    std::condition_variable           notEmpty;
    std::size_t                       head      = 0;
    std::size_t                       tail      = 0;
    std::size_t                       size      = 0;
    bool                              producedAll = false;
    std::uint64_t                     checksum  = 0;

    const auto start = std::chrono::steady_clock::now();

    std::thread consumer([&] {
        std::unique_lock lk{mutex};
        for (;;) {
            notEmpty.wait(lk, [&] { return size != 0 or producedAll; });
            if (size == 0) {
                break;  // producer finished and the ring is empty
            }

            std::uint64_t sequence = 0;
            std::memcpy(&sequence, ring[head].bytes, sizeof(sequence));
            checksum += sequence;
            head = (head + 1) % kQueueCapacity;
            --size;

            lk.unlock();
            notFull.notify_one();
            lk.lock();
        }
    });

    for (std::size_t published = 0; published < events; ++published) {
        Entry entry{};
        std::memcpy(entry.bytes, payload.data(), kPayloadBytes);
        const auto sequence = static_cast<std::uint64_t>(published);
        std::memcpy(entry.bytes, &sequence, sizeof(sequence));

        std::unique_lock lk{mutex};
        notFull.wait(lk, [&] { return size < kQueueCapacity; });
        ring[tail] = entry;
        tail       = (tail + 1) % kQueueCapacity;
        ++size;
        lk.unlock();
        notEmpty.notify_one();
    }

    {
        std::lock_guard lg{mutex};
        producedAll = true;
    }
    notEmpty.notify_all();
    consumer.join();

    const auto elapsed = secondsSince(start);

    return {"mutex+condvar queue", elapsed, checksum, expectedSequenceChecksum(events), 0, kPayloadBytes};
}

// --- EventBus workloads -------------------------------------------------------------------------

/// Publishes and drains in batches on the calling thread. Mirrors EventBusBench::runSingleThreaded.
Measurement runBusSingleThreaded(ebe_bus*                   bus,
                                 ebe_event_id               event,
                                 std::vector<std::uint8_t>& payload,
                                 std::size_t                events,
                                 const char*                name) {
    Sink sink;
    const auto subscriber = subscribe(bus, event, sink);
    if (subscriber == 0) {
        return {name, 0.0, 0, expectedSequenceChecksum(events), 0, payload.size()};
    }

    std::uint64_t rejected  = 0;
    std::uint64_t sequence  = 0;
    std::size_t   published = 0;

    const auto start = std::chrono::steady_clock::now();

    while (published < events) {
        // Fill the queue until it pushes back.
        while (published < events) {
            stampPayload(payload, sequence);

            ebe_dispatch_report report{};
            if (ebe_publish(bus, event, asBuffer(payload), &report) != EBE_STATUS_OK) {
                break;
            }
            rejected += report.rejected;
            if (report.queued == 0) {
                break;  // full: drain, then retry the same sequence
            }
            ++sequence;
            published += report.queued;
        }

        // Drain it.
        ebe_dispatch_report dispatched{};
        if (ebe_execute_all(bus, &dispatched) != EBE_STATUS_OK) {
            break;
        }
        rejected += dispatched.rejected;
        if (dispatched.completed == 0 and dispatched.rejected == 0) {
            break;
        }
    }

    const auto elapsed = secondsSince(start);
    unsubscribe(bus, event, subscriber);

    return {name, elapsed, sink.checksum.load(std::memory_order_relaxed), expectedSequenceChecksum(events), rejected,
            payload.size()};
}

/// Publishes from the calling thread while one worker thread drains the queue.
Measurement runBusOneWorker(ebe_bus*                   bus,
                            ebe_event_id               event,
                            std::vector<std::uint8_t>& payload,
                            std::size_t                events,
                            const char*                name) {
    Sink sink;
    const auto subscriber = subscribe(bus, event, sink);
    if (subscriber == 0) {
        return {name, 0.0, 0, expectedSequenceChecksum(events), 0, payload.size()};
    }

    std::atomic<std::size_t>   processed{0};
    std::atomic<std::uint64_t> rejectedCount{0};
    std::atomic<bool>          stop{false};

    const auto start = std::chrono::steady_clock::now();

    std::thread worker([&] {
        while (not stop.load(std::memory_order_acquire)) {
            ebe_result result = EBE_RESULT_REJECTED;
            const auto status = ebe_execute_next(bus, &result);
            if (status == EBE_STATUS_EMPTY) {
                std::this_thread::yield();
                continue;
            }
            if (status != EBE_STATUS_OK) {
                break;
            }
            if (result == EBE_RESULT_REJECTED) {
                rejectedCount.fetch_add(1, std::memory_order_relaxed);
            }
            processed.fetch_add(1, std::memory_order_relaxed);
        }
    });

    std::uint64_t rejected  = 0;
    std::uint64_t sequence  = 0;
    std::size_t   published = 0;
    bool          failed    = false;

    while (published < events) {
        stampPayload(payload, sequence);

        ebe_dispatch_report report{};
        if (ebe_publish(bus, event, asBuffer(payload), &report) != EBE_STATUS_OK) {
            failed = true;
            break;
        }
        rejected += report.rejected;
        if (report.queued == 0 and report.rejected != 0) {
            failed = true;
            break;
        }
        if (report.queued != 0) {
            ++sequence;
            published += report.queued;
        }
        if (report.dropped != 0) {
            std::this_thread::yield();
        }
    }

    while (not failed and processed.load(std::memory_order_acquire) < events) {
        std::this_thread::yield();
    }

    stop.store(true, std::memory_order_release);
    worker.join();

    // Drain anything the worker left behind so the next repetition starts with an empty queue.
    ebe_result leftover = EBE_RESULT_REJECTED;
    while (ebe_execute_next(bus, &leftover) == EBE_STATUS_OK) {
        if (leftover == EBE_RESULT_REJECTED) {
            ++rejected;
        }
    }
    rejected += rejectedCount.load(std::memory_order_relaxed);

    const auto elapsed = secondsSince(start);
    unsubscribe(bus, event, subscriber);

    return {name, elapsed, sink.checksum.load(std::memory_order_relaxed), expectedSequenceChecksum(events), rejected,
            payload.size()};
}

// --- reporting ----------------------------------------------------------------------------------

/// Runs a workload `repetitions` times (plus one warm-up) and returns the median by elapsed time.
template <typename Fn>
Measurement median(const std::string& name, int repetitions, Fn&& fn) {
    fn();  // warm-up: page in the payload, fill the caches, create the threads once

    std::vector<Measurement> runs;
    runs.reserve(static_cast<std::size_t>(repetitions));
    for (int i = 0; i < repetitions; ++i) {
        runs.push_back(fn());
    }

    std::sort(runs.begin(), runs.end(), [](const Measurement& lhs, const Measurement& rhs) {
        return lhs.seconds < rhs.seconds;
    });

    Measurement result = runs[runs.size() / 2];
    result.name        = name;
    return result;
}

std::string humanRate(double value) {
    char buffer[32];
    if (value >= 1e9) {
        std::snprintf(buffer, sizeof(buffer), "%.2fG", value / 1e9);
    } else if (value >= 1e6) {
        std::snprintf(buffer, sizeof(buffer), "%.1fM", value / 1e6);
    } else if (value >= 1e3) {
        std::snprintf(buffer, sizeof(buffer), "%.1fk", value / 1e3);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.0f", value);
    }
    return buffer;
}

void printTable(const std::vector<Measurement>& results, std::size_t events) {
    std::printf("%-28s %12s %10s %9s %10s  %s\n", "workload", "events/s", "ns/event", "vs bus", "MB/s", "check");
    std::printf("%-28s %12s %10s %9s %10s  %s\n", "----------------------------", "------------", "----------",
                "---------", "----------", "-----");

    // Ratio reference: the EventBus in its simplest configuration.
    double busRate = 0.0;
    for (const auto& result : results) {
        if (result.name == "EventBus raw-32B (1 thread)" and result.correct()) {
            busRate = result.perSecond(events);
        }
    }

    for (const auto& result : results) {
        const double rate = result.perSecond(events);
        const double ns   = rate > 0.0 ? 1e9 / rate : 0.0;
        const double mbps = rate * static_cast<double>(result.payloadBytes) / 1e6;

        char ratio[32] = "n/a";
        if (busRate > 0.0 and rate > 0.0) {
            std::snprintf(ratio, sizeof(ratio), "%.2fx", rate / busRate);
        }

        std::printf("%-28s %12.0f %10.1f %9s %10.1f  %s\n",
                    result.name.c_str(),
                    rate,
                    ns,
                    ratio,
                    mbps,
                    result.correct() ? "OK" : "INVALID");
    }
}

void printHumanScale(const std::vector<Measurement>& results, std::size_t events) {
    const Measurement* bus = nullptr;
    for (const auto& result : results) {
        if (result.name == "EventBus raw-32B (1 thread)" and result.correct()) {
            bus = &result;
        }
    }
    if (bus == nullptr) {
        std::printf("\nwhat this means: skipped, the EventBus reference run is invalid\n");
        return;
    }

    const double rate = bus->perSecond(events);

    std::printf("\nWhat this means (EventBus raw-32B, 1 thread, %zu B payload):\n", bus->payloadBytes);
    std::printf("  %8s events/s  = %8s events per frame at  60 Hz\n", humanRate(rate).c_str(),
                humanRate(rate / 60.0).c_str());
    std::printf("  %8s              = %8s events per frame at 120 Hz\n", "", humanRate(rate / 120.0).c_str());
    std::printf("  %8s              = %8s events per frame at 144 Hz\n", "", humanRate(rate / 144.0).c_str());
    std::printf("  1M events take %.1f ms\n", 1e6 / rate * 1e3);

    const double bytesPerSecond = rate * static_cast<double>(bus->payloadBytes);
    const double bitsPerSecond  = bytesPerSecond * 8.0;
    std::printf("  payload bandwidth: %.1f MB/s = %.2f Gbit/s (%.0f%% of a 10 GbE link)\n",
                bytesPerSecond / 1e6,
                bitsPerSecond / 1e9,
                bitsPerSecond / 10e9 * 100.0);

    for (const auto& result : results) {
        if (&result == bus or not result.correct()) {
            continue;
        }
        const double other = result.perSecond(events);
        if (other <= 0.0 or result.payloadBytes != bus->payloadBytes) {
            continue;  // compare only workloads that move the same payload
        }
        if (other > rate) {
            std::printf("  %-26s is %.2fx faster than the bus\n", result.name.c_str(), other / rate);
        } else {
            std::printf("  the bus is %.2fx faster than %s\n", rate / other, result.name.c_str());
        }
    }

    std::printf("\n  vs bus > 1.00x means the workload is faster than the EventBus, < 1.00x means it is slower.\n");
}
}  // namespace

int main(int argc, char** argv) {
    const bool        smoke       = argc > 1 and std::strcmp(argv[1], "--smoke") == 0;
    const std::size_t scale       = smoke ? 1 : 10;
    const int         repetitions = smoke ? 3 : 5;
    const std::size_t events      = 20'000 * scale;

    std::printf("EventBus throughput comparison (%s, %zu events per workload, %d runs)\n", smoke ? "smoke" : "full",
                events, repetitions);

#ifndef NDEBUG
    std::printf("WARNING: this is a Debug build; the numbers are not representative. Use the `release` preset.\n");
#endif

    std::printf("\n");

    const auto smallPayload = makeRawPayload(kPayloadBytes);
    const auto largePayload = makeRawPayload(kLargeBytes);

    std::vector<Measurement> results;
    results.reserve(10);

    results.push_back(median("direct call", repetitions, [&] { return runDirectCall(events, smallPayload); }));
    results.push_back(median("std::function", repetitions, [&] { return runStdFunction(events, smallPayload); }));
    results.push_back(median("atomic fetch_add", repetitions, [&] { return runAtomicFetchAdd(events); }));
    results.push_back(
        median("memcpy 32B", repetitions, [&] { return runMemcpy(events, smallPayload, "memcpy 32B"); }));
    results.push_back(
        median("memcpy 4KiB", repetitions, [&] { return runMemcpy(events, largePayload, "memcpy 4KiB"); }));
    results.push_back(
        median("mutex queue (batch)", repetitions, [&] { return runMutexQueue(events, smallPayload); }));
    results.push_back(
        median("mutex+condvar queue", repetitions, [&] { return runMutexCondvarQueue(events, smallPayload); }));

    {
        BusHandle  bus;
        const auto event   = registerRawEvent(bus.handle, "CompareRawSingle");
        auto       payload = smallPayload;

        results.push_back(median("EventBus raw-32B (1 thread)", repetitions, [&] {
            return runBusSingleThreaded(bus.handle, event, payload, events, "EventBus raw-32B (1 thread)");
        }));
    }

    {
        BusHandle  bus;
        const auto event   = registerRawEvent(bus.handle, "CompareRawWorker");
        auto       payload = smallPayload;

        results.push_back(median("EventBus raw-32B (1 worker)", repetitions, [&] {
            return runBusOneWorker(bus.handle, event, payload, events, "EventBus raw-32B (1 worker)");
        }));
    }

    std::sort(results.begin(), results.end(), [events](const Measurement& lhs, const Measurement& rhs) {
        return lhs.perSecond(events) > rhs.perSecond(events);
    });

    printTable(results, events);
    printHumanScale(results, events);

    const bool allValid = std::all_of(results.begin(), results.end(), [](const Measurement& result) {
        return result.correct();
    });

    std::printf("\n");
    for (const auto& result : results) {
        if (not result.correct()) {
            std::printf("INVALID %-26s checksum=%llu expected=%llu rejected=%llu seconds=%.6f\n",
                        result.name.c_str(),
                        static_cast<unsigned long long>(result.checksum),
                        static_cast<unsigned long long>(result.expected),
                        static_cast<unsigned long long>(result.rejected),
                        result.seconds);
        }
    }

    return allValid ? 0 : 1;
}