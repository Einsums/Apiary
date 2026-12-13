//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <member_template.hpp>

namespace einsums::fixture {

Workspace::Workspace() = default;

template <typename U> U Workspace::allocate(int slot_id) {
    return static_cast<U>(slot_id) / 2;
}

template float  Workspace::allocate<float>(int);
template double Workspace::allocate<double>(int);

} // namespace einsums::fixture
