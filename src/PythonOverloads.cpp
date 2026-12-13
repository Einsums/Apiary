//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include "PythonOverloads.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "Diagnostics.hpp"

namespace apiary {

std::vector<std::string> split_instantiation_args(std::string const &combo) {
    std::vector<std::string> parts;
    std::string              current;
    int                      angle = 0;
    for (char const c : combo) {
        if (c == '<') {
            ++angle;
        } else if (c == '>') {
            if (angle > 0) {
                --angle;
            }
        }
        if (c == ',' && angle == 0) {
            std::size_t b = 0;
            std::size_t e = current.size();
            while (b < e && current[b] == ' ') {
                ++b;
            }
            while (e > b && current[e - 1] == ' ') {
                --e;
            }
            parts.push_back(current.substr(b, e - b));
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) {
        std::size_t b = 0;
        std::size_t e = current.size();
        while (b < e && current[b] == ' ') {
            ++b;
        }
        while (e > b && current[e - 1] == ' ') {
            --e;
        }
        parts.push_back(current.substr(b, e - b));
    }
    return parts;
}

std::vector<std::string> dtype_aliases_for(std::string const &cpp_type) {
    std::string t;
    t.reserve(cpp_type.size());
    for (char const c : cpp_type) {
        if (c != ' ') {
            t += c;
        }
    }
    if (t == "float") {
        return {"float32", "float", "f4", "f", "single"};
    }
    if (t == "double") {
        return {"float64", "double", "f8", "d"};
    }
    if (t == "std::complex<float>" || t == "complex<float>") {
        return {"complex64", "c8", "F"};
    }
    if (t == "std::complex<double>" || t == "complex<double>") {
        return {"complex128", "complex", "c16", "D"};
    }
    return {};
}

std::string pick_default_dtype(std::vector<std::string> const &dtype_values_in_order) {
    for (auto const &v : dtype_values_in_order) {
        std::string compact;
        for (char const c : v) {
            if (c != ' ') {
                compact += c;
            }
        }
        if (compact == "double") {
            return "float64";
        }
    }
    if (dtype_values_in_order.empty()) {
        return "";
    }
    auto const aliases = dtype_aliases_for(dtype_values_in_order.front());
    return aliases.empty() ? std::string{} : aliases.front();
}

namespace {

// Whole-token identifier substitution. Mirrors the helper used during
// emission so resolved signatures we compute here match what the
// emitter would produce.
std::string substitute_idents(std::string const &type, std::map<std::string, std::string> const &bindings) {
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

// Build the resolved C++ argument-type signature ``"(t0,t1,...)"`` for
// one instantiation. Used only to test whether two instantiations of
// the same function share an argument signature (the dtype-dispatcher
// precondition).
std::string resolved_arg_signature(BoundFunction const &f, BoundInstantiation const &inst) {
    std::map<std::string, std::string> bindings;
    auto const                         split = split_instantiation_args(inst.type_args);
    for (std::size_t i = 0; i < f.template_param_names.size() && i < split.size(); ++i) {
        bindings[f.template_param_names[i]] = split[i];
    }
    std::string sig = "(";
    for (std::size_t i = 0; i < f.params.size(); ++i) {
        if (i != 0) {
            sig += ',';
        }
        sig += substitute_idents(f.params[i].type, bindings);
    }
    sig += ')';
    return sig;
}

} // namespace

void compute_python_overloads(BoundFunction &f) {
    f.python_overloads.clear();

    // Non-templated function: a single direct entry, no merging needed.
    if (!f.is_template) {
        PythonOverload entry;
        entry.kind    = PythonOverload::Kind::NonTemplate;
        entry.py_name = f.name;
        f.python_overloads.push_back(std::move(entry));
        return;
    }

    // Templated function with no @instantiate_as / @instantiate_bools:
    // no overloads. The emitter already prints a TODO comment for this
    // case; leaving python_overloads empty mirrors that.
    if (f.instantiations.empty()) {
        return;
    }

    // Group instantiations by py_name, preserving listing order.
    std::vector<std::string>                        py_names_in_order;
    std::map<std::string, std::vector<std::size_t>> by_name;
    for (std::size_t i = 0; i < f.instantiations.size(); ++i) {
        auto const &inst = f.instantiations[i];
        if (by_name.find(inst.py_name) == by_name.end()) {
            py_names_in_order.push_back(inst.py_name);
        }
        by_name[inst.py_name].push_back(i);
    }

    for (auto const &py_name : py_names_in_order) {
        auto const &group = by_name[py_name];

        // Bool fan-out path (APIARY_TEMPLATE_KWARGS). Sub-group
        // by the non-bool template-arg tail; each sub-group of 2^N
        // entries collapses into a TemplateKwargsDispatcher.
        if (!f.template_kwargs.empty()) {
            std::map<std::string, std::vector<std::size_t>> by_tail;
            std::vector<std::string>                        tails_in_order;
            std::size_t const                               n = f.template_kwargs.size();
            for (std::size_t const idx : group) {
                auto const  args = split_instantiation_args(f.instantiations[idx].type_args);
                std::string tail;
                for (std::size_t i = n; i < args.size(); ++i) {
                    if (i != n) {
                        tail += ", ";
                    }
                    tail += args[i];
                }
                if (by_tail.find(tail) == by_tail.end()) {
                    tails_in_order.push_back(tail);
                }
                by_tail[tail].push_back(idx);
            }
            for (auto const &tail : tails_in_order) {
                auto const       &sub      = by_tail[tail];
                std::size_t const expected = std::size_t{1} << n;
                if (sub.size() == expected) {
                    PythonOverload entry;
                    entry.kind                  = PythonOverload::Kind::TemplateKwargsDispatcher;
                    entry.py_name               = py_name;
                    entry.instantiation_indices = sub;
                    entry.kwarg_names           = f.template_kwargs;
                    entry.kwarg_defaults        = f.template_kwarg_defaults;
                    f.python_overloads.push_back(std::move(entry));
                } else {
                    // Singleton or partial sub-group: emit each as a
                    // distinct overload. (Rare — happens only with an
                    // INSTANTIATE_AS partial specialization alongside
                    // the bool fan-out.)
                    for (std::size_t const idx : sub) {
                        PythonOverload entry;
                        entry.kind                  = PythonOverload::Kind::SingleInstantiation;
                        entry.py_name               = py_name;
                        entry.instantiation_indices = {idx};
                        f.python_overloads.push_back(std::move(entry));
                    }
                }
            }
            continue;
        }

        // Plain @instantiate_as path. Collapse into DtypeDispatcher iff
        // the group has > 1 entries, all share an argument signature,
        // and every entry's leading template arg is a recognized dtype.
        bool same_signature = group.size() > 1;
        if (same_signature) {
            std::string const ref_sig = resolved_arg_signature(f, f.instantiations[group.front()]);
            for (std::size_t k = 1; k < group.size(); ++k) {
                if (resolved_arg_signature(f, f.instantiations[group[k]]) != ref_sig) {
                    same_signature = false;
                    break;
                }
            }
        }
        bool all_dtype_known = same_signature;
        if (all_dtype_known) {
            for (std::size_t const idx : group) {
                auto const split = split_instantiation_args(f.instantiations[idx].type_args);
                if (split.empty() || dtype_aliases_for(split.front()).empty()) {
                    all_dtype_known = false;
                    break;
                }
            }
        }

        if (same_signature && all_dtype_known) {
            PythonOverload entry;
            entry.kind                  = PythonOverload::Kind::DtypeDispatcher;
            entry.py_name               = py_name;
            entry.instantiation_indices = group;
            entry.dtype_values.reserve(group.size());
            for (std::size_t const idx : group) {
                entry.dtype_values.push_back(split_instantiation_args(f.instantiations[idx].type_args).front());
            }
            entry.default_dtype = pick_default_dtype(entry.dtype_values);
            f.python_overloads.push_back(std::move(entry));
        } else if (group.size() == 1) {
            PythonOverload entry;
            entry.kind                  = PythonOverload::Kind::SingleInstantiation;
            entry.py_name               = py_name;
            entry.instantiation_indices = group;
            f.python_overloads.push_back(std::move(entry));
        } else {
            // Multi-entry group that doesn't merge into a dispatcher:
            // pybind11 uses overload resolution. We still record one
            // PythonOverload per instantiation so the .pyi emitter can
            // emit @overload decorators in declaration order.
            for (std::size_t const idx : group) {
                PythonOverload entry;
                entry.kind                  = PythonOverload::Kind::OverloadSet;
                entry.py_name               = py_name;
                entry.instantiation_indices = {idx};
                f.python_overloads.push_back(std::move(entry));
            }
        }
    }
}

void compute_python_overloads(Module &module_) {
    for (auto &f : module_.functions) {
        compute_python_overloads(f);
    }
}

namespace {

// True for a name Python could bind: an identifier, and not something a stub
// would fail to parse. Deliberately conservative - the names that actually
// occur and are invalid are C++ spellings like ``operator*``.
bool is_python_identifier(std::string const &s) {
    if (s.empty()) {
        return false;
    }
    if ((std::isalpha(static_cast<unsigned char>(s.front())) == 0) && s.front() != '_') {
        return false;
    }
    return std::all_of(s.begin(), s.end(), [](char c) { return (std::isalnum(static_cast<unsigned char>(c)) != 0) || c == '_'; });
}

std::string const *first_arg(DirectiveList const &directives, std::string_view name) {
    for (Directive const &d : directives) {
        if (d.name == name && !d.args.empty()) {
            return &d.args.front();
        }
    }
    return nullptr;
}

// The name Python will actually see. A directive that renames the binding wins
// over the C++ spelling, which is why an ``operator+`` carrying
// APIARY_OPERATOR("__add__") is perfectly bindable and must not be dropped.
// This has to agree with what the emitters do, or the filter removes something
// they would have emitted correctly.
std::string effective_python_name(BoundEntityCommon const &e) {
    for (std::string_view const directive : {"rename", "operator", "getter", "setter"}) {
        if (std::string const *arg = first_arg(e.directives, directive); arg != nullptr) {
            return *arg;
        }
    }
    return e.name;
}

bool unbindable(BoundEntityCommon const &e, char const *kind) {
    std::string const name = effective_python_name(e);
    if (is_python_identifier(name)) {
        return false;
    }
    diag::report("invalid-python-name", e.location,
                 std::string{kind} + " '" + e.qualified_name + "' binds as '" + name +
                     "', which is not a Python identifier; nothing is bound for it. Give it an APIARY_RENAME, or "
                     "APIARY_OPERATOR if it is an operator on a class.");
    return true;
}

template <typename T>
void drop_if(std::vector<T> &items, char const *kind) {
    items.erase(std::remove_if(items.begin(), items.end(), [&](T const &item) { return unbindable(item, kind); }), items.end());
}

void filter_class(BoundClass &cls) {
    drop_if(cls.methods, "method");
    drop_if(cls.fields, "field");
    drop_if(cls.nested_enums, "enum");
    for (BoundClass &nested : cls.nested_classes) {
        filter_class(nested);
    }
    drop_if(cls.nested_classes, "class");
}

} // namespace

namespace {

bool hidden(BoundEntityCommon const &e) {
    return std::any_of(e.directives.begin(), e.directives.end(), [](Directive const &d) { return d.name == "hide"; });
}

bool is_exception(BoundClass const &cls) {
    return std::any_of(cls.directives.begin(), cls.directives.end(), [](Directive const &d) { return d.name == "exception"; });
}

// One thing bound at module scope: what it is, its C++ name, and where.
struct ScopeEntry {
    char const           *kind;
    std::string           qualified_name;
    SourceLocation const *location;
};

class ScopeNames {
  public:
    // Record a class, exception or enum, and report it when the name is taken.
    void add(BoundEntityCommon const &e, char const *kind, std::string const &py_name) {
        std::string const key     = e.submodule.value_or(std::string{}) + ":" + py_name;
        auto const [it, inserted] = _types.try_emplace(key, ScopeEntry{kind, e.qualified_name, &e.location});
        if (!inserted) {
            report(it->second, e, kind, py_name);
        }
    }

    // A function takes the name only from a type; functions overload each other.
    void add_function(BoundFunction const &f) {
        std::string const key = f.submodule.value_or(std::string{}) + ":" + effective_python_name(f);
        if (auto const it = _types.find(key); it != _types.end() && _reported_functions.insert(key + f.qualified_name).second) {
            report(it->second, f, "function", effective_python_name(f));
        }
    }

  private:
    static void report(ScopeEntry const &first, BoundEntityCommon const &second, char const *kind, std::string const &py_name) {
        std::string const scope = second.submodule ? "submodule '" + *second.submodule + "'" : std::string{"the module"};
        // The file's name, not its path: the diagnostic's own location already
        // gives the directory, and both declarations are usually in one tree.
        std::string const &path = first.location->file;
        std::string const  file = path.substr(path.find_last_of("/\\") == std::string::npos ? 0 : path.find_last_of("/\\") + 1);
        diag::report("duplicate-python-name", second.location,
                     std::string{kind} + " '" + second.qualified_name + "' binds as '" + py_name + "' in " + scope + ", where " +
                         first.kind + " '" + first.qualified_name + "' (" + file + ":" + std::to_string(first.location->line) +
                         ") already does; the module would not import. Give one of them an APIARY_RENAME.");
    }

    std::map<std::string, ScopeEntry> _types;
    std::set<std::string>             _reported_functions;
};

// Record a class bound at module scope, and whatever of its nested entities
// land there too. A class the binding holds as a class object (not hidden,
// external or an exception) keeps its nested enums in its own scope, and its
// nested classes as well unless it is a class template, which has no single
// object for them; the rest bind in the module.
// NOLINTNEXTLINE(misc-no-recursion)
void add_class(BoundClass const &cls, ScopeNames &names, bool nested) {
    if (cls.is_external) {
        return;
    }
    bool const  bound = !hidden(cls);
    bool const  holds = bound && !is_exception(cls);
    char const *kind  = is_exception(cls) ? "exception" : (nested ? "nested class" : "class");
    if (bound && cls.is_template) {
        for (BoundInstantiation const &inst : cls.instantiations) {
            names.add(cls, kind, inst.py_name);
        }
    } else if (bound) {
        names.add(cls, kind, effective_python_name(cls));
    }
    if (!holds) {
        for (BoundEnum const &e : cls.nested_enums) {
            if (!hidden(e)) {
                names.add(e, "nested enum", effective_python_name(e));
            }
        }
    }
    if (!holds || cls.is_template) {
        for (BoundClass const &n : cls.nested_classes) {
            add_class(n, names, true);
        }
    }
}

} // namespace

void report_name_collisions(Module const &module_) {
    ScopeNames names;
    for (BoundEnum const &e : module_.enums) {
        if (!hidden(e)) {
            names.add(e, "enum", effective_python_name(e));
        }
    }
    for (BoundClass const &cls : module_.classes) {
        add_class(cls, names, false);
    }
    for (BoundFunction const &f : module_.functions) {
        if (!hidden(f)) {
            names.add_function(f);
        }
    }
}

bool is_python_keyword(std::string_view name) {
    static constexpr std::array<std::string_view, 35> k_keywords = {
        "False",  "None",     "True", "and",    "as",      "assert", "async",  "await",  "break", "class",  "continue", "def",
        "del",    "elif",     "else", "except", "finally", "for",    "from",   "global", "if",    "import", "in",       "is",
        "lambda", "nonlocal", "not",  "or",     "pass",    "raise",  "return", "try",    "while", "with",   "yield"};
    return std::find(k_keywords.begin(), k_keywords.end(), name) != k_keywords.end();
}

namespace {

void escape_keyword(std::string &name) {
    if (is_python_keyword(name)) {
        name += '_';
    }
}

// A name a directive gives (APIARY_RENAME, APIARY_OPERATOR, APIARY_GETTER,
// APIARY_SETTER) is escaped in place; otherwise a keyword C++ name gets an
// APIARY_RENAME, which every emitter already honors. Mirrors
// effective_python_name.
void escape_entity(BoundEntityCommon &e) {
    for (std::string_view const directive : {"rename", "operator", "getter", "setter"}) {
        for (Directive &d : e.directives) {
            if (d.name == directive && !d.args.empty()) {
                escape_keyword(d.args.front());
                return;
            }
        }
    }
    if (is_python_keyword(e.name)) {
        Directive rename;
        rename.name = "rename";
        rename.args = {e.name + "_"};
        e.directives.push_back(std::move(rename));
    }
}

void escape_params(std::vector<BoundParam> &params) {
    for (BoundParam &p : params) {
        escape_keyword(p.name);
    }
}

void escape_instantiations(std::vector<BoundInstantiation> &instantiations) {
    for (BoundInstantiation &inst : instantiations) {
        escape_keyword(inst.py_name);
    }
}

void escape_enum(BoundEnum &e) {
    escape_entity(e);
    for (BoundEnumerator &v : e.enumerators) {
        if (is_python_keyword(v.name)) {
            v.py_name = v.name + "_";
        }
    }
}

// NOLINTNEXTLINE(misc-no-recursion)
void escape_class(BoundClass &cls) {
    escape_entity(cls);
    escape_instantiations(cls.instantiations);
    for (BoundMethod &m : cls.ctors) {
        escape_params(m.params);
    }
    for (BoundMethod &m : cls.methods) {
        escape_entity(m);
        escape_params(m.params);
    }
    for (BoundField &f : cls.fields) {
        escape_entity(f);
    }
    for (BoundProperty &p : cls.properties) {
        escape_keyword(p.py_name);
    }
    for (BoundEnum &e : cls.nested_enums) {
        escape_enum(e);
    }
    for (BoundClass &n : cls.nested_classes) {
        escape_class(n);
    }
}

} // namespace

void escape_python_keywords(Module &module_) {
    for (BoundFunction &f : module_.functions) {
        escape_entity(f);
        escape_params(f.params);
        escape_instantiations(f.instantiations);
        for (PythonOverload &o : f.python_overloads) {
            escape_keyword(o.py_name);
        }
        for (std::string &k : f.template_kwargs) {
            escape_keyword(k);
        }
    }
    for (BoundEnum &e : module_.enums) {
        escape_enum(e);
    }
    for (BoundClass &cls : module_.classes) {
        escape_class(cls);
    }
    for (BoundOpaque &o : module_.opaques) {
        escape_entity(o);
    }
}

namespace {

bool has(BoundEntityCommon const &e, std::string_view directive) {
    return std::any_of(e.directives.begin(), e.directives.end(), [&](Directive const &d) { return d.name == directive; });
}

std::string const *holder_of(BoundClass const &cls) {
    for (Directive const &d : cls.directives) {
        if (d.name == "holder" && !d.args.empty()) {
            return &d.args.front();
        }
    }
    return nullptr;
}

// A class's name without template arguments, as a base names it.
std::string class_key(std::string const &name) {
    return name.substr(0, name.find('<'));
}

// Every bound class, nested ones included, by class_key.
// NOLINTNEXTLINE(misc-no-recursion)
void index_classes(std::vector<BoundClass> &classes, std::map<std::string, BoundClass *> &out) {
    for (BoundClass &cls : classes) {
        if (!cls.is_external) {
            out.emplace(class_key(cls.qualified_name), &cls);
        }
        index_classes(cls.nested_classes, out);
    }
}

// What an override must match: the name and the parameter types, the
// qualifiers included.
std::string override_key(BoundMethod const &m) {
    std::string key = m.name + "(";
    for (BoundParam const &p : m.params) {
        key += (p.type_canonical.empty() ? p.type : p.type_canonical) + ",";
    }
    return key + ")" + (m.is_const ? " const" : "") + m.ref_qualifier;
}

// A property accessor is overridden in Python by a property, which the
// override macros cannot call, so only ordinary methods and operators count.
bool overridable(BoundMethod const &m) {
    return m.is_virtual && !m.is_static && !m.is_destructor && !m.specifiers.is_final && !hidden(m) && !has(m, "getter") &&
           !has(m, "setter");
}

// The top-level template arguments of a spelling like ``ns::Base<double, 2>``,
// trimmed; empty when it has none.
std::vector<std::string> template_args_of(std::string const &spelling) {
    std::vector<std::string> out;
    std::size_t const        open = spelling.find('<');
    if (open == std::string::npos || spelling.back() != '>') {
        return out;
    }
    auto const trimmed = [](std::string const &s) {
        std::size_t const b = s.find_first_not_of(' ');
        return b == std::string::npos ? std::string{} : s.substr(b, s.find_last_not_of(' ') - b + 1);
    };
    int         depth = 0;
    std::string arg;
    for (std::size_t i = open + 1; i + 1 < spelling.size(); ++i) {
        char const c = spelling[i];
        if (c == '<' || c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == '>' || c == ')' || c == ']' || c == '}') {
            --depth;
        } else if (c == ',' && depth == 0) {
            out.push_back(trimmed(arg));
            arg.clear();
            continue;
        }
        arg += c;
    }
    out.push_back(trimmed(arg));
    return out;
}

// `text` with each whole identifier in `names` replaced by its value, and,
// when `params` is given, each ``type-parameter-0-N`` (a class template's own
// parameter in a canonical type) by ``params[N]``. One pass, so a value that
// names another parameter is not replaced again.
std::string substitute_args(std::string const &text, std::map<std::string, std::string> const &names,
                            std::vector<std::string> const *params = nullptr) {
    static constexpr std::string_view canonical_param = "type-parameter-0-";
    auto const                        is_start        = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    auto const                        is_cont         = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    std::string                       out;
    std::size_t                       i = 0;
    while (i < text.size()) {
        if (params != nullptr && text.compare(i, canonical_param.size(), canonical_param) == 0) {
            std::size_t j = i + canonical_param.size();
            while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j])) != 0) {
                ++j;
            }
            std::size_t const n = std::stoul(text.substr(i + canonical_param.size(), j - i - canonical_param.size()));
            out += n < params->size() ? (*params)[n] : text.substr(i, j - i);
            i = j;
            continue;
        }
        if (!is_start(text[i]) || (i > 0 && is_cont(text[i - 1]))) {
            out += text[i++];
            continue;
        }
        std::size_t j = i;
        while (j < text.size() && is_cont(text[j])) {
            ++j;
        }
        std::string const word = text.substr(i, j - i);
        auto const        it   = names.find(word);
        out += it == names.end() ? word : it->second;
        i = j;
    }
    return out;
}

