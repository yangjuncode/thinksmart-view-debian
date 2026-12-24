# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
project(thinksmart-tts LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(NEUTTS_SOURCE "" CACHE PATH "NeuTTS source checkout")
if(NOT NEUTTS_SOURCE)
    message(FATAL_ERROR "set -DNEUTTS_SOURCE=/path/to/neutts")
endif()
get_filename_component(NEUTTS_SOURCE "${NEUTTS_SOURCE}" ABSOLUTE)
if(NOT EXISTS "${NEUTTS_SOURCE}/runtime/CMakeLists.txt")
    message(FATAL_ERROR "NEUTTS_SOURCE has no runtime/CMakeLists.txt: ${NEUTTS_SOURCE}")
endif()

set(NEUTTS_REQUIRED_COMMIT "4041ce56190932e061ba9103e3175ddc9f29e868")
set(GGML_REQUIRED_COMMIT "d9fe7bff3d2bf4d077e25c654486d02c321734aa")
find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${NEUTTS_SOURCE}" rev-parse HEAD
    OUTPUT_VARIABLE NEUTTS_ACTUAL_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET RESULT_VARIABLE NEUTTS_GIT_RESULT)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${NEUTTS_SOURCE}" rev-parse HEAD:runtime/third_party/ggml
    OUTPUT_VARIABLE GGML_PINNED_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET RESULT_VARIABLE GGML_PIN_RESULT)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${NEUTTS_SOURCE}/runtime/third_party/ggml" rev-parse HEAD
    OUTPUT_VARIABLE GGML_ACTUAL_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET RESULT_VARIABLE GGML_GIT_RESULT)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${NEUTTS_SOURCE}" status --porcelain --untracked-files=no
    OUTPUT_VARIABLE NEUTTS_DIRTY OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET RESULT_VARIABLE NEUTTS_STATUS_RESULT)
if(NEUTTS_GIT_RESULT OR GGML_PIN_RESULT OR GGML_GIT_RESULT OR NEUTTS_STATUS_RESULT)
    message(FATAL_ERROR "NEUTTS_SOURCE must be a git checkout with the ggml submodule checked out")
endif()
if(NOT NEUTTS_ACTUAL_COMMIT STREQUAL NEUTTS_REQUIRED_COMMIT)
    message(FATAL_ERROR "NeuTTS commit ${NEUTTS_ACTUAL_COMMIT}, need ${NEUTTS_REQUIRED_COMMIT}")
endif()
if(NOT GGML_PINNED_COMMIT STREQUAL GGML_REQUIRED_COMMIT OR NOT GGML_ACTUAL_COMMIT STREQUAL GGML_REQUIRED_COMMIT)
    message(FATAL_ERROR "ggml commit pinned=${GGML_PINNED_COMMIT} checkout=${GGML_ACTUAL_COMMIT}, need ${GGML_REQUIRED_COMMIT}")
endif()
if(NEUTTS_DIRTY)
    message(FATAL_ERROR "NeuTTS source has tracked modifications; reproducible builds need a clean checkout")
endif()

if(CMAKE_CROSSCOMPILING)
    if(NOT NORMALISER_ICU_PREFIX)
        message(FATAL_ERROR "cross builds need -DNORMALISER_ICU_PREFIX=<ICU 78.3 prefix from runtime/src/runtime/text/icu/build_icu.sh>")
    endif()
    if(NOT EXISTS "${NORMALISER_ICU_PREFIX}/BUILD.txt")
        message(FATAL_ERROR "NORMALISER_ICU_PREFIX has no BUILD.txt: ${NORMALISER_ICU_PREFIX}")
    endif()
    file(STRINGS "${NORMALISER_ICU_PREFIX}/BUILD.txt" ICU_BUILD_LINE LIMIT_COUNT 1)
    if(NOT ICU_BUILD_LINE MATCHES "^ICU 78\\.3")
        message(FATAL_ERROR "NORMALISER_ICU_PREFIX is not ICU 78.3: ${ICU_BUILD_LINE}")
    endif()
endif()

set(NEUTTS_SHARED ON CACHE BOOL "Build libneutts as a shared library" FORCE)
set(NEUTTS_CLI OFF CACHE BOOL "Do not build the upstream CLI" FORCE)
set(NEUTTS_TESTS OFF CACHE BOOL "Do not build upstream tests" FORCE)
set(NEUTTS_TELEMETRY_DEFAULT "-1" CACHE STRING "Build without telemetry reporting" FORCE)
set(GGML_NATIVE OFF CACHE BOOL "Never optimize ggml for the build machine" FORCE)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(GGML_CPU_ARM_ARCH "armv8-a" CACHE STRING "ARMv8-A baseline for ThinkSmart View" FORCE)
endif()

add_subdirectory("${NEUTTS_SOURCE}/runtime" "${CMAKE_BINARY_DIR}/neutts-runtime")

set_target_properties(neutts PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

add_executable(thinksmart-tts-smoke smoke.cpp)
target_link_libraries(thinksmart-tts-smoke PRIVATE neutts)
set_target_properties(thinksmart-tts-smoke PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    BUILD_RPATH_USE_ORIGIN ON)

option(TTS_DEMO "Build the GTK4 TTS demo" OFF)
option(TTS_SERVICE "Build the service, client and tests" OFF)
if(TTS_SERVICE OR TTS_DEMO)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(TTS_COMMON REQUIRED IMPORTED_TARGET json-c glib-2.0)
    pkg_check_modules(TTS_PW REQUIRED IMPORTED_TARGET libpipewire-0.3)

    set(TTS_PROTOCOL_SOURCES protocol.cpp pcm_format.cpp text_split.cpp)

    add_executable(thinksmart-ttsd server.cpp engine.cpp playback.cpp ${TTS_PROTOCOL_SOURCES})
    target_link_libraries(thinksmart-ttsd PRIVATE neutts PkgConfig::TTS_COMMON PkgConfig::TTS_PW)
    set_target_properties(thinksmart-ttsd PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        BUILD_RPATH_USE_ORIGIN ON)

    add_executable(thinksmart-ttsctl ttsctl.cpp client.cpp ${TTS_PROTOCOL_SOURCES})
    target_link_libraries(thinksmart-ttsctl PRIVATE PkgConfig::TTS_COMMON)
    set_target_properties(thinksmart-ttsctl PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        BUILD_RPATH_USE_ORIGIN ON)

    if(TTS_DEMO)
        pkg_check_modules(TTS_GTK REQUIRED IMPORTED_TARGET gtk4)
        add_executable(thinksmart-tts-demo gui.cpp client.cpp ${TTS_PROTOCOL_SOURCES})
        target_link_libraries(thinksmart-tts-demo PRIVATE PkgConfig::TTS_COMMON PkgConfig::TTS_GTK)
        set_target_properties(thinksmart-tts-demo PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
            BUILD_RPATH_USE_ORIGIN ON)
    endif()

    add_executable(thinksmart-tts-test tests/test_utils.cpp client.cpp ${TTS_PROTOCOL_SOURCES})
    target_link_libraries(thinksmart-tts-test PRIVATE PkgConfig::TTS_COMMON)
    set_target_properties(thinksmart-tts-test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        BUILD_RPATH_USE_ORIGIN ON)
endif()

if(NOT EXISTS "${CMAKE_BINARY_DIR}/neutts-data/zh_g2p.bin")
    message(FATAL_ERROR "neutts-data/zh_g2p.bin was not generated")
endif()
