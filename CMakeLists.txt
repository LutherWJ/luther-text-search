cmake_minimum_required(VERSION 3.20)
project(CTextSearch LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()

# Compiler-specific configuration
if (MSVC)
    # Silence MSVC deprecation warnings for standard C/POSIX functions (fopen, strdup)
    add_compile_definitions(
        _CRT_SECURE_NO_WARNINGS
        _CRT_NONSTDC_NO_DEPRECATE
    )
    add_compile_options(/W4 /utf-8)
else()
    add_compile_options(-Wall -Wextra)
endif()

add_library(ctextsearch STATIC 
    src/text_search.c 
    src/builder_hashmap.c
    src/flatmap.c 
    src/array_list.c
)

target_include_directories(ctextsearch
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/inc>
        $<INSTALL_INTERFACE:inc>
    PRIVATE 
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

add_executable(text_search_cli cli/main.c)
target_link_libraries(text_search_cli PRIVATE ctextsearch)

add_executable(bench_search bench/bench_search.c)
target_link_libraries(bench_search PRIVATE ctextsearch)


