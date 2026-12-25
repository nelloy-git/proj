include(FetchContent)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG main
)
FetchContent_MakeAvailable(googletest)

# One standalone gtest binary per test file, named after the class under test
# (ClassNameTest.cpp -> ClassNameTest). Header-only tests link ebe::ebe for the
# include directories only.
set(EBE_TESTS
    AllocatorTest
    EbeHandleTest
    EbeErrorsTest
    EbeTest
    StringInternerTest
    StrongTypeTest
)

foreach(test IN LISTS EBE_TESTS)
    add_executable(${test} "${CMAKE_CURRENT_SOURCE_DIR}/${test}.cpp")
    target_link_libraries(${test} PRIVATE ebe::ebe GTest::gtest_main)
    ebe_enable_warnings(${test})
    ebe_enable_sanitizers(${test})
    add_test(NAME ${test} COMMAND ${test})
endforeach()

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
