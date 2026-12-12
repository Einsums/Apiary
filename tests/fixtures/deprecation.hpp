//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// A deprecated entity carries PEP 702's @deprecated in the stub and warns
// with the same message when called. Exercises: [[deprecated]] with and
// without a message, a Doxygen @deprecated, a message with quotes, one
// deprecated overload of several, a deprecated method, static method and
// constructor, a deprecated class (its constructors warn), and a deprecated
// function that also releases the GIL.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

[[deprecated("Use fresh() instead.")]] APIARY_EXPOSE inline int stale() {
    return 1;
}

[[deprecated]] APIARY_EXPOSE inline int unexplained() {
    return 2;
}

/// The old spelling.
///
/// @deprecated Use fresh() instead.
APIARY_EXPOSE inline int documented() {
    return 3;
}

[[deprecated("Say \"fresh\", not \"stale\".")]] APIARY_EXPOSE inline int quoted() {
    return 4;
}

APIARY_EXPOSE inline int fresh() {
    return 5;
}

/// Scale a value.
APIARY_EXPOSE inline int scale(int x) {
    return 2 * x;
}

/// Scale a value given as a double.
[[deprecated("Pass an int.")]] APIARY_EXPOSE inline int scale(double x) {
    return static_cast<int>(2 * x);
}

[[deprecated("Use fresh().")]] APIARY_EXPOSE APIARY_RELEASE_GIL inline int slow() {
    return 6;
}

struct APIARY_EXPOSE Meter {
    APIARY_EXPOSE Meter() = default;

    [[deprecated("Construct from a count of tenths.")]] APIARY_EXPOSE explicit Meter(double value) : tenths(static_cast<int>(value * 10)) {}

    APIARY_EXPOSE int tenths = 0;

    [[deprecated("Read tenths instead.")]] APIARY_EXPOSE int read() const { return tenths; }

    [[deprecated("Use Meter() instead.")]] APIARY_EXPOSE static Meter zero() { return {}; }
};

struct [[deprecated("Use Meter instead.")]] APIARY_EXPOSE Gauge {
    APIARY_EXPOSE Gauge() = default;

    APIARY_EXPOSE int level() const { return 7; }
};

} // namespace einsums::fixture
