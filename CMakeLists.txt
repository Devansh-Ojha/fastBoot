cmake_minimum_required(VERSION 3.20)
project(fastboot VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(fastboot src/cli/main.cpp)
target_include_directories(fastboot PRIVATE include)
target_compile_options(fastboot PRIVATE -Wall -Wextra -Wpedantic)
install(TARGETS fastboot RUNTIME DESTINATION bin)
