//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// Overloads declared separately. Each C++ overload is its own BoundFunction
// or BoundMethod, so the stub's @overload decision has to look across all of
// them. Exercises: decorators on every variant, variants written together
// even when another declaration sits between them, variants that collapse
// to one Python signature written once, and constructors that are hidden or
// deleted left out of the count.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

/// Combine two values.
APIARY_EXPOSE int combine(int a, int b);

/// Unrelated function between two overloads of combine.
APIARY_EXPOSE double unrelated(double x);

/// Combine two values with a scale factor.
APIARY_EXPOSE int combine(int a, int b, int scale);

/// Widen a single-precision value.
APIARY_EXPOSE double widen(float x);

/// Widen a double-precision value; the same Python signature as above.
APIARY_EXPOSE double widen(double x);

/// The only overload of single that is bound.
APIARY_EXPOSE int single(int a);

APIARY_HIDE int single(int a, int b);

class APIARY_EXPOSE APIARY_NOCOPY Widget {
  public:
    /// The one bound constructor.
    APIARY_EXPOSE Widget();

    APIARY_HIDE explicit Widget(int size);

    APIARY_EXPOSE Widget(Widget const &) = delete;

    // Hidden, but make() returns by value and both backends need a move.
    APIARY_HIDE Widget(Widget &&) = default;

    /// Scale by one factor.
    APIARY_EXPOSE void scale(double factor);

    /// Unrelated method between two overloads of scale.
    APIARY_EXPOSE int size() const;

    /// Scale each axis by its own factor.
    APIARY_EXPOSE void scale(double x, double y);

    /// Make a default widget.
    APIARY_EXPOSE static Widget make();

    /// Make a widget of a given size.
    APIARY_EXPOSE static Widget make(int size);

    /// Shift by a single-precision amount.
    APIARY_EXPOSE void shift(float amount);

    /// Shift by a double-precision amount; the same Python signature as above.
    APIARY_EXPOSE void shift(double amount);

  private:
    int _size = 0;
};

} // namespace einsums::fixture
