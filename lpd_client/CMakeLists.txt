cmake_minimum_required(VERSION 3.16)
project(lpd_client LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# x86 优化
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-O2 -DNDEBUG)
else()
    add_compile_options(-O0 -g -DDEBUG)
endif()

find_package(Threads REQUIRED)

set(SOURCES
    src/main.cpp
    src/network/FileClient.cpp
)

add_executable(lpd_client ${SOURCES})

target_include_directories(lpd_client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(lpd_client PRIVATE Threads::Threads)

# 安装
install(TARGETS lpd_client RUNTIME DESTINATION bin)

# ================================================================
# 测试
# ================================================================
option(BUILD_TESTS "Build integration tests" ON)

if(BUILD_TESTS)
    add_executable(lpd_integration_test
        test/integration_test.cpp
        src/network/FileClient.cpp
    )
    target_include_directories(lpd_integration_test
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(lpd_integration_test PRIVATE Threads::Threads)
endif()
