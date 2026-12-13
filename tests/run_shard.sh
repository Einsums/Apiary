#!/usr/bin/env bash
# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
#
# Sharded-emission test. Drives a heavily-instantiated fixture through apiary
# with --num-tu and checks the structural + correctness guarantees of the
# split:
#
#   1. --report-defs counts the binding statements of the single TU.
#   2. --num-tu emits exactly N shards, at the paths derivable from N alone.
#   3. Shard 0 carries the dispatcher, which calls every shard function once.
#   4. The bindings emitted across the shards are exactly those of the single
#      TU: no binding dropped or duplicated (compared as the multiset of
#      quoted Python names, ignoring def_submodule preambles).
#   5. N=1 falls back to one ordinary TU, and an N past the unit count still
#      yields N files.
#
# Invocation:
#     run_shard.sh <apiary-binary> <annotations-include-dir>

set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "usage: $0 <apiary-binary> <annotations-include-dir>" >&2
    exit 64
fi

readonly TOOL="$1"
readonly INCLUDE_DIR="$2"
readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly FIXTURE="${SCRIPT_DIR}/fixtures/templated_class.hpp"
readonly REG="apiary_register_shardtest"

workdir="$(mktemp -d)"
trap 'rm -rf "${workdir}"' EXIT

compile_flags=(-std=c++20 -nostdinc++ "-I${INCLUDE_DIR}")
# Every binding run names the module and the library; the file names below
# keep the _pybind suffix the CMake helpers give a pybind11 TU.
bind=(--target pybind11 --module shardtest --register-function "${REG}")

fail() { echo "FAIL: $*" >&2; exit 1; }

# Quoted Python names (class/method/arg/enum-value), ignoring def_submodule
# preambles which legitimately repeat across shards.
pynames() { grep -v def_submodule "$@" | grep -oE '"[A-Za-z_][A-Za-z0-9_]*"' | sort; }

"${TOOL}" "${bind[@]}" --output "${workdir}/single_pybind.cpp" \
    "${FIXTURE}" -- "${compile_flags[@]}" 2>/dev/null
pynames "${workdir}/single_pybind.cpp" > "${workdir}/single.names"

# --- 1. --report-defs total matches the single-TU def count ---------------
report_total=$("${TOOL}" --report-defs --target pybind11 \
    "${FIXTURE}" -- "${compile_flags[@]}" 2>/dev/null | grep -oE ': [0-9]+ binding' | grep -oE '[0-9]+')
single_total=$(grep -cE '\.def|\.value\(' "${workdir}/single_pybind.cpp" || true)
[[ -n "${report_total}" ]] || fail "--report-defs produced no count"
(( report_total == single_total )) \
    || fail "--report-defs total ${report_total} != single-TU def count ${single_total}"
echo "ok: --report-defs total (${report_total}) matches the single-TU def count"

# --- 2-4. --num-tu: exactly N shards, at names derivable from N -------------
# A build system declares the outputs itself, so the count must be exactly
# what was asked for, whatever the fixture contains.
readonly NUM_TU=5
fixed_dir="${workdir}/fixed"
mkdir -p "${fixed_dir}"
readonly FIXED_BASE="${fixed_dir}/out_pybind.cpp"

"${TOOL}" "${bind[@]}" --num-tu "${NUM_TU}" --output "${FIXED_BASE}" \
    "${FIXTURE}" -- "${compile_flags[@]}" 2>/dev/null

fixed=()
while IFS= read -r line; do
    [[ -n "${line}" ]] && fixed+=("${line}")
done < <(ls "${fixed_dir}"/out_pybind.shard*.cpp 2>/dev/null | sort -V)

(( ${#fixed[@]} == NUM_TU )) || fail "--num-tu ${NUM_TU} emitted ${#fixed[@]} shard(s)"
for ((k = 0; k < NUM_TU; k++)); do
    # The whole point of the mode: this name is predictable without running
    # the tool, so check the exact path rather than whatever ls turned up.
    [[ -f "${fixed_dir}/out_pybind.shard${k}.cpp" ]] || fail "--num-tu did not write out_pybind.shard${k}.cpp"
    grep -qE "void[[:space:]]+${REG}__shard${k}[[:space:]]*\(" "${fixed_dir}/out_pybind.shard${k}.cpp" \
        || fail "--num-tu shard ${k} does not define ${REG}__shard${k}"
    calls=$(grep -cE "${REG}__shard${k}\(m\);" "${fixed_dir}/out_pybind.shard0.cpp")
    (( calls == 1 )) || fail "--num-tu dispatcher calls ${REG}__shard${k} ${calls} times (want 1)"
done
echo "ok: --num-tu ${NUM_TU} emitted exactly ${NUM_TU} predictably named shards"

pynames "${fixed[@]}" > "${workdir}/fixed.names"
if ! diff -u "${workdir}/single.names" "${workdir}/fixed.names" > "${workdir}/fixed.diff"; then
    echo "FAIL: --num-tu bindings differ from single-TU bindings" >&2
    cat "${workdir}/fixed.diff" >&2
    exit 1
fi
echo "ok: --num-tu bindings match the single-TU bindings exactly"

# --- 5. degenerate counts ---------------------------------------------------
# N=1 is the degenerate case: one ordinary TU at the base path, no .shard
# suffix, so a build can dial sharding off without changing its file list
# handling.
one_dir="${workdir}/one"
mkdir -p "${one_dir}"
"${TOOL}" "${bind[@]}" --num-tu 1 --output "${one_dir}/out_pybind.cpp" \
    "${FIXTURE}" -- "${compile_flags[@]}" 2>/dev/null
[[ -f "${one_dir}/out_pybind.cpp" ]] || fail "--num-tu 1 did not write the single TU"
ls "${one_dir}"/out_pybind.shard*.cpp > /dev/null 2>&1 && fail "--num-tu 1 wrote shard files"
echo "ok: --num-tu 1 emits one ordinary TU"

# More shards than the fixture has units: the count still holds, because the
# build system already committed to the file list.
many_dir="${workdir}/many"
mkdir -p "${many_dir}"
readonly MANY=64
"${TOOL}" "${bind[@]}" --num-tu "${MANY}" --output "${many_dir}/out_pybind.cpp" \
    "${FIXTURE}" -- "${compile_flags[@]}" 2>/dev/null
many_count=$(ls "${many_dir}"/out_pybind.shard*.cpp 2>/dev/null | wc -l | tr -d ' ')
(( many_count == MANY )) || fail "--num-tu ${MANY} emitted ${many_count} shard(s)"
pynames "${many_dir}"/out_pybind.shard*.cpp > "${workdir}/many.names"
diff -q "${workdir}/single.names" "${workdir}/many.names" > /dev/null \
    || fail "--num-tu ${MANY} lost or duplicated bindings"
echo "ok: --num-tu ${MANY} still emits ${MANY} files with every binding intact"

echo "OK: all sharding tests pass"
