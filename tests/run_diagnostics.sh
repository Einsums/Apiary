#!/usr/bin/env bash
# ----------------------------------------------------------------------------------------------
# Copyright (c) The Einsums Developers. All rights reserved.
# Licensed under the MIT License. See LICENSE.txt in the project root for license information.
# ----------------------------------------------------------------------------------------------
#
# Diagnostics suite. The emitters can now say "I could not represent this";
# this asserts that they DO, that the message names the header, and that the
# severity policy behaves.
#
# The diagnostics are goldened rather than grepped because their wording is the
# product: a diagnostic that does not say what is wrong and what it costs is
# barely better than silence, and wording rots quietly.
#
# The fixtures used here are the same ones that pin the broken OUTPUT
# (qualifiers.hpp, variadic_pack.hpp). That pairing is deliberate: when one of
# those defects is fixed, its golden output changes AND its diagnostic leaves
# this golden, so neither can be updated while forgetting the other.
#
# Updating the golden: run with REGEN=1.
#
# Invocation:
#     run_diagnostics.sh <apiary-binary> <annotations-include-dir>

set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "usage: $0 <apiary-binary> <annotations-include-dir>" >&2
    exit 64
fi

readonly TOOL="$1"
readonly INCLUDE_DIR="$2"
readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly FIXTURE_DIR="${SCRIPT_DIR}/fixtures"
readonly GOLDEN="${SCRIPT_DIR}/golden/diagnostics.txt.golden"
readonly REGEN="${REGEN:-0}"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

fail=0

# A free operator, a member operator with no APIARY_OPERATOR, and the rename
# that makes one bindable. apiary cannot spell the first two in Python, so it
# binds nothing for them and says so; the third must still be bound.
cat > "${WORK}/unbindable.hpp" <<'HPP'
#pragma once
#include <apiary/Annotations.hpp>
namespace einsums::fixture {
struct APIARY_EXPOSE Money {
    APIARY_EXPOSE Money();
    APIARY_EXPOSE APIARY_OPERATOR("__add__") Money operator+(Money const &r) const;
    APIARY_EXPOSE Money operator-(Money const &r) const;
};
APIARY_EXPOSE Money operator*(Money const &lhs, double scale);
APIARY_EXPOSE APIARY_RENAME("divided") Money operator/(Money const &lhs, double scale);
} // namespace einsums::fixture
HPP

# A template kwarg takes its Python default from the template parameter's
# default. ``Second = First`` has no value until the first flag is chosen, so
# there is no single Python default to give it; apiary must refuse rather than
# quietly pick False.
cat > "${WORK}/kwarg_default.hpp" <<'HPP'
#pragma once
#include <apiary/Annotations.hpp>
namespace einsums::fixture {
template <bool First, bool Second = First, typename T>
APIARY_EXPOSE APIARY_TEMPLATE_KWARGS("first", "second") APIARY_INSTANTIATE_BOOLS("pick", float) void pick(T x);
} // namespace einsums::fixture
HPP

# APIARY_OPAQUE binds only the standard containers it knows the Python
# protocol of; on an alias of anything else apiary must refuse, not bind the
# type as an opaque class it cannot describe.
cat > "${WORK}/opaque_unsupported.hpp" <<'HPP'
#pragma once
#include <apiary/Annotations.hpp>
namespace einsums::fixture {
template <typename T>
struct Box {
    T value;
};
using BoxInt APIARY_EXPOSE APIARY_OPAQUE = Box<int>;
APIARY_EXPOSE inline int unbox(BoxInt const &b) { return b.value; }
} // namespace einsums::fixture
HPP

# APIARY_PICKLE names two functions Apiary looks up from the class; a name
# that is not there, or is overloaded, is an error, not a binding that fails
# to compile.
cat > "${WORK}/pickle_unresolved.hpp" <<'HPP'
#pragma once
#include <apiary/Annotations.hpp>
namespace einsums::fixture {
struct APIARY_EXPOSE APIARY_PICKLE(save, load) Missing {
    APIARY_EXPOSE Missing();
};
struct APIARY_EXPOSE APIARY_PICKLE(save, load) Overloaded {
    APIARY_EXPOSE Overloaded();
    int save() const;
    static Overloaded load(int);
    static Overloaded load(long);
};
} // namespace einsums::fixture
HPP

