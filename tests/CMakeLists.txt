# Unit tests (Boost.Test, header-only "included" variant: no Boost.Test library
# needs to be built or linked, so static-linking fragility is avoided).
# Included from the top-level file only when ENTROPY_BUILD_TESTS is ON.

set(TEST_TARGET entropy_tests)

add_executable(${TEST_TARGET}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_main.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_fixtures.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_entropy_smoke.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_sentinel.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_cli_defects.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_library_defects.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_progress.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_byte_histogram.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_file_scanner.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_checker_rebase.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_block_entropy.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_region_summary.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_blocks_cli.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_threshold.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_statistics.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_magic.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_classifier.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_corpus.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_report_cli.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_batch_cli.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_output_formats.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_stdin_stream.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_parallel_scan.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/alloc_counter.cpp
    # Keep last: the deprecated interrupt() sets a sticky process-wide flag.
    ${CMAKE_CURRENT_SOURCE_DIR}/src/test_deprecated_api.cpp
    # Parser is compiled into the tests directly (no new deps on `entropy`).
    ${PROJECT_SOURCE_DIR}/entropy_calculator/src/command_line_parser.cpp
    ${PROJECT_SOURCE_DIR}/entropy_calculator/src/batch_fs.cpp
)

find_package(Boost ${BOOST_MIN_VERSION} COMPONENTS program_options filesystem system REQUIRED)
# filesystem/system: kept for the CLI-side test dependencies (the library itself no longer uses Boost).
add_dependencies(${TEST_TARGET} entropy_calculator)

