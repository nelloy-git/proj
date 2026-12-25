#include <details/StrongType.hpp>
#include <details/StrongTypeFormat.hpp>
#include <details/StrongTypeHash.hpp>
#include <details/StrongTypeIO.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <format>
#include <sstream>
#include <type_traits>
#include <unordered_set>

namespace {

struct TagA;
struct TagB;

using IdA = ebe::details::StrongType<std::uint32_t, TagA>;
using IdB = ebe::details::StrongType<std::uint32_t, TagB>;

}  // namespace

TEST(StrongTypeTest, ValueAndComparison) {
    constexpr IdA first{7};
    constexpr IdA same{7};
    constexpr IdA other{8};

    EXPECT_EQ(first.value(), 7u);
    EXPECT_EQ(first, same);
    EXPECT_NE(first, other);
    EXPECT_LT(first, other);
    EXPECT_EQ(IdA{}.value(), 0u);
}

TEST(StrongTypeTest, DistinctTagsAreDifferentTypes) {
    static_assert(!std::is_same_v<IdA, IdB>);
    static_assert(!std::is_convertible_v<IdA, IdB>);
}

TEST(StrongTypeTest, Hash) {
    std::unordered_set<IdA> ids;
    ids.insert(IdA{1});
    ids.insert(IdA{2});
    ids.insert(IdA{1});

    EXPECT_EQ(ids.size(), 2u);
    EXPECT_EQ(std::hash<IdA>{}(IdA{42}), std::hash<std::uint32_t>{}(42));
}

TEST(StrongTypeTest, Format) {
    EXPECT_EQ(std::format("{}", IdA{42}), "42");
    EXPECT_EQ(std::format("{:x}", IdA{255}), "ff");
}

TEST(StrongTypeTest, Stream) {
    std::ostringstream os;
    os << IdA{42};
    EXPECT_EQ(os.str(), "42");
}