// A base as the derived class spells it, written and canonical.
struct BaseSpelling {
    std::string written;
    std::string canonical;
};

// The bases of `cls`, as it spells them.
std::vector<BaseSpelling> bases_of(BoundClass const &cls) {
    std::vector<BaseSpelling> out;
    for (std::size_t i = 0; i < cls.bases.size(); ++i) {
        out.push_back({cls.bases[i], i < cls.bases_canonical.size() ? cls.bases_canonical[i] : cls.bases[i]});
    }
    return out;
}

// The exposed virtuals of the bound bases `bases` spells, nearest first,
// skipping any `seen` (overridden nearer); final ones end the chain for their
// signature. A class template base's virtuals have its template arguments,
// as `bases` spells them, put in for its parameters.
// NOLINTNEXTLINE(misc-no-recursion)
void collect_inherited(std::vector<BaseSpelling> const &bases, std::map<std::string, BoundClass *> const &classes,
                       std::set<std::string> &seen, std::vector<BoundMethod> &out) {
    for (BaseSpelling const &base : bases) {
        auto const it = classes.find(class_key(base.written));
        if (it == classes.end()) {
            continue;
        }
        BoundClass const                  &b = *it->second;
        std::map<std::string, std::string> written;
        std::map<std::string, std::string> canonical;
        std::vector<std::string>           canonical_args;
        if (b.is_template) {
            std::vector<std::string> const args = template_args_of(base.written);
            canonical_args                      = template_args_of(base.canonical);
            // A parameter pack or a defaulted argument the spelling leaves
            // out does not line up; such a base's virtuals stay out.
            if (args.size() != b.template_param_names.size() || canonical_args.size() != args.size()) {
                continue;
            }
            for (std::size_t i = 0; i < args.size(); ++i) {
                written.emplace(b.template_param_names[i], args[i]);
                canonical.emplace(b.template_param_names[i], canonical_args[i]);
            }
        }
        auto const in_written   = [&](std::string const &s) { return b.is_template ? substitute_args(s, written) : s; };
        auto const in_canonical = [&](std::string const &s) { return b.is_template ? substitute_args(s, canonical, &canonical_args) : s; };
        for (BoundMethod m : b.methods) {
            if (!m.is_virtual || m.is_static || m.is_destructor) {
                continue;
            }
            m.return_type           = in_written(m.return_type);
            m.return_type_canonical = in_canonical(m.return_type_canonical);
            for (BoundParam &p : m.params) {
                p.type           = in_written(p.type);
                p.type_canonical = in_canonical(p.type_canonical);
            }
            m.specifiers.noexcept_spec = in_written(m.specifiers.noexcept_spec);
            if (seen.insert(override_key(m)).second && overridable(m)) {
                out.push_back(std::move(m));
            }
        }
        std::vector<BaseSpelling> next = bases_of(b);
        for (BaseSpelling &n : next) {
            n.written   = in_written(n.written);
            n.canonical = in_canonical(n.canonical);
        }
        collect_inherited(next, classes, seen, out);
    }
}

} // namespace

