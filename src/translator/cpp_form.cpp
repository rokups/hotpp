// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The reverse mapper from a clang type to a Hot++ form. See cpp_form.h and design 04.
#include "cpp_form.h"

#include <map>
#include <string>
#include <vector>

namespace hotc
{
namespace
{

using ast::TypeRef;

std::string cxs(CXString s)
{
    std::string r = clang_getCString(s) ? clang_getCString(s) : "";
    clang_disposeString(s);
    return r;
}

TypeRef name_of(std::vector<std::string> path)
{
    TypeRef r;
    r.kind = TypeRef::Kind::Name;
    r.path = std::move(path);
    return r;
}

// "Head<args>" with the given argument trees.
TypeRef wrap(std::string head, TypeRef arg)
{
    TypeRef r = name_of({std::move(head)});
    r.has_args = true;
    r.args.push_back(std::move(arg));
    return r;
}

// The scopes and the name of a declaration. An inline namespace and an unnamed scope are left out.
// A specialization gives the name of its template.
std::vector<std::string> scope_path(CXCursor decl)
{
    std::vector<std::string> out;
    for (CXCursor c = decl; !clang_Cursor_isNull(c) && !clang_isTranslationUnit(clang_getCursorKind(c));
         c = clang_getCursorSemanticParent(c))
    {
        if (clang_Cursor_isInlineNamespace(c))
            continue;
        const CXCursor tpl = clang_getSpecializedCursorTemplate(c);
        const std::string n = cxs(clang_getCursorSpelling(clang_Cursor_isNull(tpl) ? c : tpl));
        if (!n.empty())
            out.insert(out.begin(), n);
    }
    return out;
}

// The fundamental types. The words before the last one go to "words", as the parser does.
bool builtin(CXTypeKind k, TypeRef& r)
{
    static const std::map<CXTypeKind, std::vector<std::string>> table = {
        {CXType_Void, {"void"}}, {CXType_Bool, {"bool"}}, {CXType_Char_U, {"char"}}, {CXType_Char_S, {"char"}},
        {CXType_UChar, {"unsigned", "char"}}, {CXType_SChar, {"signed", "char"}}, {CXType_WChar, {"wchar_t"}},
        {CXType_Char16, {"char16_t"}}, {CXType_Char32, {"char32_t"}}, {CXType_Short, {"short"}},
        {CXType_UShort, {"unsigned", "short"}}, {CXType_Int, {"int"}}, {CXType_UInt, {"unsigned", "int"}},
        {CXType_Long, {"long"}}, {CXType_ULong, {"unsigned", "long"}}, {CXType_LongLong, {"long", "long"}},
        {CXType_ULongLong, {"unsigned", "long", "long"}}, {CXType_Float, {"float"}}, {CXType_Double, {"double"}},
        {CXType_LongDouble, {"long", "double"}}};
    const auto it = table.find(k);
    if (it == table.end())
        return false;
    r = name_of({it->second.back()});
    r.words.assign(it->second.begin(), it->second.end() - 1);
    return true;
}

TypeRef shape(CXType t, const char* const_word);

// The name of a type without a pointer or a reference: the alias as written, else the declaration.
TypeRef named(CXType t)
{
    CXType n = t;
    while (n.kind == CXType_Elaborated)
        n = clang_Type_getNamedType(n);
    if (n.kind == CXType_Typedef)
        return name_of(scope_path(clang_getTypeDeclaration(n)));
    const CXType c = clang_getCanonicalType(n);
    TypeRef r;
    if (builtin(c.kind, r))
        return r;
    const CXCursor decl = clang_getTypeDeclaration(c);
    if (clang_Cursor_isNull(decl) || clang_getCursorKind(decl) == CXCursor_NoDeclFound)
        return name_of({cxs(clang_getTypeSpelling(c))});
    r = name_of(scope_path(decl));
    const int n_args = clang_Type_getNumTemplateArguments(c);
    for (int i = 0; i < n_args; ++i)
    {
        r.has_args = true;
        const CXType a = clang_Type_getTemplateArgumentAsType(c, i);
        if (a.kind != CXType_Invalid)
        {
            r.args.push_back(shape(a, "const"));
            continue;
        }
        TypeRef num;
        num.kind = TypeRef::Kind::Number;
        num.path = {std::to_string(clang_Cursor_getTemplateArgumentValue(decl, i))};
        r.args.push_back(std::move(num));
    }
    return r;
}

// The type as the C++ code spells it. "const_word" is the word for a const pointee or argument.
TypeRef shape(CXType t, const char* const_word)
{
    const CXType c = clang_getCanonicalType(t);
    if (c.kind == CXType_Pointer)
    {
        const CXType p = clang_getPointeeType(c);
        const CXTypeKind pk = clang_getCanonicalType(p).kind;
        if (pk == CXType_FunctionProto || pk == CXType_FunctionNoProto)
            return name_of({cxs(clang_getTypeSpelling(c))});
        TypeRef r = shape(p, const_word);
        r.marks.push_back({});
        return r;
    }
    TypeRef r = c.kind == CXType_LValueReference || c.kind == CXType_RValueReference
        ? name_of({cxs(clang_getTypeSpelling(c))})
        : named(t);
    if (clang_isConstQualifiedType(c))
        r.words.insert(r.words.begin(), const_word);
    return r;
}

std::string key_of(CXType t)
{
    const CXType c = clang_getCanonicalType(t);
    return c.kind == CXType_Record ? ast::type_name(name_of(scope_path(clang_getTypeDeclaration(c)))) : std::string();
}

// "by value": the object itself, or a counted pointer that stands for the object. "referent": under
// a "&". There a counted pointer keeps its own form, as a "const SharedPtr<T>&" is "in SharedPtr<T>".
enum class Ctx
{
    ByValue,
    Referent
};

TypeRef value_form(CXType t, Ctx ctx, const Types& types)
{
    const CXType c = clang_getCanonicalType(t);
    if (c.kind == CXType_Pointer)
        return shape(c, "readonly");
    if (c.kind != CXType_Record)
        return named(t);
    const CXCursor decl = clang_getTypeDeclaration(c);
    const std::vector<std::string> path = scope_path(decl);
    if (clang_Type_getNumTemplateArguments(c) <= 0)
    {
        const std::string key = ast::type_name(name_of(path));
        return ctx == Ctx::ByValue && types.is_handle(key) ? wrap("Value", named(c)) : named(t);
    }
    const CXType a0 = clang_Type_getTemplateArgumentAsType(c, 0);
    if (a0.kind == CXType_Invalid)
        return named(t);
    const std::string head = path.back();
    std::string optional_ns = types.optional_ns();
    if (!optional_ns.empty() && optional_ns[0] == '\x01')
        optional_ns.erase(0, 1); // the placeholder of the configurable standard namespace
    if (ast::type_name(name_of(path)) == optional_ns + "::optional")
    {
        TypeRef r = value_form(a0, Ctx::ByValue, types);
        r.marks.push_back({TypeRef::Mark::Kind::Optional});
        return r;
    }
    if (!types.is_handle_template(head))
        return named(t);
    if (head == "unique_ptr")
    {
        TypeRef r = name_of(path);
        r.has_args = true;
        r.args.push_back(shape(a0, "const"));
        return r;
    }
    const std::string key = key_of(a0);
    const bool std_shared = path == std::vector<std::string>{"std", "shared_ptr"};
    char role = types.handle_role(head, key);
    if (std_shared)
        role = !key.empty() && types.has_shared_from_this(key) ? 's' : 0;
    if (role == 'w')
        return wrap("Weak", named(a0));
    if (role == 's' && ctx == Ctx::ByValue)
        return named(a0);
    return named(t); // a counted pointer under a "&", or not a pointer of a counted class
}

} // namespace

ast::TypeRef with_model(ast::TypeRef r, const Types& types)
{
    if (r.kind != TypeRef::Kind::Name || r.mode != ast::ParamMode::Plain || !r.words.empty())
        return r;
    if (r.marks.size() == 1 && r.marks[0].kind == TypeRef::Mark::Kind::Optional)
    {
        r.marks.clear();
        r = with_model(std::move(r), types);
        r.marks.push_back({TypeRef::Mark::Kind::Optional});
        return r;
    }
    if (!r.marks.empty())
        return r;
    if (!r.has_args)
        return types.is_handle(ast::type_name(r)) ? wrap("Value", std::move(r)) : r;
    std::string optional_ns = types.optional_ns();
    if (!optional_ns.empty() && optional_ns[0] == '\x01')
        optional_ns.erase(0, 1);
    const std::string head = r.path.back();
    if (r.args.size() != 1 || r.args[0].kind != TypeRef::Kind::Name)
        return r;
    if (ast::type_name(r) == optional_ns + "::optional")
    {
        TypeRef a = with_model(std::move(r.args[0]), types);
        a.marks.push_back({TypeRef::Mark::Kind::Optional});
        return a;
    }
    if (!types.is_handle_template(head) || head == "unique_ptr")
        return r;
    const std::string key = ast::type_name(r.args[0]);
    const char role = r.path == std::vector<std::string>{"std", "shared_ptr"} ? (types.has_shared_from_this(key) ? 's' : 0)
                                                                              : types.handle_role(head, key);
    if (role == 'w')
        return wrap("Weak", std::move(r.args[0]));
    return role == 's' ? std::move(r.args[0]) : r;
}

std::string form_text(const ast::TypeRef& t)
{
    std::string s = t.mode == ast::ParamMode::In ? "in " : t.mode == ast::ParamMode::Ref ? "ref " : t.mode == ast::ParamMode::Out ? "out " : "";
    if (t.kind != TypeRef::Kind::Name)
    {
        TypeRef plain = t;
        plain.mode = ast::ParamMode::Plain;
        return s + ast::render(plain);
    }
    for (const std::string& w : t.words)
        s += w + " ";
    for (size_t i = 0; i < t.path.size(); ++i)
        s += (i ? "." : "") + t.path[i];
    if (t.has_args)
    {
        s += "<";
        for (size_t i = 0; i < t.args.size(); ++i)
            s += (i ? ", " : "") + form_text(t.args[i]);
        s += ">";
    }
    for (const TypeRef::Mark& m : t.marks)
        s += m.kind == TypeRef::Mark::Kind::Pointer ? "*" : m.kind == TypeRef::Mark::Kind::Optional ? "?" : "[" + m.text + "]";
    return s;
}

ast::TypeRef hot_form(CXType t, FormPos pos, const Types& types)
{
    const CXType c = clang_getCanonicalType(t);
    if (c.kind == CXType_LValueReference)
    {
        const CXType p = clang_getPointeeType(c);
        TypeRef r = value_form(p, Ctx::Referent, types);
        r.mode = !clang_isConstQualifiedType(p) ? ast::ParamMode::Ref
            : pos == FormPos::Result            ? ast::ParamMode::Out
                                                : ast::ParamMode::In;
        return r;
    }
    // "T&&" has the by-value form: the argument moves.
    return value_form(c.kind == CXType_RValueReference ? clang_getPointeeType(c) : t, Ctx::ByValue, types);
}

namespace
{
std::vector<CXCursor> child_cursors(CXCursor c)
{
    std::vector<CXCursor> r;
    clang_visitChildren(c, [](CXCursor k, CXCursor, CXClientData d)
        { static_cast<std::vector<CXCursor>*>(d)->push_back(k); return CXChildVisit_Continue; }, &r);
    return r;
}

// The cursor without the implicit conversions around it.
CXCursor skip_implicit(CXCursor c)
{
    for (;;)
    {
        const auto kids = child_cursors(c);
        if (clang_getCursorKind(c) != CXCursor_UnexposedExpr || kids.size() != 1)
            return c;
        c = kids[0];
    }
}
// The field "name" of the class "cls" or of one of its bases, or a null cursor.
CXCursor find_field(CXCursor cls, const std::string& name, int depth = 0)
{
    if (clang_Cursor_isNull(cls) || depth > 32)
        return clang_getNullCursor();
    for (CXCursor k : child_cursors(cls))
    {
        const CXCursorKind kind = clang_getCursorKind(k);
        if (kind == CXCursor_FieldDecl && cxs(clang_getCursorSpelling(k)) == name)
            return k;
        if (kind == CXCursor_CXXBaseSpecifier)
        {
            const CXCursor b = find_field(clang_getCursorDefinition(clang_getCursorReferenced(k)), name, depth + 1);
            if (!clang_Cursor_isNull(b))
                return b;
        }
    }
    return clang_getNullCursor();
}

// The stable getter test for a method whose body the parse skipped (CXTranslationUnit_SkipFunctionBodies):
// the tokens of the body are "{ return [this ->] f (. g)* ; }". Each name is a field, found by cursors:
// "f" of the class, "g" of the class type of the field before it. A pointer or reference field ends it.
bool is_stable_getter_tokens(CXCursor method)
{
    // The extent of a method with a skipped body ends before the body: the tokens after it, up to the
    // end of the class, start with the body.
    CXTranslationUnit tu = clang_Cursor_getTranslationUnit(method);
    const CXSourceRange own = clang_getCursorExtent(method);
    const CXSourceRange rest =
        clang_getRange(clang_getRangeEnd(own), clang_getRangeEnd(clang_getCursorExtent(clang_getCursorLexicalParent(method))));
    CXToken* toks = nullptr;
    unsigned n = 0;
    clang_tokenize(tu, rest, &toks, &n);
    std::vector<std::string> b;
    int level = 0;
    for (unsigned i = 0; i < n; ++i)
    {
        const std::string x = cxs(clang_getTokenSpelling(tu, toks[i]));
        if (b.empty() && (x == ";" || x == "=" || x == ":"))
            break; // no inline body (or an initializer list: not a plain getter)
        if (b.empty() && x != "{")
            continue; // the last token of the declaration
        b.push_back(x);
        level += x == "{" ? 1 : x == "}" ? -1 : 0;
        if (level == 0 || b.size() > 64)
            break;
    }
    clang_disposeTokens(tu, toks, n);
    if (b.size() < 2 || level != 0)
        return false;
    b = std::vector<std::string>(b.begin() + 1, b.end() - 1); // without the braces
    if (b.size() < 3 || b.front() != "return" || b.back() != ";")
        return false;
    size_t i = 1;
    if (b.size() > 4 && b[1] == "this" && b[2] == "->")
        i = 3;
    for (CXCursor k : child_cursors(method))
        if (clang_getCursorKind(k) == CXCursor_ParmDecl && cxs(clang_getCursorSpelling(k)) == b[i])
            return false; // a parameter hides the field
    CXCursor owner = clang_getCursorSemanticParent(method);
    for (;; i += 2)
    {
        const CXCursor f = find_field(owner, b[i]);
        if (clang_Cursor_isNull(f))
            return false;
        if (i + 2 == b.size())
            return true; // the next token is the ";"
        if (b[i + 1] != ".")
            return false;
        const CXType ft = clang_getCanonicalType(clang_getCursorType(f));
        if (ft.kind != CXType_Record)
            return false; // a pointer or a reference step
        owner = clang_getCursorDefinition(clang_getTypeDeclaration(ft));
    }
}
} // namespace

bool is_stable_getter(CXCursor method)
{
    if (clang_getCursorKind(method) != CXCursor_CXXMethod || clang_CXXMethod_isStatic(method))
        return false;
    const auto body = child_cursors(method);
    if (body.empty() || clang_getCursorKind(body.back()) != CXCursor_CompoundStmt)
            return is_stable_getter_tokens(method); // the parse skipped the body
    const auto stmts = child_cursors(body.back());
    if (stmts.empty())
        return is_stable_getter_tokens(method); // a skipped body or an empty body: the tokens tell
    if (stmts.size() != 1 || clang_getCursorKind(stmts[0]) != CXCursor_ReturnStmt)
        return false;
    const auto rets = child_cursors(stmts[0]);
    if (rets.size() != 1)
        return false;
    for (CXCursor e = skip_implicit(rets[0]);;)
    {
        if (clang_getCursorKind(e) != CXCursor_MemberRefExpr
            || clang_getCursorKind(clang_getCursorReferenced(e)) != CXCursor_FieldDecl)
            return false;
        const auto base = child_cursors(e);
        if (base.empty())
            return true; // the implicit "this"
        e = skip_implicit(base[0]);
        if (clang_getCursorKind(e) == CXCursor_CXXThisExpr)
            return true;
        if (clang_getCanonicalType(clang_getCursorType(e)).kind == CXType_Pointer)
            return false; // a pointer step
    }
}

} // namespace hotc
