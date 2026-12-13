#!/usr/bin/env python3
# ----------------------------------------------------------------------------------------------
#  Copyright (c) The Einsums Developers. All rights reserved.
#  Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
"""Call the runtime suite's extension and check what the bindings do.

Run with the directory holding the built ``apiary_runtime`` package on
``sys.path`` (run_runtime.sh sets PYTHONPATH). Each check exercises one
fixture through Python the way a user would: calls, defaults, keywords,
overload choice, enum and flag behaviour, protocols, opaque containers,
pickling, deprecation warnings and trampolines. The C++ side (impl/) answers
differently per overload or qualifier, so a check sees which one was called.

Only what both binding libraries agree on is checked: the text of a docstring
or of a library's own error message is not.
"""

from __future__ import annotations

import copy
import enum
import faulthandler
import gc
import pickle
import sys
import traceback
import warnings
from collections.abc import MutableMapping, MutableSequence

import apiary_runtime as m

CHECKS = []


def check(fn):
    CHECKS.append(fn)
    return fn


def raises(exc, fn, *args, **kwargs):
    try:
        fn(*args, **kwargs)
    except exc:
        return True
    return False


def warned(fn):
    """The result of ``fn()`` and the messages of the warnings it raised."""
    with warnings.catch_warnings(record=True) as caught:
        warnings.simplefilter("always")
        result = fn()
    return result, [(w.category, str(w.message)) for w in caught]


@check
def braced_defaults():
    assert (m.braced(), m.typed(), m.by_ref(), m.with_args()) == (1, 1, 2, 4)
    assert (m.count(), m.total(), m.length()) == (0, 6, 0)
    assert (m.maybe(), m.maybe(5), m.pointer(), m.scalar()) == (-1, 5, -1, 0.0)


@check
def opaque():
    v = m.IntVector([1, 2])
    m.append_squares(v, 3)
    assert list(v) == [1, 2, 1, 4, 9], "modified in place"
    assert m.vector_total(v) == 17
    assert m.vector_total([5, 6]) == 11 and m.vector_total((1, 2, 3)) == 6, "a list or tuple converts"
    f = m.first_n(4)
    assert type(f) is m.IntVector and list(f) == [0, 1, 2, 3]
    assert type(f[1:3]) is m.IntVector and list(f[1:3]) == [1, 2]
    w = m.Weights()
    m.set_weight(w, "a", 1.5)
    assert dict(w) == {"a": 1.5}
    assert dict(m.Weights({"x": 1.0})) == {"x": 1.0}
    b = m.Bag()
    b.items.append(7)
    b.extend([8, 9])
    assert list(b.items) == [7, 8, 9], "a field is shared, not copied"
    assert isinstance(v, MutableSequence) and isinstance(w, MutableMapping)
    v = m.IntVector([3, 1, 2])
    v.reverse()
    v += [9]
    assert v.index(1) == 1 and list(v) == [2, 1, 3, 9] and list(reversed(v)) == [9, 3, 1, 2]
    assert bool(m.IntVector()) is False and bool(v) is True
    w = m.Weights({"a": 1.0, "b": 2.0})
    assert (w.get("a"), w.get("z", 0.0), w.setdefault("c", 3.0), w.pop("b")) == (1.0, 0.0, 3.0, 2.0)
    assert sorted(dict(w).items()) == [("a", 1.0), ("c", 3.0)]


@check
def enums():
    assert [k.name for k in m.Layout] == ["RowMajor", "ColumnMajor"]
    assert isinstance(m.Layout(0), enum.Enum)
    assert {k.name: k.value for k in m.Severity} == {"Info": 0, "Warning": 1, "Error": 2}
    assert m.Info is m.Severity.Info and m.Error is m.Severity.Error, "an unscoped enum's values are exported"
    assert [k.name for k in m.Engine.State] == ["Idle", "Running", "Stopped"]


