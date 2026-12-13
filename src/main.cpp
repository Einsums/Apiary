//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

// The apiary command-line driver.
//
// Walks the headers given on the command line, builds a Module IR, and
// emits a binding TU for the selected library (nanobind unless --target says
// otherwise), optionally with a stub. The output is run through clang-format
// using the project's .clang-format if reachable from the output path;
// otherwise LLVM style.
//
// Invocation:
//     apiary --module <name> --output <path> <header>... [-- <args>]
//     apiary --module <name> --output <path> -p <build-dir> <header>...
//
// Without --output, the formatted source is written to stdout. One mode flag
// at most (--dump-ir, --emit-docs-json, ...) replaces the binding with
// another output.

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <string_view>
#include <unordered_set>

#include "BuiltinHeaders.hpp"
#include "DocsJson.hpp"
#include "Diagnostics.hpp"
#include "Emitter.hpp"
#include "IR.hpp"
#include "MacroScanner.hpp"
#include "Properties.hpp"
#include "PyiEmitter.hpp"
#include "PythonOverloads.hpp"
#include "Visitor.hpp"
#include "clang/AST/ASTConsumer.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Tooling/ArgumentsAdjusters.h"
#include "clang/Tooling/CommonOptionsParser.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

using namespace clang;
using namespace clang::tooling;

