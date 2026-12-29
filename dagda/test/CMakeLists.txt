#
# Dagda - The Distributed Object Store
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# Dannan's shared fixtures are installed with it, header-only, included as
# "dannan/test/fixtures/x.h". Dagda's own, when it has any, live in
# fixtures/ here.
add_library(dagda_test_fixtures INTERFACE)
target_link_libraries(dagda_test_fixtures INTERFACE dannan::dannan GTest::gtest Threads::Threads)
# Tests write only inside the build tree.
target_compile_definitions(dagda_test_fixtures INTERFACE DANNAN_TEST_TEMP_ROOT="${PROJECT_BINARY_DIR}/test-tmp")

add_executable(dagda_tests
  version_test.cpp
  context_test.cpp
  three_in_a_row_test.cpp
  context_after_stop_test.cpp
  context_classed_objects_test.cpp
  agree_durable_store_test.cpp
  agree_founding_test.cpp
  contract_gates_test.cpp
  contract_include_direction_test.cpp
  contract_ioc_check_test.cpp
  delete_stress_test.cpp
  domain_cluster_keys_test.cpp
  domain_domain_id_test.cpp
  domain_storage_key_test.cpp
  layout_v20_ids_test.cpp
  domain_wrap_test.cpp
  fuzz_smoke_test.cpp
  heads_caught_up_test.cpp
  heads_census_test.cpp
  heads_exchange_test.cpp
  heads_reconcile_test.cpp
  heads_messages_test.cpp
  heads_control_node_store_test.cpp
  heads_cost_test.cpp
  heads_record_test.cpp
  heads_register_map_test.cpp
  heads_put_numbers_test.cpp
  heads_replica_bytes_test.cpp
  heads_replica_test.cpp
  heads_retirement_test.cpp
  heads_node_local_test.cpp
  heads_node_pack_test.cpp
  heads_own_files_test.cpp
  heads_restored_test.cpp
  heads_node_test.cpp
  heads_offline_restamp_test.cpp
  heads_space_test.cpp
  heads_seed_test.cpp
  heads_survey_test.cpp
  heads_tree_test.cpp
  heads_declaration_test.cpp
  heads_tree_control_test.cpp
  heads_tree_vectors_test.cpp
  heads_watch_test.cpp
  lease_claimed_collection_test.cpp
  lease_fence_test.cpp
  lease_heads_test.cpp
  lease_keeper_test.cpp
  lease_lease_test.cpp
  lease_membership_test.cpp
  lease_space_test.cpp
  ledger_availability_test.cpp
  ledger_claim_walk_test.cpp
  ledger_collector_test.cpp
  ledger_held_ledger_test.cpp
  ledger_holds_test.cpp
  ledger_horizon_builder_test.cpp
  ledger_named_claims_test.cpp
  ledger_object_trie_test.cpp
  ledger_claim_debts_test.cpp
  ledger_delete_records_test.cpp
  ledger_owed_copies_test.cpp
  ledger_reference_counts_test.cpp
  ledger_retention_test.cpp
  ledger_sealed_journal_test.cpp
  ledger_shadow_claims_test.cpp
  shadow_origin_test.cpp
  ledger_trie_diff_test.cpp
  ledger_trie_union_test.cpp
  ledger_union_reachability_test.cpp
  ledger_unreferenced_since_test.cpp
  migrate_compare_test.cpp
  migrate_copies_test.cpp
  migrate_crash_test.cpp
  migrate_heads_test.cpp
  migrate_legacy_v18_test.cpp
  migrate_migrate_test.cpp
  migrate_pipeline_test.cpp
  migrate_retag_test.cpp
  node_local_maintenance_test.cpp
  maintenance_gates_test.cpp
  time_budget_test.cpp
  turn_order_test.cpp
  work_share_test.cpp
  maintenance_steps_test.cpp
  node_declared_spaces_test.cpp
  node_head_check_test.cpp
  node_maintenance_test.cpp
  node_seams_test.cpp
  node_test.cpp
  examples_test.cpp
  sim_store_test.cpp
  store_control_fetch_test.cpp
  store_control_refill_test.cpp
  store_control_store_test.cpp
  store_data_work_test.cpp
  store_distributed_store_test.cpp
  store_durability_barrier_test.cpp
  store_durability_domain_test.cpp
  store_durability_ticket_test.cpp
  store_io_pressure_test.cpp
  store_layout_v19_test.cpp
  store_local_format_test.cpp
  store_local_store_durability_test.cpp
  store_local_store_ledger_test.cpp
  store_local_store_presence_test.cpp
  scale_test.cpp
  bench_heads_test.cpp
  bench_survey_test.cpp
  cross_line_test.cpp
  store_local_store_test.cpp
  store_placement_vectors_test.cpp
  store_memory_wait_test.cpp
  store_mended_copy_test.cpp
  store_messages_test.cpp
  store_object_id_test.cpp
  store_persistent_cache_test.cpp
  store_presence_index_test.cpp
  store_put_claim_test.cpp
  store_remove_test.cpp
  store_repair_test.cpp
  store_repeated_claim_test.cpp
  store_replica_selector_test.cpp
  store_scope_test.cpp
  store_sealing_test.cpp
  store_state_layout_test.cpp
  store_storage_pool_test.cpp
  store_unkept_test.cpp
  store_unreferenced_test.cpp
  store_write_behind_test.cpp
)
target_link_libraries(dagda_tests PRIVATE dagda dagda_test_fixtures GTest::gtest_main dagda_warnings)
# The fuzz targets' objects, linked whole so every static registration is kept, for the
# smoke test (dagda/fuzz/).
target_link_libraries(dagda_tests PRIVATE dagda_fuzz_targets)
# The count of calls for stable storage interposes on libdagda's: dyld takes an
# interposing table only from a library, ELF from the executable first.
# A forked child's exit, counting only its own sanitizer reports.
target_sources(dagda_tests PRIVATE fixtures/child_exit.cpp)
if(APPLE)
  add_library(dagda_test_sync_count SHARED fixtures/sync_count.cpp)
  target_include_directories(dagda_test_sync_count PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(dagda_tests PRIVATE dagda_test_sync_count)
else()
  target_sources(dagda_tests PRIVATE fixtures/sync_count.cpp)
endif()
# The include-direction case reads the sources it checks; the migration's
# runs the tool, which is built beside the tests, and checks the version it prints.
target_compile_definitions(dagda_tests PRIVATE DAGDA_SOURCE_DIR="${PROJECT_SOURCE_DIR}" DAGDA_BINARY_DIR="${PROJECT_BINARY_DIR}"
                                               DAGDA_PROJECT_VERSION="${PROJECT_VERSION}")
add_dependencies(dagda_tests dagda-migrate dagda-restamp crossline)
# Dannan's ChildProcess fixture opens a pseudo-terminal through libutil on
# Linux.
if(NOT APPLE)
  target_link_libraries(dagda_tests PRIVATE util)
endif()

# The side-by-side harness's Dagda half (tools/harness/; TODO/2026-11-15-side-by-side-harness.md):
# figures recorded, never asserted; not in the gate. Its nodes are the fixture's, so its
# state is under the build tree's test-tmp.
add_executable(harness-dagda ${PROJECT_SOURCE_DIR}/tools/harness/harness_dagda.cpp)
target_include_directories(harness-dagda PRIVATE ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/tools/harness)
target_link_libraries(harness-dagda PRIVATE dagda dagda_test_fixtures dagda_warnings)
if(NOT APPLE)
  target_link_libraries(harness-dagda PRIVATE util)
endif()

# The cross-version program (tools/crossline/): this build's half. The same source is built in
# the shipped 0.7.0 and 0.8.6 trees, and the cases that need those are told where they are.
add_executable(crossline ${PROJECT_SOURCE_DIR}/tools/crossline/crossline.cpp)
target_include_directories(crossline PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_definitions(crossline PRIVATE DAGDA_CROSSLINE_UPGRADES)
target_link_libraries(crossline PRIVATE dagda dagda_test_fixtures dagda_warnings)
if(NOT APPLE)
  target_link_libraries(crossline PRIVATE util)
endif()
