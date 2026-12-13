#----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
#----------------------------------------------------------------------------------------------

# ApiaryHelpers — CMake helper functions for projects that consume Apiary.
#
# Included automatically by ApiaryConfig.cmake (find_package(Apiary)) and by
# Apiary's own CMakeLists when used via add_subdirectory, so the same
# functions are available in both modes.
#
# P1 surface:
#   apiary_detect_toolchain([CXX_STANDARD <n>])
#       Probe the build compiler (in C++<n>, else CMAKE_CXX_STANDARD, else the
#       compiler's default) for the system/stdlib header search paths
#       libtooling needs to parse real C++ (resource-dir, conda isystem,
#       C++ standard-library dirs), caching the result in APIARY_* variables.
#
# Later phases add apiary_collect_usage_requirements(), apiary_add_bindings()
# and apiary_aggregate_extension().

include_guard(GLOBAL)

# Directory holding this file, so the codegen custom commands can locate the
# ApiaryRun.cmake stderr-filter wrapper in both add_subdirectory and
# find_package(Apiary) modes.
#
# CACHE INTERNAL, not a plain set: consumers call apiary_add_bindings() from a
# different directory scope than the one that included this file (Einsums does
# so from root scope), and a directory-scoped variable is empty there - which
# silently produces "-P /ApiaryRun.cmake". Must be captured at include time;
# CMAKE_CURRENT_LIST_DIR inside a function resolves to the *caller's* file.
set(APIARY_HELPERS_DIR "${CMAKE_CURRENT_LIST_DIR}" CACHE INTERNAL
    "Directory containing ApiaryHelpers.cmake and ApiaryRun.cmake")

# The optional apiary_add_bindings keywords this copy of the helpers accepts, so a consumer that
# allows a range of apiary versions can pass one only where it exists. A global property, because
# the helpers may be included from apiary's own directory (add_subdirectory), where a variable would
# not reach the consumer, and a cache entry would outlive a downgrade to helpers that lack it:
#   get_property(_features GLOBAL PROPERTY APIARY_ADD_BINDINGS_FEATURES)
#   if("NO_FORMAT" IN_LIST _features)
set_property(GLOBAL PROPERTY APIARY_ADD_BINDINGS_FEATURES NO_FORMAT)

# The binding-library choice (APIARY_BACKEND, APIARY_STABLE_ABI), finding it
# (apiary_find_backend) and creating modules with it. A file of its own because
# it ships with the annotations, for consumers that have no tool.
include("${CMAKE_CURRENT_LIST_DIR}/ApiaryBackend.cmake")

