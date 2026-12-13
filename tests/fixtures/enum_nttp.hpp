//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// Fixture: an enum used as a non-type template parameter (NTTP). Exercises
// the enum-NTTP path — the instantiation directive names enumerators
// (``StorageOrder::RowMajor``), which apiary rewrites to their fully-qualified
// form (``einsums::fixture::StorageOrder::RowMajor``) so the generated bindings
// compile at module scope, and names each instantiation after the
// enumerator leaf (``Storage_float_RowMajor``).
//
// Covers both a class template (cross-product @instantiate over a type and
// an enum parameter) and a free-function template (@instantiate_as pinning
// the enum parameter).

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

enum class APIARY_EXPOSE StorageOrder : int {
    /// Row-major contiguous storage.
    RowMajor = 0,
    /// Column-major contiguous storage.
    ColumnMajor = 1,
};

/// Storage parameterized on element type and an enum memory layout.
template <typename T, StorageOrder L>
class APIARY_EXPOSE APIARY_INSTANTIATE(Storage, T(float, double), L(StorageOrder::RowMajor, StorageOrder::ColumnMajor)) Storage {
  public:
    /// Default-construct empty storage.
    APIARY_EXPOSE Storage();

    /// Total element count.
    APIARY_EXPOSE int size() const;
};

/// Free-function template pinned per enum layout via @instantiate_as.
template <StorageOrder L>
APIARY_EXPOSE APIARY_INSTANTIATE_AS("transpose_row", StorageOrder::RowMajor)
    APIARY_INSTANTIATE_AS("transpose_col", StorageOrder::ColumnMajor) int transpose(int x);

} // namespace einsums::fixture
