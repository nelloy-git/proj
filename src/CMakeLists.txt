# Library: every source in this directory except the demo program.
set(EBE_DEMO_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/hello-world.cpp")

file(GLOB EBE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
list(REMOVE_ITEM EBE_SOURCES "${EBE_DEMO_SOURCE}")

add_library(ebe STATIC ${EBE_SOURCES})
target_link_libraries(ebe
    PUBLIC
        ebe_headers
        ebe_schemas
        flatbuffers
)

# Demo program
add_executable(Hello "${EBE_DEMO_SOURCE}")
target_link_libraries(Hello
    PRIVATE
        ebe
)