# Find the include paths libtooling needs and cache them as:
#   APIARY_RESOURCE_DIR        - clang -resource-dir (builtin headers): apiary's
#                                own, else a borrowed Clang's (with a warning
#                                when its major differs from apiary's libclang)
#   APIARY_EXTRA_ISYSTEM       - include dirs named in CMAKE_CXX_FLAGS (a conda
#                                compiler's environment include dir, say)
#   APIARY_CXX_INCLUDE_DIRS    - the compiler's C++ stdlib search dirs
#
# Without these even ``#include <string>`` fails when the build compiler is
# gcc (libstdc++) rather than the clang that backs the apiary binary.
function(apiary_detect_toolchain)
    cmake_parse_arguments(_A "" "CXX_STANDARD" "" ${ARGN})
    if(NOT _A_CXX_STANDARD)
        set(_A_CXX_STANDARD "${CMAKE_CXX_STANDARD}")
    endif()

    # The resource directory carries Clang's builtin headers (stddef.h,
    # stdarg.h, the intrinsics), and they must be the ones for apiary's own
    # libclang: the intrinsics headers call compiler builtins by name, and
    # another major's can name one this libclang does not have.
    #
    # So ask apiary first. An installed apiary reports the directory it uses;
    # an in-tree one is not built yet, so take the LLVM it is built against.
    set(_resource_dir "")
    set(_apiary_exe "")
    if(TARGET apiary::apiary)
        get_target_property(_apiary_alias apiary::apiary ALIASED_TARGET)
        if(NOT _apiary_alias)
            get_target_property(_apiary_exe apiary::apiary LOCATION)
        endif()
    endif()
    if(_apiary_exe AND EXISTS "${_apiary_exe}")
        execute_process(
            COMMAND "${_apiary_exe}" --print-resource-dir
            OUTPUT_VARIABLE _apiary_resource_dir
            RESULT_VARIABLE _apiary_rc
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        if(_apiary_rc EQUAL 0)
            set(_resource_dir "${_apiary_resource_dir}")
        endif()
    elseif(APIARY_LLVM_RESOURCE_DIR AND EXISTS "${APIARY_LLVM_RESOURCE_DIR}/include/stddef.h")
        set(_resource_dir "${APIARY_LLVM_RESOURCE_DIR}")
    endif()

    # Otherwise borrow a Clang's: the project compiler if it is Clang, else a
    # conda clang++. Windows conda envs put executables under Library/bin, not
    # bin/, and carry the .exe suffix; check both layouts before giving up.
    if(NOT _resource_dir)
        set(_clang "")
        if(CMAKE_CXX_COMPILER MATCHES "clang")
            set(_clang "${CMAKE_CXX_COMPILER}")
        elseif(DEFINED ENV{CONDA_PREFIX})
            foreach(_cand "bin/clang++" "Library/bin/clang++.exe" "Library/bin/clang-cl.exe")
                if(NOT _clang AND EXISTS "$ENV{CONDA_PREFIX}/${_cand}")
                    set(_clang "$ENV{CONDA_PREFIX}/${_cand}")
                endif()
            endforeach()
        endif()
        if(_clang)
            execute_process(
                COMMAND "${_clang}" -print-resource-dir
                OUTPUT_VARIABLE _resource_dir
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET
            )
        endif()
        # The directory is named for its Clang's major (lib/clang/21, or
        # 17.0.0 on older releases).
        get_filename_component(_borrowed_major "${_resource_dir}" NAME)
        string(REGEX MATCH "^[0-9]+" _borrowed_major "${_borrowed_major}")
        if(_resource_dir AND APIARY_LLVM_VERSION_MAJOR AND _borrowed_major
           AND NOT _borrowed_major STREQUAL APIARY_LLVM_VERSION_MAJOR)
            message(WARNING "apiary: no Clang ${APIARY_LLVM_VERSION_MAJOR} builtin headers were found for "
                "apiary's libclang, so it borrows Clang ${_borrowed_major}'s from ${_clang}. Headers from "
                "another major can fail to parse: the intrinsics call builtins only their own Clang has. "
                "Install clang-${APIARY_LLVM_VERSION_MAJOR} beside apiary (conda-forge: "
                "clang-${APIARY_LLVM_VERSION_MAJOR}) to use matching ones.")
        elseif(NOT _resource_dir)
            message(WARNING "apiary: no Clang builtin headers (stddef.h, the intrinsics) were found for "
                "apiary's libclang, so any header that reaches one will fail to parse. Install "
                "clang-${APIARY_LLVM_VERSION_MAJOR} beside apiary (conda-forge: "
                "clang-${APIARY_LLVM_VERSION_MAJOR}).")
        endif()
    endif()

    # Include directories the project compiles with but declares on no target,
    # in the order it names them: those in CMAKE_CXX_FLAGS. A conda compiler's
    # activation puts its environment's include dir there (-isystem
    # $PREFIX/include), which is where a project's conda dependencies are.
    # Taken from the flags rather than from $CONDA_PREFIX, which names the
    # environment active in the shell that runs CMake: not necessarily the
    # project's.
    set(_extra_isystem "")
    separate_arguments(_project_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
    set(_next_is_dir FALSE)
    foreach(_flag IN LISTS _project_flags)
        if(_next_is_dir)
            list(APPEND _extra_isystem "${_flag}")
            set(_next_is_dir FALSE)
        elseif(_flag STREQUAL "-isystem" OR _flag STREQUAL "-I")
            set(_next_is_dir TRUE)
        elseif(_flag MATCHES "^-isystem(.+)$" OR _flag MATCHES "^-I(.+)$")
            list(APPEND _extra_isystem "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _extra_isystem)

    # The resource-dir does NOT carry the C++ standard library. Ask the real
    # project compiler for its ``#include <...>`` search list and forward the
    # relevant dirs as -isystem.
    #
    # Linux (gcc/icpx): forward ONLY the C++ library dirs (.../c++/...) — never
    # gcc's builtin dir (.../lib/gcc/.../include), whose intrinsics reference
    # gcc-only __builtin_ia32_* that Clang lacks.
    #
    # macOS: forward the WHOLE probed list (and rely on it instead of
    # -isysroot): the conda libc++ is newer than the SDK's, and mixing both
    # via -isysroot yields a dual-libc++ include_next collision.
    #
    # Windows (clang-cl): forward the WHOLE probed list for the same reason as
    # macOS - the MSVC STL lives in paths that carry no ``/c++`` segment, so the
    # Linux filter below would discard everything.
    set(_cxx_dirs "")
    # Both the null input and the driver's flag spelling are platform-specific.
    # MSVC-style drivers take /std: and /TP, and the null device is NUL. Note
    # this is execute_process, not a shell, so there is no MSYS path rescue.
    if(WIN32)
        set(_null_device "NUL")
    else()
        set(_null_device "/dev/null")
    endif()
    if(MSVC)
        # clang-cl is still clang underneath, so it emits the same GCC-style
        # search-list banner parsed below; only the driver syntax differs. Real
        # cl.exe never emits it, so the probe simply comes back empty and falls
        # through to the warning.
        set(_probe_flags "/EP" "/TP" "-v")
        if(_A_CXX_STANDARD)
            list(PREPEND _probe_flags "/std:c++${_A_CXX_STANDARD}")
        endif()
    else()
        set(_probe_flags "-E" "-x" "c++" "-v")
        if(_A_CXX_STANDARD)
            list(PREPEND _probe_flags "-std=c++${_A_CXX_STANDARD}")
        endif()
    endif()
    # The SDK the project builds against, not the compiler's default. They
    # differ whenever a project pins one (conda-forge does, through
    # CONDA_BUILD_SYSROOT), and a newer SDK's headers need a newer Clang.
    if(APPLE AND CMAKE_OSX_SYSROOT AND IS_DIRECTORY "${CMAKE_OSX_SYSROOT}")
        list(APPEND _probe_flags "-isysroot" "${CMAKE_OSX_SYSROOT}")
    endif()
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" ${_probe_flags} "${_null_device}"
        OUTPUT_QUIET
        ERROR_VARIABLE _verbose
        RESULT_VARIABLE _rc
    )
    if(_rc EQUAL 0 AND _verbose)
        string(REGEX REPLACE "\r?\n" ";" _lines "${_verbose}")
        set(_in_search FALSE)
        foreach(_line IN LISTS _lines)
            if(_line MATCHES "#include <\\.\\.\\.> search starts here:")
                set(_in_search TRUE)
            elseif(_line MATCHES "End of search list\\.")
                set(_in_search FALSE)
            elseif(_in_search)
                string(STRIP "${_line}" _dir)
                if(_dir MATCHES " \\(framework directory\\)$")
                    continue()
                endif()
                if(NOT _dir OR NOT EXISTS "${_dir}")
                    continue()
                endif()
                if(APPLE OR MSVC)
                    # The compiler's own builtin headers (lib/clang/<major>/
                    # include) sit in this list ahead of the SDK's, whose
                    # headers #include_next past them, so the order has to
                    # hold. But they can be another major's than apiary's
                    # libclang: put apiary's in their place.
                    if(_resource_dir AND _dir MATCHES "[/\\\\]lib[/\\\\]clang[/\\\\][0-9][^/\\\\]*[/\\\\]include$")
                        set(_dir "${_resource_dir}/include")
                    endif()
                    list(APPEND _cxx_dirs "${_dir}")
                elseif(_dir MATCHES "/c\\+\\+")
                    list(APPEND _cxx_dirs "${_dir}")
                endif()
            endif()
        endforeach()
    endif()

    set(APIARY_RESOURCE_DIR     "${_resource_dir}"  CACHE INTERNAL "Clang -resource-dir for apiary codegen")
    set(APIARY_EXTRA_ISYSTEM    "${_extra_isystem}" CACHE INTERNAL "Extra -isystem dirs for apiary codegen")
    set(APIARY_CXX_INCLUDE_DIRS "${_cxx_dirs}"      CACHE INTERNAL "C++ stdlib include dirs for apiary codegen")

    message(STATUS "apiary: resource-dir: ${APIARY_RESOURCE_DIR}")
    if(APIARY_EXTRA_ISYSTEM)
        message(STATUS "apiary: extra -isystem: ${APIARY_EXTRA_ISYSTEM}")
    endif()
    if(APIARY_CXX_INCLUDE_DIRS)
        message(STATUS "apiary: C++ include dirs: ${APIARY_CXX_INCLUDE_DIRS}")
    else()
        message(WARNING "apiary: could not probe ${CMAKE_CXX_COMPILER} for C++ "
            "stdlib include dirs — codegen may fail to find <complex> etc.")
    endif()

    # Assemble the ready-to-use system flag list consumers pass after ``--``.
    set(_flags "")
    if(APIARY_RESOURCE_DIR)
        list(APPEND _flags "-resource-dir" "${APIARY_RESOURCE_DIR}")
    endif()
    foreach(_d IN LISTS APIARY_EXTRA_ISYSTEM)
        list(APPEND _flags "-isystem" "${_d}")
    endforeach()
    foreach(_d IN LISTS APIARY_CXX_INCLUDE_DIRS)
        list(APPEND _flags "-isystem" "${_d}")
    endforeach()
    set(APIARY_SYSTEM_FLAGS "${_flags}" CACHE INTERNAL "Assembled -resource-dir/-isystem flags for apiary")
endfunction()

# Recursively collect BUILD_INTERFACE include directories AND
# INTERFACE_COMPILE_DEFINITIONS reachable from <target> via
# INTERFACE_LINK_LIBRARIES. CMake has no built-in for this; the walk is
# reliable since usage requirements are set explicitly via
# target_link_libraries / target_include_directories.
#
#   apiary_collect_usage_requirements(<target> INCLUDES_OUT <v> DEFINES_OUT <v>)
#
# Genex-wrapped entries are unwrapped for BUILD_INTERFACE and dropped
# otherwise (config-conditional values can't be evaluated at configure time).
function(apiary_collect_usage_requirements _target)
    cmake_parse_arguments(_A "" "INCLUDES_OUT;DEFINES_OUT" "" ${ARGN})
    set(_inc "")
    set(_def "")
    set(_visited "")
    _apiary_collect_impl("${_target}" _inc _def _visited)
    if(_inc)
        list(REMOVE_DUPLICATES _inc)
    endif()
    if(_def)
        list(REMOVE_DUPLICATES _def)
    endif()
    if(_A_INCLUDES_OUT)
        set(${_A_INCLUDES_OUT} "${_inc}" PARENT_SCOPE)
    endif()
    if(_A_DEFINES_OUT)
        set(${_A_DEFINES_OUT} "${_def}" PARENT_SCOPE)
    endif()
endfunction()

# Internal recursive worker. (Mirrors the parent-scope/local-copy dance the
# CMake function-scope model forces: PARENT_SCOPE updates the caller's var
# but not our inherited local, so we keep both in sync for recursion.)
function(_apiary_collect_impl _target inc_out def_out visited_var)
    if(NOT TARGET ${_target})
        return()
    endif()
    set(_local_inc     "${${inc_out}}")
    set(_local_def     "${${def_out}}")
    set(_local_visited "${${visited_var}}")
    if("${_target}" IN_LIST _local_visited)
        return()
    endif()
    list(APPEND _local_visited "${_target}")

    get_target_property(_i ${_target} INTERFACE_INCLUDE_DIRECTORIES)
    if(_i)
        foreach(_d IN LISTS _i)
            string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.+)>$" "\\1" _p "${_d}")
            if(NOT _p STREQUAL "${_d}")
                list(APPEND _local_inc "${_p}")
            elseif(NOT _d MATCHES "^\\$<")
                list(APPEND _local_inc "${_d}")
            endif()
        endforeach()
    endif()
    get_target_property(_c ${_target} INTERFACE_COMPILE_DEFINITIONS)
    if(_c)
        foreach(_d IN LISTS _c)
            string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.+)>$" "\\1" _p "${_d}")
            if(NOT _p STREQUAL "${_d}")
                list(APPEND _local_def "${_p}")
            elseif(NOT _d MATCHES "^\\$<")
                list(APPEND _local_def "${_d}")
            endif()
        endforeach()
    endif()
    set(${inc_out}     "${_local_inc}")
    set(${def_out}     "${_local_def}")
    set(${visited_var} "${_local_visited}")

    get_target_property(_link ${_target} INTERFACE_LINK_LIBRARIES)
    if(_link)
        foreach(_dep IN LISTS _link)
            if(TARGET ${_dep})
                _apiary_collect_impl("${_dep}" ${inc_out} ${def_out} ${visited_var})
                set(_local_inc     "${${inc_out}}")
                set(_local_def     "${${def_out}}")
                set(_local_visited "${${visited_var}}")
            endif()
        endforeach()
    endif()
    set(${inc_out}     "${_local_inc}"     PARENT_SCOPE)
    set(${def_out}     "${_local_def}"     PARENT_SCOPE)
    set(${visited_var} "${_local_visited}" PARENT_SCOPE)
