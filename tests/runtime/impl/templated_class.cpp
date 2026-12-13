//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <templated_class.hpp>

namespace einsums::fixture {

template <typename T, int N> Tensor<T, N>::Tensor() = default;

template <typename T, int N> int Tensor<T, N>::size() const {
    return static_cast<int>(sizeof(T));
}

template <typename T, int N> int Tensor<T, N>::rank() const {
    return N;
}

template <typename T, int N> View<T, N>::View() = default;

template <typename T, int N> int View<T, N>::stride(int dim) const {
    return dim + 1;
}

template <typename Element, int Rank> Block<Element, Rank>::Block() = default;

template <typename Element, int Rank>
template <typename... Dims>
Block<Element, Rank>::Block(Dims... dims) : _size((1 * ... * dims)) {}

template <typename Element, int Rank> int Block<Element, Rank>::size() const {
    return _size;
}

template class Tensor<float, 1>;
template class Tensor<float, 2>;
template class Tensor<double, 1>;
template class Tensor<double, 2>;
template class View<double, 2>;
template class Block<float, 1>;
template class Block<float, 2>;
template class Block<double, 1>;
template class Block<double, 2>;
template Block<float, 1>::Block(int);
template Block<double, 1>::Block(int);
template Block<float, 2>::Block(int, int);
template Block<double, 2>::Block(int, int);

} // namespace einsums::fixture
