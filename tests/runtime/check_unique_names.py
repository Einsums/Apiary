#!/usr/bin/env python3
# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
"""Hold the runtime suite's fixtures to one name per entity.

The runtime extension binds every fixture into one module, from the one C++
namespace einsums::fixture. A name two fixtures share breaks it in ways that
are slow to trace: two classes of one C++ name share a type_info, so the second
registration fails at import or, unbound, their inline members merge at link
time; two functions of one Python name become one overload set without a word.
Each fixture is bound on its own here, so apiary's own duplicate-python-name
check cannot see across them. This does.

    check_unique_names.py <apiary-binary> <include-dir> <fixture.hpp>...
"""

from __future__ import annotations

import collections
import re
import subprocess
import sys
import tempfile
from pathlib import Path

SUBMODULE = re.compile(r"^# %%submodule: (.*)$")
# A top-level stub entity: a class, a function, or a module-level variable.
STUB_NAME = re.compile(r"^(?:class|def) ([A-Za-z_]\w*)|^([A-Za-z_]\w*)\s*[:=]")
NOT_NAMES = {"from", "import", "__all__"}


def apiary(tool: str, include: str, *args: str) -> str:
    """Run apiary over a fixture and return its stdout; raise with its stderr.

    -nostdinc++, as the golden suites pass: each fixture then declares the
    standard types it uses itself (std_types.hpp), which names nothing of the
    fixture's differently, and no toolchain has to be found for the real
    library (on Windows, MSVC's, which takes flags the CMake helpers probe).
    """
    run = subprocess.run([tool, *args, "--", "-std=c++20", "-nostdinc++", f"-I{include}"],
                         capture_output=True, text=True)
    if run.returncode != 0:
        raise RuntimeError(f"apiary {' '.join(args)} failed ({run.returncode}):\n{run.stderr}")
    return run.stdout


def python_names(tool: str, include: str, fixture: Path, work: Path) -> set[str]:
    stub = work / f"{fixture.stem}.pyi"
    apiary(tool, include, "--module", "apiary_runtime", "--stub-output", str(stub), "--output", str(work / "tu.cpp"),
           str(fixture))
    names: set[str] = set()
    submodule = ""
    for line in stub.read_text().splitlines():
        if m := SUBMODULE.match(line):
            submodule = m.group(1)
        elif m := STUB_NAME.match(line):
            name = m.group(1) or m.group(2)
            if name not in NOT_NAMES:
                names.add(f"{submodule + '.' if submodule else ''}{name}")
    return names


def cpp_names(tool: str, include: str, fixture: Path) -> set[str]:
    # --dump-ir lists each bound entity on an unindented line, as
    # "class einsums::fixture::Name" or "function einsums::fixture::f: int(int a)".
    ir = apiary(tool, include, "--dump-ir", str(fixture))
    return {re.sub(r"\s*\[.*$", "", line) for line in ir.splitlines() if re.match(r"[a-z]", line)}


def main(argv: list[str]) -> int:
    if len(argv) < 4:
        print(__doc__, file=sys.stderr)
        return 64
    tool, include, fixtures = argv[1], argv[2], [Path(p) for p in argv[3:]]
    owners: dict[str, set[str]] = collections.defaultdict(set)
    with tempfile.TemporaryDirectory() as tmp:
        for fixture in fixtures:
            try:
                for name in python_names(tool, include, fixture, Path(tmp)):
                    owners[f"Python name {name}"].add(fixture.name)
                for name in cpp_names(tool, include, fixture):
                    owners[f"C++ {name}"].add(fixture.name)
            except RuntimeError as e:
                print(f"FAIL: {fixture.name}: {e}", file=sys.stderr)
                return 1
    clashes = sorted((name, sorted(where)) for name, where in owners.items() if len(where) > 1)
    for name, where in clashes:
        print(f"FAIL: {name} is in {', '.join(where)}; give it another name in all but one", file=sys.stderr)
    if clashes:
        return 1
    print(f"unique names: OK ({len(owners)} names in {len(fixtures)} fixtures)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
