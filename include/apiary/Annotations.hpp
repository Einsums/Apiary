//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#pragma once

// APIARY_* — Python binding annotation macros.
//
// These macros tag C++ declarations with metadata for the apiary
// codegen tool (see tools/apiary). Under Clang (and Clang-based
// drivers like ``icpx`` that define ``__clang__``), they expand to
// ``[[clang::annotate("apiary:...")]]`` which the tool reads from
// the AST. Under GCC the same C++11 attribute would emit a noisy
// ``-Wattributes`` for every site ("scoped attribute directive ignored"),
// so the macro collapses to nothing there. The codegen still sees the
// attribute because the libtooling driver behind ``apiary`` is
// libclang and always defines ``__clang__``; production GCC builds carry
// no overhead and no warnings.
//
// Placement: each macro is a C++11 attribute and goes between the
// class-key and the class name (or before the function return type).
// Multiple macros stack:
//
//     class APIARY_EXPOSE
//           APIARY_RENAME("PyTensor")
//           APIARY_HOLDER(std::shared_ptr)
//     Tensor { ... };
//
//     APIARY_EXPOSE
//     APIARY_RVP(reference_internal)
//     int Tensor::do_thing(int x);
//
// Every macro builds an ``"apiary:<directive>[:<args>]"`` payload
// via adjacent string-literal concatenation, which the codegen tool
// splits on ``:`` to recover the directive and arguments.

// ---------------------------------------------------------------------------
// Implementation detail
// ---------------------------------------------------------------------------

/// @brief Expand a payload to a Clang annotate attribute; a no-op on non-Clang compilers.
/// @param payload string literal payload appended after the ``apiary:`` prefix
#if defined(__clang__)
#    define APIARY_DETAIL_ANNOTATE(payload) [[clang::annotate("apiary:" payload)]]
#else
#    define APIARY_DETAIL_ANNOTATE(payload) /* no-op on non-Clang compilers */
#endif

// ---------------------------------------------------------------------------
// Exposure
// ---------------------------------------------------------------------------

/// @brief Mark a declaration for binding. Without this, the codegen tool ignores it.
#define APIARY_EXPOSE APIARY_DETAIL_ANNOTATE("expose")

/// @brief Suppress binding for a declaration that would otherwise be exposed.
/// @note For example, an inherited member from a base flagged APIARY_EXPOSE.
#define APIARY_HIDE APIARY_DETAIL_ANNOTATE("hide")

// ---------------------------------------------------------------------------
// Naming and placement
// ---------------------------------------------------------------------------

/// @brief Override the Python identifier used for the binding.
/// @param py_name string literal naming the Python identifier
#define APIARY_RENAME(py_name) APIARY_DETAIL_ANNOTATE("rename:" py_name)

/// @brief Place the binding inside a Python submodule (e.g. "tensor", "linalg").
/// @param submodule string literal naming the target submodule
#define APIARY_MODULE(submodule) APIARY_DETAIL_ANNOTATE("module:" submodule)

// ---------------------------------------------------------------------------
// Class options
// ---------------------------------------------------------------------------

/// @brief Override the pybind11 holder type. Default is std::unique_ptr.
/// @note Under nanobind, ``std::shared_ptr`` and ``std::unique_ptr`` need no holder
/// (its smart-pointer casters work for any bound class), and any other holder is
/// refused with the ``unsupported-on-target`` diagnostic.
/// @param ... the holder type, e.g. ``APIARY_HOLDER(std::shared_ptr)``
#define APIARY_HOLDER(...) APIARY_DETAIL_ANNOTATE("holder:" #__VA_ARGS__)

