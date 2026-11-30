// Measures EventBus throughput when independent subscribers are drained by independent workers.
//
// One event per subscriber; the producer round-robins across events; every worker drains whichever
// subscriber it picks from the injection queue. This is the configuration that can scale with the
// worker count: a single subscriber is serialised by its exclusive write capture, so adding workers
// to one subscriber only measures contention.
//
// The callback runs under the subscriber's exclusive write capture, so it mutates its sink without
// atomics. That keeps the measurement focused on the bus instead of on the callback's bookkeeping.
#include "ebe_c_api.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Sink {
    std::uint64_t count{0};
    std::uint64_t checksum{0};
};

ebe_result EBE_CALL onEvent(void* user, ebe_event_id, ebe_buffer payload) {
    auto* sink = static_cast<Sink*>(user);
    ++sink->count;

    std::uint64_t sequence = 0;
    if (payload.size >= sizeof(sequence)) {
        std::memcpy(&sequence, payload.data, sizeof(sequence));
    }
    sink->checksum += sequence;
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

std::uint64_t expectedChecksum(std::size_t events) {
    return static_cast<std::uint64_t>(events) * static_cast<std::uint64_t>(events - 1) / 2;
}

/// Peak resident set size of the process, in KiB (Linux only; 0 when unavailable).
std::size_t peakRssKb() {
    std::ifstream status("/proc/self/status");
    std::string   line;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) == 0) {
            std::size_t kb = 0;
            std::sscanf(line.c_str(), "VmHWM: %zu kB", &kb);
            return kb;
        }
    }
    return 0;
}

struct Result {
    double        seconds{0.0};
    std::uint64_t checksum{0};
    std::uint64_t rejected{0};
    std::uint64_t delivered{0};
};

/// Registers `subscribers` independent (event, subscriber) pairs.
bool setup(ebe_bus*                        bus,
           std::size_t                     subscribers,
           std::vector<ebe_event_id>&      events,
           std::vector<ebe_subscriber_id>& ids,
           std::vector<Sink>&              sinks) {
    events.resize(subscribers);
    ids.resize(subscribers);
    sinks.resize(subscribers);

    for (std::size_t i = 0; i < subscribers; ++i) {
        const std::string name = "Multi" + std::to_string(i);
        if (ebe_register_event(bus, name.c_str(), EBE_SCHEMA_NONE, &events[i]) != EBE_STATUS_OK) {
            return false;
        }
        if (ebe_register_subscriber(bus, &onEvent, &sinks[i], &ids[i]) != EBE_STATUS_OK) {
            return false;
        }
        if (ebe_subscribe(bus, events[i], ids[i]) != EBE_STATUS_OK) {
            return false;
        }
    }
    return true;
}

void teardown(ebe_bus* bus, const std::vector<ebe_event_id>& events, const std::vector<ebe_subscriber_id>& ids) {
    for (std::size_t i = 0; i < events.size(); ++i) {
        ebe_unsubscribe(bus, events[i], ids[i]);
        ebe_unregister_subscriber(bus, ids[i]);
    }
}

enum class Mode { Burst, RoundRobin };

void publishOne(ebe_bus*                  bus,
                ebe_event_id              event,
                std::size_t               sequence,
                std::vector<std::uint8_t>& payload,
                std::atomic<bool>&        failed) {
    std::memcpy(payload.data(), &sequence, sizeof(sequence));

    ebe_dispatch_report report{};
    if (ebe_publish(bus, event, ebe_buffer{payload.data(), payload.size()}, &report) != EBE_STATUS_OK) {
        failed.store(true, std::memory_order_release);
        return;
    }
    if (report.queued == 0 and report.rejected != 0) {
        failed.store(true, std::memory_order_release);
        return;
    }
    if (report.skipped != 0) {
        std::this_thread::yield();
    }
}

