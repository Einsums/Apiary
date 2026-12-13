//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// APIARY_TRAMPOLINE. Exercises: an abstract class with a pure, an ordinary and
// a noexcept virtual, called from C++; a bound subclass without a trampoline,
// which shares the hierarchy's holder; a trampolined grandchild that inherits
// virtuals through it; an argument taken by rvalue reference; a holder that keeps Python objects alive from C++; a
// class template; and virtuals inherited from a class template base, by a class and by a class template.

#pragma once

#include <apiary/Annotations.hpp>

// The golden suites parse with -nostdinc++; the runtime check compiles against
// the real library.
#if __has_include(<string>)
#    include <memory>
#    include <string>
#    include <utility>
#    include <vector>
#else
namespace std {
using size_t = decltype(sizeof 0);
template <typename T>
T &&move(T &);
class string {
  public:
    string(char const *);
    string &operator+=(string const &);
};
template <typename T>
class shared_ptr {
  public:
    T *operator->() const;
};
template <typename T>
class vector {
  public:
    void     push_back(T const &);
    size_t   size() const;
    T const &operator[](size_t) const;
};
} // namespace std
#endif

namespace einsums::fixture {

struct APIARY_EXPOSE APIARY_TRAMPOLINE Creature {
    APIARY_EXPOSE Creature() : eaten(0) {}
    virtual ~Creature() = default;

    APIARY_EXPOSE virtual std::string sound() const = 0;
    APIARY_EXPOSE virtual int legs() const { return 4; }
    APIARY_EXPOSE virtual void feed(int grams) { eaten += grams; }
    APIARY_EXPOSE virtual int tag() const noexcept { return 7; }
    APIARY_EXPOSE virtual std::string chew(std::string &&bone) { return std::move(bone); }

    APIARY_EXPOSE int eaten;
};

/// What a creature says, asked from C++.
APIARY_EXPOSE inline std::string describe(Creature const &c) { return c.sound(); }

/// Its legs, asked from C++.
APIARY_EXPOSE inline int count_legs(Creature const &c) { return c.legs() + c.tag() - c.tag(); }

/// Feed it twice from C++; what it has eaten.
APIARY_EXPOSE inline int feed_twice(Creature &c, int grams) {
    c.feed(grams);
    c.feed(grams);
    return c.eaten;
}

/// Hand it a bone from C++, as a temporary.
APIARY_EXPOSE inline std::string give_bone(Creature &c) { return c.chew(std::string("bone")); }

struct APIARY_EXPOSE Hound : Creature {
    APIARY_EXPOSE Hound() = default;

    APIARY_EXPOSE std::string sound() const override { return "woof"; }
};

struct APIARY_EXPOSE APIARY_TRAMPOLINE Pup : Hound {
    APIARY_EXPOSE Pup() = default;

    APIARY_EXPOSE virtual std::string toy() const { return "ball"; }
};

/// Its toy, asked from C++.
APIARY_EXPOSE inline std::string favourite(Pup const &p) { return p.toy(); }

/// Keeps creatures, so C++ holds them after Python lets go.
struct APIARY_EXPOSE Kennel {
    APIARY_EXPOSE Kennel() = default;

    APIARY_EXPOSE void admit(std::shared_ptr<Creature> c) { residents.push_back(c); }

    /// Every resident's sound, in order.
    APIARY_EXPOSE std::string chorus() const {
        std::string out("");
        for (std::size_t i = 0; i < residents.size(); ++i) {
            out += residents[i]->sound();
        }
        return out;
    }

    std::vector<std::shared_ptr<Creature>> residents;
};

template <typename T>
struct APIARY_EXPOSE APIARY_TRAMPOLINE APIARY_INSTANTIATE(Dial, T(int, double)) Dial {
    APIARY_EXPOSE Dial() = default;
    virtual ~Dial() = default;

    APIARY_EXPOSE virtual T read(T scale) const { return scale; }
};

/// A double dial's reading at scale 2, asked from C++.
APIARY_EXPOSE inline double sample(Dial<double> const &g) { return g.read(2.0); }

/// Over a bound instantiation of Dial, which stays its Python base.
struct APIARY_EXPOSE APIARY_TRAMPOLINE Knob : Dial<double> {
    APIARY_EXPOSE Knob() = default;

    APIARY_EXPOSE virtual int turns() const { return 0; }
};

/// A knob's turns plus its reading at scale 2, asked from C++.
APIARY_EXPOSE inline double twist(Knob const &k) { return k.turns() + k.read(2.0); }

/// A class template whose virtuals reach Python only through the trampolines
/// of the classes derived from it; it has no instantiation of its own.
template <typename T, int Scale>
struct APIARY_EXPOSE Probe {
    virtual ~Probe() = default;

    APIARY_EXPOSE virtual T measure(T x) const { return x * Scale; }
    APIARY_EXPOSE virtual std::string label() const { return "probe"; }
    APIARY_EXPOSE virtual int channels() const = 0;
};

/// Over Probe<double, 2>, overriding two of its virtuals itself.
struct APIARY_EXPOSE APIARY_TRAMPOLINE Thermometer : Probe<double, 2> {
    APIARY_EXPOSE Thermometer() = default;

    APIARY_EXPOSE std::string label() const override { return "thermometer"; }
    APIARY_EXPOSE int channels() const override { return 1; }
};

/// A class template over Probe<U, 3>, which leaves its pure virtual to Python.
template <typename U>
struct APIARY_EXPOSE APIARY_TRAMPOLINE APIARY_INSTANTIATE(Sensor, U(float)) Sensor : Probe<U, 3> {
    APIARY_EXPOSE Sensor() = default;

    APIARY_EXPOSE U measure(U x) const override { return x; }
};

/// A thermometer's label, asked from C++.
APIARY_EXPOSE inline std::string thermometer_label(Thermometer const &t) { return t.label(); }

/// A thermometer's measure of 1.5, asked from C++.
APIARY_EXPOSE inline double thermometer_measure(Thermometer const &t) { return t.measure(1.5); }

/// A sensor's measure of 1.5 times its channel count, asked from C++.
APIARY_EXPOSE inline float read_sensor(Sensor<float> const &s) { return s.measure(1.5F) * static_cast<float>(s.channels()); }

} // namespace einsums::fixture