# APIARY_TRAMPOLINE where it cannot work: a final class; a class with nothing
# to override; a pure virtual Python cannot see; a pure virtual getter, which
# binds as a property; an APIARY_HOLDER on the class; and std::unique_ptr
# held by a class in its hierarchy. Each is refused, not bound to fail.
cat > "${WORK}/trampoline_invalid.hpp" <<'HPP'
#pragma once
#include <apiary/Annotations.hpp>
namespace einsums::fixture {
struct APIARY_EXPOSE APIARY_TRAMPOLINE Sealed final {
    APIARY_EXPOSE Sealed();
};
struct APIARY_EXPOSE APIARY_TRAMPOLINE Plain {
    APIARY_EXPOSE Plain();
    APIARY_EXPOSE int value() const;
};
struct APIARY_EXPOSE APIARY_TRAMPOLINE Hidden {
    APIARY_EXPOSE Hidden();
    virtual ~Hidden();
    APIARY_EXPOSE virtual int shown() const;
    virtual int secret() const = 0;
};
struct APIARY_EXPOSE APIARY_TRAMPOLINE Named {
    APIARY_EXPOSE Named();
    virtual ~Named();
    APIARY_EXPOSE APIARY_GETTER("name") virtual int name() const = 0;
};
struct APIARY_EXPOSE APIARY_TRAMPOLINE APIARY_HOLDER(std::shared_ptr) Shared {
    APIARY_EXPOSE Shared();
    virtual ~Shared();
    APIARY_EXPOSE virtual int go();
};
struct APIARY_EXPOSE APIARY_TRAMPOLINE Root {
    APIARY_EXPOSE Root();
    virtual ~Root();
    APIARY_EXPOSE virtual int go();
};
struct APIARY_EXPOSE APIARY_HOLDER(std::unique_ptr) Leaf : Root {
    APIARY_EXPOSE Leaf();
};
} // namespace einsums::fixture
HPP

# Parameters the binding library cannot convert, which would not compile:
# a bound move-only class by value (both libraries), and a bound class by
# rvalue reference (pybind11 only). Bone deletes its copy constructor; Box
# loses it to a user-declared move constructor; Kept to a member that
# cannot be copied. Taken by const reference, by value when copyable, or
# as a class Apiary does not bind (which may have its own caster), nothing is
# reported; nor is a hidden function.
cat > "${WORK}/unbindable_parameters.hpp" <<'HPP'
#pragma once
#include <apiary/Annotations.hpp>
namespace einsums::fixture {
struct APIARY_EXPOSE Bone {
    APIARY_EXPOSE Bone();
    Bone(Bone const &) = delete;
    Bone(Bone &&);
};
struct APIARY_EXPOSE Box {
    APIARY_EXPOSE Box();
    Box(Box &&);
};
struct APIARY_EXPOSE Tag {
    APIARY_EXPOSE Tag();
};
struct Unbound {
    Unbound(Unbound const &) = delete;
    Unbound(Unbound &&);
};
struct APIARY_EXPOSE Kept {
    APIARY_EXPOSE explicit Kept(Bone bone);
    APIARY_EXPOSE explicit Kept(int size);
    APIARY_EXPOSE void store(Box box);
    APIARY_EXPOSE void look(Box const &box);
    Bone bone;
};
APIARY_EXPOSE void bury(Bone bone);
APIARY_EXPOSE void chew(Bone &&bone);
APIARY_EXPOSE void tag(Tag &&tag);
APIARY_EXPOSE void copy_tag(Tag tag);
APIARY_EXPOSE void sniff(Bone const &bone);
APIARY_EXPOSE void foreign(Unbound &&value);
APIARY_EXPOSE void foreign_value(Unbound value);
APIARY_EXPOSE APIARY_HIDE void hidden(Bone bone);
APIARY_EXPOSE void hold(Kept kept);
} // namespace einsums::fixture
HPP

