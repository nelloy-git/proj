include(FetchContent)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG main
)
FetchContent_MakeAvailable(googletest)

add_executable(ebe_tests test_ebe.cpp)
target_link_libraries(ebe_tests PRIVATE ebe::ebe GTest::gtest_main)
ebe_enable_warnings(ebe_tests)
ebe_enable_sanitizers(ebe_tests)

add_test(NAME ebe_tests COMMAND ebe_tests)

# Compile-only check: the public header must be valid C17.
add_library(ebe_header_check OBJECT header_check.c)
target_link_libraries(ebe_header_check PRIVATE ebe::ebe)
set_target_properties(ebe_header_check PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)
target_compile_options(ebe_header_check PRIVATE -pedantic-errors)
ebe_enable_warnings(ebe_header_check)
