//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include "Emitter.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "Diagnostics.hpp"
#include "DocComment.hpp"
#include "PyiEmitter.hpp"
#include "PythonOverloads.hpp"
#include "clang/Format/Format.h"
#include "clang/Tooling/Core/Replacement.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/raw_ostream.h"

namespace apiary {

namespace {

// API strings for the active target binding library. Built once per
// emit() call; threaded through helpers that touch the API surface.
//
// Where the two libraries differ only in a NAME, the name lives here. Where
// they differ in SHAPE (the buffer, index and iterator protocols, exception
// registration, ref-qualified methods) the emitter branches on ``target``.
struct Backend {
    Target                   target;
    std::string              name;                  // "pybind11" / "nanobind" - for diagnostics
    std::string              ns;                    // "py" / "nb"
    std::string              ns_full;               // "pybind11" / "nanobind"
    std::string              module_macro;          // "PYBIND11_MODULE" / "NB_MODULE"
    std::vector<std::string> headers;               // includes for the binding TU
    std::string              rvp_prefix;            // "py::return_value_policy::" / "nb::rv_policy::"
    std::string              def_field_rw;          // "def_readwrite" / "def_rw"
    std::string              def_field_ro;          // "def_readonly" / "def_ro"
    std::string              def_static_rw;         // "def_readwrite_static" / "def_rw_static"
    std::string              def_static_ro;         // "def_readonly_static" / "def_ro_static"
    std::string              def_property_rw;       // "def_property" / "def_prop_rw"
    std::string              def_property_ro;       // "def_property_readonly" / "def_prop_ro"

    // Under nanobind: the stub's signatures, which an APIARY_POS_ONLY
    // binding carries as nb::sig (param_options). Null under pybind11.
    std::shared_ptr<StubSignatures const> stub_signatures;

    [[nodiscard]] bool is_nanobind() const { return target == Target::Nanobind; }
};

Backend make_backend(Target t) {
    Backend b;
    b.target = t;
    if (t == Target::Nanobind) {
        b.name         = "nanobind";
        b.ns           = "nb";
        b.ns_full      = "nanobind";
        b.module_macro = "NB_MODULE";
        // nanobind ships one type-caster header per standard type, where
        // pybind11 has a single stl.h. Include the same set pybind11's headers
        // cover (plus the smart pointers, which pybind11 handles through the
        // holder instead), so a signature that binds under one target binds
        // under the other. A missing caster is not a compile error: it is a
        // TypeError at call time, which is why this list errs on the side of
        // completeness.
        //
        // No <nanobind/operators.h>: operators bind by dunder name, never through
        // nb::self expressions.
        b.headers = {
            "<nanobind/nanobind.h>",
            "<nanobind/make_iterator.h>",
            "<nanobind/ndarray.h>",
            "<nanobind/stl/array.h>",
            "<nanobind/stl/complex.h>",
            "<nanobind/stl/filesystem.h>",
            "<nanobind/stl/function.h>",
            "<nanobind/stl/list.h>",
            "<nanobind/stl/map.h>",
            "<nanobind/stl/optional.h>",
            "<nanobind/stl/pair.h>",
            "<nanobind/stl/set.h>",
            "<nanobind/stl/shared_ptr.h>",
            "<nanobind/stl/string.h>",
            "<nanobind/stl/string_view.h>",
            "<nanobind/stl/tuple.h>",
            "<nanobind/stl/unique_ptr.h>",
            "<nanobind/stl/unordered_map.h>",
            "<nanobind/stl/unordered_set.h>",
            "<nanobind/stl/variant.h>",
            "<nanobind/stl/vector.h>",
        };
        b.rvp_prefix      = "nb::rv_policy::";
        b.def_field_rw    = "def_rw";
        b.def_field_ro    = "def_ro";
        b.def_static_rw   = "def_rw_static";
        b.def_static_ro   = "def_ro_static";
        b.def_property_rw = "def_prop_rw";
        b.def_property_ro = "def_prop_ro";
    } else {
        b.name         = "pybind11";
        b.ns           = "py";
        b.ns_full      = "pybind11";
        b.module_macro = "PYBIND11_MODULE";
        // pybind11/stl.h does NOT pull in the std::filesystem::path caster: it
        // lives in the separate stl/filesystem.h header. Without it a bound
        // function returning a path compiles fine and then fails at call time
        // with "Unregistered type ... filesystem::path".
        b.headers         = {"<pybind11/pybind11.h>", "<pybind11/complex.h>",   "<pybind11/functional.h>", "<pybind11/native_enum.h>",
                             "<pybind11/numpy.h>",    "<pybind11/operators.h>", "<pybind11/stl.h>",        "<pybind11/stl/filesystem.h>"};
        b.rvp_prefix      = "py::return_value_policy::";
        b.def_field_rw    = "def_readwrite";
        b.def_field_ro    = "def_readonly";
        b.def_static_rw   = "def_readwrite_static";
        b.def_static_ro   = "def_readonly_static";
        b.def_property_rw = "def_property";
        b.def_property_ro = "def_property_readonly";
    }
    return b;
}

// The backend for emitting `module_`, which under nanobind can look up the
// stub's signatures.
Backend make_backend(Module const &module_, Target t) {
    Backend b = make_backend(t);
    if (b.is_nanobind()) {
        b.stub_signatures = std::make_shared<StubSignatures const>(module_);
    }
    return b;
}

// Written into every nanobind TU, after the includes: the bool pybind11
// accepts, and the adapters that bind through it.
//
// nanobind's bool caster takes True and False and nothing else. pybind11's
// also takes a numpy.bool_ in either overload pass and, in the converting
// pass, None and anything whose type implements __bool__. That is not a corner
// case: `np.linalg.norm(r) > tol` is a numpy.bool_, so a Python predicate
// handed to a `std::function<bool(...)>` parameter works under pybind11 and
// fails under nanobind with a bare std::bad_cast when the callback returns.
//
// `Bool` carries a caster that is pybind11's, rule for rule, including which
// pass accepts what, so overload resolution is unchanged too. `adapt()` turns
// any callable into one whose `bool` and `std::function<bool(...)>` parameters
// are `Bool` and `std::function<Bool(...)>`, converting on the way in;
// `init<T, Args...>()` is the same for a constructor. The emitter wraps only
// bindings that have such a parameter (see needs_truthiness).
//
// Everything sits in an anonymous namespace, so each TU has its own `Bool` and
// its own caster specialization: there is nothing to collide across the TUs
// of one extension, or across extensions built by different apiary versions.
constexpr char const *kNanobindTruthiness = R"apiary(#include <cstring>
#include <new>
#include <type_traits>

namespace {
namespace apiary_nb {

// A bool argument, accepted as pybind11 accepts one.
struct Bool {
    bool value = false;
};

} // namespace apiary_nb
} // namespace

// The caster's `Name` has internal linkage, Bool being in an anonymous
// namespace, so a TU binding no bool parameter warns that it is unused.
#if defined(__GNUC__) || defined(__clang__)
#    pragma GCC diagnostic push
#    pragma GCC diagnostic ignored "-Wunused-const-variable"
#endif

namespace nanobind::detail {

template <> struct type_caster<apiary_nb::Bool> {
    NB_TYPE_CASTER(apiary_nb::Bool, const_name("bool"))

    bool from_python(handle src, uint32_t flags, cleanup_list *) noexcept {
        if (src.ptr() == Py_True || src.ptr() == Py_False) {
            value.value = src.ptr() == Py_True;
            return true;
        }
        if ((flags & static_cast<uint32_t>(cast_flags::convert)) == 0 && !is_numpy_bool(src)) {
            return false;
        }
        int truth = -1;
        if (src.is_none()) {
            truth = 0;
        } else {
#if defined(Py_LIMITED_API)
            auto const nb_bool = reinterpret_cast<inquiry>(PyType_GetSlot(Py_TYPE(src.ptr()), Py_nb_bool));
#else
            PyNumberMethods const *number = Py_TYPE(src.ptr())->tp_as_number;
            inquiry const nb_bool = number != nullptr ? number->nb_bool : nullptr;
#endif
            if (nb_bool != nullptr) {
                truth = nb_bool(src.ptr());
            }
        }
        if (truth == 0 || truth == 1) {
            value.value = truth == 1;
            return true;
        }
        PyErr_Clear();
        return false;
    }

    static handle from_cpp(apiary_nb::Bool src, rv_policy, cleanup_list *) noexcept {
        return handle(src.value ? Py_True : Py_False).inc_ref();
    }

    // numpy.bool (NumPy 2) or numpy.bool_ (NumPy 1), told by its type's name so
    // numpy is never imported.
    static bool is_numpy_bool(handle src) noexcept {
#if defined(Py_LIMITED_API)
        // PyTypeObject is opaque under the limited API, so the name has to be
        // asked for. Both calls are in the stable ABI since 3.11, and nanobind's
        // STABLE_ABI builds need 3.12.
        PyObject *const module = PyObject_GetAttrString(reinterpret_cast<PyObject *>(Py_TYPE(src.ptr())), "__module__");
        PyObject *const name   = PyType_GetName(Py_TYPE(src.ptr()));
        bool            result = false;
        if (module != nullptr && name != nullptr && PyUnicode_Check(module) && PyUnicode_Check(name)) {
            result = PyUnicode_CompareWithASCIIString(module, "numpy") == 0 &&
                     (PyUnicode_CompareWithASCIIString(name, "bool") == 0 || PyUnicode_CompareWithASCIIString(name, "bool_") == 0);
        }
        Py_XDECREF(module);
        Py_XDECREF(name);
        if (PyErr_Occurred() != nullptr) {
            PyErr_Clear();
        }
        return result;
#else
        char const *const type_name = Py_TYPE(src.ptr())->tp_name;
        return std::strcmp(type_name, "numpy.bool") == 0 || std::strcmp(type_name, "numpy.bool_") == 0;
#endif
    }
};

} // namespace nanobind::detail

#if defined(__GNUC__) || defined(__clang__)
#    pragma GCC diagnostic pop
#endif

namespace {
namespace apiary_nb {

// How a parameter of type T crosses: unchanged, or through Bool.
template <typename T, typename U = std::remove_cv_t<std::remove_reference_t<T>>,
          bool Out = std::is_lvalue_reference_v<T> && !std::is_const_v<std::remove_reference_t<T>>>
struct param {
    using type = T;
    static T &&unwrap(std::remove_reference_t<T> &v) { return static_cast<T &&>(v); }
};

template <typename T> struct param<T, bool, false> {
    using type = Bool;
    static bool unwrap(Bool &v) { return v.value; }
};

template <typename T, typename R, typename... A> struct param<T, std::function<R(A...)>, false> {
    using type = std::conditional_t<std::is_same_v<R, bool>, std::function<Bool(A...)>, T>;
    static decltype(auto) unwrap(std::remove_reference_t<type> &f) {
        if constexpr (std::is_same_v<R, bool>) {
            if (!f) {
                return std::function<bool(A...)>{};
            }
            return std::function<bool(A...)>([g = std::move(f)](A... a) -> bool { return g(static_cast<A &&>(a)...).value; });
        } else {
            return static_cast<T &&>(f);
        }
    }
};

// How adapt() wraps each kind of callable, by its type. noexcept is matched by a specialization of
// its own rather than deduced as noexcept(NE): MSVC refuses a template parameter that follows a
// pack (C3547), and after the pack is the only place NE could go.
template <typename T> struct adapter;

template <typename R, typename... A> struct adapter<R (*)(A...)> {
    template <typename F> static auto wrap(F f) {
        return [f](typename param<A>::type... a) -> R { return f(param<A>::unwrap(a)...); };
    }
};
template <typename R, typename... A> struct adapter<R (*)(A...) noexcept> : adapter<R (*)(A...)> {};

template <typename R, typename C, typename... A> struct adapter<R (C::*)(A...)> {
    template <typename F> static auto wrap(F f) {
        return [f](C &self, typename param<A>::type... a) -> R { return (self.*f)(param<A>::unwrap(a)...); };
    }
};
template <typename R, typename C, typename... A> struct adapter<R (C::*)(A...) noexcept> : adapter<R (C::*)(A...)> {};

template <typename R, typename C, typename... A> struct adapter<R (C::*)(A...) const> {
    template <typename F> static auto wrap(F f) {
        return [f](C const &self, typename param<A>::type... a) -> R { return (self.*f)(param<A>::unwrap(a)...); };
    }
};
template <typename R, typename C, typename... A>
struct adapter<R (C::*)(A...) const noexcept> : adapter<R (C::*)(A...) const> {};

// A lambda the emitter already wrote (a dispatcher, a ref-qualified method): what its call
// operator takes, without the closure itself.
template <typename T> struct closure_adapter;

template <typename R, typename L, typename... A> struct closure_adapter<R (L::*)(A...) const> {
    template <typename F> static auto wrap(F f) {
        return [f](typename param<A>::type... a) -> R { return f(param<A>::unwrap(a)...); };
    }
};

template <typename F> auto adapt(F f) {
    if constexpr (std::is_class_v<F>) {
        return closure_adapter<decltype(&F::operator())>::wrap(f);
    } else {
        return adapter<F>::wrap(f);
    }
}

template <typename T, typename... A> auto init() {
    return [](T *self, typename param<A>::type... a) { new (self) T(param<A>::unwrap(a)...); };
}

// Since Python 3.11 an enum.Flag's zero and multi-bit members are aliases,
// which iterating the class and len() leave out, as pybind11's native_enum
// has them. nanobind lists every member it adds; keep the single bits.
template <typename E> E &&canonical_flag_members(E &&flag) {
#if PY_VERSION_HEX >= 0x030B0000
    nanobind::dict const members = nanobind::borrow<nanobind::dict>(nanobind::getattr(flag, "_member_map_"));
    nanobind::list       kept;
    for (nanobind::handle name : nanobind::borrow<nanobind::list>(nanobind::getattr(flag, "_member_names_"))) {
        if (nanobind::cast<int>(members[name].attr("_value_").attr("bit_count")()) == 1) {
            kept.append(name);
        }
    }
    nanobind::setattr(flag, "_member_names_", kept);
#endif
    return static_cast<E &&>(flag);
}

} // namespace apiary_nb
} // namespace

)apiary";

// Whether a parameter of this type is bound through apiary_nb::Bool under
// nanobind: a `bool` taken by value, const reference or rvalue reference, or a
// `std::function` returning bool. A non-const `bool &` is an out-parameter and
// crosses unchanged, as it does under pybind11.
bool needs_truthiness(llvm::StringRef type) {
    type = type.trim();
    if (type.consume_back("&&")) {
        type = type.rtrim();
    } else if (type.consume_back("&")) {
        type = type.rtrim();
        llvm::StringRef base = type;
        if (!base.consume_back("const") && !base.consume_front("const ")) {
            return false;
        }
    }
    if (type.consume_back("const")) {
        type = type.rtrim();
    }
    type.consume_front("const ");
    type = type.trim();
    return type == "bool" || type.starts_with("std::function<bool(") || type.starts_with("std::function<bool (");
}

bool any_needs_truthiness(std::vector<BoundParam> const &params) {
    return std::any_of(params.begin(), params.end(),
                       [](BoundParam const &p) { return needs_truthiness(p.type) || needs_truthiness(p.type_canonical); });
}

bool any_needs_truthiness(std::vector<std::string> const &types) {
    return std::any_of(types.begin(), types.end(), [](std::string const &t) { return needs_truthiness(t); });
}

// `expr`, wrapped in apiary_nb::adapt when `needed` under nanobind.
std::string adapted(std::string const &expr, bool needed, Backend const &b) {
    return b.is_nanobind() && needed ? "apiary_nb::adapt(" + expr + ")" : expr;
}

// ``throw <ns>::value_error(<prefix> + <std::string expr>);`` as generated
// source. pybind11's value_error takes a std::string; nanobind's takes a
// ``const char *`` (and copies it), so the concatenation needs a c_str() there.
std::string throw_value_error_concat(Backend const &b, std::string const &prefix_literal, std::string const &string_expr) {
    if (b.is_nanobind()) {
        return "throw " + b.ns + "::value_error((std::string(\"" + prefix_literal + "\") + " + string_expr + ").c_str());";
    }
    return "throw " + b.ns + "::value_error(\"" + prefix_literal + "\" + " + string_expr + ");";
}

// ---- Directive lookup -----------------------------------------------------
// Directives are stored as a flat list to preserve order. The emitter
// usually wants O(1) "is X present?" or "what's the arg of X?" lookups,
// which a small string-keyed map handles cleanly.
class DirectiveView {
  public:
    explicit DirectiveView(DirectiveList const &dirs) {
        for (auto const &d : dirs) {
            _by_name[d.name].push_back(&d);
        }
    }

    [[nodiscard]] bool has(llvm::StringRef name) const { return _by_name.count(name.str()) != 0; }

    [[nodiscard]] Directive const *first(llvm::StringRef name) const {
        auto it = _by_name.find(name.str());
        if (it == _by_name.end() || it->second.empty()) {
            return nullptr;
        }
        return it->second.front();
    }

    [[nodiscard]] std::vector<Directive const *> all(llvm::StringRef name) const {
        auto it = _by_name.find(name.str());
        if (it == _by_name.end()) {
            return {};
        }
        return it->second;
    }

  private:
    std::map<std::string, std::vector<Directive const *>> _by_name;
};

// Return the Python identifier for a bound entity, honoring @rename.
// Every entity reaching the emitter has already passed
// drop_unbindable_names(), so the name this returns is a Python identifier by
// construction; there is nothing left to check here.
std::string py_name_for(BoundEntityCommon const &e) {
    DirectiveView const v(e.directives);
    if (auto const *d = v.first("rename"); d != nullptr && !d->args.empty()) {
        return d->args.front();
    }
    return e.name;
}

// Submodule name from a @module directive, or empty if the entity binds
// at the top-level module. Dotted names ("tensor.algebra") select a
// nested submodule, with each component its own def_submodule call.
std::string submodule_path_for(BoundEntityCommon const &e) {
    DirectiveView const v(e.directives);
    if (auto const *d = v.first("module"); d != nullptr && !d->args.empty()) {
        return d->args.front();
    }
    return "";
}

// Convert a (possibly dotted) submodule path into the C++ variable name
// the emitter binds it under. Empty path -> "m" (the top-level module).
std::string submodule_var_name(std::string const &path) {
    if (path.empty()) {
        return "m";
    }
    std::string out = "_sub_";
    for (char const c : path) {
        out += (c == '.') ? '_' : c;
    }
    return out;
}

// Stringify a docstring as a C++ raw string literal — pybind11 takes the
// docstring as a const char *, and a raw literal sidesteps escape gymnastics
// for embedded quotes / backslashes / newlines.
std::string as_cpp_doc(std::string const &doc) {
    if (doc.empty()) {
        return "";
    }
    return "R\"einsums(" + doc + ")einsums\"";
}

// ---- Emission helpers -----------------------------------------------------

bool has_directive(BoundEntityCommon const &e, llvm::StringRef name) {
    return DirectiveView(e.directives).has(name);
}

bool is_hidden(BoundEntityCommon const &e) {
    return has_directive(e, "hide");
}

// The return value policy an APIARY_RVP directive names, or empty.
std::string rvp_directive(BoundEntityCommon const &e) {
    DirectiveView const v(e.directives);
    if (auto const *d = v.first("rvp"); d != nullptr && !d->args.empty()) {
        return d->args.front();
    }
    return {};
}

// Whether `type` is a std::tuple or std::pair with a reference or pointer
// among its elements. Spelled loosely on purpose: a false positive only costs
// a binding built through the per-element lambda below, which is correct for
// any element type.
bool is_tuple_of_references(llvm::StringRef type) {
    type = type.trim();
    type.consume_front("const ");
    type = type.ltrim();
    if (!type.consume_front("std::tuple<") && !type.consume_front("std::pair<")) {
        return false;
    }
    return type.contains('&') || type.contains('*');
}

// nanobind derives a function's return value policy from its DECLARED return
// type, and a std::tuple or std::pair is a value: `reference` and
// `reference_internal` on one become `move` (nanobind's infer_policy), and the
// tuple caster then hands `move` to every element. A method returning a tuple
// of references to its object's own members therefore gives Python fresh
// objects move-constructed OUT of those members, and leaves the C++ object
// holding moved-from husks. pybind11 passes the policy, and the parent, through
// to each element, which is what the annotation asks for.
//
// So under nanobind such a function is bound through a lambda that builds the
// Python tuple itself, casting each element with the annotated policy and, for
// `reference_internal`, with self as the parent: the same per-element
// keep-alive pybind11 applies. `reference_internal` needs a self, so a free or
// static function keeps the plain form, which nanobind rejects at call time
// just as pybind11 does.
bool needs_per_element_policy(BoundEntityCommon const &e, std::string const &return_type, std::string const &canonical, bool has_self,
                              Backend const &b) {
    if (!b.is_nanobind()) {
        return false;
    }
    std::string const policy = rvp_directive(e);
    if (policy != "reference" && !(policy == "reference_internal" && has_self)) {
        return false;
    }
    return is_tuple_of_references(return_type) || is_tuple_of_references(canonical);
}

// Whether `m` is an in-place operator (`__iadd__` and the like) returning an
// lvalue reference, which is `*this`, and nanobind binds it with no policy of
// the source's choosing. nanobind's default for an lvalue reference is `copy`,
// which never looks for the existing instance: `a += b` would change `a` and
// then rebind the name to a copy of it, and a class that cannot be copied would
// fail. `reference` finds `self` and returns it, as Python expects. pybind11
// looks for the existing instance under any policy, so needs nothing.
bool returns_self_in_place(BoundMethod const &m, llvm::StringRef py, Backend const &b) {
    static constexpr std::array<llvm::StringRef, 13> in_place = {
        "__iadd__", "__isub__",    "__imul__",    "__imatmul__", "__itruediv__", "__ifloordiv__", "__imod__",
        "__ipow__", "__ilshift__", "__irshift__", "__iand__",    "__ixor__",     "__ior__",
    };
    llvm::StringRef const type = llvm::StringRef(m.return_type).rtrim();
    return b.is_nanobind() && !m.is_static && rvp_directive(m).empty() && type.ends_with("&") && !type.ends_with("&&") &&
           std::find(in_place.begin(), in_place.end(), py) != in_place.end();
}

// `callee(a0, a1, ...)`, each argument cast back to its declared type so its
// value category survives the lambda (it matters for an rvalue-reference
// parameter).
std::string forwarding_call(std::string const &callee, std::vector<std::string> const &params) {
    std::string call = callee + "(";
    for (std::size_t i = 0; i < params.size(); ++i) {
        call += (i != 0 ? ", " : "");
        call += "static_cast<" + params[i] + ">(a" + std::to_string(i) + ")";
    }
    return call + ")";
}

// The lambda described above. `params` are the bound function's parameter
// types, `call` the expression producing the C++ tuple from the lambda's own
// parameters (`self`, `a0`, `a1`, ...), and `self_type` the class type of a
// method or empty for a free function.
std::string per_element_policy_lambda(std::string const &self_type, std::vector<std::string> const &params, std::string const &call,
                                      std::string const &policy, Backend const &b) {
    std::string out = "[](";
    if (!self_type.empty()) {
        out += self_type + " &self";
    }
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (i != 0 || !self_type.empty()) {
            out += ", ";
        }
        out += params[i] + " a" + std::to_string(i);
    }
    out += ") -> " + b.ns + "::tuple { auto &&result = " + call + "; ";
    std::string parent;
    if (policy == "reference_internal") {
        // The Python object the call was made on, which every element keeps alive.
        out += b.ns + "::object const parent = " + b.ns + "::find(self); ";
        parent = ", parent";
    }
    // Each element is forwarded with the tuple's own value category, as
    // pybind11 does: a reference element stays an lvalue and takes the policy,
    // while a by-value element arrives as an rvalue and is moved, rather than
    // referenced inside a temporary that dies with this lambda.
    out += "return std::apply([&](auto &&...element) { return " + b.ns + "::make_tuple(" + b.ns +
           "::cast(static_cast<decltype(element) &&>(element), " + b.rvp_prefix + policy + parent +
           ")...); }, static_cast<decltype(result) &&>(result)); }";
    return out;
}

