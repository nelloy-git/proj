# Benchmark schemas -> generated C++ headers.
file(GLOB BENCH_SCHEMAS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/schema/*.fbs")
build_flatbuffers("${BENCH_SCHEMAS}" "" FbBenchSchemas "" "${CMAKE_CURRENT_BINARY_DIR}/schema" "" "")

add_library(ebe_bench_schemas INTERFACE)
target_include_directories(ebe_bench_schemas
    INTERFACE
        "${CMAKE_CURRENT_BINARY_DIR}/schema"
)
add_dependencies(ebe_bench_schemas FbBenchSchemas)

add_executable(EventBusBench "${CMAKE_CURRENT_SOURCE_DIR}/EventBusBench.cpp")
target_link_libraries(EventBusBench
    PRIVATE
        ebe
        ebe_bench_schemas
)

# Smoke run so CTest exercises the benchmark without letting it dominate the test time.
add_test(NAME EventBusBench COMMAND EventBusBench --smoke)
set_tests_properties(EventBusBench PROPERTIES TIMEOUT 120)

# Throughput table: the bus next to plain function calls, memcpy, atomics and a hand-written queue.
add_executable(EventBusComparison "${CMAKE_CURRENT_SOURCE_DIR}/ThroughputComparison.cpp")
target_link_libraries(EventBusComparison
    PRIVATE
        ebe
)

add_test(NAME EventBusComparison COMMAND EventBusComparison --smoke)
set_tests_properties(EventBusComparison PROPERTIES TIMEOUT 120)

# Multi-subscriber scaling: independent subscribers drained by independent workers.
add_executable(MultiSubscriberBench "${CMAKE_CURRENT_SOURCE_DIR}/MultiSubscriberBench.cpp")
target_link_libraries(MultiSubscriberBench
    PRIVATE
        ebe
)

add_test(NAME MultiSubscriberBench COMMAND MultiSubscriberBench --smoke)
set_tests_properties(MultiSubscriberBench PROPERTIES TIMEOUT 120)
