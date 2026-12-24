#include <ebe/ebe.h>

#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>

namespace {

struct counting_allocator {
    int allocs = 0;
    int frees = 0;
};

void* counting_alloc(std::size_t size, void* user_data) {
    auto* state = static_cast<counting_allocator*>(user_data);
    ++state->allocs;
    return std::malloc(size);
}

void counting_free(void* ptr, void* user_data) {
    auto* state = static_cast<counting_allocator*>(user_data);
    ++state->frees;
    std::free(ptr);
}

}  // namespace

TEST(EbeHandle, CreateAndDestroy) {
    ebe_handle* handle = nullptr;
    ASSERT_EQ(ebe_create("demo", nullptr, &handle), EBE_OK);
    ASSERT_NE(handle, nullptr);
    EXPECT_STREQ(ebe_get_name(handle), "demo");
    ebe_destroy(handle);
}

TEST(EbeHandle, SetGetValueAndDoSomething) {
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

TEST(EbeHandle, CustomAllocatorIsUsed) {
    counting_allocator state;
    ebe_allocator allocator{counting_alloc, counting_free, &state};

    ebe_handle* handle = nullptr;
    ASSERT_EQ(ebe_create("demo", &allocator, &handle), EBE_OK);
    EXPECT_EQ(state.allocs, 1);

    ebe_destroy(handle);
    EXPECT_EQ(state.frees, 1);
}

TEST(EbeErrors, InvalidArguments) {
    ebe_handle* handle = nullptr;
    EXPECT_EQ(ebe_create(nullptr, nullptr, &handle), EBE_ERR_INVALID_ARG);
    EXPECT_EQ(ebe_last_error(), EBE_ERR_INVALID_ARG);
    EXPECT_NE(std::strlen(ebe_last_error_message()), 0u);

    EXPECT_EQ(ebe_create("demo", nullptr, nullptr), EBE_ERR_INVALID_ARG);

    ASSERT_EQ(ebe_create("demo", nullptr, &handle), EBE_OK);
    EXPECT_EQ(ebe_get_value(handle, nullptr), EBE_ERR_INVALID_ARG);
    EXPECT_EQ(ebe_set_value(nullptr, 1), EBE_ERR_INVALID_ARG);
    ebe_destroy(handle);
}
