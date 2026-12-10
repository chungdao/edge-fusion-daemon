cmake_minimum_required(VERSION 3.14)
project(edge_fusion_daemon VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)

add_library(fusion_core
    src/fusion_engine.cpp
    src/sys_monitor.cpp
    src/sd_notify.cpp
)
target_include_directories(fusion_core PUBLIC src)
target_link_libraries(fusion_core PUBLIC Threads::Threads)

add_executable(edge_fusion_daemon
    src/main.cpp
)
target_link_libraries(edge_fusion_daemon PRIVATE fusion_core)

enable_testing()
add_executable(fusion_test
    tests/fusion_test.cpp
)
target_link_libraries(fusion_test PRIVATE fusion_core)
# Tests use assert(); keep it active even in Release builds (which define NDEBUG).
target_compile_options(fusion_test PRIVATE -UNDEBUG)
add_test(NAME FusionUnitTests COMMAND fusion_test)
