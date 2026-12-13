//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#pragma once

// .pyi stub emitter. Walks the IR and produces a Python type-stub file
// suitable for pyright / mypy. Consumes the precomputed views populated
// by Visitor + post-IR passes:
//
//   * Visitor                : py_type / return_py_type / default_value_py
//   * PythonOverloads pass   : BoundFunction.python_overloads — dispatcher kind
//                              and overload grouping (no re-derivation)
//   * Properties pass        : BoundClass.properties — @getter/@setter merge
//   * BoundEntityCommon      : submodule routing
//
// MVP scope: emits a single .pyi covering every entity in the module
// (no per-submodule splitting yet — that's an aggregation step in CMake).
// Resolves bound class types in parameter/return positions to their
// Python identifiers; falls back to ``Any`` for unresolved names so
// pyright at least flags them rather than silently mistyping.

#include <map>
#include <mutex>
#include <string>

#include "IR.hpp"

namespace apiary {

/// @brief Options controlling Python stub (.pyi) emission.
struct PyiOptions {
    /// @brief Optional comment header inserted at the top (e.g. "// generated
    /// from XYZ.hpp"). Empty by default.
    std::string banner;
};

/// @brief Render the module IR as a Python stub file.
/// @param module_ The module IR to emit.
/// @param opts Emission options; defaults to an empty PyiOptions.
/// @return The rendered .pyi stub file contents.
std::string emit_pyi(Module const &module_, PyiOptions const &opts = {});

/// @brief The stub's signatures of the module's APIARY_POS_ONLY callables,
///        for a binding that must spell its own.
///
/// nanobind has no positional-only marker: a positional-only parameter is an
/// unnamed ``nb::arg()``, and nanobind's docstring then calls it ``arg0``. The
/// binding names them through ``nb::sig``, which this gives the stub's text.
/// The stub is rendered once, on the first lookup.
class StubSignatures {
  public:
    /// @param module_ The module; it must outlive this object.
    explicit StubSignatures(Module const &module_) : module_(module_) {}

    /// @brief The stub's ``def`` line, without the colon, for one binding.
    /// @param symbol_id The bound entity's symbol ID.
    /// @param py_name The Python name it binds as.
    /// @param scope The concrete C++ class a method or constructor is bound
    ///        on, or a function template instantiation's template arguments;
    ///        empty for a plain function.
    /// @param member_args A member template binding's ``Name=Type`` pairs,
    ///        sorted by name and comma-separated; empty for none.
    /// @return The line, or empty when the stub writes no single one for it
    ///         (a dispatcher, which collapses several bindings into overloads).
    [[nodiscard]] std::string find(std::string const &symbol_id, std::string const &py_name, std::string const &scope,
                                   std::string const &member_args = {}) const;

  private:
    Module const                              &module_;
    mutable std::once_flag                     rendered_;
    mutable std::map<std::string, std::string> lines_;
};

} // namespace apiary
