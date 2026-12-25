#include <details/StringInterner.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using ebe::details::StringInterner;

}  // namespace

TEST(InternerTest, InternReturnsStableIds) {
    StringInterner interner;

    const auto first  = interner.intern("plugin");
    const auto second = interner.intern("event");

    EXPECT_EQ(first, 1u);
    EXPECT_EQ(second, 2u);
    EXPECT_EQ(interner.intern("plugin"), first);
    EXPECT_EQ(interner.intern("event"), second);
    EXPECT_EQ(interner.size(), 2u);
}

TEST(InternerTest, FindAndLookup) {
    StringInterner interner;
    const auto     id = interner.intern("plugin");

    EXPECT_EQ(interner.find("plugin"), id);
    EXPECT_EQ(interner.find("missing"), std::nullopt);

    const std::string* text = interner.lookup(id);
    ASSERT_NE(text, nullptr);
    EXPECT_EQ(*text, "plugin");

    EXPECT_EQ(interner.lookup(id + 1), nullptr);
}

TEST(InternerTest, LookupStaysValidAfterGrowth) {
    StringInterner     interner;
    const auto         id   = interner.intern("plugin");
    const std::string* text = interner.lookup(id);

    for (int i = 0; i < 1000; ++i) {
        interner.intern("event_" + std::to_string(i));
    }

    ASSERT_NE(text, nullptr);
    EXPECT_EQ(*text, "plugin");
    EXPECT_EQ(interner.lookup(id), text);
}

TEST(InternerTest, AcceptsNonTerminatedViewsAndEmptyStrings) {
    StringInterner interner;

    const std::string      buffer = "xxpluginxx";
    const std::string_view view(buffer.data() + 2, 6);
    const auto             id = interner.intern(view);
    EXPECT_EQ(interner.find("plugin"), id);

    const auto         empty = interner.intern(std::string_view{});
    const std::string* text  = interner.lookup(empty);
    ASSERT_NE(text, nullptr);
    EXPECT_TRUE(text->empty());
}

TEST(InternerTest, ConcurrentInternIsConsistent) {
    StringInterner interner;
    constexpr int  thread_count = 8;
    constexpr int  per_thread   = 500;

    std::atomic<int>         mismatches = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < thread_count; ++t) {
        threads.emplace_back([&interner, &mismatches] {
            for (int i = 0; i < per_thread; ++i) {
                const std::string  text   = "event_" + std::to_string(i);
                const auto         id     = interner.intern(text);
                const std::string* stored = interner.lookup(id);
                if (stored == nullptr || *stored != text) {
                    ++mismatches;
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(mismatches.load(), 0);
    EXPECT_EQ(interner.size(), static_cast<std::size_t>(per_thread));
}