# Defaults of a class the module does not bind, which the binding converts as
# it registers the function, so the module would not import: a function's, a
# method's, and a template's whose class depends on its parameter (warned).
# A bound class, a pointer, and a hidden function are fine (silent).
cat > "${WORK}/unbound_defaults.hpp" <<'HPP'
#pragma once
#include <apiary/Annotations.hpp>
namespace einsums::fixture {
struct Loose {
    int x = 0;
};
template <typename T>
struct Pair {
    T a;
};
struct APIARY_EXPOSE Anchor {
    APIARY_EXPOSE Anchor();
    APIARY_EXPOSE void move_to(Loose where = Loose{});
};
APIARY_EXPOSE void place(Loose where = Loose{});
template <typename T>
APIARY_EXPOSE APIARY_INSTANTIATE_AS("shift", double) void shift(Pair<T> by = Pair<T>{});
APIARY_EXPOSE void moor(Anchor at = Anchor{});
APIARY_EXPOSE void point_at(Loose const *where = nullptr);
APIARY_EXPOSE APIARY_HIDE void tucked(Loose where = Loose{});
} // namespace einsums::fixture
HPP

# Docs-mode reports. A documented signature that names an undocumented type has
# nothing to resolve that name to in the C++ reference; the reference report
# must name it (and the documented entity that refers to it), and must stay
# quiet about the undocumented names that are fine: typedefs, nested types,
# detail/std names, a type documented on another declaration, one only
# forward-declared here (its definition, unseen, may be documented), another
# project's type, and anything referenced only from undocumented code.
cat > "${WORK}/undocumented_refs.hpp" <<'HPP'
#pragma once
namespace vendor {
class Sink {};
} // namespace vendor
namespace refs {
class Elsewhere;
enum class Hint { Fast, Slow };
class Engine {};
class Base {};
template <typename T>
concept Spinnable = true;
namespace detail {
struct Impl {};
} // namespace detail
struct Hidden {};
using Speed = int;

/// A wheel.
class Wheel {};

class Gear;

/// A gear, documented on its definition only.
class Gear {};

/// A car.
class Car : public Base {
  public:
    /// A part of the car.
    struct Part {};

    /// Fit a wheel.
    void fit(Wheel const &w, Gear *g, detail::Impl *i, Speed s, Part p, Elsewhere *e, vendor::Sink *k);

    /// The engine.
    Engine engine;
};

/// Tune an engine.
template <Hint H, Spinnable S>
Engine tune(S s);

void hidden(Hidden h);
} // namespace refs
HPP

# Run the tool over one fixture and keep only apiary's own diagnostics.
# Absolute paths are reduced to a basename so the golden survives a move, and
# the "N binding statement(s)" progress line is dropped - it belongs to the
# emitter's reporting, not to this suite. Matched on the phrase rather than on
# the line's leading token, which names whichever artifact the run produces.
# As collect(), but for a header written on the fly rather than one in the
# corpus. A fixture that deliberately produces NO output cannot live there:
# every other runner drives the whole corpus and would see an empty emission.
# Run the tool over one header and keep only apiary's own diagnostics.
#
# Two things have to be tolerated, and both are expected outcomes rather than
# faults: the tool EXITS NON-ZERO when a check is at error severity (that is
# the behaviour under test), and `grep -v` exits 1 when it selects no lines
# (a silenced check, a clean header). Under `set -e -o pipefail` either would
# abort the run and read as a harness failure, so capture first and filter
# after.
# What pybind11 can bind and nanobind cannot: a second bound base and a custom
# holder. Each is refused under --target nanobind and silent under pybind11.
cat > "${WORK}/nanobind_limits.hpp" <<'HPP'
#include <apiary/Annotations.hpp>
namespace einsums::fixture {
template <typename T>
struct Counted {};
struct APIARY_EXPOSE Left {
    APIARY_EXPOSE Left();
};
struct APIARY_EXPOSE Right {
    APIARY_EXPOSE Right();
};
struct APIARY_EXPOSE Both : Left, Right {
    APIARY_EXPOSE Both();
};
struct APIARY_EXPOSE APIARY_HOLDER(einsums::fixture::Counted) Shared {
    APIARY_EXPOSE Shared();
};
} // namespace einsums::fixture
HPP

