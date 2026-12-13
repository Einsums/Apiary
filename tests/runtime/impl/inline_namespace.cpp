//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <inline_namespace.hpp>

namespace einsums::fixture {

Silhouette::Silhouette() = default;

int Silhouette::rank() const {
    return 1;
}

Gadget::Gadget() = default;

int Gadget::rank() const {
    return 2;
}

Gadget make(Grain) {
    return Gadget{};
}

int merge_ranks(int a, int b) {
    return a * 10 + b;
}

} // namespace einsums::fixture
