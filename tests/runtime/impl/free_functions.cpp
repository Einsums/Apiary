//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <free_functions.hpp>

namespace einsums::fixture {

int add(int a, int b) {
    return a + b;
}

int scaled_add(int a, int b, int scale) {
    return (a + b) * scale;
}

double heavy_compute(double seed) {
    return seed * 2;
}

} // namespace einsums::fixture