endfunction()

# Internal: the C++ standard the headers of <targets> are compiled in, in <out_var>, or empty when
# none of them says. The highest of the targets' own CXX_STANDARD and COMPILE_FEATURES and, through
# their link interfaces, every INTERFACE_COMPILE_FEATURES (cxx_std_<n>) they inherit; CMake seeds
# CXX_STANDARD from CMAKE_CXX_STANDARD, so a project that sets only that is covered.
function(_apiary_cxx_standard out_var)
    set(_best "")
    set(_best_rank -1)
    set(_queue ${ARGN})
    set(_visited "")
    set(_direct ${ARGN})
    while(_queue)
        list(POP_FRONT _queue _t)
        if(NOT TARGET "${_t}" OR "${_t}" IN_LIST _visited)
            continue()
        endif()
        list(APPEND _visited "${_t}")
        set(_found "")
        get_target_property(_features "${_t}" INTERFACE_COMPILE_FEATURES)
        if(_features)
            list(APPEND _found ${_features})
        endif()
        if("${_t}" IN_LIST _direct)
            get_target_property(_std "${_t}" CXX_STANDARD)
            if(_std)
                list(APPEND _found "cxx_std_${_std}")
            endif()
            get_target_property(_own "${_t}" COMPILE_FEATURES)
            if(_own)
                list(APPEND _found ${_own})
            endif()
        endif()
        foreach(_f IN LISTS _found)
            # Also inside a generator expression, such as $<BUILD_INTERFACE:cxx_std_20>.
            if(_f MATCHES "cxx_std_([0-9]+)")
                set(_n "${CMAKE_MATCH_1}")
                # 98 is the oldest, not the newest.
                if(_n EQUAL 98)
                    set(_rank 0)
                else()
                    set(_rank "${_n}")
                endif()
                if(_rank GREATER _best_rank)
                    set(_best_rank "${_rank}")
                    set(_best "${_n}")
                endif()
            endif()
        endforeach()
        get_target_property(_link "${_t}" INTERFACE_LINK_LIBRARIES)
        if(_link)
            list(APPEND _queue ${_link})
        endif()
    endwhile()
    set(${out_var} "${_best}" PARENT_SCOPE)
endfunction()

