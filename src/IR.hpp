//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#pragma once

// IR — internal representation of declarations the codegen tool will bind.
//
// The Visitor (Visitor.hpp) populates this IR from the Clang AST; the
// Emitter (Phase 3) consumes it and produces pybind11 C++. Keeping the IR
// independent of clang::* types means the emitter doesn't need to drag in
// libtooling headers, and unit tests against the IR can construct fixtures
// directly without spinning up a ClangTool.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace apiary {

/// @brief Source position (file, line, column) of a captured declaration.
struct SourceLocation {
    /// Source file path.
    std::string file;
    /// 1-based line number.
    unsigned    line   = 0;
    /// 1-based column number.
    unsigned    column = 0;
};

/// @brief One parsed annotation directive.
///
/// The AnnotationParser splits the raw
/// "apiary:<name>[:<arg>[:<arg>...]]" payload into this form so the
/// emitter can switch on `name` cleanly.
struct Directive {
    /// Directive name (the ``<name>`` token).
    std::string              name;
    /// Directive arguments (the ``<arg>`` tokens).
    std::vector<std::string> args;
};

/// @brief A list of parsed annotation directives.
using DirectiveList = std::vector<Directive>;

/// @brief Common metadata every bound declaration carries.
///
/// Inherited by the concrete bound-* structs below so the emitter can write
/// generic code against this base when convenient.
struct BoundEntityCommon {
    /// Unqualified name.
    std::string    name;
    /// Fully qualified name, e.g. ``::ns::Class::method``.
    std::string    qualified_name;
    /// @brief Stable, language-tagged symbol identifier (docs graph).
    ///
    /// ``c++:<USR>`` for C++ entities (the Clang USR from
    /// ``clang::index::generateUSRForDecl``); the static Python frontend
    /// emits ``py:<dotted-name>``. This is the primary identity used by the
    /// docs graph's relationship edges and (Phase 2) reference resolution —
    /// distinct from ``qualified_name`` (human-readable) and the Python-visible
    /// ``(submodule, py_name)`` identity (cross-origin collision). Empty when
    /// no USR could be generated (e.g. some implicit decls).
    std::string    symbol_id;
    /// Annotation directives attached to this entity.
    DirectiveList  directives;
    /// Raw doxygen text, or empty.
    std::string    doc;
    /// Source location of the declaration.
    SourceLocation location;
    /// Resolved Python submodule path (from a per-entity or inherited
    /// APIARY_MODULE directive on an enclosing namespace). Empty
    /// when the entity belongs to the top-level module. The .pyi
    /// emitter uses this to decide which `<module>.pyi` file an
    /// entity belongs to (e.g. einsums.linalg, einsums.graph).
    std::optional<std::string> submodule;
    /// Set when the entity is deprecated, by ``[[deprecated]]`` or a Doxygen
    /// ``@deprecated``: the attribute's message, else the tag's note, either
    /// of which may be empty. deprecation_message() gives the text a user sees.
    std::optional<std::string> deprecated;
};

/// @brief A single function parameter.
///
/// Default-value text is captured verbatim from the AST so the emitter can
/// re-emit it as a `py::arg("x") = ...`.
///
/// @note `py_type` and `default_value_py` carry the Python-stub forms — a
/// best-effort translation populated alongside the C++ form. The .pyi
/// emitter consumes these; the C++ emitter ignores them.
/// @brief How a parameter receives its argument.
enum class ParamPassing {
    /// By value (a pointer is a value too).
    Value,
    /// ``T &`` or ``T const &``.
    LvalueRef,
    /// ``T &&``.
    RvalueRef,
};

