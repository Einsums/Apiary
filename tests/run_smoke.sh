#!/usr/bin/env bash
# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
#
# Phase-2 smoke runner. Drives each fixture under tests/fixtures/ through
# apiary and checks the IR dump for a hand-written set of
# substring assertions. Phase 3 will replace this with golden-output diffs
# once the emitter output stabilizes.
#
# Invocation:
#     run_smoke.sh <apiary-binary> <annotations-include-dir>

set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "usage: $0 <apiary-binary> <annotations-include-dir>" >&2
    exit 64
fi

readonly TOOL="$1"
readonly INCLUDE_DIR="$2"
readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly FIXTURE_DIR="${SCRIPT_DIR}/fixtures"

# --version names apiary's own version, as CMakeLists.txt sets it, and the LLVM
# it was built against.
expected_version="$(sed -nE 's/^set\(APIARY_VERSION ([0-9.]+)\)$/\1/p' "${SCRIPT_DIR}/../CMakeLists.txt")"
version_line="$("${TOOL}" --version)"
[[ "${version_line}" =~ ^apiary\ ${expected_version//./\\.}\ \(LLVM\ [0-9]+\.[0-9]+\.[0-9]+.*\)$ ]] \
    || { echo "FAIL: --version printed '${version_line}', expected 'apiary ${expected_version} (LLVM <version>)'" >&2; exit 1; }

run_tool() {
    # The fixtures are self-contained, so -nostdinc++ costs them nothing, and
    # a parse error writes no IR: say why rather than fail every assertion.
    local err
    err="$(mktemp)"
    "${TOOL}" --dump-ir "$1" -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" 2>"${err}" \
        || { cat "${err}" >&2; rm -f "${err}"; echo "FAIL: apiary could not parse $1" >&2; exit 1; }
    rm -f "${err}"
}

assert_contains() {
    local fixture="$1" pattern="$2" output="$3"
    if ! grep -qE -- "${pattern}" <<<"${output}"; then
        echo "FAIL ${fixture}: missing pattern: ${pattern}" >&2
        echo "--- output ---" >&2
        printf '%s\n' "${output}" >&2
        exit 1
    fi
}

assert_absent() {
    local fixture="$1" pattern="$2" output="$3"
    if grep -qE -- "${pattern}" <<<"${output}"; then
        echo "FAIL ${fixture}: forbidden pattern present: ${pattern}" >&2
        echo "--- output ---" >&2
        printf '%s\n' "${output}" >&2
        exit 1
    fi
}

# ---- simple_class.hpp ------------------------------------------------------
out="$(run_tool "${FIXTURE_DIR}/simple_class.hpp")"
assert_contains simple_class 'class einsums::fixture::Shape'                     "${out}"
assert_contains simple_class '@expose'                                           "${out}"
assert_contains simple_class '@rename\(PyShape\)'                                "${out}"
assert_contains simple_class '@nocopy'                                           "${out}"
assert_contains simple_class 'method Shape \[ctor\]'                             "${out}"
assert_contains simple_class 'method rank.* \[const\]'                           "${out}"
assert_contains simple_class '@rvp\(reference_internal\)'                        "${out}"
assert_contains simple_class 'method operator== \[op\]'                          "${out}"
assert_contains simple_class '@operator\(__eq__\)'                               "${out}"
assert_contains simple_class 'method get_dim'                                    "${out}"
assert_contains simple_class '@getter\(dim\)'                                    "${out}"
assert_contains simple_class '@setter\(dim\)'                                    "${out}"
assert_contains simple_class 'field public_field: int'                           "${out}"
assert_contains simple_class '@hide'                                             "${out}"
assert_contains simple_class 'property dim: int \[rw\]'                          "${out}"

# ---- free_functions.hpp ----------------------------------------------------
out="$(run_tool "${FIXTURE_DIR}/free_functions.hpp")"
assert_contains free_functions 'function einsums::fixture::add: int\(int a, int b\)' "${out}"
assert_contains free_functions 'py: \(a: int, b: int\) -> int'                       "${out}"
assert_contains free_functions 'function einsums::fixture::scaled_add'               "${out}"
assert_contains free_functions 'int scale = 1'                                       "${out}"
assert_contains free_functions 'scale: int = 1'                                      "${out}"
assert_contains free_functions '@rvp\(move\)'                                        "${out}"
assert_contains free_functions 'function einsums::fixture::heavy_compute'            "${out}"
assert_contains free_functions 'py: \(seed: float\) -> float'                        "${out}"
assert_contains free_functions '@release_gil'                                        "${out}"
assert_absent   free_functions 'should_not_appear'                                   "${out}"

# ---- enums.hpp -------------------------------------------------------------
out="$(run_tool "${FIXTURE_DIR}/enums.hpp")"
assert_contains enums 'enum class einsums::fixture::Layout'                      "${out}"
assert_contains enums 'RowMajor = 0'                                             "${out}"
assert_contains enums 'ColumnMajor = 1'                                          "${out}"
assert_contains enums 'enum einsums::fixture::Severity'                          "${out}"
assert_contains enums 'Info = 0'                                                 "${out}"
assert_contains enums 'Warning = 1'                                              "${out}"
assert_contains enums 'class einsums::fixture::Engine'                           "${out}"
assert_contains enums 'enum class einsums::fixture::Engine::State'               "${out}"
assert_contains enums 'py: int'                                                  "${out}"

# ---- namespace_module.hpp --------------------------------------------------
out="$(run_tool "${FIXTURE_DIR}/namespace_module.hpp")"
assert_contains namespace_module 'function einsums::fixture::graph::inherited'   "${out}"
assert_contains namespace_module 'submodule: graph$'                             "${out}"
assert_contains namespace_module 'function einsums::fixture::graph::overridden'  "${out}"
assert_contains namespace_module 'submodule: graph\.ops$'                        "${out}"
assert_contains namespace_module 'function einsums::fixture::top_level'          "${out}"

# ---- inheritance.hpp (docs graph: symbol_id + relationship edges) ----------
# Asserts on --emit-docs-json (not the IR dump): the docs graph — stable USR
# symbol_ids plus inheritsFrom / overrides / memberOf edges — lives in the JSON,
# which is the contract the merge stage and renderer consume.
djson="$("${TOOL}" --emit-docs-json --module einsums "${FIXTURE_DIR}/inheritance.hpp" \
    -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" 2>/dev/null || true)"
assert_contains inheritance '"symbol_id": "c\+\+:c:@N@einsums@N@fixture@S@BlockTensor"' "${djson}"
assert_contains inheritance '"kind": "inheritsFrom"'                                    "${djson}"
assert_contains inheritance '"kind": "overrides"'                                       "${djson}"
assert_contains inheritance '"kind": "memberOf"'                                        "${djson}"
# Availability: @since on the class, @deprecated + note on a method.
assert_contains inheritance '"since": "1.0.0"'                                          "${djson}"
assert_contains inheritance '"deprecated": true'                                        "${djson}"
assert_contains inheritance 'Use ``len\(tensor\)`` instead\.'                           "${djson}"

# ---- --source-include is separator-insensitive -----------------------------
# The module-header filter compares the SourceManager's filename against the
# --source-include value. That name is normalized to the platform's native
# separator, so on Windows it comes back with backslashes while the flag always
# carries the forward-slash form. Comparing raw strings matched nothing there,
# and apiary emitted a valid but EMPTY module - a clean parse, exit 0, and no
# bindings, which compiles and imports so nothing downstream notices.
#
# Both spellings must select the same declarations. This reproduces on any
# platform (the mismatch is what matters, not which side has the backslash), so
# it guards the Windows behavior from Linux and macOS too.
fwd="$("${TOOL}" --target pybind11 --module einsums --register-function reg --source-include 'fixtures/simple_class.hpp' \
    "${FIXTURE_DIR}/simple_class.hpp" -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" 2>/dev/null || true)"
bwd="$("${TOOL}" --target pybind11 --module einsums --register-function reg --source-include 'fixtures\simple_class.hpp' \
    "${FIXTURE_DIR}/simple_class.hpp" -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" 2>/dev/null || true)"
