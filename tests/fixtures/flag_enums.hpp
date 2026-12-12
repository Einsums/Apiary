//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// APIARY_FLAG binds an enum as a Python enum.Flag. Exercises: a scoped flag
// enum with a zero member and a combined member, a function taking a
// combination that is no single enumerator, one returning such a combination,
// a flag enum nested in a class, and a plain enum beside them, which stays an
// enum.Enum.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

/// What a handle may do.
enum class APIARY_EXPOSE APIARY_FLAG Access : unsigned{
    Empty   = 0,
    Read    = 1,
    Write   = 2,
    Execute = 4,
    /// Every permission.
    All = 7,
};

/// The raw bits of an access set.
APIARY_EXPOSE inline unsigned bits(Access access) {
    return static_cast<unsigned>(access);
}

/// Read and write together: no single enumerator.
APIARY_EXPOSE inline Access read_write() {
    return static_cast<Access>(static_cast<unsigned>(Access::Read) | static_cast<unsigned>(Access::Write));
}

struct APIARY_EXPOSE Stream {
    /// How a stream is opened.
    enum APIARY_EXPOSE APIARY_FLAG Mode{In = 1, Out = 2, Binary = 8};

    APIARY_EXPOSE explicit Stream(Mode mode = In) : mode(mode) {}

    APIARY_EXPOSE Mode mode;
};

/// Not a flag enum: still an enum.Enum.
enum class APIARY_EXPOSE Color { Red, Green };

} // namespace einsums::fixture
