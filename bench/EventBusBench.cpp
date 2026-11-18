#include "ebe_c_api.h"

#include "Bench_bfbs_generated.h"
#include "Bench_generated.h"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace {

enum class PayloadKind { Raw, FlatBuffer };

struct LatencyStats {
    std::uint64_t p50{0};
    std::uint64_t p95{0};
    std::uint64_t p99{0};
    std::uint64_t max{0};
};

struct Sink {
    std::atomic<std::uint64_t>              count{0};
    std::atomic<std::uint64_t>              checksum{0};
    PayloadKind                             kind{PayloadKind::Raw};
    std::vector<std::atomic<std::uint64_t>> publishTimestamps;
    std::vector<std::uint64_t>              latencies;
};

std::uint64_t nowNanos() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

ebe_result EBE_CALL onEvent(void* user, ebe_event_id, ebe_buffer payload) {
    auto* sink = static_cast<Sink*>(user);
    sink->count.fetch_add(1, std::memory_order_relaxed);

    std::uint64_t sequence = 0;
    if (sink->kind == PayloadKind::Raw) {
        if (payload.size >= sizeof(sequence)) {
            std::memcpy(&sequence, payload.data, sizeof(sequence));
        }
    } else if (payload.size != 0) {
        const auto* bench = flatbuffers::GetRoot<ebe::bench::Bench>(payload.data);
        sequence          = static_cast<std::uint64_t>(bench->value());
    }

    sink->checksum.fetch_add(sequence, std::memory_order_relaxed);

    if (sequence < sink->latencies.size()) {
        const auto published = sink->publishTimestamps[sequence].load(std::memory_order_acquire);
        const auto now       = nowNanos();
        if (published != 0 and now >= published) {
            sink->latencies[sequence] = now - published;
        }
    }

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

struct Result {
    double        seconds{0.0};
    std::uint64_t checksum{0};
    std::uint64_t dropped{0};
    std::uint64_t rejected{0};
    LatencyStats  latency;
};

LatencyStats computeLatencyStats(const std::vector<std::uint64_t>& latencies) {
    std::vector<std::uint64_t> samples;
    samples.reserve(latencies.size());
    for (const auto value : latencies) {
        if (value != 0) {
            samples.push_back(value);
        }
    }
    if (samples.empty()) {
        return {};
    }

    std::sort(samples.begin(), samples.end());
    const auto percentile = [&samples](double p) {
        const auto index = static_cast<std::size_t>(p * static_cast<double>(samples.size() - 1));
        return samples[index];
    };

    return LatencyStats{percentile(0.50), percentile(0.95), percentile(0.99), samples.back()};
}

/// Writes the sequence number into the payload so the subscriber can match it with the publish timestamp.
void stampPayload(std::vector<std::uint8_t>& payload, PayloadKind kind, std::uint64_t sequence) {
    if (kind == PayloadKind::Raw) {
        std::memcpy(payload.data(), &sequence, sizeof(sequence));
    } else {
        flatbuffers::GetMutableRoot<ebe::bench::Bench>(payload.data())
            ->mutate_value(static_cast<std::int32_t>(sequence));
    }
}

/// Registers a schema-less event.
ebe_event_id registerRawEvent(ebe_bus* bus, const char* name) {
    ebe_event_id event = 0;
    if (ebe_register_event(bus, name, EBE_SCHEMA_NONE, &event) != EBE_STATUS_OK) {
        return 0;
    }
    return event;
}

/// Registers the Bench schema and the event.
ebe_event_id registerBenchEvent(ebe_bus* bus, const char* name) {
    ebe_schema_info info{};
    info.name               = "Bench";
    info.binary_schema      = ebe::bench::BenchBinarySchema::data();
    info.binary_schema_size = ebe::bench::BenchBinarySchema::size();

    ebe_event_id event = 0;
    if (ebe_register_event_with_schema(bus, name, &info, &event) != EBE_STATUS_OK) {
        return 0;
    }
    return event;
}

ebe_buffer asBuffer(const std::vector<std::uint8_t>& payload) {
    return ebe_buffer{payload.data(), static_cast<std::uint64_t>(payload.size())};
}

/// Publishes and drains in batches on the calling thread.
Result runSingleThreaded(ebe_bus*                      bus,
                         ebe_event_id                  event,
                         std::vector<std::uint8_t>&    payload,
                         std::size_t                   events,
                         PayloadKind                   kind) {
    Sink sink;
    sink.kind              = kind;
    sink.publishTimestamps = std::vector<std::atomic<std::uint64_t>>(events);
    sink.latencies.assign(events, 0);

    ebe_subscriber_id subscriber = 0;
    if (ebe_register_subscriber(bus, &onEvent, &sink, &subscriber) != EBE_STATUS_OK) {
        return {};
    }
    if (ebe_subscribe(bus, event, subscriber) != EBE_STATUS_OK) {
        return {};
    }

    std::uint64_t dropped  = 0;
    std::uint64_t rejected = 0;
    std::uint64_t sequence = 0;

    const auto start = std::chrono::steady_clock::now();

    std::size_t published = 0;
    while (published < events) {
        // Fill the queue.
        while (published < events) {
            stampPayload(payload, kind, sequence);
            sink.publishTimestamps[sequence].store(nowNanos(), std::memory_order_release);

            ebe_dispatch_report report{};
            if (ebe_publish(bus, event, asBuffer(payload), &report) != EBE_STATUS_OK) {
                return {};
            }
            dropped += report.dropped;
            rejected += report.rejected;
            if (report.queued == 0) {
                break;
            }
            ++sequence;
            published += report.queued;
        }

        // Drain it.
        ebe_dispatch_report dispatched{};
        ebe_execute_all(bus, &dispatched);
        rejected += dispatched.rejected;
        if (dispatched.completed == 0 and dispatched.rejected == 0) {
            break;  // the payload was rejected: nothing will ever be queued
        }
    }

    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    ebe_unsubscribe(bus, event, subscriber);
    ebe_unregister_subscriber(bus, subscriber);

    return Result{seconds,
                  sink.checksum.load(std::memory_order_relaxed),
                  dropped,
                  rejected,
                  computeLatencyStats(sink.latencies)};
}

/// Publishes from the calling thread while `workers` threads drain the queue.
Result runConcurrent(ebe_bus*                      bus,
                     ebe_event_id                  event,
                     std::vector<std::uint8_t>&    payload,
                     std::size_t                   events,
                     int                           workers,
                     PayloadKind                   kind) {
    Sink sink;
    sink.kind              = kind;
    sink.publishTimestamps = std::vector<std::atomic<std::uint64_t>>(events);
    sink.latencies.assign(events, 0);

    ebe_subscriber_id subscriber = 0;
    if (ebe_register_subscriber(bus, &onEvent, &sink, &subscriber) != EBE_STATUS_OK) {
        return {};
    }
    if (ebe_subscribe(bus, event, subscriber) != EBE_STATUS_OK) {
        return {};
    }

    std::atomic<std::size_t>  processed{0};
    std::atomic<std::uint64_t> rejectedCount{0};
    std::atomic<bool>         stop{false};
    std::atomic<bool>         failed{false};

    const auto start = std::chrono::steady_clock::now();

    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(workers));
    for (int i = 0; i < workers; ++i) {
        threads.emplace_back([&] {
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
    }

    std::uint64_t dropped  = 0;
    std::uint64_t rejected = 0;
    std::uint64_t sequence = 0;
    std::size_t   published = 0;
    while (published < events) {
        stampPayload(payload, kind, sequence);
        sink.publishTimestamps[sequence].store(nowNanos(), std::memory_order_release);

        ebe_dispatch_report report{};
        if (ebe_publish(bus, event, asBuffer(payload), &report) != EBE_STATUS_OK) {
            break;
        }
        dropped += report.dropped;
        rejected += report.rejected;
        if (report.queued == 0 and report.rejected != 0) {
            failed.store(true, std::memory_order_release);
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

    while (not failed.load(std::memory_order_acquire) and processed.load(std::memory_order_acquire) < events) {
        std::this_thread::yield();
    }

    stop.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }

    // Drain anything the workers left behind so the next repetition starts with an empty queue.
    ebe_result leftover = EBE_RESULT_REJECTED;
    while (ebe_execute_next(bus, &leftover) == EBE_STATUS_OK) {
        if (leftover == EBE_RESULT_REJECTED) {
            ++rejected;
        }
    }

    rejected += rejectedCount.load(std::memory_order_relaxed);

    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    ebe_unsubscribe(bus, event, subscriber);
    ebe_unregister_subscriber(bus, subscriber);

    return Result{seconds,
                  sink.checksum.load(std::memory_order_relaxed),
                  dropped,
                  rejected,
                  computeLatencyStats(sink.latencies)};
}

// --- baselines ---------------------------------------------------------------------------------

/// Upper bound: a plain function call in a loop, no queue and no threads.
Result runDirectCall(std::size_t events, const std::vector<std::uint8_t>& payload) {
    std::uint64_t checksum = 0;

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < events; ++i) {
        checksum += payload[i % payload.size()];
    }
    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    return Result{seconds, checksum, 0, 0, {}};
}

/// Cost of type erasure: the same loop through std::function.
Result runStdFunctionCall(std::size_t events, const std::vector<std::uint8_t>& payload) {
    std::uint64_t checksum = 0;
    std::function<void(const std::vector<std::uint8_t>&)> consume = [&checksum](const std::vector<std::uint8_t>& value) {
        checksum += value[0];
    };

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < events; ++i) {
        consume(payload);
    }
    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    return Result{seconds, checksum, 0, 0, {}};
}

/// Cost of copying the payload, without any queue.
Result runMemcpy(std::size_t events, const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> buffer(payload.size());
    std::uint64_t             checksum = 0;

    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < events; ++i) {
        std::memcpy(buffer.data(), payload.data(), payload.size());
        checksum += buffer[0];
    }
    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    return Result{seconds, checksum, 0, 0, {}};
}

