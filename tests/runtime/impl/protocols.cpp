//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <protocols.hpp>

#include <cstdint>
#include <vector>

namespace einsums::fixture {

template <typename T> unsigned long FieldView<T>::rank() const {
    return _rank;
}

template <typename T> unsigned long FieldView<T>::dim(unsigned long axis) const {
    return _dims[axis];
}

template <typename T> long long FieldView<T>::stride(unsigned long axis) const {
    return _strides[axis];
}

template <typename T> T *FieldView<T>::data() {
    return _data;
}

// Holds 0, 1, ..., 5 as two rows of three.
template <typename T> Field<T>::Field() {
    for (int i = 0; i < 6; ++i) {
        _values[i] = static_cast<T>(i);
    }
}

template <typename T> unsigned long Field<T>::rank() const {
    return 2;
}

template <typename T> unsigned long Field<T>::dim(unsigned long axis) const {
    return axis == 0 ? 2 : 3;
}

template <typename T> long long Field<T>::stride(unsigned long axis) const {
    return axis == 0 ? 3 : 1;
}

template <typename T> template <typename Index> T Field<T>::at(Index const &idx) const {
    return _values[idx[0] * stride(0) + idx[1] * stride(1)];
}

template <typename T> template <typename Index> void Field<T>::set(Index const &idx, T value) {
    _values[idx[0] * stride(0) + idx[1] * stride(1)] = value;
}

template <typename T> template <typename Specs> FieldView<T> Field<T>::view(Specs const &specs) const {
    FieldView<T> out;
    long long    offset = 0;
    for (unsigned long axis = 0; axis < 2; ++axis) {
        Slice const &s = specs[axis];
        switch (s.kind) {
        case Slice::Kind::Index:
            offset += s.index * stride(axis);
            break;
        case Slice::Kind::Range: {
            long long const n = s.step > 0 ? (s.stop - s.start + s.step - 1) / s.step : (s.start - s.stop - s.step - 1) / -s.step;
            offset += s.start * stride(axis);
            out._dims[out._rank]    = static_cast<unsigned long>(n > 0 ? n : 0);
            out._strides[out._rank] = stride(axis) * s.step;
            ++out._rank;
            break;
        }
        case Slice::Kind::Full:
            out._dims[out._rank]    = dim(axis);
            out._strides[out._rank] = stride(axis);
            ++out._rank;
            break;
        }
    }
    out._data = const_cast<T *>(_values) + offset;
    return out;
}

template <typename T> T *Field<T>::data() {
    return _values;
}

template <typename T> T *Field<T>::begin() {
    return _values;
}

template <typename T> T *Field<T>::end() {
    return _values + 6;
}

template class FieldView<double>;
template class Field<double>;
// The binding indexes with std::int64_t, which is long on Linux and long long
// on macOS and Windows: instantiating for either spelling misses the other.
template double Field<double>::at(std::vector<std::int64_t> const &) const;
template void   Field<double>::set(std::vector<std::int64_t> const &, double);
template FieldView<double> Field<double>::view(std::vector<Slice> const &) const;

Node::Node() = default;

int Node::id() const {
    return 7;
}

} // namespace einsums::fixture
