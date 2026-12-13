//----------------------------------------------------------------------------------------------
// Copyright (c) The Einsums Developers. All rights reserved.
// Licensed under the MIT License. See LICENSE.txt in the project root for license information.
//----------------------------------------------------------------------------------------------

#include "Visitor.hpp"

#include <algorithm>
#include <cctype>
#include <utility>
#include <variant>

#include "AnnotationParser.hpp"
#include "ClangCompat.hpp"
#include "Diagnostics.hpp"
#include "DocComment.hpp"
#include "DocExtractor.hpp"
#include "InstantiateParser.hpp"
#include "TypeTranslator.hpp"
#include "clang/AST/ASTConcept.h"
#include "clang/AST/Attr.h"
#include "clang/AST/CXXInheritance.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/ExprConcepts.h"
#include "clang/AST/PrettyPrinter.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Lex/Lexer.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/raw_ostream.h"

namespace apiary {

namespace {

// Convert a clang SourceLocation into the plain-string form the IR uses.
SourceLocation to_ir_location(clang::SourceLocation loc, clang::SourceManager const &sm) {
    SourceLocation out;
    out.file   = sm.getFilename(loc).str();
    out.line   = sm.getSpellingLineNumber(loc);
    out.column = sm.getSpellingColumnNumber(loc);
    return out;
}

DirectiveList parse_attached_directives(clang::Decl const *decl) {
    DirectiveList out;
    for (auto const *attr : decl->specific_attrs<clang::AnnotateAttr>()) {
        if (auto d = parse_annotation(attr->getAnnotation())) {
            out.push_back(std::move(*d));
        }
    }
    return out;
}

// An expression as source-like C++: a default argument, a requires-clause, a
// noexcept or explicit condition. Types inside it are fully qualified so a
// renderer can relativize them against the enclosing namespace.
std::string print_expr(clang::Expr const *e, clang::ASTContext const &ctx) {
    std::string              printed;
    llvm::raw_string_ostream os(printed);
    clang::PrintingPolicy    policy = clang_compat::printing_policy(ctx);
    policy.SuppressTagKeyword     = true;
    policy.FullyQualifiedName     = true;
    policy.SuppressUnwrittenScope = false;
    e->printPretty(os, nullptr, policy);
    return printed;
}

// Build the BoundParam list for a function/method declaration. Default
// argument expressions are captured as their pretty-printed source form.
// Whether a class has a usable copy constructor: a declared one that is
// public and not deleted, or an implicit one that would be. The implicit one
// is only declared once something needs it, so when it is not there yet this
// works out the core rules for it: a user-declared move constructor or move
// assignment deletes it, as does a base or member that cannot be copied or a
// member that is an rvalue reference. A class without a definition is taken
// to copy, so nothing is refused on a guess.
// NOLINTNEXTLINE(misc-no-recursion)
bool copy_constructible(clang::CXXRecordDecl const *rd, int depth = 0) {
    rd = rd != nullptr ? rd->getDefinition() : nullptr;
    if (rd == nullptr || depth > 32) {
        return true;
    }
    bool declared = false;
    for (clang::CXXConstructorDecl const *ctor : rd->ctors()) {
        if (ctor->isCopyConstructor()) {
            declared = true;
            if (!ctor->isDeleted() && ctor->getAccess() == clang::AS_public) {
                return true;
            }
        }
    }
    if (declared || rd->hasUserDeclaredMoveConstructor() || rd->hasUserDeclaredMoveAssignment()) {
        return false;
    }
    auto copies = [&](clang::QualType t) {
        t = t.getCanonicalType();
        while (auto const *arr = llvm::dyn_cast<clang::ArrayType>(t.getTypePtr())) {
            t = arr->getElementType().getCanonicalType();
        }
        if (t->isRValueReferenceType()) {
            return false;
        }
        auto const *member = t->getAsCXXRecordDecl();
        return member == nullptr || t->isReferenceType() || copy_constructible(member, depth + 1);
    };
    for (clang::CXXBaseSpecifier const &base : rd->bases()) {
        if (!copies(base.getType())) {
            return false;
        }
    }
    return std::all_of(rd->field_begin(), rd->field_end(), [&](clang::FieldDecl const *f) { return copies(f->getType()); });
}

std::vector<BoundParam> build_params(clang::FunctionDecl const *fn, clang::ASTContext const &ctx) {
    std::vector<BoundParam> params;
    params.reserve(fn->getNumParams());
    for (clang::ParmVarDecl const *p : fn->parameters()) {
        BoundParam bp;
        bp.name           = p->getNameAsString();
        bp.type           = translate_type(p->getType(), ctx);
        bp.type_canonical = translate_type(p->getType().getCanonicalType(), ctx);
        bp.py_type        = translate_python_type(p->getType(), ctx);

        clang::QualType const type = p->getType();
        if (type->isLValueReferenceType()) {
            bp.passing = ParamPassing::LvalueRef;
        } else if (type->isRValueReferenceType()) {
            bp.passing = ParamPassing::RvalueRef;
        }
        clang::QualType const value = type.getNonReferenceType().getCanonicalType().getUnqualifiedType();
        if (!value->isDependentType()) {
            if (clang::CXXRecordDecl const *rd = value->getAsCXXRecordDecl()) {
                bp.class_type = translate_type(value, ctx);
                bp.move_only  = !copy_constructible(rd);
            }
        }
        if (p->hasDefaultArg() && !p->hasUninstantiatedDefaultArg()) {
            if (clang::Expr const *def = p->getDefaultArg()) {
                std::string printed = print_expr(def, ctx);
                // An UNSCOPED enum's enumerator is written bare (`V0`), and
                // printPretty keeps the written form - FullyQualifiedName
                // governs type printing, not this. The generated TU is at
                // global scope, so a bare `V0` is an undeclared identifier
                // there and the binding does not compile. Ask the declaration
                // for its qualified name instead; since C++11 an unscoped
                // enumerator may be qualified by its enum, so the same spelling
                // works for both kinds and scoped enums (already qualified)
                // come out unchanged.
                if (auto const *ref = llvm::dyn_cast<clang::DeclRefExpr>(def->IgnoreParenImpCasts())) {
                    if (auto const *enumerator = llvm::dyn_cast<clang::EnumConstantDecl>(ref->getDecl())) {
                        printed = enumerator->getQualifiedNameAsString();
                        if (auto const *owner = llvm::dyn_cast<clang::EnumDecl>(enumerator->getDeclContext())) {
                            bp.default_enum       = owner->getQualifiedNameAsString();
                            bp.default_enumerator = enumerator->getNameAsString();
                        }
                    }
                }
                bp.default_value    = printed;
                bp.default_value_py = translate_python_default(printed);
                // A bare braced initializer (`= {}`, `= {1, 2}`) takes its type
                // from the parameter, which the binding's `py::arg(...) = ...`
                // cannot: operator= is a template and does not deduce from a
                // braced list. Spell the parameter's type in front of it. An
                // empty one on a pointer is null; on an optional it is None.
                if (!printed.empty() && printed.front() == '{') {
                    clang::QualType const value_type = p->getType().getNonReferenceType().getUnqualifiedType();
                    bool const            empty      = printed == "{}";
                    if (empty && (value_type->isPointerType() || value_type->isNullPtrType() || value_type->isMemberPointerType())) {
                        bp.default_value    = "nullptr";
                        bp.default_value_py = "None";
                    } else {
                        bp.default_value         = translate_type(value_type, ctx) + printed;
                        bool const optional_type = llvm::StringRef(bp.py_type).ends_with(" | None");
                        if (!(empty && optional_type)) {
                            bp.default_value_py = "...";
                        }
                    }
                }
            }
        }
        params.push_back(std::move(bp));
    }
    return params;
}

// Substitute `{name}` placeholders in `template_str` with values from
// `bindings` (template-param-name -> concrete-arg). Unknown placeholders
// are left untouched so the user notices them in the generated Python
// identifier and can fix the template.
std::string substitute_name_template(std::string const &template_str, std::vector<std::string> const &param_names,
                                     std::vector<std::string> const &combo_values) {
    std::string out = template_str;
    for (std::size_t i = 0; i < param_names.size() && i < combo_values.size(); ++i) {
        std::string const  placeholder = "{" + param_names[i] + "}";
        std::string const &value       = combo_values[i];
        // Sanitize the value so the resulting identifier is valid Python.
        std::string clean;
        bool        last_underscore = false;
        for (char const ch : value) {
            bool const is_ident = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
            if (is_ident) {
                clean += ch;
                last_underscore = false;
            } else if (!last_underscore && !clean.empty()) {
                clean += '_';
                last_underscore = true;
            }
        }
        while (!clean.empty() && clean.back() == '_') {
            clean.pop_back();
        }
        std::size_t pos = 0;
        while ((pos = out.find(placeholder, pos)) != std::string::npos) {
            out.replace(pos, placeholder.size(), clean);
            pos += clean.size();
        }
    }
    return out;
}

// Split a per-instantiation comma-joined string back into individual
// values, respecting <> nesting. e.g. "float, 2" -> ["float", "2"];
// "std::complex<float>, 3" -> ["std::complex<float>", "3"].
std::vector<std::string> split_combo(std::string const &combo) {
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
            // trim leading/trailing space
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

// ---- enum non-type template parameters -----------------------------------
//
// A class/function template parameter can be a non-type parameter of enum
// type, e.g. ``template <Layout L>``, instantiated with enumerators such as
// ``L(Layout::RowMajor, Layout::ColumnMajor)``. Unlike an integer NTTP, an
// enumerator written ``Layout::RowMajor`` does not resolve at the global scope
// where the bindings are emitted, so we rewrite each value to its fully
// qualified form (``einsums::fixture::Layout::RowMajor``) and validate that it
// names a real enumerator. The Python name uses just the enumerator leaf.

struct EnumNTTP {
    /// True if this template parameter is a non-type parameter of enum type.
    bool        is_enum = false;
    /// Fully-qualified enum type name, e.g. "einsums::fixture::Layout".
    std::string type_fq;
    /// {leaf, fully-qualified value} for every enumerator of the type.
    std::vector<std::pair<std::string, std::string>> enumerators;
};

// One EnumNTTP per template parameter, in declaration order. Works for both
// class and function templates; parameters that aren't enum NTTPs get a
// default (is_enum == false) entry so positions line up with type_args.
std::vector<EnumNTTP> collect_enum_nttps(clang::NamedDecl const *decl) {
    std::vector<EnumNTTP>               out;
    clang::TemplateParameterList const *params = nullptr;
    if (auto const *rd = clang::dyn_cast<clang::CXXRecordDecl>(decl)) {
        if (auto const *t = rd->getDescribedClassTemplate()) {
            params = t->getTemplateParameters();
        }
    } else if (auto const *fd = clang::dyn_cast<clang::FunctionDecl>(decl)) {
        if (auto const *t = fd->getDescribedFunctionTemplate()) {
            params = t->getTemplateParameters();
        }
    }
    if (params == nullptr) {
        return out;
    }
    out.reserve(params->size());
    for (clang::NamedDecl const *p : *params) {
        EnumNTTP info;
        if (auto const *nttp = clang::dyn_cast<clang::NonTypeTemplateParmDecl>(p)) {
            if (auto const *et = nttp->getType()->getAs<clang::EnumType>()) {
                clang::EnumDecl const *ed = et->getDecl();
                info.is_enum              = true;
                info.type_fq              = ed->getQualifiedNameAsString();
                for (clang::EnumConstantDecl const *ec : ed->enumerators()) {
                    info.enumerators.emplace_back(ec->getNameAsString(), info.type_fq + "::" + ec->getNameAsString());
                }
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

bool any_enum_nttp(std::vector<EnumNTTP> const &enums) {
    return std::any_of(enums.begin(), enums.end(), [](EnumNTTP const &e) { return e.is_enum; });
}

// Match a written value (``Layout::RowMajor``, bare ``RowMajor``, or already
// fully qualified) to one of the enum's enumerators by its trailing token.
// On success fq_out/leaf_out get the canonical forms; returns false otherwise.
bool resolve_enum_value(EnumNTTP const &info, std::string const &written, std::string &fq_out, std::string &leaf_out) {
    std::string leaf = written;
    if (auto const pos = leaf.rfind("::"); pos != std::string::npos) {
        leaf = leaf.substr(pos + 2);
    }
    std::size_t b = 0;
    std::size_t e = leaf.size();
    while (b < e && (std::isspace(static_cast<unsigned char>(leaf[b])) != 0)) {
        ++b;
    }
    while (e > b && (std::isspace(static_cast<unsigned char>(leaf[e - 1])) != 0)) {
        --e;
    }
    leaf = leaf.substr(b, e - b);
    for (auto const &en : info.enumerators) {
        if (en.first == leaf) {
            fq_out   = en.second;
            leaf_out = leaf;
            return true;
        }
    }
    return false;
}

// Rewrite the enum-typed positions of a flat, comma-joined type-argument string
// to their fully-qualified enumerator form. Returns "" on success (type_args
// updated in place) or a diagnostic naming the offending value. No-op when the
// template has no enum NTTPs.
std::string qualify_enum_args_flat(std::string &type_args, std::vector<EnumNTTP> const &enums) {
    if (!any_enum_nttp(enums)) {
        return "";
    }
    std::vector<std::string> vals = split_combo(type_args);
    for (std::size_t i = 0; i < vals.size() && i < enums.size(); ++i) {
        if (!enums[i].is_enum) {
            continue;
        }
        std::string fq;
        std::string leaf;
        if (!resolve_enum_value(enums[i], vals[i], fq, leaf)) {
            return "'" + vals[i] + "' is not an enumerator of enum " + enums[i].type_fq;
        }
        vals[i] = fq;
    }
    std::string out;
    for (std::size_t i = 0; i < vals.size(); ++i) {
        if (i != 0) {
            out += ", ";
        }
        out += vals[i];
    }
    type_args = out;
    return "";
}

// Build the Python-name token string for a combo: enum-typed positions become
// the bare enumerator leaf, everything else is left as written. Fed to
// sanitize_python_name. No-op when the template has no enum NTTPs.
std::string leafize_combo_for_pyname(std::string const &combo, std::vector<EnumNTTP> const &enums) {
    if (!any_enum_nttp(enums)) {
        return combo;
    }
    std::vector<std::string> vals = split_combo(combo);
    for (std::size_t i = 0; i < vals.size() && i < enums.size(); ++i) {
        if (!enums[i].is_enum) {
            continue;
        }
        std::string fq;
        std::string leaf;
        if (resolve_enum_value(enums[i], vals[i], fq, leaf)) {
            vals[i] = leaf;
        }
    }
    std::string out;
    for (std::size_t i = 0; i < vals.size(); ++i) {
        if (i != 0) {
            out += ", ";
        }
        out += vals[i];
    }
    return out;
}

// Parse a stringified macro-argument list of double-quoted identifiers,
// e.g. ``"trans_a", "trans_b"`` -> ``{"trans_a", "trans_b"}``. The
// payload comes from ``#__VA_ARGS__`` so each name is wrapped in
// embedded double quotes that need to be stripped. Whitespace around
// commas is tolerated; nothing else is.
std::vector<std::string> parse_quoted_string_list(std::string const &payload) {
    std::vector<std::string> out;
    std::string              current;
    bool                     in_quotes = false;
    for (char const c : payload) {
        if (c == '"') {
            in_quotes = !in_quotes;
            continue;
        }
        if (in_quotes) {
            current += c;
        } else if (c == ',') {
            if (!current.empty()) {
                out.push_back(current);
                current.clear();
            }
        }
    }
    if (!current.empty()) {
        out.push_back(current);
    }
    return out;
}

// Match the @instantiate(_template) groups against the class's actual
// template-parameter names and reorder them positionally. Returns the
// per-position value lists ready for cross_product. On any mismatch
// (unknown keyword, duplicate, missing parameter, wrong arity, mangled
// class name) emits a clear diagnostic and returns nullopt.
//
// This is the guard against random macro expansion: if some upstream
// header has ``#define Element ...`` and the user wrote
// ``Element(float, double)``, the preprocessor mangles it before our
// macro stringifies, yielding a payload whose group keyword is no
// longer ``Element``. We reject anything we don't recognize.
std::optional<std::vector<std::vector<std::string>>>
match_groups_to_template_params(clang::Decl const *decl, clang::ASTContext const &ctx, std::string const &directive_name,
                                std::string const &class_name_in_payload, std::string const &actual_class_name,
                                std::vector<ParamGroup> const &groups, std::vector<std::string> const &template_param_names) {
    auto report_error = [&](std::string const &msg) {
        clang::SourceManager const &sm  = ctx.getSourceManager();
        clang::SourceLocation const loc = decl->getLocation();
        llvm::errs() << sm.getFilename(loc) << ":" << sm.getSpellingLineNumber(loc) << ":" << sm.getSpellingColumnNumber(loc)
                     << ": error: apiary: @" << directive_name << " on " << actual_class_name << ": " << msg << "\n";
    };

    bool ok = true;
    if (!class_name_in_payload.empty() && class_name_in_payload != actual_class_name) {
        report_error("class name '" + class_name_in_payload + "' in directive payload does not match the annotated class '" +
                     actual_class_name + "' (possible macro expansion?)");
        ok = false;
    }
    if (groups.size() != template_param_names.size()) {
        report_error("expected " + std::to_string(template_param_names.size()) + " parameter list(s) (one per template parameter, got " +
                     std::to_string(groups.size()) + ")");
        ok = false;
    }

    std::vector<std::vector<std::string>> ordered(template_param_names.size());
    std::vector<bool>                     seen(template_param_names.size(), false);
    for (auto const &g : groups) {
        auto const it = std::find(template_param_names.begin(), template_param_names.end(), g.keyword);
        if (it == template_param_names.end()) {
            std::string known;
            for (std::size_t i = 0; i < template_param_names.size(); ++i) {
                if (i != 0) {
                    known += ", ";
                }
                known += template_param_names[i];
            }
            report_error("unknown parameter keyword '" + g.keyword + "' (template parameters are: " + known +
                         ") — possible macro expansion or typo");
            ok = false;
            continue;
        }
        auto const idx = static_cast<std::size_t>(std::distance(template_param_names.begin(), it));
        if (seen[idx]) {
            report_error("parameter keyword '" + g.keyword + "' specified more than once");
            ok = false;
            continue;
        }
        seen[idx]    = true;
        ordered[idx] = g.values;
    }
    if (!ok) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < seen.size(); ++i) {
        if (!seen[i]) {
            report_error("missing parameter list for template parameter '" + template_param_names[i] + "'");
            return std::nullopt;
        }
    }
    return ordered;
}

// Resolve every @instantiate / @instantiate_as / @instantiate_template
// directive on a class into the cross-product of concrete instantiations
// the emitter will use.
std::vector<BoundInstantiation> collect_instantiations(clang::NamedDecl const *decl, clang::ASTContext const &ctx,
                                                       DirectiveList const            &directives,
                                                       std::vector<std::string> const &template_param_names, int &error_count) {
    std::vector<BoundInstantiation> out;
    std::string const               base = decl->getNameAsString();

    // Enum-typed non-type template parameters (e.g. ``template <Layout L>``)
    // need their written values rewritten to fully-qualified enumerators so
    // they resolve at the binding scope. Non-enum templates get an all-empty
    // list and every transform below short-circuits to its original behavior.
    std::vector<EnumNTTP> const enums = collect_enum_nttps(decl);

    auto report_enum_error = [&](std::string const &directive_name, std::string const &msg) {
        clang::SourceManager const &sm  = ctx.getSourceManager();
        clang::SourceLocation const loc = decl->getLocation();
        llvm::errs() << sm.getFilename(loc) << ":" << sm.getSpellingLineNumber(loc) << ":" << sm.getSpellingColumnNumber(loc)
                     << ": error: apiary: @" << directive_name << " on " << base << ": " << msg << "\n";
    };

    // Validate every enum-group value once (before the cross product) so a bad
    // enumerator reports a single diagnostic rather than one per combo.
    auto validate_enum_groups = [&](std::string const &directive_name, std::vector<std::vector<std::string>> const &ordered) {
        bool ok = true;
        for (std::size_t i = 0; i < ordered.size(); ++i) {
            if (i >= enums.size() || !enums[i].is_enum) {
                continue;
            }
            for (std::string const &v : ordered[i]) {
                std::string fq;
                std::string leaf;
                if (!resolve_enum_value(enums[i], v, fq, leaf)) {
                    report_enum_error(directive_name, "'" + v + "' is not an enumerator of enum " + enums[i].type_fq);
                    ok = false;
                }
            }
        }
        return ok;
    };

    for (auto const &d : directives) {
        if (d.name == "instantiate" && !d.args.empty()) {
            InstantiateSpec const spec = parse_instantiate(d.args.front());
            auto const            ordered =
                match_groups_to_template_params(decl, ctx, d.name, spec.class_name, base, spec.groups, template_param_names);
            if (!ordered) {
                ++error_count;
                continue;
            }
            if (!validate_enum_groups(d.name, *ordered)) {
                ++error_count;
                continue;
            }
            for (auto const &combo : cross_product(*ordered)) {
                BoundInstantiation inst;
                inst.type_args = combo;
                qualify_enum_args_flat(inst.type_args, enums); // validated above; cannot fail
                inst.py_name = sanitize_python_name(base, leafize_combo_for_pyname(combo, enums));
                out.push_back(std::move(inst));
            }
        } else if (d.name == "instantiate_as" && d.args.size() == 2) {
            InstantiateAsSpec const spec = parse_instantiate_as(d.args[0], d.args[1]);
            BoundInstantiation      inst;
            inst.py_name   = spec.py_name;
            inst.type_args = spec.type_args;
            if (std::string const err = qualify_enum_args_flat(inst.type_args, enums); !err.empty()) {
                report_enum_error(d.name, err);
                ++error_count;
                continue;
            }
            out.push_back(std::move(inst));
        } else if (d.name == "instantiate_template" && d.args.size() == 2) {
            std::string const     name_template = d.args[0];
            InstantiateSpec const spec          = parse_instantiate(d.args[1]);
            auto const            ordered =
                match_groups_to_template_params(decl, ctx, d.name, spec.class_name, base, spec.groups, template_param_names);
            if (!ordered) {
                ++error_count;
                continue;
            }
            if (!validate_enum_groups(d.name, *ordered)) {
                ++error_count;
                continue;
            }
            for (auto const &combo : cross_product(*ordered)) {
                BoundInstantiation inst;
                inst.type_args = combo;
                qualify_enum_args_flat(inst.type_args, enums); // validated above; cannot fail
                std::vector<std::string> const split = split_combo(leafize_combo_for_pyname(combo, enums));
                inst.py_name                         = substitute_name_template(name_template, template_param_names, split);
                out.push_back(std::move(inst));
            }
        }
    }
    return out;
}

// Names of each parameter in a template parameter list, e.g.
// ``template <typename T, size_t rank, typename Alloc>`` returns
// ``["T", "rank", "Alloc"]``. The emitter binds instantiation arguments by
// these names, and INSTANTIATE_TEMPLATE substitutes `{T}`/`{rank}`
// placeholders against them.
std::vector<std::string> template_param_names(clang::TemplateParameterList const *params) {
    std::vector<std::string> out;
    if (params == nullptr) {
        return out;
    }
    out.reserve(params->size());
    for (clang::NamedDecl const *p : *params) {
        out.push_back(p->getNameAsString());
    }
    return out;
}

// A template argument as written in a declaration: a default argument or an
// explicit argument of a type constraint. Types go through translate_type so
// they read like every other type apiary records; expressions and template
// names are printed with the same policy as function default arguments.
std::string print_template_argument(clang::TemplateArgument const &arg, clang::ASTContext const &ctx) {
    if (arg.getKind() == clang::TemplateArgument::Type) {
        return translate_type(arg.getAsType(), ctx);
    }
    std::string              printed;
    llvm::raw_string_ostream os(printed);
    clang::PrintingPolicy    policy = clang_compat::printing_policy(ctx);
    policy.SuppressTagKeyword     = true;
    policy.FullyQualifiedName     = true;
    policy.SuppressUnwrittenScope = true;
    arg.print(policy, os, /*IncludeType=*/false);
    return printed;
}

// The type constraint of a constrained type parameter, as a reference a
// reader can resolve: the concept's qualified name plus any explicitly
// written arguments (``std::convertible_to<int>``; the constrained type
// itself is the implicit first argument and is not written).
std::string print_type_constraint(clang::TypeConstraint const &tc, clang::ASTContext const &ctx) {
    std::string              out;
    llvm::raw_string_ostream os(out);
    clang::PrintingPolicy    policy = clang_compat::printing_policy(ctx);
    policy.SuppressUnwrittenScope = true;
    tc.getNamedConcept()->printQualifiedName(os, policy);
    if (clang::ASTTemplateArgumentListInfo const *args = tc.getConceptReference()->getTemplateArgsAsWritten()) {
        os << '<';
        for (unsigned i = 0; i < args->NumTemplateArgs; ++i) {
            if (i != 0) {
                os << ", ";
            }
            os << print_template_argument((*args)[i].getArgument(), ctx);
        }
        os << '>';
    }
    return out;
}

// Full declarations of each parameter in a template parameter list, parallel
// to template_param_names(). Records the kind, pack-ness, type, constraint,
// default and (for a template template parameter) nested parameter list, so
// the docs renderer can re-declare each one as written instead of guessing.
std::vector<BoundTemplateParam> template_param_decls(clang::TemplateParameterList const *params, clang::ASTContext const &ctx) {
    std::vector<BoundTemplateParam> out;
    if (params == nullptr) {
        return out;
    }
    out.reserve(params->size());
    for (clang::NamedDecl const *p : *params) {
        BoundTemplateParam tp;
        tp.name        = p->getNameAsString();
        tp.is_implicit = p->isImplicit();
        if (auto const *ttp = llvm::dyn_cast<clang::TemplateTypeParmDecl>(p)) {
            tp.kind    = TemplateParamKind::Type;
            tp.is_pack = ttp->isParameterPack();
            if (clang::TypeConstraint const *tc = ttp->getTypeConstraint()) {
                tp.constraint = print_type_constraint(*tc, ctx);
            }
            if (ttp->hasDefaultArgument()) {
                tp.default_value = print_template_argument(ttp->getDefaultArgument().getArgument(), ctx);
            }
        } else if (auto const *nttp = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(p)) {
            tp.kind    = TemplateParamKind::NonType;
            tp.is_pack = nttp->isParameterPack();
            tp.type    = translate_type(nttp->getType(), ctx);
            if (nttp->hasDefaultArgument()) {
                tp.default_value = print_template_argument(nttp->getDefaultArgument().getArgument(), ctx);
            }
        } else if (auto const *ttmp = llvm::dyn_cast<clang::TemplateTemplateParmDecl>(p)) {
            tp.kind            = TemplateParamKind::Template;
            tp.is_pack         = ttmp->isParameterPack();
            tp.template_params = template_param_decls(ttmp->getTemplateParameters(), ctx);
            if (ttmp->hasDefaultArgument()) {
                tp.default_value = print_template_argument(ttmp->getDefaultArgument().getArgument(), ctx);
            }
        }
        out.push_back(std::move(tp));
    }
    return out;
}

// The Python default of each APIARY_TEMPLATE_KWARGS kwarg: the value of the
// matching leading template parameter's default argument, evaluated by clang
// so that ``!false``, ``1`` and ``on_v<int>`` all give true. A parameter with
// no default gives false. Returns an error message instead when a default
// cannot be evaluated, for example ``bool B = A`` with ``A`` another
// template parameter.
std::variant<std::vector<bool>, std::string> template_kwarg_defaults(clang::TemplateParameterList const *params,
                                                                     std::vector<std::string> const &kwargs, clang::ASTContext const &ctx) {
    std::size_t const n = kwargs.size();
    std::vector<bool> out;
    out.reserve(n);
    for (std::size_t k = 0; k < n; ++k) {
        auto const *nttp = (params != nullptr && k < params->size()) ? llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(params->getParam(k))
                                                                     : nullptr;
        if (nttp == nullptr || !nttp->hasDefaultArgument()) {
            out.push_back(false);
            continue;
        }
        clang::TemplateArgument const &arg = nttp->getDefaultArgument().getArgument();
        if (arg.getKind() == clang::TemplateArgument::Integral) {
            out.push_back(arg.getAsIntegral().getBoolValue());
            continue;
        }
        clang::Expr const *expr = arg.getKind() == clang::TemplateArgument::Expression ? arg.getAsExpr() : nullptr;
        bool               value = false;
        if (expr == nullptr || expr->isValueDependent() || !expr->EvaluateAsBooleanCondition(value, ctx)) {
            return "the default of template parameter '" + nttp->getNameAsString() +
                   "' is not a constant bool, so kwarg '" + kwargs[k] +
                   "' has no single Python default. Give the parameter a constant default, or none for False.";
        }
        out.push_back(value);
    }
    return out;
}

// A constraint expression as source-like C++, with one lowering: a
// requires-expression made only of nested requirements and with no parameters
// of its own (``requires { requires P; requires Q; }``, a common way to list
// several conditions) is printed as the equivalent conjunction ``(P && Q)``.
// A reader loses nothing, and the result is an ordinary constant expression,
// which a renderer can put in a declaration where a requires-expression
// cannot go. Every other requires-expression is printed as written.
std::string print_constraint(clang::Expr const *e, clang::ASTContext const &ctx) {
    e = e->IgnoreImplicit();
    if (auto const *paren = llvm::dyn_cast<clang::ParenExpr>(e)) {
        return "(" + print_constraint(paren->getSubExpr(), ctx) + ")";
    }
    if (auto const *bin = llvm::dyn_cast<clang::BinaryOperator>(e); bin != nullptr && bin->isLogicalOp()) {
        return print_constraint(bin->getLHS(), ctx) + (bin->getOpcode() == clang::BO_LAnd ? " && " : " || ") +
               print_constraint(bin->getRHS(), ctx);
    }
    if (auto const *req = llvm::dyn_cast<clang::RequiresExpr>(e); req != nullptr && req->getLocalParameters().empty()) {
        std::vector<std::string> conditions;
        for (clang::concepts::Requirement const *r : req->getRequirements()) {
            auto const *nested = llvm::dyn_cast<clang::concepts::NestedRequirement>(r);
            if (nested == nullptr || nested->hasInvalidConstraint()) {
                return print_expr(e, ctx);
            }
            clang::Expr const *cond = nested->getConstraintExpr()->IgnoreImplicit();
            std::string        text = print_constraint(cond, ctx);
            // ``&&`` binds tighter than ``||`` and the conditional operator,
            // so those keep their own parentheses inside the conjunction.
            auto const *cond_bin = llvm::dyn_cast<clang::BinaryOperator>(cond);
            if ((cond_bin != nullptr && (cond_bin->getOpcode() == clang::BO_LOr || cond_bin->isAssignmentOp() ||
                                         cond_bin->getOpcode() == clang::BO_Comma)) ||
                llvm::isa<clang::ConditionalOperator>(cond)) {
                text = "(" + text + ")";
            }
            conditions.push_back(std::move(text));
        }
        if (!conditions.empty()) {
            std::string out = "(";
            for (std::size_t i = 0; i < conditions.size(); ++i) {
                out += (i == 0 ? "" : " && ") + conditions[i];
            }
            return out + ")";
        }
    }
    return print_expr(e, ctx);
}

// The requires-clause of a template head, without the keyword, or "".
std::string requires_clause_of(clang::TemplateParameterList const *params, clang::ASTContext const &ctx) {
    if (params == nullptr || params->getRequiresClause() == nullptr) {
        return {};
    }
    return print_constraint(params->getRequiresClause(), ctx);
}

// Whether ``constexpr`` is written among a function's declaration specifiers.
// Clang makes a defaulted special member constexpr on its own when it can be,
// and records that exactly like a written one, so for those the header text is
// the only way to tell.
bool constexpr_written(clang::FunctionDecl const *decl, clang::ASTContext const &ctx) {
    clang::SourceManager const &sm      = ctx.getSourceManager();
    auto const                  range   = clang::CharSourceRange::getCharRange(decl->getBeginLoc(), decl->getLocation());
    bool                        invalid = false;
    llvm::StringRef const       text    = clang::Lexer::getSourceText(range, sm, ctx.getLangOpts(), &invalid);
    if (invalid) {
        return false;
    }
    for (std::size_t pos = text.find("constexpr"); pos != llvm::StringRef::npos; pos = text.find("constexpr", pos + 1)) {
        bool const        starts = pos == 0 || !(std::isalnum(static_cast<unsigned char>(text[pos - 1])) || text[pos - 1] == '_');
        std::size_t const end    = pos + 9;
        bool const        ends   = end == text.size() || !(std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_');
        if (starts && ends) {
            return true;
        }
    }
    return false;
}

// The constraint, exception, and specifier parts of a function declaration,
// as the header writes them. Only what is written is recorded: a destructor is
// implicitly noexcept and an overrider implicitly virtual, and neither is
// part of the declaration a reader sees.
FunctionSpecifiers function_specifiers(clang::FunctionDecl const *decl, clang::ASTContext const &ctx) {
    FunctionSpecifiers out;
    if (clang::AssociatedConstraint const &trailing = decl->getTrailingRequiresClause()) {
        out.trailing_requires_clause = print_constraint(trailing.ConstraintExpr, ctx);
    }
    if (decl->getExceptionSpecSourceRange().isValid()) {
        if (auto const *proto = decl->getType()->getAs<clang::FunctionProtoType>()) {
            switch (proto->getExceptionSpecType()) {
            case clang::EST_BasicNoexcept:
            case clang::EST_DynamicNone: // ``throw()``, the pre-C++17 spelling of noexcept
                out.noexcept_spec = "noexcept";
                break;
            case clang::EST_DependentNoexcept:
            case clang::EST_NoexceptFalse:
            case clang::EST_NoexceptTrue:
                out.noexcept_spec = "noexcept(" + print_expr(proto->getNoexceptExpr(), ctx) + ")";
                break;
            default:
                break;
            }
        }
    }
    if (decl->isConsteval()) {
        out.constexpr_spec = "consteval";
    } else if (decl->isConstexprSpecified() && (!decl->isExplicitlyDefaulted() || constexpr_written(decl, ctx))) {
        out.constexpr_spec = "constexpr";
    }
    clang::ExplicitSpecifier const explicit_spec = clang::ExplicitSpecifier::getFromDecl(decl);
    if (clang::Expr const *cond = explicit_spec.getExpr()) {
        out.explicit_spec = "explicit(" + print_expr(cond, ctx) + ")";
    } else if (explicit_spec.isExplicit()) {
        out.explicit_spec = "explicit";
    }
    out.is_virtual_as_written = decl->isVirtualAsWritten();
    out.is_override           = decl->hasAttr<clang::OverrideAttr>();
    out.is_final              = decl->hasAttr<clang::FinalAttr>();
    out.is_defaulted          = decl->isExplicitlyDefaulted();
    return out;
}

// The template parameter list of a templated class, or null for a plain one.
clang::TemplateParameterList const *class_template_params(clang::CXXRecordDecl const *decl) {
    clang::ClassTemplateDecl const *tmpl = decl->getDescribedClassTemplate();
    return tmpl == nullptr ? nullptr : tmpl->getTemplateParameters();
}

// What the iterator of a class's APIARY_ITERATOR_STD ``begin`` dereferences
// to, without reference or const: the pointee of a pointer, or the return
// type of an iterator class's ``operator*``. Empty when there is no such
// directive or Clang cannot tell, as for an ``auto`` return still to deduce.
std::string iterator_element_type(clang::CXXRecordDecl const *decl, DirectiveList const &directives, clang::ASTContext const &ctx) {
    auto const directive =
        std::find_if(directives.begin(), directives.end(), [](Directive const &d) { return d.name == "iterator_std" && !d.args.empty(); });
    if (directive == directives.end() || !decl->hasDefinition()) {
        return {};
    }
    auto const fields = parse_kv_payload(directive->args.front());
    auto const begin  = fields.find("begin");
    if (begin == fields.end()) {
        return {};
    }
    auto const element = [&](clang::QualType it) -> std::string {
        it = it.getNonReferenceType();
        if (it->isUndeducedType() || (it->isDependentType() && !it->isPointerType())) {
            return {};
        }
        if (it->isPointerType()) {
            return translate_type(it->getPointeeType().getUnqualifiedType(), ctx);
        }
        clang::CXXRecordDecl const *record = it->getAsCXXRecordDecl();
        if (record == nullptr || !record->hasDefinition()) {
            return {};
        }
        for (clang::CXXMethodDecl const *m : record->methods()) {
            if (m->getOverloadedOperator() == clang::OO_Star && m->getNumParams() == 0) {
                clang::QualType const value = m->getReturnType().getNonReferenceType();
                return value->isUndeducedType() ? std::string{} : translate_type(value.getUnqualifiedType(), ctx);
            }
        }
        return {};
    };
    for (clang::CXXMethodDecl const *m : decl->methods()) {
        if (m->getNameAsString() == begin->second && m->getNumParams() == 0) {
            if (std::string out = element(m->getReturnType()); !out.empty()) {
                return out;
            }
        }
    }
    return {};
}

// Qualified base-class names in declaration order (public bases only —
// pybind11 multiple-inheritance binding works on public bases), as written
// or, with `canonical`, with their types canonical.
std::vector<std::string> collect_bases(clang::CXXRecordDecl const *decl, clang::ASTContext const &ctx, bool canonical = false) {
    std::vector<std::string> bases;
    if (!decl->hasDefinition()) {
        return bases;
    }
    for (clang::CXXBaseSpecifier const &base : decl->bases()) {
        if (base.getAccessSpecifier() != clang::AS_public) {
            continue;
        }
        bases.push_back(translate_type(canonical ? base.getType().getCanonicalType() : base.getType(), ctx));
    }
    return bases;
}

// Remove every occurrence of the namespace component ``@N@<name>`` from a USR.
//
// USR namespace components are spelled ``@N@`` followed by the identifier and
// terminated by the next ``@`` or by end of string, so the boundary check is
// what keeps ``@N@v7`` from biting a namespace actually named ``v7x``.
void strip_namespace_component(std::string &usr, std::string const &name) {
    std::string const needle = "@N@" + name;
    for (std::string::size_type pos = usr.find(needle); pos != std::string::npos; pos = usr.find(needle, pos)) {
        std::string::size_type const end = pos + needle.size();
        if (end != usr.size() && usr[end] != '@') {
            pos = end; // a longer name that merely starts with this one
            continue;
        }
        usr.erase(pos, needle.size());
    }
}

// Stable, language-tagged symbol identifier for a declaration: ``c++:`` + the
// Clang USR, with inline-namespace components removed. Empty when no USR can be
// generated (some implicit/anonymous decls). USRs are the same identifiers DocC
// consumes from symbol graphs, so they are precise and stable across runs and
// translation units.
//
// A USR records every enclosing DeclContext, inline namespaces included, but an
// inline namespace is transparent to name lookup: the entity it names is
// reachable, and spelled, without it. Leaving it in makes the ID churn for
// reasons that have nothing to do with the entity. Two live cases: a library
// that versions its ABI behind ``inline namespace v7`` would renumber every
// symbol ID on an ABI bump, and libc++'s ``std::__1`` puts a standard-library
// implementation detail into the ID of anything declared in ``std``.
//
// The names come from the declaration's own enclosing chain and are then
// removed everywhere in the USR, which also covers parameter, base and return
// types declared in the same inline namespace. A type reached from a DIFFERENT
// inline namespace keeps its component, since collecting inline namespaces
// across the whole translation unit would make the result depend on traversal
// order, and an identifier that changes with visit order is not stable.
std::string compute_symbol_id(clang::Decl const *decl) {
    llvm::SmallString<128> buf;
    if (clang_compat::generate_usr(decl, buf)) {
        return {}; // declaration should be ignored / no USR
    }
    std::string usr(buf.str());
    for (clang::DeclContext const *dc = decl->getDeclContext(); dc != nullptr; dc = dc->getParent()) {
        auto const *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc);
        // An anonymous namespace is spelled ``@aN``, not ``@N@<name>``, and is
        // not something to erase in any case: it is what makes the symbol local.
        if (ns != nullptr && ns->isInline() && !ns->getName().empty()) {
            strip_namespace_component(usr, ns->getNameAsString());
        }
    }
    return "c++:" + usr;
}

// Symbol IDs of a record's public bases, parallel to ``collect_bases``. A base
// whose type has no resolvable record decl (dependent/external) yields an empty
// slot so the two vectors stay index-aligned.
std::vector<std::string> collect_base_ids(clang::CXXRecordDecl const *decl) {
    std::vector<std::string> ids;
    if (!decl->hasDefinition()) {
        return ids;
    }
    for (clang::CXXBaseSpecifier const &base : decl->bases()) {
        if (base.getAccessSpecifier() != clang::AS_public) {
            continue;
        }
        std::string id;
        if (clang::CXXRecordDecl const *rd = base.getType()->getAsCXXRecordDecl()) {
            id = compute_symbol_id(rd);
        }
        ids.push_back(std::move(id));
    }
    return ids;
}

} // namespace

bool Visitor::has_any_pybind_annotation(clang::Decl const *decl) const {
    for (auto const *attr : decl->specific_attrs<clang::AnnotateAttr>()) {
        if (attr->getAnnotation().starts_with(k_annotation_prefix)) {
            return true;
        }
    }
    return false;
}

bool Visitor::binds_here(clang::Decl const *decl) {
    if (!has_any_pybind_annotation(decl)) {
        return false;
    }
    ++_annotated_seen;
    if (!decl_in_module_headers(decl)) {
        ++_annotated_filtered_out;
        return false;
    }
    return true;
}

bool Visitor::passes_docs_filter(clang::NamedDecl const *decl) const {
    if (!decl_in_module_headers(decl)) {
        return false;
    }
    // Skip internal/implementation and anonymous namespaces.
    std::string const qn = decl->getQualifiedNameAsString();
    if (qn.find("detail::") != std::string::npos || qn.find("impl::") != std::string::npos ||
        qn.find("(anonymous namespace)") != std::string::npos) {
        return false;
    }
    // Explicit template specializations (e.g. ``template <> void axpby<float>(...)``
    // or ``template <> struct IsBlasable<float>``) are implementation details:
    // the primary template is the single documentation surface. Skip them
    // outright — neither documented nor reported as "undocumented" — so a
    // documented primary template is not drowned out by its (intentionally
    // undocumented) specialization family.
    if (auto const *fd = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
        if (fd->getTemplateSpecializationKind() == clang::TSK_ExplicitSpecialization) {
            return false;
        }
    }
    if (llvm::isa<clang::ClassTemplateSpecializationDecl>(decl)) {
        // Covers both explicit full and partial class-template specializations.
        return false;
    }
    // Document only entities that carry a doc comment, and never ones marked
    // @internal. (The filter can be relaxed to EXTRACT_ALL-style later.)
    std::string const doc = extract_doc(decl, _context);
    if (doc.empty()) {
        // This is a public, in-module-header, non-detail/impl/anonymous entity
        // that SHOULD carry a doc comment but doesn't. In --report-undocumented
        // mode, surface it as a punch-list line (deduplicated per process).
        if (_report_undocumented) {
            clang::SourceManager const &sm  = _context.getSourceManager();
            clang::SourceLocation const loc = sm.getFileLoc(decl->getLocation());
            std::string const           key =
                (loc.isValid() ? loc.printToString(sm) : std::string("<invalid>")) + " " + decl->getQualifiedNameAsString();
            if (_undocumented_seen.insert(key).second) {
                llvm::errs() << sm.getFilename(loc) << ":" << sm.getSpellingLineNumber(loc) << ":" << sm.getSpellingColumnNumber(loc)
                             << ": undocumented " << decl->getDeclKindName() << " '" << decl->getQualifiedNameAsString() << "'\n";
            }
        }
        return false;
    }
    if (doc.find("@internal") != std::string::npos || doc.find("\\internal") != std::string::npos) {
        return false;
    }
    return true;
}

bool Visitor::passes_member_filter(clang::NamedDecl const *decl) const {
    if (decl->getAccess() != clang::AS_public) {
        return false;
    }
    if (!decl_in_module_headers(decl)) {
        return false;
    }
    std::string const doc = extract_doc(decl, _context);
    return doc.find("@internal") == std::string::npos && doc.find("\\internal") == std::string::npos;
}

namespace {

// Every class, enum, and class template a type names: ``Grid<Hint, 2> const &``
// names ``Grid`` and ``Hint``. Typedefs are left alone (docs mode declares
// every one, so a reference to an alias always resolves) and so is the
// injected class name of the enclosing class.
class NamedTypeCollector : public clang::RecursiveASTVisitor<NamedTypeCollector> {
  public:
    std::vector<clang::NamedDecl const *> found;

    bool VisitRecordType(clang::RecordType *t) {
        clang::TagDecl const *decl = t->getDecl();
        if (auto const *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(decl)) {
            decl = spec->getSpecializedTemplate()->getTemplatedDecl();
        }
        found.push_back(decl);
        return true;
    }

    bool VisitEnumType(clang::EnumType *t) {
        found.push_back(t->getDecl());
        return true;
    }

    bool VisitTemplateSpecializationType(clang::TemplateSpecializationType *t) {
        if (auto const *tmpl = llvm::dyn_cast_or_null<clang::ClassTemplateDecl>(t->getTemplateName().getAsTemplateDecl())) {
            found.push_back(tmpl->getTemplatedDecl());
        }
        return true;
    }
};

} // namespace

void Visitor::report_references(clang::QualType type, clang::NamedDecl const *referrer) {
    if (!_report_undocumented_references || type.isNull()) {
        return;
    }
    NamedTypeCollector collector;
    collector.TraverseType(type);
    for (clang::NamedDecl const *target : collector.found) {
        report_reference(target, referrer);
    }
}

void Visitor::report_references(clang::TemplateParameterList const *params, clang::NamedDecl const *referrer) {
    if (!_report_undocumented_references || params == nullptr) {
        return;
    }
    for (clang::NamedDecl const *p : *params) {
        if (auto const *ttp = llvm::dyn_cast<clang::TemplateTypeParmDecl>(p)) {
            if (clang::TypeConstraint const *tc = ttp->getTypeConstraint()) {
                report_reference(tc->getNamedConcept(), referrer);
            }
        } else if (auto const *nttp = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(p)) {
            report_references(nttp->getType(), referrer);
        }
    }
}

namespace {

// The name of the outermost namespace enclosing @p decl, or "" at global scope.
std::string outermost_namespace(clang::Decl const *decl) {
    std::string out;
    for (clang::DeclContext const *dc = decl->getDeclContext(); dc != nullptr; dc = dc->getParent()) {
        if (auto const *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
            out = ns->getNameAsString();
        }
    }
    return out;
}

} // namespace

void Visitor::report_reference(clang::NamedDecl const *target, clang::NamedDecl const *referrer) {
    if (target == nullptr || target->isImplicit()) {
        return;
    }
    // A nested type renders under its enclosing class, which documents it
    // whether or not it carries its own comment.
    if (!target->getDeclContext()->getRedeclContext()->isFileContext()) {
        return;
    }
    // Another project's type (``spdlog::sinks::base_sink``) is not this
    // reference's to document; a docs build resolves or ignores those
    // wholesale. The outermost namespace is the project boundary.
    if (outermost_namespace(target) != outermost_namespace(referrer)) {
        return;
    }
    // A class or enum this translation unit only forward-declares may well be
    // documented on a definition it cannot see. The run over the header that
    // defines it judges it, and points at the definition.
    if (auto const *tag = llvm::dyn_cast<clang::TagDecl>(target)) {
        if (tag->getDefinition() == nullptr) {
            return;
        }
        target = tag->getDefinition();
    }
    clang::SourceManager const &sm  = _context.getSourceManager();
    clang::SourceLocation const loc = sm.getFileLoc(target->getLocation());
    if (loc.isInvalid() || sm.isInSystemHeader(loc)) {
        return;
    }
    std::string const qn = target->getQualifiedNameAsString();
    if (qn.rfind("std::", 0) == 0 || qn.find("detail::") != std::string::npos || qn.find("impl::") != std::string::npos ||
        qn.find("(anonymous namespace)") != std::string::npos) {
        return;
    }
    // Docs mode declares every public concept, documented or not, so only an
    // @internal one is missing from the reference. A class or enum needs a
    // doc comment, which extract_doc finds on any of its declarations: the
    // comment is often on the definition while a signature sees a forward
    // declaration.
    std::string const doc      = extract_doc(target, _context);
    bool const        internal = doc.find("@internal") != std::string::npos || doc.find("\\internal") != std::string::npos;
    if (!internal && (llvm::isa<clang::ConceptDecl>(target) || !doc.empty())) {
        return;
    }
    if (!_undocumented_refs_seen.insert(qn).second) {
        return;
    }
    llvm::StringRef kind = target->getDeclKindName();
    if (auto const *record = llvm::dyn_cast<clang::CXXRecordDecl>(target);
        record != nullptr && record->getDescribedClassTemplate() != nullptr) {
        kind = "ClassTemplate";
    }
    llvm::errs() << sm.getFilename(loc) << ":" << sm.getSpellingLineNumber(loc) << ":" << sm.getSpellingColumnNumber(loc)
                 << ": undocumented " << kind << " '" << qn << "' referenced by '" << referrer->getQualifiedNameAsString() << "'\n";
}

/// @brief Path with every backslash rewritten to a forward slash.
/// @note Only for comparing paths as strings; do not hand the result to the OS.
static std::string to_forward_slashes(llvm::StringRef path) {
    std::string out = path.str();
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

bool Visitor::decl_in_module_headers(clang::Decl const *decl) const {
    if (_module_headers.empty()) {
        return true; // no filter → bind everything (legacy behaviour)
    }
    clang::SourceManager const &sm  = _context.getSourceManager();
    clang::SourceLocation const loc = sm.getFileLoc(decl->getLocation());
    if (loc.isInvalid()) {
        return false;
    }
    llvm::StringRef const filename = sm.getFilename(loc);
    if (filename.empty()) {
        return false;
    }
    // Compare on forward slashes. --source-include always carries the logical,
    // forward-slash form ("Einsums/Tensor/RuntimeTensor.hpp"), but the name the
    // SourceManager reports is normalized to the platform's native separator -
    // backslashes on Windows. Comparing the two raw strings there matches
    // nothing, so every declaration is filtered out and apiary emits a valid
    // but empty module: a clean parse, exit 0, and no bindings.
    std::string const filename_slash = to_forward_slashes(filename);
    for (auto const &header : _module_headers) {
        // Match relative-suffix: the codegen passes paths like
        // "Einsums/Tensor/RuntimeTensor.hpp" via --source-include; the
        // decl's filename is absolute. Compare via ends_with so we
        // match without depending on the absolute-path layout.
        if (llvm::StringRef{filename_slash}.ends_with(to_forward_slashes(header))) {
            return true;
        }
    }
    return false;
}

void Visitor::fill_common(BoundEntityCommon &entity, clang::NamedDecl const *decl) {
    entity.name           = decl->getNameAsString();
    entity.qualified_name = decl->getQualifiedNameAsString();
    entity.symbol_id      = compute_symbol_id(decl);
    entity.directives     = parse_attached_directives(decl);
    entity.doc            = extract_doc(decl, _context);
    entity.location       = to_ir_location(decl->getLocation(), _context.getSourceManager());

    // The attribute is what the compiler acts on, so its message wins over a
    // Doxygen note that says the same thing in other words.
    if (auto const *attr = decl->getAttr<clang::DeprecatedAttr>(); attr != nullptr) {
        entity.deprecated = attr->getMessage().str();
    } else if (entity.doc.find("deprecated") != std::string::npos) {
        if (DocComment const parsed = parse_doc_comment(entity.doc); parsed.deprecated) {
            entity.deprecated = parsed.deprecated_note;
        }
    }

    // Inherit the enclosing-namespace submodule path when the entity
    // doesn't carry its own ``module`` directive. Per-entity directives
    // win on override; an explicit empty string is not supported (the
    // user can't currently opt back out of an inherited submodule, which
    // is the simplest predictable rule).
    if (!_module_stack.empty()) {
        bool has_own_module = false;
        for (auto const &d : entity.directives) {
            if (d.name == "module") {
                has_own_module = true;
                break;
            }
        }
        if (!has_own_module) {
            Directive inherited;
            inherited.name = "module";
            inherited.args.push_back(_module_stack.back());
            entity.directives.push_back(std::move(inherited));
        }
    }

    // Materialize the resolved submodule path (own or inherited) as a
    // typed field so downstream emitters don't need to scan directives.
    for (auto const &d : entity.directives) {
        if (d.name == "module" && !d.args.empty()) {
            entity.submodule = d.args.front();
            break;
        }
    }
}

bool Visitor::TraverseNamespaceDecl(clang::NamespaceDecl *decl) {
    // Look for an APIARY_MODULE directive on this namespace
    // declaration. Anonymous namespaces and re-opened blocks without the
    // directive don't push anything; the previous innermost value remains
    // in effect for nested entities.
    bool                pushed = false;
    DirectiveList const dirs   = parse_attached_directives(decl);
    for (auto const &d : dirs) {
        if (d.name == "module" && !d.args.empty()) {
            _module_stack.push_back(d.args.front());
            pushed = true;
            break;
        }
    }

    bool const result = clang::RecursiveASTVisitor<Visitor>::TraverseNamespaceDecl(decl);

    if (pushed) {
        _module_stack.pop_back();
    }
    return result;
}

namespace {

// The functions a name refers to from a class's scope, for APIARY_PICKLE: an
// unqualified name in the innermost enclosing namespace that declares it, a
// qualified one along its path from there (or from the global namespace, for
// ``::ns::fn``). Function templates count by their templated function.
std::vector<clang::FunctionDecl const *> lookup_free_functions(clang::CXXRecordDecl const *cls, llvm::StringRef name,
                                                               clang::ASTContext &ctx) {
    llvm::SmallVector<llvm::StringRef, 4> parts;
    name.split(parts, "::");
    bool const global = !parts.empty() && parts.front().empty();
    if (global) {
        parts.erase(parts.begin());
    }
    auto lookup = [&](clang::DeclContext const *dc, llvm::StringRef part) {
        return dc->lookup(clang::DeclarationName(&ctx.Idents.get(part)));
    };
    // The scope the first part names, searched for outward from the class.
    clang::DeclContext const *scope = global ? ctx.getTranslationUnitDecl() : cls->getDeclContext();
    if (parts.size() > 1 && !global) {
        clang::DeclContext const *found = nullptr;
        for (clang::DeclContext const *dc = cls->getDeclContext(); dc != nullptr && found == nullptr; dc = dc->getParent()) {
            for (clang::NamedDecl const *d : lookup(dc, parts.front())) {
                if (auto const *ns = llvm::dyn_cast<clang::DeclContext>(d);
                    ns != nullptr && (llvm::isa<clang::NamespaceDecl>(d) || llvm::isa<clang::RecordDecl>(d))) {
                    found = ns;
                    break;
                }
            }
        }
        if (found == nullptr) {
            return {};
        }
        scope = found;
        parts.erase(parts.begin());
    }
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        clang::DeclContext const *next = nullptr;
        for (clang::NamedDecl const *d : lookup(scope, parts[i])) {
            if (llvm::isa<clang::NamespaceDecl>(d) || llvm::isa<clang::RecordDecl>(d)) {
                next = llvm::cast<clang::DeclContext>(d);
                break;
            }
        }
        if (next == nullptr) {
            return {};
        }
        scope = next;
    }
    bool const                               outward = parts.size() == 1 && !global && name.find("::") == llvm::StringRef::npos;
    std::vector<clang::FunctionDecl const *> out;
    for (clang::DeclContext const *dc = scope; dc != nullptr && out.empty(); dc = outward ? dc->getParent() : nullptr) {
        if (outward && dc->isRecord()) {
            continue; // members are looked up separately
        }
        for (clang::NamedDecl const *d : lookup(dc, parts.back())) {
            if (auto const *fn = llvm::dyn_cast<clang::FunctionDecl>(d); fn != nullptr && !llvm::isa<clang::CXXMethodDecl>(fn)) {
                out.push_back(fn);
            } else if (auto const *tmpl = llvm::dyn_cast<clang::FunctionTemplateDecl>(d)) {
                out.push_back(tmpl->getTemplatedDecl());
            }
        }
    }
    return out;
}

// The member functions of a class by name, static or not as asked.
std::vector<clang::CXXMethodDecl const *> lookup_members(clang::CXXRecordDecl const *cls, llvm::StringRef name, bool is_static,
                                                         clang::ASTContext &ctx) {
    std::vector<clang::CXXMethodDecl const *> out;
    for (clang::NamedDecl const *d : cls->lookup(clang::DeclarationName(&ctx.Idents.get(name)))) {
        clang::CXXMethodDecl const *m = llvm::dyn_cast<clang::CXXMethodDecl>(d);
        if (auto const *tmpl = llvm::dyn_cast<clang::FunctionTemplateDecl>(d); tmpl != nullptr) {
            m = llvm::dyn_cast<clang::CXXMethodDecl>(tmpl->getTemplatedDecl());
        }
        if (m != nullptr && m->isStatic() == is_static) {
            out.push_back(m);
        }
    }
    return out;
}

// The one function of `found` that takes `params` arguments; null, with why
// in `why`, when there is none or more than one.
template <typename F>
F const *only_with_arity(std::vector<F const *> const &found, unsigned params, std::string &why) {
    F const *pick  = nullptr;
    int      count = 0;
    for (F const *f : found) {
        if (f->getMinRequiredArguments() <= params && params <= f->getNumParams()) {
            pick = f;
            ++count;
        }
    }
    if (count == 0) {
        why = found.empty() ? "not found" : "none takes " + std::to_string(params) + " argument" + (params == 1 ? "" : "s");
        return nullptr;
    }
    if (count > 1) {
        why = "overloaded; name one function";
        return nullptr;
    }
    return pick;
}

} // namespace

std::optional<BoundPickle> Visitor::resolve_pickle(clang::CXXRecordDecl const *decl, BoundClass const &cls) {
    Directive const *directive = nullptr;
    for (Directive const &d : cls.directives) {
        if (d.name == "pickle") {
            directive = &d;
        }
    }
    if (directive == nullptr) {
        return std::nullopt;
    }
    auto fail = [&](std::string const &message) -> std::optional<BoundPickle> {
        diag::report("unresolved-pickle", cls.location, "APIARY_PICKLE on '" + cls.qualified_name + "': " + message);
        return std::nullopt;
    };
    // One free-form argument, "to_state,from_state": a qualified name has colons.
    llvm::StringRef const payload   = directive->args.empty() ? llvm::StringRef{} : llvm::StringRef(directive->args.front());
    auto const [to_part, from_part] = payload.split(',');
    std::string const to_name       = to_part.trim().str();
    std::string const from_name     = from_part.trim().str();
    if (to_name.empty() || from_name.empty() || from_part.contains(',')) {
        return fail("give it two functions, APIARY_PICKLE(to_state, from_state).");
    }
    bool const to_qualified   = to_name.find("::") != std::string::npos;
    bool const from_qualified = from_name.find("::") != std::string::npos;

    BoundPickle     out;
    clang::QualType state;
    std::string     why;
    // to_state: a const member taking nothing, else a free function taking the object.
    if (auto const members = to_qualified ? std::vector<clang::CXXMethodDecl const *>{} : lookup_members(decl, to_name, false, _context);
        !members.empty()) {
        clang::CXXMethodDecl const *m = only_with_arity(members, 0, why);
        if (m == nullptr) {
            return fail("member function '" + to_name + "' to make the state: " + why + ".");
        }
        if (!m->isConst()) {
            return fail("member function '" + to_name + "' makes the state, so it must be const.");
        }
        out.to_state           = to_name;
        out.to_state_is_member = true;
        state                  = m->getReturnType();
    } else {
        clang::FunctionDecl const *f = only_with_arity(lookup_free_functions(decl, to_name, _context), 1, why);
        if (f == nullptr) {
            return fail("'" + to_name +
                        "' to make the state, a const member function taking nothing or a function taking the object: " + why + ".");
        }
        out.to_state = f->getQualifiedNameAsString();
        state        = f->getReturnType();
    }
    // from_state: a static member taking the state, else a free function.
    if (auto const members = from_qualified ? std::vector<clang::CXXMethodDecl const *>{} : lookup_members(decl, from_name, true, _context);
        !members.empty()) {
        clang::CXXMethodDecl const *m = only_with_arity(members, 1, why);
        if (m == nullptr) {
            return fail("static member function '" + from_name + "' to make the object: " + why + ".");
        }
        out.from_state           = from_name;
        out.from_state_is_member = true;
    } else {
        clang::FunctionDecl const *f = only_with_arity(lookup_free_functions(decl, from_name, _context), 1, why);
        if (f == nullptr) {
            return fail("'" + from_name +
                        "' to make the object from the state, a static member function or a function taking the state: " + why + ".");
        }
        out.from_state = f->getQualifiedNameAsString();
    }
    if (state->isVoidType()) {
        return fail("'" + to_name + "' returns void; it must return the state.");
    }
    clang::QualType const value = state.getNonReferenceType().getUnqualifiedType();
    out.state_type              = translate_type(value, _context);
    out.state_py_type           = translate_python_type(value, _context);
    return out;
}

void Visitor::check_trampoline_abstract(clang::CXXRecordDecl const *decl, BoundClass const &cls) const {
    if (std::none_of(cls.directives.begin(), cls.directives.end(), [](Directive const &d) { return d.name == "trampoline"; })) {
        return;
    }
    std::vector<std::string> unexposed;
    auto                     consider = [&](clang::CXXMethodDecl const *m) {
        if (m->isPureVirtual() && !has_any_pybind_annotation(m)) {
            unexposed.push_back(m->getQualifiedNameAsString());
        }
    };
    if (decl->isDependentContext()) {
        // A class template's bases may not be known until it is instantiated:
        // its own pure virtuals are what can be checked here.
        for (clang::CXXMethodDecl const *m : decl->methods()) {
            consider(m);
        }
    } else {
        clang::CXXFinalOverriderMap overriders;
        decl->getFinalOverriders(overriders);
        for (auto const &[method, by_subobject] : overriders) {
            for (auto const &[subobject, list] : by_subobject) {
                for (clang::UniqueVirtualMethod const &u : list) {
                    consider(u.Method);
                }
            }
        }
    }
    if (unexposed.empty()) {
        return;
    }
    std::string names;
    for (std::string const &n : unexposed) {
        names += (names.empty() ? "'" : ", '") + n + "'";
    }
    diag::report("trampoline-abstract", cls.location,
                 "APIARY_TRAMPOLINE on '" + cls.qualified_name + "': the pure virtual " + names + (unexposed.size() == 1 ? " is" : " are") +
                     " not exposed, so a Python subclass cannot implement " + (unexposed.size() == 1 ? "it" : "them") +
                     " and the trampoline would stay abstract. Expose " + (unexposed.size() == 1 ? "it." : "them."));
}

bool Visitor::TraverseCXXRecordDecl(clang::CXXRecordDecl *decl) {
    // Skip implicit/injected duplicates; they re-trigger every annotation
    // on the canonical decl and would double-count.
    if (decl->isImplicit()) {
        return true;
    }
    // Anonymous structs and forward declarations don't carry binding info.
    if (!decl->hasDefinition() || decl->getDeclName().isEmpty()) {
        return clang::RecursiveASTVisitor<Visitor>::TraverseCXXRecordDecl(decl);
    }
    // Docs mode documents a class once, at its definition. A forward
    // declaration has no members to show, and a doc comment is found through
    // any declaration, so without this ``class Graph;`` in one header would
    // stand in for the documented definition in another.
    if (_docs_mode && !decl->isThisDeclarationADefinition()) {
        return clang::RecursiveASTVisitor<Visitor>::TraverseCXXRecordDecl(decl);
    }
    bool const wanted = _docs_mode ? passes_docs_filter(decl) : has_any_pybind_annotation(decl);
    if (!wanted) {
        return clang::RecursiveASTVisitor<Visitor>::TraverseCXXRecordDecl(decl);
    }

    // Tallied here rather than via binds_here(): this path applies the two
    // checks separately, because an annotated class from outside the module
    // headers is still captured below as an external record for name
    // resolution. Without this the empty-module diagnostic would report "no
    // annotations found" for a header whose class was annotated but filtered.
    if (!_docs_mode) {
        ++_annotated_seen;
        if (!decl_in_module_headers(decl)) {
            ++_annotated_filtered_out;
        }
    }

    // Out-of-module annotated classes: capture a minimal record purely
    // for cross-module name resolution in the .pyi emitter (so a runtime
    // signature mentioning ``GeneralRuntimeTensor<float, ...>`` from
    // another module's headers can resolve to ``RuntimeTensorF``). No
    // methods, fields, or properties are walked; the C++ emitter skips
    // these via ``is_external``.
    if (!decl_in_module_headers(decl)) {
        BoundClass external;
        fill_common(external, decl);
        external.is_external          = true;
        external.is_template          = decl->getDescribedClassTemplate() != nullptr;
        external.template_param_names = template_param_names(class_template_params(decl));
        external.template_param_decls = template_param_decls(class_template_params(decl), _context);
        external.instantiations = collect_instantiations(decl, _context, external.directives, external.template_param_names, _error_count);
        _module.classes.push_back(std::move(external));
        return clang::RecursiveASTVisitor<Visitor>::TraverseCXXRecordDecl(decl);
    }

    BoundClass cls;
    fill_common(cls, decl);
    cls.is_template          = decl->getDescribedClassTemplate() != nullptr;
    cls.template_param_names = template_param_names(class_template_params(decl));
    cls.template_param_decls = template_param_decls(class_template_params(decl), _context);
    cls.requires_clause      = requires_clause_of(class_template_params(decl), _context);
    cls.bases                = collect_bases(decl, _context);
    cls.bases_canonical      = collect_bases(decl, _context, /*canonical=*/true);
    cls.is_final             = decl->hasAttr<clang::FinalAttr>();

    cls.iterator_element_type = iterator_element_type(decl, cls.directives, _context);
    if (_docs_mode) {
        report_references(class_template_params(decl), decl);
        if (decl->hasDefinition()) {
            for (clang::CXXBaseSpecifier const &base : decl->bases()) {
                if (base.getAccessSpecifier() == clang::AS_public) {
                    report_references(base.getType(), decl);
                }
            }
        }
    }
    cls.base_ids             = collect_base_ids(decl);
    cls.instantiations       = collect_instantiations(decl, _context, cls.directives, cls.template_param_names, _error_count);
    if (!_docs_mode) {
        cls.pickle = resolve_pickle(decl, cls);
        check_trampoline_abstract(decl, cls);
    }

    BoundClass *parent = current_class();
    // target is mutated later through the class stack as methods/fields
    // attach to it, so it must remain a pointer to non-const.
    // NOLINTNEXTLINE(misc-const-correctness)
    BoundClass *target = nullptr;
    if (parent != nullptr) {
        parent->nested_classes.push_back(std::move(cls));
        target = &parent->nested_classes.back();
    } else {
        _module.classes.push_back(std::move(cls));
        target = &_module.classes.back();
    }

    _class_stack.push_back(target);
    bool const result = clang::RecursiveASTVisitor<Visitor>::TraverseCXXRecordDecl(decl);
    _class_stack.pop_back();
    return result;
}

bool Visitor::TraverseClassTemplateDecl(clang::ClassTemplateDecl *decl) {
    // Templates reach us through their templated-decl shell. Delegate to
    // TraverseCXXRecordDecl on the underlying record so the same scope
    // tracking applies; Phase 4 will branch here for cross-product
    // expansion.
    if (clang::CXXRecordDecl *templated = decl->getTemplatedDecl()) {
        return TraverseCXXRecordDecl(templated);
    }
    return clang::RecursiveASTVisitor<Visitor>::TraverseClassTemplateDecl(decl);
}

bool Visitor::VisitCXXMethodDecl(clang::CXXMethodDecl *decl) {
    if (decl->isImplicit()) {
        return true;
    }
    BoundClass *cls = current_class();
    if (cls == nullptr) {
        return true; // method outside an exposed class — nothing to attach to
    }
    if (_docs_mode ? !passes_member_filter(decl) : !binds_here(decl)) {
        return true;
    }

    BoundMethod method;
    fill_common(method, decl);
    method.return_type           = translate_type(decl->getReturnType(), _context);
    method.return_type_canonical = translate_type(decl->getReturnType().getCanonicalType(), _context);
    method.return_py_type        = translate_python_type(decl->getReturnType(), _context);
    method.params                = build_params(decl, _context);
    method.is_const              = decl->isConst();
    switch (decl->getRefQualifier()) {
    case clang::RQ_LValue:
        method.ref_qualifier = "&";
        break;
    case clang::RQ_RValue:
        method.ref_qualifier = "&&";
        break;
    case clang::RQ_None:
        break;
    }
    method.is_static             = decl->isStatic();
    method.is_virtual            = decl->isVirtual();
    method.is_pure_virtual       = decl->isPureVirtual();
    method.is_constructor        = clang::isa<clang::CXXConstructorDecl>(decl);
    if (auto const *ctor = clang::dyn_cast<clang::CXXConstructorDecl>(decl)) {
        method.is_copy_constructor = ctor->isCopyConstructor();
        method.is_move_constructor = ctor->isMoveConstructor();
    }
    method.is_destructor         = clang::isa<clang::CXXDestructorDecl>(decl);
    method.is_operator           = decl->isOverloadedOperator();
    method.is_conversion         = clang::isa<clang::CXXConversionDecl>(decl);
    method.is_deleted            = decl->isDeleted();
    method.specifiers            = function_specifiers(decl, _context);
    report_references(decl->getReturnType(), decl);
    for (clang::ParmVarDecl const *p : decl->parameters()) {
        report_references(p->getType(), decl);
    }
    for (clang::CXXMethodDecl const *overridden : decl->overridden_methods()) {
        if (std::string id = compute_symbol_id(overridden); !id.empty()) {
            method.overridden_ids.push_back(std::move(id));
        }
    }
    // Member function templates: capture their template parameters so the
    // renderer can emit a ``template <...>`` clause (and so docs collects the
    // param names for nitpick suppression — they are never xref targets).
    if (auto const *ftpl = decl->getDescribedFunctionTemplate()) {
        method.is_template          = true;
        method.template_param_names = template_param_names(ftpl->getTemplateParameters());
        method.template_param_decls = template_param_decls(ftpl->getTemplateParameters(), _context);
        method.requires_clause      = requires_clause_of(ftpl->getTemplateParameters(), _context);
        report_references(ftpl->getTemplateParameters(), decl);
    }

    // Honor APIARY_VARIADIC_FROM: record the named template
    // parameter and the per-element type so the emitter can expand the
    // pack at per-instantiation time. The directive only makes sense
    // inside a templated class.
    for (auto const &d : method.directives) {
        if (d.name == "variadic_from" && d.args.size() == 2) {
            method.has_variadic_pack     = true;
            method.variadic_from_param   = d.args[0];
            method.variadic_element_type = d.args[1];
        }
    }

    if (method.is_constructor) {
        method.return_type.clear();
        cls->ctors.push_back(std::move(method));
    } else {
        cls->methods.push_back(std::move(method));
    }
    return true;
}

bool Visitor::VisitFunctionDecl(clang::FunctionDecl *decl) {
    // Skip methods (handled by VisitCXXMethodDecl) and template
    // instantiations (the primary template was already processed).
    if (clang::isa<clang::CXXMethodDecl>(decl)) {
        return true;
    }
    if (decl->isImplicit() || decl->isTemplateInstantiation()) {
        return true;
    }
    if (_docs_mode ? !passes_docs_filter(decl) : !binds_here(decl)) {
        return true;
    }

    BoundFunction fn;
    fill_common(fn, decl);
    fn.return_type           = translate_type(decl->getReturnType(), _context);
    fn.return_type_canonical = translate_type(decl->getReturnType().getCanonicalType(), _context);
    fn.return_py_type        = translate_python_type(decl->getReturnType(), _context);
    fn.params                = build_params(decl, _context);
    fn.is_template           = decl->getDescribedFunctionTemplate() != nullptr;
    fn.is_deleted            = decl->isDeleted();
    fn.specifiers            = function_specifiers(decl, _context);
    if (_docs_mode) {
        report_references(decl->getReturnType(), decl);
        for (clang::ParmVarDecl const *p : decl->parameters()) {
            report_references(p->getType(), decl);
        }
        if (auto const *ftpl = decl->getDescribedFunctionTemplate()) {
            report_references(ftpl->getTemplateParameters(), decl);
        }
    }
    // Resolve APIARY_INSTANTIATE_AS directives on a templated free
    // function into per-instantiation BoundInstantiation entries. Each
    // directive specifies an explicit Python name and the C++ type
    // arguments; the emitter writes one m.def(py_name, &qualified<args>)
    // call per entry. Multiple instantiations sharing a Python name
    // produce a pybind11 overload set on the Python side.
    if (fn.is_template) {
        // Capture the function template's parameter names (e.g.
        // ``["AType", "BType", "CType"]``). The emitter splits each
        // instantiation's type_args by comma and pairs them with these
        // names to substitute concrete types into the parameter list
        // when emitting a static_cast<> to disambiguate overloads.
        if (auto const *ftpl = decl->getDescribedFunctionTemplate()) {
            fn.template_param_names = template_param_names(ftpl->getTemplateParameters());
            fn.template_param_decls = template_param_decls(ftpl->getTemplateParameters(), _context);
            fn.requires_clause      = requires_clause_of(ftpl->getTemplateParameters(), _context);
        }
        // Collect APIARY_TEMPLATE_KWARGS first so it's available
        // when expanding INSTANTIATE_BOOLS below. The directive carries a
        // single free-form arg holding the stringified macro arguments,
        // e.g. ``"trans_a", "trans_b"`` — quoted, comma-separated.
        for (auto const &d : fn.directives) {
            if (d.name == "template_kwargs" && !d.args.empty()) {
                fn.template_kwargs = parse_quoted_string_list(d.args.front());
                break;
            }
        }
        if (!fn.template_kwargs.empty()) {
            auto const *ftpl     = decl->getDescribedFunctionTemplate();
            auto        defaults = template_kwarg_defaults(ftpl != nullptr ? ftpl->getTemplateParameters() : nullptr,
                                                           fn.template_kwargs, _context);
            if (auto *values = std::get_if<std::vector<bool>>(&defaults)) {
                fn.template_kwarg_defaults = std::move(*values);
            } else {
                clang::SourceManager const &sm  = _context.getSourceManager();
                clang::SourceLocation const loc = decl->getLocation();
                llvm::errs() << sm.getFilename(loc) << ":" << sm.getSpellingLineNumber(loc) << ":" << sm.getSpellingColumnNumber(loc)
                             << ": error: apiary: @template_kwargs on " << fn.qualified_name << ": " << std::get<std::string>(defaults)
                             << "\n";
                ++_error_count;
                fn.template_kwarg_defaults.assign(fn.template_kwargs.size(), false);
            }
        }
        for (auto const &d : fn.directives) {
            if (d.name == "instantiate_as" && d.args.size() == 2) {
                // For free functions the directive payload is just the
                // comma-separated template-argument list (no enclosing
                // class wrapper), so we don't pass through
                // parse_instantiate_as (which assumes ``Class<args>``
                // shape and strips the angle brackets).
                BoundInstantiation inst;
                inst.py_name   = d.args[0];
                inst.type_args = d.args[1];
                // Qualify enum-typed non-type template parameters (e.g.
                // ``template <Layout L> ...``) so ``Layout::RowMajor`` resolves
                // at the binding scope.
                if (std::string const err = qualify_enum_args_flat(inst.type_args, collect_enum_nttps(decl)); !err.empty()) {
                    clang::SourceManager const &sm  = _context.getSourceManager();
                    clang::SourceLocation const loc = decl->getLocation();
                    llvm::errs() << sm.getFilename(loc) << ":" << sm.getSpellingLineNumber(loc) << ":"
                                 << sm.getSpellingColumnNumber(loc) << ": error: apiary: @instantiate_as on " << fn.qualified_name
                                 << ": " << err << "\n";
                    ++_error_count;
                    continue;
                }
                fn.instantiations.push_back(std::move(inst));
            } else if (d.name == "instantiate_bools" && d.args.size() == 2) {
                // Expand 2^N false/true combinations and prepend each to
                // the non-bool tail. Lexicographic order: first kwarg is
                // the high bit (matches the leading template parameter).
                std::size_t const n = fn.template_kwargs.size();
                if (n == 0) {
                    clang::SourceManager const &sm  = _context.getSourceManager();
                    clang::SourceLocation const loc = decl->getLocation();
                    llvm::errs() << sm.getFilename(loc) << ":" << sm.getSpellingLineNumber(loc) << ":" << sm.getSpellingColumnNumber(loc)
                                 << ": error: apiary: @instantiate_bools on " << fn.qualified_name
                                 << ": requires APIARY_TEMPLATE_KWARGS to declare bool kwarg names\n";
                    ++_error_count;
                    continue;
                }
                std::string const &tail   = d.args[1];
                std::size_t const  combos = std::size_t{1} << n;
                for (std::size_t mask = 0; mask < combos; ++mask) {
                    std::string prefix;
                    for (std::size_t k = 0; k < n; ++k) {
                        if (k != 0) {
                            prefix += ", ";
                        }
                        bool const v = ((mask >> (n - 1 - k)) & 1U) != 0U;
                        prefix += v ? "true" : "false";
                    }
                    BoundInstantiation inst;
                    inst.py_name = d.args[0];
                    if (tail.empty()) {
                        inst.type_args = std::move(prefix);
                    } else {
                        inst.type_args = std::move(prefix);
                        inst.type_args += ", ";
                        inst.type_args += tail;
                    }
                    fn.instantiations.push_back(std::move(inst));
                }
            }
        }
    }
    _module.functions.push_back(std::move(fn));
    return true;
}

bool Visitor::VisitFieldDecl(clang::FieldDecl *decl) {
    BoundClass *cls = current_class();
    if (cls == nullptr) {
        return true;
    }
    if (decl->isImplicit()) {
        return true;
    }
    if (_docs_mode ? !passes_member_filter(decl) : !binds_here(decl)) {
        return true;
    }

    BoundField field;
    fill_common(field, decl);
    field.type      = translate_type(decl->getType(), _context);
    field.py_type   = translate_python_type(decl->getType(), _context);
    field.is_static = false; // FieldDecl is non-static by definition
    field.is_const  = decl->getType().isConstQualified();
    if (_docs_mode) {
        report_references(decl->getType(), decl);
    }
    cls->fields.push_back(std::move(field));
    return true;
}

bool Visitor::VisitEnumDecl(clang::EnumDecl *decl) {
    if (decl->isImplicit() || !decl->isComplete()) {
        return true;
    }
    // As for classes: an opaque declaration (``enum class E : int;``) is
    // complete but lists no enumerators, so docs mode documents the definition.
    if (_docs_mode && !decl->isThisDeclarationADefinition()) {
        return true;
    }
    bool const member = current_class() != nullptr;
    if (_docs_mode ? !(member ? passes_member_filter(decl) : passes_docs_filter(decl))
                   : !binds_here(decl)) {
        return true;
    }

    BoundEnum e;
    fill_common(e, decl);
    e.is_scoped          = decl->isScoped();
    e.underlying_type    = translate_type(decl->getIntegerType(), _context);
    e.underlying_py_type = translate_python_type(decl->getIntegerType(), _context);
    // In a class template the enumerators are not given values (each reads
    // 0) until the template is instantiated. Work them out as the language
    // does: an initializer's value where it does not depend on a template
    // parameter, else one more than the enumerator before.
    bool const   dependent = decl->isDependentContext();
    std::int64_t next      = 0;
    for (clang::EnumConstantDecl const *ec : decl->enumerators()) {
        BoundEnumerator entry;
        entry.name = ec->getNameAsString();
        if (!dependent) {
            entry.value = ec->getInitVal().getExtValue();
        } else {
            entry.value                  = next;
            clang::Expr const      *init = ec->getInitExpr();
            clang::Expr::EvalResult result;
            if (init != nullptr && !init->isValueDependent() && init->EvaluateAsInt(result, _context)) {
                entry.value = result.Val.getInt().getExtValue();
            }
        }
        next      = entry.value + 1;
        entry.doc = extract_doc(ec, _context);
        e.enumerators.push_back(std::move(entry));
    }

    if (BoundClass *cls = current_class()) {
        cls->nested_enums.push_back(std::move(e));
    } else {
        _module.enums.push_back(std::move(e));
    }
    return true;
}

bool Visitor::VisitTypedefNameDecl(clang::TypedefNameDecl *decl) {
    // In binding mode an alias matters only as APIARY_OPAQUE's carrier.
    if (!_docs_mode && !decl->isImplicit() && binds_here(decl)) {
        BoundOpaque opaque;
        fill_common(opaque, decl);
        bool const marked =
            std::any_of(opaque.directives.begin(), opaque.directives.end(), [](Directive const &d) { return d.name == "opaque"; });
        if (!marked) {
            return true;
        }
        clang::QualType const aliased   = decl->getUnderlyingType();
        clang::QualType const canonical = aliased.getCanonicalType();
        opaque.aliased_type             = translate_type(aliased, _context);
        opaque.spellings                = {decl->getQualifiedNameAsString(), opaque.aliased_type, translate_type(canonical, _context)};
        auto const *spec                = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(canonical->getAsCXXRecordDecl());
        if (spec != nullptr && spec->isInStdNamespace() && spec->getTemplateArgs().size() >= 2) {
            clang::TemplateArgumentList const &args = spec->getTemplateArgs();
            llvm::StringRef const              name = spec->getName();
            if (name == "vector") {
                opaque.kind          = BoundOpaque::Kind::Vector;
                opaque.value_py_type = translate_python_type(args[0].getAsType(), _context);
            } else if ((name == "map" || name == "unordered_map") && args.size() >= 3) {
                opaque.kind          = BoundOpaque::Kind::Map;
                opaque.key_py_type   = translate_python_type(args[0].getAsType(), _context);
                opaque.value_py_type = translate_python_type(args[1].getAsType(), _context);
            }
        }
        _module.opaques.push_back(std::move(opaque));
        return true;
    }
    // Typedefs/using-aliases are captured only in docs mode, primarily so a
    // ``cpp:type`` declaration exists for them — otherwise references to the
    // alias in function signatures (e.g. ``int_t``) dangle. We don't require
    // a doc comment (an undocumented public alias is still a real ref target),
    // but we keep the namespace/internal hygiene of the docs filter.
    if (!_docs_mode || decl->isImplicit()) {
        return true;
    }
    if (!decl_in_module_headers(decl)) {
        return true;
    }
    std::string const qn = decl->getQualifiedNameAsString();
    if (qn.find("detail::") != std::string::npos || qn.find("impl::") != std::string::npos ||
        qn.find("(anonymous namespace)") != std::string::npos) {
        return true;
    }
    // Skip member aliases of a template specialization (qualified name like
    // ``Trait<type-parameter-0-0>::type``) — partial specializations bypass
    // the class-stack scope tracking, and their template-instantiation scope
    // confuses the cpp domain.
    if (qn.find('<') != std::string::npos) {
        return true;
    }
    // Only document namespace-scope aliases. Member type aliases
    // (``struct Trait { using type = ...; }``) are implementation detail and
    // their template-instantiation scope (``Trait<type-parameter-0-0>``)
    // confuses the cpp domain.
    if (current_class() != nullptr) {
        return true;
    }
    // Function-local aliases (``using U = BiggestTypeT<T, TOther>;`` inside a
    // template body) are implementation detail, carry no namespace, and
    // collide across headers when rendered; only file-context (namespace or
    // translation-unit scope) aliases are part of the API surface. Looking
    // through linkage blocks: a C header's typedefs sit in ``extern "C" {}``.
    if (!decl->getDeclContext()->getRedeclContext()->isFileContext()) {
        return true;
    }
    std::string const doc = extract_doc(decl, _context);
    if (doc.find("@internal") != std::string::npos || doc.find("\\internal") != std::string::npos) {
        return true;
    }

    BoundTypedef td;
    fill_common(td, decl);
    td.underlying_type = translate_type(decl->getUnderlyingType(), _context);
    // Alias templates (``template <...> using X = ...``): capture the
    // template parameters so the renderer emits a correct ``template <...>``
    // prefix on the cpp:type directive.
    if (auto const *at = clang::dyn_cast<clang::TypeAliasDecl>(decl)) {
        if (auto const *tat = at->getDescribedAliasTemplate()) {
            td.is_template          = true;
            td.template_param_names = template_param_names(tat->getTemplateParameters());
            td.template_param_decls = template_param_decls(tat->getTemplateParameters(), _context);
            td.requires_clause      = requires_clause_of(tat->getTemplateParameters(), _context);
        }
    }
    _module.typedefs.push_back(std::move(td));
    return true;
}

namespace {

/// Peel the implicit wrappers a variable's initializer picks up - constant
/// evaluation, temporary materialization, an elided copy - until the
/// expression the programmer actually wrote is on top.
clang::Expr const *unwrap_init(clang::Expr const *e) {
    while (e != nullptr) {
        clang::Expr const *before = e;
        e                         = e->IgnoreImplicit();
        if (auto const *ce = clang::dyn_cast<clang::ConstantExpr>(e)) {
            e = ce->getSubExpr();
        } else if (auto const *ewc = clang::dyn_cast<clang::ExprWithCleanups>(e)) {
            e = ewc->getSubExpr();
        } else if (auto const *mt = clang::dyn_cast<clang::MaterializeTemporaryExpr>(e)) {
            e = mt->getSubExpr();
        } else if (auto const *cc = clang::dyn_cast<clang::CXXConstructExpr>(e); cc != nullptr && cc->getNumArgs() == 1) {
            e = cc->getArg(0);
        }
        if (e == before) {
            break;
        }
    }
    return e;
}

/// The first string literal anywhere under an expression. A string argument
/// reaches a `std::string_view` parameter through a constructor call, so the
/// literal is never the top node; depth is bounded because a literal that far
/// down is not the argument's value in any useful sense.
clang::StringLiteral const *find_string_literal(clang::Stmt const *s, int depth = 0) {
    if (s == nullptr || depth > 6) {
        return nullptr;
    }
    if (auto const *sl = clang::dyn_cast<clang::StringLiteral>(s)) {
        return sl;
    }
    for (clang::Stmt const *child : s->children()) {
        if (auto const *found = find_string_literal(child, depth + 1)) {
            return found;
        }
    }
    return nullptr;
}

/// Fold one call argument to a value, when it is constant. Leaves
/// `value_kind` empty otherwise, which is how a caller learns that the
/// argument cannot be written down (a function pointer, say).
void evaluate_init_arg(clang::Expr const *arg, clang::ASTContext &ctx, BoundInitArg &out) {
    if (arg == nullptr) {
        return;
    }
    clang::Expr const *e = arg->IgnoreParenImpCasts();

    if (e->getType()->isBooleanType()) {
        bool folded = false;
        if (e->EvaluateAsBooleanCondition(folded, ctx)) {
            out.value_kind = "bool";
            out.bool_value = folded;
            return;
        }
    }
    if (auto const *sl = find_string_literal(e)) {
        out.value_kind   = "string";
        out.string_value = sl->getString().str();
        return;
    }
    clang::Expr::EvalResult result;
    if (e->EvaluateAsRValue(result, ctx) && !result.HasSideEffects) {
        if (result.Val.isInt()) {
            out.value_kind = "int";
            out.int_value  = result.Val.getInt().getSExtValue();
            return;
        }
        if (result.Val.isFloat()) {
            // convertToDouble() asserts on anything that is not already IEEE
            // double, so a long double literal has to be narrowed first.
            llvm::APFloat value = result.Val.getFloat();
            bool          lost  = false;
            value.convert(llvm::APFloat::IEEEdouble(), llvm::APFloat::rmNearestTiesToEven, &lost);
            out.value_kind  = "float";
            out.float_value = value.convertToDouble();
            return;
        }
    }
}

/// Source text for an expression, as the programmer wrote it.
std::string source_text_of(clang::Expr const *e, clang::ASTContext const &ctx) {
    if (e == nullptr) {
        return {};
    }
    clang::SourceManager const &sm    = ctx.getSourceManager();
    auto const                  range = clang::CharSourceRange::getTokenRange(e->getSourceRange());
    bool                        invalid = false;
    llvm::StringRef const       text  = clang::Lexer::getSourceText(range, sm, ctx.getLangOpts(), &invalid);
    return invalid ? std::string{} : text.str();
}

/// Render one template argument for the IR: a type through the type
/// translator, anything else through the AST printer.
std::string template_arg_text(clang::TemplateArgument const &arg, clang::ASTContext const &ctx) {
    if (arg.getKind() == clang::TemplateArgument::Type) {
        return translate_type(arg.getAsType(), ctx);
    }
    std::string              buffer;
    llvm::raw_string_ostream os(buffer);
    arg.print(clang_compat::stable_policy(ctx.getPrintingPolicy()), os, /*IncludeType=*/false);
    return buffer;
}

} // namespace

bool Visitor::VisitVarDecl(clang::VarDecl *decl) {
    if (decl->isImplicit()) {
        return true;
    }
    // A static data member is a member of its class, like a field, and binds
    // the same way: as a class attribute when exposed. In docs mode code names
    // them (``requires (!IsDeviceTensor)``, ``Tensor<T, 2>::IsDeviceTensor``),
    // so a documented class must declare its public ones or those names have
    // nothing to resolve to.
    if (decl->isStaticDataMember()) {
        BoundClass *cls = current_class();
        if (cls == nullptr || (_docs_mode ? !passes_member_filter(decl) : !binds_here(decl))) {
            return true;
        }
        // An out-of-class definition repeats a member the class already declared.
        if (decl->isOutOfLine()) {
            return true;
        }
        BoundField field;
        fill_common(field, decl);
        field.type         = translate_type(decl->getType(), _context);
        field.py_type      = translate_python_type(decl->getType(), _context);
        field.is_static    = true;
        field.is_constexpr = decl->isConstexpr();
        field.is_const     = decl->getType().isConstQualified();
        if (_docs_mode) {
            report_references(decl->getType(), decl);
        }
        cls->fields.push_back(std::move(field));
        return true;
    }
    // Namespace-scope variables are captured only in docs mode: a declarative
    // header (a table of option descriptors, a set of named constants) carries
    // facts a generator wants, and this is how they leave the AST without a
    // second parser having to understand C++.
    if (!_docs_mode) {
        return true;
    }
    // Parameters and locals are VarDecls too; only file-scope ones are API,
    // including those in an ``extern "C" {}`` block.
    if (!decl->getDeclContext()->getRedeclContext()->isFileContext() || clang::isa<clang::ParmVarDecl>(decl)) {
        return true;
    }
    // An `extern` re-declaration carries neither the initializer nor, usually,
    // the doc comment; the definition is the one to record. A header, though,
    // usually holds only the declaration (a C header's `extern int count;`),
    // and then it is the API: record the first one.
    if (decl->isThisDeclarationADefinition() == clang::VarDecl::DeclarationOnly &&
        (decl->getDefinition() != nullptr || decl != decl->getCanonicalDecl())) {
        return true;
    }
    // A variable template's specializations are its values for particular
    // arguments, documented by the template itself.
    if (clang::isa<clang::VarTemplateSpecializationDecl>(decl)) {
        return true;
    }
    if (!decl_in_module_headers(decl)) {
        return true;
    }
    std::string const qn = decl->getQualifiedNameAsString();
    if (qn.find("detail::") != std::string::npos || qn.find("impl::") != std::string::npos ||
        qn.find("(anonymous namespace)") != std::string::npos) {
        return true;
    }
    // A documented variable is one someone meant to publish. Checked here
    // rather than through passes_docs_filter so that an ordinary undocumented
    // constant does not join the --report-undocumented punch list, which is
    // about the entity kinds that reference resolution needs.
    std::string const doc = extract_doc(decl, _context);
    if (doc.empty() || doc.find("@internal") != std::string::npos || doc.find("\\internal") != std::string::npos) {
        return true;
    }

    BoundVariable var;
    fill_common(var, decl);
    var.type           = translate_type(decl->getType(), _context);
    var.type_canonical = translate_type(decl->getType().getCanonicalType(), _context);
    var.declarator     = translate_declarator(decl->getType(), decl->getName(), _context);
    var.is_constexpr   = decl->isConstexpr();
    var.is_inline      = decl->isInline();
    var.is_const       = decl->getType().isConstQualified();
    if (auto const *vt = decl->getDescribedVarTemplate()) {
        var.is_template          = true;
        var.template_param_names = template_param_names(vt->getTemplateParameters());
        var.template_param_decls = template_param_decls(vt->getTemplateParameters(), _context);
        var.requires_clause      = requires_clause_of(vt->getTemplateParameters(), _context);
    }

    if (auto const *spec = clang::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(decl->getType()->getAsCXXRecordDecl())) {
        for (auto const &arg : spec->getTemplateArgs().asArray()) {
            var.type_template_args.push_back(template_arg_text(arg, _context));
        }
    }

    if (auto const *call = clang::dyn_cast_or_null<clang::CallExpr>(unwrap_init(decl->getInit()))) {
        var.initializer.is_call = true;
        clang::FunctionDecl const *callee = call->getDirectCallee();
        if (callee != nullptr) {
            var.initializer.callee = callee->getQualifiedNameAsString();
            if (auto const *targs = callee->getTemplateSpecializationArgs()) {
                for (auto const &arg : targs->asArray()) {
                    var.initializer.template_args.push_back(template_arg_text(arg, _context));
                }
            }
        }
        for (unsigned i = 0; i < call->getNumArgs(); ++i) {
            clang::Expr const *arg = call->getArg(i);
            BoundInitArg       out;
            if (callee != nullptr && i < callee->getNumParams()) {
                out.name = callee->getParamDecl(i)->getNameAsString();
            }
            if (clang::isa<clang::CXXDefaultArgExpr>(arg->IgnoreParens())) {
                out.is_default = true;
            } else {
                out.expr = source_text_of(arg, _context);
            }
            evaluate_init_arg(arg, _context, out);
            var.initializer.args.push_back(std::move(out));
        }
    }

    _module.variables.push_back(std::move(var));
    return true;
}

bool Visitor::VisitConceptDecl(clang::ConceptDecl *decl) {
    if (!_docs_mode || decl->isImplicit() || !decl_in_module_headers(decl)) {
        return true;
    }
    std::string const qn = decl->getQualifiedNameAsString();
    if (qn.find("detail::") != std::string::npos || qn.find("impl::") != std::string::npos) {
        return true;
    }
    std::string const doc = extract_doc(decl, _context);
    if (doc.find("@internal") != std::string::npos || doc.find("\\internal") != std::string::npos) {
        return true;
    }

    BoundConcept c;
    fill_common(c, decl);
    c.template_param_names = template_param_names(decl->getTemplateParameters());
    c.template_param_decls = template_param_decls(decl->getTemplateParameters(), _context);
    _module.concepts.push_back(std::move(c));
    return true;
}

} // namespace apiary
