include(FetchContent)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.18.0
    GIT_SHALLOW TRUE
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

add_executable(fulcrum_tests
    order_book_test.cpp
    order_generator_test.cpp
    matching_engine_test.cpp
    position_keeper_test.cpp
    risk_engine_test.cpp
    venue_test.cpp
    venue_stress_test.cpp
    golden_replay_test.cpp
    lobster_test.cpp
    lobster_replay_test.cpp
    lobster_gone_test.cpp
)
target_link_libraries(fulcrum_tests PRIVATE fulcrum_core GTest::gtest_main)
target_compile_definitions(fulcrum_tests PRIVATE FULCRUM_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
# Header-only replay hash shared with the benchmark harness.
target_include_directories(fulcrum_tests PRIVATE ${PROJECT_SOURCE_DIR}/bench)
# Internal replay helpers (src/lobster_gone.hpp).
target_include_directories(fulcrum_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)

if(TARGET fulcrum_broker)
    target_sources(fulcrum_tests PRIVATE
        broker_decimal_test.cpp
        alpaca_messages_test.cpp
        broker_adapter_test.cpp
        broker_journal_test.cpp
        alpaca_gateway_test.cpp
        smoke_session_test.cpp
    )
    target_link_libraries(fulcrum_tests PRIVATE fulcrum_broker)
endif()

if(FULCRUM_BUILD_BENCH)
    target_sources(fulcrum_tests PRIVATE latency_histogram_test.cpp stopwatch_test.cpp)
    target_link_libraries(fulcrum_tests PRIVATE fulcrum_bench_support)
endif()

# Replaces the global operator new to fail chosen allocations, so it gets
# an executable of its own and cannot disturb the tests above.
add_executable(fulcrum_fault_injection_tests order_book_fault_injection_test.cpp)
target_link_libraries(fulcrum_fault_injection_tests PRIVATE fulcrum_core GTest::gtest_main)

# The replay CLI on the generated fixture must agree on every row.
if(TARGET fulcrum_replay)
    add_test(NAME replay_cli_synthetic
             COMMAND fulcrum_replay ${CMAKE_CURRENT_SOURCE_DIR}/data/lobster/synthetic_message_5.csv
                     ${CMAKE_CURRENT_SOURCE_DIR}/data/lobster/synthetic_orderbook_5.csv --complete --expect-full-agreement)
    # The same stream with what LOBSTER leaves out left out: every message
    # priced beyond the five levels at the time.
    add_test(NAME replay_cli_synthetic_windowed
             COMMAND fulcrum_replay ${CMAKE_CURRENT_SOURCE_DIR}/data/lobster/synthetic_message_5_windowed.csv
                     ${CMAKE_CURRENT_SOURCE_DIR}/data/lobster/synthetic_orderbook_5_windowed.csv --expect-full-agreement)
endif()

include(GoogleTest)
gtest_discover_tests(fulcrum_tests)
gtest_discover_tests(fulcrum_fault_injection_tests)
