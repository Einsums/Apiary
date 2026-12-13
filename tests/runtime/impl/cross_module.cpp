//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <cross_module.hpp>

namespace einsums::fixture {

Form::Form() = default;

double Form::area() const {
    return 0.0;
}

Circle::Circle() = default;

double Circle::area() const {
    return 3.0;
}

Circle enclosing_circle(Form const &) {
    return Circle{};
}

double undocumented(double x) {
    return x;
}

double rst_only(double x) {
    return x;
}

} // namespace einsums::fixture
