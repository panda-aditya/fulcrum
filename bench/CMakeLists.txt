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

# The harness itself.
set(FULCRUM_GIT_INFO ${CMAKE_CURRENT_BINARY_DIR}/generated/fulcrum_git_info.hpp)
add_custom_target(fulcrum_git_info
    COMMAND ${CMAKE_COMMAND} -DSRC=${PROJECT_SOURCE_DIR} -DOUT=${FULCRUM_GIT_INFO}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/git_info.cmake
    BYPRODUCTS ${FULCRUM_GIT_INFO}
    COMMENT "Recording the git commit for fulcrum_bench")

add_executable(fulcrum_bench bench_main.cpp workloads.cpp)
add_dependencies(fulcrum_bench fulcrum_git_info)
target_include_directories(fulcrum_bench PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(fulcrum_bench PRIVATE fulcrum_core fulcrum_bench_support)
target_compile_definitions(fulcrum_bench PRIVATE
    "FULCRUM_BUILD_CONFIG=\"$<CONFIG>\""
    "FULCRUM_CXX_FLAGS=\"${CMAKE_CXX_FLAGS} $<$<CONFIG:Debug>:${CMAKE_CXX_FLAGS_DEBUG}>$<$<CONFIG:Release>:${CMAKE_CXX_FLAGS_RELEASE}>$<$<CONFIG:RelWithDebInfo>:${CMAKE_CXX_FLAGS_RELWITHDEBINFO}>$<$<CONFIG:MinSizeRel>:${CMAKE_CXX_FLAGS_MINSIZEREL}>\""
    "FULCRUM_SANITIZERS=$<BOOL:${FULCRUM_ENABLE_SANITIZERS}>")

if(FULCRUM_BUILD_TESTS)
    # Checks that the harness runs end to end (under sanitizers in CI).
    # No timing assertions: shared machines are too noisy.
    add_test(NAME bench_smoke COMMAND fulcrum_bench --smoke --no-pin)
endif()