// `per_element_policy` says the policy was already applied inside the bound
// lambda (see needs_per_element_policy), where it belongs, so it is not
// repeated on the def: there it would only describe the tuple.
// The call guard that warns of a deprecated entity: a type of its own per
// message, named for a hash of it, so that every TU of a sharded module can
// define the module's guards (emit_deprecation_guards) and each call site can
// name its own without a table shared between them.
std::string deprecation_guard(std::string const &message) {
    std::uint64_t hash = 14695981039346656037ULL; // FNV-1a
    for (unsigned char const c : message) {
        hash = (hash ^ c) * 1099511628211ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(hash));
    return std::string{"apiary_deprecated::w"} + buf;
}

// `deprecated_by` is the entity whose deprecation the call warns of, when it is
// not `e` itself: a constructor of a deprecated class.
void emit_function_arg_modifiers(llvm::raw_string_ostream &os, BoundEntityCommon const &e, Backend const &b,
                                 bool per_element_policy = false, BoundEntityCommon const *deprecated_by = nullptr) {
    DirectiveView const v(e.directives);
    if (auto const *d = v.first("rvp"); d != nullptr && !d->args.empty() && !per_element_policy) {
        os << ", " << b.rvp_prefix << d->args.front();
    }
    for (Directive const *d : v.all("keep_alive")) {
        if (d->args.size() == 2) {
            os << ", " << b.ns << "::keep_alive<" << d->args[0] << ", " << d->args[1] << ">()";
        }
    }
    // One call_guard holds every guard, and the warning needs the GIL, so it
    // must be constructed before the guard that releases it. pybind11
    // constructs a call_guard's types first to last; nanobind's holds them in
    // a tuple that derives from the tuple of the rest, so last to first.
    std::vector<std::string> guards;
    if (e.deprecated) {
        guards.push_back(deprecation_guard(deprecation_message(e)));
    } else if (deprecated_by != nullptr && deprecated_by->deprecated) {
        guards.push_back(deprecation_guard(deprecation_message(*deprecated_by)));
    }
    if (v.has("release_gil")) {
        guards.push_back(b.ns + "::gil_scoped_release");
    }
    if (b.is_nanobind()) {
        std::reverse(guards.begin(), guards.end());
    }
    if (!guards.empty()) {
        os << ", " << b.ns << "::call_guard<";
        for (std::size_t i = 0; i < guards.size(); ++i) {
            os << (i != 0 ? ", " : "") << guards[i];
        }
        os << ">()";
    }
}

void emit_doc_arg(llvm::raw_string_ostream &os, BoundEntityCommon const &e) {
    DirectiveView const v(e.directives);
    // APIARY_DOC text is authored FOR Python and goes through verbatim; only a
    // Doxygen comment needs converting.
    if (auto const *d = v.first("doc"); d != nullptr && !d->args.empty()) {
        os << ", " << as_cpp_doc(d->args.front());
        return;
    }
    if (std::string const py_doc = python_docstring(e.doc); !py_doc.empty()) {
        os << ", " << as_cpp_doc(py_doc);
    }
}

// Whether pybind11 lets Python pass None for a parameter of this type: a
// pointer (None is nullptr), std::optional (nullopt), std::shared_ptr (an
// empty holder) or std::function (an empty function). A reference to one is
// the same parameter as far as Python is concerned.
bool admits_none(llvm::StringRef type) {
    type = type.trim();
    while (type.consume_back("&")) {
        type = type.rtrim();
    }
    if (type.consume_back("const")) {
        type = type.rtrim();
    }
    if (type.ends_with("*")) {
        return true;
    }
    type.consume_front("const ");
    type = type.ltrim();
    return type.starts_with("std::optional<") || type.starts_with("std::shared_ptr<") || type.starts_with("std::function<");
}

// Each parameter's `py::arg` / `nb::arg`, with its default.
//
// nanobind refuses None for an annotated argument unless the annotation says
// `.none()` (or the default is None): a pointer or a holder rejects it. A
// std::optional is let through on its own; marking it as well costs nothing.
// pybind11 accepts None for every one of those, and for a bool, and the Python
// API should not depend on the binding library, so under nanobind they are
// marked `.none()`.
// What a callable's annotations add to its argument list.
struct ParamOptions {
    // APIARY_POS_ONLY: nanobind takes unnamed arguments as positional-only,
    // pybind11 wants py::pos_only() after them.
    bool pos_only = false;
    // The nb::sig text under nanobind, or empty: APIARY_SIGNATURE's, or for
    // APIARY_POS_ONLY the stub's, since nanobind's own signature calls the
    // unnamed arguments arg0, arg1, ...
    std::string nb_sig;
};

// A Python signature written without ``self``, given one when the callable has it.
std::string with_self(std::string const &signature, bool has_self) {
    if (!has_self || signature.empty() || signature.front() != '(') {
        return signature;
    }
    return "(self" + std::string{signature.size() > 1 && signature[1] == ')' ? "" : ", "} + signature.substr(1);
}

// `scope` and `member_args` say which of the entity's bindings this is, as
// StubSignatures::find takes them.
ParamOptions param_options(BoundEntityCommon const &e, Backend const &b, std::string const &py_name, bool has_self,
                           std::string const &scope = {}, std::string const &member_args = {}) {
    DirectiveView const v(e.directives);
    ParamOptions        opts;
    opts.pos_only = v.has("pos_only");
    if (auto const *d = v.first("signature"); d != nullptr && !d->args.empty() && b.is_nanobind()) {
        opts.nb_sig = "def " + py_name + with_self(d->args.front(), has_self);
    } else if (opts.pos_only && b.stub_signatures != nullptr) {
        opts.nb_sig = b.stub_signatures->find(e.symbol_id, py_name, scope, member_args);
    }
    return opts;
}

// A member template binding's arguments as StubSignatures::find takes them.
std::string member_args_key(std::map<std::string, std::string> const &bindings) {
    std::string out;
    for (auto const &[name, value] : bindings) {
        out += (out.empty() ? "" : ",") + name + "=" + value;
    }
    return out;
}

void emit_param_args(llvm::raw_string_ostream &os, std::vector<BoundParam> const &params, Backend const &b, ParamOptions const &opts = {}) {
    for (auto const &p : params) {
        if (opts.pos_only && b.is_nanobind()) {
            os << ", " << b.ns << "::arg()";
        } else {
            os << ", " << b.ns << "::arg(\"" << (p.name.empty() ? "arg" : p.name) << "\")";
        }
        // A bool is in the same position: pybind11 hands None to its caster,
        // which reads it as False, while nanobind refuses it before any
        // caster runs. apiary_nb::Bool reads it as pybind11 does.
        if (b.is_nanobind() && (admits_none(p.type) || admits_none(p.type_canonical) || needs_truthiness(p.type) ||
                                needs_truthiness(p.type_canonical))) {
            os << ".none()";
        }
        if (p.default_value) {
            os << " = " << *p.default_value;
        }
    }
    if (opts.pos_only && !b.is_nanobind() && !params.empty()) {
        os << ", " << b.ns << "::pos_only()";
    }
    if (!opts.nb_sig.empty()) {
        os << ", " << b.ns << "::sig(" << as_cpp_doc(opts.nb_sig) << ")";
    }
}

// Generate the callable expression bound for a method.
//
// Normally that is a static_cast<>'d pointer-to-member: harmless for an
// unambiguous method, required to pick one out of an overload set. Static
// methods take a free-function pointer cast (no Class::*) since they have no
// implicit ``this``.
//
// Ref-qualifiers make this two cases rather than one, because a ref-qualifier
// is part of a member function's TYPE. A cast that omits it names NONE of the
// overloads - clang rejects it outright - so `&` and `const &` simply need the
// qualifier carried into the cast.
//
// `&&` and `const &&` cannot be bound through a pointer-to-member at all:
// pybind11 invokes it on the lvalue it holds, and an rvalue-qualified function
// is not callable on an lvalue. The only expression that calls one is a lambda
// that casts self to an rvalue - which is exactly what `&&` MEANS, and also why
// it is worth saying out loud: the Python object survives the call in a
// moved-from state, and Python has no way to show that.
//
// nanobind goes one step further and accepts no ref-qualified member pointer
// at all, `&` included: its function traits only match unqualified and
// `const` ones. Under that target an `&`/`const &` method takes the same
// lambda route, minus the move - calling on the lvalue `self` already selects
// the lvalue overload, which is all the qualifier asks for.
std::string method_callable(std::string const &class_qual, BoundMethod const &m, Backend const &b);

// The callable a method is bound through: method_callable(), adapted for its
// bool parameters under nanobind (see kNanobindTruthiness).
std::string method_pointer(std::string const &class_qual, BoundMethod const &m, Backend const &b) {
    return adapted(method_callable(class_qual, m, b), any_needs_truthiness(m.params), b);
}

std::string method_callable(std::string const &class_qual, BoundMethod const &m, Backend const &b) {
    bool const rvalue_self = m.ref_qualifier == "&&";
    if (!rvalue_self && needs_per_element_policy(m, m.return_type, m.return_type_canonical, !m.is_static, b)) {
        std::vector<std::string> params;
        params.reserve(m.params.size());
        for (auto const &p : m.params) {
            params.push_back(p.type);
        }
        std::string const call = forwarding_call(m.is_static ? class_qual + "::" + m.name : "self." + m.name, params);
        std::string const self_type = m.is_static ? std::string{} : class_qual + (m.is_const ? " const" : "");
        return per_element_policy_lambda(self_type, params, call, rvp_directive(m), b);
    }
    bool const lambda_form = rvalue_self || (b.is_nanobind() && !m.ref_qualifier.empty() && !m.is_static);
    if (lambda_form) {
        if (rvalue_self) {
            diag::report("moved-from-self", m.location,
                         "method '" + m.name + "' is " + (m.is_const ? "const && " : "&& ") +
                             "qualified, so it is bound through a lambda that moves from the object. After calling it the "
                             "Python object is in a moved-from state, which nothing in Python will indicate.");
        }

        // `static_cast<Class &&>` rather than std::move so the generated TU
        // needs no <utility>; they are the same expression. The parameter's
        // constness is what selects between an `&&` and a `const &&` overload.
        std::string self_type = class_qual;
        self_type += m.is_const ? " const" : "";

        std::string out = "[](";
        out += self_type;
        out += " &self";
        for (std::size_t i = 0; i < m.params.size(); ++i) {
            out += ", ";
            out += m.params[i].type;
            out += " a" + std::to_string(i);
        }
        // decltype(auto), not auto: a method returning T& must not be turned
        // into a lambda returning T by value.
        out += ") -> decltype(auto) { return ";
        if (rvalue_self) {
            out += "static_cast<" + self_type + " &&>(self)";
        } else {
            out += "self";
        }
        out += "." + m.name + "(";
        for (std::size_t i = 0; i < m.params.size(); ++i) {
            if (i != 0) {
                out += ", ";
            }
            // Preserve each argument's value category, which matters for a
            // parameter declared as an rvalue reference.
            out += "static_cast<" + m.params[i].type + ">(a" + std::to_string(i) + ")";
        }
        out += "); }";
        return out;
    }

    std::string sig;
    sig += m.return_type;
    sig += " (";
    if (!m.is_static) {
        sig += class_qual;
        sig += "::*)(";
    } else {
        sig += "*)(";
    }
    for (std::size_t i = 0; i < m.params.size(); ++i) {
        if (i != 0) {
            sig += ", ";
        }
        sig += m.params[i].type;
    }
    sig += ")";
    if (m.is_const) {
        sig += " const";
    }
    if (!m.ref_qualifier.empty()) {
        sig += " ";
        sig += m.ref_qualifier;
    }
    std::string out = "static_cast<";
    out += sig;
    out += ">(&";
    out += class_qual;
    out += "::";
    out += m.name;
    out += ")";
    return out;
}

// Backstop. expand_parameter_pack() turns ``Ts... values`` into one parameter
// per instantiation argument, so a ``...`` should never reach here - but if one
// does (a pack the expansion could not attribute to a template parameter, say),
// the result is a cast clang reads as C VARARGS: ``double (*)(double, ...)``
// matches no function and the TU does not compile.
//
// No fixture reaches this any more, which is the point of having it: the
// compile check only ever sees fixtures, and a consumer's headers get this.
void check_pack_in_cast(BoundEntityCommon const &e, std::vector<std::string> const &param_types) {
    for (std::string const &t : param_types) {
        if (t.size() >= 3 && t.compare(t.size() - 3, 3, "...") == 0) {
            diag::report("unrepresentable-pack", e.location,
                         "'" + e.qualified_name + "' takes a parameter pack; the instantiated type '" + t +
                             "' is re-emitted verbatim, which a C++ cast reads as varargs. The generated code will not compile.");
            return;
        }
    }
}

// A parameter's name, or a stable placeholder when it is unnamed. pybind11
// needs one py::arg per parameter and the names must be distinct.
std::string param_name_or_slot(BoundParam const &p, std::size_t slot) {
    return p.name.empty() ? "arg" + std::to_string(slot) : p.name;
}

void emit_field(llvm::raw_string_ostream &os, std::string const &class_qual, BoundField const &f, Backend const &b) {
    if (is_hidden(f)) {
        return;
    }
    DirectiveView const v(f.directives);
    std::string const   py = py_name_for(f);
    // A const member (constexpr included) cannot be assigned from Python, and
    // the writable form would not compile for it.
    bool const         ro   = v.has("readonly") || f.is_const;
    std::string const &kind = f.is_static ? (ro ? b.def_static_ro : b.def_static_rw) : (ro ? b.def_field_ro : b.def_field_rw);
    os << "        ." << kind << "(\"" << py << "\", &" << class_qual << "::" << f.name << "";
    emit_doc_arg(os, f);
    os << ")\n";
}

// Forward decls — these helpers live further down in the TU but
// emit_method needs them for the APIARY_INSTANTIATE_MEMBER_AS
// fan-out / dtype-dispatcher path. dtype_aliases_for / pick_default_dtype
// live in PythonOverloads.hpp.
using TemplateArgBindings = std::map<std::string, std::string>;
TemplateArgBindings parse_member_as_bindings(std::string const &payload);
std::string         substitute_template_params(std::string const &type, TemplateArgBindings const &bindings);

// Bind a method as either a plain .def, an operator, or merge with a
// matching getter/setter pair into a .def_property. The caller passes the
// full method list so this helper can find the partner accessor.
void emit_method(llvm::raw_string_ostream &os, std::string const &class_qual, BoundMethod const &m,
                 std::vector<BoundMethod> const &siblings, Backend const &b) {
    if (is_hidden(m) || m.is_constructor || m.is_destructor || m.is_deleted) {
        return;
    }

    DirectiveView const v(m.directives);

    // Property emission: a method tagged @getter("X") merges with its
    // matching @setter("X") into a single .def_property. Without a
    // matching setter we emit .def_property_readonly. We emit only on
    // the getter pass and skip the setter; the inverse pass is a no-op.
    if (auto const *getter = v.first("getter"); getter != nullptr && !getter->args.empty()) {
        std::string const  prop   = getter->args.front();
        BoundMethod const *setter = nullptr;
        for (auto const &cand : siblings) {
            DirectiveView const cv(cand.directives);
            auto const         *sd = cv.first("setter");
            if (sd != nullptr && !sd->args.empty() && sd->args.front() == prop) {
                setter = &cand;
                break;
            }
        }
        if (setter == nullptr) {
            os << "        ." << b.def_property_ro << "(\"" << prop << "\", " << method_pointer(class_qual, m, b);
        } else {
            os << "        ." << b.def_property_rw << "(\"" << prop << "\", " << method_pointer(class_qual, m, b) << ", "
               << method_pointer(class_qual, *setter, b);
        }
        emit_doc_arg(os, m);
        os << ")\n";
        return;
    }
    if (v.has("setter")) {
        return; // emitted (or skipped) by the getter pass above
    }

    // Operator emission: pybind11 / nanobind both map Python dunder
    // names back to C++ operators via the explicit string form.
    if (auto const *op = v.first("operator"); op != nullptr && !op->args.empty()) {
        os << "        .def(\"" << op->args.front() << "\", " << method_pointer(class_qual, m, b);
        emit_param_args(os, m.params, b, param_options(m, b, op->args.front(), !m.is_static, class_qual));
        if (returns_self_in_place(m, op->args.front(), b)) {
            os << ", " << b.rvp_prefix << "reference";
        }
        emit_function_arg_modifiers(os, m, b, needs_per_element_policy(m, m.return_type, m.return_type_canonical, !m.is_static, b));
        emit_doc_arg(os, m);
        os << ")\n";
        return;
    }

    // Member-template fan-out (APIARY_INSTANTIATE_MEMBER_AS):
    // each directive defines one binding for a templated method with its
    // own pinned bindings. Multiple directives stack — when they share a
    // py_name AND only differ in return type (the dtype-dispatcher case),
    // collapse into one dispatcher .def taking a ``dtype="..."`` kwarg.
    // Otherwise emit each as its own binding (pybind11 overload set).
    auto const member_as_dirs = v.all("instantiate_member_as");
    if (!member_as_dirs.empty()) {
        // Group by py_name in directive order.
        std::vector<std::string>                                py_names;
        std::map<std::string, std::vector<TemplateArgBindings>> groups;
        for (auto const *d : member_as_dirs) {
            if (d->args.size() != 2) {
                continue;
            }
            std::string const         py_inst  = d->args[0];
            TemplateArgBindings const bindings = parse_member_as_bindings(d->args[1]);
            if (groups.find(py_inst) == groups.end()) {
                py_names.push_back(py_inst);
            }
            groups[py_inst].push_back(bindings);
        }

        auto resolved_arg_sig = [&](TemplateArgBindings const &bindings) {
            std::string sig = "(";
            for (std::size_t i = 0; i < m.params.size(); ++i) {
                if (i != 0) {
                    sig += ',';
                }
                sig += substitute_template_params(m.params[i].type, bindings);
            }
            sig += ')';
            return sig;
        };

        auto dtype_value_in = [](TemplateArgBindings const &bindings) {
            for (auto const &[k, v] : bindings) {
                if (!dtype_aliases_for(v).empty()) {
                    return v;
                }
            }
            return std::string{};
        };

        for (auto const &py_inst : py_names) {
            auto const &group = groups[py_inst];

            // Detect dtype-dispatcher case: same arg signature across the
            // group, every instance has a recognized dtype binding.
            bool same_sig = group.size() > 1;
            if (same_sig) {
                std::string const ref = resolved_arg_sig(group.front());
                for (std::size_t k = 1; k < group.size(); ++k) {
                    if (resolved_arg_sig(group[k]) != ref) {
                        same_sig = false;
                        break;
                    }
                }
            }
            bool all_dtype_known = same_sig;
            if (all_dtype_known) {
                for (auto const &bindings : group) {
                    if (dtype_value_in(bindings).empty()) {
                        all_dtype_known = false;
                        break;
                    }
                }
            }

            if (same_sig && all_dtype_known) {
                // ── Dtype dispatcher ──────────────────────────────────────
                // Use the first instance's resolved param types in the lambda
                // signature; pybind11 will accept any Python args convertible
                // to that signature (string / list / etc., independent of
                // dtype since the runtime args don't depend on T).
                TemplateArgBindings const &first = group.front();
                std::vector<std::string>   dtype_values;
                dtype_values.reserve(group.size());
                for (auto const &b2 : group) {
                    dtype_values.push_back(dtype_value_in(b2));
                }
                std::string const default_dtype = pick_default_dtype(dtype_values);
                std::string const method_kind   = m.is_static ? "def_static" : "def";

                std::vector<std::string> param_types;
                param_types.reserve(m.params.size());
                for (auto const &p : m.params) {
                    param_types.push_back(substitute_template_params(p.type, first));
                }
                bool const adapt = b.is_nanobind() && any_needs_truthiness(param_types);

                os << "        ." << method_kind << "(\n";
                os << "            \"" << py_inst << "\",\n";
                os << "            " << (adapt ? "apiary_nb::adapt(" : "") << "[](";
                if (!m.is_static) {
                    os << class_qual << " &self";
                }
                for (std::size_t i = 0; i < m.params.size(); ++i) {
                    if (!m.is_static || i != 0) {
                        os << ", ";
                    }
                    os << substitute_template_params(m.params[i].type, first) << " "
                       << (m.params[i].name.empty() ? std::string{"arg"} + std::to_string(i) : m.params[i].name);
                }
                if (!m.is_static || !m.params.empty()) {
                    os << ", ";
                }
                os << "std::string const &dtype) -> " << b.ns << "::object {\n";

                for (auto const &bindings : group) {
                    std::string const        dval    = dtype_value_in(bindings);
                    std::vector<std::string> aliases = dtype_aliases_for(dval);
                    os << "                if (";
                    for (std::size_t i = 0; i < aliases.size(); ++i) {
                        if (i != 0) {
                            os << " || ";
                        }
                        os << "dtype == \"" << aliases[i] << "\"";
                    }
                    os << ") {\n";
                    // Build the explicit method-template instantiation by
                    // substituting bindings into the return type — that gives
                    // us the concrete tensor type, but we still need to pick
                    // the right overload via &self.template method<...>.
                    // We rely on the resolved return-type being unique per
                    // binding so static_cast<> on the method pointer
                    // disambiguates.
                    BoundMethod resolved = m;
                    resolved.return_type = substitute_template_params(m.return_type, bindings);
                    for (auto &p : resolved.params) {
                        p.type = substitute_template_params(p.type, bindings);
                    }
                    // Build the static_cast<>'d method-pointer expression; for
                    // non-static methods, the call site needs (self.*ptr)(args)
                    // so we wrap the cast accordingly.
                    std::string const cast_kind = m.is_static ? std::string{"*"} : (class_qual + "::*");
                    if (m.is_static) {
                        os << "                    return " << b.ns << "::cast(static_cast<" << resolved.return_type << " (*)(";
                    } else {
                        os << "                    return " << b.ns << "::cast((self.*static_cast<" << resolved.return_type << " ("
                           << class_qual << "::*)(";
                    }
                    for (std::size_t i = 0; i < resolved.params.size(); ++i) {
                        if (i != 0) {
                            os << ", ";
                        }
                        os << resolved.params[i].type;
                    }
                    os << ")";
                    if (m.is_const) {
                        os << " const";
                    }
                    os << ">(&" << class_qual << "::" << m.name << ")";
                    if (m.is_static) {
                        os << "(";
                    } else {
                        os << ")(";
                    }
                    bool first_call_arg = true;
                    if (m.is_static) {
                        first_call_arg = true;
                    }
                    for (std::size_t i = 0; i < m.params.size(); ++i) {
                        if (!first_call_arg) {
                            os << ", ";
                        }
                        first_call_arg = false;
                        os << (m.params[i].name.empty() ? std::string{"arg"} + std::to_string(i) : m.params[i].name);
                    }
                    os << ")";
                    // For reference-returning methods (e.g. ``T &declare_*``),
                    // hand the python side a non-owning view. Use ``reference``
                    // here (NOT ``reference_internal`` — that policy needs a
                    // direct-method binding to know its parent). The
                    // ``keep_alive<0, 1>`` on the .def below ties the returned
                    // tensor's lifetime to the parent class instance.
                    bool const returns_ref = resolved.return_type.find('&') != std::string::npos;
                    if (returns_ref) {
                        os << ", " << b.rvp_prefix << "reference";
                    }
                    os << ");\n";
                    os << "                }\n";
                }
                os << "                " << throw_value_error_concat(b, "unsupported dtype: ", "dtype") << "\n";
                os << "            }" << (adapt ? ")" : "");
                emit_param_args(os, m.params, b, param_options(m, b, py_inst, !m.is_static));
                os << ", " << b.ns << "::arg(\"dtype\") = \"" << default_dtype << "\"";
                // For reference-returning methods, tie the returned tensor's
                // lifetime to the bound class instance (lambda arg 1).
                if (m.return_type.find('&') != std::string::npos && !m.is_static) {
                    os << ", " << b.ns << "::keep_alive<0, 1>()";
                }
                emit_function_arg_modifiers(os, m, b);
                emit_doc_arg(os, m);
                os << ")\n";
            } else {
                // ── Plain per-binding emission ───────────────────────────
                for (auto const &bindings : group) {
                    BoundMethod resolved = m;
                    resolved.return_type = substitute_template_params(m.return_type, bindings);
                    for (auto &p : resolved.params) {
                        p.type = substitute_template_params(p.type, bindings);
                        if (p.default_value) {
                            p.default_value = substitute_template_params(*p.default_value, bindings);
                        }
                    }
                    std::string const method_kind = resolved.is_static ? "def_static" : "def";
                    // Same builder as the non-template path. This used to
                    // open-code the cast, which meant the ref-qualifier bug
                    // lived here twice and was fixed in one place.
                    os << "        ." << method_kind << "(\"" << py_inst << "\", " << method_pointer(class_qual, resolved, b);
                    emit_param_args(os, resolved.params, b,
                                    param_options(m, b, py_inst, !m.is_static, class_qual, member_args_key(bindings)));
                    emit_function_arg_modifiers(os, m, b,
                        needs_per_element_policy(m, resolved.return_type, m.return_type_canonical, !m.is_static, b));
                    emit_doc_arg(os, m);
                    os << ")\n";
                }
            }
        }
        return;
    }

    std::string const py = py_name_for(m);
    if (m.is_static) {
        os << "        .def_static(\"" << py << "\", ";
    } else {
        os << "        .def(\"" << py << "\", ";
    }
    os << method_pointer(class_qual, m, b);
    emit_param_args(os, m.params, b, param_options(m, b, py, !m.is_static, class_qual));
    emit_function_arg_modifiers(os, m, b, needs_per_element_policy(m, m.return_type, m.return_type_canonical, !m.is_static, b));
    emit_doc_arg(os, m);
    os << ")\n";
}

