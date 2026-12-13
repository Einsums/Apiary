//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <variadic_pack.hpp>

namespace einsums::fixture {

template <typename... Ts> double sum_all(Ts... values) {
    return (0.0 + ... + values);
}

template <typename... Ts> double scaled_sum(double scale, Ts... values) {
    return scale * (0.0 + ... + values);
}

template double sum_all<double, double, double>(double, double, double);
template double scaled_sum<double, double>(double, double, double);

} // namespace einsums::fixture
