// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The libclang probe of the imports: the parse, the queries and the reuse of a kept unit.
#include "translator_internal.h"

#include <random>

namespace hotc::detail
{

// ----------------------------------------------------------------- libclang
std::string cxs(CXString s)
{
    std::string r = clang_getCString(s) ? clang_getCString(s) : "";
    clang_disposeString(s);
    return r;
}

// Removes the space that libclang puts before '&' and '*'.
std::string tidy(std::string s)
{
    for (const char* q : {" &", " *"})
    {
        for (size_t p; (p = s.find(q)) != std::string::npos;)
            s.erase(p, 1);
    }
    return s;
}

// The text of a type of the method "context". A class in a namespace can spell the types of its
// methods without the namespace, but the generated code is outside of it. So for such a class the
// text has every name fully qualified. A class outside of any namespace keeps the spelling of the
// header: a full qualification would replace a namespace alias (for example "mystd") with its target.
std::string qualified_spelling(CXType type, CXCursor context)
{
    bool in_namespace = false;
    for (CXCursor p = clang_getCursorSemanticParent(context); !clang_Cursor_isNull(p)
         && clang_getCursorKind(p) != CXCursor_TranslationUnit && !clang_isInvalid(clang_getCursorKind(p));
         p = clang_getCursorSemanticParent(p))
    {
        if (clang_getCursorKind(p) == CXCursor_Namespace)
        {
            in_namespace = true;
            break;
        }
    }
    if (!in_namespace)
        return cxs(clang_getTypeSpelling(type));
    CXPrintingPolicy policy = clang_getCursorPrintingPolicy(context);
    std::string text = cxs(clang_getFullyQualifiedName(type, policy, 0));
    clang_PrintingPolicy_dispose(policy);
    return text.empty() ? cxs(clang_getTypeSpelling(type)) : text;
}

std::string norm(const std::string& s)
{
    std::string r;
    for (char c : s)
        if (!std::isspace(static_cast<unsigned char>(c)))
            r += c;
    return r;
}

// The key form of a type: the spelling is canonical (see builtin_types.h) and has no space.
// A native "int" and a script "int" or "int32" give the same key.
std::string key_norm(const std::string& s)
{
    return norm(hotc::canonical_type(s, nullptr, true));
}

// The parameter signature of a method in identifier form (gap G17). Two overloads have two
// signatures. The pass mode ("ref", "in") is not a part: C++ cannot select an overload by it.
// The form is injective: a letter or a digit stays, and "_" starts an escape of two characters
// with an upper-case code ("_U" for "_", "_S" for "::", "_L" "<", "_G" ">", "_C" ",", "_P" "*",
// "_H" "$", "_A" "[", "_B" "]"). Another character is "_X" and two hex digits. "_N" separates
// two parameters, and "_V" is the empty list. So no two lists of types give one signature, and a
// signature has no "__" and no "_" before a lower-case letter (the suffixes "_virt", "__thunk").
std::string method_sig(const hotc::ast::Method& m)
{
    static const char* const kHex = "0123456789ABCDEF";
    std::string r;
    for (const hotc::ast::Param& p : m.params)
    {
        std::string t = key_norm(p.script_type.empty() ? p.type : p.script_type);
        if (t.rfind("const", 0) == 0 && t.size() > 5 && !std::isalnum(static_cast<unsigned char>(t[5])) && t[5] != '_')
            t = t.substr(5);
        std::string id;
        for (size_t i = 0; i < t.size(); ++i)
        {
            const unsigned char c = static_cast<unsigned char>(t[i]);
            if (std::isalnum(c))
                id += static_cast<char>(c);
            else if (c == '&')
                continue; // a reference is a pass mode
            else if (c == ':' && i + 1 < t.size() && t[i + 1] == ':')
            {
                id += "_S";
                ++i;
            }
            else
            {
                char code = 0;
                switch (c)
                {
                case '_': code = 'U'; break;
                case '<': code = 'L'; break;
                case '>': code = 'G'; break;
                case ',': code = 'C'; break;
                case '*': code = 'P'; break;
                case '$': code = 'H'; break;
                case '[': code = 'A'; break;
                case ']': code = 'B'; break;
                default: break;
                }
                id += code ? std::string("_") + code : std::string("_X") + kHex[c >> 4] + kHex[c & 15];
            }
        }
        r += (r.empty() ? "" : "_N") + id;
    }
    return m.params.empty() ? "_V" : r;
}

// The unique key of an overload "name" with the signature "sig" (see Method::src_name).
std::string overload_key(const std::string& name, const std::string& sig) { return name + "__ov_" + sig; }

// True when a script interface of a class in "chain" has a method with the name and the parameter
// types of "m": "m" then implements it (design 10).
bool implements_iface_method(const std::vector<hotc::ast::InterfaceDef>& ifaces, const std::vector<const ClassDef*>& chain, const Method& m)
{
    auto pt = [](const Param& p) { return p.script_type.empty() ? p.type : p.script_type; };
    for (const ClassDef* a : chain)
        for (const auto* list : {&a->interfaces, &a->script_ifaces}) // the overload step runs before the move
            for (const std::string& in : *list)
                for (const hotc::ast::InterfaceDef& d : ifaces)
                    if (d.name == in)
                        for (const Method& im : d.methods)
                        {
                            bool same = im.name == m.written_name() && im.params.size() == m.params.size();
                            for (size_t k = 0; same && k < m.params.size(); ++k)
                                same = pt(im.params[k]) == pt(m.params[k]);
                            if (same)
                                return true;
                        }
    return false;
}

// True for "std::enable_shared_from_this<T>", also in an inline namespace of "std".
bool is_std_shared_from_this(CXType canonical)
{
    const CXCursor decl = clang_getTypeDeclaration(canonical);
    if (cxs(clang_getCursorSpelling(decl)) != "enable_shared_from_this")
        return false;
    CXCursor ns = clang_getCursorSemanticParent(decl);
    while (clang_Cursor_isInlineNamespace(ns))
        ns = clang_getCursorSemanticParent(ns);
    return cxs(clang_getCursorSpelling(ns)) == "std"
        && clang_getCursorKind(clang_getCursorSemanticParent(ns)) == CXCursor_TranslationUnit;
}

CXCursor base_definition(CXCursor spec)
{
    CXCursor decl = clang_getTypeDeclaration(clang_getCursorType(spec));
    if (clang_Cursor_isNull(decl) || clang_getCursorKind(decl) == CXCursor_NoDeclFound)
        decl = clang_getCursorReferenced(spec);
    return clang_getCursorDefinition(decl);
}

// libclang does not visit the members of an implicit instance of a class template. The pattern
// has them, with the names of the template parameters. "Subst" maps each name to its argument.
using Subst = std::vector<std::pair<std::string, std::string>>;

// The template of a specialization, as its definition. libclang gives the first declaration, and
// a forward declaration ("stringfwd.h" for "std::basic_string") has no members. Null: no template.
CXCursor template_definition(CXCursor spec)
{
    const CXCursor t = clang_getSpecializedCursorTemplate(spec);
    const CXCursor d = clang_getCursorDefinition(t);
    return clang_Cursor_isNull(d) ? t : d;
}

// The template pattern of an implicit instance: the class template, or the partial
// specialization that the instance comes from. Gives a null cursor for any other class: a
// normal class and an explicit specialization have members that libclang visits.
CXCursor implicit_pattern(CXCursor inst)
{
    if (clang_Cursor_isNull(inst)
        || (clang_getCursorKind(inst) != CXCursor_ClassDecl && clang_getCursorKind(inst) != CXCursor_StructDecl))
        return clang_getNullCursor();
    CXCursor pat = template_definition(inst);
    if (clang_Cursor_isNull(pat))
        return clang_getNullCursor();
    const CXCursorKind pk = clang_getCursorKind(pat);
    if (pk != CXCursor_ClassTemplate && pk != CXCursor_ClassTemplatePartialSpecialization)
        return clang_getNullCursor();
    if (!clang_equalLocations(clang_getCursorLocation(inst), clang_getCursorLocation(pat)))
        return clang_getNullCursor();
    return pat;
}

// The text of each template argument of an instance. An argument that is not a type or an
// integer has an empty text.
std::vector<std::string> instance_args(CXCursor inst)
{
    std::vector<std::string> out;
    const int n = clang_Cursor_getNumTemplateArguments(inst);
    for (int i = 0; i < n; ++i)
    {
        switch (clang_Cursor_getTemplateArgumentKind(inst, i))
        {
        case CXTemplateArgumentKind_Type:
            out.push_back(tidy(cxs(clang_getTypeSpelling(clang_Cursor_getTemplateArgumentType(inst, i)))));
            break;
        case CXTemplateArgumentKind_Integral:
            out.push_back(std::to_string(clang_Cursor_getTemplateArgumentValue(inst, i)));
            break;
        default: out.emplace_back(); break;
        }
    }
    return out;
}

// The text of each template argument of a type such as "Other<T*>". A name of the Subst is
// replaced. A non-type argument has an empty text.
std::vector<std::string> type_args(CXType t, const Subst& sub);

std::vector<std::string> word_tokens(const std::string& text)
{
    auto is_id = [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; };
    std::vector<std::string> out;
    for (size_t i = 0; i < text.size();)
    {
        if (std::isspace(static_cast<unsigned char>(text[i])))
        {
            ++i;
        }
        else if (is_id(text[i]))
        {
            size_t j = i;
            while (j < text.size() && is_id(text[j]))
                ++j;
            out.push_back(text.substr(i, j - i));
            i = j;
        }
        else
        {
            out.push_back(std::string(1, text[i++]));
        }
    }
    return out;
}

std::string join_tokens(const std::vector<std::string>& t, size_t b, size_t e)
{
    auto is_word = [](const std::string& w) { return std::isalnum(static_cast<unsigned char>(w[0])) || w[0] == '_'; };
    std::string out;
    for (size_t i = b; i < e; ++i)
    {
        if (i > b && is_word(t[i - 1]) && is_word(t[i]))
            out += ' ';
        out += t[i];
    }
    return out;
}

using Binding = std::map<std::string, std::pair<size_t, size_t>>; // name to a token range

// Matches the pattern tokens against the argument tokens. A parameter takes a balanced run.
bool unify(const std::vector<std::string>& p, size_t i, const std::vector<std::string>& s, size_t j,
    const std::set<std::string>& params, Binding& bind)
{
    if (i == p.size())
        return j == s.size();
    if (!params.count(p[i]))
        return j < s.size() && p[i] == s[j] && unify(p, i + 1, s, j + 1, params, bind);
    auto it = bind.find(p[i]);
    if (it != bind.end())
    {
        const size_t len = it->second.second - it->second.first;
        if (j + len > s.size())
            return false;
        for (size_t k = 0; k < len; ++k)
            if (s[it->second.first + k] != s[j + k])
                return false;
        return unify(p, i + 1, s, j + len, params, bind);
    }
    int depth = 0;
    for (size_t k = j; k < s.size(); ++k)
    {
        const std::string& w = s[k];
        if (w == "<" || w == "(" || w == "[")
            ++depth;
        if (w == ">" || w == ")" || w == "]")
            --depth;
        if (depth < 0)
            return false;
        if (depth > 0)
            continue;
        bind[p[i]] = {j, k + 1};
        if (unify(p, i + 1, s, k + 1, params, bind))
            return true;
        bind.erase(p[i]);
    }
    return false;
}

// The names of the template parameters of a pattern.
std::vector<std::string> param_names(CXCursor pattern)
{
    std::vector<std::string> names;
    visit(pattern, [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if (k == CXCursor_TemplateTypeParameter || k == CXCursor_NonTypeTemplateParameter
            || k == CXCursor_TemplateTemplateParameter)
            names.push_back(cxs(clang_getCursorSpelling(c)));
        return CXChildVisit_Continue;
    });
    return names;
}

// Maps the parameters of a pattern to the argument texts. For a class template the arguments
// go by position. A partial specialization has its own argument pattern ("U*"): the function
// deduces the parameters from it. It gives false when the arguments do not match.
bool bind_args(CXCursor pattern, const std::vector<std::string>& args, Subst& out)
{
    const std::vector<std::string> names = param_names(pattern);
    if (clang_getCursorKind(pattern) != CXCursor_ClassTemplatePartialSpecialization)
    {
        for (size_t i = 0; i < args.size() && i < names.size(); ++i)
            if (!args[i].empty())
                out.emplace_back(names[i], args[i]);
        return true;
    }
    // libclang spells a parameter of the partial specialization as "type-parameter-0-N".
    std::vector<std::string> pargs = instance_args(pattern);
    for (std::string& a : pargs)
    {
        const std::string key = "type-parameter-0-";
        for (size_t at = a.find(key); at != std::string::npos; at = a.find(key, at))
        {
            size_t e = at + key.size(), idx = 0;
            while (e < a.size() && std::isdigit(static_cast<unsigned char>(a[e])))
                idx = idx * 10 + (a[e++] - '0');
            a.replace(at, e - at, idx < names.size() ? names[idx] : std::string("?"));
        }
    }
    if (pargs.size() != args.size())
        return false;
    const std::set<std::string> params(names.begin(), names.end());
    for (size_t i = 0; i < args.size(); ++i)
    {
        if (pargs[i].empty() || args[i].empty())
            continue; // not a type: no deduction
        const std::vector<std::string> p = word_tokens(pargs[i]), s = word_tokens(args[i]);
        Binding bind;
        if (!unify(p, 0, s, 0, params, bind))
            return false;
        for (const auto& [name, range] : bind)
        {
            const std::string text = join_tokens(s, range.first, range.second);
            const std::string& key = name; // a lambda cannot capture a structured binding in C++17
            auto it = std::find_if(out.begin(), out.end(), [&](const auto& kv) { return kv.first == key; });
            if (it == out.end())
                out.emplace_back(name, text);
            else if (it->second != text)
                return false;
        }
    }
    return true;
}

Subst make_subst(CXCursor inst, CXCursor pattern)
{
    Subst out;
    bind_args(pattern, instance_args(inst), out);
    return out;
}

// Replaces each whole identifier of the text that is a template parameter name.
std::string subst_text(const std::string& text, const Subst& sub)
{
    if (sub.empty())
        return text;
    auto is_id = [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; };
    std::string out;
    for (size_t i = 0; i < text.size();)
    {
        if (!is_id(text[i]))
        {
            out += text[i++];
            continue;
        }
        size_t j = i;
        while (j < text.size() && is_id(text[j]))
            ++j;
        const std::string word = text.substr(i, j - i);
        std::string repl = word;
        for (const auto& kv : sub)
            if (kv.first == word)
                repl = kv.second;
        out += repl;
        i = j;
    }
    return out;
}

std::vector<std::string> type_args(CXType t, const Subst& sub)
{
    std::vector<std::string> out;
    const int n = clang_Type_getNumTemplateArguments(t);
    for (int i = 0; i < n; ++i)
    {
        const CXType a = clang_Type_getTemplateArgumentAsType(t, i);
        out.push_back(a.kind == CXType_Invalid ? std::string() : subst_text(tidy(cxs(clang_getTypeSpelling(a))), sub));
    }
    return out;
}

// The partial specializations and the explicit specializations of a class template, as the
// user headers declare them.
std::vector<CXCursor> specializations_of(CXCursor tmpl)
{
    std::vector<CXCursor> out;
    const std::string name = cxs(clang_getCursorSpelling(tmpl));
    const CXSourceLocation tloc = clang_getCursorLocation(tmpl);
    CXCursor root = clang_getTranslationUnitCursor(clang_Cursor_getTranslationUnit(tmpl));
    visit(root, [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if (clang_Location_isInSystemHeader(clang_getCursorLocation(c)))
            return CXChildVisit_Continue;
        if (k == CXCursor_Namespace)
            return CXChildVisit_Recurse;
        if (k != CXCursor_ClassTemplatePartialSpecialization && k != CXCursor_ClassDecl)
            return CXChildVisit_Continue;
        if (!clang_isCursorDefinition(c) || cxs(clang_getCursorSpelling(c)) != name)
            return CXChildVisit_Continue;
        const CXCursor primary = clang_getSpecializedCursorTemplate(c); // the primary template
        if (!clang_Cursor_isNull(primary) && clang_equalLocations(clang_getCursorLocation(primary), tloc)
            && !clang_equalLocations(clang_getCursorLocation(c), tloc))
            out.push_back(c);
        return CXChildVisit_Continue;
    });
    return out;
}

// The pattern of a template in a base specifier "Other<args>" of a template pattern. The
// arguments are text. A partial specialization or an explicit specialization wins over the
// primary template. "sub" gets the names of the pattern. Gives the class to walk.
CXCursor choose_pattern(CXCursor tmpl, const std::vector<std::string>& args, Subst& sub)
{
    for (CXCursor spec : specializations_of(tmpl))
    {
        Subst s;
        if (clang_getCursorKind(spec) == CXCursor_ClassTemplatePartialSpecialization)
        {
            if (!bind_args(spec, args, s))
                continue;
            sub = std::move(s);
            return spec;
        }
        const std::vector<std::string> sargs = instance_args(spec); // an explicit specialization
        if (sargs == args)
            return spec;
    }
    bind_args(tmpl, args, sub);
    return tmpl;
}

const hotc::TypeModel kEmptyTypes;

// MIGRATION-TEMP: remove after migration (rule "override_sig")
// True when two trees have the same form: the same names, readonly words, marks and arguments.
bool same_form(const hotc::ast::TypeRef& a, const hotc::ast::TypeRef& b)
{
    if (a.kind != b.kind || a.readonly != b.readonly || a.path != b.path || a.args.size() != b.args.size()
        || a.marks.size() != b.marks.size())
        return false;
    for (size_t i = 0; i < a.marks.size(); ++i)
        if (a.marks[i].kind != b.marks[i].kind)
            return false;
    for (size_t i = 0; i < a.args.size(); ++i)
        if (!same_form(a.args[i], b.args[i]))
            return false;
    return true;
}

// MIGRATION-TEMP: remove after migration (rule "override_sig")
// The marks of an override "m" of the native virtual "v" whose form differs from the form of "v". A
// handle carrier match ("Node n" for "Node*") gives an edit to the native form. The edit keeps the class
// name of the script. A different result, or a mode in one of the two forms, gives a finding.
// A normal compile (no marks) reports the first difference as an error with the form to write.
void mark_override_sig(
    const hotc::ast::Method& m, const NativeVirtual& v, const hotc::TypeModel& types, const hotc::LineMap& map)
{
    using hotc::ast::TypeRef;
    const bool error = !hotc::g_migrate_marks;
    if ((error && !hotc::g_old_interop_form_is_error) || !v.forms.ok)
        return;
    for (size_t k = 0; k < m.params.size() && k < v.forms.params.size(); ++k)
    {
        const hotc::ast::Param& p = m.params[k];
        if (p.native_type.empty())
            continue;
        TypeRef form = hotc::with_model(v.forms.params[k], types);
        if (!form.has_args && form.kind == TypeRef::Kind::Name)
            form.path = p.type_tree.path;
        if (form.mode == p.mode && same_form(form, p.type_tree))
            continue; // "Node n" for a "SharedPtr<Node>" carrier: the script writes the native form
        const std::string text = hotc::form_text(form);
        // shortcut: "in T" of a handle class is not yet "const T&" (it is "const H&"): the relaxed match
        // stays valid for a form with a mode; make it an error when "in T" gives the native type.
        if (error && form.mode == hotc::ast::ParamMode::Plain)
            fail_at(map, p.type_pos ? p.type_pos : m.pos,
                "the parameter '" + p.name + "' of the override '" + m.name + "' must have the native form: write '"
                    + text + " " + p.name + "' (rule 'override_sig')");
        if (error)
            continue;
        // shortcut: a form with a mode ("in T" for "const T&") is not yet the native C++ type: a finding.
        if (form.mode == hotc::ast::ParamMode::Plain && p.mode == hotc::ast::ParamMode::Plain && p.type_pos && p.type_pos < p.pos)
            hotc::add_migrate_mark_resolved(hotc::MigrateMarkKind::OverrideSig, p.type_pos, text + " ", p.pos - p.type_pos);
        else
            hotc::add_migrate_mark_resolved(hotc::MigrateMarkKind::OverrideNote, m.pos,
                "the parameter '" + p.name + "' of the override '" + m.name + "' has the native form '" + text + "': write it");
    }
    if (m.ret.empty() || hotc::override_key_norm(m.ret) == hotc::override_key_norm(v.ret))
        return;
    const TypeRef form = hotc::with_model(v.forms.result, types);
    if (form.kind == TypeRef::Kind::Name && form.mode == hotc::ast::ParamMode::Plain && form.words.empty() && form.marks.empty()
        && !form.has_args)
        return; // "T" for a counted pointer: the script writes the same form
    if (error)
        fail_at(map, m.pos,
            "the result of the override '" + m.name + "' must have the native form: write '" + hotc::form_text(form)
                + "' (rule 'override_sig')");
    hotc::add_migrate_mark_resolved(hotc::MigrateMarkKind::OverrideNote, m.pos,
        "the result of the override '" + m.name + "' has the native form '" + hotc::form_text(form) + "': write it");
}

void collect_virtuals(CXCursor cls, BaseInfo& info, const Subst& sub = {}, int depth = 0)
{
    if (depth > 32)
    {
        info.too_deep = true;
        return;
    }
    std::string owner = cxs(clang_getCursorSpelling(cls));
    visit(cls, [&](CXCursor c)
    {
        CXCursorKind k = clang_getCursorKind(c);
        if ((k == CXCursor_FieldDecl || k == CXCursor_CXXMethod || k == CXCursor_FunctionTemplate
                || k == CXCursor_VarDecl || k == CXCursor_UsingDeclaration)
            && clang_getCXXAccessSpecifier(c) != CX_CXXPrivate)
            info.members.insert(cxs(clang_getCursorSpelling(c)));
        if (k == CXCursor_CXXBaseSpecifier)
        {
            CXCursor def = base_definition(c);
            const bool was_public = info.walk_public;
            info.walk_public = was_public && clang_getCXXAccessSpecifier(c) == CX_CXXPublic;
            if (info.walk_public && sub.empty())
            {
                const std::string b = cxs(clang_getTypeSpelling(clang_getCanonicalType(clang_getCursorType(c))));
                if (b.find("type-parameter") == std::string::npos)
                    info.bases.push_back(b);
            }
            if (info.walk_public && is_std_shared_from_this(clang_getCanonicalType(clang_getCursorType(c))))
                info.esft = true;
            struct Restore
            {
                bool& flag;
                bool value;
                ~Restore() { flag = value; }
            } restore{info.walk_public, was_public};
            if (clang_Cursor_isNull(def) || clang_getCursorKind(def) == CXCursor_NoDeclFound)
            {
            }
            else if (CXCursor pat = implicit_pattern(def); !clang_Cursor_isNull(pat))
            {
                collect_virtuals(pat, info, make_subst(def, pat), depth + 1);
            }
            else if (clang_getCursorKind(def) == CXCursor_ClassTemplate)
            {
                // The base of a template pattern: "Other<T>". The arguments hold names of "sub".
                Subst inner;
                const CXCursor target = choose_pattern(def, type_args(clang_getCursorType(c), sub), inner);
                collect_virtuals(target, info, inner, depth + 1);
            }
            else
            {
                collect_virtuals(def, info, {}, depth + 1);
            }
        }
        else if (k == CXCursor_Destructor)
        {
            if (clang_CXXMethod_isVirtual(c))
                info.virtual_dtor = true;
        }
        else if (k == CXCursor_CXXMethod && clang_CXXMethod_isVirtual(c)
            && clang_getCXXAccessSpecifier(c) != CX_CXXPrivate)
        {
            NativeVirtual v;
            v.name = cxs(clang_getCursorSpelling(c));
            v.owner = owner;
            v.ret = subst_text(tidy(qualified_spelling(clang_getResultType(clang_getCursorType(c)), c)), sub);
            v.forms.ok = sub.empty();
            v.forms.result = hotc::hot_form(clang_getResultType(clang_getCursorType(c)), hotc::FormPos::Result, kEmptyTypes);
            int n = clang_Cursor_getNumArguments(c);
            for (int i = 0; i < n; ++i)
            {
                const CXType at = clang_getCursorType(clang_Cursor_getArgument(c, i));
                std::string pn = cxs(clang_getCursorSpelling(clang_Cursor_getArgument(c, i)));
                v.param_names.push_back(pn.empty() ? "arg" + std::to_string(i) : pn);
                v.ptypes.push_back(subst_text(tidy(qualified_spelling(at, c)), sub));
                v.canon.push_back(cxs(clang_getTypeSpelling(clang_getCanonicalType(at))));
                v.forms.params.push_back(hotc::hot_form(at, hotc::FormPos::Param, kEmptyTypes));
            }
            v.is_const = clang_CXXMethod_isConst(c);
            v.pure = clang_CXXMethod_isPureVirtual(c);
            v.prot = clang_getCXXAccessSpecifier(c) == CX_CXXProtected;
            auto es = clang_getCursorExceptionSpecificationType(c);
            v.no_except = es == CXCursor_ExceptionSpecificationKind_BasicNoexcept
                || es == CXCursor_ExceptionSpecificationKind_DynamicNone
                || es == CXCursor_ExceptionSpecificationKind_NoThrow;
            visit(c, [&](CXCursor a)
            {
                if (clang_getCursorKind(a) == CXCursor_CXXFinalAttr)
                    v.final_ = true;
                return CXChildVisit_Continue;
            });
            auto it = std::find_if(
                info.virtuals.begin(), info.virtuals.end(), [&](const NativeVirtual& o)
                {
                    return o.key() == v.key()
                        || (o.name == v.name && o.is_const == v.is_const && o.canon == v.canon);
                });
            if (it != info.virtuals.end())
                *it = v; // an override in a derived native class: same position
            else
                info.virtuals.push_back(v);
        }
        return CXChildVisit_Continue;
    });
}

void collect_ctors(CXCursor cls, BaseInfo& info)
{
    visit(cls, [&](CXCursor c)
    {
        if (clang_getCursorKind(c) == CXCursor_Constructor && clang_getCXXAccessSpecifier(c) != CX_CXXPrivate)
        {
            int n = clang_Cursor_getNumArguments(c);
            info.any_ctor = true;
            if (clang_CXXConstructor_isDefaultConstructor(c))
                info.default_ctor = true;
            if (n == 1 && info.ctor_kind == 0)
            {
                std::string t = norm(cxs(clang_getTypeSpelling(clang_getCursorType(clang_Cursor_getArgument(c, 0)))));
                if (t.find("string") != std::string::npos && t.find("string_view") == std::string::npos)
                    info.ctor_kind = 1;
                else if (t == "constchar*")
                    info.ctor_kind = 2;
            }
        }
        return CXChildVisit_Continue;
    });
}

// The number of walks of a whole probe unit on this thread (TranslateTiming::root_walks).
thread_local int64_t g_root_walks = 0;

bool ends_with_scope(const std::string& qn, const std::string& key);

// The class with this name. A class whose scope ends with the written scope wins ("b::Node" is not
// "a::Node"). Else the first class with the same last name part gives the answer: the written scope can
// be a namespace alias, which this lookup does not resolve.
CXCursor find_class(CXCursor root, const std::string& written)
{
    ++g_root_walks;
    const std::string qname = written.compare(0, 2, "::") == 0 ? written.substr(2) : written;
    const std::string name = qname.substr(qname.rfind(':') == std::string::npos ? 0 : qname.rfind(':') + 1);
    CXCursor found = clang_getNullCursor();
    CXCursor same_name = clang_getNullCursor();
    visit(root, [&](CXCursor c)
    {
        CXCursorKind k = clang_getCursorKind(c);
        if ((k == CXCursor_ClassDecl || k == CXCursor_StructDecl) && clang_isCursorDefinition(c)
            && cxs(clang_getCursorSpelling(c)) == name)
        {
            // The name without the inline namespaces: "ns::v1::Base" is "ns::Base".
            std::string qn = name;
            for (CXCursor p = clang_getCursorSemanticParent(c);
                !clang_Cursor_isNull(p) && !clang_isTranslationUnit(clang_getCursorKind(p));
                p = clang_getCursorSemanticParent(p))
            {
                const std::string n = cxs(clang_getCursorSpelling(p));
                if (!n.empty() && !(clang_getCursorKind(p) == CXCursor_Namespace && clang_Cursor_isInlineNamespace(p)))
                    qn = n + "::" + qn;
            }
            if (ends_with_scope(qn, qname))
            {
                found = c;
                return CXChildVisit_Break;
            }
            if (clang_Cursor_isNull(same_name))
                same_name = c;
        }
        if (k == CXCursor_Namespace)
            return CXChildVisit_Recurse;
        return CXChildVisit_Continue;
    });
    return clang_Cursor_isNull(found) ? same_name : found;
}

// An empty spelling (an anonymous namespace) is skipped.
std::string qualified_name(CXCursor c)
{
    std::vector<std::string> parts;
    std::string self = cxs(clang_getCursorSpelling(c));
    if (!self.empty())
        parts.push_back(self);
    for (CXCursor p = clang_getCursorSemanticParent(c);
        !clang_Cursor_isNull(p) && !clang_isTranslationUnit(clang_getCursorKind(p));
        p = clang_getCursorSemanticParent(p))
    {
        std::string n = cxs(clang_getCursorSpelling(p));
        if (!n.empty())
            parts.push_back(n);
    }
    std::string r;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it)
        r += (r.empty() ? "" : "::") + *it;
    return r;
}

