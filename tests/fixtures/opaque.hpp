//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// APIARY_OPAQUE binds a standard container as a class of its own, the same
// object on both sides. Exercises: a std::vector and a std::map alias, a
// function changing a container in place through the aliased type as
// written, one taking the alias, one returning it, a field holding one, and
// methods taking and returning one.

#pragma once

#include <apiary/Annotations.hpp>

// The golden suites parse with -nostdinc++; the runtime check compiles against
// the real library. The stand-in std::string is an alias of basic_string with
// no preferred name, as in the MSVC library, so a template argument reaches
// Apiary only as the canonical basic_string<char, ...>; libc++ names it back
// to std::string, which would hide that case.
#if __has_include(<vector>)
#    include <map>
#    include <string>
#    include <vector>
#else
namespace std {
template <typename T>
struct allocator {};
template <typename T>
struct less {};
template <typename A, typename B>
struct pair {
    A first;
    B second;
};
template <typename C>
struct char_traits {};
template <typename C, typename Traits = char_traits<C>, typename Alloc = allocator<C>>
class basic_string {
  public:
    basic_string(C const *);
};
using string = basic_string<char>;
template <typename T, typename Alloc = allocator<T>>
class vector {
  public:
    void          push_back(T const &);
    unsigned long size() const;
    T            &operator[](unsigned long);
    T const      &operator[](unsigned long) const;
};
template <typename K, typename V, typename Compare = less<K>, typename Alloc = allocator<pair<K const, V>>>
class map {
  public:
    V &operator[](K const &);
};
} // namespace std
#endif

namespace einsums::fixture {

/// Integers, shared with C++ rather than copied.
using IntVector APIARY_EXPOSE APIARY_OPAQUE = std::vector<int>;

using Weights APIARY_EXPOSE APIARY_OPAQUE = std::map<std::string, double>;

/// Append the squares of 1..n, in place.
APIARY_EXPOSE inline void append_squares(std::vector<int> &values, int n) {
    for (int i = 1; i <= n; ++i) {
        values.push_back(i * i);
    }
}

/// The sum of the values.
APIARY_EXPOSE inline int vector_total(IntVector const &values) {
    int sum = 0;
    for (unsigned long i = 0; i < values.size(); ++i) {
        sum += values[i];
    }
    return sum;
}

/// The first n integers.
APIARY_EXPOSE inline IntVector first_n(int n) {
    IntVector out;
    for (int i = 0; i < n; ++i) {
        out.push_back(i);
    }
    return out;
}

/// Set a weight, in place.
APIARY_EXPOSE inline void set_weight(Weights &weights, std::string const &key, double value) {
    weights[key] = value;
}

struct APIARY_EXPOSE Bag {
    APIARY_EXPOSE Bag() = default;

    APIARY_EXPOSE IntVector items;

    /// Append values to the items.
    APIARY_EXPOSE void extend(std::vector<int> const &more) {
        for (unsigned long i = 0; i < more.size(); ++i) {
            items.push_back(more[i]);
        }
    }

    /// A copy of the items.
    APIARY_EXPOSE IntVector copy() const { return items; }
};

} // namespace einsums::fixture
