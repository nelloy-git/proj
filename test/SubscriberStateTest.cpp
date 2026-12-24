#include "impl/Subscriber.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

using ebe::impl::Result;
using ebe::impl::Subscriber;

struct Counter {
    std::atomic<int> calls{0};
};

Result countProcess(void* object, EventId /*event*/, ebe::impl::Payload /*payload*/) {
    static_cast<Counter*>(object)->calls.fetch_add(1, std::memory_order_relaxed);
    return Result::COMPLETE;
}

Result throwingProcess(void* /*object*/, EventId /*event*/, ebe::impl::Payload /*payload*/) {
    throw std::runtime_error{"callback failure"};
}

Result unsubscribeProcess(void* /*object*/, EventId /*event*/, ebe::impl::Payload /*payload*/) {
    return Result::UNSUBSCRIBE;
}

TEST(Subscriber, CreateReturnsAliveStorage) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);

    ASSERT_TRUE(storage.has_value());
    EXPECT_TRUE(storage->operator->()->isAlive());
}

TEST(Subscriber, AlignsToConfiguredCacheLineSize) {
    static_assert(alignof(Subscriber) >= ebe::detail::kCacheLineSize,
                  "subscriber must be aligned to the configured cache line size");
    EXPECT_EQ(alignof(Subscriber) % ebe::detail::kCacheLineSize, 0u);
}

TEST(Subscriber, TryCaptureWriteSucceedsThenReportsBusy) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    auto first = storage->operator->()->tryCaptureWrite();
    ASSERT_TRUE(first.has_value());
    EXPECT_FALSE(storage->operator->()->tryCaptureWrite().has_value());

    first.reset();
    EXPECT_TRUE(storage->operator->()->tryCaptureWrite().has_value());
}

TEST(Subscriber, MarkDeadIsNonBlockingAndMakesStateDead) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    auto capture = storage->operator->()->tryCaptureWrite();
    ASSERT_TRUE(capture.has_value());

    storage->operator->()->markDead();  // must not block while the capture is held

    EXPECT_FALSE(storage->operator->()->isAlive());
    EXPECT_FALSE(storage->operator->()->tryCaptureWrite().has_value());
}

TEST(Subscriber, DieWaitsForInFlightCapture) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    auto capture = storage->operator->()->tryCaptureWrite();
    ASSERT_TRUE(capture.has_value());

    std::atomic<bool> dieReturned{false};
    std::thread       killer([&] {
        storage->operator->()->die();
        dieReturned.store(true, std::memory_order_release);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(dieReturned.load(std::memory_order_acquire));

    capture.reset();
    killer.join();

    EXPECT_TRUE(dieReturned.load(std::memory_order_acquire));
    EXPECT_FALSE(storage->operator->()->isAlive());
}

TEST(Subscriber, DieIsIdempotent) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    storage->operator->()->die();
    storage->operator->()->die();

    EXPECT_FALSE(storage->operator->()->isAlive());
}

TEST(Subscriber, ProcessRunsCallbackUnderCapture) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    auto capture = storage->operator->()->tryCaptureWrite();
    ASSERT_TRUE(capture.has_value());

    EXPECT_EQ(capture->process(EventId{1u}, ebe::impl::Payload{}), Result::COMPLETE);
    EXPECT_EQ(capture->process(EventId{2u}, ebe::impl::Payload{}), Result::COMPLETE);
    EXPECT_EQ(counter.calls.load(), 2);
}

TEST(Subscriber, ProcessReturnsRejectedForNullCallback) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, nullptr, nullptr);
    ASSERT_TRUE(storage.has_value());

    auto capture = storage->operator->()->tryCaptureWrite();
    ASSERT_TRUE(capture.has_value());
    EXPECT_EQ(capture->process(EventId{1u}, ebe::impl::Payload{}), Result::REJECTED);
}