struct BoundParam {
    /// Parameter name.
    std::string name;
    /// C++ type as written.
    std::string type;
    /// Canonical (typedef-expanded) C++ type, populated alongside
    /// ``type``. Same purpose as ``BoundFunction::return_type_canonical``
    /// — lets the .pyi emitter substitute and resolve through typedef
    /// aliases like ``RuntimeTensor<T>`` ↔ ``GeneralRuntimeTensor<T,
    /// std::allocator<T>>``.
    std::string                type_canonical;
    /// Python-stub form of the type.
    std::string                py_type;
    /// Default-value text as written, or empty.
    std::optional<std::string> default_value;
    /// Python-stub form of the default value.
    std::optional<std::string> default_value_py;
    /// When the default value is one enumerator: its enum's qualified name,
    /// with no leading ``::``. Empty otherwise.
    std::string default_enum;
    /// When the default value is one enumerator: its name. Empty otherwise.
    std::string default_enumerator;
    /// How the parameter is passed.
    ParamPassing passing = ParamPassing::Value;
    /// When the type, its reference and qualifiers removed, is a class: its
    /// canonical spelling. Empty otherwise, and for a type that depends on a
    /// template parameter. report_unbindable_parameters reads it.
    std::string class_type;
    /// For a class_type: no usable copy constructor (deleted, not public, or
    /// not generated), so an argument can only be moved in.
    bool move_only = false;
};

/// @brief The three kinds of C++ template parameter.
enum class TemplateParamKind {
    /// ``typename T``, ``TensorConcept T``.
    Type,
    /// ``size_t Rank``, ``auto V``.
    NonType,
    /// ``template <typename, size_t> typename TT``.
    Template,
};

/// @brief One template parameter, with everything needed to re-declare it.
///
/// Docs mode renders a ``template <...>`` head from these. The emitter keeps
/// binding by the bare names in ``template_param_names``, which stay parallel
/// to a list of these.
struct BoundTemplateParam {
    /// Parameter name; empty for an unnamed parameter.
    std::string                     name;
    /// Which kind of parameter this is.
    TemplateParamKind               kind = TemplateParamKind::Type;
    /// True for a parameter pack (``typename... Args``).
    bool                            is_pack = false;
    /// True for a parameter clang invented for an abbreviated function
    /// template (``void f(auto x)``). It has no spelling of its own.
    bool                            is_implicit = false;
    /// The declared type of a non-type parameter (``size_t``, ``auto``).
    /// Empty for the other kinds.
    std::string                     type;
    /// The type constraint of a type parameter, qualified and with any
    /// explicit arguments (``geom::Scalar``, ``std::convertible_to<int>``).
    /// Empty when unconstrained or for the other kinds.
    std::string                     constraint;
    /// The default argument as written, or empty.
    std::optional<std::string>      default_value;
    /// The parameter list of a template template parameter. Empty for the
    /// other kinds.
    std::vector<BoundTemplateParam> template_params;
};

/// @brief The parts of a function declaration that are not its name, return
/// type, or parameters.
///
/// Docs mode renders these into the declaration so that overloads differing
/// only in a constraint or a specifier stay distinct, and a reader sees the
/// contract (``noexcept``, ``explicit``, ``= delete``) the header states.
struct FunctionSpecifiers {
    /// The trailing requires-clause (``void f(T) requires C<T>``), without the
    /// keyword. Empty when absent.
    std::string trailing_requires_clause;
    /// The exception specification: empty, ``"noexcept"``, or
    /// ``"noexcept(<expr>)"`` for a conditional one.
    std::string noexcept_spec;
    /// ``"constexpr"``, ``"consteval"``, or empty.
    std::string constexpr_spec;
    /// ``"explicit"``, ``"explicit(<expr>)"`` for a conditional one, or empty.
    /// Only constructors and conversion operators carry one.
    std::string explicit_spec;
    /// True when ``virtual`` is written on the declaration. An overrider is
    /// virtual without saying so; this records what the header says.
    bool is_virtual_as_written = false;
    /// True for a method marked ``override``.
    bool is_override = false;
    /// True for a method marked ``final``.
    bool is_final = false;
    /// True for a declaration defaulted on its first declaration (``= default``).
    bool is_defaulted = false;
};