// The names of the direct bases of a class. The base that is an instance of a class template
// ("Tmpl<int>") has the name of the instance. The bases of its pattern go to "out" under that name,
// so a walk of the bases goes on through the template.
void collect_bases(CXCursor decl, Hierarchy& out, std::vector<std::string>& bases, int depth = 0)
{
    visit(decl, [&](CXCursor bs)
    {
        if (clang_getCursorKind(bs) == CXCursor_CXXBaseSpecifier)
        {
            CXCursor def = base_definition(bs);
            if (CXCursor pat = implicit_pattern(def); !clang_Cursor_isNull(pat)) // an instance: "Tmpl<int>"
            {
                const std::string name = tidy(cxs(clang_getTypeSpelling(clang_getCursorType(bs))));
                bases.push_back(name);
                if (depth < 16 && out.find(name) == out.end())
                {
                    std::vector<std::string> found;
                    collect_bases(pat, out, found, depth + 1);
                    out[name] = std::move(found);
                }
            }
            else if (!clang_Cursor_isNull(def) && clang_getCursorKind(def) != CXCursor_NoDeclFound)
                bases.push_back(qualified_name(def));
            else
                bases.push_back(tidy(cxs(clang_getTypeSpelling(clang_getCursorType(bs)))));
        }
        return CXChildVisit_Continue;
    });
}

