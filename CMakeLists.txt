#----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
#----------------------------------------------------------------------------------------------

# apiary — libtooling-based codegen for Python bindings.
#
# Walks Einsums headers, finds declarations marked with APIARY_*
# macros (see libs/Einsums/Python/include/Einsums/Python/Annotations.hpp),
# and emits a pybind11 binding TU per module. Designed to be invoked by
# einsums_add_module() so that adding a new C++ feature requires no manual
# binding work — just annotate the declaration and rebuild.
#
# This directory provides two independent pieces:
#   * apiary::annotations - a header-only INTERFACE target carrying the
#     APIARY_* macros. Always defined; needs no Clang/LLVM. Every consumer
#     that merely annotates declarations (i.e. every Einsums TU) depends on
#     just this.
#   * apiary            - the libtooling codegen executable. Built only when
#     APIARY_BUILD_TOOL is ON (the default). It links libtooling
#     (clangTooling, clangFrontend, clangAST, clangBasic, ...) and
#     llvmSupport, so it needs the Clang/LLVM development packages; it
#     mirrors the discovery pattern used by EinsumsClangd's clang-tidy
#     module.
#
# Turn APIARY_BUILD_TOOL OFF to vendor the annotation header without pulling
# in Clang/LLVM — e.g. a pure-C++ build that neither generates bindings nor
# builds docs. Bindings generation and the docs C++ reference both need the
# executable, so the consumer enables APIARY_BUILD_TOOL for those.

# Allow this directory to act as a standalone CMake project for local
# iteration without rebuilding the parent — useful while hacking on the
# tool itself.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(apiary LANGUAGES CXX)
endif()

set(APIARY_VERSION 1.6.0)