/// @brief A bound public data member (field) of a class.
struct BoundField : BoundEntityCommon {
    /// C++ type of the field.
    std::string type;
    /// Python-stub form of the type.
    std::string py_type;
    /// True for static data members.
    bool        is_static = false;
    /// True for a ``constexpr`` static data member.
    bool        is_constexpr = false;
    /// True when the member's type is const-qualified (``constexpr`` implies it).
    /// Python cannot assign to it, so it binds read-only.
    bool is_const = false;
};

/// @brief A bound class method, constructor, or destructor.
struct BoundMethod : BoundEntityCommon {
    /// C++ return type as written.
    std::string return_type;
    /// Canonical (typedef-expanded) form of the return type. Same role
    /// as ``BoundFunction::return_type_canonical``: the .pyi emitter
    /// substitutes member-template bindings on this and re-resolves so
    /// per-directive overloads emit concrete return types.
    std::string              return_type_canonical;
    /// Python-stub form of the return type.
    std::string              return_py_type;
    /// Parameters of the method.
    std::vector<BoundParam>  params;
    /// True for const-qualified methods.
    bool                     is_const    = false;
    /// Ref-qualifier of the method: empty, `"&"`, or `"&&"`.
    ///
    /// Load-bearing for the same reason @ref is_const is: `T &value() &` and
    /// `T &&value() &&` are distinct overloads that collapse onto one signature
    /// without it, which reads as a duplicate declaration downstream.
    std::string              ref_qualifier;
    /// True for static methods.
    bool                     is_static   = false;
    /// True for virtual methods.
    bool                     is_virtual  = false;
    /// True for member function templates.
    bool                     is_template = false;
    /// Its template parameters (docs mode).
    std::vector<std::string> template_param_names;
    /// Full declarations of the same parameters, parallel to
    /// ``template_param_names`` (docs mode).
    std::vector<BoundTemplateParam> template_param_decls;
    /// The requires-clause of the template head (``template <typename T>
    /// requires C<T>``), as written without the keyword. Empty when absent.
    std::string requires_clause;
    /// True for pure-virtual methods.
    bool                     is_pure_virtual = false;
    /// True if this method is a constructor.
    bool                     is_constructor  = false;
    /// True for a copy constructor, as Clang decides it: ``T(T const &)``,
    /// ``T(T &)``, and either with defaulted further parameters.
    bool is_copy_constructor = false;
    /// True for a move constructor, as Clang decides it: ``T(T &&)``, and
    /// with defaulted further parameters.
    bool is_move_constructor = false;
    /// True if this method is a destructor.
    bool                     is_destructor   = false;
    /// True for a conversion operator (``operator bool()``). Clang does not
    /// count one as an overloaded operator, so ``is_operator`` is false.
    bool                     is_conversion   = false;
    /// True if this method is an operator overload.
    bool                     is_operator     = false;
    /// True if this method is deleted (`= delete`).
    bool                     is_deleted      = false;
    /// Constraint, exception, and specifier parts of the declaration (docs mode).
    FunctionSpecifiers       specifiers;
    /// Symbol IDs of the methods this one directly overrides (from
    /// ``CXXMethodDecl::overridden_methods``). Source of the docs graph's
    /// ``overrides`` edges. Empty for non-overriding methods.
    std::vector<std::string> overridden_ids;

    /// @brief Whether the last parameter is a variadic pack (set by APIARY_VARIADIC_FROM).
    ///
    /// Set by APIARY_VARIADIC_FROM: the last parameter is a pack
    /// expansion whose arity comes from the named template parameter, and
    /// each expanded slot has type ``variadic_element_type``. When emitting
    /// a per-instantiation binding, the pack slot is replaced with N copies
    /// of ``(variadic_element_type, dim_<i>)``.
    bool        has_variadic_pack = false;
    /// Name of the template parameter that supplies the pack arity.
    std::string variadic_from_param;
    /// Element type of each expanded pack slot.
    std::string variadic_element_type;
};

