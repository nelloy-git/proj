add_executable(example_c example_c.c)
target_link_libraries(example_c PRIVATE ebe::ebe)
set_target_properties(example_c PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)
ebe_enable_warnings(example_c)
ebe_enable_sanitizers(example_c)

add_executable(example_cpp example_cpp.cpp)
target_link_libraries(example_cpp PRIVATE ebe::ebe)
ebe_enable_warnings(example_cpp)
ebe_enable_sanitizers(example_cpp)