// Collects the direct bases of the classes that are defined in the user headers.
void collect_hierarchy(CXCursor root, Hierarchy& out)
{
    ++g_root_walks;
    visit(root, [&](CXCursor c)
    {
        CXCursorKind k = clang_getCursorKind(c);
        if (k == CXCursor_Namespace)
            return CXChildVisit_Recurse;
        if ((k == CXCursor_ClassDecl || k == CXCursor_StructDecl) && clang_isCursorDefinition(c)
            && !clang_Location_isInSystemHeader(clang_getCursorLocation(c)))
        {
            std::vector<std::string> bases;
            collect_bases(c, out, bases);
            out[qualified_name(c)] = std::move(bases);
        }
        return CXChildVisit_Continue;
    });
}
// A guard for the libclang handles. It releases them on every exit path.
struct ClangHandles
{
    CXIndex idx = nullptr;
    CXTranslationUnit tu = nullptr;
    ~ClangHandles()
    {
        if (tu)
            clang_disposeTranslationUnit(tu);
        if (idx)
            clang_disposeIndex(idx);
    }
};


// The handle type of a stub: the template with "$T" replaced by the class name.
std::string handle_type(std::string tpl, const std::string& name)
{
    for (size_t p = 0; (p = tpl.find("$T", p)) != std::string::npos; p += name.size())
        tpl.replace(p, 2, name);
    return tpl;
}

// A query "@fn:KEY" asks how the native function KEY takes its parameters (S25). The probe does
// not hold it. A cursor walk of the imports answers it.
// The query "@global:NAME" asks if the headers declare NAME in the global namespace. The
// lowering of a bare "enumerate" or "range" uses the answer.
const char* const kGlobalQuery = "@global:";
bool is_global_query(const std::string& q)
{
    return q.compare(0, 8, kGlobalQuery) == 0;
}

// The query "@gtype:NAME" asks if the headers declare a type NAME in the global namespace. The
// answer is the file name of the first declaration, or "?" when the file is not known. A script
// type with the name of a C++ type binds to the member functions of the host, so it is an error.
const char* const kGlobalTypeQuery = "@gtype:";
const char* const kGlobalTypeAll = "@gtype-all"; // marks a complete map of the global types
bool is_global_type_query(const std::string& q)
{
    return q.compare(0, 7, kGlobalTypeQuery) == 0;
}

const char* const kFnQuery = "@fn:";
bool is_fn_query(const std::string& q)
{
    return q.compare(0, 4, kFnQuery) == 0;
}

// A query "@fnp:KEY" asks for the parameter type spellings of the native function KEY (task 33,
// phase 3). The answer has the overloads divided by ";". An overload has its parameter types
// divided by a tab. A last field "+" marks a function that takes more arguments.
const char* const kFnParamQuery = "@fnp:";
bool is_fnp_query(const std::string& q)
{
    return q.compare(0, 5, kFnParamQuery) == 0;
}

// A query "@code:T" asks: does the native type T hold a code pointer in a field (S26)? A cursor
// walk answers it with "1" or "0". T is a class name or an alias name, not a template instance.
const char* const kCodeQuery = "@code:";
bool is_code_query(const std::string& q)
{
    return q.compare(0, 6, kCodeQuery) == 0;
}

// A query "@decl:NAME" asks what the headers declare with the qualified name NAME (no arguments):
// nothing, a class, a class template or another template. A cursor walk answers it with a letter
// (see answer_decl_queries). The translator writes a specialization of hot::checked_index for a
// declared name only, and it reports a stub that does not fit the kind of its name.
const char* const kDeclQuery = "@decl:";

bool is_decl_query(const std::string& q)
{
    return q.compare(0, 6, kDeclQuery) == 0;
}

// A query "@head:NAME" asks for the declaration that the qualified name NAME (no arguments) gives
// after the namespace aliases, the using declarations and the typedefs (HOT-157). The answer is
// the kind letter of answer_decl_queries and the qualified name of the class or the class
// template: "ea::string" gives "teastl::basic_string". Empty: the headers do not declare NAME.
const char* const kHeadQuery = "@head:";
bool is_head_query(const std::string& q)
{
    return q.compare(0, 6, kHeadQuery) == 0;
}
// A query "@vhead:T" asks for the head of the C++ type T in the form of a "@head:" answer (HOT-161). T is
// the type query of a "var" local (NativeQueries::vars): a local with no written type can use an entry.
const char* const kVarHeadQuery = "@vhead:";
bool is_vhead_query(const std::string& q)
{
    return q.compare(0, 7, kVarHeadQuery) == 0;
}

// The standard headers that the generated file includes before the imports. The probe of the
// imports includes the same headers first.
const char* const kStdPrelude = "#include <cstddef>\n#include <cstdint>\n#include <cstdio>\n"
                                "#include <new>\n#include <string>\n#include <type_traits>\n#include <typeinfo>\n"
                                "#include <utility>\n";
// The built-in default stubs. They come before the preludes. The runtime checks std::vector and
// std::array without a specialization (deref.h), so the two checked stubs give no trait text.
const char* const kDefaultStubs = "[native, checked] std.vector;\n[native, checked] std.array;\n"
                                  "[native, ptr_args] std.get;\n[native, ptr_args] std.get_if;\n"
                                  "[native, ptr_args] std.holds_alternative;\n[native, ptr_args] std.any_cast;\n";
const Script& default_stubs()
{
    static const Script s = []
    {
        const hotc::LineMap m(kDefaultStubs);
        hotc::Diagnostics d;
        return hotc::parse_script(kDefaultStubs, m, d);
    }();
    return s;
}
// The std headers that hot/runtime.h adds to the generated file. The probe includes them too, so a
// std name that the script does not include ("std.make_shared<C>()") gets a real answer.
const char* const kProbeRuntimeStd = "#include <array>\n#include <functional>\n#include <memory>\n#include <mutex>\n"
                                     "#include <optional>\n#include <stdexcept>\n#include <tuple>\n#include <unordered_map>\n"
                                     "#include <vector>\n";

// The name of the probe section with the facts. libclang reports an error in it for a type
// that it does not know. The translator does not treat such an error as an error of the imports.
const char* const kFactsFile = "hotc_facts";

// The text that asks libclang for the facts of the types. The section follows the imports.
// Each fact is one constexpr variable on its own line. The variable "hotc_f<N>" is on the
// line N of the file "hotc_facts". The traits are in functions with "if constexpr", so a
// type that is not complete gives false and no error inside a standard header.
std::string facts_text(const std::vector<FactReq>& reqs, std::vector<std::pair<size_t, std::string>>& lines,
    const std::vector<std::string>& queries)
{
    // The facts spell the fixed-width types of the script ("int" is int32_t). <memory> does not
    // declare them on each standard library (MinGW libstdc++), so <cstdint> comes first.
    std::string head =
        "#include <cstdint>\n"
        "#include <memory>\n"
        "#include <type_traits>\n"
        "#include <utility>\n"
        // The probe uses C++17 only (detection with void_t), so it parses with the standard of the host.
        "template <class T, class = void> struct hotc_complete_s : std::false_type {};\n"
        "template <class T> struct hotc_complete_s<T, std::void_t<decltype(sizeof(T))>> : std::true_type {};\n"
        "template <class T> constexpr bool hotc_complete() { return hotc_complete_s<T>::value; }\n"
        "template <class T, class = void> struct hotc_has_arrow : std::false_type {};\n"
        "template <class T> struct hotc_has_arrow<T, std::void_t<decltype(std::declval<T&>().operator->())>> : "
        "std::true_type {};\n"
        "template <class T> constexpr bool hotc_copy() { if constexpr (hotc_complete<T>()) return "
        "std::is_copy_constructible_v<T>; else return false; }\n"
        "template <class T> constexpr bool hotc_nothrow_move() { if constexpr (hotc_complete<T>()) return "
        "std::is_nothrow_move_constructible_v<T>; else return false; }\n"
        "template <class T> constexpr bool hotc_polymorphic() { if constexpr (hotc_complete<T>()) return "
        "std::is_polymorphic_v<T>; else return false; }\n"
        // The form of hot::is_handle: a shared pointer has a null test before its operator* and operator->.
        "template <class T, class = void> struct hotc_shared_like_s : std::false_type {};\n"
        "template <class T> struct hotc_shared_like_s<T, std::void_t<typename T::element_type, "
        "decltype(std::declval<const T&>().use_count()), decltype(std::declval<const T&>().operator->())>> "
        ": std::true_type {};\n"
        "template <class T> constexpr bool hotc_shared_like() { if constexpr (hotc_complete<T>()) return "
        "hotc_shared_like_s<T>::value; else return false; }\n"
        "template <class T> constexpr bool hotc_no_default_ctor() { if constexpr (hotc_complete<T>()) return "
        "std::is_class_v<T> && !std::is_abstract_v<T> && !std::is_default_constructible_v<T>; else return false; }\n"
        "template <class T> constexpr bool hotc_final() { if constexpr (hotc_complete<T>()) return std::is_final_v<T>; "
        "else return false; }\n"
        "template <class T> constexpr bool hotc_plain() { if constexpr (hotc_complete<T>()) return "
        "std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>; else return false; }\n"
        "template <class U> std::true_type hotc_esft_f(const std::enable_shared_from_this<U>*);\n"
        "std::false_type hotc_esft_f(...);\n"
        "template <class T> constexpr bool hotc_esft() { if constexpr (hotc_complete<T>()) return "
        "decltype(hotc_esft_f(static_cast<T*>(nullptr)))::value; else return false; }\n"
        "template <class T> constexpr bool hotc_arrow() { if constexpr (std::is_pointer_v<T>) return true; else if "
        "constexpr (hotc_complete<T>()) return hotc_has_arrow<T>::value; else return false; }\n"
        // The type queries (S20b): the return type of a function or of a member function, and
        // the class of an object, of a pointer or of a handle (a type with "element_type").
        "template <class R, class... A> R hotc_ret_f(R (*)(A...));\n"
        "template <class R, class... A> R hotc_ret_f(R (*)(A..., ...));\n"
        "template <class R, class C, class... A> R hotc_ret_f(R (C::*)(A...));\n"
        "template <class R, class C, class... A> R hotc_ret_f(R (C::*)(A...) const);\n"
        "template <class R, class C, class... A> R hotc_ret_f(R (C::*)(A...) &);\n"
        "template <class R, class C, class... A> R hotc_ret_f(R (C::*)(A...) const &);\n"
        "template <class T, class = void> struct hotc_obj_s { using type = T; };\n"
        "template <class T> struct hotc_obj_s<T*, void> { using type = T; };\n"
        "template <class T> struct hotc_obj_s<T, std::void_t<typename T::element_type, "
        "decltype(std::declval<T&>().operator->())>> { using type = typename T::element_type; };\n"
        "template <class T> using hotc_obj = std::remove_cv_t<typename hotc_obj_s<"
        "std::remove_cv_t<std::remove_reference_t<T>>>::type>;\n";
    std::string body;
    lines.clear();
    size_t member_id = 0;
    for (size_t i = 0; i < reqs.size(); ++i)
    {
        // A type text that is not C++ (for example "T?") breaks only the alias in its own struct. A
        // broken top-level declaration hides the cursors of all later lines from clang_getCursor.
        body += "struct hotc_s" + std::to_string(i) + " { using type = " + reqs[i].type + "; };\nusing hotc_t"
            + std::to_string(i) + " = hotc_s" + std::to_string(i) + "::type;\n";
        const std::string t = "hotc_t" + std::to_string(i);
        const char* kinds[] = {"is_class", "copy", "nothrow_move", "polymorphic", "final", "plain", "arrow", "esft", "is_enum", "is_union", "shared_like", "no_default_ctor"};
        for (const char* k : kinds)
        {
            lines.emplace_back(i, k);
            const std::string fn = std::string(k) == "is_class" ? "std::is_class_v<" + t + ">"
                : std::string(k) == "is_enum"        ? "std::is_enum_v<" + t + ">"
                : std::string(k) == "is_union"       ? "std::is_union_v<" + t + ">"
                                                     : std::string("hotc_") + k + "<" + t + ">()";
            body += "constexpr bool hotc_f" + std::to_string(lines.size()) + " = " + fn + ";\n";
        }
        bool const_query = false;
        for (const std::string& m : reqs[i].members)
        {
            if (m.rfind("const:", 0) == 0 || m.rfind("stable:", 0) == 0)
            { // a cursor walk answers it (see const_member)
                const_query = true;
                continue;
            }
            const std::string fn = "hotc_member" + std::to_string(member_id++);
            head += "template <class T, class = void> struct " + fn + "_s : std::false_type {};\n";
            head += "template <class T> struct " + fn + "_s<T, std::void_t<decltype(&T::" + m
                + ")>> : std::true_type {};\n";
            head += "template <class T> constexpr bool " + fn + "() { return " + fn + "_s<T>::value; }\n";
            lines.emplace_back(i, "member:" + m);
            body += "constexpr bool hotc_f" + std::to_string(lines.size()) + " = " + fn + "<" + t + ">();\n";
        }
        if (const_query || !reqs[i].handle_templates.empty()) // a cursor walk reads the alias
            body += "using hotc_c" + std::to_string(i) + " = " + t + ";\n";
    }
    for (size_t i = 0; i < queries.size(); ++i)
    {
        if (is_fn_query(queries[i]) || is_fnp_query(queries[i]) || is_code_query(queries[i])
            || is_decl_query(queries[i]) || is_head_query(queries[i]) || is_global_query(queries[i])
            || is_global_type_query(queries[i]))
            continue; // a cursor walk answers it
        body += "using hotc_q" + std::to_string(i) + " = " + queries[i].substr(is_vhead_query(queries[i]) ? 7 : 0) + ";\n";
    }
    return head + "#line 1 \"" + kFactsFile + "\"\n" + body;
}

