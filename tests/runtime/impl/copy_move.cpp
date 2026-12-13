//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <copy_move.hpp>

namespace einsums::fixture {

SheetView::SheetView() = default;

Sheet::Sheet() = default;

Sheet::Sheet(Sheet const &, int) {}

Sheet::Sheet(Sheet &&) noexcept {}

Sheet::Sheet(SheetView const &) {}

Notebook::Notebook() = default;

Notebook::Notebook(Notebook const &) {}

} // namespace einsums::fixture
