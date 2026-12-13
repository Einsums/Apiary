//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// APIARY_REPR binds __repr__ from operator<< or to_string; APIARY_REPR_FROM
// from a named function. Exercises: operator<<, a to_string found by ADL, a
// member function, an unqualified free function returning char const *, a
// qualified free function, and a class template with an operator<< template,
// bound per instantiation.

#pragma once

#include <apiary/Annotations.hpp>

// The golden suites parse with -nostdinc++; the runtime check compiles against
// the real library.
#if __has_include(<ostream>)
#    include <ostream>
#    include <string>
#else
namespace std {
template <typename C>
struct char_traits;
template <typename C, typename Traits>
class basic_ostream;
using ostream = basic_ostream<char, char_traits<char>>;
class string {
  public:
    string(char const *);
};
ostream &operator<<(ostream &, char const *);
ostream &operator<<(ostream &, double);
} // namespace std
#endif

namespace einsums::fixture {

struct APIARY_EXPOSE APIARY_REPR Point {
    APIARY_EXPOSE Point(double x, double y) : x(x), y(y) {}

    double x;
    double y;
};

inline std::ostream &operator<<(std::ostream &os, Point const &p) {
    return os << "Point(" << p.x << ", " << p.y << ")";
}

struct APIARY_EXPOSE APIARY_REPR Celsius {
    APIARY_EXPOSE explicit Celsius(double degrees) : degrees(degrees) {}

    double degrees;
};

inline std::string to_string(Celsius const &) {
    return "Celsius(...)";
}

struct APIARY_EXPOSE APIARY_REPR_FROM(describe) Figure {
    APIARY_EXPOSE Figure() = default;

    std::string describe() const { return "Figure()"; }
};

struct APIARY_EXPOSE APIARY_REPR_FROM(label_text) Label {
    APIARY_EXPOSE Label() = default;
};

inline char const *label_text(Label const &) {
    return "Label()";
}

struct APIARY_EXPOSE APIARY_REPR_FROM(einsums::fixture::crate_text) Crate {
    APIARY_EXPOSE Crate() = default;
};

inline std::string crate_text(Crate const &) {
    return "Crate()";
}

template <typename T>
struct APIARY_EXPOSE APIARY_REPR APIARY_INSTANTIATE(Pair, T(int, double)) Pair {
    APIARY_EXPOSE Pair() = default;

    T first{};
};

template <typename T>
std::ostream &operator<<(std::ostream &os, Pair<T> const &p) {
    return os << "Pair(" << p.first << ")";
}

} // namespace einsums::fixture
