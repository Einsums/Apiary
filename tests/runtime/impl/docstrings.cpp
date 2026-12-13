//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <docstrings.hpp>

namespace einsums::fixture {

double every_section(double value, double factor) {
    return value * factor;
}

double brief_only(double x) {
    return x;
}

double sparse_params(double x, double y) {
    return x + y;
}

double bare_deprecated(double x) {
    return x;
}

double rest_in_prose(double x) {
    return x;
}

double with_math(double x) {
    return x * x;
}

double only_a_dropped_command(double x) {
    return x;
}

} // namespace einsums::fixture