# std::filesystem is used by the fixture tests; scoped to the test target only.
set_target_properties(${TEST_TARGET} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

target_include_directories(${TEST_TARGET} SYSTEM PRIVATE ${Boost_INCLUDE_DIRS})
target_include_directories(${TEST_TARGET} PRIVATE ${PROJECT_SOURCE_DIR}/entropy_calculator/include)
target_link_libraries(${TEST_TARGET} PRIVATE entropy ${Boost_LIBRARIES} Threads::Threads)
target_compile_definitions(${TEST_TARGET} PRIVATE
    ENTROPY_CALCULATOR_EXE="$<TARGET_FILE:entropy_calculator>"
    ENTROPY_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ENTROPY_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    ENTROPY_TEST_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/corpus"
    ENTROPY_TEST_BINARY_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    ENTROPY_SHANNON_HEADER="${PROJECT_SOURCE_DIR}/entropy/include/entropy/shannon_entropy.h")

# Each Boost.Test case is its own ctest entry so failures are reported by name.
set(ENTROPY_TEST_CASES
    fixtures_present_and_small
    fixtures_are_deterministic
    shannon_entropy_uniform_is_eight_bits
    shannon_entropy_single_symbol_is_zero
    shannon_entropy_seeded_random_is_high
    normal_distribution_entropy_in_range
    uniform_distribution_entropy_above_threshold
    normal_branch_does_not_fall_into_usage
    linear_alias_matches_uniform
    help_text_names_uniform
    normal_without_size_reports_error
    mean_accessor_returns_mean
    normal_invalid_std_dev_reports_error
    cli_never_prints_negative_zero_for_constant_and_empty_file
    bare_filename_shortcut_behaviour
    checker_ctor_leaves_global_locale_unchanged
    file_read_via_uint8_stream_still_works
    file_entropy_equals_buffer_entropy_bitwise
    file_histogram_no_stale_byte_at_eof
    empty_file_entropy_is_zero_and_no_phantom_byte
    constant_file_entropy_is_positive_zero
    file_size_not_multiple_of_buffer_matches_buffer
    console_progress_writes_to_stderr_only
    console_progress_throttles_to_100ms
    console_progress_reports_percentage
    progress_suppressed_when_stdout_not_tty
    progress_suppressed_with_quiet_flag
    histogram_empty_total_zero_and_counts_zero
    histogram_empty_entropy_and_probabilities_defined
    histogram_update_buffer_counts_each_byte
    histogram_update_zero_size_is_noop
    histogram_single_byte_update_equals_buffer_update
    histogram_chunked_update_equals_single_update
    histogram_merge_equals_concatenation
    histogram_merge_with_empty_is_identity
    histogram_reset_clears_counts
    histogram_counts_are_uint64
    histogram_total_exceeds_4gib_via_merge
    histogram_probabilities_sum_to_one
    histogram_entropy_matches_shannon_entropy_on_probabilities
    histogram_entropy_known_values
    scan_options_defaults
    scan_file_chunk_boundary_sizes_match_buffer
    scan_file_multi_chunk_random_matches_buffer
    scan_file_empty_file_status_ok_and_total_zero
    scan_file_missing_file_reports_error
    scan_file_directory_reports_error
    scan_file_without_uint8_codecvt
    progress_called_at_most_ceil_size_over_chunk_plus_one
    progress_not_called_per_byte
    progress_reports_monotonic_bytes_done_and_total
    scan_without_progress_or_cancel_works
    scan_chunk_size_zero_uses_default
    cancel_preset_returns_cancelled_status
    cancel_during_scan_returns_cancelled_no_partial_result
    cancelled_status_distinct_from_empty_input
    cancel_flag_not_shared_between_scans
    deprecated_interrupt_still_cancels_scan
    deprecated_interrupt_sticky_sequence_throws_scan_cancelled
    deprecated_set_callback_still_receives_progress
    file_entropy_equals_buffer_entropy
    sequence_entropy_equals_bytehistogram_entropy
    file_entropy_equals_bytehistogram_entropy
    min_compressed_size_unchanged_values
    min_compressed_size_uint64_size_no_truncation
    information_entropy_estimation_unchanged
    block_options_defaults
    block_entropy_empty_input_returns_no_blocks
    block_entropy_size_below_block_size_single_partial_block
    block_entropy_size_equals_block_size_single_full_block
    block_entropy_exact_multiple_has_no_partial_block
    block_entropy_partial_final_block_flagged_with_true_length
    block_entropy_offsets_advance_by_stride
    block_entropy_stride_greater_than_block_size_skips_gaps
    block_entropy_stride_greater_than_block_size_tail_shorter_than_gap
    block_entropy_zero_block_size_rejected
    block_entropy_zero_stride_rejected
    block_entropy_nonoverlapping_matches_per_block_histogram
    block_entropy_rolling_equals_recompute_random
    block_entropy_rolling_equals_recompute_skewed_data
    block_entropy_overlap_path_agrees_with_nonoverlap_when_stride_equals_block
    block_entropy_no_entropy_drift_on_long_input
    block_entropy_entropy_in_valid_range
    block_entropy_three_plateau_fixture
    block_entropy_block_straddling_boundary_is_intermediate
    block_entropy_does_not_modify_input
    block_entropy_file_matches_buffer_all_fixtures
    block_entropy_file_tiny_chunks_match_buffer
    block_entropy_file_chunk_smaller_than_stride_gap
    block_entropy_file_window_straddles_chunk_boundary
    block_entropy_file_empty_file_returns_no_blocks_ok
    block_entropy_file_partial_final_block_across_chunks
    block_entropy_file_missing_file_reports_error
    block_entropy_file_unreadable_file_reports_error
    block_entropy_file_zero_sizes_rejected
    block_entropy_file_cancel_preset_returns_cancelled
    block_entropy_file_cancel_during_scan_returns_cancelled_no_partial_result
    block_entropy_file_progress_monotonic_and_bounded
    block_entropy_file_without_progress_or_cancel_works
    block_entropy_file_large_random_multi_chunk_matches_buffer
    summarise_default_tolerance_is_quarter_bit
    summarise_empty_input_returns_no_regions
    summarise_single_block_one_region
    summarise_identical_entropy_merges_to_one_region
    summarise_difference_below_tolerance_merges
    summarise_difference_equal_to_tolerance_does_not_merge
    summarise_difference_above_tolerance_splits
    summarise_tolerance_zero_splits_on_any_difference
    summarise_negative_or_nan_tolerance_rejected
    summarise_huge_tolerance_merges_everything
    summarise_does_not_drift_on_slow_ramp
    summarise_regions_cover_input_in_order
    summarise_region_offset_and_length_from_blocks
    summarise_overlapping_blocks_region_length_not_double_counted
    summarise_gapped_blocks_stride_greater_than_block
    summarise_min_mean_max_correct
    summarise_mean_weighting_per_ruling
    summarise_partial_final_block_handling
    summarise_input_not_modified
    summarise_deterministic
    summarise_random_sequence_invariants
    summarise_three_plateau_fixture_exactly_three_regions
    summarise_three_plateau_boundaries_within_one_block
    summarise_three_plateau_region_stats
    summarise_three_plateau_overlapping_blocks
    parse_size_plain_decimal
    parse_size_suffix_k_and_m
    parse_size_suffix_uppercase_accepted_per_ruling
    parse_size_overflow_rejected
    parse_size_zero_rejected
    parse_size_malformed_rejected
    parse_size_unknown_suffix_rejected
    parse_tolerance_valid_values
    parse_tolerance_invalid_rejected
    blocks_option_defaults
    blocks_explicit_stride_used
    blocks_without_file_rejected
    blocks_with_random_distribution_rejected
    stride_without_blocks_rejected
    raw_without_blocks_rejected
    tolerance_without_blocks_rejected
    tolerance_with_raw_rejected_or_ignored_per_ruling
    blocks_errors_use_logic_error_and_exit_1
    existing_modes_unchanged_without_blocks
    blocks_help_lists_new_options
    blocks_three_plateau_prints_three_region_rows
    blocks_region_row_has_hex_and_decimal_offset
    blocks_region_rows_in_ascending_offset_order
    blocks_table_columns_aligned
    blocks_raw_prints_one_row_per_block
    blocks_raw_partial_final_block_marked
    blocks_tolerance_changes_region_count
    blocks_stride_smaller_than_block_prints_rows
    blocks_output_matches_library_result
    blocks_size_below_block_size_prints_single_row
    blocks_empty_file_prints_no_rows_exit_0
    blocks_no_partial_result_on_error
    blocks_output_has_no_file_content
    bar_width_is_always_20_characters
    bar_zero_entropy_is_empty_bar
    bar_max_entropy_is_full_bar
    bar_monotonic_in_entropy
    bar_clamps_out_of_range_values
    bar_uses_block_characters_utf8
    bar_fractional_cell_uses_partial_block
    bar_plateaus_distinguishable
    bar_ascii_fallback_per_ruling
    blocks_unreadable_file_exits_1
    blocks_progress_does_not_pollute_stdout
    blocks_quiet_flag_respected
    threshold_matches_miller_madow_formula
    threshold_safety_factor_scales_linearly
    threshold_strictly_decreasing_in_n
    threshold_is_continuous_across_old_table_breakpoints
    encrypted_just_inside_threshold
    not_encrypted_just_outside_threshold
    exactly_eight_is_encrypted_for_all_sizes
    tiny_sample_threshold_is_clamped
    zero_size_does_not_divide_by_zero
    threshold_handles_size_t_max_without_overflow
    nan_entropy_is_never_encrypted
    legacy_threshold_reproduces_old_table
    default_policy_is_principled_not_legacy
    legacy_policy_selectable_at_runtime_only_via_documented_api
    legacy_threshold_marked_for_removal
    binary_threshold_unchanged_at_six
    random_1kib_reports_encrypted_99_of_100
    random_1mib_reports_encrypted_99_of_100
    gzip_window_entropy_not_encrypted_1mib_scaled
    gzip_window_entropy_not_encrypted_1kib_scaled
    # 04.2 statistical test battery
    statistics_default_accumulator_finish_is_empty_safe
    statistics_sample_size_counts_bytes
    statistics_update_null_with_zero_size_is_noop
    statistics_entropy_matches_byte_histogram
    statistics_chunking_invariance
    chi_square_uniform_exact_zero
    chi_square_single_value_is_maximal
    chi_square_known_two_value_buffer
    chi_square_small_sample_flagged_or_finite
    arithmetic_mean_known_values
    arithmetic_mean_large_n_no_overflow
    p_value_regularised_gamma_reference_points
    p_value_monotone_non_increasing_in_chi_square
    p_value_bounds_and_extremes
    p_value_uniform_distribution_calibrated
    serial_correlation_constant_data_is_zero_or_defined
    serial_correlation_alternating_is_minus_one
    serial_correlation_ramp_is_near_plus_one
    serial_correlation_ascii_text_above_point_one
    serial_correlation_random_near_zero
    serial_correlation_matches_two_pass_reference
    serial_correlation_carries_across_update_boundaries
    serial_correlation_wraps_last_to_first_like_ent_or_not
    serial_correlation_single_byte
    monte_carlo_pi_disabled_by_default
    monte_carlo_pi_enabled_returns_value
    monte_carlo_pi_random_1mib_close_to_pi
    monte_carlo_pi_all_zero_is_zero_or_four
    monte_carlo_pi_fewer_than_six_bytes_is_empty_or_zero_points
    monte_carlo_pi_six_byte_carry_across_updates
    monte_carlo_pi_chunk_of_one_byte_matches_single_update
    statistics_merge_is_rejected_or_documented
    statistics_finish_is_const_and_repeatable
    statistics_accumulator_state_is_o1
    random_1mib_chi_square_p_in_range_95_of_100
    gzip_1mib_chi_square_p_below_0_001
    ascii_text_1mib_serial_correlation_above_0_1
    ascii_text_chi_square_p_is_tiny
    statistics_printable_fraction_known_values
    magic_table_not_empty_and_names_unique
    magic_table_covers_required_formats
    magic_table_covers_encrypted_container_signatures
    magic_every_signature_detected_from_fixture
    magic_every_signature_detected_with_random_tail
    magic_detect_reports_name_and_category
    magic_real_headers_detected
    magic_nonzero_offset_signature
    magic_random_head_matches_nothing_10000_trials
    magic_empty_input_matches_nothing
    magic_short_input_truncated_pattern
    magic_input_longer_than_64_ignores_tail
    magic_null_with_nonzero_size_throws
    magic_first_match_wins_deterministically
    magic_partial_signature_not_a_match
    magic_detect_is_constexpr_table_no_allocation
    magic_detect_thread_safe_concurrent
    magic_encrypted_container_not_reported_as_compressed
    magic_name_strings_are_stable
    magic_table_additions_are_one_line
    magic_pe_header_verification
    magic_table_signatures_have_four_effective_bytes
    dataclass_enumerators_are_the_documented_set
    verdict_carries_input_stats_and_format
    verdict_confidence_in_unit_interval
    every_verdict_has_at_least_one_evidence_string
    evidence_contains_no_file_content_or_path
    classify_is_pure_and_deterministic
    classifier_threshold_matches_checker
    classify_empty_sample_is_empty
    classify_empty_confidence_is_one
    classify_gzip_magic_with_near_uniform_stats_is_compressed_high_confidence
    classify_gzip_magic_with_text_stats_is_compressed_low_confidence
    classify_executable_magic_maps_to_structured
    classify_image_document_database_archive_map_per_table
    classify_encrypted_container_magic_is_encrypted
    classify_encrypted_container_magic_with_low_entropy_stats_confidence_drops
    classify_magic_precedes_statistics
    classify_uniform_stats_no_magic_is_encrypted
    classify_random_hint_returns_random_instead_of_encrypted
    classify_encrypted_requires_entropy_threshold
    classify_encrypted_chi_square_bounds_exclusive
    classify_encrypted_serial_correlation_bound_exclusive
    classify_encrypted_one_failing_test_flips_to_compressed
    classify_nan_statistics_is_unknown
    classify_high_entropy_failing_chi_square_is_compressed
    classify_entropy_boundary_seven_point_five
    classify_ascii_text_is_text
    classify_text_requires_printable_fraction
    classify_text_entropy_boundary_five_point_five
    classify_text_ignores_serial_correlation
    classify_binary_mid_entropy_is_structured
    classify_low_entropy_non_printable_is_structured
    classify_entropy_between_5_5_and_7_5_is_structured
    classify_tiny_sample_has_low_confidence
    classify_one_kib_random_is_encrypted
    classify_gzip_windows_1kib_documented_limit_and_1mib_not_encrypted
    classifier_smoke_five_fixtures
    legacy_adapter_maps_verdict_to_old_enum
    legacy_adapter_agrees_with_old_behaviour_on_old_fixtures
    legacy_adapter_get_information_description_unchanged
    region_class_field_pending
    classify_regions_three_plateau_and_small_region_unknown
    classify_region_requires_four_kib
    # 04.5 labelled corpus (tests/src/test_corpus.cpp)
    corpus_csv_parses_and_has_about_forty_rows
    corpus_csv_paths_exist_and_are_under_256_kib
    corpus_csv_classes_are_valid_dataclass_names
    corpus_has_no_unlisted_files
    corpus_generation_is_deterministic
    corpus_generation_independent_of_platform_rng
    corpus_text_fixture_is_committed_public_domain_excerpt
    corpus_real_headers_present
    corpus_no_file_contains_secret_material
    corpus_accuracy_at_least_95_percent
    corpus_confusion_matrix_printed
    corpus_misclassified_files_listed
    corpus_per_class_recall_floor
    corpus_accuracy_floor_is_a_named_constant
    corpus_encrypted_samples_are_not_called_compressed
    corpus_compressed_samples_are_not_called_encrypted
    corpus_classification_is_chunking_independent
    corpus_runtime_under_five_seconds
    corpus_compressed_fixtures_match_recorded_hashes
    corpus_encrypted_fixtures_are_generated_not_real_ciphertext
    # 04.6 CLI full report (tests/src/test_report_cli.cpp)
    report_model_from_verdict_carries_every_field
    report_generator_hint_gives_random_verdict
    report_field_order_and_labels
    report_matches_spec_sample_layout
    report_size_has_thousands_separators
    report_text_locale_independent
    report_entropy_six_decimals
    report_chi_square_format
    report_mean_two_decimals_serial_four_decimals
    report_format_none_detected_line
    report_verdict_line_includes_confidence_two_decimals
    report_evidence_wraps_with_continuation_indent
    report_min_compressed_size_with_separators
    report_long_file_name_not_truncated_or_padded
    report_control_chars_in_file_name_escaped
    report_no_trailing_whitespace
    report_text_non_finite_prints_na
    report_pi_line_only_when_present
    report_renderer_interface_is_extensible
    json_golden_fixed_model
    json_output_is_well_formed
    json_escapes_quotes_backslash_and_control_chars
    json_valid_utf8_passes_through
    json_invalid_utf8_replaced_and_flagged
    json_numbers_round_trip
    json_non_finite_numbers_are_null
    json_negative_zero_normalised
    json_optional_fields_null_or_present
    json_generator_source_kind
    analyze_matches_accumulator_for_any_chunk_size
    analyze_empty_missing_directory_and_cancelled
    report_single_pass_over_file
    report_format_default_is_text
    report_format_json_selected
    report_format_invalid_value_rejected_by_parser
    report_golden_random_fixture
    report_golden_gzip_fixture
    report_golden_text_fixture
    report_golden_empty_file
    report_golden_time_line_not_in_golden
    report_exit_code_zero_on_success
    report_stdout_only_banner_to_stderr
    report_applies_to_file_mode_default
    report_applies_to_random_distribution_mode
    report_normal_distribution_mode_not_encrypted
    report_unreadable_file_exit_1
    report_directory_argument_is_error
    report_default_never_prints_file_content
    report_format_json_via_cli
    report_format_invalid_value_exit_1
    report_format_with_blocks_is_error
    report_legacy_flag_is_rejected
    report_cli_help_documents_format
    report_awkward_file_name_text_and_json
)
foreach(case IN LISTS ENTROPY_TEST_CASES)
    add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
endforeach()
# 05.1 directory recursion and file lists (tests/src/test_batch_cli.cpp). POSIX only: symlinks, FIFOs, chmod, fork.
set(ENTROPY_BATCH_TEST_CASES
    walk_glob_character_classes_and_question_mark
    walk_include_star_does_not_cross_slash_when_path_matching
    walk_glob_case_sensitivity_documented
    walk_dotfiles_matched_by_star
    glob_invalid_patterns_are_rejected_by_compile
    glob_matching_is_not_exponential
    walk_glob_invalid_pattern_is_usage_error
    walk_empty_directory_yields_no_rows
    walk_directory_without_recursive_scans_top_level_only
    walk_recursive_finds_nested_files
    walk_order_is_sorted_not_discovery_order
    walk_order_independent_of_directory_iteration_order
    walk_fifty_files_one_unreadable_gives_fifty_rows
    walk_zero_byte_files_are_rows_not_skipped
    walk_unreadable_file_reports_error_row_and_continues
    walk_unreadable_directory_reports_error_row_and_continues
    walk_permission_error_message_has_no_file_content
    walk_file_vanishes_between_listing_and_open
    walk_dangling_symlink_is_error_row_with_follow
    walk_dangling_symlink_skipped_without_follow
    walk_symlink_to_file_not_followed_by_default
    walk_symlink_to_file_followed_with_flag
    walk_symlink_loop_terminates_with_follow
    walk_symlink_loop_reports_loop_once
    walk_two_links_to_same_dir_scanned_once
    walk_visited_set_windows_fallback_uses_canonical_path
    walk_special_files_fifo_not_opened
    walk_special_files_devices_and_proc_skipped
    walk_include_matches_basename
    walk_exclude_wins_over_include
    walk_exclude_prunes_directory
    walk_multiple_include_exclude_flags_accumulate
    walk_max_size_boundary_equal_is_scanned
    walk_max_size_boundary_one_over_is_skipped
    walk_max_size_skipped_row_reports_status_and_size
    walk_max_size_zero_means_only_empty_files
    walk_max_size_accepts_k_m_g_suffix_like_blocks
    walk_max_size_applies_to_explicit_file_args
    files_from_reads_newline_separated_paths
    files_from_accepts_crlf_line_endings
    files_from_ignores_empty_and_whitespace_only_lines
    files_from_missing_final_newline
    files_from_empty_input_yields_no_rows_exit_0
    files_from_rejects_embedded_nul_as_usage_error
    files_from_names_with_newlines_unsupported_documented
    files_from_non_utf8_bytes_passed_through_to_open
    files_from_relative_paths_resolve_against_cwd
    files_from_duplicate_paths_scanned_twice_in_order
    files_from_directory_entry_is_error_row_or_expanded
    files_from_file_path_variant
    files_from_combined_with_f_is_usage_error
    files_from_stdin_with_dash_path_is_usage_error
    exit_code_0_when_all_files_succeed
    exit_code_2_when_any_file_fails
    exit_code_2_when_all_files_fail
    exit_code_1_on_usage_error
    exit_code_1_single_missing_file_contract
    exit_code_130_on_cancel_beats_2
    diagnostics_go_to_stderr_stdout_has_only_rows
    existing_single_file_and_blocks_modes_unchanged
    batch_row_model_carries_status_reason_seq_path_and_report
    batch_text_separators_only_when_more_than_one_row
    batch_parser_options_are_stored
    batch_help_documents_options
    stdout_write_failure_exits_2_with_message
)
if(WIN32)
    add_test(NAME batch_cli_tests_are_posix_only COMMAND ${TEST_TARGET} --run_test=batch_cli_tests_are_posix_only)
else()
    foreach(case IN LISTS ENTROPY_BATCH_TEST_CASES)
        add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
    endforeach()
endif()
# 05.2 JSON and CSV output (tests/src/test_output_formats.cpp). The unit cases are portable; the process-level
# cases need POSIX; the python_* cases (label `python`) skip themselves when python3 is absent.
# Python-free run: ctest -LE python
set(ENTROPY_OUTPUT_UNIT_TEST_CASES
    json_emit_primitives
    json_emit_double_round_trips
    json_emit_double_non_finite_is_null
    json_emit_string_escapes_required_chars
    json_emit_invalid_utf8_name_is_valid_json
    json_emit_valid_utf8_non_ascii_passes_through
    json_emit_nested_arrays_and_objects_balanced
    json_emit_no_trailing_commas_with_empty_evidence_and_regions
    json_emitter_is_locale_independent
    schema_field_present_in_every_object
    schema_field_names_match_documented_list
    schema_success_row_has_all_report_fields
    schema_error_row_shape
    schema_skipped_row_shape
    schema_verdict_strings_stable
    schema_doc_example_is_valid_and_current
    schema_version_bump_rule_documented
    format_factory_returns_all_four_renderers
    format_jsonl_one_object_per_line
    format_jsonl_survives_truncation
    format_csv_rfc4180_quotes_comma_quote_newline
    format_csv_no_quoting_when_not_needed
    format_csv_evidence_list_encoding
    format_csv_error_and_skipped_rows
    format_csv_every_row_has_header_column_count
    format_csv_invalid_utf8_name_policy
    format_csv_numbers_use_dot_and_no_thousands_separator
    format_csv_formula_injection_documented
    format_text_error_row_rendering
)
set(ENTROPY_OUTPUT_CLI_TEST_CASES
    format_jsonl_flushes_each_line
    format_json_is_single_array
    format_json_array_contains_error_rows
    format_json_array_closed_on_cancel
    format_json_single_file_is_array_of_one
    format_csv_header_and_one_row_per_file
    format_text_batch_reuses_04_6_report_per_file
    format_text_error_row_rendering_cli
    format_unknown_value_is_usage_error
    format_help_documents_all_formats
    blocks_json_nests_regions_array
    blocks_regions_cover_file_without_gaps_in_json
    blocks_empty_file_regions_empty_array
    blocks_jsonl_regions_inside_line
    blocks_csv_policy
    blocks_text_unchanged
    blocks_without_flag_has_no_regions_key
    stdout_is_pure_data_with_progress_enabled
    stdout_pure_when_file_errors_occur
    stdout_pure_for_generator_mode
    stdout_has_no_banner_for_machine_formats
    no_secret_content_in_output
)
set(ENTROPY_OUTPUT_PYTHON_TEST_CASES
    python_json_parses_all_formats
    python_csv_module_round_trips_names
    python_json_name_round_trip_valid_utf8
    python_numbers_round_trip_exact
)
foreach(case IN LISTS ENTROPY_OUTPUT_UNIT_TEST_CASES)
    add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
endforeach()
if(WIN32)
    add_test(NAME output_format_cli_tests_are_posix_only COMMAND ${TEST_TARGET} --run_test=output_format_cli_tests_are_posix_only)
else()
    foreach(case IN LISTS ENTROPY_OUTPUT_CLI_TEST_CASES)
        add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
    endforeach()
    foreach(case IN LISTS ENTROPY_OUTPUT_PYTHON_TEST_CASES)
        add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
        set_tests_properties(${case} PROPERTIES LABELS python)
    endforeach()
endif()
# 05.4 streaming from stdin (tests/src/test_stdin_stream.cpp). The in-process cases are portable; the process-level
# cases (pipes, fork, pty, SIGINT) are POSIX only.
set(ENTROPY_STDIN_UNIT_TEST_CASES
    stream_block_entropy_matches_buffer_and_file_variants
    stream_block_entropy_empty_error_cancel_and_interrupts
    stream_block_progress_has_unknown_total
    stdin_windows_sets_binary_mode_documented
    stdin_eintr_and_partial_read_retried
    stdin_read_error_mid_stream_is_error_not_partial_result
    stdin_progress_is_monotonic_and_ends_at_total_bytes
    stream_progress_console_prints_bytes_not_percent
    stream_max_size_stops_after_n_plus_one_bytes
    stream_cancel_flag_discards_row
    stream_run_batch_stdin_item_first_then_files
    stream_blocks_stdin_row_equals_file_row_for_json_classification
    stream_parser_accepts_dash_and_rejects_conflicts
)
set(ENTROPY_STDIN_CLI_TEST_CASES
    stdin_fd_reader_pipe_short_reads_and_interrupt_polling
    stdin_dash_reads_binary_unchanged
    stdin_dash_matches_file_scan_result
    stdin_crlf_bytes_not_translated
    stdin_random_1mib_pipe_reports_encrypted_class
    stdin_small_reads_from_pipe_are_accumulated
    stdin_empty_input_gives_empty_stream_result
    stdin_closed_fd_reports_io_error
    stdin_is_a_directory_reports_error
    stdin_tty_is_not_special_cased
    stdin_of_large_stream_uses_bounded_memory
    stdin_name_in_output_is_dash_or_stdin_label
    stdin_literal_file_named_dash_via_dot_slash
    stdin_with_blocks_produces_regions
    stdin_with_blocks_total_size_unknown_last_partial_block
    stdin_with_blocks_empty_input
    stdin_blocks_json_regions_nested
    stdin_progress_reports_bytes_processed_not_percent
    stdin_progress_not_written_to_stdout
    stdin_cancel_sigint_exits_130
    stdin_cancel_closes_cleanly_while_writer_blocked
    stdin_with_f_is_usage_error
    stdin_with_files_from_dash_is_usage_error
    stdin_with_files_from_file_is_allowed_or_error
    stdin_with_r_random_distribution_is_usage_error
    stdin_dash_twice_is_usage_error
    stdin_with_recursive_or_include_flags_is_usage_error
    stdin_with_max_size_applies_or_ignored
    stdin_with_jobs_has_no_effect
    stdin_with_format_csv_and_jsonl
    stdin_fifo_and_special_input_as_file_arg_documented
    stdin_exit_codes_0_and_2_and_130
    stdin_help_documents_dash
    manual_stdin_throughput_1gib
)
foreach(case IN LISTS ENTROPY_STDIN_UNIT_TEST_CASES)
    add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
endforeach()
if(WIN32)
    add_test(NAME stdin_cli_tests_are_posix_only COMMAND ${TEST_TARGET} --run_test=stdin_cli_tests_are_posix_only)
else()
    foreach(case IN LISTS ENTROPY_STDIN_CLI_TEST_CASES)
        add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
    endforeach()
endif()
# 05.3 parallel scanning (tests/src/test_parallel_scan.cpp). Cases in ENTROPY_PARALLEL_TSAN_TEST_CASES carry the
# ctest label `tsan` (`ctest -L tsan`); the whole batch suite is run under ThreadSanitizer anyway
# (build with -DENTROPY_SANITIZE=thread). The POSIX-only cases spawn the CLI / use pipes and signals.
set(ENTROPY_PARALLEL_TSAN_TEST_CASES
    jobs_output_identical_jobs1_vs_jobs8_json
    jobs_output_identical_jobs1_vs_jobs8_csv
    jobs_output_identical_for_blocks_mode
    jobs_output_in_sorted_path_order_not_completion_order
    jobs_jsonl_seq_field_is_input_index
    jobs_jsonl_seq_sorted_after_stable_sort_equals_jobs1
    jobs_jsonl_emits_as_ready
    jobs_same_run_repeated_20_times_is_identical
    jobs_n_larger_than_files_spawns_at_most_file_count
    pool_every_path_processed_exactly_once
    pool_empty_input_returns_immediately
    pool_exception_in_one_task_becomes_error_row
    pool_destructor_joins_workers_without_deadlock
    pool_no_data_race_on_shared_result_slots
    pool_per_file_state_is_not_shared
    pool_cancel_handler_flag_is_atomic
    pool_peak_threads_never_exceed_jobs
    pool_backpressure_bounds_the_reorder_buffer
    pool_large_file_not_split
    cancel_before_start_runs_nothing
    cancel_mid_pool_flushes_completed_results
    cancel_mid_pool_never_prints_partial_row
    cancel_mid_pool_completed_rows_after_gap_policy
    cancel_jsonl_lines_already_flushed_remain_valid
    cancel_all_workers_stop_within_bound
    unreadable_file_in_pool_does_not_stop_others
    jobs_progress_output_on_stderr_not_interleaved_with_stdout
    jobs_stderr_diagnostics_are_whole_lines
)
set(ENTROPY_PARALLEL_UNIT_TEST_CASES
    jobs_seq_field_absent_or_stable_in_json_csv
    jobs_default_is_hardware_concurrency
    jobs_zero_means_default
    jobs_one_runs_serial_on_calling_path
    jobs_huge_value_is_clamped
    jobs_negative_or_non_numeric_is_usage_error
    jobs_with_single_file_is_accepted
    jobs_thread_creation_failure_degrades_gracefully
    cancel_exit_code_130_precedence_over_2
    cancel_flag_shared_not_reset_between_files
)
set(ENTROPY_PARALLEL_POSIX_TSAN_TEST_CASES
    jobs_with_stdin_files_from_stream
)
set(ENTROPY_PARALLEL_POSIX_TEST_CASES
    pool_memory_per_worker_bounded
    cancel_sigint_posix_exit_130_with_pool
    cancel_second_sigint_does_not_deadlock
)
set(ENTROPY_PARALLEL_MANUAL_TEST_CASES
    manual_parallel_speedup_1000_files
    manual_tsan_full_batch_run
)
foreach(case IN LISTS ENTROPY_PARALLEL_TSAN_TEST_CASES ENTROPY_PARALLEL_UNIT_TEST_CASES)
    add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
endforeach()
foreach(case IN LISTS ENTROPY_PARALLEL_TSAN_TEST_CASES)
    set_tests_properties(${case} PROPERTIES LABELS tsan)
endforeach()
if(NOT WIN32)
    foreach(case IN LISTS ENTROPY_PARALLEL_POSIX_TSAN_TEST_CASES ENTROPY_PARALLEL_POSIX_TEST_CASES)
        add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
    endforeach()
    foreach(case IN LISTS ENTROPY_PARALLEL_POSIX_TSAN_TEST_CASES)
        set_tests_properties(${case} PROPERTIES LABELS tsan)
    endforeach()
    # Manual cases skip themselves unless ENTROPY_RUN_LONG=1 (docs/dev/batch_manual_runs.md).
    foreach(case IN LISTS ENTROPY_PARALLEL_MANUAL_TEST_CASES)
        add_test(NAME ${case} COMMAND ${TEST_TARGET} --run_test=${case})
        set_tests_properties(${case} PROPERTIES LABELS long)
    endforeach()
endif()
# TSAN_OPTIONS for every test of a ThreadSanitizer build is set at the end of this file.

# 04.1: 3 x 64 MiB trials; skips itself unless ENTROPY_RUN_LONG=1. Run: ENTROPY_RUN_LONG=1 ctest -L long
add_test(NAME random_64mib_reports_encrypted_scaled
    COMMAND ${TEST_TARGET} --run_test=random_64mib_reports_encrypted_scaled)
set_tests_properties(random_64mib_reports_encrypted_scaled PROPERTIES LABELS long)
if(NOT WIN32)
    add_test(NAME sigint_handler_sets_shared_flag_posix
        COMMAND ${TEST_TARGET} --run_test=sigint_handler_sets_shared_flag_posix)
    add_test(NAME blocks_cancel_exits_130_no_result
        COMMAND ${TEST_TARGET} --run_test=blocks_cancel_exits_130_no_result)
    add_test(NAME report_cancelled_scan_exit_130_no_report
        COMMAND ${TEST_TARGET} --run_test=report_cancelled_scan_exit_130_no_report)
endif()

# Sentinel: proves ctest detects a failed BOOST_CHECK. WILL_FAIL keeps ctest green.
# Manual check: remove WILL_FAIL, run `ctest --output-on-failure`, expect non-zero.
add_test(NAME deliberate_failure_sentinel
    COMMAND ${TEST_TARGET} --run_test=deliberate_failure_sentinel)
set_tests_properties(deliberate_failure_sentinel PROPERTIES WILL_FAIL TRUE)

# Meta tests (CMake scripts driving ctest / cmake).
add_test(NAME ctest_discovers_registered_tests
    COMMAND ${CMAKE_COMMAND}
        -DCTEST_COMMAND=${CMAKE_CTEST_COMMAND}
        -DBUILD_DIR=${CMAKE_BINARY_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_ctest_discovers.cmake)

add_test(NAME tests_not_built_when_option_off
    COMMAND ${CMAKE_COMMAND}
        -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
        -DCTEST_COMMAND=${CMAKE_CTEST_COMMAND}
        -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
        -DWORK_DIR=${CMAKE_BINARY_DIR}/option_off_check
        -DBOOST_ROOT_ARG=${BOOST_ROOT}
        -DPREFIX_PATH_ARG=${CMAKE_PREFIX_PATH}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_option_off.cmake)

# --- Header hygiene (story 01.3) -------------------------------------------
# Build-only OBJECT targets, excluded from `all`; each is built by a ctest entry
# that runs `cmake --build --target`. Strict warnings are scoped to these targets.
function(entropy_add_strict_object target source)
    add_library(${target} OBJECT EXCLUDE_FROM_ALL ${source})
    target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR}/entropy/include)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    endif()
