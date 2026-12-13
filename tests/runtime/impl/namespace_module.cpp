//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <namespace_module.hpp>

namespace einsums::fixture {

namespace graph {

int inherited(int x) {
    return x + 1;
}

int overridden(int x) {
    return x + 2;
}

} // namespace graph

int top_level(int x) {
    return x + 3;
}

} // namespace einsums::fixture
