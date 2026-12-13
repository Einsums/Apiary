//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <enums.hpp>

namespace einsums::fixture {

Engine::State Engine::current_state() const {
    return State::Running;
}

} // namespace einsums::fixture