Result run(ebe_bus*                        bus,
           const std::vector<ebe_event_id>& events,
           std::vector<Sink>&              sinks,
           std::size_t                     totalEvents,
           int                             workers,
           int                             producers,
           Mode                            mode,
           std::size_t                     burst) {
    std::atomic<std::size_t>   processed{0};
    std::atomic<std::uint64_t> rejected{0};
    std::atomic<bool>          stop{false};
    std::atomic<bool>          failed{false};

    const auto start = std::chrono::steady_clock::now();

    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(workers + producers));
    for (int i = 0; i < workers; ++i) {
        threads.emplace_back([&] {
            while (not stop.load(std::memory_order_acquire)) {
                ebe_dispatch_report report{};
                const auto          status = ebe_execute_next_batch(bus, &report);
                if (status == EBE_STATUS_EMPTY) {
                    std::this_thread::yield();
                    continue;
                }
                if (status != EBE_STATUS_OK) {
                    break;
                }
                rejected.fetch_add(report.rejected, std::memory_order_relaxed);
                processed.fetch_add(report.completed + report.rejected + report.unsubscribed,
                                    std::memory_order_relaxed);
            }
        });
    }

    // Producers: each owns a contiguous sequence range. Burst mode cycles through a contiguous
    // block of subscribers, `burst` events each; round-robin mode strides across all subscribers.
    const std::size_t chunk = (totalEvents + static_cast<std::size_t>(producers) - 1) /
                              static_cast<std::size_t>(producers);
    for (int p = 0; p < producers; ++p) {
        threads.emplace_back([&, p] {
            std::vector<std::uint8_t> payload(32, 0);
            const auto                begin = std::min(totalEvents, static_cast<std::size_t>(p) * chunk);
            const auto                end   = std::min(totalEvents, begin + chunk);
            if (begin >= end) {
                return;
            }

            if (mode == Mode::Burst) {
                const auto subBegin = static_cast<std::size_t>(p) * events.size() /
                                      static_cast<std::size_t>(producers);
                const auto subEnd = static_cast<std::size_t>(p + 1) * events.size() /
                                    static_cast<std::size_t>(producers);
                if (subBegin >= subEnd) {
                    return;
                }

                std::size_t sub = subBegin;
                for (std::size_t sequence = begin; sequence < end;) {
                    const auto event = events[sub];
                    const auto limit = std::min(end, sequence + burst);
                    for (; sequence < limit; ++sequence) {
                        publishOne(bus, event, sequence, payload, failed);
                        if (failed.load(std::memory_order_relaxed)) {
                            return;
                        }
                    }
                    if (++sub == subEnd) {
                        sub = subBegin;
                    }
                }
            } else {
                std::size_t k = static_cast<std::size_t>(p);
                for (std::size_t sequence = begin; sequence < end; ++sequence) {
                    publishOne(bus, events[k % events.size()], sequence, payload, failed);
                    if (failed.load(std::memory_order_relaxed)) {
                        return;
                    }
                    k += static_cast<std::size_t>(producers);
                }
            }
        });
    }

    while (not failed.load(std::memory_order_acquire) and processed.load(std::memory_order_acquire) < totalEvents) {
        std::this_thread::yield();
    }

    stop.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }

    // Drain anything the workers left behind so the next repetition starts clean.
    ebe_dispatch_report leftover{};
    while (ebe_execute_next_batch(bus, &leftover) == EBE_STATUS_OK) {
        rejected.fetch_add(leftover.rejected, std::memory_order_relaxed);
    }

    const auto end     = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(end - start).count();

    std::uint64_t checksum  = 0;
    std::uint64_t delivered = 0;
    for (const auto& sink : sinks) {
        checksum += sink.checksum;
        delivered += sink.count;
    }

    return Result{seconds, checksum, rejected.load(std::memory_order_relaxed), delivered};
}

}  // namespace

