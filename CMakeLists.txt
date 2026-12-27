cmake_minimum_required(VERSION 4.0)
project(quarry VERSION 1.0.0 LANGUAGES CXX)

option(QUARRY_TIDY "Run clang-tidy while compiling" OFF)
option(QUARRY_FUZZ "Build the fuzz targets, which need Clang" OFF)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Only for our own targets, so that the packages do not have to be free of warnings.
add_library(quarry_options INTERFACE)
target_include_directories(quarry_options INTERFACE ${PROJECT_SOURCE_DIR})
if(MSVC)
  target_compile_options(quarry_options INTERFACE /W4 /WX /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor)
else()
  target_compile_options(quarry_options INTERFACE -Wall -Wextra -Wpedantic -Wconversion -Wshadow
                                                  -Wnon-virtual-dtor -Wold-style-cast -Werror
                                                  # No fused multiplications: the same digits on every processor.
                                                  -ffp-contract=off)
endif()
if(QUARRY_TIDY)
  find_program(CLANG_TIDY NAMES clang-tidy-23 clang-tidy REQUIRED)
  set(CMAKE_CXX_CLANG_TIDY ${CLANG_TIDY} --quiet)
endif()

# Before the folders, or else their tests are not found.
enable_testing()
add_subdirectory(engine)
if(EMSCRIPTEN)
  add_subdirectory(wasm)
else()
  add_subdirectory(cli)
endif()

add_subdirectory(tests/unit)
add_subdirectory(tests/sql)
if(QUARRY_FUZZ)
  add_subdirectory(tests/fuzz)
endif()