endfunction()

function(entropy_add_build_test name target)
    add_test(NAME ${name}
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target ${target})
endfunction()

entropy_add_strict_object(header_shannon_entropy_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_shannon_entropy.cpp)
entropy_add_strict_object(header_byte_histogram_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_byte_histogram.cpp)
entropy_add_strict_object(header_file_scanner_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_file_scanner.cpp)
entropy_add_strict_object(header_block_entropy_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_block_entropy.cpp)
entropy_add_strict_object(header_region_summary_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_region_summary.cpp)
entropy_add_strict_object(header_statistics_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_statistics.cpp)
entropy_add_strict_object(header_magic_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_magic.cpp)
entropy_add_strict_object(header_classifier_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_classifier.cpp)
entropy_add_strict_object(header_uint8_codecvt_standalone
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/header_uint8_codecvt.cpp)
# Positive control: same TU, two-argument call, must compile.
entropy_add_strict_object(callback_overload_control
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/callback_overload.cpp)
# Negative: three-argument (callback) call must NOT compile.
entropy_add_strict_object(callback_overload_removed_probe
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/callback_overload.cpp)
target_compile_definitions(callback_overload_removed_probe PRIVATE ENTROPY_TRY_CALLBACK_OVERLOAD)

# 02.2: interrupt()/set_callback() are [[deprecated]]. Control silences the warning locally
# and compiles; each probe keeps it as an error and must NOT compile.
entropy_add_strict_object(deprecated_api_control
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/deprecated_api.cpp)
# 02.3: the non-deprecated checker surface must compile with deprecation as an error.
entropy_add_strict_object(checker_not_deprecated_object
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/checker_not_deprecated.cpp)
if(MSVC)
    target_compile_options(checker_not_deprecated_object PRIVATE /we4996)
