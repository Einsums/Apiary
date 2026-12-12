//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// Nested classes bind in their parent's scope, as C++ scopes them, so two
// classes may each have an `Item`. Exercises: two same-named nested classes,
// a nested class with its own nested enum, classes nested two and three
// deep, methods taking and returning nested types, defaults of a nested type
// (which need the nested class registered before the method's .def), and a
// nested class whose parent is hidden, which binds at module scope.

#pragma once

#include <apiary/Annotations.hpp>

namespace einsums::fixture {

struct APIARY_EXPOSE Transform {
    struct APIARY_EXPOSE Step {
        /// The phase a step is in.
        enum class APIARY_EXPOSE Phase { Start, Finish };

        APIARY_EXPOSE Step() = default;

        APIARY_EXPOSE Phase phase = Phase::Start;

        struct APIARY_EXPOSE Detail {
            /// Three levels deep, so each enclosing block names its class object apart.
            struct APIARY_EXPOSE Note {
                APIARY_EXPOSE Note() = default;
            };

            APIARY_EXPOSE Detail() = default;

            APIARY_EXPOSE int level = 3;

            /// Make a detail at the given level.
            APIARY_EXPOSE static Detail at(int level, [[maybe_unused]] Note note = Note{}) {
                Detail d;
                d.level = level;
                return d;
            }
        };
    };

    struct APIARY_EXPOSE Item {
        // A constructor, not a default member initializer: C++ does not let an
        // enclosing class's default argument use the latter.
        APIARY_EXPOSE Item() : weight(1) {}

        APIARY_EXPOSE int weight;
    };

    APIARY_EXPOSE Transform() = default;

    /// The first step.
    APIARY_EXPOSE Step first() const { return {}; }

    /// Weigh an item.
    APIARY_EXPOSE int weigh(Item const &item) const { return item.weight; }

    /// Weigh an item, a default one if none is given: the default is converted
    /// when this method is registered, so Item must be registered first.
    APIARY_EXPOSE int weigh_or_default(Item const &item = Item{}) const { return item.weight; }

    /// Start at a phase of a step.
    APIARY_EXPOSE int start(Step::Phase phase = Step::Phase::Finish) const { return static_cast<int>(phase); }
};

struct APIARY_EXPOSE Basket {
    /// The same name as Transform::Item, in another class.
    struct APIARY_EXPOSE Item {
        APIARY_EXPOSE Item() = default;

        APIARY_EXPOSE double price = 2.5;
    };

    APIARY_EXPOSE Basket() = default;
};

struct APIARY_HIDE Internal {
    /// Exposed although its parent is not: it binds at module scope.
    struct APIARY_EXPOSE Visible {
        APIARY_EXPOSE Visible() = default;
    };
};

} // namespace einsums::fixture