// Mapping from a templated class's template parameter NAME ("rank") to
// the value used by the current instantiation ("2"). Empty for
// non-templated classes; used by APIARY_VARIADIC_FROM expansion
// to look up arity at per-instantiation emit time and by
// substitute_template_params() to resolve dependent types in method
// signatures.
using TemplateArgBindings = std::map<std::string, std::string>;

// Lexically substitute identifier-like tokens in a type string using the
// given bindings. Used to resolve dependent types in method/ctor parameter
// and return types when emitting a per-instantiation binding. For example,
// with bindings {"T": "float", "rank": "2"}, the string "T const &" becomes
// "float const &" and "Dim<rank>" becomes "Dim<2>". Matches whole-word
// occurrences only, so substituting "T" doesn't mangle "Tensor" or
// "TVector".
//
// Handles bindings that themselves contain non-identifier characters (the
// common case is ``Alloc → std::allocator<float>``) — substitution is
// single-pass over the input, so no risk of re-substituting tokens inside
// the replacement text.
// Trim ASCII whitespace from both ends of a view. Inline because adding
// llvm::StringRef::trim() would pull in another header for one use.
std::string trim(std::string s) {
    auto const ws = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    while (!s.empty() && ws(s.front())) {
        s.erase(s.begin());
    }
    while (!s.empty() && ws(s.back())) {
        s.pop_back();
    }
    return s;
}

// Parse `instantiate_member` directive payloads into name → type bindings.
// Each directive arg is a single ``Name = Type`` assignment; multiple
// directives stack. The codegen reads these for ctors/methods that have
// member templates of their own (distinct from the enclosing class's
// template parameters), so pybind11's static_cast<>'d signature
// resolves to a concrete instantiation.
TemplateArgBindings collect_member_bindings(DirectiveList const &directives) {
    TemplateArgBindings out;
    DirectiveView const v(directives);
    for (auto const *d : v.all("instantiate_member")) {
        if (d->args.empty()) {
            continue;
        }
        std::string const &payload = d->args.front();
        auto const         eq      = payload.find('=');
        if (eq == std::string::npos) {
            continue; // malformed; skip rather than emit a broken binding
        }
        std::string const lhs = trim(payload.substr(0, eq));
        std::string const rhs = trim(payload.substr(eq + 1));
        if (!lhs.empty() && !rhs.empty()) {
            out[lhs] = rhs;
        }
    }
    return out;
}

// Parse one `instantiate_member_as` directive's tail. The tail is a
// comma-separated list of ``Name = Type`` assignments where Type may
// contain template angles (commas inside <> are not separators). Returns
// the bindings map; empty when no valid pairs were found.
TemplateArgBindings parse_member_as_bindings(std::string const &payload) {
    TemplateArgBindings            out;
    std::vector<std::string> const pieces = split_instantiation_args(payload);
    for (auto const &piece : pieces) {
        auto const eq = piece.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        std::string const lhs = trim(piece.substr(0, eq));
        std::string const rhs = trim(piece.substr(eq + 1));
        if (!lhs.empty() && !rhs.empty()) {
            out[lhs] = rhs;
        }
    }
    return out;
}

std::string substitute_template_params(std::string const &type, TemplateArgBindings const &bindings) {
    if (bindings.empty()) {
        return type;
    }
    auto is_ident_start = [](char c) { return (std::isalpha(static_cast<unsigned char>(c)) != 0) || c == '_'; };
    auto is_ident_cont  = [](char c) { return (std::isalnum(static_cast<unsigned char>(c)) != 0) || c == '_'; };

    std::string out;
    out.reserve(type.size());
    std::size_t i = 0;
    while (i < type.size()) {
        char const c = type[i];
        if (is_ident_start(c)) {
            std::size_t j = i + 1;
            while (j < type.size() && is_ident_cont(type[j])) {
                ++j;
            }
            std::string const tok = type.substr(i, j - i);
            auto const        it  = bindings.find(tok);
            if (it != bindings.end()) {
                out += it->second;
            } else {
                out += tok;
            }
            i = j;
        } else {
            out += c;
            ++i;
        }
    }
    return out;
}

// The buffer protocol under nanobind, as a ``, nb::type_slots(...)`` argument
// to the class_<> declaration (or nothing when the class exports no buffer).
//
// nanobind has no .def_buffer, but nb::type_slots puts raw CPython slots on a
// bound type, so the class gets a bf_getbuffer / bf_releasebuffer pair of its
// own. That makes it a real buffer exporter: memoryview(), numpy.asarray() and
// numpy.array() behave as they do under pybind11's .def_buffer, zero copy, with
// view->obj holding the object (and so its memory) alive. An __array__ method
// would be an approximation that memoryview() rejects.
//
// It is written out rather than borrowed from nb::ndarray: an ndarray with no
// framework reaches Python as a DLPack capsule (nanobind 2.x and 3.x alike),
// and the nanobind type that does export a buffer is internal. The body
// follows nanobind's own nb_ndarray_getbuffer - format from the element's
// DLPack dtype, byte strides, and a contiguity check for consumers that cannot
// take strides - using only nb::dtype<T>() and nb::inst_ptr<T>(), both public
// since nanobind 2.0. The accessors run before anything is allocated, so one
// that throws (an exported_data() refusing an unallocated tensor) leaks
// nothing and reaches Python as a BufferError.
//
// The slot table is a function-local static in an immediately invoked lambda:
// type_slots() keeps the pointer, and that keeps the emitted code one
// expression with no names to collide across classes or instantiations.
void emit_nanobind_buffer_slot(llvm::raw_string_ostream &os, BoundClass const &cls, std::string const &concrete_type,
                               TemplateArgBindings const &arg_bindings, Backend const &b) {
    DirectiveView const v(cls.directives);
    auto const         *bps = v.first("buffer_protocol_std");
    if (bps == nullptr || bps->args.empty()) {
        return;
    }
    auto const fields       = parse_kv_payload(bps->args.front());
    auto const data_fn      = fields.find("data");
    auto const rank_fn      = fields.find("rank");
    auto const dim_fn       = fields.find("dim");
    auto const stride_fn    = fields.find("stride");
    auto const element_type = fields.find("element_type");
    auto const end          = fields.end();
    if (data_fn == end || rank_fn == end || dim_fn == end || stride_fn == end || element_type == end) {
        // Same outcome as the pybind11 branch, which writes a comment into the
        // chain; here we are inside the declaration's argument list.
        return;
    }
    std::string const elem = substitute_template_params(element_type->second, arg_bindings);
    std::string const ns   = b.ns;
    os << ", " << ns << "::type_slots([] {\n"
       << "        static PyType_Slot _slots[] = {\n"
       << "            {Py_bf_getbuffer, reinterpret_cast<void *>(+[](PyObject *_obj, Py_buffer *_view, int _flags) -> int {\n"
       << "                // The protocol requires obj to be NULL whenever -1 is returned.\n"
       << "                _view->obj = nullptr;\n"
       << "                try {\n"
       << "                    auto &self = *" << ns << "::inst_ptr<" << concrete_type << ">(_obj);\n"
       << "                    auto const _dt = " << ns << "::dtype<" << elem << ">();\n"
       << "                    char const *_fmt = nullptr;\n"
       << "                    switch (static_cast<" << ns << "::dlpack::dtype_code>(_dt.code)) {\n"
       << "                    case " << ns << "::dlpack::dtype_code::Int:\n"
       << "                        _fmt = _dt.bits == 8 ? \"b\" : _dt.bits == 16 ? \"h\" : _dt.bits == 32 ? \"i\" : \"q\";\n"
       << "                        break;\n"
       << "                    case " << ns << "::dlpack::dtype_code::UInt:\n"
       << "                        _fmt = _dt.bits == 8 ? \"B\" : _dt.bits == 16 ? \"H\" : _dt.bits == 32 ? \"I\" : \"Q\";\n"
       << "                        break;\n"
       << "                    case " << ns << "::dlpack::dtype_code::Float:\n"
       << "                        _fmt = _dt.bits == 16 ? \"e\" : _dt.bits == 32 ? \"f\" : \"d\";\n"
       << "                        break;\n"
       << "                    case " << ns << "::dlpack::dtype_code::Complex:\n"
       << "                        _fmt = _dt.bits == 32 ? \"Ze\" : _dt.bits == 64 ? \"Zf\" : \"Zd\";\n"
       << "                        break;\n"
       << "                    case " << ns << "::dlpack::dtype_code::Bool:\n"
       << "                        _fmt = \"?\";\n"
       << "                        break;\n"
       << "                    default:\n"
       << "                        break;\n"
       << "                    }\n"
       << "                    if (_fmt == nullptr || _dt.lanes != 1) {\n"
       << "                        PyErr_SetString(PyExc_BufferError, \"element type has no buffer-protocol format\");\n"
       << "                        return -1;\n"
       << "                    }\n"
       << "                    Py_ssize_t const _item = static_cast<Py_ssize_t>(sizeof(" << elem << "));\n"
       << "                    std::size_t const _r = self." << rank_fn->second << "();\n"
       << "                    std::vector<Py_ssize_t> _dims(2 * _r);\n"
       << "                    Py_ssize_t _size = 1;\n"
       << "                    for (std::size_t _i = 0; _i < _r; ++_i) {\n"
       << "                        _dims[_i] = static_cast<Py_ssize_t>(self." << dim_fn->second << "(_i));\n"
       << "                        _dims[_r + _i] = static_cast<Py_ssize_t>(self." << stride_fn->second << "(_i)) * _item;\n"
       << "                        _size *= _dims[_i];\n"
       << "                    }\n"
       << "                    void *const _data = static_cast<void *>(self." << data_fn->second << "());\n"
       << "                    // A consumer that cannot take strides reads buf..buf+len as one packed\n"
       << "                    // C-ordered block, so anything else must be refused, not misread.\n"
       << "                    if ((_flags & PyBUF_STRIDES) != PyBUF_STRIDES && _size > 1) {\n"
       << "                        Py_ssize_t _acc = _item;\n"
       << "                        for (std::size_t _i = _r; _i-- > 0;) {\n"
       << "                            if (_dims[_i] != 1 && _dims[_r + _i] != _acc) {\n"
       << "                                PyErr_SetString(PyExc_BufferError, \"cannot export a non-C-contiguous array as a contiguous "
          "buffer\");\n"
       << "                                return -1;\n"
       << "                            }\n"
       << "                            _acc *= _dims[_i];\n"
       << "                        }\n"
       << "                    }\n"
       << "                    // Shape and strides live until bf_releasebuffer frees them. One extra\n"
       << "                    // slot keeps a rank-0 request from asking for zero bytes.\n"
       << "                    auto *_held = static_cast<Py_ssize_t *>(PyMem_Malloc(sizeof(Py_ssize_t) * (2 * _r + 1)));\n"
       << "                    if (_held == nullptr) {\n"
       << "                        PyErr_NoMemory();\n"
       << "                        return -1;\n"
       << "                    }\n"
       << "                    std::copy(_dims.begin(), _dims.end(), _held);\n"
       << "                    Py_INCREF(_obj);\n"
       << "                    _view->obj = _obj;\n"
       << "                    _view->buf = _data;\n"
       << "                    _view->len = _size * _item;\n"
       << "                    _view->itemsize = _item;\n"
       << "                    _view->readonly = 0;\n"
       << "                    _view->ndim = static_cast<int>(_r);\n"
       << "                    _view->format = (_flags & PyBUF_FORMAT) == PyBUF_FORMAT ? const_cast<char *>(_fmt) : nullptr;\n"
       << "                    _view->shape = (_flags & PyBUF_ND) == PyBUF_ND ? _held : nullptr;\n"
       << "                    _view->strides = (_flags & PyBUF_STRIDES) == PyBUF_STRIDES ? _held + _r : nullptr;\n"
       << "                    _view->suboffsets = nullptr;\n"
       << "                    _view->internal = _held;\n"
       << "                    return 0;\n"
       << "                } catch (...) {\n"
       << "                    // As pybind11 reports it: the exception, translated to Python by the\n"
       << "                    // registered translators, as the __cause__ of a BufferError. Rethrowing\n"
       << "                    // it inside a bound function is what runs those translators.\n"
       << "                    try {\n"
       << "                        " << ns << "::cpp_function([_p = std::current_exception()] { std::rethrow_exception(_p); })();\n"
       << "                    } catch (" << ns << "::python_error &_e) {\n"
       << "                        _e.restore();\n"
       << "                    }\n"
       << "                    " << ns << "::chain_error(PyExc_BufferError, \"Error getting buffer\");\n"
       << "                    return -1;\n"
       << "                }\n"
       << "            })},\n"
       << "            {Py_bf_releasebuffer, reinterpret_cast<void *>(+[](PyObject *, Py_buffer *_view) { PyMem_Free(_view->internal); })},\n"
       << "            {0, nullptr}};\n"
       << "        return _slots;\n"
       << "    }())";
}

// The index protocol (APIARY_INDEX_PROTOCOL_STD) under nanobind. Same Python
// behavior as the pybind11 branch in emit_class_body, overload for overload;
// what differs is the API it is spelled in:
//
//   - nb::slice::compute() returns (start, stop, step, length) and raises on a
//     bad slice itself, where py::slice::compute() reports through a bool;
//   - nb::index_error / nb::type_error are factories taking a const char *;
//   - a tuple element is narrowed with nb::borrow<>, not py::cast<>.
//
// The parameters are the already-resolved directive fields.
void emit_index_protocol_nanobind(llvm::raw_string_ostream &os, std::string const &concrete_type, std::string const &elem,
                                  std::string const &rfn, std::string const &dfn, std::string const &at_fn, std::string const &set_fn,
                                  std::string const &av_fn, std::string const &vty, std::string const &ss) {
    bool const has_view = !av_fn.empty();

    // __getitem__(int): a scalar on a rank-1 tensor, else a view collapsing axis 0.
    os << "        .def(\"__getitem__\", [](" << concrete_type << " &self, Py_ssize_t idx) -> nb::object {\n"
       << "            std::size_t const _r = self." << rfn << "();\n"
       << "            if (_r == 0) throw nb::index_error(\"cannot index rank-0 tensor\");\n"
       << "            std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(0));\n"
       << "            std::int64_t _i = idx < 0 ? idx + _d : idx;\n"
       << "            if (_i < 0 || _i >= _d) throw nb::index_error();\n"
       << "            if (_r == 1) return nb::cast(self." << at_fn << "(std::vector<std::int64_t>{_i}));\n";
    if (has_view) {
        os << "            std::vector<" << ss << "> _spec(_r);\n"
           << "            _spec[0].kind = " << ss << "::Kind::Index; _spec[0].index = _i;\n"
           << "            for (std::size_t _k = 1; _k < _r; ++_k) _spec[_k].kind = " << ss << "::Kind::Full;\n"
           << "            return nb::cast(self." << av_fn << "(_spec));\n";
    } else {
        os << "            throw nb::type_error(\"partial indexing requires at_view; not bound\");\n";
    }
    os << "        })\n";

    if (has_view) {
        // __getitem__(...): a view of the whole tensor.
        os << "        .def(\"__getitem__\", [](" << concrete_type << " &self, nb::ellipsis) -> " << vty << " {\n"
           << "            std::size_t const _r = self." << rfn << "();\n"
           << "            std::vector<" << ss << "> _spec(_r);\n"
           << "            for (std::size_t _k = 0; _k < _r; ++_k) _spec[_k].kind = " << ss << "::Kind::Full;\n"
           << "            return self." << av_fn << "(_spec);\n"
           << "        })\n";

        // __getitem__(slice): a view along axis 0, full on the others.
        os << "        .def(\"__getitem__\", [](" << concrete_type << " &self, nb::slice key) -> " << vty << " {\n"
           << "            std::size_t const _r = self." << rfn << "();\n"
           << "            if (_r == 0) throw nb::index_error(\"cannot index rank-0 tensor\");\n"
           << "            auto [_start, _stop, _step, _len] = key.compute(static_cast<std::size_t>(self." << dfn << "(0)));\n"
           << "            (void)_len;\n"
           << "            std::vector<" << ss << "> _spec(_r);\n"
           << "            _spec[0].kind = " << ss << "::Kind::Range;\n"
           << "            _spec[0].start = _start; _spec[0].stop = _stop; _spec[0].step = _step;\n"
           << "            for (std::size_t _k = 1; _k < _r; ++_k) _spec[_k].kind = " << ss << "::Kind::Full;\n"
           << "            return self." << av_fn << "(_spec);\n"
           << "        })\n";
    }

    // __getitem__(tuple): all ints at full rank give a scalar; anything else a view.
    os << "        .def(\"__getitem__\", [](" << concrete_type << " &self, nb::tuple key) -> nb::object {\n"
       << "            std::size_t const _r = self." << rfn << "();\n"
       << "            bool _all_int = true;\n"
       << "            for (nb::handle _it : key) {\n"
       << "                if (!nb::isinstance<nb::int_>(_it)) { _all_int = false; break; }\n"
       << "            }\n"
       << "            if (_all_int && key.size() == _r) {\n"
       << "                std::vector<std::int64_t> _idx; _idx.reserve(_r);\n"
       << "                for (std::size_t _k = 0; _k < _r; ++_k) {\n"
       << "                    std::int64_t _v = nb::cast<std::int64_t>(key[_k]);\n"
       << "                    std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(_k));\n"
       << "                    if (_v < 0) _v += _d;\n"
       << "                    if (_v < 0 || _v >= _d) throw nb::index_error();\n"
       << "                    _idx.push_back(_v);\n"
       << "                }\n"
       << "                return nb::cast(self." << at_fn << "(_idx));\n"
       << "            }\n";
    if (has_view) {
        os << "            std::vector<" << ss << "> _spec; _spec.reserve(_r);\n"
           << "            for (std::size_t _k = 0; _k < key.size(); ++_k) {\n"
           << "                nb::handle _it = key[_k];\n"
           << "                if (nb::isinstance<nb::ellipsis>(_it)) {\n"
           << "                    std::size_t _remaining_keys = key.size() - _k - 1;\n"
           << "                    while (_spec.size() + _remaining_keys < _r) {\n"
           << "                        " << ss << " _f; _f.kind = " << ss << "::Kind::Full; _spec.push_back(_f);\n"
           << "                    }\n"
           << "                } else if (nb::isinstance<nb::int_>(_it)) {\n"
           << "                    std::int64_t _v = nb::cast<std::int64_t>(_it);\n"
           << "                    std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(_spec.size()));\n"
           << "                    if (_v < 0) _v += _d;\n"
           << "                    if (_v < 0 || _v >= _d) throw nb::index_error();\n"
           << "                    " << ss << " _s; _s.kind = " << ss << "::Kind::Index; _s.index = _v; "
              "_spec.push_back(_s);\n"
           << "                } else if (nb::isinstance<nb::slice>(_it)) {\n"
           << "                    auto [_start, _stop, _step, _len] =\n"
           << "                        nb::borrow<nb::slice>(_it).compute(static_cast<std::size_t>(self." << dfn << "(_spec.size())));\n"
           << "                    (void)_len;\n"
           << "                    " << ss << " _s; _s.kind = " << ss << "::Kind::Range;\n"
           << "                    _s.start = _start; _s.stop = _stop; _s.step = _step; _spec.push_back(_s);\n"
           << "                } else {\n"
           << "                    throw nb::type_error(\"unsupported index element\");\n"
           << "                }\n"
           << "            }\n"
           << "            while (_spec.size() < _r) { " << ss << " _f; _f.kind = " << ss << "::Kind::Full; "
              "_spec.push_back(_f); }\n"
           << "            return nb::cast(self." << av_fn << "(_spec));\n";
    } else {
        os << "            throw nb::type_error(\"partial/slice indexing requires at_view; not bound\");\n";
    }
    os << "        })\n";

    // __setitem__(int, T): a scalar write on a rank-1 tensor.
    os << "        .def(\"__setitem__\", [](" << concrete_type << " &self, Py_ssize_t idx, " << elem << " value) {\n"
       << "            std::size_t const _r = self." << rfn << "();\n"
       << "            if (_r != 1) throw nb::type_error(\"int-only assignment supported on rank-1 tensors here; "
       << "broadcast-set across a sub-view is not yet bound\");\n"
       << "            std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(0));\n"
       << "            std::int64_t _i = idx < 0 ? idx + _d : idx;\n"
       << "            if (_i < 0 || _i >= _d) throw nb::index_error();\n"
       << "            self." << set_fn << "(std::vector<std::int64_t>{_i}, value);\n"
       << "        })\n";

    // __setitem__(tuple, T): a scalar write at a full integer index.
    os << "        .def(\"__setitem__\", [](" << concrete_type << " &self, nb::tuple key, " << elem << " value) {\n"
       << "            std::size_t const _r = self." << rfn << "();\n"
       << "            if (key.size() != _r) throw nb::type_error(\"partial assignment not yet bound\");\n"
       << "            std::vector<std::int64_t> _idx; _idx.reserve(_r);\n"
       << "            for (std::size_t _i = 0; _i < _r; ++_i) {\n"
       << "                if (!nb::isinstance<nb::int_>(key[_i]))\n"
       << "                    throw nb::type_error(\"slice/ellipsis assignment not yet bound\");\n"
       << "                std::int64_t _v = nb::cast<std::int64_t>(key[_i]);\n"
       << "                std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(_i));\n"
       << "                if (_v < 0) _v += _d;\n"
       << "                if (_v < 0 || _v >= _d) throw nb::index_error();\n"
       << "                _idx.push_back(_v);\n"
       << "            }\n"
       << "            self." << set_fn << "(_idx, value);\n"
       << "        })\n";
}