/// Simple bounded queue protected by std::mutex: the lock-based baseline for the MPMC queue.
Result runMutexQueue(std::size_t events, const std::vector<std::uint8_t>& payload) {
    std::mutex                             mutex;
    std::vector<std::vector<std::uint8_t>> queue;
    queue.reserve(4096);

    std::uint64_t checksum = 0;

    const auto start = std::chrono::steady_clock::now();

    std::size_t published = 0;
    while (published < events) {
        {
            std::lock_guard lg{mutex};
            while (queue.size() < 4096 and published < events) {
                queue.push_back(payload);
                ++published;
            }
        }
        {
            std::lock_guard lg{mutex};
            for (const auto& entry : queue) {
                checksum += entry[0];
            }
            queue.clear();
        }
    }

    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    return Result{seconds, checksum, 0, 0, {}};
}

std::vector<std::uint8_t> makeRawPayload(std::size_t size) {
    std::vector<std::uint8_t> payload(size);
    for (std::size_t i = 0; i < size; ++i) {
        payload[i] = static_cast<std::uint8_t>((i + 1) & 0xFFu);
    }
    return payload;
}

std::vector<std::uint8_t> makeBenchPayload(std::size_t vectorSize) {
    flatbuffers::FlatBufferBuilder builder;
    const auto                     data    = makeRawPayload(vectorSize);
    const auto                     payload = builder.CreateVector(data);
    ebe::bench::FinishBenchBuffer(builder, ebe::bench::CreateBench(builder, 42, payload));
    const auto buffer = builder.Release();
    return std::vector<std::uint8_t>(buffer.data(), buffer.data() + buffer.size());
}