/// @brief Let Python subclasses override the class's virtual methods.
///
/// Apiary generates the trampoline class (an override of each exposed virtual
/// method that calls into Python when a subclass defines it), so a C++ caller
/// holding the object reaches the Python method. It covers the class's own
/// exposed virtuals and those of its bound bases that are not class templates.
/// An abstract class becomes constructible from Python, as a subclass that
/// implements its pure virtuals; every pure virtual must be exposed
/// (``trampoline-abstract`` otherwise).
///
/// Under pybind11 the class is held by ``py::smart_holder``, as is every bound
/// class it shares a hierarchy with (pybind11 does not mix it with the default
/// ``std::unique_ptr``), so C++ can keep a Python subclass's object, through a
/// ``std::shared_ptr`` or ``std::unique_ptr``, after Python lets go of it;
/// such a class cannot also name an APIARY_HOLDER. Under nanobind, keep one
/// through a ``std::shared_ptr``.
///
/// An exception raised by a Python override reaches the C++ caller as the
/// library's Python-error exception; in a ``noexcept`` virtual that ends the
/// program.
#define APIARY_TRAMPOLINE APIARY_DETAIL_ANNOTATE("trampoline")

/// @brief Enable the pybind11 buffer protocol for this class (required for NumPy
/// zero-copy interop on tensor types).
/// @note Implied by APIARY_BUFFER_FROM and APIARY_BUFFER_PROTOCOL_STD, which are what
/// actually export a buffer; on its own it only flips the pybind11 class option, and
/// under nanobind it does nothing.
#define APIARY_BUFFER_PROTOCOL APIARY_DETAIL_ANNOTATE("buffer_protocol")

/// @brief Designate a free function (or static member) that takes the bound type
/// and returns ``py::buffer_info`` describing its memory layout.
///
/// The codegen wraps the call in a ``.def_buffer([](T &self) { return
/// helper(self); })`` lambda. The helper is your responsibility — it has
/// to know the concrete instantiation's element type, rank, and stride
/// representation, and produce a valid buffer_info.
///
/// @code
///     namespace einsums::pybuf {
///         template <typename T, size_t N, typename A>
///         pybind11::buffer_info make(GeneralTensor<T, N, A> &t);
///     }
///
///     APIARY_BUFFER_PROTOCOL
///     APIARY_BUFFER_FROM(einsums::pybuf::make)
///     struct GeneralTensor { ... };
/// @endcode
///
/// @note pybind11 only, since the helper is written against pybind11's API; under
/// nanobind it is refused with the ``unsupported-on-target`` diagnostic. Prefer
/// APIARY_BUFFER_PROTOCOL_STD, which works under both.
/// @param ... the helper function name
#define APIARY_BUFFER_FROM(...) APIARY_DETAIL_ANNOTATE("buffer_from:" #__VA_ARGS__)

// ---------------------------------------------------------------------------
// Plan C protocols — codegen-emitted Python protocol bindings (buffer,
// iterator, subscript) from pure-C++ helpers + neutral types in
// Einsums/Python/Protocol.hpp. The directive carries every metadatum the
// codegen needs to emit the entire backend-specific lambda; user-side
// helpers see only neutral types in their signatures.
// ---------------------------------------------------------------------------

/// @brief Standard-layout buffer protocol. The codegen emits a per-backend
/// buffer exporter (a .def_buffer lambda under pybind11, a bf_getbuffer type
/// slot under nanobind) that describes the object's memory from the named
/// member functions on the bound class. Either way memoryview(), numpy.asarray()
/// and numpy.array() see the memory zero copy, and it implies
/// APIARY_BUFFER_PROTOCOL.
///
/// All four method names are required. ``element_type`` names the class
/// template parameter that gives the element type; the codegen substitutes
/// it per instantiation when emitting the format string and sizeof().
///
/// @code
///   template <typename T, typename Alloc>
///   APIARY_EXPOSE
///   APIARY_BUFFER_PROTOCOL_STD(
///       data = data, rank = rank, dim = dim, stride = stride,
///       element_type = T)
///   struct GeneralRuntimeTensor { ... };
/// @endcode
///
/// The named methods must satisfy:
///   - ``T*       data();``     // pointer to first element
///   - ``size_t   rank() const;``
///   - ``size_t   dim(int) const;``     // dim along an axis
///   - ``size_t   stride(int) const;``  // stride in **element units**
///
/// @note Stride conversion to byte units happens inside the codegen lambda.
/// @param ... ``key = value`` assignments naming data, rank, dim, stride, and element_type
#define APIARY_BUFFER_PROTOCOL_STD(...) APIARY_DETAIL_ANNOTATE("buffer_protocol_std:" #__VA_ARGS__)

