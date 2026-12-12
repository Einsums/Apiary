//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// Nested enums bind in their class's scope, as C++ scopes them, so two
// classes may each have a `Kind`. Exercises: two same-named nested enums,
// a constructor default naming the class's own enum (which needs the enum
// registered before the constructor's .def), an unscoped nested enum, a
// class template's nested enum (one per instantiation), and another class's
// method using a nested enum.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

struct APIARY_EXPOSE Reference {
    /// How the reference is formed.
    enum class APIARY_EXPOSE Kind { SpinOrbital, ClosedShell };

    APIARY_EXPOSE Kind kind = Kind::SpinOrbital;

    /// Make a reference of the given kind.
    APIARY_EXPOSE Reference(Kind kind = Kind::SpinOrbital) : kind(kind) {}
};

struct APIARY_EXPOSE Transform {
    /// The same name as Reference::Kind, in another class.
    enum class APIARY_EXPOSE Kind { Similarity, Unitary };

    /// An unscoped enum: its values are also class attributes.
    enum APIARY_EXPOSE Order { Forward, Backward };

    APIARY_EXPOSE Kind kind = Kind::Similarity;

    APIARY_EXPOSE Transform(Kind kind = Kind::Similarity, Order order = Forward) : kind(kind) {}

    /// Whether this transform suits a reference of the given kind.
    APIARY_EXPOSE bool suits(Reference::Kind reference) const { return reference == Reference::Kind::ClosedShell; }
};

template <typename T>
struct APIARY_EXPOSE APIARY_INSTANTIATE(Grid, T(float, double)) Grid {
    /// One per instantiation of Grid.
    enum class APIARY_EXPOSE Layout { Row, Column, Blocked = 4, Tiled };

    APIARY_EXPOSE Grid() = default;

    APIARY_EXPOSE Layout layout = Layout::Row;

    /// Change the layout.
    APIARY_EXPOSE void relayout(Layout to = Layout::Column) { layout = to; }
};

} // namespace einsums::fixture