void report(const char* name, std::size_t events, const Result& result) {
    const double perSecond = result.seconds > 0.0 ? static_cast<double>(events) / result.seconds : 0.0;
    std::printf("%-30s %9zu events  %8.3f s  %12.0f events/s  "
                "p50=%6llu us p95=%6llu us p99=%6llu us  dropped=%llu rejected=%llu  checksum=%llu\n",
                name,
                events,
                result.seconds,
                perSecond,
                static_cast<unsigned long long>(result.latency.p50 / 1000),
                static_cast<unsigned long long>(result.latency.p95 / 1000),
                static_cast<unsigned long long>(result.latency.p99 / 1000),
                static_cast<unsigned long long>(result.dropped),
                static_cast<unsigned long long>(result.rejected),
                static_cast<unsigned long long>(result.checksum));
}

/// Runs a scenario `repetitions` times and reports the median run.
template <typename Fn>
void benchmark(const char* name, std::size_t events, int repetitions, Fn&& fn) {
    std::vector<Result> results;
    results.reserve(static_cast<std::size_t>(repetitions));
    for (int i = 0; i < repetitions; ++i) {
        results.push_back(fn());
    }

    std::sort(results.begin(), results.end(), [](const Result& lhs, const Result& rhs) {
        return lhs.seconds < rhs.seconds;
    });

    report(name, events, results[results.size() / 2]);
}

void reportBaseline(const char* name, std::size_t events, const Result& result) {
    const double perSecond = result.seconds > 0.0 ? static_cast<double>(events) / result.seconds : 0.0;
    std::printf("%-30s %9zu events  %8.3f s  %12.0f events/s  checksum=%llu\n",
                name,
                events,
                result.seconds,
                perSecond,
                static_cast<unsigned long long>(result.checksum));
}

