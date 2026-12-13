//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// APIARY_NOCOPY and APIARY_NOMOVE leave out exactly the copy and the move
// constructor, as C++ defines them, from the binding and the stub alike.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

/// @brief A view whose name starts with Sheet's.
class APIARY_EXPOSE SheetView {
  public:
    APIARY_EXPOSE SheetView();
};

/// @brief A class that is neither copied nor moved from Python.
class APIARY_EXPOSE APIARY_NOCOPY APIARY_NOMOVE Sheet {
  public:
    APIARY_EXPOSE Sheet();
    /// @brief A copy constructor, though it takes a defaulted second parameter: left out.
    APIARY_EXPOSE Sheet(Sheet const &other, int depth = 0);
    /// @brief A move constructor: left out.
    APIARY_EXPOSE Sheet(Sheet &&other) noexcept;
    /// @brief Not a copy constructor, though its parameter's type begins with the class's name: kept.
    APIARY_EXPOSE explicit Sheet(SheetView const &view);
};

/// @brief A copy constructor without APIARY_NOCOPY: bound. (A move
/// constructor could not be: pybind11 cannot pass a bound class by rvalue
/// reference, and refuses it as an unbindable parameter.)
class APIARY_EXPOSE Notebook {
  public:
    APIARY_EXPOSE Notebook();
    /// @brief A copy constructor.
    APIARY_EXPOSE Notebook(Notebook const &other);
};

} // namespace einsums::fixture