else()
    target_compile_options(checker_not_deprecated_object PRIVATE -Werror=deprecated-declarations)
endif()
entropy_add_strict_object(deprecated_interrupt_probe
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/deprecated_api.cpp)
entropy_add_strict_object(deprecated_set_callback_probe
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/deprecated_api.cpp)
target_compile_definitions(deprecated_interrupt_probe PRIVATE ENTROPY_TRY_DEPRECATED_INTERRUPT)
target_compile_definitions(deprecated_set_callback_probe PRIVATE ENTROPY_TRY_DEPRECATED_SET_CALLBACK)
foreach(probe deprecated_interrupt_probe deprecated_set_callback_probe)
    if(MSVC)
        target_compile_options(${probe} PRIVATE /we4996)
    else()
        target_compile_options(${probe} PRIVATE -Werror=deprecated-declarations)
    endif()
endforeach()

entropy_add_build_test(header_shannon_entropy_compiles_standalone header_shannon_entropy_standalone)
entropy_add_build_test(header_byte_histogram_compiles_standalone header_byte_histogram_standalone)
entropy_add_build_test(statistics_header_compiles_standalone header_statistics_standalone)
entropy_add_build_test(magic_header_compiles_standalone header_magic_standalone)
entropy_add_build_test(classifier_header_compiles_standalone header_classifier_standalone)
entropy_add_build_test(header_uint8_codecvt_compiles_standalone header_uint8_codecvt_standalone)
entropy_add_build_test(callback_overload_control_compiles callback_overload_control)
entropy_add_build_test(callback_overload_removed callback_overload_removed_probe)
set_tests_properties(callback_overload_removed PROPERTIES WILL_FAIL TRUE)
entropy_add_build_test(header_file_scanner_compiles_standalone header_file_scanner_standalone)
entropy_add_build_test(header_block_entropy_compiles_standalone header_block_entropy_standalone)
entropy_add_build_test(header_region_compiles_standalone header_region_summary_standalone)
entropy_add_build_test(deprecated_api_control_compiles deprecated_api_control)
entropy_add_build_test(checker_not_marked_deprecated checker_not_deprecated_object)

