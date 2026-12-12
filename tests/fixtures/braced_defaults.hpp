//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// Default arguments written as a bare braced initializer. The binding cannot
// copy `= {}` verbatim (py::arg's operator= is a template and cannot deduce
// from a braced list), so it spells the parameter's type in front of the
// braces. Exercises: an aggregate, a class with a constructor, a const
// reference, standard containers empty and with elements, std::optional,
// a pointer, a scalar, and the spelled-out form for comparison.

#pragma once

#include <apiary/Annotations.hpp>

// The golden suites parse with -nostdinc++, so goldens do not depend on the
// host's standard library, and get minimal stand-ins as in std_types.hpp; the
// compile check builds against the real library. A default argument needs a
// complete type, so the stand-ins are defined, not only declared;
// std::initializer_list has the shape the compiler requires.
#if __has_include(<string>)
#    include <initializer_list>
#    include <optional>
#    include <string>
#    include <vector>
#else
namespace std {
using size_t = decltype(sizeof 0);
template <typename E>
class initializer_list {
    E const *_begin = nullptr;
    size_t   _size  = 0;

  public:
    constexpr initializer_list() noexcept = default;
};
template <typename T>
class optional {
  public:
    constexpr optional() noexcept = default;
};
template <typename T>
class vector {
  public:
    vector() = default;
    vector(initializer_list<T>) {}
};
class string {
  public:
    string() = default;
};
} // namespace std
#endif

namespace einsums::fixture {

struct APIARY_EXPOSE Options {
    APIARY_EXPOSE int depth = 1;
};

class APIARY_EXPOSE Settings {
  public:
    APIARY_EXPOSE Settings() = default;
    APIARY_EXPOSE explicit Settings(int level) : _level(level) {}
    APIARY_EXPOSE int level() const { return _level; }

  private:
    int _level = 2;
};

/// Aggregate, empty braces.
APIARY_EXPOSE int braced(Options options = {});

/// Aggregate, spelled out with its type.
APIARY_EXPOSE int typed(Options options = Options{});

/// Class with a default constructor, through a const reference.
APIARY_EXPOSE int by_ref(Settings const &settings = {});

/// Class with a constructor taking an argument.
APIARY_EXPOSE int with_args(Settings settings = Settings{4});

/// Empty container.
APIARY_EXPOSE std::size_t count(std::vector<std::size_t> const &shape = {});

/// Container with elements.
APIARY_EXPOSE std::size_t total(std::vector<int> values = {1, 2, 3});

/// Empty string.
APIARY_EXPOSE std::size_t length(std::string const &text = {});

/// Empty optional, which is None in Python.
APIARY_EXPOSE int maybe(std::optional<int> value = {});

/// Null pointer, which is None in Python.
APIARY_EXPOSE int pointer(Options const *options = {});

/// Value-initialized scalar.
APIARY_EXPOSE double scalar(double x = {});

} // namespace einsums::fixture