assert_contains source_include_fwd 'py::class_' "${fwd}"
assert_contains source_include_bwd 'py::class_' "${bwd}"
# Compare the binding bodies only. The generated #include line echoes the
# --source-include spelling verbatim, so the two outputs differ there by
# design; what must agree is which declarations got bound.
fwd_body="$(grep -v '^#include' <<<"${fwd}")"
bwd_body="$(grep -v '^#include' <<<"${bwd}")"
if [[ "${fwd_body}" != "${bwd_body}" ]]; then
    echo "FAIL: --source-include is separator-sensitive; forward- and back-slash forms bound different declarations" >&2
    diff <(printf '%s\n' "${fwd_body}") <(printf '%s\n' "${bwd_body}") >&2 || true
    exit 1
fi

# ---- an empty module is an error, and writes nothing ----------------------
# A module that binds nothing still compiles, links, and imports, so it passes
# every downstream check while exposing nothing. It must fail loudly instead,
# and must not leave a plausible-looking artifact behind for the next build step
# to consume. A --source-include that matches no declaration is the shortest way
# to provoke it - and is exactly how this manifested on Windows.
empty_out="$(mktemp)"
rm -f "${empty_out}"
if "${TOOL}" --register-function reg --module einsums --output "${empty_out}" \
        --source-include 'NO/Such.hpp' "${FIXTURE_DIR}/simple_class.hpp" \
        -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" >/dev/null 2>"${empty_out}.err"; then
    echo "FAIL: empty module should exit non-zero" >&2
    exit 1