# 04.1: LegacyThreshold is [[deprecated]]: control compiles, probe must not.
entropy_add_strict_object(legacy_threshold_control
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/legacy_threshold.cpp)
entropy_add_strict_object(legacy_threshold_probe
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/legacy_threshold.cpp)
target_compile_definitions(legacy_threshold_probe PRIVATE ENTROPY_TRY_LEGACY_THRESHOLD)
if(MSVC)
    target_compile_options(legacy_threshold_probe PRIVATE /we4996)
else()
    target_compile_options(legacy_threshold_probe PRIVATE -Werror=deprecated-declarations)
endif()
entropy_add_build_test(legacy_threshold_control_compiles legacy_threshold_control)
entropy_add_build_test(legacy_threshold_probe_marked_deprecated legacy_threshold_probe)
set_tests_properties(legacy_threshold_probe_marked_deprecated PROPERTIES WILL_FAIL TRUE)

# 04.4: to_legacy_estimation is [[deprecated]]: control compiles, probe must not.
entropy_add_strict_object(legacy_adapter_control
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/legacy_adapter.cpp)
entropy_add_strict_object(legacy_adapter_probe
    ${CMAKE_CURRENT_SOURCE_DIR}/compile/legacy_adapter.cpp)
target_compile_definitions(legacy_adapter_probe PRIVATE ENTROPY_TRY_LEGACY_ADAPTER)
if(MSVC)
    target_compile_options(legacy_adapter_probe PRIVATE /we4996)