/// Runs a baseline `repetitions` times and reports the median run.
template <typename Fn>
void benchmarkBaseline(const char* name, std::size_t events, int repetitions, Fn&& fn) {
    std::vector<Result> results;
    results.reserve(static_cast<std::size_t>(repetitions));
    for (int i = 0; i < repetitions; ++i) {
        results.push_back(fn());
    }

    std::sort(results.begin(), results.end(), [](const Result& lhs, const Result& rhs) {
        return lhs.seconds < rhs.seconds;
    });

    reportBaseline(name, events, results[results.size() / 2]);
}

}  // namespace

int main(int argc, char** argv) {
    const bool        smoke       = argc > 1 and std::strcmp(argv[1], "--smoke") == 0;
    const std::size_t scale       = smoke ? 1 : 20;
    const int         repetitions = smoke ? 3 : 5;

    const std::size_t smallEvents = 20'000 * scale;
    const std::size_t largeEvents = 5'000 * scale;

    std::printf("EventBus benchmark (%s, %d runs)\n", smoke ? "smoke" : "full", repetitions);

    // Baselines: what the same work costs without the bus.
    {
        auto payload = makeRawPayload(32);

        benchmarkBaseline("baseline direct call", smallEvents, repetitions, [&] {
            return runDirectCall(smallEvents, payload);
        });
        benchmarkBaseline("baseline std::function", smallEvents, repetitions, [&] {
            return runStdFunctionCall(smallEvents, payload);
        });
        benchmarkBaseline("baseline memcpy-32B", smallEvents, repetitions, [&] {
            return runMemcpy(smallEvents, payload);
        });
        benchmarkBaseline("baseline mutex-queue", smallEvents, repetitions, [&] {
            return runMutexQueue(smallEvents, payload);
        });
    }

    {
        auto payload = makeRawPayload(4096);

        benchmarkBaseline("baseline memcpy-4KiB", largeEvents, repetitions, [&] {
            return runMemcpy(largeEvents, payload);
        });
    }

    {
        BusHandle  bus;
        const auto event   = registerRawEvent(bus.handle, "RawSmall");
        auto       payload = makeRawPayload(32);

        benchmark("raw-32B single-threaded", smallEvents, repetitions, [&] {
            return runSingleThreaded(bus.handle, event, payload, smallEvents, PayloadKind::Raw);
        });
        benchmark("raw-32B 1 worker", smallEvents, repetitions, [&] {
            return runConcurrent(bus.handle, event, payload, smallEvents, 1, PayloadKind::Raw);
        });
        benchmark("raw-32B 4 workers", smallEvents, repetitions, [&] {
            return runConcurrent(bus.handle, event, payload, smallEvents, 4, PayloadKind::Raw);
        });
        benchmark("raw-32B 8 workers", smallEvents, repetitions, [&] {
            return runConcurrent(bus.handle, event, payload, smallEvents, 8, PayloadKind::Raw);
        });
    }

    {
        BusHandle  bus;
        const auto event   = registerRawEvent(bus.handle, "RawLarge");
        auto       payload = makeRawPayload(4096);

        benchmark("raw-4KiB single-threaded", largeEvents, repetitions, [&] {
            return runSingleThreaded(bus.handle, event, payload, largeEvents, PayloadKind::Raw);
        });
        benchmark("raw-4KiB 1 worker", largeEvents, repetitions, [&] {
            return runConcurrent(bus.handle, event, payload, largeEvents, 1, PayloadKind::Raw);
        });
        benchmark("raw-4KiB 4 workers", largeEvents, repetitions, [&] {
            return runConcurrent(bus.handle, event, payload, largeEvents, 4, PayloadKind::Raw);
        });
    }

    {
        BusHandle  bus;
        const auto event   = registerBenchEvent(bus.handle, "BenchSmall");
        auto       payload = makeBenchPayload(32);

        benchmark("fb-32B single-threaded", smallEvents, repetitions, [&] {
            return runSingleThreaded(bus.handle, event, payload, smallEvents, PayloadKind::FlatBuffer);
        });
        benchmark("fb-32B 1 worker", smallEvents, repetitions, [&] {
            return runConcurrent(bus.handle, event, payload, smallEvents, 1, PayloadKind::FlatBuffer);
        });
        benchmark("fb-32B 4 workers", smallEvents, repetitions, [&] {
            return runConcurrent(bus.handle, event, payload, smallEvents, 4, PayloadKind::FlatBuffer);
        });
        benchmark("fb-32B 8 workers", smallEvents, repetitions, [&] {
            return runConcurrent(bus.handle, event, payload, smallEvents, 8, PayloadKind::FlatBuffer);
        });
    }

    return 0;
}