void prepare_trampolines(Module &module_) {
    std::map<std::string, BoundClass *> classes;
    index_classes(module_.classes, classes);

    // The hierarchies, as sets of class keys joined through bound bases.
    std::map<std::string, std::string>              parent;
    std::function<std::string(std::string const &)> root = [&](std::string const &k) {
        auto it = parent.find(k);
        if (it == parent.end() || it->second == k) {
            return k;
        }
        std::string r = root(it->second);
        parent[k]     = r;
        return r;
    };
    for (auto const &[key, cls] : classes) {
        parent.emplace(key, key);
        for (std::string const &base : cls->bases) {
            std::string const base_key = class_key(base);
            if (classes.count(base_key) != 0U) {
                parent.emplace(base_key, base_key);
                parent[root(key)] = root(base_key);
            }
        }
    }

    std::set<std::string> smart_roots;
    for (auto const &entry : classes) {
        BoundClass *const  cls = entry.second;
        std::string const &key = entry.first;
        if (!has(*cls, "trampoline") || hidden(*cls)) {
            continue;
        }
        auto invalid = [&](std::string const &why) {
            diag::report("invalid-trampoline", cls->location, "APIARY_TRAMPOLINE on '" + cls->qualified_name + "': " + why);
        };
        if (cls->is_final) {
            invalid("the class is final, so nothing can derive from it, the trampoline included.");
            continue;
        }
        if (holder_of(*cls) != nullptr) {
            invalid("under pybind11 a trampolined class is held by py::smart_holder, which keeps a Python subclass alive in "
                    "a std::shared_ptr or std::unique_ptr too; remove its APIARY_HOLDER(" +
                    *holder_of(*cls) + ").");
            continue;
        }
        std::set<std::string> seen;
        for (BoundMethod const &m : cls->methods) {
            if (m.is_virtual && !m.is_static && !m.is_destructor) {
                seen.insert(override_key(m));
            }
        }
        cls->inherited_virtuals.clear();
        collect_inherited(bases_of(*cls), classes, seen, cls->inherited_virtuals);
        auto const accessor = std::find_if(cls->methods.begin(), cls->methods.end(), [](BoundMethod const &m) {
            return m.is_pure_virtual && (has(m, "getter") || has(m, "setter"));
        });
        if (accessor != cls->methods.end()) {
            invalid("the pure virtual '" + accessor->name +
                    "' binds as a property, which a trampoline cannot override, so a Python subclass could not implement it.");
            continue;
        }
        bool const own = std::any_of(cls->methods.begin(), cls->methods.end(), overridable);
        if (!own && cls->inherited_virtuals.empty()) {
            invalid("it has no exposed virtual method for Python to override.");
            continue;
        }
        smart_roots.insert(root(key));
    }
    for (auto const &[key, cls] : classes) {
        if (smart_roots.count(root(key)) == 0U) {
            continue;
        }
        std::string const *holder = holder_of(*cls);
        if (holder != nullptr && *holder == "std::unique_ptr") {
            diag::report("invalid-trampoline", cls->location,
                         "'" + cls->qualified_name +
                             "' shares a class hierarchy with an APIARY_TRAMPOLINE class, which pybind11 holds by "
                             "py::smart_holder, and it cannot be mixed with APIARY_HOLDER(std::unique_ptr); remove the holder.");
        } else if (holder == nullptr) {
            cls->smart_holder = true;
        }
    }
}