# Entities that would bind under one Python name in one scope: classes of one
# name in two namespaces, and a function named like a class. Overloads, one
# name in two submodules, and the nested classes of two classes (each in its
# own class's scope) are fine.
cat > "${WORK}/collisions.hpp" <<'HPP'
#include <apiary/Annotations.hpp>
namespace wx::opt {
struct APIARY_EXPOSE Options {};
} // namespace wx::opt
namespace wx::solve {
struct APIARY_EXPOSE Options {};
} // namespace wx::solve
namespace wx {
struct APIARY_EXPOSE Outer {
    struct APIARY_EXPOSE Item {};
};
struct APIARY_EXPOSE Other {
    struct APIARY_EXPOSE Item {};
};
APIARY_EXPOSE int Options(int x);
APIARY_EXPOSE int f(int x);
APIARY_EXPOSE int f(double x);
APIARY_EXPOSE APIARY_MODULE("a") int g();
struct APIARY_EXPOSE APIARY_MODULE("b") g {};
} // namespace wx
HPP

collect_path() {
    local header="$1"
    shift
    local raw="${WORK}/collect.$$"
    "${TOOL}" --module diag_fixture "$@" "${header}" \
        -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" 2> "${raw}" >/dev/null || true
    # Both separators: clang spells the path with whatever the platform uses, so
    # on Windows this line arrives as D:\a\...\qualifiers.hpp:54:48 and a
    # forward-slash-only pattern leaves the whole absolute path in the golden.
    { grep -v " binding statement(s) from " "${raw}" || true; } | sed -E 's|^.*[/\\]([^/\\]+\.hpp):|\1:|'
}

collect() {
    local fixture="$1"
    shift
    collect_path "${FIXTURE_DIR}/${fixture}" "$@"
}

{
    echo "### qualifiers.hpp (rvalue-qualified methods)"
    collect qualifiers.hpp
    echo
    # Empty since packs expand: the section stays as the regression guard that
    # they still do.
    echo "### variadic_pack.hpp (parameter packs - expanded, so silent)"
    collect variadic_pack.hpp
    echo
    echo "### skipped-entity, opt-in (default is ignored)"
    collect rest_shapes.hpp --diagnostic=skipped-entity=note
    echo
    echo "### names Python cannot spell (refused, not emitted)"
    collect_path "${WORK}/unbindable.hpp"
    echo
    echo "### template kwarg whose default is not a constant bool (refused)"
    collect_path "${WORK}/kwarg_default.hpp"
    echo
    echo "### APIARY_OPAQUE on an alias of a type it cannot bind (refused)"
    collect_path "${WORK}/opaque_unsupported.hpp"
    echo
    echo "### APIARY_PICKLE naming functions that are not there (refused)"
    collect_path "${WORK}/pickle_unresolved.hpp"
    echo
    echo "### APIARY_TRAMPOLINE where it cannot work (refused)"
    collect_path "${WORK}/trampoline_invalid.hpp"
    echo
    echo "### parameters pybind11 cannot convert (refused)"
    collect_path "${WORK}/unbindable_parameters.hpp" --target pybind11
    echo
    echo "### parameters nanobind cannot convert (refused; it takes a class by rvalue reference)"
    collect_path "${WORK}/unbindable_parameters.hpp" --target nanobind
    echo
    echo "### defaults of a class the module does not bind (warned)"
    collect_path "${WORK}/unbound_defaults.hpp"
    echo
    echo "### a check silenced"
    collect qualifiers.hpp --diagnostic=moved-from-self=ignored
    echo
    echo "### what nanobind cannot express (refused under --target nanobind)"
    collect_path "${WORK}/nanobind_limits.hpp" --target nanobind
    echo
    echo "### the same header under pybind11 (silent)"
    collect_path "${WORK}/nanobind_limits.hpp" --target pybind11
    echo
    echo "### ref-qualified methods under nanobind (lambdas, so only && warns)"
    collect qualifiers.hpp --target nanobind
    echo
    echo "### one Python name bound twice in one scope"
    collect_path "${WORK}/collisions.hpp"
    echo
    echo "### undocumented public entities (docs mode)"
    collect_path "${WORK}/undocumented_refs.hpp" --emit-cpp-docs-json --report-undocumented
    echo
    echo "### undocumented entities a documented signature names (docs mode)"
    collect_path "${WORK}/undocumented_refs.hpp" --emit-cpp-docs-json --report-undocumented-references
} > "${WORK}/actual.txt"

if [[ "${REGEN}" == "1" ]]; then
    cp "${WORK}/actual.txt" "${GOLDEN}"
    echo "REGEN $(basename "${GOLDEN}")"
