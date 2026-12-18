cmake_minimum_required(VERSION 3.20)
project(easync)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optional AddressSanitizer for Debug builds (the "asan" preset). Off by
# default: ASan replaces the CRT debug heap, which disables the leak check in
# tests, and MSVC ASan has no leak detection of its own.
# MSVC refuses /RTC1 together with /fsanitize=address, so drop it when ASan is on.
option(ES_ASAN "Build Debug with AddressSanitizer (MSVC)" OFF)
if(MSVC AND ES_ASAN)
    string(REPLACE "/RTC1" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
endif()

if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/blake3/c/blake3.h)
    message(FATAL_ERROR "BLAKE3 missing. Run: git submodule update --init")
endif()

enable_testing()

#BLAKE3
add_library(blake3 STATIC
    third_party/blake3/c/blake3.c
    third_party/blake3/c/blake3_dispatch.c
    third_party/blake3/c/blake3_portable.c
    third_party/blake3/c/blake3_sse2.c
    third_party/blake3/c/blake3_sse41.c
    third_party/blake3/c/blake3_avx2.c
    third_party/blake3/c/blake3_avx512.c
)
target_include_directories(blake3 PUBLIC third_party/blake3/c)
if (NOT MSVC)
    set_source_files_properties(third_party/blake3/c/blake3_sse2.c 
                                PROPERTIES COMPILE_OPTIONS "-msse2")
    set_source_files_properties(third_party/blake3/c/blake3_sse41.c 
                                PROPERTIES COMPILE_OPTIONS "-msse4.1")
    set_source_files_properties(third_party/blake3/c/blake3_avx2.c 
                                PROPERTIES COMPILE_OPTIONS "-mavx2")
    set_source_files_properties(third_party/blake3/c/blake3_avx512.c 
                                PROPERTIES COMPILE_OPTIONS "-mavx512f;-mavx512vl")
endif()

# core library
add_library(easync_core STATIC 
    core/easync.c
    core/util.c
    core/scanner.c
    core/hash.c
    core/storage_local.c
    core/manifest.c
)
target_include_directories(easync_core PUBLIC 
    core/include
)
target_link_libraries(easync_core PRIVATE
    blake3
)

# tests
add_executable(easync_tests
    tests/test_main.c
)
target_link_libraries(easync_tests PRIVATE
    easync_core
)
target_include_directories(easync_tests PRIVATE
    core
)
target_compile_definitions(easync_tests PRIVATE
    ES_TEST_DIR="${CMAKE_BINARY_DIR}/tests"
)
# Register every TEST(...) entry from test_main.c as its own ctest test, so
# ctest reports pass/fail per test and `ctest -R <name>` runs just one.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS tests/test_main.c)
file(STRINGS tests/test_main.c ES_TEST_LINES REGEX "^[ \t]*TEST\\(test_[A-Za-z0-9_]+\\)")
foreach(line ${ES_TEST_LINES})
    string(REGEX MATCH "test_[A-Za-z0-9_]+" name "${line}")
    add_test(NAME ${name} COMMAND easync_tests ${name})
endforeach()

# CLI
add_executable(easync_cli
    cli/main.c
    cli/bench.c
)
target_link_libraries(easync_cli PRIVATE 
    easync_core
)
target_include_directories(easync_cli PRIVATE
    core
)

foreach(t easync_core easync_cli easync_tests)
    if(MSVC)
        target_compile_options(${t} PRIVATE /W4)
        if(ES_ASAN)
            target_compile_options(${t} PRIVATE $<$<CONFIG:Debug>:/fsanitize=address>)
        endif()
    else()
        target_compile_options(${t} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

# The ASan runtime DLL lives next to cl.exe, which is only on PATH inside the
# VS developer shell. Copy it next to the executables so they run from anywhere.
if(MSVC AND ES_ASAN)
    get_filename_component(ES_MSVC_BIN_DIR "${CMAKE_C_COMPILER}" DIRECTORY)
    foreach(t easync_cli easync_tests)
        target_link_options(${t} PRIVATE $<$<CONFIG:Debug>:/INCREMENTAL:NO>)
        add_custom_command(TARGET ${t} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${ES_MSVC_BIN_DIR}/clang_rt.asan_dynamic-x86_64.dll"
                    $<TARGET_FILE_DIR:${t}>
        )
    endforeach()
endif()