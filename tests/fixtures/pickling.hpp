//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// APIARY_PICKLE and APIARY_COPY. Exercises: a member to_state with a static
// from_state, free functions found from the class's namespace, qualified
// names, a class template, and a bound subclass with neither, which pickling
// and copying must refuse rather than save or copy as its base.

#pragma once

#include <apiary/Annotations.hpp>

// The golden suites parse with -nostdinc++; the runtime check compiles against
// the real library.
#if __has_include(<string>)
#    include <string>
#    include <tuple>
#    include <utility>
#else
namespace std {
class string {
  public:
    string(char const *);
};
template <typename... T>
class tuple {
  public:
    tuple(T const &...);
};
template <typename A, typename B>
struct pair {
    A first;
    B second;
};
// Every tuple here holds one type twice.
template <unsigned long I, typename T, typename... Rest>
T const &get(tuple<T, Rest...> const &);
} // namespace std
#endif

namespace einsums::fixture {

struct APIARY_EXPOSE APIARY_PICKLE(state, from_state) APIARY_COPY Spot {
    APIARY_EXPOSE Spot(double x_, double y_) : x(x_), y(y_) {}

    APIARY_EXPOSE double x;
    APIARY_EXPOSE double y;

    std::tuple<double, double> state() const { return {x, y}; }

    static Spot from_state(std::tuple<double, double> const &s) { return {std::get<0>(s), std::get<1>(s)}; }
};

/// A Spot with a height; bound without APIARY_PICKLE or APIARY_COPY of its own.
struct APIARY_EXPOSE Spot3 : Spot {
    APIARY_EXPOSE Spot3(double x_, double y_, double z_) : Spot(x_, y_), z(z_) {}

    APIARY_EXPOSE double z;
};

struct APIARY_EXPOSE APIARY_PICKLE(save_ledger, load_ledger) Ledger {
    APIARY_EXPOSE Ledger(std::string owner_, int balance_) : owner(owner_), balance(balance_) {}

    APIARY_EXPOSE std::string owner;
    APIARY_EXPOSE int         balance;
};

inline std::pair<std::string, int> save_ledger(Ledger const &l) {
    return {l.owner, l.balance};
}

inline Ledger load_ledger(std::pair<std::string, int> const &s) {
    return {s.first, s.second};
}

struct Badge;

namespace detail {
std::string badge_text(Badge const &b);
Badge       badge_from(std::string const &text);
} // namespace detail

struct APIARY_EXPOSE APIARY_PICKLE(detail::badge_text, einsums::fixture::detail::badge_from) Badge {
    APIARY_EXPOSE explicit Badge(std::string text_) : text(text_) {}

    APIARY_EXPOSE std::string text;
};

inline std::string detail::badge_text(Badge const &b) {
    return b.text;
}

inline Badge detail::badge_from(std::string const &text) {
    return Badge(text);
}

template <typename T>
struct APIARY_EXPOSE APIARY_INSTANTIATE(Duo, T(int, double)) APIARY_PICKLE(state, from_state) APIARY_COPY Duo {
    APIARY_EXPOSE Duo(T a_, T b_) : a(a_), b(b_) {}

    APIARY_EXPOSE T a;
    APIARY_EXPOSE T b;

    std::tuple<T, T> state() const { return {a, b}; }

    static Duo from_state(std::tuple<T, T> const &s) { return {std::get<0>(s), std::get<1>(s)}; }
};

} // namespace einsums::fixture