void emit_enum(llvm::raw_string_ostream &os, BoundEnum const &e, Backend const &b, std::string const &mod_var);

// Whether a class's nested enums are registered in the class's own scope
// (``Parent.Inner`` in Python), as C++ scopes them. That needs the class
// object, so it holds for a class this TU binds as a class: not a hidden one,
// an external one (its owning module binds it), or an exception. The nested
// enums of those stay at module scope.
bool scopes_nested_enums(BoundClass const &cls) {
    return !is_hidden(cls) && !cls.is_external && !DirectiveView(cls.directives).has("exception");
}

// Emit one py::class_<> block, given the concrete C++ type to bind and the
// Python identifier to expose it as. The non-template path passes the
// class's own qualified name; the template path calls this once per
// instantiation with the substituted type and per-instantiation py_name.
//
// `bound_class_names` is the set of fully-qualified class names this run
// will bind. Only bases in that set are emitted on the py::class_<>
// declaration — pybind11 errors at import time on unknown bases, so
// silently filtering keeps the user from having to slap
// APIARY_NO_BASES on every class with internal-only inheritance.
void emit_class(llvm::raw_string_ostream &os, BoundClass const &cls, std::unordered_set<std::string> const &bound_class_names,
                Backend const &b, std::string const &mod_var, int depth = 0);

// Whether a class's nested classes are registered inside its own block, in
// its scope and before its methods: as for nested enums, except that a class
// template has no single class object to hold them.
bool holds_nested_classes(BoundClass const &cls) {
    return scopes_nested_enums(cls) && !cls.is_template;
}

// The trampoline of an APIARY_TRAMPOLINE class (see prepare_trampolines): a
// local class overriding each of `overrides` to call the Python subclass's
// method when it has one, and the C++ one (or, for a pure virtual, an error)
// when not. Parameters are named a0, a1, ... so no parameter name can clash.
// Both backends' override macros use the arguments once, in the Python call
// or else the base call, so a parameter taken by value or by rvalue reference
// is passed on with std::move: a move-only one could not be passed otherwise,
// and an rvalue reference would not bind to the named lvalue.
void emit_trampoline(llvm::raw_string_ostream &os, std::string const &concrete_type, std::vector<BoundMethod> const &overrides,
                     Backend const &b) {
    if (b.is_nanobind()) {
        os << "    struct apiary_trampoline : " << concrete_type << " {\n"
           << "        NB_TRAMPOLINE(" << concrete_type << ");\n";
    } else {
        os << "    struct apiary_trampoline : " << concrete_type << ", py::trampoline_self_life_support {\n"
           << "        using apiary_base = " << concrete_type << ";\n"
           << "        using apiary_base::apiary_base;\n";
    }
    for (BoundMethod const &m : overrides) {
        DirectiveView const v(m.directives);
        auto const         *op = v.first("operator");
        std::string const   py = op != nullptr && !op->args.empty() ? op->args.front() : py_name_for(m);
        std::string         params;
        std::string         args;
        for (std::size_t i = 0; i < m.params.size(); ++i) {
            params += (i == 0 ? "" : ", ") + m.params[i].type + " a" + std::to_string(i);
            std::string const &type = m.params[i].type;
            bool const         lvalue =
                !type.empty() && type.back() == '&' && type.compare(type.size() - std::min<std::size_t>(type.size(), 2), 2, "&&") != 0;
            args += lvalue ? ", a" + std::to_string(i) : ", std::move(a" + std::to_string(i) + ")";
        }
        os << "        " << m.return_type << " " << m.name << "(" << params << ")" << (m.is_const ? " const" : "") << m.ref_qualifier
           << (m.specifiers.noexcept_spec.empty() ? "" : " " + m.specifiers.noexcept_spec) << " override {\n";
        if (b.is_nanobind()) {
            os << "            " << (m.is_pure_virtual ? "NB_OVERRIDE_PURE_NAME" : "NB_OVERRIDE_NAME") << "(\"" << py << "\", " << m.name
               << args << ");\n";
        } else {
            // The return type is a macro argument, which a comma would split.
            os << "            using apiary_return = " << m.return_type << ";\n"
               << "            " << (m.is_pure_virtual ? "PYBIND11_OVERRIDE_PURE_NAME" : "PYBIND11_OVERRIDE_NAME")
               << "(apiary_return, apiary_base, \"" << py << "\", " << m.name << args << ");\n";
        }
        os << "        }\n";
    }
    os << "    };\n";
}

// The spelling of a class template's instantiation, or of a base naming one,
// with the spaces taken out so either side's spacing matches.
std::string instantiation_key(std::string spelling) {
    spelling.erase(std::remove(spelling.begin(), spelling.end(), ' '), spelling.end());
    return spelling;
}

// `depth` is how deeply this class is nested inside the class blocks being
// written, which names the variable its block holds the class object in.
void emit_class_body(llvm::raw_string_ostream &os, BoundClass const &cls, std::string const &concrete_type, std::string const &py_name,
                     std::unordered_set<std::string> const &bound_class_names, TemplateArgBindings const &arg_bindings, Backend const &b,
                     std::string const &mod_var, int depth = 0) {
    DirectiveView const v(cls.directives);

    // A holder is a class_<> template argument under pybind11. nanobind has no
    // such parameter: it supports std::shared_ptr and std::unique_ptr through
    // their type casters (included by the backend's headers) for any bound
    // class, and nothing else, so those two need no spelling and any other
    // holder cannot be had at all.
    std::string holder;
    if (auto const *d = v.first("holder"); d != nullptr && !d->args.empty()) {
        std::string const &tmpl = d->args.front();
        if (!b.is_nanobind()) {
            holder = tmpl + "<" + concrete_type + ">";
        } else if (tmpl != "std::shared_ptr" && tmpl != "std::unique_ptr") {
            diag::report("unsupported-on-target", cls.location,
                         "class '" + cls.qualified_name + "' asks for holder '" + tmpl +
                             "', but nanobind has no custom holders: it supports std::shared_ptr and std::unique_ptr only, "
                             "so the class can only be bound without it.");
        }
    }

    // The bound bases. A specialization of a class template is one only when
    // the module binds that instantiation: another has no Python type, and
    // naming it fails the import. Inside a class template the base is spelled
    // through the template's parameters, so put this instantiation's in.
    std::vector<std::string> bases;
    if (!v.has("no_bases")) {
        for (std::string const &written : cls.bases) {
            std::string const base  = substitute_template_params(written, arg_bindings);
            std::size_t const angle = base.find('<');
            if (bound_class_names.count(base.substr(0, angle)) == 0U) {
                continue;
            }
            if (angle == std::string::npos || bound_class_names.count(instantiation_key(base)) != 0U) {
                bases.push_back(base);
            }
        }
    }
    // nanobind's class_<T, Base> takes at most one base. Binding the first and
    // naming the rest keeps the Python hierarchy as close as the library
    // allows, where a second base argument would not compile at all.
    if (b.is_nanobind() && bases.size() > 1) {
        std::string dropped;
        for (std::size_t i = 1; i < bases.size(); ++i) {
            dropped += (i == 1 ? "'" : ", '") + bases[i] + "'";
        }
        diag::report("unsupported-on-target", cls.location,
                     "class '" + cls.qualified_name + "' has " + std::to_string(bases.size()) +
                         " bound base classes, but nanobind supports single inheritance only, so only '" + bases.front() +
                         "' can be its Python base and " + dropped + " " + (bases.size() == 2 ? "is" : "are") +
                         " left out of the class hierarchy. Mark the class APIARY_NO_BASES to bind it with none.");
        bases.resize(1);
    }

    // A nested enum is registered in the class's scope, and before the class's
    // methods: a constructor default such as ``Mode::Read`` is converted when
    // its .def runs, and that needs the enum bound. So the class object is
    // created first, into a variable, and the chain continues from it.
    // Inside a class template, a member type such as a nested enum is spelled
    // through the template's own name, without arguments ("ns::Grid::Layout").
    // Name it through this instantiation instead ("ns::Grid<float>::Layout"),
    // or the binding does not compile.
    std::string const template_scope = cls.qualified_name + "::";
    std::string const concrete_scope = concrete_type + "::";
    auto              concrete       = [&](std::string s) {
        if (concrete_scope == template_scope) {
            return s;
        }
        for (std::size_t at = s.find(template_scope); at != std::string::npos; at = s.find(template_scope, at + concrete_scope.size())) {
            s.replace(at, template_scope.size(), concrete_scope);
        }
        return s;
    };

    std::vector<BoundEnum> scoped_enums;
    for (auto const &e : cls.nested_enums) {
        if (is_hidden(e)) {
            continue;
        }
        // A class template's nested enum is a distinct type per instantiation.
        BoundEnum instance      = e;
        instance.qualified_name = concrete(e.qualified_name);
        scoped_enums.push_back(std::move(instance));
    }
    // Nested classes go in the same block, for the same reason: a method's
    // default argument of a nested type is converted when its .def runs.
    std::vector<BoundClass const *> held_classes;
    if (holds_nested_classes(cls)) {
        for (auto const &n : cls.nested_classes) {
            if (!is_hidden(n) && !n.is_external) {
                held_classes.push_back(&n);
            }
        }
    }
    // Each level of nesting needs its own name: in `auto cls = ...(cls, ...)`
    // the `cls` in the initializer is the new, uninitialized variable.
    bool const        block = !scoped_enums.empty() || !held_classes.empty();
    std::string const var   = depth == 0 ? std::string{"cls"} : "cls" + std::to_string(depth);

    // APIARY_TRAMPOLINE: the class's own exposed virtuals and those it
    // inherits (prepare_trampolines), made concrete for this instantiation.
    // The trampoline is a local class, so the class goes in a block either way.
    bool const trampoline = v.has("trampoline");
    if (trampoline) {
        auto const make_concrete = [&](BoundMethod m) {
            m.return_type = concrete(substitute_template_params(m.return_type, arg_bindings));
            for (BoundParam &p : m.params) {
                p.type = concrete(substitute_template_params(p.type, arg_bindings));
            }
            if (!m.specifiers.noexcept_spec.empty()) {
                m.specifiers.noexcept_spec = concrete(substitute_template_params(m.specifiers.noexcept_spec, arg_bindings));
            }
            return m;
        };
        std::vector<BoundMethod> overrides;
        for (BoundMethod const &m : cls.methods) {
            DirectiveView const mv(m.directives);
            if (!m.is_virtual || m.is_static || m.is_destructor || m.specifiers.is_final || is_hidden(m) || mv.has("getter") ||
                mv.has("setter")) {
                continue;
            }
            overrides.push_back(make_concrete(m));
        }
        for (BoundMethod const &m : cls.inherited_virtuals) {
            overrides.push_back(make_concrete(m));
        }
        os << "    {\n";
        emit_trampoline(os, concrete_type, overrides, b);
    }
    if (block) {
        os << (trampoline ? "" : "    {\n") << "    auto " << var << " = ";
    } else {
        os << "    ";
    }
    os << b.ns << "::class_<" << concrete_type;
    if (trampoline) {
        os << ", apiary_trampoline";
    }
    if (!holder.empty()) {
        os << ", " << holder;
    } else if (cls.smart_holder && !b.is_nanobind()) {
        os << ", py::smart_holder";
    }
    for (std::string const &base : bases) {
        os << ", " << base;
    }
    os << ">(" << mod_var << ", \"" << py_name << "\"";
    if (v.has("dynamic_attr")) {
        os << ", " << b.ns << "::dynamic_attr()";
    }
    // pybind11 refuses .def_buffer at import time ("must include the
    // pybind11::buffer_protocol() annotation") unless the class was declared
    // with the flag, so a buffer source implies it. Requiring
    // APIARY_BUFFER_PROTOCOL as well only turned a missing annotation into an
    // ImportError. nanobind has no such flag; its buffer comes from a type slot
    // (emit_nanobind_buffer_slot).
    if (!b.is_nanobind() && (v.has("buffer_protocol") || v.has("buffer_protocol_std"))) {
        os << ", " << b.ns << "::buffer_protocol()";
    }
    if (b.is_nanobind()) {
        emit_nanobind_buffer_slot(os, cls, concrete_type, arg_bindings, b);
    }
    emit_doc_arg(os, cls);
    os << ")";
    if (block) {
        os << ";\n";
        for (BoundEnum const &e : scoped_enums) {
            emit_enum(os, e, b, var);
        }
        for (BoundClass const *n : held_classes) {
            emit_class(os, *n, bound_class_names, b, var, depth + 1);
        }
        os << "    " << var;
    }
    os << "\n";

    // Constructors, less the copy constructor under APIARY_NOCOPY and the
    // move constructor under APIARY_NOMOVE.
    for (auto const &ctor : cls.ctors) {
        if (is_hidden(ctor) || ctor.is_deleted || left_out_by_nocopy_nomove(cls, ctor)) {
            continue;
        }

        // APIARY_VARIADIC_FROM expansion: replace the (assumed-last)
        // pack parameter with N copies of the named element type, where N
        // is the value of the named template parameter for this
        // instantiation. Skip the ctor entirely if the binding info isn't
        // available for this class — e.g. non-template instantiation pass.
        std::vector<BoundParam> expanded_params = ctor.params;
        // Resolve any references to the class template parameters AND any
        // member-template parameters pinned via INSTANTIATE_MEMBER. The
        // member bindings are layered on top of the class bindings so they
        // can shadow if names happen to collide.
        TemplateArgBindings ctor_bindings = arg_bindings;
        for (auto const &kv : collect_member_bindings(ctor.directives)) {
            ctor_bindings[kv.first] = kv.second;
        }
        for (auto &p : expanded_params) {
            p.type = concrete(substitute_template_params(p.type, ctor_bindings));
            if (p.default_value) {
                p.default_value = concrete(substitute_template_params(*p.default_value, ctor_bindings));
            }
        }
        if (ctor.has_variadic_pack) {
            auto const it = arg_bindings.find(ctor.variadic_from_param);
            if (it == arg_bindings.end()) {
                os << "        // skipped variadic ctor: template parameter '" << ctor.variadic_from_param
                   << "' not bound for this instantiation\n";
                continue;
            }
            std::size_t arity = 0;
            try {
                arity = std::stoul(it->second);
            } catch (...) {
                os << "        // skipped variadic ctor: template parameter '" << ctor.variadic_from_param << "' value '" << it->second
                   << "' is not an integer\n";
                continue;
            }
            // Drop the trailing pack param and append N typed slots.
            if (!expanded_params.empty()) {
                expanded_params.pop_back();
            }
            for (std::size_t i = 0; i < arity; ++i) {
                BoundParam p;
                p.type = ctor.variadic_element_type;
                p.name = "dim_" + std::to_string(i);
                expanded_params.push_back(std::move(p));
            }
        }

        // A constructor taking a bool goes through apiary_nb::init under
        // nanobind, for the reason kNanobindTruthiness gives; it is the same
        // placement-new __init__ nb::init<> expands to.
        bool const adapt_ctor = b.is_nanobind() && any_needs_truthiness(expanded_params);
        if (adapt_ctor) {
            os << "        .def(\"__init__\", apiary_nb::init<" << concrete_type;
        } else {
            os << "        .def(" << b.ns << "::init<";
        }
        for (std::size_t i = 0; i < expanded_params.size(); ++i) {
            if (i != 0 || adapt_ctor) {
                os << ", ";
            }
            os << expanded_params[i].type;
        }
        os << ">()";
        emit_param_args(os, expanded_params, b, param_options(ctor, b, "__init__", true, concrete_type));
        emit_function_arg_modifiers(os, ctor, b, false, &cls);
        emit_doc_arg(os, ctor);
        os << ")\n";
    }

    // Methods (including operators / properties). For templated classes
    // the method pointers refer to the concrete instantiation, and any
    // references to the class template parameters AND any member-template
    // parameters pinned via INSTANTIATE_MEMBER are resolved here so the
    // static_cast<> in the emitted method-pointer expression compiles.
    auto methods_resolved = cls.methods;
    for (auto &m : methods_resolved) {
        TemplateArgBindings method_bindings = arg_bindings;
        for (auto const &kv : collect_member_bindings(m.directives)) {
            method_bindings[kv.first] = kv.second;
        }
        m.return_type = concrete(substitute_template_params(m.return_type, method_bindings));
        for (auto &p : m.params) {
            p.type = concrete(substitute_template_params(p.type, method_bindings));
            if (p.default_value) {
                p.default_value = concrete(substitute_template_params(*p.default_value, method_bindings));
            }
        }
    }
    for (auto const &m : methods_resolved) {
        emit_method(os, concrete_type, m, methods_resolved, b);
    }

    // Public fields. Resolve any class-template-parameter references in
    // the field type for the same reason as methods above.
    for (auto const &f : cls.fields) {
        BoundField fr = f;
        fr.type       = concrete(substitute_template_params(fr.type, arg_bindings));
        emit_field(os, concrete_type, fr, b);
    }

    // The buffer protocol, from APIARY_BUFFER_PROTOCOL_STD: the codegen
    // synthesizes the buffer-info builder from the named pure-C++ accessors,
    // so user code is free of the binding library. Under nanobind the buffer
    // is a type slot on the class_<> declaration instead
    // (emit_nanobind_buffer_slot); there is no .def_buffer.
    if (!b.is_nanobind()) {
        if (auto const *bps = v.first("buffer_protocol_std"); bps != nullptr && !bps->args.empty()) {
            auto const fields       = parse_kv_payload(bps->args.front());
            auto const data_fn      = fields.find("data");
            auto const rank_fn      = fields.find("rank");
            auto const dim_fn       = fields.find("dim");
            auto const stride_fn    = fields.find("stride");
            auto const element_type = fields.find("element_type");
            auto const end          = fields.end();
            if (data_fn == end || rank_fn == end || dim_fn == end || stride_fn == end || element_type == end) {
                os << "        // skipped buffer_protocol_std on " << concrete_type
                   << ": missing one of {data, rank, dim, stride, element_type}\n";
            } else {
                std::string const elem = substitute_template_params(element_type->second, arg_bindings);
                os << "        .def_buffer([](" << concrete_type << " &self) {\n"
                   << "            std::vector<py::ssize_t> _shape, _strides;\n"
                   << "            std::size_t const _r = self." << rank_fn->second << "();\n"
                   << "            _shape.reserve(_r); _strides.reserve(_r);\n"
                   << "            for (std::size_t _i = 0; _i < _r; ++_i) {\n"
                   << "                _shape.push_back(static_cast<py::ssize_t>(self." << dim_fn->second << "(_i)));\n"
                   << "                _strides.push_back(static_cast<py::ssize_t>(self." << stride_fn->second << "(_i) * sizeof(" << elem
                   << ")));\n"
                   << "            }\n"
                   << "            return py::buffer_info(self." << data_fn->second << "(),\n"
                   << "                                   static_cast<py::ssize_t>(sizeof(" << elem << ")),\n"
                   << "                                   py::format_descriptor<" << elem << ">::format(),\n"
                   << "                                   static_cast<py::ssize_t>(_r), std::move(_shape), std::move(_strides));\n"
                   << "        })\n";
            }
        }
    }

    // Index protocol (Plan C, scalar pass). User provides at_element /
    // set_element returning/taking a scalar at a fully-specified
    // std::vector<int64_t> index. The codegen synthesizes
    // __getitem__/__setitem__ overloads for py::int_ and py::tuple,
    // handles negative-index normalization and bounds-checking, and
    // raises py::index_error / py::type_error appropriately.
    //
    // Slice/view-returning paths and bulk buffer assign are deferred to
    // a follow-up that lands alongside RuntimeTensorView's binding.
    if (auto const *ip = v.first("index_protocol_std"); ip != nullptr && !ip->args.empty()) {
        auto const fields       = parse_kv_payload(ip->args.front());
        auto const element_type = fields.find("element_type");
        auto const rank_fn      = fields.find("rank");
        auto const dim_fn       = fields.find("dim");
        auto const at_element   = fields.find("at_element");
        auto const set_element  = fields.find("set_element");
        auto const at_view      = fields.find("at_view");   // optional
        auto const view_type    = fields.find("view_type"); // optional, required if at_view present
        // The index-expression type at_view takes: Einsums' by default, which
        // is where the protocol came from. Any type of the same shape works.
        auto const        slice_spec = fields.find("slice_spec"); // optional
        std::string const ss         = slice_spec != fields.end() ? slice_spec->second : std::string{"einsums::SliceSpec"};
        auto const end          = fields.end();
        if (element_type == end || rank_fn == end || dim_fn == end || at_element == end || set_element == end) {
            os << "        // skipped index_protocol_std on " << concrete_type
               << ": missing one of {element_type, rank, dim, at_element, set_element}\n";
        } else if (!b.is_nanobind()) {
            std::string const elem     = substitute_template_params(element_type->second, arg_bindings);
            std::string const rfn      = rank_fn->second;
            std::string const dfn      = dim_fn->second;
            std::string const at_fn    = at_element->second;
            std::string const set_fn   = set_element->second;
            bool const        has_view = at_view != end && view_type != end;
            std::string const av_fn    = has_view ? at_view->second : std::string{};
            std::string const vty      = has_view ? substitute_template_params(view_type->second, arg_bindings) : std::string{};

            // __getitem__(int) — single integer index. Returns scalar
            // when the tensor is rank-1; otherwise (when at_view is
            // available) builds a sub-view collapsing axis 0.
            os << "        .def(\"__getitem__\", [](" << concrete_type << " &self, py::ssize_t idx) -> py::object {\n"
               << "            std::size_t const _r = self." << rfn << "();\n"
               << "            if (_r == 0) throw py::index_error(\"cannot index rank-0 tensor\");\n"
               << "            std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(0));\n"
               << "            std::int64_t _i = idx < 0 ? idx + _d : idx;\n"
               << "            if (_i < 0 || _i >= _d) throw py::index_error();\n"
               << "            if (_r == 1) return py::cast(self." << at_fn << "(std::vector<std::int64_t>{_i}));\n";
            if (has_view) {
                os << "            std::vector<" << ss << "> _spec(_r);\n"
                   << "            _spec[0].kind = " << ss << "::Kind::Index; _spec[0].index = _i;\n"
                   << "            for (std::size_t _k = 1; _k < _r; ++_k) _spec[_k].kind = " << ss << "::Kind::Full;\n"
                   << "            return py::cast(self." << av_fn << "(_spec));\n";
            } else {
                os << "            throw py::type_error(\"partial indexing requires at_view; not bound\");\n";
            }
            os << "        })\n";

            // __getitem__(ellipsis) — bare `t[...]` returns a full-tensor view.
            if (has_view) {
                os << "        .def(\"__getitem__\", [](" << concrete_type << " &self, py::ellipsis) -> " << vty << " {\n"
                   << "            std::size_t const _r = self." << rfn << "();\n"
                   << "            std::vector<" << ss << "> _spec(_r);\n"
                   << "            for (std::size_t _k = 0; _k < _r; ++_k) _spec[_k].kind = " << ss << "::Kind::Full;\n"
                   << "            return self." << av_fn << "(_spec);\n"
                   << "        })\n";
            }

            // __getitem__(slice) — sub-view along axis 0, full on other axes.
            if (has_view) {
                os << "        .def(\"__getitem__\", [](" << concrete_type << " &self, py::slice key) -> " << vty << " {\n"
                   << "            std::size_t const _r = self." << rfn << "();\n"
                   << "            if (_r == 0) throw py::index_error(\"cannot index rank-0 tensor\");\n"
                   << "            py::ssize_t _start = 0, _stop = 0, _step = 0, _len = 0;\n"
                   << "            if (!key.compute(static_cast<py::ssize_t>(self." << dfn << "(0)), &_start, &_stop, &_step, &_len))\n"
                   << "                throw py::error_already_set();\n"
                   << "            std::vector<" << ss << "> _spec(_r);\n"
                   << "            _spec[0].kind = " << ss << "::Kind::Range;\n"
                   << "            _spec[0].start = _start; _spec[0].stop = _stop; _spec[0].step = _step;\n"
                   << "            for (std::size_t _k = 1; _k < _r; ++_k) _spec[_k].kind = " << ss << "::Kind::Full;\n"
                   << "            return self." << av_fn << "(_spec);\n"
                   << "        })\n";
            }

            // __getitem__(tuple) — full int → scalar; mixed/partial → view.
            os << "        .def(\"__getitem__\", [](" << concrete_type << " &self, py::tuple key) -> py::object {\n"
               << "            std::size_t const _r = self." << rfn << "();\n"
               << "            bool _all_int = true;\n"
               << "            for (auto const &_it : key) {\n"
               << "                if (!py::isinstance<py::int_>(_it)) { _all_int = false; break; }\n"
               << "            }\n"
               << "            if (_all_int && key.size() == _r) {\n"
               << "                std::vector<std::int64_t> _idx; _idx.reserve(_r);\n"
               << "                for (std::size_t _k = 0; _k < _r; ++_k) {\n"
               << "                    std::int64_t _v = py::cast<std::int64_t>(key[_k]);\n"
               << "                    std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(_k));\n"
               << "                    if (_v < 0) _v += _d;\n"
               << "                    if (_v < 0 || _v >= _d) throw py::index_error();\n"
               << "                    _idx.push_back(_v);\n"
               << "                }\n"
               << "                return py::cast(self." << at_fn << "(_idx));\n"
               << "            }\n";
            if (has_view) {
                // Mixed tuple: build SliceSpec vec, expand ellipsis, pad with Full.
                os << "            std::vector<" << ss << "> _spec; _spec.reserve(_r);\n"
                   << "            std::size_t _consumed = 0;\n"
                   << "            for (std::size_t _k = 0; _k < key.size(); ++_k) {\n"
                   << "                py::handle _it = key[_k];\n"
                   << "                if (py::isinstance<py::ellipsis>(_it)) {\n"
                   << "                    std::size_t _remaining_keys = key.size() - _k - 1;\n"
                   << "                    while (_spec.size() + _remaining_keys < _r) {\n"
                   << "                        " << ss << " _f; _f.kind = " << ss << "::Kind::Full; _spec.push_back(_f);\n"
                   << "                    }\n"
                   << "                } else if (py::isinstance<py::int_>(_it)) {\n"
                   << "                    std::int64_t _v = py::cast<std::int64_t>(_it);\n"
                   << "                    std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(_spec.size()));\n"
                   << "                    if (_v < 0) _v += _d;\n"
                   << "                    if (_v < 0 || _v >= _d) throw py::index_error();\n"
                   << "                    " << ss << " _s; _s.kind = " << ss << "::Kind::Index; _s.index = _v; "
                      "_spec.push_back(_s);\n"
                   << "                } else if (py::isinstance<py::slice>(_it)) {\n"
                   << "                    py::slice _sl = py::cast<py::slice>(_it);\n"
                   << "                    py::ssize_t _start, _stop, _step, _len;\n"
                   << "                    if (!_sl.compute(static_cast<py::ssize_t>(self." << dfn << "(_spec.size())),\n"
                   << "                                     &_start, &_stop, &_step, &_len))\n"
                   << "                        throw py::error_already_set();\n"
                   << "                    " << ss << " _s; _s.kind = " << ss << "::Kind::Range;\n"
                   << "                    _s.start = _start; _s.stop = _stop; _s.step = _step; _spec.push_back(_s);\n"
                   << "                } else {\n"
                   << "                    throw py::type_error(\"unsupported index element\");\n"
                   << "                }\n"
                   << "                ++_consumed;\n"
                   << "            }\n"
                   << "            (void)_consumed;\n"
                   << "            while (_spec.size() < _r) { " << ss << " _f; _f.kind = " << ss << "::Kind::Full; "
                      "_spec.push_back(_f); }\n"
                   << "            return py::cast(self." << av_fn << "(_spec));\n";
            } else {
                os << "            throw py::type_error(\"partial/slice indexing requires at_view; not bound\");\n";
            }
            os << "        })\n";

            // __setitem__(int, T) — write scalar to rank-1 element only
            // (broadcast-set across a sub-view is deferred).
            os << "        .def(\"__setitem__\", [](" << concrete_type << " &self, py::ssize_t idx, " << elem << " value) {\n"
               << "            std::size_t const _r = self." << rfn << "();\n"
               << "            if (_r != 1) throw py::type_error(\"int-only assignment supported on rank-1 tensors here; "
               << "broadcast-set across a sub-view is not yet bound\");\n"
               << "            std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(0));\n"
               << "            std::int64_t _i = idx < 0 ? idx + _d : idx;\n"
               << "            if (_i < 0 || _i >= _d) throw py::index_error();\n"
               << "            self." << set_fn << "(std::vector<std::int64_t>{_i}, value);\n"
               << "        })\n";

            // __setitem__(tuple, T) — write scalar at full integer index;
            // partial / slice writes are deferred.
            os << "        .def(\"__setitem__\", [](" << concrete_type << " &self, py::tuple key, " << elem << " value) {\n"
               << "            std::size_t const _r = self." << rfn << "();\n"
               << "            if (key.size() != _r) throw py::type_error(\"partial assignment not yet bound\");\n"
               << "            std::vector<std::int64_t> _idx; _idx.reserve(_r);\n"
               << "            for (std::size_t _i = 0; _i < _r; ++_i) {\n"
               << "                if (!py::isinstance<py::int_>(key[_i]))\n"
               << "                    throw py::type_error(\"slice/ellipsis assignment not yet bound\");\n"
               << "                std::int64_t _v = py::cast<std::int64_t>(key[_i]);\n"
               << "                std::int64_t _d = static_cast<std::int64_t>(self." << dfn << "(_i));\n"
               << "                if (_v < 0) _v += _d;\n"
               << "                if (_v < 0 || _v >= _d) throw py::index_error();\n"
               << "                _idx.push_back(_v);\n"
               << "            }\n"
               << "            self." << set_fn << "(_idx, value);\n"
               << "        })\n";
        } else {
            bool const has_view = at_view != end && view_type != end;
            emit_index_protocol_nanobind(os, concrete_type, substitute_template_params(element_type->second, arg_bindings), rank_fn->second,
                                         dim_fn->second, at_element->second, set_element->second,
                                         has_view ? at_view->second : std::string{},
                                         has_view ? substitute_template_params(view_type->second, arg_bindings) : std::string{}, ss);
        }
    }

    // __repr__ from the class's C++ text form (see kReprHelpers).
    if (v.has("repr")) {
        os << "        .def(\"__repr__\", [](" << concrete_type << " const &self) { return apiary_repr::of(self); })\n";
    } else if (auto const *r = v.first("repr_from"); r != nullptr && !r->args.empty()) {
        std::string const &fn = r->args.front();
        os << "        .def(\"__repr__\", [](" << concrete_type << " const &self) { return ";
        if (fn.find("::") != std::string::npos) {
            os << "std::string(" << fn << "(self));";
        } else {
            os << "apiary_repr::from([](auto const &s) -> decltype(s." << fn << "()) { return s." << fn << "(); }, "
               << "[](auto const &s) -> decltype(" << fn << "(s)) { return " << fn << "(s); }, self);";
        }
        os << " })\n";
    }

    // Pickling (APIARY_PICKLE) and copying (APIARY_COPY), of this class only
    // (see emit_object_helpers).
    std::string const ns = b.ns;
    if (cls.pickle) {
        BoundPickle const &p     = *cls.pickle;
        std::string const  state = concrete(substitute_template_params(p.state_type, arg_bindings));
        std::string const  self  = "apiary_object::exact<" + concrete_type +
                                   ">(self, \"__getstate__\", \"pickled\", \"__getstate__ and __setstate__\", \"APIARY_PICKLE\")";
        std::string const  get   = p.to_state_is_member ? self + "." + p.to_state + "()" : p.to_state + "(" + self + ")";
        std::string const  make  = (p.from_state_is_member ? concrete_type + "::" + p.from_state : p.from_state) + "(state)";
        if (b.is_nanobind()) {
            os << "        .def(\"__getstate__\", [](nb::handle self) { return " << get << "; })\n"
               << "        .def(\"__setstate__\", [](" << concrete_type << " &self, " << state << " const &state) { new (&self) "
               << concrete_type << "(" << make << "); })\n";
        } else {
            os << "        .def(py::pickle([](py::handle self) { return " << get << "; },\n"
               << "                        [](" << state << " const &state) { return " << concrete_type << "(" << make << "); }))\n";
        }
    }
    if (v.has("copy")) {
        auto copy = [&](char const *method) {
            return concrete_type + "(apiary_object::exact<" + concrete_type + ">(self, \"" + method +
                   "\", \"copied\", \"__copy__ and __deepcopy__\", \"APIARY_COPY\"))";
        };
        os << "        .def(\"__copy__\", [](" << ns << "::handle self) { return " << copy("__copy__") << "; })\n"
           << "        .def(\"__deepcopy__\", [](" << ns << "::handle self, " << ns << "::dict const &) { return " << copy("__deepcopy__")
           << "; }, " << ns << "::arg(\"memo\"))\n";
    }

    // Iterator protocol (Plan C). User provides STL-style begin()/end()
    // member functions; codegen emits __iter__ via py::make_iterator with
    // a keep_alive policy so the iterator can outlive the
    // method call but not the parent. Backend-specific bits stay inside
    // the codegen lambda; user code is pure C++.
    if (auto const *it = v.first("iterator_std"); it != nullptr && !it->args.empty()) {
        auto const fields = parse_kv_payload(it->args.front());
        auto const beg    = fields.find("begin");
        auto const ed     = fields.find("end");
        auto const end_it = fields.end();
        if (beg == end_it || ed == end_it) {
            os << "        // skipped iterator_std on " << concrete_type << ": missing one of {begin, end}\n";
        } else if (!b.is_nanobind()) {
            os << "        .def(\"__iter__\", [](" << concrete_type << " &self) {\n"
               << "            return py::make_iterator(self." << beg->second << "(), self." << ed->second << "());\n"
               << "        }, py::keep_alive<0, 1>())\n";
        } else {
            // nb::make_iterator registers its iterator type on first use, so it
            // takes the scope and name to register it under: here the bound
            // class, making it ``<Class>.iterator`` in Python.
            os << "        .def(\"__iter__\", [](" << concrete_type << " &self) {\n"
               << "            return nb::make_iterator(nb::type<" << concrete_type << ">(), \"iterator\", self." << beg->second
               << "(), self." << ed->second << "());\n"
               << "        }, nb::keep_alive<0, 1>())\n";
        }
    }

    os << "        ;\n\n";

    // <ns>::implicitly_convertible<Source, Class>() — emitted after the
    // class_<> chain since it's a free call against the bound type.
    // Nanobind has the same API name.
    for (auto const *d : v.all("implicit_from")) {
        if (!d->args.empty()) {
            os << "    " << b.ns << "::implicitly_convertible<" << d->args.front() << ", " << concrete_type << ">();\n\n";
        }
    }
    if (block || trampoline) {
        os << "    }\n\n";
    }
}