/// @brief A single enumerator within a bound enum.
struct BoundEnumerator {
    /// Enumerator name.
    std::string  name;
    /// The name Python sees, when it differs from ``name`` (a Python keyword
    /// gets a trailing underscore); empty otherwise.
    std::string py_name;
    /// Enumerator integer value.
    std::int64_t value = 0;
    /// Raw doxygen text, or empty.
    std::string  doc;
};

/// @brief A bound enumeration.
struct BoundEnum : BoundEntityCommon {
    /// True for scoped enums (`enum class`).
    bool                         is_scoped = false;
    /// C++ underlying type as written.
    std::string                  underlying_type;
    /// Python-stub form of the underlying type.
    std::string                  underlying_py_type;
    /// The enum's enumerators.
    std::vector<BoundEnumerator> enumerators;
};

/// @brief One concrete template instantiation requested by an @instantiate or
/// @instantiate_as directive.
///
/// The emitter produces both an explicit
/// ``template class Foo<args>;`` declaration and a per-instantiation
/// ``py::class_<Foo<args>>(m, py_name)`` binding block from this.
struct BoundInstantiation {
    /// Python identifier (sanitized or user-supplied).
    std::string py_name;
    /// Type arguments ready to paste between < and >, e.g. "float, 2".
    std::string type_args;
};

/// @brief One logical Python-facing entry on a free function or method.
///
/// Computed by a post-IR pass (PythonOverloads.hpp) that groups raw
/// BoundInstantiation entries according to the merge rules pybind11
/// expects:
///
///   * NonTemplate          — function has no templates; one m.def, one stub
///   * SingleInstantiation  — one instantiation with this py_name; one m.def
///   * DtypeDispatcher      — N instantiations sharing arg signature, only
///                            return type varies; collapse into one m.def
///                            taking ``dtype="..."`` kwarg
///   * TemplateKwargsDispatcher
///                          — 2^N instantiations from APIARY_INSTANTIATE_BOOLS
///                            collapse into one m.def with N bool kwargs
///   * OverloadSet          — multiple instantiations with the same py_name
///                            that DON'T merge into a dispatcher; pybind11
///                            picks at runtime via overload resolution
///
/// @note Both the C++ emitter and the .pyi emitter consume this view so the
/// merge rules live in one place.
struct PythonOverload {
    /// @brief How the instantiations merge into a Python-facing entry.
    enum class Kind : std::uint8_t {
        /// Function has no templates; one m.def, one stub.
        NonTemplate,
        /// One instantiation with this py_name; one m.def.
        SingleInstantiation,
        /// N instantiations sharing arg signature, only return type varies; one m.def with ``dtype`` kwarg.
        DtypeDispatcher,
        /// 2^N instantiations from APIARY_INSTANTIATE_BOOLS; one m.def with N bool kwargs.
        TemplateKwargsDispatcher,
        /// Multiple instantiations with the same py_name resolved at runtime by pybind11.
        OverloadSet,
    };

    /// Which merge rule applies to this entry.
    Kind        kind = Kind::NonTemplate;
    /// Python name of this entry.
    std::string py_name;

    /// @brief Indices into the owning entity's `instantiations` vector for this entry.
    ///
    /// Empty for NonTemplate (which uses the function itself directly).
    std::vector<std::size_t> instantiation_indices;

    /// @brief For DtypeDispatcher: the C++ scalar type each instantiation contributes.
    ///
    /// Parallel to instantiation_indices.
    std::vector<std::string> dtype_values;
    /// For DtypeDispatcher: the picked default dtype string (e.g. "float64").
    std::string              default_dtype;