else()
    target_compile_options(legacy_adapter_probe PRIVATE -Werror=deprecated-declarations)
endif()
entropy_add_build_test(legacy_adapter_control_compiles legacy_adapter_control)
entropy_add_build_test(legacy_adapter_is_deprecated_attribute legacy_adapter_probe)
set_tests_properties(legacy_adapter_is_deprecated_attribute PROPERTIES WILL_FAIL TRUE)

# 02.3: no Boost header reachable from the public library headers (preprocess without Boost dirs).
if(MSVC)
    set(_msvc_mode ON)
else()
    set(_msvc_mode OFF)
endif()
add_test(NAME checker_public_header_has_no_boost_include
    COMMAND ${CMAKE_COMMAND}
        -DCXX=${CMAKE_CXX_COMPILER}
        -DMSVC_MODE=${_msvc_mode}
        -DINCLUDE_DIR=${PROJECT_SOURCE_DIR}/entropy/include
        -DWORK_DIR=${CMAKE_BINARY_DIR}/no_boost_check
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_headers_no_boost.cmake)

# deprecated_api_marked_deprecated: both probes must fail to compile (see check script).
add_test(NAME deprecated_api_marked_deprecated
    COMMAND ${CMAKE_COMMAND}
        -DBUILD_DIR=${CMAKE_BINARY_DIR}
        -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_deprecated_probes_fail.cmake)