// How a parameter takes its argument: 'c' a "const T&" (no change and no store), 'm' a "T&",
// a "T&&" or a "T*" (a change, may store), 's' any other form (a value: may store).
char param_kind(CXType t)
{
    switch (t.kind)
    {
    case CXType_LValueReference: return clang_isConstQualifiedType(clang_getPointeeType(t)) ? 'c' : 'm';
    case CXType_RValueReference: return 'm';
    case CXType_Pointer: return clang_isConstQualifiedType(clang_getPointeeType(t)) ? 's' : 'm';
    default: return 's';
    }
}

// The kinds of the parameters of one function, one letter each. A "+" at the end: the function
// takes more arguments (a C variadic function or a parameter pack).
std::string function_kinds(CXCursor fn)
{
    std::string r;
    bool pack = clang_Cursor_isVariadic(fn) != 0;
    visit(fn, [&](CXCursor c)
    {
        if (clang_getCursorKind(c) == CXCursor_ParmDecl)
        {
            const CXType t = clang_getCursorType(c);
            if (cxs(clang_getTypeSpelling(t)).find("...") != std::string::npos)
                pack = true;
            r += param_kind(t);
        }
        return CXChildVisit_Continue;
    });
    return pack ? r + "+" : r;
}

// The parameter type spellings of one function, divided by a tab. A last field "+": the function
// takes more arguments (a C variadic function or a parameter pack).
std::string function_param_types(CXCursor fn)
{
    std::string r;
    bool pack = clang_Cursor_isVariadic(fn) != 0;
    visit(fn, [&](CXCursor c)
    {
        if (clang_getCursorKind(c) == CXCursor_ParmDecl)
        {
            const std::string t = cxs(clang_getTypeSpelling(clang_getCursorType(c)));
            if (t.find("...") != std::string::npos)
                pack = true;
            r += (r.empty() ? "" : "\t") + t;
        }
        return CXChildVisit_Continue;
    });
    return pack ? r + "\t+" : r;
}

// Adds the functions "name" of the class and, when it has none, of its bases.
void member_functions(CXCursor cls, const std::string& name, std::vector<CXCursor>& out, int depth = 0)
{
    if (clang_Cursor_isNull(cls) || depth > 32)
        return;
    const size_t before = out.size();
    std::vector<CXCursor> bases;
    visit(cls, [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if ((k == CXCursor_CXXMethod || k == CXCursor_FunctionTemplate) && cxs(clang_getCursorSpelling(c)) == name)
        {
            out.push_back(c);
        }
        else if (k == CXCursor_CXXBaseSpecifier)
        {
            CXCursor def = base_definition(c);
            CXCursor pat = implicit_pattern(def);
            bases.push_back(clang_Cursor_isNull(pat) ? def : pat);
        }
        return CXChildVisit_Continue;
    });
    if (out.size() != before)
        return;
    for (CXCursor b : bases)
        member_functions(b, name, out, depth + 1);
}

bool ends_with_scope(const std::string& qn, const std::string& key)
{
    return qn == key
        || (qn.size() > key.size() + 2 && qn.compare(qn.size() - key.size() - 2, 2, "::") == 0
            && qn.compare(qn.size() - key.size(), key.size(), key) == 0);
}

// Answers the queries "@fn:KEY" (S25). KEY is a name like "ns::f" or "Type::M". It matches the
// qualified name at its end. The answer has the kinds of each overload, divided by ";" (see
// function_kinds). An empty answer means: libclang finds no such function.
void answer_function_queries(
    CXCursor root, const std::vector<std::string>& queries, std::map<std::string, std::string>& answers)
{
    std::set<std::string> last; // the last name of each key
    for (const std::string& q : queries)
        if (is_fn_query(q) || is_fnp_query(q))
        {
            const std::string key = q.substr(is_fnp_query(q) ? 5 : 4);
            const size_t p = key.rfind("::");
            last.insert(p == std::string::npos ? key : key.substr(p + 2));
        }
    if (last.empty())
        return;
    ++g_root_walks;
    std::map<std::string, std::vector<CXCursor>> fns; // by qualified name
    std::map<std::string, CXCursor> classes;
    std::function<CXChildVisitResult(CXCursor)> walk = [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if (k == CXCursor_FunctionDecl || k == CXCursor_CXXMethod || k == CXCursor_FunctionTemplate)
        {
            if (last.count(cxs(clang_getCursorSpelling(c))))
                fns[qualified_name(c)].push_back(c);
        }
        else if (k == CXCursor_ClassDecl || k == CXCursor_StructDecl || k == CXCursor_ClassTemplate)
        {
            if (clang_isCursorDefinition(c))
                classes.emplace(qualified_name(c), c);
            visit(c, walk);
        }
        else if (k == CXCursor_Namespace || k == CXCursor_LinkageSpec)
        {
            visit(c, walk);
        }
        return CXChildVisit_Continue;
    };
    visit(root, walk);
    for (const std::string& q : queries)
    {
        const bool types_query = is_fnp_query(q);
        if (!types_query && !is_fn_query(q))
            continue;
        const std::string key = q.substr(types_query ? 5 : 4);
        std::vector<CXCursor> found;
        for (const auto& [qn, v] : fns)
            if (ends_with_scope(qn, key))
                found.insert(found.end(), v.begin(), v.end());
        const size_t p = key.rfind("::");
        if (found.empty() && p != std::string::npos)
        { // a function of a base class
            for (const auto& [qn, cls] : classes)
                if (ends_with_scope(qn, key.substr(0, p)))
                    member_functions(cls, key.substr(p + 2), found);
        }
        std::string r;
        for (CXCursor f : found)
            r += (r.empty() ? "" : ";") + (types_query ? function_param_types(f) : function_kinds(f));
        answers[q] = r;
    }
}

// Answers the queries "@global:NAME". The answer is "1" when a declaration of NAME is in the
// global namespace (also in an "extern "C"" block). A name in another namespace does not count.
void answer_global_queries(
    CXCursor root, const std::vector<std::string>& queries, std::map<std::string, std::string>& answers)
{
    if (std::none_of(queries.begin(), queries.end(), is_global_query))
        return;
    ++g_root_walks;
    std::set<std::string> declared;
    std::function<CXChildVisitResult(CXCursor)> walk = [&](CXCursor c)
    {
        switch (clang_getCursorKind(c))
        {
        case CXCursor_LinkageSpec: visit(c, walk); break;
        case CXCursor_FunctionDecl:
        case CXCursor_FunctionTemplate:
        case CXCursor_VarDecl:
        case CXCursor_ClassDecl:
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl:
        case CXCursor_ClassTemplate:
        case CXCursor_EnumDecl:
        case CXCursor_TypedefDecl:
        case CXCursor_TypeAliasDecl:
        case CXCursor_TypeAliasTemplateDecl:
        case CXCursor_Namespace:
        case CXCursor_UsingDeclaration: declared.insert(cxs(clang_getCursorSpelling(c))); break;
        default: break;
        }
        return CXChildVisit_Continue;
    };
    visit(root, walk);
    for (const std::string& q : queries)
        if (is_global_query(q))
            answers[q] = declared.count(q.substr(8)) ? "1" : "";
}

// Adds one declaration to the map of the global types. "declared" keeps the first declaration of
// each name. The value is the file name of the declaration, or "?" when it has none.
void add_global_type(CXCursor c, std::map<std::string, std::string>& declared)
{
    switch (clang_getCursorKind(c))
    {
    case CXCursor_ClassDecl:
    case CXCursor_StructDecl:
    case CXCursor_UnionDecl:
    case CXCursor_ClassTemplate:
    case CXCursor_EnumDecl:
    case CXCursor_TypedefDecl:
    case CXCursor_TypeAliasDecl:
    {
        const std::string name = cxs(clang_getCursorSpelling(c));
        if (name.empty() || declared.count(name))
            break;
        CXFile file = nullptr;
        clang_getFileLocation(clang_getCursorLocation(c), &file, nullptr, nullptr, nullptr);
        std::string path = file ? cxs(clang_getFileName(file)) : std::string();
        const size_t slash = path.find_last_of("/\\");
        if (slash != std::string::npos)
            path.erase(0, slash + 1);
        declared[name] = path.empty() ? "?" : path;
        break;
    }
    default: break;
    }
}

// Collects all types of the global namespace (also in an "extern "C"" block). The key is the
// name. The value is the file name of the first declaration (see add_global_type).
std::map<std::string, std::string> collect_global_types(CXCursor root)
{
    ++g_root_walks;
    std::map<std::string, std::string> declared;
    std::function<CXChildVisitResult(CXCursor)> walk = [&](CXCursor c)
    {
        if (clang_getCursorKind(c) == CXCursor_LinkageSpec)
            visit(c, walk);
        else
            add_global_type(c, declared);
        return CXChildVisit_Continue;
    };
    visit(root, walk);
    return declared;
}

// Answers the queries "@gtype:NAME". The answer is the file name of the first declaration of a
// type NAME in the global namespace, or empty when there is none.
// Each global type also gets an entry "@gtype:NAME" in "answers". The entry kGlobalTypeAll marks
// that the entries are complete: an absent name then means "not found".
void answer_global_type_queries(
    CXCursor root, const std::vector<std::string>& queries, std::map<std::string, std::string>& answers)
{
    bool wanted = false;
    for (const std::string& q : queries)
        wanted = wanted || is_global_type_query(q);
    if (!wanted)
        return;
    for (auto& [name, file] : collect_global_types(root))
        answers[kGlobalTypeQuery + name] = std::move(file);
    answers[kGlobalTypeAll] = "1";
}

bool type_holds_code(CXType t, int depth);
bool class_holds_code(CXCursor cls, int depth);

// True when the class may be trivially copyable. This is a filter only: a class with a virtual
// function, a declared destructor or a declared copy or move operation is not trivially copyable.
bool maybe_trivially_copyable(CXCursor cls, int depth = 0)
{
    if (clang_Cursor_isNull(cls) || depth > 16)
        return true;
    bool ok = true;
    visit(cls, [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if (k == CXCursor_CXXMethod || k == CXCursor_Destructor || k == CXCursor_Constructor)
        {
            if (clang_CXXMethod_isVirtual(c))
                ok = false;
            const bool copy_op = k == CXCursor_Destructor
                || (k == CXCursor_Constructor
                    && (clang_CXXConstructor_isCopyConstructor(c) || clang_CXXConstructor_isMoveConstructor(c)))
                || (k == CXCursor_CXXMethod && cxs(clang_getCursorSpelling(c)) == "operator=");
            if (copy_op && !clang_CXXMethod_isDefaulted(c))
                ok = false;
        }
        else if (k == CXCursor_CXXBaseSpecifier)
        {
            if (!maybe_trivially_copyable(base_definition(c), depth + 1))
                ok = false;
        }
        return ok ? CXChildVisit_Continue : CXChildVisit_Break;
    });
    return ok;
}

// Answers the queries "@code:T" (S26). The name T matches the qualified name of a class at its
// end, or the name of a typedef or an alias. The answer is "1" when the type can hold a code
void collect_code_decls(CXCursor root, const std::set<std::string>* last, std::map<std::string, std::vector<CXCursor>>& decls)
{
    ++g_root_walks;
    std::function<CXChildVisitResult(CXCursor)> walk = [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if (k == CXCursor_ClassDecl || k == CXCursor_StructDecl)
        {
            if (clang_isCursorDefinition(c) && (!last || last->count(cxs(clang_getCursorSpelling(c)))))
                decls[qualified_name(c)].push_back(c);
            visit(c, walk);
        }
        else if (k == CXCursor_TypedefDecl || k == CXCursor_TypeAliasDecl)
        {
            if (!last || last->count(cxs(clang_getCursorSpelling(c))))
                decls[qualified_name(c)].push_back(c);
        }
        else if (k == CXCursor_Namespace || k == CXCursor_LinkageSpec)
        {
            visit(c, walk);
        }
        return CXChildVisit_Continue;
    };
    visit(root, walk);
}

