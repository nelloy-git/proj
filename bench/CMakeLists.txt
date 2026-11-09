# Benchmark schemas -> generated C++ headers with the embedded binary schema.
set(FLATBUFFERS_FLATC_SCHEMA_EXTRA_ARGS "--bfbs-gen-embed")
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
