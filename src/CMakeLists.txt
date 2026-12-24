add_library(ebe ebe.cpp)
add_library(ebe::ebe ALIAS ebe)

file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/include/ebe)

include(GenerateExportHeader)
generate_export_header(ebe
    BASE_NAME EBE
    EXPORT_MACRO_NAME EBE_API
    EXPORT_FILE_NAME ${CMAKE_CURRENT_BINARY_DIR}/include/ebe/ebe_export.h
)

target_include_directories(ebe
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
)

set_target_properties(ebe PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

get_target_property(ebe_type ebe TYPE)
if(ebe_type STREQUAL "STATIC_LIBRARY")
    target_compile_definitions(ebe PUBLIC EBE_STATIC_DEFINE)
endif()

ebe_enable_warnings(ebe)
ebe_enable_sanitizers(ebe)
