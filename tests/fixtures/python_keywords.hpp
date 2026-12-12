//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// C++ names that are Python keywords bind with a trailing underscore (PEP 8),
// in the binding and the stub alike. Exercises: enumerators (`None`, `from`),
// a default naming one (C++ only: the stub writes `...`), a free function, parameters, a class, a field, a
// method, a property, a nested enum, and an APIARY_RENAME to a keyword.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

enum class APIARY_EXPOSE Verdict { None, Pass, Fail };

enum class APIARY_EXPOSE Direction { from, to };

/// The verdict, or ``v`` when it is set.
APIARY_EXPOSE inline Verdict judge(Verdict v = Verdict::None) {
    return v == Verdict::None ? Verdict::Pass : v;
}

/// Distance between two points.
APIARY_EXPOSE inline int yield(int from, int in) {
    return in - from;
}

APIARY_EXPOSE APIARY_RENAME("lambda") inline int apply_twice(int x) {
    return 2 * x;
}

struct APIARY_EXPOSE with {
    enum class APIARY_EXPOSE Mode { None, async };

    APIARY_EXPOSE with() : from(0), mode(Mode::None) {}

    APIARY_EXPOSE int from;

    APIARY_EXPOSE Mode mode;

    /// Whether the mode is set.
    APIARY_EXPOSE bool is(Mode m = Mode::None) const { return mode == m; }

    APIARY_EXPOSE APIARY_GETTER("global") int get_global() const { return from + 1; }
};

} // namespace einsums::fixture