/// @brief Standard iterator protocol. The codegen emits a per-backend
/// __iter__ binding that returns a Python iterator over the half-open
/// range [begin(), end()). User-side methods stay STL-style; no
/// pybind11 in their signatures.
///
/// All values name member functions that satisfy the standard
/// LegacyForwardIterator (or stronger) requirements:
///   - ``Iter begin();``
///   - ``Iter end();``
///
/// @code
///   template <typename T, typename Alloc>
///   APIARY_EXPOSE
///   APIARY_ITERATOR_STD(begin = begin, end = end)
///   struct GeneralRuntimeTensor {
///       Iter begin();   // pure C++
///       Iter end();
///   };
/// @endcode
///
/// @note The Python iterator borrows a reference to the underlying object
/// (keep_alive<0, 1>) so iteration is safe across the parent's lifetime.
/// @param ... ``key = value`` assignments naming the begin and end member functions
#define APIARY_ITERATOR_STD(...) APIARY_DETAIL_ANNOTATE("iterator_std:" #__VA_ARGS__)

/// @brief Standard index protocol — scalar reads/writes via __getitem__/__setitem__.
///
/// The codegen emits per-backend lambdas dispatching on Python type
/// (int, tuple, slice, Ellipsis), normalizing negative indices, bounds-checking,
/// and calling the user's pure-C++ helpers.
///
///   element_type — the class template parameter naming the scalar type
///   rank         — member function returning the tensor's runtime rank
///   dim          — member function (size_t i) → size_t (axis size)
///   at_element   — T   (std::vector<int64_t> const &idx) const
///   set_element  — void(std::vector<int64_t> const &idx, T value)
///
/// Optional, for slicing to views:
///
///   at_view      — ViewType(std::vector<SliceSpec> const &specs) const
///   view_type    — the bound type at_view returns
///   slice_spec   — the SliceSpec type at_view takes; default einsums::SliceSpec.
///                  Any struct with its members works: an enum ``Kind`` of
///                  ``Index``, ``Range`` and ``Full``, ``kind``, and int64
///                  ``index``, ``start``, ``stop`` and ``step``.
///
/// @code
///   template <typename T, typename Alloc>
///   APIARY_EXPOSE
///   APIARY_INDEX_PROTOCOL_STD(
///       element_type = T, rank = rank, dim = dim,
///       at_element = at_element, set_element = set_element)
///   struct GeneralRuntimeTensor {
///       T    at_element(std::vector<int64_t> const &) const;
///       void set_element(std::vector<int64_t> const &, T);
///   };
/// @endcode
///
/// Python:
///   t[5]            → scalar (rank-1 tensor)
///   t[0, 1]         → scalar (full int-indexing)
///   t[5] = 1.0      → write scalar
///   t[0, 1] = 2.0   → write scalar
///
/// With at_view and view_type, also:
///   t[1]            → view collapsing axis 0 (rank > 1)
///   t[1:3], t[::-1] → view sliced along axis 0
///   t[:, 0], t[...] → view from a mixed tuple / the whole tensor
///
/// @note Negative indices ("t[-1]") are normalized to positive against the dim
/// before being passed to user helpers. Out-of-range raises IndexError.
/// @warning Assignment through a slice (``t[1:3] = ...``) is not emitted; only
/// full integer indices can be written. Without at_view, a slice or partial index
/// raises TypeError.
/// @param ... ``key = value`` assignments naming element_type, rank, dim, at_element, set_element,
///            and optionally at_view, view_type and slice_spec
#define APIARY_INDEX_PROTOCOL_STD(...) APIARY_DETAIL_ANNOTATE("index_protocol_std:" #__VA_ARGS__)

/// @brief Register a one-way implicit conversion from ``Source`` to the annotated class.
///
/// Emits ``py::implicitly_convertible<Source, Class>()``
/// after the class definition. Useful for ergonomic factory ctors:
///
/// @code
///     APIARY_EXPOSE
///     APIARY_IMPLICIT_FROM(int)
///     class Tensor { Tensor(int n); ... };  // can call Python f(t=42)
/// @endcode
///
/// @param ... the source type to convert from
#define APIARY_IMPLICIT_FROM(...) APIARY_DETAIL_ANNOTATE("implicit_from:" #__VA_ARGS__)