// Fills "out" from the index. False when a declaration is not found again: then a walk answers.
bool code_decls_from_index(CXTranslationUnit tu, const ProbeIndex& index, const std::set<std::string>& last,
    std::map<std::string, std::vector<CXCursor>>& out)
{
    for (const std::string& n : last)
    {
        const auto it = index.code.find(n);
        if (it == index.code.end())
            continue;
        for (const ProbeIndex::Decl& d : it->second)
        {
            const CXFile f = clang_getFile(tu, d.file.c_str());
            const CXCursor c = f ? clang_getCursor(tu, clang_getLocationForOffset(tu, f, d.offset)) : clang_getNullCursor();
            if (clang_Cursor_isNull(c) || cxs(clang_getCursorSpelling(c)) != n || qualified_name(c) != d.qname)
                return false;
            out[d.qname].push_back(c);
        }
    }
    return true;
}

// Fills the index of a full parse (see ProbeIndex).
void fill_code_index(CXCursor root, ProbeIndex& index)
{
    std::map<std::string, std::vector<CXCursor>> decls;
    collect_code_decls(root, nullptr, decls);
    for (const auto& [qn, v] : decls)
        for (CXCursor c : v)
        {
            CXFile f = nullptr;
            unsigned offset = 0;
            clang_getFileLocation(clang_getCursorLocation(c), &f, nullptr, nullptr, &offset);
            const std::string name = cxs(clang_getCursorSpelling(c));
            index.code[name].push_back({qn, f ? cxs(clang_getFileName(f)) : std::string(), offset});
        }
}

void answer_code_queries(CXTranslationUnit tu, CXCursor root, const std::vector<std::string>& queries,
    std::map<std::string, std::string>& answers, const ProbeIndex* index)
{
    std::set<std::string> last; // the last name of each type
    for (const std::string& q : queries)
        if (is_code_query(q))
        {
            const std::string key = q.substr(6);
            const size_t p = key.rfind("::");
            last.insert(p == std::string::npos ? key : key.substr(p + 2));
        }
    if (last.empty())
        return;
    std::map<std::string, std::vector<CXCursor>> decls; // by qualified name
    if (!index || !code_decls_from_index(tu, *index, last, decls))
    {
        decls.clear();
        collect_code_decls(root, &last, decls);
    }
    for (const std::string& q : queries)
    {
        if (!is_code_query(q))
            continue;
        const std::string key = q.substr(6);
        bool holds = false;
        for (const auto& [qn, v] : decls)
        {
            if (!ends_with_scope(qn, key))
                continue;
            for (CXCursor d : v)
            {
                const CXCursorKind k = clang_getCursorKind(d);
                if (k == CXCursor_TypedefDecl || k == CXCursor_TypeAliasDecl)
                {
                    holds = holds || type_holds_code(clang_getTypedefDeclUnderlyingType(d), 0);
                }
                else
                {
                    holds = holds || (class_holds_code(d, 0) && maybe_trivially_copyable(d));
                }
            }
        }
        answers[q] = holds ? "1" : "0";
    }
}

// Answers the queries "@decl:NAME". NAME is a qualified name. A namespace that is inline
// ("__1", "__cxx11") is not part of the name. Another namespace ("std::__detail") stays. The
// answer is one letter:
//   "0": the headers do not declare NAME.
//   "1": a class, an enum, a typedef or an alias that is not a template.
//   "t": a class template with type parameters only (a pack too).
//   "o": another template: an alias template, or a template with a non-type parameter or a
//        template template parameter.
//   "f": a function template (also a member function template), when no type has the name.
// A template wins over a class of the same name (an explicit specialization).
std::map<std::string, char> collect_declared(CXCursor root)
{
    ++g_root_walks;
    std::map<std::string, char> declared;
    auto note = [&](const std::string& name, char kind)
    {
        char& k = declared[name];
        if (k == 0 || k == 'f' || (k == '1' && kind != '1' && kind != 'f') || (k == 't' && kind == 'o'))
            k = kind;
    };
    std::function<CXChildVisitResult(CXCursor)> walk = [&](CXCursor c)
    {
        const CXCursorKind ck = clang_getCursorKind(c);
        switch (ck)
        {
        case CXCursor_Namespace:
        case CXCursor_LinkageSpec: visit(c, walk); break;
        case CXCursor_ClassDecl:
        case CXCursor_StructDecl:
        case CXCursor_ClassTemplate:
        case CXCursor_TypeAliasTemplateDecl:
        case CXCursor_TypedefDecl:
        case CXCursor_EnumDecl:
        case CXCursor_TypeAliasDecl:
        case CXCursor_FunctionTemplate:
        {
            std::string qn;
            for (CXCursor p = clang_getCursorSemanticParent(c);
                !clang_Cursor_isNull(p) && !clang_isTranslationUnit(clang_getCursorKind(p));
                p = clang_getCursorSemanticParent(p))
            {
                const std::string n = cxs(clang_getCursorSpelling(p));
                if (!n.empty() && !(clang_getCursorKind(p) == CXCursor_Namespace && clang_Cursor_isInlineNamespace(p)))
                    qn = n + "::" + qn;
            }
            char kind = '1';
            if (ck == CXCursor_FunctionTemplate)
                kind = 'f';
            else if (ck == CXCursor_TypeAliasTemplateDecl)
                kind = 'o';
            else if (ck == CXCursor_ClassTemplate)
            {
                kind = 't';
                visit(c, [&](CXCursor child)
                {
                    const CXCursorKind pk = clang_getCursorKind(child);
                    if (pk == CXCursor_NonTypeTemplateParameter || pk == CXCursor_TemplateTemplateParameter)
                        kind = 'o';
                    return CXChildVisit_Continue;
                });
            }
            note(qn + cxs(clang_getCursorSpelling(c)), kind);
            if (ck == CXCursor_ClassDecl || ck == CXCursor_StructDecl || ck == CXCursor_ClassTemplate)
                visit(c, walk);
            break;
        }
        default: break;
        }
        return CXChildVisit_Continue;
    };
    visit(root, walk);
    return declared;
}

// The qualified name of a declaration. An inline namespace is not part of it.
std::string qualified_decl_name(CXCursor c)
{
    std::string qn = cxs(clang_getCursorSpelling(c));
    for (CXCursor p = clang_getCursorSemanticParent(c);
        !clang_Cursor_isNull(p) && !clang_isTranslationUnit(clang_getCursorKind(p)); p = clang_getCursorSemanticParent(p))
        if (!(clang_getCursorKind(p) == CXCursor_Namespace && clang_Cursor_isInlineNamespace(p)))
            qn = cxs(clang_getCursorSpelling(p)) + "::" + qn;
    return qn;
}

// The answer of a "@head:" query for its declaration (see kHeadQuery): a typedef gives the class
// (template) of its canonical type. Empty: not a type.
std::string head_decl_answer(CXCursor d)
{
    CXCursorKind k = clang_getCursorKind(d);
    if (k == CXCursor_TypedefDecl || k == CXCursor_TypeAliasDecl)
    {
        // A reference (the return type of a getter, "@vhead:") has the head of the referenced type.
        d = clang_getTypeDeclaration(clang_getNonReferenceType(clang_getCanonicalType(clang_getTypedefDeclUnderlyingType(d))));
        if (clang_Cursor_isNull(d) || clang_getCursorKind(d) == CXCursor_NoDeclFound)
            return {};
        if (CXCursor t = clang_getSpecializedCursorTemplate(d); !clang_Cursor_isNull(t))
            d = t;
        k = clang_getCursorKind(d);
    }
    if (k == CXCursor_ClassTemplatePartialSpecialization)
    {
        d = clang_getSpecializedCursorTemplate(d);
        k = clang_getCursorKind(d);
    }
    char kind = '1';
    if (k == CXCursor_TypeAliasTemplateDecl)
        kind = 'o';
    else if (k == CXCursor_ClassTemplate)
    {
        kind = 't';
        visit(d, [&](CXCursor child)
        {
            const CXCursorKind pk = clang_getCursorKind(child);
            if (pk == CXCursor_NonTypeTemplateParameter || pk == CXCursor_TemplateTemplateParameter)
                kind = 'o';
            return CXChildVisit_Continue;
        });
    }
    else if (k != CXCursor_ClassDecl && k != CXCursor_StructDecl && k != CXCursor_EnumDecl)
        return {};
    return std::string(1, kind) + qualified_decl_name(d);
}

// The answers of the "@head:" queries for the parts of their names, in one walk of the scopes. The
// answer of a name is the first match in the walk order with an answer. An alias of a namespace or a
// using declaration names another scope: its name is a query of the next walk. A using directive
// gives the rest of each name in its namespace: a query of the next walk too, but only for a name
// with no other match. "depth" stops a loop of aliases.
std::vector<std::string> head_answers(CXCursor root, const std::vector<std::vector<std::string>>& names, int depth = 0)
{
    std::vector<std::string> out(names.size());
    if (depth > 8)
        return out;
    // The matches of each name in the walk order: an answer, or (alias) the name in another scope.
    struct Match
    {
        std::string answer;
        std::vector<std::string> next;
        bool alias = false;
        bool directive = false; // "using namespace": only when the name has no other match
    };
    std::vector<std::vector<Match>> matches(names.size());
    std::vector<size_t> all;
    for (size_t q = 0; q < names.size(); ++q)
        if (!names[q].empty())
            all.push_back(q);
    // Walks the scopes of "parent" for part i of the names "active". An inline namespace is a part of the
    // outer scope.
    // The parts of the qualified name of the scope that an alias, a using declaration or a using directive names.
    auto target_of = [](CXCursor c, CXCursorKind k)
    {
        std::vector<std::string> target;
        CXCursor to = clang_getCursorReferenced(c);
        if (k == CXCursor_NamespaceAlias || k == CXCursor_UsingDirective)
            visit(c, [&](CXCursor r)
            {
                if (clang_getCursorKind(r) == CXCursor_NamespaceRef)
                    to = clang_getCursorReferenced(r);
                return CXChildVisit_Continue;
            });
        if (!clang_Cursor_isNull(to) && !clang_equalCursors(to, c))
        {
            const std::string qn = qualified_decl_name(to);
            for (size_t b = 0, e; b <= qn.size(); b = e + 2)
            {
                e = std::min(qn.find("::", b), qn.size());
                target.push_back(qn.substr(b, e - b));
            }
        }
        return target;
    };
    std::function<void(CXCursor, size_t, const std::vector<size_t>&)> walk =
        [&](CXCursor parent, size_t i, const std::vector<size_t>& active)
    {
        visit(parent, [&](CXCursor c)
        {
            const CXCursorKind k = clang_getCursorKind(c);
            if (k == CXCursor_Namespace && clang_Cursor_isInlineNamespace(c))
                walk(c, i, active);
            // The names of a later depth are fully qualified: the directives of the file scope do not apply.
            // Without this rule each depth multiplies the names by the directives.
            if (k == CXCursor_UsingDirective)
            {
                const std::vector<std::string> target = depth > 0 && i == 0 ? std::vector<std::string>() : target_of(c, k);
                if (!target.empty())
                    for (size_t q : active)
                    {
                        Match m{{}, target, true, true};
                        m.next.insert(m.next.end(), names[q].begin() + static_cast<std::ptrdiff_t>(i), names[q].end());
                        if (std::none_of(matches[q].begin(), matches[q].end(), [&](const Match& o) { return o.next == m.next; }))
                            matches[q].push_back(std::move(m));
                    }
                return CXChildVisit_Continue;
            }
            const std::string spelling = cxs(clang_getCursorSpelling(c));
            std::vector<size_t> deeper;
            std::optional<std::vector<std::string>> target; // the scope of an alias, read once
            for (size_t q : active)
            {
                if (spelling != names[q][i])
                    continue;
                const bool last = i + 1 == names[q].size();
                if (k == CXCursor_NamespaceAlias || k == CXCursor_UsingDeclaration)
                {
                    if (!target)
                        target = target_of(c, k);
                    if (target->empty())
                        continue;
                    Match m{{}, *target, true};
                    m.next.insert(m.next.end(), names[q].begin() + static_cast<std::ptrdiff_t>(i) + 1, names[q].end());
                    matches[q].push_back(std::move(m));
                }
                else if (k == CXCursor_Namespace || (!last && (k == CXCursor_ClassDecl || k == CXCursor_StructDecl
                                                               || k == CXCursor_ClassTemplate)))
                {
                    if (!last)
                        deeper.push_back(q);
                }
                else if (last)
                {
                    if (std::string a = head_decl_answer(c); !a.empty())
                        matches[q].push_back({std::move(a), {}, false});
                }
            }
            if (!deeper.empty())
                walk(c, i + 1, deeper);
            return CXChildVisit_Continue;
        });
    };
    walk(root, 0, all);
    for (std::vector<Match>& ms : matches) // a declaration in the scope hides the names of a using directive
        if (std::any_of(ms.begin(), ms.end(), [](const Match& m) { return !m.directive; }))
            ms.erase(std::remove_if(ms.begin(), ms.end(), [](const Match& m) { return m.directive; }), ms.end());
    // The alias names before the first answer of each name go to one walk of the next depth.
    std::vector<std::vector<std::string>> next;
    for (const std::vector<Match>& ms : matches)
        for (const Match& m : ms)
        {
            if (!m.alias)
                break;
            next.push_back(m.next);
        }
    const std::vector<std::string> next_out = next.empty() ? std::vector<std::string>() : head_answers(root, next, depth + 1);
    size_t at = 0;
    for (size_t q = 0; q < names.size(); ++q)
        for (const Match& m : matches[q])
        {
            if (!m.alias)
            {
                if (out[q].empty())
                    out[q] = m.answer;
                break;
            }
            if (out[q].empty())
                out[q] = next_out[at];
            ++at;
        }
    return out;
}

void answer_head_queries(CXCursor root, const std::vector<std::string>& queries, std::map<std::string, std::string>& answers)
{
    std::vector<std::string> asked;
    std::vector<std::vector<std::string>> names;
    for (const std::string& q : queries)
        if (is_head_query(q))
        {
            std::vector<std::string> parts;
            for (size_t b = 6, e; b <= q.size(); b = e + 2)
            {
                e = std::min(q.find("::", b), q.size());
                parts.push_back(q.substr(b, e - b));
            }
            asked.push_back(q);
            names.push_back(std::move(parts));
        }
    if (names.empty())
        return;
    const std::vector<std::string> out = head_answers(root, names);
    for (size_t i = 0; i < asked.size(); ++i)
        answers[asked[i]] = out[i];
}

