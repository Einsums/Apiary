//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <simple_class.hpp>

namespace einsums::fixture {

Shape::Shape() : public_field(0) {}

Shape::Shape(int dim) : public_field(0), _dim(dim) {}

int Shape::rank() const {
    return 1;
}

bool Shape::operator==(Shape const &other) const {
    return _dim == other._dim;
}

int Shape::get_dim() const {
    return _dim;
}

void Shape::set_dim(int value) {
    _dim = value;
}

} // namespace einsums::fixture
