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
option(FULCRUM_BUILD_BROKER "Build the broker adapter (fetches nlohmann/json; the Alpaca HTTP client also needs libcurl)" ON)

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

if(FULCRUM_BUILD_BROKER)
    include(FetchContent)
    FetchContent_Declare(
        nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
        URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(nlohmann_json)

    add_library(fulcrum_broker
        src/broker/decimal.cpp
        src/broker/json_exact.cpp
        src/broker/http_transport.cpp
        src/broker/alpaca_messages.cpp
        src/broker/broker_adapter.cpp
        src/broker/journal.cpp
        src/broker/alpaca_gateway.cpp
        src/broker/smoke_session.cpp
    )
    target_link_libraries(fulcrum_broker PUBLIC fulcrum_core nlohmann_json::nlohmann_json)

    # The real HTTP transport and the paper-trading CLI need libcurl; without
    # it everything else (the Alpaca gateway included, over any transport)
    # is still built and tested.
    find_package(CURL QUIET)
    if(CURL_FOUND)
        message(STATUS "fulcrum: libcurl found, building the curl transport and fulcrum_paper")
        add_library(fulcrum_broker_curl src/broker/curl_transport.cpp)
        target_link_libraries(fulcrum_broker_curl PUBLIC fulcrum_broker CURL::libcurl)
        add_executable(fulcrum_paper apps/paper.cpp)
        target_link_libraries(fulcrum_paper PRIVATE fulcrum_broker_curl)
    else()
        message(STATUS "fulcrum: libcurl not found, skipping the curl transport and fulcrum_paper")
    endif()
endif()

if(FULCRUM_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(FULCRUM_BUILD_BENCH)
    add_subdirectory(bench)
endif()
