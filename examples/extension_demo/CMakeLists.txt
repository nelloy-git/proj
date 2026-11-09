# Demo schemas -> generated C++ headers.
# --bfbs-gen-embed embeds the binary schema in <Type>_bfbs_generated.h, so the host can verify every payload
# against the exact schema that produced it (see ebe_register_schema).
set(FLATBUFFERS_FLATC_SCHEMA_EXTRA_ARGS "--bfbs-gen-embed")
file(GLOB DEMO_SCHEMAS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/schema/*.fbs")
build_flatbuffers("${DEMO_SCHEMAS}" "" FbDemoSchemas "" "${CMAKE_CURRENT_BINARY_DIR}/schema" "" "")

add_library(ebe_demo_schemas INTERFACE)
target_include_directories(ebe_demo_schemas
    INTERFACE
        "${CMAKE_CURRENT_BINARY_DIR}/schema"
)
add_dependencies(ebe_demo_schemas FbDemoSchemas)

# Extensions: shared libraries that use only the C ABI. They deliberately do not link `ebe`: the host
# executable exports the ebe_* symbols (ENABLE_EXPORTS) and the dynamic loader resolves them at load time.
foreach(extension IN ITEMS ping_extension pong_extension logger_extension)
    add_library(${extension} SHARED "${CMAKE_CURRENT_SOURCE_DIR}/extensions/${extension}.cpp")
    target_include_directories(${extension}
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_link_libraries(${extension}
        PRIVATE
            ebe_headers
            ebe_demo_schemas
            flatbuffers
    )
endforeach()

add_executable(ExtensionDemo "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp")
target_link_libraries(ExtensionDemo
    PRIVATE
        ebe
        ebe_demo_schemas
        flatbuffers
        ${CMAKE_DL_LIBS}
)
set_target_properties(ExtensionDemo PROPERTIES ENABLE_EXPORTS ON)
target_compile_definitions(ExtensionDemo
    PRIVATE
        PING_EXTENSION_PATH="$<TARGET_FILE:ping_extension>"
        PONG_EXTENSION_PATH="$<TARGET_FILE:pong_extension>"
        LOGGER_EXTENSION_PATH="$<TARGET_FILE:logger_extension>"
)
add_dependencies(ExtensionDemo ping_extension pong_extension logger_extension)

add_test(NAME ExtensionDemo COMMAND ExtensionDemo)
set_tests_properties(ExtensionDemo PROPERTIES TIMEOUT 10)

add_custom_target(Examples DEPENDS ExtensionDemo ping_extension pong_extension logger_extension)
