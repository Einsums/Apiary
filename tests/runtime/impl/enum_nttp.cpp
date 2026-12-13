//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <enum_nttp.hpp>

namespace einsums::fixture {

template <typename T, StorageOrder L> Storage<T, L>::Storage() = default;

template <typename T, StorageOrder L> int Storage<T, L>::size() const {
    return static_cast<int>(sizeof(T)) * 10 + static_cast<int>(L);
}

template <StorageOrder L> int transpose(int x) {
    return L == StorageOrder::RowMajor ? x : -x;
}

template class Storage<float, StorageOrder::RowMajor>;
template class Storage<float, StorageOrder::ColumnMajor>;
template class Storage<double, StorageOrder::RowMajor>;
template class Storage<double, StorageOrder::ColumnMajor>;
template int transpose<StorageOrder::RowMajor>(int);
template int transpose<StorageOrder::ColumnMajor>(int);

} // namespace einsums::fixture
