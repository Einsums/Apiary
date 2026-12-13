#!/usr/bin/env bash
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# --no-format test. --no-format skips the clang-format pass over the binding TU
# and nothing else, so for each fixture, as one TU and as shards:
#   1. the single TU differs from the formatted one (the pass really is skipped;
#      a shard may be empty, and an empty shard is the same either way);
#   2. the two carry the same string literals, every binding name and docstring
#      among them, in the same order (no binding lost, added or reordered);
#   3. given a clang-format of apiary's own LLVM major, formatting the
#      unformatted output reproduces the formatted output byte for byte. A
#      clang-format of another major formats differently, so then this check is
#      reported as skipped and the test rests on 1 and 2.
# Invocation:
#     run_no_format.sh <apiary-binary> <annotations-include-dir> [clang-format]

set -euo pipefail

if [[ $# -ne 2 && $# -ne 3 ]]; then
    echo "usage: $0 <apiary-binary> <annotations-include-dir> [clang-format]" >&2
    exit 64
fi

readonly TOOL="$1"
readonly INCLUDE_DIR="$2"
readonly CLANG_FORMAT="${3:-}"
readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly FIXTURES=(simple_class free_functions templated_class dtype_dispatcher qualifiers default_args)

# The emitter finds its style from --output, or from the path hint
# "generated.cpp" in the working directory when it writes to stdout; run where
# the golden test runs, and format with the same hint. It calls
# clang::format::reformat, which leaves includes in place, where the
# clang-format command line sorts them, hence --sort-includes=false.
cd "${SCRIPT_DIR}"

work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT

major() { sed -E -n 's/.*(LLVM|clang-format version) ([0-9]+)\..*/\2/p' | head -1; }
byte_check=0
if [[ -n "${CLANG_FORMAT}" ]]; then
    tool_major="$("${TOOL}" --version 2>&1 | major)"
    cf_major="$("${CLANG_FORMAT}" --version 2>&1 | major)"
    if [[ -n "${tool_major}" && "${tool_major}" == "${cf_major}" ]]; then
        byte_check=1
    else
        echo "SKIP byte check: clang-format ${cf_major:-?} is not apiary's LLVM ${tool_major:-?}"
    fi
else
    echo "SKIP byte check: no clang-format given"
fi

# The string literals of a C++ file, in order (raw strings included).
literals() {
    python3 - "$1" <<'EOF'
import re, sys
s = open(sys.argv[1], encoding="utf-8").read()
for m in re.finditer(r'R"(\w*)\((.*?)\)\1"|"((?:[^"\\\n]|\\.)*)"', s, re.S):
    print(repr(m.group(2) if m.group(2) is not None else m.group(3)))
EOF
}

failures=0
fail() {
    echo "FAIL: $*" >&2
    failures=$((failures + 1))
}

compare() {
    # hint: the path the emitter looked for its .clang-format from (--output,
    # or generated.cpp in the working directory when writing to stdout).
    local label="$1" formatted="$2" plain="$3" must_differ="$4" hint="$5"
    if (( must_differ )) && cmp -s "${formatted}" "${plain}"; then
        fail "${label}: --no-format output is identical to the formatted output"
    fi
    if ! diff -q <(literals "${formatted}") <(literals "${plain}") > /dev/null; then
        fail "${label}: the string literals differ between the formatted and unformatted output"
        diff <(literals "${formatted}") <(literals "${plain}") | head -10 >&2 || true
    fi
    if (( byte_check )); then
        if ! "${CLANG_FORMAT}" --sort-includes=false --assume-filename="${hint}" < "${plain}" | cmp -s - "${formatted}"; then
            fail "${label}: formatting the --no-format output does not reproduce the formatted output"
            "${CLANG_FORMAT}" --sort-includes=false --assume-filename="${hint}" < "${plain}" | diff "${formatted}" - | head -20 >&2 || true
        fi
    fi
}

for fx in "${FIXTURES[@]}"; do
    header="${SCRIPT_DIR}/fixtures/${fx}.hpp"
    flags=(-- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}")

    "${TOOL}" --module "fixture_${fx}" "${header}" "${flags[@]}" > "${work}/f.cpp"
    "${TOOL}" --no-format --module "fixture_${fx}" "${header}" "${flags[@]}" > "${work}/u.cpp"
    compare "${fx}" "${work}/f.cpp" "${work}/u.cpp" 1 generated.cpp

    mkdir -p "${work}/f" "${work}/u"
    "${TOOL}" --num-tu 2 --module "fixture_${fx}" --register-function "reg_${fx}" --output "${work}/f/out.cpp" "${header}" "${flags[@]}"
    "${TOOL}" --no-format --num-tu 2 --module "fixture_${fx}" --register-function "reg_${fx}" --output "${work}/u/out.cpp" "${header}" "${flags[@]}"
    for k in 0 1; do
        compare "${fx} shard ${k}" "${work}/f/out.shard${k}.cpp" "${work}/u/out.shard${k}.cpp" 0 "${work}/f/out.cpp"
    done
    rm -rf "${work}/f" "${work}/u"
done

if (( failures )); then
    echo "${failures} failure(s)" >&2
    exit 1
fi
echo "no-format: OK (${#FIXTURES[@]} fixture(s), byte check $( ((byte_check)) && echo on || echo skipped ))"