    /// For TemplateKwargsDispatcher: parallel to f.template_kwargs.
    std::vector<std::string> kwarg_names;
    /// For TemplateKwargsDispatcher: each kwarg's Python default, parallel
    /// to ``kwarg_names``.
    std::vector<bool>        kwarg_defaults;
};

/// @brief A property aggregated from @getter / @setter directives on class methods.
///
/// Computed by a post-IR pass (Properties.hpp) that walks
/// BoundClass.methods. The .pyi emitter consumes this directly; the
/// pybind11 C++ emitter still derives the same merge inline (kept
/// separate to avoid churning the working emit code).
struct BoundProperty {
    /// Python attribute name from @getter("name").
    std::string py_name;
    /// Getter's C++ return type, ref/cv stripped.
    std::string type;
    /// Python form (translated from type).
    std::string py_type;
    /// Doxygen text from getter.
    std::string doc;
    /// True when a matching @setter exists.
    bool        has_setter = false;
    /// @brief Index into BoundClass.methods for the getter.
    std::size_t getter_index = 0;
    /// @brief Index into BoundClass.methods for the setter.
    /// @note Valid only when has_setter is true.
    std::size_t setter_index = 0;
};

/// @brief A bound class or struct, with its members and nested entities.
/// @brief How a class pickles (APIARY_PICKLE): the two functions it names,
/// found by the Visitor.
struct BoundPickle {
    /// What makes the state: a const member function taking nothing
    /// (``value.to_state()``), or a free function taking the object
    /// (``ns::to_state(value)``), qualified as found.
    std::string to_state;
    bool        to_state_is_member = false;
    /// What makes an object from the state: a static member function
    /// (``Class::from_state(state)``) or a free function, qualified as found.
    std::string from_state;
    bool        from_state_is_member = false;
    /// ``to_state``'s return type, and its Python form; written in terms of
    /// the class's own template parameters for a class template.
    std::string state_type;
    std::string state_py_type;
};

struct BoundClass : BoundEntityCommon {
    /// True for class templates.
    bool is_template = false;
    /// True for annotated classes seen in headers OUTSIDE the current
    /// module's source filter. Captured purely for cross-module name
    /// resolution in the .pyi emitter — the C++ emitter ignores them
    /// (their bindings live in the owning module's TU).
    bool                            is_external = false;
    /// Template parameter names, e.g. ["T", "rank"] for ``template <typename T, size_t rank>``.
    std::vector<std::string>        template_param_names;
    /// Full declarations of the same parameters, parallel to ``template_param_names``.
    std::vector<BoundTemplateParam> template_param_decls;
    /// The requires-clause of the template head (``template <typename T>
    /// requires C<T>``), as written without the keyword. Empty when absent.
    std::string requires_clause;
    /// True for a class marked ``final``.
    bool                            is_final = false;
    /// What APIARY_ITERATOR_STD's ``begin`` iterator dereferences to, without
    /// reference or const (``T`` for a ``T *``), as the class spells it; empty
    /// when Clang cannot tell, as for an ``auto`` return in a class template.
    std::string iterator_element_type;
    /// Base class names.
    std::vector<std::string>        bases;
    /// The same bases with their types canonical, parallel to ``bases``: a
    /// template argument that names this class's own template parameter reads
    /// ``type-parameter-0-N``, as it does in the canonical types of its methods.
    std::vector<std::string> bases_canonical;
    /// Symbol IDs of the public base classes, parallel to ``bases``. Each is
    /// the base's ``c++:<USR>`` (empty when the base type has no resolvable
    /// record, e.g. a dependent or external base). Source of the docs graph's
    /// ``inheritsFrom`` edges.
    std::vector<std::string>        base_ids;
    /// Bound constructors.
    std::vector<BoundMethod>        ctors;
    /// Bound methods.
    std::vector<BoundMethod>        methods;
    /// Bound public fields.
    std::vector<BoundField>         fields;
    /// Nested enums.
    std::vector<BoundEnum>          nested_enums;
    /// Nested classes.
    std::vector<BoundClass>         nested_classes;
    /// Requested template instantiations.
    std::vector<BoundInstantiation> instantiations;
    /// @getter/@setter pairs collapsed into properties. Computed by the
    /// post-IR pass in Properties.hpp; empty until the pass has run.
    std::vector<BoundProperty> properties;
    /// APIARY_PICKLE, resolved; empty when the class does not pickle.
    std::optional<BoundPickle> pickle;
    /// Bound with py::smart_holder under pybind11: an APIARY_TRAMPOLINE class
    /// and every bound class in its hierarchy (prepare_trampolines).
    bool smart_holder = false;
    /// For an APIARY_TRAMPOLINE class, the exposed virtual methods it inherits
    /// from bound bases that are not class templates and does not override
    /// itself; its trampoline overrides them along with its own.
    std::vector<BoundMethod> inherited_virtuals;
};

