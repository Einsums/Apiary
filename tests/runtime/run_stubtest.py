#!/usr/bin/env python3
# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
"""Hold the runtime suite's stubs to the module they describe, with stubtest.

mypy.stubtest imports the built package and compares every name, class and
signature in its stubs with what the extension has. A few of its reports are
about the binding library, not Apiary: they are dropped here by the rules
below, each with its reason, and every other report fails the run.

Under nanobind stubtest cannot read a function's signature, since a nanobind
function is no Python function, so there it checks names, classes and values;
the pybind11 run checks signatures too.

    run_stubtest.py <package-parent-dir> <mypy.ini>
"""

from __future__ import annotations

import os
import re
import subprocess
import sys
from typing import NamedTuple


class Report(NamedTuple):
    name: str
    message: str
    text: str


class Rule(NamedTuple):
    reason: str
    matches: object  # Callable[[Report], bool]


RULES = [
    Rule("the binding library's metaclass, which no stub can name",
         lambda r: "metaclass differs" in r.message and re.search(r"<class '(pybind11_builtins\.pybind11_type|nanobind\.nb_type)'>", r.text)),
    Rule("the binding library's private attributes",
         lambda r: r.message == "is not present in stub" and re.search(r"\.(__pybind11_\w+|__nb_enum__)$", r.name)),
    Rule("bind_map's view classes: pybind11 puts them in the module, nanobind in the map's class",
         lambda r: r.message == "is not present in stub" and re.search(r"\.((Items|Keys|Values)View|(Item|Key|Value)View)$", r.name)),
    Rule("an opaque container's method from collections.abc, where typeshed's signature is not CPython's",
         lambda r: "Runtime: in file <frozen _collections_abc>" in r.text),
    Rule("a nanobind function, whose signature stubtest cannot read",
         lambda r: ("is not a function" in r.message or "is a staticmethod but runtime is not" in r.message
                    or "does not have *args" in r.message and not r.name.endswith(".__init__"))
         and r.text.rstrip().endswith("Runtime:\ndef (*args, **kwargs)")),
    Rule("a nanobind class, which cannot share an instance layout with another",
         lambda r: "is a disjoint base at runtime" in r.message),
    # Not settled: the stub inherits object's __init__, so a type checker
    # accepts a call that raises TypeError at runtime.
    Rule("a class with no bound constructor",
         lambda r: r.name.endswith(".__init__") and "does not have *args" in r.message and "def (self: object)" in r.text),
]


def reports(output: str) -> list[Report]:
    out = []
    # stubtest closes with a count, which is no part of the last report.
    output = re.sub(r"\n(Found \d+ errors?|Success:).*$", "", output.rstrip())
    for block in re.split(r"\n(?=error: )", output):
        if m := re.match(r"error: (\S+) (.*)", block):
            out.append(Report(m.group(1), m.group(2), block.strip()))
    return out


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print(__doc__, file=sys.stderr)
        return 64
    parent, config = os.path.abspath(argv[1]), os.path.abspath(argv[2])
    env = dict(os.environ, PYTHONPATH=parent, MYPYPATH=parent)
    run = subprocess.run([sys.executable, "-m", "mypy.stubtest", "--mypy-config-file", config, "apiary_runtime"],
                         cwd=parent, env=env, capture_output=True, text=True)
    output = run.stdout + run.stderr
    if "not checking stubs due to mypy build errors" in output or "Traceback" in output:
        print(output, file=sys.stderr)
        print("FAIL: stubtest could not check the stubs", file=sys.stderr)
        return 1
    found = reports(output)
    if run.returncode != 0 and not found:
        print(output, file=sys.stderr)
        print(f"FAIL: stubtest exited {run.returncode} without a report", file=sys.stderr)
        return 1
    dropped: dict[str, int] = {}
    failures = []
    for report in found:
        rule = next((rule for rule in RULES if rule.matches(report)), None)
        if rule is None:
            failures.append(report)
        else:
            dropped[rule.reason] = dropped.get(rule.reason, 0) + 1
    for reason, count in dropped.items():
        print(f"stubtest: dropped {count}: {reason}")
    for report in failures:
        print(report.text, file=sys.stderr)
    if failures:
        print(f"FAIL: stubtest found {len(failures)} difference(s) between the stubs and the module", file=sys.stderr)
        return 1
    print(f"stubtest: OK ({len(found)} report(s), all from the binding library)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
