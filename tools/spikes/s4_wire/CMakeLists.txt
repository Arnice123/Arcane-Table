# Spike S4: wire format, Protobuf vs FlatBuffers. See ADR 0005.
# Built only with ARCANE_BUILD_SPIKES=ON (see tools/spikes/CMakeLists.txt).
# Protobuf, FlatBuffers and Google Benchmark come from the "spikes" vcpkg feature.
#
# Written so you can build it up step by step: each part below is only added once its
# files exist. After creating a new file, re-run the configure step (cmake --preset ...)
# so CMake sees it.
#
#   schema/delta.proto, schema/delta.fbs                -> generated code     (W1)
#   payloads.cpp, proto_codec.cpp, flatbuffers_codec.cpp -> s4_codecs library
#   roundtrip_test.cpp                                   -> s4_roundtrip test (W2, W3)
#   bench_wire.cpp                                       -> s4_bench          (W4)
#   schema/compat/compat_v{1,2}.{proto,fbs}, compat_test.cpp -> s4_compat test (W5)
#   fuzz_wire.cpp (Clang + ARCANE_ENABLE_FUZZING only)   -> s4_fuzz           (W6)

arcane_find_spike_dependencies()

if(NOT TARGET protobuf::libprotobuf OR NOT TARGET flatbuffers::flatbuffers)
    message(STATUS "S4: Protobuf or FlatBuffers not found, skipping (use a *-spikes preset)")
    return()
endif()

