//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include <overloads.hpp>

namespace einsums::fixture {

// Overloads answer differently, so a check can see which one was called.
int combine(int a, int b) {
    return a + b;
}

double unrelated(double x) {
    return x;
}

int combine(int a, int b, int scale) {
    return (a + b) * scale;
}

double widen(float) {
    return 32.0;
}

double widen(double) {
    return 64.0;
}

int single(int a) {
    return a;
}

int single(int a, int b) {
    return a + b;
}

Widget::Widget() = default;

Widget::Widget(int size) : _size(size) {}

void Widget::scale(double factor) {
    _size = static_cast<int>(_size * factor);
}

int Widget::size() const {
    return _size;
}

void Widget::scale(double x, double y) {
    _size = static_cast<int>(_size * x * y);
}

Widget Widget::make() {
    return Widget{};
}

Widget Widget::make(int size) {
    return Widget{size};
}

void Widget::shift(float) {
    _size += 1;
}

void Widget::shift(double) {
    _size += 2;
}

} // namespace einsums::fixture
