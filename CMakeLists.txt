cmake_minimum_required(VERSION 3.15)
project(snapbox CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

if(MSVC)
  add_compile_options(/W4 /utf-8)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra)
endif()

add_library(snapbox_core STATIC
  src/chunker.cpp
  src/operations.cpp
  src/repository.cpp
  src/sha256.cpp
  src/snapshot.cpp)
target_include_directories(snapbox_core PUBLIC src)

add_executable(snapbox src/main.cpp)
target_link_libraries(snapbox PRIVATE snapbox_core)
if(MINGW)
  target_link_options(snapbox PRIVATE -municode)
endif()

enable_testing()
add_executable(snapbox_tests tests/tests.cpp)
target_link_libraries(snapbox_tests PRIVATE snapbox_core)
add_test(NAME snapbox_tests COMMAND snapbox_tests)
