#!/usr/bin/env bash
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# apiary_find_backend from sibling directories. The binding library's add-module
# command is global once found, but its <lib>_VERSION is set only in the
# directory that found it, so a second call from a sibling directory sees the
# command without the version. It must find the library again there rather
# than read an empty version, which failed the nanobind 3.0 floor and any
# requested VERSION. Configures a project whose two sibling subdirectories each
# call apiary_find_backend(VERSION ...) and requires both to configure and to
# see the version. pybind11 always; nanobind too when it is importable.
# Invocation:
#     run_backend_sibling.sh <source-dir> <cmake> <python> <generator> <cxx-compiler>

set -euo pipefail

if [[ $# -ne 5 ]]; then
    echo "usage: $0 <source-dir> <cmake> <python> <generator> <cxx-compiler>" >&2
    exit 64
fi

readonly SRC="$1"
readonly CMAKE="$2"
readonly PY="$3"
readonly GENERATOR="$4"
readonly CXX_="$5"

work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT

native() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi
}

proj="${work}/proj"
mkdir -p "${proj}/a" "${proj}/b"
cat > "${proj}/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.27)
project(backend_sibling LANGUAGES CXX)
include("${APIARY_SOURCE_DIR}/cmake/ApiaryBackend.cmake")
add_subdirectory(a) # finds the binding library
add_subdirectory(b) # a sibling: sees a's command, not a's version variable
EOF
for d in a b; do
    cat > "${proj}/${d}/CMakeLists.txt" <<EOF
apiary_find_backend(VERSION \${REQUIRED_VERSION})
message(STATUS "sibling ${d}: \${APIARY_BACKEND} \${\${APIARY_BACKEND}_VERSION}")
EOF
done

failures=0
run_backend() {
    local backend="$1" required="$2" backend_dir="$3"
    local bin="${work}/build-${backend}" log="${work}/${backend}.log"
    if ! "${CMAKE}" -S "$(native "${proj}")" -B "$(native "${bin}")" -G "${GENERATOR}" \
        -DCMAKE_CXX_COMPILER="${CXX_}" \
        -DAPIARY_SOURCE_DIR="$(native "${SRC}")" \
        -DAPIARY_BACKEND="${backend}" \
        -DREQUIRED_VERSION="${required}" \
        -DCMAKE_PREFIX_PATH="${backend_dir}" \
        -DPython_EXECUTABLE="${PY}" > "${log}" 2>&1; then
        echo "FAIL: ${backend}: the project with sibling calls does not configure" >&2
        grep -E "apiary_find_backend|Error" "${log}" | head -5 >&2 || true
        failures=$((failures + 1))
        return
    fi
    for d in a b; do
        if ! grep -Eq "^-- sibling ${d}: ${backend} [0-9]" "${log}"; then
            echo "FAIL: ${backend}: directory ${d} does not see the version it found" >&2
            grep "sibling" "${log}" >&2 || true
            failures=$((failures + 1))
        fi
    done
    echo "${backend}: $(grep "^-- sibling" "${log}" | sed 's/^-- //' | tr '\n' ';')"
}

pybind11_dir="$("${PY}" -c 'import pybind11; print(pybind11.get_cmake_dir())')"
run_backend pybind11 2.0 "${pybind11_dir}"
if nanobind_dir="$("${PY}" -c 'import nanobind; print(nanobind.cmake_dir())' 2>/dev/null)"; then
    run_backend nanobind 3.0 "${nanobind_dir}"
else
    echo "nanobind not importable: only pybind11 checked"
fi

if (( failures )); then
    echo "${failures} failure(s)" >&2
    exit 1
fi
echo "backend-sibling: OK"
