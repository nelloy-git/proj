#include <ebe/ebe.h>

#include <gtest/gtest.h>

#include <cstring>

TEST(EbeErrorsTest, InvalidArguments) {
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
