//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "IR.hpp"

namespace apiary {

/// @brief Selects which Python-binding library the emitter writes against.
///
/// @note Pybind11 is the default, battle-tested target.
/// @note Nanobind is newer, ~3-5× faster compile/binary/runtime. Mostly
///   API-compatible with pybind11 but with renamed members (``def_rw``,
///   ``def_prop_rw``, ``nb::rv_policy``), a different module macro
///   (``NB_MODULE``), and a split STL header layout. Where it differs in shape
///   (buffer, index and iterator protocols, exceptions, ref-qualified methods)
///   the emitter writes the nanobind form; what it cannot express (multiple
///   bases, custom holders, APIARY_BUFFER_FROM) is reported as
///   ``unsupported-on-target``.
enum class Target : std::uint8_t { Pybind11, Nanobind };

/// @brief Configuration for a single emit pass.
///
/// The emitter has two output shapes:
/// @note Standalone module — emit ``PYBIND11_MODULE(<module_name>, m) { ... }``
///   (or ``NB_MODULE``) producing a self-contained ``.so`` importable
///   by name. Used by the standalone fixtures and goldens.
/// @note Register function — emit ``void <register_function_name>(<ns>::module_ &m)
///   { ... }`` which the aggregator main calls from a single
///   module-macro block. Used by the einsums_add_module autogen path
///   so every module ends up under one ``import einsums``.
struct EmitOptions {
    /// module-macro arg (standalone form)
    std::string              module_name;
    /// register-function symbol (aggregator form)
    std::string              register_function_name;
    /// path used to discover .clang-format
    std::string              source_path_for_format;
    /// run clang-format over the output (false: emit the emitter's own layout)
    bool                     format = true;
    /// headers the bindings refer to (emitted as #include "...")
    std::vector<std::string> source_includes;
    /// Python-binding library target (defaults to Pybind11).
    Target                   target = Target::Pybind11;
};

/// @brief Emit C++ binding code for `module_` and return it as a string.
///
/// Output is post-clang-format using the project's .clang-format if one is
/// found via `opts.source_path_for_format`; otherwise LLVM style is used.
/// With `opts.format` false it is left as the emitter lays it out.
///
/// @param module_ The IR module to emit bindings for.
/// @param opts Emit configuration (output shape, target, formatting path, includes).
/// @return The emitted C++ binding source, clang-formatted unless `opts.format` is false.
std::string emit(Module const &module_, EmitOptions const &opts);

/// @brief One generated shard: its output path and its contents (formatted unless `EmitOptions::format` is false).
struct ShardFile {
    std::string path;
    std::string content;
};

/// @brief How a module's bindings are cut into shards.
///
/// The two modes differ in who decides the shard count, which is what decides
/// whether a build system can name the outputs without running apiary.
///
/// `max_defs` sizes each shard against a statement budget and lets the count
/// follow the module's content, so the filenames are only knowable by running
/// the tool (see `plan_shards()`). `num_tu` fixes the count instead and
/// balances the units across it, making the filenames derivable from N alone.
/// Use `num_tu` when apiary is built as part of the same build and so cannot
/// be run at configure time.
struct ShardSpec {
    /// Approximate per-TU budget in binding statements. Shard count follows.
    int max_defs = 0;
    /// Exact number of TUs to emit. Shards past the last unit are emitted
    /// empty rather than dropped, so the file list stays exactly this long.
    int num_tu = 0;

    /// @brief Whether either mode asks for a split.
    [[nodiscard]] bool sharded() const { return max_defs > 0 || num_tu > 0; }
};

/// @brief Emit `module_`'s bindings split across several smaller TUs.
///
/// The body is cut into contiguous, order-preserving shards, sized either
/// against `spec.max_defs` or into exactly `spec.num_tu` of them. Shard 0
/// also carries a dispatcher (the register function, or the module macro in
/// standalone form) that calls every `<base>__shard<k>` in order, so the
/// ordering invariants of the single-TU path are preserved and consumers keep
/// calling one symbol.
///
/// When everything fits in a single shard the result is one file at
/// `base_output_path` whose contents are byte-identical to `emit()`.
///
/// @param module_ The IR module to emit bindings for.
/// @param opts Emit configuration (output shape, target, formatting path, includes).
/// @param spec Which way to cut the body, and how finely.
/// @param base_output_path The would-be single-TU path; shard names are
///   derived from it as `<stem>.shard<k><ext>`.
/// @return One entry per shard, each with its destination path and contents.
std::vector<ShardFile> emit_shards(Module const &module_, EmitOptions const &opts, ShardSpec const &spec,
                                   std::string const &base_output_path);

/// @brief Compute the shard output paths without emitting their contents.
///
/// Runs the same partition as `emit_shards()` so a build system can learn the
/// generated filenames at configure time. Returns `{ base_output_path }` when
/// the module fits in a single TU. Only `ShardSpec::max_defs` needs this:
/// under `ShardSpec::num_tu` the paths follow from N without parsing anything.
std::vector<std::string> plan_shards(Module const &module_, EmitOptions const &opts, ShardSpec const &spec,
                                     std::string const &base_output_path);

/// @brief Per-module tally of binding statements, for sizing
/// `--max-defs-per-tu` before committing a budget.
struct DefReport {
    /// All binding statements (.def / .value / register_exception) the module
    /// would emit — the quantity `--max-defs-per-tu` is measured against.
    int total_defs = 0;
    /// Number of indivisible emit units (one enum, one class *instantiation*,
    /// or one free function). Sharding splits between units, never within one.
    int unit_count = 0;
    /// Largest single unit's statement count. A shard can never be smaller
    /// than this, so a budget below it yields one oversized shard rather than
    /// a finer split.
    int max_unit_defs = 0;
};

/// @brief Tally binding statements for `module_` without emitting code.
///
/// Uses the same units and cost metric as `emit_shards()`, so the numbers are
/// directly comparable to a `--max-defs-per-tu` budget.
DefReport report_defs(Module const &module_, EmitOptions const &opts);

} // namespace apiary
