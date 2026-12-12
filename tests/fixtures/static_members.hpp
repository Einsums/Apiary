//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// Static data members bind as class attributes, and const members (static
// or not) bind read-only, since the writable form does not compile for
// them. Exercises: constexpr, static const, a plain static, a static
// marked APIARY_READONLY, a hidden static, a const instance field, and a
// static member of a class template, bound per instantiation.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

struct APIARY_EXPOSE Config {
    APIARY_EXPOSE Config() = default;

    /// Format version, fixed at compile time.
    APIARY_EXPOSE static constexpr int version = 3;

    /// Largest allowed rank.
    APIARY_EXPOSE static int const max_rank;

    /// Global scale factor; Python may change it.
    APIARY_EXPOSE static inline double scale = 1.5;

    /// Default tolerance; writable in C++, read-only from Python.
    APIARY_EXPOSE APIARY_READONLY static inline double tolerance = 1e-10;

    APIARY_HIDE static inline int internal_counter = 0;

    /// Identifier fixed at construction.
    APIARY_EXPOSE int const id = 0;

    /// Ordinary instance field.
    APIARY_EXPOSE int value = 0;
};

template <typename T>
struct APIARY_EXPOSE APIARY_INSTANTIATE(Limits, T(float, double)) Limits {
    /// Size of the element type in bytes.
    APIARY_EXPOSE static constexpr int element_size = sizeof(T);
};

} // namespace einsums::fixture
