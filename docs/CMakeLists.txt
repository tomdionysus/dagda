#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# The `docs` target: the API reference and the concept guides, by Doxygen, a build tool only
# (never a library dependency). Warnings are errors, so an undocumented public declaration in a
# header held to the gate fails the build. A header joins DAGDA_DOC_HEADERS once every public
# declaration in it is documented (the backfill's order is in TODO/ACTIVE.md); from 0.5.0 every
# header a release adds or changes is on it before the release is tagged.

find_package(Doxygen 1.9 REQUIRED)

set(DAGDA_DOC_HEADERS
  agree/durable_store.h
  agree/space_founding.h
  context.h
  contract/in_flight.h
  heads/caught_up.h
  heads/codec.h
  heads/exchange.h
  heads/record.h
  heads/register_map.h
  heads/space.h
  heads/spaces.h
  lease/head_records.h
  lease/keeper.h
  lease/lease.h
  lease/lease_space.h
  ledger/claim_debts.h
  ledger/delete_records.h
  ledger/unplaced_claims.h
  ledger/owed_copies.h
  ledger/retention.h
  node.h
  store/availability.h
  store/control_objects.h
  store/control_store.h
  store/distributed_store.h
  store/durability_ticket.h
  store/local_store.h
  store/messages.h
  store/object_id.h
  store/peer_call.h
  store/remove.h
  store/repair.h
  store/repeated_claim.h
  store/storage_pool.h
  store/unreferenced.h
  test/fixtures/sim_nodes.h
)
set(DAGDA_DOC_GUIDES
  guide/index.md
  guide/time.md
  guide/objects.md
  guide/registers.md
  guide/leases.md
  guide/agreement.md
  guide/restore.md
  guide/upgrade.md
  guide/simulation.md
  guide/caught-up.md
  guide/namespaces.dox
)

set(inputs)
foreach(header ${DAGDA_DOC_HEADERS})
  list(APPEND inputs "${PROJECT_SOURCE_DIR}/dagda/${header}")
endforeach()
foreach(guide ${DAGDA_DOC_GUIDES})
  list(APPEND inputs "${CMAKE_CURRENT_SOURCE_DIR}/${guide}")
endforeach()
list(JOIN inputs " " DAGDA_DOC_INPUT)
# Dannan's headers, so its macros (the thread-safety annotations) expand as a compiler other than
# clang reads them: to nothing.
get_target_property(dannan_includes dannan::dannan INTERFACE_INCLUDE_DIRECTORIES)
list(JOIN dannan_includes " " DAGDA_DOC_DANNAN_INCLUDES)
set(DAGDA_DOC_OUTPUT "${PROJECT_BINARY_DIR}/docs")
configure_file(Doxyfile.in "${PROJECT_BINARY_DIR}/Doxyfile" @ONLY)

add_custom_target(docs
  COMMAND ${DOXYGEN_EXECUTABLE} "${PROJECT_BINARY_DIR}/Doxyfile"
  WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
  COMMENT "The API reference and guides, by Doxygen, warnings as errors"
  VERBATIM)
