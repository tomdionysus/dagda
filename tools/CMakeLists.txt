#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# dagda-migrate: migrates a node's layout v18 state and disks (Macha's) to
# layout v19 in place, with the node stopped. --version prints the
# repository version, as the tag and the CMake project version state it.
add_executable(dagda-migrate dagda_migrate.cpp)
target_link_libraries(dagda-migrate PRIVATE dagda dagda_warnings)

# dagda-restamp: rewrites an hlc register space stamped ahead of time, on a stopped node,
# as every holder of the space does with the same head and --at (docs/guide/time.md).
add_executable(dagda-restamp dagda_restamp.cpp)
target_link_libraries(dagda-restamp PRIVATE dagda dagda_warnings)

# dagda-bench: figures to compare, recorded and never asserted. Not in the gate, not
# installed.
add_executable(dagda-bench dagda_bench.cpp)
target_link_libraries(dagda-bench PRIVATE dannan::dannan dagda_warnings)
# dagda-agree-bench: the same, for agree::DurableStore on one disk.
add_executable(dagda-agree-bench dagda_agree_bench.cpp)
target_link_libraries(dagda-agree-bench PRIVATE dagda dagda_warnings)

# Installed: Macha's install carries it to the nodes for the flag day.
install(TARGETS dagda-migrate dagda-restamp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES "${PROJECT_SOURCE_DIR}/docs/man/dagda-migrate.1" DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
install(FILES "${PROJECT_SOURCE_DIR}/docs/man/dagda-restamp.1" DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