int main(int argc, char** argv) {
    std::size_t subscribers = 8;
    std::size_t events      = 200'000;
    int         workers     = 8;
    int         producers   = 0;  // 0 -> min(subscribers, hardware threads)
    int         repetitions = 5;
    Mode        mode        = Mode::Burst;
    std::size_t burst       = 64;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--smoke") {
            subscribers = 8;
            events      = 20'000;
            workers     = 8;
            producers   = 0;
            repetitions = 3;
        } else if (arg == "--subscribers" and i + 1 < argc) {
            subscribers = static_cast<std::size_t>(std::stoul(argv[++i]));
        } else if (arg == "--events" and i + 1 < argc) {
            events = static_cast<std::size_t>(std::stoul(argv[++i]));
        } else if (arg == "--workers" and i + 1 < argc) {
            workers = std::stoi(argv[++i]);
        } else if (arg == "--producers" and i + 1 < argc) {
            producers = std::stoi(argv[++i]);
        } else if (arg == "--mode" and i + 1 < argc) {
            const std::string value = argv[++i];
            if (value == "burst") {
                mode = Mode::Burst;
            } else if (value == "round-robin") {
                mode = Mode::RoundRobin;
            } else {
                std::printf("unknown mode '%s' (expected burst or round-robin)\n", value.c_str());
                return 2;
            }
        } else if (arg == "--burst" and i + 1 < argc) {
            burst = static_cast<std::size_t>(std::stoul(argv[++i]));
        } else if (arg == "--repetitions" and i + 1 < argc) {
            repetitions = std::stoi(argv[++i]);
        }
    }

    if (producers <= 0) {
        const auto hardware = std::thread::hardware_concurrency();
        producers = static_cast<int>(std::min<std::size_t>(subscribers, hardware == 0 ? 8 : hardware));
    }
    if (producers > static_cast<int>(subscribers)) {
        producers = static_cast<int>(subscribers);
    }
    if (burst == 0) {
        burst = 1;
    }

    if (subscribers == 0 or events == 0 or workers <= 0 or producers <= 0 or repetitions <= 0) {
        std::printf("usage: %s [--smoke] [--subscribers N] [--events N] [--workers N] [--producers N] "
                    "[--mode burst|round-robin] [--burst N] [--repetitions N]\n",
                    argv[0]);
        return 2;
    }

    std::printf("Multi-subscriber throughput (%zu subscribers, %zu events, %d workers, %d producers, "
                "mode=%s, burst=%zu, %d runs)\n",
                subscribers,
                events,
                workers,
                producers,
                mode == Mode::Burst ? "burst" : "round-robin",
                burst,
                repetitions);

    std::vector<Result> results;
    results.reserve(static_cast<std::size_t>(repetitions));
    std::vector<double> setupTimes;
    setupTimes.reserve(static_cast<std::size_t>(repetitions));

    for (int runIndex = 0; runIndex < repetitions; ++runIndex) {
        BusHandle                      bus;
        std::vector<ebe_event_id>      eventIds;
        std::vector<ebe_subscriber_id> subscriberIds;
        std::vector<Sink>              sinks;

        const auto setupStart = std::chrono::steady_clock::now();
        if (bus.handle == nullptr or not setup(bus.handle, subscribers, eventIds, subscriberIds, sinks)) {
            std::printf("setup failed\n");
            return 1;
        }
        const auto setupEnd = std::chrono::steady_clock::now();
        setupTimes.push_back(std::chrono::duration<double>(setupEnd - setupStart).count());

        results.push_back(run(bus.handle, eventIds, sinks, events, workers, producers, mode, burst));
        teardown(bus.handle, eventIds, subscriberIds);
    }

    std::sort(results.begin(), results.end(), [](const Result& lhs, const Result& rhs) {
        return lhs.seconds < rhs.seconds;
    });
    const auto& median = results[results.size() / 2];

    std::sort(setupTimes.begin(), setupTimes.end());
    const double setupMedian = setupTimes[setupTimes.size() / 2];
    const auto   rssKb       = peakRssKb();

    const double rate = median.seconds > 0.0 ? static_cast<double>(events) / median.seconds : 0.0;
    const double ns   = rate > 0.0 ? 1e9 / rate : 0.0;
    const bool   ok   = median.checksum == expectedChecksum(events) and median.rejected == 0 and
                    median.delivered == events;

    std::printf("%-28s %12.0f events/s  %8.1f ns/event  delivered=%llu rejected=%llu  check=%s\n",
                "EventBus multi-subscriber",
                rate,
                ns,
                static_cast<unsigned long long>(median.delivered),
                static_cast<unsigned long long>(median.rejected),
                ok ? "OK" : "INVALID");
    std::printf("setup: %.3f s  peak RSS: %.1f MB\n", setupMedian, static_cast<double>(rssKb) / 1024.0);

    if (not ok) {
        std::printf("INVALID checksum=%llu expected=%llu\n",
                    static_cast<unsigned long long>(median.checksum),
                    static_cast<unsigned long long>(expectedChecksum(events)));
    }

    return ok ? 0 : 1;
}