TEST(Subscriber, ProcessReleasesCaptureWhenCallbackThrows) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &throwingProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    auto capture = storage->operator->()->tryCaptureWrite();
    ASSERT_TRUE(capture.has_value());
    EXPECT_THROW(static_cast<void>(capture->process(EventId{1u}, ebe::impl::Payload{})), std::runtime_error);
    capture.reset();

    EXPECT_TRUE(storage->operator->()->tryCaptureWrite().has_value());
}

TEST(Subscriber, UnsubscribeResultIsPropagated) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &unsubscribeProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    auto capture = storage->operator->()->tryCaptureWrite();
    ASSERT_TRUE(capture.has_value());
    EXPECT_EQ(capture->process(EventId{1u}, ebe::impl::Payload{}), Result::UNSUBSCRIBE);
}

TEST(Subscriber, OnDestroyRunsExactlyOnce) {
    std::atomic<int> destroyed{0};
    const auto       onDestroy = [](void* p) { static_cast<std::atomic<int>*>(p)->fetch_add(1); };

    {
        auto storage = Subscriber::create(&destroyed, nullptr, onDestroy);
        ASSERT_TRUE(storage.has_value());
        auto shared = storage->share();
        EXPECT_EQ(destroyed.load(), 0);
    }

    EXPECT_EQ(destroyed.load(), 1);
}

TEST(Subscriber, StorageShareKeepsStateAlive) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    {
        auto shared = storage->share();
        storage.reset();

        EXPECT_TRUE(shared->isAlive());
    }
}

TEST(Subscriber, ConcurrentTryCaptureWriteNeverOverlaps) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    std::atomic<int>  holders{0};
    std::atomic<int>  overlaps{0};
    std::atomic<bool> stop{false};

    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&] {
            while (not stop.load(std::memory_order_relaxed)) {
                auto capture = storage->operator->()->tryCaptureWrite();
                if (not capture.has_value()) {
                    continue;
                }
                if (holders.fetch_add(1, std::memory_order_acq_rel) != 0) {
                    overlaps.fetch_add(1, std::memory_order_relaxed);
                }
                holders.fetch_sub(1, std::memory_order_acq_rel);
            }
        });
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stop.store(true, std::memory_order_relaxed);
    for (auto& worker : workers) {
        worker.join();
    }

    EXPECT_EQ(overlaps.load(), 0);
}

TEST(Subscriber, DieTerminatesUnderContention) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    std::atomic<bool> stop{false};

    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&] {
            while (not stop.load(std::memory_order_relaxed)) {
                auto capture = storage->operator->()->tryCaptureWrite();
                if (capture.has_value()) {
                    capture.reset();
                }
            }
        });
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    std::atomic<bool> dieReturned{false};
    std::thread       killer([&] {
        storage->operator->()->die();
        dieReturned.store(true, std::memory_order_release);
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (not dieReturned.load(std::memory_order_acquire)) {
        ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "die() did not return";
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    EXPECT_FALSE(storage->operator->()->isAlive());
    EXPECT_FALSE(storage->operator->()->tryCaptureWrite().has_value());

    stop.store(true, std::memory_order_relaxed);
    for (auto& worker : workers) {
        worker.join();
    }
    killer.join();
}

TEST(Subscriber, ConcurrentDieCallsAllReturn) {
    Counter counter;
    auto    storage = Subscriber::create(&counter, &countProcess, nullptr);
    ASSERT_TRUE(storage.has_value());

    std::atomic<int>         returned{0};
    std::vector<std::thread> killers;
    for (int t = 0; t < 4; ++t) {
        killers.emplace_back([&] {
            storage->operator->()->die();
            returned.fetch_add(1, std::memory_order_relaxed);
        });
    }
    for (auto& killer : killers) {
        killer.join();
    }

    EXPECT_EQ(returned.load(), 4);
    EXPECT_FALSE(storage->operator->()->isAlive());
}

}  // namespace
