# Spike S5: Lua sandbox, raw C API vs sol2. See README.md and ADR 0004.
# Built only with ARCANE_BUILD_SPIKES=ON (see tools/spikes/CMakeLists.txt).
# Lua comes from the core dependencies; sol2 and Google Benchmark from the "spikes"
# vcpkg feature. Without them only the raw sandbox and its tests are built.

arcane_find_spike_dependencies()

# Project warning/sanitizer settings, if the root defines them.
function(s5_apply_project_flags target)
    if(TARGET arcane_warnings)
        target_link_libraries(${target} PRIVATE arcane_warnings)
    endif()
    if(TARGET arcane_sanitizers)
        target_link_libraries(${target} PRIVATE arcane_sanitizers)
    endif()
endfunction()

# The safety core both implementations share.
add_library(s5_guard STATIC lua_guard.cpp)
target_include_directories(s5_guard PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(s5_guard PUBLIC cxx_std_20)
target_link_libraries(s5_guard PUBLIC Arcane::Lua)
s5_apply_project_flags(s5_guard)

# One static library per implementation, so compile time and size can be measured
# separately (see README, "Compile time and size").
add_library(s5_raw STATIC raw_sandbox.cpp)
target_link_libraries(s5_raw PUBLIC s5_guard)
s5_apply_project_flags(s5_raw)

set(_s5_impls raw)
if(TARGET sol2::sol2)
    add_library(s5_sol STATIC sol_sandbox.cpp)
    target_link_libraries(s5_sol PUBLIC s5_guard sol2::sol2)
    # Argument type checks on: the safe configuration for untrusted scripts.
    target_compile_definitions(s5_sol PRIVATE SOL_ALL_SAFETIES_ON=1 SOL_PRINT_ERRORS=0)
    # sol2 is template-heavy: the object file can exceed the COFF section limit.
    if(MSVC)
        target_compile_options(s5_sol PRIVATE /bigobj)
    elseif(MINGW)
        target_compile_options(s5_sol PRIVATE -Wa,-mbig-obj)
    endif()
    s5_apply_project_flags(s5_sol)
    list(APPEND _s5_impls sol2)
else()
    message(STATUS "S5: sol2 not found, building the raw sandbox only")
endif()

# Links the sandboxes into an executable.
function(s5_link_sandboxes target)
    target_link_libraries(${target} PRIVATE s5_raw)
    if(TARGET s5_sol)
        target_link_libraries(${target} PRIVATE s5_sol)
        target_compile_definitions(${target} PRIVATE ARCANE_S5_HAVE_SOL2=1)
    endif()
    s5_apply_project_flags(${target})
endfunction()

# ---- hostile suite: one ctest per implementation and script ------------------------------
add_executable(s5_hostile hostile_test.cpp)
s5_link_sandboxes(s5_hostile)

file(GLOB _s5_scripts CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/hostile/*.lua")
set(_s5_victim "${CMAKE_CURRENT_SOURCE_DIR}/support/victim.lua")

# Dynamic triplets on Windows: the vcpkg DLLs (lua) must be findable when ctest runs.
if(WIN32 AND DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    set(_s5_env "PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}$<$<CONFIG:Debug>:/debug>/bin")
endif()

foreach(_impl IN LISTS _s5_impls)
    foreach(_script IN LISTS _s5_scripts)
        get_filename_component(_name "${_script}" NAME_WE)
        set(_test "s5.hostile.${_impl}.${_name}")
        add_test(NAME ${_test} COMMAND s5_hostile ${_impl} "${_script}" "${_s5_victim}")
        set_tests_properties(${_test} PROPERTIES TIMEOUT 60 LABELS "s5;hostile")
        if(_s5_env)
            set_tests_properties(${_test} PROPERTIES ENVIRONMENT_MODIFICATION "${_s5_env}")
        endif()
    endforeach()
endforeach()

# ---- benchmarks (run by hand, Release) --------------------------------------------------
if(TARGET benchmark::benchmark)
    add_executable(s5_bench bench_lua.cpp)
    s5_link_sandboxes(s5_bench)
    target_link_libraries(s5_bench PRIVATE benchmark::benchmark)
else()
    message(STATUS "S5: Google Benchmark not found, s5_bench not built")
endif()
