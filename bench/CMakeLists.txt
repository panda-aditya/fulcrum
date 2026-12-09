# Benchmark support: timing and latency statistics. Kept out of
# fulcrum_core, which never reads a clock.
add_library(fulcrum_bench_support STATIC
    latency_histogram.cpp
    stopwatch.cpp
)
target_include_directories(fulcrum_bench_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(fulcrum_bench_support PUBLIC cxx_std_20)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Threads REQUIRED)
    target_link_libraries(fulcrum_bench_support PUBLIC Threads::Threads)
endif()
