# Every test is a standalone gtest binary. Tests link ebe_headers (not ebe) so that the fast test loop does not
# have to build flatbuffers; switch to `ebe` for tests that exercise the compiled library.
set(EBE_TESTS
    MpmcRingTest
    MpmcQueueTest
    ObjectPoolTest
    RefCountedTest
    CApiTest
    StringRegistryTest
    SchemaRegistryTest
    EventRegistryTest
    SubscriberRoutesTest
    SubscriberStateTest
)

# EventBusTest is optional while the new EventBus test suite is being written.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/EventBusTest.cpp")
    list(APPEND EBE_TESTS EventBusTest)
endif()

foreach(test IN LISTS EBE_TESTS)
    add_executable(${test} "${CMAKE_CURRENT_SOURCE_DIR}/${test}.cpp")
    target_link_libraries(${test}
        PRIVATE
            ebe_headers
            GTest::gmock
            GTest::gtest_main
    )
    # One ctest entry per binary: the gtest binary reports its own per-test results on failure.
    add_test(NAME ${test} COMMAND ${test})
endforeach()

# Test-only FlatBuffers schemas: they exercise the payload path without leaking test types into schema/.
file(GLOB EBE_TEST_SCHEMAS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/schema/*.fbs")
build_flatbuffers("${EBE_TEST_SCHEMAS}" "" FbTestSchemas "" "${CMAKE_CURRENT_BINARY_DIR}/schema" "" "")

add_library(ebe_test_schemas INTERFACE)
target_include_directories(ebe_test_schemas
    INTERFACE
        "${CMAKE_CURRENT_BINARY_DIR}/schema"
)
add_dependencies(ebe_test_schemas FbTestSchemas)

# SchemaRegistryTest needs the generated `*_bfbs_generated.h` headers to register schemas by content.
if(TARGET SchemaRegistryTest)
    target_link_libraries(SchemaRegistryTest
        PRIVATE
            ebe_test_schemas
    )
endif()

# Tests that go through the compiled library and the FlatBuffers payload path.
# EventBusTest exercises the header-only core, so it links ebe_headers (not ebe): the core must not require
# linking anything. CApiTest goes through the compiled C ABI.
if(TARGET EventBusTest)
    target_link_libraries(EventBusTest
        PRIVATE
            ebe_test_schemas
    )
endif()

if(TARGET CApiTest)
    target_link_libraries(CApiTest
        PRIVATE
            ebe
            ebe_test_schemas
    )
endif()

# The public C header must stay valid C: compile it as C11, not as C++.
add_library(ebe_c_api_header_check OBJECT "${CMAKE_CURRENT_SOURCE_DIR}/c_api_header_check.c")
target_include_directories(ebe_c_api_header_check PRIVATE "${CMAKE_SOURCE_DIR}/include")
set_target_properties(ebe_c_api_header_check PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
)

# Aggregate target: `cmake --build --preset tests` builds only the test binaries.
add_custom_target(Tests DEPENDS ${EBE_TESTS} ebe_c_api_header_check)
