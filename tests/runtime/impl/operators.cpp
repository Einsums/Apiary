//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <operators.hpp>

namespace einsums::fixture {

Money::Money() = default;

Money::Money(double amount) : _amount(amount) {}

Money Money::operator+(Money const &rhs) const {
    return Money{_amount + rhs._amount};
}

Money &Money::operator+=(Money const &rhs) {
    _amount += rhs._amount;
    return *this;
}

Money Money::operator-() const {
    return Money{-_amount};
}

bool Money::operator==(Money const &rhs) const {
    return _amount == rhs._amount;
}

bool Money::operator<(Money const &rhs) const {
    return _amount < rhs._amount;
}

double Money::operator[](int index) const {
    return _amount * index;
}

double Money::operator()(double scale) const {
    return _amount * scale;
}

Money::operator bool() const {
    return _amount != 0;
}

Money::operator double() const {
    return _amount;
}

} // namespace einsums::fixture