@check
def flag_enums():
    a = m.Access
    assert issubclass(a, enum.Flag) and not issubclass(m.Color, enum.Flag)
    assert [k.name for k in a] == ["Read", "Write", "Execute"], "only the single bits are members"
    rw = a.Read | a.Write
    assert (m.bits(rw), m.bits(a.All), m.bits(a.Empty)) == (3, 7, 0)
    r = m.read_write()
    assert r == rw and a.Read in r and a.Execute not in r
    assert ~a.Read & a.All == a.Write | a.Execute and m.bits(~a.Read & a.All) == 6
    s = m.Stream
    assert issubclass(s.Mode, enum.Flag)
    assert s(s.Mode.Out | s.Mode.Binary).mode == s.Mode.Out | s.Mode.Binary
    assert s().mode == s.Mode.In


@check
def python_keywords():
    assert [v.name for v in m.Verdict] == ["None_", "Pass", "Fail"]
    assert [v.name for v in m.Direction] == ["from_", "to"]
    assert [v.name for v in m.with_.Mode] == ["None_", "async_"]
    assert m.judge() == m.Verdict.Pass and m.judge(v=m.Verdict.Fail) == m.Verdict.Fail
    assert m.yield_(from_=2, in_=7) == 5 and m.lambda_(4) == 8
    w = m.with_()
    w.from_ = 5
    assert (w.from_, w.global_, w.is_(), w.is_(m=m.with_.Mode.async_)) == (5, 6, True, False)


@check
def nested_classes():
    p, b = m.Pipeline, m.Basket
    assert p.Item().weight == 1 and b.Item().price == 2.5 and p.Item is not b.Item
    assert not hasattr(m, "Item") and not hasattr(m, "Step")
    s = p().first()
    assert type(s) is p.Step and s.phase == p.Step.Phase.Start
    assert p.Step.Detail().level == 3 and p().weigh(p.Item()) == 1
    assert raises(TypeError, p().weigh, b.Item()), "a same-named class of another scope is refused"
    assert m.Visible.__name__ == "Visible" and not hasattr(m, "Internal")
    assert p().weigh_or_default() == 1 and p().start() == 1
    assert p.Step.Detail.at(5).level == 5
    assert p.Step.Detail.Note.__qualname__ == "Pipeline.Step.Detail.Note"


@check
def nested_enums():
    r, t = m.Reference, m.Transform
    assert list(r.Kind.__members__) == ["SpinOrbital", "ClosedShell"]
    assert list(t.Kind.__members__) == ["Similarity", "Unitary"]
    assert r.Kind is not t.Kind and not hasattr(m, "Kind")
    assert r().kind == r.Kind.SpinOrbital and t().kind == t.Kind.Similarity
    assert t.Forward is t.Order.Forward and not hasattr(m, "Forward"), "exported on the class only"
    assert t().suits(r.Kind.ClosedShell) and not t().suits(r.Kind.SpinOrbital)
    assert raises(TypeError, t().suits, t.Kind.Unitary)
    for g in (m.Grid_float, m.Grid_double):
        assert {k: v.value for k, v in g.Layout.__members__.items()} == {"Row": 0, "Column": 1, "Blocked": 4, "Tiled": 5}
        grid = g()
        assert grid.layout == g.Layout.Row
        grid.relayout()
        assert grid.layout == g.Layout.Column
    assert m.Grid_float.Layout is not m.Grid_double.Layout


class Tagged(m.Spot):
    """A Python subclass that pickles its own state with the base's."""

    def __init__(self, x, y, tag):
        super().__init__(x, y)
        self.tag = tag

    def __getstate__(self):
        return (super().__getstate__(), self.tag)

    def __setstate__(self, state):
        super().__setstate__(state[0])
        self.tag = state[1]


