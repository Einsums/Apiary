//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <default_args.hpp>

namespace einsums::fixture {

Solver::Solver() = default;

void Solver::run(Mode) {}

void arrange(Ordering) {}

void sort_by(SortOrder) {}

template <typename T> void translate(Offset<T> &p, Offset<T> delta) {
    p.x += delta.x;
    p.y += delta.y;
}

template void translate<double>(Offset<double> &, Offset<double>);

double taper(double x, double falloff, int offset) {
    return x * falloff + offset;
}

void configure(bool, char) {}

} // namespace einsums::fixture