# --- 02.4 micro-benchmark checks -------------------------------------------
# Build checks use nested configures (like tests_not_built_when_option_off); the run
# checks execute the bench built by bench_builds_with_option_on (ctest fixture) with a
# 4 MiB override and assert count/format/cleanup/repeatability only, never thresholds.
set(_bench_common
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
    -DBOOST_ROOT_ARG=${BOOST_ROOT}
    -DPREFIX_PATH_ARG=${CMAKE_PREFIX_PATH})
add_test(NAME bench_not_built_by_default
    COMMAND ${CMAKE_COMMAND} -DMODE=off ${_bench_common}
        -DWORK_DIR=${CMAKE_BINARY_DIR}/bench_off_check
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_bench_build.cmake)
add_test(NAME bench_builds_with_option_on
    COMMAND ${CMAKE_COMMAND} -DMODE=on ${_bench_common}
        -DWORK_DIR=${CMAKE_BINARY_DIR}/bench_on_check
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_bench_build.cmake)
set_tests_properties(bench_builds_with_option_on PROPERTIES FIXTURES_SETUP bench_exe)
foreach(bench_case output:bench_prints_two_throughput_numbers
                   tmpfile:bench_removes_temporary_file
                   seed:bench_uses_fixed_seed_for_data)
    string(REPLACE ":" ";" _parts ${bench_case})
    list(GET _parts 0 _mode)
    list(GET _parts 1 _name)
    add_test(NAME ${_name}
        COMMAND ${CMAKE_COMMAND} -DMODE=${_mode}
            -DBENCH_EXE=${CMAKE_BINARY_DIR}/bench_on_check/bench/entropy_bench
            -DWORK_DIR=${CMAKE_BINARY_DIR}/bench_run_${_mode}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_bench_run.cmake)
    set_tests_properties(${_name} PROPERTIES FIXTURES_REQUIRED bench_exe)
endforeach()
add_test(NAME readme_documents_bench
    COMMAND ${CMAKE_COMMAND} -DMODE=readme -DREADME=${PROJECT_SOURCE_DIR}/README.md
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_bench_run.cmake)

# ThreadSanitizer build (ENTROPY_SANITIZE=thread): stop at the first report in every test (and in the CLI
# processes they spawn). No suppression file exists; adding one needs a written justification here.
if(ENTROPY_SANITIZE STREQUAL "thread")
    get_directory_property(_entropy_all_tests TESTS)
    foreach(_t IN LISTS _entropy_all_tests)
        set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1 second_deadlock_stack=1")
    endforeach()
endif()