@check
def pickling():
    s = pickle.loads(pickle.dumps(m.Spot(1.5, -2.0)))
    assert type(s) is m.Spot and (s.x, s.y) == (1.5, -2.0)
    for proto in range(2, pickle.HIGHEST_PROTOCOL + 1):
        ledger = pickle.loads(pickle.dumps(m.Ledger("ann", 7), protocol=proto))
        assert (ledger.owner, ledger.balance) == ("ann", 7)
    assert pickle.loads(pickle.dumps(m.Badge("gold"))).text == "gold"
    d = pickle.loads(pickle.dumps(m.Duo_int(3, 4)))
    assert (d.a, d.b) == (3, 4)
    assert copy.copy(m.Spot(1, 2)).x == 1.0 and copy.deepcopy([m.Spot(3, 4)])[0].y == 4.0
    orig = m.Duo_double(1, 2)
    cp = copy.copy(orig)
    cp.a = 9
    assert (orig.a, cp.a) == (1.0, 9.0), "a copy is independent"
    assert raises(TypeError, pickle.dumps, m.Spot3(1, 2, 3)), "a subclass that adds state is refused"
    assert raises(TypeError, copy.copy, m.Spot3(1, 2, 3))

    class Mine(m.Spot):
        pass

    assert raises(TypeError, pickle.dumps, Mine(1, 2))
    assert m.Spot(1, 2).__getstate__() == (1.0, 2.0)

    t = pickle.loads(pickle.dumps(Tagged(5, 6, "home")))
    assert type(t) is Tagged and (t.x, t.y, t.tag) == (5.0, 6.0, "home")


@check
def repr_():
    expected = {
        m.Point(1.5, 2): "Point(1.5, 2)",
        m.Celsius(3): "Celsius(...)",
        m.Figure(): "Figure()",
        m.Label(): "Label()",
        m.Crate(): "Crate()",
        m.Pair_int(): "Pair(0)",
        m.Pair_double(): "Pair(0)",
    }
    for obj, text in expected.items():
        assert (repr(obj), str(obj), f"{obj}") == (text, text, text), type(obj).__name__


@check
def deprecation():
    dep = DeprecationWarning
    cases = [
        (m.stale, 1, "Use fresh() instead."),
        (m.unexplained, 2, "unexplained is deprecated."),
        (m.documented, 3, "Use fresh() instead."),
        (m.quoted, 4, 'Say "fresh", not "stale".'),
        (m.fresh, 5, None),
        (lambda: m.scale(2), 4, None),
        (lambda: m.scale(2.5), 5, "Pass an int."),
        (m.slow, 6, "Use fresh()."),
        (lambda: m.Meter().tenths, 0, None),
        (lambda: m.Meter(1.5).tenths, 15, "Construct from a count of tenths."),
        (lambda: m.Meter().read(), 0, "Read tenths instead."),
        (lambda: m.Meter.zero().tenths, 0, "Use Meter() instead."),
        (lambda: m.Gauge().level(), 7, "Use Meter instead."),
    ]
    for fn, value, message in cases:
        result, caught = warned(fn)
        assert result == value, (value, result)
        assert caught == ([] if message is None else [(dep, message)]), (message, caught)
    with warnings.catch_warnings():
        warnings.simplefilter("error")
        assert raises(DeprecationWarning, m.stale), "an error filter stops the call"