/// @brief Allow Python instances to carry arbitrary attributes (py::dynamic_attr()).
#define APIARY_DYNAMIC_ATTR APIARY_DETAIL_ANNOTATE("dynamic_attr")

/// @brief Skip generation of the copy constructor binding.
#define APIARY_NOCOPY APIARY_DETAIL_ANNOTATE("nocopy")

/// @brief Skip generation of the move constructor binding.
#define APIARY_NOMOVE APIARY_DETAIL_ANNOTATE("nomove")

/// @brief Bind a class field as read-only (``def_readonly``).
/// @note Without this, fields marked APIARY_EXPOSE bind read-write, except const
/// ones (``constexpr`` included), which always bind read-only. A static data member
/// binds as a class attribute (``def_readonly_static`` / ``def_readwrite_static``).
#define APIARY_READONLY APIARY_DETAIL_ANNOTATE("readonly")

/// @brief Mark a class as a Python exception type rather than a regular bound class.
///
/// The codegen emits ``py::register_exception<T>(m, "name")`` (pybind11) or
/// ``nb::exception<T>(m, "name")`` (nanobind) instead of a class_<T>. Both
/// need only a ``what()`` returning the message.
///
/// @code
///     class APIARY_EXPOSE
///           APIARY_EXCEPTION
///           TensorError : public std::exception { ... };
/// @endcode
///
/// Subsequent ``raise einsums.TensorError(...)`` from Python (or
/// ``throw einsums::TensorError("...")`` from C++) crosses the boundary cleanly.
#define APIARY_EXCEPTION APIARY_DETAIL_ANNOTATE("exception")

/// @brief Give the class a Python ``__repr__`` from its C++ text form.
///
/// The text comes from ``operator<<(std::ostream &, T const &)`` when the class
/// has one, else from ``to_string(T const &)`` (found by ADL, or
/// ``std::to_string``); a class with neither fails to compile with a message
/// saying so. The choice is made by the compiler, per template instantiation.
///
/// @code
///     struct APIARY_EXPOSE APIARY_REPR Point { double x, y; };
///     std::ostream &operator<<(std::ostream &, Point const &);
/// @endcode
#define APIARY_REPR APIARY_DETAIL_ANNOTATE("repr")

/// @brief Give the class a Python ``__repr__`` from a named function.
///
/// ``fn`` is a member function, called as ``self.fn()``, or a free function
/// taking the object, called as ``fn(self)`` (always, when the name is
/// qualified); either returns something a ``std::string`` can be built from.
///
/// @code
///     struct APIARY_EXPOSE APIARY_REPR_FROM(describe) Shape {
///         std::string describe() const;
///     };
/// @endcode
/// @param fn the function's name
#define APIARY_REPR_FROM(fn) APIARY_DETAIL_ANNOTATE("repr_from:" #fn)

/// @brief Make the class picklable, from two functions that save and restore its state.
///
/// ``to_state`` makes the state: a const member function taking nothing, or a
/// function taking the object. ``from_state`` makes an object from it: a
/// static member function, or a function taking the state. The state is
/// anything the binding converts to and from Python (a tuple, a dict, a
/// string, a bound class). Apiary looks both up from the class, so a
/// misspelled name is an error (``unresolved-pickle``), and the stub types the
/// state with what ``to_state`` returns.
///
/// A subclass, bound from C++ or written in Python, that only inherits the
/// two methods raises ``TypeError`` rather than quietly saving its base's
/// state and losing its own. Give it ``__getstate__`` and ``__setstate__`` of
/// its own, which may call these through ``super()`` (or, from C++, an
/// APIARY_PICKLE).
///
/// @code
///     struct APIARY_EXPOSE APIARY_PICKLE(state, from_state) Point {
///         double x, y;
///         std::tuple<double, double> state() const { return {x, y}; }
///         static Point from_state(std::tuple<double, double> const &s);
///     };
/// @endcode
/// @param to_state the function that makes the state
/// @param from_state the function that makes an object from it
#define APIARY_PICKLE(to_state, from_state) APIARY_DETAIL_ANNOTATE("pickle:" #to_state "," #from_state)