else
    if ! diff -u "${GOLDEN}" "${WORK}/actual.txt"; then
        echo "FAIL: diagnostics drifted from committed golden" >&2
        fail=1
    fi
fi

# --- severity policy --------------------------------------------------------
# Warnings alone must not fail a run: the tool has always emitted for these
# inputs, and turning that into a hard failure is the project's choice to make.
if "${TOOL}" --module diag_fixture "${FIXTURE_DIR}/qualifiers.hpp" \
        -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" >/dev/null 2>&1; then
    : # exit 0 as expected
else
    echo "FAIL: warnings alone should not change the exit status" >&2
    fail=1
fi

# ...and --werror is how a project ratchets.
if "${TOOL}" --module diag_fixture --werror "${FIXTURE_DIR}/qualifiers.hpp" \
        -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" >/dev/null 2>&1; then
    echo "FAIL: --werror should fail the run when a warning was reported" >&2
    fail=1
fi

# A clean fixture stays clean under --werror, or the ratchet is unusable.
if ! "${TOOL}" --module diag_fixture --werror "${FIXTURE_DIR}/simple_class.hpp" \
        -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" >/dev/null 2>&1; then
    echo "FAIL: a clean fixture must pass --werror" >&2
    fail=1
fi

# --- option validation ------------------------------------------------------
# A typo in --diagnostic must be refused BEFORE any output is written; silently
# running under a policy the caller did not ask for is the failure this whole
# feature exists to remove.
for bad in "nope=error" "unrepresentable-pack=nope" "missing-equals"; do
    "${TOOL}" --module diag_fixture "--diagnostic=${bad}" "${FIXTURE_DIR}/simple_class.hpp" \
        -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" >/dev/null 2>&1 && rc=0 || rc=$?
    if [[ "${rc}" -ne 2 ]]; then
        echo "FAIL: --diagnostic=${bad} should exit 2, got ${rc}" >&2
        fail=1
    fi
done

# --- nothing is written until the exit status is known -----------------------
# Emission is where the emitters report what they could not represent, so the
# status is not knowable until every artifact exists - but it IS knowable before
# any of them reaches disk. A failing run that left output behind looked fresh
# to anything that did not check the status.
OUTDIR="${WORK}/out"
mkdir -p "${OUTDIR}"
"${TOOL}" --module diag_fixture --werror \
    --output "${OUTDIR}/gen.cpp" --stub-output "${OUTDIR}/gen.pyi" \
    "${FIXTURE_DIR}/qualifiers.hpp" -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" >/dev/null 2>&1 && rc=0 || rc=$?
if [[ "${rc}" -ne 1 ]]; then
    echo "FAIL: a --werror run with warnings should exit 1, got ${rc}" >&2
    fail=1
fi
if [[ -e "${OUTDIR}/gen.cpp" || -e "${OUTDIR}/gen.pyi" ]]; then
    echo "FAIL: a failing run left generated output on disk" >&2
    ls -la "${OUTDIR}" >&2
    fail=1
fi
# ...and a passing run still writes everything it was asked for.
if ! "${TOOL}" --module diag_fixture --werror \
        --output "${OUTDIR}/ok.cpp" --stub-output "${OUTDIR}/ok.pyi" \
        "${FIXTURE_DIR}/simple_class.hpp" -- -std=c++20 -nostdinc++ "-I${INCLUDE_DIR}" >/dev/null 2>&1; then
    echo "FAIL: a clean run should succeed" >&2
    fail=1
fi
for f in "${OUTDIR}/ok.cpp" "${OUTDIR}/ok.pyi"; do
    if [[ ! -s "${f}" ]]; then
        echo "FAIL: a passing run did not write ${f}" >&2
        fail=1
    fi
done

# --list-diagnostics must work without naming a source file.
if ! "${TOOL}" --list-diagnostics 2>/dev/null | grep -q "moved-from-self"; then
    echo "FAIL: --list-diagnostics should list the checks without a source file" >&2
    fail=1
fi

if [[ "${REGEN}" == "1" ]]; then
    echo "REGEN complete: 1 golden rewritten. Review 'git diff' before committing."
    exit 0
fi

if [[ "${fail}" -eq 0 ]]; then
    echo "diagnostics: OK"
fi
exit "${fail}"