/// @brief A bound free function.
struct BoundFunction : BoundEntityCommon {
    /// C++ return type as written.
    std::string return_type;
    /// Canonical (typedef-expanded) form of the return type. For
    /// per-instantiation .pyi emission we substitute and look up the
    /// canonical form so a function returning the typedef alias
    /// ``RuntimeTensor<T>`` resolves to the same Python class as the
    /// underlying ``GeneralRuntimeTensor<T, std::allocator<T>>``.
    std::string             return_type_canonical;
    /// Python-stub form of the return type.
    std::string             return_py_type;
    /// Parameters of the function.
    std::vector<BoundParam> params;
    /// True for function templates.
    bool                    is_template = false;
    /// True if this function is deleted (``= delete``).
    bool                    is_deleted = false;
    /// Constraint, exception, and specifier parts of the declaration (docs mode).
    FunctionSpecifiers      specifiers;
    /// Names of the function template's template parameters (e.g.
    /// ``["AType", "BType", "CType"]`` for
    /// ``template <BasicTensorConcept AType, …>``). Used by the emitter
    /// to substitute concrete types from per-instantiation type_args
    /// into return/parameter types when emitting a static_cast<>
    /// to disambiguate overloads.
    std::vector<std::string> template_param_names;
    /// Full declarations of the same parameters, parallel to
    /// ``template_param_names``.
    std::vector<BoundTemplateParam> template_param_decls;
    /// The requires-clause of the template head (``template <typename T>
    /// requires C<T>``), as written without the keyword. Empty when absent.
    std::string requires_clause;
    /// Python kwarg names for the leading bool template parameters,
    /// from ``APIARY_TEMPLATE_KWARGS``. Empty for functions
    /// without that directive. The emitter generates a runtime
    /// dispatcher with these as keyword-only arguments when non-empty.
    std::vector<std::string> template_kwargs;
    /// The Python default of each kwarg, parallel to ``template_kwargs``:
    /// the value of the matching template parameter's default argument
    /// (``template <bool ComputeEigenvectors = true, ...>``), or false when
    /// it has none.
    std::vector<bool> template_kwarg_defaults;
    /// One per ``APIARY_INSTANTIATE_AS`` directive on a templated
    /// free function. Empty for non-templated functions and for templated
    /// functions without explicit instantiation directives (those skip
    /// emission with a TODO comment).
    std::vector<BoundInstantiation> instantiations;
    /// Logical Python-facing entries for this function, computed by a
    /// post-IR pass (see PythonOverloads.hpp). The C++ emitter dispatches
    /// on each entry's `kind` to choose dispatcher style; the .pyi
    /// emitter renders one `def` (with `@overload` decorators if needed)
    /// per entry. Empty when the pass hasn't run yet.
    std::vector<PythonOverload> python_overloads;
};