/// @brief Give the class ``__copy__`` and ``__deepcopy__``, from its C++ copy constructor.
///
/// ``copy.copy`` and ``copy.deepcopy`` then copy the object as C++ does: a
/// member the copy constructor shares (a ``std::shared_ptr``) is shared by
/// both copies. A subclass that only inherits them is refused, as with
/// APIARY_PICKLE. Opt-in,
/// because whether a class can be copied is not something Apiary can see: a
/// class holding a ``std::vector<std::unique_ptr<T>>`` looks copyable and is
/// not.
#define APIARY_COPY APIARY_DETAIL_ANNOTATE("copy")

/// @brief Make every parameter of a function, method or constructor
/// positional-only (``/`` in the stub), which is all C++ itself promises.
///
/// The codegen emits ``py::pos_only()`` after the last argument (pybind11) or
/// leaves the arguments unnamed (nanobind, which reads that as positional-only).
#define APIARY_POS_ONLY APIARY_DETAIL_ANNOTATE("pos_only")

/// @brief Replace the rendered Python signature of a function, method or
/// constructor, for when type translation gets it wrong.
///
/// The text is the parameter list and return annotation as Python writes
/// them, without ``self``: ``APIARY_SIGNATURE("(x: int, /) -> Tensor")``. The
/// stub uses it verbatim (adding ``self`` to a method), and under nanobind it
/// becomes the runtime signature too (``nb::sig``); pybind11 has no
/// equivalent, so there it changes the stub only.
/// @param text the signature, a string literal
#define APIARY_SIGNATURE(text) APIARY_DETAIL_ANNOTATE("signature:" text)

/// @brief Bind a standard container opaquely, on a type alias that names it.
///
/// The container becomes a Python class named for the alias, and the same
/// object on both sides: a ``std::vector<int> &`` argument that Python changes
/// is changed in C++, where without this it is copied to and from a list. It
/// covers every use of the type in the module. ``std::vector`` binds as a
/// ``MutableSequence`` (``bind_vector``), ``std::map`` and
/// ``std::unordered_map`` as a ``MutableMapping`` (``bind_map``); a list or
/// dict is still accepted where one is expected.
///
/// @code
///     using IntVector APIARY_EXPOSE APIARY_OPAQUE = std::vector<int>;
/// @endcode
#define APIARY_OPAQUE APIARY_DETAIL_ANNOTATE("opaque")

/// @brief Bind an enum of bit flags as a Python ``enum.Flag``.
///
/// Members combine with ``|``, ``&`` and ``~`` in Python, and a combination
/// reaches C++ as its integer value cast to the enum. The codegen emits
/// ``py::native_enum<E>(m, "name", "enum.Flag")`` (pybind11) or
/// ``nb::enum_<E>(m, "name", nb::is_flag())`` (nanobind), and the stub
/// declares the class an ``enum.Flag``.
///
/// @code
///     enum class APIARY_EXPOSE APIARY_FLAG Access : unsigned {
///         None = 0, Read = 1, Write = 2, Execute = 4,
///     };
/// @endcode
#define APIARY_FLAG APIARY_DETAIL_ANNOTATE("flag")

/// @brief Force-skip emission of base-class arguments to ``py::class_<>``.
///
/// @note Usually unnecessary: by default the emitter only forwards bases that
/// are themselves bound in this run, so unbound internal bases are
/// silently dropped. Use this directive only when you want to explicitly
/// hide a bound base from the Python class hierarchy.
#define APIARY_NO_BASES APIARY_DETAIL_ANNOTATE("no_bases")

// ---------------------------------------------------------------------------
// Method and free-function options
// ---------------------------------------------------------------------------

/// @brief Override return_value_policy. Argument is the unqualified policy name.
/// @param policy the unqualified policy name, e.g. ``APIARY_RVP(reference_internal)``
#define APIARY_RVP(policy) APIARY_DETAIL_ANNOTATE("rvp:" #policy)

/// @brief Emit py::keep_alive<nurse, patient>() for this call.
/// @param nurse index of the object kept alive
/// @param patient index of the object whose lifetime is tied to the nurse
#define APIARY_KEEP_ALIVE(nurse, patient) APIARY_DETAIL_ANNOTATE("keep_alive:" #nurse ":" #patient)

