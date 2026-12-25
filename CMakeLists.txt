cmake_minimum_required(VERSION 3.20)
project(fastboot VERSION 0.1.0 LANGUAGES CXX)
find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(fastboot src/cli/main.cpp src/fc/firecracker.cpp)
target_include_directories(fastboot PRIVATE include)
target_compile_options(fastboot PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(fastboot PRIVATE Threads::Threads)
install(TARGETS fastboot RUNTIME DESTINATION bin)
