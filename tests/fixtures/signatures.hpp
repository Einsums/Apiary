//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// APIARY_POS_ONLY makes every parameter positional-only, and
// APIARY_SIGNATURE replaces the rendered signature. Exercises: a positional-
// only free function with defaults, method, static method and constructor;
// a signature override on a free function, a method, a static method and a
// constructor; and both on one function.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

/// Clamp a value into a range.
APIARY_EXPOSE APIARY_POS_ONLY inline double clamp(double value, double lo = 0.0, double hi = 1.0) {
    return value < lo ? lo : (value > hi ? hi : value);
}

/// The size of a buffer, however it arrives.
APIARY_EXPOSE APIARY_SIGNATURE("(nbytes: int) -> int") inline long long buffer_size(long long nbytes) {
    return nbytes;
}

/// Both at once.
APIARY_EXPOSE APIARY_POS_ONLY APIARY_SIGNATURE("(x: float, /) -> float") inline double twice(double x) {
    return 2 * x;
}

struct APIARY_EXPOSE Vec {
    APIARY_EXPOSE APIARY_POS_ONLY Vec(double x, double y) : x(x), y(y) {}

    APIARY_EXPOSE APIARY_SIGNATURE("(scale: float) -> None") explicit Vec(int scale) : x(scale), y(scale) {}

    APIARY_EXPOSE double x;
    APIARY_EXPOSE double y;

    APIARY_EXPOSE APIARY_POS_ONLY double dot(Vec const &other) const { return x * other.x + y * other.y; }

    APIARY_EXPOSE APIARY_SIGNATURE("(factor: float = 1.0) -> Vec") Vec scaled(double factor = 1.0) const {
        return {x * factor, y * factor};
    }

    APIARY_EXPOSE APIARY_POS_ONLY static Vec unit(double angle) { return {angle, angle}; }

    APIARY_EXPOSE APIARY_SIGNATURE("(n: int) -> Vec") static Vec diagonal(int n) { return {double(n), double(n)}; }
};

/// Positional-only methods of a class template, of a member template's
/// bindings, and of an operator, each named in nanobind's docstring per
/// instantiation.
template <typename T>
struct APIARY_EXPOSE APIARY_INSTANTIATE(Ruler, T(float, double)) Ruler {
    APIARY_EXPOSE Ruler() = default;

    APIARY_EXPOSE APIARY_POS_ONLY T stretch(T length, int times = 2) const { return length * times; }

    template <typename U>
    APIARY_EXPOSE APIARY_POS_ONLY APIARY_INSTANTIATE_MEMBER_AS("mark", U = int) APIARY_INSTANTIATE_MEMBER_AS("mark_wide", U = long)
    U mark(U at) const {
        return at;
    }

    APIARY_EXPOSE APIARY_POS_ONLY APIARY_OPERATOR("__add__") Ruler operator+(Ruler const &other) const { return other; }
};

/// A positional-only function template, one binding per instantiation.
template <typename T>
APIARY_EXPOSE APIARY_POS_ONLY APIARY_INSTANTIATE_AS("rescale_f", float) APIARY_INSTANTIATE_AS("rescale_i", int) T rescale(T value,
                                                                                                                          T factor) {
    return value * factor;
}

} // namespace einsums::fixture