/// @brief Wrap the call in py::call_guard<py::gil_scoped_release>().
#define APIARY_RELEASE_GIL APIARY_DETAIL_ANNOTATE("release_gil")

/// @brief Keep pybind11's ordered overload search for this function's Python name.
///
/// Under pybind11, a name with four or more instantiations is bound as one entry that picks the
/// instantiation from the exact types of its class-typed arguments, falling back to the ordered
/// search on a miss. This opts a function out.
#define APIARY_NO_FAST_DISPATCH APIARY_DETAIL_ANNOTATE("no_fast_dispatch")

/// @brief Variadic-pack expansion for templated method/ctor binding.
///
/// Indicates that the (assumed-last) parameter is a parameter pack, and that the
/// expanded arity is given by the template parameter named ``param_name``.
/// Each expanded slot has type ``element_type``.
///
/// @code
///   template <typename T, size_t rank> struct Tensor;
///
///   template <typename... Dims>
///   APIARY_EXPOSE
///   APIARY_VARIADIC_FROM(rank, size_t)
///   Tensor(std::string name, Dims... dims);
/// @endcode
///
/// For ``Tensor<double, 2>``, this binds a ctor with signature
/// ``(std::string, size_t, size_t)``.
/// @param param_name template parameter that gives the expanded arity
/// @param element_type type of each expanded slot
#define APIARY_VARIADIC_FROM(param_name, element_type) APIARY_DETAIL_ANNOTATE("variadic_from:" #param_name ":" #element_type)

/// @brief Pin a member-template parameter to a concrete type for binding purposes.
///
/// pybind11 cannot bind a member template directly — you must specify which
/// instantiation to expose. Apply this directive on a method or constructor
/// that itself has template parameters (distinct from the enclosing class's
/// template parameters); the codegen substitutes the binding into the
/// emitted signature and into static_cast<>'d method-pointer expressions.
///
/// @note Multiple member-template parameters: stack the directive once per
/// parameter. Position-independent — the codegen matches by name.
///
/// @code
///   template <typename T, typename Alloc>
///   struct GeneralRuntimeTensor {
///     template <Container Dim>
///     APIARY_EXPOSE
///     APIARY_INSTANTIATE_MEMBER(Dim = std::vector<size_t>)
///     GeneralRuntimeTensor(std::string name, Dim const &dims);
///   };
/// @endcode
///
/// For ``GeneralRuntimeTensor<float, std::allocator<float>>`` this binds
/// a constructor with signature ``(std::string, std::vector<size_t> const &)``.
/// @param ... ``Param = Type`` assignment pinning the member-template parameter
#define APIARY_INSTANTIATE_MEMBER(...) APIARY_DETAIL_ANNOTATE("instantiate_member:" #__VA_ARGS__)

/// @brief Multi-instantiation form of APIARY_INSTANTIATE_MEMBER.
///
/// Each directive defines one Python binding for a templated method; multiple
/// directives stack to fan a method out across dtypes / ranks (mirror of
/// APIARY_INSTANTIATE_AS for free functions).
///
/// The first argument is the Python name. Subsequent arguments are
/// ``Param = Type`` assignments pinning each member-template parameter to
/// a concrete type for this instantiation.
///
/// @code
///   template <typename T, typename Alloc = std::allocator<T>>
///   APIARY_EXPOSE
///   APIARY_INSTANTIATE_MEMBER_AS("declare_runtime_tensor",
///                                        T = float,  Alloc = std::allocator<float>)
///   APIARY_INSTANTIATE_MEMBER_AS("declare_runtime_tensor",
///                                        T = double, Alloc = std::allocator<double>)
///   GeneralRuntimeTensor<T, Alloc> &declare_runtime_tensor(...);
/// @endcode
///
/// @note Sharing a Python name across directives produces a pybind11 overload
/// set; py_name disambiguation is the user's responsibility.
/// @param py_name string literal naming the Python binding
/// @param ... ``Param = Type`` assignments pinning each member-template parameter
#define APIARY_INSTANTIATE_MEMBER_AS(py_name, ...) APIARY_DETAIL_ANNOTATE("instantiate_member_as:" py_name ":" #__VA_ARGS__)

