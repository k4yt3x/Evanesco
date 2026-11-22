cmake_minimum_required(VERSION 3.19)
project(Invisibilis LANGUAGES CXX)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "Invisibilis requires Clang.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(ARCH_NAME "64")
else()
    set(ARCH_NAME "32")
endif()

add_library(Invisibilis SHARED src/invisibilis.cpp)
target_include_directories(Invisibilis PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
target_link_libraries(Invisibilis PRIVATE user32)
target_compile_options(Invisibilis PRIVATE $<$<CONFIG:Release>:-Os>)
set_target_properties(Invisibilis PROPERTIES
    OUTPUT_NAME "Invisibilis${ARCH_NAME}"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)