// Bind a class as a Python exception type. Both libraries create a new
// Python exception class deriving from Exception and register a translator
// that raises it, with the C++ what() as the message, whenever the C++ type
// escapes a bound call. pybind11 spells that register_exception<T>(); in
// nanobind, constructing nb::exception<T> does both.
void emit_exception(llvm::raw_string_ostream &os, BoundClass const &cls, Backend const &b, std::string const &mod_var) {
    std::string const py = py_name_for(cls);
    if (b.is_nanobind()) {
        os << "    " << b.ns << "::exception<" << cls.qualified_name << ">(" << mod_var << ", \"" << py << "\");\n";
        return;
    }
    os << "    " << b.ns << "::register_exception<" << cls.qualified_name << ">(" << mod_var << ", \"" << py << "\");\n";
}

void emit_class(llvm::raw_string_ostream &os, BoundClass const &cls, std::unordered_set<std::string> const &bound_class_names,
                Backend const &b, std::string const &mod_var, int depth) {
    if (is_hidden(cls) || cls.is_external) {
        // External annotated classes are recorded only for cross-module
        // name resolution in the .pyi emitter. Their bindings live in
        // their owning module's TU; emitting them here would cause
        // duplicate-symbol registration at import time.
        return;
    }

    // Exception classes take a totally different code path —
    // register_exception<>, no class_<> declaration.
    if (DirectiveView(cls.directives).has("exception")) {
        emit_exception(os, cls, b, mod_var);
        return;
    }

    if (cls.is_template) {
        if (cls.instantiations.empty()) {
            os << "    // skipped: templated class " << cls.qualified_name << " has no @instantiate / @instantiate_as directive\n";
            diag::report("skipped-entity", cls.location,
                         "templated class '" + cls.qualified_name +
                             "' is annotated but has no @instantiate / @instantiate_as directive, so nothing is bound for it.");
            return;
        }
        for (auto const &inst : cls.instantiations) {
            std::string const concrete = cls.qualified_name + "<" + inst.type_args + ">";
            // Map template parameter NAME ("rank") -> instantiation value
            // ("2") for this instantiation. Used by VARIADIC_FROM expansion.
            TemplateArgBindings            bindings;
            std::vector<std::string> const split = split_instantiation_args(inst.type_args);
            for (std::size_t i = 0; i < cls.template_param_names.size() && i < split.size(); ++i) {
                bindings[cls.template_param_names[i]] = split[i];
            }
            emit_class_body(os, cls, concrete, inst.py_name, bound_class_names, bindings, b, mod_var, depth);
        }
        return;
    }

    emit_class_body(os, cls, cls.qualified_name, py_name_for(cls), bound_class_names, {}, b, mod_var, depth);
}

void emit_enum(llvm::raw_string_ostream &os, BoundEnum const &e, Backend const &b, std::string const &mod_var) {
    if (is_hidden(e)) {
        return;
    }
    std::string const py = py_name_for(e);
    // An enum is a Python enum.Enum under both backends, so code written
    // against one runs under the other and one stub describes both: nanobind
    // makes one by default, and pybind11's native_enum (3.0 and later) makes
    // one where its older enum_ made a class of its own.
    // APIARY_FLAG makes it an enum.Flag instead, under both.
    bool const flag = has_directive(e, "flag");
    // Under nanobind a flag enum's class lists only its single bits, as
    // Python's own enum.Flag does (apiary_nb::canonical_flag_members).
    bool const canonical = flag && b.is_nanobind();
    if (b.is_nanobind()) {
        os << "    " << (canonical ? "apiary_nb::canonical_flag_members(" : "") << b.ns << "::enum_<" << e.qualified_name << ">(" << mod_var
           << ", \"" << py << "\"";
        if (flag) {
            os << ", " << b.ns << "::is_flag()";
        }
    } else {
        os << "    " << b.ns << "::native_enum<" << e.qualified_name << ">(" << mod_var << ", \"" << py << "\", \""
           << (flag ? "enum.Flag" : "enum.Enum") << "\"";
    }
    emit_doc_arg(os, e);
    os << ")\n";
    for (auto const &v : e.enumerators) {
        os << "        .value(\"" << (v.py_name.empty() ? v.name : v.py_name) << "\", " << e.qualified_name << "::" << v.name;
        if (std::string const py_doc = python_docstring(v.doc); !py_doc.empty()) {
            os << ", " << as_cpp_doc(py_doc);
        }
        os << ")\n";
    }
    if (!e.is_scoped) {
        os << "        .export_values()\n";
    }
    if (!b.is_nanobind()) {
        os << "        .finalize()\n";
    }
    os << "        " << (canonical ? ")" : "") << ";\n\n";
}

// Walk the class tree and collect every "Class<args>" form requested by an
// @instantiate or @instantiate_as directive. The emitter writes a single
// ``template class Class<args>;`` per unique entry at TU scope so the
// linker has a definition to bind against.
// NOLINTNEXTLINE(misc-no-recursion)
void collect_explicit_instantiations(BoundClass const &cls, std::vector<std::string> &out) {
    if (cls.is_external) {
        return; // owning module already emitted the explicit instantiation
    }
    if (cls.is_template) {
        for (auto const &inst : cls.instantiations) {
            std::string entry = cls.qualified_name + "<" + inst.type_args + ">";
            if (std::find(out.begin(), out.end(), entry) == out.end()) {
                out.push_back(std::move(entry));
            }
        }
    }
    for (auto const &n : cls.nested_classes) {
        collect_explicit_instantiations(n, out);
    }
}

// Build the resolved C++ argument signature ("(arg0_t, arg1_t, ...)") for a
// single instantiation of a templated free function. The dispatcher path
// uses this to detect overload groups whose only difference is return type.
std::string resolved_arg_signature(BoundFunction const &f, BoundInstantiation const &inst) {
    TemplateArgBindings            bindings;
    std::vector<std::string> const split = split_instantiation_args(inst.type_args);
    for (std::size_t i = 0; i < f.template_param_names.size() && i < split.size(); ++i) {
        bindings[f.template_param_names[i]] = split[i];
    }
    std::string sig = "(";
    for (std::size_t i = 0; i < f.params.size(); ++i) {
        if (i != 0) {
            sig += ',';
        }
        sig += substitute_template_params(f.params[i].type, bindings);
    }
    sig += ')';
    return sig;
}

// Emit a single overload of a templated free function via static_cast<>.
void emit_function_overload(llvm::raw_string_ostream &os, BoundFunction const &f, BoundInstantiation const &inst, Backend const &b,
                            std::string const &mod_var, std::string const *chain_var = nullptr) {
    TemplateArgBindings            bindings;
    std::vector<std::string> const split = split_instantiation_args(inst.type_args);
    for (std::size_t i = 0; i < f.template_param_names.size() && i < split.size(); ++i) {
        bindings[f.template_param_names[i]] = split[i];
    }
    std::string const ret_resolved = substitute_template_params(f.return_type, bindings);

    // Expand a parameter pack against the instantiation's arity FIRST. `Ts...`
    // re-emitted verbatim becomes `double...`, which a C++ cast reads as
    // varargs - it names no function and the TU does not compile.
    std::vector<ExpandedParam> declared;
    declared.reserve(f.params.size());
    for (std::size_t i = 0; i < f.params.size(); ++i) {
        declared.push_back({f.params[i].type, param_name_or_slot(f.params[i], i)});
    }
    std::vector<ExpandedParam> const expanded = expand_parameter_pack(declared, f.template_param_names, split);

    std::vector<std::string> resolved_types;
    resolved_types.reserve(expanded.size());
    for (auto const &p : expanded) {
        resolved_types.push_back(substitute_template_params(p.type, bindings));
    }
    check_pack_in_cast(f, resolved_types);

    bool const  per_element = needs_per_element_policy(f, ret_resolved, f.return_type_canonical, false, b);
    std::string callable;
    if (per_element) {
        callable = per_element_policy_lambda({}, resolved_types,
                                             forwarding_call(f.qualified_name + "<" + inst.type_args + ">", resolved_types),
                                             rvp_directive(f), b);
    } else {
        callable = "static_cast<" + ret_resolved + " (*)(";
        for (std::size_t i = 0; i < resolved_types.size(); ++i) {
            callable += (i != 0 ? ", " : "") + resolved_types[i];
        }
        callable += ")>(&" + f.qualified_name + "<" + inst.type_args + ">)";
    }
    if (chain_var != nullptr) {
        // One link of an overload chain built by hand, as m.def builds it, but held in a variable
        // instead of the module attribute.
        os << "        " << *chain_var << " = py::cpp_function(" << callable << ", py::name(\"" << inst.py_name << "\"), py::scope("
           << mod_var << "), py::sibling(" << *chain_var << ")";
    } else {
        os << "    " << mod_var << ".def(\"" << inst.py_name << "\", " << adapted(callable, any_needs_truthiness(resolved_types), b);
    }

    // Substitute template parameters in default values too, e.g. a default
    // ``typename AType::ValueType{0}`` becomes ``float{0}`` for a float
    // instantiation. The binding TU has the resolved types in scope, not
    // the function-template parameter names.
    std::vector<BoundParam> resolved_params;
    resolved_params.reserve(expanded.size());
    for (std::size_t i = 0; i < expanded.size(); ++i) {
        BoundParam p;
        p.name = expanded[i].name;
        p.type = resolved_types[i];
        // Defaults belong to declared parameters; an expanded pack element has
        // none, and f.params no longer lines up index-for-index once one
        // parameter has become several.
        if (i < f.params.size() && expanded.size() == f.params.size() && f.params[i].default_value) {
            p.default_value = substitute_template_params(*f.params[i].default_value, bindings);
        }
        resolved_params.push_back(std::move(p));
    }
    emit_param_args(os, resolved_params, b, param_options(f, b, inst.py_name, false, inst.type_args));
    emit_function_arg_modifiers(os, f, b, per_element);
    emit_doc_arg(os, f);
    os << ");\n";
}

