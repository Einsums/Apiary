#----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
#----------------------------------------------------------------------------------------------

# The runtime suite's extension: every binding fixture in one package.
#
# Built against an installed Apiary the way a consumer builds one (see
# run_runtime.sh): one apiary_add_bindings per fixture header, all into the
# module apiary_runtime, assembled by apiary_aggregate_extension into
# apiary_runtime._core, with the stubs merged into the package by the same
# aggregator. The fixtures only declare most of what they bind; impl/ defines
# it, so the module links and every binding can be called.
#
# Every fixture shares the namespace einsums::fixture and the module's top
# level, so a C++ or Python name may appear in one fixture only: two classes of
# one name in one extension share a type_info, and two functions of one Python
# name become one overload set. check_unique_names.py holds the fixtures to it.

cmake_minimum_required(VERSION 3.20)
project(apiary_runtime LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Apiary REQUIRED COMPONENTS tool)
apiary_find_backend()
apiary_detect_toolchain(CXX_STANDARD 20)

set(_fixtures_dir "${CMAKE_CURRENT_SOURCE_DIR}/../fixtures")
set(_gen "${CMAKE_CURRENT_BINARY_DIR}/gen")
set(_pkg "${CMAKE_CURRENT_BINARY_DIR}/apiary_runtime")

# Every fixture but std_types.hpp, which declares its own std:: stand-ins, in
# the order they register. opaque comes first: it makes std::vector<int>
# opaque for the whole extension, so braced_defaults' default {1, 2, 3} for one
# is an IntVector, which has to be registered before that default is.
set(APIARY_RUNTIME_FIXTURES
    opaque
    braced_defaults
    copy_move
    cross_module
    default_args
    deprecation
    docstrings
    dtype_dispatcher
    enum_nttp
    enums
    exceptions
    fast_dispatch
    flag_enums
    free_functions
    inheritance
    inline_namespace
    member_template
    namespace_module
    nested_classes
    nested_enums
    operators
    overloads
    pickling
    protocols
    python_keywords
    qualifiers
    repr
    rest_shapes
    signatures
    signatures_modern
    simple_class
    static_members
    templated_class
    templated_function_bools
    trampolines
    variadic_pack
)

# The fixture headers, one per line, for run_runtime.sh's checks.
list(TRANSFORM APIARY_RUNTIME_FIXTURES PREPEND "${_fixtures_dir}/" OUTPUT_VARIABLE _fixture_paths)
list(TRANSFORM _fixture_paths APPEND ".hpp")
list(JOIN _fixture_paths "\n" _fixture_lines)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/fixtures.txt" "${_fixture_lines}\n")

add_library(apiary_runtime_fixtures INTERFACE)
target_include_directories(apiary_runtime_fixtures INTERFACE "${_fixtures_dir}")
target_link_libraries(apiary_runtime_fixtures INTERFACE apiary::annotations)

set(_tus "")
set(_stubs "")
set(_impls "")
foreach(_fixture IN LISTS APIARY_RUNTIME_FIXTURES)
    apiary_add_bindings(
        BINDING
        MODULE            apiary_runtime
        HEADERS           "${_fixtures_dir}/${_fixture}.hpp"
        SOURCE_INCLUDES   ${_fixture}.hpp
        REGISTER_FUNCTION apiary_runtime_register_${_fixture}
        DEPENDS_TARGETS   apiary_runtime_fixtures
        OUTPUT_DIR        "${_gen}"
        OUTPUT_NAME       ${_fixture}
        NO_FORMAT
        OUT_BINDING _tu  OUT_STUB _stub
    )
    list(APPEND _tus ${_tu})
    list(APPEND _stubs ${_stub})
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/impl/${_fixture}.cpp")
        list(APPEND _impls "${CMAKE_CURRENT_SOURCE_DIR}/impl/${_fixture}.cpp")
    endif()
endforeach()

apiary_aggregate_extension(
    NAME apiary_runtime_ext
    MAIN     "${CMAKE_CURRENT_SOURCE_DIR}/src/module.cpp"
    BINDINGS ${_tus}
    MODULES  ${APIARY_RUNTIME_FIXTURES}
    REGISTER_PREFIX apiary_runtime_register_
    MODULES_HEADER      "${_gen}/include/apiary_runtime/Modules.hpp"
    MODULES_INCLUDE_DIR "${_gen}/include"
    STUBS ${_stubs}  STUBS_TARGET apiary_runtime_stubs
    FRAG_DIR "${_gen}"  PKG_DIR "${_pkg}"
    PY_HELPERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/python/apiary_runtime"
)

target_sources(apiary_runtime_ext PRIVATE ${_impls})
target_link_libraries(apiary_runtime_ext PRIVATE apiary_runtime_fixtures)
set_target_properties(apiary_runtime_ext PROPERTIES
    OUTPUT_NAME _core
    LIBRARY_OUTPUT_DIRECTORY "${_pkg}"
)

add_custom_target(apiary_runtime_python ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/python/apiary_runtime" "${_pkg}"
    COMMENT "apiary_runtime: staging the Python package into ${_pkg}"
)
add_dependencies(apiary_runtime_python apiary_runtime_ext)
