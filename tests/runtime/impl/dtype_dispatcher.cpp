//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <dtype_dispatcher.hpp>

namespace einsums::fixture {

template <typename T> T zero_value(int seed) {
    return static_cast<T>(seed);
}

template <typename T> T scaled_zero(int seed, bool normalize) {
    return static_cast<T>(seed) / (normalize ? 2 : 1);
}

Allocator::Allocator() = default;

template <typename T> T Allocator::allocate(int slot, bool intermediate) {
    return static_cast<T>(slot) + (intermediate ? T(0.5) : T(0));
}

template float  zero_value<float>(int);
template double zero_value<double>(int);
template float  scaled_zero<float>(int, bool);
template double scaled_zero<double>(int, bool);
template float  Allocator::allocate<float>(int, bool);
template double Allocator::allocate<double>(int, bool);

} // namespace einsums::fixture