set(S4_SCHEMA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/schema")
set(S4_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/gen")  # all generated code goes here
file(MAKE_DIRECTORY "${S4_GEN_DIR}")

# Project warning/sanitizer settings, for OUR code only. Generated code never gets them:
# protoc's output triggers warnings on MSVC, and /WX would turn them into errors.
function(s4_apply_project_flags target)
    if(TARGET arcane_warnings)
        target_link_libraries(${target} PRIVATE arcane_warnings)
    endif()
    if(TARGET arcane_sanitizers)
        target_link_libraries(${target} PRIVATE arcane_sanitizers)
    endif()
endfunction()

# ---- the code generators -----------------------------------------------------------------

# flatc: vcpkg builds it for the host triplet. Use the CMake target if the package
# exports one, otherwise look in vcpkg's tools folder.
if(TARGET flatbuffers::flatc)
    set(S4_FLATC "$<TARGET_FILE:flatbuffers::flatc>")
    set(S4_FLATC_DEPENDS flatbuffers::flatc)
else()
    find_program(S4_FLATC_EXE flatc
        HINTS
            "${VCPKG_INSTALLED_DIR}/${VCPKG_HOST_TRIPLET}/tools/flatbuffers"
            "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/tools/flatbuffers"
        REQUIRED)
    set(S4_FLATC "${S4_FLATC_EXE}")
    set(S4_FLATC_DEPENDS "${S4_FLATC_EXE}")
endif()

# s4_protobuf_library(<target> <schema.proto> <import dir>)
# A static library holding the code protoc generates (<name>.pb.h / <name>.pb.cc).
function(s4_protobuf_library target proto import_dir)
    add_library(${target} STATIC)
    protobuf_generate(
        TARGET ${target}
        LANGUAGE cpp
        PROTOS "${proto}"
        IMPORT_DIRS "${import_dir}"
        PROTOC_OUT_DIR "${S4_GEN_DIR}")
    # SYSTEM: warnings inside generated headers are not ours, even when our code includes them.
    target_include_directories(${target} SYSTEM PUBLIC "${S4_GEN_DIR}")
    target_link_libraries(${target} PUBLIC protobuf::libprotobuf)
    target_compile_features(${target} PUBLIC cxx_std_20)
endfunction()

# s4_flatbuffers_library(<target> <schema.fbs>)
# An INTERFACE library for the header flatc generates (<name>_generated.h).
# Linking it makes sure the header is generated before anything that includes it compiles.
function(s4_flatbuffers_library target fbs)
    get_filename_component(_name "${fbs}" NAME_WE)
    set(_header "${S4_GEN_DIR}/${_name}_generated.h")
    add_custom_command(
        OUTPUT "${_header}"
        COMMAND ${S4_FLATC} --cpp -o "${S4_GEN_DIR}" "${fbs}"
        DEPENDS "${fbs}" ${S4_FLATC_DEPENDS}
        COMMENT "flatc: generating ${_name}_generated.h"
        VERBATIM)
    add_custom_target(${target}_generate ALL DEPENDS "${_header}")  # ALL: generated even before any code uses it (W1)
    add_library(${target} INTERFACE)
    add_dependencies(${target} ${target}_generate)
    target_include_directories(${target} SYSTEM INTERFACE "${S4_GEN_DIR}")
    target_link_libraries(${target} INTERFACE flatbuffers::flatbuffers)
endfunction()

# ---- W1: the main schema ---------------------------------------------------------------------

if(NOT EXISTS "${S4_SCHEMA_DIR}/delta.proto" OR NOT EXISTS "${S4_SCHEMA_DIR}/delta.fbs")
    message(STATUS "S4: write schema/delta.proto and schema/delta.fbs, then re-run configure")
    return()
endif()

s4_protobuf_library(s4_delta_proto "${S4_SCHEMA_DIR}/delta.proto" "${S4_SCHEMA_DIR}")
s4_flatbuffers_library(s4_delta_fbs "${S4_SCHEMA_DIR}/delta.fbs")

# Windows: the Protobuf and Abseil DLLs must be findable when ctest runs a test.
# (FlatBuffers is a static library in vcpkg, so it needs nothing.)
function(s4_add_test name exe)
    add_test(NAME ${name} COMMAND ${exe})
    set_tests_properties(${name} PROPERTIES LABELS "s4" TIMEOUT 120)
    if(WIN32 AND DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
        set_tests_properties(${name} PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}$<$<CONFIG:Debug>:/debug>/bin")
    endif()
endfunction()

# ---- the codecs (your code) ------------------------------------------------------------------

set(_s4_codec_sources payloads.cpp proto_codec.cpp flatbuffers_codec.cpp)
set(_s4_have_codecs ON)
foreach(_src IN LISTS _s4_codec_sources)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_src}")
        set(_s4_have_codecs OFF)
    endif()
endforeach()

if(NOT _s4_have_codecs)
    message(STATUS "S4: codecs not built yet (need ${_s4_codec_sources})")
    return()
endif()

add_library(s4_codecs STATIC ${_s4_codec_sources})
target_include_directories(s4_codecs PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(s4_codecs PUBLIC s4_delta_proto s4_delta_fbs)
s4_apply_project_flags(s4_codecs)

# ---- W2, W3: round-trip tests -------------------------------------------------------------
# One add_test for the whole executable, not catch_discover_tests: discovery runs the
# program during the build, when the Protobuf DLLs aren't on PATH yet (Windows).

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/roundtrip_test.cpp")
    add_executable(s4_roundtrip roundtrip_test.cpp)
    target_link_libraries(s4_roundtrip PRIVATE s4_codecs Catch2::Catch2WithMain)
    s4_apply_project_flags(s4_roundtrip)
    s4_add_test(s4.roundtrip s4_roundtrip)
endif()

# ---- W4: benchmark (run by hand, Release) -----------------------------------------------------

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bench_wire.cpp" AND TARGET benchmark::benchmark)
    add_executable(s4_bench bench_wire.cpp)
    target_link_libraries(s4_bench PRIVATE s4_codecs benchmark::benchmark)
    s4_apply_project_flags(s4_bench)
endif()

# ---- W5: compatibility tests (v1 and v2 of a small schema) ------------------------------------
# v1 and v2 must have different FILE names and different packages/namespaces: both are
# linked into one program, and Protobuf refuses two files with the same name.

set(S4_COMPAT_DIR "${S4_SCHEMA_DIR}/compat")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/compat_test.cpp"
   AND EXISTS "${S4_COMPAT_DIR}/compat_v1.proto" AND EXISTS "${S4_COMPAT_DIR}/compat_v2.proto"
   AND EXISTS "${S4_COMPAT_DIR}/compat_v1.fbs" AND EXISTS "${S4_COMPAT_DIR}/compat_v2.fbs")
    s4_protobuf_library(s4_compat_v1_proto "${S4_COMPAT_DIR}/compat_v1.proto" "${S4_COMPAT_DIR}")
    s4_protobuf_library(s4_compat_v2_proto "${S4_COMPAT_DIR}/compat_v2.proto" "${S4_COMPAT_DIR}")
    s4_flatbuffers_library(s4_compat_v1_fbs "${S4_COMPAT_DIR}/compat_v1.fbs")
    s4_flatbuffers_library(s4_compat_v2_fbs "${S4_COMPAT_DIR}/compat_v2.fbs")

    add_executable(s4_compat compat_test.cpp)
    target_link_libraries(s4_compat PRIVATE
        s4_compat_v1_proto s4_compat_v2_proto s4_compat_v1_fbs s4_compat_v2_fbs
        Catch2::Catch2WithMain)
    s4_apply_project_flags(s4_compat)
    s4_add_test(s4.compat s4_compat)
endif()

# ---- W6: fuzz target (Clang + libFuzzer only: the dev-fuzz preset, in practice Linux/WSL) ---

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fuzz_wire.cpp" AND ARCANE_ENABLE_FUZZING
   AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_executable(s4_fuzz fuzz_wire.cpp)
    target_link_libraries(s4_fuzz PRIVATE s4_codecs)
    target_compile_options(s4_fuzz PRIVATE -fsanitize=fuzzer)
    target_link_options(s4_fuzz PRIVATE -fsanitize=fuzzer)
    s4_apply_project_flags(s4_fuzz)
endif()