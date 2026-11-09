# Library: every source in this directory.
file(GLOB EBE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")

add_library(ebe STATIC ${EBE_SOURCES})
target_link_libraries(ebe
    PUBLIC
        ebe_headers
        ebe_schemas
        flatbuffers
)
