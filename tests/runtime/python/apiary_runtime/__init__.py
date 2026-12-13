# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------

"""Every Apiary binding fixture in one package, for the runtime suite."""

import sys as _sys
import types as _types

from . import _core
from ._core import *  # noqa: F401,F403


def _expose(parent: str, module: _types.ModuleType) -> None:
    # APIARY_MODULE's submodules are attributes of _core; make each importable
    # as apiary_runtime.<name>, nested ones too, as the stubs describe them.
    for name, value in vars(module).items():
        if isinstance(value, _types.ModuleType) and not name.startswith("__"):
            qualified = f"{parent}.{name}"
            _sys.modules[qualified] = value
            _expose(qualified, value)


_expose(__name__, _core)
for _name, _value in vars(_core).items():
    if isinstance(_value, _types.ModuleType):
        globals()[_name] = _value