void answer_decl_queries(CXCursor root, const std::vector<std::string>& queries,
    std::map<std::string, std::string>& answers, const ProbeIndex* index)
{
    if (std::none_of(queries.begin(), queries.end(), is_decl_query))
        return;
    std::map<std::string, char> walked;
    const std::map<std::string, char>& declared = index ? index->declared : (walked = collect_declared(root));
    for (const std::string& q : queries)
        if (is_decl_query(q))
        {
            auto it = declared.find(q.substr(6));
            answers[q] = it == declared.end() ? std::string("0") : std::string(1, it->second);
        }
}

// The type of a query alias as "auto" deduces it: no reference and no top-level const.
// Empty: libclang does not know the type.
std::string alias_type(CXCursor alias)
{
    if (clang_isInvalidDeclaration(alias))
        return {};
    CXType t = clang_getCanonicalType(clang_getTypedefDeclUnderlyingType(alias));
    if (t.kind == CXType_Invalid)
        return {};
    t = clang_getUnqualifiedType(clang_getNonReferenceType(t));
    return tidy(cxs(clang_getTypeSpelling(t)));
}

// 1: each member function "name" of the class is const or static (or, with "stable", has a stable body). 0: one is not. -1: the class
// has none. A class without one asks its bases. A name in the class hides the bases.
int const_member(CXCursor cls, const std::string& name, int depth = 0, bool stable = false)
{
    if (clang_Cursor_isNull(cls) || depth > 32)
        return -1;
    bool found = false, non_const = false;
    std::vector<CXCursor> bases;
    visit(cls, [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if ((k == CXCursor_CXXMethod || k == CXCursor_FunctionTemplate) && cxs(clang_getCursorSpelling(c)) == name)
        {
            found = true;
            // "stable" asks the inline body instead of the constness
            if (stable ? !hotc::is_stable_getter(c) : !clang_CXXMethod_isConst(c) && !clang_CXXMethod_isStatic(c))
                non_const = true;
        }
        else if (k == CXCursor_CXXBaseSpecifier)
        {
            {
                CXCursor def = base_definition(c);
                CXCursor pat = implicit_pattern(def);
                bases.push_back(clang_Cursor_isNull(pat) ? def : pat);
            }
        }
        return CXChildVisit_Continue;
    });
    if (found)
        return non_const ? 0 : 1;
    int r = -1;
    for (CXCursor b : bases)
    {
        const int v = const_member(b, name, depth + 1, stable);
        if (v == 0)
            return 0;
        if (v == 1)
            r = 1;
    }
    return r;
}

// 1: each member function "name" that is not const has a const twin with the same parameters, as
// "begin()", "find(const K&)" and "data()" of a container. 0: one has no twin. -1: the class has none. A
// class without one asks its bases. A name in the class hides the bases.
int const_twin(CXCursor cls, const std::string& name, int depth = 0)
{
    if (clang_Cursor_isNull(cls) || depth > 32)
        return -1;
    std::set<std::string> consts;
    std::vector<std::string> writers;
    std::vector<CXCursor> bases;
    visit(cls, [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if ((k == CXCursor_CXXMethod || k == CXCursor_FunctionTemplate) && cxs(clang_getCursorSpelling(c)) == name)
        {
            // the display name has the parameter types and no "const" of the method
            const std::string sig = cxs(clang_getCursorDisplayName(c));
            if (clang_CXXMethod_isConst(c) || clang_CXXMethod_isStatic(c))
                consts.insert(sig);
            else
                writers.push_back(sig);
        }
        else if (k == CXCursor_CXXBaseSpecifier)
        {
            CXCursor def = base_definition(c);
            CXCursor pat = implicit_pattern(def);
            bases.push_back(clang_Cursor_isNull(pat) ? def : pat);
        }
        return CXChildVisit_Continue;
    });
    if (!consts.empty() || !writers.empty())
    {
        for (const std::string& w : writers)
            if (!consts.count(w))
                return 0;
        return 1;
    }
    int r = -1;
    for (CXCursor b : bases)
    {
        const int v = const_twin(b, name, depth + 1);
        if (v == 0)
            return 0;
        if (v == 1)
            r = 1;
    }
    return r;
}

// True when a value of the type can hold a code pointer (S26): a function pointer, a member
// function pointer, or an array of them. A class type holds code when one of its fields or
// bases does. A pointer to data, a data member pointer and a scalar do not.
bool class_holds_code(CXCursor cls, int depth);

bool type_holds_code(CXType t, int depth)
{
    if (depth > 16)
        return false;
    t = clang_getCanonicalType(t);
    while (t.kind == CXType_ConstantArray || t.kind == CXType_IncompleteArray || t.kind == CXType_VariableArray)
        t = clang_getCanonicalType(clang_getArrayElementType(t));
    if (t.kind == CXType_Pointer || t.kind == CXType_MemberPointer)
    {
        const CXTypeKind pk = clang_getCanonicalType(clang_getPointeeType(t)).kind;
        return pk == CXType_FunctionProto || pk == CXType_FunctionNoProto;
    }
    if (t.kind != CXType_Record)
        return false;
    return class_holds_code(clang_getCursorDefinition(clang_getTypeDeclaration(t)), depth + 1);
}

bool class_holds_code(CXCursor cls, int depth)
{
    if (clang_Cursor_isNull(cls) || depth > 16)
        return false;
    CXCursor pat = implicit_pattern(cls); // libclang does not visit the members of an implicit instance
    bool found = false;
    visit(clang_Cursor_isNull(pat) ? cls : pat, [&](CXCursor c)
    {
        const CXCursorKind k = clang_getCursorKind(c);
        if (k == CXCursor_FieldDecl)
        {
            if (type_holds_code(clang_getCursorType(c), depth))
                found = true;
        }
        else if (k == CXCursor_CXXBaseSpecifier)
        {
            if (class_holds_code(base_definition(c), depth + 1))
                found = true;
        }
        return found ? CXChildVisit_Break : CXChildVisit_Continue;
    });
    return found;
}

// Reads the value of "hotc_f<N>" from the translation unit. Gives -1 when libclang cannot
// evaluate it (the type is not known).
int eval_bool(CXCursor var)
{
    CXEvalResult r = clang_Cursor_Evaluate(var);
    int v = -1;
    if (r && clang_EvalResult_getKind(r) == CXEval_Int)
        v = clang_EvalResult_getAsInt(r) != 0 ? 1 : 0;
    if (r)
        clang_EvalResult_dispose(r);
    return v;
}

// The main file of the probe. libclang builds a preamble only when the main file exists on the
// disk (it reads the status of the file). The text comes from the unsaved file, so the file stays
// empty. The mode "a" does not truncate a file that is there. No file: no preamble, plain parses.
const std::string& probe_main_path()
{
    static const std::string path = []
    {
        std::error_code ec;
        const std::filesystem::path p = std::filesystem::temp_directory_path(ec) / "hotc_probe.cpp";
        if (ec)
            return std::string("hotc_probe.cpp");
        if (std::FILE* f = std::fopen(p.string().c_str(), "a"))
            std::fclose(f);
        return std::filesystem::is_regular_file(p, ec) ? p.string() : std::string("hotc_probe.cpp");
    }();
    return path;
}

// Parses the imports with libclang. Reads the base classes in "names" that it finds.
// Gives the stamps of all files that the parse included.
// The answer of "const:" or "stable:" for the class of the alias "hotc_cN". A specialization that
// the probe does not instantiate has the members of its template.
int member_fact(CXCursor alias, const std::string& name, bool stable, CXCursor* def_out)
{
    CXCursor decl = clang_getNullCursor();
    if (!clang_Cursor_isNull(alias) && !clang_isInvalidDeclaration(alias))
        decl = clang_getTypeDeclaration(clang_getCanonicalType(clang_getTypedefDeclUnderlyingType(alias)));
    CXCursor def = clang_getCursorDefinition(decl);
    int v = const_member(def, name, 0, stable);
    if (const CXCursor tpl = template_definition(decl); v == -1 && !clang_Cursor_isNull(tpl))
    {
        def = tpl;
        v = const_member(def, name, 0, stable);
    }
    if (def_out)
        *def_out = def;
    return v;
}

// The "stable" facts of "reqs" from a parse of the probe with the function bodies. It holds no lock of
// the session. A failed parse gives no fact.
std::vector<hotc::BodyFact> body_facts(const std::string& full_probe, const std::vector<std::string>& args,
    const VirtualFiles& virtual_files, const std::vector<FactReq>& reqs)
{
    std::vector<hotc::BodyFact> out;
    const std::string& main_path = probe_main_path();
    std::vector<const char*> cargs;
    for (const auto& a : args)
        cargs.push_back(a.c_str());
    std::vector<CXUnsavedFile> unsaved;
    unsaved.push_back({main_path.c_str(), full_probe.c_str(), static_cast<unsigned long>(full_probe.size())});
    std::deque<std::string> unsaved_names;
    for (const auto& [vpath, vtext] : virtual_files)
        for (std::string& name : hotc::clang_spellings(vpath))
        {
            unsaved_names.push_back(std::move(name));
            unsaved.push_back({unsaved_names.back().c_str(), vtext.c_str(), static_cast<unsigned long>(vtext.size())});
        }
    CXIndex bidx = clang_createIndex(0, 0);
    CXTranslationUnit btu = nullptr;
    if (clang_parseTranslationUnit2(bidx, main_path.c_str(), cargs.data(), static_cast<int>(cargs.size()),
            unsaved.data(), static_cast<unsigned>(unsaved.size()), CXTranslationUnit_None, &btu)
            == CXError_Success
        && btu)
    {
        const CXFile bfile = clang_getFile(btu, main_path.c_str());
        for (size_t i = 0; i < reqs.size(); ++i)
        {
            // The alias of this unit, not of the first unit.
            const std::string head = "using hotc_c" + std::to_string(i) + " = ";
            const size_t at = full_probe.find(head);
            CXCursor alias = clang_getNullCursor();
            if (at != std::string::npos && bfile)
                alias = clang_getCursor(btu, clang_getLocationForOffset(btu, bfile, static_cast<unsigned>(at + 6)));
            if (clang_getCursorKind(alias) != CXCursor_TypeAliasDecl)
                alias = clang_getNullCursor();
            for (const std::string& m : reqs[i].members)
                if (m.rfind("stable:", 0) == 0)
                    out.push_back({reqs[i].type, m, member_fact(alias, m.substr(7), true, nullptr) == 1});
        }
        clang_disposeTranslationUnit(btu);
    }
    clang_disposeIndex(bidx);
    return out;
}

// The PCH of the fixed probe head (hotc --make-pch, --pch). The file "<pch>.txt" holds the libclang
// version, the arguments, the head and the headers of the PCH. A use needs the same first three.
namespace
{
std::string pch_stamp(const std::vector<std::string>& args)
{
    std::string s = "hotc-pch 2\n" + cxs(clang_getClangVersion()) + "\n";
    for (const std::string& a : args)
        s += "arg " + a + "\n";
    return s + "head\n";
}
} // namespace

std::string unique_temp_name(const std::string& path)
{
    static std::atomic<uint64_t> counter{0};
    static const uint64_t process = std::random_device{}() * 0x100000001ull ^ static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    char tag[48];
    std::snprintf(tag, sizeof tag, ".part.%016llx.%llu", static_cast<unsigned long long>(process),
        static_cast<unsigned long long>(counter++));
    return path + tag;
}

void make_pch(const std::string& out, const std::vector<std::string>& args, const std::string& head)
{
    hotc::register_llvm_targets();
    const std::string& main_path = probe_main_path();
    std::vector<const char*> cargs;
    for (const auto& a : args)
        cargs.push_back(a.c_str());
    CXUnsavedFile unsaved{main_path.c_str(), head.c_str(), static_cast<unsigned long>(head.size())};
    CXIndex idx = clang_createIndex(0, 0);
    CXTranslationUnit tu = nullptr;
    // "Incomplete" makes a unit that a later parse can load with "-include-pch" (as c-index-test -write-pch).
    // A new name for each call, then a rename: a parallel parse never reads a PCH that is half written.
    const std::string part = unique_temp_name(out);
    // Taken before the parse: a header that changes after this time gets no stamp.
    const int64_t start = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::filesystem::file_time_type::clock::now().time_since_epoch())
                              .count();
    bool ok = clang_parseTranslationUnit2(idx, main_path.c_str(), cargs.data(), static_cast<int>(cargs.size()),
                  &unsaved, 1, CXTranslationUnit_Incomplete, &tu)
            == CXError_Success
        && tu;
    for (unsigned i = 0, n = ok ? clang_getNumDiagnostics(tu) : 0; i < n && ok; ++i)
    { // a PCH with an error is of no use: libclang does not load it
        CXDiagnostic d = clang_getDiagnostic(tu, i);
        ok = clang_getDiagnosticSeverity(d) < CXDiagnostic_Error;
        clang_disposeDiagnostic(d);
    }
    ok = ok && clang_saveTranslationUnit(tu, part.c_str(), CXSaveTranslationUnit_None) == CXSaveError_None;
    std::vector<CXFile> found;
    if (ok)
        clang_getInclusions(
            tu, [](CXFile f, CXSourceLocation*, unsigned, CXClientData d) { static_cast<std::vector<CXFile>*>(d)->push_back(f); },
            &found);
    // The "system" lines save the slow system check of each PCH header in each use (parse_bases).
    std::string text = pch_stamp(args) + head + "end\n", system;
    for (const CXFile f : found)
        if (const std::string p = cxs(clang_getFileName(f)); p != main_path) // the probe exists only in memory
        {
            text += "file " + p + "\n";
            // probe_pch compares for equality, as libclang does. A missing stamp is "not fresh".
            // The ctime sees a tool that replaces a header and keeps the size and the mtime.
            const hotc::FileTimes t = hotc::file_times(p);
            if (t.exists && !hotc::disk_changed_since(p, start))
                text += "stamp " + std::to_string(t.mtime_ns) + " " + std::to_string(t.size) + " "
                    + std::to_string(t.ctime_ns) + "\n";
            if (clang_Location_isInSystemHeader(clang_getLocation(tu, f, 1, 1)))
                system += "system " + p + "\n";
        }
    text += system;
    // The stamp of the PCH of this list (a rename keeps it): an old PCH beside a new list is not fresh.
    if (ok)
    {
        std::error_code e1, e2;
        const auto time = std::filesystem::last_write_time(part, e1);
        const auto size = std::filesystem::file_size(part, e2);
        if (!e1 && !e2)
            text += "pch " + std::to_string(static_cast<long long>(time.time_since_epoch().count())) + " " + std::to_string(size) + "\n";
    }
    if (tu)
        clang_disposeTranslationUnit(tu);
    clang_disposeIndex(idx);
    std::error_code ec;
    if (ok)
    {
        std::ofstream list(part + ".txt", std::ios::binary);
        list << text;
        list.close(); // the close writes the buffer: a full disk fails here
        ok = !list.fail();
    }
    // Another maker can win the race. Both have the same key, so its files are as good as these.
    const auto put = [&](const std::string& from, const std::string& to)
    {
        std::filesystem::rename(from, to, ec);
        return !ec || std::filesystem::file_size(to, ec) > 0;
    };
    ok = ok && put(part + ".txt", out + ".txt") && put(part, out);
    std::filesystem::remove(part, ec);
    std::filesystem::remove(part + ".txt", ec);
    if (!ok)
        fail(0, "libclang cannot make the PCH " + out);
}

