cmake_minimum_required(VERSION 3.16)
project(fulcrum VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()

option(FULCRUM_ENABLE_SANITIZERS "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(FULCRUM_BUILD_TESTS "Build the GoogleTest test suite" ON)
option(FULCRUM_BUILD_DEMO "Build the demo executable" ON)
option(FULCRUM_BUILD_BENCH "Build the benchmark harness and its support library" OFF)

if(MSVC)
    add_compile_options(/W4)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

if(FULCRUM_ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

add_library(fulcrum_core
    src/order_book.cpp
    src/order_generator.cpp
    src/matching_engine.cpp
    src/position_keeper.cpp
    src/risk_engine.cpp
    src/venue.cpp
    src/lobster.cpp
    src/lobster_replay.cpp
)
target_include_directories(fulcrum_core PUBLIC include)
target_compile_features(fulcrum_core PUBLIC cxx_std_20)

if(FULCRUM_BUILD_DEMO)
    add_executable(fulcrum_demo apps/demo.cpp)
    target_link_libraries(fulcrum_demo PRIVATE fulcrum_core)
    add_executable(fulcrum_replay apps/replay.cpp)
    target_link_libraries(fulcrum_replay PRIVATE fulcrum_core)
endif()

if(FULCRUM_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(FULCRUM_BUILD_BENCH)
    add_subdirectory(bench)
endif()