# Emit the codegen custom command(s) that run apiary on one set of headers.
#
#   apiary_add_bindings(
#       HEADERS         <abs header...>      # parsed by apiary (positional)
#       SOURCE_INCLUDES <relative name...>   # --source-include each
#       REGISTER_FUNCTION <name>             # --register-function (binding TU)
#       MODULE          <name>               # --module: the Python module the bindings,
#                                            # stub and docs JSON name (required)
#       DEPENDS_TARGETS <target...>          # usage requirements -> -I / -D
#       OUTPUT_DIR      <dir>                # where generated files land
#       OUTPUT_NAME     <stem>               # base filename for outputs
#       CXX_STANDARD    <n>                  # default: the DEPENDS_TARGETS' standard,
#                                            # else CMAKE_CXX_STANDARD, else Clang's
#       NUM_TU <n>                           # split binding into exactly n shard TUs
#       EXTRA_FLAGS     <flag...>            # extra -I/-D/... after --
#       EXTRA_DEPENDS   <file...>            # extra DEPENDS (e.g. Defines.hpp)
#       BACKEND         pybind11|nanobind    # binding library the TU targets
#                                            # (apiary --target); default APIARY_BACKEND
#       BINDING                              # emit the binding TU (+ stub)
#       NO_FORMAT                            # leave the binding TU unformatted (--no-format)
#       DOCS_JSON                            # emit the docs-json (Python surface)
#       CPP_DOCS_JSON                        # emit the docs-json (C++ surface)
#       OUT_BINDING <v>  OUT_STUB <v>  OUT_DOCS_JSON <v>  OUT_CPP_DOCS_JSON <v>
#   )
#
# The binding TU is ``<OUTPUT_NAME>_pybind.cpp`` under pybind11 and
# ``<OUTPUT_NAME>_nanobind.cpp`` under nanobind. Leaving BACKEND to the
# build-wide APIARY_BACKEND (see ApiaryBackend.cmake) keeps it and the
# apiary_aggregate_extension() that compiles the TU in step; a mismatch is
# refused there, since it would otherwise surface as an undefined register
# symbol at link time.
#
# NUM_TU splits the generated binding into exactly n smaller TUs
# (``<name>_nanobind.shard<k>.cpp``), balanced by binding-statement count, so a
# heavily instantiated module doesn't compile as one TU large enough to exhaust
# memory. The filenames follow from n alone, so nothing runs at configure time.
# n <= 1 means a single TU. ``apiary --report-defs`` shows how finely a module
# can be split.
#
# The headers are parsed in the C++ standard they are compiled in: CXX_STANDARD
# when given, else the highest the DEPENDS_TARGETS ask for (their CXX_STANDARD,
# or a cxx_std_<n> compile feature they or their dependencies require), else
# CMAKE_CXX_STANDARD, else Clang's own default.
#
# NO_FORMAT skips the clang-format pass over the binding TU. The code is the same, only laid out as
# the emitter writes it; for a large module that pass is most of the generation time, so a build
# whose generated TUs only a compiler reads should set it.
#
# Computes flags = APIARY_SYSTEM_FLAGS + usage-requirements(DEPENDS_TARGETS) +
# EXTRA_FLAGS + -std, and sets the requested OUT_* variables in the caller's
# scope. Requires apiary_detect_toolchain() to have run.
function(apiary_add_bindings)
    # ALLOW_EMPTY: opt out of the "a module that binds nothing is an error"
    # check. Only for a module whose annotations are genuinely all behind a
    # disabled configuration - reach for it after confirming that, not to
    # silence a failure.
    cmake_parse_arguments(_A "BINDING;DOCS_JSON;CPP_DOCS_JSON;ALLOW_EMPTY;NO_FORMAT"
        "REGISTER_FUNCTION;MODULE;OUTPUT_DIR;OUTPUT_NAME;CXX_STANDARD;MAX_DEFS_PER_TU;NUM_TU;BACKEND;OUT_BINDING;OUT_STUB;OUT_DOCS_JSON;OUT_CPP_DOCS_JSON"
        "HEADERS;SOURCE_INCLUDES;DEPENDS_TARGETS;EXTRA_FLAGS;EXTRA_DEPENDS" ${ARGN})

    if(NOT _A_HEADERS)
        message(FATAL_ERROR "apiary_add_bindings: HEADERS is required")
    endif()
    _apiary_resolve_backend(apiary_add_bindings "${_A_BACKEND}" _A_BACKEND)
    if(NOT _A_OUTPUT_DIR)
        set(_A_OUTPUT_DIR "${CMAKE_BINARY_DIR}/generated/apiary")
    endif()
    if(NOT _A_OUTPUT_NAME)
        message(FATAL_ERROR "apiary_add_bindings: OUTPUT_NAME is required")
    endif()
    if(NOT _A_MODULE)
        message(FATAL_ERROR "apiary_add_bindings(${_A_OUTPUT_NAME}): MODULE is required: name the Python "
            "module the bindings belong to.")
    endif()
    if(_A_MAX_DEFS_PER_TU)
        message(FATAL_ERROR "apiary_add_bindings(${_A_OUTPUT_NAME}): MAX_DEFS_PER_TU was removed in Apiary "
            "2.0. Use NUM_TU <n>, which splits the binding into exactly n TUs; apiary --report-defs shows "
            "how finely the module can be split.")
    endif()
    if(NOT _A_CXX_STANDARD)
        _apiary_cxx_standard(_A_CXX_STANDARD ${_A_DEPENDS_TARGETS})
    endif()
    if(NOT _A_CXX_STANDARD)
        set(_A_CXX_STANDARD "${CMAKE_CXX_STANDARD}")
    endif()
    set(_std_flag "")
    if(_A_CXX_STANDARD)
        set(_std_flag "-std=c++${_A_CXX_STANDARD}")
    endif()

    # -I from each dependency's transitive usage requirements; -D from their
    # compile definitions (so headers can gate INSTANTIATE choices on options).
    set(_inc_flags "")
    set(_def_flags "")
    foreach(_t IN LISTS _A_DEPENDS_TARGETS)
        apiary_collect_usage_requirements("${_t}" INCLUDES_OUT _i DEFINES_OUT _d)
        foreach(_dir IN LISTS _i)
            list(APPEND _inc_flags "-I${_dir}")
        endforeach()
        foreach(_def IN LISTS _d)
            list(APPEND _def_flags "-D${_def}")
        endforeach()
    endforeach()
    if(_inc_flags)
        list(REMOVE_DUPLICATES _inc_flags)
    endif()
    if(_def_flags)
        list(REMOVE_DUPLICATES _def_flags)
    endif()

    set(_source_includes "")
    foreach(_h IN LISTS _A_SOURCE_INCLUDES)
        list(APPEND _source_includes --source-include "${_h}")
    endforeach()

    # EXTRA_FLAGS before the dependency-derived -I so the consumer's explicit
    # include roots (e.g. the unit's own source dir) take search precedence
    # over those collected from its dependencies.
    set(_compile_flags
        ${_std_flag}
        ${APIARY_SYSTEM_FLAGS}
        ${_def_flags}
        ${_A_EXTRA_FLAGS}
        ${_inc_flags}
    )

    if(_A_BINDING)
        # The base path apiary writes to. Under NUM_TU it derives the actual
        # outputs as ``<stem>.shard<k>.cpp`` next to this; otherwise it writes
        # this exact file.
        if(_A_BACKEND STREQUAL "nanobind")
            set(_binding "${_A_OUTPUT_DIR}/${_A_OUTPUT_NAME}_nanobind.cpp")
        else()
            set(_binding "${_A_OUTPUT_DIR}/${_A_OUTPUT_NAME}_pybind.cpp")
        endif()
        set(_stub    "${_A_OUTPUT_DIR}/${_A_OUTPUT_NAME}.pyi")
        # The module's opaque containers, for apiary_aggregate_extension to
        # make opaque in every binding TU of the extension.
        set(_opaque  "${_A_OUTPUT_DIR}/${_A_OUTPUT_NAME}.opaque.hpp")

        # Default: a single TU. NUM_TU replaces _binding_outputs with the
        # full shard list, which is what the OUTPUTs and OUT_BINDING have to
        # name.
        set(_binding_outputs "${_binding}")
        set(_shard_flags "")

        # NUM_TU: the shard names are ``<stem>.shard<k><ext>`` for k in
        # [0, n), which is derivable here without running anything.
        if(_A_NUM_TU AND _A_NUM_TU GREATER 1)
            # NAME_WLE / LAST_EXT, not NAME_WE / EXT: apiary splits the base
            # name at its LAST dot, so a dotted stem has to round-trip the
            # same way here or the declared OUTPUTs miss the real files.
            get_filename_component(_shard_dir "${_binding}" DIRECTORY)
            get_filename_component(_shard_stem "${_binding}" NAME_WLE)
            get_filename_component(_shard_ext "${_binding}" LAST_EXT)
            set(_binding_outputs "")
            math(EXPR _shard_last "${_A_NUM_TU} - 1")
            foreach(_k RANGE ${_shard_last})
                list(APPEND _binding_outputs "${_shard_dir}/${_shard_stem}.shard${_k}${_shard_ext}")
            endforeach()
            list(APPEND _shard_flags --num-tu ${_A_NUM_TU})
            message(STATUS "apiary: ${_A_OUTPUT_NAME} -> ${_A_NUM_TU} shard TU(s) (NUM_TU)")
        endif()

        # Built as a list first: unquoted expansion drops empty variables
        # (_shard_flags and _source_includes are often unset), which keeps
        # empty arguments out of the command.
        set(_allow_empty_flag "")
        if(_A_ALLOW_EMPTY)
            set(_allow_empty_flag --allow-empty)
        endif()
        set(_no_format_flag "")
        if(_A_NO_FORMAT)
            set(_no_format_flag --no-format)
        endif()

        set(_apiary_argv
            ${_shard_flags}
            ${_allow_empty_flag}
            ${_no_format_flag}
            --target ${_A_BACKEND}
            --module ${_A_MODULE}
            --register-function ${_A_REGISTER_FUNCTION}
            --output ${_binding}
            --stub-output ${_stub}
            --opaque-output ${_opaque}
            ${_source_includes}
            ${_A_HEADERS}
            -- ${_compile_flags}
        )

        add_custom_command(
            OUTPUT ${_binding_outputs} ${_stub} ${_opaque}
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_A_OUTPUT_DIR}"
            # Routed through ApiaryRun.cmake so libtooling's per-file
            # "[n/m] Processing file ..." chatter is stripped from stderr while
            # real diagnostics and the exit status pass through.
            COMMAND ${CMAKE_COMMAND}
                    "-DAPIARY_COMMAND=$<TARGET_FILE:apiary::apiary>;${_apiary_argv}"
                    -P "${APIARY_HELPERS_DIR}/ApiaryRun.cmake"
            DEPENDS ${_A_HEADERS} apiary::apiary ${_A_EXTRA_DEPENDS}
            VERBATIM
            COMMENT "apiary: generating ${_A_OUTPUT_NAME} bindings + .pyi"
        )
        # Remembered per generated file, globally rather than as a source-file
        # property (those are per directory), so apiary_aggregate_extension can
        # refuse a TU generated for the other backend wherever it is called.
        foreach(_out IN LISTS _binding_outputs)
            set_property(GLOBAL PROPERTY "_APIARY_BINDING_BACKEND:${_out}" "${_A_BACKEND}")
            set_property(GLOBAL PROPERTY "_APIARY_BINDING_OPAQUE:${_out}" "${_opaque}")
        endforeach()
        if(_A_OUT_BINDING)
            set(${_A_OUT_BINDING} "${_binding_outputs}" PARENT_SCOPE)
        endif()
        if(_A_OUT_STUB)
            set(${_A_OUT_STUB} "${_stub}" PARENT_SCOPE)
        endif()
    endif()

    if(_A_DOCS_JSON)
        set(_docs "${_A_OUTPUT_DIR}/${_A_OUTPUT_NAME}.docs.json")
        set(_apiary_docs_argv
            --emit-docs-json
            --module ${_A_MODULE}
            --output ${_docs}
            ${_source_includes}
            ${_A_HEADERS}
            -- ${_compile_flags}
        )
        add_custom_command(
            OUTPUT ${_docs}
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_A_OUTPUT_DIR}"
            # See the binding command above on the stderr filter.
            COMMAND ${CMAKE_COMMAND}
                    "-DAPIARY_COMMAND=$<TARGET_FILE:apiary::apiary>;${_apiary_docs_argv}"
                    -P "${APIARY_HELPERS_DIR}/ApiaryRun.cmake"
            DEPENDS ${_A_HEADERS} apiary::apiary ${_A_EXTRA_DEPENDS}
            VERBATIM
            COMMENT "apiary: emitting docs JSON for ${_A_OUTPUT_NAME}"
        )
        if(_A_OUT_DOCS_JSON)
            set(${_A_OUT_DOCS_JSON} "${_docs}" PARENT_SCOPE)
        endif()
    endif()

    # The C++ documentation frontend over the same headers. Where DOCS_JSON
    # describes the *Python* surface a binding exposes, this describes the C++
    # one: every documented entity in the headers, annotated or not, including
    # namespace-scope variables and their initializers. Useful on its own for a
    # generator that reads a declarative header.
    if(_A_CPP_DOCS_JSON)
        set(_cpp_docs "${_A_OUTPUT_DIR}/${_A_OUTPUT_NAME}.cppdocs.json")
        set(_apiary_cpp_docs_argv
            --emit-cpp-docs-json
            --module ${_A_MODULE}
            --output ${_cpp_docs}
            ${_source_includes}
            ${_A_HEADERS}
            -- ${_compile_flags}
        )
        add_custom_command(
            OUTPUT ${_cpp_docs}
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_A_OUTPUT_DIR}"
            # See the binding command above on the stderr filter.
            COMMAND ${CMAKE_COMMAND}
                    "-DAPIARY_COMMAND=$<TARGET_FILE:apiary::apiary>;${_apiary_cpp_docs_argv}"
                    -P "${APIARY_HELPERS_DIR}/ApiaryRun.cmake"
            DEPENDS ${_A_HEADERS} apiary::apiary ${_A_EXTRA_DEPENDS}
            VERBATIM
            COMMENT "apiary: emitting C++ docs JSON for ${_A_OUTPUT_NAME}"
        )
        if(_A_OUT_CPP_DOCS_JSON)
            set(${_A_OUT_CPP_DOCS_JSON} "${_cpp_docs}" PARENT_SCOPE)
        endif()
    endif()
