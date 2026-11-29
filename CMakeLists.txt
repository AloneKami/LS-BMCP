cmake_minimum_required(VERSION 3.16)
project(LS_BMCP LANGUAGES CXX)

include(CheckCXXSourceCompiles)
check_cxx_source_compiles(
    "int main() { __int128 value = 1; return static_cast<int>(value - 1); }"
    LS_BMCP_HAS_INT128)
if(NOT LS_BMCP_HAS_INT128)
    message(FATAL_ERROR
        "LS-BMCP requires a compiler with signed __int128 support. "
        "Use GCC or Clang on Linux, or GCC/Clang inside WSL on Windows.")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build configuration" FORCE)
endif()

add_executable(LS-BMCP src/subset_addition.cpp)
add_executable(LS-BMCP-controls src/configuration_controls.cpp)

foreach(target LS-BMCP LS-BMCP-controls)
    target_compile_features(${target} PRIVATE cxx_std_17)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 $<$<CONFIG:Release>:/O2>)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(${target} PRIVATE -Wall -Wextra $<$<CONFIG:Release>:-O3>)
    endif()
endforeach()
