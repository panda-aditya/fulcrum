# Builds Fulcrum's core and the browser bindings with Emscripten:
#   emcmake cmake -S site/wasm -B build-wasm -G Ninja
#   cmake --build build-wasm
# The output, fulcrum.mjs and fulcrum.wasm, goes to site/public/wasm.
cmake_minimum_required(VERSION 3.16)
project(fulcrum_wasm LANGUAGES CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "site/wasm is built with Emscripten (emcmake cmake ...)")
endif()

set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
set(FULCRUM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FULCRUM_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(FULCRUM_BUILD_BROKER OFF CACHE BOOL "" FORCE)
set(FULCRUM_BUILD_BENCH OFF CACHE BOOL "" FORCE)

# The core reports bad input by throwing; the bindings catch it and hand
# the message to the page, so exceptions must work end to end.
add_compile_options(-fexceptions -Oz)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../.. fulcrum)

add_executable(fulcrum_wasm bindings.cpp)
target_link_libraries(fulcrum_wasm PRIVATE fulcrum_core)
target_link_options(fulcrum_wasm PRIVATE
    -fexceptions -Oz -lembind
    -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createFulcrum
    -sALLOW_MEMORY_GROWTH=1
    -sFILESYSTEM=0
    -sENVIRONMENT=web,node)
set_target_properties(fulcrum_wasm PROPERTIES
    OUTPUT_NAME fulcrum
    SUFFIX .mjs
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../public/wasm)