/// @brief A typedef / using-alias.
///
/// Captured in docs mode so the C++ reference can
/// emit a ``cpp:type`` declaration — which makes references to the alias
/// (e.g. ``einsums::blas::int_t`` in a function signature) resolve instead of
/// dangling. `underlying_type` is the aliased type as written.
struct BoundTypedef : BoundEntityCommon {
    /// The aliased type as written.
    std::string              underlying_type;
    /// True for alias templates.
    bool                     is_template = false;
    /// Template parameter names for alias templates.
    std::vector<std::string> template_param_names;
    /// Full declarations of the same parameters.
    std::vector<BoundTemplateParam> template_param_decls;
    /// The requires-clause of the template head (``template <typename T>
    /// requires C<T>``), as written without the keyword. Empty when absent.
    std::string requires_clause;
};

/// @brief A standard container bound opaquely, from a type alias marked
/// APIARY_OPAQUE: a Python class of its own, the same object on both sides,
/// in place of a copy to and from a list or dict.
struct BoundOpaque : BoundEntityCommon {
    enum class Kind {
        Vector,      ///< ``std::vector``: bind_vector, a MutableSequence
        Map,         ///< ``std::map`` / ``std::unordered_map``: bind_map, a MutableMapping
        Unsupported, ///< anything else; reported, and not bound
    };
    Kind kind = Kind::Unsupported;
    /// The aliased type, as written (for messages).
    std::string aliased_type;
    /// The C++ spellings of the type that the stub writes as this class: the
    /// alias's qualified name, the aliased type as written, and canonically.
    std::vector<std::string> spellings;
    /// Python types of the map's key (empty for a vector) and of the elements.
    std::string key_py_type;
    std::string value_py_type;
};

/// @brief A C++20 concept.
///
/// Captured in docs mode for ``cpp:concept`` declarations.
struct BoundConcept : BoundEntityCommon {
    /// Template parameter names of the concept.
    std::vector<std::string> template_param_names;
    /// Full declarations of the same parameters.
    std::vector<BoundTemplateParam> template_param_decls;
};

/// @brief A documented preprocessor macro.
///
/// Macros are not AST declarations, so these
/// are gathered by a raw-text scan of the module header for a doc comment
/// immediately preceding a ``#define`` (docs mode only). Rendered as
/// ``c:macro`` in the C++ reference.
struct BoundMacro : BoundEntityCommon {
    /// True for function-like macros.
    bool                     is_function_like = false;
    /// Parameter names for function-like macros.
    std::vector<std::string> params;
};

/// @brief One argument of a variable's initializer call.
///
/// Carries the argument twice: as written, which is what a human reads, and
/// as a value when the expression is a constant apiary can fold. A generator
/// that wants the declared name or default of a descriptor-style variable
/// reads @ref value_kind and the matching member; anything it cannot fold (a
/// function pointer, a call, a dependent expression) leaves `value_kind`
/// empty, which is the honest answer rather than a stringified guess.
struct BoundInitArg {
    /// The callee's parameter name, when the callee is a known function.
    std::string name;
    /// The argument as written, or empty for one left to its default.
    std::string expr;
    /// True when the caller wrote nothing and the declared default applies.
    bool        is_default = false;

    /// One of "string", "int", "float", "bool", or empty when the argument
    /// is not a constant this tool can evaluate.
    std::string value_kind;
    std::string string_value;
    long long   int_value   = 0;
    double      float_value = 0.0;
    bool        bool_value  = false;
};

/// @brief A variable's initializer, when it is a call.
///
/// Only the call form is recorded: it is the one that carries structured
/// facts (a factory's arguments), where an arbitrary expression carries only
/// text.
struct BoundInitializer {
    /// True when the initializer is a function or factory call.
    bool                      is_call = false;
    /// Qualified name of the function called.
    std::string               callee;
    /// Explicit or deduced template arguments of the callee.
    std::vector<std::string>  template_args;
    /// The call's arguments, in declaration order.
    std::vector<BoundInitArg> args;
};

