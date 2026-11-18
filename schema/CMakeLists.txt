# FlatBuffers schemas -> generated C++ headers.
#
# The generated headers are written into the build tree (never into the source tree) and are exposed to the
# rest of the project through the ebe_schemas interface target.

file(GLOB SCHEMAS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.fbs")

# Do not set FLATBUFFERS_FLATC_EXECUTABLE here: build_flatbuffers() then uses the `flatc` target, which gives the
# code generation step a real dependency on the compiler instead of racing against it on a clean build.
# FLATBUFFERS_FLATC_SCHEMA_EXTRA_ARGS is set in the top-level CMakeLists.txt so every schema target inherits it.

build_flatbuffers("${SCHEMAS}" "" FbSchemas "" "${CMAKE_CURRENT_BINARY_DIR}" "" "")

add_library(ebe_schemas INTERFACE)
target_include_directories(ebe_schemas
    INTERFACE
        "${CMAKE_CURRENT_BINARY_DIR}"
)
add_dependencies(ebe_schemas FbSchemas)
