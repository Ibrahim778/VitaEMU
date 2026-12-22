cmake_minimum_required(VERSION 3.24)
project(VitaEMU LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# mbedTLS: AES now; SHA, HMAC and bignum for the Cmep devices later.
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(mbedtls
    GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
    GIT_TAG v3.6.2
    GIT_SHALLOW TRUE)

# miniz: zlib streams inside SCE segments.
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INSTALL_PROJECT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(miniz
    GIT_REPOSITORY https://github.com/richgel999/miniz.git
    GIT_TAG 3.0.2
    GIT_SHALLOW TRUE)

FetchContent_MakeAvailable(mbedtls miniz)

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
    add_compile_options(-Wall -Wextra)
endif()

add_library(vitaemu_common STATIC
    src/common/io.cpp)
target_include_directories(vitaemu_common PUBLIC src)

add_library(vitaemu_crypto STATIC
    src/crypto/crypto.cpp)
target_link_libraries(vitaemu_crypto PUBLIC vitaemu_common PRIVATE mbedcrypto miniz)

add_library(vitaemu_firmware STATIC
    src/firmware/keys.cpp
    src/firmware/keys_page.cpp
    src/firmware/pup.cpp
    src/firmware/sce.cpp
    src/firmware/slb2.cpp
    src/firmware/slsk.cpp
    src/firmware/installer.cpp)
target_link_libraries(vitaemu_firmware PUBLIC vitaemu_common vitaemu_crypto)

add_library(vitaemu_storage STATIC
    src/storage/block_device.cpp
    src/storage/emmc_layout.cpp)
target_link_libraries(vitaemu_storage PUBLIC vitaemu_common)

add_library(vitaemu_console STATIC
    src/console/idstorage.cpp
    src/console/console.cpp)
target_link_libraries(vitaemu_console PUBLIC vitaemu_common vitaemu_crypto)

add_library(vitaemu_boot STATIC
    src/boot/loader_image.cpp
    src/boot/install.cpp)
target_link_libraries(vitaemu_boot PUBLIC vitaemu_firmware vitaemu_storage vitaemu_console)

add_executable(vitaemu-fw tools/vitaemu-fw/main.cpp)
target_link_libraries(vitaemu-fw PRIVATE vitaemu_boot)

enable_testing()
add_executable(vitaemu_tests tests/tests.cpp tests/tests_m2.cpp)
target_link_libraries(vitaemu_tests PRIVATE vitaemu_boot)

foreach(t
        bytes_bounds aes_cbc aes_ctr inflate_roundtrip
        keys_parse
        pup_names pup_truncated
        sce_roundtrip sce_no_matching_key
        slb2_parse slsk_roundtrip slsk_wrong_key
        unpack_failures unpack_join
        golden_365 golden_400
        aes_ecb hmac_sha256 random_seeded rsa_roundtrip
        keys_page_parse keys_page_errors keys_page_real
        blockdev_memory blockdev_file blockdev_overlay
        mbr_roundtrip mbr_rejects layout_basic
        idstorage_table smi_roundtrip idstorage_defaults
        console_create console_save_load console_install_version
        personalise_roundtrip loader_checks_pass loader_checks_fail slsk_limits loader_real_365
        slb2_replace unpack_memory_matches_disk install_synthetic install_errors install_is_safe
        stage0_synthetic stage0_365)
    add_test(NAME ${t} COMMAND vitaemu_tests ${t})
    set_tests_properties(${t} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()
