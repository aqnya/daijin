# Copyright 2024 moe-hacker
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
cmake_minimum_required(VERSION 3.16)
project(daijin VERSION 1.5 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Termux paths. Override with -DDAIJIN_PREFIX=... when building elsewhere.
set(DAIJIN_PREFIX "/data/data/com.termux/files/usr" CACHE STRING
    "Install prefix used by the installed binary")
set(DAIJIN_HOME "/data/data/com.termux/files/home" CACHE STRING
    "Termux home directory")
set(DAIJIN_VERSION "1.5" CACHE STRING "Daijin version")

set(GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(FIXUP_HEADER "${GENERATED_DIR}/fixup_script.hpp")
set(DAIJIN_PROOT_BINARY "" CACHE FILEPATH
    "Optional proot binary to embed in the daijin executable")
set(PROOT_HEADER "${GENERATED_DIR}/proot_binary.hpp")

file(MAKE_DIRECTORY "${GENERATED_DIR}")
if(DAIJIN_PROOT_BINARY)
  if(NOT EXISTS "${DAIJIN_PROOT_BINARY}")
    message(FATAL_ERROR "DAIJIN_PROOT_BINARY does not exist: ${DAIJIN_PROOT_BINARY}")
  endif()
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_binary.py"
            "${DAIJIN_PROOT_BINARY}" "${PROOT_HEADER}"
    RESULT_VARIABLE PROOT_EMBED_RESULT
    OUTPUT_QUIET
    ERROR_QUIET)
  if(NOT PROOT_EMBED_RESULT EQUAL 0)
    message(FATAL_ERROR "Failed to embed proot binary: ${DAIJIN_PROOT_BINARY}")
  endif()
else()
  file(WRITE "${PROOT_HEADER}" "#pragma once
#include <cstddef>
namespace daijin {
inline constexpr unsigned char kProotBinary[] = {0};
inline constexpr std::size_t kProotBinarySize = 0;
} // namespace daijin
")
endif()

add_custom_command(
  OUTPUT "${FIXUP_HEADER}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${GENERATED_DIR}"
  COMMAND ${CMAKE_COMMAND}
          -DFIXUP_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/src/share/fixup.sh
          -DFIXUP_HEADER=${FIXUP_HEADER}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_fixup.cmake
  DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/share/fixup.sh
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_fixup.cmake
  COMMENT "Embedding src/share/fixup.sh")

add_executable(daijin
  src/cpp/cli.cpp
  src/cpp/commands.cpp
  src/cpp/config.cpp
  src/cpp/create.cpp
  src/cpp/fixup.cpp
  src/cpp/main.cpp
  src/cpp/proot.cpp
  src/cpp/pull.cpp
  "${FIXUP_HEADER}"
  "${PROOT_HEADER}")

target_include_directories(daijin PRIVATE include "${GENERATED_DIR}")
target_compile_definitions(daijin PRIVATE
  DAIJIN_PREFIX="${DAIJIN_PREFIX}"
  DAIJIN_HOME="${DAIJIN_HOME}"
  DAIJIN_VERSION="${DAIJIN_VERSION}")
target_compile_options(daijin PRIVATE -Wall -Wextra)

install(TARGETS daijin RUNTIME DESTINATION bin)