// Whether a resolved parameter type may name a bound class, which is what a single-entry dispatcher
// keys on: anything but a fundamental type, a fixed-width alias, or a std:: or binding-library type.
// A guess that is wrong costs nothing but speed: a type pybind11 has not registered has no type
// object, and its row is left to the ordered search.
bool names_bound_class(std::string const &type) {
    llvm::StringRef r       = llvm::StringRef(type).trim();
    bool            changed = true;
    while (changed) {
        changed = false;
        for (llvm::StringRef suffix : {"&", "*", "const"}) {
            if (r.consume_back(suffix)) {
                r       = r.rtrim();
                changed = true;
            }
        }
        if (r.consume_front("const ")) {
            r       = r.ltrim();
            changed = true;
        }
    }
    r.consume_front("::");
    // A dependent member type (`typename Tensor<float>::ValueType`) is how a scalar tied to an
    // operand's element type is spelled; it is almost never a bound class.
    if (r.empty() || r.starts_with("typename ") || r.starts_with("std::") || r.starts_with("py::") || r.starts_with("pybind11::") ||
        r.ends_with("_t")) {
        return false;
    }
    static constexpr llvm::StringRef kFundamental[] = {"bool",  "char",   "signed",  "unsigned", "short",    "int",      "long",
                                                       "float", "double", "wchar_t", "char8_t",  "char16_t", "char32_t", "void"};
    llvm::StringRef const            first          = r.split(' ').first;
    for (llvm::StringRef const f : kFundamental) {
        if (first == f) {
            return false;
        }
    }
    return true;
}

/// One instantiation as the single-entry dispatcher calls it.
struct ResolvedCall {
    std::string              return_type;
    std::vector<std::string> types;
    std::vector<std::string> defaults; ///< Resolved default expression per parameter, or empty.
    std::string              callable; ///< A function-pointer expression for this instantiation.
};

/// @brief The resolved signature of @p inst, or nothing when it is not one the dispatcher can call.
std::optional<ResolvedCall> resolve_call(BoundFunction const &f, BoundInstantiation const &inst) {
    TemplateArgBindings            bindings;
    std::vector<std::string> const split = split_instantiation_args(inst.type_args);
    for (std::size_t i = 0; i < f.template_param_names.size() && i < split.size(); ++i) {
        bindings[f.template_param_names[i]] = split[i];
    }
    std::vector<ExpandedParam> declared;
    declared.reserve(f.params.size());
    for (std::size_t i = 0; i < f.params.size(); ++i) {
        declared.push_back({f.params[i].type, param_name_or_slot(f.params[i], i)});
    }
    std::vector<ExpandedParam> const expanded = expand_parameter_pack(declared, f.template_param_names, split);
    if (expanded.size() != f.params.size()) {
        return std::nullopt; // a parameter pack: the names no longer line up with the declaration
    }
    ResolvedCall call;
    call.return_type = substitute_template_params(f.return_type, bindings);
    for (std::size_t i = 0; i < expanded.size(); ++i) {
        call.types.push_back(substitute_template_params(expanded[i].type, bindings));
        call.defaults.push_back(f.params[i].default_value ? substitute_template_params(*f.params[i].default_value, bindings)
                                                          : std::string{});
    }
    call.callable = "static_cast<" + call.return_type + " (*)(";
    for (std::size_t i = 0; i < call.types.size(); ++i) {
        call.callable += (i != 0 ? ", " : "") + call.types[i];
    }
    call.callable += ")>(&" + f.qualified_name + "<" + inst.type_args + ">)";
    return call;
}

/**
 * @brief Bind an overload set as one entry that picks its instantiation by exact argument type.
 *
 * pybind11 resolves an overloaded name by trying the overloads in order, and each rejected one costs
 * a failed conversion and a probe for a module-local type registered by another extension, about
 * 0.3 us. A name with one instantiation per dtype and per owning or view operand paid that for every
 * instantiation ahead of the match. This emits the overloads under a private name, exactly as before,
 * and the public name as a dispatcher: it reads the exact types of the class-typed parameters whose
 * types differ between instantiations, finds the instantiation they name in a table built on the
 * first call, converts each argument once to its known type, and calls it. Anything else - another
 * type, a subclass, a foreign extension's class, a conversion that does not take, an unknown keyword -
 * goes to the private overload set, so conversions and error messages are exactly what they were.
 *
 * @return False, having emitted nothing, when the set is not one the dispatcher can take: a
 *         parameter pack, a return by pointer or reference, a call modifier (return policy,
 *         keep-alive, released GIL, deprecation warning), or instantiations its class-typed parameters cannot tell apart.
 */
bool emit_fast_dispatch(llvm::raw_string_ostream &os, BoundFunction const &f, std::vector<BoundInstantiation const *> const &group,
                        Backend const &b, std::string const &mod_var, std::set<std::string> const &shared_names) {
    if (b.is_nanobind() || group.size() < 4 || f.deprecated || has_directive(f, "no_fast_dispatch") || has_directive(f, "release_gil") ||
        has_directive(f, "keep_alive") || has_directive(f, "rvp") ||
        shared_names.count(submodule_path_for(f) + "/" + group.front()->py_name) != 0) {
        return false;
    }
    std::vector<ResolvedCall> calls;
    for (auto const *inst : group) {
        auto call = resolve_call(f, *inst);
        if (!call || call->types.size() != f.params.size()) {
            return false;
        }
        llvm::StringRef ret = llvm::StringRef(call->return_type).trim();
        if (ret.ends_with("&") || ret.ends_with("*") || needs_per_element_policy(f, call->return_type, f.return_type_canonical, false, b)) {
            return false;
        }
        calls.push_back(std::move(*call));
    }
    std::size_t const        count = f.params.size();
    std::vector<std::size_t> keys;
    for (std::size_t j = 0; j < count; ++j) {
        bool differs = false;
        bool classes = true;
        for (auto const &call : calls) {
            differs = differs || call.types[j] != calls.front().types[j];
            classes = classes && names_bound_class(call.types[j]);
        }
        if (differs && classes) {
            keys.push_back(j);
        }
    }
    if (keys.empty()) {
        return false;
    }
    for (std::size_t x = 0; x < calls.size(); ++x) {
        for (std::size_t y = x + 1; y < calls.size(); ++y) {
            bool same = true;
            for (std::size_t const j : keys) {
                same = same && calls[x].types[j] == calls[y].types[j];
            }
            if (same) {
                return false; // two instantiations the class-typed parameters cannot tell apart
            }
        }
    }

    std::string const name  = group.front()->py_name;
    std::size_t const rows  = calls.size();
    std::size_t const nkeys = keys.size();
    os << "    // " << name << ": one entry keyed on the exact types of its class-typed arguments, falling back to the ordered\n"
       << "    // overload set, which keeps the public name, so its errors and docstring are the ones it always had.\n";
    os << "    {\n";
    os << "        py::object apiary_fallback = py::none();\n";
    std::string const chain = "apiary_fallback";
    for (auto const *inst : group) {
        emit_function_overload(os, f, *inst, b, mod_var, &chain);
    }
    os << "        std::string const apiary_doc = py::str(apiary_fallback.attr(\"__doc__\"));\n";
    os << "        py::options       apiary_options;\n";
    os << "        apiary_options.disable_function_signatures();\n";
    os << "        " << mod_var << ".attr(\"" << name << "\") = py::cpp_function(\n";
    os << "            [apiary_fallback](py::args args, py::kwargs kwargs) -> py::object {\n";
    os << "                static char const *const names[] = {";
    for (std::size_t j = 0; j < count; ++j) {
        os << (j != 0 ? ", " : "") << "\"" << param_name_or_slot(f.params[j], j) << "\"";
    }
    os << "};\n";
    os << "                std::size_t const positional = static_cast<std::size_t>(PyTuple_GET_SIZE(args.ptr()));\n";
    os << "                if (positional <= " << count << " && apiary_fast::keywords_fit(kwargs, names, " << count << ", positional)) {\n";
    os << "                    static apiary_fast::table<" << rows << ", " << nkeys << "> const table{{";
    bool first = true;
    for (auto const &call : calls) {
        for (std::size_t const j : keys) {
            os << (first ? "" : ", ") << "apiary_fast::type_of<" << call.types[j] << ">()";
            first = false;
        }
    }
    os << "}};\n";
    os << "                    PyObject *const keys[] = {";
    for (std::size_t k = 0; k < nkeys; ++k) {
        os << (k != 0 ? ", " : "") << "apiary_fast::find(args, kwargs, " << keys[k] << ", names[" << keys[k] << "])";
    }
    os << "};\n";
    os << "                    {\n";
    os << "                        try {\n";
    for (std::size_t i = 0; i < rows; ++i) {
        auto const &call = calls[i];
        os << "                            if (table.matches(" << i << ", keys)) {\n";
        os << "                                bool const convert = !table.strict[" << i << "];\n";
        for (std::size_t j = 0; j < count; ++j) {
            os << "                                apiary_fast::arg<" << call.types[j] << "> a" << j << ";\n";
            if (call.defaults[j].empty()) {
                os << "                                a" << j << ".load(apiary_fast::find(args, kwargs, " << j << ", names[" << j
                   << "]), convert);\n";
            } else {
                os << "                                a" << j << ".load_or(apiary_fast::find(args, kwargs, " << j << ", names[" << j
                   << "]), convert, [] { return py::cast(" << call.defaults[j] << "); });\n";
            }
        }
        os << "                                auto const fn = " << call.callable << ";\n";
        std::string args_list;
        for (std::size_t j = 0; j < count; ++j) {
            args_list += (j != 0 ? ", " : "") + std::string("a") + std::to_string(j) + ".get()";
        }
        if (llvm::StringRef(call.return_type).trim() == "void") {
            os << "                                fn(" << args_list << ");\n";
            os << "                                return py::none();\n";
        } else {
            os << "                                return py::cast(fn(" << args_list << "));\n";
        }
        os << "                            }\n";
    }
    os << "                        } catch (apiary_fast::miss const &) {\n";
    os << "                        }\n";
    os << "                    }\n";
    os << "                }\n";
    os << "                return apiary_fallback(*args, **kwargs);\n";
    os << "            },\n";
    os << "            py::name(\"" << name << "\"), py::scope(" << mod_var << "), py::doc(apiary_doc.c_str()));\n";
    os << "    }\n";
    return true;
}

// Emit a Python-level dispatcher for a sub-group of instantiations that
// differ only in their leading bool template parameters (declared via
// APIARY_TEMPLATE_KWARGS). The lambda takes the function's normal
// runtime args plus one bool kwarg per declared template-kwarg name, and
// branches into the matching ``f<TA, TB, ...>`` call. All members of
// ``group`` must share the same non-bool template-arg tail, so their
// resolved C++ parameter types are identical and the lambda commits to a
// single concrete signature.
void emit_template_kwargs_dispatcher(llvm::raw_string_ostream &os, BoundFunction const &f,
                                     std::vector<BoundInstantiation const *> const &group, Backend const &b, std::string const &mod_var) {
    BoundInstantiation const      &first = *group.front();
    TemplateArgBindings            bindings;
    std::vector<std::string> const split = split_instantiation_args(first.type_args);
    for (std::size_t i = 0; i < f.template_param_names.size() && i < split.size(); ++i) {
        bindings[f.template_param_names[i]] = split[i];
    }
    std::size_t const n            = f.template_kwargs.size();
    std::string const ret_resolved = substitute_template_params(f.return_type, bindings);
    bool const        is_void      = ret_resolved == "void";
    // The switches are bools by construction, so under nanobind the lambda is
    // always adapted (see kNanobindTruthiness).
    bool const adapt = b.is_nanobind();

    os << "    " << mod_var << ".def(\n";
    os << "        \"" << first.py_name << "\",\n";
    os << "        " << (adapt ? "apiary_nb::adapt(" : "") << "[]("; // dispatcher lambda
    for (std::size_t i = 0; i < f.params.size(); ++i) {
        if (i != 0) {
            os << ", ";
        }
        os << substitute_template_params(f.params[i].type, bindings) << " "
           << (f.params[i].name.empty() ? std::string{"arg"} : f.params[i].name);
    }
    if (!f.params.empty()) {
        os << ", ";
    }
    for (std::size_t k = 0; k < n; ++k) {
        if (k != 0) {
            os << ", ";
        }
        os << "bool " << f.template_kwargs[k];
    }
    if (is_void) {
        os << ") -> void {\n";
    } else {
        os << ") -> " << ret_resolved << " {\n";
    }

    auto emit_call = [&](BoundInstantiation const *inst, std::string const &indent) {
        os << indent;
        if (!is_void) {
            os << "return ";
        }
        os << f.qualified_name << "<" << inst->type_args << ">(";
        for (std::size_t i = 0; i < f.params.size(); ++i) {
            if (i != 0) {
                os << ", ";
            }
            os << (f.params[i].name.empty() ? std::string{"arg"} : f.params[i].name);
        }
        os << ");\n";
        if (is_void) {
            os << indent << "return;\n";
        }
    };

    // Iterate group in insertion order = lexicographic order of the bool
    // mask (visitor expansion guarantees this).
    for (std::size_t mask = 0; mask < group.size(); ++mask) {
        os << "            if (";
        for (std::size_t k = 0; k < n; ++k) {
            if (k != 0) {
                os << " && ";
            }
            bool const v = ((mask >> (n - 1 - k)) & 1U) != 0U;
            if (!v) {
                os << "!";
            }
            os << f.template_kwargs[k];
        }
        os << ") {\n";
        emit_call(group[mask], "                ");
        os << "            }\n";
    }
    os << "            throw " << b.ns << "::value_error(\"unreachable: invalid bool combination\");\n";
    os << "        }" << (adapt ? ")" : "");

    // Resolve default-value template params to concrete types so the
    // emitted py::arg("x") = ... compiles in the binding TU. Mirrors the
    // logic in emit_function_overload.
    std::vector<BoundParam> resolved_params = f.params;
    for (auto &p : resolved_params) {
        if (p.default_value) {
            p.default_value = substitute_template_params(*p.default_value, bindings);
        }
    }
    emit_param_args(os, resolved_params, b, param_options(f, b, py_name_for(f), false));
    // kw_only() applies to every arg that follows, so emit once.
    os << ", " << b.ns << "::kw_only()";
    for (std::size_t k = 0; k < n; ++k) {
        // `.none()` under nanobind for the reason emit_param_args gives a bool.
        os << ", " << b.ns << "::arg(\"" << f.template_kwargs[k] << "\")" << (adapt ? ".none()" : "") << " = "
           << (f.template_kwarg_defaults[k] ? "true" : "false");
    }
    emit_function_arg_modifiers(os, f, b);
    emit_doc_arg(os, f);
    os << ");\n";
}

// Emit a Python-level dispatcher for an overload group whose members share
// an argument signature and differ only by return type. The first
// instantiation in the group provides the default dtype.
void emit_dtype_dispatcher(llvm::raw_string_ostream &os, BoundFunction const &f, std::vector<BoundInstantiation const *> const &group,
                           Backend const &b, std::string const &mod_var) {
    BoundInstantiation const &first = *group.front();
    std::vector<std::string>  dtype_values;
    dtype_values.reserve(group.size());
    for (auto const *inst : group) {
        dtype_values.push_back(split_instantiation_args(inst->type_args).front());
    }
    std::string const default_dtype = pick_default_dtype(dtype_values);

    // Use first instantiation's resolved param types — they're all
    // identical across the group by construction.
    TemplateArgBindings            b0;
    std::vector<std::string> const s0 = split_instantiation_args(first.type_args);
    for (std::size_t k = 0; k < f.template_param_names.size() && k < s0.size(); ++k) {
        b0[f.template_param_names[k]] = s0[k];
    }
    std::vector<std::string> param_types;
    param_types.reserve(f.params.size());
    for (auto const &p : f.params) {
        param_types.push_back(substitute_template_params(p.type, b0));
    }
    bool const adapt = b.is_nanobind() && any_needs_truthiness(param_types);

    os << "    " << mod_var << ".def(\n";
    os << "        \"" << first.py_name << "\",\n";
    os << "        " << (adapt ? "apiary_nb::adapt(" : "") << "[]("; // dispatcher lambda
    for (std::size_t i = 0; i < f.params.size(); ++i) {
        if (i != 0) {
            os << ", ";
        }
        os << param_types[i] << " " << (f.params[i].name.empty() ? std::string{"arg"} : f.params[i].name);
    }
    if (!f.params.empty()) {
        os << ", ";
    }
    os << "std::string const &dtype) -> " << b.ns << "::object {\n";

    for (auto const *inst_ptr : group) {
        std::string const              first_arg = split_instantiation_args(inst_ptr->type_args).front();
        std::vector<std::string> const aliases   = dtype_aliases_for(first_arg);
        os << "            if (";
        for (std::size_t i = 0; i < aliases.size(); ++i) {
            if (i != 0) {
                os << " || ";
            }
            os << "dtype == \"" << aliases[i] << "\"";
        }
        os << ") {\n";
        os << "                return " << b.ns << "::cast(" << f.qualified_name << "<" << inst_ptr->type_args << ">(";
        for (std::size_t i = 0; i < f.params.size(); ++i) {
            if (i != 0) {
                os << ", ";
            }
            os << (f.params[i].name.empty() ? std::string{"arg"} : f.params[i].name);
        }
        os << "));\n";
        os << "            }\n";
    }
    os << "            " << throw_value_error_concat(b, "unsupported dtype: ", "dtype") << "\n";
    os << "        }" << (adapt ? ")" : "");
    emit_param_args(os, f.params, b, param_options(f, b, py_name_for(f), false));
    os << ", " << b.ns << "::arg(\"dtype\") = \"" << default_dtype << "\"";
    emit_function_arg_modifiers(os, f, b);
    emit_doc_arg(os, f);
    os << ");\n";
}

/**
 * @brief The Python names, as ``<submodule path>/<name>``, that more than one bound function defines.
 *
 * pybind11 chains a definition onto whatever already sits at its name, so a name two C++ functions
 * share is one overload set built across both. A single-entry dispatcher replaces the attribute, and
 * a later definition would chain behind it, never to be reached; such a name keeps the ordered search.
 */
std::set<std::string> shared_python_names(Module const &module_) {
    std::map<std::string, std::size_t> owners;
    for (auto const &f : module_.functions) {
        std::set<std::string> mine;
        for (auto const &ov : f.python_overloads) {
            mine.insert(submodule_path_for(f) + "/" + (ov.kind == PythonOverload::Kind::NonTemplate ? py_name_for(f) : ov.py_name));
        }
        for (auto const &n : mine) {
            ++owners[n];
        }
    }
    std::set<std::string> shared;
    for (auto const &[n, c] : owners) {
        if (c > 1) {
            shared.insert(n);
        }
    }
    return shared;
}

void emit_function(llvm::raw_string_ostream &os, BoundFunction const &f, Backend const &b, std::string const &mod_var,
                   std::set<std::string> const &shared_names) {
    if (is_hidden(f)) {
        return;
    }
    if (f.is_template && f.instantiations.empty()) {
        os << "    // skipped: templated free function " << f.qualified_name << " has no @instantiate_as directive\n";
        diag::report("skipped-entity", f.location,
                     "templated free function '" + f.qualified_name +
                         "' is annotated but has no @instantiate_as directive, so nothing is bound for it.");
        return;
    }

    // Walk the precomputed PythonOverload view (PythonOverloads.cpp) and
    // dispatch each entry to the matching emit_* helper. This file no
    // longer has to think about how raw instantiations group up — that
    // decision lives in compute_python_overloads().
    auto resolve = [&](std::vector<std::size_t> const &idxs) {
        std::vector<BoundInstantiation const *> out;
        out.reserve(idxs.size());
        for (std::size_t const idx : idxs) {
            out.push_back(&f.instantiations[idx]);
        }
        return out;
    };

    for (std::size_t at = 0; at < f.python_overloads.size(); ++at) {
        auto const &ov = f.python_overloads[at];
        // An overload set is recorded one entry per instantiation; the run sharing a Python name is
        // one set, and may bind as a single entry.
        if (ov.kind == PythonOverload::Kind::OverloadSet) {
            std::size_t              end = at;
            std::vector<std::size_t> indices;
            while (end < f.python_overloads.size() && f.python_overloads[end].kind == PythonOverload::Kind::OverloadSet &&
                   f.python_overloads[end].py_name == ov.py_name) {
                indices.insert(indices.end(), f.python_overloads[end].instantiation_indices.begin(),
                               f.python_overloads[end].instantiation_indices.end());
                ++end;
            }
            auto const group = resolve(indices);
            if (!emit_fast_dispatch(os, f, group, b, mod_var, shared_names)) {
                for (auto const *inst : group) {
                    emit_function_overload(os, f, *inst, b, mod_var);
                }
            }
            at = end - 1;
            continue;
        }
        switch (ov.kind) {
        case PythonOverload::Kind::NonTemplate: {
            std::string const py = py_name_for(f);
            // Always wrap in a static_cast so non-templated free functions
            // that share a Python name (e.g. `cg::custom` overloaded by
            // tensor-vs-no-tensor signature) disambiguate cleanly. When
            // there is no overload the cast is a no-op for the compiler.
            bool const               per_element = needs_per_element_policy(f, f.return_type, f.return_type_canonical, false, b);
            std::vector<std::string> types;
            types.reserve(f.params.size());
            for (auto const &p : f.params) {
                types.push_back(p.type);
            }
            std::string callable;
            if (per_element) {
                callable = per_element_policy_lambda({}, types, forwarding_call(f.qualified_name, types), rvp_directive(f), b);
            } else {
                callable = "static_cast<" + f.return_type + "(*)(";
                for (std::size_t i = 0; i < types.size(); ++i) {
                    callable += (i > 0 ? ", " : "") + types[i];
                }
                callable += ")>(&" + f.qualified_name + ")";
            }
            os << "    " << mod_var << ".def(\"" << py << "\", " << adapted(callable, any_needs_truthiness(f.params), b);
            emit_param_args(os, f.params, b, param_options(f, b, py, false));
            emit_function_arg_modifiers(os, f, b, per_element);
            emit_doc_arg(os, f);
            os << ");\n";
            break;
        }
        case PythonOverload::Kind::SingleInstantiation:
        case PythonOverload::Kind::OverloadSet: {
            for (auto const *inst : resolve(ov.instantiation_indices)) {
                emit_function_overload(os, f, *inst, b, mod_var);
            }
            break;
        }
        case PythonOverload::Kind::DtypeDispatcher: {
            emit_dtype_dispatcher(os, f, resolve(ov.instantiation_indices), b, mod_var);
            break;
        }
        case PythonOverload::Kind::TemplateKwargsDispatcher: {
            emit_template_kwargs_dispatcher(os, f, resolve(ov.instantiation_indices), b, mod_var);
            break;
        }
        }
    }
}

// Walk the full class tree to collect every nested enum (which must be
// bound after its parent class — pybind11 needs the class type to exist
// before the enum registration of a nested type). Recursion is intentional for
// arbitrarily deep nested-class chains.
// NOLINTNEXTLINE(misc-no-recursion)
void collect_nested_enums(BoundClass const &cls, std::vector<BoundEnum const *> &out) {
    if (!scopes_nested_enums(cls)) {
        for (auto const &e : cls.nested_enums) {
            out.push_back(&e);
        }
    }
    for (auto const &n : cls.nested_classes) {
        collect_nested_enums(n, out);
    }
}

// Walk the class tree and collect every nested CLASS: all of them name
// bound classes (for the bases a class_<> may list), and those their parent
// does not hold are registered on their own, after their parents.
//
// A parent bound as one class registers its nested classes inside its own
// block (emit_class_body), in its scope. A class template's nested class has
// no single parent object, and a hidden, external or exception parent has
// none here, so those register in the module (or submodule) like any other
// class.
struct NestedClass {
    BoundClass const *cls;
    bool              held; // registered inside its parent's block
};