namespace {

// The classes Apiary binds, by class_key, and the spellings of its
// APIARY_OPAQUE containers.
// NOLINTNEXTLINE(misc-no-recursion)
void collect_bound_types(std::vector<BoundClass> const &classes, std::set<std::string> &out) {
    for (BoundClass const &cls : classes) {
        if (!hidden(cls)) {
            out.insert(class_key(cls.qualified_name));
        }
        collect_bound_types(cls.nested_classes, out);
    }
}

class UnbindableParameters {
  public:
    UnbindableParameters(Module const &module_, bool nanobind) : _nanobind(nanobind) {
        collect_bound_types(module_.classes, _classes);
        for (BoundOpaque const &o : module_.opaques) {
            _opaques.insert(o.spellings.begin(), o.spellings.end());
        }
    }

    // The reason `p` cannot be converted, or empty.
    std::string why(BoundParam const &p) const {
        if (p.class_type.empty() || (_classes.count(class_key(p.class_type)) == 0U && _opaques.count(p.class_type) == 0U)) {
            return {};
        }
        std::string const lib = _nanobind ? "nanobind" : "pybind11";
        if (p.passing == ParamPassing::Value && p.move_only) {
            return "'" + p.class_type + "' cannot be copied, and " + lib +
                   " cannot move a bound object out of its Python object into a parameter taken by value. Take it by reference";
        }
        if (p.passing == ParamPassing::RvalueRef && !_nanobind) {
            return "pybind11 converts a bound class to an lvalue, which a parameter taken by rvalue reference cannot bind to. Take it by "
                   "reference" +
                   std::string(p.move_only ? "" : " or by value");
        }
        return {};
    }