endfunction()

# Emit a docs-JSON fragment for a package's hand-written pure-Python layer, via
# the static Python frontend (apiary_py_extract.py — stdlib ``ast`` only, no
# import). The fragment is in the same schema as apiary_add_bindings' DOCS_JSON,
# so it folds into the same merge: pass it to apiary_aggregate_extension as
# PY_DOCS_JSON alongside the C++ DOCS_JSON.
#
#   apiary_add_python_docs(
#       PACKAGE     <name>        # top package import name (-> document "module")
#       PACKAGE_DIR <dir>         # the package directory (contains __init__.py)
#       SOURCE_ROOT <dir>         # optional: record location.file relative to this
#                                 #           (e.g. the repo root, for clean source links)
#       OUTPUT      <file>        # fragment path (default <bindir>/<package>.py.docs.json)
#       OUT_PY_DOCS_JSON <var>    # set to the fragment path in the caller's scope
#   )
function(apiary_add_python_docs)
    cmake_parse_arguments(_A "" "PACKAGE;PACKAGE_DIR;SOURCE_ROOT;OUTPUT;OUT_PY_DOCS_JSON" "" ${ARGN})
    if(NOT _A_PACKAGE OR NOT _A_PACKAGE_DIR)
        message(FATAL_ERROR "apiary_add_python_docs: PACKAGE and PACKAGE_DIR are required")
    endif()
    if(NOT _A_OUTPUT)
        set(_A_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${_A_PACKAGE}.py.docs.json")
    endif()
    if(NOT Python_EXECUTABLE)
        find_package(Python COMPONENTS Interpreter REQUIRED)
    endif()

    set(_root_flag "")
    if(_A_SOURCE_ROOT)
        set(_root_flag --source-root "${_A_SOURCE_ROOT}")
    endif()
    # Re-extract whenever any .py under the package changes.
    file(GLOB_RECURSE _py_deps CONFIGURE_DEPENDS "${_A_PACKAGE_DIR}/*.py")
    get_filename_component(_outdir "${_A_OUTPUT}" DIRECTORY)
    add_custom_command(
        OUTPUT ${_A_OUTPUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_outdir}"
        COMMAND ${Python_EXECUTABLE} "${APIARY_SCRIPTS_DIR}/apiary_py_extract.py"
                --package "${_A_PACKAGE}" --package-dir "${_A_PACKAGE_DIR}"
                ${_root_flag} --output "${_A_OUTPUT}"
        DEPENDS "${APIARY_SCRIPTS_DIR}/apiary_py_extract.py" ${_py_deps}
        COMMENT "apiary: extracting Python docs for package ${_A_PACKAGE}"
        VERBATIM
    )
    if(_A_OUT_PY_DOCS_JSON)
        set(${_A_OUT_PY_DOCS_JSON} "${_A_OUTPUT}" PARENT_SCOPE)
    endif()
endfunction()


# Internal: write CONTENT to PATH only when it differs from what is there.
# A file generated at configure time is an input to the build, and a fresh
# mtime on identical content makes everything that depends on it rebuild on
# every reconfigure.
function(_apiary_write_if_changed path content)
    if(EXISTS "${path}")
        file(READ "${path}" _old)
        if(_old STREQUAL content)
            return()
        endif()
    endif()
    file(WRITE "${path}" "${content}")
endfunction()

# Assemble per-module bindings into one Python extension.
#
#   apiary_aggregate_extension(
#       NAME <target>                # extension module target to create
#       MAIN <main.cpp>              # consumer's module-definition source
#       BACKEND pybind11|nanobind    # default APIARY_BACKEND; must match apiary_add_bindings
#       NOMINSIZE                    # keep the build type's optimization level (nanobind
#                                    # otherwise builds for size)
#       FREE_THREADED                # runs without the GIL on a free-threaded Python (see
#                                    # apiary_add_extension_module); default APIARY_FREE_THREADED
#       ADD_MODULE_OPTIONS <opt...>  # forwarded to pybind11_add_module / nanobind_add_module
#       BINDINGS <generated tu...>   # per-module binding TUs (from apiary_add_bindings)
#       MODULES <name...>            # modules to register
#       REGISTER_PREFIX <p>          # default apiary_register_
#       MODULES_HEADER <path>        # generated header declaring <prefix>all()
#       MODULES_INCLUDE_DIR <dir>    # added to the target so MAIN finds the header
#       # optional .pyi aggregation:
#       STUBS <pyi...>  STUBS_TARGET <name>  FRAG_DIR <d>  PKG_DIR <d>
#       PY_HELPERS_DIR <d>  PY_HELPER_DEPENDS <file...>
#       # optional consumer-provided overlay for runtime-patched members the
#       # codegen can't see (content + target-class regex are the caller's):
#       STUB_OVERLAY <file.pyi>  STUB_OVERLAY_CLASS_REGEX <regex>
#       # optional docs render (built on demand, not part of ALL):
#       DOCS_JSON <json...>      # C++-frontend docs-JSON fragments
#       PY_DOCS_JSON <json...>   # static-Python-frontend fragments (apiary_py_extract.py)
#       DOCS_TARGET <name>  DOCS_OUTDIR <d>
#       DOCS_CONTENT_DIR <d>     # optional authored Markdown: per-module
#                                # curation (## Topics) + free-standing articles
#   )
#
# The docs pipeline merges all fragments (DOCS_JSON + PY_DOCS_JSON) into one
# canonical docs.json (apiary_merge_docs_json.py) before rendering, so C++- and
# Python-origin symbols land on the same submodule pages.
#
# The generated MODULES_HEADER declares the register functions, the inline
# <prefix>all() aggregator, and APIARY_EXTENSION_MODULE(name, m): the backend's
# own module macro (PYBIND11_MODULE or NB_MODULE). A MAIN written against that
# macro builds unchanged under either BACKEND:
#
#   #include <mylib/Modules.hpp>
#   APIARY_EXTENSION_MODULE(_core, m) { apiary_register_all(m); }
#
# The consumer calls apiary_find_backend() before this (see ApiaryBackend.cmake),
# which finds the library APIARY_BACKEND names. The module is created as
# apiary_add_extension_module creates one: APIARY_STABLE_ABI applies, and
# APIARY_BACKEND_PYBIND11 or APIARY_BACKEND_NANOBIND is defined for MAIN and
# anything it includes, <apiary/Python.hpp> among them.
#
# Generates the register header, creates the extension module (the consumer
# configures output name / linkage / packaging afterward), and — when the
# optional groups are given — wires the stub-aggregation (ALL) and docs-render
# (on-demand) targets using Apiary's bundled scripts (APIARY_SCRIPTS_DIR).
function(apiary_aggregate_extension)
    cmake_parse_arguments(_A "NOMINSIZE;FREE_THREADED"
        "NAME;MAIN;BACKEND;REGISTER_PREFIX;MODULES_HEADER;MODULES_INCLUDE_DIR;STUBS_TARGET;FRAG_DIR;PKG_DIR;PY_HELPERS_DIR;STUB_OVERLAY;STUB_OVERLAY_CLASS_REGEX;DOCS_TARGET;DOCS_OUTDIR;DOCS_CONTENT_DIR"
        "MODULES;BINDINGS;STUBS;PY_HELPER_DEPENDS;DOCS_JSON;PY_DOCS_JSON;ADD_MODULE_OPTIONS" ${ARGN})

    foreach(_req NAME MAIN MODULES_HEADER)
        if(NOT _A_${_req})
            message(FATAL_ERROR "apiary_aggregate_extension: ${_req} is required")
        endif()
    endforeach()
    if(NOT _A_REGISTER_PREFIX)
        set(_A_REGISTER_PREFIX "apiary_register_")
    endif()
    _apiary_resolve_backend(apiary_aggregate_extension "${_A_BACKEND}" _A_BACKEND)

    # A TU generated for the other library declares its register function over
    # the other library's module_ type. That compiles, and fails only at link
    # time as an undefined symbol naming neither BACKEND, so refuse it here.
    # Files apiary_add_bindings did not generate are the caller's own business.
    foreach(_tu IN LISTS _A_BINDINGS)
        get_property(_tu_backend GLOBAL PROPERTY "_APIARY_BINDING_BACKEND:${_tu}")
        if(_tu_backend AND NOT _tu_backend STREQUAL _A_BACKEND)
            message(FATAL_ERROR "apiary_aggregate_extension(${_A_NAME}): BACKEND is ${_A_BACKEND}, but ${_tu} was "
                "generated by apiary_add_bindings(... BACKEND ${_tu_backend}). Pass the same BACKEND to both.")
        endif()
    endforeach()

    if(_A_BACKEND STREQUAL "nanobind")
        set(_backend_header "<nanobind/nanobind.h>")
        set(_module_type "::nanobind::module_")
        set(_module_macro "NB_MODULE")
    else()
        set(_backend_header "<pybind11/pybind11.h>")
        set(_module_type "::pybind11::module_")
        set(_module_macro "PYBIND11_MODULE")
    endif()
    # pybind11 takes the GIL choice as a module option, read from the APIARY_FREE_THREADED the
    # module is built with (as <apiary/Python.hpp> reads it); nanobind from its build option.
    if(_A_BACKEND STREQUAL "nanobind")
        set(_module_definition "#define APIARY_EXTENSION_MODULE(name, variable) NB_MODULE(name, variable)\n")
    else()
        string(CONCAT _module_definition
            "#if defined(APIARY_FREE_THREADED)\n"
            "#define APIARY_EXTENSION_MODULE(name, variable) PYBIND11_MODULE(name, variable, ::pybind11::mod_gil_not_used())\n"
            "#else\n"
            "#define APIARY_EXTENSION_MODULE(name, variable) PYBIND11_MODULE(name, variable, ::pybind11::mod_gil_used())\n"
            "#endif\n")
    endif()

    # 1. The per-module register declarations + inline <prefix>all() aggregator
    #    the MAIN includes. The only piece that varies with the module set.
    set(_protos "")
    set(_calls "")
    foreach(_m IN LISTS _A_MODULES)
        string(APPEND _protos "void ${_A_REGISTER_PREFIX}${_m}(${_module_type} &m);\n")
        string(APPEND _calls  "    ${_A_REGISTER_PREFIX}${_m}(m);\n")
    endforeach()
    get_filename_component(_hdr_dir "${_A_MODULES_HEADER}" DIRECTORY)
    file(MAKE_DIRECTORY "${_hdr_dir}")
    string(CONCAT _modules_header
        "// Generated by apiary_aggregate_extension. Do not edit.\n"
        "//\n"
        "// Per-module register-function declarations and the inline aggregator\n"
        "// called from the extension's ${_module_macro} body.\n"
        "\n"
        "#pragma once\n"
        "\n"
        "#include ${_backend_header}\n"
        "\n"
        "// The binding library's module-definition macro, so the extension's main\n"
        "// source can be written once for either backend.\n"
        "#ifndef APIARY_EXTENSION_MODULE\n"
        "${_module_definition}"
        "#endif\n"
        "\n"
        "${_protos}"
        "\n"
        "inline void ${_A_REGISTER_PREFIX}all(${_module_type} &m) {\n"
        "${_calls}"
        "}\n"
    )
    _apiary_write_if_changed("${_A_MODULES_HEADER}" "${_modules_header}")

    # 2. The extension target. Consumer configures OUTPUT_NAME / output dir /
    #    linkage / packaging after this call.
    set(_flags "")
    if(_A_NOMINSIZE)
        list(APPEND _flags NOMINSIZE)
    endif()
    if(_A_FREE_THREADED)
        list(APPEND _flags FREE_THREADED)
    endif()
    _apiary_add_module(
        apiary_aggregate_extension ${_A_NAME} ${_A_BACKEND} ${_flags}
        OPTIONS ${_A_ADD_MODULE_OPTIONS}
        SOURCES "${_A_MAIN}" ${_A_BINDINGS}
    )
    if(_A_MODULES_INCLUDE_DIR)
        target_include_directories(${_A_NAME} PRIVATE "${_A_MODULES_INCLUDE_DIR}")
    endif()

    # Every binding TU has to agree on which containers are opaque
    # (APIARY_OPAQUE): one that sees a container only as a list or dict
    # compiles a caster the opaque one contradicts, and the linker keeps
    # either. So the modules' opaque headers are gathered into one, which
    # each binding TU includes first, through APIARY_OPAQUE_HEADER. As
    # sources of the target they are generated before any TU compiles.
    set(_opaque_fragments "")
    foreach(_tu IN LISTS _A_BINDINGS)
        get_property(_tu_opaque GLOBAL PROPERTY "_APIARY_BINDING_OPAQUE:${_tu}")
        if(_tu_opaque)
            list(APPEND _opaque_fragments "${_tu_opaque}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _opaque_fragments)
    if(_opaque_fragments)
        set(_opaque_header "${_hdr_dir}/ApiaryOpaque.hpp")
        string(CONCAT _opaque_text "// Generated by apiary_aggregate_extension. Do not edit.\n//\n"
                                  "// Every module's opaque containers, for every binding TU of ${_A_NAME}.\n\n#pragma once\n\n")
        foreach(_fragment IN LISTS _opaque_fragments)
            string(APPEND _opaque_text "#include \"${_fragment}\"\n")
        endforeach()
        _apiary_write_if_changed("${_opaque_header}" "${_opaque_text}")
        target_sources(${_A_NAME} PRIVATE ${_opaque_fragments})
        target_compile_definitions(${_A_NAME} PRIVATE "APIARY_OPAQUE_HEADER=\"${_opaque_header}\"")
    endif()

    # The stub/docs steps run bundled Python scripts; make sure we have an
    # interpreter even if the consumer didn't already find one.
    if((_A_STUBS_TARGET OR _A_DOCS_TARGET) AND NOT Python_EXECUTABLE)
        find_package(Python COMPONENTS Interpreter REQUIRED)
    endif()

    # 3. .pyi aggregation (ALL) — optional.
    if(_A_STUBS_TARGET)
        set(_stamp "${_A_FRAG_DIR}/.stubs.stamp")
        # The aggregator merges exactly the STUBS named here, read from this
        # list (one path per line), not every fragment in FRAG_DIR: a module
        # dropped from the build leaves its fragment behind. The list is also
        # what makes dropping a module rerun the aggregator at all, since that
        # removes an input rather than making one newer. It is rewritten only
        # when its content changes, so each change to the module set triggers
        # exactly one re-aggregation.
        set(_frag_list "${_A_FRAG_DIR}/.stubs.fragments")
        list(JOIN _A_STUBS "\n" _frag_lines)
        if(_frag_lines)
            string(APPEND _frag_lines "\n")
        endif()
        _apiary_write_if_changed("${_frag_list}" "${_frag_lines}")
        # Records the stubs each run writes, so the next one deletes a
        # submodule's .pyi once no module contributes to it.
        set(_stub_manifest "${_A_FRAG_DIR}/.stubs.manifest")
        set(_extra_args "")
        # Only when given: an empty --py-helpers-dir reads as ".", the build
        # directory, whose package-shaped subdirectories would become stubs.
        if(_A_PY_HELPERS_DIR)
            list(APPEND _extra_args --py-helpers-dir "${_A_PY_HELPERS_DIR}")
        endif()
        # Optional consumer-provided stub overlay (e.g. runtime-patched
        # ergonomics the C++ codegen can't see). Apiary stays generic: the
        # overlay content + the target-class regex come from the caller.
        if(_A_STUB_OVERLAY)
            list(APPEND _extra_args --overlay "${_A_STUB_OVERLAY}")
        endif()
        if(_A_STUB_OVERLAY_CLASS_REGEX)
            list(APPEND _extra_args --overlay-class-regex "${_A_STUB_OVERLAY_CLASS_REGEX}")
        endif()
        add_custom_command(
            OUTPUT ${_stamp}
            COMMAND ${Python_EXECUTABLE} "${APIARY_SCRIPTS_DIR}/apiary_aggregate_stubs.py"
                    "@${_frag_list}"
                    --pkg-dir "${_A_PKG_DIR}"
                    --manifest "${_stub_manifest}"
                    ${_extra_args}
            COMMAND ${CMAKE_COMMAND} -E touch ${_stamp}
            DEPENDS "${APIARY_SCRIPTS_DIR}/apiary_aggregate_stubs.py" "${_frag_list}"
                    ${_A_STUBS} ${_A_PY_HELPER_DEPENDS} ${_A_STUB_OVERLAY}
            COMMENT "apiary: aggregating .pyi stubs into ${_A_PKG_DIR}"
            VERBATIM
        )
        add_custom_target(${_A_STUBS_TARGET} ALL DEPENDS ${_stamp})
        add_dependencies(${_A_STUBS_TARGET} ${_A_NAME})
    endif()

    # 4. Docs render (on demand, NOT part of ALL) — optional.
    #
    #    The pipeline is: per-frontend fragments (DOCS_JSON, from the C++ tool
    #    and/or the static Python frontend) -> merge stage (one canonical
    #    docs.json: de-dupe + cross-origin collision resolution) -> renderer
    #    (pure .rst formatter over the single merged file). PY_DOCS_JSON, when
    #    given, are Python-frontend fragments folded into the same merge.
    if(_A_DOCS_TARGET)
        set(_merged "${_A_DOCS_OUTDIR}/docs.json")
        set(_all_fragments ${_A_DOCS_JSON} ${_A_PY_DOCS_JSON})
        add_custom_command(
            OUTPUT ${_merged}
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_A_DOCS_OUTDIR}"
            COMMAND ${Python_EXECUTABLE} "${APIARY_SCRIPTS_DIR}/apiary_merge_docs_json.py"
                    --output "${_merged}" ${_all_fragments}
            DEPENDS "${APIARY_SCRIPTS_DIR}/apiary_merge_docs_json.py"
                    "${APIARY_SCRIPTS_DIR}/apiary_docs_schema.py" ${_all_fragments}
            COMMENT "apiary: merging docs JSON fragments into ${_merged}"
            VERBATIM
        )
        # Optional authored content: per-module curation (## Topics) + articles.
        set(_content_flag "")
        set(_content_deps "")
        if(_A_DOCS_CONTENT_DIR)
            set(_content_flag --content-dir "${_A_DOCS_CONTENT_DIR}")
            file(GLOB_RECURSE _content_deps CONFIGURE_DEPENDS "${_A_DOCS_CONTENT_DIR}/*.md")
        endif()
        set(_dstamp "${_A_DOCS_OUTDIR}/.docs.stamp")
        add_custom_command(
            OUTPUT ${_dstamp}
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_A_DOCS_OUTDIR}"
            # Report unresolved [[ ]] symbol links over the whole merged graph.
            # ``unresolved-reference`` is a warning, so this prints diagnostics
            # without failing the build; add --strict in CI to make it fatal.
            COMMAND ${Python_EXECUTABLE} "${APIARY_SCRIPTS_DIR}/apiary_doc_lint.py"
                    --check-links --select unresolved-reference "${_merged}"
            COMMAND ${Python_EXECUTABLE} "${APIARY_SCRIPTS_DIR}/apiary_render_docs_rst.py"
                    --outdir "${_A_DOCS_OUTDIR}" ${_content_flag} "${_merged}"
            COMMAND ${CMAKE_COMMAND} -E touch ${_dstamp}
            DEPENDS "${APIARY_SCRIPTS_DIR}/apiary_render_docs_rst.py"
                    "${APIARY_SCRIPTS_DIR}/apiary_docs_schema.py"
                    "${APIARY_SCRIPTS_DIR}/apiary_docs_resolve.py"
                    "${APIARY_SCRIPTS_DIR}/apiary_doc_lint.py"
                    "${APIARY_SCRIPTS_DIR}/apiary_curation.py" ${_merged} ${_content_deps}
            COMMENT "apiary: checking links + rendering Python API reference into ${_A_DOCS_OUTDIR}"
            VERBATIM
        )
        add_custom_target(${_A_DOCS_TARGET} DEPENDS ${_dstamp})
    endif()
endfunction()