fi
[[ -f "${empty_out}" ]] && { echo "FAIL: empty module must not write an output file" >&2; exit 1; }
assert_contains empty_module 'no bindings were generated'                 "$(cat "${empty_out}.err")"
# The diagnostic has to name the cause, not just the symptom: this is the line
# that turns "no .pyi fragments found" into a one-read diagnosis.
assert_contains empty_module 'rejected by the --source-include filter'    "$(cat "${empty_out}.err")"
assert_contains empty_module 'NO/Such\.hpp'                               "$(cat "${empty_out}.err")"

# --allow-empty is the documented escape hatch and must still emit.
if ! "${TOOL}" --register-function reg --module einsums --output "${empty_out}" --allow-empty \
        --source-include 'NO/Such.hpp' "${FIXTURE_DIR}/simple_class.hpp" \
        -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" >/dev/null 2>&1; then
    echo "FAIL: --allow-empty should succeed on an empty module" >&2
    exit 1
fi
[[ -f "${empty_out}" ]] || { echo "FAIL: --allow-empty should still write the TU" >&2; exit 1; }
rm -f "${empty_out}" "${empty_out}.err"

# ---- the command line ------------------------------------------------------
fx=("${FIXTURE_DIR}/simple_class.hpp" -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}")

# The exit status and stderr of one run that must be refused before parsing.
refused() {
    local label="$1" pattern="$2"; shift 2
    local err rc
    err="$("${TOOL}" "$@" 2>&1 >/dev/null)" && rc=0 || rc=$?
    [[ ${rc} -eq 2 ]] || { echo "FAIL ${label}: exit ${rc}, expected 2" >&2; printf '%s\n' "${err}" >&2; exit 1; }
    assert_contains "${label}" "${pattern}" "${err}"
}

# nanobind is the default library, and pybind11 is one flag away.
out="$("${TOOL}" --module smoke "${fx[@]}" 2>/dev/null)"
assert_contains default_target 'NB_MODULE\(smoke, m\)' "${out}"
out="$("${TOOL}" --target pybind11 --module smoke "${fx[@]}" 2>/dev/null)"
assert_contains pybind11_target 'PYBIND11_MODULE\(smoke, m[,)]' "${out}"

# A binding or a docs JSON names its module; nothing defaults it.
refused no_module '--module is required' "${fx[@]}"
refused no_module_docs '--module is required' --emit-docs-json "${fx[@]}"

# Two modes at once: the first one tested used to win without a word.
refused two_modes 'choose one of --dump-ir and --emit-docs-json' --dump-ir --emit-docs-json "${fx[@]}"
refused three_modes 'choose one of --report-defs, --emit-cpp-docs-json and --dump-ir' \
    --report-defs --emit-cpp-docs-json --module m -dump-ir "${fx[@]}"
refused early_mode 'choose one of --list-diagnostics and --print-resource-dir' \
    --list-diagnostics --print-resource-dir
# Turned off explicitly, a mode is not a mode; after --, a flag is clang's.
"${TOOL}" --dump-ir=false --emit-docs-json --module m "${fx[@]}" >/dev/null 2>&1 \
    || { echo "FAIL: --dump-ir=false counted as a mode" >&2; exit 1; }
"${TOOL}" --dump-ir "${FIXTURE_DIR}/simple_class.hpp" -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" -DX=--emit-docs-json \
    >/dev/null 2>&1 || { echo "FAIL: a compiler argument after -- counted as a mode" >&2; exit 1; }

# An option the mode does not read is refused, not dropped.
refused stub_with_docs '--stub-output does nothing with --emit-docs-json' \
    --emit-docs-json --module m --stub-output x.pyi "${fx[@]}"
refused num_tu_with_dump '--num-tu does nothing with --dump-ir' --dump-ir --num-tu 2 "${fx[@]}"
refused module_with_dump '--module does nothing with --dump-ir' --dump-ir --module m "${fx[@]}"
refused undocumented_with_binding '--report-undocumented does nothing when emitting a binding' \
    --module m --report-undocumented "${fx[@]}"
refused register_with_report '--register-function does nothing with --report-defs' \
    --report-defs --register-function reg "${fx[@]}"

echo "OK: all Phase-2 fixtures pass"