# Building the libtooling executable needs the Clang/LLVM development
# packages. Consumers that only want the annotation header (apiary::annotations)
# can switch this OFF to avoid that dependency entirely.
option(APIARY_BUILD_TOOL "Build the libtooling codegen executable (requires Clang/LLVM dev)" ON)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
# Consumer-facing helper functions (apiary_detect_toolchain, ...). Available
# in both add_subdirectory and find_package(Apiary) modes.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApiaryHelpers.cmake)
# Bundled Python scripts (stub aggregation, doc rendering) the helpers invoke.
# For add_subdirectory consumers this points in-tree; find_package consumers
# get the installed location from ApiaryConfig.cmake instead.
set(APIARY_SCRIPTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/scripts" CACHE INTERNAL "apiary bundled scripts dir")

if(APIARY_BUILD_TOOL)
# --- Locate Clang/LLVM development packages -------------------------------
# find_package(Clang) brings in the AST, ASTMatchers, Frontend, Tooling,
# and the imported targets we link against. The conda einsums-dev env ships
# these.
find_package(Clang REQUIRED CONFIG)
find_package(LLVM REQUIRED CONFIG)

# Apiary's emitted text is LLVM-version-dependent: Clang's type printer changed
# how it qualifies names, so LLVM 19 emits "Box<float>" where 22 emits
# "einsums::fixture::Box<float>". The unqualified form does not compile in the
# generated TU, and the golden suites encode the 22 spelling, so building
# against an older major produces silently wrong bindings rather than a build
# error. Fail at configure time instead.
#
# The floor is the oldest major CI tests; the conda-forge feedstock's recipe
# pins the major its packages build against. Majors between this and the
# known-bad 19 are simply unverified - raise or lower it only alongside a golden
# run on that version.
set(APIARY_LLVM_VERSION_MIN 22)
if(LLVM_VERSION_MAJOR VERSION_LESS APIARY_LLVM_VERSION_MIN)
    message(FATAL_ERROR
        "apiary: LLVM ${LLVM_VERSION} is too old (need >= ${APIARY_LLVM_VERSION_MIN}).\n"
        "Clang's type printer qualifies names differently before ${APIARY_LLVM_VERSION_MIN}, "
        "which yields generated bindings that do not compile.\n"
        "Point CMAKE_PREFIX_PATH at an LLVM ${APIARY_LLVM_VERSION_MIN}+ install "
        "(conda-forge: clangdev=${APIARY_LLVM_VERSION_MIN} llvmdev=${APIARY_LLVM_VERSION_MIN}).")
endif()

# The newest major CI builds and tests, one pinned job per major from the
# floor up to this. A newer one is allowed, because it usually works and
# refusing it would block anyone trying it, but it is untested, so say so.
# Differences between majors belong in src/ClangCompat.cpp; raise this
# alongside a pinned CI job for the new major.
set(APIARY_LLVM_VERSION_TESTED_MAX 23)
if(LLVM_VERSION_MAJOR VERSION_GREATER APIARY_LLVM_VERSION_TESTED_MAX)
    message(WARNING
        "apiary: LLVM ${LLVM_VERSION} is newer than any major apiary is tested against "
        "(${APIARY_LLVM_VERSION_MIN} through ${APIARY_LLVM_VERSION_TESTED_MAX}). "
        "It may build and work; if it does not, the fix belongs in src/ClangCompat.cpp.")
endif()

message(STATUS "apiary: using LLVM ${LLVM_VERSION} from ${LLVM_DIR}")
message(STATUS "apiary: using Clang from ${Clang_DIR}")

# --- Tool executable ------------------------------------------------------
add_executable(apiary
    src/main.cpp
    src/IR.cpp
    src/AnnotationParser.cpp
    src/BuiltinHeaders.cpp
    src/ClangCompat.cpp
    src/DocComment.cpp
    src/Diagnostics.cpp
    src/DocExtractor.cpp
    src/DocsJson.cpp
    src/Emitter.cpp
    src/InstantiateParser.cpp
    src/MacroScanner.cpp
    src/Properties.cpp
    src/PyiEmitter.cpp
    src/PythonOverloads.cpp
    src/TypeTranslator.cpp
    src/Visitor.cpp
)

target_include_directories(apiary PRIVATE
    ${LLVM_INCLUDE_DIRS}
    ${CLANG_INCLUDE_DIRS}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# Clang's builtin headers (stddef.h, the intrinsics) for the LLVM apiary is
# built against. libclang looks next to the apiary binary first; this is where
# apiary looks when nothing is there, as in a build tree or an install beside
# an LLVM that lives elsewhere. See src/BuiltinHeaders.hpp.
# Cached, with the major, for apiary_detect_toolchain(): an add_subdirectory
# consumer calls it from another scope, before the in-tree apiary is built.
set(APIARY_LLVM_RESOURCE_DIR "${LLVM_LIBRARY_DIR}/clang/${LLVM_VERSION_MAJOR}" CACHE INTERNAL
    "Clang builtin headers of the LLVM apiary is built against")
set(APIARY_LLVM_VERSION_MAJOR "${LLVM_VERSION_MAJOR}" CACHE INTERNAL "LLVM major apiary is built against")
target_compile_definitions(apiary PRIVATE APIARY_LLVM_RESOURCE_DIR="${APIARY_LLVM_RESOURCE_DIR}"
                                          APIARY_VERSION_STRING="${APIARY_VERSION}")

# Libtooling pulls in everything we need: ASTMatchers + Frontend +
# Tooling + Driver + Sema. We don't link the full LLVM since libtooling's
# IMPORTED targets resolve transitive dependencies.
target_link_libraries(apiary PRIVATE
    clangTooling
    clangToolingCore
    clangFormat
    clangFrontend
    clangSerialization
    clangSema
    clangIndex
    clangAST
    clangASTMatchers
    clangBasic
    clangLex
    clangDriver
    LLVMSupport
)

# C++20, above LLVM's own C++17 floor, which its headers build under too.
# libtooling has historically been picky about RTTI. Disable RTTI to match
# the LLVM build, otherwise downcasts via dyn_cast<> can hit ABI mismatches
# on some platforms.
set_target_properties(apiary PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

# MSVC-style drivers (clang-cl, cl) spell this /GR-. The conda-forge win-64
# clangdev libs are built against the MSVC ABI, so clang-cl is the supported
# Windows compiler: it links those libs while keeping the clang frontend.
if(MSVC)
    target_compile_options(apiary PRIVATE /GR-)
else()
    target_compile_options(apiary PRIVATE -fno-rtti)
endif()

# Namespaced alias so add_subdirectory consumers use the same apiary::apiary
# they would get from find_package(Apiary).
add_executable(apiary::apiary ALIAS apiary)
endif() # APIARY_BUILD_TOOL

# --- Annotation contract (consumer-facing header) -------------------------
# The APIARY_* binding-annotation macros. Consumers link this INTERFACE
# target instead of hardcoding the include path.
add_library(apiary_annotations INTERFACE)
target_include_directories(apiary_annotations INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
set_target_properties(apiary_annotations PROPERTIES EXPORT_NAME annotations)
add_library(apiary::annotations ALIAS apiary_annotations)

# --- Install / export (find_package(Apiary)) ------------------------------
set(_apiary_cmakedir "${CMAKE_INSTALL_LIBDIR}/cmake/Apiary")

# Two install components, so a package can ship the annotations without the
# tool:
#   ApiaryAnnotations - the header, apiary::annotations and the package config.
#                       It needs no Clang/LLVM, and its files are the same
#                       whether or not this build made the tool.
#   ApiaryTool        - the executable with its own export set and the LLVM
#                       major it was built against (ApiaryTool.cmake), plus the
#                       helper functions and the scripts they run.
# A plain ``cmake --install`` installs both. ApiaryConfig.cmake picks up
# whatever of the tool component is present, so it has no configuration of its
# own to disagree about between two packages built from one source.
# No INCLUDES DESTINATION: the target's INSTALL_INTERFACE already names the
# include directory, and INCLUDES DESTINATION takes every argument after it as
# another directory, COMPONENT and its name included.
install(TARGETS apiary_annotations
    EXPORT ApiaryTargets
    COMPONENT ApiaryAnnotations
)
install(DIRECTORY include/apiary DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT ApiaryAnnotations)
install(EXPORT ApiaryTargets
    NAMESPACE apiary::
    DESTINATION ${_apiary_cmakedir}
    FILE ApiaryTargets.cmake
    COMPONENT ApiaryAnnotations
)

if(APIARY_BUILD_TOOL)
    install(TARGETS apiary
        EXPORT ApiaryToolTargets
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT ApiaryTool
    )
    install(EXPORT ApiaryToolTargets
        NAMESPACE apiary::
        DESTINATION ${_apiary_cmakedir}
        FILE ApiaryToolTargets.cmake
        COMPONENT ApiaryTool
    )
    configure_file(cmake/ApiaryTool.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/ApiaryTool.cmake" @ONLY)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/ApiaryTool.cmake"
        DESTINATION ${_apiary_cmakedir}
        COMPONENT ApiaryTool
    )
endif()

# Bundled Python scripts (stub aggregation + doc rendering) the helper
# functions invoke; consumers locate them via APIARY_SCRIPTS_DIR.
install(DIRECTORY scripts/ DESTINATION ${CMAKE_INSTALL_DATADIR}/apiary/scripts COMPONENT ApiaryTool)
# ApiaryRun.cmake ships alongside the helpers, not as an afterthought: the
# codegen custom commands invoke it by path (see APIARY_HELPERS_DIR), so an
# install missing it leaves every find_package(Apiary) consumer failing at
# build time with "Not a file: .../ApiaryRun.cmake".
install(FILES
    cmake/ApiaryHelpers.cmake
    cmake/ApiaryRun.cmake
    DESTINATION ${_apiary_cmakedir}
    COMPONENT ApiaryTool
)

set(APIARY_SCRIPTS_DIR "${CMAKE_INSTALL_DATADIR}/apiary/scripts")
configure_package_config_file(
    cmake/ApiaryConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/ApiaryConfig.cmake"
    INSTALL_DESTINATION ${_apiary_cmakedir}
    PATH_VARS APIARY_SCRIPTS_DIR
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/ApiaryConfigVersion.cmake"
    VERSION ${APIARY_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/ApiaryConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/ApiaryConfigVersion.cmake"
    # The binding-library helpers ApiaryConfig includes unconditionally; with
    # the annotations because <apiary/Python.hpp>, which they serve, is too.
    cmake/ApiaryBackend.cmake
    DESTINATION ${_apiary_cmakedir}
    COMPONENT ApiaryAnnotations
)

# --- Smoke tests ----------------------------------------------------------
# Phase-2 fixture suite. Each fixture is a small annotated header and the
# script asserts substrings in the IR dump. Phase 3 will replace this with
# golden-output diffs once the emitter output stabilizes.
if(EINSUMS_WITH_TESTS OR CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    enable_testing()
    # Probed up front: several suites below take the interpreter as an argument,
    # and a bare ``python3`` fallback does not exist on Windows.
    #
    # Point the search at the active conda env first. Without this hint CMake
    # can pick up the *base* env's interpreter while the developer is working in
    # a named env, so the tests would run against a different Python (and a
    # different set of installed packages) than the one on PATH.
    if(DEFINED ENV{CONDA_PREFIX} AND NOT DEFINED Python_ROOT_DIR)
        set(Python_ROOT_DIR "$ENV{CONDA_PREFIX}")
    endif()
    find_package(Python COMPONENTS Interpreter QUIET)
    # docutils backs the ``malformed-rest`` check (scripts/apiary_rest_check.py).
    # It ships with Sphinx and is pure Python, but it is not guaranteed, so probe
    # the interpreter the tests will actually use and gate the markup suite on
    # the answer. run_doc_lint.sh probes for itself and skips loudly.
    if(Python_EXECUTABLE)
        set(_apiary_test_py "${Python_EXECUTABLE}")
    else()
        set(_apiary_test_py "python3")
    endif()
    execute_process(COMMAND "${_apiary_test_py}" -c "import docutils"
                    RESULT_VARIABLE _apiary_docutils_rc OUTPUT_QUIET ERROR_QUIET)
    if(_apiary_docutils_rc EQUAL 0)
        set(APIARY_HAVE_DOCUTILS ON)
    else()
        set(APIARY_HAVE_DOCUTILS OFF)
    endif()

    # The smoke/golden/pyi suites drive the executable, so they only register
    # when it was built. doc_lint below is pure Python and runs either way.
    if(APIARY_BUILD_TOOL)
        # Suites that parse real headers (examples/mathx includes <cmath>) take
        # the system flags a consumer gets, from the helper a consumer calls.
        # In-tree, its builtin headers are those of the LLVM apiary is built
        # against. Copied now: a project that vendors Apiary calls the helper
        # again for itself.
        apiary_detect_toolchain(CXX_STANDARD 20)
        set(_apiary_test_system_flags ${APIARY_SYSTEM_FLAGS})
        add_test(NAME apiary_phase2_smoke
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_smoke.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        # A parse error fails every mode unless --allow-parse-errors, and the
        # builtin headers are found by default, or named when they are missing.
        add_test(NAME apiary_parse_errors
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_parse_errors.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        add_test(NAME apiary_phase3_golden
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_golden.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
                    pybind11
        )
        # The same fixtures under --target nanobind, against their own goldens.
        # Text only, so it needs no nanobind install and always registers.
        add_test(NAME apiary_nanobind_golden
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_golden.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
                    nanobind
        )
        # .pyi golden suite — diffs the generated stub for each fixture
        # against a committed golden. Catches drift in per-instantiation
        # type resolution, docstring extraction, property merge, etc.
        add_test(NAME apiary_pyi_golden
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_pyi_golden.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
                    "${_apiary_test_py}"
        )
        # Sharded emission (--max-defs-per-tu / --plan): asserts plan==emit,
        # multiple balanced shards, the dispatcher wiring, and that no binding
        # is dropped or duplicated relative to the single-TU output.
        add_test(NAME apiary_shard
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_shard.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        # --no-format: the unformatted TU (single and sharded) carries the same
        # code; given a clang-format of apiary's own LLVM, formatting it
        # reproduces the formatted output byte for byte.
        find_program(APIARY_CLANG_FORMAT clang-format HINTS "${LLVM_TOOLS_BINARY_DIR}")
        add_test(NAME apiary_no_format
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_no_format.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
                    "$<$<BOOL:${APIARY_CLANG_FORMAT}>:${APIARY_CLANG_FORMAT}>"
        )
        # The examples/mathx docs pipeline end to end (C++ + Python frontends ->
        # merge -> render with content). Needs the binary; the Python pipeline
        # runs the bundled scripts.
        add_test(NAME apiary_example_mathx
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_example_mathx.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
                    "$<IF:$<BOOL:${Python_EXECUTABLE}>,${Python_EXECUTABLE},python3>"
                    ${_apiary_test_system_flags}
        )
        # Compile check: the generated binding TU must actually compile. Every
        # other suite asks whether the output CHANGED or whether it parses as
        # Python; none asks the question the C++ half exists to answer, and two
        # defects here were found only by hand-compiling an emitted expression.
        # Needs pybind11 and the Python headers, same as apiary_examples.
        if(Python_EXECUTABLE)
            execute_process(
                COMMAND "${Python_EXECUTABLE}" -c
                        "import pybind11, sysconfig; print(pybind11.get_include()); print(sysconfig.get_paths()['include'])"
                OUTPUT_VARIABLE _apiary_cc_includes
                RESULT_VARIABLE _apiary_cc_rc
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET
            )
            if(_apiary_cc_rc EQUAL 0)
                string(REPLACE "\n" ";" _apiary_cc_list "${_apiary_cc_includes}")
                list(GET _apiary_cc_list 0 _apiary_pybind_include)
                list(GET _apiary_cc_list 1 _apiary_python_include)
                # Fuzz suite: random-but-valid annotated headers held to the same
                # three assertions as the corpus (emits, compiles, stub parses).
                # The corpus is what someone thought to write down; this covers
                # the combinations nobody would enumerate. Fixed seed so ctest
                # is stable and any red run is reproducible - override with
                # APIARY_FUZZ_SEED / APIARY_FUZZ_COUNT to search.
                add_test(NAME apiary_fuzz
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_fuzz.sh"
                            "$<TARGET_FILE:apiary>"
                            "${CMAKE_CURRENT_SOURCE_DIR}/include"
                            "${_apiary_test_py}"
                            "${CMAKE_CXX_COMPILER}"
                            "${_apiary_pybind_include}"
                            "${_apiary_python_include}"
                )
                # Three clang invocations per header, each pulling in pybind11.
                set_tests_properties(apiary_fuzz PROPERTIES TIMEOUT 900)
                add_test(NAME apiary_compile_check
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_compile_check.sh"
                            "$<TARGET_FILE:apiary>"
                            "${CMAKE_CURRENT_SOURCE_DIR}/include"
                            "${CMAKE_CXX_COMPILER}"
                            "${_apiary_python_include}"
                            pybind11
                            "${_apiary_pybind_include}"
                )
                # One clang invocation per fixture, each pulling in the whole of
                # pybind11 - slower than the text-diffing suites by a lot.
                set_tests_properties(apiary_compile_check PROPERTIES TIMEOUT 600)

            else()
                message(STATUS "apiary: pybind11 not importable - skipping apiary_compile_check test")
            endif()

            # The same check under --target nanobind, against nanobind's headers.
            execute_process(
                COMMAND "${Python_EXECUTABLE}" -c
                        "import nanobind, sysconfig; print(nanobind.include_dir()); print(sysconfig.get_paths()['include'])"
                OUTPUT_VARIABLE _apiary_nb_includes
                RESULT_VARIABLE _apiary_nb_rc
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET
            )
            if(_apiary_nb_rc EQUAL 0)
                string(REPLACE "\n" ";" _apiary_nb_list "${_apiary_nb_includes}")
                list(GET _apiary_nb_list 0 _apiary_nanobind_include)
                list(GET _apiary_nb_list 1 _apiary_nb_python_include)
                add_test(NAME apiary_nanobind_compile_check
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_compile_check.sh"
                            "$<TARGET_FILE:apiary>"
                            "${CMAKE_CURRENT_SOURCE_DIR}/include"
                            "${CMAKE_CXX_COMPILER}"
                            "${_apiary_nb_python_include}"
                            nanobind
                            "${_apiary_nanobind_include}"
                )
                set_tests_properties(apiary_nanobind_compile_check PROPERTIES TIMEOUT 600)
            else()
                message(STATUS "apiary: nanobind not importable - skipping apiary_nanobind_compile_check test")
            endif()
        endif()
        # Property suite: invariants across the WHOLE fixture corpus rather
        # than one golden per input - the binding and the stub must describe
        # the same API, emission must be reproducible, and header order must
        # not change the result. None of those show up as a golden diff.
        add_test(NAME apiary_properties
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_properties.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
                    "${_apiary_test_py}"
        )
        # Diagnostics suite: the emitters can now report what they could not
        # represent. Pins the messages (their wording IS the product), the
        # severity policy, and that a bad --diagnostic spec is refused before
        # anything is written.
        add_test(NAME apiary_diagnostics
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_diagnostics.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        # Symbol-ID stability: a library that versions its ABI behind an inline
        # namespace must not renumber every documentation symbol_id when it
        # bumps that namespace. Compares the fixture against itself with the
        # inline namespace removed, so the assertion is an equality rather than
        # a committed list of IDs that could rot into agreeing with the bug.
        add_test(NAME apiary_symbol_ids
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_symbol_ids.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        # Doc-markup suite: pins the reST the Doxygen converter produces for
        # tests/fixtures/rest_shapes.hpp, both as text and as doc_lint's
        # ``malformed-rest`` diagnostics. This is the gate that turns a doc
        # comment that converts to invalid reST into a failure HERE, naming the
        # header, instead of a docutils warning about a generated file at the
        # far end of the docs build.
        if(APIARY_HAVE_DOCUTILS)
            add_test(NAME apiary_doc_markup
                COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_doc_markup.sh"
                        "$<TARGET_FILE:apiary>"
                        "${CMAKE_CURRENT_SOURCE_DIR}/include"
                        "${_apiary_test_py}"
            )
        else()
            message(STATUS "apiary: docutils not importable - skipping apiary_doc_markup test")
        endif()
        # Sphinx build-check: the rendered Python API reST must build with
        # ``sphinx-build -W -n`` (warnings = errors, nitpicky xrefs). Only
        # registered when sphinx-build is available (CI installs it); skipped
        # otherwise so the suite still runs without Sphinx.
        find_program(APIARY_SPHINX_BUILD sphinx-build)
        if(APIARY_SPHINX_BUILD)
            add_test(NAME apiary_sphinx_check
                COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_sphinx_check.sh"
                        "$<TARGET_FILE:apiary>"
                        "${CMAKE_CURRENT_SOURCE_DIR}/include"
                        "${APIARY_SPHINX_BUILD}"
                        "$<IF:$<BOOL:${Python_EXECUTABLE}>,${Python_EXECUTABLE},python3>"
                        ${_apiary_test_system_flags}
            )
        endif()
        # Per-entity C++ site renderer (apiary_render_cpp_site.py): page
        # inventory, overload-set merge, const/non-const distinctness, and a
        # ``sphinx-build -W -n`` build when Sphinx is available (the script
        # skips the build step when the sphinx-build argument is empty).
        add_test(NAME apiary_cpp_site
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_cpp_site.sh"
                    "$<TARGET_FILE:apiary>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/include"
                    "$<IF:$<BOOL:${Python_EXECUTABLE}>,${Python_EXECUTABLE},python3>"
                    "$<IF:$<BOOL:${APIARY_SPHINX_BUILD}>,${APIARY_SPHINX_BUILD},>"
        )
        # The C++ reference generator (apiary_gen_cpp_docs.py): one parse per
        # module through a generated umbrella, the per-header fallback for a
        # module whose headers do not compile together, the header-layout
        # split, and output that does not depend on --jobs.
        add_test(NAME apiary_gen_cpp_docs
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gen_cpp_docs.sh"
                    "$<TARGET_FILE:apiary>"
                    "$<IF:$<BOOL:${Python_EXECUTABLE}>,${Python_EXECUTABLE},python3>"
        )

        # examples/ built against the *install tree*, as a consumer would. This
        # is the only coverage of apiary_detect_toolchain / apiary_add_bindings /
        # apiary_aggregate_extension - the suites above all drive the binary
        # directly and exercise none of the CMake plumbing. Needs pybind11 and a
        # Python with development headers, so it registers only when both are
        # present and skips quietly otherwise.
        if(Python_EXECUTABLE)
            execute_process(
                COMMAND "${Python_EXECUTABLE}" -c "import pybind11"
                RESULT_VARIABLE _apiary_no_pybind11
                OUTPUT_QUIET ERROR_QUIET
            )
            if(_apiary_no_pybind11 EQUAL 0)
                add_test(NAME apiary_examples
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_examples.sh"
                            "${CMAKE_CURRENT_SOURCE_DIR}"
                            "${CMAKE_CURRENT_BINARY_DIR}"
                            "${CMAKE_COMMAND}"
                            "${Python_EXECUTABLE}"
                            "${CMAKE_GENERATOR}"
                            "$<IF:$<BOOL:${CMAKE_BUILD_TYPE}>,${CMAKE_BUILD_TYPE},Release>"
                            "${CMAKE_C_COMPILER}"
                            "${CMAKE_CXX_COMPILER}"
                )
                # Builds two extensions from scratch; well past the 1500s default
                # on a cold CI runner is unlikely, but the codegen is not fast.
                set_tests_properties(apiary_examples PROPERTIES TIMEOUT 900)
                # Single-entry dispatch, run: binds the fast_dispatch fixture, builds it
                # with pybind11_add_module, and checks each dispatched name against its
                # ordered-search twin from Python.
                add_test(NAME apiary_fast_dispatch
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_fast_dispatch.sh"
                            "$<TARGET_FILE:apiary>"
                            "${CMAKE_CURRENT_SOURCE_DIR}/include"
                            "${Python_EXECUTABLE}"
                            "${CMAKE_COMMAND}"
                            "${CMAKE_GENERATOR}"
                            "$<IF:$<BOOL:${CMAKE_BUILD_TYPE}>,${CMAKE_BUILD_TYPE},Release>"
                            "${CMAKE_C_COMPILER}"
                            "${CMAKE_CXX_COMPILER}"
                )
                # Drops modules from a built consumer and rebuilds the same
                # tree; its stubs and docs must lose the removed modules. Same
                # installed-Apiary setup, and the same requirements, as above.
                add_test(NAME apiary_module_removal
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_module_removal.sh"
                            "${CMAKE_CURRENT_SOURCE_DIR}"
                            "${CMAKE_CURRENT_BINARY_DIR}"
                            "${CMAKE_COMMAND}"
                            "${Python_EXECUTABLE}"
                            "${CMAKE_GENERATOR}"
                            "$<IF:$<BOOL:${CMAKE_BUILD_TYPE}>,${CMAKE_BUILD_TYPE},Release>"
                            "${CMAKE_C_COMPILER}"
                            "${CMAKE_CXX_COMPILER}"
                )
                set_tests_properties(apiary_module_removal PROPERTIES TIMEOUT 900)
                # Every fixture bound into one extension, built, imported and
                # called (tests/runtime), with its stubs checked by stubtest
                # when mypy and numpy are importable.
                add_test(NAME apiary_pybind11_runtime
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_runtime.sh"
                            "${CMAKE_CURRENT_SOURCE_DIR}"
                            "${CMAKE_CURRENT_BINARY_DIR}"
                            "${CMAKE_COMMAND}"
                            "${Python_EXECUTABLE}"
                            "${CMAKE_GENERATOR}"
                            "${CMAKE_C_COMPILER}"
                            "${CMAKE_CXX_COMPILER}"
                            pybind11
                )
                set_tests_properties(apiary_pybind11_runtime PROPERTIES TIMEOUT 1800)
                # apiary_find_backend called from two sibling directories: the second
                # sees the library's command but not its version variable, and must
                # find it again rather than fail its version checks. Configure only.
                add_test(NAME apiary_backend_sibling
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_backend_sibling.sh"
                            "${CMAKE_CURRENT_SOURCE_DIR}"
                            "${CMAKE_COMMAND}"
                            "${Python_EXECUTABLE}"
                            "${CMAKE_GENERATOR}"
                            "${CMAKE_CXX_COMPILER}"
                )
            else()
                message(STATUS "apiary: pybind11 not importable - skipping apiary_examples, apiary_module_removal, apiary_backend_sibling and apiary_pybind11_runtime tests")
            endif()

            # The same examples and the same test scripts, built against
            # nanobind: the end-to-end proof that both backends bind one header
            # to one Python behavior.
            execute_process(
                COMMAND "${Python_EXECUTABLE}" -c "import nanobind"
                RESULT_VARIABLE _apiary_no_nanobind
                OUTPUT_QUIET ERROR_QUIET
            )
            if(_apiary_no_nanobind EQUAL 0)
                add_test(NAME apiary_nanobind_examples
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_examples.sh"
                            "${CMAKE_CURRENT_SOURCE_DIR}"
                            "${CMAKE_CURRENT_BINARY_DIR}"
                            "${CMAKE_COMMAND}"
                            "${Python_EXECUTABLE}"
                            "${CMAKE_GENERATOR}"
                            "$<IF:$<BOOL:${CMAKE_BUILD_TYPE}>,${CMAKE_BUILD_TYPE},Release>"
                            "${CMAKE_C_COMPILER}"
                            "${CMAKE_CXX_COMPILER}"
                            nanobind
                )
                set_tests_properties(apiary_nanobind_examples PROPERTIES TIMEOUT 900)
                # The same examples as one stable-ABI (abi3) extension each, the
                # build that serves every Python from 3.12 on. The emitted code
                # then compiles under Py_LIMITED_API, which forbids reaching into
                # PyTypeObject; below 3.12 nanobind builds an ordinary extension
                # and the runner says so rather than checking for abi3.
                add_test(NAME apiary_nanobind_stable_abi_examples
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_examples.sh"
                            "${CMAKE_CURRENT_SOURCE_DIR}"
                            "${CMAKE_CURRENT_BINARY_DIR}"
                            "${CMAKE_COMMAND}"
                            "${Python_EXECUTABLE}"
                            "${CMAKE_GENERATOR}"
                            "$<IF:$<BOOL:${CMAKE_BUILD_TYPE}>,${CMAKE_BUILD_TYPE},Release>"
                            "${CMAKE_C_COMPILER}"
                            "${CMAKE_CXX_COMPILER}"
                            nanobind
                            STABLE_ABI
                )
                set_tests_properties(apiary_nanobind_stable_abi_examples PROPERTIES TIMEOUT 900)
                # The runtime suite again under nanobind: one header, one behavior.
                add_test(NAME apiary_nanobind_runtime
                    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_runtime.sh"
                            "${CMAKE_CURRENT_SOURCE_DIR}"
                            "${CMAKE_CURRENT_BINARY_DIR}"
                            "${CMAKE_COMMAND}"
                            "${Python_EXECUTABLE}"
                            "${CMAKE_GENERATOR}"
                            "${CMAKE_C_COMPILER}"
                            "${CMAKE_CXX_COMPILER}"
                            nanobind
                )
                set_tests_properties(apiary_nanobind_runtime PROPERTIES TIMEOUT 1800)
            else()
                message(STATUS "apiary: nanobind not importable - skipping apiary_nanobind_examples and apiary_nanobind_runtime tests")
            endif()

            # The examples again, free-threaded (APIARY_FREE_THREADED), on a free-threaded
            # Python: importing each must leave the GIL off. The Python apiary itself is tested
            # with has a GIL, so this one is named separately, with pybind11 and nanobind
            # installed in it.
            set(APIARY_TEST_FREE_THREADED_PYTHON "" CACHE FILEPATH
                "A free-threaded Python (3.13t or newer, with pybind11 and nanobind) to build and import the examples with; empty skips the test")
            if(APIARY_TEST_FREE_THREADED_PYTHON)
                foreach(_apiary_ft_backend IN ITEMS pybind11 nanobind)
                    add_test(NAME apiary_${_apiary_ft_backend}_free_threaded_examples
                        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_examples.sh"
                                "${CMAKE_CURRENT_SOURCE_DIR}"
                                "${CMAKE_CURRENT_BINARY_DIR}"
                                "${CMAKE_COMMAND}"
                                "${APIARY_TEST_FREE_THREADED_PYTHON}"
                                "${CMAKE_GENERATOR}"
                                "$<IF:$<BOOL:${CMAKE_BUILD_TYPE}>,${CMAKE_BUILD_TYPE},Release>"
                                "${CMAKE_C_COMPILER}"
                                "${CMAKE_CXX_COMPILER}"
                                ${_apiary_ft_backend}
                                FREE_THREADED
                    )
                    set_tests_properties(apiary_${_apiary_ft_backend}_free_threaded_examples PROPERTIES TIMEOUT 900)
                endforeach()
            endif()

            # The examples again with MSVC's cl.exe, on Windows. The suites above
            # compile with the compiler apiary was built with, which on Windows is
            # clang-cl, and generated code that clang accepts is not code cl.exe
            # accepts: nanobind's adapters once deduced a noexcept after a pack,
            # which cl.exe refuses (C3547). conda-forge's compilers, and so a
            # consumer's build there, are cl.exe. Registers when cl.exe is on PATH,
            # as it is in the CI job's MSVC developer environment, which also gives
            # apiary's libclang the INCLUDE paths a cl.exe build cannot be probed for.
            if(WIN32)
                find_program(APIARY_MSVC_CL cl)
                if(APIARY_MSVC_CL)
                    foreach(_apiary_msvc_backend pybind11 nanobind)
                        if(_apiary_msvc_backend STREQUAL "pybind11")
                            set(_apiary_msvc_ok ${_apiary_no_pybind11})
                        else()
                            set(_apiary_msvc_ok ${_apiary_no_nanobind})
                        endif()
                        if(_apiary_msvc_ok EQUAL 0)
                            add_test(NAME apiary_msvc_${_apiary_msvc_backend}_examples
                                COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_examples.sh"
                                        "${CMAKE_CURRENT_SOURCE_DIR}"
                                        "${CMAKE_CURRENT_BINARY_DIR}"
                                        "${CMAKE_COMMAND}"
                                        "${Python_EXECUTABLE}"
                                        "${CMAKE_GENERATOR}"
                                        "$<IF:$<BOOL:${CMAKE_BUILD_TYPE}>,${CMAKE_BUILD_TYPE},Release>"
                                        "${APIARY_MSVC_CL}"
                                        "${APIARY_MSVC_CL}"
                                        ${_apiary_msvc_backend}
                            )
                            set_tests_properties(apiary_msvc_${_apiary_msvc_backend}_examples PROPERTIES TIMEOUT 900)
                        endif()
                    endforeach()
                else()
                    message(STATUS "apiary: cl.exe not on PATH - skipping apiary_msvc_*_examples tests")
                endif()
            endif()
        endif()
    endif()
    # apiary_doc_lint.py: doc-quality validator over the docs-JSON IR. Pure Python,
    # so it needs no apiary binary — it diffs diagnostics for a seeded-drift
    # fixture against a golden. Prefer a CMake-found interpreter, else python3.
    add_test(NAME apiary_doc_lint
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_doc_lint.sh"
                "$<IF:$<BOOL:${Python_EXECUTABLE}>,${Python_EXECUTABLE},python3>"
    )
    # apiary_detect_toolchain(): which Clang builtin headers it hands apiary.
    # Pure CMake against stand-in executables, which are shell scripts, and
    # execute_process cannot run a shell script on Windows.
    if(NOT WIN32)
        add_test(NAME apiary_detect_toolchain
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_detect_toolchain.sh"
                    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_COMMAND}"
        )
    endif()
    # The ApiaryAnnotations and ApiaryTool install components: disjoint, adding
    # up to a full install, and each what find_package(Apiary) expects. Pure
    # CMake, so it runs on every platform and with or without the tool.
    add_test(NAME apiary_install_components
        COMMAND "${CMAKE_COMMAND}"
                "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
                "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/install-components"
                "-DTOOL=${APIARY_BUILD_TOOL}"
                "-DGENERATOR=${CMAKE_GENERATOR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_install_components.cmake"
    )
    # apiary_aggregate_stubs.py: merges only the fragments it is named and prunes
    # the stubs it no longer writes. Pure Python, like the doc_lint suite.
    add_test(NAME apiary_aggregate_stubs
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_aggregate_stubs.sh"
                "$<IF:$<BOOL:${Python_EXECUTABLE}>,${Python_EXECUTABLE},python3>"
    )
    # Static Python frontend: apiary_py_extract.py -> apiary_merge_docs_json.py ->
    # apiary_render_docs_rst.py. Pure Python (a committed C++-origin fragment fixture
    # stands in for the C++ tool), so it runs without the apiary binary. Asserts
    # on the structured docs.json plus one loose end-to-end .rst presence check.
    add_test(NAME apiary_py_extract
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_py_extract.sh"
                "$<IF:$<BOOL:${Python_EXECUTABLE}>,${Python_EXECUTABLE},python3>"
    )
endif()
