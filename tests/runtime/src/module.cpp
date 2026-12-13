//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <apiary_runtime/Modules.hpp>

APIARY_EXTENSION_MODULE(_core, m) {
    m.doc() = "Every Apiary binding fixture, built and imported by the runtime suite";
    apiary_runtime_register_all(m);
}
