#!/usr/bin/env bash
# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
#
# Builds every binding fixture into one extension, imports it and calls it.
#
# The golden suites check the text apiary writes, and the compile check only
# that it compiles. This builds what a consumer builds: tests/runtime is a
# project that binds each fixture with apiary_add_bindings against an
# *installed* Apiary and assembles them with apiary_aggregate_extension into
# one package, apiary_runtime. Then:
#
#   1. no fixture's C++ or Python name is in another fixture
#      (check_unique_names.py), since they share one namespace and one module;
#   2. the extension leaves no einsums:: symbol undefined (a macOS extension
#      links with -undefined dynamic_lookup, so one would surface only when
#      called);
#   3. check_runtime.py calls the bindings and checks what they do;
#   4. stubtest holds the merged stubs to the built module (run_stubtest.py),
#      when mypy and numpy are importable.
#
# Debug, because pybind11 turns on LTO in a release build, and an LTO object
# is bitcode the symbol check cannot read.
#
# Invocation:
#     run_runtime.sh <source-dir> <build-dir> <cmake> <python> <generator> \
#                    <c-compiler> <cxx-compiler> <pybind11|nanobind>

set -euo pipefail

if [[ $# -ne 8 ]]; then
    echo "usage: $0 <source-dir> <build-dir> <cmake> <python> <generator>" \
         "<c-compiler> <cxx-compiler> <pybind11|nanobind>" >&2
    exit 64
fi

readonly SRC="$1"
readonly BUILD="$2"
readonly CMAKE="$3"
readonly PY="$4"
readonly GENERATOR="$5"
readonly CC_="$6"
readonly CXX_="$7"
readonly BACKEND="$8"

fail() { echo "FAIL [${BACKEND}]: $*" >&2; exit 1; }

case "${BACKEND}" in
    nanobind) backend_dir="$("${PY}" -c 'import nanobind; print(nanobind.cmake_dir())')" || fail "nanobind not importable" ;;
    pybind11) backend_dir="$("${PY}" -c 'import pybind11; print(pybind11.get_cmake_dir())')" || fail "pybind11 not importable" ;;
    *) echo "unknown backend '${BACKEND}' (expected pybind11 or nanobind)" >&2; exit 64 ;;
esac

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

# Under Git Bash a native cmake.exe or python.exe needs the C:/... form of a
# path, and MSYS never rewrites one in an environment variable.
native() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi
}

readonly PREFIX="${WORK}/prefix"
readonly BIN="${WORK}/build"
readonly RUNTIME="${SRC}/tests/runtime"

"${CMAKE}" --install "${BUILD}" --prefix "$(native "${PREFIX}")" >/dev/null || fail "install failed"

"${CMAKE}" -S "$(native "${RUNTIME}")" -B "$(native "${BIN}")" \
    -G "${GENERATOR}" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER="${CC_}" \
    -DCMAKE_CXX_COMPILER="${CXX_}" \
    -DCMAKE_PREFIX_PATH="$(native "${PREFIX}");${backend_dir}" \
    -DPython_EXECUTABLE="${PY}" \
    -DAPIARY_BACKEND="${BACKEND}" \
    >"${WORK}/configure.log" 2>&1 \
    || { cat "${WORK}/configure.log" >&2; fail "configure"; }

# --verbose, so a failure log carries the apiary invocations.
"${CMAKE}" --build "$(native "${BIN}")" --verbose >"${WORK}/build.log" 2>&1 \
    || { cat "${WORK}/build.log" >&2; fail "build"; }

# 1. One name per fixture.
# Each line's carriage return is dropped: on Windows the file has them, and
# read keeps one as part of the path.
fixtures=()
while IFS= read -r line; do
    line="${line%$'\r'}"
    [[ -n "${line}" ]] && fixtures+=("${line}")
done <"${BIN}/fixtures.txt"
"${PY}" "${RUNTIME}/check_unique_names.py" "${PREFIX}/bin/apiary" "${PREFIX}/include" ${fixtures[@]+"${fixtures[@]}"} \
    || fail "two fixtures share a name"

# 2. Nothing of the fixtures' left undefined. nm and c++filt come with every
# toolchain this runs under but MSVC's, whose linker refuses an undefined
# symbol anyway.
ext="$(find "${BIN}/apiary_runtime" -maxdepth 1 \( -name '_core*.so' -o -name '_core*.pyd' \) | head -1)"
[[ -n "${ext}" ]] || fail "no _core extension in ${BIN}/apiary_runtime"
if command -v nm >/dev/null 2>&1 && command -v c++filt >/dev/null 2>&1; then
    undefined="$(nm -u "${ext}" | c++filt | grep 'einsums::' || true)"
    [[ -z "${undefined}" ]] || { echo "${undefined}" >&2; fail "the extension leaves fixture symbols undefined"; }
    echo "undefined symbols: none"
else
    echo "nm or c++filt not found; the undefined-symbol check is skipped"
fi

# 3. What the bindings do.
PYTHONPATH="$(native "${BIN}")" "${PY}" "${RUNTIME}/check_runtime.py" || fail "check_runtime.py"

# 4. The stubs against the module. They import numpy for the ndarray types, so
# mypy needs it to read them at all.
if "${PY}" -c 'import mypy.stubtest, numpy' >/dev/null 2>&1; then
    "${PY}" "${RUNTIME}/run_stubtest.py" "$(native "${BIN}")" "$(native "${RUNTIME}/mypy.ini")" || fail "stubtest"
else
    echo "mypy or numpy not importable; stubtest is skipped"
fi

echo "runtime suite: OK [${BACKEND}]"