namespace {

// CommonOptionsParser owns -p and the trailing-arg conventions; we add
// tool-specific flags here. Static init is the libtooling pattern.
// NOLINTBEGIN(cert-err58-cpp,bugprone-throwing-static-initialization)
llvm::cl::OptionCategory g_tool_category("apiary options");

llvm::cl::opt<std::string> g_module_name("module",
                                         llvm::cl::desc("The Python module the bindings belong to: the name of the module "
                                                        "block, the stub's banner and the docs JSON's import name. "
                                                        "Required to emit a binding or a docs JSON."),
                                         llvm::cl::cat(g_tool_category), llvm::cl::init(""));

llvm::cl::opt<std::string> g_output_path("output", llvm::cl::desc("Generated .cpp output path (default: stdout)"),
                                         llvm::cl::cat(g_tool_category), llvm::cl::init(""));

llvm::cl::opt<std::string> g_stub_output("stub-output",
                                         llvm::cl::desc("Path to write a Python type-stub (.pyi) file. "
                                                        "When set the .cpp emitter still runs (write to --output as usual); "
                                                        "the stub is written here. Without --stub-output no stub is produced."),
                                         llvm::cl::cat(g_tool_category), llvm::cl::init(""));

llvm::cl::opt<std::string>
    g_opaque_output("opaque-output",
                    llvm::cl::desc("Path to write the header that makes the module's opaque containers (APIARY_OPAQUE) opaque, "
                                   "for every binding TU of the extension to include. apiary_aggregate_extension gathers "
                                   "these and defines APIARY_OPAQUE_HEADER; a module with none writes an empty header."),
                    llvm::cl::cat(g_tool_category), llvm::cl::init(""));

llvm::cl::opt<bool> g_dump_ir("dump-ir", llvm::cl::desc("Write the parsed IR, for debugging apiary, instead of a binding."),
                              llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_allow_empty("allow-empty",
                                  llvm::cl::desc("Emit a binding TU even when no declarations were bound. Without this "
                                                 "an empty result is an error: a module that binds nothing still "
                                                 "compiles, links, and imports, so it would otherwise pass unnoticed."),
                                  llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_allow_parse_errors(
    "allow-parse-errors",
    llvm::cl::desc("Write the output even when clang reports errors parsing the input. Without this a parse error "
                   "writes nothing and fails the run: what follows an error can be missing, and clang reads a type "
                   "it could not resolve as int, so the output would describe an API that does not exist."),
    llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_print_resource_dir(
    "print-resource-dir",
    llvm::cl::desc("Print the Clang resource directory (builtin headers) apiary uses when the compiler arguments "
                   "name none, then exit. Fails when it holds no headers."),
    llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_emit_cpp_docs_json("emit-cpp-docs-json",
                                         llvm::cl::desc("Emit a documentation JSON of the full PUBLIC C++ API of the "
                                                        "module headers, in place of Doxygen. Walks all documented public "
                                                        "declarations, not just annotated ones. Same "
                                                        "JSON shape as --emit-docs-json; the C++ renderer uses the C++ "
                                                        "types (return_type/params) and emits cpp-domain directives."),
                                         llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_report_undocumented("report-undocumented",
                                          llvm::cl::desc("With --emit-cpp-docs-json, print to stderr every public, "
                                                         "in-module-header entity (free function, class, enum, concept) "
                                                         "that is missing a doc comment, as "
                                                         "'file:line:col: undocumented <kind> <name>'. Produces a "
                                                         "punch-list of C++ API lacking Doxygen blocks; does not change "
                                                         "what is emitted. Pipe through 'sort -u' to dedupe across "
                                                         "per-module runs."),
                                          llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_report_undocumented_references(
    "report-undocumented-references",
    llvm::cl::desc("With --emit-cpp-docs-json, print to stderr every namespace-scope class, enum, or concept "
                   "that a documented declaration names in its signature but that has no doc comment itself, as "
                   "'file:line:col: undocumented <kind> <name> referenced by <entity>'. Such a reference has "
                   "nothing to resolve to in the C++ reference, so a nitpicky Sphinx build fails on it; this "
                   "points at the declaration to document. Does not change what is emitted."),
    llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_emit_docs_json("emit-docs-json",
                                     llvm::cl::desc("Emit a documentation-oriented JSON description of the Python-facing "
                                                    "surface instead of a binding. Consumed by the docs generator; see "
                                                    "DocsJson.hpp for the schema. Honors --module for the recorded import "
                                                    "name and --output for the destination (default: stdout)."),
                                     llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::list<std::string> g_source_includes("source-include",
                                              llvm::cl::desc("Header path to emit as `#include \"...\"` in the generated TU. "
                                                             "Repeat for multiple headers. Required so generated bindings can "
                                                             "name the C++ types they bind."),
                                              llvm::cl::cat(g_tool_category));

llvm::cl::opt<apiary::Target> g_target("target", llvm::cl::desc("Binding library to emit code against"),
                                       llvm::cl::values(clEnumValN(apiary::Target::Nanobind, "nanobind", "nanobind (default)"),
                                                        clEnumValN(apiary::Target::Pybind11, "pybind11", "pybind11")),
                                       llvm::cl::cat(g_tool_category), llvm::cl::init(apiary::Target::Nanobind));

llvm::cl::opt<int> g_num_tu("num-tu",
                            llvm::cl::desc("When > 1, split the generated binding TU into exactly N smaller TUs, "
                                           "balanced by binding-statement count, so a heavily instantiated module "
                                           "does not exhaust the compiler's memory. Shards are written next to "
                                           "--output as '<stem>.shard<k><ext>', and a dispatcher in shard 0 calls "
                                           "them in order, so consumers still call one register symbol. The file "
                                           "names follow from N alone, so a build system can declare them without "
                                           "running apiary first. Shards past the last unit are emitted empty to "
                                           "keep the count exact. 0 or 1 (default) emits a single TU."),
                            llvm::cl::cat(g_tool_category), llvm::cl::init(0));

llvm::cl::opt<bool> g_no_format("no-format",
                                llvm::cl::desc("Write the binding TU as the emitter lays it out, without running clang-format "
                                               "over it. The code is the same, only its whitespace and the side its const "
                                               "qualifiers sit on differ. clang-format is most of the run time for a large "
                                               "module, so a build that only compiles the output should pass this."),
                                llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_report_defs("report-defs",
                                  llvm::cl::desc("Print to stdout the number of binding statements (.def/.value/...) "
                                                 "this module would emit, the emit-unit count, and the largest single "
                                                 "unit, then exit without emitting. Use it to pick --num-tu: a shard "
                                                 "can never be smaller than the largest unit."),
                                  llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::list<std::string> g_diagnostic("diagnostic",
                                        llvm::cl::desc("Set one diagnostic check's severity as <check>=<severity>, where "
                                                       "severity is ignored, note, warning or error. Repeatable. Use "
                                                       "--list-diagnostics to see the check ids and their defaults."),
                                        llvm::cl::cat(g_tool_category), llvm::cl::value_desc("check=severity"));

llvm::cl::opt<bool> g_werror("werror", llvm::cl::desc("Promote every warning-severity diagnostic to an error."),
                             llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<bool> g_list_diagnostics("list-diagnostics",
                                       llvm::cl::desc("Print the diagnostic check ids, their default severities and what "
                                                      "each means, then exit."),
                                       llvm::cl::cat(g_tool_category), llvm::cl::init(false));

llvm::cl::opt<std::string> g_register_fn("register-function",
                                         llvm::cl::desc("Emit a free function with this name that takes the module "
                                                        "object and registers all bindings, instead of emitting the "
                                                        "module block, so several binding TUs can be gathered into "
                                                        "one Python module (apiary_aggregate_extension)."),
                                         llvm::cl::cat(g_tool_category), llvm::cl::init(""));
// NOLINTEND(cert-err58-cpp,bugprone-throwing-static-initialization)

// Per-translation-unit IR built up across all source files in a single
// run. Headers that get included by multiple of the module's other
// headers (e.g. Tensor.hpp pulled in via ArithmeticTensor.hpp +
// TensorForward.hpp + ...) cause the same annotated declaration to be
// visited once per TU. Dedupe by qualified_name so the emitter sees
// each declaration once.
apiary::Module         g_module;
std::unordered_set<std::string> g_seen_classes;
std::unordered_set<std::string> g_seen_functions;
std::unordered_set<std::string> g_seen_enums;
std::unordered_set<std::string> g_seen_typedefs;
std::unordered_set<std::string> g_seen_opaques;
std::unordered_set<std::string> g_seen_concepts;
std::unordered_set<std::string> g_seen_macros;
std::unordered_set<std::string> g_seen_variables;
int                             g_error_count        = 0;
int                             g_undocumented_count = 0;
int                             g_undocumented_reference_count = 0;
int                             g_annotated_seen         = 0;
int                             g_annotated_filtered_out = 0;

class IrConsumer : public ASTConsumer {
  public:
    void HandleTranslationUnit(ASTContext &ctx) override {
        apiary::Visitor visitor(ctx);
        // Constrain the visitor to only emit bindings for declarations that
        // live in this module's own headers. Without this, transitively
        // included headers from other modules (e.g. RuntimeTensor.hpp
        // pulled in via Operations.hpp) get re-bound here, causing
        // "an object with that name is already defined" at import time.
        std::vector<std::string> filter;
        for (std::string const &p : g_source_includes) {
            filter.push_back(p);
        }
        visitor.set_module_header_filter(filter);
        visitor.set_docs_mode(g_emit_cpp_docs_json);
        visitor.set_report_undocumented(g_report_undocumented);
        visitor.set_report_undocumented_references(g_report_undocumented_references);
        visitor.TraverseDecl(ctx.getTranslationUnitDecl());
        apiary::Module local = std::move(visitor).take();
        g_error_count += visitor.error_count();
        g_undocumented_count += visitor.undocumented_count();
        g_undocumented_reference_count += visitor.undocumented_reference_count();
        g_annotated_seen += visitor.annotated_seen();
        g_annotated_filtered_out += visitor.annotated_filtered_out();
        for (auto &c : local.classes) {
            if (g_seen_classes.insert(c.qualified_name).second) {
                g_module.classes.push_back(std::move(c));
            }
        }
        for (auto &f : local.functions) {
            // Key on qualified name PLUS parameter signature so that
            // overloaded free functions sharing a name (e.g. one
            // templated, one not — common for Python-bindable wrappers
            // around C++ overload sets) all survive the cross-TU dedupe.
            // The template head and the constraints are part of the
            // signature too: ``template <typename T> requires C<T> T f(T)``
            // and its ``requires (!C<T>)`` sibling have identical parameter
            // types and are still two functions.
            std::string key = f.qualified_name;
            key += '<';
            for (auto const &tp : f.template_param_decls) {
                key += std::to_string(static_cast<int>(tp.kind));
                key += tp.is_pack ? "..." : "";
                key += tp.type;
                key += tp.constraint;
                key += ',';
            }
            key += "> requires " + f.requires_clause;
            key += '(';
            for (std::size_t i = 0; i < f.params.size(); ++i) {
                if (i != 0) {
                    key += ',';
                }
                key += f.params[i].type;
            }
            key += ") requires " + f.specifiers.trailing_requires_clause;
            if (g_seen_functions.insert(std::move(key)).second) {
                g_module.functions.push_back(std::move(f));
            }
        }
        for (auto &e : local.enums) {
            if (g_seen_enums.insert(e.qualified_name).second) {
                g_module.enums.push_back(std::move(e));
            }
        }
        // Docs-mode entities (typedefs/concepts). Dedupe by qualified name
        // across TUs the same way as the others.
        for (auto &t : local.typedefs) {
            if (g_seen_typedefs.insert(t.qualified_name).second) {
                g_module.typedefs.push_back(std::move(t));
            }
        }
        for (auto &o : local.opaques) {
            if (g_seen_opaques.insert(o.qualified_name).second) {
                g_module.opaques.push_back(std::move(o));
            }
        }
        for (auto &c : local.concepts) {
            if (g_seen_concepts.insert(c.qualified_name).second) {
                g_module.concepts.push_back(std::move(c));
            }
        }
        for (auto &v : local.variables) {
            if (g_seen_variables.insert(v.qualified_name).second) {
                g_module.variables.push_back(std::move(v));
            }
        }
        // Documented macros are not AST decls — scan raw source text instead
        // (docs mode only). Reading raw text covers all #if branches, so a
        // macro documented inside a compiler-specific branch is still
        // captured. The text scanned is the main file's and every module
        // header's (--source-include), because the main file is not always a
        // module header: a generated umbrella that includes a module's
        // headers, parsed once for all of them, defines no macros itself.
        if (g_emit_cpp_docs_json) {
            // Non-const: loading a header's buffer is a SourceManager query
            // that may fill its cache.
            clang::SourceManager                  &sm = ctx.getSourceManager();
            std::map<std::string, llvm::StringRef> texts; // by path, so the scan order is stable
            if (auto const main = sm.getFileEntryRefForID(sm.getMainFileID())) {
                texts.emplace(main->getName().str(), sm.getBufferData(sm.getMainFileID()));
            }
            if (!g_source_includes.empty()) {
                for (auto it = sm.fileinfo_begin(); it != sm.fileinfo_end(); ++it) {
                    clang::FileEntryRef const file = it->first;
                    std::string const         path = file.getName().str();
                    std::string               slashed = path;
                    std::replace(slashed.begin(), slashed.end(), '\\', '/');
                    bool const in_module = std::any_of(g_source_includes.begin(), g_source_includes.end(), [&](std::string const &inc) {
                        return llvm::StringRef{slashed}.ends_with(inc);
                    });
                    if (!in_module || texts.count(path) != 0) {
                        continue;
                    }
                    if (auto const buf = sm.getMemoryBufferForFileOrNone(file)) {
                        texts.emplace(path, buf->getBuffer());
                    }
                }
            }
            for (auto const &[path, text] : texts) {
                for (auto &m : apiary::scan_macros(text)) {
                    m.location.file = path;
                    if (g_seen_macros.insert(m.qualified_name).second) {
                        g_module.macros.push_back(std::move(m));
                    }
                }
            }
        }
    }
};

class IrAction : public ASTFrontendAction {
  protected:
    std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance & /*ci*/, llvm::StringRef /*file*/) override {
        return std::make_unique<IrConsumer>();
    }
};

/// True when @p path already holds exactly @p content.
///
/// Generation is deterministic, so re-running on unchanged headers produces a
/// byte-identical file. Writing it anyway only updates the mtime - which is
/// what every build system downstream actually reads, so an unconditional
/// write turns "nothing changed" into a recompile of the generated TU and a
/// relink of everything it feeds. Comparing first costs one read of a file we
/// were about to overwrite.
bool file_has_content(std::string const &path, std::string const &content) {
    auto buf = llvm::MemoryBuffer::getFile(path, /*IsText=*/false, /*RequiresNullTerminator=*/false);
    return buf && (*buf)->getBuffer() == content;
}

int write_file(std::string const &path, std::string const &content) {
    if (file_has_content(path, content)) {
        return 0;
    }
    std::error_code      ec;
    llvm::raw_fd_ostream out(path, ec);
    if (ec) {
        llvm::errs() << "apiary: cannot open output '" << path << "': " << ec.message() << "\n";
        return 1;
    }
    out << content;
    return 0;
}

int write_output(std::string const &content) {
    if (g_output_path.empty()) {
        llvm::outs() << content;
        return 0;
    }
    return write_file(g_output_path, content);
}

// The flags that each replace the binding with another output. A run does one
// of them, or emits the binding when none is given.
constexpr std::array<std::string_view, 6> mode_flags{"dump-ir",     "emit-docs-json",   "emit-cpp-docs-json",
                                                     "report-defs", "list-diagnostics", "print-resource-dir"};

/// @brief The mode flags @p argv turns on, each named once, in the order given.
///
/// Read from the raw arguments rather than the parsed options because two of
/// the modes are answered before the parser runs (it insists on a source
/// path). Stops at ``--``, after which the arguments are the compiler's. A
/// flag given an explicit false value (``--dump-ir=false``) is off.
std::vector<std::string_view> mode_flags_given(int argc, char const **argv) {
    std::vector<std::string_view> given;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg{argv[i]};
        if (arg == "--") {
            break;
        }
        if (arg.size() < 2 || arg.front() != '-') {
            continue;
        }
        arg.remove_prefix(arg.substr(0, 2) == "--" ? 2 : 1);
        std::string_view value;
        if (std::size_t const eq = arg.find('='); eq != std::string_view::npos) {
            value = arg.substr(eq + 1);
            arg   = arg.substr(0, eq);
        }
        bool const off   = value == "false" || value == "FALSE" || value == "False" || value == "0";
        bool const known = std::find(mode_flags.begin(), mode_flags.end(), arg) != mode_flags.end();
        if (known && !off && std::find(given.begin(), given.end(), arg) == given.end()) {
            given.push_back(arg);
        }
    }
    return given;
}

/// @brief Refuse the options that the run's mode would ignore.
///
/// Each mode reads only some of the output options, and one it does not read
/// used to be dropped without a word (``--stub-output`` beside
/// ``--emit-docs-json`` wrote no stub). Naming the option is cheaper than the
/// missing file it would otherwise leave someone to puzzle over.
/// @param mode The mode flag given, or empty for the binding.
/// @return False, after reporting each ignored option, when there is one.
bool options_fit_mode(std::string_view mode) {
    struct Use {
        std::string_view              name;
        llvm::cl::Option const       &option;
        std::vector<std::string_view> modes; // "" is the binding
    };
    std::array<Use, 11> const uses{{
        {"output", g_output_path, {"", "dump-ir", "emit-docs-json", "emit-cpp-docs-json"}},
        {"module", g_module_name, {"", "emit-docs-json", "emit-cpp-docs-json", "report-defs"}},
        {"target", g_target, {"", "report-defs"}},
        {"stub-output", g_stub_output, {""}},
        {"opaque-output", g_opaque_output, {""}},
        {"num-tu", g_num_tu, {""}},
        {"no-format", g_no_format, {""}},
        {"allow-empty", g_allow_empty, {""}},
        {"register-function", g_register_fn, {""}},
        {"report-undocumented", g_report_undocumented, {"emit-cpp-docs-json"}},
        {"report-undocumented-references", g_report_undocumented_references, {"emit-cpp-docs-json"}},
    }};
    bool                      fits = true;
    for (Use const &use : uses) {
        if (use.option.getNumOccurrences() == 0 || std::find(use.modes.begin(), use.modes.end(), mode) != use.modes.end()) {
            continue;
        }
        llvm::errs() << "apiary: --" << use.name << " does nothing "
                     << (mode.empty() ? std::string{"when emitting a binding"} : "with --" + std::string{mode}) << ".\n";
        fits = false;
    }
    return fits;
}

} // namespace

int main(int argc, char const **argv) {
    // LLVM's printer names only LLVM, which says nothing about which apiary
    // is installed.
    llvm::cl::SetVersionPrinter([](llvm::raw_ostream &os) {
        os << "apiary " << APIARY_VERSION_STRING << " (LLVM " << LLVM_VERSION_STRING << ")\n";
    });
    // Answered before CommonOptionsParser, which requires at least one source
    // path: asking what the diagnostic checks ARE should not require naming a
    // header to run them against.
    //
    // One mode at most: given two, the first one tested used to win and the
    // other was dropped without a word.
    std::vector<std::string_view> const modes = mode_flags_given(argc, argv);
    if (modes.size() > 1) {
        llvm::errs() << "apiary: choose one of";
        for (std::size_t i = 0; i < modes.size(); ++i) {
            llvm::errs() << (i == 0 ? " --" : (i + 1 == modes.size() ? " and --" : ", --")) << modes[i];
        }
        llvm::errs() << "; each replaces the binding with a different output.\n";
        return 2;
    }
    std::string_view const mode                 = modes.empty() ? std::string_view{} : modes.front();
    std::string const      default_resource_dir = apiary::builtin_headers::default_resource_dir(argv[0]);
    if (mode == "list-diagnostics") {
        apiary::diag::describe_checks();
        return 0;
    }
    // Also answered without a source path: the CMake helpers ask it at
    // configure time, to pass the same headers apiary's libclang uses.
    if (mode == "print-resource-dir") {
        llvm::outs() << default_resource_dir << "\n";
        if (!apiary::builtin_headers::has_builtin_headers(default_resource_dir)) {
            llvm::errs() << "apiary: no Clang builtin headers in '" << default_resource_dir << "/include'.\n";
            return 1;
        }
        return 0;
    }

    auto expected = CommonOptionsParser::create(argc, argv, g_tool_category);
    if (!expected) {
        llvm::errs() << llvm::toString(expected.takeError());
        return 1;
    }

    // Settled before the headers are parsed, which is most of the run.
    if (!options_fit_mode(mode)) {
        return 2;
    }
    bool const names_module = mode.empty() || mode == "emit-docs-json" || mode == "emit-cpp-docs-json";
    if (names_module && g_module_name.empty()) {
        llvm::errs() << "apiary: --module is required: name the Python module the "
                     << (mode.empty() ? "bindings belong to" : "documented API is imported from") << ".\n";
        return 2;
    }

    // Diagnostic policy is settled before any work starts: a --diagnostic typo
    // must not be discovered after the tool has already emitted a file under a
    // severity the caller did not ask for.
    for (std::string const &spec : g_diagnostic) {
        std::string err;
        if (!apiary::diag::set_severity_from_spec(spec, err)) {
            llvm::errs() << "apiary: --diagnostic: " << err << "\n";
            return 2;
        }
    }
    if (g_werror) {
        apiary::diag::promote_warnings_to_errors();
    }
    CommonOptionsParser &options = *expected;
    ClangTool            tool(options.getCompilations(), options.getSourcePathList());

    // Name the resource directory explicitly unless the command line does.
    // libTooling would inject its own default, next to the binary, but that is
    // empty in a build tree or an install beside an LLVM that lives elsewhere,
    // and default_resource_dir also knows the LLVM apiary was built against.
    // Recorded either way, so a parse failure can say where it looked.
    std::string used_resource_dir;
    tool.appendArgumentsAdjuster([&](CommandLineArguments const &args, StringRef) {
        std::string const given = apiary::builtin_headers::resource_dir_arg(args);
        if (!given.empty()) {
            used_resource_dir = given;
            return args;
        }
        used_resource_dir = default_resource_dir;
        return getInsertArgumentAdjuster({"-resource-dir", default_resource_dir}, ArgumentInsertPosition::BEGIN)(args, "");
    });

    // ClangTool::run is non-zero when clang reported an error. Clang recovers
    // and the visitors still run, so there is output, but it can be wrong in
    // ways nothing downstream notices: declarations after a fatal error are
    // missing, and a type that did not resolve reads as int. Refuse it unless
    // asked, before any mode writes anything.
    if (tool.run(newFrontendActionFactory<IrAction>().get()) != 0) {
        if (!apiary::builtin_headers::has_builtin_headers(used_resource_dir)) {
            unsigned const major = apiary::builtin_headers::llvm_major();
            llvm::errs() << "apiary: Clang's builtin headers (stddef.h, stdarg.h, the intrinsics) are not in '"
                         << used_resource_dir << "/include'. apiary's libclang " << major
                         << " needs them at its own version: install clang-" << major
                         << " beside apiary (conda-forge: clang-" << major
                         << "), or pass -resource-dir <dir> after --.\n";
        }
        if (!g_allow_parse_errors) {
            llvm::errs() << "apiary: clang reported errors parsing the input; writing nothing. Pass "
                            "--allow-parse-errors to write the output anyway.\n";
            return 1;
        }
        llvm::errs() << "apiary: clang reported errors parsing the input; writing the output anyway "
                        "(--allow-parse-errors), so it may be incomplete or wrong.\n";
    }

    // Resolve the dispatcher-grouping decisions for every templated free
    // function. Both the C++ emitter and the (future) .pyi emitter
    // consume the precomputed view via BoundFunction.python_overloads.
    apiary::compute_python_overloads(g_module);

    // Collapse @getter/@setter pairs into BoundClass.properties so
    // the .pyi emitter can render Python @property entries directly.
    apiary::compute_properties(g_module);

    if (g_dump_ir) {
        return write_output(apiary::dump(g_module));
    }

    // Both reports are docs-mode only, so they are summarized before the docs
    // JSON is written and the run returns.
    if (g_report_undocumented) {
        llvm::errs() << "apiary: " << g_undocumented_count << " undocumented public entit"
                     << (g_undocumented_count == 1 ? "y" : "ies") << ".\n";
    }
    if (g_report_undocumented_references) {
        llvm::errs() << "apiary: " << g_undocumented_reference_count << " undocumented entit"
                     << (g_undocumented_reference_count == 1 ? "y" : "ies") << " referenced from documented signatures.\n";
    }

    if (g_emit_docs_json || g_emit_cpp_docs_json) {
        return write_output(apiary::emit_docs_json(g_module, g_module_name));
    }

    // Remove anything whose Python name is not a Python identifier, reporting
    // each, so both emitters see the same module and neither can bind a name
    // the other cannot spell.
    //
    // AFTER the docs and dump-ir exits on purpose. Bindability and
    // documentability are different contracts: a free ``operator+`` is
    // perfectly documentable - the C++ reference has a page for exactly that -
    // and dropping it there would delete real API documentation to solve a
    // Python-naming problem it does not have.
    apiary::escape_python_keywords(g_module);
    apiary::drop_unbindable_names(g_module);
    apiary::report_name_collisions(g_module);
    apiary::report_unbindable_parameters(g_module, g_target == apiary::Target::Nanobind);
    apiary::prepare_trampolines(g_module);

    apiary::EmitOptions opts;
    opts.module_name            = g_module_name;
    opts.register_function_name = g_register_fn;
    opts.source_path_for_format = g_output_path.empty() ? std::string("generated.cpp") : g_output_path;
    opts.format                 = !g_no_format;
    opts.target                 = g_target;
    for (std::string const &p : g_source_includes) {
        opts.source_includes.push_back(p);
    }

    // --report-defs: print the module's binding-statement tally and exit, so
    // --num-tu can be chosen from the module's real size.
    if (g_report_defs) {
        apiary::DefReport const rep = apiary::report_defs(g_module, opts);
        llvm::outs() << "apiary: " << (g_module_name.empty() ? std::string{"this module"} : "module '" + g_module_name + "'") << ": "
                     << rep.total_defs << " binding statement(s) across " << rep.unit_count
                     << " emit unit(s); largest single unit = " << rep.max_unit_defs << " (a shard can never be smaller than this).\n";
        apiary::diag::print_summary();
        return (g_error_count + apiary::diag::errors()) > 0 ? 1 : 0;
    }

    // Measured on the *emitted* binding statements, not the IR entity counts.
    // Those differ: an entity can survive into the IR and still contribute no
    // binding (an exposed class whose members were all filtered out), so the IR
    // counts would call such a module non-empty when the generated TU binds
    // nothing at all.
    apiary::DefReport const report = apiary::report_defs(g_module, opts);

    // A tally on every run, not just on failure. An empty module is otherwise
    // indistinguishable from a healthy one in a build log, and this line is
    // what makes the difference visible.
    //
    // Led by the artifact rather than by --module: a project that aggregates
    // many C++ modules into one Python module passes the same --module to
    // every run, so a build log carries a dozen of these lines all naming
    // 'einsums' and nothing tying a count back to the run that produced it.
    // The build system's own progress line is adjacent only until the build
    // goes parallel.
    std::string source_label{g_output_path};
    if (std::size_t const slash = source_label.find_last_of("/\\"); slash != std::string::npos) {
        source_label.erase(0, slash + 1);
    }
    if (source_label.empty()) {
        // Writing to stdout. The register function is the next most specific
        // name the run carries; standalone form has only the module name.
        source_label = g_register_fn.empty() ? std::string{g_module_name} : std::string{g_register_fn};
    }

    apiary::EntityCounts const counts = apiary::count_entities(g_module);
    llvm::errs() << "apiary: " << source_label << ": " << report.total_defs << " binding statement(s) from " << counts.classes
                 << " class(es), " << g_module.functions.size() << " function(s), " << counts.enums << " enum(s) in module '"
                 << g_module_name << "'\n";

    // Binding nothing is an error by default. Such a module still compiles,
    // links, and imports, so every downstream check passes while it exposes
    // nothing - the failure is invisible exactly where it matters. The counters
    // separate the two causes, which need opposite fixes.
    if (report.total_defs == 0 && !g_allow_empty) {
        llvm::errs() << "apiary: no bindings were generated.\n";
        if (g_annotated_seen == 0) {
            llvm::errs() << "apiary:   no APIARY_* annotations were found. Check that the header includes "
                            "<apiary/Annotations.hpp> and that declarations carry APIARY_EXPOSE.\n";
        } else if (g_annotated_filtered_out > 0) {
            llvm::errs() << "apiary:   " << g_annotated_filtered_out
                         << " annotated declaration(s) were rejected by the --source-include filter, so the paths "
                            "below do not match where those declarations actually live:\n";
            for (std::string const &p : g_source_includes) {
                llvm::errs() << "apiary:     --source-include " << p << "\n";
            }
        }
        llvm::errs() << "apiary: refusing to write an empty module; pass --allow-empty if this is intentional.\n";
        // Deliberately writes nothing. An empty-but-valid TU on disk is worse
        // than no file at all: the next build step consumes it happily.
        return 1;
    }

    // Everything the run would write, generated but not yet on disk. See the
    // decision point below for why.
    struct PendingWrite {
        std::string path; // empty -> stdout
        std::string content;
    };
    std::vector<PendingWrite> pending;

    // Sharding: under --num-tu the binding body is split across that many
    // smaller TUs (named off --output), so a heavily instantiated module does
    // not produce one TU large enough to exhaust the compiler's memory.
    if (g_num_tu > 1) {
        if (g_output_path.empty()) {
            llvm::errs() << "apiary: --num-tu requires --output (shard filenames are derived from it).\n";
            return 1;
        }
        for (apiary::ShardFile const &shard : apiary::emit_shards(g_module, opts, g_num_tu, g_output_path)) {
            pending.push_back({shard.path, shard.content});
        }
    } else {
        pending.push_back({g_output_path, apiary::emit(g_module, opts)});
    }

    // Optionally also emit a Python stub (.pyi) file for pyright. The
    // stub mirrors what the C++ binding TU exposes — same py_names,
    // same submodule routing — so adding the flag to a build just adds
    // a sibling .pyi alongside the .cpp.
    if (!g_stub_output.empty()) {
        apiary::PyiOptions stub_opts;
        stub_opts.banner = "module: " + std::string{g_module_name};
        pending.push_back({g_stub_output, apiary::emit_pyi(g_module, stub_opts)});
    }
    if (!g_opaque_output.empty()) {
        pending.push_back({g_opaque_output, apiary::emit_opaque_header(g_module, opts)});
    }

    // Decide BEFORE writing. Emission is where the emitters report what they
    // could not represent, so the exit status is not knowable until every
    // artifact has been generated - but it IS knowable before any of them
    // reaches disk. Writing first left a failing run's output on disk looking
    // fresh: a build system that reruns failed edges recovers, a manual
    // invocation or a tolerant driver does not. This is the same instinct as
    // the empty-module refusal above, which already declines to write rather
    // than leave an empty-but-valid TU for the next step to consume happily.
    apiary::diag::print_summary();
    g_error_count += apiary::diag::errors();
    if (g_error_count > 0) {
        llvm::errs() << "apiary: " << g_error_count << " error(s); refusing to write "
                     << (pending.size() == 1 ? "the generated file" : "the generated files") << ".\n";
        return 1;
    }

    for (PendingWrite const &w : pending) {
        // An empty path means the single-output case with no --output: stdout.
        int const write_rc = w.path.empty() ? write_output(w.content) : write_file(w.path, w.content);
        if (write_rc != 0) {
            return write_rc;
        }
    }
    return 0;
}
