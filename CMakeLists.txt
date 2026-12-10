cmake_minimum_required(VERSION 3.20)
project(basin LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(BASIN_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

add_library(basin_core
  src/core/sim.cpp
  src/core/cpu.cpp
  src/core/network.cpp
  src/core/disk.cpp
  src/model/config.cpp
  src/model/rpc.cpp
  src/model/service.cpp
  src/model/tiers.cpp
  src/model/balancer.cpp
  src/model/client.cpp
  src/model/world.cpp
  src/model/shock.cpp
  src/engine/metrics.cpp
  src/engine/run.cpp
  src/engine/oracle.cpp
  src/engine/explain.cpp
  src/engine/calibrate.cpp
  src/binary/tracee.cpp
  src/binary/binary_service.cpp
)
target_include_directories(basin_core PUBLIC src)
target_compile_options(basin_core PUBLIC -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
if(BASIN_SANITIZE)
  target_compile_options(basin_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(basin_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(basin src/main.cpp)
target_link_libraries(basin PRIVATE basin_core)

# The system under test for binary mode: a plain C program that knows
# nothing about Basin.
find_package(Threads REQUIRED)
add_executable(toy_server toy/server.c)
target_link_libraries(toy_server PRIVATE Threads::Threads)
target_compile_options(toy_server PRIVATE -O2)

enable_testing()
add_subdirectory(tests)
