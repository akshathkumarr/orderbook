cmake_minimum_required(VERSION 3.20)
project(orderbook VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LOB_BUILD_TESTS  "Build unit tests"                         ON)
option(LOB_BUILD_BENCH  "Build latency benchmarks"                 ON)
option(LOB_BUILD_DEMO   "Build the demo executable"                ON)
option(LOB_BUILD_SIM    "Build the market-making simulator app"    ON)
option(LOB_SANITIZE     "Build with AddressSanitizer + UBSan"      OFF)
option(LOB_NATIVE       "Optimise for the build machine's CPU"     OFF)

# ── Library ──────────────────────────────────────────────────────────────────
add_library(lob
  src/order_book.cpp
  src/matching_engine.cpp
  src/sim/simulator.cpp
  src/sim/strategy.cpp
)
add_library(lob::lob ALIAS lob)
target_include_directories(lob PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(lob PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion>
)

if(LOB_NATIVE)
  target_compile_options(lob PUBLIC -march=native)
endif()

if(LOB_SANITIZE)
  target_compile_options(lob PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer -g)
  target_link_options(lob PUBLIC -fsanitize=address,undefined)
endif()

# ── Demo ─────────────────────────────────────────────────────────────────────
if(LOB_BUILD_DEMO)
  add_executable(lob_demo examples/demo.cpp)
  target_link_libraries(lob_demo PRIVATE lob::lob)
endif()

# ── Market-making simulator ──────────────────────────────────────────────────
if(LOB_BUILD_SIM)
  find_package(Threads REQUIRED)
  add_executable(mm_sim apps/mm_sim.cpp)
  target_link_libraries(mm_sim PRIVATE lob::lob Threads::Threads)
endif()

# ── Benchmarks ───────────────────────────────────────────────────────────────
if(LOB_BUILD_BENCH)
  add_executable(lob_bench bench/bench_latency.cpp)
  target_link_libraries(lob_bench PRIVATE lob::lob)
endif()

# ── Tests ────────────────────────────────────────────────────────────────────
if(LOB_BUILD_TESTS)
  enable_testing()

  # Use an installed GoogleTest if there is one (apt / brew), otherwise fetch it.
  find_package(GTest QUIET)
  if(NOT GTest_FOUND)
    include(FetchContent)
    FetchContent_Declare(googletest
      URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
  endif()

  add_executable(lob_tests
    tests/test_order_book.cpp
    tests/test_order_types.cpp
    tests/test_matching_engine.cpp
    tests/test_differential.cpp
    tests/test_sim.cpp
  )
  target_link_libraries(lob_tests PRIVATE lob::lob GTest::gtest_main)
  include(GoogleTest)
  gtest_discover_tests(lob_tests)
endif()
