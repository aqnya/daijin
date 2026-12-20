# Copyright 2024 RuriOSS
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

add_custom_command(
  OUTPUT "${FIXUP_HEADER}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${GENERATED_DIR}"
  COMMAND ${CMAKE_COMMAND}
          -DFIXUP_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/share/fixup.sh
          -DFIXUP_HEADER=${FIXUP_HEADER}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_fixup.cmake
  DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/share/fixup.sh
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_fixup.cmake
  COMMENT "Embedding share/fixup.sh")

add_executable(daijin
  src/cli.cpp
  src/commands.cpp
  src/config.cpp
  src/create.cpp
  src/fixup.cpp
  src/main.cpp
  src/proot.cpp
  src/pull.cpp
  src/registry.cpp
  src/sroot.cpp
  src/ui.cpp
  "${FIXUP_HEADER}")

target_include_directories(daijin PRIVATE include "${GENERATED_DIR}"
  third_party/argparse)
target_compile_definitions(daijin PRIVATE
  DAIJIN_PREFIX="${DAIJIN_PREFIX}"
  DAIJIN_HOME="${DAIJIN_HOME}"
  DAIJIN_VERSION="${DAIJIN_VERSION}")
target_compile_options(daijin PRIVATE -Wall -Wextra)

option(DAIJIN_STRIP "Strip the daijin binary" ON)
if(DAIJIN_STRIP)
  target_link_options(daijin PRIVATE -s)
endif()

install(TARGETS daijin RUNTIME DESTINATION bin)

# Build the bundled sroot backend together with daijin.
set(SROOT_BUILD_TESTS OFF CACHE BOOL "Build sroot tests" FORCE)
add_subdirectory(third_party/sroot)
set_target_properties(sroot PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set_target_properties(sroot_shim PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
if(DAIJIN_STRIP)
  target_link_options(sroot PRIVATE -s)
endif()
add_dependencies(daijin sroot sroot_shim)
