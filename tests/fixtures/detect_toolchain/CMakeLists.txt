#----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
#----------------------------------------------------------------------------------------------

# Configure-only project for tests/run_detect_toolchain.sh: runs
# apiary_detect_toolchain() (and, asked, apiary_add_bindings()) against
# stand-in apiary and compiler executables, so what they decide can be checked
# without a real toolchain.

cmake_minimum_required(VERSION 3.20)
project(apiary_detect_toolchain_test LANGUAGES NONE)

include("${APIARY_HELPERS}")

# What ApiaryConfig.cmake records for an installed apiary.
set(APIARY_LLVM_VERSION_MAJOR 23)
if(FAKE_APIARY)
    add_executable(apiary::apiary IMPORTED)
    set_target_properties(apiary::apiary PROPERTIES IMPORTED_LOCATION "${FAKE_APIARY}")
endif()
# Only probed, never used to build: the project enables no language.
set(CMAKE_CXX_COMPILER "${FAKE_CXX}")

# DETECT_WITHOUT_STANDARD leaves the standard to CMAKE_CXX_STANDARD, or to the
# compiler's default.
if(DETECT_WITHOUT_STANDARD)
    apiary_detect_toolchain()
else()
    apiary_detect_toolchain(CXX_STANDARD 20)
endif()
message(STATUS "RESULT resource-dir=${APIARY_RESOURCE_DIR}")
message(STATUS "RESULT flags=${APIARY_SYSTEM_FLAGS}")

# One binding set, configured only: its command lands in the build files,
# where the test reads the -std it was given. ARGN adds to the call.
function(probe_bindings name)
    apiary_add_bindings(
        BINDING
        HEADERS           "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
        REGISTER_FUNCTION probe_register_${name}
        OUTPUT_DIR        "${CMAKE_CURRENT_BINARY_DIR}/gen"
        OUTPUT_NAME       ${name}
        OUT_BINDING       _tu
        ${ARGN}
    )
    add_custom_target(probe_${name} ALL DEPENDS ${_tu})
endfunction()

# A binding set that names no MODULE, which is refused.
if(ADD_BINDINGS_WITHOUT_MODULE)
    probe_bindings(probe)
endif()

# MAX_DEFS_PER_TU, which was removed, is refused with what to use instead.
if(ADD_BINDINGS_WITH_MAX_DEFS)
    probe_bindings(probe MODULE probe MAX_DEFS_PER_TU 8)
endif()

# Where the standard the headers are parsed in comes from.
if(BINDINGS_STANDARD)
    # A library that requires C++23 through a dependency of its link interface,
    # and one whose own CXX_STANDARD is 17.
    add_library(probe_std23 INTERFACE)
    target_compile_features(probe_std23 INTERFACE cxx_std_23)
    add_library(probe_lib INTERFACE)
    target_link_libraries(probe_lib INTERFACE probe_std23)
    add_library(probe_own17 INTERFACE)
    set_target_properties(probe_own17 PROPERTIES CXX_STANDARD 17)

    probe_bindings(std_from_dependency MODULE probe DEPENDS_TARGETS probe_lib)
    probe_bindings(std_highest MODULE probe DEPENDS_TARGETS probe_own17 probe_lib)
    probe_bindings(std_from_property MODULE probe DEPENDS_TARGETS probe_own17)
    probe_bindings(std_explicit MODULE probe DEPENDS_TARGETS probe_lib CXX_STANDARD 14)
    probe_bindings(std_from_cache MODULE probe)
endif()

# APIARY_STABLE_ABI on a free-threaded Python, as FindPython reports one.
if(STABLE_ABI_SOABI)
    set(APIARY_STABLE_ABI ON)
    set(Python_SOABI "${STABLE_ABI_SOABI}")
    set(Python_EXECUTABLE "/probe/python")
    _apiary_check_stable_abi(probe)
    message(STATUS "RESULT stable-abi accepted")
endif()