// NOLINTNEXTLINE(misc-no-recursion)
void collect_nested_classes(BoundClass const &cls, std::vector<NestedClass> &out) {
    bool const held = holds_nested_classes(cls);
    for (auto const &n : cls.nested_classes) {
        out.push_back({&n, held && !is_hidden(n) && !n.is_external});
        collect_nested_classes(n, out);
    }
}

// The classes a base may name and still be a Python base: every bound class's
// qualified name, nested ones included, and each class template
// instantiation's spelling (instantiation_key), since only a specialization
// the module binds is registered.
std::unordered_set<std::string> bound_class_names_of(Module const &module_, std::vector<NestedClass> const &nested) {
    std::unordered_set<std::string> out;
    auto const                      add = [&](BoundClass const &cls) {
        out.insert(cls.qualified_name);
        for (auto const &inst : cls.instantiations) {
            out.insert(instantiation_key(cls.qualified_name + "<" + inst.type_args + ">"));
        }
    };
    for (auto const &c : module_.classes) {
        add(c);
    }
    for (NestedClass const &n : nested) {
        add(*n.cls);
    }
    return out;
}

// ---- clang-format integration --------------------------------------------

std::string format_cpp(std::string const &source, llvm::StringRef path_hint) {
    auto style = clang::format::getStyle("file", path_hint, "LLVM", source);
    if (!style) {
        // Style lookup failed — emit unformatted rather than dropping output.
        llvm::consumeError(style.takeError());
        return source;
    }
    clang::tooling::Replacements const replacements =
        clang::format::reformat(*style, source, {{0, static_cast<unsigned>(source.size())}}, path_hint);
    auto formatted = clang::tooling::applyAllReplacements(source, replacements);
    if (!formatted) {
        llvm::consumeError(formatted.takeError());
        return source;
    }
    return *formatted;
}

// ---- shared file-preamble / submodule helpers ----------------------------
//
// Extracted from emit() so the multi-shard path produces byte-identical
// preambles and submodule setup. emit() and emit_shards() both call these.

// The ``#include "..."`` source headers, the backend's own headers, and the
// ``namespace py = pybind11;`` alias — everything between the leading banner
// comment and the entry block.
// Written into every pybind11 TU, after the includes: the helpers a single-entry dispatcher calls.
//
// pybind11 resolves an overloaded name by trying each overload in turn, and a rejected one is not
// cheap: its type caster fails, then probes for a module-local type registered by another
// extension. A name with dozens of instantiations (one per dtype and per owning/view operand)
// paid that probe for every instantiation ahead of the one that matched, about 0.3 us each. A
// dispatcher looks the instantiation up from the exact types of the class-typed arguments
// instead, and converts each argument once, to a type known to match.
constexpr char const *kPybindFastDispatch = R"apiary(#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

// pybind11 gives its namespace hidden visibility under GCC and Clang; a helper holding one of its
// casters must match, or GCC warns that the helper is more visible than its own field. The test is
// pybind11's own (detail/pybind11_namespace_macros.h).
#if defined(__GNUG__) && !defined(_WIN32)
#    pragma GCC visibility push(hidden)
#endif

namespace apiary_fast {

// A conversion that did not take: the dispatcher hands the call to the ordered search instead.
struct miss {};

// The Python type object pybind11 registered for the class behind parameter type P; null when none is.
template <typename P>
PyTypeObject *type_of() {
    using T                     = std::remove_cv_t<std::remove_pointer_t<std::remove_reference_t<P>>>;
    py::detail::type_info *info = py::detail::get_type_info(typeid(T));
    return info != nullptr ? info->type : nullptr;
}

// Whether a caster for the class behind `param` could accept an object of type `given`: the same
// type, a subclass, or any type at all when something is registered as implicitly converting to it.
inline bool may_accept(PyTypeObject *given, PyTypeObject *param) {
    if (given == nullptr || param == nullptr) {
        return false;
    }
    if (given == param || PyType_IsSubtype(given, param) != 0) {
        return true;
    }
    py::detail::type_info *info = py::detail::get_type_info(param);
    return info != nullptr && !info->implicit_conversions.empty();
}

// The key types of each instantiation, in declaration order, and what the ordered search would do
// with them. pybind11 takes the first overload whose casters accept, in a pass without conversions
// and then a pass with them. A row another row's casters could also accept is not a unique match:
// when that other row comes first the dispatcher leaves the row to the ordered search, and when it
// comes later the row is taken only if its arguments load without conversion, as the first pass
// would take it.
template <std::size_t Rows, std::size_t Keys>
struct table {
    std::array<PyTypeObject *, Rows * Keys> types;
    std::array<bool, Keys>                  active{};
    std::array<bool, Rows>                  usable{};
    std::array<bool, Rows>                  strict{};

    // A column no row has a registered class for is a scalar the codegen took for a class; it
    // keys nothing, and the instantiations are told apart by the others.
    explicit table(std::array<PyTypeObject *, Rows * Keys> const &t) : types(t) {
        for (std::size_t k = 0; k < Keys; ++k) {
            for (std::size_t i = 0; i < Rows; ++i) {
                active[k] = active[k] || types[i * Keys + k] != nullptr;
            }
        }
        for (std::size_t i = 0; i < Rows; ++i) {
            usable[i] = true;
            for (std::size_t k = 0; k < Keys; ++k) {
                usable[i] = usable[i] && (!active[k] || types[i * Keys + k] != nullptr);
            }
            for (std::size_t j = 0; j < i && usable[i]; ++j) {
                bool same = true;
                for (std::size_t k = 0; k < Keys; ++k) {
                    same = same && (!active[k] || types[i * Keys + k] == types[j * Keys + k]);
                }
                usable[i] = !same; // the live columns cannot tell it from an earlier row
            }
        }
        for (std::size_t i = 0; i < Rows; ++i) {
            if (!usable[i]) {
                continue;
            }
            for (std::size_t j = 0; j < Rows; ++j) {
                if (j == i || !accepts(j, i)) {
                    continue;
                }
                if (j < i) {
                    usable[i] = false;
                } else {
                    strict[i] = true;
                }
            }
        }
    }
    [[nodiscard]] bool accepts(std::size_t j, std::size_t i) const {
        for (std::size_t k = 0; k < Keys; ++k) {
            if (active[k] && !may_accept(types[i * Keys + k], types[j * Keys + k])) {
                return false;
            }
        }
        return true;
    }
    [[nodiscard]] bool matches(std::size_t i, PyObject *const *keys) const {
        if (!usable[i]) {
            return false;
        }
        for (std::size_t k = 0; k < Keys; ++k) {
            if (active[k] && (keys[k] == nullptr || Py_TYPE(keys[k]) != types[i * Keys + k])) {
                return false;
            }
        }
        return true;
    }
};

// The argument for parameter i, positional or by keyword, borrowed; null when
// absent. Borrowing from kwargs is safe without the GIL too: pybind11 builds
// the dict for this call, and no other thread can reach it.
inline PyObject *find(py::args const &args, py::kwargs const &kwargs, std::size_t i, char const *name) {
    if (i < static_cast<std::size_t>(PyTuple_GET_SIZE(args.ptr()))) {
        return PyTuple_GET_ITEM(args.ptr(), static_cast<Py_ssize_t>(i));
    }
    return kwargs ? PyDict_GetItemString(kwargs.ptr(), name) : nullptr;
}

// Whether every keyword names a parameter not already given by position.
inline bool keywords_fit(py::kwargs const &kwargs, char const *const *names, std::size_t count, std::size_t positional) {
    if (!kwargs) {
        return true;
    }
    for (auto item : kwargs) {
        char const *key = PyUnicode_AsUTF8(item.first.ptr());
        if (key == nullptr) {
            PyErr_Clear();
            return false;
        }
        bool known = false;
        for (std::size_t i = positional; i < count && !known; ++i) {
            known = std::string_view{key} == names[i];
        }
        if (!known) {
            return false;
        }
    }
    return true;
}

// One parameter's conversion, held for the call so a reference into it stays valid.
template <typename P>
struct arg {
    py::detail::make_caster<P> caster;
    py::object                 keep;

    void load(PyObject *given, bool convert) {
        if (given == nullptr || !caster.load(py::handle(given), convert)) {
            throw miss{};
        }
    }
    template <typename Default>
    void load_or(PyObject *given, bool convert, Default &&make_default) {
        if (given == nullptr) {
            keep  = make_default();
            given = keep.ptr();
        }
        load(given, convert);
    }
    P get() { return py::detail::cast_op<P>(caster); }
};

} // namespace apiary_fast

#if defined(__GNUG__) && !defined(_WIN32)
#    pragma GCC visibility pop
#endif

)apiary";

// NOLINTNEXTLINE(misc-no-recursion)
void collect_deprecations(BoundClass const &cls, std::set<std::string> &out) {
    if (cls.deprecated) {
        out.insert(deprecation_message(cls));
    }
    for (auto const &m : cls.methods) {
        if (m.deprecated) {
            out.insert(deprecation_message(m));
        }
    }
    for (auto const &c : cls.ctors) {
        if (c.deprecated) {
            out.insert(deprecation_message(c));
        }
    }
    for (auto const &n : cls.nested_classes) {
        collect_deprecations(n, out);
    }
}

// NOLINTNEXTLINE(misc-no-recursion)
bool any_class_has(std::vector<BoundClass> const &classes, llvm::StringRef directive) {
    return std::any_of(classes.begin(), classes.end(),
                       [&](BoundClass const &c) { return has_directive(c, directive) || any_class_has(c.nested_classes, directive); });
}

// The text a class's __repr__ returns (APIARY_REPR, APIARY_REPR_FROM): the
// compiler picks operator<< or to_string by the same lookup the C++ code
// would use, per template instantiation, and says which is missing when a
// class has neither.
constexpr char const *kReprHelpers = R"apiary(#include <ostream>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>

namespace apiary_repr {

template <typename T, typename = void>
struct streams : std::false_type {};
template <typename T>
struct streams<T, std::void_t<decltype(std::declval<std::ostream &>() << std::declval<T const &>())>> : std::true_type {};

namespace adl {
using std::to_string;
template <typename T>
auto call(T const &value) -> decltype(to_string(value)) {
    return to_string(value);
}
} // namespace adl

template <typename T, typename = void>
struct has_to_string : std::false_type {};
template <typename T>
struct has_to_string<T, std::void_t<decltype(adl::call(std::declval<T const &>()))>> : std::true_type {};

// APIARY_REPR: operator<<, else to_string.
template <typename T>
std::string of(T const &value) {
    if constexpr (streams<T>::value) {
        std::ostringstream text;
        text << value;
        return text.str();
    } else {
        static_assert(has_to_string<T>::value, "APIARY_REPR needs operator<<(std::ostream &, T const &) or to_string(T const &)");
        return std::string(adl::call(value));
    }
}

// APIARY_REPR_FROM(fn): the member function fn when there is one, else the free function.
template <typename Member, typename Free, typename T>
std::string from(Member member, Free free, T const &value) {
    if constexpr (std::is_invocable_v<Member, T const &>) {
        return std::string(member(value));
    } else {
        static_assert(std::is_invocable_v<Free, T const &>, "APIARY_REPR_FROM names neither a member function nor a free function of the class");
        return std::string(free(value));
    }
}

} // namespace apiary_repr

)apiary";

// APIARY_PICKLE and APIARY_COPY: the object as a T. A subclass, bound from C++
// or written in Python, that only inherits the method would be saved or copied
// as its base and come back without what it adds, so it is refused; one that
// defines the method itself is calling this one on purpose, through super().
void emit_object_helpers(llvm::raw_string_ostream &os, Module const &module_, Backend const &b) {
    if (!any_class_has(module_.classes, "pickle") && !any_class_has(module_.classes, "copy")) {
        return;
    }
    std::string const ns = b.ns;
    os << "#include <string>\n\n"
       << "namespace apiary_object {\n\n"
       << "template <typename T>\n"
       << "T const &exact(" << ns << "::handle self, char const *method, char const *verb, char const *methods, char const *directive) {\n"
       << "    " << ns << "::handle const type  = " << (b.is_nanobind() ? "self.type()" : "py::type::handle_of(self)") << ";\n"
       << "    " << ns << "::handle const bound = " << (b.is_nanobind() ? "nb::type<T>()" : "py::type::of<T>()") << ";\n"
       << "    if (!type.is(bound) && " << ns << "::getattr(type, method).is(" << ns << "::getattr(bound, method))) {\n"
       << "        std::string const name = " << ns << "::cast<std::string>(type.attr(\"__qualname__\"));\n"
       << "        std::string const base = " << ns << "::cast<std::string>(bound.attr(\"__qualname__\"));\n"
       << "        std::string const message = name + \" cannot be \" + verb + \": the \" + methods + \" it inherits from \" + base +\n"
       << "                                    \" would lose what \" + name + \" adds. Define \" + methods + \" on \" + name +\n"
       << "                                    \" (from C++, \" + directive + \").\";\n"
       << "        throw " << ns << "::type_error(message.c_str());\n"
       << "    }\n"
       << "    return " << ns << "::cast<T const &>(self);\n"
       << "}\n\n"
       << "} // namespace apiary_object\n\n";
}

// nanobind's trampoline macros (APIARY_TRAMPOLINE) are in a header of their
// own; pybind11's are in pybind11.h.
void emit_trampoline_include(llvm::raw_string_ostream &os, Module const &module_, Backend const &b) {
    if (b.is_nanobind() && any_class_has(module_.classes, "trampoline")) {
        os << "#include <nanobind/trampoline.h>\n\n";
    }
}

void emit_repr_helpers(llvm::raw_string_ostream &os, Module const &module_) {
    if (any_class_has(module_.classes, "repr") || any_class_has(module_.classes, "repr_from")) {
        os << kReprHelpers;
    }
}

// The module definition's opening line. Whether the module runs without the
// GIL is the build's choice, made once for the extension (FREE_THREADED on
// apiary_add_extension_module / apiary_aggregate_extension, which defines
// APIARY_FREE_THREADED): pybind11 takes it as a module option here, nanobind
// from its own FREE_THREADED build option (NB_FREE_THREADED), with nothing to
// write in the module.
void emit_module_opening(llvm::raw_string_ostream &os, std::string const &module_name, Backend const &b) {
    if (b.is_nanobind()) {
        os << b.module_macro << "(" << module_name << ", m) {\n";
        return;
    }
    os << "#if defined(APIARY_FREE_THREADED)\n"
       << "#    define APIARY_DETAIL_MODULE_GIL py::mod_gil_not_used()\n"
       << "#else\n"
       << "#    define APIARY_DETAIL_MODULE_GIL py::mod_gil_used()\n"
       << "#endif\n"
       << b.module_macro << "(" << module_name << ", m, APIARY_DETAIL_MODULE_GIL) {\n";
}

// Whether the module binds any container opaquely, and of which kinds.
struct OpaqueKinds {
    bool vectors = false;
    bool maps    = false;
};

OpaqueKinds opaque_kinds(Module const &module_) {
    OpaqueKinds k;
    for (BoundOpaque const &o : module_.opaques) {
        k.vectors = k.vectors || o.kind == BoundOpaque::Kind::Vector;
        k.maps    = k.maps || o.kind == BoundOpaque::Kind::Map;
    }
    return k;
}

// The binding library's container header and its MAKE_OPAQUE per type, each
// under a guard named for the type as Clang spells it canonically. A type is
// made opaque once per TU however many modules alias it: by this TU's own
// block, or first by the extension's shared header (APIARY_OPAQUE_HEADER,
// from apiary_aggregate_extension), which gathers every module's block.
void emit_opaque_makes(llvm::raw_string_ostream &os, Module const &module_, Backend const &b) {
    OpaqueKinds const k = opaque_kinds(module_);
    if (!k.vectors && !k.maps) {
        return;
    }
    if (!b.is_nanobind()) {
        os << "#include <pybind11/stl_bind.h>\n";
    } else {
        os << (k.vectors ? "#include <nanobind/stl/bind_vector.h>\n" : "") << (k.maps ? "#include <nanobind/stl/bind_map.h>\n" : "");
    }
    os << "\n";
    for (BoundOpaque const &o : module_.opaques) {
        if (o.kind == BoundOpaque::Kind::Unsupported) {
            continue;
        }
        // FNV-1a over the canonical spelling: a macro name, the same in every
        // module that makes this type opaque.
        std::string const &canonical = o.spellings.empty() ? o.qualified_name : o.spellings.back();
        std::uint64_t      hash      = 14695981039346656037ULL;
        for (unsigned char const c : canonical) {
            hash = (hash ^ c) * 1099511628211ULL;
        }
        std::string const guard = "APIARY_OPAQUE_" + llvm::utohexstr(hash, /*LowerCase=*/false, /*Width=*/16);
        os << "#ifndef " << guard << " // " << canonical << "\n"
           << "#define " << guard << "\n"
           << (b.is_nanobind() ? "NB_MAKE_OPAQUE(" : "PYBIND11_MAKE_OPAQUE(") << o.qualified_name << ")\n"
           << "#endif\n";
    }
}

// Containers bound opaquely (APIARY_OPAQUE) are opaque in every TU of the
// extension, before any binding can instantiate the list or dict caster for
// them. A container another module of the extension makes opaque arrives
// through APIARY_OPAQUE_HEADER, which apiary_aggregate_extension defines; a
// TU that saw the container as a list would otherwise compile a caster that
// disagrees with the opaque one, and the linker keeps either.
void emit_opaque_declarations(llvm::raw_string_ostream &os, Module const &module_, Backend const &b) {
    os << "#if defined(APIARY_OPAQUE_HEADER)\n"
       << "#    include APIARY_OPAQUE_HEADER\n"
       << "#endif\n\n";
    OpaqueKinds const k = opaque_kinds(module_);
    if (!k.vectors && !k.maps) {
        return;
    }
    emit_opaque_makes(os, module_, b);
    // The stub declares the class a MutableSequence or MutableMapping, which
    // promises methods neither library's binding has (index, reverse, get,
    // pop, ...). Its collections.abc class implements each of them in Python
    // on top of the ones the binding does have; the class borrows those, and
    // is registered there, so isinstance agrees with the stub too.
    std::string const ns     = b.ns;
    std::string const import = b.is_nanobind() ? "import_" : "import";
    os << "\nnamespace apiary_opaque {\n\n"
       << "inline void complete(" << ns << "::handle cls, char const *abc_name) {\n"
       << "    " << ns << "::object abc        = " << ns << "::module_::" << import << "(\"collections.abc\").attr(abc_name);\n"
       << "    " << ns << "::object isfunction = " << ns << "::module_::" << import << "(\"inspect\").attr(\"isfunction\");\n"
       << "    for (" << ns << "::handle name : " << ns << "::module_::" << import << "(\"builtins\").attr(\"dir\")(abc)) {\n"
       << "        if (!" << ns << "::hasattr(cls, name) && " << (b.is_nanobind() ? "nb::cast<bool>" : "py::cast<bool>") << "(isfunction("
       << ns << "::getattr(abc, name)))) {\n"
       << "            " << ns << "::setattr(cls, name, " << ns << "::getattr(abc, name));\n"
       << "        }\n"
       << "    }\n"
       << "    abc.attr(\"register\")(cls);\n"
       << "}\n\n"
       << "} // namespace apiary_opaque\n\n";
}

// Register an opaque container. nanobind's bind_vector and bind_map accept
// any iterable and any dict where the container is expected; pybind11's do
// not, so a list or dict keeps working there through an implicit conversion.
void emit_opaque(llvm::raw_string_ostream &os, BoundOpaque const &o, Backend const &b, std::string const &mod_var) {
    if (is_hidden(o)) {
        return;
    }
    if (o.kind == BoundOpaque::Kind::Unsupported) {
        os << "    // skipped: APIARY_OPAQUE on " << o.qualified_name << " (" << o.aliased_type << ")\n";
        diag::report("unsupported-opaque", o.location,
                     "APIARY_OPAQUE on '" + o.qualified_name + "', an alias of '" + o.aliased_type +
                         "': only std::vector, std::map and std::unordered_map can be bound opaquely.");
        return;
    }
    bool const        vector = o.kind == BoundOpaque::Kind::Vector;
    std::string const py     = py_name_for(o);
    os << "    apiary_opaque::complete(" << b.ns << (vector ? "::bind_vector<" : "::bind_map<") << o.qualified_name << ">(" << mod_var
       << ", \"" << py << "\"";
    emit_doc_arg(os, o);
    os << ")";
    // pybind11's bind_map, unlike its bind_vector, has no constructor for the
    // implicit conversion below to call.
    if (!b.is_nanobind() && !vector) {
        os << "\n        .def(py::init([](py::dict const &items) {\n"
           << "            " << o.qualified_name << " out;\n"
           << "            for (auto const &item : items) {\n"
           << "                out.emplace(item.first.cast<typename " << o.qualified_name << "::key_type>(), item.second.cast<typename "
           << o.qualified_name << "::mapped_type>());\n"
           << "            }\n"
           << "            return out;\n"
           << "        }))";
    }
    os << ", \"" << (vector ? "MutableSequence" : "MutableMapping") << "\");\n";
    if (!b.is_nanobind()) {
        os << "    py::implicitly_convertible<" << (vector ? "py::iterable" : "py::dict") << ", " << o.qualified_name << ">();\n";
    }
    os << "\n";
}

// The messages of a module's deprecated functions, methods, constructors and
// classes, each once.
std::set<std::string> module_deprecations(Module const &module_) {
    std::set<std::string> messages;
    for (auto const &f : module_.functions) {
        if (f.deprecated) {
            messages.insert(deprecation_message(f));
        }
    }
    for (auto const &c : module_.classes) {
        collect_deprecations(c, messages);
    }
    return messages;
}

// Binding a deprecated entity names it, so the compiler's own deprecation
// warning is off in a TU that binds one: calling it is the bindings' job.
// It goes before every include, since a use the binding library makes in its
// own headers (constructing through py::init) is reported at the header's
// line, and the warning state there is what counts.
void emit_deprecation_silencer(llvm::raw_string_ostream &os, Module const &module_) {
    if (module_deprecations(module_).empty()) {
        return;
    }
    os << "#if defined(__GNUC__) || defined(__clang__)\n"
       << "#    pragma GCC diagnostic ignored \"-Wdeprecated-declarations\"\n"
       << "#elif defined(_MSC_VER)\n"
       << "#    pragma warning(disable : 4996)\n"
       << "#endif\n\n";
}

// The call guards a module's deprecated functions, methods and constructors
// name (deprecation_guard), each warning with its message when constructed,
// before the call. A filter that turns the warning into an error makes the
// guard throw, and the call raises it instead of running.
void emit_deprecation_guards(llvm::raw_string_ostream &os, Module const &module_, Backend const &b) {
    std::set<std::string> const messages = module_deprecations(module_);
    if (messages.empty()) {
        return;
    }
    os << "namespace apiary_deprecated {\n\n"
       << "inline void warn(char const *message) {\n"
       << "    if (PyErr_WarnEx(PyExc_DeprecationWarning, message, 1) != 0) {\n"
       << "        throw " << (b.is_nanobind() ? "nb::python_error()" : "py::error_already_set()") << ";\n"
       << "    }\n"
       << "}\n\n";
    for (std::string const &message : messages) {
        std::string const name = deprecation_guard(message).substr(std::string{"apiary_deprecated::"}.size());
        os << "struct " << name << " {\n"
           << "    " << name << "() { warn(" << as_cpp_doc(message) << "); }\n"
           << "};\n";
    }
    os << "\n} // namespace apiary_deprecated\n\n";
}