@check
def trampolines():
    class Cat(m.Creature):
        def sound(self):
            return "meow"

        def feed(self, grams):
            self.eaten += grams * 10

    c = Cat()
    assert (m.describe(c), m.count_legs(c), m.feed_twice(c, 1)) == ("meow", 4, 20)

    class Spider(Cat):
        def legs(self):
            return 8

    assert (m.describe(Spider()), m.count_legs(Spider())) == ("meow", 8)
    assert raises(RuntimeError, m.describe, type("Mute", (m.Creature,), {})()), "an unimplemented pure virtual"
    assert m.describe(m.Hound()) == "woof"

    class Echo(m.Pup):
        def toy(self):
            return super().toy() * 2

        def sound(self):
            return super().sound().upper()

    assert (m.favourite(Echo()), m.describe(Echo())) == ("ballball", "WOOF")

    class Mine(m.Pup):
        def toy(self):
            return "stick"

        def sound(self):
            return "yip"

    p = Mine()
    assert (m.favourite(p), m.describe(p), m.count_legs(p)) == ("stick", "yip", 4)
    assert (m.favourite(m.Pup()), m.describe(m.Pup())) == ("ball", "woof")
    k = m.Kennel()
    k.admit(Cat())
    k.admit(Mine())
    gc.collect()
    assert k.chorus() == "meowyip", "C++ keeps the Python objects alive"

    class Doubler(m.Dial_double):
        def read(self, scale):
            return scale * 2

    assert (m.sample(m.Dial_double()), m.sample(Doubler())) == (2.0, 4.0)

    class Bad(m.Creature):
        def sound(self):
            return 42

    assert raises(RuntimeError, m.describe, Bad()), "a wrong return type"
    assert m.give_bone(Cat()) == "bone"

    class Collector(m.Creature):
        def sound(self):
            return "?"

        def chew(self, bone):
            self.kept = bone
            return bone.upper()

    col = Collector()
    assert (m.give_bone(col), col.kept, m.Creature.chew(col, "stick")) == ("BONE", "bone", "STICK")

    class Warm(m.Thermometer):
        def measure(self, x):
            return x + 100

        def label(self):
            return "warm " + super().label()

    assert (m.thermometer_label(m.Thermometer()), m.thermometer_measure(m.Thermometer())) == ("thermometer", 3.0)
    assert (m.thermometer_label(Warm()), m.thermometer_measure(Warm())) == ("warm thermometer", 101.5)

    class Quad(m.Sensor_float):
        def channels(self):
            return 4

    assert m.read_sensor(Quad()) == 6.0
    assert raises(RuntimeError, m.read_sensor, m.Sensor_float())

    class Loose(m.Knob):
        def turns(self):
            return 5

        def read(self, scale):
            return scale * 10

    assert isinstance(m.Knob(), m.Dial_double)
    assert (m.twist(m.Knob()), m.twist(Loose()), m.sample(Loose())) == (2.0, 25.0, 20.0)


@check
def signatures():
    assert (m.clamp(5), m.clamp(5, 0, 10), m.twice(3)) == (1.0, 5.0, 6.0)
    assert raises(TypeError, m.clamp, value=5) and raises(TypeError, m.twice, x=3), "positional-only"
    assert m.buffer_size(nbytes=4) == 4
    v = m.Vec(1, 2)
    assert raises(TypeError, m.Vec, x=1, y=2) and m.Vec(scale=3).x == 3.0
    assert v.dot(v) == 5.0 and raises(TypeError, v.dot, other=v)
    assert (v.scaled(factor=2).x, v.scaled().x, m.Vec.unit(0.5).x, m.Vec.diagonal(n=2).x) == (2.0, 1.0, 0.5, 2.0)
    assert raises(TypeError, m.Vec.unit, angle=0.5)
    r = m.Ruler_float()
    assert (r.stretch(2.0), r.mark(3), type(r + r)) == (4.0, 3, m.Ruler_float)
    assert raises(TypeError, r.stretch, length=2.0) and raises(TypeError, r.mark, at=3)
    assert m.rescale_f(2, 3) == 6.0 and raises(TypeError, m.rescale_i, value=2, factor=3)


@check
def protocols():
    f = m.FieldD()
    assert (f.rank(), f.dim(0), f.dim(1), f.stride(0), f.stride(1)) == (2, 2, 3, 3, 1)
    assert list(f) == [0.0, 1.0, 2.0, 3.0, 4.0, 5.0]
    assert f[1, 2] == 5.0
    f[0, 1] = 9.0
    assert f[0, 1] == 9.0
    row = f[1]
    assert isinstance(row, m.FieldViewD) and (row.rank(), row.dim(0), row.stride(0)) == (1, 3, 1)
    cols = f[:, 1:3]
    assert (cols.rank(), cols.dim(0), cols.dim(1)) == (2, 2, 2)
    every = f[...]
    assert (every.rank(), every.dim(0), every.dim(1)) == (2, 2, 3)
    assert m.Node().id() == 7