    // True, after reporting it, when `fn` has a parameter that cannot be converted.
    bool refuse(BoundEntityCommon const &fn, std::vector<BoundParam> const &params, std::string const &what) const {
        if (hidden(fn)) {
            return false;
        }
        for (BoundParam const &p : params) {
            std::string const reason = why(p);
            if (!reason.empty()) {
                diag::report("unbindable-parameter", fn.location,
                             what + " '" + fn.qualified_name + "' is not bound: its parameter '" + p.name + "' (" + p.type + ") " +
                                 "cannot be converted. " + reason + ", or hide it with APIARY_HIDE.");
                return true;
            }
        }
        return false;
    }

  private:
    bool                  _nanobind;
    std::set<std::string> _classes;
    std::set<std::string> _opaques;
};

// NOLINTNEXTLINE(misc-no-recursion)
void filter_parameters(std::vector<BoundClass> &classes, UnbindableParameters const &check) {
    for (BoundClass &cls : classes) {
        if (cls.is_external) {
            continue;
        }
        // A deleted constructor, or one APIARY_NOCOPY or APIARY_NOMOVE leaves
        // out, is never bound, so its parameters need no conversion.
        auto const refuse = [&](std::vector<BoundMethod> &methods, std::string const &what) {
            auto const drop = std::remove_if(methods.begin(), methods.end(), [&](BoundMethod const &m) {
                return !m.is_deleted && !left_out_by_nocopy_nomove(cls, m) && check.refuse(m, m.params, what);
            });
            methods.erase(drop, methods.end());
        };
        refuse(cls.ctors, "the constructor");
        refuse(cls.methods, "the method");
        filter_parameters(cls.nested_classes, check);
    }
}

} // namespace