void emit_includes_and_ns(llvm::raw_string_ostream &os, EmitOptions const &opts, Backend const &b) {
    for (auto const &inc : opts.source_includes) {
        os << "#include \"" << inc << "\"\n";
    }
    if (!opts.source_includes.empty()) {
        os << "\n";
    }
    for (std::string const &h : b.headers) {
        os << "#include " << h << "\n";
    }
    os << "\nnamespace " << b.ns << " = " << b.ns_full << ";\n\n";
    if (b.is_nanobind()) {
        os << kNanobindTruthiness;
    } else {
        os << kPybindFastDispatch;
    }
}

// The ``auto _sub_x = m.def_submodule("x");`` preamble for a set of submodule
// paths. The set is lexicographically ordered so parents precede children;
// ``def_submodule`` is idempotent (returns the existing submodule when called
// again with the same name) so emitting the same path from several shards is
// safe.
void emit_submodule_block(llvm::raw_string_ostream &os, std::set<std::string> const &submodule_paths) {
    if (submodule_paths.empty()) {
        return;
    }
    os << "    // Submodules declared via @module directives.\n";
    for (std::string const &path : submodule_paths) {
        std::string parent_var = "m";
        std::string leaf       = path;
        if (auto dot = path.rfind('.'); dot != std::string::npos) {
            parent_var = submodule_var_name(path.substr(0, dot));
            leaf       = path.substr(dot + 1);
        }
        os << "    auto " << submodule_var_name(path) << " = " << parent_var << ".def_submodule(\"" << leaf << "\");\n";
    }
    os << "\n";
}

// Accumulate ``p`` and every ancestor path into ``out`` ("a.b.c" -> "a",
// "a.b", "a.b.c"). Mirrors the global add_path lambda in emit().
void expand_submodule_paths(std::string const &p, std::set<std::string> &out) {
    if (p.empty()) {
        return;
    }
    std::string accumulated;
    for (char const c : p) {
        if (c == '.') {
            out.insert(accumulated);
        }
        accumulated += c;
    }
    out.insert(accumulated);
}

} // namespace

std::string emit_opaque_header(Module const &module_, EmitOptions const &opts) {
    std::string              buffer;
    llvm::raw_string_ostream os(buffer);
    Backend const            b = make_backend(module_, opts.target);
    os << "// This file is generated by apiary. Do not edit.\n"
       << "//\n"
       << "// The containers this module binds opaquely (APIARY_OPAQUE).\n"
       << "// apiary_aggregate_extension includes it in every binding TU of the\n"
       << "// extension, so no TU converts one of them as a list or dict.\n\n"
       << "#pragma once\n";
    OpaqueKinds const k = opaque_kinds(module_);
    if (k.vectors || k.maps) {
        os << "\n";
        for (auto const &inc : opts.source_includes) {
            os << "#include \"" << inc << "\"\n";
        }
        for (std::string const &h : b.headers) {
            os << "#include " << h << "\n";
        }
        emit_opaque_makes(os, module_, b);
    }
    return buffer;
}

std::string emit(Module const &module_, EmitOptions const &opts) {
    std::string              buffer;
    llvm::raw_string_ostream os(buffer);

    EntityCounts const counts = count_entities(module_);
    os << "// This file is generated by apiary. Do not edit.\n"
       << "//\n"
       << "// Source IR contains " << counts.classes << " class(es), " << module_.functions.size() << " function(s), " << counts.enums
       << " enum(s).\n\n";

    // Source headers the bindings refer to, the backend headers, and the
    // ``namespace py = ...;`` alias.
    Backend const b = make_backend(module_, opts.target);
    emit_deprecation_silencer(os, module_);
    emit_includes_and_ns(os, opts, b);
    emit_opaque_declarations(os, module_, b);
    emit_deprecation_guards(os, module_, b);
    emit_repr_helpers(os, module_);
    emit_object_helpers(os, module_, b);
    emit_trampoline_include(os, module_, b);

    // We deliberately do NOT emit ``template class Class<args>;`` here.
    // Explicit instantiation in the codegen TU duplicates the one already
    // provided by the owning library (e.g. TensorDefs.cpp's instantiations
    // of GeneralRuntimeTensor<T, std::allocator<T>>) and forces the
    // codegen TU's instantiation to use the pybind11_add_module visibility
    // (hidden) which collides with EINSUMS_EXPORT (default) on the library
    // side. Implicit instantiation of just the bound methods produces weak
    // symbols that the linker resolves against the library's strong ones.
    // For instantiations not provided by any library — purely binding-only
    // types — the implicit weak symbols stand on their own.

    bool const use_register_form = !opts.register_function_name.empty();
    if (use_register_form) {
        os << "void " << opts.register_function_name << "(" << b.ns << "::module_ &m) {\n";
    } else {
        emit_module_opening(os, opts.module_name, b);
    }

    // Build the set of bound class qualified names so emit_class_body can
    // filter cls.bases to only those that are themselves being bound.
    // Includes nested classes since they're emitted as top-level
    // py::class_<> too.
    std::vector<NestedClass> all_nested_classes;
    for (auto const &c : module_.classes) {
        collect_nested_classes(c, all_nested_classes);
    }
    std::unordered_set<std::string> const bound_class_names = bound_class_names_of(module_, all_nested_classes);

    // Collect every submodule path referenced by any annotated entity
    // (and its parents — "tensor.algebra" requires "tensor" too).
    // Emit def_submodule calls in dependency order (parent before child)
    // so each ``_sub_x = m.def_submodule("x")`` already has its parent
    // module variable defined.
    std::set<std::string> submodule_paths;
    auto                  add_path = [&](std::string const &p) { expand_submodule_paths(p, submodule_paths); };
    for (auto const &c : module_.classes) {
        add_path(submodule_path_for(c));
    }
    for (NestedClass const &n : all_nested_classes) {
        add_path(submodule_path_for(*n.cls));
    }
    for (auto const &e : module_.enums) {
        add_path(submodule_path_for(e));
    }
    for (auto const &f : module_.functions) {
        add_path(submodule_path_for(f));
    }
    for (auto const &o : module_.opaques) {
        add_path(submodule_path_for(o));
    }
    // ``std::set<std::string>`` orders lexicographically, so "tensor" comes
    // before "tensor.algebra" — parents first.
    emit_submodule_block(os, submodule_paths);

    // Opaque containers first, then enums, both before the classes and
    // functions whose signatures and defaults may name them.
    for (auto const &o : module_.opaques) {
        emit_opaque(os, o, b, submodule_var_name(submodule_path_for(o)));
    }

    // Enums are emitted before classes so that any class method/ctor
    // that references an enum value as a default argument can resolve
    // the type at registration time. pybind11 raises
    // "could not convert default argument into a Python object" if the
    // enum binding hasn't run yet when the default is evaluated.
    for (auto const &e : module_.enums) {
        emit_enum(os, e, b, submodule_var_name(submodule_path_for(e)));
    }
    std::vector<BoundEnum const *> nested;
    for (auto const &c : module_.classes) {
        collect_nested_enums(c, nested);
    }
    for (BoundEnum const *e : nested) {
        emit_enum(os, *e, b, submodule_var_name(submodule_path_for(*e)));
    }

    for (auto const &c : module_.classes) {
        emit_class(os, c, bound_class_names, b, submodule_var_name(submodule_path_for(c)));
    }

    // Nested classes after their parents: pybind11 needs every type
    // referenced by a method signature to already be registered, and a
    // nested class registers in its parent's scope.
    for (NestedClass const &n : all_nested_classes) {
        if (!n.held) {
            emit_class(os, *n.cls, bound_class_names, b, submodule_var_name(submodule_path_for(*n.cls)));
        }
    }

    std::set<std::string> const shared_names = shared_python_names(module_);
    for (auto const &f : module_.functions) {
        emit_function(os, f, b, submodule_var_name(submodule_path_for(f)), shared_names);
    }

    os << "}\n";

    return opts.format ? format_cpp(buffer, opts.source_path_for_format) : buffer;
}

// ===== Sharded emission ===================================================
//
// One module's bindings are normally emitted into a single register function
// in a single TU. For modules with many heavily-instantiated classes that TU
// can grow large enough that Clang exhausts memory compiling it. Sharding
// cuts the body into several smaller register sub-functions across separate
// TUs, plus a thin dispatcher that calls them in order.
//
// The split is per *emit unit* — one enum, one class *instantiation*, or one
// free function — and is CONTIGUOUS in the original emission order. Because
// the dispatcher calls the shard functions in that same order, every
// ordering invariant the single TU relied on (enums before classes that use
// them as default args, base classes before derived, parents before nested)
// is preserved automatically.

namespace {

// One indivisible piece of the register-function body, captured as already
// emitted text plus the submodule paths it references and a rough cost used
// to balance shards. ``cost`` counts binding statements (.def / .value /
// register_exception), which tracks the per-unit compile cost closely enough
// to balance shards by.
struct BodyUnit {
    std::string           text;
    std::set<std::string> subs;
    int                   cost = 0;
};

// Count binding statements in a unit's emitted text. ``.def`` covers
// ``.def``/``.def_static``/``.def_property``/``.def_readwrite``/``.def_buffer``
// and nanobind's ``.def_prop_rw``/``.def_rw``; ``.value(`` covers enum values;
// ``register_exception`` / ``::exception<`` cover @exception classes.
// (``.def_submodule`` lives in the preamble, never in unit text.)
int count_defs(std::string const &s) {
    int  n = 0;
    auto tally = [&](char const *needle, std::size_t len) {
        std::size_t pos = 0;
        while ((pos = s.find(needle, pos)) != std::string::npos) {
            ++n;
            pos += len;
        }
    };
    tally(".def", 4);
    tally(".value(", 7);
    tally("register_exception", 18);
    tally("::exception<", 12); // nanobind's spelling of the same registration
    return n;
}

// Capture one already-emitted unit (text + referenced submodule paths) into
// ``out``. Empty text produces no unit.
void push_unit(std::string text, std::string const &submodule_path, std::vector<BodyUnit> &out) {
    if (text.empty()) {
        return;
    }
    BodyUnit u;
    u.cost = count_defs(text);
    u.text = std::move(text);
    expand_submodule_paths(submodule_path, u.subs);
    out.push_back(std::move(u));
}

// Append the unit(s) for one class, mirroring emit_class() but emitting each
// template instantiation as its own unit so a single heavily-instantiated
// class can still be split across shards.
void collect_class_units(BoundClass const &cls, std::unordered_set<std::string> const &bound_class_names, Backend const &b,
                         std::vector<BodyUnit> &out) {
    if (is_hidden(cls) || cls.is_external) {
        return;
    }
    std::string const path    = submodule_path_for(cls);
    std::string const mod_var = submodule_var_name(path);

    if (DirectiveView(cls.directives).has("exception")) {
        std::string buf;
        llvm::raw_string_ostream os(buf);
        emit_exception(os, cls, b, mod_var);
        os.flush();
        push_unit(std::move(buf), path, out);
        return;
    }

    if (cls.is_template) {
        if (cls.instantiations.empty()) {
            std::string buf;
            llvm::raw_string_ostream os(buf);
            os << "    // skipped: templated class " << cls.qualified_name << " has no @instantiate / @instantiate_as directive\n";
            diag::report("skipped-entity", cls.location,
                         "templated class '" + cls.qualified_name +
                             "' is annotated but has no @instantiate / @instantiate_as directive, so nothing is bound for it.");
            os.flush();
            push_unit(std::move(buf), path, out);
            return;
        }
        for (auto const &inst : cls.instantiations) {
            std::string const concrete = cls.qualified_name + "<" + inst.type_args + ">";
            TemplateArgBindings            bindings;
            std::vector<std::string> const split = split_instantiation_args(inst.type_args);
            for (std::size_t i = 0; i < cls.template_param_names.size() && i < split.size(); ++i) {
                bindings[cls.template_param_names[i]] = split[i];
            }
            std::string buf;
            llvm::raw_string_ostream os(buf);
            emit_class_body(os, cls, concrete, inst.py_name, bound_class_names, bindings, b, mod_var);
            os.flush();
            push_unit(std::move(buf), path, out);
        }
        return;
    }

    std::string buf;
    llvm::raw_string_ostream os(buf);
    emit_class_body(os, cls, cls.qualified_name, py_name_for(cls), bound_class_names, {}, b, mod_var);
    os.flush();
    push_unit(std::move(buf), path, out);
}

// Flatten the whole module body into ordered units, in exactly the order
// emit() walks them: top-level enums, nested enums, classes (per
// instantiation), nested classes, free functions.
std::vector<BodyUnit> collect_body_units(Module const &module_, Backend const &b) {
    std::vector<BodyUnit> units;

    std::vector<NestedClass> all_nested_classes;
    for (auto const &c : module_.classes) {
        collect_nested_classes(c, all_nested_classes);
    }
    std::unordered_set<std::string> const bound_class_names = bound_class_names_of(module_, all_nested_classes);

    auto add_enum_unit = [&](BoundEnum const &e) {
        if (is_hidden(e)) {
            return;
        }
        std::string const path = submodule_path_for(e);
        std::string buf;
        llvm::raw_string_ostream os(buf);
        emit_enum(os, e, b, submodule_var_name(path));
        os.flush();
        push_unit(std::move(buf), path, units);
    };

    for (auto const &o : module_.opaques) {
        if (is_hidden(o)) {
            continue;
        }
        std::string const        path = submodule_path_for(o);
        std::string              buf;
        llvm::raw_string_ostream unit(buf);
        emit_opaque(unit, o, b, submodule_var_name(path));
        unit.flush();
        push_unit(std::move(buf), path, units);
    }
    for (auto const &e : module_.enums) {
        add_enum_unit(e);
    }
    std::vector<BoundEnum const *> nested_enums;
    for (auto const &c : module_.classes) {
        collect_nested_enums(c, nested_enums);
    }
    for (BoundEnum const *e : nested_enums) {
        add_enum_unit(*e);
    }

    for (auto const &c : module_.classes) {
        collect_class_units(c, bound_class_names, b, units);
    }
    for (NestedClass const &n : all_nested_classes) {
        if (!n.held) {
            collect_class_units(*n.cls, bound_class_names, b, units);
        }
    }

    std::set<std::string> const shared_names = shared_python_names(module_);
    for (auto const &f : module_.functions) {
        std::string const path = submodule_path_for(f);
        std::string buf;
        llvm::raw_string_ostream os(buf);
        emit_function(os, f, b, submodule_var_name(path), shared_names);
        os.flush();
        push_unit(std::move(buf), path, units);
    }

    return units;
}

// Greedy contiguous partition: walk units in order, starting a new shard
// whenever adding the next unit would push the current shard past
// ``max_defs`` (a non-empty shard always takes at least one unit, so a single
// unit larger than the budget gets its own shard — instantiation is the
// finest grain we can split at). Returns the index groups; never empty.
std::vector<std::vector<std::size_t>> partition_units(std::vector<BodyUnit> const &units, int max_defs) {
    std::vector<std::vector<std::size_t>> shards;
    std::vector<std::size_t>              cur;
    int                                   cur_cost = 0;
    for (std::size_t i = 0; i < units.size(); ++i) {
        if (!cur.empty() && cur_cost + units[i].cost > max_defs) {
            shards.push_back(std::move(cur));
            cur.clear();
            cur_cost = 0;
        }
        cur.push_back(i);
        cur_cost += units[i].cost;
    }
    if (!cur.empty()) {
        shards.push_back(std::move(cur));
    }
    if (shards.empty()) {
        shards.emplace_back();
    }
    return shards;
}

// Total cost of one shard's units.
int shard_cost(std::vector<BodyUnit> const &units, std::vector<std::size_t> const &shard) {
    int cost = 0;
    for (std::size_t const idx : shard) {
        cost += units[idx].cost;
    }
    return cost;
}

// Contiguous partition into EXACTLY ``n`` shards, balanced by cost.
//
// The budget partition above lets the shard count follow the module's
// content; here the count is the input, which is what lets a build system
// name the outputs without running the tool first. Binary-searches the
// smallest per-shard ceiling the greedy walk can satisfy in n shards or
// fewer, then splits the heaviest shard until there are exactly n. When
// there are fewer units than shards the leftovers stay empty rather than
// changing the count — an empty register function is nearly free to compile,
// and a file list that shrinks under the build system's feet is not.
std::vector<std::vector<std::size_t>> partition_units_fixed(std::vector<BodyUnit> const &units, int n) {
    if (n <= 1) {
        std::vector<std::size_t> all(units.size());
        for (std::size_t i = 0; i < units.size(); ++i) {
            all[i] = i;
        }
        return {std::move(all)};
    }

    // A shard can never hold less than the largest single unit, and never
    // needs to hold more than everything, so the answer lives in [lo, hi].
    int lo = 0;
    int hi = 0;
    for (BodyUnit const &u : units) {
        lo = std::max(lo, u.cost);
        hi += u.cost;
    }
    while (lo < hi) {
        int const mid = lo + (hi - lo) / 2;
        if (static_cast<int>(partition_units(units, mid).size()) <= n) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }

    std::vector<std::vector<std::size_t>> shards = partition_units(units, lo);

    // The ceiling that first fits in n shards often fits in fewer. Keep
    // splitting the heaviest divisible shard so the requested TUs are all
    // used, and stay contiguous while doing it (a split of one contiguous
    // run is two contiguous runs, so emission order is untouched).
    while (static_cast<int>(shards.size()) < n) {
        std::size_t heaviest  = shards.size();
        int         best_cost = -1;
        for (std::size_t i = 0; i < shards.size(); ++i) {
            if (shards[i].size() < 2) {
                continue;
            }
            int const cost = shard_cost(units, shards[i]);
            if (cost > best_cost) {
                best_cost = cost;
                heaviest  = i;
            }
        }
        if (heaviest == shards.size()) {
            break; // every shard is a single unit; the rest stay empty
        }

        // Cut where the running cost first reaches half the shard's.
        std::vector<std::size_t> &group = shards[heaviest];
        int const                 half  = best_cost / 2;
        int                       run   = 0;
        std::size_t               cut   = 1;
        for (std::size_t j = 0; j + 1 < group.size(); ++j) {
            run += units[group[j]].cost;
            cut = j + 1;
            if (run >= half) {
                break;
            }
        }
        std::vector<std::size_t> tail(group.begin() + static_cast<std::ptrdiff_t>(cut), group.end());
        group.erase(group.begin() + static_cast<std::ptrdiff_t>(cut), group.end());
        shards.insert(shards.begin() + static_cast<std::ptrdiff_t>(heaviest) + 1, std::move(tail));
    }
    while (static_cast<int>(shards.size()) < n) {
        shards.emplace_back();
    }

    return shards;
}

// Insert ``.shard<k>`` before the extension of ``base`` ("foo_pybind.cpp" ->
// "foo_pybind.shard2.cpp"). A dot is only treated as an extension when it
// follows the last path separator.
std::string shard_path(std::string const &base, std::size_t k) {
    std::string       stem = base;
    std::string       ext;
    std::size_t const slash = base.find_last_of("/\\");
    std::size_t const dot   = base.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        stem = base.substr(0, dot);
        ext  = base.substr(dot);
    }
    return stem + ".shard" + std::to_string(k) + ext;
}

// The base symbol for the per-shard register functions. In register-function
// form it IS the register function name (the dispatcher), so the shards are
// ``<name>__shard<k>``; in standalone module form there is no register name,
// so derive a stable one from the module name.
std::string shard_base_fn(EmitOptions const &opts) {
    return opts.register_function_name.empty() ? ("apiary_" + opts.module_name + "_register") : opts.register_function_name;
}

} // namespace

std::vector<ShardFile> emit_shards(Module const &module_, EmitOptions const &opts, int num_tu, std::string const &base_output_path) {
    Backend const               b      = make_backend(module_, opts.target);
    std::vector<BodyUnit> const units  = collect_body_units(module_, b);
    auto const                  shards = partition_units_fixed(units, num_tu);

    std::vector<ShardFile> files;

    if (shards.size() <= 1) {
        // Everything fits in one TU — emit byte-identically to the
        // non-sharded path so small modules are untouched.
        files.push_back({base_output_path, emit(module_, opts)});
        return files;
    }

    bool const        use_register_form = !opts.register_function_name.empty();
    std::string const basefn            = shard_base_fn(opts);

    for (std::size_t k = 0; k < shards.size(); ++k) {
        std::string              buffer;
        llvm::raw_string_ostream os(buffer);

        os << "// This file is generated by apiary. Do not edit.\n"
           << "//\n"
           << "// Shard " << k << " of " << shards.size() << " for module bindings. Split to keep each\n"
           << "// translation unit small enough to compile without exhausting memory.\n\n";

        emit_deprecation_silencer(os, module_);
        emit_includes_and_ns(os, opts, b);
        emit_opaque_declarations(os, module_, b);
        emit_deprecation_guards(os, module_, b);
        emit_repr_helpers(os, module_);
        emit_object_helpers(os, module_, b);
        emit_trampoline_include(os, module_, b);

        // Shard 0 owns the dispatcher, so it forward-declares every shard
        // function (each defined in its sibling TU) and calls them in order.
        if (k == 0) {
            os << "// Per-shard registration functions, defined across the sibling shard TUs.\n";
            for (std::size_t j = 0; j < shards.size(); ++j) {
                os << "void " << basefn << "__shard" << j << "(" << b.ns << "::module_ &m);\n";
            }
            os << "\n";
        }

        // A shard with no units happens only under a fixed TU count that
        // outruns the module's content. Leave its parameter unnamed so the
        // empty body doesn't warn.
        os << "void " << basefn << "__shard" << k << "(" << b.ns << "::module_ &" << (shards[k].empty() ? "" : "m") << ") {\n";

        std::set<std::string> subs;
        for (std::size_t idx : shards[k]) {
            subs.insert(units[idx].subs.begin(), units[idx].subs.end());
        }
        emit_submodule_block(os, subs);

        for (std::size_t idx : shards[k]) {
            os << units[idx].text;
        }
        os << "}\n";

        // The entry point (dispatcher or module macro) lives in shard 0.
        if (k == 0) {
            os << "\n";
            if (use_register_form) {
                os << "void " << opts.register_function_name << "(" << b.ns << "::module_ &m) {\n";
            } else {
                emit_module_opening(os, opts.module_name, b);
            }
            for (std::size_t j = 0; j < shards.size(); ++j) {
                os << "    " << basefn << "__shard" << j << "(m);\n";
            }
            os << "}\n";
        }

        files.push_back({shard_path(base_output_path, k), opts.format ? format_cpp(buffer, opts.source_path_for_format) : buffer});
    }

    return files;
}

DefReport report_defs(Module const &module_, EmitOptions const &opts) {
    Backend const               b     = make_backend(opts.target);
    std::vector<BodyUnit> const units = collect_body_units(module_, b);

    DefReport r;
    r.unit_count = static_cast<int>(units.size());
    for (BodyUnit const &u : units) {
        r.total_defs += u.cost;
        r.max_unit_defs = std::max(r.max_unit_defs, u.cost);
    }
    return r;
}

} // namespace apiary