/// @brief Bind this method as a Python operator (e.g. "__add__", "__matmul__")
/// instead of an ordinary named function.
/// @param py_name string literal naming the Python operator
#define APIARY_OPERATOR(py_name) APIARY_DETAIL_ANNOTATE("operator:" py_name)

// ---------------------------------------------------------------------------
// Properties
// ---------------------------------------------------------------------------

/// @brief Bind a method as the getter of a Python property.
/// @param py_name string literal naming the Python property
#define APIARY_GETTER(py_name) APIARY_DETAIL_ANNOTATE("getter:" py_name)

/// @brief Bind a method as the setter of a Python property.
/// @param py_name string literal naming the Python property
/// @note Pair with a matching APIARY_GETTER on the read accessor.
#define APIARY_SETTER(py_name) APIARY_DETAIL_ANNOTATE("setter:" py_name)

// ---------------------------------------------------------------------------
// Documentation
// ---------------------------------------------------------------------------

/// @brief Override the docstring extracted from the doxygen comment block above
/// this declaration.
/// @param text string literal docstring to use instead
#define APIARY_DOC(text) APIARY_DETAIL_ANNOTATE("doc:" text)

// ---------------------------------------------------------------------------
// Template instantiation
// ---------------------------------------------------------------------------
//
// The cross-product directives (INSTANTIATE / INSTANTIATE_TEMPLATE) require
// each parameter list to be tagged with the *exact* C++ template-parameter
// name from the class declaration.  The codegen tool matches by name, not
// by position, so order in the macro is free.  Anything that doesn't match
// a real template parameter is rejected with a clear diagnostic — this is
// how we guard against random macro expansion (e.g. some upstream header
// having ``#define Element WHATEVER``) silently mangling the payload.

/// @brief Cross-product template instantiation.
///
/// Each ``Param(values...)`` group's keyword must match one of the C++
/// template-parameter names; the codegen tool errors out on mismatch,
/// duplicates, missing parameters, or arity mismatches. Python identifiers
/// for the resulting bindings are auto-derived (``Tensor_float_2`` etc.);
/// use ``APIARY_INSTANTIATE_TEMPLATE`` if you want to control the
/// name explicitly.
///
/// @code
///   template <typename T, size_t rank>
///   APIARY_INSTANTIATE(Tensor,
///       T(float, double, std::complex<float>, std::complex<double>),
///       rank(1, 2, 3, 4))
///   struct Tensor;
/// @endcode
///
/// @note Reordering is allowed; this is equivalent to the above:
///
/// @code
///   APIARY_INSTANTIATE(Tensor,
///       rank(1, 2, 3, 4),
///       T(float, double, std::complex<float>, std::complex<double>))
/// @endcode
///
/// @note Non-type parameters may be of enum type. Name the enumerators in the
/// group (scope-qualified ``Layout::RowMajor`` or bare ``RowMajor``); the
/// codegen rewrites each to its fully-qualified form so the binding compiles
/// at module scope, names the instantiation after the enumerator leaf
/// (``Storage_float_RowMajor``), and errors if a value is not a real
/// enumerator of that parameter's enum:
///
/// @code
///   enum class Layout { RowMajor, ColumnMajor };
///   template <typename T, Layout L>
///   APIARY_INSTANTIATE(Storage,
///       T(float, double),
///       L(Layout::RowMajor, Layout::ColumnMajor))
///   struct Storage;
/// @endcode
///
/// @param ... the class name followed by ``Param(values...)`` groups
#define APIARY_INSTANTIATE(...) APIARY_DETAIL_ANNOTATE("instantiate:" #__VA_ARGS__)

/// @brief Single-instance instantiation with an explicit Python-side name.
///
/// Use this when:
///   - You want a specific Python identifier that isn't a function of the
///     template arguments;
///   - Or one template parameter depends on another (e.g. ``Alloc`` =
///     ``std::allocator<T>``), which a flat cross-product can't express.
///
/// The Python name comes first so the C++ type, whose template arguments
/// may contain commas, can occupy the variadic tail.
///
/// @code
///   APIARY_INSTANTIATE_AS("Tensor2d_double",
///                                 GeneralTensor<double, 2, std::allocator<double>>)
/// @endcode
///
/// @param py_name string literal naming the Python binding
/// @param ... the fully-qualified C++ type to instantiate
#define APIARY_INSTANTIATE_AS(py_name, ...) APIARY_DETAIL_ANNOTATE("instantiate_as:" py_name ":" #__VA_ARGS__)