// The class a parameter's default is converted to, as class_key spells it, when
// it is a class in no namespace the binding library converts by itself;
// empty otherwise. A type that depends on a template parameter gives its class
// template's name.
std::string default_class(BoundParam const &p) {
    if (!p.default_value) {
        return {};
    }
    std::string type = p.class_type;
    if (type.empty()) {
        // A dependent type: only a class template's specialization counts.
        type = p.type_canonical.empty() ? p.type : p.type_canonical;
        if (type.find('<') == std::string::npos) {
            return {};
        }
        for (std::string_view const affix : {"const ", "volatile "}) {
            while (type.compare(0, affix.size(), affix) == 0) {
                type.erase(0, affix.size());
            }
        }
        while (!type.empty() && (type.back() == '&' || type.back() == ' ' || type.back() == '*')) {
            if (type.back() == '*') {
                return {}; // a pointer's default is a pointer
            }
            type.pop_back();
        }
    }
    if (type.compare(0, 2, "::") == 0) {
        type.erase(0, 2);
    }
    if (type.compare(0, 5, "std::") == 0) {
        return {};
    }
    return class_key(type);
}

// NOLINTNEXTLINE(misc-no-recursion)
void report_unbound_defaults(std::vector<BoundParam> const &params, BoundEntityCommon const &fn, std::set<std::string> const &bound) {
    if (hidden(fn)) {
        return;
    }
    for (BoundParam const &p : params) {
        std::string const cls = default_class(p);
        if (!cls.empty() && bound.count(cls) == 0U) {
            diag::report("unbound-default", fn.location,
                         "the default of parameter '" + p.name + "' of '" + fn.qualified_name + "' is a '" + p.type +
                             "', a class this module does not bind. The binding converts a default when it registers the function, "
                             "so the module will not import unless another module of the extension binds the class first.");
        }
    }
}