bool use_pch(const std::string& pch, const std::vector<std::string>& args, const std::string& probe,
    const std::string& script_dir, PchUse& use)
{
    std::vector<std::string>& files = use.files;
    std::ifstream in(pch + ".txt", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string stamp = pch_stamp(args);
    const size_t end = text.find("\nend\n", stamp.size() - 1);
    if (text.compare(0, stamp.size(), stamp) != 0 || end == std::string::npos)
        return false;
    // The PCH head must start the probe: then the probe includes the same headers in the same order.
    const size_t head_size = end + 1 - stamp.size();
    if (probe.compare(0, head_size, text, stamp.size(), head_size) != 0)
        return false;
    files.clear();
    use.system.clear();
    std::istringstream lines(text.substr(end + 5));
    for (std::string line; std::getline(lines, line);)
        if (line.rfind("file ", 0) == 0)
            files.push_back(line.substr(5));
        else if (line.rfind("system ", 0) == 0)
            use.system.insert(line.substr(7));
    // The include dir of the script comes first. A header there that hides a PCH header makes another parse.
    for (const std::string& f : files)
        for (const std::string& a : args)
            if (a.size() > 2 && a.compare(0, 2, "-I") == 0 && f.size() > a.size() - 1 && f.compare(0, a.size() - 2, a, 2) == 0
                && f[a.size() - 2] == '/' && std::filesystem::exists(script_dir + f.substr(a.size() - 2)))
                return false;
    return std::filesystem::exists(pch);
}

void parse_bases(const std::string& script_probe, const std::string& shared_probe, const std::vector<std::string>& args,
    const std::set<std::string>& names,
    const std::set<std::string>& import_paths, std::map<std::string, BaseInfo>& out, std::vector<FileStamp>& files,
    Hierarchy& hierarchy, const std::vector<FactReq>& reqs, FactMap& facts, const std::vector<std::string>& queries,
    std::map<std::string, std::string>& answers, const VirtualFiles& virtual_files, hot::FileSystem* fs,
    hotc::TuCache* cache, const std::string& key, bool reuse, bool delta, ProbeIndex& index,
    hotc::TranslateTiming* timing, hotc::BodyJob* defer, const std::vector<std::string>& script_classes,
    const PchUse* pch, bool want_index)
{
    const auto since = [](std::chrono::steady_clock::time_point& t)
    {
        const auto now = std::chrono::steady_clock::now();
        const int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - t).count();
        t = now;
        return ns;
    };
    auto t_step = std::chrono::steady_clock::now();
    bool reused = false;
    if (cache && !cache->enabled())
        cache = nullptr;
    const bool keep_unit = cache != nullptr; // probe_unit: a kept unit with a preamble, and the ProbeIndex
    const std::string& probe = keep_unit ? shared_probe : script_probe;
    // The unit key has the preamble text: two orders of the same imports have two units, so no reparse
    // builds a new preamble for another text.
    const std::string unit_key = key + "\n#" + std::to_string(std::hash<std::string>()(probe));
    std::vector<std::pair<size_t, std::string>> fact_lines;
    // A template instance as a base ("Tmpl<int>") is named by an alias. The size check makes the
    // compiler instantiate the class.
    std::string base_probe = probe;
    std::vector<std::pair<std::string, std::string>> instance_aliases; // alias, base name
    for (const auto& name : names)
        if (name.find('<') != std::string::npos)
        {
            if (instance_aliases.empty())
            {
                base_probe += "#include <cstdint>\n";
                // A template base can name the derived script class ("Crtp<F>"): the class is declared only.
                // The namespace keeps the names out of the check for a name that a header declares.
                if (!script_classes.empty())
                {
                    base_probe += "namespace hotc_fwd {\n";
                    for (const std::string& c : script_classes)
                        base_probe += "class " + c + ";\n";
                    base_probe += "}\nusing namespace hotc_fwd;\n";
                }
            }
            const std::string alias = "hotc_b" + std::to_string(instance_aliases.size());
            base_probe += "using " + alias + " = " + name + ";\nstatic_assert(sizeof(" + alias + ") > 0);\n";
            instance_aliases.emplace_back(alias, name);
        }
    // The "#line" keeps the name "hotc_probe.cpp" in the messages (see probe_main_path).
    const std::string facts_part = reqs.empty() && queries.empty() ? std::string() : facts_text(reqs, fact_lines, queries);
    const auto probe_text = [&](const std::string& head)
    {
        std::string b = head + base_probe.substr(probe.size()); // the instance aliases follow the head
        return "#line 1 \"hotc_probe.cpp\"\n" + b + facts_part;
    };
    std::string full_probe = probe_text(probe);
    const std::string& main_path = probe_main_path();
    std::vector<const char*> cargs;
    for (const auto& a : args)
        cargs.push_back(a.c_str());
    ClangHandles ch;
    hotc::register_llvm_targets();
    // The probe and the headers that exist only in memory. libclang reads the texts of
    // "virtual_files" until the parse ends, so the caller keeps them alive.
    std::vector<CXUnsavedFile> unsaved;
    unsaved.push_back({main_path.c_str(), full_probe.c_str(), static_cast<unsigned long>(full_probe.size())});
    // Each name that the include search of libclang can make (hotc::clang_spellings). A deque
    // keeps the names at the same address.
    // "virtual_names" maps each name back to the path of the file system, for the stamps.
    std::deque<std::string> unsaved_names;
    std::map<std::string, std::string> virtual_names;
    for (const auto& [vpath, vtext] : virtual_files)
        for (std::string& name : hotc::clang_spellings(vpath))
        {
            virtual_names.emplace(name, vpath);
            unsaved_names.push_back(std::move(name));
            unsaved.push_back({unsaved_names.back().c_str(), vtext.c_str(), static_cast<unsigned long>(vtext.size())});
        }
    // A kept unit of the key has the preamble (the prelude and the includes). The reparse reads
    // only the rest of the probe. "reuse" is false when a stamp of the entry is stale: the check of
    // the preamble by libclang does not see all changes (a new header earlier in the include path).
    const uint64_t gen = cache ? cache->generation() : 0;
    // A tmpfiles cleanup can delete the main file: libclang builds no preamble for a file that is not on the disk.
    if (cache && std::filesystem::path(main_path).is_absolute()) // no stray file in the working directory
        if (std::FILE* f = std::fopen(main_path.c_str(), "a"))
            std::fclose(f);
    const long long start_ns = now_ns();
    CXErrorCode ec = CXError_Failure;
    const uint64_t head_hash = std::hash<std::string>()(probe);
    uint64_t kept_head = 0;
    if (cache && cache->take(unit_key, ch.idx, ch.tu, &kept_head))
    {
        if (timing && kept_head != head_hash)
            ++timing->preamble_builds; // libclang builds a new preamble for another head
        if (reuse && clang_reparseTranslationUnit(ch.tu, static_cast<unsigned>(unsaved.size()), unsaved.data(),
                         clang_defaultReparseOptions(ch.tu)) == 0)
        {
            ec = CXError_Success;
            reused = true;
        }
        else
        { // a failed reparse leaves a unit that only the dispose can use
            clang_disposeTranslationUnit(ch.tu);
            clang_disposeIndex(ch.idx);
            ch.tu = nullptr;
            ch.idx = nullptr;
        }
    }
    const auto parse_new = [&]
    {
        ch.idx = clang_createIndex(0, 0);
        const unsigned options = CXTranslationUnit_SkipFunctionBodies
            | (cache ? CXTranslationUnit_PrecompiledPreamble | CXTranslationUnit_CreatePreambleOnFirstParse : 0);
        ec = clang_parseTranslationUnit2(ch.idx, main_path.c_str(), cargs.data(), static_cast<int>(cargs.size()),
            unsaved.data(), static_cast<unsigned>(unsaved.size()), options, &ch.tu);
        if (cache && timing)
            ++timing->preamble_builds;
    };
    // Only a plain parse uses the PCH: a kept unit has a preamble.
    const PchUse* used_pch = nullptr;
    if (!ch.tu && !cache && pch)
    {
        cargs.push_back("-include-pch");
        cargs.push_back(pch->path.c_str());
        parse_new();
        cargs.resize(cargs.size() - 2);
        bool usable = ec == CXError_Success && ch.tu;
        for (unsigned i = 0, n = usable ? clang_getNumDiagnostics(ch.tu) : 0; i < n && usable; ++i)
        { // a stale PCH gives a fatal error. An error of the imports makes a plain parse: the messages stay the same.
            CXDiagnostic d = clang_getDiagnostic(ch.tu, i);
            CXString file;
            clang_getPresumedLocation(clang_getDiagnosticLocation(d), &file, nullptr, nullptr);
            usable = clang_getDiagnosticSeverity(d) < CXDiagnostic_Error || cxs(file) == kFactsFile;
            clang_disposeDiagnostic(d);
        }
        for (size_t i = 0; i < pch->files.size() && usable; ++i)
            usable = clang_getFile(ch.tu, pch->files[i].c_str()) != nullptr;
        if (usable)
            used_pch = pch;
        else
        {
            if (ch.tu)
                clang_disposeTranslationUnit(ch.tu);
            clang_disposeIndex(ch.idx);
            ch.tu = nullptr;
            ch.idx = nullptr;
        }
    }
    if (!ch.tu)
        parse_new();
    // An error of the imports. The facts file has no errors of the imports (see below).
    const auto import_error = [&]
    {
        bool err = false;
        for (unsigned i = 0, n = clang_getNumDiagnostics(ch.tu); i < n && !err; ++i)
        {
            CXDiagnostic d = clang_getDiagnostic(ch.tu, i);
            CXString file;
            clang_getPresumedLocation(clang_getDiagnosticLocation(d), &file, nullptr, nullptr);
            err = clang_getDiagnosticSeverity(d) >= CXDiagnostic_Error && cxs(file) != kFactsFile;
            clang_disposeDiagnostic(d);
        }
        return err;
    };
    if (cache && ec == CXError_Success && ch.tu && import_error())
    { // a diagnostic in a preamble loses the names of "#line": a plain parse of the script probe gives the messages
        clang_disposeTranslationUnit(ch.tu);
        clang_disposeIndex(ch.idx);
        ch.tu = nullptr;
        ch.idx = nullptr;
        cache = nullptr;
        reused = false;
        full_probe = probe_text(script_probe);
        unsaved[0].Contents = full_probe.c_str();
        unsaved[0].Length = static_cast<unsigned long>(full_probe.size());
        parse_new();
    }
    if (timing)
    {
        timing->reparse_ns += since(t_step);
        timing->unit_reused += reused ? 1 : 0;
    }
    CXTranslationUnit tu = ch.tu;
    if (ec != CXError_Success || !tu)
        fail(0, "libclang cannot parse the imports");
    bool diag_error = false;
    for (unsigned i = 0, n = clang_getNumDiagnostics(tu); i < n; ++i)
    {
        CXDiagnostic d = clang_getDiagnostic(tu, i);
        if (clang_getDiagnosticSeverity(d) >= CXDiagnostic_Error)
        {
            // Use the presumed location, so "#line" gives the script name and line.
            CXString file;
            unsigned line = 0, col = 0;
            clang_getPresumedLocation(clang_getDiagnosticLocation(d), &file, &line, &col);
            if (cxs(file) == kFactsFile)
            { // an unknown type of a fact: not an error of the imports
                clang_disposeDiagnostic(d);
                continue;
            }
            const char* sev = clang_getDiagnosticSeverity(d) == CXDiagnostic_Fatal ? "fatal error" : "error";
            g_diag.add_foreign(
                cxs(file), static_cast<int>(line), static_cast<int>(col), sev, cxs(clang_getDiagnosticSpelling(d)));
            diag_error = true;
        }
        clang_disposeDiagnostic(d);
    }
    if (diag_error)
        fail(0, "the imports have errors");

    // A delta keeps the stamps of the entry: the caller checks them again after the parse. The
    // inclusions of a unit with a preamble are slow to read.
    if (!delta)
    {
        std::set<std::string> seen;
        std::set<std::pair<std::string, std::string>> quoted; // (directory of the includer, name)
        // clang_getLocation of a file start searches all source entries: too slow for each header.
        // An "#include" location of a file gives its system flag fast. A PCH list has the flags of its headers.
        std::map<std::string, bool> system; // by the name of libclang
        if (used_pch)
            for (const std::string& f : used_pch->files)
                system.emplace(f, used_pch->system.count(f) != 0);
        struct IncludeCtx
        {
            std::vector<CXFile> found;
            std::map<std::string, bool>* system;
        };
        auto on_include = [](CXFile f, CXSourceLocation* stack, unsigned len, CXClientData d)
        {
            auto* v = static_cast<IncludeCtx*>(d);
            v->found.push_back(f);
            if (len == 0)
                return;
            CXFile includer = nullptr;
            unsigned offset = 0;
            clang_getFileLocation(stack[0], &includer, nullptr, nullptr, &offset);
            // The start of the includer, as clang_getLocation(1, 1) gives it: a "#pragma GCC system_header"
            // before the "#include" has no effect there. The raw location of a file is its global offset.
            // shortcut: a file that two include dirs of other kinds both include gets the flag of one of them.
            CXSourceLocation start = stack[0];
            start.int_data -= offset;
            // shortcut: int_data is opaque in the libclang docs, so check that the result is offset 0 of the includer.
            CXFile f2 = nullptr;
            unsigned o2 = 1;
            clang_getFileLocation(start, &f2, nullptr, nullptr, &o2);
            if (includer && clang_File_isEqual(f2, includer) && o2 == 0)
                v->system->emplace(cxs(clang_getFileName(includer)), clang_Location_isInSystemHeader(start) != 0);
        };
        IncludeCtx ctx{{}, &system};
        files.clear();
        clang_getInclusions(tu, on_include, &ctx);
        // libclang gives no inclusions of a PCH that "-include-pch" loads.
        if (used_pch)
            for (const std::string& f : used_pch->files)
                ctx.found.push_back(clang_getFile(tu, f.c_str()));
        for (const CXFile f : ctx.found)
        {
            const std::string name = cxs(clang_getFileName(f));
            // The probe file. Not "depth == 0": with a preamble, libclang gives other depths.
            if (name == main_path)
                continue;
            const auto vn = virtual_names.find(name);
            // An unsaved file: the stamp uses the path of the file system.
            const std::string& path = vn != virtual_names.end() ? vn->second : name;
            if (!seen.insert(path).second)
                continue;
            // The start of the file itself tells if the file is a system header.
            const auto sys = system.find(name);
            const bool is_system = sys != system.end()
                ? sys->second
                : clang_Location_isInSystemHeader(clang_getLocation(tu, f, 1, 1)) != 0;
            std::string text;
            files.push_back(stamp_of(fs, path, is_system ? nullptr : &text));
            files.back().system = is_system;
            // A new file beside a system header is not a usual case: no stamps for it.
            if (is_system)
                continue;
            // The text of a file on the disk is the text of the parse, else the stamp is stale.
            // clang_getFileContents also searches all source entries.
            std::string_view parsed = text;
            if (files.back().virt || vn != virtual_names.end())
            {
                size_t size = 0;
                const char* data = clang_getFileContents(tu, f, &size);
                parsed = data ? std::string_view(data, size) : std::string_view();
            }
            quoted_includes(parsed, path, quoted);
        }
        // The stamps come after the parse.
        for (FileStamp& f : files)
            f.stale = changed_in_parse(fs, f, virtual_files, start_ns);
        // A preamble gives the inclusions in another order: sort them, so each parse gives the same list.
        std::sort(files.begin(), files.end(), [](const FileStamp& x, const FileStamp& y) { return x.path < y.path; });

        // A new header earlier in the include path hides a header that the parse used.
        std::vector<std::string> dirs;
        for (const auto& a : args)
            if (a.size() > 2 && a.compare(0, 2, "-I") == 0)
                dirs.push_back(a.substr(2));
        for (const auto& ip : import_paths)
            if (!ip.empty() && ip.front() != '<')
                add_shadow_stamps(fs, ip, dirs, seen, files, start_ns);
            else if (ip.size() > 2)
                add_shadow_stamps(fs, ip.substr(1, ip.size() - 2), dirs, seen, files, start_ns);
        const std::vector<FileStamp> used = files;
        // The generic form: on Windows libclang joins the include dir and the name with "\".
        std::vector<std::string> generic_dirs;
        for (const auto& dir : dirs)
            generic_dirs.push_back(std::filesystem::path(dir).generic_string());
        for (const FileStamp& f : used)
        {
            const std::string p = std::filesystem::path(f.path).generic_string();
            for (const auto& d : generic_dirs)
            {
                if ((f.mtime_ns >= 0 || f.virt) && p.size() > d.size() + 1 && p.compare(0, d.size() + 1, d + "/") == 0)
                {
                    add_shadow_stamps(fs, p.substr(d.size() + 1), dirs, seen, files, start_ns);
                    break;
                }
            }
        }
        // A new header beside an includer hides the one that a quoted include found elsewhere.
        for (const auto& [dir, name] : quoted)
            if (!seen.count(dir + "/" + name))
                add_shadow_stamps(fs, name, {dir}, seen, files, start_ns);
    }
    if (timing)
        timing->stamps_ns += since(t_step);
    CXCursor root = clang_getTranslationUnitCursor(tu);
    const int64_t walks_before = g_root_walks;
    // The declaration of a trailer name ("hotc_f1", "hotc_q0") of the probe: the text is "head name =".
    // The " =" stops "hotc_f1" at "hotc_f10". A cursor at the offset needs no walk of the root.
    const CXFile main_file = clang_getFile(tu, main_path.c_str());
    const auto trailer = [&](const std::string& head, const std::string& name, CXCursorKind kind,
                             std::map<std::string, CXCursor>& found)
    {
        const size_t p = full_probe.find(head + name + " =");
        if (p == std::string::npos || !main_file)
            return;
        const CXCursor c = clang_getCursor(
            tu, clang_getLocationForOffset(tu, main_file, static_cast<unsigned>(p + head.size())));
        if (clang_getCursorKind(c) == kind && cxs(clang_getCursorSpelling(c)) == name)
            found[name] = c;
    };
    if (!reqs.empty())
    {
        std::map<std::string, CXCursor> vars;
        for (size_t n = 0; n < fact_lines.size(); ++n)
            trailer("bool ", "hotc_f" + std::to_string(n + 1), CXCursor_VarDecl, vars);
        for (size_t n = 0; n < fact_lines.size(); ++n)
        {
            auto it = vars.find("hotc_f" + std::to_string(n + 1));
            const int v = it == vars.end() ? -1 : eval_bool(it->second);
            TypeFacts& f = facts[reqs[fact_lines[n].first].type];
            const std::string& k = fact_lines[n].second;
            if (k == "is_class")
            {
                // A type text that is not C++ can recover as another type in clang: the alias is invalid then.
                const std::string head = "struct hotc_s" + std::to_string(fact_lines[n].first) + " { using ";
                const size_t at = full_probe.find(head);
                const CXCursor alias = at == std::string::npos || !main_file ? clang_getNullCursor()
                    : clang_getCursor(tu, clang_getLocationForOffset(tu, main_file, static_cast<unsigned>(at + head.size())));
                const bool valid = clang_getCursorKind(alias) == CXCursor_TypeAliasDecl && !clang_isInvalidDeclaration(alias);
                f.known = v >= 0 && valid;
                f.is_class = v == 1;
            }
            else if (k == "copy")
                f.copy = v == 1;
            else if (k == "nothrow_move")
                f.nothrow_move = v == 1;
            else if (k == "polymorphic")
                f.polymorphic = v == 1;
            else if (k == "final")
                f.final_ = v == 1;
            else if (k == "plain")
                f.plain = v == 1;
            else if (k == "arrow")
                f.arrow = v == 1;
            else if (k == "esft")
                f.esft = v == 1;
            else if (k == "is_enum")
                f.is_enum = v == 1;
            else if (k == "is_union")
                f.is_union = v == 1;
            else if (k == "shared_like")
                f.shared_like = v == 1;
            else if (k == "no_default_ctor")
                f.no_default_ctor = v == 1;
            else
                f.members[k.substr(7)] = v == 1;
        }
    }
    if (!reqs.empty() || !queries.empty())
    {
        std::map<std::string, CXCursor> aliases;
        for (size_t i = 0; i < queries.size(); ++i)
            trailer("using ", "hotc_q" + std::to_string(i), CXCursor_TypeAliasDecl, aliases);
        for (size_t i = 0; i < reqs.size(); ++i)
            trailer("using ", "hotc_c" + std::to_string(i), CXCursor_TypeAliasDecl, aliases);
        for (size_t i = 0; i < queries.size(); ++i)
        {
            auto it = aliases.find("hotc_q" + std::to_string(i));
            if (!is_fn_query(queries[i]) && !is_fnp_query(queries[i]) && !is_code_query(queries[i])
                && !is_decl_query(queries[i]) && !is_head_query(queries[i]) && !is_global_query(queries[i])
                && !is_global_type_query(queries[i]))
                answers[queries[i]] = it == aliases.end()    ? std::string()
                    : is_vhead_query(queries[i]) ? head_decl_answer(it->second)
                                                 : alias_type(it->second);
        }
        const ProbeIndex* use = delta && index.ready ? &index : nullptr;
        answer_function_queries(root, queries, answers);
        answer_code_queries(tu, root, queries, answers, use);
        answer_decl_queries(root, queries, answers, use);
        answer_head_queries(root, queries, answers);
        answer_global_queries(root, queries, answers);
        answer_global_type_queries(root, queries, answers);
        bool need_bodies = false;
        for (size_t i = 0; i < reqs.size(); ++i)
        {
            auto it = aliases.find("hotc_c" + std::to_string(i));
            const CXCursor alias = it != aliases.end() ? it->second : clang_getNullCursor();
            CXCursor decl = clang_getNullCursor();
            if (it != aliases.end() && !clang_isInvalidDeclaration(it->second))
                decl = clang_getTypeDeclaration(clang_getCanonicalType(clang_getTypedefDeclUnderlyingType(it->second)));
            for (const std::string& m : reqs[i].members)
            {
                if (m.rfind("stable:", 0) == 0)
                    need_bodies = true; // this unit has no bodies (SkipFunctionBodies): see below
                else if (m.rfind("const:", 0) == 0)
                {
                    CXCursor def = clang_getNullCursor();
                    const int v = member_fact(alias, m.substr(6), false, &def);
                    facts[reqs[i].type].members[m] = v == 1;
                    if (!clang_Cursor_isNull(def)) // the stale rule tells a missing member from a writer
                    {
                        facts[reqs[i].type].members["has:" + m.substr(6)] = v != -1;
                        facts[reqs[i].type].members["twin:" + m.substr(6)] = const_twin(def, m.substr(6)) == 1;
                    }
                }
            }
            // The template of the specialization: its qualified name, or the name as the stub writes it.
            const CXCursor t = clang_getSpecializedCursorTemplate(decl);
            for (const std::string& n : reqs[i].handle_templates)
                if (!clang_Cursor_isNull(t) && (qualified_name(t) == n || cxs(clang_getCursorSpelling(t)) == n))
                    facts[reqs[i].type].stub_handle = true;
        }
        // The "stable" fact reads the inline bodies: a second parse of the probe keeps them. It runs only
        // when a native call initializes a borrow. The facts go into the session entry, so a later
        // translate of the same imports does not parse again. The unit is not kept. With "defer", the
        // caller gets the parse as a job to run outside the lock of the entry (hot-ls).
        if (need_bodies)
        {
            if (defer)
            {
                defer->key = key;
                defer->stamps = std::make_shared<const std::vector<FileStamp>>(files);
                defer->compute = [probe = full_probe, args, vf = virtual_files, reqs]
                { return body_facts(probe, args, vf, reqs); };
            }
            else
            {
                auto t_body = std::chrono::steady_clock::now();
                for (const hotc::BodyFact& f : body_facts(full_probe, args, virtual_files, reqs))
                    facts[f.type].members[f.member] = f.value;
                if (timing)
                {
                    ++timing->body_parses;
                    timing->body_parse_ns += since(t_body);
                }
            }
        }
    }
    hierarchy.clear();
    if (!delta) // a delta keeps the hierarchy and the index of the entry: they hold only the headers
    {
        collect_hierarchy(root, hierarchy);
        index = {};
        if (keep_unit || want_index) // a kept unit or a disk entry: the slow first walk pays back in each delta
        {
            index.declared = collect_declared(root);
            fill_code_index(root, index);
            index.ready = true;
        }
    }
    std::map<std::string, CXCursor> instance_bases; // the class of each instance name
    if (!instance_aliases.empty())
    {
        std::map<std::string, CXCursor> aliases;
        for (const auto& ia : instance_aliases)
            trailer("using ", ia.first, CXCursor_TypeAliasDecl, aliases);
        for (const auto& [alias, name] : instance_aliases)
        {
            auto it = aliases.find(alias);
            if (it == aliases.end() || clang_isInvalidDeclaration(it->second))
                continue;
            instance_bases[name] = clang_getCursorDefinition(
                clang_getTypeDeclaration(clang_getCanonicalType(clang_getTypedefDeclUnderlyingType(it->second))));
        }
    }
    for (const auto& name : names)
    {
        CXCursor base_cur = find_class(root, name);
        if (auto ib = instance_bases.find(name); ib != instance_bases.end())
            base_cur = ib->second;
        if (clang_Cursor_isNull(base_cur))
            continue;
        BaseInfo bi;
        bi.name = name;
        // libclang does not visit the members of an implicit instance. The pattern has them.
        const CXCursor pattern = implicit_pattern(base_cur);
        if (!clang_Cursor_isNull(pattern))
        {
            collect_virtuals(pattern, bi, make_subst(base_cur, pattern));
            collect_ctors(pattern, bi);
            base_cur = pattern;
        }
        else
        {
            collect_virtuals(base_cur, bi);
            collect_ctors(base_cur, bi);
        }
        if (bi.too_deep)
            fail(0, "the base class '" + name + "' has more than 32 levels of bases (a recursive class template?)");
        visit(base_cur, [&](CXCursor a)
        {
            if (clang_getCursorKind(a) == CXCursor_CXXFinalAttr)
                bi.final_cls = true;
            return CXChildVisit_Continue;
        });
        out[name] = std::move(bi);
    }
    if (timing)
    {
        timing->walk_ns += since(t_step);
        timing->root_walks += g_root_walks - walks_before;
    }
    // Keep the unit. Not when a disk file changed near the start of the parse: the preamble can
    // have the old text, and the stamps the new one. An error of the imports threw before this.
    bool keep = cache != nullptr;
    for (const FileStamp& f : files)
        keep = keep && !f.stale && (f.virt || f.mtime_ns < start_ns - 50000000LL);
    if (keep)
    {
        cache->put(unit_key, ch.idx, ch.tu, gen, head_hash); // the cache owns the handles now
        ch.idx = nullptr;
        ch.tu = nullptr;
    }
}
} // namespace hotc::detail
