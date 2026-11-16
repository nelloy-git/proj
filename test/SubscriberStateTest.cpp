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

using Verdict = Subscriber<>::TryLockVerdict;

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

TEST(Subscriber, ConstructsFromObjectAndProcess) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    EXPECT_TRUE(subscriber.isAlive());
    EXPECT_EQ(subscriber.tryLock(), Verdict::SUCCESS);
    subscriber.unlock();
}

TEST(Subscriber, SupportsNonDefaultCacheLineSize) {
    Counter         counter;
    Subscriber<128> subscriber{&counter, &countProcess};

    EXPECT_TRUE(subscriber.isAlive());
}

TEST(Subscriber, TryLockSucceedsThenReportsBusy) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    EXPECT_EQ(subscriber.tryLock(), Verdict::SUCCESS);
    EXPECT_EQ(subscriber.tryLock(), Verdict::BUSY);

    subscriber.unlock();
    EXPECT_EQ(subscriber.tryLock(), Verdict::SUCCESS);
    subscriber.unlock();
}

TEST(Subscriber, MarkDeadIsNonBlockingAndMakesStateDead) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    ASSERT_EQ(subscriber.tryLock(), Verdict::SUCCESS);

    subscriber.markDead();  // must not block while the lock is held

    EXPECT_FALSE(subscriber.isAlive());
    EXPECT_EQ(subscriber.tryLock(), Verdict::DEAD);

    subscriber.unlock();
}

TEST(Subscriber, DieWaitsForInFlightLock) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    ASSERT_EQ(subscriber.tryLock(), Verdict::SUCCESS);

    std::atomic<bool> dieReturned{false};
    std::thread       killer([&] {
        subscriber.die();
        dieReturned.store(true, std::memory_order_release);
    });

    // die() must block while the lock is held.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(dieReturned.load(std::memory_order_acquire));

    subscriber.unlock();
    killer.join();

    EXPECT_TRUE(dieReturned.load(std::memory_order_acquire));
    EXPECT_EQ(subscriber.tryLock(), Verdict::DEAD);
}

TEST(Subscriber, DieIsIdempotent) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    subscriber.die();
    subscriber.die();

    EXPECT_FALSE(subscriber.isAlive());
    EXPECT_EQ(subscriber.tryLock(), Verdict::DEAD);
}

TEST(Subscriber, DispatchRunsCallbackUnderLock) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    EXPECT_EQ(subscriber.dispatch(EventId{1u}, ebe::impl::Payload{}), Result::COMPLETE);
    EXPECT_EQ(counter.calls.load(), 1);

    EXPECT_EQ(subscriber.dispatch(EventId{2u}, ebe::impl::Payload{}), Result::COMPLETE);
    EXPECT_EQ(counter.calls.load(), 2);
}

TEST(Subscriber, DispatchReportsBusyWhenLocked) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    ASSERT_EQ(subscriber.tryLock(), Verdict::SUCCESS);
    EXPECT_FALSE(subscriber.dispatch(EventId{1u}, ebe::impl::Payload{}).has_value());
    EXPECT_EQ(counter.calls.load(), 0);
    subscriber.unlock();
}

TEST(Subscriber, DispatchReportsDeadAfterMarkDead) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    subscriber.markDead();

    EXPECT_FALSE(subscriber.dispatch(EventId{1u}, ebe::impl::Payload{}).has_value());
    EXPECT_EQ(counter.calls.load(), 0);
}

TEST(Subscriber, DispatchReleasesLockWhenCallbackThrows) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &throwingProcess};

    EXPECT_THROW(static_cast<void>(subscriber.dispatch(EventId{1u}, ebe::impl::Payload{})), std::runtime_error);

    // The RAII guard must have released the lock.
    EXPECT_EQ(subscriber.tryLock(), Verdict::SUCCESS);
    subscriber.unlock();
}

TEST(Subscriber, LockPublishesWritesToNextHolder) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};
    int          shared = 0;  // deliberately non-atomic: the lock must order the accesses

    for (int i = 1; i <= 10000; ++i) {
        ASSERT_EQ(subscriber.tryLock(), Verdict::SUCCESS);
        shared = i;
        subscriber.unlock();

        ASSERT_EQ(subscriber.tryLock(), Verdict::SUCCESS);
        EXPECT_EQ(shared, i);
        subscriber.unlock();
    }
}

TEST(Subscriber, ConcurrentTryLockNeverOverlaps) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    std::atomic<int>  holders{0};
    std::atomic<int>  overlaps{0};
    std::atomic<bool> stop{false};

    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&] {
            while (not stop.load(std::memory_order_relaxed)) {
                if (subscriber.tryLock() != Verdict::SUCCESS) {
                    continue;
                }
                if (holders.fetch_add(1, std::memory_order_acq_rel) != 0) {
                    overlaps.fetch_add(1, std::memory_order_relaxed);
                }
                holders.fetch_sub(1, std::memory_order_acq_rel);
                subscriber.unlock();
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
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    std::atomic<bool> stop{false};

    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&] {
            while (not stop.load(std::memory_order_relaxed)) {
                if (subscriber.tryLock() == Verdict::SUCCESS) {
                    subscriber.unlock();
                }
            }
        });
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    std::atomic<bool> dieReturned{false};
    std::thread       killer([&] {
        subscriber.die();
        dieReturned.store(true, std::memory_order_release);
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (not dieReturned.load(std::memory_order_acquire)) {
        ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "die() did not return";
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Once die() has returned the state is permanently dead.
    EXPECT_EQ(subscriber.tryLock(), Verdict::DEAD);

    stop.store(true, std::memory_order_relaxed);
    for (auto& worker : workers) {
        worker.join();
    }
    killer.join();
}

TEST(Subscriber, ConcurrentDieCallsAllReturn) {
    Counter      counter;
    Subscriber<> subscriber{&counter, &countProcess};

    std::atomic<int>         returned{0};
    std::vector<std::thread> killers;
    for (int t = 0; t < 4; ++t) {
        killers.emplace_back([&] {
            subscriber.die();
            returned.fetch_add(1, std::memory_order_relaxed);
        });
    }
    for (auto& killer : killers) {
        killer.join();
    }

    EXPECT_EQ(returned.load(), 4);
    EXPECT_EQ(subscriber.tryLock(), Verdict::DEAD);
}

}  // namespace
