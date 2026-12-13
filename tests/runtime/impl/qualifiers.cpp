//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <qualifiers.hpp>

namespace einsums::fixture {

// Each overload of value() answers differently, so a check can see which one
// the binding called.
Handle::Handle() = default;

double Handle::value() const & {
    return 1.0;
}

double Handle::value() & {
    return 2.0;
}

double Handle::value() && {
    return 3.0;
}

double Handle::value() const && {
    return 4.0;
}

void Handle::reset() {}

void Handle::reset(double) {}

bool Handle::empty() const noexcept {
    return true;
}

} // namespace einsums::fixture