/// @brief Cross-product instantiation with a Python-name template.
///
/// Same matching rules as ``APIARY_INSTANTIATE``: each parameter list keyword
/// must be a C++ template-parameter name. Placeholders in the name
/// template use those same names.
///
/// @code
///   template <typename Element, int Rank> class Block;
///
///   APIARY_INSTANTIATE_TEMPLATE("Block_{Element}_{Rank}",
///       Block,
///       Element(float, double),
///       Rank(1, 2))
/// @endcode
///
/// Produces ``Block_float_1``, ``Block_float_2``, ``Block_double_1``,
/// ``Block_double_2``. Placeholder values are sanitized to valid Python
/// identifiers (``std::complex<double>`` -> ``std_complex_double``).
/// @param name_template string literal name template with ``{Param}`` placeholders
/// @param ... the class name followed by ``Param(values...)`` groups
#define APIARY_INSTANTIATE_TEMPLATE(name_template, ...) APIARY_DETAIL_ANNOTATE("instantiate_template:" name_template ":" #__VA_ARGS__)

/// @brief Declare Python kwarg names for the leading bool template parameters of a
/// templated free function.
///
/// The count of names tells the codegen how many
/// leading template params are bool flags; their values become Python
/// keyword-only arguments with the supplied names. Required when using
/// ``APIARY_INSTANTIATE_BOOLS``.
///
/// @code
///   template <bool TransA, bool TransB, MatrixConcept T, typename U>
///   APIARY_EXPOSE
///   APIARY_TEMPLATE_KWARGS("trans_a", "trans_b")
///   APIARY_INSTANTIATE_BOOLS("gemm", einsums::GeneralRuntimeTensor<float, std::allocator<float>>, float)
///   void gemm(U const alpha, T const &A, T const &B, U const beta, T *C);
/// @endcode
///
/// The Python signature becomes
/// ``gemm(alpha, A, B, beta, C, *, trans_a=False, trans_b=False)`` and
/// dispatches at runtime to the right ``gemm<TA, TB, T, U>`` instantiation.
/// @param ... string literals naming the leading bool template parameters
#define APIARY_TEMPLATE_KWARGS(...) APIARY_DETAIL_ANNOTATE("template_kwargs:" #__VA_ARGS__)

/// @brief Cross-product instantiation over the leading bool template parameters.
///
/// Requires ``APIARY_TEMPLATE_KWARGS`` to declare how many leading
/// template params are bool flags. Expands to 2^N
/// ``APIARY_INSTANTIATE_AS`` entries with every false/true
/// combination prepended in lexicographic order
/// ((false,false), (false,true), (true,false), (true,true) for N=2).
///
/// The variadic tail is the comma-separated ``non-bool`` template arguments
/// for one dtype slice — same syntax as ``APIARY_INSTANTIATE_AS``
/// minus the leading bool prefix. Repeat the directive once per dtype.
///
/// @code
///   APIARY_TEMPLATE_KWARGS("trans_a", "trans_b")
///   APIARY_INSTANTIATE_BOOLS("gemm", einsums::GeneralRuntimeTensor<float,  std::allocator<float>>,  float)
///   APIARY_INSTANTIATE_BOOLS("gemm", einsums::GeneralRuntimeTensor<double, std::allocator<double>>, double)
///   ...
/// @endcode
///
/// @note Use ``APIARY_INSTANTIATE_AS`` directly if you need to omit a
/// particular bool combination for a given dtype (rare escape hatch).
/// @param py_name string literal naming the Python binding
/// @param ... the comma-separated non-bool template arguments for one dtype slice
#define APIARY_INSTANTIATE_BOOLS(py_name, ...) APIARY_DETAIL_ANNOTATE("instantiate_bools:" py_name ":" #__VA_ARGS__)
