#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# The examples the guides quote (the maintainer's ruling, 2026-11-23): real programs, built with the
# tests and run by them (Examples.EachRunsAndSucceeds in dagda_tests), so they cannot go stale.
# Each is a GoogleTest program on the installed fixtures (dagda::test_fixtures), as a hosted
# system's own tests would be, and exits 0 only when what it shows happened.

set(DAGDA_EXAMPLES registers leases fenced_write simulated caught_up agreement founding)
foreach(example ${DAGDA_EXAMPLES})
  add_executable(example_${example} ${example}.cpp)
  target_link_libraries(example_${example} PRIVATE dagda dagda_test_fixtures GTest::gtest_main dagda_warnings)
  set_target_properties(example_${example} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/examples" OUTPUT_NAME "${example}")
endforeach()

set(DAGDA_EXAMPLE_TARGETS ${DAGDA_EXAMPLES})
list(TRANSFORM DAGDA_EXAMPLE_TARGETS PREPEND example_)
set(DAGDA_EXAMPLE_TARGETS ${DAGDA_EXAMPLE_TARGETS} PARENT_SCOPE)
