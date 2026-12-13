#!/usr/bin/env bash
# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
#
# .pyi golden-output runner. Drives each fixture under tests/fixtures/
# through apiary with --stub-output and diffs the produced stub
# against a committed .pyi.golden file. Catches drift in the per-
# instantiation type resolution, docstring extraction, property merge,
# and dtype-/template-kwargs-dispatcher emission.
#
# Every generated stub is also parsed as Python before it is compared, with
# SyntaxWarning promoted to an error. A golden only says the output has not
# CHANGED; it cannot say the output was ever valid, and a stub that does not
# parse is worthless to the type checker it exists to feed. The two checks
# answer different questions and a stub needs both. (A C++ name that is not a
# Python identifier - a free `operator*` - is exactly how an unparseable stub
# gets emitted, silently; LaTeX in a docstring is how a stub that parses today
# stops parsing on a later Python.)
#
# Updating goldens:
#     REGEN=1 run_pyi_golden.sh <tool> <annotations-include-dir>
#
# Invocation:
#     run_pyi_golden.sh <apiary-binary> <annotations-include-dir> [python]

set -euo pipefail

if [[ $# -lt 2 || $# -gt 3 ]]; then
    echo "usage: $0 <apiary-binary> <annotations-include-dir> [python]" >&2
    exit 64
fi

readonly TOOL="$1"
readonly INCLUDE_DIR="$2"
readonly PY="${3:-python3}"
readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly FIXTURE_DIR="${SCRIPT_DIR}/fixtures"
readonly GOLDEN_DIR="${SCRIPT_DIR}/golden"
readonly REGEN="${REGEN:-0}"

# ``module|fixture|golden`` triples.
readonly CASES=(
    "fixture_simple_class|simple_class.hpp|simple_class.pyi.golden"
    "fixture_free_functions|free_functions.hpp|free_functions.pyi.golden"
    "fixture_enums|enums.hpp|enums.pyi.golden"
    "fixture_templated_class|templated_class.hpp|templated_class.pyi.golden"
    "fixture_templated_function_bools|templated_function_bools.hpp|templated_function_bools.pyi.golden"
    "fixture_namespace_module|namespace_module.hpp|namespace_module.pyi.golden"
    "fixture_dtype_dispatcher|dtype_dispatcher.hpp|dtype_dispatcher.pyi.golden"
    "fixture_member_template|member_template.hpp|member_template.pyi.golden"
    "fixture_enum_nttp|enum_nttp.hpp|enum_nttp.pyi.golden"
    "fixture_qualifiers|qualifiers.hpp|qualifiers.pyi.golden"
    "fixture_default_args|default_args.hpp|default_args.pyi.golden"
    "fixture_signatures_modern|signatures_modern.hpp|signatures_modern.pyi.golden"
    "fixture_operators|operators.hpp|operators.pyi.golden"
    "fixture_std_types|std_types.hpp|std_types.pyi.golden"
    "fixture_variadic_pack|variadic_pack.hpp|variadic_pack.pyi.golden"
    "fixture_cross_module|cross_module.hpp|cross_module.pyi.golden"
    "fixture_docstrings|docstrings.hpp|docstrings.pyi.golden"
    "fixture_exceptions|exceptions.hpp|exceptions.pyi.golden"
    "fixture_overloads|overloads.hpp|overloads.pyi.golden"
    "fixture_static_members|static_members.hpp|static_members.pyi.golden"
    "fixture_braced_defaults|braced_defaults.hpp|braced_defaults.pyi.golden"
    "fixture_nested_enums|nested_enums.hpp|nested_enums.pyi.golden"
    "fixture_nested_classes|nested_classes.hpp|nested_classes.pyi.golden"
    "fixture_deprecation|deprecation.hpp|deprecation.pyi.golden"
    "fixture_flag_enums|flag_enums.hpp|flag_enums.pyi.golden"
    "fixture_repr|repr.hpp|repr.pyi.golden"
    "fixture_signatures|signatures.hpp|signatures.pyi.golden"
    "fixture_opaque|opaque.hpp|opaque.pyi.golden"
    "fixture_python_keywords|python_keywords.hpp|python_keywords.pyi.golden"
    "fixture_pickling|pickling.hpp|pickling.pyi.golden"
    "fixture_trampolines|trampolines.hpp|trampolines.pyi.golden"
    "fixture_copy_move|copy_move.hpp|copy_move.pyi.golden"
    "fixture_protocols|protocols.hpp|protocols.pyi.golden"
)

# Run the tool with --stub-output, writing the stub to $1. The .cpp output is
# discarded - that's covered by run_golden.sh.
#
# A non-zero exit and an empty stub are both hard failures, as in
# run_golden.sh. An empty file parses as valid Python, so without this a tool
# that could not run at all passed the parse check, and under REGEN=1 wiped
# every golden and reported "OK: all pass".
run_tool() {
    local out="$1" module="$2" fixture="$3"
    local tmp_cpp err status
    tmp_cpp="$(mktemp)"
    err="$(mktemp)"

    set +e
    "${TOOL}" --module "${module}" \
              --output "${tmp_cpp}" \
              --stub-output "${out}" \
              "${FIXTURE_DIR}/${fixture}" \
              -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" 2> "${err}"
    status=$?
    set -e
    rm -f "${tmp_cpp}"

    if (( status != 0 )); then
        echo "ERROR ${fixture}: apiary exited ${status}" >&2
        cat "${err}" >&2
        rm -f "${err}"
        return 1
    fi
    if [[ ! -s "${out}" ]]; then
        echo "ERROR ${fixture}: apiary exited 0 but wrote no stub." >&2
        echo "  tool:    ${TOOL}" >&2
        echo "  include: ${INCLUDE_DIR}" >&2
        if [[ -s "${err}" ]]; then
            echo "--- apiary stderr ---" >&2
            cat "${err}" >&2
        fi
        rm -f "${err}"
        return 1
    fi
    rm -f "${err}"
}

tmp_actual="$(mktemp)"
tmp_diff="$(mktemp)"
trap 'rm -f "${tmp_actual}" "${tmp_diff}"' EXIT

# ast.parse needs nothing but a stdlib interpreter. If there is none, say so
# rather than reporting a pass that skipped half of what this script checks.
can_parse=1
if ! "${PY}" -c 'import ast' >/dev/null 2>&1; then
    can_parse=0
    echo "pyi_golden: SKIPPED the stub-parses-as-Python check - no usable '${PY}'" >&2
fi

failures=0
for case in "${CASES[@]}"; do
    IFS='|' read -r module fixture golden <<<"${case}"
    : > "${tmp_actual}"
    if ! run_tool "${tmp_actual}" "${module}" "${fixture}"; then
        failures=$((failures + 1))
        continue
    fi
    # Validate BEFORE the golden comparison, and before REGEN gets a chance to
    # bless it: an invalid stub must never become a committed golden.
    if [[ "${can_parse}" == "1" ]]; then
        # SyntaxWarning is promoted to an error: an unknown escape sequence
        # (LaTeX in a docstring is full of them) is only a warning today, and
        # Python says it "will not work in the future" - i.e. this stub is on a
        # path to not parsing at all. Catch it while it is still cheap.
        if ! "${PY}" -W error::SyntaxWarning -c 'import ast,sys; ast.parse(open(sys.argv[1]).read())' "${tmp_actual}" 2> "${tmp_diff}"; then
            echo "FAIL ${golden}: generated stub is not valid Python" >&2
            cat "${tmp_diff}" >&2
            failures=$((failures + 1))
            continue
        fi
    fi

    golden_path="${GOLDEN_DIR}/${golden}"

    if [[ "${REGEN}" == "1" ]]; then
        cp "${tmp_actual}" "${golden_path}"
        echo "REGEN ${golden}"
        continue
    fi

    if [[ ! -f "${golden_path}" ]]; then
        echo "FAIL ${golden}: no committed golden file (run with REGEN=1 to create)" >&2
        failures=$((failures + 1))
        continue
    fi

    if ! diff -u "${golden_path}" "${tmp_actual}" > "${tmp_diff}" 2>&1; then
        echo "FAIL ${golden}: stub output drifted from committed golden" >&2
        cat "${tmp_diff}" >&2
        failures=$((failures + 1))
    fi
done

if (( failures != 0 )); then
    echo "${failures} .pyi golden test(s) failed" >&2
    exit 1
fi

echo "OK: all .pyi golden tests pass"