// NOLINTNEXTLINE(misc-no-recursion)
void report_unbound_defaults(std::vector<BoundClass> const &classes, std::set<std::string> const &bound) {
    for (BoundClass const &cls : classes) {
        if (cls.is_external || hidden(cls)) {
            continue;
        }
        for (BoundMethod const &m : cls.ctors) {
            if (!m.is_deleted && !left_out_by_nocopy_nomove(cls, m)) {
                report_unbound_defaults(m.params, m, bound);
            }
        }
        for (BoundMethod const &m : cls.methods) {
            report_unbound_defaults(m.params, m, bound);
        }
        report_unbound_defaults(cls.nested_classes, bound);
    }
}

void report_unbindable_parameters(Module &module_, bool nanobind) {
    std::set<std::string> bound;
    collect_bound_types(module_.classes, bound);
    for (BoundFunction const &f : module_.functions) {
        report_unbound_defaults(f.params, f, bound);
    }
    report_unbound_defaults(module_.classes, bound);

    UnbindableParameters const check(module_, nanobind);
    auto const                 drop = std::remove_if(module_.functions.begin(), module_.functions.end(),
                                                     [&](BoundFunction const &f) { return check.refuse(f, f.params, "the function"); });
    module_.functions.erase(drop, module_.functions.end());
    filter_parameters(module_.classes, check);
}

