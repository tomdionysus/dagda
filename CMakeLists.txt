#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

cmake_minimum_required(VERSION 3.24)

# The tag, this number and --version are the same.
project(dagda VERSION 0.8.6 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Executables at the top of the build tree: ./build/dagda_tests.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(DAGDA_BUILD_TESTING "Build dagda_tests (GoogleTest)" OFF)
option(DAGDA_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(DAGDA_BUILD_FUZZING "Build each fuzz target as its own binary (libFuzzer where the compiler has it)" OFF)
# The API reference and guides, by Doxygen, a build tool only (docs/CMakeLists.txt).
option(DAGDA_BUILD_DOCS "Add the docs target: the API reference and guides, warnings as errors" OFF)

# The network layer by minor, at least the patch Dagda was built and tested on: from 0.6.0 Dannan keeps its ABI across a
# minor's patches (SONAME libdannan.so.0.12 from 0.12.0, SameMinorVersion), and only a new minor changes it: a request
# for 0.10.0 would never find 0.11.0, nor the reverse. 0.11.0: AES-GCM sealed and opened in place, a reassembled message
# held at exactly its size, and the node's transfer-buffer pool (an extent served and stored in one buffer, reused).
# 0.11.1: every payload Dannan drops goes back to the pool, and the pool's bound, which repair's window stays under.
# 0.12.0: SimNodes::prepare, in which the SimNodes fixture registers Dagda's types, and a node's readiness and health.
# 0.12.1: a call's watchdog counts from the call, not from its arming.
# 0.12.2: at its bound the transfer pool displaces smaller idle buffers for a returning one, so repair's
# extents stay pooled and only frame buffers go back to glibc (StoreRepair.RepairHoldsNoMemoryOnceItsWindowDrains).
# 0.12.3: no RSA; a node refuses a cluster CA or node certificate whose key is not ES256 or Ed25519.
# 0.13.0 (a new minor, SONAME libdannan.so.0.13): TimeWait on its own strand, so a wait's poll and its cancel no
# longer race on a multi-threaded io_context (TSan, StoreDistributedStore.PromptReplicationKeepsAtMost4096Retries).
# 0.14.0 (a new minor, SONAME libdannan.so.0.14): data-lane reassembly that fills its memory ledger no longer drops
# the control session (Ilmarinen's live cluster); on the stack's Boost 1.92.0 (dannan-boost1.92-dev, under
# /opt/dannan/boost-1.92.0), which Dannan's package config finds for Dagda: Dagda names no Boost of its own.
# One number for the build and the installed package's config, which a consumer meets (test/package).
set(DAGDA_DANNAN_MINIMUM 0.15.0)
find_package(dannan ${DAGDA_DANNAN_MINIMUM} CONFIG REQUIRED)

# Dannan's one sanitizer switch, honoured by name for Dagda's own targets (Dannan's docs/building.md): `address` (ASan
# with UBSan) or `thread` (TSan). An installed Dannan never carries the flags, so the Dannan this links must itself be
# built with the same DANNAN_SANITIZE; tools/ci.sh does both and checks each library with nm.
set(DANNAN_SANITIZE "" CACHE STRING "Sanitizer for Dagda's targets: empty, address or thread")
if(DANNAN_SANITIZE STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
elseif(DANNAN_SANITIZE STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
elseif(NOT DANNAN_SANITIZE STREQUAL "")
  message(FATAL_ERROR "DANNAN_SANITIZE is address, thread or empty, not '${DANNAN_SANITIZE}'")
endif()
# Where an install puts things; before any target names its install paths.
include(GNUInstallDirs)

# Repair's hold (Node::repair_held) stands on Dannan's partition reading. Below 0.16.0 that counts a dead member gossip
# lists as active among the reachable, so a true minority can read as the majority and its repair would run, putting
# deleted objects back. Such a build may be tested; it is never installed or packaged.
set(DAGDA_REPAIR_HOLD_DANNAN 0.16.0)
if(dannan_VERSION VERSION_LESS DAGDA_REPAIR_HOLD_DANNAN)
  install(CODE "message(FATAL_ERROR \"Not installed: repair's hold needs Dannan ${DAGDA_REPAIR_HOLD_DANNAN} or later, and this was built on ${dannan_VERSION}.\")")
endif()

add_library(dagda_warnings INTERFACE)
target_compile_options(dagda_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  # The lock annotations are checked, not decorative.
  target_compile_options(dagda_warnings INTERFACE -Wthread-safety)
endif()
if(DAGDA_WARNINGS_AS_ERRORS)
  target_compile_options(dagda_warnings INTERFACE -Werror)
endif()

configure_file(dagda/include/dagda/version.h.in ${PROJECT_BINARY_DIR}/generated/dagda/version.h @ONLY)

add_subdirectory(dagda)
add_subdirectory(tools)

# Fuzz targets on Dannan's harness (dannan::testing): compiled into dagda_tests's smoke test, and with
# DAGDA_BUILD_FUZZING each subsystem's as its own binary.
if(DAGDA_BUILD_TESTING OR DAGDA_BUILD_FUZZING)
  add_subdirectory(dagda/fuzz)
endif()

if(DAGDA_BUILD_DOCS)
  add_subdirectory(docs)
endif()

if(DAGDA_BUILD_TESTING)
  find_package(GTest 1.14 CONFIG REQUIRED)
  add_subdirectory(dagda/test)
  # The examples the guides quote, run by dagda_tests (examples/CMakeLists.txt).
  add_subdirectory(examples)
  target_compile_definitions(dagda_tests PRIVATE DAGDA_EXAMPLES_DIR="${PROJECT_BINARY_DIR}/examples")
  add_dependencies(dagda_tests ${DAGDA_EXAMPLE_TARGETS})
endif()
