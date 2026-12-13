//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <templated_function_bools.hpp>

namespace einsums::fixture {

// Each flag adds its own digit, so a check can read which instantiation ran.
template <bool TransA, bool TransB, typename T> T apply(T const x, Payload<T> &b) {
    return x + b.value + (TransA ? 10 : 0) + (TransB ? 100 : 0);
}

template <bool Conjugate, typename T> void scale_inplace(Payload<T> &b, T const factor) {
    b.value = b.value * factor + (Conjugate ? 1 : 0);
}

template <bool Normalize, typename T> void rescale(Payload<T> &b) {
    b.value = Normalize ? 1 : b.value;
}

template <bool Wrap, bool Clamp, typename T> void bound(Payload<T> &b) {
    b.value += (Wrap ? 10 : 0) + (Clamp ? 100 : 0);
}

#define APIARY_RUNTIME_BOOLS(T)                                                                                                            \
    template T    apply<false, false, T>(T const, Payload<T> &);                                                                           \
    template T    apply<false, true, T>(T const, Payload<T> &);                                                                            \
    template T    apply<true, false, T>(T const, Payload<T> &);                                                                            \
    template T    apply<true, true, T>(T const, Payload<T> &);                                                                             \
    template void scale_inplace<false, T>(Payload<T> &, T const);                                                                          \
    template void scale_inplace<true, T>(Payload<T> &, T const);                                                                           \
    template void rescale<false, T>(Payload<T> &);                                                                                         \
    template void rescale<true, T>(Payload<T> &);

APIARY_RUNTIME_BOOLS(float)
APIARY_RUNTIME_BOOLS(double)

template void bound<false, false, float>(Payload<float> &);
template void bound<false, true, float>(Payload<float> &);
template void bound<true, false, float>(Payload<float> &);
template void bound<true, true, float>(Payload<float> &);

} // namespace einsums::fixture
