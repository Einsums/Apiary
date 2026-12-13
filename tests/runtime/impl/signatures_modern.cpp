//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <signatures_modern.hpp>

namespace einsums::fixture {

template <Addable T> T summed(T const *values, int count) {
    T sum{};
    for (int i = 0; i < count; ++i) {
        sum = sum + values[i];
    }
    return sum;
}

template <typename T>
    requires Addable<T>
T total_checked(T const *values, int count) {
    return summed(values, count);
}

template <typename T> typename Traits<T>::ValueType identity(typename Traits<T>::ValueType v) {
    return v;
}

auto midpoint(double a, double b) -> double {
    return (a + b) / 2;
}

template double summed<double>(double const *, int);
template double total_checked<double>(double const *, int);
template double identity<double>(double);

} // namespace einsums::fixture