@check
def static_members():
    c = m.Config
    assert (c.version, c.max_rank, c.scale, c.tolerance) == (3, 8, 1.5, 1e-10)
    assert not hasattr(c, "internal_counter")
    assert (m.Limits_float.element_size, m.Limits_double.element_size) == (4, 8)


@check
def classes():
    s = m.PyShape(3)
    assert (s.dim, s.rank(), s.public_field) == (3, 1, 0)
    s.dim = 5
    assert s.dim == 5 and s == m.PyShape(5) and s != m.PyShape()
    assert [(t().size(), t().rank()) for t in (m.Tensor_float_1, m.Tensor_float_2, m.Tensor_double_1)] == [(4, 1), (4, 2), (8, 1)]
    assert (m.DenseTensor().norm(), m.BlockTensor().norm()) == (1.0, 2.0)
    assert isinstance(m.BlockTensor(), m.DenseTensor)
    circle = m.shapes.Circle()
    assert circle.area() == 3.0 and isinstance(circle, m.core.Form), "a base bound into another submodule"
    assert type(m.util.enclosing_circle(circle)) is m.shapes.Circle
    assert issubclass(m.Gadget, m.Silhouette) and type(m.make()) is m.Gadget and type(m.make(m.Grain.Col)) is m.Gadget
    assert m.merge_ranks(1, 2) == 12
    assert isinstance(m.Notebook(m.Notebook()), m.Notebook) and isinstance(m.Sheet(m.SheetView()), m.Sheet)
    assert raises(TypeError, m.Sheet, m.Sheet()), "a class APIARY_NOCOPY leaves uncopied"


@check
def operators():
    a, b = m.Money(2.0), m.Money(3.0)
    assert float(a + b) == 5.0 and float(-a) == -2.0
    assert a == m.Money(2.0) and a < b and not b < a
    assert (a[3], a(1.5), bool(a), bool(m.Money())) == (6.0, 3.0, True, False)
    c = a
    c += b
    assert c is a and float(a) == 5.0, "in-place addition returns self"


@check
def overloads():
    assert (m.combine(1, 2), m.combine(1, 2, 3)) == (3, 9)
    assert m.single(4) == 4 and raises(TypeError, m.single, 1, 2)
    w = m.Widget.make(6)
    assert (m.Widget.make().size(), w.size()) == (0, 6)
    w.scale(2.0)
    assert w.size() == 12
    w.scale(0.5, 0.5)
    assert w.size() == 3


@check
def qualifiers():
    h = m.Handle()
    assert (h.value(), h.value_mut(), h.take(), h.take_const()) == (1.0, 2.0, 3.0, 4.0)
    assert h.empty() is True


@check
def free_functions():
    assert (m.add(2, 3), m.scaled_add(2, 3), m.scaled_add(2, 3, scale=4), m.heavy_compute(1.5)) == (5, 5, 20, 3.0)


# A check takes well under a second. A binding that reads memory wrongly (two
# TUs disagreeing on a container's caster, say) can loop instead of failing, so
# past this the run prints where every thread is and exits.
TIME_LIMIT = 60


def main():
    faulthandler.enable()
    failed = 0
    for fn in CHECKS:
        print(f"...  {fn.__name__}", flush=True)
        faulthandler.dump_traceback_later(TIME_LIMIT, exit=True)
        try:
            fn()
        except Exception:
            failed += 1
            print(f"FAIL {fn.__name__}", file=sys.stderr)
            traceback.print_exc()
        else:
            print(f"ok   {fn.__name__}")
        finally:
            faulthandler.cancel_dump_traceback_later()
    print(f"{len(CHECKS) - failed} of {len(CHECKS)} checks passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
