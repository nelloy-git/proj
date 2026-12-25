#include <ebe/ebe.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdlib>

namespace {

struct counting_allocator {
    int         allocs         = 0;
    int         frees          = 0;
    std::size_t last_alignment = 0;
};

void* counting_alloc(std::size_t size, std::size_t alignment, void* user_data) {
    auto* state = static_cast<counting_allocator*>(user_data);
    ++state->allocs;
    state->last_alignment = alignment;
    return std::malloc(size);
}

void counting_free(void* ptr, std::size_t /*alignment*/, void* user_data) {
    auto* state = static_cast<counting_allocator*>(user_data);
    ++state->frees;
    std::free(ptr);
}

}  // namespace

TEST(EbeHandleTest, CreateAndDestroy) {
    ebe_handle* handle = nullptr;
    ASSERT_EQ(ebe_create("demo", nullptr, &handle), EBE_OK);
    ASSERT_NE(handle, nullptr);
    EXPECT_STREQ(ebe_get_name(handle), "demo");
    ebe_destroy(handle);
}

TEST(EbeHandleTest, SetGetValueAndDoSomething) {
    ebe_handle* handle = nullptr;
    ASSERT_EQ(ebe_create("demo", nullptr, &handle), EBE_OK);

    ASSERT_EQ(ebe_set_value(handle, 41), EBE_OK);

    int value = 0;
    ASSERT_EQ(ebe_get_value(handle, &value), EBE_OK);
    EXPECT_EQ(value, 41);

    int result = 0;
    ASSERT_EQ(ebe_do_something(handle, 1, &result), EBE_OK);
    EXPECT_EQ(result, 42);

    ebe_destroy(handle);
}

TEST(EbeHandleTest, CustomAllocatorIsUsed) {
    counting_allocator state;
    ebe_allocator      allocator{counting_alloc, counting_free, &state};

    ebe_handle* handle = nullptr;
    ASSERT_EQ(ebe_create("demo", &allocator, &handle), EBE_OK);
    EXPECT_EQ(state.allocs, 1);
    EXPECT_NE(state.last_alignment, 0u);

    ebe_destroy(handle);
    EXPECT_EQ(state.frees, 1);
}