/// @brief A namespace-scope variable (docs mode only).
///
/// Captured so that declarative, data-driven headers - a table of option
/// descriptors, a set of named constants - can be read by a generator without
/// a second parser. The initializer is recorded structurally when it is a
/// call, which is what makes a factory-declared entity legible.
struct BoundVariable : BoundEntityCommon {
    /// The declared type as written.
    std::string              type;
    /// The same type after canonicalization.
    std::string              type_canonical;
    /// The type declaring the variable's name, which for an array or a
    /// function pointer sits inside it: `char ETN_MAGIC[8]`.
    std::string              declarator;
    /// Template arguments of the type, when it names a class template
    /// specialization: `ConfigOption<std::string>` yields `std::string`.
    std::vector<std::string> type_template_args;

    bool is_constexpr = false;
    bool is_inline    = false;
    bool is_const     = false;

    /// True for variable templates (``template <typename T> constexpr bool IsComplexV``).
    bool                            is_template = false;
    /// Template parameter names for variable templates.
    std::vector<std::string>        template_param_names;
    /// Template parameters as declared, for the C++ reference's ``template <...>``.
    std::vector<BoundTemplateParam> template_param_decls;
    /// The requires-clause of the template head, if any.
    std::string                     requires_clause;

    /// How the variable was initialized. See @ref BoundInitializer.
    BoundInitializer initializer;
};

/// @brief The full IR for one bound module.
struct Module {
    /// Bound classes and structs.
    std::vector<BoundClass>    classes;
    /// Bound free functions.
    std::vector<BoundFunction> functions;
    /// Bound enums.
    std::vector<BoundEnum>     enums;
    /// Bound typedefs / aliases (docs mode only).
    std::vector<BoundTypedef>  typedefs;
    /// Bound concepts (docs mode only).
    std::vector<BoundConcept>  concepts;
    /// Bound macros (docs mode only).
    std::vector<BoundMacro>    macros;
    /// Bound namespace-scope variables (docs mode only).
    std::vector<BoundVariable> variables;
    /// Containers bound opaquely (APIARY_OPAQUE type aliases).
    std::vector<BoundOpaque> opaques;
};

/// @brief Produce a deterministic textual dump of the IR.
///
/// For golden-output testing and diagnostics. Phase 3's emitter produces the
/// actual pybind11 C++; this function exists so Phase 2 has something testable.
///
/// @param module_ The IR module to dump.
/// @return The textual dump.
std::string dump(Module const &module_);

/// @brief Totals of a module's classes and enums, nested ones included.
struct EntityCounts {
    /// Classes, at any depth of nesting.
    std::size_t classes = 0;
    /// Enums, at namespace scope and nested in classes at any depth.
    std::size_t enums = 0;
};

/// @brief Count the module's classes and enums, nested ones included.
/// @param module_ The IR module to count.
/// @return The totals.
EntityCounts count_entities(Module const &module_);

/// @brief The text a deprecated entity's stub decorator and runtime warning
///        both carry: its message, or ``"<name> is deprecated."`` without one.
/// @param e A deprecated entity (``e.deprecated`` is set).
/// @return The message.
std::string deprecation_message(BoundEntityCommon const &e);

/// @brief Parse a protocol directive's ``key = value, ...`` payload.
/// @param payload The directive's text. Whitespace around keys and values is
///        trimmed, and a comma inside ``<>`` does not split.
/// @return The values by key.
std::map<std::string, std::string> parse_kv_payload(std::string const &payload);

/// @brief Whether the class's APIARY_NOCOPY or APIARY_NOMOVE leaves this
///        constructor out of the binding, and so out of the stub.
/// @param cls The class @p ctor belongs to.
/// @param ctor One of @p cls's constructors.
/// @return True for a copy constructor under APIARY_NOCOPY, or a move
///         constructor under APIARY_NOMOVE.
bool left_out_by_nocopy_nomove(BoundClass const &cls, BoundMethod const &ctor);

} // namespace apiary