void drop_unbindable_names(Module &module_) {
    drop_if(module_.functions, "function");
    drop_if(module_.enums, "enum");
    for (BoundClass &cls : module_.classes) {
        filter_class(cls);
    }
    drop_if(module_.classes, "class");
}

namespace {

// Replace whole identifier tokens only, so substituting ``T`` does not maul
// ``Tensor``.
std::string replace_identifier(std::string const &text, std::string const &name, std::string const &value) {
    auto is_start = [](char c) { return (std::isalpha(static_cast<unsigned char>(c)) != 0) || c == '_'; };
    auto is_cont  = [](char c) { return (std::isalnum(static_cast<unsigned char>(c)) != 0) || c == '_'; };

    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        if (!is_start(text[i])) {
            out += text[i++];
            continue;
        }
        std::size_t j = i + 1;
        while (j < text.size() && is_cont(text[j])) {
            ++j;
        }
        std::string const token = text.substr(i, j - i);
        out += (token == name) ? value : token;
        i = j;
    }
    return out;
}

} // namespace

std::vector<ExpandedParam> expand_parameter_pack(std::vector<ExpandedParam> const &params,
                                                 std::vector<std::string> const   &template_param_names,
                                                 std::vector<std::string> const   &type_args) {
    std::vector<ExpandedParam> out;
    out.reserve(params.size());

    for (ExpandedParam const &p : params) {
        constexpr std::string_view k_ellipsis = "...";
        if (p.type.size() <= k_ellipsis.size() || p.type.compare(p.type.size() - k_ellipsis.size(), k_ellipsis.size(), k_ellipsis) != 0) {
            out.push_back(p);
            continue;
        }
        std::string const base = p.type.substr(0, p.type.size() - k_ellipsis.size());

        // Which template parameter is the pack? The last one whose name appears
        // in the parameter's type - `Ts...`, `Ts const &...`, `Wrapper<Ts>...`.
        std::size_t pack_index = std::string::npos;
        std::string pack_name;
        for (std::size_t i = 0; i < template_param_names.size(); ++i) {
            std::string const &name = template_param_names[i];
            if (!name.empty() && replace_identifier(base, name, "\x01") != base) {
                pack_index = i;
                pack_name  = name;
            }
        }
        if (pack_index == std::string::npos || pack_index >= type_args.size()) {
            // Nothing to expand against; leave it alone rather than invent an
            // arity. The caller's diagnostic still fires on the `...`.
            out.push_back(p);
            continue;
        }

        for (std::size_t k = pack_index; k < type_args.size(); ++k) {
            ExpandedParam expanded;
            expanded.type = replace_identifier(base, pack_name, type_args[k]);
            // pybind11 needs one py::arg per parameter and Python needs distinct
            // names, so index them from the pack's own start.
            expanded.name = p.name.empty() ? std::string{} : p.name + std::to_string(k - pack_index);
            out.push_back(std::move(expanded));
        }
    }
    return out;
}

} // namespace apiary
