# Read by ctest before it runs anything: asks the test program which tests it has.
# TESTS is the program, DIGESTS a directory for what the tests leave for each other.
cmake_minimum_required(VERSION 3.24)

if(NOT EXISTS "${TESTS}")
    add_test(vitaemu_tests_NOT_BUILT vitaemu_tests_NOT_BUILT)  # which fails
    return()
endif()
execute_process(COMMAND "${TESTS}" --list
                OUTPUT_VARIABLE names OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
string(REGEX REPLACE "\r?\n" ";" names "${names}")

# These run the real firmware slowly, or more than once.
set(slow
    console_sleeps_between_runs
    kernel_finds_adapter
    kernel_finds_hub
    kernel_finds_realtek
    kernel_finds_realtek_hub
    kernel_memory_card_authenticates
    kernel_passes_over_adapter
    kernel_refuses_memory_stick
    kernel_second_boot
    kernel_shows_logo
    kernel_starts
    kernel_starts_silent
    kernel_takes_sd_card
    kernel_uses_adapter
    kit_text_real_365
    run_command_real_to_a9
    skbl_fresh
    skbl_repeatable
    skbl_slice_1
    skbl_slice_16
    skbl_slice_4096
    skbl_syscon_model)

# Each of these boots once and leaves a digest of its run; skbl_same_run compares them.
set(leave_digests kernel_starts skbl_fresh skbl_repeatable skbl_slice_1 skbl_slice_16 skbl_slice_4096)

foreach(name IN LISTS names)
    set(timeout 300)
    if(name IN_LIST slow)
        set(timeout 1800)
    endif()
    set(properties TIMEOUT ${timeout} SKIP_RETURN_CODE 77)
    if(name IN_LIST leave_digests)
        list(APPEND properties FIXTURES_SETUP digests ENVIRONMENT "VITAEMU_DIGEST_DIR=${DIGESTS}")
    elseif(name STREQUAL "skbl_same_run")
        list(APPEND properties FIXTURES_REQUIRED digests ENVIRONMENT "VITAEMU_DIGEST_DIR=${DIGESTS}")
    endif()
    add_test(${name} "${TESTS}" ${name})
    set_tests_properties(${name} PROPERTIES ${properties})
endforeach()
