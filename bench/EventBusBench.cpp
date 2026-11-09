#include "ebe_c_api.h"

#include "Bench_generated.h"

#include <flatbuffers/flatbuffers.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {

struct Sink {
    std::atomic<std::uint64_t> count{0};
    std::atomic<std::uint64_t> checksum{0};
};

ebe_result EBE_CALL onEvent(void* user, ebe_event_id, ebe_buffer payload) {
    auto* sink = static_cast<Sink*>(user);
    sink->count.fetch_add(1, std::memory_order_relaxed);
    if (payload.size != 0) {
        sink->checksum.fetch_add(payload.data[0], std::memory_order_relaxed);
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
};

/// Registers a schema-less event.
ebe_event_id registerRawEvent(ebe_bus* bus, const char* name) {
    ebe_event_id event = 0;
    if (ebe_register_event(bus, name, EBE_SCHEMA_NONE, &event) != EBE_STATUS_OK) {
        return 0;
    }
    return event;
}

/// Registers the Bench schema together with its embedded binary schema.
ebe_event_id registerBenchEvent(ebe_bus* bus, const char* name) {
    ebe_schema_info info{};
    info.name            = "Bench";
    info.version         = 1;
    info.file_identifier = "BNCH";
    info.bfbs            = ebe::bench::Bench::BinarySchema::data();
    info.bfbs_size       = ebe::bench::Bench::BinarySchema::size();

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
Result runSingleThreaded(ebe_bus*                          bus,
                         ebe_event_id                      event,
                         const std::vector<std::uint8_t>& payload,
                         std::size_t                       events) {
    Sink              sink;
    ebe_subscriber_id subscriber = 0;
    if (ebe_register_subscriber(bus, &onEvent, &sink, &subscriber) != EBE_STATUS_OK) {
        return {};
    }
    if (ebe_subscribe(bus, event, subscriber) != EBE_STATUS_OK) {
        return {};
    }

    const auto start = std::chrono::steady_clock::now();

    std::size_t published = 0;
    while (published < events) {
        // Fill the queue.
        while (published < events) {
            ebe_dispatch_report report{};
            if (ebe_publish(bus, event, asBuffer(payload), &report) != EBE_STATUS_OK) {
                return {};
            }
            if (report.queued == 0) {
                break;
            }
            published += report.queued;
        }

        // Drain it.
        ebe_dispatch_report dispatched{};
        ebe_execute_all(bus, &dispatched);
        if (dispatched.completed == 0 and dispatched.rejected == 0) {
            break;  // the payload was rejected: nothing will ever be queued
        }
    }

    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    ebe_unsubscribe(bus, event, subscriber);
    ebe_unregister_subscriber(bus, subscriber);

    return Result{seconds, sink.checksum.load(std::memory_order_relaxed)};
}

/// Publishes from the calling thread while `workers` threads drain the queue.
Result runConcurrent(ebe_bus*                          bus,
                     ebe_event_id                      event,
                     const std::vector<std::uint8_t>& payload,
                     std::size_t                       events,
                     int                               workers) {
    Sink              sink;
    ebe_subscriber_id subscriber = 0;
    if (ebe_register_subscriber(bus, &onEvent, &sink, &subscriber) != EBE_STATUS_OK) {
        return {};
    }
    if (ebe_subscribe(bus, event, subscriber) != EBE_STATUS_OK) {
        return {};
    }

    std::atomic<std::size_t> processed{0};
    std::atomic<bool>        stop{false};
    std::atomic<bool>        failed{false};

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
                processed.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    std::size_t published = 0;
    while (published < events) {
        ebe_dispatch_report report{};
        if (ebe_publish(bus, event, asBuffer(payload), &report) != EBE_STATUS_OK) {
            break;
        }
        if (report.queued == 0 and report.rejected != 0) {
            failed.store(true, std::memory_order_release);
            break;
        }
        published += report.queued;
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

    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    ebe_unsubscribe(bus, event, subscriber);
    ebe_unregister_subscriber(bus, subscriber);

    return Result{seconds, sink.checksum.load(std::memory_order_relaxed)};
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
    std::printf("%-30s %9zu events  %8.3f s  %12.0f events/s  checksum=%llu\n",
                name,
                events,
                result.seconds,
                perSecond,
                static_cast<unsigned long long>(result.checksum));
}

}  // namespace

int main(int argc, char** argv) {
    const bool        smoke = argc > 1 and std::strcmp(argv[1], "--smoke") == 0;
    const std::size_t scale = smoke ? 1 : 20;

    const std::size_t smallEvents = 20'000 * scale;
    const std::size_t largeEvents = 5'000 * scale;

    std::printf("EventBus benchmark (%s)\n", smoke ? "smoke" : "full");

    {
        BusHandle  bus;
        const auto event   = registerRawEvent(bus.handle, "RawSmall");
        const auto payload = makeRawPayload(32);

        report("raw-32B single-threaded", smallEvents, runSingleThreaded(bus.handle, event, payload, smallEvents));
        report("raw-32B 1 worker", smallEvents, runConcurrent(bus.handle, event, payload, smallEvents, 1));
        report("raw-32B 4 workers", smallEvents, runConcurrent(bus.handle, event, payload, smallEvents, 4));
        report("raw-32B 8 workers", smallEvents, runConcurrent(bus.handle, event, payload, smallEvents, 8));
    }

    {
        BusHandle  bus;
        const auto event   = registerRawEvent(bus.handle, "RawLarge");
        const auto payload = makeRawPayload(4096);

        report("raw-4KiB single-threaded", largeEvents, runSingleThreaded(bus.handle, event, payload, largeEvents));
        report("raw-4KiB 1 worker", largeEvents, runConcurrent(bus.handle, event, payload, largeEvents, 1));
        report("raw-4KiB 4 workers", largeEvents, runConcurrent(bus.handle, event, payload, largeEvents, 4));
    }

    {
        BusHandle  bus;
        const auto event   = registerBenchEvent(bus.handle, "BenchSmall");
        const auto payload = makeBenchPayload(32);

        report("fb-32B single-threaded", smallEvents, runSingleThreaded(bus.handle, event, payload, smallEvents));
        report("fb-32B 1 worker", smallEvents, runConcurrent(bus.handle, event, payload, smallEvents, 1));
        report("fb-32B 4 workers", smallEvents, runConcurrent(bus.handle, event, payload, smallEvents, 4));
        report("fb-32B 8 workers", smallEvents, runConcurrent(bus.handle, event, payload, smallEvents, 8));
    }

    return 0;
}

