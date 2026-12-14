// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// hotc_lib: the translator from script text to the text of a generation .cpp file.
//
// The translator has three parts.
//   1. A parser (src/translator/parser/). It reads the structure of the script:
//      imports, classes, fields, overrides and functions. It also parses each body and
//      each field initializer into an AST (ast.h). A lowering pass (lower.cpp)
//      changes the AST into C++ names.
//   2. A query to libclang (C API). It reads the virtual methods of the native
//      base class. The translator resolves script names only. Clang resolves
//      all native names when it compiles the generated file.
//   3. An emitter. It writes the shell, the state struct, the reflection table,
//      the generation functions, the thunks and the record. The printer
//      (emit.cpp) writes each body. A "#line" directive before each line makes
//      the Clang diagnostics point to the script.
//
// The function hotc::translate takes strings and returns strings. It does not
// write a file. libclang reads the imported headers from the include dirs.
// The command line tool hotc (src/translator/hotc.cpp) is a thin file wrapper.
//
// The slot file keeps the slot order of the script functions stable between the
// generations. Native virtuals come first, in the order of the base class.
// The script functions follow. A function keeps its slot in all later generations.
#include "hot/hotc_lib.h"

#include "ast.h"
#include "ast_walk.h"
#include "builtin_types.h"
#include "check.h"
#include "const_infer.h"
#include "cpp_attrs.h"
#include "cpp_form.h"
#include "alive_flow.h"
#include "await_ptr.h"
#include "nullcheck.h"
#include "lambda_key.h"
#include "lint.h"
#include "refs.h"
#include "diag.h"
#include "operator_names.h"
#include "file_time.h"
#include "emit.h"
#include "lower.h"
#include "parser/cpp_frontend.h"
#include "parser/parser.h"
#include "parser/generics.h"
#include "parser/migrate_marks.h" // MIGRATION-TEMP: remove after migration (marks for the migrate rules)
#include "std_ns.h"
#include "surface_types.h"
#include "hot/command_line.h"
#include "hot/config.h"
#include "types.h"

#include <clang-c/Index.h>

#include <algorithm>
#include <stdexcept>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <regex>
#include <atomic>
#include <memory>
#include <mutex>
#include <set>
#include <cstring>
#include <sstream>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

namespace
{

using namespace hotc::ast;

// Splits the spelling of a C array type into the element type and the extents, for example
// "int[2][3]" into "int" and "[2][3]". The extents are the "[...]" groups at the end of the text. An
// element type can have "(" or "<...[...]...>", for example "std::function<void ()>[4]". The tail is
// empty when the type is not an array type.
std::pair<std::string, std::string> split_c_array(const std::string& t)
{
    size_t end = t.size();
    while (end > 0 && t[end - 1] == ']')
    {
        int depth = 0;
        size_t k = end;
        while (k > 0)
        {
            --k;
            if (t[k] == ']')
                ++depth;
            else if (t[k] == '[' && --depth == 0)
                break;
        }
        if (depth != 0)
            return {t, std::string()};
        end = k;
    }
    while (end > 0 && t[end - 1] == ' ')
        --end;
    if (end == t.size() || end == 0)
        return {t, std::string()};
    return {t.substr(0, end), t.substr(t.find('[', end))};
}

// True when the type text is a C array type of a field: "int[256]", "int[2][3]" or an array of
// function pointers such as "void (*[4])(int)". The declaration of the last form needs an alias.
bool is_c_array_type(const std::string& t)
{
    return !split_c_array(t).second.empty() || t.find("(*[") != std::string::npos;
}

// The index of the ")" that ends the first declarator in parentheses at the top level of the
// type text, or npos. The declarator has a "*" or a "&" inside: "int (*)[3]", "void (*)(int)".
size_t paren_declarator_close(const std::string& t)
{
    int angle = 0;
    for (size_t i = 0; i < t.size(); ++i)
    {
        if (t[i] == '<')
            ++angle;
        else if (t[i] == '>' && angle > 0)
            --angle;
        else if (t[i] == '(' && angle == 0 && (i == 0 || t[i - 1] == ' '))
        {
            const size_t close = t.find(')', i);
            const std::string inner = t.substr(i + 1, close == std::string::npos ? std::string::npos : close - i - 1);
            if (close != std::string::npos
                && (inner.find('*') != std::string::npos || inner.find('&') != std::string::npos))
            {
                const size_t bracket = inner.find('[');
                return bracket == std::string::npos ? close : i + 1 + bracket; // before the "[4]" of an array
            }
        }
    }
    return std::string::npos;
}

// True when the type text has a declarator in parentheses at the top level: a pointer to an
// array "int (*)[3]", a function pointer "void (*)(int)" or a member pointer "int (A::*)(int)".
// The name of a field goes inside the parentheses, so the declaration needs an alias.
bool has_paren_declarator(const std::string& t)
{
    return paren_declarator_close(t) != std::string::npos;
}

// The declaration of a parameter or a variable "name" of the type "t". A type with a declarator
// in parentheses gets the name inside the parentheses: "int (*)(int)" gives "int (*op)(int)".
std::string name_in_type(const std::string& t, const std::string& name)
{
    const size_t close = paren_declarator_close(t);
    if (close == std::string::npos)
        return t + " " + name;
    return t.substr(0, close) + name + t.substr(close);
}

// "hot::In<T>" needs sizeof(T). A struct is incomplete in its own member declarations, so a parameter
// of the own struct type (also "T?") goes by "const T&". Another struct is complete before this one
// (a cycle is an error), so it keeps the trait.
void own_struct_in_to_ref(hotc::ast::Param& p, const std::string& cls, const hotc::TypeModel& types)
{
    for (std::string* t : {&p.type, &p.body_type})
    {
        if (t->rfind("hot::In<", 0) != 0 || t->back() != '>')
            continue;
        const std::string inner = t->substr(8, t->size() - 9);
        if (inner == cls || inner == types.optional_head() + cls + ">")
            *t = "const " + inner + "&";
    }
}

// The type of a parameter of an "async" coroutine: by value. The frame of a coroutine must own
// the argument, because the caller can end before the task continues. "const T&" gives "T".
std::string coroutine_param_type(std::string t)
{
    // "hot::In<T>" gives "T": the coroutine owns a copy even when the trait is "const T&".
    if (t.rfind("hot::In<", 0) == 0 && t.back() == '>')
        return t.substr(8, t.size() - 9);
    if (t.size() > 1 && t.back() == '&' && t[t.size() - 2] != '&')
        t.pop_back();
    while (!t.empty() && t.back() == ' ')
        t.pop_back();
    if (t.rfind("const ", 0) == 0 && t.find('*') == std::string::npos)
        t.erase(0, 6);
    return t;
}

// The declaration of a field "name" of the type "t" without the final ";". A type with a
// declarator in parentheses and an array of function pointers go through an alias, as the
// declarator has the name inside.
std::string field_declarator(const std::string& t, const std::string& name)
{
    if (has_paren_declarator(t))
        return "using " + name + "__array_t = " + t + "; " + name + "__array_t " + name;
    const auto [head, tail] = split_c_array(t);
    if (!tail.empty())
        return head + " " + name + tail;
    if (is_c_array_type(t))
        return "using " + name + "__array_t = " + t + "; " + name + "__array_t " + name;
    return t + " " + name;
}

// State of the call in progress. Each thread has its own copy.
thread_local std::string g_script; // the script name, as given by the caller
thread_local hotc::Diagnostics g_diag; // the diagnostics of the call
// The instantiations of the generics of the call: the generated name and the name for messages.
thread_local std::vector<std::pair<std::string, std::string>> g_generic_display;

struct TranslateAbort
{
};

// The C++ default argument of a parameter: " = e", or an empty text. The expression is lowered
// one time, as an initializer (no "this" and no locals). The text is for the first declaration
// of a function only: the slot and the thunk signatures never have it.
// "ps" are the parameters of the function: a default value cannot use them.
std::string default_arg(const hotc::ast::Param& p, const std::vector<hotc::ast::Param>& ps, const hotc::RCtx& host_cx)
{
    if (!p.def)
        return {};
    if (!p.def->lowered)
    {
        hotc::RCtx cx = host_cx; // the copy only when the default is lowered
        cx.allow_this = false;
        cx.in_default = true;
        for (const hotc::ast::Param& q : ps)
            cx.locals.insert(q.name);
        if (p.weak && p.def->expr && std::holds_alternative<hotc::ast::NullExpr>(p.def->expr->v))
        {
            // "[weak] T w = null": the empty weak_ptr. The type is the weak_ptr storage here.
            p.def->cpp = p.type + "()";
        }
        else if (p.def->expr)
        {
            if (p.weak)
                hotc::check_weak_new(p.def->expr, cx, g_diag);
            hotc::lower_expr(p.def->expr, cx, g_diag, p.script_type.empty() ? p.type : p.script_type);
            if (!g_diag.items.empty())
                throw TranslateAbort{};
            p.def->cpp = hotc::ast::print(*p.def->expr);
        }
        p.def->lowered = true;
    }
    return p.def->cpp.empty() ? std::string() : " = " + p.def->cpp;
}

// The part of a C++ name for a unit. Optimized AOT code names the exported forwarders of a unit
// with it ("hot_fn_<unit>__<symbol>", "hot_mv_<unit>__<name>"). The form is injective: a letter or
// a digit stays, "_" becomes "_U" and another byte becomes "_" and two hex digits ("/" is "_2F").
// So two unit names give two C++ names, and the part has no "__".
// "C__value(args)" and "C__value_kept(args)" of a value object (HOT-159, inline_value.h). The prefix
// "P" is "C__". "C__value" has references to the arguments: the storage calls the builder at once.
// "C__value_kept" has copies (hot::kept_value_args): "x = new C(x.n)" reads "x" before it dies.
std::string value_builders(const std::string& P)
{
    return "template <class... __A>\n[[maybe_unused]] HOT_HIDDEN static auto " + P
        + "value(__A&&... __a)\n{\n    return [&__a...](void* __mem) { return " + P
        + "build_value(__mem, std::forward<__A>(__a)...); };\n}\n"
        + "template <class... __A>\n[[maybe_unused]] HOT_HIDDEN static auto " + P
        + "value_kept(__A&&... __a)\n{\n    return [__k = hot::kept_value_args<__A...>(std::forward<__A>(__a)...)](void* __mem) mutable {\n"
        + "        return std::apply([__mem](auto&&... __x) { return " + P
        + "build_value(__mem, std::forward<decltype(__x)>(__x)...); }, std::move(__k));\n    };\n}\n";
}

std::string unit_symbol(const std::string& unit)
{
    static const char* const kHex = "0123456789ABCDEF";
    std::string r;
    for (const char ch : unit)
    {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c))
            r += ch;
        else if (c == '_')
            r += "_U";
        else
            r += std::string("_") + kHex[c >> 4] + kHex[c & 15];
    }
    return r;
}

// A static method or a free function after the lowering. The lowering runs one time (for the
// checks). The text of the definition and of the prototype come from this record.
//  - owner: the class that declares the function; empty for a free function.
//  - symbol: the C++ name ("Owner__s_F" or "hot_fn_F"). A call of the function uses it.
//  - where: the name for the trace frame ("C.F" or "F").
//  - ret: the C++ return type ("void" when the function returns nothing).
//  - params: the parameters without default values, "T a, U b". It is empty for no parameter.
//    It has no "__self": a static method has no object.
//  - params_def: the same with the default values, for the first declaration.
//  - body: the lowered statements, with the trace lines. It is null for a raw body.
//  - method: the function in the AST. The text of a raw body is "method->body".
struct LoweredStatic
{
    std::string owner;
    std::string symbol;
    std::string where;
    std::string ret;
    std::string params;
    std::string params_def;
    std::shared_ptr<hotc::ast::Emitter> body;
    const hotc::ast::Method* method = nullptr;
};

// Checks the signature of the entry function "main". The allowed forms are "void main()", "int main()",
// "void main(Span<std.string> args)" and "int main(Span<std.string> args)". "takes_args" and "returns_int" tell
// which one it is. The result is false for any other form.
bool entry_main_shape(const hotc::ast::Method& f, bool& takes_args, bool& returns_int)
{
    takes_args = returns_int = false;
    if (f.is_async || f.ret_ref || f.ret_value || !f.op.empty())
        return false;
    if (f.ret == "int32_t")
        returns_int = true;
    else if (!f.ret.empty() && f.ret != "void")
        return false;
    if (f.params.empty())
        return true;
    if (f.params.size() != 1)
        return false;
    const hotc::ast::Param& p = f.params.front();
    std::string type;
    for (char c : p.type)
        if (!std::isspace(static_cast<unsigned char>(c)))
            type += c;
    if (type != "std::string[]" || p.mode != hotc::ast::ParamMode::Plain || p.def || p.weak || p.value)
        return false;
    takes_args = true;
    return true;
}

// The name of the synthetic struct that holds the module variables (module state block).
const std::string kModuleName = hotc::kModuleClassName;

[[noreturn]] void fail(int line, const std::string& msg)
{
    g_diag.add_line(line, msg);
    throw TranslateAbort{};
}

// An error at a byte offset of the script. The diagnostic has a line and a column.
// True when the two trees have the same structure: the arguments and the marks. "heads" compares the
// head path of the root too. The positions and the spelling of the source do not count.
bool same_tree(const hotc::ast::TypeRef& a, const hotc::ast::TypeRef& b, bool heads = true)
{
    if (a.kind != b.kind || a.has_args != b.has_args || a.mode != b.mode || (heads && a.path != b.path)
        || a.args.size() != b.args.size() || a.marks.size() != b.marks.size())
        return false;
    for (size_t i = 0; i < a.marks.size(); ++i)
        if (a.marks[i].kind != b.marks[i].kind || a.marks[i].text != b.marks[i].text)
            return false;
    for (size_t i = 0; i < a.args.size(); ++i)
        if (!same_tree(a.args[i], b.args[i]))
            return false;
    return true;
}

[[noreturn]] void fail_at(const hotc::LineMap& map, uint32_t pos, const std::string& msg)
{
    g_diag.add(pos, map, msg);
    throw TranslateAbort{};
}

// The C++ attributes of a method (cpp_attrs.h, design 15:61). "after": the attributes that go after
// the ")" of the declaration. The others go before it. A string argument keeps its script escapes.
std::string cpp_attr_text(const hotc::ast::Method& m, bool after)
{
    std::string r;
    for (const hotc::ast::FieldTag& a : m.cpp_attrs)
        if (const hotc::CppAttr* c = hotc::find_cpp_attr(a.name); c && c->after_params == after)
        {
            std::string args;
            for (const std::string& x : a.args)
                args += (args.empty() ? "\"" : ", \"") + x + "\"";
            const std::string t = "[[" + std::string(c->cpp) + (args.empty() ? "" : "(" + args + ")") + "]]";
            r += after ? " " + t : t + " ";
        }
    return r;
}

// ---- class constants (gap G01). The parser moves "static const T Name = v;" of class C to the
// module constants as "C__Name" with the owner C. This step gives each use that name:
// "C.Name" anywhere, and a bare "Name" in C or in a script child of C. A parameter or a local with
// the name hides the constant in its function. A private constant is for C only. A protected
// constant is for C and its children.
// The same step resolves the static fields and the static properties (gap G23). A static field is
// a module variable "C__Name" of the owner module ("foreign_vars": the ones of the imports). A
// static property read is a call "C.get_Name()". A write statement ("C.Name = e", "C.Name op= e",
// "C.Name++") is a call "C.set_Name(...)". Another write of a static property is an error.
void resolve_class_consts(hotc::ast::Script& sc, const std::vector<const hotc::ast::Field*>& foreign_vars,
    const hotc::LineMap& map)
{
    using namespace hotc::ast;
    struct ConstRef
    {
        std::string owner, full;
        Access access = Access::Public;
        const Property* prop = nullptr; // a static property, else a constant or a static field
    };
    std::map<std::string, std::map<std::string, ConstRef>> by_class; // class -> short name -> constant
    auto add = [&](const std::string& owner, const std::string& n, ConstRef ref, uint32_t pos)
    {
        if (!by_class[owner].emplace(n, std::move(ref)).second)
            fail_at(map, pos, "'" + n + "' is declared twice in '" + owner + "'");
    };
    for (const Field& f : sc.consts)
        if (!f.owner.empty())
            add(f.owner, f.name.substr(f.owner.size() + 2), {f.owner, f.name, f.access}, f.pos);
    for (const Field& f : sc.vars)
        if (!f.owner.empty())
            add(f.owner, f.name.substr(f.owner.size() + 2), {f.owner, f.name, f.access}, f.pos);
    for (const Field* f : foreign_vars)
        if (!f->owner.empty())
            add(f->owner, f->name.substr(f->owner.size() + 2), {f->owner, f->name, f->access}, f->pos);
    for (const ClassDef& c : sc.classes)
        for (const Property& p : c.sprops)
            add(c.name, p.name, {c.name, c.name + "__" + p.name, p.access, &p}, p.pos);
    if (by_class.empty())
        return;
    std::map<std::string, const ClassDef*> classes;
    for (const ClassDef& c : sc.classes)
        classes.emplace(c.name, &c);
    for (const ClassDef& c : sc.classes)
    {
        auto it = by_class.find(c.name);
        if (it == by_class.end() || !c.foreign_unit.empty())
            continue;
        for (const auto& [n, ref] : it->second)
        {
            bool dup = false;
            for (const Field& f : c.fields)
                dup = dup || f.name == n;
            for (const Method& m : c.methods)
                dup = dup || m.name == n;
            for (const Method& m : c.statics)
                dup = dup || m.name == n;
            for (const Property& p : c.props)
                dup = dup || p.name == n;
            if (dup && ref.prop)
                fail_at(map, ref.prop->pos, "'" + n + "' is declared twice in '" + c.name + "'");
            if (dup)
                for (const std::vector<Field>* list : {&sc.consts, &sc.vars})
                    for (const Field& f : *list)
                        if (f.name == ref.full)
                            fail_at(map, f.pos, "'" + n + "' is declared twice in '" + c.name + "'");
        }
    }
    // True when "cls" is "owner" or a script child of it.
    auto derives = [&](const ClassDef* cls, const std::string& owner)
    {
        for (int guard = 0; cls && guard < 64; ++guard)
        {
            if (cls->name == owner)
                return true;
            auto it = classes.find(cls->base);
            cls = it == classes.end() ? nullptr : it->second;
        }
        return false;
    };
    auto find_const = [&](const std::string& cls, const std::string& n) -> const ConstRef*
    {
        auto it = by_class.find(cls);
        if (it == by_class.end())
            return nullptr;
        auto jt = it->second.find(n);
        return jt == it->second.end() ? nullptr : &jt->second;
    };
    // The rewrite of the names in one function. "cls" is the class of the function, or null.
    auto rewrite = [&](const ClassDef* cls, const std::vector<Param>* params, auto&& visit_all)
    {
        std::set<std::string> hidden; // the parameters and the locals of the function
        if (params)
            for (const Param& p : *params)
                hidden.insert(p.name);
        auto collect_e = [&](const Expr& e)
        {
            if (auto* l = std::get_if<LambdaExpr>(&e.v))
                for (const Param& p : l->params)
                    hidden.insert(p.name);
        };
        auto collect_s = [&](const Stmt& s)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&s.v))
            {
                hidden.insert(d->name);
                hidden.insert(d->names.begin(), d->names.end());
            }
            else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
            {
                hidden.insert(fo->name);
                hidden.insert(fo->names.begin(), fo->names.end());
            }
        };
        visit_all(collect_e, collect_s);
        // The constant, the static field or the static property that the name "n" gives, or null.
        // "used" is the count of the parts that the reference takes.
        auto lookup = [&](NameExpr* n, size_t& used) -> const ConstRef*
        {
            if (!n || n->parts.empty())
                return nullptr;
            const ConstRef* ref = nullptr;
            used = 1;
            if (n->parts.size() >= 2 && classes.count(n->parts[0]))
            {
                ref = find_const(n->parts[0], n->parts[1]);
                used = 2;
            }
            if (!ref && cls && !hidden.count(n->parts[0]))
            {
                used = 1;
                const ClassDef* c = cls;
                for (int guard = 0; c && !ref && guard < 64; ++guard)
                {
                    ref = find_const(c->name, n->parts[0]);
                    if (ref && ref->access == Access::Private && c != cls)
                        ref = nullptr;
                    auto it = classes.find(c->base);
                    c = it == classes.end() ? nullptr : it->second;
                }
            }
            if (!ref)
                return nullptr;
            const std::string what = "'" + ref->owner + "." + ref->full.substr(ref->owner.size() + 2) + "'";
            if (ref->access == Access::Private && !(cls && cls->name == ref->owner))
                fail_at(map, n->pos, what + " is private");
            if (ref->access == Access::Protected && !derives(cls, ref->owner))
                fail_at(map, n->pos, what + " is protected");
            return ref;
        };
        auto what_of = [](const ConstRef& r) { return "'" + r.owner + "." + r.prop->name + "'"; };
        // "C.accessor(args)", then the rest of the parts of "n" as a member chain.
        auto accessor_call = [&](const ConstRef& r, bool is_get, std::vector<ExprP> args, const NameExpr& n, size_t used)
        {
            if (is_get ? !r.prop->has_get : !r.prop->has_set)
                fail_at(map, n.pos, what_of(r) + (is_get ? " has no 'get'" : " has no 'set'"));
            CallExpr call;
            call.callee = make_expr(NameExpr{{r.owner, (is_get ? "get_" : "set_") + r.prop->name}, "", {}, false, n.pos});
            call.args = std::move(args);
            call.pos = n.pos;
            ExprP e = make_expr(std::move(call));
            for (size_t i = used; i < n.parts.size(); ++i)
                e = make_expr(MemberExpr{std::move(e), n.parts[i], n.pos});
            return e;
        };
        // The static property that the target of a write gives, or null.
        auto write_target = [&](const Expr& e, ExprP*& target, std::string& op, bool& inc) -> const ConstRef*
        {
            static const std::set<std::string> ops = {"=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>="};
            target = nullptr;
            if (auto* b = std::get_if<BinaryExpr>(&e.v); b && ops.count(b->op))
            {
                target = const_cast<ExprP*>(&b->lhs);
                op = b->op.substr(0, b->op.size() - 1);
                inc = false;
            }
            else if (auto* u = std::get_if<UnaryExpr>(&e.v); u && (u->op == "++" || u->op == "--"))
            {
                target = const_cast<ExprP*>(&u->operand);
                op = u->op.substr(0, 1);
                inc = true;
            }
            if (!target || !*target)
                return nullptr;
            size_t used = 0;
            auto* n = std::get_if<NameExpr>(&(*target)->v);
            NameExpr probe = n ? NameExpr{n->parts, "", {}, false, n->pos} : NameExpr{};
            const ConstRef* r = n ? lookup(&probe, used) : nullptr;
            return r && r->prop && used == n->parts.size() ? r : nullptr;
        };
        auto on_s = [&](const Stmt& cs)
        {
            auto* es = std::get_if<ExprStmt>(&cs.v);
            if (!es || !es->expr)
                return;
            ExprP* target = nullptr;
            std::string op;
            bool inc = false;
            const ConstRef* r = write_target(*es->expr, target, op, inc);
            if (!r)
                return;
            Expr& e = const_cast<Expr&>(*es->expr);
            const NameExpr& tn = std::get<NameExpr>((*target)->v);
            const NameExpr n{tn.parts, "", {}, false, tn.pos};
            ExprP value;
            if (inc)
                value = make_expr(NumberExpr{"1", n.pos});
            else
                value = std::move(const_cast<ExprP&>(std::get<BinaryExpr>(e.v).rhs));
            if (!op.empty())
            {
                BinaryExpr b;
                b.op = op;
                b.lhs = accessor_call(*r, true, {}, n, n.parts.size());
                b.rhs = inc ? std::move(value) : make_expr(ParenExpr{std::move(value), n.pos});
                b.pos = n.pos;
                value = make_expr(std::move(b));
            }
            std::vector<ExprP> args;
            args.push_back(std::move(value));
            ExprP call = accessor_call(*r, false, std::move(args), n, n.parts.size());
            e.v = std::move(call->v);
        };
        auto on_e = [&](const Expr& ce)
        {
            ExprP* target = nullptr;
            std::string op;
            bool inc = false;
            if (const ConstRef* r = write_target(ce, target, op, inc))
                fail_at(map, pos_of(**target), "a write of the static property " + what_of(*r) + " must be a statement");
            // The walk is read-only. The name node belongs to the script AST, which this step edits.
            auto* n = const_cast<NameExpr*>(std::get_if<NameExpr>(&ce.v));
            size_t used = 1;
            const ConstRef* ref = lookup(n, used);
            if (!ref)
                return;
            if (ref->prop)
            {
                ExprP call = accessor_call(*ref, true, {}, *n, used);
                const_cast<Expr&>(ce).v = std::move(call->v);
                return;
            }
            n->parts.erase(n->parts.begin(), n->parts.begin() + used);
            n->parts.insert(n->parts.begin(), ref->full);
            if (n->part_pos.size() >= used)
                n->part_pos.erase(n->part_pos.begin() + 1, n->part_pos.begin() + used);
        };
        visit_all(on_e, on_s);
    };
    auto run_block = [&](const ClassDef* cls, const std::vector<Param>* params, std::vector<const BlockStmt*> blocks,
                         std::vector<const ExprP*> exprs)
    {
        if (params)
            for (const Param& p : *params)
                if (p.def)
                    exprs.push_back(&p.def->expr);
        rewrite(cls, params,
            [&](auto& fe, auto& fs)
            {
                auto w = hotc::walk::make_walker(fe, fs);
                for (const BlockStmt* b : blocks)
                    w.block(*b);
                for (const ExprP* e : exprs)
                    w.expr(*e);
            });
    };
    for (Field& f : sc.consts)
    {
        auto it = classes.find(f.owner);
        run_block(it == classes.end() ? nullptr : it->second, nullptr, {}, {&f.init});
    }
    for (StaticAssert& a : sc.static_asserts)
    {
        auto it = classes.find(a.owner);
        for (ExprP& e : a.args)
            run_block(it == classes.end() ? nullptr : it->second, nullptr, {}, {&e});
    }
    for (const Field& f : sc.vars)
        run_block(nullptr, nullptr, {}, {&f.init});
    for (const Method& m : sc.fns)
        run_block(nullptr, &m.params, {&m.body}, {});
    for (const Method& m : sc.var_hooks)
        run_block(nullptr, &m.params, {&m.body}, {});
    for (const ClassDef& c : sc.classes)
    {
        for (const Field& f : c.fields)
            run_block(&c, nullptr, {}, {&f.init});
        for (const Property& p : c.props)
        {
            std::vector<const BlockStmt*> bs;
            if (p.get_body)
                bs.push_back(&*p.get_body);
            if (p.set_body)
                bs.push_back(&*p.set_body);
            run_block(&c, nullptr, bs, {&p.init});
        }
        for (const std::vector<Method>* list : {&c.methods, &c.statics, &c.dtors})
            for (const Method& m : *list)
                run_block(&c, &m.params, {&m.body}, {});
        for (const Ctor& k : c.ctors)
        {
            std::vector<const ExprP*> es;
            for (const ExprP& a : k.base_args)
                es.push_back(&a);
            run_block(&c, &k.params, {&k.body}, es);
        }
    }
}

// The C++ storage of a "[weak] T" field or parameter (task 38): a weak_ptr of the shared handle.
// A type without a std::shared_ptr handle is an error.
std::string weak_storage_or_fail(
    const hotc::TypeModel& types, const hotc::LineMap& map, uint32_t pos, const std::string& type)
{
    if (types.is_script_interface(type))
        fail_at(map, pos, hotc::interface_attribute_error("weak", hotc::script_type_text(type)));
    std::string w = types.weak_storage(type);
    if (w.empty())
        fail_at(map, pos, hotc::weak_handle_error(hotc::script_type_text(type)));
    return w;
}

std::string cpp_type_or_fail(const hotc::TypeModel& types, const hotc::LineMap& map, uint32_t pos,
    const std::string& type, hotc::TypeModel::StorageUse use);

// The C++ storage of a "C" (a bare script class) field, parameter or return: hot::CellValue or
// hot::InlineValue. A type that is not a script class with a shared handle is an error.
std::string value_storage_or_fail(const hotc::TypeModel& types, const hotc::LineMap& map, uint32_t pos,
    const std::string& type, hotc::TypeModel::StorageUse use = hotc::TypeModel::StorageUse::Local)
{
    std::string v = types.value_storage(type, use);
    if (v.empty() && types.is_handle_value(type)) // the same storage as "$T"
        return cpp_type_or_fail(types, map, pos, "$" + type, hotc::TypeModel::StorageUse::Field);
    if (v.empty())
        fail_at(map, pos, "a value of a script class needs a std::shared_ptr handle: '" + hotc::script_type_text(type) + "'");
    return v;
}

// The C++ type of a script type text, by cpp_storage(). An error of the mapping stops the translation.
std::string cpp_type_or_fail(const hotc::TypeModel& types, const hotc::LineMap& map, uint32_t pos,
    const std::string& type, hotc::TypeModel::StorageUse use)
{
    std::string error;
    std::string r = types.cpp_storage(type, use, &error);
    if (!error.empty())
        fail_at(map, pos, error);
    return r;
}

// The C++ type of a field or a module variable: "[weak]" and box first, else cpp_storage().
std::string field_type_or_fail(const hotc::TypeModel& types, const hotc::LineMap& map, const hotc::ast::Field& f)
{
    if (f.weak)
        return weak_storage_or_fail(types, map, f.pos, f.type);
    if (f.value)
        return value_storage_or_fail(types, map, f.pos, f.type, hotc::TypeModel::StorageUse::Field);
    return cpp_type_or_fail(types, map, f.pos, f.type, hotc::TypeModel::StorageUse::Field);
}

// The C++ type of a parameter in the slot: "[weak]" and box first, else cpp_storage().
std::string param_type_or_fail(const hotc::TypeModel& types, const hotc::LineMap& map, uint32_t pos,
    const std::string& type, bool weak, bool value, bool byval)
{
    if (weak)
        return weak_storage_or_fail(types, map, pos, type);
    if (value && !byval && !types.value_object_shell(type).empty())
        return types.value_object_shell(type) + "&"; // "in Value<C>" of a value object: the object (HOT-159)
    if (value) // a box: a "[byval]" copy
        return value_storage_or_fail(types, map, pos, type);
    // "[byval] T x" is a copy: the storage of a local, so a handle goes by value too.
    return cpp_type_or_fail(types, map, pos, type,
        byval ? hotc::TypeModel::StorageUse::Local : hotc::TypeModel::StorageUse::Param);
}

// The C++ type of a return: box first, else cpp_storage().
std::string ret_type_or_fail(
    const hotc::TypeModel& types, const hotc::LineMap& map, uint32_t pos, const std::string& type, bool value)
{
    if (value)
        return value_storage_or_fail(types, map, pos, type);
    return cpp_type_or_fail(types, map, pos, type, hotc::TypeModel::StorageUse::Return);
}

// A "[weak] T x = null" field keeps no initializer: an empty weak_ptr is null.
void drop_weak_null_init(hotc::ast::Field& f)
{
    if (f.weak && f.init && std::holds_alternative<hotc::ast::NullExpr>(f.init->v))
    {
        f.init = nullptr;
        f.has_init = false;
    }
}

// Parses the script: the structure, the method bodies and the field initializers.
// True if the text "s" has the word "this" that is not the object of a member access ("this.x" or
// "this->x") or of a dereference ("*this"). A comment and a string literal do not count.
bool has_bare_this(std::string_view s)
{
    const auto word = [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; };
    for (size_t i = 0; i < s.size(); ++i)
    {
        const char ch = s[i];
        if (ch == '/' && i + 1 < s.size() && (s[i + 1] == '/' || s[i + 1] == '*'))
        {
            i = s[i + 1] == '/' ? s.find('\n', i) : s.find("*/", i + 2);
            if (i == std::string_view::npos)
                return false;
            if (s[i] == '*')
                ++i;
            continue;
        }
        if (ch == '"' || ch == '\'')
        {
            for (++i; i < s.size() && s[i] != ch; ++i)
                if (s[i] == '\\')
                    ++i;
            continue;
        }
        if (s.compare(i, 4, "this") != 0 || (i > 0 && word(s[i - 1])) || (i + 4 < s.size() && word(s[i + 4])))
            continue;
        size_t k = i; // "*this" is the object, not a handle
        while (k > 0 && std::isspace(static_cast<unsigned char>(s[k - 1])))
            --k;
        if (k > 0 && s[k - 1] == '*')
            continue;
        size_t j = i + 4;
        while (j < s.size() && std::isspace(static_cast<unsigned char>(s[j])))
            ++j;
        if (j < s.size() && (s[j] == '.' || s.compare(j, 2, "->") == 0))
            continue;
        return true;
    }
    return false;
}

// The decision of the class for std::enable_shared_from_this needs "this" as a handle. A text scan
// of the bodies gives it before the lowering, so an importer gets the value of the owner unit.
bool has_bare_this(const ClassDef& c, const std::string& text, uint32_t origin)
{
    const auto in = [&](Span sp)
    {
        return sp.begin >= origin && sp.end > sp.begin && sp.end - origin <= text.size()
            && has_bare_this(std::string_view(text).substr(sp.begin - origin, sp.end - sp.begin));
    };
    for (const Method& m : c.methods)
        if (in(m.body_span))
            return true;
    for (const Method& m : c.dtors)
        if (in(m.body_span))
            return true;
    for (const hotc::ast::Ctor& k : c.ctors)
        if (in(k.body_span))
            return true;
    for (const hotc::ast::Property& pr : c.props)
        if (in(pr.get_span) || in(pr.set_span))
            return true;
    for (const Field& f : c.fields)
        if (in(f.init_span))
            return true;
    return false;
}

// The names of the classes of an import that lost a member in a lenient parse. The error is in the
// class body and outside the body of a kept member. A call of a member of such a class gets no ref:
// a lost overload could leave the other overload as a wrong target. "positions" are the offsets of
// the errors, "origin" is the base of the text.
std::vector<std::string> lost_classes(
    const Script& sc, const std::string& text, uint32_t origin, const std::vector<uint32_t>& positions)
{
    std::vector<std::string> out;
    for (const uint32_t gpos : positions)
    {
        if (gpos < origin || gpos - origin > text.size())
            continue;
        const size_t err = gpos - origin;
        const hotc::ast::ClassDef* owner = nullptr;
        for (const ClassDef& c : sc.classes)
            if (c.pos >= origin && c.pos - origin <= err && (!owner || c.pos > owner->pos))
                owner = &c;
        if (!owner)
            continue;
        // The error must be inside the class body. An error after the closing brace belongs to a
        // later class that the parser dropped.
        const size_t open = text.find('{', owner->pos - origin);
        if (open == std::string::npos)
            continue;
        if (err > open)
        {
            size_t close = open;
            for (int depth = 0; close < text.size(); ++close)
            {
                const char ch = text[close];
                if (ch == '"' || ch == '\'')
                {
                    for (++close; close < text.size() && text[close] != ch && text[close] != '\n'; ++close)
                        if (text[close] == '\\')
                            ++close;
                }
                else if (ch == '/' && close + 1 < text.size() && text[close + 1] == '/')
                {
                    while (close < text.size() && text[close] != '\n')
                        ++close;
                }
                else if (ch == '/' && close + 1 < text.size() && text[close + 1] == '*')
                {
                    const size_t end = text.find("*/", close + 2);
                    close = end == std::string::npos ? text.size() : end + 1;
                }
                else if (ch == '{')
                    ++depth;
                else if (ch == '}' && --depth == 0)
                    break;
            }
            // An error after the closing brace belongs to a later declaration that the parser
            // dropped. If no declaration starts between, a member swallowed the closing brace: the
            // error belongs to the class.
            if (err > close)
            {
                const std::string_view gap = std::string_view(text).substr(close + 1, err - close - 1);
                bool later = false;
                for (const char* kw : {"class", "struct", "interface", "enum", "using", "namespace", "["})
                    later = later || gap.find(kw) != std::string_view::npos;
                if (later)
                    continue;
            }
        }
        // An error inside the body of a kept member drops only a statement: no member is lost.
        {
            bool in_kept = false;
            auto in_span = [&](Span sp)
            { in_kept = in_kept || (sp.end > sp.begin && sp.begin >= origin && err >= sp.begin - origin && err <= sp.end - origin); };
            for (const Method& m : owner->methods)
                in_span(m.body_span);
            for (const Method& m : owner->statics)
                in_span(m.body_span);
            for (const Method& m : owner->dtors)
                in_span(m.body_span);
            for (const hotc::ast::Ctor& k : owner->ctors)
                in_span(k.body_span);
            for (const hotc::ast::Property& pr : owner->props)
            {
                in_span(pr.get_span);
                in_span(pr.set_span);
            }
            for (const hotc::ast::Property& pr : owner->sprops)
            {
                in_span(pr.get_span);
                in_span(pr.set_span);
            }
            for (const Field& f : owner->fields)
                in_span(f.init_span);
            for (const Field& f : owner->svars)
                in_span(f.init_span);
            if (in_kept)
                continue;
        }
        // The text scan of the member name is not safe (an attribute, an open body). The whole
        // class is lost.
        // The base chain too: the call of an inherited overload through the class can resolve to a
        // base, when the lost member hid it.
        for (const ClassDef* c = owner; c;)
        {
            if (std::find(out.begin(), out.end(), c->name) == out.end())
                out.push_back(c->name);
            if (c->base.empty())
                break;
            const ClassDef* next = nullptr;
            for (const ClassDef& k : sc.classes)
                if (k.name == c->base && k.name != c->name)
                    next = &k;
            if (!next && std::find(out.begin(), out.end(), c->base) == out.end())
                out.push_back(c->base); // a base in another script: the caller gives no file
            c = next;
            if (c && std::find(out.begin(), out.end(), c->name) != out.end())
                break;
        }
    }
    return out;
}

// The parser reports all syntax errors in source order. Any error stops the translation.
// "lenient_diag" (not null): the errors of the parse go into it as text, and the parse does not stop
// the translation. The recovered declarations stay.
Script parse_structure(const std::string& text, uint32_t origin, const hotc::LineMap& map,
    std::string_view host_array_tpl, std::string* lenient_diag = nullptr, std::vector<uint32_t>* lenient_pos = nullptr)
{
    const size_t before = g_diag.items.size();
    Script sc = hotc::parse_script_array(text, map, g_diag, host_array_tpl, origin);
    g_generic_display.insert(g_generic_display.end(), sc.generic_display.begin(), sc.generic_display.end());
    if (lenient_diag && g_diag.items.size() > before)
    {
        hotc::Diagnostics own;
        own.items.assign(g_diag.items.begin() + before, g_diag.items.end());
        g_diag.items.resize(before);
        if (lenient_pos)
            for (const hotc::Diag& dg : own.items)
                lenient_pos->push_back(dg.pos);
        *lenient_diag = own.format(g_script);
    }
    if (!g_diag.items.empty())
        throw TranslateAbort{};
    for (ClassDef& c : sc.classes)
        c.bare_this = !c.is_value && has_bare_this(c, text, origin);
    return sc;
}

// The template of "T[N]" (the internal "$T" form of std_ns.h) for the Array entry: the default entry gives
// kDefaultArrayTpl.
std::string array_tpl_of(const hotc::StdEntry& entry)
{
    return hotc::std_from_user(entry.text, {"T", "N"});
}

// Sets the entries of one file in "entries", in order. "err" (not null) reports a member that
// comes twice in the file.
void apply_file_entries(hotc::StdEntries& entries, const Script& file,
    const std::function<void(uint32_t, const std::string&)>& err = {})
{
    std::set<std::string> seen;
    for (const ModuleAttrs& m : file.module_attrs)
        for (const StdEntryAttr& a : m.entries)
        {
            const auto it = std::find(hotc::kStdTypesNames.begin(), hotc::kStdTypesNames.end(), a.member);
            if (it == hotc::kStdTypesNames.end())
                continue; // the parser reports it
            if (!seen.insert(a.member).second && err)
                err(a.pos, "the entry StdTypes." + a.member + " is given twice in one file");
            hotc::StdEntry& e = entries.entry[static_cast<size_t>(it - hotc::kStdTypesNames.begin())];
            e.text = a.type;
            e.type = a.tree;
            e.header = a.header;
            e.pos = a.pos;
            e.from_user = true;
        }
}

// The recorded writes and calls of one script function, for the alias guard of a parameter (HOT-174).
struct FnEntry
{
    std::string unit, owner, name; // empty unit: the main script; empty owner: a module function
    hotc::FnFacts facts;
};
struct ScriptFacts
{
    std::vector<FnEntry> fns;
    std::map<std::string, std::string> vars; // the module variables: name and type
};

// The interface text of one module (modules step 1): the declarations that importers see or copy.
// A class has no body, so a body change of a class keeps the text. A struct has its bodies. The order is the source order:
// a field order change changes the layout and the text. An importer copies the module aliases, the
// namespaces and each class and struct, also a private one. So the text has them too. A private
// enum, constant, variable or function is not in it. "text" is the parsed text of the module: the
// spans of the constant values point into it.
// "info" (not null) gets the fine data of the interface (hot::IfaceInfo). Each line of the text
// goes into the shape or into the entry of one member name. The shape gets more parts, which are
// not in the text: the script interfaces, the stubs and the module attributes. When a case is not
// clear, the part goes into the shape: that gives more recompiles, never fewer.
// Each function of a class or of the module also gives a hash of its FnFacts: a body edit that
// changes the writes or the calls changes the interface. "facts" (not null) gets the FnFacts.
std::string module_interface(const Script& sc, const std::string& text, uint32_t origin,
    hot::IfaceInfo* info = nullptr, ScriptFacts* facts = nullptr)
{
    std::map<std::string, std::string> vars;
    for (const Field& v : sc.vars)
        vars.emplace(v.name, v.type);
    auto span = [&](Span sp)
    { return sp.begin >= origin && sp.end > sp.begin && sp.end - origin <= text.size() ? text.substr(sp.begin - origin, sp.end - sp.begin) : std::string(); };
    // The code texts that an importer copies and compiles (IfaceInfo::copied_names): the struct
    // lines, the parameter defaults, the field initializers, the "base(...)" arguments, the
    // constant and enum values, the aliases and the stub texts. They can name a member of the unit.
    std::string copied;
    // A parameter has its mode, its script type and its default text: an importer copies the
    // function and calls it with the default.
    auto params = [&](const std::vector<hotc::ast::Param>& ps)
    {
        std::string o;
        for (const hotc::ast::Param& p : ps)
        {
            o += (o.empty() ? "" : ", ") + std::to_string(static_cast<int>(p.mode)) + " " + p.type + " " + p.name;
            if (!p.script_type.empty())
                o += " [" + p.script_type + "]";
            if (p.def)
            {
                o += " = " + span(p.def->span);
                copied += span(p.def->span) + "\n";
            }
        }
        return o;
    };
    auto access = [](hotc::ast::Access a)
    { return a == hotc::ast::Access::Private ? "private " : a == hotc::ast::Access::Protected ? "protected " : "public "; };
    // An importer copies a struct with the bodies of its members (see the import of a struct), so
    // the interface of a struct has the bodies. A class keeps them in its own module.
    auto body = [&](bool copied, Span sp) { return copied ? " { " + span(sp) + " }" : std::string(); };
    auto method = [&](const char* kind, const Method& m, bool copied)
    {
        std::string o = std::string("  ") + access(m.access) + kind;
        if (m.is_virtual || m.is_abstract || !m.vslot_owner.empty())
            o += "virtual ";
        if (m.is_override)
            o += "override ";
        if (m.is_abstract)
            o += "abstract ";
        if (m.is_async)
            o += "async ";
        return o + m.ret + " " + m.name + "(" + params(m.params) + ")" + (m.is_const ? " const" : "")
            + body(copied, m.body_span) + "\n";
    };
    std::string o;
    // The fine data: the shape text and the lines of each member name.
    std::string shape;
    std::map<std::string, std::string> member_lines;
    bool in_struct = false; // a struct line is a copied code text
    auto to_shape = [&](const std::string& line)
    {
        o += line;
        shape += line;
        if (in_struct)
            copied += line;
    };
    // "owner" is the class name, or empty for a module member. The line goes into the text once.
    auto to_member = [&](const std::string& key, const std::string& owner, const std::string& line)
    {
        o += line;
        member_lines[key] += owner + "::" + line;
    };
    // A method with a script name other than its C++ name has an entry under each name.
    auto method_keys = [](const Method& m)
    {
        std::vector<std::string> keys{m.name};
        if (m.written_name() != m.name)
            keys.push_back(m.written_name());
        return keys;
    };
    // "hashed" is false for a struct: the interface text has its bodies.
    auto fn_facts = [&](const std::string& owner, const std::string& name, const std::vector<std::string>& keys,
                        const std::vector<hotc::ast::Param>& ps, const hotc::ast::BlockStmt& b, bool hashed,
                        bool ref_return = false)
    {
        hotc::FnFacts f = hotc::collect_fn_facts(ps, b, ref_return);
        if (hashed)
        {
            std::string t = hotc::fn_facts_text(f);
            // The type of a written module variable: a change of it changes the alias answer.
            std::set<std::string> roots = f.own;
            for (const auto& call : f.own_calls)
                roots.insert(call.first);
            for (const std::string& n : roots)
                if (auto it = vars.find(n); it != vars.end())
                    t += n + ':' + it->second + ';';
            const std::string line = "  #" + std::to_string(hot::hash_text(t)) + "\n";
            o += line;
            for (const std::string& k : keys)
                member_lines[k] += owner + "::" + line;
        }
        if (facts)
            facts->fns.push_back({"", owner, name, std::move(f)});
    };
    for (const hotc::ast::UsingNs& u : sc.using_ns)
        to_shape("using namespace " + u.name + "\n");
    for (const hotc::ast::TypeAlias& a : sc.aliases)
    {
        to_shape("using " + a.name + " = " + a.resolved + "\n");
        copied += a.resolved + "\n";
    }
    for (const hotc::ast::EnumDef& e : sc.enums)
    {
        if (e.is_private)
            continue;
        std::string line = std::string(e.is_flags ? "[Flags] " : "") + "enum " + e.name + " : " + e.underlying + " {";
        for (const hotc::ast::Enumerator& it : e.items)
        {
            line += " " + it.name + (it.has_value ? " = " + span(it.value_span) : std::string()) + ",";
            if (it.has_value)
                copied += span(it.value_span) + "\n";
        }
        to_shape(line + " }\n");
    }
    for (const ClassDef& c : sc.classes)
    {
        // The parent link, the fields and the virtual slots: a child in another module needs them.
        // An importer copies a struct in full: each line of a struct is in the shape. The header of a
        // class is in the shape: the importer copies the shell, which has the parent and the bases.
        std::string head = std::string(c.is_private ? "private " : "")
            + (c.is_value ? "struct " : c.is_abstract ? "abstract class " : c.is_sealed ? "sealed class " : "class ") + c.name + " : " + c.base;
        for (const std::string& i : c.interfaces)
            head += ", " + i;
        in_struct = c.is_value;
        to_shape(head + " {\n");
        // The shell of the class derives from std::enable_shared_from_this (see ClassDef::bare_this).
        if (c.bare_this)
            to_shape("  shares this\n");
        auto member = [&](const std::string& key, const std::string& line)
        {
            if (c.is_value)
                to_shape(line);
            else
                to_member(key, c.name, line);
        };
        for (const Field& f : c.fields)
        {
            copied += span(f.init_span) + "\n";
            member(f.name, std::string("  ") + access(f.access) + "field " + (f.weak ? "weak " : "") + f.type + " " + f.name
                + (span(f.init_span).empty() ? std::string() : " = " + span(f.init_span)) + "\n");
        }
        for (const hotc::ast::Property& pr : c.props)
            member(pr.name, std::string("  ") + access(pr.access) + "prop " + pr.type + " " + pr.name + body(c.is_value, pr.get_span) + body(c.is_value, pr.set_span) + "\n");
        // A static property has no line in the text: its entry holds the type and the accessors.
        for (const hotc::ast::Property& pr : c.sprops)
            if (pr.access != hotc::ast::Access::Private)
                member_lines[pr.name] += c.name + "::sprop " + pr.type + " " + pr.name + body(c.is_value, pr.get_span) + body(c.is_value, pr.set_span) + "\n";
        // The alias guard of an importer walks the fields of a class by its name: the entry "Name#fields"
        // changes when the field set changes (HOT-174). It is fine data only. The text has the fields.
        if (!c.is_value)
        {
            std::string set;
            for (const Field& f : c.fields)
                set += "i " + f.name + ":" + f.type + (f.weak ? "~" : "") + "\n";
            for (const auto* ps : {&c.props, &c.sprops})
                for (const hotc::ast::Property& pr : *ps)
                    set += (pr.is_static ? "s " : "i ") + pr.name + ":" + pr.type + "\n";
            member_lines[c.name + "#fields"] += set;
        }
        for (const hotc::ast::Ctor& k : c.ctors)
        {
            // The "base(...)" arguments are part of the interface: a child in another module runs them.
            std::string base;
            if (k.has_base_call && k.raw)
                base = " : base(" + k.raw_base_args + ")";
            else if (k.has_base_call)
            {
                base = " : base(";
                for (size_t i = 0; i < k.base_args.size(); ++i)
                    base += (i ? ", " : "") + hotc::ast::print(*k.base_args[i]);
                base += ")";
            }
            for (const hotc::ast::Ctor::BaseInit& b : k.base_inits)
            {
                if (b.exprs.empty())
                    continue;
                base += (base.empty() ? " : base<" : ", base<") + hotc::ast::render(b.type) + ">(";
                for (size_t i = 0; i < b.exprs.size(); ++i)
                    base += (i ? ", " : "") + hotc::ast::print(*b.exprs[i]);
                base += ")";
            }
            copied += base + "\n";
            member(c.name, std::string("  ") + access(k.access) + "ctor(" + params(k.params) + ")" + base
                + body(c.is_value, k.body_span) + "\n");
        }
        // A virtual, override, abstract or operator member sets the shell (its native overrides and
        // its operator members) or the slot family. It is in the shape.
        auto add_method = [&](const char* kind, const Method& m)
        {
            const std::string line = method(kind, m, c.is_value);
            if (c.is_value || m.is_virtual || m.is_abstract || m.is_override || !m.vslot_owner.empty() || !m.op.empty())
            {
                to_shape(line);
                return;
            }
            const std::vector<std::string> keys = method_keys(m);
            o += line;
            for (const std::string& k : keys)
                member_lines[k] += c.name + "::" + line;
        };
        for (const Method& m : c.methods)
            add_method("", m);
        for (const Method& m : c.statics)
            add_method("static ", m);
        for (const std::vector<Method>* ms : {&c.methods, &c.statics})
            for (const Method& m : *ms)
                if (!m.is_abstract)
                    fn_facts(c.name, m.written_name(), method_keys(m), m.params, m.body, !c.is_value,
                        m.ret_ref || hotc::ast::is_ref_return_text(m.ret));
        for (const hotc::ast::Ctor& k : c.ctors)
            fn_facts(c.name, c.name, {c.name}, k.params, k.body, !c.is_value);
        std::vector<hotc::ast::Param> value(1);
        value[0].name = "value";
        for (const std::vector<hotc::ast::Property>* ps : {&c.props, &c.sprops})
            for (const hotc::ast::Property& pr : *ps)
                if (pr.set_body)
                    fn_facts(c.name, "set_" + pr.name, {pr.name}, value, *pr.set_body, !c.is_value);
        to_shape("}\n");
        in_struct = false;
    }
    for (const Field& f : sc.consts)
        if (f.access != hotc::ast::Access::Private)
        {
            copied += span(f.init_span) + "\n";
            to_shape("const " + f.type + " " + f.name + " = " + span(f.init_span) + "\n");
        }
    for (const Field& f : sc.vars)
        if (f.access != hotc::ast::Access::Private)
        {
            to_member(f.name, "", "var " + f.type + " " + f.name + "\n");
            // A static field "C__v" is also an entry under "v": an importer names "C" and "v", not "C__v".
            if (!f.owner.empty())
                member_lines[f.name.substr(f.owner.size() + 2)] += "::var " + f.type + " " + f.name + "\n";
        }
    for (const Method& f : sc.fns)
        if (f.access != hotc::ast::Access::Private && f.name != "main")
        {
            const std::string line = "fn " + f.ret + " " + f.name + "(" + params(f.params) + ")\n";
            o += line;
            for (const std::string& k : method_keys(f))
                member_lines[k] += "::" + line;
        }
    for (const Method& f : sc.fns)
        if (f.name != "main")
            fn_facts("", f.written_name(), method_keys(f), f.params, f.body, true, f.ret_ref || hotc::ast::is_ref_return_text(f.ret));
    if (facts)
        facts->vars = std::move(vars);
    if (!info)
        return o;
    // The parts that are not in the text. A script interface: an importer that implements it or
    // calls it uses its slots. A stub and a module attribute list: the importer merges them.
    for (const hotc::ast::InterfaceDef& d : sc.interfaces)
    {
        shape += "interface " + d.name + " {\n";
        for (const Method& m : d.methods)
            shape += method("", m, false);
        shape += "}\n";
    }
    for (const Stub& st : sc.stubs)
    {
        shape += "stub " + st.name + " " + std::to_string(st.is_native) + std::to_string(st.is_value)
            + std::to_string(st.derived) + std::to_string(st.is_self) + std::to_string(st.is_struct)
            + std::to_string(st.checked_index) + std::to_string(st.nonnull) + std::to_string(st.is_attribute)
            + (st.bare ? " bare" : "") + (st.ptr_args ? " ptr_args" : "");
        for (const std::string* t : {&st.handle, &st.default_handle, &st.weak_handle, &st.factory, &st.raw_pointer, &st.weak_source,
                 &st.intrusive_add, &st.intrusive_release, &st.cpp_prelude, &st.cpp_overrides})
        {
            shape += " [" + std::to_string(t->size()) + ":" + *t + "]";
            copied += *t + "\n";
        }
        for (const std::string& a : st.attrs)
            shape += " " + a;
        shape += "\n";
    }
    for (const Stub& st : sc.attribute_classes)
        shape += "attribute " + st.name + "\n";
    for (const hotc::ast::ModuleAttrs& m : sc.module_attrs)
    {
        shape += "attrs";
        for (const hotc::ast::StdEntryAttr& e : m.entries)
            shape += " entry " + e.member + " [" + e.type + "] [" + e.header + "]";
        shape += "\n";
    }
    hot::IfaceInfo r;
    r.known = true;
    r.hash = 0; // the caller sets the iface_hash of the text
    r.shape = hot::hash_text(shape);
    for (const auto& [name, lines] : member_lines)
        r.members.push_back({hot::iface_name_hash(name), hot::hash_text(lines)});
    std::sort(r.members.begin(), r.members.end(),
        [](const hot::IfaceMember& a, const hot::IfaceMember& b) { return a.name < b.name; });
    // Two names with one hash give one entry: the decl mixes both.
    std::vector<hot::IfaceMember> joined;
    for (const hot::IfaceMember& m : r.members)
        if (!joined.empty() && joined.back().name == m.name)
            joined.back().decl = hot::hash_mix(joined.back().decl, m.decl);
        else
            joined.push_back(m);
    r.members = std::move(joined);
    r.names = hot::iface_name_set(o);
    r.copied_names = hot::iface_name_set(copied);
    *info = std::move(r);
    return o;
}

// The import view of a parsed imported script (hotc::import_view). "text" is the parsed text: the
// first byte has the position "origin". The view has these parts:
//   - the file text with the masked bodies removed: each other byte, each comment and each
//     declaration of the file is in it;
//   - the interface text: it has the facts that the parse gets from a body (ClassDef::bare_this);
//   - the module attributes, the generic names and the array template of the parse;
//   - the offset, the line and the column of each item that keeps its position in the importer
//     output, or in its warnings: the structs, the enums, the constants, the aliases, the
//     static_asserts, the chunks, the stubs, the interfaces and the module attribute lists.
// A masked range is a body that the importer drops: a method, a constructor, a destructor or an
// accessor of a class, or a free function. A pinned position in a range keeps the range.
hotc::ImportView import_view_of(
    const Script& sc, const std::string& text, uint32_t origin, const hotc::LineMap& map, std::string_view array_tpl)
{
    std::vector<std::pair<uint32_t, uint32_t>> spans;
    auto mask = [&](Span sp)
    {
        // An absent body has the span 0..0. A real body starts after its "{".
        if (!(sp.begin > origin && sp.end >= sp.begin && sp.end - origin <= text.size()))
            return;
        // The range also has the "{" and the white space before it and before the body: an
        // edit can put the "{" on its own line.
        size_t b = sp.begin;
        auto blank = [&](char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r'; };
        while (b > origin && blank(text[b - 1 - origin]))
            --b;
        if (b > origin && text[b - 1 - origin] == '{')
        {
            --b;
            while (b > origin && blank(text[b - 1 - origin]))
                --b;
        }
        spans.emplace_back(static_cast<uint32_t>(b), static_cast<uint32_t>(sp.end));
    };
    for (const ClassDef& c : sc.classes)
    {
        if (c.is_value)
            continue;
        for (const Method& m : c.methods)
            mask(m.body_span);
        for (const Method& m : c.statics)
            mask(m.body_span);
        for (const Method& m : c.dtors)
            mask(m.body_span);
        for (const hotc::ast::Ctor& k : c.ctors)
            mask(k.body_span);
        for (const hotc::ast::Property& pr : c.props)
        {
            mask(pr.get_span);
            mask(pr.set_span);
        }
    }
    for (const Method& f : sc.fns)
        mask(f.body_span);

    std::string pins;
    std::vector<uint32_t> pinned;
    auto pin = [&](const char* tag, uint32_t pos, int line)
    {
        pinned.push_back(pos);
        const uint32_t rel = pos >= origin ? pos - origin : 0;
        pins += std::string(tag) + " " + std::to_string(rel) + " " + std::to_string(map.line(pos)) + ":"
            + std::to_string(map.col(pos)) + " " + std::to_string(line) + "\n";
    };
    for (const ClassDef& c : sc.classes)
    {
        if (c.is_value)
            pin("struct", c.pos, c.line);
        for (const Field& f : c.consts)
            pin("class-const", f.pos, f.line);
        for (const Field& f : c.svars)
            pin("class-var", f.pos, f.line);
        for (const hotc::ast::TypeAlias& a : c.aliases)
            pin("class-alias", a.pos, a.line);
        for (const hotc::ast::StaticAssert& a : c.static_asserts)
            pin("class-assert", a.pos, a.line);
    }
    for (const hotc::ast::EnumDef& e : sc.enums)
        pin("enum", e.pos, e.line);
    for (const Field& f : sc.consts)
        pin("const", f.pos, f.line);
    for (const hotc::ast::TypeAlias& a : sc.aliases)
        pin("alias", a.pos, a.line);
    for (const hotc::ast::StaticAssert& a : sc.static_asserts)
        pin("assert", a.pos, a.line);
    for (const Script::Chunk& ch : sc.chunks)
        pin("chunk", ch.pos, ch.line);
    for (const Stub& st : sc.stubs)
        pin("stub", st.pos, st.line);
    for (const Stub& st : sc.attribute_classes)
        pin("attribute-class", st.pos, st.line);
    for (const hotc::ast::InterfaceDef& d : sc.interfaces)
        pin("interface", d.pos, d.line);
    for (const hotc::ast::ModuleAttrs& m : sc.module_attrs)
        pin("attrs", m.pos, m.line);

    // The ranges in text order. Two instantiations of one generic have the same range. A range in
    // a range joins it. A range with a pinned position is not masked.
    std::sort(spans.begin(), spans.end());
    std::vector<std::pair<uint32_t, uint32_t>> merged;
    for (const auto& s : spans)
    {
        if (!merged.empty() && s.first < merged.back().second)
            merged.back().second = std::max(merged.back().second, s.second);
        else if (!merged.empty() && s == merged.back())
            continue;
        else
            merged.push_back(s);
    }
    merged.erase(std::remove_if(merged.begin(), merged.end(),
                     [&](const std::pair<uint32_t, uint32_t>& s)
                     {
                         return std::any_of(pinned.begin(), pinned.end(),
                             [&](uint32_t p) { return p >= s.first && p < s.second; });
                     }),
        merged.end());

    std::string v = "hot-import-view 1\n";
    hotc::ImportView out;
    size_t at = origin;
    auto chunk = [&](size_t end)
    {
        v += std::to_string(end - at) + ":" + text.substr(at - origin, end - at) + "\n";
    };
    for (const auto& [b, e] : merged)
    {
        chunk(b);
        v += "<masked>\n";
        out.masked.push_back(b - origin);
        out.masked.push_back(e - origin);
        at = e;
    }
    chunk(origin + text.size());
    v += "interface\n" + module_interface(sc, text, origin);
    v += "pins\n" + pins;
    v += "array " + std::string(array_tpl) + "\n";
    for (const hotc::ast::ModuleAttrs& m : sc.module_attrs)
    {
        v += "attrs";
        for (const hotc::ast::StdEntryAttr& e : m.entries)
            v += " entry " + e.member + " [" + e.type + "] [" + e.header + "]";
        v += "\n";
    }
    for (const std::string& g : sc.generic_names)
        v += "generic " + g + "\n";
    for (const auto& [a, b] : sc.generic_display)
        v += "instance " + a + " " + b + "\n";
    out.hash = hotc::text_hash(v);
    return out;
}

// ----------------------------------------------------------------- libclang
std::string cxs(CXString s)
{
    std::string r = clang_getCString(s) ? clang_getCString(s) : "";
    clang_disposeString(s);
    return r;
}

template <class F> void visit(CXCursor c, F&& f)
{
    auto tramp = [](CXCursor cur, CXCursor, CXClientData d) -> CXChildVisitResult
    { return (*static_cast<std::remove_reference_t<F>*>(d))(cur); };
    clang_visitChildren(c, tramp, &f);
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

struct NativeVirtual
{
    std::string name, ret, owner;
    std::vector<std::string> param_names; // from the declaration; "argN" when it has none
    std::string from; // the direct native base of the script class that gives the virtual
    std::vector<std::string> ptypes;
    // The canonical (fully qualified) parameter types. They match an override in a derived native
    // class that spells a type in another way, for example "Urho3D::StringHash" and "StringHash".
    std::vector<std::string> canon;
    // The Hot++ forms of the parameters and the result (cpp_form.h). The parse has no stubs (the
    // bases cache has no stubs in its key): the forms use an empty type model. A reader maps them
    // again with hotc::with_model and the model of the script.
    struct
    {
        std::vector<hotc::ast::TypeRef> params;
        hotc::ast::TypeRef result;
        bool ok = false; // false for the pattern of a class template: its types are names of parameters
    } forms;
    bool is_const = false, pure = false, final_ = false, no_except = false;
    bool host = false; // a cpp_prelude text of the host overrides it in the shell (cpp_overrides)
    bool prot = false; // a protected member: only the shell can call the native implementation
    std::string key() const
    {
        std::string k = name + "(";
        for (const auto& p : ptypes)
            k += key_norm(p) + ",";
        return k + ")" + (is_const ? "const" : "");
    }
    std::string text() const
    {
        std::string k = name + "(";
        for (size_t i = 0; i < ptypes.size(); ++i)
            k += (i ? ", " : "") + ptypes[i];
        return k + ")";
    }
};

struct BaseInfo
{
    std::string name;
    std::vector<NativeVirtual> virtuals;
    // The names of the public and protected members of the class and of its bases: methods,
    // fields and static members. A bare name in a script class can name one of them.
    std::set<std::string> members;
    bool virtual_dtor = false;
    int ctor_kind = 0; // the constructor argument: 0 none, 1 std::string, 2 const char*
    bool default_ctor = false;
    bool any_ctor = false; // the class declares a constructor
    bool final_cls = false; // the class is "final": no class can derive from it
    bool too_deep = false; // the chain of bases has more than 32 levels (a recursive template)
    // The public bases of the class and of its bases, as C++ names. A type record lists them (design 15:111).
    std::vector<std::string> bases;
    bool walk_public = true; // the walk: the path from the class to the current base is public
};

// The class that a base specifier names. The type declaration is the right one for a template
// base: it is the instance (Tmpl<int>), not the template pattern.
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

// What the headers say about a type. "known" is false when libclang cannot name the type.
// The facts come from C++ traits that the probe file evaluates (see facts_text).
struct TypeFacts
{
    bool known = false;
    bool is_class = false, copy = false, nothrow_move = false, polymorphic = false, final_ = false;
    bool plain = false; // trivially copyable and standard layout
    bool arrow = false; // a pointer, or a type with operator->
    bool esft = false; // a base is std::enable_shared_from_this<X>
    bool is_enum = false; // the type is an enumeration
    bool is_union = false; // the type is a union
    bool shared_like = false; // a shared pointer (the form of hot::is_handle), also through an alias
    bool no_default_ctor = false; // a complete class that is not abstract and has no usable constructor without arguments
    bool stub_handle = false; // a specialization of a stub handle template (FactReq::handle_templates)
    std::map<std::string, bool> members; // for each asked name: "&T::name" is valid
};
using FactMap = std::map<std::string, TypeFacts>;

// The question for one type: the type text and the member names to look for.
struct FactReq
{
    std::string type;
    std::vector<std::string> members;
    // The stub handle templates: TypeFacts::stub_handle tells if the type is a specialization of one.
    std::vector<std::string> handle_templates{};
};

// The direct bases of each native class, by qualified name, in declaration order.
using Hierarchy = std::map<std::string, std::vector<std::string>>;
// Headers that exist only in the file system of the host: path and text.
using VirtualFiles = std::vector<std::pair<std::string, std::string>>;

// The qualified name of a declaration: the namespaces and the classes, joined with "::".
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

} // namespace

namespace hotc
{
uint32_t find_word(const std::string& text, uint32_t from, const std::string& name);
} // namespace hotc

namespace
{

// ----------------------------------------------------------------- emitter
struct Out
{
    std::string s;
    int lines = 0;
    std::vector<hotc::SourceSegment> segs; // in the order of writing
    // A part of the interface header of AOT code (TranslateResult::iface_header): the text
    // "before", the text of "s" from "begin" to "end", then the text "after".
    struct Piece
    {
        std::string before;
        size_t begin = 0, end = 0;
        std::string after;
    };
    std::vector<Piece> pieces; // an insert moves the ranges, as it moves the segments
    void w(const std::string& t)
    {
        s += t;
        lines += static_cast<int>(std::count(t.begin(), t.end(), '\n'));
    }
    // Writes the text of an emitter and records its segments. "script" is the script text. A
    // leaf that is not the same text as the script at its position is a rewritten name (for
    // example "int32_t" for "int"): its script range is the name at the position.
    void w_emitted(const hotc::ast::Emitter& em, const std::string& script)
    {
        const uint32_t base = static_cast<uint32_t>(s.size());
        for (const auto& g : em.segments())
        {
            if (g.pos >= script.size())
                continue;
            const std::string_view gen(em.text().data() + g.gen_begin, g.gen_len);
            hotc::SourceSegment seg;
            seg.gen_begin = base + g.gen_begin;
            seg.gen_len = g.gen_len;
            seg.script_begin = g.pos;
            if (g.pos + g.gen_len <= script.size() && script.compare(g.pos, g.gen_len, gen) == 0)
            {
                seg.script_len = g.gen_len;
            }
            else
            {
                size_t e = g.pos;
                while (e < script.size() && (std::isalnum(static_cast<unsigned char>(script[e])) || script[e] == '_'))
                    ++e;
                seg.script_len = static_cast<uint32_t>(std::max<size_t>(e - g.pos, 1));
                // Equal lengths mean the same text. A different text of the same length (for
                // example "st->" for "this") gets no segment.
                if (seg.script_len == seg.gen_len)
                    continue;
            }
            segs.push_back(seg);
        }
        w(em.text());
    }
    // Records a segment for a declared name in "head", the text that w() writes next. The name
    // "gen_name" in the head comes from the word "script_name" at or after "script_from" in the
    // script. Returns the end of the name in the script and in the head, for the next name.
    // Nothing is recorded when a name is not found. The text of the output does not change.
    std::pair<size_t, size_t> name_segment(const std::string& head, size_t head_from, const std::string& gen_name,
        const std::string& script, size_t script_from, const std::string& script_name)
    {
        if (script_from >= script.size())
            return {script_from, head_from};
        const size_t g = hotc::find_word(head, static_cast<uint32_t>(head_from), gen_name);
        const size_t p = hotc::find_word(script, static_cast<uint32_t>(script_from), script_name);
        if (gen_name.empty() || script_name.empty() || head.compare(g, gen_name.size(), gen_name) != 0
            || script.compare(p, script_name.size(), script_name) != 0)
            return {script_from, head_from};
        segs.push_back({static_cast<uint32_t>(p), static_cast<uint32_t>(script_name.size()),
            static_cast<uint32_t>(s.size() + g), static_cast<uint32_t>(gen_name.size())});
        return {p + script_name.size(), g + gen_name.size()};
    }
    // Records the segments of a function head: the name and the parameter names (design 10.1).
    // The search for the name starts at "head_from". A member head skips "State::" this way.
    void head_segments(const std::string& head, const std::string& sym, const hotc::ast::Method& m,
        const std::string& script, size_t head_from = 0)
    {
        if (m.pos == 0)
            return;
        auto [sp, gp] = name_segment(head, head_from, sym, script, m.pos, m.written_name());
        if (gp == head_from)
            return;
        for (const auto& prm : m.params)
            std::tie(sp, gp) = name_segment(head, gp, prm.name, script, sp, prm.name);
    }
    // Inserts text inside a line. The segments after the place move.
    void insert(size_t at, const std::string& t)
    {
        s.insert(at, t);
        for (auto& g : segs)
            if (g.gen_begin >= at)
                g.gen_begin += static_cast<uint32_t>(t.size());
        for (Piece& p : pieces)
        {
            if (p.begin >= at && p.begin != p.end)
                p.begin += t.size();
            if (p.end > at)
                p.end += t.size();
        }
    }
};

// The text of the cpp_prelude lines of a class. "$T" is the receiving C++ class, "$B" is its
// direct C++ base and "$N" is the name of the script class. Each line has an indent of four spaces.
std::string prelude_block(
    const std::vector<std::string>& texts, const std::string& self, const std::string& base, const std::string& name)
{
    std::string out;
    for (const std::string& raw : texts)
    {
        std::string text;
        for (size_t i = 0; i < raw.size(); ++i)
        {
            if (raw[i] == '$' && i + 1 < raw.size() && (raw[i + 1] == 'T' || raw[i + 1] == 'B' || raw[i + 1] == 'N'))
            {
                text += raw[i + 1] == 'T' ? self : raw[i + 1] == 'B' ? base : name;
                ++i;
            }
            else
                text += raw[i];
        }
        for (size_t b = 0; b <= text.size();)
        {
            size_t nl = text.find('\n', b);
            if (nl == std::string::npos)
                nl = text.size();
            if (nl > b)
                out += "    " + text.substr(b, nl - b) + "\n";
            b = nl + 1;
        }
    }
    return out;
}

std::string esc(const std::string& f)
{
    std::string r;
    for (char c : f)
    {
        if (c == '\\' || c == '"')
            r += '\\';
        r += c;
    }
    return r;
}

std::string str_join(const std::vector<std::string>& v, const char* sep)
{
    std::string r;
    for (size_t i = 0; i < v.size(); ++i)
        r += (i ? sep : "") + v[i];
    return r;
}

using hotc::RCtx;

// The last part of a qualified name: "game::Player" gives "Player".
std::string last_component(const std::string& q)
{
    const size_t p = q.rfind("::");
    return p == std::string::npos ? q : q.substr(p + 2);
}

// The name of a function for the stale call log: "Cls::name" or "Cls::name(types)".
std::string body_what(const std::string& cn, const Method& m)
{
    std::string what = cn + "::" + m.name;
    if (!m.overrides_virtual)
        return what;
    what += "(";
    for (size_t i = 0; i < m.params.size(); ++i)
        what += (i ? ", " : "") + m.params[i].type;
    return what + ")";
}

// ------------------------------------------------------------------ script types
// Keeps the types as the script writes them. The translator rewrites "type" to the C++ storage
// type later. The type-directed lowering (lower.h) reads the script types. A type that is
// already set stays.
void snapshot_types(ClassDef& cd)
{
    auto keep = [](std::string& dst, const std::string& src)
    {
        if (dst.empty())
            dst = src;
    };
    for (Field& f : cd.fields)
        keep(f.script_type, f.type);
    for (Property& p : cd.props)
        keep(p.script_type, p.type);
    auto params = [&](std::vector<Param>& ps)
    {
        for (Param& p : ps)
            keep(p.script_type, p.type);
    };
    for (Method& m : cd.methods)
    {
        keep(m.script_ret, m.ret);
        params(m.params);
    }
    for (Method& m : cd.statics)
    {
        keep(m.script_ret, m.ret);
        params(m.params);
    }
    for (hotc::ast::Ctor& c : cd.ctors)
        params(c.params);
}

// ------------------------------------------------------------------ properties
// Changes each property into script members:
//  - An auto property gets the hidden field "__p_Name". The field keeps the initializer.
//    The state migration treats it as a normal field.
//  - Each accessor becomes a script fn: "Type get_Name()" and "void set_Name(Type value)".
//    The body of an auto accessor reads or writes the hidden field.
// The property stays in cd.props. The lowering pass uses it to rewrite reads and writes.
void desugar_props(ClassDef& cd, const hotc::LineMap& map)
{
    std::set<std::string> prop_names;
    for (const Property& p : cd.props)
    {
        if (!prop_names.insert(p.name).second)
            fail_at(map, p.pos, "property '" + p.name + "' is declared twice");
        for (const Field& f : cd.fields)
            if (f.name == p.name)
                fail_at(map, p.pos, "'" + p.name + "' is a field and a property");
        for (const Method& m : cd.methods)
        {
            if (m.name == p.name)
                fail_at(map, p.pos, "'" + p.name + "' is a method and a property");
            for (const char* word : {"get", "set"})
                if (m.name == std::string(word) + "_" + p.name)
                    fail_at(map, m.pos,
                        "method '" + m.name + "' collides with the '" + word + "' accessor of property '" + p.name
                            + "'");
        }
    }
    for (Property& p : cd.props)
    {
        const std::string hidden = "__p_" + p.name;
        auto this_hidden = [&] { return make_expr(MemberExpr{make_expr(ThisExpr{p.pos}), hidden, p.pos}); };
        if (p.is_auto())
        {
            Field f;
            f.name = hidden;
            f.type = p.type;
            f.type_tree = p.type_tree;
            f.init = std::move(p.init);
            f.init_span = p.init_span;
            f.has_init = p.has_init;
            f.access = Access::Private;
            f.line = p.line;
            f.pos = p.pos;
            cd.fields.push_back(std::move(f));
        }
        auto accessor = [&](bool is_get)
        {
            Method m;
            m.access = is_get ? p.get_access : p.set_access;
            m.name = (is_get ? "get_" : "set_") + p.name;
            m.ret = is_get ? p.type : std::string();
            if (is_get)
                m.ret_tree = p.type_tree;
            if (!is_get)
            {
                m.params.push_back({"value", p.type});
                m.params.back().type_tree = p.type_tree;
            }
            m.pos = is_get ? p.get_pos : p.set_pos;
            m.line = m.end_line = map.line(m.pos);
            m.end_pos = m.pos;
            std::optional<BlockStmt>& body = is_get ? p.get_body : p.set_body;
            if (body)
            {
                m.body = std::move(*body); // the optional keeps a value: the accessor is custom
            }
            else if (is_get)
            {
                m.body.stmts.push_back(make_stmt(ReturnStmt{this_hidden(), m.pos}));
            }
            else
            {
                BinaryExpr b;
                b.op = "=";
                b.lhs = this_hidden();
                b.rhs = make_expr(NameExpr{{"value"}, "", {}, false, m.pos});
                b.pos = m.pos;
                m.body.stmts.push_back(make_stmt(ExprStmt{make_expr(std::move(b)), m.pos}));
            }
            cd.methods.push_back(std::move(m));
        };
        if (p.has_get)
            accessor(true);
        if (p.has_set)
            accessor(false);
    }
    snapshot_types(cd);
}

// ------------------------------------------------------------------ driver
struct Slot
{
    std::string id; // "Tick", "TakeDamage_f", "heal"
    const NativeVirtual* nv = nullptr;
    // An override (native slot) or a function (script slot). It is null for an un-overridden
    // native slot, or for a defunct script slot (a function of an earlier generation that the source lacks).
    const Method* impl = nullptr;
    int intro_gen = 0; // script functions only
    int index = -1; // the slot number of a script slot, else -1
    bool native() const { return nv != nullptr; }
    bool defunct() const { return !native() && !impl; }
};

std::string mangle_type(const std::string& t)
{
    std::string n = norm(t);
    bool ptr = n.find('*') != std::string::npos;
    std::string core;
    for (size_t i = 0; i < n.size(); ++i)
    {
        if (n[i] == '&' || n[i] == '*')
            continue;
        core += n[i];
    }
    for (const char* q : {"const", "volatile"})
    {
        size_t p = core.find(q);
        if (p == 0)
            core = core.substr(std::string(q).size());
    }
    static const std::map<std::string, std::string> builtin = {
        {"float", "f"},
        {"double", "d"},
        {"int", "i"},
        {"bool", "b"},
        {"unsigned", "u"},
        {"unsignedint", "u"},
        {"char", "c"},
        {"long", "l"},
        {"longlong", "ll"},
        {"short", "s"},
        {"void", "v"},
        {"int8_t", "i8"},
        {"uint8_t", "u8"},
        {"int16_t", "i16"},
        {"uint16_t", "u16"},
        {"int32_t", "i"},
        {"uint32_t", "u"},
        {"int64_t", "i64"},
        {"uint64_t", "u64"},
        {"intptr_t", "ip"},
        {"uintptr_t", "up"},
        {"char16_t", "w"},
    };
    std::string r;
    auto it = builtin.find(core);
    if (it != builtin.end())
    {
        r = it->second;
    }
    else
    {
        size_t p = core.rfind(':');
        std::string last = core.substr(p == std::string::npos ? 0 : p + 1);
        r = last.empty() ? "x" : std::string(1, static_cast<char>(std::toupper(last[0])));
    }
    return ptr ? r + "P" : r;
}

// The argument text of a parameter: an rvalue reference moves with the Move entry.
std::string arg_expr(const hotc::TypeModel& types, const std::string& type, const std::string& name)
{
    std::string n = norm(type);
    if (n.size() > 2 && n.compare(n.size() - 2, 2, "&&") == 0)
        return types.entry_head(hotc::StdTypes::Move) + "(" + name + ")";
    return name;
}

struct Options
{
    std::string input, output;
    // The unit name of the main script (TranslateOptions::unit_name, or the stem of "input").
    std::string unit;
    int gen = 0;
    std::vector<std::string> includes;
    std::string resource_dir; // the Clang resource directory (builtin headers)
    std::string target, sysroot; // the target triple and the sysroot of the parse
    std::string std_version; // the C++ standard of the parse, for example "c++17"
    std::vector<std::string> defines; // the "-D" and "-U" flags of the parse (TranslateOptions::defines)
    bool aot = false; // AOT code: each thunk carries its signature key (see TranslateOptions::aot)
    bool aot_optimized = false; // optimized AOT code (see TranslateOptions::aot_optimized)
    bool export_generation = false; // see TranslateOptions::export_generation
};

struct ManifestEntry
{
    std::string cls, fn;
    int gen;
};

// The slot of a script function, after the native slots. "depth" is the number of script parents of
// its class. "ordinal" is the position of its line among the manifest lines of its class. A pairing
// function gives each pair (depth, block) its own block of kSlotBlock numbers. So a number does not
// depend on the classes that one translation sees.
constexpr size_t kSlotBlock = 16;
constexpr size_t family_slot(size_t depth, size_t ordinal)
{
    const size_t sum = depth + ordinal / kSlotBlock;
    return (sum * (sum + 1) / 2 + depth) * kSlotBlock + ordinal % kSlotBlock;
}
static_assert(family_slot(0, 5) == 5);
static_assert(family_slot(1, 0) == 32);

std::vector<ManifestEntry> read_manifest(const std::string& text)
{
    std::vector<ManifestEntry> v;
    std::istringstream f(text);
    std::string line;
    while (std::getline(f, line))
    {
        std::istringstream ss(line);
        std::string name;
        int gen = 0;
        if (!(ss >> name >> gen))
            continue;
        size_t p = name.find("::");
        if (p == std::string::npos)
            continue;
        v.push_back({name.substr(0, p), name.substr(p + 2), gen});
    }
    return v;
}

// The slot state of the last generation, as translate_impl reads it from slots_in. "mine" has the
// class names of the script. The lines of the other classes go to the new slot file unchanged.
struct SlotsIn
{
    std::vector<ManifestEntry> old_manifest; // the earlier generations and the other classes
    std::map<std::string, std::string> old_sigs; // "Cls::fn" to the signature, for the own classes
    std::map<std::string, std::vector<std::string>> old_fields; // the field names by class
    std::vector<std::string> sig_lines; // the "sig" lines of the other classes
    std::vector<std::string> field_lines; // the "field" lines of the other classes, no duplicate
};

SlotsIn read_slots_in(const std::string& slots_in, const std::set<std::string>& mine, int gen)
{
    SlotsIn r;
    for (auto& e : read_manifest(slots_in))
        if (e.gen < gen || !mine.count(e.cls))
            r.old_manifest.push_back(e);
    // The signature lines "sig Cls::fn Sig" (design 5.3). read_manifest skips them.
    std::istringstream f(slots_in);
    std::string line;
    while (std::getline(f, line))
    {
        if (line.rfind("field ", 0) == 0)
        {
            // "field Cls::name type" (the rename check). The class name can hold "::".
            const size_t fsp = line.find(' ', 6);
            const std::string fname = line.substr(6, fsp == std::string::npos ? std::string::npos : fsp - 6);
            const size_t fp = fname.rfind("::");
            if (fp == std::string::npos)
                continue;
            const std::string fcls = fname.substr(0, fp);
            auto& names = r.old_fields[fcls];
            const std::string fn = fname.substr(fp + 2);
            if (std::find(names.begin(), names.end(), fn) == names.end())
                names.push_back(fn);
            // A class of another script keeps its lines.
            if (!mine.count(fcls) && std::find(r.field_lines.begin(), r.field_lines.end(), line + "\n") == r.field_lines.end())
                r.field_lines.push_back(line + "\n");
            continue;
        }
        if (line.rfind("sig ", 0) != 0)
            continue;
        const size_t sp = line.find(' ', 4);
        if (sp == std::string::npos)
            continue;
        const std::string name = line.substr(4, sp - 4);
        const size_t p = name.find("::");
        if (p == std::string::npos)
            continue;
        if (mine.count(name.substr(0, p)))
            r.old_sigs[name] = line.substr(sp + 1);
        else
            r.sig_lines.push_back(line + "\n"); // a class of another script
    }
    return r;
}

std::string manifest_text(const std::vector<ManifestEntry>& entries)
{
    std::ostringstream mf;
    for (const auto& e : entries)
        mf << e.cls << "::" << e.fn << " " << e.gen << "\n";
    return mf.str();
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

// The identity of a header file: the path, the time of the last change, the size, the inode
// and the time of the last status change (ctime). A file has the hash of its content. An edit
// can set the old time back and keep the size (for example "touch -r", rsync or a restore of a
// backup). Such an edit changes the ctime or the inode, so a difference of these two values
// makes the check read the content. A file that changed lately is always hashed, because the
// ctime has a coarse tick. A missing file has the time -1.
struct FileStamp
{
    std::string path;
    long long mtime_ns = -1;
    long long ctime_ns = -1;
    long long size = -1;
    unsigned long long ino = 0;
    bool hashed = false; // the file is recent: each check reads the content
    unsigned long long hash = 0;
    // The file is in the file system of the host, not on the disk. The fields mtime_ns, ctime_ns,
    // size and ino are not used then. The file is the same when it exists and "version" is the
    // same. The version 0 means unknown: "hashed" is true and each check reads the content.
    bool virt = false;
    uint64_t version = 0;
    // The file is a system header (a standard library header, for example). It is no dependency
    // of the translation that a build system or a host must track.
    bool system = false;
    // The file changed during the parse: the facts can be older than the stamp. Never fresh.
    bool stale = false;
};

// A file is recent when its time is less than this value before the check.
constexpr long long kRecentNs = 2000000000LL;

long long now_ns()
{
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch())
                                      .count());
}

// FNV-1a hash of a text.
unsigned long long hash_text(const std::string& text)
{
    unsigned long long h = 14695981039346656037ULL;
    for (const char c : text)
    {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

// FNV-1a hash of the content of a file.
unsigned long long hash_file(const std::string& path)
{
    unsigned long long h = 14695981039346656037ULL;
    std::ifstream f(path, std::ios::binary);
    char buf[8192];
    while (f.read(buf, sizeof buf) || f.gcount() > 0)
    {
        for (std::streamsize i = 0; i < f.gcount(); ++i)
        {
            h ^= static_cast<unsigned char>(buf[i]);
            h *= 1099511628211ULL;
        }
    }
    return h;
}

// The lookups in the host file system that also try the normal spellings (file_time.h).
using hotc::host_read;
using hotc::host_stat;

// Reads the stamp. The stamp has the hash of the content of an existing file.
// The host file system "fs" (can be null) wins over the disk for the same path.
FileStamp stamp_of(hot::FileSystem* fs, const std::string& path)
{
    FileStamp f;
    f.path = path;
    if (fs)
    {
        const hot::VfsStat vs = host_stat(*fs, path);
        if (vs.exists)
        {
            f.virt = true;
            f.version = vs.version;
            if (vs.version == 0)
            {
                std::string text;
                f.hashed = true;
                f.hash = host_read(*fs, path, text) ? hash_text(text) : 0;
            }
            return f;
        }
    }
    const hotc::FileTimes t = hotc::file_times(path);
    if (t.exists)
    {
        f.mtime_ns = static_cast<long long>(t.mtime_ns);
        f.ctime_ns = static_cast<long long>(t.ctime_ns);
        f.size = static_cast<long long>(t.size);
        f.ino = static_cast<unsigned long long>(t.ino);
        f.hashed = f.mtime_ns > now_ns() - kRecentNs;
        f.hash = hash_file(path);
    }
    return f;
}

// True when the file is the same as at the time of the record. The check reads the content
// when the record is recent, or when the inode or the ctime differ although the time and the
// size are equal. A new ctime with the same content is accepted, and the record learns it.
bool stamp_fresh(hot::FileSystem* fs, FileStamp& rec)
{
    if (rec.stale)
        return false;
    if (rec.virt)
    {
        // A virtual file is the same when the host file system still has it with the same version.
        // The version 0 is unknown, so the content decides.
        if (!fs)
            return false;
        const hot::VfsStat vs = host_stat(*fs, rec.path);
        if (!vs.exists || vs.version != rec.version)
            return false;
        if (rec.version != 0)
            return true;
        std::string text;
        return host_read(*fs, rec.path, text) && hash_text(text) == rec.hash;
    }
    // A file on the disk is hidden when the host file system now has the same path.
    if (fs && host_stat(*fs, rec.path).exists)
        return false;
    long long mtime = -1, ctime = -1, size = -1;
    unsigned long long ino = 0;
    const hotc::FileTimes t = hotc::file_times(rec.path);
    if (t.exists)
    {
        mtime = static_cast<long long>(t.mtime_ns);
        ctime = static_cast<long long>(t.ctime_ns);
        size = static_cast<long long>(t.size);
        ino = static_cast<unsigned long long>(t.ino);
    }
    if (mtime != rec.mtime_ns || size != rec.size)
        return false;
    if (size < 0)
        return true; // the file is still missing
    const bool moved = ctime != rec.ctime_ns || ino != rec.ino;
    if (rec.hashed || moved)
    {
        if (hash_file(rec.path) != rec.hash)
            return false;
        rec.ctime_ns = ctime;
        rec.ino = ino;
        if (mtime <= now_ns() - kRecentNs)
            rec.hashed = false;
    }
    return true;
}

// True when a file time says that a write happened at or after "start". A time later than now
// is not such a sign: a file with a future time must not give a parse on each request. The ctime
// of a write is not in the future, so it still shows a change of that file.
bool time_in_parse(uint64_t time_ns, long long start)
{
    const long long t = static_cast<long long>(time_ns);
    // A time in whole seconds is from a file system with coarse times (FAT: 2 s).
    // shortcut: a file time can be one clock tick (some ms) behind now_ns(). A write in the first
    // tick of the parse is not seen. Read the start time from the file system if that occurs.
    const long long slack = t % 1000000000LL == 0 ? kRecentNs : 0;
    return t >= start - slack && t <= now_ns() + slack;
}

bool disk_changed_in_parse(const std::string& path, long long start)
{
    const hotc::FileTimes t = hotc::file_times(path);
    // A missing file: the parse read it, so a delete happened after that.
    return !t.exists || time_in_parse(t.mtime_ns, start) || time_in_parse(t.ctime_ns, start);
}

// True when the included file of "f" can differ from the text that the parse read.
// "parsed" has the texts of the host files that the parse got.
bool changed_in_parse(hot::FileSystem* fs, const FileStamp& f,
    const std::vector<std::pair<std::string, std::string>>& parsed, long long start)
{
    for (const auto& [path, text] : parsed)
        if (path == f.path)
        {
            if (!f.virt)
                return true;
            if (f.version == 0)
                return f.hash != hash_text(text);
            std::string now;
            return !host_read(*fs, path, now) || now != text;
        }
    return !f.virt && disk_changed_in_parse(f.path, start);
}

// Adds the stamps of the paths that a search of the include dirs tried before it found
// "rel". A new file at one of these paths would hide the file that the parse used.
void add_shadow_stamps(hot::FileSystem* fs, const std::string& rel, const std::vector<std::string>& dirs,
    std::set<std::string>& seen, std::vector<FileStamp>& files, long long start)
{
    for (const auto& d : dirs)
    {
        const std::string cand = d + "/" + rel;
        if (fs && host_stat(*fs, cand).exists)
            return; // the first file that exists
        if (hotc::file_times(cand).exists)
        {
            // A new file that the parse did not include can hide the one that it used.
            if (disk_changed_in_parse(cand, start) && seen.insert(cand).second)
            {
                files.push_back(stamp_of(fs, cand));
                files.back().stale = true;
            }
            return;
        }
        if (seen.insert(cand).second)
            files.push_back(stamp_of(fs, cand));
    }
}

// Adds (directory of "path", name) for each quoted "#include" line of the text of "f". The
// search of a quoted include starts in the directory of the includer. A line in a comment or in
// "#if 0" also counts: that costs one stamp only.
void quoted_includes(
    CXTranslationUnit tu, CXFile f, const std::string& path, std::set<std::pair<std::string, std::string>>& out)
{
    size_t size = 0;
    const char* data = clang_getFileContents(tu, f, &size);
    if (!data)
        return;
    std::string dir = std::filesystem::path(path).parent_path().string();
    if (dir.empty())
        dir = ".";
    const std::string_view text(data, size);
    for (size_t at = 0; at < text.size();)
    {
        const size_t eol = std::min(text.find('\n', at), text.size());
        const std::string_view line = text.substr(at, eol - at);
        at = eol + 1;
        size_t i = line.find_first_not_of(" \t");
        if (i == std::string_view::npos || line[i] != '#')
            continue;
        i = line.find_first_not_of(" \t", i + 1);
        if (i == std::string_view::npos || line.compare(i, 7, "include") != 0)
            continue;
        i = line.find_first_not_of(" \t", i + 7);
        if (i == std::string_view::npos || line[i] != '"')
            continue;
        const size_t close = line.find('"', i + 1);
        if (close == std::string_view::npos)
            continue;
        const std::string name(line.substr(i + 1, close - i - 1));
        if (!std::filesystem::path(name).is_absolute())
            out.emplace(dir, name);
    }
}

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

// Calls "fn(identifier, begin, end)" for each identifier of a type text that is not the part of a
// qualified name after "::" or ".". A bare name of "using ns;" is such an identifier.
template <class F> void for_each_bare_ident(const std::string& t, F fn)
{
    const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (size_t i = 0; i < t.size();)
    {
        if (!word(t[i]))
        {
            ++i;
            continue;
        }
        size_t e = i;
        while (e < t.size() && word(t[e]))
            ++e;
        const bool after_scope = (i >= 2 && t[i - 1] == ':' && t[i - 2] == ':') || (i >= 1 && t[i - 1] == '.');
        if (!after_scope && !std::isdigit(static_cast<unsigned char>(t[i])))
            fn(t.substr(i, e - i), i, e);
        i = e;
    }
}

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
// pointer and may be trivially copyable (a class with a destructor already counts as a holder).
// The answers of a full parse for the walks of the root, kept in the session entry. A reparse
// with a preamble loads the AST lazily, so its first walk of the root is slow. A delta probe
// answers "@decl" and "@code" from this index. The headers are the same (the stamps are equal).
struct ProbeIndex
{
    bool ready = false;
    std::map<std::string, char> declared; // see answer_decl_queries
    struct Decl
    {
        std::string qname, file;
        unsigned offset = 0;
    };
    std::map<std::string, std::vector<Decl>> code; // the declarations of answer_code_queries, by the last name
};

// The class definitions, the typedefs and the aliases with a last name in "last" (all when null).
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

void parse_bases(const std::string& script_probe, const std::string& shared_probe, const std::vector<std::string>& args,
    const std::set<std::string>& names,
    const std::set<std::string>& import_paths, std::map<std::string, BaseInfo>& out, std::vector<FileStamp>& files,
    Hierarchy& hierarchy, const std::vector<FactReq>& reqs, FactMap& facts, const std::vector<std::string>& queries,
    std::map<std::string, std::string>& answers, const VirtualFiles& virtual_files, hot::FileSystem* fs,
    hotc::TuCache* cache, const std::string& key, bool reuse, bool delta, ProbeIndex& index,
    hotc::TranslateTiming* timing, hotc::BodyJob* defer, const std::vector<std::string>& script_classes = {})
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
        struct IncludeCtx
        {
            std::set<std::string>* seen;
            std::set<std::pair<std::string, std::string>>* quoted;
            std::vector<FileStamp>* files;
            hot::FileSystem* fs;
                const std::map<std::string, std::string>* virtual_names;
            CXTranslationUnit tu;
            const std::string* main_path;
        };
        auto on_include = [](CXFile f, CXSourceLocation*, unsigned, CXClientData d)
        {
            auto* v = static_cast<IncludeCtx*>(d);
            std::string path = cxs(clang_getFileName(f));
            // The probe file. Not "depth == 0": with a preamble, libclang gives other depths.
            if (path == *v->main_path)
                return;
            const auto vn = v->virtual_names->find(path);
            if (vn != v->virtual_names->end())
                path = vn->second; // an unsaved file: the stamp uses the path of the file system
            if (v->seen->insert(path).second)
            {
                v->files->push_back(stamp_of(v->fs, path));
                // The start of the file itself tells if the file is a system header.
                v->files->back().system = clang_Location_isInSystemHeader(clang_getLocation(v->tu, f, 1, 1)) != 0;
                // A new file beside a system header is not a usual case: no stamps for it.
                if (!v->files->back().system)
                    quoted_includes(v->tu, f, path, *v->quoted);
            }
        };
        IncludeCtx ctx{&seen, &quoted, &files, fs, &virtual_names, tu, &main_path};
        files.clear();
        clang_getInclusions(tu, on_include, &ctx);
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
        if (keep_unit) // only a kept unit has the slow first walk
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

// FNV-1a over the text without white space. Never 0: 0 means "no hash" in the records.
// shortcut: white space inside a string literal does not count, so "a b" and "ab" are equal; use a lexer if that matters.
static uint64_t token_hash(const std::string& text)
{
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : text)
        if (!std::isspace(c))
            h = (h ^ c) * 1099511628211ull;
    return h ? h : 1;
}

// The tag table of a field (FieldInfo::attributes). "out" gets the arrays. The result is the
// table name for the row, or "nullptr" when the field has no tag. A string argument keeps the
// escapes of the script text, as an alias does, so it is a valid C++ literal.
// "table" is the name of the C++ table. "tags" must not be empty.
std::string emit_tag_table(
    std::string& out, const std::string& table, const std::vector<hotc::ast::FieldTag>& tags)
{
    std::string rows;
    for (size_t i = 0; i < tags.size(); ++i)
    {
        const hotc::ast::FieldTag& t = tags[i];
        std::string args = "nullptr";
        if (!t.args.empty())
        {
            args = table + "_" + std::to_string(i);
            out += "static const char* const " + args + "[] = {";
            for (const std::string& a : t.args)
                out += "\"" + a + "\", ";
            out += "nullptr};\n";
        }
        rows += "{\"" + t.name + "\", " + args + "}, ";
    }
    out += "static const hot::AttributeTag " + table + "[] = {" + rows + "{nullptr, nullptr}};\n";
    return table;
}

std::string emit_field_tags(std::string& out, const std::string& prefix, const hotc::ast::Field& f)
{
    if (f.attributes.empty())
        return "nullptr";
    return emit_tag_table(out, prefix + "attrs_" + f.name, f.attributes);
}

} // namespace

namespace hotc
{

// A vector of these types must move on a reallocation: a copy is a deep copy of the syntax tree.
static_assert(std::is_nothrow_move_constructible_v<hotc::ast::Method>);
static_assert(std::is_nothrow_move_constructible_v<hotc::ast::ClassDef>);
static_assert(std::is_nothrow_move_constructible_v<hotc::ast::Field>);
static_assert(std::is_nothrow_move_constructible_v<hotc::ast::Script>);

// The cache of one key (flags + imports): the base classes and the files that the parse read.
struct TranslatorSession::Impl
{
    struct Entry
    {
        std::mutex mutex; // one parse at a time for the key; other keys parse at the same time
        std::vector<FileStamp> files;
        std::map<std::string, BaseInfo> bases;
        Hierarchy hierarchy;
        FactMap facts;
        std::map<std::string, std::string> queries; // the type queries (S20b); empty: not known
        // All global types of the probe: name -> file name. Valid only when "has_global_types" is set.
        // An absent name has no declaration. The map does not depend on the script classes.
        std::map<std::string, std::string> global_types;
        bool has_global_types = false;
        ProbeIndex index; // the walks of the root for a delta probe
        // The start of the earliest parse that gave facts to the entry (TranslateResult::parse_start_ns).
        int64_t parse_start_ns = 0;
        // Clears all data fields. The caller holds "mutex". If you add a field, add it here.
        void reset()
        {
            files.clear();
            bases.clear();
            hierarchy = {};
            facts.clear();
            queries.clear();
            global_types.clear();
            has_global_types = false;
            index = {};
            parse_start_ns = 0;
        }
    };
    // "mutex" guards only the map. Lock order: an entry first, then the map. Never lock an
    // entry while the map is locked. An entry stays alive while a call holds its pointer.
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<Entry>> entries;
    std::atomic<int> parses{0};
    // The libclang units of the .cpp scripts, kept for the reparse. See hotc::TuCache for the
    // thread rule: a parse takes the unit out, so one thread at a time uses a unit.
    hotc::TuCache tu_cache;
    // The probe units of the native facts (parse_bases), one for each key of "entries". The same
    // rules as "tu_cache". A probe takes its unit under the entry lock.
    hotc::TuCache probe_cache;

    // The import cache (TranslateOptions::import_cache). A value is immutable: a user copies the
    // script before it changes it. "mutex" guards the map and the tick. The least recently used
    // entry goes out at 256 entries.
    struct ImportValue
    {
        std::string text; // the text of the key: a hit compares it, so a hash clash gives no hit
        std::shared_ptr<const Script> script;
        unsigned long long iface_hash = 0;
        hotc::ImportView view;
        ScriptFacts facts;
        // The syntax errors of a lenient parse (TranslateOptions::lenient_imports). A strict lookup
        // never sees such a value: the key of it has the suffix "\0L".
        std::string diag_text;
        std::vector<std::string> lost; // see TranslateResult::import_lost
        uint64_t used = 0;
        // The entry bits and the written heads that the parse sets (map_array_marks). A hit adds them.
        std::array<bool, hotc::kStdTypesCount> entry_used{};
        std::set<std::vector<std::string>> heads;
    };
    static constexpr size_t kImportCacheMax = 256;
    std::mutex import_mutex;
    std::map<std::string, std::shared_ptr<ImportValue>> imports;
    uint64_t import_tick = 0;

    std::shared_ptr<const ImportValue> import_get(const std::string& key, const std::string& text)
    {
        std::lock_guard<std::mutex> lock(import_mutex);
        const auto it = imports.find(key);
        if (it == imports.end() || it->second->text != text)
            return nullptr;
        it->second->used = ++import_tick;
        return it->second;
    }
    void import_put(const std::string& key, std::shared_ptr<ImportValue> v)
    {
        std::lock_guard<std::mutex> lock(import_mutex);
        v->used = ++import_tick;
        imports[key] = std::move(v);
        while (imports.size() > kImportCacheMax)
        {
            auto oldest = imports.begin();
            for (auto it = imports.begin(); it != imports.end(); ++it)
                if (it->second->used < oldest->second->used)
                    oldest = it;
            imports.erase(oldest);
        }
    }
};

TranslatorSession::TranslatorSession()
    : impl_(new Impl)
{
}
TranslatorSession::~TranslatorSession() = default;

int TranslatorSession::parse_count() const
{
    return impl_->parses.load();
}

void TranslatorSession::set_tu_cache_limit(size_t n)
{
    impl_->tu_cache.set_max_units(n);
    impl_->probe_cache.set_max_units(n);
}

void TranslatorSession::set_tu_cache_idle_ms(long long ms)
{
    impl_->tu_cache.set_idle_limit(std::chrono::milliseconds(ms));
    impl_->probe_cache.set_idle_limit(std::chrono::milliseconds(ms));
}

size_t TranslatorSession::probe_cache_size() const
{
    return impl_->probe_cache.size();
}

size_t TranslatorSession::tu_cache_size() const
{
    return impl_->tu_cache.size();
}

size_t TranslatorSession::import_cache_size() const
{
    std::lock_guard<std::mutex> lock(impl_->import_mutex);
    return impl_->imports.size();
}

void TranslatorSession::clear()
{
    std::map<std::string, std::shared_ptr<Impl::Entry>> old;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        old.swap(impl_->entries);
    }
    impl_->tu_cache.clear();
    impl_->probe_cache.clear();
    {
        std::map<std::string, std::shared_ptr<Impl::ImportValue>> old_imports;
        std::lock_guard<std::mutex> lock(impl_->import_mutex);
        old_imports.swap(impl_->imports);
    }
    // A parse in progress keeps its entry alive. The old entries die here, outside the lock.
}

void store_body_facts(TranslatorSession& session, const BodyJob& job, const std::vector<BodyFact>& found)
{
    std::shared_ptr<TranslatorSession::Impl::Entry> entry;
    {
        std::lock_guard<std::mutex> lock(session.impl_->mutex);
        const auto it = session.impl_->entries.find(job.key);
        if (it == session.impl_->entries.end())
            return;
        entry = it->second;
    }
    std::lock_guard<std::mutex> lock(entry->mutex);
    // The entry changed (a header changed, a reset): the facts are from the old text.
    const auto& at_parse = *static_cast<const std::vector<FileStamp>*>(job.stamps.get());
    if (entry->files.size() != at_parse.size())
        return;
    for (size_t i = 0; i < at_parse.size(); ++i)
        if (entry->files[i].path != at_parse[i].path || entry->files[i].mtime_ns != at_parse[i].mtime_ns
            || entry->files[i].size != at_parse[i].size)
            return;
    for (const BodyFact& f : found)
        if (const auto it = entry->facts.find(f.type); it != entry->facts.end())
            it->second.members[f.member] = f.value;
}

} // namespace hotc

namespace
{

// Gives the base classes for one key. A cache hit needs all names in the entry and
// the same stamp for each file. Otherwise it parses again and keeps the new result.
std::map<std::string, BaseInfo> session_bases(hotc::TranslatorSession::Impl& S, const std::string& key,
    const std::set<std::string>& names, const std::vector<FactReq>& reqs, const std::vector<std::string>& queries,
    const std::function<void(std::map<std::string, BaseInfo>&, std::vector<FileStamp>&, Hierarchy&, FactMap&,
        std::map<std::string, std::string>&, const std::set<std::string>&, const std::vector<FactReq>&,
        const std::vector<std::string>&, bool, bool, ProbeIndex&)>& parse,
    Hierarchy& hierarchy, FactMap& facts_out, std::map<std::string, std::string>& answers_out, hot::FileSystem* fs,
    std::vector<std::string>* deps, std::vector<std::string>* shadows, int64_t* parse_start_ns,
    hotc::TranslateTiming* timing, const std::string& marker)
{
    // A name with the marker is not declared: it is no miss, and the answer is the one of a failed lookup.
    const auto marked = [&](const std::string& s) { return !marker.empty() && s.find(marker) != std::string::npos; };
    std::shared_ptr<hotc::TranslatorSession::Impl::Entry> entry;
    {
        std::lock_guard<std::mutex> map_lock(S.mutex);
        auto& slot = S.entries[key];
        if (!slot)
            slot = std::make_shared<hotc::TranslatorSession::Impl::Entry>();
        entry = slot;
    }
    const auto wait_start = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(entry->mutex);
    if (timing)
        timing->parse_wait_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - wait_start).count();
    auto& e = *entry;
    const auto stamps_start = std::chrono::steady_clock::now();
    bool fresh = !e.files.empty();
    for (size_t i = 0; fresh && i < e.files.size(); ++i)
        fresh = stamp_fresh(fs, e.files[i]);
    if (timing)
        timing->stamps_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - stamps_start).count();
    if (!fresh)
        e.reset();
    // The entry misses these names: the count and the first one go to the timing.
    // A fresh entry parses only these (the delta probe).
    int64_t absent = 0;
    std::string first_absent;
    const auto miss = [&](const std::string& what)
    {
        if (absent++ == 0)
            first_absent = what;
    };
    std::set<std::string> absent_names;
    std::vector<FactReq> absent_reqs;
    std::vector<std::string> absent_queries;
    for (const auto& n : names)
        if (!e.bases.count(n) && !marked(n))
        {
            miss(n);
            absent_names.insert(n);
        }
    for (const FactReq& r : reqs)
    {
        if (marked(r.type))
            continue;
        const int64_t before = absent;
        auto it = e.facts.find(r.type);
        if (it == e.facts.end())
            miss(r.type);
        else
            for (const std::string& m : r.members)
                if (!it->second.members.count(m) && !marked(m))
                    miss(r.type + "::" + m);
        if (absent != before)
            absent_reqs.push_back(r); // all lines of the type: the probe sets each fact of it again
    }
    for (const std::string& q : queries)
        if (!marked(q) && !(is_global_type_query(q) ? e.has_global_types : e.queries.count(q) != 0))
        {
            miss(q);
            absent_queries.push_back(q);
        }
    const bool complete = fresh && absent == 0;
    if (timing && !complete && timing->absent++ == 0)
        timing->first_absent = first_absent.empty() ? "(stale entry)" : first_absent;
    if (!complete)
    {
        std::map<std::string, BaseInfo> out = std::move(e.bases);
        FactMap facts = std::move(e.facts);
        std::map<std::string, std::string> answers = std::move(e.queries);
        std::vector<FileStamp> files;
        Hierarchy hier;
        ++S.parses;
        // A file can change during the parse. The facts are then from the old text or the new text.
        const int64_t start = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::filesystem::file_time_type::clock::now().time_since_epoch())
                                  .count();
        const auto parse_start = std::chrono::steady_clock::now();
        const auto count_parse = [&]
        {
            if (timing)
            {
                timing->parse_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - parse_start).count();
                ++timing->parses;
            }
        };
        // A delta keeps the stamps, the hierarchy and the index of the entry. The files must be the same
        // after the parse; else a file changed after the check, and a full parse starts from an empty entry.
        const bool delta = fresh && !e.hierarchy.empty();
        try
        {
            if (delta)
            {
                files = e.files;
                parse(out, files, hier, facts, answers, absent_names, absent_reqs, absent_queries, true, true, e.index);
                // The same check as at the start, on a copy: a "stamp_fresh" call can change the record.
                const auto check_start = std::chrono::steady_clock::now();
                std::vector<FileStamp> check = e.files;
                bool same = true;
                for (size_t i = 0; same && i < check.size(); ++i)
                    same = stamp_fresh(fs, check[i]);
                if (timing)
                    timing->stamps_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - check_start).count();
                if (same)
                {
                    hier = std::move(e.hierarchy);
                }
                else
                {
                    e.reset();
                    out.clear();
                    facts.clear();
                    answers.clear();
                    parse(out, files, hier, facts, answers, names, reqs, queries, false, false, e.index);
                }
            }
            else
                parse(out, files, hier, facts, answers, names, reqs, queries, fresh, false, e.index);
        }
        catch (...)
        {
            count_parse();
            // The moves above left the entry members in an unknown state. A waiter that already
            // holds the entry must not read them: clear them under the entry lock before the erase.
            e.reset();
            {
                std::lock_guard<std::mutex> map_lock(S.mutex);
                const auto it = S.entries.find(key);
                if (it != S.entries.end() && it->second == entry)
                    S.entries.erase(it);
            }
            throw;
        }
        count_parse();
        e.bases = std::move(out);
        e.files = std::move(files);
        e.hierarchy = std::move(hier);
        e.facts = std::move(facts);
        // The global types leave "answers": they go to the map of the entry.
        if (answers.erase(kGlobalTypeAll))
        {
            e.global_types.clear();
            for (auto it = answers.begin(); it != answers.end();)
                if (is_global_type_query(it->first))
                {
                    e.global_types.emplace(it->first.substr(7), std::move(it->second));
                    it = answers.erase(it);
                }
                else
                    ++it;
            e.has_global_types = true;
        }
        e.queries = std::move(answers);
        // The facts of a fresh entry stay. They come from the earlier parse.
        e.parse_start_ns = e.parse_start_ns != 0 ? std::min(e.parse_start_ns, start) : start;
    }
    for (const FileStamp& f : e.files)
    {
        if (f.system)
            continue; // a system header is no dependency
        // A stamp of a missing file is a shadow path, not a dependency.
        const bool exists = f.virt || f.mtime_ns >= 0;
        if (deps && exists)
            deps->push_back(std::filesystem::path(f.path).generic_string()); // a cache hit and a miss; "/" on Windows
        if (shadows && !exists)
            shadows->push_back(f.path);
    }
    if (parse_start_ns)
        *parse_start_ns = e.parse_start_ns;
    hierarchy = e.hierarchy;
    for (const FactReq& r : reqs)
        if (marked(r.type))
        { // the facts of a type that is not known: each value false
            TypeFacts f;
            for (const std::string& m : r.members)
                f.members[m] = false;
            facts_out[r.type] = std::move(f);
        }
        else
        {
            TypeFacts& f = facts_out[r.type] = e.facts[r.type];
            for (const std::string& m : r.members)
                if (marked(m) && !f.members.count(m))
                    f.members[m] = false; // a member name with the marker is not declared
        }
    for (const std::string& q : queries)
        if (marked(q))
            answers_out[q] = is_code_query(q) || is_decl_query(q) ? "0" : ""; // see answer_code_queries, answer_decl_queries
        else if (is_global_type_query(q))
        {
            const auto it = e.global_types.find(q.substr(7));
            answers_out[q] = it == e.global_types.end() ? std::string() : it->second;
        }
        else
            answers_out[q] = e.queries[q];
    std::map<std::string, BaseInfo> r;
    for (const auto& n : names)
    {
        auto it = e.bases.find(n);
        if (it != e.bases.end())
            r.emplace(n, it->second);
    }
    return r;
}

// ---- headers from the file system of the host
//
// libclang reads the disk. A header that exists only in the file system of the host goes to
// libclang as an unsaved file. The translator must find these headers before the parse: the
// native imports, and the headers that these include.

// The "#include" lines of a text: the name, and true for the form <name>.
std::vector<std::pair<std::string, bool>> scan_includes(const std::string& text)
{
    std::vector<std::pair<std::string, bool>> r;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        size_t i = at;
        auto skip_blank = [&]
        {
            while (i < end && (text[i] == ' ' || text[i] == '\t'))
                ++i;
        };
        skip_blank();
        if (i < end && text[i] == '#')
        {
            ++i;
            skip_blank();
            if (text.compare(i, 7, "include") == 0)
            {
                i += 7;
                skip_blank();
                if (i < end && (text[i] == '"' || text[i] == '<'))
                {
                    const bool angle = text[i] == '<';
                    const size_t close = text.find(angle ? '>' : '"', i + 1);
                    if (close != std::string::npos && close < end && close > i + 1)
                        r.emplace_back(text.substr(i + 1, close - i - 1), angle);
                }
            }
        }
        at = end + 1;
    }
    return r;
}

std::string dir_of(const std::string& path)
{
#ifdef _WIN32
    const size_t slash = path.find_last_of("/\\"); // a Windows path can use "\\" or "/"
#else
    const size_t slash = path.rfind('/');
#endif
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

// The unit name of a script path (doc/module-level.md, "Unit names"): the lexically normal path
// with "/" separators and without the extension ".hot". "dir" is a unit directory or empty.
std::string unit_name_of(const std::string& dir, const std::string& path)
{
    const std::filesystem::path full = dir.empty() ? std::filesystem::path(path) : std::filesystem::path(dir) / path;
    std::string name = full.lexically_normal().generic_string();
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".hot") == 0)
        name.resize(name.size() - 4);
    return name;
}

// The most nested "#include" level that the search follows. A deeper level stops quietly.
constexpr int kMaxVirtualIncludeDepth = 64;

// What the search of the virtual headers has done: the spellings that it added to the result, and
// the normalized paths whose includes it scanned. A header can have more than one spelling
// ("a/x.h" and "a/../a/x.h"), because libclang finds an unsaved file by the spelling. Only the
// normalized path is scanned once, so an include cycle with ".." parts ends.
struct VirtualSearch
{
    std::set<std::string> spellings, scanned;
};

// Finds the header "rel" in "dirs" in order, the host first for each dir. A hit on the disk
// stops the search. A hit in the host file system adds the file to "out", and its includes too.
void collect_virtual_header(hot::FileSystem& fs, const std::string& rel, bool angle, const std::string& includer_dir,
    const std::vector<std::string>& dirs, VirtualSearch& seen, VirtualFiles& out, int depth)
{
    if (depth > kMaxVirtualIncludeDepth)
        return;
    std::vector<std::string> search;
    if (!angle && !includer_dir.empty())
        search.push_back(includer_dir);
    for (const std::string& d : dirs)
        search.push_back(d);
    for (const std::string& d : search)
    {
        const std::string path = d + "/" + rel;
        std::string text;
        // The host file system can hold the file under the normal spelling ("d/b/y.h" for
        // "d/a/../b/y.h"). libclang finds an unsaved file by the spelling that it builds, so the
        // result keeps the spelling of the search.
        // On Windows lexically_normal changes "/" to "\\". host_read also tries the text form.
        if (host_read(fs, path, text))
        {
            if (seen.spellings.insert(path).second)
                out.emplace_back(path, text);
            if (!seen.scanned.insert(std::filesystem::path(path).lexically_normal().string()).second)
                return;
            const std::string here = dir_of(path);
            const std::string body = std::move(text);
            for (const auto& [name, is_angle] : scan_includes(body))
                collect_virtual_header(fs, name, is_angle, here, dirs, seen, out, depth + 1);
            return;
        }
        if (hot::disk_file_system()->stat(path).exists)
            return;
    }
}

// The headers of the native imports (and the headers that these include) that exist only in the
// file system of the host. "dirs" are the script directory and the include directories. A system
// import ("<vector>") stays on the disk.
VirtualFiles collect_virtual_headers(
    hot::FileSystem* fs, const std::vector<Import>& natives, const std::vector<std::string>& dirs)
{
    VirtualFiles out;
    if (!fs)
        return out;
    VirtualSearch seen;
    for (const Import& im : natives)
        if (!im.path.empty() && im.path.front() != '<')
            collect_virtual_header(*fs, im.path, false, std::string(), dirs, seen, out, 0);
    return out;
}

// The same for the "#include" lines of the text of a ".cpp" script.
VirtualFiles collect_virtual_includes(
    hot::FileSystem* fs, const std::string& text, const std::string& script_dir, const std::vector<std::string>& dirs)
{
    VirtualFiles out;
    if (!fs)
        return out;
    VirtualSearch seen;
    for (const auto& [name, angle] : scan_includes(text))
        if (name != "hot/script.h")
            collect_virtual_header(*fs, name, angle, script_dir, dirs, seen, out, 0);
    return out;
}

// The libclang arguments for the script and for the probe of the imports. The header
// "hot/script.h" is a forced include when an include dir has it. A script can include it too.
std::vector<std::string> clang_args(const Options& opt)
{
    // The msvc target of clang parses a template body only at its first use, so the parse
    // misses the module variables in a template body. "-fno-delayed-template-parsing" stops it.
    std::vector<std::string> args = {
        "-x", "c++", "-std=" + opt.std_version, "-ferror-limit=0", "-fno-delayed-template-parsing"};
    // A ".cpp" script sees __HOTSCRIPT__ in the parse and in the generated file. Thus a script can hide
    // a declaration from hotc with "#ifndef __HOTSCRIPT__". The normal C++ build does not define it.
    if (opt.input.size() > 4 && opt.input.compare(opt.input.size() - 4, 4, ".cpp") == 0)
        args.push_back("-D__HOTSCRIPT__=1");
    for (const std::string& d : opt.defines)
        if (d.rfind("-D", 0) == 0 || d.rfind("-U", 0) == 0)
            args.push_back(d);
    const std::string input_dir = dir_of(opt.input);
    args.push_back("-I" + (input_dir == "." ? input_dir : hotc::clang_path(input_dir)));
    for (const auto& d : opt.includes)
        args.push_back("-I" + hotc::clang_path(d));
    if (!opt.resource_dir.empty())
        args.push_back("-resource-dir=" + hotc::clang_path(opt.resource_dir));
    const std::string target_error = hotc::target_parse_error(opt.target, opt.sysroot);
    if (!target_error.empty())
        fail(0, target_error);
    for (std::string& a : hotc::target_parse_args(opt.target, opt.sysroot))
        args.push_back(std::move(a));
    for (const auto& d : opt.includes)
    {
        const std::string header = d + "/hot/script.h";
        if (std::filesystem::exists(header))
        {
            args.push_back("-include");
            args.push_back(hotc::clang_path(header));
            break;
        }
    }
    // The preamble of libclang is a PCH. With this flag it has the template instances of its
    // headers, so a reparse of a kept unit does not make them again (about 550 ms less on a large
    // script). HOT_PCH_INSTANTIATE=0 turns it off.
    const char* instantiate = std::getenv("HOT_PCH_INSTANTIATE");
    if (!instantiate || std::strcmp(instantiate, "0") != 0)
    {
        args.push_back("-Xclang");
        args.push_back("-fpch-instantiate-templates");
    }
    return args;
}

// The C++ text of a constant argument of a user attribute. check_user_attributes accepts only these forms.
static std::string attr_constant(const hotc::ast::Expr& e)
{
    using namespace hotc::ast;
    if (const auto* n = std::get_if<NumberExpr>(&e.v))
        return n->text;
    if (const auto* c = std::get_if<CharExpr>(&e.v))
        return c->text;
    if (const auto* s = std::get_if<StringExpr>(&e.v))
        return s->text;
    if (const auto* u = std::get_if<UnaryExpr>(&e.v); u && u->operand)
        return "-" + attr_constant(*u->operand);
    const auto& nm = std::get<NameExpr>(e.v);
    return nm.parts.size() == 2 ? nm.parts[0] + "::" + nm.parts[1] : nm.parts[0];
}

void translate_impl(
    const hotc::TranslateOptions& in, hotc::TranslatorSession::Impl& session, hotc::TranslateResult& res)
{
    // The phase clock: each next() ends the open phase and starts the next one. The destructor
    // ends the last phase, also when the translate aborts.
    struct PhaseTimer
    {
        int64_t* open;
        std::chrono::steady_clock::time_point mark = std::chrono::steady_clock::now();
        void next(int64_t* phase)
        {
            const auto now = std::chrono::steady_clock::now();
            if (open)
                *open += std::chrono::duration_cast<std::chrono::nanoseconds>(now - mark).count();
            open = phase;
            mark = now;
        }
        ~PhaseTimer() { next(nullptr); }
    } phases{&res.timing.front_ns};
    auto fstep_last = std::chrono::steady_clock::now();
    auto fstep = [&](int k)
    {
        const auto now = std::chrono::steady_clock::now();
        res.timing.front_step_ns[k] += std::chrono::duration_cast<std::chrono::nanoseconds>(now - fstep_last).count();
        fstep_last = now;
    };
    Options opt;
    opt.input = in.script_name;
    opt.unit = in.unit_name.empty() ? std::filesystem::path(in.script_name).stem().string() : in.unit_name;
    res.unit = opt.unit;
    opt.output = in.output_name;
    opt.gen = in.generation;
    opt.aot = in.aot;
    opt.aot_optimized = in.aot_optimized;
    opt.export_generation = in.export_generation;
    opt.includes = in.include_dirs;
    opt.resource_dir = in.resource_dir;
    opt.target = in.target;
    opt.sysroot = in.sysroot;
    opt.std_version = in.std_version.empty() ? hot::cxx_std_name() : in.std_version;
    opt.defines = in.defines;
#ifdef HOT_RESOURCE_DIR
    if (opt.resource_dir.empty())
        opt.resource_dir = HOT_RESOURCE_DIR;
#endif
    if (opt.aot_optimized && !opt.aot)
        fail(0, "aot_optimized needs aot");
    if (opt.gen < 1)
        fail(0, "the generation must be 1 or more");
    if (in.format_lib != "std" && in.format_lib != "fmt")
        fail(0, "the format library must be 'std' or 'fmt'");
    if (in.view_type != "hot" && in.view_type != "std")
        fail(0, "the view type must be 'hot' or 'std'");
    if (in.view_type == "std" && hotc::cxx_std_below_20(opt.std_version))
        fail(0, "the view type 'std' (std::span) needs C++20: use the view type 'hot' or the standard c++20");
    if (opt.output.empty())
        opt.output = opt.input + ".cpp";
    g_script = opt.input;

    fstep(0);
    // ---- the preludes. They load first, in order. A module attribute list ("[std("eastl")];") in a
    // prelude sets the default of the host, and a later prelude overrides an earlier one. A list in
    // the script overrides the default for the script. An attribute name is valid once in one file.
    // The attribute "lib" adds up.
    struct PreludeData
    {
        std::string name;
        Script script;
        hotc::LineMap map;
    };
    std::deque<PreludeData> prelude_data; // the addresses must stay
    // The STL entries (std_entries.h). The preludes, the script and its imports set them in order:
    // a later file overrides the member. The Array entry is the template of "T[N]".
    hotc::StdEntries entries = hotc::StdEntries::defaults(in.format_lib, in.view_type);
    std::string array_tpl(hotc::kDefaultArrayTpl);
    // Applies the entries of one file (apply_file_entries) and sets the values that come from them.
    auto apply_entries = [&](const Script& file, const std::function<void(uint32_t, const std::string&)>& err)
    {
        apply_file_entries(entries, file, err);
        array_tpl = array_tpl_of(entries.entry[static_cast<size_t>(hotc::StdTypes::Array)]);
    };
    // The entries of this call. The guard restores the old value at each exit.
    struct EntriesGuard
    {
        hotc::StdEntries* old_entries = hotc::surface_entries();
        ~EntriesGuard() { hotc::surface_entries() = old_entries; }
    } entries_guard;
    hotc::surface_entries() = &entries;
    // The module attribute [implicit_base("X")] (HOT-159). Each attribute with its place: the stub check
    // reports there. "implicit_of" has the value of the file of each class: the interface step uses it.
    struct ImplicitBaseSrc
    {
        std::string value;
        const hotc::LineMap* map;
        std::string file; // empty: the script or an import
        uint32_t pos;
    };
    std::vector<ImplicitBaseSrc> implicit_srcs;
    std::string prelude_implicit_base; // the value of the last prelude that sets it
    std::map<std::string, std::string> implicit_of;
    for (const auto& [pname, ptext] : in.preludes)
    {
        std::set<std::string> module_attrs_seen; // the names in this prelude
        const hotc::LineMap pmap(ptext);
        hotc::Diagnostics pd;
        Script ps;
        ps = hotc::parse_script_array(ptext, pmap, pd, array_tpl); // the template of the earlier preludes
        if (pd.items.empty() && !ps.classes.empty())
        {
            const ClassDef& pc = ps.classes.front();
            pd.add(pc.pos, pmap, "a prelude can hold only stubs: '" + pname + "' has the class '" + pc.name + "'");
        }
        if (pd.items.empty() && !ps.enums.empty())
            pd.add(ps.enums.front().pos, pmap, "a prelude can hold only stubs: '" + pname + "' has an enum");
        if (pd.items.empty() && !ps.vars.empty())
            pd.add(ps.vars.front().pos, pmap, "a prelude can hold only stubs: '" + pname + "' has a module variable");
        for (const hotc::ast::ModuleAttrs& m : ps.module_attrs)
        {
            if (!pd.items.empty())
                break;
            if (m.has_fn_invoker)
                pd.add(m.fn_invoker_pos, pmap, "attribute 'fn_invoker' is valid in a script only: a prelude cannot set it");
            for (const auto& [aname, apos] : m.used)
                if (!module_attrs_seen.insert(aname).second)
                    pd.add(apos, pmap, "attribute '" + aname + "' is given twice in one file");
        }
        if (pd.items.empty())
            apply_entries(ps, [&](uint32_t at, const std::string& msg) { pd.add(at, pmap, msg); });
        if (!pd.items.empty())
        {
            for (auto& d : pd.items)
            {
                d.file = pname;
                g_diag.items.push_back(std::move(d));
            }
            throw TranslateAbort{};
        }
        prelude_data.push_back({pname, std::move(ps), pmap});
        for (const hotc::ast::ModuleAttrs& m : prelude_data.back().script.module_attrs)
            if (m.has_implicit_base)
            {
                prelude_implicit_base = m.implicit_base;
                implicit_srcs.push_back({m.implicit_base, &prelude_data.back().map, pname, m.implicit_base_pos});
            }
    }
    // An import is also a unit of its own: its entries are these plus the entries of its own file.
    const hotc::StdEntries prelude_entries = entries;
    // The headers of the preludes ("using \"x.h\";") come before the imports of each .hot script.
    // They have the place of the first line of the script.
    std::vector<Import> prelude_headers;
    for (const PreludeData& p : prelude_data)
        for (const Import& im : p.script.imports)
            if (!(im.path.size() > 4 && im.path.compare(im.path.size() - 4, 4, ".hot") == 0)
                && std::none_of(prelude_headers.begin(), prelude_headers.end(), [&](const Import& h) { return h.path == im.path; }))
                prelude_headers.push_back({im.path, 1, 0});

    hotc::LineMap map(in.script_text);
    map.main_file = in.script_name;
    // A root class with no C++ base gets the base of the file: its own attribute, else the preludes.
    auto apply_implicit_base = [&](Script& file)
    {
        std::string v = prelude_implicit_base;
        for (const hotc::ast::ModuleAttrs& m : file.module_attrs)
            if (m.has_implicit_base)
            {
                v = m.implicit_base;
                implicit_srcs.push_back({v, &map, std::string(), m.implicit_base_pos});
            }
        if (v.empty())
            return;
        for (ClassDef& c : file.classes)
        {
            if (c.is_value || c.is_attribute_struct)
                continue;
            implicit_of[c.name] = v;
            if (c.base.empty())
            {
                c.base = v;
                c.implicit_base = true;
            }
        }
    };
    // A layout entry of an import with another head than the program: the probe tells if the two
    // heads name one class ("ea::vector" and "eastl::vector"). Else the error "msg" at "pos".
    struct LayoutHeads
    {
        std::vector<std::string> mine, now;
        uint32_t pos;
        std::string msg;
    };
    std::vector<LayoutHeads> layout_heads;
    // An attribute name is valid once in the script.
    auto check_repeats = [&map](const Script& file)
    {
        std::set<std::string> seen;
        for (const hotc::ast::ModuleAttrs& m : file.module_attrs)
            for (const auto& [aname, apos] : m.used)
                if (!seen.insert(aname).second)
                    fail_at(map, apos, "attribute '" + aname + "' is given twice in one file");
    };
    const bool is_cpp_script = opt.input.size() > 4 && opt.input.compare(opt.input.size() - 4, 4, ".cpp") == 0;
    Script sc;
    if (is_cpp_script)
    {
        // The headers of the host that the script includes go to libclang as unsaved files.
        std::vector<std::string> dirs{dir_of(opt.input)};
        for (const std::string& d : in.include_dirs)
            dirs.push_back(d);
        res.virtual_files = collect_virtual_includes(in.fs.get(), in.script_text, dirs.front(), dirs);
        // An include of a script comes before the parse: the text of a .hot script is not C++, and
        // the classes of another .cpp script would be plain copies with no hot reload.
        for (size_t at = 0; at < in.script_text.size();)
        {
            const std::string& t = in.script_text;
            const size_t eol = std::min(t.find('\n', at), t.size());
            size_t i = t.find_first_not_of(" \t", at);
            if (i < eol && t[i] == '#')
            {
                i = t.find_first_not_of(" \t", i + 1);
                if (i < eol && t.compare(i, 7, "include") == 0)
                {
                    const size_t open = t.find_first_not_of(" \t", i + 7);
                    const size_t close = open < eol ? t.find(t[open] == '<' ? '>' : '"', open + 1) : std::string::npos;
                    const std::string path = close < eol ? t.substr(open + 1, close - open - 1) : std::string();
                    auto ends = [&](const char* ext) {
                        return path.size() > 4 && path.compare(path.size() - 4, 4, ext) == 0;
                    };
                    if (ends(".hot"))
                        fail_at(map, static_cast<uint32_t>(open), "a .cpp script cannot include a .hot script");
                    if (ends(".cpp"))
                        fail_at(map, static_cast<uint32_t>(open),
                            "a .cpp script cannot include a .cpp file: its classes would be plain copies with no hot "
                            "reload; put the shared code in a header");
                }
            }
            at = eol + 1;
        }
        sc = hotc::parse_cpp_script(in.script_text, opt.input, clang_args(opt), map, g_diag, res.virtual_files,
            opt.aot_optimized, &session.tu_cache);
        if (!g_diag.items.empty())
            throw TranslateAbort{};
        for (const Import& im : sc.imports)
            if (im.path.size() > 4 && im.path.compare(im.path.size() - 4, 4, ".hot") == 0)
                fail_at(map, im.pos, "a .cpp script cannot include a .hot script");
    }
    else
    {
        const size_t display_mark = g_generic_display.size();
        const size_t items_mark = g_diag.items.size(), warnings_mark = g_diag.warnings.size();
        sc = parse_structure(in.script_text, 0, map, array_tpl);
        check_repeats(sc);
        // The entries Vector and Array of the script change the types "T[]" and "T[N]" of its own parse.
        const std::string vector_before = entries.entry[static_cast<size_t>(hotc::StdTypes::Vector)].text;
        const std::string array_before = array_tpl;
        apply_entries(sc, [&](uint32_t at, const std::string& msg) { fail_at(map, at, msg); });
        if (entries.entry[static_cast<size_t>(hotc::StdTypes::Vector)].text != vector_before || array_tpl != array_before)
        {
            g_generic_display.resize(display_mark);
            g_diag.items.resize(items_mark); // the parse again gives the same diagnostics
            g_diag.warnings.resize(warnings_mark);
            sc = parse_structure(in.script_text, 0, map, array_tpl);
        }
        // The header import would copy the C++ text of the script: plain classes with no hot reload.
        for (const Import& im : sc.imports)
            if (im.path.size() > 4 && im.path.compare(im.path.size() - 4, 4, ".cpp") == 0)
                fail_at(map, im.pos, "a .hot script cannot import a .cpp script; put the shared code in a header");
        std::vector<Import> own = std::move(sc.imports);
        sc.imports = prelude_headers;
        for (Import& im : own)
            if (std::none_of(prelude_headers.begin(), prelude_headers.end(), [&](const Import& h) { return h.path == im.path; }))
                sc.imports.push_back(std::move(im));
        apply_implicit_base(sc);
    }
    // The module attributes of the script override the defaults of the preludes.
    if (is_cpp_script)
    {
        check_repeats(sc);
        apply_entries(sc, [&](uint32_t at, const std::string& msg) { fail_at(map, at, msg); });
    }

    // The interface of the main script, before the merge with the imports.
    // The facts of each function of the program, by the written name. The module variables by unit.
    std::map<std::string, std::vector<FnEntry>> fn_table;
    std::map<std::string, std::map<std::string, std::string>> unit_vars;
    auto add_facts = [&](const ScriptFacts& facts, const std::string& unit)
    {
        for (const FnEntry& e : facts.fns)
        {
            std::vector<FnEntry>& entries_of_name = fn_table[e.name];
            entries_of_name.push_back(e);
            entries_of_name.back().unit = unit;
        }
        unit_vars[unit] = facts.vars;
    };
    ScriptFacts own_facts;
    res.iface = module_interface(sc, in.script_text, 0, &res.iface_info, &own_facts);
    add_facts(own_facts, "");
    res.iface_hash = hash_text(res.iface);
    res.iface_info.hash = res.iface_hash;
    // The names that the script uses: each identifier of the own text, also in comments and strings.
    res.use_info.known = true;
    res.use_info.names = hot::iface_name_set(in.script_text);

    fstep(1);
    // ---- script imports (design 4.10): "using "parent.hot";". One generation holds all script
    // modules of the program, so a class can derive from a class of another script. The
    // translator parses each imported script and adds its classes, enums and stubs. The parser
    // reads the imported text after a blank prefix, so its positions come after the earlier
    // texts. The map gives the file and the line of each position (LineMap::add_file).
    // The imported scripts in the order of reading: the offset of the text in the map, the file
    // name and the text. The source map gets a file number for each (the first is 1).
    struct ImportedFile
    {
        uint32_t base;
        std::string file, text;
    };
    std::vector<ImportedFile> imported_files;
    // The free functions and the module variables of the direct imports. They stay in their own
    // module: the importer gets declarations and calls them through hot::call_fn and hot::mod_var.
    std::vector<Method> foreign_fns;
    struct ForeignVar
    {
        Field field;
        std::string unit;
    };
    std::vector<ForeignVar> foreign_vars;
    // The public free functions and module variables of the imports of the imports. The import is
    // not transitive: they get no reference. A C++ error hint names the unit of each one.
    hotc::IndirectNames indirect_names;
    // The static fields of the classes of the imports of the imports. A class is transitive, so
    // the table of the resolved names reads them.
    std::vector<Field> deep_static_vars;
    {
        auto is_script = [](const Import& im)
        { return im.path.size() > 4 && im.path.compare(im.path.size() - 4, 4, ".hot") == 0; };
        // "file" is the name for "#line" and the diagnostics: the name in TranslateOptions::modules,
        // or the path of the file on disk.
        auto normal_path = [](const std::string& path)
        { return std::filesystem::path(path).lexically_normal().generic_string(); };
        // "from_dir" is the directory of the script that has the import, and "from_unit_dir" is the
        // directory of its unit name. The search starts there. "unit" gets the unit name of the
        // import: the same rule on each backend (doc/module-level.md, "Unit names").
        // hotc::find_import is the rule. A translation cache repeats the same lookups to check
        // its entry, so each lookup goes into "import_lookups" with the hash of the text.
        auto read_import = [&](const std::string& path, const std::string& from_dir, const std::string& from_unit_dir,
                               std::string& text, std::string& file, std::string& unit)
        {
            if (!hotc::find_import(in, path, from_dir, from_unit_dir, text, file, unit))
                return false;
            hotc::ImportLookup l;
            l.path = path;
            l.from_dir = from_dir;
            l.from_unit_dir = from_unit_dir;
            l.file = file;
            l.text_hash = hotc::text_hash(text);
            res.import_lookups.push_back(std::move(l));
            return true;
        };
        // The main script is in the set: an import cycle back to it does not read it again.
        std::set<std::string> seen{opt.input, normal_path(opt.input)};
        std::map<std::string, hotc::ImportView> views; // by the normal path of the file
        // An import path that names the main script (relative to its folder) is the main script too.
        auto is_main_script = [&](const std::string& path)
        {
            if (path == opt.input)
                return true;
            const std::string dir = dir_of(opt.input);
            const std::filesystem::path full = std::filesystem::path(dir.empty() ? "." : dir) / path;
            return full.lexically_normal() == std::filesystem::path(opt.input).lexically_normal()
                || (dir.empty() && std::filesystem::path(path).lexically_normal() == std::filesystem::path(opt.input).lexically_normal());
        };
        // The private classes of the imports, as name and file. Importers do not see them.
        std::map<std::string, std::string> private_classes;
        // The direct imports of the main script: the depth of the visit is 0.
        int depth = 0;
        std::set<std::string> native_paths;
        std::vector<Import> natives;
        // The scripts that an import imports: the normal path and the index in imported_files. A direct
        // import of the same script later parses the text again for its functions and variables.
        std::map<std::string, size_t> indirect_texts;
        std::vector<ClassDef> classes;
        std::vector<hotc::ast::EnumDef> enums;
        std::vector<Field> consts; // the module constants of the imported scripts
        std::vector<hotc::ast::UsingNs> using_ns;
        std::vector<hotc::ast::TypeAlias> aliases;
        std::vector<Stub> stubs;
        std::vector<hotc::ast::InterfaceDef> imported_interfaces;
        // The first import starts at a fixed power of two. So an edit of the main script does not move
        // the positions of the imports, until the main script passes the power of two.
        // The positions are 32 bit. A script of 2 GiB or more has no room for the power of two.
        if (in.script_text.size() >= 0x7fffffffu)
            fail_at(map, 0, "the script is too large");
        uint32_t next_base = 1u << 20;
        while (next_base < in.script_text.size() + 1)
            next_base <<= 1;
        // Depth first: the imports of an imported script come before its own classes.
        std::function<void(std::vector<Import>&, const std::string&, const std::string&)> visit_imports =
            [&](std::vector<Import>& ims, const std::string& from_dir, const std::string& from_unit_dir)
        {
            std::vector<Import> keep;
            for (Import& im : ims)
            {
                if (!is_script(im))
                {
                    keep.push_back(std::move(im));
                    continue;
                }
                if (is_main_script(im.path))
                    continue;
                std::string text, file, unit;
                const auto t_read = std::chrono::steady_clock::now();
                const bool read_ok = read_import(im.path, from_dir, from_unit_dir, text, file, unit);
                res.timing.import_read_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t_read).count();
                if (!read_ok)
                    fail_at(map, im.pos, "the script '" + im.path + "' is not found");
                // The set has the lexically normal name: two relative paths to one file give one visit.
                if (!seen.insert(normal_path(file)).second)
                {
                    // The first visit was an import of an import. The script is also a direct import
                    // now: the importer gets the declarations that a direct import gives.
                    if (depth == 0)
                    {
                        auto it = indirect_texts.find(normal_path(file));
                        if (it != indirect_texts.end())
                        {
                            std::string again_diag;
                            Script again = parse_structure(imported_files[it->second].text,
                                imported_files[it->second].base, map, array_tpl, in.lenient_imports ? &again_diag : nullptr);
                            for (Method& f : again.fns)
                                if (f.access != hotc::ast::Access::Private)
                                {
                                    f.foreign_unit = unit;
                                    f.body.stmts.clear();
                                    foreign_fns.push_back(std::move(f));
                                }
                            for (Field& v : again.vars)
                                if (v.access != hotc::ast::Access::Private)
                                    foreign_vars.push_back({std::move(v), unit});
                            indirect_texts.erase(it);
                        }
                    }
                    continue;
                }
                if (static_cast<uint64_t>(next_base) + text.size() + 1 > 0xffffffffull)
                    fail_at(map, im.pos, "the imported scripts are too large");
                const uint32_t base = next_base;
                next_base += static_cast<uint32_t>(text.size()) + 1;
                map.add_file(base, text, file);
                imported_files.push_back({base, file, text});
                res.imports.emplace_back(file, text);
                // The import cache: the key has all that the parse reads. The positions depend on the base.
                std::string cache_key;
                std::shared_ptr<const hotc::TranslatorSession::Impl::ImportValue> cached;
                std::string lenient_diag;
                std::vector<std::string> lost;
                std::array<bool, hotc::kStdTypesCount> import_used{};
                std::set<std::vector<std::string>> import_heads;
                Script is;
                if (in.import_cache)
                {
                    cache_key = file + '\0' + unit + '\0' + std::to_string(base) + '\0' + array_tpl
                        + '\0' + entries.entry[static_cast<size_t>(hotc::StdTypes::Vector)].text // the template of "T[]"
                        + '\0' + std::to_string(hotc::text_hash(text));
                    // A lenient parse with errors has its own key. A strict lookup never sees it.
                    if (in.lenient_imports)
                        cached = session.import_get(cache_key + std::string("\0L", 2), text);
                    if (!cached)
                        cached = session.import_get(cache_key, text);
                }
                if (cached)
                {
                    // The parse adds the display names of its generics to the global list. Replay it.
                    const auto t_copy = std::chrono::steady_clock::now();
                    const hotc::ast::CloneDefaults clone_defaults;
                    is = *cached->script;
                    g_generic_display.insert(
                        g_generic_display.end(), is.generic_display.begin(), is.generic_display.end());
                    res.timing.import_copy_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t_copy).count();
                    ++res.timing.import_cache_hits;
                    res.import_diagnostics += cached->diag_text;
                    lenient_diag = cached->diag_text;
                    lost = cached->lost;
                    for (size_t m = 0; m < hotc::kStdTypesCount; ++m)
                        entries.used[m] = entries.used[m] || cached->entry_used[m];
                    entries.heads.insert(cached->heads.begin(), cached->heads.end());
                }
                else
                {
                    const auto t_parse = std::chrono::steady_clock::now();
                    std::vector<uint32_t> lost_at;
                    // The parse of the import alone sets these: the cache keeps them for a hit.
                    const auto used_before = std::exchange(entries.used, {});
                    auto heads_before = std::move(entries.heads);
                    entries.heads.clear();
                    is = parse_structure(imported_files.back().text, base, map, array_tpl,
                        in.lenient_imports ? &lenient_diag : nullptr, &lost_at);
                    import_used = entries.used;
                    std::swap(import_heads, entries.heads);
                    for (size_t m = 0; m < hotc::kStdTypesCount; ++m)
                        entries.used[m] = used_before[m] || import_used[m];
                    entries.heads = std::move(heads_before);
                    entries.heads.insert(import_heads.begin(), import_heads.end());
                    if (!lost_at.empty())
                        lost = lost_classes(is, imported_files.back().text, base, lost_at);
                    res.import_diagnostics += lenient_diag;
                    res.timing.import_parse_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t_parse).count();
                    if (in.import_cache)
                        ++res.timing.import_cache_misses;
                }
                for (const std::string& l : lost)
                {
                    const bool here = std::any_of(is.classes.begin(), is.classes.end(),
                        [&](const ClassDef& k) { return k.name == l; });
                    // A base of another script has no file here: the empty file matches any file.
                    res.import_lost.emplace_back(here ? hotc::ref_file_id(file) : std::string(), l);
                }
                // The copy for a new entry: the code below changes "is".
                std::shared_ptr<hotc::TranslatorSession::Impl::ImportValue> fresh;
                if (in.import_cache && !cached)
                {
                    fresh = std::make_shared<hotc::TranslatorSession::Impl::ImportValue>();
                    fresh->text = text;
                    fresh->diag_text = lenient_diag;
                    fresh->lost = lost;
                    fresh->entry_used = import_used;
                    fresh->heads = import_heads;
                    const hotc::ast::CloneDefaults clone_defaults;
                    fresh->script = std::make_shared<const Script>(is);
                }
                {
                    // The output has one namespace for all the scripts of the program.
                    std::set<std::string> seen_attrs;
                    for (const hotc::ast::ModuleAttrs& m : is.module_attrs)
                    {
                        for (const auto& [aname, apos] : m.used)
                            if (!seen_attrs.insert(aname).second)
                                fail_at(map, apos, "attribute '" + aname + "' is given twice in one file");
                    }
                    apply_implicit_base(is); // after the cache copy: the cache keeps the parse
                    // The unit of the import has the entries of the preludes and of its own file. An
                    // entry that changes a struct layout or the ABI must be equal to the entry of the
                    // main script: the two copies of a struct must have the same layout.
                    hotc::StdEntries own = prelude_entries;
                    apply_file_entries(own, is);
                    using M = hotc::StdTypes;
                    for (M m : {M::Vector, M::Array, M::Optional, M::String, M::Map, M::UnorderedMap, M::Function,
                             M::Tuple, M::Pair, M::Span, M::Deque, M::List, M::SharedPtr, M::WeakPtr})
                    {
                        const hotc::StdEntry& mine = own.entry[static_cast<size_t>(m)];
                        const hotc::StdEntry& now = entries.entry[static_cast<size_t>(m)];
                        if (same_tree(mine.type, now.type))
                            continue;
                        const uint32_t at = mine.from_user && mine.pos >= base ? mine.pos : im.pos;
                        const std::string msg = "the imported script '" + file + "' has the entry StdTypes."
                            + std::string(hotc::std_types_name(m)) + " '" + mine.text + "' but the program uses '"
                            + now.text + "': the struct layouts differ";
                        if (sc.is_cpp || !same_tree(mine.type, now.type, false))
                            fail_at(map, at, msg);
                        layout_heads.push_back({mine.type.path, now.type.path, at, msg});
                    }
                }
                for (const Method& f : is.fns)
                    if (f.name == "main")
                        fail_at(map, f.pos, hotc::ast::kMainSignatureError);
                // A generic is local to its unit (doc/generics.md): the importer cannot instantiate it.
                for (const std::string& g : is.generic_names)
                {
                    if (std::find(sc.generic_names.begin(), sc.generic_names.end(), g) != sc.generic_names.end())
                        continue;
                    const std::vector<uint32_t> uses = hotc::find_generic_uses(in.script_text, 0, g);
                    if (!uses.empty())
                        fail_at(map, uses.front(),
                            "the generic '" + g + "' of the unit '" + unit
                                + "' is local to its unit. An importer cannot use it. Declare the generic in this script, or use a function of the unit");
                }
                // The interface hash of the import is the hash that its own translation gives. The
                // unit name is the same in AOT code and in other code. An import of an import is in
                // the list too: the importer copies its classes and structs, so a change of them
                // makes the importer stale.
                const auto t_view = std::chrono::steady_clock::now();
                if (cached)
                {
                    res.import_hashes.emplace_back(unit, cached->iface_hash);
                    views[normal_path(file)] = cached->view;
                    add_facts(cached->facts, unit);
                }
                else
                {
                    ScriptFacts facts;
                    const auto iface_hash =
                        hash_text(module_interface(is, imported_files.back().text, base, nullptr, &facts));
                    add_facts(facts, unit);
                    res.import_hashes.emplace_back(unit, iface_hash);
                    // The import view: a translation cache keeps its entry when the view stays the same.
                    views[normal_path(file)] = import_view_of(is, imported_files.back().text, base, map, array_tpl);
                    if (fresh)
                    {
                        fresh->iface_hash = iface_hash;
                        fresh->view = views[normal_path(file)];
                        fresh->facts = std::move(facts);
                        session.import_put(lenient_diag.empty() ? cache_key : cache_key + std::string("\0L", 2),
                            std::move(fresh));
                    }
                }
                res.timing.import_view_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t_view).count();
                // The module variables, the convert hooks and the free functions of the import stay in
                // their own module: the importer gets no copy of them. A direct import gives the
                // declarations of the public ones. The import is not transitive.
                if (depth == 0)
                {
                    for (Method& f : is.fns)
                        if (f.access != hotc::ast::Access::Private)
                        {
                            f.foreign_unit = unit;
                            f.body.stmts.clear();
                            foreign_fns.push_back(std::move(f));
                        }
                    for (Field& v : is.vars)
                        if (v.access != hotc::ast::Access::Private)
                            foreign_vars.push_back({std::move(v), unit});
                }
                else
                {
                    indirect_texts[normal_path(file)] = imported_files.size() - 1;
                    // The hint shows the name of the script as a "using" line writes it.
                    const std::string import_name = unit.size() > 4 && unit.compare(unit.size() - 4, 4, ".hot") == 0
                        ? unit
                        : unit + ".hot";
                    for (const Method& f : is.fns)
                        if (f.access != hotc::ast::Access::Private)
                            indirect_names.emplace(f.written_name(), hotc::IndirectName{import_name, false});
                    // The code after this does not read "is.vars".
                    for (Field& v : is.vars)
                        if (v.access != hotc::ast::Access::Private)
                        {
                            if (v.owner.empty())
                                indirect_names.emplace(v.name, hotc::IndirectName{import_name, true});
                            else if (in.resolve_refs)
                                deep_static_vars.push_back(std::move(v));
                        }
                }
                for (ClassDef& c : is.classes)
                    if (c.is_private)
                        private_classes.emplace(c.name, file);
                ++depth;
                visit_imports(is.imports, dir_of(file), dir_of(unit));
                --depth;
                for (Import& n : is.imports)
                    if (native_paths.insert(n.path).second)
                        natives.push_back(std::move(n));
                // A class of an import is an interface here (ClassDef::foreign_unit). A struct is a
                // definition of the interface: the importer gets a copy.
                for (ClassDef& c : is.classes)
                {
                    if (!c.is_value)
                    {
                        c.foreign_unit = unit;
                        c.foreign_iface = std::filesystem::path(file).stem().string();
                        for (Method& m : c.methods) // an internal method is private for the importer
                            if (m.is_internal)
                                m.access = hotc::ast::Access::Private;
                    }
                    classes.push_back(std::move(c));
                }
                // An enum and a constant are definitions of the interface: the importer gets a copy.
                // A private one stays in its module.
                for (auto& e : is.enums)
                    if (!e.is_private)
                        enums.push_back(std::move(e));
                for (Field& f : is.consts)
                    if (f.access != hotc::ast::Access::Private)
                        consts.push_back(std::move(f));
                // A script interface of an import is a name here. The importer copies it, like a struct.
                for (hotc::ast::InterfaceDef& d : is.interfaces)
                    imported_interfaces.push_back(std::move(d));
                for (Stub& st : is.stubs)
                    stubs.push_back(std::move(st));
                for (Stub& st : is.attribute_classes)
                    sc.attribute_classes.push_back(std::move(st));
                // The namespaces and the aliases of an imported script are for the output, which has all the classes.
                for (auto& u : is.using_ns)
                    using_ns.push_back(std::move(u));
                for (auto& a : is.aliases)
                    aliases.push_back(std::move(a));
            }
            ims = std::move(keep);
        };
        visit_imports(sc.imports, dir_of(opt.input), dir_of(opt.unit));
        // Each search that found a parsed import gets its view. A search of the main script gets none.
        for (hotc::ImportLookup& l : res.import_lookups)
            if (const auto it = views.find(normal_path(l.file)); it != views.end())
            {
                l.view_hash = it->second.hash;
                l.view_masked = it->second.masked;
                l.array_tpl = array_tpl;
            }
        if (!seen.empty())
        {
            for (const Import& im : sc.imports)
                native_paths.insert(im.path);
            std::vector<Import> all = std::move(sc.imports);
            for (Import& n : natives)
                if (std::none_of(all.begin(), all.end(), [&](const Import& a) { return a.path == n.path; }))
                    all.push_back(std::move(n));
            sc.imports = std::move(all);
            std::set<std::string> own;
            for (const ClassDef& c : sc.classes)
            {
                own.insert(c.name);
                if (const auto it = private_classes.find(c.base); it != private_classes.end())
                    fail_at(map, c.pos, "class '" + c.base + "' is private in '" + it->second + "'");
            }
            for (const ClassDef& c : classes)
                if (own.count(c.name))
                    fail_at(map, c.pos,
                        "class '" + c.name + "' is declared in '" + map.file(c.pos) + "' and in '" + opt.input + "'");
            // A class of this module with a parent in an import: the parent chain in the imports is
            // an interface parent (ClassDef::iface_parent). The loader links the slots of the parent.
            {
                std::map<std::string, ClassDef*> imported;
                for (ClassDef& c : classes)
                    imported[c.name] = &c;
                for (const ClassDef& c : sc.classes)
                    for (auto it = imported.find(c.base); it != imported.end(); it = imported.find(it->second->base))
                    {
                        if (it->second->foreign_unit.empty() || it->second->iface_parent)
                            break;
                        it->second->iface_parent = true;
                    }
                // The units of the parent chain are strong imports (hot::UseInfo::strong): the
                // class of this module has the layout and the slots of each parent. The walk
                // goes to the end of the chain, also through a parent of a middle import.
                std::set<std::string> strong;
                for (const ClassDef& c : sc.classes)
                {
                    std::set<const ClassDef*> visited;
                    for (auto it = imported.find(c.base); it != imported.end() && visited.insert(it->second).second;
                         it = imported.find(it->second->base))
                        if (!it->second->foreign_unit.empty())
                            strong.insert(it->second->foreign_unit);
                }
                res.use_info.strong.assign(strong.begin(), strong.end());
            }
            // The interface of a class of an import has no bodies: the owner module runs them.
            for (ClassDef& c : classes)
            {
                if (c.foreign_unit.empty())
                    continue;
                for (Method& m : c.methods)
                    m.body.stmts.clear();
                for (Method& m : c.statics)
                {
                    m.body.stmts.clear();
                    m.foreign_unit = c.foreign_unit;
                }
                for (Method& m : c.dtors)
                    m.body.stmts.clear();
                for (hotc::ast::Ctor& k : c.ctors)
                    k.body.stmts.clear();
                for (hotc::ast::Property& pr : c.props)
                {
                    if (pr.get_body)
                        pr.get_body->stmts.clear();
                    if (pr.set_body)
                        pr.set_body->stmts.clear();
                }
            }
            sc.classes.insert(
                sc.classes.begin(), std::make_move_iterator(classes.begin()), std::make_move_iterator(classes.end()));
            sc.enums.insert(
                sc.enums.begin(), std::make_move_iterator(enums.begin()), std::make_move_iterator(enums.end()));
            sc.consts.insert(
                sc.consts.begin(), std::make_move_iterator(consts.begin()), std::make_move_iterator(consts.end()));
            sc.using_ns.insert(sc.using_ns.begin(), std::make_move_iterator(using_ns.begin()),
                std::make_move_iterator(using_ns.end()));
            sc.aliases.insert(
                sc.aliases.begin(), std::make_move_iterator(aliases.begin()), std::make_move_iterator(aliases.end()));
            {
                // Each interface name has one definition: in the importer or in one import.
                std::set<std::string> iface_seen;
                for (const hotc::ast::InterfaceDef& d : imported_interfaces)
                    if (!iface_seen.insert(d.name).second)
                        fail_at(map, d.pos, "the interface '" + d.name + "' is declared twice");
                for (const hotc::ast::InterfaceDef& d : sc.interfaces)
                    if (!iface_seen.insert(d.name).second)
                        fail_at(map, d.pos, "the interface '" + d.name + "' is declared twice");
            }
            sc.interfaces.insert(sc.interfaces.begin(), std::make_move_iterator(imported_interfaces.begin()),
                std::make_move_iterator(imported_interfaces.end()));
            // A stub of the importing script wins over a stub with the same name in an import.
            std::set<std::string> stub_names;
            for (const Stub& st : sc.stubs)
                stub_names.insert(st.name);
            std::vector<Stub> merged;
            for (Stub& st : stubs)
                if (stub_names.insert(st.name).second)
                    merged.push_back(std::move(st));
            for (Stub& st : sc.stubs)
                merged.push_back(std::move(st));
            sc.stubs = std::move(merged);
            // The aliases of all the scripts are at file scope in the output, with all the classes.
            // An alias name must not be the name of a class, an enum or a stub of any script.
            // The same alias in two scripts with the same type is written once. With two types it
            // is an error.
            std::set<std::string> type_names;
            for (const ClassDef& c : sc.classes)
                type_names.insert(c.name);
            for (const auto& e : sc.enums)
                type_names.insert(e.name);
            for (const Stub& st : sc.stubs)
                type_names.insert(st.name);
            for (const Stub& st : sc.attribute_classes)
                type_names.insert(st.name);
            auto check_alias_name = [&](const hotc::ast::TypeAlias& a)
            {
                if (!a.resolved.empty() && type_names.count(a.name))
                    fail_at(map, a.pos,
                        "the type alias '" + a.name + "' has the name of a class, an enum or a stub of another script");
            };
            // MIGRATION-TEMP: remove after migration (a migrate run sees "$C" in one script and "C" in another)
            // "$C" and "C" of a script class are the same handle after the flip.
            std::set<std::string> class_names;
            for (const ClassDef& c : sc.classes)
                if (!c.is_value)
                    class_names.insert(c.name);
            std::function<void(hotc::ast::TypeRef&)> plain = [&](hotc::ast::TypeRef& t)
            {
                for (hotc::ast::TypeRef& x : t.args)
                    plain(x);
                if (t.handle && class_names.count(hotc::ast::type_name(t)))
                    t.handle = false;
            };
            auto alias_key = [&](const hotc::ast::TypeAlias& a)
            {
                if (a.resolved_tree.empty())
                    return a.resolved;
                hotc::ast::TypeRef t = a.resolved_tree;
                plain(t);
                return hotc::ast::render(t);
            };
            std::map<std::string, std::string> alias_type;
            std::vector<hotc::ast::TypeAlias> kept_aliases;
            for (hotc::ast::TypeAlias& a : sc.aliases)
            {
                check_alias_name(a);
                if (a.resolved.empty())
                    continue;
                const auto [it, added] = alias_type.emplace(a.name, alias_key(a));
                if (!added && it->second != alias_key(a))
                    fail_at(map, a.pos, "the type alias '" + a.name + "' is declared in two scripts with other types");
                if (added)
                    kept_aliases.push_back(std::move(a));
            }
            sc.aliases = std::move(kept_aliases);
            for (const ClassDef& c : sc.classes)
                for (const hotc::ast::TypeAlias& a : c.aliases)
                    check_alias_name(a);
        }
    }
    for (const Method& f : foreign_fns)
        indirect_names.erase(f.written_name());
    for (const ForeignVar& v : foreign_vars)
        indirect_names.erase(v.field.name);
    res.indirect_names = std::move(indirect_names);
    // The table of the resolved names (refs.h). It reads the AST before the steps that change it (the
    // class constants, the lowering).
    if (in.resolve_refs)
    {
        hotc::RefInputs ri;
        ri.script = &sc;
        ri.foreign_fns = &foreign_fns;
        for (const ForeignVar& v : foreign_vars)
            ri.foreign_vars.push_back(&v.field);
        for (const Field& v : deep_static_vars)
            ri.foreign_vars.push_back(&v);
        ri.text = in.script_text;
        ri.map = &map;
        ri.main_file = hotc::ref_file_id(in.script_name);
        ri.file_of = [&imported_files](uint32_t pos)
        {
            for (size_t i = imported_files.size(); i-- > 0;)
                if (pos >= imported_files[i].base)
                    return hotc::ref_file_id(imported_files[i].file);
            return std::string();
        };
        hotc::RefTable table = hotc::resolve_refs(ri);
        res.refs = std::move(table.refs);
        res.unresolved = std::move(table.unresolved);
        res.raw_ranges = std::move(table.raw_ranges);
    }
    {
        std::vector<const hotc::ast::Field*> fvars;
        for (const ForeignVar& v : foreign_vars)
            fvars.push_back(&v.field);
        resolve_class_consts(sc, fvars, map);
    }

    // The main script and the imported scripts at the offsets of the map. The positions of the
    // AST point into this text, so the emitter finds the names of an imported script in it.
    std::string all_text = in.script_text;
    for (const ImportedFile& f : imported_files)
    {
        all_text.resize(f.base, ' ');
        all_text += f.text;
    }

    // The file name of a position for "#line": the imported script or the script itself.
    auto file_at = [&](uint32_t pos) -> const std::string&
    {
        const std::string& f = map.file(pos);
        return f.empty() ? opt.input : f;
    };

    fstep(2);
    // ---- the type model: the preludes first, then the stubs of the script
    hotc::TypeModel types;
    types.set_view_type(in.view_type);
    types.set_entries(entries);
    // The text of an entry for the generated code (StdEntries::text), written exactly as the entry
    // gives it. It sets the used bit.
    auto entry_text = [&types](hotc::StdTypes m,
                          std::initializer_list<std::pair<std::string_view, std::string_view>> args) -> std::string
    {
        std::string out, err;
        if (!types.entries().text(m, args, out, err))
            fail(0, err);
        return out;
    };
    // The Forward entry for the forwarding of the parameters of a script function or method.
    auto forward_head = [&entry_text] { return entry_text(hotc::StdTypes::Forward, {}); };
    // A stub with the place that holds it. The checks of the stubs (7.10.7) report there.
    struct StubSrc
    {
        const Stub* stub;
        const hotc::LineMap* map;
        std::string file; // empty: the script
    };
    std::vector<StubSrc> all_stubs;
    // The file of the last stub of each key. A later stub with the same key merges into the rule.
    std::map<std::string, std::pair<const hotc::LineMap*, std::string>> stub_origin;
    for (PreludeData& pre : prelude_data)
    {
        hotc::Diagnostics pd;
        types.add_stubs(pre.script.stubs, pd, pre.map, hotc::TypeModel::Source::Prelude);
        if (!pd.items.empty())
        {
            for (auto& d : pd.items)
            {
                d.file = pre.name;
                g_diag.items.push_back(std::move(d));
            }
            throw TranslateAbort{};
        }
        for (const Stub& st : pre.script.stubs)
            stub_origin[hotc::TypeModel::stub_key(st)] = {&pre.map, pre.name};
    }
    types.add_stubs(sc.stubs, g_diag, map, hotc::TypeModel::Source::Script);
    if (!g_diag.items.empty())
        throw TranslateAbort{};
    for (const Stub& st : sc.stubs)
        stub_origin[hotc::TypeModel::stub_key(st)] = {&map, std::string()};
    // [implicit_base("X")] needs the exact native stub of X: the stub gives the handle.
    for (const ImplicitBaseSrc& ib : implicit_srcs)
    {
        const std::vector<const Stub*> merged = types.merged_stubs();
        if (std::any_of(merged.begin(), merged.end(), [&](const Stub* st)
                { return st->is_native && !st->derived && !st->bare && !st->is_attribute && st->name == ib.value; }))
            continue;
        g_diag.add(ib.pos, *ib.map,
            "attribute 'implicit_base': the class '" + ib.value + "' has no native stub; declare it, for example [native, handle(\"...\")] class "
                + ib.value + ";");
        g_diag.items.back().file = ib.file;
        throw TranslateAbort{};
    }
    // The checks use the merged stubs. Each one reports at the last stub of its key.
    for (const Stub* st : types.merged_stubs())
    {
        const auto& origin = stub_origin.at(hotc::TypeModel::stub_key(*st));
        all_stubs.push_back({st, origin.first, origin.second});
    }
    // The function templates that take types as their template arguments: the stubs with the note
    // ptr_args and the built-in default stubs.
    std::set<std::string> ptr_args;
    for (const Stub& st : default_stubs().stubs)
        if (st.ptr_args)
            ptr_args.insert(st.name);
    for (const StubSrc& ss : all_stubs)
        if (ss.stub->ptr_args)
            ptr_args.insert(ss.stub->name);
    fstep(3);
    // ---- script attributes. A tag "[Name]" on a script class needs "[attribute] class Name;" in a
    // prelude, in the script or in an imported script.
    {
        std::set<std::string> attribute_names;
        for (const PreludeData& pre : prelude_data)
            for (const Stub& st : pre.script.attribute_classes)
                attribute_names.insert(st.name);
        for (const Stub& st : sc.attribute_classes)
            attribute_names.insert(st.name);
        // A name of a C++ attribute that is also a script attribute is ambiguous (design 15:14, 15:59).
        auto ambiguous = [&](const std::string& a, uint32_t pos)
        {
            if (hotc::find_cpp_attr(a) && (attribute_names.count(a) || hotc::attribute_struct(sc, a)))
                fail_at(map, pos,
                    "the attribute '" + a + "' is ambiguous: it names a C++ attribute and a script attribute; rename "
                        + "the script attribute");
        };
        auto method_uses = [&](const std::vector<Method>& ms)
        {
            for (const Method& m : ms)
                for (const hotc::ast::FieldTag& a : m.cpp_attrs)
                    ambiguous(a.name, a.pos);
        };
        method_uses(sc.fns);
        for (const ClassDef& c : sc.classes)
        {
            for (const std::string& a : c.attributes)
                ambiguous(a, c.pos);
            method_uses(c.methods);
            method_uses(c.statics);
        }
        // A name of a script attribute class and of a user attribute struct is ambiguous (design 15:14).
        for (const ClassDef& c : sc.classes)
            if (c.is_attribute_struct && attribute_names.count(c.name))
                fail_at(map, c.pos,
                    "the attribute name '" + c.name + "' is ambiguous: it is '[attribute] class " + c.name
                        + ";' and 'struct " + c.name + " : Attribute'");
        // A tag "[A]" that names a user attribute struct ("struct A : Attribute") is a use without arguments.
        for (ClassDef& c : sc.classes)
        {
            std::vector<std::string> tags;
            for (std::string& a : c.attributes)
                if (attribute_names.count(a) || !hotc::attribute_struct(sc, a))
                    tags.push_back(std::move(a));
                else
                    c.uses.push_back({a, c.pos, {}, {}});
            c.attributes = std::move(tags);
        }
        for (const ClassDef& c : sc.classes)
            for (const std::string& a : c.attributes)
                if (!attribute_names.count(a))
                    fail_at(map, c.pos,
                        "unknown attribute '" + a + "' on class '" + c.name + "': declare it as '[attribute] class "
                            + a + ";'");
        for (const ClassDef& c : sc.classes)
            for (const Field& f : c.fields)
                for (const hotc::ast::FieldTag& a : f.attributes)
                    if (!attribute_names.count(a.name))
                        fail_at(map, a.pos,
                            "unknown attribute '" + a.name + "' on field '" + c.name + "." + f.name
                                + "': declare it as '[attribute] class " + a.name + ";'");
        // A tag on a property: the host reads and writes the value, so the property needs both accessors.
        for (const ClassDef& c : sc.classes)
            for (const hotc::ast::Property& p : c.sprops)
                for (const hotc::ast::FieldTag& a : p.attributes)
                    fail_at(map, a.pos,
                        "the attribute '" + a.name + "' is not allowed on the static property '" + c.name + "." + p.name
                            + "': the host needs an object");
        for (const ClassDef& c : sc.classes)
            for (const hotc::ast::Property& p : c.props)
                for (const hotc::ast::FieldTag& a : p.attributes)
                {
                    if (!attribute_names.count(a.name))
                        fail_at(map, a.pos,
                            "unknown attribute '" + a.name + "' on property '" + c.name + "." + p.name
                                + "': declare it as '[attribute] class " + a.name + ";'");
                    if (p.is_static)
                        fail_at(map, a.pos,
                            "the attribute '" + a.name + "' is not allowed on the static property '" + c.name + "."
                                + p.name + "': the host needs an object");
                    if (!p.has_get || !p.has_set)
                        fail_at(map, a.pos,
                            "the attribute '" + a.name + "' on property '" + c.name + "." + p.name + "' needs both 'get' and 'set': the host reads and writes the value");
                }
    }
    fstep(4);
    // ---- script enums (design 5.3, 7.2). An enum becomes a C++ "enum class". A field of an
    // enum type reloads as its underlying integer type.
    std::map<std::string, std::string> enum_types; // the name and the underlying type
    {
        static const std::set<std::string> integer_types = {
            "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t", "int64_t", "uint64_t"};
        std::set<std::string> class_names;
        for (const ClassDef& cd : sc.classes)
            class_names.insert(cd.name);
        for (hotc::ast::EnumDef& e : sc.enums)
        {
            if (class_names.count(e.name))
                fail_at(map, e.pos, "'" + e.name + "' is a class and an enum");
            if (e.underlying.empty())
                e.underlying = "int32_t";
            if (!integer_types.count(e.underlying))
                fail_at(map, e.underlying_pos ? e.underlying_pos : e.pos,
                    "the type of an enum must be sbyte, byte, short, ushort, int, uint, long or ulong");
            if (!enum_types.emplace(e.name, e.underlying).second)
                fail_at(map, e.pos, "enum '" + e.name + "' is declared twice");
            std::set<std::string> names;
            for (const hotc::ast::Enumerator& m : e.items)
                if (!names.insert(m.name).second)
                    fail_at(map, m.pos, "enumerator '" + m.name + "' is declared twice in enum '" + e.name + "'");
        }
    }
    // The prefix "hot_" is for the generated names, for example the state struct "hot_state_Player".
    for (const ClassDef& cd : sc.classes)
        if (cd.name.compare(0, 4, "hot_") == 0)
            fail_at(map, cd.pos, "the class name '" + cd.name + "' is reserved: the prefix 'hot_' is for the generated code");
    fstep(5);
    // ---- module variables (design 5.3, 7.3). They live in the module state block, which is
    // the state of a synthetic struct. The block migrates like the fields of a class.
    const bool has_module = !sc.vars.empty();
    std::map<std::string, std::string> module_vars; // the name and the script type
    if (has_module)
    {
        ClassDef mod;
        mod.name = kModuleName;
        mod.is_value = true;
        mod.pos = sc.vars.front().pos;
        mod.line = sc.vars.front().line;
        std::set<std::string> names;
        for (const ClassDef& cd : sc.classes)
            if (cd.name == kModuleName)
                fail_at(map, cd.pos, "the class name '" + kModuleName + "' is reserved");
        for (Field& f : sc.vars)
        {
            if (!names.insert(f.name).second)
                fail_at(map, f.pos, "module variable '" + f.name + "' is declared twice");
            module_vars[f.name] = f.type;
        }
        mod.fields = std::move(sc.vars);
        sc.vars.clear();
        sc.classes.push_back(std::move(mod));
    }
    // The module variables of the direct imports: the owner module holds them (hot::mod_var).
    std::map<std::string, std::string> foreign_var_units; // the name and the unit of the owner
    for (const ForeignVar& v : foreign_vars)
    {
        if (module_vars.count(v.field.name))
            fail_at(map, v.field.pos,
                "module variable '" + v.field.name + "' is declared in '" + v.unit + "' and in '" + opt.input + "'");
        module_vars[v.field.name] = v.field.type;
        foreign_var_units[v.field.name] = v.unit;
    }
    // Convert hooks of module variables. The module class emits them.
    std::vector<Method> mod_hooks = std::move(sc.var_hooks);
    sc.var_hooks.clear();
    for (const Method& m : mod_hooks)
        if (!module_vars.count(m.name.substr(8)))
            fail_at(map, m.pos,
                "'" + m.name + "' is not a convert hook: the script has no module variable '" + m.name.substr(8) + "'");
    fstep(6);
    // ---- method overloads (gap G17). Two methods of a class with one name are an overload group
    // when the parameter types differ. Each member gets a unique key (see Method::src_name). A
    // name with one method keeps its name, so its slot and the slot manifest do not change. An
    // override in a child class gets the key of the parent overload with the same parameter types.
    {
        std::map<std::string, ClassDef*> by_name;
        for (ClassDef& c : sc.classes)
            by_name[c.name] = &c;
        std::set<std::string> grouped;
        std::function<void(ClassDef&)> group = [&](ClassDef& cd)
        {
            if (!grouped.insert(cd.name).second)
                return;
            std::vector<ClassDef*> anc;
            for (auto it = by_name.find(cd.base); it != by_name.end() && anc.size() < 64; it = by_name.find(it->second->base))
            {
                group(*it->second);
                anc.push_back(it->second);
            }
            if (cd.is_value)
                return;
            std::map<std::string, std::vector<Method*>> by;
            for (Method& m : cd.methods)
                if (m.op.empty() && m.name != "onReload" && m.name.rfind("convert_", 0) != 0)
                    by[m.name].push_back(&m);
            for (auto& [n, ms] : by)
            {
                const ClassDef* gowner = nullptr;
                for (const ClassDef* a : anc)
                    for (const Method& pm : a->methods)
                        if (pm.src_name == n)
                            gowner = a;
                if (gowner)
                {
                    for (Method* m : ms)
                    {
                        const std::string key = overload_key(n, method_sig(*m));
                        bool hit = false;
                        for (const ClassDef* a : anc)
                            for (const Method& pm : a->methods)
                                hit |= pm.name == key;
                        if (!hit)
                            fail_at(map, m->pos,
                                "function '" + n + "' adds an overload to the overloads of '" + gowner->name
                                    + "'; declare all overloads of a name in one class");
                        m->src_name = n;
                        m->name = key;
                    }
                    continue;
                }
                if (ms.size() < 2)
                    continue;
                bool native = false; // overrides of native overloads keep their names
                std::vector<const ClassDef*> chain{&cd};
                chain.insert(chain.end(), anc.begin(), anc.end());
                for (const Method* m : ms)
                    native |= m->is_override && !implements_iface_method(sc.interfaces, chain, *m);
                if (native)
                    continue;
                std::set<std::string> keys;
                for (Method* m : ms)
                {
                    const std::string key = overload_key(n, method_sig(*m));
                    if (!keys.insert(key).second)
                        fail_at(map, m->pos, "function '" + n + "' is declared twice with the same parameter types");
                    m->src_name = n;
                    m->name = key;
                }
            }
        };
        for (ClassDef& c : sc.classes)
            group(c);
    }
    // ---- overloads of static methods and free functions (gap G17). The keys are as for the
    // methods. A name with one function keeps its name, so its key in the function table of the
    // unit does not change. An imported function gets the key of its own module: the signature is
    // the same text. "main" has no overloads.
    {
        auto group_fns = [&](const std::vector<Method*>& list)
        {
            std::map<std::string, std::vector<Method*>> by;
            for (Method* m : list)
                if (m->op.empty() && m->name != "main")
                    by[m->name].push_back(m);
            for (auto& [n, ms] : by)
            {
                if (ms.size() < 2)
                    continue;
                std::set<std::string> keys;
                for (Method* m : ms)
                {
                    const std::string key = overload_key(n, method_sig(*m));
                    if (!keys.insert(key).second)
                        fail_at(map, m->pos, "function '" + n + "' is declared twice with the same parameter types");
                    m->src_name = n;
                    m->name = key;
                }
            }
        };
        for (ClassDef& c : sc.classes)
        {
            std::vector<Method*> v;
            for (Method& m : c.statics)
                v.push_back(&m);
            group_fns(v);
        }
        std::map<std::string, std::vector<Method*>> by_unit;
        for (Method& f : sc.fns)
            by_unit[std::string()].push_back(&f);
        for (Method& f : foreign_fns)
            by_unit[f.foreign_unit].push_back(&f);
        for (const auto& [unit, v] : by_unit)
            group_fns(v);
    }
    // ---- static methods and free functions. One function has one name: there are no overloads.
    // The free functions live in a synthetic class "HotFns" (the member "statics"). It is not in
    // "sc.classes", so no code is made for it as a class.
    hotc::ast::ClassDef fn_cls;
    fn_cls.name = "HotFns";
    // The entry point "main" (see entry_main_shape): the translator writes "hot_main" for the host.
    bool has_main = false, main_args = false, main_int = false;
    {
        std::set<std::string> fn_names;
        for (const Method& f : sc.fns)
        {
            if (!fn_names.insert(f.name).second)
                fail_at(map, f.pos, "function '" + f.name + "' is declared twice (overloads are not supported)");
            const std::string& fname = f.written_name();
            auto clash = [&](const std::string& what)
            { fail_at(map, f.pos, "'" + fname + "' is declared twice (a function and " + what + ")"); };
            if (module_vars.count(fname))
                clash("a module variable");
            for (const ClassDef& cd : sc.classes)
                if (cd.name == fname && cd.name != kModuleName)
                    clash(cd.is_value ? "a struct" : "a class");
            for (const hotc::ast::EnumDef& e : sc.enums)
                if (e.name == fname)
                    clash("an enum");
            for (const hotc::ast::InterfaceDef& d : sc.interfaces)
                if (d.name == fname)
                    clash("an interface");
            for (const hotc::ast::Param& p : f.params)
                if (p.name.compare(0, 2, "__") == 0)
                    fail_at(map, f.pos, "parameter name '" + p.name + "' is reserved");
            if (f.name == "main")
            {
                if (!entry_main_shape(f, main_args, main_int))
                    fail_at(map, f.pos, hotc::ast::kMainSignatureError);
                has_main = true;
            }
        }
        for (const ClassDef& cd : sc.classes)
        {
            std::set<std::string> statics;
            for (const Method& st : cd.statics)
            {
                for (const hotc::ast::Param& p : st.params)
                    if (p.name.compare(0, 2, "__") == 0)
                        fail_at(map, st.pos, "parameter name '" + p.name + "' is reserved");
                if (!statics.insert(st.name).second)
                    fail_at(map, st.pos,
                        "function '" + st.name + "' is declared twice (overloads are not supported)");
                const std::string& sname = st.written_name();
                for (const Method& m : cd.methods)
                {
                    if (m.op.empty() && m.written_name() == sname)
                        fail_at(map, std::max(m.pos, st.pos),
                            "function '" + sname + "' is declared twice (a static method and a method)");
                    // The static method "F" is "C__s_F" in the C++ code. The method "s_F" is "C__s_F" too.
                    if (m.op.empty() && m.written_name() == "s_" + sname)
                        fail_at(map, std::max(m.pos, st.pos),
                            "the static method '" + cd.name + "." + sname + "' and the method '" + cd.name + "."
                                + m.written_name() + "' have the same generated name '" + cd.name + "__s_" + sname
                                + "'. Rename one of them");
                }
                for (const Field& f : cd.fields)
                    if (f.name == sname)
                        fail_at(map, std::max(f.pos, st.pos), "'" + sname + "' is a field and a function");
            }
        }
    }
    fstep(7);
    // ---- script interfaces (design 41b, D1 and D8). A name in the base list that names a script
    // interface moves to "script_ifaces". The class parent (the first name) cannot be an interface.
    if (opt.aot_optimized && !sc.interfaces.empty())
        fail_at(map, sc.interfaces.front().pos, "script interfaces are not supported in the optimized AOT mode");
    {
        std::map<std::string, const hotc::ast::InterfaceDef*> iface_by_name;
        for (const hotc::ast::InterfaceDef& d : sc.interfaces)
            iface_by_name[d.name] = &d;
        for (const hotc::ast::InterfaceDef& d : sc.interfaces)
            for (const ClassDef& cd : sc.classes)
                if (cd.name == d.name)
                    fail_at(map, d.pos, "the name '" + d.name + "' is a class and an interface");
        for (ClassDef& cd : sc.classes)
        {
            if (iface_by_name.empty())
                break;
            if (!cd.base.empty() && iface_by_name.count(cd.base))
            {
                if (cd.is_value)
                    fail_at(map, cd.pos, "a struct cannot implement the interface '" + cd.base + "'");
                // The class has no parent: the first name is an interface. A later name that is
                // not an interface would be a parent in the wrong place.
                for (const std::string& n : cd.interfaces)
                    if (!iface_by_name.count(n))
                        fail_at(map, cd.pos,
                            "the interface '" + cd.base + "' cannot be the base class of '" + cd.name
                                + "': list the base class '" + n + "' first and the interfaces after it");
                cd.interfaces.insert(cd.interfaces.begin(), cd.base);
                cd.base.clear();
                if (auto ib = implicit_of.find(cd.name); ib != implicit_of.end())
                {
                    cd.base = ib->second; // the class has no C++ base: only interfaces
                    cd.implicit_base = true;
                }
            }
            std::vector<std::string> native_ifaces;
            for (const std::string& n : cd.interfaces)
            {
                if (!iface_by_name.count(n))
                {
                    native_ifaces.push_back(n);
                    continue;
                }
                if (cd.is_value)
                    fail_at(map, cd.pos, "a struct cannot implement the interface '" + n + "'");
                if (std::find(cd.script_ifaces.begin(), cd.script_ifaces.end(), n) != cd.script_ifaces.end())
                    fail_at(map, cd.pos, "'" + n + "' is listed twice");
                cd.script_ifaces.push_back(n);
            }
            cd.interfaces = std::move(native_ifaces);
        }
    }
    types.add_script_classes(sc.classes);
    {
        std::vector<std::string> iface_names;
        for (const hotc::ast::InterfaceDef& d : sc.interfaces)
            iface_names.push_back(d.name);
        types.add_script_interfaces(iface_names);
    }
    types.set_raw_script_refs(sc.is_cpp);
    std::set<std::vector<std::string>> targ_callees; // "X" of each "X<A>" in an expression
    if (!sc.is_cpp)
    {
        // MIGRATION-TEMP: remove after migration (the migrate run reads the old meaning of a plain class)
        const bool old_meaning = hotc::g_old_class_meaning;
        hotc::flip_counted_types(sc, types, old_meaning, {&foreign_fns, &mod_hooks}, nullptr, nullptr, &targ_callees);
        for (ForeignVar& v : foreign_vars)
        {
            hotc::flip_counted_field(v.field, types, old_meaning);
            module_vars[v.field.name] = v.field.type;
        }
        for (const ClassDef& cd : sc.classes)
            if (cd.name == kModuleName)
                for (const Field& f : cd.fields)
                    if (module_vars.count(f.name))
                        module_vars[f.name] = f.type;
        for (ClassDef& cd : sc.classes)
            hotc::resolve_value_uses(cd, types);
        for (hotc::ast::InterfaceDef& d : sc.interfaces)
            hotc::resolve_value_uses(d, types);
        // MIGRATION-TEMP: remove after migration (rule "box_struct")
        if (hotc::g_migrate_marks)
            for (const ClassDef& cd : sc.classes)
                if (cd.is_value)
                    hotc::add_migrate_mark_resolved(hotc::MigrateMarkKind::BoxStruct, 0, cd.name);
    }
    for (ClassDef& cd : sc.classes)
        snapshot_types(cd);
    for (const ClassDef& cd : sc.classes)
    {
        if (!cd.is_value)
            continue;
        // A struct is a plain struct (design 7.10.1): no base, no virtual method, no hook.
        // The exception: a struct with the base ScriptError or an exception struct is a script
        // exception type. A ".cpp" script has no such struct.
        const bool is_exception = !sc.is_cpp && types.is_exception_struct(cd.name);
        if (!cd.base.empty() && !is_exception)
            fail_at(map, cd.pos, "a struct '" + cd.name + "' has no base class");
        if (!cd.dtors.empty())
            fail_at(map, cd.dtors[0].pos, "a struct '" + cd.name + "' cannot have a destructor");
        for (const Method& m : cd.methods)
        {
            if (m.is_override || m.is_virtual)
                fail_at(map, m.pos, "a struct '" + cd.name + "' has no virtual methods");
            if (m.name == "onReload" || m.name.rfind("convert_", 0) == 0)
                fail_at(map, m.pos, "a struct '" + cd.name + "' cannot have the hook '" + m.name + "'");
        }
        for (const hotc::ast::Ctor& c : cd.ctors)
            if (c.has_base_call && !is_exception)
                fail_at(map, c.pos, "a struct '" + cd.name + "' has no base class: remove 'base(...)'");
        if (is_exception && hotc::is_exception_base(cd.base))
            for (const hotc::ast::Ctor& c : cd.ctors)
                if (c.has_base_call && c.base_args.size() != 1)
                    fail_at(map, c.pos, "base() of an exception struct needs exactly one message argument");
        // A constructor with a default value for each parameter would be a second default
        // constructor of the C++ struct.
        for (const hotc::ast::Ctor& c : cd.ctors)
            if (!c.params.empty() && std::all_of(c.params.begin(), c.params.end(), [](const hotc::ast::Param& p) {
                return p.def != nullptr;
            }))
                fail_at(map, c.pos,
                    "a struct '" + cd.name + "' cannot have a constructor with a default value for each parameter");
    }
    // An exception struct is for throw and catch only (design: the Nested migration of a
    // field drops the message of the base). A field, a module variable or a container element
    // cannot have the type.
    if (!sc.is_cpp)
        for (const ClassDef& cd : sc.classes)
            for (const Field& f : cd.fields)
            {
                std::string word;
                for (size_t i = 0; i <= f.type.size(); ++i)
                {
                    const char ch = i < f.type.size() ? f.type[i] : ' ';
                    if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')
                    {
                        word += ch;
                        continue;
                    }
                    if (!word.empty() && types.is_exception_struct(word))
                        fail_at(map, f.pos,
                            std::string(cd.name == kModuleName ? "a module variable" : "a field")
                                + " cannot have the exception type '" + word + "': throw and catch it only");
                    word.clear();
                }
            }
    for (const ClassDef& cd : sc.classes)
    {
        for (const hotc::ast::Ctor& c : cd.ctors)
            for (const hotc::ast::Ctor::BaseInit& b : c.base_inits)
                if (!b.exprs.empty()
                    && std::find(cd.script_ifaces.begin(), cd.script_ifaces.end(), hotc::ast::render(b.type))
                        != cd.script_ifaces.end())
                    fail_at(map, b.pos, "the interface '" + hotc::ast::render(b.type)
                            + "' has no constructor: remove the arguments of 'base<" + hotc::ast::render(b.type) + ">(...)'");
        if (cd.base.empty() && !cd.is_value)
            for (const hotc::ast::Ctor& c : cd.ctors)
                if (c.has_base_call)
                    fail_at(map, c.pos, "class '" + cd.name + "' has no base class: remove 'base(...)'");
    }

    fstep(8);
    // ---- script inheritance (design 4.5). A base that is a script class of this script is a
    // script parent. The root of a chain is the first class without a script parent. Its base
    // is the native base of every class of the chain.
    std::map<std::string, ClassDef*> class_by_name;
    for (ClassDef& cd : sc.classes)
        class_by_name[cd.name] = &cd;
    auto script_parent = [&](const ClassDef& cd) -> ClassDef*
    {
        if (cd.base.empty())
            return nullptr;
        auto it = class_by_name.find(cd.base);
        return it == class_by_name.end() ? nullptr : it->second;
    };
    for (const ClassDef& cd : sc.classes)
    {
        const ClassDef* par = script_parent(cd);
        if (!par)
            continue;
        if (par == &cd)
            fail_at(map, cd.pos, "class '" + cd.name + "' cannot derive from itself");
        if (cd.is_value && par->is_value && !sc.is_cpp && types.is_exception_struct(cd.name))
            continue; // an exception struct derives from an exception struct
        if (par->is_value)
            fail_at(map, cd.pos, "class '" + cd.name + "' cannot derive from the struct '" + par->name + "'");
        if (cd.is_value)
            fail_at(
                map, cd.pos, "the struct '" + cd.name + "' cannot derive from the script class '" + par->name + "'");
        if (par->is_sealed)
            fail_at(map, cd.pos, "class '" + cd.name + "' cannot derive from the sealed class '" + par->name + "'");
    }
    // Native interface bases (design 4.4): "class Boss : Actor, IDamageable". The primary base
    // comes first. An interface base is a native class. Only the root of a family has them; the
    // children get them through the shell of the root. Design 4.5 forbids them on a child: the
    // shell of a child adds no overrides, and the native slots of a family come before its
    // script slots, so a child has no place for the slots of a new native base.
    for (const ClassDef& cd : sc.classes)
    {
        if (cd.interfaces.empty())
            continue;
        if (const ClassDef* par = script_parent(cd))
        {
            for (const std::string& i : cd.interfaces)
                if (class_by_name.count(i))
                    fail_at(map, cd.pos, "class '" + cd.name + "' has two counted bases, '" + par->name + "' and '" + i
                                             + "': a class has one counted base at most. Make '" + i
                                             + "' an interface");
            const ClassDef* root = par;
            for (int depth = 0; script_parent(*root) && depth < 64; ++depth)
                root = script_parent(*root);
            fail_at(map, cd.pos, "class '" + cd.name + "' has the script parent '" + par->name +
                                     "'. Only a class with a native base can have interface bases: the shell of a "
                                     "child adds no overrides (design 4.5). Add '" + cd.interfaces.front() +
                                     "' to the bases of the root class '" + root->name + "'");
        }
        std::set<std::string> seen = {cd.base};
        for (const std::string& i : cd.interfaces)
        {
            if (class_by_name.count(i))
                fail_at(map, cd.pos,
                    "the interface base '" + i + "' of class '" + cd.name
                        + "' is a script class. An interface base must be a native class");
            if (!seen.insert(i).second)
                fail_at(map, cd.pos, "class '" + cd.name + "' names the base '" + i + "' two times");
        }
    }
    auto script_root = [&](const ClassDef& cd)
    {
        const ClassDef* r = &cd;
        for (int depth = 0; script_parent(*r) && depth < 64; ++depth)
            r = script_parent(*r);
        return r;
    };
    std::set<std::string> has_children;
    for (const ClassDef& cd : sc.classes)
        if (const ClassDef* par = script_parent(cd))
            has_children.insert(par->name);
    // The classes with a child in their own unit. The owner unit and each importer see the same set,
    // so they make the same choice of std::enable_shared_from_this for the shell.
    std::set<std::string> unit_parents;
    for (const ClassDef& cd : sc.classes)
        if (const ClassDef* par = script_parent(cd); par && par->foreign_unit == cd.foreign_unit)
            unit_parents.insert(par->name);

    fstep(9);
    // ---- the questions for libclang about the types (design 7.10.7 and the stub "class *;")
    std::map<std::string, std::set<std::string>> asked; // type text, member names
    std::set<std::string> alias_asked; // the types that get the stub handle template question
    auto is_exact = [](const std::string& n) { return n != "*" && n.find('*') == std::string::npos; };
    for (const StubSrc& ss : all_stubs)
    {
        const Stub& st = *ss.stub;
        if (!is_exact(st.name))
            continue;
        asked[st.name];
        if (!st.intrusive_add.empty() || !st.intrusive_release.empty())
        {
            asked[st.name].insert(st.intrusive_add);
            asked[st.name].insert(st.intrusive_release);
        }
        else if (!st.handle.empty())
        {
            asked[handle_type(st.handle, st.name)];
        }
    }
    for (const std::string& t : hotc::used_type_names(sc))
        if (types.wants_facts(t))
        {
            asked[t];
            alias_asked.insert(t); // a C++ alias of a stub handle template: the unsafe gate of operator*
        }
    // A pattern stub ("std.vector<*>") gets the 7.10.7 checks for each instantiation that the
    // script writes (S20b). The rule can change after the parse (a base stub wins), so the check
    // looks the rule up again later.
    std::vector<std::pair<std::string, const StubSrc*>> pattern_uses;
    for (const std::string& t : hotc::used_type_names(sc))
    {
        const hotc::TypeRule r = types.lookup(t);
        if (r.owner.empty() || r.owner == "*" || r.owner.find('*') == std::string::npos)
            continue;
        const StubSrc* src = nullptr;
        for (const StubSrc& ss : all_stubs)
            if (ss.stub->name == r.owner)
                src = &ss; // a later list overrides an earlier one
        if (!src)
            continue;
        const Stub& st = *src->stub;
        asked[t];
        if (!st.intrusive_add.empty() || !st.intrusive_release.empty())
        {
            asked[t].insert(st.intrusive_add);
            asked[t].insert(st.intrusive_release);
        }
        else if (!st.handle.empty())
        {
            asked[handle_type(st.handle, t)];
        }
        pattern_uses.emplace_back(t, src);
    }
    // The native type queries (S20b): the type of a "var" local from a native call or member,
    // and the constness of the member functions that a body calls on a value parameter.
    hotc::NativeQueries native_q = hotc::collect_native_queries(sc);
    for (const auto& [t, ms] : native_q.methods)
    {
        std::set<std::string>& a = asked[t]; // an empty set asks the type facts only
        for (const std::string& m : ms)
            a.insert("const:" + m);
    }
    // The "stable" fact needs the bodies: a second parse answers it (parse_bases), only for a borrow.
    for (const auto& [t, ms] : native_q.stable_methods)
        for (const std::string& m : ms)
            asked[t].insert("stable:" + m);
    std::vector<std::string> query_texts;
    {
        std::set<std::string> uniq;
        for (const auto& [d, q] : native_q.vars)
            if (uniq.insert(q).second)
            {
                query_texts.push_back(q);
                query_texts.push_back(kVarHeadQuery + q);
            }
        for (const std::string& k : native_q.fn_keys)
        {
            query_texts.push_back(kFnQuery + k);
            query_texts.push_back(kFnParamQuery + k);
        }
    }
    // The helpers "enumerate" and "range" are the last fallback of a bare call. A native name in
    // the global namespace wins, so the translator asks the headers about each name that the
    // script calls.
    for (const char* helper : {"enumerate", "range"})
    {
        const std::string h = helper;
        for (size_t at = all_text.find(h); at != std::string::npos; at = all_text.find(h, at + 1))
        {
            const size_t end = at + h.size();
            const bool word_start = at == 0
                || !(std::isalnum(static_cast<unsigned char>(all_text[at - 1])) || all_text[at - 1] == '_'
                    || all_text[at - 1] == '.');
            if (!word_start || end >= all_text.size() || !(all_text[end] == '(' || all_text[end] == ' '))
                continue;
            query_texts.push_back(kGlobalQuery + h);
            break;
        }
    }
    fstep(10);
    // ---- a bare native type name under "using ns;" (doc/module-level.md). In a type position it
    // means "ns::Name", as when the script writes the prefix. The probe tells which namespace
    // declares the name. The rewrite comes after the probe.
    std::map<std::string, std::vector<std::string>> bare_cands; // the name, the qualified candidates
    if (!sc.is_cpp && !sc.using_ns.empty())
    {
        std::set<std::string> script_names;
        for (const ClassDef& cd : sc.classes)
        {
            script_names.insert(cd.name);
            for (const TypeAlias& al : cd.aliases)
                script_names.insert(al.name);
        }
        for (const auto& i : sc.interfaces)
            script_names.insert(i.name);
        for (const auto& al : sc.aliases)
            script_names.insert(al.name);
        for (const auto& en : sc.enums)
            script_names.insert(en.name);
        for (const auto& g : sc.generic_names)
            script_names.insert(g);
        for (const auto& g : sc.generic_display)
            script_names.insert(g.first);
        static const std::set<std::string> words = {"const", "volatile", "void", "var", "auto", "string", "unsigned",
            "signed", "struct", "class", "typename", "enum", "std", "hot", "decltype"};
        auto note = [&](const std::string& t)
        {
            for_each_bare_ident(t, [&](const std::string& id, size_t, size_t)
            {
                if (bare_cands.count(id) || script_names.count(id) || words.count(id) || hotc::builtin_cpp_name(id)
                    || !types.lookup(id).owner.empty())
                    return;
                std::vector<std::string>& quals = bare_cands[id];
                for (const auto& u : sc.using_ns)
                {
                    const std::string q = u.name + "::" + id;
                    if (std::find(quals.begin(), quals.end(), q) == quals.end())
                        quals.push_back(q);
                }
            });
        };
        for (const std::string& t : hotc::used_type_names(sc))
            note(t);
        for (const ForeignVar& v : foreign_vars)
            note(v.field.type);
        hotc::edit_type_texts(sc, [&](std::string& t) { note(t); }, {&foreign_fns, &mod_hooks});
        for (const ClassDef& cd : sc.classes)
        {
            note(cd.base);
            for (const std::string& i : cd.interfaces)
                note(i);
        }
        std::set<std::string> uniq;
        for (const auto& [n, quals] : bare_cands)
        {
            query_texts.push_back(kDeclQuery + n);
            for (const std::string& q : quals)
            {
                if (uniq.insert(q).second)
                    query_texts.push_back(kDeclQuery + q);
                if (types.wants_facts(q))
                    asked[q];
                if (auto m = native_q.methods.find(n); m != native_q.methods.end())
                    for (const std::string& name : m->second)
                        asked[q].insert("const:" + name);
                if (auto m = native_q.stable_methods.find(n); m != native_q.stable_methods.end())
                    for (const std::string& name : m->second)
                        asked[q].insert("stable:" + name);
            }
        }
    }
    // The probe tells if the callee of "X<A>(...)" is a native type or a function template (the second flip).
    // A bare name can also be a name of each "using ns;".
    const auto callee_names = [&](const std::vector<std::string>& parts)
    {
        std::string joined;
        for (const std::string& p : parts)
            joined += (joined.empty() ? "" : "::") + p;
        std::vector<std::string> out{joined};
        if (parts.size() == 1)
            for (const auto& u : sc.using_ns)
                out.push_back(u.name + "::" + joined);
        return out;
    };
    for (const std::vector<std::string>& parts : targ_callees)
        for (const std::string& q : callee_names(parts))
            query_texts.push_back(kDeclQuery + q);
    // S26: the native structs that the script uses. A cursor walk checks them for a code pointer.
    {
        std::set<std::string> script_class_names;
        for (const ClassDef& cd : sc.classes)
            script_class_names.insert(cd.name);
        std::set<std::string> uniq;
        for (const std::string& t : hotc::used_type_names(sc))
        {
            if (t.empty() || !(std::isalpha(static_cast<unsigned char>(t[0])) || t[0] == '_' || t[0] == ':'))
                continue;
            if (t.find_first_of("*&< ") != std::string::npos || t.rfind("std::", 0) == 0)
                continue;
            if (script_class_names.count(t) || hotc::builtin_cpp_name(t) || t == "void" || t == "var" || t == "string")
                continue;
            if (uniq.insert(t).second)
                query_texts.push_back(kCodeQuery + t);
        }
    }
    // A script type with the name of a C++ type from the headers binds to the host (task 42).
    {
        std::set<std::string> uniq;
        for (const ClassDef& cd : sc.classes)
            if (uniq.insert(cd.name).second)
                query_texts.push_back(kGlobalTypeQuery + cd.name);
        for (const hotc::ast::EnumDef& e : sc.enums)
            if (uniq.insert(e.name).second)
                query_texts.push_back(kGlobalTypeQuery + e.name);
    }
    // Task 37: the types with a bounds test for "a[i]". A stub with [checked] and the entries Vector
    // and Array give a specialization of hot::checked_index. The module header gets it only when the headers declare the
    // name (the query "@decl:"): the name of a stub can be a type that the script does not include.
    struct CheckedSpec
    {
        std::string name; // the qualified name with the placeholder, no arguments
        std::string text; // the specialization
        const StubSrc* src = nullptr; // the stub, or null for an entry
        bool pattern = false; // the stub is "Name<*>"
        bool handle = false; // a hot::is_handle specialization: written for a class template only
        std::string kind = {}; // not empty: the spec is written only for this kind of the name
        int entry = -1; // the StdTypes member of an entry spec: written only when the unit uses the entry
    };
    std::vector<CheckedSpec> checked_specs;
    // The key of a "@head:" query for a head path, and "the entry is not the default".
    const hotc::StdEntries std_defaults = hotc::StdEntries::defaults(in.format_lib, in.view_type);
    auto head_key = [](const std::vector<std::string>& path)
    {
        std::string key;
        for (size_t i = 0; i < path.size(); ++i)
            key += (i ? "::" : "") + path[i];
        return key;
    };
    // The entries that name a type, not a value, a function or a namespace.
    auto entry_is_type = [](hotc::StdTypes m)
    {
        using M = hotc::StdTypes;
        return m != M::Nullopt && m != M::MakeShared && m != M::Format && (m < M::Get || m > M::Data); // Get to Data: the helper functions
    };
    auto entry_moved = [&](hotc::StdTypes m)
    {
        const auto& path = entries.entry[static_cast<size_t>(m)].type.path;
        return !path.empty() && path != std_defaults.entry[static_cast<size_t>(m)].type.path;
    };
    if (!sc.is_cpp)
    {
        std::map<std::string, const StubSrc*> checked; // a later stub of the same name wins
        for (const StubSrc& ss : all_stubs)
            if (!ss.stub->derived && !ss.stub->is_struct)
                checked[ss.stub->name] = ss.stub->checked_index ? &ss : nullptr;
        for (const auto& [name, src] : checked)
        {
            if (!src)
                continue;
            const bool pattern = name.size() > 3 && name.compare(name.size() - 3, 3, "<*>") == 0;
            const std::string base = pattern ? name.substr(0, name.size() - 3) : name;
            const std::string plain = "template <> struct checked_index< ::" + base + "> : std::true_type {};";
            const std::string tpl = "template <class... A> struct checked_index< ::" + base + "<A...>> : std::true_type {};";
            if (src->stub->bare)
            {
                // The probe tells a class ("1") from a class template ("t").
                checked_specs.push_back({base, plain, src, false, false, "1"});
                checked_specs.push_back({base, tpl, src, true, false, "t"});
            }
            else
                checked_specs.push_back({base, pattern ? tpl : plain, src, pattern});
        }
        // The traits of the entries (std_entries.h) for the probe kind of the head: "t" type
        // parameters only, "o" a non-type parameter, "1" a class. The runtime has the traits of the
        // std types (deref.h, state.h, handles.h), so an entry with the default head gives no text.
        // The allocator, the hash and the order of a container count as free of code.
        const hotc::StdEntries std_defaults = hotc::StdEntries::defaults(in.format_lib, in.view_type);
        // The text of an entry spec has the marker "\x02" for the head. The head is the answer of the
        // query "@head:" for the written head: an alias ("ea::vector") or a typedef ("eastl::string")
        // gives the real class template ("eastl::vector", "eastl::basic_string").
        auto entry_spec = [&](hotc::StdTypes m, const char* kind, const std::string& pre, const std::string& args,
                              const std::string& base, bool handle = false)
        {
            if (!entry_moved(m))
                return;
            CheckedSpec spec;
            spec.name = head_key(entries.entry[static_cast<size_t>(m)].type.path);
            spec.text = pre + " ::\x02" + args + "> : " + base + " {};";
            spec.kind = handle ? "" : kind;
            spec.handle = handle;
            spec.entry = static_cast<int>(m);
            checked_specs.push_back(std::move(spec));
        };
        using M = hotc::StdTypes;
        entry_spec(M::Vector, "t", "template <class... A> struct checked_index<", "<A...>", "std::true_type");
        entry_spec(M::Array, "o", "template <class T, auto N> struct checked_index<", "<T, N>", "std::true_type");
        // The non-type parameters of "eastl::deque" and "eastl::span". A view is also a span: no copy.
        entry_spec(M::Deque, "o", "template <class T, class A, auto N> struct checked_index<", "<T, A, N>", "std::true_type");
        for (const char* trait : {"checked_index<", "detail::is_span<"})
            entry_spec(M::Span, "o", std::string("template <class T, auto N> struct ") + trait, "<T, N>", "std::true_type");
        // The pack "<A...>" fits a template with one parameter too. The element types come from the members.
        auto member_of = [&](M, const char* member) { return std::string("typename ::\x02<A...>::") + member; };
        for (M m : {M::Vector, M::Optional})
            entry_spec(m, "t", "template <class... A> struct holds_no_code<", "<A...>",
                "holds_no_code<" + member_of(m, "value_type") + ">");
        // The runtime puts the std::array trait in default_holds_no_code, so an alias of std::array is no redefinition.
        entry_spec(M::Array, "o", "template <class T, auto N> struct holds_no_code<", "<T, N>", "holds_no_code<T>");
        entry_spec(M::String, "t", "template <class... R> struct holds_no_code<", "<R...>", "std::true_type");
        entry_spec(M::String, "1", "template <> struct holds_no_code<", "", "std::true_type");
        for (M m : {M::Map, M::UnorderedMap})
            entry_spec(m, "t", "template <class... A> struct holds_no_code<", "<A...>",
                "std::bool_constant<holds_no_code<" + member_of(m, "key_type") + ">::value && holds_no_code<"
                    + member_of(m, "mapped_type") + ">::value>");
        entry_spec(M::Function, "t", "template <class... A> struct holds_no_code<", "<A...>", "std::false_type");
        entry_spec(M::SharedPtr, "t", "template <class T> struct is_handle<", "<T>", "std::true_type", true);
        // A custom handle template "Name<$T>" of a stub, for example an intrusive smart pointer of
        // the host: hot::is_handle is true for it, so "h.x" reads through the handle.
        for (const std::string& head : types.custom_handle_templates())
        {
            CheckedSpec spec;
            spec.name = head;
            spec.text = "template <class T> struct is_handle< ::" + head + "<T>> : std::true_type {};";
            spec.handle = true;
            checked_specs.push_back(std::move(spec));
        }
        // A stub with a handle that has a weak type is a weak source: hot::CheckedPtr<T> keeps a
        // pointer field of T. A class with weak_from_this() has its own traits: the guard skips it.
        for (const hotc::TypeModel::StubWeakSource& w : types.stub_weak_sources())
        {
            CheckedSpec spec;
            spec.name = w.name;
            spec.text = "template <class U> struct weak_ref_traits<U, std::enable_if_t<std::is_same_v<U, ::" + w.name
                + "> && !detail::has_weak_from_this<U>::value>> : " + w.bases + " {};";
            spec.kind = "1";
            checked_specs.push_back(std::move(spec));
        }
        std::set<std::string> uniq;
        for (const CheckedSpec& c : checked_specs)
        {
            if (const std::string q = c.entry >= 0 ? kHeadQuery + c.name : kDeclQuery + c.name;
                uniq.insert(q).second)
                query_texts.push_back(q);
            // The head of a bare stub: a stub of an entry type needs the header of the entry (see the end).
            if (c.src && c.src->stub->bare && uniq.insert(kHeadQuery + c.name).second)
                query_texts.push_back(kHeadQuery + c.name);
        }
        // The heads of the moved entries, of their defaults and of the written types: a written type
        // uses an entry when both have the same head (see the end).
        for (size_t m = 0; m < hotc::kStdTypesCount; ++m)
            if (entry_moved(static_cast<hotc::StdTypes>(m)) && entry_is_type(static_cast<hotc::StdTypes>(m)))
            {
                for (const std::vector<std::string>* path : {&std::as_const(entries.entry[m].type.path), &std_defaults.entry[m].type.path})
                    if (uniq.insert(kHeadQuery + head_key(*path)).second)
                        query_texts.push_back(kHeadQuery + head_key(*path));
                for (const std::vector<std::string>& path : entries.heads)
                    if (uniq.insert(kHeadQuery + head_key(path)).second)
                        query_texts.push_back(kHeadQuery + head_key(path));
            }
        for (const StubSrc& ss : all_stubs)
            if (ss.stub->ptr_args && uniq.insert(ss.stub->name).second)
                query_texts.push_back(kDeclQuery + ss.stub->name);
        for (const LayoutHeads& l : layout_heads)
            for (const std::vector<std::string>* path : {&l.mine, &l.now})
                if (uniq.insert(kHeadQuery + head_key(*path)).second)
                    query_texts.push_back(kHeadQuery + head_key(*path));
    }
    std::vector<FactReq> reqs;
    const std::vector<std::string> handle_tpls = types.custom_handle_templates();
    for (auto& [t, ms] : asked)
        reqs.push_back({t, std::vector<std::string>(ms.begin(), ms.end()),
            alias_asked.count(t) ? handle_tpls : std::vector<std::string>()});

    fstep(11);
    // ---- libclang: parse the imports and read the native base classes.
    // The headers of the entries that a file sets. The probe includes them.
    std::vector<std::string> entry_headers;
    for (const hotc::StdEntry& e : entries.entry)
        if (e.from_user && !e.header.empty()
            && std::find(entry_headers.begin(), entry_headers.end(), e.header) == entry_headers.end())
            entry_headers.push_back(e.header);
    // The native headers that only the file system of the host holds go to libclang in memory.
    if (!is_cpp_script)
    {
        std::vector<std::string> dirs{dir_of(opt.input)};
        for (const std::string& d : in.include_dirs)
            dirs.push_back(d);
        res.virtual_files = collect_virtual_headers(in.fs.get(), sc.imports, dirs);
    }
    // The generated file includes the standard headers of kStdPrelude before the imports. The probe
    // includes them too. Then a type such as "std.string" is complete in the facts as in the output.
    // "shared_probe" has no "#line" of the script: a kept unit (probe_unit) then has the same preamble for
    // all scripts with the same imports. Its messages come from a plain parse of "probe" (see parse_bases).
    std::string probe = std::string(kStdPrelude) + kProbeRuntimeStd;
    // The probe then knows the head of each entry.
    for (const std::string& h : entry_headers)
        probe += "#include " + h + "\n";
    std::string shared_probe = probe;
    for (const auto& im : sc.imports)
    {
        probe +=
            "#line " + std::to_string(im.line) + " \"" + esc(file_at(im.pos)) + "\"\n#include " + im.target() + "\n";
        shared_probe += "#include " + im.target() + "\n";
    }
    // The namespaces of "using ns;" come after the includes. The facts then find a name of a namespace.
    for (const auto& u : sc.using_ns)
    {
        probe += "#line " + std::to_string(u.line) + " \"" + esc(file_at(u.pos)) + "\"\nusing namespace "
            + u.name + ";\n";
        shared_probe += "using namespace " + u.name + ";\n";
    }
    // No error limit. The facts file can have many errors (one for each unknown type). The default
    // limit of 20 gives a "too many errors" fatal error, and this is not an error of the imports.
    const std::vector<std::string> args = clang_args(opt);
    std::set<std::string> import_paths, base_names;
    for (const auto& im : sc.imports)
        import_paths.insert(im.path);
    for (const auto& cd : sc.classes)
    {
        if (!cd.base.empty() && !class_by_name.count(cd.base) && !(cd.is_value && hotc::is_exception_base(cd.base)))
            base_names.insert(cd.base);
        for (const std::string& i : cd.interfaces)
            base_names.insert(i);
        for (const std::string& n : {cd.base}) // the qualified forms of a bare base name
            if (auto bc = bare_cands.find(n); bc != bare_cands.end())
                base_names.insert(bc->second.begin(), bc->second.end());
        for (const std::string& i : cd.interfaces)
            if (auto bc = bare_cands.find(i); bc != bare_cands.end())
                base_names.insert(bc->second.begin(), bc->second.end());
    }
    // The key: the flags, the current directory, the imports (the order does not matter), the headers of
    // the entries and the handle templates.
    std::string key = std::filesystem::current_path().string() + "\n";
    for (const auto& a : args)
        key += a + "\n";
    for (const auto& p : import_paths)
        key += "#" + p + "\n";
    for (const auto& u : sc.using_ns)
        key += "using " + u.name + "\n";
    for (const std::string& h : entry_headers)
        key += "entry " + h + "\n";
    for (const std::string& h : handle_tpls)
        key += "handle " + h + "\n";
    // A host file system gives other files than the disk. Another file system, or another set of
    // virtual headers, is another key. The stamps of the entry then check the versions.
    hot::FileSystem* fs = in.fs.get();
    if (fs)
    {
        key += "fs:" + std::to_string(fs->id()) + "\n";
        for (const auto& v : res.virtual_files)
            key += "@" + v.first + "\n";
    }
    std::vector<std::string> script_class_names;
    for (const ClassDef& cd : sc.classes)
        script_class_names.push_back(cd.name);
    Hierarchy hier; // must outlive every use of "types"
    FactMap facts;
    hotc::ParamMemo param_memo; // the parameter analysis of the classes that are done (S25)
    std::map<std::string, std::string> query_answers;
    phases.next(nullptr); // the parse and the lock wait have their own fields
    // Without the bodies parse the "stable" fact is not asked: a cached answer still reaches "facts".
    std::vector<FactReq> reqs_run = reqs;
    if (!in.allow_body_parse)
        for (FactReq& r : reqs_run)
            r.members.erase(std::remove_if(r.members.begin(), r.members.end(),
                                [](const std::string& m) { return m.rfind("stable:", 0) == 0; }),
                r.members.end());
    const std::map<std::string, BaseInfo> bases = session_bases(session, key, base_names, reqs_run, query_texts,
        [&](std::map<std::string, BaseInfo>& out, std::vector<FileStamp>& files, Hierarchy& h, FactMap& fm,
            std::map<std::string, std::string>& qa, const std::set<std::string>& names_in,
            const std::vector<FactReq>& reqs_in, const std::vector<std::string>& queries_in, bool fresh, bool delta,
            ProbeIndex& index)
    {
        parse_bases(probe, shared_probe, args, names_in, import_paths, out, files, h, reqs_in, fm, queries_in, qa,
            res.virtual_files, fs, in.probe_unit ? &session.probe_cache : nullptr, key, fresh, delta, index,
            &res.timing, in.body_job, script_class_names);
    },
        hier, facts, query_answers, fs, &res.dependencies, &res.shadow_paths, &res.parse_start_ns,
        &res.timing, in.unknown_marker);
    for (const LayoutHeads& l : layout_heads) // no answer: the heads differ
        if (const std::string& h = query_answers[kHeadQuery + head_key(l.mine)];
            h.empty() || h != query_answers[kHeadQuery + head_key(l.now)])
            fail_at(map, l.pos, l.msg);
    if (!in.allow_body_parse) // the facts that no earlier bodies parse answered: the stale rule takes them as stable
        for (const FactReq& r : reqs)
            for (const std::string& m : r.members)
                if (m.rfind("stable:", 0) == 0 && !facts[r.type].members.count(m))
                    ++res.timing.body_unknown;
    for (const auto& [bname, bi] : bases)
        for (const NativeVirtual& v : bi.virtuals)
        {
            hotc::VirtualMethod m;
            m.name = v.name;
            m.owner = v.owner;
            // The Hot++ form of the type (design 04): "readonly Node*", "in T", "T" for a counted pointer.
            const bool forms = v.forms.ok && v.forms.params.size() == v.ptypes.size();
            m.ret_script = forms ? hotc::form_text(hotc::with_model(v.forms.result, types)) : hotc::script_type_text(v.ret);
            std::string sig = "(";
            for (size_t i = 0; i < v.ptypes.size(); ++i)
            {
                m.param_types.push_back(forms ? hotc::form_text(hotc::with_model(v.forms.params[i], types))
                                              : hotc::script_type_text(v.ptypes[i]));
                m.param_names.push_back(i < v.param_names.size() ? v.param_names[i] : "arg" + std::to_string(i));
                sig += (i ? ", " : "") + m.param_types.back() + " " + m.param_names.back();
            }
            m.signature = sig + ")";
            m.is_const = v.is_const;
            m.pure = v.pure;
            m.native = true;
            res.base_virtuals[bname].push_back(std::move(m));
        }
    fstep(12);
    phases.next(&res.timing.lower_ns);
    // The rewrite of the bare names (see bare_cands). A name that two namespaces declare is an error.
    std::map<std::string, std::string> bare_map;
    if (!bare_cands.empty())
    {
        for (const auto& [n, quals] : bare_cands)
        {
            auto declared = [&](const std::string& q)
            {
                const std::string k = query_answers[kDeclQuery + q];
                return !k.empty() && k != "0" && k != "f";
            };
            if (declared(n))
                continue; // the global name wins, as in C++
            std::vector<std::string> hits;
            for (const std::string& q : quals)
                if (declared(q))
                    hits.push_back(q);
            if (hits.size() == 1)
                bare_map[n] = hits[0];
            else if (hits.size() > 1)
                fail_at(map, sc.using_ns.front().pos,
                    "the type name '" + n + "' is in the namespaces '" + hits[0] + "' and '" + hits[1]
                        + "'. Write the namespace prefix");
        }
    }
    // The facts of native member functions for the stale rule of the checker (borrow_flow.h).
    hotc::NativeMethodFacts method_facts;
    // The module variables and free functions for the stale rule. The free functions move to
    // "fn_cls" later; that code points "fns" at the new place.
    hotc::ModuleFacts module_facts;
    module_facts.vars = module_vars; // with the variables of the imports
    module_facts.fns = {&sc.fns, &foreign_fns};
    // A bare name has the facts of its namespace name (bare_map).
    const auto facts_of = [&facts, &bare_map](const std::string& type)
    {
        auto it = facts.find(type);
        if (it == facts.end())
            if (auto b = bare_map.find(type); b != bare_map.end())
                it = facts.find(b->second);
        return it;
    };
    method_facts.method = [&facts, facts_of](const std::string& type, const std::string& method)
    {
        auto it = facts_of(type);
        if (it == facts.end() || !it->second.known)
            return '?';
        auto has = it->second.members.find("has:" + method);
        if (has == it->second.members.end())
            return '?';
        if (!has->second)
            return 'n';
        // A writer with a const twin ("begin", "find", "data") is a read accessor: the stale rule takes
        // the call as a read on each receiver. The non-const twin gives write access, but it does not
        // change the shape.
        for (const char* k : {"const:", "twin:"})
            if (auto c = it->second.members.find(k + method); c != it->second.members.end() && c->second)
                return 'c';
        return 'w';
    };
    method_facts.stable = [&facts, facts_of, allow_body_parse = in.allow_body_parse](const std::string& type, const std::string& method)
    {
        auto it = facts_of(type);
        if (it == facts.end())
            return false;
        auto m = it->second.members.find("stable:" + method);
        if (m == it->second.members.end())
            return !allow_body_parse; // unknown without the bodies parse: no editor false error
        return m->second;
    };
    const auto class_facts = [&facts](const std::string& name)
    {
        auto it = facts.find(name);
        hotc::TypeModel::ClassFacts c;
        if (it != facts.end())
        {
            c.known = it->second.known && it->second.is_class;
            c.plain = it->second.plain;
            c.shared_from_this = it->second.esft;
            c.is_enum = it->second.is_enum;
            c.is_union = it->second.is_union;
            c.no_default_ctor = it->second.no_default_ctor;
            c.shared_like = it->second.shared_like;
            c.shared_like = c.shared_like || it->second.stub_handle;
        }
        return c;
    };
    // The second flip: the native bases are known now, so a native class with a handle from its base
    // is the handle too. A bare name gets its namespace from bare_map.
    if (!sc.is_cpp && !hotc::g_old_class_meaning)
    {
        hotc::TypeModel based = types;
        based.set_bases([&hier](const std::string& name)
        {
            auto it = hier.find(name);
            return it == hier.end() ? std::vector<std::string>{} : it->second;
        });
        hotc::TypeModel valued = based;
        valued.set_classes(class_facts); // "Value<X>" of a class with a "class *;" handle needs the class facts
        const hotc::NativeHandleFn native = [&](const std::string& word, bool for_value)
        {
            const auto it = bare_map.find(word);
            return (for_value ? valued : based).is_handle_value(it == bare_map.end() ? word : it->second);
        };
        const hotc::TypeCalleeFn type_callee = [&](const std::vector<std::string>& parts)
        {
            if (parts.size() == 1 && (types.is_script_class(parts[0]) || std::find(sc.generic_names.begin(), sc.generic_names.end(), parts[0]) != sc.generic_names.end()))
                return 't';
            // A name that the probe answers as not declared ("0") is a function call too: the design default.
            // '?' is for no answer at all (no probe).
            char kind = '?';
            for (const std::string& q : callee_names(parts))
            {
                const std::string& k = query_answers[kDeclQuery + q];
                for (const std::string& p : ptr_args)
                    if (p == q)
                        return 't';
                if (!k.empty() && k != "0" && k != "f")
                    return 't';
                if (k == "f" || k == "0")
                    kind = 'f';
            }
            return kind;
        };
        const hotc::HandleRoleFn roles = [&](const std::string& head, const std::string& word)
        {
            const auto it = bare_map.find(word);
            return based.handle_role(head, it == bare_map.end() ? word : it->second);
        };
        hotc::flip_counted_types(sc, types, false, {&foreign_fns, &mod_hooks}, &native, &type_callee, nullptr,
            &roles);
        for (ForeignVar& v : foreign_vars)
        {
            hotc::flip_counted_field(v.field, types, false, &native);
            module_vars[v.field.name] = v.field.type;
        }
        for (const ClassDef& cd : sc.classes)
            if (cd.name == kModuleName)
                for (const Field& f : cd.fields)
                    if (module_vars.count(f.name))
                        module_vars[f.name] = f.type;
    }
    if (!bare_map.empty())
    {
        auto fix = [&](std::string& t)
        {
            std::string out;
            size_t last = 0;
            for_each_bare_ident(t,
                [&](const std::string& id, size_t b, size_t e)
                {
                    if (auto it = bare_map.find(id); it != bare_map.end())
                    {
                        out += t.substr(last, b - last) + it->second;
                        last = e;
                    }
                });
            if (last == 0 && out.empty())
                return;
            out += t.substr(last);
            t = std::move(out);
        };
        if (!bare_map.empty())
        {
            hotc::edit_type_texts(sc, fix, {&foreign_fns, &mod_hooks});
            for (ClassDef& cd : sc.classes)
            {
                fix(cd.base);
                for (std::string& i : cd.interfaces)
                    fix(i);
            }
            // The type model copied the bases before the rewrite. It needs the new texts.
            types.add_script_classes(sc.classes);
            // The table of the module variables (the static fields too) holds the types of the script.
            for (auto& [name, type] : module_vars)
                fix(type);
            // The alias guard compares the types by text: give the variables of each unit the same names (HOT-174).
            for (auto& [unit, vars] : unit_vars)
                for (auto& [name, type] : vars)
                    fix(type);
            for (ForeignVar& v : foreign_vars)
            {
                fix(v.field.type);
                fix(v.field.script_type);
            }
        }
    }
    // "Value<C>" of a native class has its tree only after the second flip: set the value flags again.
    if (!sc.is_cpp)
    {
        for (ClassDef& cd : sc.classes)
            hotc::resolve_value_uses(cd, types);
        for (hotc::ast::InterfaceDef& d : sc.interfaces)
            hotc::resolve_value_uses(d, types);
    }
    // A stub weak source gets its traits only when the headers declare the stub name as written.
    // Else a pointer field of the class is not a CheckedPtr (the borrowed finding applies).
    if (!sc.is_cpp)
    {
        std::set<std::string> declared;
        for (const hotc::TypeModel::StubWeakSource& w : types.stub_weak_sources())
            if (query_answers[kDeclQuery + w.name] == "1")
                declared.insert(w.name);
        types.set_declared_weak_sources(std::move(declared));
    }
    // The imported scripts, and for a .cpp script the headers of the host file system.
    for (const auto& im : res.imports)
        res.dependencies.push_back(im.first);
    if (is_cpp_script)
        for (const auto& v : res.virtual_files)
            res.dependencies.push_back(v.first);
    {
        std::set<std::string> dep_seen;
        std::vector<std::string> unique;
        for (const std::string& d : res.dependencies)
        {
            std::string g = std::filesystem::path(d).generic_string(); // one form: "/" also on Windows
            if (dep_seen.insert(g).second)
                unique.push_back(std::move(g));
        }
        res.dependencies = std::move(unique);
    }
    for (auto& [d, q] : native_q.vars)
        d->native_type = query_answers[q];
    // The hooks of the call-site conversion of a handle to a native parameter (task 33, phase 3).
    // The conversion needs the answer of all overloads (filtered by the number of arguments as
    // native_arg does) to agree on the form and on the handle type.
    auto wire_native_hooks = [&native_q, &query_answers, &types, &method_facts, &facts](RCtx& cx)
    {
        cx.native_key = [&native_q](const hotc::ast::CallExpr& c) -> std::string
        {
            auto it = native_q.calls.find(&c);
            return it == native_q.calls.end() ? std::string() : it->second.native;
        };
        // The carrier of the parameter type "T*", "const T*" or "T**" with no other mark. The text has no
        // space. Empty for any other type. Rules (memory safety): a scalar T passes one element only,
        // so "const float*" (a data pointer that native code reads past) is refused ("x:T"); a scalar
        // "T*" is an out-parameter and is accepted. A value struct is accepted with or without const.
        // "v:T" is the value form ("hot::as_ptr(x)"). "o:T*" is the out-pointer form for "T**"
        // ("hot::as_out_ptr(p)").
        auto value_pointee = [](std::string p) -> std::string
        {
            while (!p.empty() && (static_cast<unsigned char>(p[0]) < 0x20 || p[0] == ' '))
                p.erase(0, 1);
            while (!p.empty() && p.back() == ' ')
                p.pop_back();
            if (p.empty() || p.back() != '*')
                return {};
            p.pop_back();
            while (!p.empty() && p.back() == ' ')
                p.pop_back();
            bool out_ptr = false;
            if (!p.empty() && p.back() == '*')
            { // "T**": exactly one more "*"
                out_ptr = true;
                p.pop_back();
                while (!p.empty() && p.back() == ' ')
                    p.pop_back();
            }
            bool is_const = false;
            if (p.rfind("const ", 0) == 0)
            {
                is_const = true;
                p.erase(0, 6);
            }
            if (p.empty() || p.find_first_of("*&") != std::string::npos)
                return {};
            std::string core;
            for (char c : hotc::canonical_type(p, nullptr, true))
                if (c != ' ' && c != '\t')
                    core += c;
            if (core == "void")
                return {};
            if (out_ptr)
                return is_const ? std::string() : "o:" + core + "*";
            static const std::set<std::string> scalars = {"int", "unsigned", "unsignedint", "long", "short", "float",
                "double", "bool", "char", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t",
                "uint64_t", "size_t", "ptrdiff_t", "intptr_t", "uintptr_t", "longlong", "unsignedlong",
                "unsignedlonglong", "unsignedchar", "unsignedshort", "signedchar", "wchar_t", "char8_t", "char16_t",
                "char32_t"};
            if (is_const && scalars.count(core))
                return "x:" + core; // refused: the lowering reports it for a matching argument
            return "v:" + core;
        };
        // The parameter spellings of each overload of the native function "key" that can take "argc"
        // arguments. A last field "+" marks an overload that takes more arguments (a pack).
        cx.native_overloads = [&query_answers](const std::string& key, size_t argc)
        {
            std::vector<std::vector<std::string>> out;
            auto it = query_answers.find(kFnParamQuery + key);
            if (it == query_answers.end())
                return out;
            std::stringstream ss(it->second);
            for (std::string overload; std::getline(ss, overload, ';');)
            {
                std::vector<std::string> ps;
                std::stringstream ps_stream(overload);
                for (std::string p; std::getline(ps_stream, p, '\t');)
                {
                    while (!p.empty() && static_cast<unsigned char>(p[0]) < 0x20)
                        p.erase(0, 1); // a mark byte of the answer
                    ps.push_back(p);
                }
                const bool pack = !ps.empty() && ps.back() == "+";
                if (argc > ps.size() - (pack ? 1 : 0) && !pack)
                    continue; // too many arguments: not this overload
                out.push_back(std::move(ps));
            }
            return out;
        };
        cx.native_method = method_facts.method;
        // A native class that holds its value: no pointer, no "operator->", no handle (HOT-176).
        cx.native_value = [&facts](const std::string& type)
        {
            auto it = facts.find(type);
            return it != facts.end() && it->second.known && it->second.is_class && !it->second.arrow
                && !it->second.shared_like && !it->second.stub_handle;
        };
        cx.native_carrier = [&query_answers, &types, value_pointee](const std::string& key, size_t arg, size_t argc) -> std::string
        {
            auto it = query_answers.find(kFnParamQuery + key);
            if (it == query_answers.end() || it->second.empty())
                return {};
            std::string result;
            bool any = false;
            std::stringstream ss(it->second);
            for (std::string overload; std::getline(ss, overload, ';');)
            {
                std::vector<std::string> ps;
                std::stringstream ps_stream(overload);
                for (std::string p; std::getline(ps_stream, p, '\t');)
                    ps.push_back(p);
                const bool pack = !ps.empty() && ps.back() == "+";
                if (pack)
                    ps.pop_back();
                if (argc > ps.size() && !pack)
                    continue; // too many arguments: not this overload
                if (arg >= ps.size())
                    return {}; // a pack or a variadic argument: no conversion
                // An eastl::span or a std::span parameter, by value or by const reference (gap G22): "s:".
                std::string pt = ps[arg];
                while (!pt.empty() && static_cast<unsigned char>(pt[0]) < 0x20)
                    pt.erase(0, 1); // a mark byte of the answer
                if (pt.rfind("const ", 0) == 0)
                    pt.erase(0, 6);
                while (!pt.empty() && (pt.back() == '&' || pt.back() == ' '))
                    pt.pop_back();
                if (pt.rfind("eastl::span<", 0) == 0 || pt.rfind("std::span<", 0) == 0 || pt.rfind("std::__1::span<", 0) == 0)
                {
                    if (any && result != "s:")
                        return {};
                    result = "s:";
                    any = true;
                    continue;
                }
                char form = types.carrier_form(ps[arg]);
                std::string t = types.carrier_of(ps[arg]);
                if (!form || t.empty())
                {
                    // A "T*" or "const T*" of a value type: the script passes the lvalue "x" and
                    // the call writes "hot::as_ptr(x)". The form is 'v' and the text is the type.
                    const std::string vp = value_pointee(ps[arg]);
                    if (vp.empty())
                        return {};
                    if (any && vp != result)
                        return {};
                    result = vp;
                    any = true;
                    continue;
                }
                const std::string r = std::string(1, form) + ":" + t;
                if (any && r != result)
                    return {};
                result = r;
                any = true;
            }
            return result;
        };
    };
    {
        std::set<std::string> globals;
        for (const std::string& q : query_texts)
            if (is_global_query(q) && query_answers[q] == "1")
                globals.insert(q.substr(8));
        types.set_native_globals(std::move(globals));
    }
    // A script type must not have the name of a C++ type from the headers: the module would bind to
    // the member functions of the host.
    {
        auto same_name = [&](const std::string& name, uint32_t pos)
        {
            auto it = query_answers.find(kGlobalTypeQuery + name);
            if (it == query_answers.end() || it->second.empty())
                return;
            const std::string from = it->second == "?" ? std::string() : " from the header '" + it->second + "'";
            g_diag.add(pos, map,
                "the script type '" + name + "' has the same name as a C++ type" + from + ". Rename the script type.");
        };
        for (const ClassDef& cd : sc.classes)
            same_name(cd.name, cd.pos);
        for (const hotc::ast::EnumDef& e : sc.enums)
            same_name(e.name, e.pos);
        if (!g_diag.items.empty())
            throw TranslateAbort{};
    }
    types.set_classes(class_facts);
    {
        std::set<std::string> enum_names;
        for (const hotc::ast::EnumDef& e : sc.enums)
            enum_names.insert(e.name);
        types.set_script_enums(std::move(enum_names));
    }

    // ---- the checks of the stubs (design 7.10.7). A type that libclang does not know is skipped.
    // "type" is the stub name, or an instantiation of a pattern stub. "from" names the pattern.
    auto check_stub = [&](const StubSrc& ss, const std::string& type, const std::string& from)
    {
        const Stub& st = *ss.stub;
        auto err = [&](const std::string& msg)
        {
            g_diag.add(st.pos, *ss.map, msg + from);
            g_diag.items.back().file = ss.file;
        };
        auto tf = facts.find(type);
        if (tf == facts.end() || !tf->second.known)
            return;
        const TypeFacts& f = tf->second;
        if (st.is_value)
        {
            if (!f.copy)
                err("'value' needs a copy constructor: '" + type + "' has none");
            if (!f.nothrow_move)
                err("'value' needs a nothrow move constructor: '" + type
                    + "' has none. The reload moves the state block with it");
            if (f.polymorphic && !f.final_)
                err("'value' on the polymorphic type '" + type
                    + "' is not allowed, because a copy can slice. Mark the type 'final' or use a handle");
        }
        if (!st.intrusive_add.empty() || !st.intrusive_release.empty())
        {
            for (const std::string& m : {st.intrusive_add, st.intrusive_release})
            {
                auto mit = f.members.find(m);
                if (mit != f.members.end() && !mit->second)
                    err("'intrusive' method '" + m + "' is not a usable member of '" + type
                        + "'. It must exist and must not be overloaded");
            }
        }
        else if (!st.handle.empty())
        {
            const std::string ht = handle_type(st.handle, type);
            auto hit = facts.find(ht);
            if (hit != facts.end() && hit->second.known && !hit->second.arrow)
                err("'handle' needs 'operator->': the handle type '" + ht + "' has none");
        }
    };
    for (const StubSrc& ss : all_stubs)
        if (is_exact(ss.stub->name))
            check_stub(ss, ss.stub->name, ss.stub->derived ? " (the rule 'class : " + ss.stub->name + "')" : "");
    // A rule "class : Base;" is not for the subclasses of a script class: they have no native storage.
    for (const StubSrc& ss : all_stubs)
    {
        const Stub& st = *ss.stub;
        const bool storage = !st.handle.empty() || !st.intrusive_add.empty() || !st.intrusive_release.empty();
        if (st.derived && storage && class_by_name.count(st.name))
        {
            g_diag.add(st.pos, *ss.map,
                "'class : " + st.name + "': a storage rule for the subclasses of a script class is not allowed");
            g_diag.items.back().file = ss.file;
        }
        else if (!st.derived && st.is_self && !st.cpp_prelude.empty() && is_exact(st.name)
            && !class_by_name.count(st.name) && !st.is_struct)
        {
            g_diag.warn(st.pos, *ss.map,
                "'cpp_prelude' with 'self' has no effect on the native type '" + st.name + "': it has no shell");
            g_diag.warnings.back().file = ss.file;
        }
    }
    // A stub with [checked] must fit the kind of its name: "Name" a class, "Name<*>" a class
    // template with type parameters only. The bare form "Name" is either. The message gives the fix.
    for (const CheckedSpec& c : checked_specs)
    {
        if (!c.src || (c.src->stub->bare && c.pattern))
            continue; // a bare stub has two specs: one message
        const std::string user = c.name;
        const std::string kind = query_answers[kDeclQuery + user];
        const std::string shown = user + (c.pattern ? "<*>" : "");
        std::string msg;
        if (kind == "f")
            msg = "'checked' on '" + shown + "': it is a function template, not a type; for a function template write "
                  "[native, ptr_args] " + user;
        else if (!c.src->stub->bare && !c.pattern && kind == "t")
            msg = "'checked' on '" + user + "': it is a class template; write '" + user + "<*>' or the bare stub '"
                + user + ";'";
        else if (kind == "o")
            msg = "'checked' on '" + shown + "': '" + user + "' is an alias template or has a non-type parameter; "
                  "a stub cannot name it. For an array type use the entry StdTypes.Array. Else name the real class "
                  "of the alias in a stub";
        else if (c.pattern && kind == "1")
            msg = "'checked' on '" + user + "<*>': '" + user + "' is not a class template; write it as '" + user + "'";
        if (!msg.empty())
        {
            g_diag.add(c.src->stub->pos, *c.src->map, msg);
            g_diag.items.back().file = c.src->file;
        }
    }
    // A stub with [ptr_args] names a function template, not a type.
    for (const StubSrc& ss : all_stubs)
    {
        if (!ss.stub->ptr_args)
            continue;
        const std::string user = ss.stub->name;
        if (const std::string& kind = query_answers[kDeclQuery + user]; kind == "1" || kind == "t" || kind == "o")
        {
            g_diag.add(ss.stub->pos, *ss.map, "'ptr_args' on '" + user + "': it is a type, not a function template; "
                "for a container type write [native, checked] " + user);
            g_diag.items.back().file = ss.file;
        }
    }
    if (!g_diag.items.empty())
        throw TranslateAbort{};

    types.set_bases([&hier](const std::string& name)
    {
        auto it = hier.find(name);
        return it == hier.end() ? std::vector<std::string>{} : it->second;
    });
    // The instantiations of the pattern stubs, with the full rules (a base stub wins now).
    for (const auto& [t, src] : pattern_uses)
        if (types.lookup(t).owner == src->stub->name)
            check_stub(*src, t, " (the pattern stub '" + src->stub->name + "')");
    if (!g_diag.items.empty())
        throw TranslateAbort{};

    // ---- the rules of "C" (a bare script class) on fields, parameters, return types and locals
    phases.next(&res.timing.check_ns);
    hotc::check_value_uses(sc.classes, types, map, g_diag);
    if (!sc.is_cpp)
    {
        const std::function<std::string(const std::string&)> qualify = [&bare_map](const std::string& n)
        {
            const auto it = bare_map.find(n);
            return it == bare_map.end() ? n : it->second;
        };
        hotc::check_surface_uses(sc, types, map, g_diag, &qualify);
        // "where T : A" (doc/generics.md): the type argument is A, or A is a base or an interface of it.
        for (const GenericConstraintUse& u : sc.generic_constraints)
        {
            const std::string arg = render(u.arg), base = render(u.base);
            // The type model has no script interfaces (ClassDef::script_ifaces): walk the script bases.
            bool ok = arg == base || types.derives_from(type_name(u.arg), type_name(u.base));
            int depth = 0; // a cycle of bases stops at 64, as in TypeModel
            for (std::string cur = type_name(u.arg); !ok && !cur.empty() && depth < 64; ++depth)
            {
                const auto cd = std::find_if(sc.classes.begin(), sc.classes.end(), [&](const ClassDef& c) { return c.name == cur; });
                if (cd == sc.classes.end())
                    break;
                ok = std::count(cd->script_ifaces.begin(), cd->script_ifaces.end(), type_name(u.base)) != 0;
                cur = cd->base == cur ? std::string() : cd->base;
            }
            if (!ok)
                g_diag.add(u.pos, map, "'" + u.inst + "': '" + hotc::show_generic_names(hotc::display_type(arg), g_generic_display)
                        + "' does not derive from '" + hotc::show_generic_names(hotc::display_type(base), g_generic_display) + "'");
        }
        hotc::check_operator_vars(sc.vars, map, g_diag);
        hotc::check_user_attributes(sc, map, g_diag);
        hotc::check_named_casts_outside_bodies(sc, map, g_diag);
    }
    if (!g_diag.items.empty())
        throw TranslateAbort{};

    // The slot state of the last generation (slots_in). It keeps the entries of the earlier
    // generations, and the lines of the classes that this script does not define (an other
    // script owns them). read_slots_in is also the base of hotc::carry_slots.
    std::set<std::string> mine;
    for (const auto& cd : sc.classes)
    {
        mine.insert(cd.name);
        res.slot_classes.push_back(cd.name);
        res.slot_keys.push_back(cd.key_name());
    }
    SlotsIn slots_read = read_slots_in(in.slots_in, mine, opt.gen);
    std::vector<ManifestEntry> old_manifest = std::move(slots_read.old_manifest);
    // "Cls::fn" to the signature of the last generation
    std::map<std::string, std::string> old_sigs = std::move(slots_read.old_sigs);
    // the signature lines of the new slot file
    std::vector<std::string> sig_lines = std::move(slots_read.sig_lines);
    // The field names of the last generation by class, and the "field Cls::name type" lines of
    // the new slot file (the rename check). A slot file from an old version has no such line.
    std::map<std::string, std::vector<std::string>> old_fields = std::move(slots_read.old_fields);
    std::vector<std::string> field_lines = std::move(slots_read.field_lines);
    // The field lines of this script, and the rename check: a removed field and an added field of
    // a class look like a rename. The value is lost at reload, unless the new field has [alias].
    for (const auto& cd : sc.classes)
    {
        std::vector<const Field*> added;
        std::set<std::string> new_names, aliases;
        for (const auto& f : cd.fields)
        {
            std::string t = f.script_type.empty() ? f.type : f.script_type;
            t.erase(std::remove_if(t.begin(), t.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }),
                t.end());
            field_lines.push_back("field " + cd.key_name() + "::" + f.name + " " + t + "\n");
            new_names.insert(f.name);
            if (!f.alias.empty())
                aliases.insert(f.alias);
        }
        const auto old = old_fields.find(cd.key_name());
        if (old == old_fields.end())
            continue;
        std::vector<std::string> removed;
        for (const auto& n : old->second)
            if (!new_names.count(n) && !aliases.count(n))
                removed.push_back(n);
        for (const auto& f : cd.fields)
            if (f.alias.empty() && std::find(old->second.begin(), old->second.end(), f.name) == old->second.end())
                added.push_back(&f);
        for (size_t i = 0; i < removed.size() && i < added.size(); ++i)
            g_diag.warn(added[i]->pos, map,
                "field '" + removed[i] + "' of class '" + cd.key_name() + "' is removed and field '" + added[i]->name
                    + "' is added. This looks like a rename; the value is lost at reload. Add [alias(\"" + removed[i]
                    + "\")]");
    }
    std::vector<ManifestEntry> new_manifest = old_manifest;

    const bool multi = sc.classes.size() - (has_module ? 1 : 0) > 1;
    Out o;
    bool uses_format = false; // the lowering sets it when a string uses $"{...}"
    // The text has no generation number: the loader gives the generation at run time (GEN).
    o.w("// Generated by hotc from " + opt.input + ". Do not edit.\n");
    // The interface header starts with the include block of this TU (to the "using namespace" lines).
    const size_t iface_include_begin = o.s.size();
    if (opt.aot_optimized)
        o.w("#define HOT_AOT_OPTIMIZED 1\n");
    if (sc.is_cpp)
        o.w("#define __HOTSCRIPT__ 1\n");
    o.w(kStdPrelude);
    // The blank line below is a place for the include of the format library. A line stays a line,
    // so the line numbers do not change.
    const size_t format_include_pos = o.s.size();
    std::vector<std::pair<const CheckedSpec*, size_t>> entry_specs; // the entry traits and their blank lines
    std::vector<std::string> stub_spec_heads; // the probe heads of the written traits of bare stubs
    o.w("\n#include \"hot/runtime.h\"\n\n");
    // GCC takes the .hot file of a "#line" for a header. Then it warns for a "finally" lambda in a coroutine frame.
    if (std::any_of(sc.classes.begin(), sc.classes.end(), [](const ClassDef& c)
            { return std::any_of(c.methods.begin(), c.methods.end(), [](const auto& m) { return m.is_async; })
                    || std::any_of(c.statics.begin(), c.statics.end(), [](const auto& m) { return m.is_async; }); }))
        o.w("#if defined(__GNUC__) && !defined(__clang__)\n#pragma GCC diagnostic ignored \"-Wsubobject-linkage\"\n#endif\n");
    auto reset = [&] { o.w("#line " + std::to_string(o.lines + 2) + " \"" + esc(opt.output) + "\"\n"); };
    // The "#line" of a declaration. "gen" is true for a declaration of an import that holds no user
    // expression: it gets the line of the generated file. A body edit of the import moves the
    // declaration in its file, but the text of the importer stays the same.
    auto line_of = [&](int line, const std::string& file, bool gen)
    {
        return gen ? "#line " + std::to_string(o.lines + 2) + " \"" + esc(opt.output) + "\"\n"
                   : "#line " + std::to_string(line) + " \"" + file + "\"\n";
    };
    // True for a position in an imported script.
    auto imported = [&](uint32_t pos) { return !map.file(pos).empty(); };
    // AOT code: the interface header gets a copy of the text from "begin" to here (a struct, an enum,
    // an interface). An importer has its own copies, so it defines HOT_IFACE_CLASSES_ONLY.
    auto header_piece = [&](size_t begin)
    {
        if (opt.aot)
            o.pieces.push_back({"#ifndef HOT_IFACE_CLASSES_ONLY\n", begin, o.s.size(), "#endif\n"});
    };
    // The "#line" of a declaration without a user expression (see line_of).
    auto shell_line = [&](int line, uint32_t pos) { return line_of(line, esc(file_at(pos)), imported(pos)); };
    // Writes generated code that can run at runtime. A "#line" directive names the script line
    // before each line of the text, so the line table has no row in the generated file. Then the
    // generated file is the current file again. A debugger never stops in generated code.
    // "pinned": the text holds a user expression of an import, so it keeps the line of the import.
    auto mapped = [&](const std::string& text, int line, uint32_t pos, bool pinned = false)
    {
        if (!pinned && imported(pos))
        {
            reset();
            o.w(text);
            reset();
            return;
        }
        const std::string directive = "#line " + std::to_string(line) + " \"" + esc(file_at(pos)) + "\"\n";
        for (size_t b = 0; b < text.size();)
        {
            const size_t nl = text.find('\n', b);
            const size_t e = nl == std::string::npos ? text.size() : nl + 1;
            if (text[b] != '\n')
                o.w(directive);
            o.w(text.substr(b, e - b));
            b = e;
        }
        reset();
    };
    // A ".cpp" script writes its includes in source order, with the other text of the file. An
    // include or a "using" of an import can come after a body, so it gets the generated line.
    for (const auto& im : sc.is_cpp ? std::vector<hotc::ast::Import>() : sc.imports)
    {
        o.w(shell_line(im.line, im.pos));
        o.w("#include " + im.target() + "\n");
    }
    // A ".cpp" script: the first run of includes of the file goes here, before the generated
    // declarations. The text up to the last include is then the same for each edit of a body, so
    // the files backend can make a PCH of it. write_texts skips these chunks.
    size_t cpp_lead_includes = 0;
    if (sc.is_cpp)
    {
        for (const hotc::ast::Script::Chunk& ch : sc.chunks)
        {
            if (ch.kind != hotc::ast::Script::Chunk::Kind::Text || ch.text.rfind("#include", 0) != 0)
                break;
            o.w("#line " + std::to_string(ch.line) + " \"" + esc(file_at(ch.pos)) + "\"\n");
            o.w(ch.text + "\n");
            ++cpp_lead_includes;
        }
        if (cpp_lead_includes)
            reset();
    }
    // "using ns;" is "using namespace ns;" at file scope, after all the includes. The generated
    // classes are at file scope too (a ".cpp" script has its own text), so the names are visible there.
    for (const auto& u : sc.using_ns)
    {
        o.w(shell_line(u.line, u.pos));
        o.w("using namespace " + u.name + ";\n");
    }
    // The built-in value type "Type" of design 15. A script type with the name hides it. The alias
    // comes after the includes: the include prefix stays the PCH text of the files backend.
    if (!sc.is_cpp && std::none_of(sc.classes.begin(), sc.classes.end(), [](const ClassDef& c) { return c.name == "Type"; })
        && std::none_of(sc.enums.begin(), sc.enums.end(), [](const hotc::ast::EnumDef& en) { return en.name == "Type"; }))
    {
        reset();
        o.w("using Type = ::hot::Type;\n");
    }
    if (opt.aot)
        o.pieces.push_back({"// Generated by hotc from " + opt.input
                + ". Do not edit.\n// The interface of the public classes. The importers include it.\n#pragma once\n",
            iface_include_begin, o.s.size(), "\n"});
    // A ".cpp" script has raw bodies. The function writes the text with the script line of the
    // function. The caller writes the closing brace and the "#line" of the generated file.
    auto write_raw = [&](const Method& m)
    {
        if (!m.raw)
            return false;
        // The text starts right after the "{", so its first line is the line of the "{".
        for (const auto& pre : m.raw_pre)
        {
            o.w("#line " + std::to_string(pre.line) + " \"" + esc(file_at(m.pos)) + "\"\n");
            o.w(pre.text);
            o.w("\n");
        }
        o.w("#line " + std::to_string(m.raw_line > 0 ? m.raw_line : m.line) + " \"" + esc(file_at(m.pos)) + "\"\n");
        o.w(m.raw_body);
        o.w("\n");
        return true;
    };
    // The function bodies come after the last block (design 7.10.1). A body can then use every
    // class of the script, also a class that comes later in the emit order. The loop lowers each
    // body in its block, because the lowering changes the block (for example "handle_this").
    // "write" writes the text of the body later. "ns" is the namespace of the class, or empty.
    struct DeferredBody
    {
        std::string ns;
        std::function<void()> write;
        bool keep = false; // the split shell never blanks this body: its return type comes from the body
        bool header = false; // the body of a public struct: the interface header gets a copy
    };
    // The list of the bodies. "keep_next" is for the next push: a function with a deduced return type.
    struct BodyList : std::vector<DeferredBody>
    {
        bool keep_next = false;
        bool header = false; // for each push: the body goes to the interface header too
        void push_back(DeferredBody b)
        {
            b.keep = keep_next;
            b.header = header;
            keep_next = false;
            std::vector<DeferredBody>::push_back(std::move(b));
        }
    };
    BodyList bodies;
    // True when the return type has the word "auto": the body of the function is part of its declaration.
    auto deduced_ret = [](const std::string& r)
    {
        static const std::regex re(R"((^|[^A-Za-z0-9_])auto($|[^A-Za-z0-9_]))");
        return std::regex_search(r, re);
    };
    // The parts of a method that the text of a deferred body reads. The emitter holds the statements.
    auto body_head = [](const Method& m)
    {
        auto h = std::make_shared<Method>();
        h->name = m.name;
        h->params = m.params;
        h->line = m.line;
        h->end_line = m.end_line;
        h->pos = m.pos;
        h->raw = m.raw;
        h->raw_body = m.raw_body;
        h->raw_line = m.raw_line;
        h->raw_pre = m.raw_pre;
        return std::shared_ptr<const Method>(std::move(h));
    };
    // The const inference (const_infer.h). It runs after the checks of a class and before the lowering.
    // "script_fn" finds a script function of the class by name. "params" says if the parameters
    // of the method can get "const" in the body.
    auto infer_const_in = [&](ClassDef& cd, std::function<const Method*(const std::string&)> script_fn,
                              std::function<bool(const Method&)> params, bool self_const = false)
    {
        hotc::ConstContext cc;
        cc.self_const = self_const;
        cc.script_fn = std::move(script_fn);
        cc.params_ok = std::move(params);
        cc.is_handle = [&types](const std::string& t)
        {
            const size_t b = t.find_first_not_of(" \t");
            const size_t e = t.find_last_not_of(" \t");
            if (b == std::string::npos)
                return false;
            return t[b] == '$' || t[e] == '*' || types.is_handle(t);
        };
        hotc::infer_const(cd, cc);
    };
    // The nullability analyzer (nullcheck.h). It runs after the const inference, on ".hot" scripts only.
    auto null_check_in = [&](const ClassDef& cd)
    {
        if (sc.is_cpp)
            return;
        hotc::NullOptions no;
        no.find_class = [&](const std::string& n) -> const ClassDef*
        {
            auto it = class_by_name.find(n);
            return it == class_by_name.end() ? nullptr : it->second;
        };
        no.module_var = [&](const std::string& n) -> const hotc::ast::Field*
        {
            for (const hotc::ast::Field& v : sc.vars)
                if (v.name == n)
                    return &v;
            return nullptr;
        };
        const size_t before = g_diag.items.size();
        hotc::check_nulls(cd, types, map, g_diag, no);
        hotc::check_await_ptrs(cd, map, g_diag);
        if (g_diag.items.size() != before)
            throw TranslateAbort{};
        hotc::lint_class(cd, map, g_diag); // the warnings: dead code, unused locals, shadowing
    };
    // The alive check of the raw pointer locals (alive_flow.h).
    hotc::AliveTypes alive_types;
    alive_types.tracked = [&](const std::string& t) { return !types.checked_ptr_storage(t).empty(); };
    alive_types.plain = [&](const std::string& t)
    { return hotc::is_builtin_type(t) || types.lookup(t).kind == hotc::Kind::Value; };
    // Lowers the statements of a body into an emitter. Returns null for a raw body or an error.
    std::vector<std::string> lambda_tags; // the tag structs of the lambdas (RCtx::lambda_tags)
    auto lower_body = [&](Method& m, RCtx& cx, bool trace) -> std::shared_ptr<hotc::ast::Emitter>
    {
        if (m.raw)
            return nullptr;
        cx.co_keywords = 0;
        cx.lambda_tags = &lambda_tags;
        if (!cx.lambda_base.empty())
            hotc::assign_lambda_keys(m.body, cx.lambda_base, &map, g_diag, &res.lambda_keys);
        if (!sc.is_cpp)
            hotc::mark_alive_reads(m, alive_types);
        hotc::lower_block(m.body, cx, g_diag);
        if (!g_diag.items.empty()) // keep the lowering of the other bodies: report all errors
            return nullptr;
        // A function is a coroutine only when it has a "co_" keyword. An "async void" body can end
        // without one, so it ends with "co_return;".
        if (m.is_async && (m.script_ret.empty() || m.script_ret == "void"))
        {
            if (m.body.stmts.empty() || !std::holds_alternative<hotc::ast::ReturnStmt>(m.body.stmts.back()->v))
                m.body.stmts.push_back(hotc::ast::make_stmt(hotc::ast::RawStmt{"co_return;", 0}));
        }
        // An async body with a value type and no "co_" keyword (it only throws, for example) is
        // not a coroutine: the throw comes out of the call and not out of the task. A co_await
        // that does not suspend makes it a coroutine. The lowering counted the keywords.
        else if (m.is_async && cx.co_keywords == 0)
            m.body.stmts.insert(m.body.stmts.begin(),
                hotc::ast::make_stmt(hotc::ast::RawStmt{"co_await std::suspend_never{};", 0}));
        auto em = std::make_shared<hotc::ast::Emitter>(map, opt.input);
        em->trace_lines = trace;
        hotc::ast::emit_stmts(m.body.stmts, *em, 1);
        em->finish();
        return em;
    };
    // Writes the statements of a deferred body: the raw text or the text of the emitter.
    auto write_stmts = [&](const Method& m, const hotc::ast::Emitter* em)
    {
        if (!write_raw(m) && em)
            o.w_emitted(*em, all_text);
    };
    reset();
    // S26: the native structs with a function pointer field. The runtime reads this as a code holder.
    // "only" limits the marks to the types in the set. A mark comes once. A ".cpp" script writes the
    // marks of a block just before the block (see below): its includes come in source order.
    std::set<std::string> marked_types;
    auto write_marks = [&](const std::set<std::string>* only = nullptr)
    {
        bool marked = false;
        for (const std::string& q : query_texts)
            if (is_code_query(q) && query_answers[q] == "1" && (!only || only->count(q.substr(6)))
                && marked_types.insert(q).second)
            {
                o.w("namespace hot { template <> struct native_holds_code<" + q.substr(6)
                    + "> : std::true_type {}; }\n");
                marked = true;
            }
        if (marked)
            reset();
    };
    if (!sc.is_cpp)
        write_marks();
    if (!sc.is_cpp)
    {
        // One specialization of a type comes once. Another module header in another translation
        // unit has the same definition.
        std::set<std::string> written;
        for (CheckedSpec& c : checked_specs)
        {
            std::string kind;
            if (c.entry >= 0)
            {
                // The real head of the entry. The runtime has the traits of the default head.
                const std::string head = query_answers[kHeadQuery + c.name];
                const auto m = static_cast<size_t>(c.entry);
                if (head.empty() || head == query_answers[kHeadQuery + head_key(std_defaults.entry[m].type.path)])
                    continue;
                kind = head.substr(0, 1);
                for (size_t at; (at = c.text.find('\x02')) != std::string::npos;)
                    c.text.replace(at, 1, head.substr(1));
            }
            else
                kind = query_answers[kDeclQuery + c.name];
            if (kind != "0" && !kind.empty()
                && (!c.kind.empty() ? kind == c.kind : c.handle ? kind == "t" : (c.src || kind != "1"))
                && written.insert(c.text).second)
            {
                // An entry spec gets a blank line now. The end fills it when the unit uses the entry.
                if (c.entry >= 0)
                    entry_specs.push_back({&c, o.s.size()});
                else if (c.src && c.src->stub->bare)
                    stub_spec_heads.push_back(query_answers[kHeadQuery + c.name]);
                o.w(c.entry >= 0 ? "\n" : "namespace hot { " + c.text + " }\n");
            }
        }
        if (!written.empty())
            reset();
    }
    // The generation is runtime data of the load, so equal script text gives equal text at each
    // generation. script_register sets GEN from the registry before it adds a record. No code
    // of the module runs before script_register: the live flag is 0 until the loader sets it.
    o.w("\n// The generation of this module. The register function sets it from the registry.\n");
    o.w("[[maybe_unused]] static uint32_t GEN = 0;\n");
    if (opt.aot_optimized)
    {
        o.w("// Optimized AOT code is always live: there is no override and no reload.\n");
        o.w("[[maybe_unused]] static const uint32_t hot_live = 1;");
    }
    else
    {
        o.w("// The live flag of this module. The loader sets it. The guard of each function reads it.\n");
        o.w("static uint32_t hot_live = 0;");
    }
    // The tag structs of the reloadable lambdas go at the end of this line. The lowering of the
    // bodies makes them later. The insert has no line break, so the line numbers do not move.
    const size_t lambda_tag_at = o.s.size();
    o.w("\n");
    // The forward block of a ".cpp" script. The text of the file can call hot_mod() before the
    // module block: the static_cast of a "void*" to a pointer of an incomplete type is valid.
    if (sc.is_cpp && has_module)
    {
        o.w("struct " + kModuleName + ";\n");
        o.w("// The module state block of this generation. The loader sets the slot.\n");
        o.w("static void* " + kModuleName + "_slot = nullptr;\n");
        o.w("[[maybe_unused]] HOT_HIDDEN static " + kModuleName + "* hot_mod() { return static_cast<" + kModuleName
            + "*>(" + kModuleName + "_slot); }\n");
    }
    // A script can name a script class before its class block: a handle field, a parameter, a
    // static method prototype or a module variable with a pointer to the class. So two classes can
    // use each other through handles. The shell and its alias (the type name of the class for the
    // script, design 7.10.1) are declared here.
    // A class in a namespace gets its names in the nested namespace "hot_gen" of the namespace
    // (see ast::gen_namespace). The names have the file-scope form "game__Player", so a class
    // with the same name in another namespace does not collide. A using directive makes the names
    // visible at file scope. The class name as written ("Player") is an alias in the namespace.
    // A ".hot" script gets the alias only when the script can use the name. So a typo of a class
    // name stays an unknown type, and the compiler does not suggest the class.
    std::string iface_decls; // the declarations of the public classes for the interface header
    {
        const std::set<std::string> used_types = hotc::used_type_names(sc);
        const std::set<std::string> new_set = hotc::new_targets(sc);
        std::set<std::string> directives, iface_directives;
        for (const ClassDef& c : sc.classes)
        {
            if (c.name == kModuleName || c.is_value)
                continue;
            // A cpp_prelude text can use "$N" as a C++ type name: the alias makes it one.
            const bool named = sc.is_cpp || !c.ctors.empty() || new_set.count(c.name) || used_types.count(c.name)
                || script_parent(c) || has_children.count(c.name) || !types.preludes(c.name).empty()
                || std::any_of(c.methods.begin(), c.methods.end(), [](const Method& m) { return m.is_async; });
            const std::string alias = named ? " using " + c.name + " = " + c.name + "_Shell;" : std::string();
            // A public class of this script: the interface header gets the same declarations.
            const bool exported = opt.aot && c.foreign_unit.empty() && !c.is_private;
            if (c.ns.empty())
            {
                const std::string t = "struct " + c.name + "_Shell;"
                    + (named ? "\nusing " + c.name + " = " + c.name + "_Shell;" : "") + "\n";
                o.w(t);
                if (exported)
                    iface_decls += t;
                continue;
            }
            const std::string gen = hotc::ast::gen_namespace(c.ns);
            std::string t = "namespace " + gen + " { struct " + c.name + "_Shell;" + alias + " }\n";
            if (named)
                t += "namespace " + c.ns + " { using " + last_component(c.key_name()) + " = ::" + gen + "::" + c.name
                    + "_Shell; }\n";
            o.w(t);
            if (directives.insert(gen).second)
                o.w("using namespace " + gen + ";\n");
            if (exported)
            {
                iface_decls += t;
                if (iface_directives.insert(gen).second)
                    iface_decls += "using namespace " + gen + ";\n";
            }
        }
        // The module variables in a namespace of a ".cpp" script can use the directive too.
        for (const ClassDef& c : sc.classes)
            if (sc.is_cpp && c.name == kModuleName)
                for (const Field& f : c.fields)
                    if (!f.ns.empty() && directives.insert(hotc::ast::gen_namespace(f.ns)).second)
                    {
                        const std::string gen = hotc::ast::gen_namespace(f.ns);
                        o.w("namespace " + gen + " {}\nusing namespace " + gen + ";\n");
                    }
    }
    if (opt.aot)
        o.pieces.push_back({iface_decls, 0, 0, ""});

    // ---- script enums. The enum is a C++ "enum class" with the underlying type of the script.
    {
        const ClassDef no_class;
        for (hotc::ast::EnumDef& e : sc.enums)
        {
            RCtx ec = hotc::make_class_ctx(no_class);
            ec.aot_optimized = opt.aot_optimized;
            ec.map = &map;
            ec.types = &types;
            ec.allow_this = false;
            ec.format_lib = in.format_lib;
            ec.uses_format = &uses_format;
            const size_t begin = o.s.size();
            o.w("\n#line " + std::to_string(e.line) + " \"" + esc(file_at(e.pos)) + "\"\n");
            o.w("enum class " + e.name + " : " + e.underlying + " {\n");
            for (hotc::ast::Enumerator& m : e.items)
            {
                o.w("#line " + std::to_string(m.line) + " \"" + esc(file_at(e.pos)) + "\"\n");
                o.w("    " + m.name);
                if (m.has_value && m.value)
                {
                    hotc::lower_expr(m.value, ec, g_diag);
                    if (!g_diag.items.empty())
                        throw TranslateAbort{};
                    o.w(" = " + hotc::ast::print(*m.value));
                }
                o.w(",\n");
            }
            o.w("};\n");
            // The name table of the enum: ToString and $"{e}" read it.
            o.w("[[maybe_unused]] static constexpr hot::EnumName hot_enum_names_" + e.name + "[] = {");
            for (const hotc::ast::Enumerator& m : e.items)
                o.w("{static_cast<int64_t>(" + e.name + "::" + m.name + "), \"" + m.name + "\"}, ");
            o.w("{0, nullptr}};\n");
            o.w("[[maybe_unused]] static constexpr std::string_view hot_enum_name(" + e.name + " v)\n{\n    return hot::enum_name(static_cast<int64_t>(v), hot_enum_names_" + e.name + ");\n}\n");
            const std::string enum_call = "hot::enum_string(static_cast<int64_t>(v), hot_enum_names_" + e.name + ", "
                + std::string(e.is_flags ? "true" : "false") + ")";
            if (entries.entry[static_cast<size_t>(hotc::StdTypes::String)].from_user)
            {
                // The runtime gives std::string. Copy it into the String entry type.
                const std::string str = entry_text(hotc::StdTypes::String, {});
                o.w("[[maybe_unused]] static " + str + " hot_enum_str(" + e.name + " v)\n{\n    const auto r = " + enum_call
                    + ";\n    return " + str + "(r.data(), r.size());\n}\n");
            }
            else
                o.w("[[maybe_unused]] static std::string hot_enum_str(" + e.name + " v)\n{\n    return " + enum_call + ";\n}\n");
            if (e.is_flags)
                o.w("HOT_FLAGS_ENUM(" + e.name + ")\n");
            // The formatter needs the format header: the enum sets the flag even if no string prints it.
            uses_format = true;
            if (entries.entry[static_cast<size_t>(hotc::StdTypes::Formatter)].from_user)
                o.w("HOT_ENUM_FORMATTER_AS(" + entry_text(hotc::StdTypes::Formatter, {{"T", e.name}}) + ", "
                    + entry_text(hotc::StdTypes::Formatter, {{"T", "std::string_view"}}) + ", " + e.name + ")\n");
            else
                o.w("HOT_ENUM_FORMATTER(" + std::string(in.format_lib == "fmt" ? "fmt" : "std") + ", " + e.name + ")\n");
            reset();
            if (!e.is_private && !imported(e.pos))
                header_piece(begin);
        }
    }

    // ---- module constants: "const T Name = value;". Each one is a C++ "static const" at file
    // scope, before the classes. The imported constants come first. A reload translates the code
    // again, so a new value is in the next generation.
    {
        const ClassDef no_class;
        std::set<std::string> const_names;
        for (Field& f : sc.consts)
        {
            if (!const_names.insert(f.name).second)
                fail_at(map, f.pos, "constant '" + f.name + "' is declared twice");
            if (!f.init)
                fail_at(map, f.pos, "the constant '" + f.name + "' needs a value");
            RCtx ec = hotc::make_class_ctx(no_class);
            ec.aot_optimized = opt.aot_optimized;
            ec.map = &map;
            ec.types = &types;
            ec.allow_this = false;
            ec.format_lib = in.format_lib;
            ec.uses_format = &uses_format;
            hotc::lower_expr(f.init, ec, g_diag);
            if (!g_diag.items.empty())
                throw TranslateAbort{};
            o.w("\n#line " + std::to_string(f.line) + " \"" + esc(file_at(f.pos)) + "\"\n");
            std::string ct = types.cpp_storage(f.type, hotc::TypeModel::StorageUse::Local);
            // A class constant of a literal type (a number, bool, an enum or a pointer) is
            // "static constexpr". Another type (a string class, a vector) is "static const".
            static const std::set<std::string> literal = {"bool", "char", "float", "double", "int8_t", "uint8_t",
                "int16_t", "uint16_t", "int32_t", "uint32_t", "int64_t", "uint64_t", "int", "unsigned", "long",
                "size_t", "char16_t", "char32_t"};
            bool is_enum = false;
            for (const auto& e : sc.enums)
                is_enum = is_enum || e.name == ct;
            const bool cx = !f.owner.empty() && (literal.count(ct) || is_enum || (!ct.empty() && ct.back() == '*'));
            // "static const char* Name" is a pointer to const text, as the module constant gives it.
            if (cx && (ct == "char*" || ct == "char *"))
                ct = "const char*";
            o.w(std::string("[[maybe_unused]] static ") + (cx ? "constexpr " : "const ") + ct + " " + f.name + " = "
                + hotc::ast::print(*f.init) + ";\n");
            reset();
        }
    }

    // ---- script interfaces (design 41b, B5). The tag "I__iface" types the handle "hot::Iface".
    // Each method has a helper "I__M(handle, args)" that calls hot::call_iface. The declarations
    // come here, so a class can call a helper. The definitions come after the last block, where
    // every type is complete. The rows of a class record use the same types, so the signature
    // text of a row equals the text that the call computes.
    struct IfaceMethodTypes
    {
        std::string name, ret;
        std::vector<std::string> params;
    };
    std::map<std::string, std::vector<IfaceMethodTypes>> iface_types;
    {
        auto helper_head = [](const std::string& iface, const IfaceMethodTypes& t)
        {
            std::string h = "inline " + t.ret + " " + iface + "__" + t.name + "(const hot::Iface<" + iface + "__iface>& h";
            for (size_t i = 0; i < t.params.size(); ++i)
                h += ", " + name_in_type(t.params[i], "a" + std::to_string(i));
            return h + ")";
        };
        for (const hotc::ast::InterfaceDef& d : sc.interfaces)
        {
            std::vector<IfaceMethodTypes>& list = iface_types[d.name];
            for (const Method& im : d.methods)
            {
                IfaceMethodTypes t;
                t.name = im.name;
                for (const Param& p : im.params)
                {
                    const std::string& st = p.script_type.empty() ? p.type : p.script_type;
                    t.params.push_back(param_type_or_fail(types, map, im.pos, st, p.weak, p.value, p.mode == hotc::ast::ParamMode::ByVal));
                }
                std::string r = im.script_ret.empty() ? im.ret : im.script_ret;
                if (hotc::ast::is_ref_return_text(r))
                    r = (im.ret_out ? "const " : "") + ret_type_or_fail(types, map, im.pos, hotc::ast::strip_ref_return_word(r), im.ret_value) + "&";
                else if (!r.empty())
                    r = ret_type_or_fail(types, map, im.pos, r, im.ret_value);
                if (r.empty())
                    r = "void";
                t.ret = im.is_async ? "hot::Task<" + r + ">" : r;
                list.push_back(std::move(t));
            }
        }
        if (!sc.interfaces.empty())
            o.w("\n// ---------------------------------------------------------------- script interfaces\n");
        for (const hotc::ast::InterfaceDef& d : sc.interfaces)
        {
            const size_t begin = o.s.size();
            o.w("struct " + d.name + "__iface;\n");
            for (const IfaceMethodTypes& t : iface_types[d.name])
                o.w(helper_head(d.name, t) + ";\n");
            if (!imported(d.pos))
                header_piece(begin);
        }
        if (!sc.interfaces.empty())
            reset();
    }

    std::vector<std::pair<std::string, bool>> registers; // class name, for the register function
    std::vector<std::string> thunk_regs;
    std::vector<std::string> flag_regs; // the record flags that script_register sets
    std::vector<std::string> gen_regs; // the generation of each record, set first in script_register
    std::set<std::string> new_ready; // the classes with a "new" function that are emitted so far
    // A field initializer can read a module variable of an import. The accessor is declared before
    // the initializer that reads it, and defined in the block of the module variables of the imports.
    std::set<std::string> declared_accessors;
    auto declare_foreign_accessors = [&](const std::string& init_text)
    {
        if (!g_diag.items.empty())
            return;
        for (const ForeignVar& v : foreign_vars)
            if (!declared_accessors.count(v.field.name) && init_text.find("hot_mv_" + v.field.name) != std::string::npos)
            {
                declared_accessors.insert(v.field.name);
                o.w("[[maybe_unused]] HOT_HIDDEN static "
                    + types.cpp_storage(v.field.type, hotc::TypeModel::StorageUse::Field) + "& hot_mv_" + v.field.name
                    + "();\n");
            }
    };

    // ---- structs (design 7.10.1). A value class is a C++ struct with real
    // copy semantics. Its member functions are inline in the generation module, so a reload
    // replaces them with the module. Its field table lets the migration recurse (design 5.3).
    std::set<std::string> script_names;
    for (const ClassDef& cd : sc.classes)
        script_names.insert(cd.name);
    // A function body comes after the last block, so it can build each class with "new". A field
    // initializer is in the block: it uses "new_ready".
    std::set<std::string> body_new = script_names;
    body_new.erase(kModuleName);
    // The lowered static methods ("C::F") and free functions ("F"). Step 4 reads them.
    std::map<std::string, LoweredStatic> lowered_statics;
    auto param_text = [](const std::vector<hotc::ast::Param>& ps)
    {
        std::string r;
        for (const hotc::ast::Param& p : ps)
            r += ", " + name_in_type(p.type, p.name);
        return r;
    };
    // ---- the written types of a function and of its calls, for the alias guard of a parameter (HOT-174).
    // The name and the type of a field. The hidden field of an auto property has the name of the
    // property. "~" marks a weak field.
    auto alias_name = [](const Field& f) { return f.name.rfind("__p_", 0) == 0 ? f.name.substr(4) : f.name; };
    auto alias_type = [](const Field& f)
    { return (f.weak ? "~" : "") + (f.script_type.empty() ? f.type : f.script_type); };
    std::set<std::string> guard_names; // each looked-up name: a change of it makes this module stale
    std::map<std::string, std::set<std::string>> written_memo;
    // The types of each field and module variable by name, for a write through another object.
    std::map<std::string, std::vector<std::string>> members_by_name;
    {
        // A static field "C__x" and a static auto property "C____p_x" have the name "x" too.
        auto add_member = [&](const std::string& name, const std::string& type)
        {
            members_by_name[name].push_back(type);
            size_t at = name.rfind("__p_");
            at = at != std::string::npos ? at + 4 : name.rfind("__") != std::string::npos ? name.rfind("__") + 2 : 0;
            if (at != 0 && at < name.size())
                members_by_name[name.substr(at)].push_back(type);
        };
        for (const ClassDef& cd : sc.classes)
            for (const Field& f : cd.fields)
                add_member(alias_name(f), alias_type(f));
        // The hidden field of an auto property does not exist yet: the desugar pass comes later.
        for (const ClassDef& cd : sc.classes)
            for (const Property& p : cd.props)
                if (p.is_auto())
                    add_member(p.name, p.script_type.empty() ? p.type : p.script_type);
        for (const auto& [unit, vars] : unit_vars)
            for (const auto& [name, type] : vars)
                add_member(name, type);
    }
    // The entries that a call of "name" in the class "owner" reaches. A call that is not virtual
    // reaches only the first class of the chain that has the name.
    auto call_targets = [&](const std::string& owner, const std::string& name)
    {
        std::vector<const FnEntry*> all, own;
        const auto it = fn_table.find(name);
        if (it == fn_table.end())
            return all;
        for (const FnEntry& e : it->second)
            all.push_back(&e);
        std::string cn = owner;
        const ClassDef* d = class_by_name.count(cn) ? class_by_name.at(cn) : nullptr;
        for (int depth = 0; depth < 64; ++depth)
        {
            for (const FnEntry* e : all)
                if (e->owner == cn)
                    own.push_back(e);
            if (!own.empty())
                break;
            d = d ? script_parent(*d) : nullptr;
            if (!d)
                return all;
            cn = d->name;
        }
        if (d)
            for (const std::vector<Method>* ms : {&d->methods, &d->statics})
                for (const Method& m : *ms)
                    if (m.written_name() == name
                        && (m.is_virtual || m.is_override || m.is_abstract || m.overrides_virtual))
                        return all;
        return own;
    };
    // True when "M" of the script class that the field type "t" names is a script method that is not
    // virtual, and the class chain has no native base: the call
    // "f.M()" then writes no field "f". The facts of M give its writes: "calls_any" has M (HOT-178).
    auto script_method = [&](std::string t, const std::string& m)
    {
        if (!t.empty() && t[0] == '~')
            t.erase(0, 1);
        if (!t.empty() && t[0] == '$')
            t.erase(0, 1);
        if (!t.empty() && t.back() == '?')
            t.pop_back();
        const auto it = class_by_name.find(t);
        if (it == class_by_name.end() || it->second->is_value)
            return false;
        // A native base can have an overload of M or a native virtual M (HOT-171 review).
        bool found = false;
        for (const ClassDef* d = it->second; d; d = script_parent(*d))
        {
            for (const Method& mm : d->methods)
                if (mm.written_name() == m)
                {
                    // An override in a script that the caller does not import is not in the facts.
                    if (mm.is_virtual || mm.is_override || mm.is_abstract || mm.overrides_virtual)
                        return false;
                    found = true;
                }
            if (!script_parent(*d) && !d->base.empty())
                return false;
        }
        return found;
    };
    // The written types of the calls of "seeds". The entry "cut" does not follow its call of
    // "cut_name" once: the caller copies nothing that this call writes (HOT-178).
    auto closure = [&](const std::vector<const FnEntry*>& seeds, const FnEntry* cut, const std::string& cut_name,
                       std::set<std::string>& out)
    {
        std::vector<std::pair<const FnEntry*, bool>> work;
        std::set<std::pair<const FnEntry*, bool>> seen;
        auto add = [&](const std::vector<const FnEntry*>& entries)
        {
            for (const FnEntry* e : entries)
                if (seen.insert({e, false}).second)
                    work.emplace_back(e, false);
        };
        for (const FnEntry* e : seeds)
            if (seen.insert({e, e == cut}).second)
                work.emplace_back(e, e == cut);
        // The field types of the receivers "f" of "f.M()" with a script M. They count as writes when the
        // calls can write a field that the facts do not see: a native call with a field argument and a
        // call of a stored callable field (HOT-171 G2).
        std::set<std::string> receivers;
        bool unsure = false;
        while (!work.empty())
        {
            const FnEntry& e = *work.back().first;
            const bool cut_here = work.back().second;
            work.pop_back();
            // A write of the own name "x". True when it is a field or a variable that the class or
            // the unit of the function has: then there is no setter "set_x" to follow.
            auto write_own = [&](const std::string& x, const FnEntry& e, std::set<std::string>& into)
            {
                guard_names.insert(x);
                bool found = false;
                auto take = [&](const std::string& unit, const std::string& var)
                {
                    const auto u = unit_vars.find(unit);
                    if (u == unit_vars.end())
                        return;
                    if (const auto v = u->second.find(var); v != u->second.end())
                    {
                        into.insert(v->second);
                        found = true;
                    }
                };
                const ClassDef* d = class_by_name.count(e.owner) ? class_by_name.at(e.owner) : nullptr;
                for (int depth = 0; d && depth < 64; d = script_parent(*d), ++depth)
                {
                    for (const Field& f : d->fields)
                        if (alias_name(f) == x)
                        {
                            into.insert(alias_type(f));
                            found = true;
                        }
                    // The hidden field of an auto property does not exist yet: the desugar pass comes later.
                    for (const auto* props : {&d->props, &d->sprops})
                        for (const Property& pr : *props)
                            if (pr.name == x && pr.is_auto())
                            {
                                into.insert(pr.script_type.empty() ? pr.type : pr.script_type);
                                found = true;
                            }
                    for (const auto& u : unit_vars)
                    {
                        take(u.first, d->name + "__" + x);
                        take(u.first, d->name + "____p_" + x);
                    }
                }
                if (!found)
                    take(e.unit, x);
                if (found)
                    return true;
                for (const auto& u : unit_vars)
                    take(u.first, x);
                return false;
            };
            auto write_member = [&](const std::string& g)
            {
                                guard_names.insert(g);
                if (const auto it = members_by_name.find(g); it != members_by_name.end())
                    out.insert(it->second.begin(), it->second.end());
            };
            std::set<std::string> fields;
            for (const std::string& x : e.facts.own)
                if (write_own(x, e, out))
                    fields.insert("set_" + x);
            for (const auto& [x, m] : e.facts.own_calls)
            {
                std::set<std::string> ts;
                write_own(x, e, ts);
                for (const std::string& t : ts)
                    (script_method(t, m) ? receivers : out).insert(t);
            }
            for (const std::string& g : e.facts.foreign)
                write_member(g);
            // The interface has a setter under the name of the property.
            auto look_up = [&](const std::string& n)
            {
                guard_names.insert(n);
                if (n.rfind("set_", 0) == 0)
                    guard_names.insert(n.substr(4));
            };
            for (const std::string& n : e.facts.calls_own)
            {
                look_up(n);
                if (cut_here && n == cut_name)
                    continue; // a call of the entry from its calls follows n: "seen" has the pair (e, false)
                if (!fields.count(n))
                    add(call_targets(e.owner, n));
                // "cb()" of a field: a stored callable.
                if (std::set<std::string> ts; !unsure && (write_own(n, e, ts) || !ts.empty()))
                    unsure = true;
            }
            for (const std::string& n : e.facts.calls_any)
            {
                look_up(n);
                add(call_targets("*", n));
            }
            // The result of a "ref" function is written: the fields that it returns are written (HOT-179).
            for (const std::string& n : e.facts.ref_calls)
            {
                guard_names.insert(n);
                for (const std::string& owner_name : {e.owner, std::string("*")})
                    for (const FnEntry* t : call_targets(owner_name, n))
                    {
                        for (const std::string& x : t->facts.ref_ret)
                            write_own(x, *t, out);
                        for (const std::string& g : t->facts.ref_ret_members)
                            write_member(g);
                    }
            }
            for (const auto& [callee, i, root, member] : e.facts.ref_args)
            {
                const auto it = fn_table.find(callee);
                guard_names.insert(callee);
                if (it == fn_table.end())
                {
                    unsure = true; // a native callee can take the argument by "T&"
                    continue;
                }
                if (std::none_of(it->second.begin(), it->second.end(),
                        [i = i](const FnEntry& t) { return t.facts.refs.count(i) != 0; }))
                    continue;
                if (!root.empty())
                    write_own(root, e, out);
                if (!member.empty())
                    write_member(member);
            }
        }
        if (unsure)
            out.insert(receivers.begin(), receivers.end());
    };
    auto writes_of = [&](const std::string& owner, const std::string& name) -> const std::set<std::string>&
    {
        const auto [slot, fresh] = written_memo.try_emplace(owner + "::" + name);
        if (fresh)
        {
            guard_names.insert(name);
            closure(call_targets(owner, name), nullptr, {}, slot->second);
        }
        return slot->second;
    };
    // The written types of "owner::name" without its one call of "callee". Only a function that no
    // override replaces has one body (HOT-178).
    auto writes_without = [&](const std::string& owner, const std::string& name, const std::string& callee)
        -> std::optional<std::set<std::string>>
    {
        guard_names.insert(name);
        guard_names.insert(callee);
        const std::vector<const FnEntry*> own = call_targets(owner, name);
        if (own.size() != 1 || own[0]->owner != owner)
            return std::nullopt;
        std::set<std::string> out;
        closure(own, own[0], callee, out);
        return out;
    };

    // The parts of the parameter analysis that do not depend on the class.
    hotc::ParamContext lib_ctx;
    lib_ctx.class_fields = [&sc, &script_parent, &alias_type, &guard_names](const std::string& type)
    {
        std::vector<std::string> r;
        // "$C" is a handle: a write of the field can release the object.
        const std::string name = !type.empty() && type[0] == '$' ? type.substr(1) : type;
        guard_names.insert(name + "#fields"); // a change of the field set of the class makes the importer stale
        auto has = [&name](const std::vector<std::string>& v) { return std::find(v.begin(), v.end(), name) != v.end(); };
        for (const ClassDef& oc : sc.classes)
        {
            // The handle can hold C, a class of the parent chain of C, or a class that implements C (HOT-174).
            bool hit = false;
            int depth = 0;
            for (const ClassDef* d = &oc; d && !hit && depth < 64; d = script_parent(*d), ++depth)
                hit = d->name == name || has(d->interfaces) || has(d->script_ifaces);
            if (!hit)
                continue;
            depth = 0;
            for (const ClassDef* d = &oc; d && depth < 64; d = script_parent(*d), ++depth)
            {
                guard_names.insert(d->name + "#fields");
                for (const Field& f : d->fields)
                    r.push_back(alias_type(f));
            }
        }
        return r;
    };
    lib_ctx.value_copy = [&types](const std::string& type)
    { return types.body_param(type, true, false, false) != types.param(type); };
    lib_ctx.const_method = [&facts](const std::string& type, const std::string& method)
    {
        auto it = facts.find(type);
        if (it == facts.end())
            return false;
        auto m = it->second.members.find("const:" + method);
        return m != it->second.members.end() && m->second;
    };
    lib_ctx.call_target = [&native_q](const hotc::ast::CallExpr& c) -> const hotc::CallTarget*
    {
        auto it = native_q.calls.find(&c);
        return it == native_q.calls.end() ? nullptr : &it->second;
    };
    // The native function takes the argument: the worst form of its overloads (S25).
    lib_ctx.native_arg = [&query_answers](const std::string& key, size_t arg, size_t argc) -> char
    {
        auto it = query_answers.find(kFnQuery + key);
        if (it == query_answers.end() || it->second.empty())
            return 's';
        const std::string rank = "csm";
        int worst = -1;
        std::stringstream ss(it->second);
        for (std::string kinds; std::getline(ss, kinds, ';');)
        {
            const bool pack = !kinds.empty() && kinds.back() == '+';
            if (pack)
                kinds.pop_back();
            if (argc > kinds.size() && !pack)
                continue; // too many arguments: not this overload
            const char k = arg < kinds.size() ? kinds[arg] : 's';
            worst = std::max(worst, static_cast<int>(rank.find(k)));
        }
        return worst < 0 ? 's' : rank[worst];
    };

    // The static methods of a class and the free functions (the class "HotFns"): the storage types
    // and the lowering of the bodies. The body has no "this". The lowering runs one time. The
    // result is in "lowered_statics" (see "LoweredStatic"). The key is "C::F" or "F".
    auto lower_statics = [&](ClassDef& host, const RCtx& host_cx, bool is_free)
    {
        // A plain parameter that a write of the function can alias gets a copy in "body_type" (HOT-174).
        // All functions first: the analysis follows a parameter into a sibling, before its lowering.
        hotc::ParamContext ctx = lib_ctx;
        ctx.script_fn = [&host](const std::string& n) -> const Method*
        {
            for (const Method& m : host.statics)
                if (m.name == n)
                    return &m;
            return nullptr;
        };
        const std::string owner = is_free ? std::string() : host.name;
        ctx.writes = [&writes_of, owner](const Method& m) { return &writes_of(owner, m.written_name()); };
        ctx.writes_without = [&writes_without, owner](const Method& m, const std::string& callee)
        { return writes_without(owner, m.written_name(), callee); };
        for (Method& m : host.statics)
        {
            // A function of an import gets its copy in its own unit. A "ref" return must not point to a copy.
            if (sc.is_cpp || m.raw || !m.foreign_unit.empty() || m.ret_ref || hotc::ast::is_ref_return_text(m.ret))
                continue;
            for (Param& p : m.params)
            {
                if (p.weak || p.value || p.mode != hotc::ast::ParamMode::Plain || hotc::ast::is_ref_type(p.type))
                    continue;
                const hotc::ParamUse use = hotc::analyze_param_use(m, p.name, ctx);
                // "stored" is not a reason for a copy here: the reference already lives for the call.
                const std::string body =
                    types.body_param(p.type, use.mutated || use.aliased, use.rebound || use.aliased, false);
                if (body != param_type_or_fail(types, map, m.pos, p.type, false, false, false))
                    p.body_type = body;
            }
        }
        for (Method& m : host.statics)
        {
            for (Param& p : m.params)
                p.type = param_type_or_fail(types, map, m.pos, p.type, p.weak, p.value, p.mode == hotc::ast::ParamMode::ByVal);
            if (m.ret_ref || hotc::ast::is_ref_return_text(m.ret))
            {
                m.ret = (m.ret_out ? "const " : "") + ret_type_or_fail(types, map, m.pos, hotc::ast::strip_ref_return_word(m.ret), m.ret_value) + "&";
                m.ret_ref = true;
            }
            else if (!m.ret.empty())
                m.ret = ret_type_or_fail(types, map, m.pos, m.ret, m.ret_value);
            LoweredStatic ls;
            ls.owner = is_free ? std::string() : host.name;
            ls.symbol = hotc::static_fn_symbol(ls.owner, m.name);
            ls.where = (is_free ? std::string() : host.name + ".") + m.name;
            ls.ret = m.ret.empty() ? std::string("void") : m.ret;
            ls.method = &m;
            if (m.foreign_unit.empty()) // a function of an import has no body here: no context to build
            {
                RCtx cx = host_cx;
                cx.where = ls.where;
                cx.lambda_base = opt.unit + ":" + (is_free ? std::string() : host.name + "::") + m.name;
                cx.ret_type = m.script_ret;
                cx.ret_value = m.ret_value;
                cx.new_classes = body_new;
                cx.allow_this = false;
                cx.in_static = true;
                cx.in_free_fn = is_free;
                cx.static_name = m.name;
                cx.in_module_init = false;
                hotc::add_params(cx, m.params);
                ls.body = lower_body(m, cx, true);
            }
            if (g_diag.items.empty())
            {
                for (const Param& p : m.params)
                {
                    const std::string d = name_in_type(p.type, p.name);
                    ls.params += (ls.params.empty() ? "" : ", ") + d;
                    ls.params_def += (ls.params_def.empty() ? "" : ", ") + d + default_arg(p, m.params, host_cx);
                }
            }
            lowered_statics[ls.owner.empty() ? m.name : ls.owner + "::" + m.name] = std::move(ls);
        }
    };
    // The reload type key of a field type. An enum is its underlying integer type (design 5.3).
    auto key_type = [&](const std::string& t) { return enum_types.count(t) ? "std::underlying_type_t<" + t + ">" : t; };
    // The structs that a type names inside a native template, for example
    // "Stats" in "std::vector<Stats>" (design 5.3). A name after "::" or "." is native.
    auto values_in = [&](const std::string& t)
    {
        std::vector<std::string> out;
        for (size_t i = 0; i < t.size();)
        {
            if (!(std::isalpha(static_cast<unsigned char>(t[i])) || t[i] == '_'))
            {
                ++i;
                continue;
            }
            size_t j = i;
            while (j < t.size() && (std::isalnum(static_cast<unsigned char>(t[j])) || t[j] == '_'))
                ++j;
            const std::string tok = t.substr(i, j - i);
            const bool qualified = (i >= 1 && t[i - 1] == '.') || (i >= 2 && t.compare(i - 2, 2, "::") == 0);
            if (!qualified && tok != t && types.is_script_value(tok))
                out.push_back(tok);
            i = j;
        }
        return out;
    };
    // The layout text of a struct: the name and the type of each field, in order, and
    // the layout text of each nested struct.
    // A struct on the current path is not opened again. A recursive struct then gives a text of linear size.
    std::set<std::string> layout_open;
    std::function<std::string(const std::string&, int)> value_layout = [&](const std::string& name, int depth)
    {
        if (!layout_open.insert(name).second)
            return name + "{}";
        std::string text = name + "{";
        for (const ClassDef& c : sc.classes)
        {
            if (c.name != name || depth > 32)
                continue;
            for (const Field& f : c.fields)
            {
                text += f.name + ":" + f.type + ";";
                if (types.is_script_value(f.type))
                    text += value_layout(f.type, depth + 1);
                for (const std::string& v : values_in(f.type))
                    text += value_layout(v, depth + 1);
            }
        }
        layout_open.erase(name);
        return text + "}";
    };
    // The type key of a field. A native container of a struct adds the hash of the
    // layout of the class (design 5.3). The key then changes when the layout changes, and the
    // migration resets the container. Other types keep the plain typeid name.
    auto field_key = [&](const std::string& t)
    {
        // The module block of a ".cpp" script can come before the class of a pointer field.
        // "typeid(C*)" of an incomplete class C makes clang emit an RTTI record of C without
        // its bases, and a later dynamic_cast of a C object fails. The function template
        // hot::type_key runs the typeid at the end of the file, where C is complete. Both forms
        // use hot::typekey_t, as the runtime does, so the keys of cl and clang are the same.
        const std::string plain = sc.is_cpp ? "hot::type_key<" + key_type(t) + ">()"
                                            : "typeid(hot::typekey_t<" + key_type(t) + ">).name()";
        const std::vector<std::string> vals = values_in(t);
        if (vals.empty())
            return plain;
        std::string text;
        for (const std::string& v : vals)
            text += value_layout(v, 0);
        const uint64_t h = hash_text(text);
        char hex[17];
        std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
        return "hot::layout_keyed(" + plain + ", \"" + hex + "\")";
    };
    auto emit_value = [&](ClassDef& cd)
    {
        const std::string cn = cd.name, P = cn + "__";
        // A name that starts with "__" is for the generated code (a property field, the owner pointer).
        for (const Field& f : cd.fields)
            if (f.name.compare(0, 2, "__") == 0)
                fail_at(map, f.pos, "field name '" + f.name + "' is reserved");
        desugar_props(cd, map);
        if (!sc.is_cpp)
            hotc::resolve_value_uses(cd, types); // the accessors of a property are new functions
        {
            const size_t before = g_diag.items.size();
            hotc::check_ctors(cd, map, g_diag);
            if (!sc.is_cpp) // the C++ compiler checks the operators of a .cpp class
                hotc::check_operators(cd, map, g_diag);
            if (g_diag.items.size() != before)
                throw TranslateAbort{};
        }
        auto reserved = [&](uint32_t pos, const std::vector<hotc::ast::Param>& ps)
        {
            for (const Param& p : ps)
                if (p.name.compare(0, 2, "__") == 0)
                    fail_at(map, pos, "parameter name '" + p.name + "' is reserved");
        };
        std::set<std::string> field_names, fn_names;
        for (const Field& f : cd.fields)
            if (!field_names.insert(f.name).second)
                fail_at(map, f.pos, "field '" + f.name + "' is declared twice");
        // A struct method is a C++ member of the struct: C++ selects an overload by the argument
        // types (gap G17). Two overloads with the same parameter types are an error.
        for (Method& m : cd.methods)
        {
            reserved(m.pos, m.params);
            if (!fn_names.insert(m.op.empty() ? overload_key(m.name, method_sig(m)) : m.name).second)
                fail_at(map, m.pos,
                    m.op.empty() ? "function '" + m.name + "' is declared twice with the same parameter types"
                                 : "operator '" + m.op + "' is declared twice (overloads are not supported)");
            if (field_names.count(m.name))
                fail_at(map, m.pos, "'" + m.name + "' is a field and a function");
        }
        for (const hotc::ast::Ctor& c : cd.ctors)
            reserved(c.pos, c.params);
        {
            const size_t before = g_diag.items.size();
            {
                const auto t_cc = std::chrono::steady_clock::now();
                hotc::check_class(cd, types, map, g_diag, in.strict_borrowed, sc.is_cpp,
                    hotc::cxx_std_below_20(opt.std_version), &sc.classes, &method_facts, &module_facts);
                res.timing.check_class_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t_cc).count();
            }
            if (g_diag.items.size() != before)
                throw TranslateAbort{};
        }
        infer_const_in(
            cd,
            [&cd](const std::string& n) -> const Method*
            {
                for (const Method& m : cd.methods)
                    if (m.name == n)
                        return &m;
                return nullptr;
            },
            [](const Method&) { return false; }, // a struct method has no body form of the parameters
            true); // a plain method that never changes the object is a const member
        null_check_in(cd);
        for (Field& f : cd.fields)
        {
            f.type = field_type_or_fail(types, map, f);
            drop_weak_null_init(f);
        }
        for (Method& m : cd.methods)
        {
            for (Param& p : m.params)
            {
                p.type = param_type_or_fail(types, map, m.pos, p.type, p.weak, p.value, p.mode == hotc::ast::ParamMode::ByVal);
                own_struct_in_to_ref(p, cd.name, types);
            }
            // A method can return "ref T" or "out T": the C++ return type is "T&" or "const T&".
            if (m.ret_ref || hotc::ast::is_ref_return_text(m.ret))
            {
                m.ret = (m.ret_out ? "const " : "") + ret_type_or_fail(types, map, m.pos, hotc::ast::strip_ref_return_word(m.ret), m.ret_value) + "&";
                m.ret_ref = true;
            }
            else if (!m.ret.empty())
                m.ret = ret_type_or_fail(types, map, m.pos, m.ret, m.ret_value);
        }
        for (hotc::ast::Ctor& c : cd.ctors)
            for (Param& p : c.params)
            {
                p.type = param_type_or_fail(types, map, c.pos, p.type, p.weak, p.value, p.mode == hotc::ast::ParamMode::ByVal);
                own_struct_in_to_ref(p, cd.name, types);
            }
        // The convert hooks of the module variables: the same rules as a convert hook of a field.
        const bool is_module = cn == kModuleName;
        std::map<std::string, Method*> hooks; // by variable name
        if (is_module)
            for (Method& m : mod_hooks)
            {
                if (m.is_override || m.is_virtual || m.is_new)
                    fail_at(map, m.pos, "'" + m.name + "' is a convert hook. It takes no modifier");
                if (m.params.size() != 1 || hotc::ast::is_ref_type(m.params[0].type))
                    fail_at(map, m.pos, "'" + m.name + "' is a convert hook. It takes one parameter: the old value");
                if (m.ret.empty() || m.ret == "void")
                    fail_at(map, m.pos, "'" + m.name + "' is a convert hook. It must return the new variable type");
                if (!hooks.emplace(m.name.substr(8), &m).second)
                    fail_at(map, m.pos, "the convert hook '" + m.name + "' is declared twice");
                m.params[0].type =
                    cpp_type_or_fail(types, map, m.pos, m.params[0].type, hotc::TypeModel::StorageUse::Return);
                m.ret = cpp_type_or_fail(types, map, m.pos, m.ret, hotc::TypeModel::StorageUse::Return);
                for (const Field& f : cd.fields)
                    if (f.name == m.name.substr(8) && f.type != m.ret)
                        fail_at(map, m.pos,
                            "'" + m.name + "' must return the type of the module variable: '"
                                + hotc::script_type_text(f.type) + "'");
            }

        new_ready.insert(cn);
        RCtx base_cx = hotc::make_class_ctx(cd);
        base_cx.aot_optimized = opt.aot_optimized;
        base_cx.map = &map;
        base_cx.types = &types;
        wire_native_hooks(base_cx);
        base_cx.script_classes = script_names;
        for (const auto& d : sc.interfaces)
        {
            base_cx.script_interfaces.insert(d.name);
            base_cx.iface_defs[d.name] = &d;
        }
        for (const auto& en : sc.enums)
            base_cx.script_enums[en.name] = en.underlying.empty() ? std::string("int32_t") : en.underlying;
        for (const auto& sc_cls : sc.classes)
            base_cx.classes[sc_cls.name] = &sc_cls;
        base_cx.new_classes = new_ready;
        base_cx.format_lib = in.format_lib;
        base_cx.uses_format = &uses_format;
        base_cx.module_vars = module_vars;
        base_cx.foreign_vars = foreign_var_units;
        base_cx.in_module_init = cn == kModuleName;
        base_cx.free_fns = &fn_cls.statics;
        lower_statics(cd, base_cx, false);

        o.w("\n// ---------------------------------------------------------------- struct " + cn + "\n");
        // The field initializers: the text is the same in the constructor and in the field table.
        std::vector<std::string> inits;
        std::set<std::string> earlier; // the module variables before this one
        for (Field& f : cd.fields)
        {
            RCtx fc = base_cx;
            fc.allow_this = false;
            fc.typed_init = !f.type.empty();
            fc.in_field_init = true;
            fc.module_earlier = earlier;
            std::string init;
            if (f.raw)
                init = f.raw_init; // a ".cpp" script: the text is already C++
            else if (f.value)
            {
                hotc::lower_value_init(f.init, f.script_type, fc, g_diag);
                if (!g_diag.items.empty())
                    throw TranslateAbort{};
                init = f.init ? hotc::ast::print(*f.init) : std::string();
            }
            else if (f.has_init && f.init)
            {
                if (f.weak)
                    hotc::check_weak_new(f.init, fc, g_diag);
                hotc::lower_expr(f.init, fc, g_diag, f.script_type);
                if (!g_diag.items.empty())
                    throw TranslateAbort{};
                init = f.init ? hotc::ast::print(*f.init) : std::string();
            }
            // "var" on a field: the type is the type of the initializer, as "auto" deduces it.
            if (f.type == "var" && !init.empty())
                f.type = "std::remove_cv_t<std::remove_reference_t<decltype(" + init + ")>>";
            inits.push_back(init);
            earlier.insert(f.name);
        }
        auto arg_names = [&types](const std::vector<hotc::ast::Param>& ps)
        {
            std::string r;
            for (size_t i = 0; i < ps.size(); ++i)
                r += (i ? ", " : "") + arg_expr(types, ps[i].type, ps[i].name);
            return r;
        };
        auto fn_ret = [](const Method& m) { return m.ret.empty() ? std::string("void") : m.ret; };
        // The parameters with their default values, for the declarations that the script calls.
        auto param_text_def = [&](const std::vector<hotc::ast::Param>& ps)
        {
            std::string r;
            for (const hotc::ast::Param& p : ps)
                r += ", " + name_in_type(p.type, p.name) + default_arg(p, ps, base_cx);
            return r;
        };
        if (!(is_module && sc.is_cpp)) // a ".cpp" script has these lines in the forward block
            o.w("struct " + cn + ";\n");
        if (is_module && !sc.is_cpp)
        {
            // The module state block. The loader sets the slot of each generation (design 4.7).
            // An initializer and a function of the module read the block through hot_mod().
            o.w("// The module state block of this generation. The loader sets the slot.\n");
            o.w("static void* " + cn + "_slot = nullptr;\n");
            o.w("[[maybe_unused]] HOT_HIDDEN static " + cn + "* hot_mod() { return static_cast<" + cn + "*>(" + cn
                + "_slot); }\n");
        }
        for (const Method& m : cd.methods)
            o.w("static " + fn_ret(m) + " " + P + m.name + "(" + cn + "* __self" + param_text_def(m.params) + ");\n");
        for (const hotc::ast::Ctor& c : cd.ctors)
            o.w("static void " + P + "ctor(" + cn + "* __self" + param_text(c.params) + ");\n");
        // A constructor without parameters next to other overloads: the field initializers go to a
        // tag constructor. So an overload with parameters does not run the body of the other one.
        hotc::ast::Ctor* zero = nullptr;
        for (hotc::ast::Ctor& c : cd.ctors)
            if (c.params.empty())
                zero = &c;
        // An exception struct has a base class: each constructor has a full init list, with the
        // constructor of the base first. So it has no tag constructor and no delegation.
        const bool exc = !sc.is_cpp && !is_module && types.is_exception_struct(cn);
        const bool tag_init = !exc && zero && cd.ctors.size() > 1;
        // The module block is at file scope. The type of a variable in a namespace gets an alias in
        // the namespace, so the names of the type resolve as in the script.
        for (Field& f : cd.fields)
            if (!f.ns.empty())
            {
                const std::string gen = hotc::ast::gen_namespace(f.ns), alias = f.name + "_t";
                o.w("namespace " + gen + " { using " + alias + " = " + f.type + "; }\n");
                f.type = "::" + gen + "::" + alias;
            }
        o.w("struct " + cn + (exc ? " : " + (hotc::is_exception_base(cd.base) ? std::string("hot::ScriptError") : cd.base) : "")
            + " {\n");
        if (!is_module && !sc.is_cpp)
            o.w(prelude_block(types.preludes(cn), cn, std::string(), cn));
        for (const Field& f : cd.fields)
            o.w("    " + (sc.is_cpp ? field_declarator(f.type, f.name) : f.type + " " + f.name)
                + ";\n");
        if (is_module)
        {
            // The loader builds the module block with the init functions of the field table, in
            // declaration order. An initializer can read an earlier variable through hot_mod().
            o.w("};\n\n");
        }
        else
        {
            // The constructors and the forwarders of the struct map to the script lines. A debugger
            // never stops in the generated file.
            auto at_line = [&](int line, uint32_t pos)
            { return "#line " + std::to_string(line) + " \"" + esc(file_at(pos)) + "\"\n"; };
            // The init list of a constructor of an exception struct: the base, then each field.
            auto exc_ctor = [&](hotc::ast::Ctor* c, const std::string& params)
            {
                const int line = c ? c->line : cd.line;
                const uint32_t pos = c ? c->pos : cd.pos;
                std::string base_text;
                if (c && c->has_base_call)
                {
                    RCtx fc = base_cx;
                    fc.allow_this = false;
                    fc.where = cd.key_name() + "::" + last_component(cd.key_name());
                    hotc::add_params(fc, c->params);
                    std::vector<std::string> parts;
                    for (ExprP& a : c->base_args)
                    {
                        hotc::lower_base_arg(a, fc, g_diag);
                        if (!g_diag.items.empty())
                            throw TranslateAbort{};
                        parts.push_back(hotc::ast::print(*a));
                    }
                    base_text = str_join(parts, ", ");
                }
                else if (hotc::is_exception_base(cd.base))
                {
                    base_text = "\"" + esc(cn) + "\""; // the message is the name of the type
                }
                const std::string base_name = hotc::is_exception_base(cd.base) ? "hot::ScriptError" : cd.base;
                o.w(at_line(line, pos) + "    " + cn + "(" + params + ")\n        : " + base_name + "(" + base_text + ")");
                for (size_t i = 0; i < cd.fields.size(); ++i)
                {
                    o.w("\n" + at_line(cd.fields[i].line, cd.fields[i].pos));
                    o.w("        , " + cd.fields[i].name
                        + (cd.fields[i].raw_brace_init ? inits[i] : "(" + inits[i] + ")"));
                }
                o.w("\n" + at_line(line, pos));
                if (!c)
                    o.w(" {}\n");
                else
                    o.w(" { " + P + "ctor(this" + (c->params.empty() ? "" : ", " + arg_names(c->params)) + "); }\n");
            };
            if (exc)
            {
                exc_ctor(zero, "");
                for (hotc::ast::Ctor& c : cd.ctors)
                    if (!c.params.empty())
                        exc_ctor(&c, param_text_def(c.params).substr(2));
            }
            else
            {
                o.w(at_line(cd.line, cd.pos));
                o.w("    " + cn + (tag_init ? "(hot::Construct)" : "()"));
                for (size_t i = 0; i < cd.fields.size(); ++i)
                {
                    o.w("\n" + at_line(cd.fields[i].line, cd.fields[i].pos));
                    o.w(std::string(i ? "        , " : "        : ") + cd.fields[i].name
                        + (cd.fields[i].raw_brace_init ? inits[i] : "(" + inits[i] + ")"));
                }
                o.w("\n" + at_line(cd.line, cd.pos));
                if (zero && !tag_init)
                    o.w(" { " + P + "ctor(this); }\n");
                else
                    o.w(" {}\n");
                const std::string init_call = cn + (tag_init ? "(hot::Construct{})" : "()");
                if (tag_init)
                    o.w(at_line(cd.line, cd.pos) + "    " + cn + "() : " + init_call + " { " + P + "ctor(this); }\n");
                for (const hotc::ast::Ctor& c : cd.ctors)
                    if (!c.params.empty())
                        o.w(at_line(c.line, c.pos) + "    " + cn + "(" + param_text_def(c.params).substr(2)
                            + ") : " + init_call + " { " + P + "ctor(this, " + arg_names(c.params) + "); }\n");
            }
            // A member of an operator calls the free function with the identifier of the operator.
            // A plain method is const when it never changes the object ("self_const").
            // The free function takes a non-const self: a body can call the other functions of the
            // struct. So a const member passes "const_cast<S*>(this)". The checker does not report
            // a field write in the body of a const operator.
            auto forward = [&](const Method& m, const std::string& ret, bool is_const)
            {
                std::string ps = param_text_def(m.params);
                if (!ps.empty())
                    ps = ps.substr(2);
                o.w(at_line(m.line, m.pos) + "    " + ret + " " + hotc::cxx_member_name(m) + "(" + ps + ")"
                    + (is_const ? " const" : "") + " { " + (ret == "void" ? "" : "return ") + P + m.name
                    + "(" + (is_const ? "const_cast<" + cn + "*>(this)" : std::string("this"))
                    + (m.params.empty() ? "" : ", " + arg_names(m.params)) + "); }\n");
            };
            for (const Method& m : cd.methods)
            {
                if (m.op.empty())
                {
                    forward(m, fn_ret(m), m.self_const);
                    continue;
                }
                const bool ref_ret = hotc::ast::is_ref_type(fn_ret(m));
                if (ref_ret && m.name == "op_index")
                {
                    forward(m, fn_ret(m), false);
                    forward(m, "const " + fn_ret(m), true); // the const member returns "const T&"
                }
                else
                    forward(m, fn_ret(m), hotc::is_compare_op_ident(m.name) || !ref_ret);
            }
            // The members that the translator generates after the written ones. A field type can have
            // no "==" (a weak pointer). So the generated "==" and "!=" are member templates with a
            // default argument: "static_cast<const S_&>(o)" depends on the template parameter, so
            // C++ checks the body only when the code compares the struct.
            if (!sc.is_cpp)
            {
                bool has_eq = false;
                for (const Method& m : cd.methods)
                    has_eq = has_eq || m.name == "op_eq";
                const std::string tpl = "    template <class S_ = " + cn + "> ";
                if (!has_eq)
                {
                    std::string cmp;
                    for (const Field& f : cd.fields)
                        cmp += (cmp.empty() ? "" : " && ") + ("this->" + f.name + " == __o." + f.name);
                    o.w(tpl + "bool operator==(const " + cn + "&" + (cmp.empty() ? "" : " o") + ") const { "
                        + (cmp.empty() ? std::string("return true;")
                                       : "const auto& __o = static_cast<const S_&>(o); return " + cmp + ";")
                        + " }\n");
                    o.w(tpl + "bool operator!=(const " + cn + "& o) const { return !(*this == static_cast<const S_&>(o)); }\n");
                }
                else
                    o.w("    bool operator!=(const " + cn + "& o) const { return !(*this == o); }\n");
                for (const Method& m : cd.methods)
                {
                    if (!hotc::is_binary_op_ident(m.name) || m.ret != cn || m.params.size() != 1)
                        continue;
                    o.w("    " + cn + "& operator" + m.op + "=(" + param_text_def(m.params).substr(2)
                        + ") { *this = *this " + m.op + " " + m.params[0].name + "; return *this; }\n");
                }
            }
            reset();
            o.w("};\n\n");
        }
        // A convert hook of a module variable (design 4.7). The wrapper builds the new value.
        for (const auto& [vname, m] : hooks)
        {
            o.w("static " + m->ret + " " + P + m->name + "(" + m->params[0].type + " " + m->params[0].name + ");\n");
            mapped("static void " + P + m->name + "_hook(void* dst, const void* src)\n{\n    new (dst) " + m->ret + "("
                    + P + m->name + "(hot::convert_source<" + m->params[0].type + ">(src)));\n}\n",
                m->line, m->pos, true);
        }

        // The field table of the struct: the migration recurses into it.
        for (size_t i = 0; i < cd.fields.size(); ++i)
        {
            const Field& f = cd.fields[i];
            declare_foreign_accessors(inits[i]);
            // The initializer is in the namespace of the variable: it can name the entities there.
            if (!f.ns.empty())
                o.w("namespace " + hotc::ast::gen_namespace(f.ns) + " {\n");
            o.w("#line " + std::to_string(f.line) + " \"" + esc(file_at(f.pos)) + "\"\n");
            o.w("static void " + P + "init_" + f.name + "(void*, void* f) { using T = " + f.type + "; new (f) T"
                + (f.raw_brace_init ? inits[i]
                        : inits[i].empty() && sc.is_cpp && is_c_array_type(f.type) ? "{}" : "(" + inits[i] + ")")
                + "; }\n");
            if (!f.ns.empty())
                o.w("}\n");
            reset();
        }
        o.w("#if defined(__clang__)\n#pragma clang diagnostic push\n#pragma clang diagnostic ignored \"-Winvalid-offsetof\"\n#elif defined(__GNUC__)\n#pragma GCC diagnostic push\n#pragma GCC diagnostic ignored \"-Winvalid-offsetof\"\n#endif\n");
        if (cd.fields.empty())
        {
            o.w("static const hot::FieldInfo* const " + cn + "_fields = nullptr;\n");
        }
        else
        {
            std::string tag_tables;
            for (const Field& f : cd.fields)
                emit_field_tags(tag_tables, P, f);
            o.w(tag_tables);
            o.w("static const hot::FieldInfo " + cn + "_fields[] = {\n");
            for (size_t fi = 0; fi < cd.fields.size(); ++fi)
            {
                const Field& f = cd.fields[fi];
                const std::string T = f.type;
                const bool sub = types.is_script_value(T);
                o.w("    {\"" + f.name + "\", " + (f.alias.empty() ? "nullptr" : "\"" + f.alias + "\"") + ", "
                    + field_key(T) + ", offsetof(" + cn + ", " + f.name + "), sizeof(" + T + "),\n     alignof(" + T
                    + "), hot::" + (sub ? "value_field_flags" : "field_flags") + "<" + T + ">()"
                    + (types.is_handle_value(f.script_type) ? " | hot::kNeverNull" : "") + ", " + P + "init_"
                    + f.name + ", hot::move_field<" + T + ">, hot::field_destroyer<" + T + ">()");
                auto hk = hooks.find(f.name);
                if (hk != hooks.end())
                    o.w(", " + field_key(hk->second->params[0].type) + ", " + P + hk->second->name + "_hook");
                else
                    o.w(", nullptr, nullptr");
                // The last two members: the layout of a box field, and the copy function.
                std::string unused;
                const std::string tags = emit_field_tags(unused, P, f);
                o.w(", " + (sub ? "&" + T + "_layout" : std::string("nullptr")) + ", hot::field_copy<" + T + ">()"
                    + (!f.attributes.empty() ? ", " + tags : opt.aot ? "" : ", nullptr")
                    + (opt.aot ? "" : ", " + std::to_string(token_hash(inits[fi])) + "ull") + "},\n");
            }
            o.w("};\n");
        }
        o.w("#if defined(__clang__)\n#pragma clang diagnostic pop\n#elif defined(__GNUC__)\n#pragma GCC diagnostic pop\n#endif\n");
        o.w("[[maybe_unused]] static const hot::StateLayout " + cn + "_layout = {\n    \"" + cn + "\", sizeof(" + cn + "), alignof(" + cn
            + "), " + std::to_string(cd.fields.size()) + ", " + cn + "_fields,\n};\n\n");

        // The function bodies. "self" is the struct itself, so "st" is "self". The text comes
        // after the last block (see "bodies").
        auto emit_vbody = [&](Method& m, const std::string& sym, const std::string& ret, const std::string& what,
                              bool is_ctor = false)
        {
            RCtx cx = base_cx;
            cx.where = what;
            cx.lambda_base = opt.unit + ":" + cd.key_name() + "::" + (is_ctor ? overload_key("ctor", method_sig(m)) : m.name);
            cx.new_classes = body_new;
            hotc::add_params(cx, m.params);
            std::shared_ptr<hotc::ast::Emitter> em = lower_body(m, cx, false);
            if (!g_diag.items.empty())
                return;
            // The head, the braces and the local name map to the script line of the function.
            const std::string file = esc(file_at(m.pos));
            const std::string at = "#line " + std::to_string(m.line) + " \"" + file + "\"\n";
            const int end_line = m.end_line > 0 ? m.end_line : m.line;
            const std::string head = "static " + ret + " " + sym + "(" + cn + "* __self" + param_text(m.params) + ")\n";
            bodies.keep_next = deduced_ret(ret);
            bodies.push_back({std::string(),
                [&o, &reset, &write_stmts, h = body_head(m), em, file, at, end_line, head]
                {
                    o.w(at);
                    o.w(head);
                    o.w(at + "{\n");
                    o.w(at + "    HOT_NODEBUG_LOCAL auto* __st = __self;\n");
                    write_stmts(*h, em.get());
                    o.w("#line " + std::to_string(end_line) + " \"" + file + "\"\n}\n");
                    reset();
                    o.w("\n");
                }});
        };
        for (hotc::ast::Ctor& c : cd.ctors)
        {
            Method cm;
            cm.name = cn;
            cm.params = c.params;
            cm.pos = c.pos;
            cm.line = c.line;
            cm.end_line = c.end_line;
            cm.body = std::move(c.body);
            cm.raw = c.raw;
            cm.raw_body = c.raw_body;
            cm.raw_line = c.raw_line;
            emit_vbody(cm, P + "ctor", "void", cd.key_name() + "::" + last_component(cd.key_name()), true);
        }
        for (Method& m : cd.methods)
            emit_vbody(m, P + m.name, fn_ret(m), body_what(cd.key_name(), m));
        // A convert hook has no self and reads no module variable: the new block is not complete.
        for (auto& [vname, m] : hooks)
        {
            RCtx cx = base_cx;
            cx.where = m->name;
            cx.allow_this = false;
            cx.in_module_init = false;
            cx.in_module_hook = true;
            hotc::add_params(cx, m->params);
            std::shared_ptr<hotc::ast::Emitter> em = lower_body(*m, cx, false);
            if (!g_diag.items.empty())
                continue;
            const std::string head =
                "static " + m->ret + " " + P + m->name + "(" + m->params[0].type + " " + m->params[0].name + ")\n{\n";
            bodies.keep_next = deduced_ret(m->ret);
            bodies.push_back({std::string(),
                [&o, &reset, &write_stmts, h = body_head(*m), em, head]
                {
                    o.w(head);
                    write_stmts(*h, em.get());
                    reset();
                    o.w("}\n\n");
                }});
        }
        if (!g_diag.items.empty())
            throw TranslateAbort{};
    };

    // The emit order (design 7.10.1). A struct that a class holds by value comes before the class,
    // and a script parent comes before its child. These are the hard uses: a cycle of them is an
    // error. A handle (a field, a parameter, a local or a "new") needs no order: the forward block
    // declares each class, and the function bodies come after the last block. So two classes can
    // use each other through handles. A "new" in the block (a field initializer or a base
    // argument) is a firm use: it needs the "new" function of the class. The lowering reports a
    // firm use that the order cannot satisfy. The other handle uses are soft. A firm or a soft use
    // puts the used class first when no cycle prevents it. The classes keep the script order when
    // no use forces a change. A struct comes first.
    std::vector<ClassDef*> order;
    {
        std::map<std::string, ClassDef*> by_name;
        for (ClassDef& cd : sc.classes)
            by_name[cd.name] = &cd;
        std::map<std::string, std::set<std::string>> hard, firm, soft;
        for (ClassDef& cd : sc.classes)
        {
            for (const std::string& u : hotc::used_type_names(cd))
            {
                if (!by_name.count(u) || u == cd.name)
                    continue;
                // A ".cpp" script holds a pointer to a script object. The module block is at the
                // first module variable, and the frontend checks that the class comes before it.
                // A module variable can hold a handle "$C" of a script class (gap G11), also in a
                // native template: "std.vector<$C>". The reload keeps the handle, as for a field.
                // A "C*" parameter of a function type ("Signal<void(C*)>") is valid too.
                // A bare "C" (a box) and a "new" in the initializer of a module variable are errors.
                if (cd.name == kModuleName && !sc.is_cpp && !types.is_script_value(u))
                {
                    if (hotc::block_new_targets(cd).count(u))
                        fail_at(map, cd.pos,
                            "a module variable initializer cannot create the script object '" + u
                                + "'; create it in a function");
                    bool handle_only = true, in_type = false;
                    for (const Field& f : cd.fields)
                    {
                        const std::string& t = f.script_type.empty() ? f.type : f.script_type;
                        for (size_t at = t.find(u); at != std::string::npos; at = t.find(u, at + 1))
                        {
                            const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
                            if ((at > 0 && word(t[at - 1])) || (at + u.size() < t.size() && word(t[at + u.size()])))
                                continue;
                            in_type = true;
                            // "C*" in a function type ("Signal<void(C*)>") is a parameter, not storage.
                            const bool in_signature = std::count(t.begin(), t.begin() + at, '(')
                                    > std::count(t.begin(), t.begin() + at, ')')
                                && t.compare(at + u.size(), 1, "*") == 0;
                            handle_only = handle_only && ((at > 0 && t[at - 1] == '$') || in_signature);
                        }
                    }
                    if (!in_type)
                        fail_at(map, cd.pos,
                            "a module variable can use only native types, enums and structs: '" + u + "' is not");
                    if (!handle_only)
                        fail_at(map, cd.pos,
                            "a module variable can hold a script class only as a handle: write '" + u + "'");
                }
                if (cd.is_value && cd.name != kModuleName && !types.is_script_value(u))
                    fail_at(map, cd.pos, "a struct can use only native types and structs: '" + u + "' is not");
                (types.is_script_value(u) ? hard : soft)[cd.name].insert(u);
            }
            if (script_parent(cd))
                hard[cd.name].insert(cd.base); // the parent shell comes first
            for (const std::string& u : hotc::block_new_targets(cd))
                if (by_name.count(u) && u != cd.name && !hard[cd.name].count(u))
                {
                    firm[cd.name].insert(u);
                    soft[cd.name].erase(u);
                }
        }
        // A cycle of hard uses is an error. The other passes need a graph of hard uses without a cycle.
        std::map<std::string, int> state; // 1: on the path, 2: done
        {
            std::vector<std::string> path;
            std::function<void(ClassDef&)> check = [&](ClassDef& cd)
            {
                int& st = state[cd.name];
                if (st == 2)
                    return;
                if (st == 1)
                {
                    std::string cycle;
                    bool derives = false;
                    for (size_t i = std::find(path.begin(), path.end(), cd.name) - path.begin(); i < path.size(); ++i)
                    {
                        cycle += path[i] + " -> ";
                        const ClassDef* p = script_parent(*by_name[path[i]]);
                        derives = derives || (p && p->name == (i + 1 < path.size() ? path[i + 1] : cd.name));
                    }
                    fail_at(map, cd.pos,
                        derives ? "the classes derive from each other in a cycle: " + cycle + cd.name
                                : "the structs use each other in a cycle: " + cycle + cd.name
                                + ". A struct holds the other struct by value, so the size has no end."
                                  " Make one of them a class: a handle field breaks the cycle");
                }
                st = 1;
                path.push_back(cd.name);
                for (const std::string& u : hard[cd.name])
                    check(*by_name[u]);
                path.pop_back();
                state[cd.name] = 2;
            };
            for (ClassDef& cd : sc.classes)
                check(cd);
            state.clear();
        }
        // True when "n" or a class that "n" needs first (a hard or a firm use) is on the path. Then
        // a firm or a soft use of "n" does not change the order. "seen" stops a cycle of firm uses.
        std::set<std::string> seen;
        std::function<bool(const std::string&)> blocked_in = [&](const std::string& n)
        {
            if (state[n] == 1)
                return true;
            if (state[n] == 2 || !seen.insert(n).second)
                return false;
            for (auto* uses : {&hard, &firm})
                for (const std::string& h : (*uses)[n])
                    if (blocked_in(h))
                        return true;
            return false;
        };
        auto blocked = [&](const std::string& n)
        {
            seen.clear();
            return blocked_in(n);
        };
        std::function<void(ClassDef&)> visit = [&](ClassDef& cd)
        {
            if (state[cd.name] != 0)
                return;
            state[cd.name] = 1;
            for (const std::string& u : hard[cd.name])
                visit(*by_name[u]);
            for (auto* uses : {&firm, &soft})
                for (const std::string& u : (*uses)[cd.name])
                    if (state[u] != 2 && !blocked(u))
                        visit(*by_name[u]);
            state[cd.name] = 2;
            order.push_back(&cd);
        };
        for (ClassDef& cd : sc.classes)
            if (cd.is_value)
                visit(cd);
        for (ClassDef& cd : sc.classes)
            if (!cd.is_value)
                visit(cd);
    }
    // What a class with a script parent takes from the parent (design 4.5). The parent comes
    // first in the emit order, so its entry is complete then.
    struct ClassInfo
    {
        std::string S; // the name of the state struct
        std::vector<std::string> table; // the function of each slot; empty is a hole
        std::vector<std::string> rows; // the field table rows; "$S$" is the state struct
        std::set<std::string> fields; // all field names, the inherited ones too
        std::string ctor_entry; // the function that runs the constructors, or empty
        std::set<size_t> ctor_arities; // the parameter counts of the constructor overloads
        bool dtor_chain = false; // the class or a parent has a destructor
        std::string on_reload; // the onReload hook of the class or a parent
        bool esft = false; // the shell has std::enable_shared_from_this
        std::set<std::string> overridden_natives; // keys of the native virtuals that the class or a parent overrides
    };
    std::map<std::string, ClassInfo> infos;

    // A ".cpp" script is the text of the file in source order. The block of a class replaces the
    // class, and the module block comes at the first module variable. "texts[i]" is the text
    // before the block "seq[i]". The last entry of "texts" is the text after the last block.
    // The split mode (TranslateOptions::split_shell): the text before the line "// @hot-shell-end" depends
    // only on the imports. It has the blocks of the imports, their module variables, their function
    // prototypes and their function bodies. The own blocks come after the line.
    const bool split_mode = in.split_shell && !sc.is_cpp;
    bool tail_done = false;
    std::vector<ClassDef*> seq = order;
    // The blocks of the imports come first. An own struct can come between two imported structs
    // in the order of the dependencies. An imported block never needs an own block.
    if (split_mode)
        std::stable_partition(seq.begin(), seq.end(), [&](const ClassDef* c) { return imported(c->pos); });
    std::vector<std::vector<const hotc::ast::Script::Chunk*>> texts(order.size() + 1);
    if (sc.is_cpp)
    {
        using Kind = hotc::ast::Script::Chunk::Kind;
        std::map<std::string, ClassDef*> by_name;
        for (ClassDef* cdp : order)
            by_name[cdp->name] = cdp;
        seq.clear();
        texts.assign(1, {});
        for (const hotc::ast::Script::Chunk& ch : sc.chunks)
        {
            if (ch.kind == Kind::Text)
            {
                texts.back().push_back(&ch);
                continue;
            }
            auto it = by_name.find(ch.kind == Kind::Module ? kModuleName : ch.name);
            if (it == by_name.end() || !it->second)
                continue;
            seq.push_back(it->second);
            it->second = nullptr;
            texts.emplace_back();
        }
        for (ClassDef* cdp : order) // a block without a chunk comes after the text of the file
            if (by_name.at(cdp->name))
            {
                seq.push_back(cdp);
                texts.emplace_back();
            }
    }
    auto write_texts = [&](size_t i)
    {
        auto include = [&](size_t j) { return j < texts[i].size() && texts[i][j]->text.rfind("#include", 0) == 0; };
        for (size_t j = i == 0 ? cpp_lead_includes : 0; j < texts[i].size(); ++j)
        {
            const hotc::ast::Script::Chunk* ch = texts[i][j];
            if (include(j))
            { // a run of includes has one "#line" of the generated file after it, as in a ".hot" script
                o.w("#line " + std::to_string(ch->line) + " \"" + esc(file_at(ch->pos)) + "\"\n");
                o.w(ch->text + "\n");
                if (!include(j + 1))
                    reset();
                continue;
            }
            if (!ch->ns.empty()) // a declaration in a namespace of the script
                o.w("\nnamespace " + ch->ns + " {");
            o.w("\n#line " + std::to_string(ch->line) + " \"" + esc(file_at(ch->pos)) + "\"\n");
            o.w(ch->text);
            o.w(ch->ns.empty() ? "\n\n" : "\n}\n\n");
            reset();
        }
    };

    // Writes the pending function bodies, in the order of the blocks, and clears them. A ".hot"
    // script writes all bodies after the last block, so every class is complete there. A ".cpp"
    // script also writes them before each text between two blocks. So a body does not see a
    // declaration, a using directive or a macro that comes later in the file, as in C++.
    bool mark_bodies = false; // set after the shell marker in the split mode
    auto flush_bodies = [&]
    {
        if (bodies.empty())
            return;
        o.w("// ---------------------------------------------------------------- function bodies\n");
        std::string body_ns; // the open namespace
        for (const DeferredBody& b : bodies)
        {
            if (b.ns != body_ns)
            {
                if (!body_ns.empty())
                    o.w("} // namespace " + body_ns + "\n");
                if (!b.ns.empty())
                    o.w("namespace " + b.ns + " {\n");
                body_ns = b.ns;
            }
            // The split mode: each own body has a begin line and an end line (the language server keeps one body).
            if (mark_bodies)
                o.w(b.keep ? "// @hot-body-begin keep\n" : "// @hot-body-begin\n");
            const size_t begin = o.s.size();
            b.write();
            if (b.header)
                header_piece(begin);
            if (mark_bodies)
                o.w("// @hot-body-end\n");
        }
        if (!body_ns.empty())
            o.w("} // namespace " + body_ns + "\n");
        bodies.clear();
    };

    // ---- the free functions: the same checks as for a class, in the synthetic class "HotFns". The code
    // for a free function comes later. The queries to libclang already have the bodies (sc.fns).
    if (!sc.fns.empty() || !foreign_fns.empty())
    {
        fn_cls.statics = std::move(sc.fns);
        sc.fns.clear();
        // The free functions of the imports: a declaration without a body (see Method::foreign_unit).
        for (Method& f : foreign_fns)
        {
            for (const Method& own : fn_cls.statics)
                if (own.foreign_unit != f.foreign_unit && own.written_name() == f.written_name())
                    fail_at(map, own.pos,
                        "function '" + f.written_name() + "' is declared in '" + f.foreign_unit + "' and in '" + opt.input
                            + "'");
            fn_cls.statics.push_back(std::move(f));
        }
        foreign_fns.clear();
        module_facts.fns = {&fn_cls.statics};
        snapshot_types(fn_cls);
        if (!sc.is_cpp)
            hotc::resolve_value_uses(fn_cls, types);
        {
            const size_t before = g_diag.items.size();
            hotc::check_class(fn_cls, types, map, g_diag, in.strict_borrowed, sc.is_cpp,
                hotc::cxx_std_below_20(opt.std_version), &sc.classes, &method_facts, &module_facts);
            if (g_diag.items.size() != before)
                throw TranslateAbort{};
        }
        infer_const_in(
            fn_cls,
            [&fn_cls](const std::string& n) -> const Method*
            {
                for (const Method& m : fn_cls.statics)
                    if (m.name == n)
                        return &m;
                return nullptr;
            },
            [](const Method&) { return false; });
        null_check_in(fn_cls);
        RCtx fn_cx = hotc::make_class_ctx(fn_cls);
        fn_cx.aot_optimized = opt.aot_optimized;
        fn_cx.map = &map;
        fn_cx.types = &types;
        wire_native_hooks(fn_cx);
        fn_cx.script_classes = script_names;
        for (const auto& d : sc.interfaces)
        {
            fn_cx.script_interfaces.insert(d.name);
            fn_cx.iface_defs[d.name] = &d;
        }
        for (const auto& en : sc.enums)
            fn_cx.script_enums[en.name] = en.underlying.empty() ? std::string("int32_t") : en.underlying;
        for (const auto& sc_cls : sc.classes)
            fn_cx.classes[sc_cls.name] = &sc_cls;
        fn_cx.new_classes = body_new;
        fn_cx.format_lib = in.format_lib;
        fn_cx.uses_format = &uses_format;
        fn_cx.module_vars = module_vars;
        fn_cx.foreign_vars = foreign_var_units;
        fn_cx.free_fns = &fn_cls.statics;
        lower_statics(fn_cls, fn_cx, true); // an error here does not stop the other bodies
    }

    // The errors of the bodies of one class do not stop the next class: all classes report their errors.
    // An error of an earlier step (a static function or a free function) also stops the run after the loop.
    // ---- the module variables of the imports. The owner unit holds each one in its module block.
    // The accessor gives a reference: an importer reads and writes the variable (hot::mod_var).
    // Optimized AOT code: the accessor calls the forwarder "hot_mv_<unit>__<name>" of the owner unit.
    auto emit_foreign_vars = [&]
    {
        if (g_diag.items.empty() && !foreign_vars.empty())
        {
            o.w("// ---------------------------------------------------------------- module variables of the imports\n");
            for (const ForeignVar& v : foreign_vars)
            {
                const std::string t = types.cpp_storage(v.field.type, hotc::TypeModel::StorageUse::Field);
                if (opt.aot_optimized)
                {
                    const std::string fn = "hot_mv_" + unit_symbol(v.unit) + "__" + v.field.name;
                    o.w(t + "& " + fn + "();\n[[maybe_unused]] HOT_HIDDEN static " + t + "& hot_mv_" + v.field.name
                        + "()\n{\n    return " + fn + "();\n}\n\n");
                    continue;
                }
                o.w("[[maybe_unused]] HOT_HIDDEN static " + t + "& hot_mv_" + v.field.name + "()\n{\n");
                o.w("    static hot::FieldSite __site;\n");
                o.w("    return hot::mod_var<" + t + ">(hot::unit_ref(\"" + esc(v.unit) + "\"), __site, \"" + v.field.name
                    + "\");\n}\n\n");
            }
            reset();
        }
    };
    // ---- static methods and free functions. A function has a prototype here, after all the blocks. So
    // a body of a method sees it. The definition comes in the bodies section. The function has no
    // slot, no "sig" line, no manifest entry and no register call: the calls are direct.
    // "part" is 0 for all functions, 1 for the functions of the imports, 2 for the own functions.
    auto emit_statics = [&](int part)
    {
        if (!g_diag.items.empty() || lowered_statics.empty())
            return;
        {
            // The functions in source order: the classes first, then the free functions.
            struct StaticRef
            {
                const LoweredStatic* ls;
                std::string ns;
            };
            std::vector<StaticRef> refs;
            for (const ClassDef& cd : sc.classes)
                for (const Method& m : cd.statics)
                    if (auto it = lowered_statics.find(cd.name + "::" + m.name); it != lowered_statics.end())
                        refs.push_back({&it->second, cd.ns.empty() ? std::string() : hotc::ast::gen_namespace(cd.ns)});
            for (const Method& m : fn_cls.statics)
                if (auto it = lowered_statics.find(m.name); it != lowered_statics.end())
                    refs.push_back({&it->second, std::string()});
            if (part != 0)
                refs.erase(std::remove_if(refs.begin(), refs.end(),
                               [part](const StaticRef& r) { return r.ls->method->foreign_unit.empty() == (part == 1); }),
                    refs.end());
            if (part != 0 && refs.empty())
                return;
            o.w("// ---------------------------------------------------------------- static methods and free functions\n");
            std::string proto_ns;
            for (const StaticRef& r : refs)
            {
                if (r.ns != proto_ns)
                {
                    if (!proto_ns.empty())
                        o.w("} // namespace " + proto_ns + "\n");
                    if (!r.ns.empty())
                        o.w("namespace " + r.ns + " {\n");
                    proto_ns = r.ns;
                }
                const LoweredStatic& ls = *r.ls;
                const std::string lead = cpp_attr_text(*ls.method, false);
                const std::string decl = lead + "[[maybe_unused]] HOT_HIDDEN static " + ls.ret + " " + ls.symbol + "("
                    + ls.params_def + ")" + cpp_attr_text(*ls.method, true) + ";\n";
                o.head_segments(decl, ls.symbol, *ls.method, all_text, lead.size());
                o.w(decl);
                // The forwarder of an overload group (gap G17): one C++ overload of the written name
                // for each member. C++ selects the member by the argument types.
                if (!ls.method->src_name.empty())
                {
                    std::string as;
                    for (const hotc::ast::Param& p : ls.method->params)
                        as += std::string(as.empty() ? "" : ", ") + forward_head() + "<decltype(" + p.name + ")>(" + p.name + ")";
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + ls.ret + " "
                        + hotc::static_fn_symbol(ls.owner, ls.method->src_name) + "(" + ls.params_def + ")\n{\n    return "
                        + ls.symbol + "(" + as + ");\n}\n");
                }
            }
            if (!proto_ns.empty())
                o.w("} // namespace " + proto_ns + "\n");
            o.w("\n");
            reset();
            for (const StaticRef& r : refs)
            {
                const LoweredStatic ls = *r.ls;
                const std::string file = esc(file_at(ls.method->pos));
                // A function of an import has no body here: its lines are the lines of the generated file.
                const bool gen = imported(ls.method->pos) && !ls.method->foreign_unit.empty();
                const Method& m = *ls.method;
                const int end_line = m.end_line > 0 ? m.end_line : m.line;
                int first_line = m.line;
                if (!m.body.stmts.empty() && hotc::ast::pos_of(*m.body.stmts.front()) != 0)
                    first_line = map.line(hotc::ast::pos_of(*m.body.stmts.front()));
                // Optimized AOT code: the exported forwarder of the function, "hot_fn_<unit>__<symbol>".
                const std::string fwd_fn = !opt.aot_optimized ? std::string()
                    : "hot_fn_" + unit_symbol(m.foreign_unit.empty() ? opt.unit
                                                                       : m.foreign_unit) + "__" + ls.symbol;
                bodies.keep_next = deduced_ret(m.ret);
                bodies.push_back({r.ns,
                    [&o, &all_text, &reset, &line_of, gen, &write_stmts, h = body_head(m), ls, file, end_line, first_line, fwd_fn, &forward_head]
                    {
                        auto line_at = [&](int l) { return line_of(l, file, gen); };
                        // A parameter with a copy has the name "__x" in this definition only.
                        std::string head_params, copies;
                        for (const hotc::ast::Param& p : ls.method->params)
                        {
                            const std::string pn = (p.body_type.empty() ? "" : "__") + p.name;
                            head_params += (head_params.empty() ? "" : ", ") + name_in_type(p.type, pn);
                            if (!p.body_type.empty())
                                copies += "    " + p.body_type + " " + p.name + " = " + forward_head() + "<" + p.type + ">("
                                    + pn + ");\n";
                        }
                        const std::string head =
                            "[[maybe_unused]] HOT_HIDDEN static " + ls.ret + " " + ls.symbol + "(" + head_params;
                        o.w(line_at(h->line));
                        o.head_segments(head, ls.symbol, *h, all_text);
                        o.w(head + ")\n");
                        o.w(line_at(h->line));
                        o.w("{\n");
                        std::string fargs;
                        for (const hotc::ast::Param& p : ls.method->params)
                            fargs += std::string(fargs.empty() ? "" : ", ") + forward_head() + "<decltype(" + p.name + ")>(" + p.name + ")";
                        if (!ls.method->foreign_unit.empty() && !fwd_fn.empty())
                        {
                            // Optimized AOT code: a plain call of the forwarder of the owner unit.
                            o.w("    " + ls.ret + " " + fwd_fn + "(" + ls.params + ");\n");
                            o.w("    return " + fwd_fn + "(" + fargs + ");\n}\n");
                            reset();
                            o.w("\n");
                            return;
                        }
                        if (!ls.method->foreign_unit.empty())
                        {
                            // A function of an imported module: a call through the function table of
                            // its unit. The signature key is the type of this declaration.
                            std::string args;
                            for (const hotc::ast::Param& p : ls.method->params)
                                args += ", " + forward_head() + "<decltype(" + p.name + ")>(" + p.name + ")";
                            o.w("    static hot::FnSite __site;\n");
                            o.w("    return hot::call_fn<decltype(" + ls.symbol + ")>(hot::unit_ref(\"" + esc(ls.method->foreign_unit)
                                + "\"), __site, \"" + (ls.owner.empty() ? "" : ls.owner + "::") + ls.method->name + "\"" + args
                                + ");\n");
                            o.w("}\n");
                            reset();
                            o.w("\n");
                            return;
                        }
                        // The frame guard of a static method and a free function (see the member bodies).
                        o.w(line_at(first_line));
                        o.w("    HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame;\n");
                        o.w(line_at(first_line));
                        o.w("    HOT_TRACE_FRAME(\"" + hotc::show_generic_names(ls.where, g_generic_display) + "\", \"" + file + "\");\n");
                        o.w(copies);
                        write_stmts(*h, ls.body.get());
                        o.w(line_at(end_line));
                        o.w("}\n");
                        if (!fwd_fn.empty())
                            o.w(ls.ret + " " + fwd_fn + "(" + ls.params + ")\n{\n    return " + ls.symbol + "(" + fargs
                                + ");\n}\n");
                        reset();
                        o.w("\n");
                    }});
            }
        }
    };
    std::set<std::string> iface_units; // the units with an include of the interface header
    auto emit_shell_tail = [&]
    {
        tail_done = true;
        if (!g_diag.items.empty())
            return;
        emit_foreign_vars();
        emit_statics(1);
        flush_bodies();
        o.w("// @hot-shell-end\n");
        reset();
        mark_bodies = true;
    };
    for (size_t si = 0; si < seq.size(); ++si)
    {
        if (split_mode && !tail_done && !imported(seq[si]->pos))
            emit_shell_tail();
        if (sc.is_cpp && !texts[si].empty())
            flush_bodies();
        write_texts(si);
        ClassDef& cd = *seq[si];
        struct LoopTimer
        {
            hotc::TranslateTiming& t;
            bool foreign;
            std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            std::chrono::steady_clock::time_point last = start;
            int64_t since(std::chrono::steady_clock::time_point& from)
            {
                const auto now = std::chrono::steady_clock::now();
                const int64_t d = std::chrono::duration_cast<std::chrono::nanoseconds>(now - from).count();
                from = now;
                return d;
            }
            std::chrono::steady_clock::time_point sub_last = start;
            void lap(int k) { t.step_ns[foreign ? 0 : 1][k] += since(last); }
            void sub(int k) { t.step_ns[foreign ? 0 : 1][k] += since(sub_last); }
            ~LoopTimer()
            {
                t.step_ns[foreign ? 0 : 1][7] += since(last);
                const int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - start).count();
                (foreign ? t.foreign_class_ns : t.own_class_ns) += ns;
                ++(foreign ? t.foreign_classes : t.own_classes);
            }
        } loop_timer{res.timing, !cd.foreign_unit.empty()};
        // A type that the block uses is complete here. So the mark is after its declaration and
        // before the first use of the block.
        if (sc.is_cpp)
        {
            const std::set<std::string> block_types = hotc::used_type_names(cd);
            write_marks(&block_types);
        }
        const std::string cn = cd.name;
        if (cd.is_value)
        {
            const size_t begin = o.s.size();
            bodies.header = opt.aot && cn != kModuleName && !cd.is_private && !imported(cd.pos);
            emit_value(cd);
            if (bodies.header)
                header_piece(begin);
            bodies.header = false;
            continue;
        }
        // AOT code: the interface header of the owner unit gives the text of an imported class (the
        // slot numbers, the record, the shell and the state struct). This TU has no copy of it.
        // The include comes before the first class of the unit, after the structs that come first.
        // Optimized AOT code links all units into one program, so a copy gives duplicate symbols.
        const bool from_header = opt.aot && !cd.foreign_unit.empty();
        if (from_header && iface_units.insert(cd.foreign_unit).second)
            o.w(std::string(iface_units.size() == 1 ? "#define HOT_IFACE_CLASSES_ONLY 1\n" : "") + "#include \""
                + esc(cd.foreign_iface) + ".iface.h\"\n");
        // The block of a class in a namespace is in the nested namespace "hot_gen" of the namespace,
        // so the script text in the class finds the names of the namespace.
        if (!cd.ns.empty())
            o.w("namespace " + hotc::ast::gen_namespace(cd.ns) + " {\n");
        const bool has_ctor = !cd.ctors.empty(), has_dtor = !cd.dtors.empty();
        // The classes of a chain (design 4.5): "par" is the script parent, "root" the first class.
        ClassDef* par = script_parent(cd);
        const ClassDef& root = *script_root(cd);
        const ClassInfo* pinfo = par ? &infos.at(par->name) : nullptr;
        // Each shell class gets a construct entry, also without a constructor and without "new".
        // Only the first generation of a class makes shells. So a "new" in a later generation works.
        const bool gen_new = true;
        const std::string P = cn + "__";
        const std::string PP = par ? par->name + "__" : std::string();
        // An imported class uses the names with the class prefix. The owner unit has them also when it
        // has one class (see the slot numbers).
        // A public class of AOT code has its slot names in the interface header. The names have the
        // class prefix there, so the enums of two imported classes do not clash in an importer.
        const bool prefix_slots = multi || !cd.foreign_unit.empty()
            || (opt.aot && !cd.is_private && cn != kModuleName);
        auto slot_id = [&](const std::string& n)
        { return (prefix_slots ? cn + "_" : std::string()) + "SLOT_" + n; };

        loop_timer.lap(0);
        // ---- base class information from libclang
        // A class without a base derives from hot::PlainObject (design 7.10.1).
        // A class with a script parent uses the native base of the root of the chain.
        BaseInfo bi;
        const std::string B = root.base.empty() ? std::string("hot::PlainObject") : root.base;
        if (root.base.empty())
        {
            bi.virtual_dtor = true;
        }
        else
        {
            auto base_it = bases.find(root.base);
            if (base_it == bases.end())
                fail_at(map, root.pos, "base class '" + root.base + "' is not found in the imported headers"
                    + (root.implicit_base ? std::string(" (from the attribute 'implicit_base'): import its header") : std::string()));
            bi = base_it->second;
        }
        if (!bi.any_ctor)
            bi.default_ctor = true; // the compiler declares one
        if (!bi.virtual_dtor)
            fail_at(map, cd.pos, "base class '" + root.base + "' has no virtual destructor");
        if (bi.final_cls)
            fail_at(map, root.pos, "base class '" + root.base + "' is final");
        // The native bases with a handle rule must agree: the class has one handle (HOT-159).
        {
            std::vector<std::string> nbases;
            if (!root.base.empty())
                nbases.push_back(root.base);
            nbases.insert(nbases.end(), root.interfaces.begin(), root.interfaces.end());
            std::string first;
            hotc::TypeRule first_rule;
            for (const std::string& b : nbases)
            {
                hotc::TypeRule r;
                if (!types.inherited_handle(b, r))
                    continue;
                if (first.empty())
                {
                    first = b;
                    first_rule = r;
                }
                else if (r.handle_tpl != first_rule.handle_tpl || r.intrusive_add != first_rule.intrusive_add
                    || r.intrusive_release != first_rule.intrusive_release)
                    fail_at(map, root.pos, "the bases '" + first + "' and '" + b + "' of the class '" + root.name
                        + "' have different handle rules: a class has one handle");
            }
        }
        for (NativeVirtual& nv : bi.virtuals)
            nv.from = B;
        // The virtuals of the interface bases come after the virtuals of the primary base, in the
        // order of the bases (design 4.4). The shell overrides one function for both bases when a
        // signature is in two bases. That function has one slot and no clear forwarding target.
        // So the same signature in two bases is an error.
        std::string BL = B; // the list of the native bases: the record and the shell hash use it
        for (const std::string& iname : root.interfaces)
        {
            auto it = bases.find(iname);
            if (it == bases.end())
                fail_at(map, root.pos, "interface base '" + iname + "' is not found in the imported headers");
            const BaseInfo& ib = it->second;
            if (ib.final_cls)
                fail_at(map, root.pos, "interface base '" + iname + "' is final");
            // Each constructor of the root must then give the arguments with "base<I>(args)".
            const bool all_pass = !root.ctors.empty()
                && std::all_of(root.ctors.begin(), root.ctors.end(), [&](const hotc::ast::Ctor& c)
                {
                    return std::any_of(c.base_inits.begin(), c.base_inits.end(), [&](const hotc::ast::Ctor::BaseInit& b)
                        { return !b.exprs.empty() && hotc::ast::render(b.type) == iname; });
                });
            if (ib.any_ctor && !ib.default_ctor && !all_pass)
                fail_at(map, root.pos,
                    "interface base '" + iname + "' has no default constructor: give its arguments with 'base<" + iname
                        + ">(...)' in each constructor");
            for (NativeVirtual v : ib.virtuals)
            {
                v.from = iname;
                for (const NativeVirtual& other : bi.virtuals)
                    if (other.key() == v.key())
                        fail_at(map, root.pos,
                            "'" + v.text() + "' is a virtual method of " + other.owner + " (base '" + other.from + "') and of "
                                + v.owner + " (base '" + iname
                                + "'). One method cannot override a virtual of two bases");
                bi.virtuals.push_back(std::move(v));
            }
            bi.members.insert(ib.members.begin(), ib.members.end());
            BL += ", " + iname;
        }
        // The host overrides these virtuals in the cpp_prelude text of the shell. Like a final
        // virtual, they get no slot and no stub.
        {
            const std::set<std::string> host = types.host_overrides(cd.name);
            for (NativeVirtual& nv : bi.virtuals)
                nv.host = host.count(nv.name) != 0;
        }
        bool root_super = false;
        for (const hotc::ast::Ctor& c : root.ctors)
            root_super = root_super || c.has_base_call;
        // A constructor of the root passes arguments to a later native base: "base<B>(y)". Then the
        // base arguments are one tuple for each native base, after std::piecewise_construct.
        bool piecewise = false;
        for (const hotc::ast::Ctor& c : root.ctors)
            for (const hotc::ast::Ctor::BaseInit& b : c.base_inits)
                piecewise = piecewise || !b.exprs.empty();
        std::string ctor_args;
        if (bi.ctor_kind == 1)
            ctor_args = ", " + entry_text(hotc::StdTypes::String, {}) + "(\"" + cd.key_name() + "\")";
        else if (bi.ctor_kind == 2)
            ctor_args = ", \"" + cd.key_name() + "\"";
        else if (!bi.default_ctor && !root_super)
            fail_at(map, cd.pos,
                "base class '" + root.base + "' has no default constructor and no constructor that takes a name");
        if (par)
        {
            // The constructor of the parent runs first. Its arguments come from "base(...)".
            // Each overload of the child selects one overload of the parent by the argument count.
            // C++ then selects by the argument types.
            const std::set<size_t>& ar = pinfo->ctor_arities;
            {
                const size_t before = g_diag.items.size();
                hotc::check_base_ctor_access(cd, *par, map, g_diag);
                if (g_diag.items.size() != before)
                    throw TranslateAbort{};
            }
            for (size_t k = 0; k < std::max<size_t>(cd.ctors.size(), 1); ++k)
            {
                const bool sup = has_ctor && cd.ctors[k].has_base_call;
                const size_t n = !sup ? 0 : cd.ctors[k].raw ? cd.ctors[k].raw_base_argc : cd.ctors[k].base_args.size();
                if (!sup && !ar.count(0))
                    fail_at(map, has_ctor ? cd.ctors[k].pos : cd.pos,
                        "class '" + cn + "' must call 'base(...)': the constructor of '" + par->name
                            + "' has parameters");
                if (sup && !ar.count(n))
                    fail_at(map, cd.ctors[k].base_pos,
                        "'base(...)' has " + std::to_string(n) + " arguments; "
                            + (ar.size() == 1
                                    ? "the constructor of '" + par->name + "' takes " + std::to_string(*ar.begin())
                                    : "no constructor of '" + par->name + "' takes " + std::to_string(n)));
            }
        }

        // ---- check the script members
        // A name that starts with "__" is for the generated code (a property field, the owner pointer).
        for (const Field& f : cd.fields)
            if (f.name.compare(0, 2, "__") == 0)
                fail_at(map, f.pos, "field name '" + f.name + "' is reserved");
        // The state struct has the members "ctor" and "dtor". The lambdas call the function "state_of".
        // A script field or function with one of these names clashes with them. This includes the parents.
        {
            auto generated_name = [](const std::string& n) { return n == "ctor" || n == "dtor" || n == "state_of"; };
            for (const ClassDef* a = &cd; a; a = script_parent(*a))
            {
                const std::string where = a == &cd ? "" : " (in the script parent '" + a->name + "')";
                for (const Field& f : a->fields)
                    if (generated_name(f.name))
                        fail_at(map, a == &cd ? f.pos : cd.pos, "field name '" + f.name + "' is reserved" + where);
                for (const Method& m : a->methods)
                    if (generated_name(m.name))
                        fail_at(map, a == &cd ? m.pos : cd.pos, "function name '" + m.name + "' is reserved" + where);
            }
        }
        loop_timer.lap(1);
        desugar_props(cd, map);
        if (!sc.is_cpp)
            hotc::resolve_value_uses(cd, types); // the accessors of a property are new functions
        {
            const size_t before = g_diag.items.size();
            hotc::check_ctors(cd, map, g_diag);
            if (!sc.is_cpp) // the C++ compiler checks the operators of a .cpp class
                hotc::check_operators(cd, map, g_diag);
            if (g_diag.items.size() != before)
                throw TranslateAbort{};
        }
        for (const hotc::ast::Ctor& c : cd.ctors)
            for (const Param& p : c.params)
                if (p.name.compare(0, 2, "__") == 0)
                    fail_at(map, c.pos, "parameter name '" + p.name + "' is reserved");
        std::set<std::string> field_names;
        for (const Field& f : cd.fields)
            if (!field_names.insert(f.name).second)
                fail_at(map, f.pos, "field '" + f.name + "' is declared twice");
        if (par)
            for (const Field& f : cd.fields)
                if (pinfo->fields.count(f.name))
                    fail_at(
                        map, f.pos, "field '" + f.name + "' hides a field of the script parent '" + par->name + "'");
        // The hooks of design 4.7: "void onReload(OldState old)" and "convert_<field>(Old old)".
        // They are not script functions: they get no slot and no thunk.
        enum class Hook
        {
            None,
            OnReload,
            Convert
        };
        auto hook_of = [&](const Method& m)
        {
            if (m.overrides_virtual)
                return Hook::None;
            if (m.name == "onReload")
                return Hook::OnReload;
            if (m.name.rfind("convert_", 0) == 0 && field_names.count(m.name.substr(8)))
                return Hook::Convert;
            return Hook::None;
        };
        std::set<std::string> fn_names;
        std::map<std::string, const Method*> overrides; // by native key
        for (Method& m : cd.methods)
        {
            for (const Param& p : m.params)
                if (p.name.compare(0, 2, "__") == 0)
                    fail_at(map, m.pos, "parameter name '" + p.name + "' is reserved");
            // A C++ default argument on a virtual function uses the type of the call, not of the object.
            if (m.is_override || m.is_virtual || m.is_abstract)
                for (const Param& p : m.params)
                    if (p.def)
                        fail_at(map, m.pos, "default values are not allowed on virtual or override methods");
            // A method overrides a base virtual method when the name and the parameter types match.
            // The method must have the modifier "override" (C# rules).
            // "F()" and "F() const" have the same name and parameters. The script cannot write
            // "const" on a method. The non-const method is the default (the C++ rule), and a lone
            // const method matches too.
            std::vector<hotc::VirtualSig> sigs;
            for (const auto& nv : bi.virtuals)
                sigs.push_back({nv.name, nv.ptypes, nv.is_const});
            std::vector<std::string> script_ptypes;
            // A "[weak] T" parameter has the weak_ptr type. It matches only a native weak_ptr parameter.
            // A borrow ("in T", "ref T", "out T") points to the object, not to the handle (design 04):
            // the tree without the handle mark gives "const T&", the form of the native parameter.
            for (const Param& p : m.params)
            {
                hotc::ast::TypeRef object = p.type_tree;
                object.handle = false;
                const bool borrow = p.mode == hotc::ast::ParamMode::In || p.mode == hotc::ast::ParamMode::Ref
                    || p.mode == hotc::ast::ParamMode::Out;
                script_ptypes.push_back(p.weak ? weak_storage_or_fail(types, map, m.pos, p.type)
                        : borrow && p.type_tree.handle ? hotc::ast::render(object)
                                                       : p.type);
            }
            // The relaxed pass (handle carriers) is not for a ".cpp" script.
            const hotc::OverrideMatch om = hotc::match_native_virtual(m.name, script_ptypes, sigs, types,
                hotc::relaxed_override_enabled() && !sc.is_cpp);
            const NativeVirtual* hit = nullptr;
            auto native_text = [&](size_t i)
            { return bi.virtuals[i].text() + (bi.virtuals[i].is_const ? " const" : ""); };
            if (!om.hits.empty())
            {
                hit = &bi.virtuals[om.hits[0]];
                // A relaxed match: the slot keeps the native parameter types. The script type is the
                // type of the body parameter (task 33).
                // A borrow of a handle class ("in T" for "const T&") binds the handle in the body too.
                if (om.hits.size() == 1)
                    for (size_t k = 0; k < m.params.size() && k < hit->ptypes.size(); ++k)
                        if ((om.relaxed || (!m.params[k].weak && script_ptypes[k] != m.params[k].type))
                            && hotc::override_key_norm(m.params[k].type) != hotc::override_key_norm(hit->ptypes[k]))
                            m.params[k].native_type = hit->ptypes[k];
                if (om.hits.size() > 1)
                {
                    const NativeVirtual& v0 = bi.virtuals[om.hits[0]];
                    const NativeVirtual& v1 = bi.virtuals[om.hits[1]];
                    if (om.relaxed)
                    {
                        std::string all;
                        for (size_t i : om.hits)
                            all += (all.empty() ? "" : "; ") + native_text(i);
                        fail_at(map, m.pos,
                            "the override '" + m.name + "' matches more than one native method: " + all
                                + ". Write the exact parameter type.");
                    }
                    fail_at(map, m.pos,
                        "the override '" + m.name + "' is ambiguous: it matches '" + v0.text()
                            + (v0.is_const ? " const" : "") + "' of " + v0.owner + " and '" + v1.text()
                            + (v1.is_const ? " const" : "") + "' of " + v1.owner);
                }
            }
            if (!hit)
            {
                // A virtual method with the same name and other parameters: the function hides it.
                const NativeVirtual* same_name = nullptr;
                std::string cands;
                for (const auto& nv : bi.virtuals)
                    if (nv.name == m.name)
                    {
                        if (!same_name)
                            same_name = &nv;
                        cands += (cands.empty() ? "" : "; ") + nv.text();
                    }
                if (same_name)
                {
                    std::string msg = "function '" + m.name + "' hides the virtual method of " + same_name->owner;
                    if (!cands.empty())
                        msg += ". Candidates: " + cands;
                    // The native parameters are handle carriers: say what the native method takes.
                    for (size_t i : om.relaxed_candidates)
                        msg += "\nhint: the native method takes '" + native_text(i) + "'. Write the exact parameter type.";
                    fail_at(map, m.pos, msg);
                }
                // A script virtual method (design 7.6). "override" replaces the slot of the nearest
                // parent function with the name. "new" hides it. "virtual" adds a slot.
                if (hook_of(m) == Hook::None)
                {
                    const Method* am = nullptr;
                    const ClassDef* aowner = nullptr;
                    for (const ClassDef* a = par; a && !am; a = script_parent(*a))
                        for (const Method& pm : a->methods)
                            if (pm.name == m.name && !pm.overrides_virtual && pm.name != "onReload"
                                && pm.name.rfind("convert_", 0) != 0)
                            {
                                am = &pm;
                                aowner = a;
                                break;
                            }
                    // "override" on a method that implements a script interface method is the same as the old
                    // "virtual": the method has a virtual slot. "sealed override" is the old plain method.
                    // MIGRATION-TEMP: remove after migration (rule "iface_override"): the migrate run marks a
                    // method that implements an interface method and has no "override".
                    if ((m.is_override || (!m.is_new && !m.is_abstract)) && !am)
                    {
                        std::vector<const ClassDef*> chain;
                        for (const ClassDef* a = &cd; a; a = script_parent(*a))
                            chain.push_back(a);
                        const bool impl = implements_iface_method(sc.interfaces, chain, m);
                        if (impl && m.is_override)
                        {
                            m.is_virtual = !m.is_sealed;
                            m.is_override = m.is_sealed = false;
                        }
                        else if (impl && !m.is_async && !hotc::g_migrate_marks && hotc::g_old_iface_form_is_error)
                            fail_at(map, m.pos,
                                "'" + m.name + "' implements an interface method: write 'override' (hotc --migrate, rule 'iface_override')");
                        else if (impl && hotc::g_migrate_marks)
                            hotc::add_migrate_mark_resolved(hotc::MigrateMarkKind::IfaceOverride,
                                m.is_virtual ? m.virtual_pos : m.pos, m.is_virtual ? "override" : "sealed override ",
                                m.is_virtual ? 7 : 0);
                    }
                    if (m.is_override)
                    {
                        if (!am || am->vslot_owner.empty())
                            fail_at(map, m.pos, "'override' has no virtual method to override");
                        if (am->is_sealed)
                            fail_at(map, m.pos, "'" + m.name + "' of " + aowner->name + " is sealed and cannot be overridden");
                        // "$C" is the handle and "C" is the value: the two spellings are two types.
                        auto ptext = [&](const Param& p) { return key_norm(p.script_type.empty() ? p.type : p.script_type); };
                        bool same = am->params.size() == m.params.size();
                        for (size_t k = 0; same && k < m.params.size(); ++k)
                            same = ptext(am->params[k]) == ptext(m.params[k]);
                        if (!same)
                            fail_at(map, m.pos,
                                "'" + m.name + "' has other parameter types than the virtual method of " + aowner->name
                                    + "; write 'new' to hide it");
                        const std::string r0 = am->script_ret.empty() ? "void" : am->script_ret;
                        const std::string r1 = m.script_ret.empty() ? "void" : m.script_ret;
                        if (key_norm(r0) != key_norm(r1))
                            fail_at(map, m.pos,
                                "return type '" + hotc::script_type_text(r1) + "' differs from '"
                                    + hotc::script_type_text(r0) + "'");
                        if (am->is_async != m.is_async)
                            fail_at(map, m.pos, "'async' of '" + m.name + "' differs from the base method");
                        m.vslot_owner = am->vslot_owner;
                    }
                    else
                    {
                        if (am && !m.is_new)
                        {
                            const bool v = !am->vslot_owner.empty();
                            fail_at(map, m.pos,
                                "function '" + m.name + "' hides the " + (v ? "virtual " : "") + "function of "
                                    + aowner->name + "; write " + (v ? "'override' or 'new'" : "'new'"));
                        }
                        // An abstract method is virtual: it has a slot like "virtual".
                        if (m.is_virtual || m.is_abstract)
                            m.vslot_owner = cn;
                    }
                    if (par && pinfo->fields.count(m.name))
                        fail_at(map, m.pos, "'" + m.name + "' is a field of '" + par->name + "' and a function");
                }
                else if (m.is_override)
                {
                    fail_at(map, m.pos, "'override' has no virtual method to override");
                }
                if (!fn_names.insert(m.name).second)
                    fail_at(map, m.pos,
                    m.op.empty() ? "function '" + m.name + "' is declared twice (overloads are not supported)"
                                 : "operator '" + m.op + "' is declared twice (overloads are not supported)");
                if (field_names.count(m.name))
                    fail_at(map, m.pos, "'" + m.name + "' is a field and a function");
                continue;
            }
            if (m.is_new)
                fail_at(map, m.pos, "'new' cannot hide a virtual method; write 'override'");
            if (!m.is_override)
                fail_at(map, m.pos,
                    "method '" + m.name + "' overrides a virtual method of " + hit->owner + "; write 'override'");
            m.overrides_virtual = true;
            m.native_key = hit->key();
            if (m.is_async) // a native virtual method is never async
                fail_at(map, m.pos, "'async' of '" + m.name + "' differs from the base method");
            if (hit->final_)
                fail_at(map, m.pos, "'" + hit->text() + "' of " + hit->owner + " is final and cannot be overridden");
            if (hit->host)
                fail_at(map, m.pos,
                    "'" + hit->text() + "' of " + hit->owner
                        + " is in a 'cpp_overrides' rule: the host overrides it in the shell");
            if (!m.ret.empty()
                && !hotc::override_return_ok(
                    m.ret, hit->ret, types, hotc::relaxed_override_enabled() && !sc.is_cpp))
                fail_at(map, m.pos,
                    "return type '" + hotc::script_type_text(m.ret) + "' differs from '"
                        + hotc::script_type_text(hit->ret) + "'");
            // MIGRATION-TEMP: remove after migration (rule "override_sig": the marks, or the error of a relaxed match)
            mark_override_sig(m, *hit, types, map);
            if (!overrides.emplace(hit->key(), &m).second)
                fail_at(map, m.pos, "'" + hit->text() + "' is overridden twice");
        }
        // The pure native virtuals and the abstract script methods of the whole base chain. A
        // concrete class must implement each one. A script parent can implement a native method.
        std::set<std::string> overridden_keys;
        if (pinfo)
            overridden_keys = pinfo->overridden_natives;
        for (const auto& kv : overrides)
            overridden_keys.insert(kv.first);
        for (const auto& nv : bi.virtuals)
            if (nv.pure && !nv.host && !overridden_keys.count(nv.key()) && !cd.is_abstract)
                fail_at(map, cd.pos,
                    "class " + cn + " does not override the pure virtual method '" + nv.text() + "' of " + nv.owner);
        if (!cd.is_abstract)
        {
            // The state of each script slot, from the root to this class: the abstract method
            // that no "override" has implemented. The key is the slot owner and the name.
            std::vector<const ClassDef*> chain;
            for (const ClassDef* a = &cd; a; a = script_parent(*a))
                chain.insert(chain.begin(), a);
            std::map<std::string, const ClassDef*> open_slots;
            for (const ClassDef* a : chain)
                for (const Method& m : a->methods)
                {
                    if (m.vslot_owner.empty() || m.overrides_virtual)
                        continue;
                    const std::string key = m.vslot_owner + "::" + m.name;
                    if (m.is_abstract)
                        open_slots[key] = a;
                    else
                        open_slots.erase(key);
                }
            if (!open_slots.empty())
            {
                const std::string& key = open_slots.begin()->first;
                fail_at(map, cd.pos,
                    "class '" + cn + "' does not implement the abstract method '" + key.substr(key.find("::") + 2)
                        + "' of '" + open_slots.begin()->second->name + "'");
            }
            // The script interfaces of the class and of its script parents (design 41b, D6). Each
            // interface method needs a public method with the same name and the same signature.
            std::set<std::string> checked_ifaces;
            for (const ClassDef* a = &cd; a; a = script_parent(*a))
                for (const std::string& in : a->script_ifaces)
                {
                    if (!checked_ifaces.insert(in).second)
                        continue;
                    const hotc::ast::InterfaceDef* idef = nullptr;
                    for (const hotc::ast::InterfaceDef& d : sc.interfaces)
                        if (d.name == in)
                            idef = &d;
                    if (!idef)
                        continue;
                    for (const Method& im : idef->methods)
                    {
                        auto ptype = [](const Param& p)
                        { return (p.script_type.empty() ? p.type : p.script_type) + (p.weak ? "[weak]" : "") + (p.value ? "[box]" : ""); };
                        auto rtype = [](const Method& m)
                        {
                            const std::string r = m.script_ret.empty() ? m.ret : m.script_ret;
                            return r.empty() ? std::string("void") : r;
                        };
                        auto same = [&](const Method& m)
                        {
                            if (m.params.size() != im.params.size() || rtype(m) != rtype(im))
                                return false;
                            for (size_t i = 0; i < m.params.size(); ++i)
                                if (ptype(m.params[i]) != ptype(im.params[i]))
                                    return false;
                            return true;
                        };
                        bool found = false, named = false, hidden = false, async_diff = false;
                        for (const ClassDef* a2 = &cd; a2 && !found; a2 = script_parent(*a2))
                            for (const Method& m : a2->methods)
                            {
                                if (m.written_name() != im.name)
                                    continue;
                                if (m.access != hotc::ast::Access::Public)
                                    hidden = true;
                                else if (same(m) && m.is_async != im.is_async)
                                    async_diff = true; // an async method has another call form
                                else if (same(m))
                                    found = true;
                                else
                                    named = true;
                            }
                        if (found)
                            continue;
                        std::string sig = in + "." + im.name;
                        if (named && !async_diff)
                        {
                            sig += "(";
                            for (size_t i = 0; i < im.params.size(); ++i)
                                sig += (i ? ", " : "") + hotc::script_type_text(ptype(im.params[i]));
                            sig += ")";
                        }
                        std::string msg = "class '" + cn + "' does not implement '" + sig + "'";
                        if (async_diff)
                            msg += std::string(": the method '") + im.name + "' is " + (im.is_async ? "not " : "") + "async";
                        else if (named)
                            msg += ": the method '" + im.name + "' has another signature";
                        else if (hidden)
                            msg += ": the method '" + im.name + "' is not public";
                        fail_at(map, cd.pos, msg);
                    }
                }
        }

        // ---- the hooks (design 4.7)
        for (const Method& m : cd.methods)
        {
            const Hook h = hook_of(m);
            if (h == Hook::None)
                continue;
            if (m.is_override || m.is_virtual)
                fail_at(map, m.pos, "the hook '" + m.name + "' cannot be 'override' or 'virtual'");
            if (m.is_async)
                fail_at(map, m.pos, "the hook '" + m.name + "' cannot be 'async'");
            if (h == Hook::OnReload)
            {
                if (!m.ret.empty() && m.ret != "void")
                    fail_at(map, m.pos, "'onReload' must return void");
                if (m.params.size() != 1 || m.params[0].type != "OldState")
                    fail_at(map, m.pos, "'onReload' takes one parameter: 'OldState old'");
            }
            else
            {
                if (m.params.size() != 1 || hotc::ast::is_ref_type(m.params[0].type))
                    fail_at(map, m.pos, "'" + m.name + "' is a convert hook. It takes one parameter: the old value");
                if (m.ret.empty() || m.ret == "void")
                    fail_at(map, m.pos, "'" + m.name + "' is a convert hook. It must return the new field type");
            }
        }

        // ---- the borrowed-storage rule and the rows of design 5.3 that the script text shows
        {
            const size_t before = g_diag.items.size();
            {
                const auto t_cc = std::chrono::steady_clock::now();
                hotc::check_class(cd, types, map, g_diag, in.strict_borrowed, sc.is_cpp,
                    hotc::cxx_std_below_20(opt.std_version), &sc.classes, &method_facts, &module_facts);
                res.timing.check_class_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t_cc).count();
            }
            if (g_diag.items.size() != before)
                throw TranslateAbort{};
        loop_timer.lap(2);
        loop_timer.sub(15);
        }

        // ---- the context of the parameter analysis (S20b): the script functions
        // of the class and of its script parents, and the const member functions of native types.
        // The context of another class is the same with its own fields and functions (S25).
        // The context of another class is built one time for this class: "class_ctx" keeps it.
        // The fields of the other classes do not change during the analysis of this class.
        std::map<const ClassDef*, hotc::ParamContext> class_ctx;
        std::function<const hotc::ParamContext&(const ClassDef&)> ctx_of_class;
        std::function<hotc::ParamContext(const ClassDef&)> make_ctx = [&](const ClassDef& c0)
        {
            hotc::ParamContext ctx = lib_ctx;
            ctx.memo = &param_memo;
            loop_timer.sub(15);
            ctx.script_fn = [&script_parent, &hook_of, &c0](const std::string& n) -> const Method*
            {
                int depth = 0;
                for (const ClassDef* d = &c0; d && depth < 64; d = script_parent(*d), ++depth)
                    for (const Method& m : d->methods)
                        if (m.name == n && !m.overrides_virtual && hook_of(m) == Hook::None)
                            return &m;
                return nullptr;
            };
            const std::string owner = c0.name == kModuleName ? std::string() : c0.name;
            ctx.writes = [&writes_of, owner](const Method& m) { return &writes_of(owner, m.written_name()); };
            ctx.writes_without = [&writes_without, owner](const Method& m, const std::string& callee)
            { return writes_without(owner, m.written_name(), callee); };
            ctx.for_class = ctx_of_class;
            return ctx;
        };
        ctx_of_class = [&](const ClassDef& c0) -> const hotc::ParamContext&
        {
            auto it = class_ctx.find(&c0);
            if (it == class_ctx.end())
                it = class_ctx.emplace(&c0, make_ctx(c0)).first;
            return it->second;
        };
        const hotc::ParamContext param_ctx = make_ctx(cd);
        loop_timer.sub(16);
        auto timed_use = [&](const Method& m, const std::string& n, const hotc::ParamContext& c)
        {
            const auto t0 = std::chrono::steady_clock::now();
            hotc::ParamUse u = hotc::analyze_param_use(m, n, c);
            loop_timer.t.step_ns[loop_timer.foreign ? 0 : 1][14] +=
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
            return u;
        };
        infer_const_in(cd, param_ctx.script_fn,
            [&](const Method& m)
            {
                return !m.is_virtual && !m.is_override && !m.overrides_virtual && !m.is_abstract && !m.is_async
                    && !m.raw && hook_of(m) == Hook::None;
            });
        loop_timer.sub(8);
        null_check_in(cd);
        loop_timer.sub(9);

        // ---- the C++ storage types. An override keeps the native types.
        for (Field& f : cd.fields)
        {
            f.type = field_type_or_fail(types, map, f);
            drop_weak_null_init(f);
        }
        for (Method& m : cd.methods)
        {
            if (m.overrides_virtual)
            {
                // An override keeps the native type. A parameter that matched through the handle
                // carriers keeps the native type in the slot. The body gets the handle of the script
                // type: the first line makes it with hot::bind.
                for (Param& p : m.params)
                {
                    if (p.weak)
                    { // the native parameter is the same weak_ptr type
                        p.type = weak_storage_or_fail(types, map, m.pos, p.type);
                        continue;
                    }
                    if (p.native_type.empty())
                        continue;
                    const hotc::ParamUse use = timed_use(m, p.name, param_ctx);
                    p.body_type = types.body_param(
                        p.script_type, use.mutated || use.aliased, use.rebound || use.aliased, use.stored);
                    // "in T" of a handle class binds the handle "$T", as the plain "T" does.
                    hotc::ast::TypeRef handle = p.type_tree;
                    handle.mode = hotc::ast::ParamMode::Plain;
                    p.bind_to = cpp_type_or_fail(types, map, m.pos,
                        p.mode != hotc::ast::ParamMode::Plain && p.mode != hotc::ast::ParamMode::ByVal && handle.handle ? hotc::ast::render(handle) : p.script_type,
                        hotc::TypeModel::StorageUse::Return);
                    p.type = p.native_type;
                }
                continue;
            }
            const Hook h = hook_of(m);
            if (h == Hook::OnReload)
            {
                m.params[0].type = "const hot::OldState&";
                m.ret = "void";
                continue;
            }
            if (h == Hook::Convert)
            { // the old value is a copy of the old field type
                m.params[0].type =
                    cpp_type_or_fail(types, map, m.pos, m.params[0].type, hotc::TypeModel::StorageUse::Return);
                m.ret = cpp_type_or_fail(types, map, m.pos, m.ret, hotc::TypeModel::StorageUse::Return);
                const std::string fname = m.name.substr(8);
                for (const Field& f : cd.fields)
                    if (f.name == fname && f.type != m.ret)
                        fail_at(map, m.pos,
                            "'" + m.name + "' must return the type of the field: '" + hotc::script_type_text(f.type)
                                + "'");
                continue;
            }
            // The parameter analysis (design 7.10.5) picks the form in the generation function.
            // The slot adapter and the thunk keep the form of param().
            for (Param& p : m.params)
            {
                if (p.weak)
                { // "[weak] T": the weak_ptr by value in the slot and in the body
                    p.type = weak_storage_or_fail(types, map, m.pos, p.type);
                    continue;
                }
                if (p.mode == hotc::ast::ParamMode::ByVal)
                { // "[byval] T x": a copy in the slot and in the body
                    p.type = param_type_or_fail(types, map, m.pos, p.type, false, p.value, true);
                    continue;
                }
                if (hotc::ast::is_ref_type(p.type))
                { // a "T&" parameter keeps its form
                    p.type = cpp_type_or_fail(
                        types, map, m.pos, p.type, hotc::TypeModel::StorageUse::Param); // a script class gives "storage(T)&"
                    continue;
                }
                const hotc::ParamUse use = timed_use(m, p.name, param_ctx);
                if (p.value && !types.value_object_shell(p.type).empty())
                { // "in Value<C>" of a value object: a reference to the object (HOT-159)
                    p.type = types.value_object_shell(p.type) + "&";
                    continue;
                }
                const std::string body =
                    types.body_param(p.type, use.mutated || use.aliased, use.rebound || use.aliased, use.stored);
                p.type = cpp_type_or_fail(types, map, m.pos, p.type, hotc::TypeModel::StorageUse::Param);
                if (body != p.type)
                    p.body_type = body;
            }
            for (Param& p : m.params)
                own_struct_in_to_ref(p, cd.name, types);
            if (m.ret_ref || hotc::ast::is_ref_return_text(m.ret))
            {
                m.ret = (m.ret_out ? "const " : "") + ret_type_or_fail(types, map, m.pos, hotc::ast::strip_ref_return_word(m.ret), m.ret_value) + "&";
                m.ret_ref = true;
            }
            else if (!m.ret.empty())
                m.ret = ret_type_or_fail(types, map, m.pos, m.ret, m.ret_value);
            // An "async" method returns the task of its value type (design: hot/runtime/task.h).
            if (m.is_async)
                m.ret = "hot::Task<" + (m.ret.empty() ? std::string("void") : m.ret) + ">";
        }

        loop_timer.sub(17);
        // A constructor has no slot and no generation function. A plain parameter has the one rule,
        // but a body that changes the parameter gets a copy: the parameter goes by value.
        for (hotc::ast::Ctor& c : cd.ctors)
        {
            Method probe;
            probe.params = c.params;
            probe.body = std::move(c.body);
            for (Param& p : c.params)
            {
                const bool plain = p.mode == hotc::ast::ParamMode::Plain && !p.weak && !hotc::ast::is_ref_type(p.type);
                std::string copy; // the by-value form, when the body changes the parameter
                if (plain)
                {
                    const hotc::ParamUse use = timed_use(probe, p.name, param_ctx);
                    const bool changed = use.mutated || use.aliased;
                    if (p.value && changed)
                        copy = value_storage_or_fail(types, map, c.pos, p.type);
                    else if (!p.value)
                        copy = types.body_param(p.type, changed, use.rebound || use.aliased, use.stored);
                }
                p.type = param_type_or_fail(types, map, c.pos, p.type, p.weak, p.value, p.mode == hotc::ast::ParamMode::ByVal);
                if (!copy.empty())
                    p.type = copy;
                own_struct_in_to_ref(p, cd.name, types);
            }
            c.body = std::move(probe.body);
        }

        loop_timer.sub(18);
        loop_timer.lap(3);
        // ---- slots: native virtuals first, then the script functions
        std::vector<Slot> slots;
        std::map<std::string, int> name_count;
        // A final method gets no slot: the shell cannot override it.
        for (const auto& nv : bi.virtuals)
            if (!nv.final_ && !nv.host)
                ++name_count[nv.name];
        std::set<std::string> used;
        for (const auto& nv : bi.virtuals)
        {
            if (nv.final_ || nv.host)
                continue;
            Slot s;
            s.nv = &nv;
            s.id = nv.name;
            if (name_count[nv.name] > 1)
            {
                std::string suf;
                for (const auto& p : nv.ptypes)
                    suf += mangle_type(p);
                s.id += "_" + (suf.empty() ? std::string("v") : suf);
            }
            for (int n = 2; used.count(s.id); ++n)
                s.id += std::to_string(n);
            used.insert(s.id);
            auto it = overrides.find(nv.key());
            if (it != overrides.end())
                s.impl = it->second;
            slots.push_back(s);
        }
        const size_t native_count = slots.size();
        std::map<std::string, const Method*> fn_by_name;
        for (const Method& m : cd.methods)
            if (!m.overrides_virtual && hook_of(m) == Hook::None)
                fn_by_name[m.name] = &m;
        // The slot number is computed: native_count + family_slot(depth, ordinal) (design 7.6). The
        // manifest lines of one class keep their order, so a number is stable over generations and in
        // each translation. Sibling classes share numbers (as C++ vtables do). A table has holes.
        // A removed function keeps its manifest entry and its number as a defunct slot.
        // An "override" of a script virtual uses the slot of the parent. It adds no entry.
        for (const Method& m : cd.methods)
        {
            if (m.overrides_virtual || m.is_override || hook_of(m) != Hook::None)
                continue;
            bool known = false;
            for (const auto& e : new_manifest)
                known |= e.cls == cn && e.fn == m.name;
            if (!known)
                new_manifest.push_back({cn, m.name, opt.gen});
        }
        std::vector<const ClassDef*> chain; // the class and its script parents, the root last
        for (const ClassDef* a = &cd; a && chain.size() < 64; a = script_parent(*a))
            chain.push_back(a);
        std::map<std::string, size_t> fam_index; // "Cls::fn" to the slot number
        size_t table_size = pinfo ? pinfo->table.size() : native_count;
        for (size_t depth = 0; depth < chain.size(); ++depth)
        {
            const ClassDef& c = *chain[chain.size() - 1 - depth];
            size_t ordinal = 0;
            for (const auto& e : new_manifest)
            {
                if (e.cls != c.name)
                    continue;
                const size_t idx = native_count + family_slot(depth, ordinal++);
                fam_index[e.cls + "::" + e.fn] = idx;
                if (e.cls != cn)
                    continue;
                Slot s;
                s.id = e.fn;
                auto fit = fn_by_name.find(e.fn);
                s.impl = fit == fn_by_name.end() ? nullptr : fit->second; // null: a defunct slot
                s.intro_gen = e.gen;
                s.index = static_cast<int>(idx);
                slots.push_back(s);
                table_size = std::max(table_size, idx + 1);
            }
        }
        // The function of each slot. A class with a script parent starts from the table of the
        // parent: the inherited functions and the overrides of the parent stay.
        // An entry names a member of a state struct: the state member is the slot function.
        // The prefix "hot_" is for the generated code (a script class name cannot have it). Thus
        // the name of the state struct never is a script class or the state struct of another class.
        // A native type name with the prefix is also improbable, unlike a native name such as "WolfState".
        const std::string S = hotc::state_struct_name(cn);
        const std::string shell = cn + "_Shell";
        std::vector<std::string> table(table_size);
        // Optimized AOT code: the entry is the text of a qualified member call. The members of the
        // script are "__b_" members of the shell. The native implementation is "__hot_base_" of the shell.
        const bool dsp = opt.aot_optimized;
        auto member_text = [&](const std::string& id) { return dsp ? shell + "::__b_" + id : S + "::" + id; };
        for (size_t i = 0; i < native_count; ++i)
            table[i] = !slots[i].impl && pinfo ? pinfo->table[i]
                : slots[i].impl                ? member_text(slots[i].id)
                : dsp                          ? shell + "::__hot_base_" + slots[i].id
                                               : S + "::__fwd_" + slots[i].id;
        if (pinfo)
            for (size_t i = native_count; i < pinfo->table.size() && i < table_size; ++i)
                table[i] = pinfo->table[i];
        for (size_t i = native_count; i < slots.size(); ++i)
        {
            const size_t at = slots[i].index >= 0 ? size_t(slots[i].index) : i;
            table[at] = slots[i].defunct() ? std::string("hot::StateBase::__removed") : member_text(slots[i].id);
        }
        // An "override" of a script virtual uses the slot of the parent: its member fills the entry.
        for (const Method& m : cd.methods)
            if (m.is_override && !m.overrides_virtual)
                table[fam_index.at(m.vslot_owner + "::" + m.name)] = member_text(m.name);
        ClassInfo info;
        info.table = table;
        info.overridden_natives = overridden_keys;

        // ---- lowering context
        RCtx base_cx = hotc::make_class_ctx(cd);
        base_cx.aot_optimized = opt.aot_optimized;
        base_cx.map = &map;
        base_cx.types = &types;
        wire_native_hooks(base_cx);
        // The unbound method group "C.M" (doc/lambdas.md, "Method groups"): a hot::MethodRef on
        // the slot of M, with the signature of the thunk of M. Optimized AOT code has no slot
        // table and no reload: a plain lambda calls the wrapper of M.
        if (!cd.is_value && !cd.iface_parent)
            base_cx.method_ref = [&](const Method& m) -> std::string
            {
                const std::string ret = m.ret.empty() ? std::string("void") : m.ret;
                if (opt.aot_optimized)
                {
                    std::string decl, args;
                    for (size_t i = 0; i < m.params.size(); ++i)
                    {
                        const std::string a = "__a" + std::to_string(i);
                        decl += ", " + name_in_type(m.params[i].type, a);
                        args += ", " + arg_expr(types, m.params[i].type, a);
                    }
                    return "[](" + shell + "* __r" + decl + ") -> " + ret + " { return " + P + m.name + "(__r" + args
                        + "); }";
                }
                std::string types;
                for (const Param& p : m.params)
                    types += ", " + p.type;
                return "hot::MethodRef<" + ret + "(" + B + "*" + types + "), " + shell + ", " + slot_id(m.name) + ">(GEN)";
            };
        for (const auto& en : sc.enums)
            base_cx.script_enums[en.name] = en.underlying.empty() ? std::string("int32_t") : en.underlying;
        for (const auto& d : sc.interfaces)
        {
            base_cx.script_interfaces.insert(d.name);
            base_cx.iface_defs[d.name] = &d;
        }
        for (const auto& sc_cls : sc.classes)
        {
            base_cx.script_classes.insert(sc_cls.name);
            base_cx.classes[sc_cls.name] = &sc_cls;
        }
        if (gen_new)
            new_ready.insert(cn);
        base_cx.new_classes = new_ready;
        if (par)
        {
            // A child sees the fields and the functions of its script parents.
            for (const ClassDef* a = par; a; a = script_parent(*a))
            {
                RCtx pc = hotc::make_class_ctx(*a);
                for (const auto& [n, t] : pc.field_type)
                    base_cx.field_type.emplace(n, t);
                base_cx.fns.insert(pc.fns.begin(), pc.fns.end());
            }
            base_cx.native_base = root.base;
            for (const auto& nv : bi.virtuals)
                base_cx.native_virtuals.insert(nv.name);
        }
        // A pure native method that the parent chain does not implement has no body for "base.M()".
        for (const auto& nv : bi.virtuals)
            if (nv.prot)
            {
                base_cx.protected_natives.insert(nv.name);
                base_cx.base_protected[nv.from].insert(nv.name);
            }
        if (!root.base.empty())
            base_cx.base_members[root.base] = bases.at(root.base).members;
        for (const std::string& n : root.interfaces)
            base_cx.base_members[n] = bases.at(n).members;
        for (const auto& nv : bi.virtuals)
            if (nv.pure && !nv.host && !(pinfo && pinfo->overridden_natives.count(nv.key())))
            {
                base_cx.abstract_natives[nv.name].insert(nv.ptypes.size());
                base_cx.base_abstract[nv.from][nv.name].insert(nv.ptypes.size());
            }
            else
            {
                base_cx.concrete_natives[nv.name].insert(nv.ptypes.size());
                base_cx.base_concrete[nv.from][nv.name].insert(nv.ptypes.size());
            }
        if (!root.base.empty())
            base_cx.native_members = bi.members;
        // "base.F()" names a base by the name F only. A name of the primary base keeps the
        // primary base. Else the first interface base with a virtual F gives the implementation.
        {
            std::set<std::string> primary_names;
            for (const auto& nv : bi.virtuals)
                if (nv.from == B)
                    primary_names.insert(nv.name);
            for (const auto& nv : bi.virtuals)
                if (nv.from != B && !primary_names.count(nv.name))
                    base_cx.interface_virtuals.emplace(nv.name, nv.from);
        }

        // A public class of this script in AOT code: the interface header gets a copy of the text
        // from here to the end of the state struct (TranslateResult::iface_header).
        const bool exported = opt.aot && cd.foreign_unit.empty() && !cd.is_private && cn != kModuleName;
        const size_t iface_begin = o.s.size(), iface_segs = o.segs.size();
        const int iface_lines = o.lines;
        const size_t flag_mark = flag_regs.size();
        o.w("\n// ---------------------------------------------------------------- class " + cn + "\n");
        if (!opt.aot_optimized)
        {
            o.w("// Slot numbers. Native virtuals come first, in the order of " + BL + ".\n");
            o.w("enum : unsigned {\n");
            for (size_t i = 0; i < slots.size(); ++i)
                o.w("    " + slot_id(slots[i].id) + " = "
                    + std::to_string(slots[i].index >= 0 ? size_t(slots[i].index) : i) + ",\n");
            o.w("    " + slot_id("COUNT") + " = " + std::to_string(table_size) + ",\n");
            o.w("};\n\n");
        }
        o.w("extern hot::ClassRecord " + cn + "_record;\n\n");
        // An importer of the header and the record of this TU use the one layout of the class.
        if (exported && !opt.aot_optimized)
            o.w("extern const hot::StateLayout " + cn + "_layout;\n\n");

        loop_timer.lap(4);
        loop_timer.sub(24);
        // ---- shell
        o.w("// The shell overrides every virtual of " + BL + ". Each stub reads one slot.\n");
        // A bare "this" used as a handle needs "shared_from_this" (design 7.10.1). A plain class
        // gets it from hot::PlainObject. A native base needs it in the shell.
        // The lowering of the bodies sets "handle_this". The base is added to this line then.
        bool handle_this = false;
        base_cx.handle_this = &handle_this;
        base_cx.format_lib = in.format_lib;
        base_cx.uses_format = &uses_format;
        base_cx.module_vars = module_vars;
        base_cx.foreign_vars = foreign_var_units;
        base_cx.in_module_init = cn == kModuleName;
        base_cx.free_fns = &fn_cls.statics;
        loop_timer.sub(32);
        lower_statics(cd, base_cx, false);
        loop_timer.sub(33);
        // Optimized AOT code: the fields are members of the shell. Each member has the lowered
        // initializer as a default member initializer, in the order of the declaration.
        // The member of the shell for an ordinary script function. The body of a ".cpp" script calls
        // the function by its own name, so that member has no prefix.
        // An operator of a ".cpp" script is a member "operator+=" of the shell, so the body can use it.
        auto body_member = [&](const Method& m)
        {
            if (opt.aot_optimized && m.raw && !m.op.empty())
                return hotc::cxx_member_name(m);
            return (opt.aot_optimized && !m.raw ? "__b_" : "") + m.name;
        };
        std::vector<std::string> field_inits(cd.fields.size());
        if (opt.aot_optimized)
            for (size_t fi = 0; fi < cd.fields.size(); ++fi)
            {
                Field& f = cd.fields[fi];
                RCtx fc = base_cx;
                fc.allow_this = false;
                fc.typed_init = !f.type.empty();
                fc.in_field_init = true;
                if (f.raw)
                    field_inits[fi] = f.raw_init; // a ".cpp" script: the text is already C++
                else if (f.value)
                {
                    hotc::lower_value_init(f.init, f.script_type, fc, g_diag);
                    if (!g_diag.items.empty())
                        throw TranslateAbort{};
                    field_inits[fi] = f.init ? hotc::ast::print(*f.init) : std::string();
                }
                else if (f.has_init && f.init)
                {
                    hotc::lower_expr(f.init, fc, g_diag, f.script_type);
                    if (!g_diag.items.empty())
                        throw TranslateAbort{};
                    field_inits[fi] = f.init ? hotc::ast::print(*f.init) : std::string();
                }
            }
        // Optimized AOT code: the shell is in the header, so the initializer runs in the TU of an importer.
        // There "hot_mod()" is the module of the importer. Use the forwarder of the owner unit.
        if (opt.aot_optimized && cn != kModuleName)
            for (const ClassDef& mc : sc.classes)
                if (mc.name == kModuleName && mc.foreign_unit.empty())
                    for (const Field& mf : mc.fields)
                        for (std::string& init : field_inits)
                        {
                            const std::string key = "hot_mod()->" + mf.name;
                            const std::string fn = "hot_mv_" + unit_symbol(opt.unit) + "__" + mf.name;
                            bool found = false;
                            for (size_t at = init.find(key); at != std::string::npos; at = init.find(key, at))
                            {
                                const size_t end = at + key.size();
                                if (end < init.size() && (std::isalnum((unsigned char)init[end]) || init[end] == '_'))
                                {
                                    at = end; // a longer name
                                    continue;
                                }
                                init.replace(at, key.size(), fn + "()");
                                at += fn.size();
                                found = true;
                            }
                            if (found)
                                o.w(mf.type + "& " + fn + "();\n"); // mf.type is the storage type already
                        }
        // A shell with script children is not final. The tag hot::ConstructChild builds the base
        // without the state: the shell of the child makes the state of the child (design 4.5).
        const bool parent_shell = has_children.count(cn) > 0;
        // In AOT code a public class can have a child in another unit: its shell is not final and
        // has the tag constructor. The shell has the same layout, so the shell hash does not change.
        const bool child_shell = parent_shell || (opt.aot && !cd.is_private && cn != kModuleName);
        const std::string shell_head = "struct " + shell + (child_shell && !cd.is_sealed ? "" : " final") + " : "
            + (par ? par->name + "_Shell" : BL + (opt.aot_optimized ? ", hot::ShellCore" : ", hot::ShellBase"));
        const size_t shell_head_end = o.s.size() + shell_head.size();
        o.w(shell_head + " {\n");
        // A ".cpp" script cannot write a cpp_prelude, but its shells get the texts of the prelude files.
        o.w(prelude_block(types.preludes(cn), shell, par ? par->name + "_Shell" : B, cn));
        // The script methods are members of the state struct. The friend line lets them call a protected
        // member of the native base through the shell.
        o.w("    friend struct " + S + ";\n");
        // The members of the shell map to the class line.
        // Optimized AOT code: the shell sets the record. Each shell runs the script destructor when
        // it is the shell of the class of the object, before its own fields die.
        const std::string own_init = opt.aot_optimized ? "hot::init_object(this, &" + cn + "_record);"
                                                       : "hot::init_state(this, &" + cn + "_record);";
        const std::string own_dtor = opt.aot_optimized ? "hot::finish_object(this, &" + cn + "_record);"
                                                       : "hot::destroy_state(this);";
        loop_timer.sub(25);
        if (par)
        {
            mapped("    template <class... A>\n    explicit " + shell
                    + "(hot::Construct, A&&... a)\n        : " + par->name
                    + "_Shell(hot::ConstructChild{}, std::forward<A>(a)...)\n    {\n        " + own_init
                    + "\n    }\n"
                    + (opt.aot_optimized ? "    ~" + shell + "() override { " + own_dtor + " }\n" : std::string()),
                cd.line, cd.pos);
            if (child_shell)
                mapped("    template <class... A>\n    explicit " + shell + "(hot::ConstructChild c, A&&... a) : "
                        + par->name + "_Shell(c, std::forward<A>(a)...)\n    {\n    }\n",
                    cd.line, cd.pos);
        }
        else if (piecewise)
        {
            // One tuple of arguments for each native base (see "piecewise"). The private constructor
            // with the tag __hot_pw unpacks the tuples with index sequences.
            std::vector<std::string> nbases{B};
            nbases.insert(nbases.end(), root.interfaces.begin(), root.interfaces.end());
            std::string tparams, isizes, fparams, targs, seqs, iparams, inits;
            for (size_t i = 0; i < nbases.size(); ++i)
            {
                const std::string n = std::to_string(i), sep = i ? ", " : "";
                tparams += sep + "class T" + n;
                isizes += ", std::size_t... I" + n;
                fparams += ", T" + n + "&& t" + n;
                targs += ", t" + n;
                seqs += ", std::make_index_sequence<std::tuple_size_v<std::remove_reference_t<T" + n + ">>>{}";
                iparams += ", std::index_sequence<I" + n + "...>";
                inits += sep + nbases[i] + "(std::get<I" + n + ">(t" + n + ")...)";
            }
            std::string text = "    struct __hot_pw {};\n    template <" + tparams + isizes + ">\n    " + shell
                + "(__hot_pw" + fparams + iparams + ") : " + inits + "\n    {\n    }\n";
            const std::string outer = "    template <" + tparams + ">\n    explicit " + shell;
            const std::string tail = ", const std::piecewise_construct_t&" + fparams + ") : " + shell + "(__hot_pw{}"
                + targs + seqs + ")\n    {\n";
            text += outer + "(hot::Construct" + tail + "        " + own_init + "\n    }\n    ~" + shell + "() override { "
                + own_dtor + " }\n";
            if (child_shell)
                text += outer + "(hot::ConstructChild" + tail + "    }\n";
            mapped(text, cd.line, cd.pos);
        }
        else
        {
            mapped("    template <class... A>\n    explicit " + shell + "(hot::Construct, A&&... a) : " + B
                    + "(std::forward<A>(a)...)\n    {\n        " + own_init + "\n    }\n    ~" + shell
                    + "() override { " + own_dtor + " }\n",
                cd.line, cd.pos);
            if (child_shell)
                mapped("    template <class... A>\n    explicit " + shell + "(hot::ConstructChild, A&&... a) : " + B
                        + "(std::forward<A>(a)...)\n    {\n    }\n",
                    cd.line, cd.pos);
        }
        // The operators of the class. Native code and C++ call the shell members. A member reads the
        // slot of the written operator, like the thunk does, so a reload changes the result. A
        // parameter "in Value<C>" is the object, as in the slot. The member of a compare operator or
        // of an operator that returns a value is const, like the member of a struct. The translator
        // adds "!=" for a written "==". A ".cpp" script has only the written operators. The member is
        // const when the C++ method is const.
        // Optimized AOT code has no slot, so this block adds no operator members. The body of the
        // operator is the member then (see body_member).
        loop_timer.sub(26);
        if (!opt.aot_optimized)
        {
            std::string ops;
            bool has_eq = false;
            for (const Method& m : cd.methods)
            {
                if (m.op.empty() || m.overrides_virtual)
                    continue;
                const std::string ret = m.ret.empty() ? std::string("void") : m.ret;
                const bool ref_ret = hotc::ast::is_ref_type(ret);
                const bool is_const = sc.is_cpp ? m.is_const : (hotc::is_compare_op_ident(m.name) || !ref_ret);
                std::string ps, as, sig_ps;
                for (const Param& p : m.params)
                {
                    // "in Value<C>" is "C_Shell&" in the slot: the member takes a const object, as in C++.
                    ps += (ps.empty() ? "" : ", ") + name_in_type(p.value ? "const " + p.type : p.type, p.name);
                    as += ", " + (p.value ? "const_cast<" + p.type + ">(" + p.name + ")" : arg_expr(types, p.type, p.name));
                    sig_ps += ", " + p.type;
                }
                ops += "    " + ret + " " + hotc::cxx_member_name(m) + "(" + ps + ")" + (is_const ? " const" : "")
                    + "\n    {\n        return hot::call<" + ret + "(" + B + "*" + sig_ps + ")>("
                    + (is_const ? "const_cast<" + shell + "*>(this)" : std::string("this")) + ", " + slot_id(m.name) + as
                    + ");\n    }\n";
                has_eq = has_eq || m.name == "op_eq";
            }
            if (has_eq && !sc.is_cpp)
                ops += "    bool operator!=(const " + cn + "& o) const { return !(*this == o); }\n";
            if (!ops.empty())
                mapped("\n" + ops, cd.line, cd.pos);
        }
        // Base calls: a native virtual that the script does not override. The root shell derives from
        // the native base, so it can call a protected implementation. The forwarder of the state
        // struct and the "base_" function of a parent shell call this public member.
        // A protected virtual that the script overrides has the member too: "base.M()" calls it.
        loop_timer.sub(27);
        for (size_t i = 0; i < native_count && !par; ++i)
        {
            if (slots[i].impl && !slots[i].nv->prot)
                continue;
            const NativeVirtual& nv = *slots[i].nv;
            std::string ps, as;
            for (size_t k = 0; k < nv.ptypes.size(); ++k)
            {
                ps += (k ? ", " : "") + nv.ptypes[k] + " a" + std::to_string(k);
                as += (k ? ", " : "") + arg_expr(types, nv.ptypes[k], "a" + std::to_string(k));
            }
            // A pure virtual method has no body to call: the base call is a trap (hot::abstract_called).
            std::string base_body = "return " + nv.from + "::" + nv.name + "(" + as + ");";
            if (nv.pure)
            {
                base_body.clear();
                for (size_t k = 0; k < nv.ptypes.size(); ++k)
                    base_body += "(void)a" + std::to_string(k) + "; ";
                base_body += "hot::abstract_called(\"" + cd.key_name() + "\", \"" + nv.name + "\");";
            }
            // The trap throws a ScriptError. So the trap function is never noexcept: the call of the
            // shell (hot::call with "true") catches the error and reports it.
            mapped("    HOT_NODEBUG " + nv.ret + " __hot_base_" + slots[i].id + "(" + ps + ")"
                    + (nv.is_const ? " const" : "") + (nv.no_except && !nv.pure ? " noexcept" : "") + "\n    {\n        "
                    + base_body + "\n    }\n",
                cd.line, cd.pos);
        }
        // Optimized AOT code: a shell overrides a native virtual with a direct call of the state
        // member. The root shell overrides all of them. A child shell overrides the ones that its
        // class overrides. The definitions come after the state struct (direct_defs).
        std::string direct_defs;
        loop_timer.sub(28);
        for (size_t i = 0; i < native_count && (!par || opt.aot_optimized); ++i)
        {
            // Optimized AOT code: a pure native method that the root does not override must still have
            // an override in the shell, or the shell stays abstract. The override is a trap.
            const bool pure_open = opt.aot_optimized && !par && !slots[i].impl && slots[i].nv->pure && !slots[i].nv->host;
            if ((par || opt.aot_optimized) && !slots[i].impl && !pure_open)
                continue;
            const NativeVirtual& nv = *slots[i].nv;
            if (pure_open)
            {
                std::string ps, voids;
                for (size_t k = 0; k < nv.ptypes.size(); ++k)
                {
                    ps += (k ? ", " : "") + nv.ptypes[k] + " a" + std::to_string(k);
                    voids += "(void)a" + std::to_string(k) + "; ";
                }
                // A noexcept method reports the error like hot::call with "true": it must not terminate.
                const std::string trap = "hot::abstract_called(\"" + cd.key_name() + "\", \"" + nv.name + "\");";
                const std::string self_arg = nv.is_const ? "const_cast<" + shell + "*>(this)" : "this";
                mapped("\n    " + nv.ret + " " + nv.name + "(" + ps + ")" + (nv.is_const ? " const" : "")
                        + (nv.no_except ? " noexcept" : "") + " override\n    {\n        " + voids
                        + (nv.no_except ? "return hot::call_direct<" + nv.ret + ", true>(" + self_arg + ", [&]() -> "
                                + nv.ret + " { " + trap + " });"
                                        : trap)
                        + "\n    }\n",
                    cd.line, cd.pos);
                continue;
            }
            std::vector<std::string> ps, sig = {B + "*"}, as;
            const std::string self_arg = nv.is_const ? "const_cast<" + shell + "*>(this)" : "this";
            for (size_t k = 0; k < nv.ptypes.size(); ++k)
            {
                ps.push_back(nv.ptypes[k] + " a" + std::to_string(k));
                sig.push_back(nv.ptypes[k]);
                as.push_back(arg_expr(types, nv.ptypes[k], "a" + std::to_string(k)));
            }
            const std::string quals = std::string(nv.is_const ? " const" : "") + (nv.no_except ? " noexcept" : "");
            if (opt.aot_optimized)
            {
                mapped("\n    " + nv.ret + " " + nv.name + "(" + str_join(ps, ", ") + ")" + quals + " override;\n",
                    cd.line, cd.pos);
                direct_defs += "auto " + shell + "::" + nv.name + "(" + str_join(ps, ", ") + ")" + quals + " -> " + nv.ret
                    + "\n{\n    return hot::call_direct<" + nv.ret + (nv.no_except ? ", true" : "") + ">(" + self_arg
                    + ", [&]() -> " + nv.ret + " { return " + self_arg + "->__b_" + slots[i].id + "("
                    + str_join(as, ", ") + "); });\n}\n\n";
                continue;
            }
            std::string text = "\n    " + nv.ret + " " + nv.name + "(" + str_join(ps, ", ") + ")"
                + (nv.is_const ? " const" : "") + (nv.no_except ? " noexcept" : "") + " override\n    {\n";
            text += "        return hot::call<" + nv.ret + "(" + str_join(sig, ", ") + ")" + (nv.no_except ? ", true" : "") + ">("
                + self_arg + ", "
                + slot_id(slots[i].id) + (as.empty() ? "" : ", " + str_join(as, ", ")) + ");\n    }\n";
            // The shell override maps to the class line, so a breakpoint on the function has one location.
            mapped(text, cd.line, cd.pos);
        }
        // Optimized AOT code: the fields and the bodies are members of the shell. A script virtual
        // function is a virtual member "__b_<m>". The first shell that declares it holds the
        // virtual function. A shell with an override of it overrides it too. A call goes through
        // the vtable of the shell, not through a slot.
        loop_timer.sub(29);
        if (opt.aot_optimized)
        {
            auto no_comma = [](const std::string& l) { return l.empty() ? l : l.substr(2); };
            auto param_types = [](const Method& m)
            {
                std::string r;
                for (const Param& p : m.params)
                    r += ", " + name_in_type(p.type, p.name);
                return r;
            };
            auto param_defaults = [&](const Method& m)
            {
                std::string r;
                for (const Param& p : m.params)
                    r += ", " + name_in_type(p.type, p.name) + default_arg(p, m.params, base_cx);
                return r;
            };
            auto body_types = [](const Method& m)
            {
                std::string r;
                for (const Param& p : m.params)
                    r += ", " + name_in_type(p.body_type.empty() ? p.type : p.body_type, p.name);
                return r;
            };
            // The fields, in the order of the declaration. The shells of the parents come first.
            for (size_t fi = 0; fi < cd.fields.size(); ++fi)
            {
                const Field& f = cd.fields[fi];
                const std::string& init = field_inits[fi];
                const bool c_array = f.raw && is_c_array_type(f.type);
                // A brace initializer is a list initialization. Other initializers use hot::field_init,
                // which accepts only a direct initialization (not a C-style cast).
                // An initializer that is a bare braced list cannot be a function argument.
                const auto field_value = [&](const Field& fld) {
                    if (fld.raw_brace_init)
                        return "hot::field_id_t<" + fld.type + ">" + init;
                    if (init.find_first_not_of(" \t") != std::string::npos && init[init.find_first_not_of(" \t")] == '{')
                        return "hot::field_id_t<" + fld.type + ">(" + init + ")";
                    return "hot::field_init<" + fld.type + ">(" + init + ")";
                };
                const std::string declarator = c_array || f.raw ? field_declarator(f.type, f.name) : f.type + " " + f.name;
                std::string value;
                if (c_array)
                    value = f.raw_brace_init ? init : "{}";
                else if (f.raw && init.find("__self") != std::string::npos)
                    value = "[this]() -> " + f.type + " { [[maybe_unused]] auto* __self = this; return "
                        + field_value(f) + "; }()";
                else
                    value = field_value(f);
                const std::string decl = "    " + declarator + " = " + value + ";\n";
                o.w(shell_line(f.line, f.pos));
                if (f.pos != 0)
                    o.name_segment(decl, 4 + (c_array ? split_c_array(f.type).first.size() : f.type.size()), f.name,
                        all_text, f.pos, f.name);
                o.w(decl);
                reset();
            }
            std::string members;
            for (const hotc::ast::Ctor& c : cd.ctors)
            {
                Method cm;
                cm.params = c.params;
                members += "    void __b_ctor(" + no_comma(body_types(cm)) + ");\n";
            }
            if (!cd.dtors.empty())
                members += "    void __b_dtor();\n";
            for (const Method& m : cd.methods)
            {
                if (hook_of(m) == Hook::Convert)
                    continue;
                if (m.overrides_virtual)
                {
                    const Slot* sl = nullptr;
                    for (const Slot& x : slots)
                        if (x.impl == &m)
                            sl = &x;
                    members += "    " + sl->nv->ret + " __b_" + sl->id + "(" + no_comma(param_types(m)) + ");\n";
                    continue;
                }
                const bool declares = !m.vslot_owner.empty() && m.vslot_owner == cn && !m.is_override;
                const bool is_override = !m.vslot_owner.empty() && m.is_override;
                // The body of a ".cpp" script calls the member directly, so the member has the defaults.
                members += "    " + std::string(declares ? "virtual " : "") + (m.ret.empty() ? std::string("void") : m.ret)
                    + " " + body_member(m) + "(" + no_comma(m.raw ? param_defaults(m) : param_types(m)) + ")"
                    + (m.raw && !m.op.empty() && m.is_const ? " const" : "") + (is_override ? " override" : "") + ";\n";
            }
            if (!members.empty())
                mapped("\n" + members, cd.line, cd.pos);
        }
        o.w("};\n\n");

        loop_timer.lap(5);
        // A class of an import ends after its shell (see below): the text from here is not kept.
        const size_t foreign_mark = o.s.size(), foreign_segs = o.segs.size();
        const int foreign_lines = o.lines;
        // ---- state struct and field table
        if (!opt.aot_optimized)
            o.w("// ---------------------------------------------------------------- state\n");
        info.S = S;
        auto param_decl = [](const Method& m)
        {
            std::string r;
            for (const Param& p : m.params)
                r += ", " + name_in_type(p.type, p.name);
            return r;
        };
        // The parameters of the generation function of a script function (design 7.10.5).
        auto body_decl = [](const Method& m)
        {
            std::string r;
            for (const Param& p : m.params)
                r += ", " + name_in_type(p.body_type.empty() ? p.type : p.body_type, p.name);
            return r;
        };
        // The same with the default values. Only the first declaration that the script calls has them.
        auto body_decl_def = [&](const Method& m)
        {
            std::string r;
            for (const Param& p : m.params)
                r += ", " + name_in_type(p.body_type.empty() ? p.type : p.body_type, p.name)
                    + default_arg(p, m.params, base_cx);
            return r;
        };
        auto param_decl_def = [&](const Method& m)
        {
            std::string r;
            for (const Param& p : m.params)
                r += ", " + name_in_type(p.type, p.name) + default_arg(p, m.params, base_cx);
            return r;
        };
        auto fn_ret = [](const Method& m) { return m.ret.empty() ? std::string("void") : m.ret; };
        // "var" on a field takes the type of the initializer, as "auto" does. The state struct
        // needs the type before the initializers are lowered, so the lowered text is kept here.
        std::map<std::string, std::string> var_field_inits;
        for (Field& f : cd.fields)
        {
            if (f.type != "var" || f.raw || f.value || !f.has_init || !f.init)
                continue;
            RCtx fc = base_cx;
            fc.allow_this = false;
            fc.typed_init = true;
            fc.in_field_init = true;
            hotc::lower_expr(f.init, fc, g_diag, f.script_type);
            if (!g_diag.items.empty())
                throw TranslateAbort{};
            const std::string init = f.init ? hotc::ast::print(*f.init) : std::string();
            f.type = "std::remove_cv_t<std::remove_reference_t<decltype(" + init + ")>>";
            var_field_inits[f.name] = init;
        }
        loop_timer.sub(15);
        // The text of a class of an import from here to the cut is dropped. The struct text has no other effect.
        const bool drop_text = !cd.foreign_unit.empty() && !cd.iface_parent;
        if (!opt.aot_optimized && !drop_text)
        {
        o.w("struct " + S + (pinfo ? " : " + pinfo->S : std::string()) + " {\n");
        // The runtime writes the owner shell into the first member of a root state struct.
        if (!pinfo)
            o.w("    hot::ShellBase* __hot_owner;\n");
        // The type aliases of the class body (see the aliases of the module).
        for (const hotc::ast::TypeAlias& a : cd.aliases)
            if (!a.resolved.empty())
                o.w("    using " + a.name + " = " + types.cpp_storage(a.resolved, hotc::TypeModel::StorageUse::Local) + ";\n");
        for (const Field& f : cd.fields)
        {
            // A C array type "int[2][3]" is written as "int name[2][3]".
            const bool c_array = f.raw && is_c_array_type(f.type);
            const std::string declarator = c_array || f.raw ? field_declarator(f.type, f.name) : f.type + " " + f.name;
            const std::string decl = "    " + declarator + ";\n";
            if (f.pos != 0)
                o.name_segment(decl, 4 + (c_array ? split_c_array(f.type).first.size() : f.type.size()), f.name,
                    all_text, f.pos, f.name);
            o.w(decl);
        }
        // The bodies of the class are members of the state struct. A debugger shows "this" with
        // the script fields. The generation functions call the members.
        {
            auto no_comma = [](const std::string& l) { return l.empty() ? l : l.substr(2); };
            std::string members;
            for (const hotc::ast::Ctor& c : cd.ctors)
            {
                Method cm;
                cm.params = c.params;
                members += "    void ctor(" + no_comma(body_decl(cm)) + ");\n";
            }
            if (!cd.dtors.empty())
                members += "    void dtor();\n";
            for (const Method& m : cd.methods)
            {
                if (hook_of(m) == Hook::Convert)
                    continue;
                if (m.overrides_virtual)
                {
                    const Slot* s = nullptr;
                    for (const Slot& x : slots)
                        if (x.impl == &m)
                            s = &x;
                    members += "    " + cpp_attr_text(m, false) + s->nv->ret + " " + s->id + "("
                        + no_comma(param_decl(m)) + ")" + cpp_attr_text(m, true) + ";\n";
                }
                else
                {
                    // The body of a ".cpp" script calls the member directly, so the member has the
                    // defaults. The definition of the member does not repeat them.
                    members += "    " + cpp_attr_text(m, false) + fn_ret(m) + " " + m.name + "("
                        + no_comma(m.raw ? param_decl_def(m) : param_decl(m)) + ")" + cpp_attr_text(m, true) + ";\n";
                }
            }
            // The origin of a ".cpp" coroutine: the promise of hot::Task takes it from the object
            // (hot/runtime/task.h). So the task pins the generation and the guard checks it.
            if (!opt.aot_optimized && std::any_of(cd.methods.begin(), cd.methods.end(),
                                          [](const Method& m) { return m.is_coroutine; }))
                members += "    static hot::detail::TaskOriginData hot_task_origin() { return {GEN, &hot_live, \""
                    + cd.name + "\"}; }\n";
            if (!members.empty())
                o.w("\n" + members);
            // Base forwarders: a native virtual that the script does not override. The slot names
            // the member, so no free function stands between the shell and the native code.
            for (size_t i = 0; i < native_count && !par; ++i)
            {
                const Slot& sl = slots[i];
                if (sl.impl)
                    continue;
                const NativeVirtual& nv = *sl.nv;
                std::string ps, as;
                for (size_t k = 0; k < nv.ptypes.size(); ++k)
                {
                    ps += (k ? ", " : "") + nv.ptypes[k] + " a" + std::to_string(k);
                    as += (k ? ", " : "") + arg_expr(types, nv.ptypes[k], "a" + std::to_string(k));
                }
                o.w("    // Not overridden: call the implementation of " + nv.from + ".\n");
                mapped("    HOT_NODEBUG " + nv.ret + " __fwd_" + sl.id + "(" + ps
                        + ")\n    {\n        return static_cast<" + shell + "*>(__hot_owner)->__hot_base_" + sl.id
                        + "(" + as + ");\n    }\n",
                    cd.line, cd.pos);
            }
        }
        o.w("};\n\n");
        }
        loop_timer.sub(10);
        // An interface parent from the header: the text from the slot numbers to here is in the header.
        if (from_header && cd.iface_parent)
        {
            o.s.resize(iface_begin);
            o.segs.resize(iface_segs);
            o.lines = iface_lines;
            reset();
        }
        if (exported)
        {
            const std::string gen = cd.ns.empty() ? std::string() : hotc::ast::gen_namespace(cd.ns);
            o.pieces.push_back({gen.empty() ? std::string() : "namespace " + gen + " {\n", iface_begin, o.s.size(),
                gen.empty() ? std::string() : "} // namespace " + gen + "\n"});
        }
        bool state_of_declared = false;
        std::map<std::string, std::string> init_texts; // the lowered initializers, for the init_hash column
        for (Field& f : cd.fields)
        {
            if (opt.aot_optimized)
                break;
            std::string init;
            const bool lowers = !f.raw && (f.value || (var_field_inits.count(f.name) == 0 && f.has_init && f.init));
            RCtx fc;
            if (lowers)
            {
                fc = base_cx;
                fc.allow_this = false;
                fc.typed_init = !f.type.empty();
                fc.in_field_init = true;
            }
            if (f.raw)
                init = f.raw_init; // a ".cpp" script: the text is already C++
            else if (f.value)
            {
                hotc::lower_value_init(f.init, f.script_type, fc, g_diag);
                if (!g_diag.items.empty())
                    throw TranslateAbort{};
                init = f.init ? hotc::ast::print(*f.init) : std::string();
            }
            else if (var_field_inits.count(f.name))
                init = var_field_inits[f.name];
            else if (f.has_init && f.init)
            {
                if (f.weak)
                    hotc::check_weak_new(f.init, fc, g_diag);
                hotc::lower_expr(f.init, fc, g_diag, f.script_type);
                if (!g_diag.items.empty())
                    throw TranslateAbort{};
                init = f.init ? hotc::ast::print(*f.init) : std::string();
            }
            declare_foreign_accessors(init);
            init_texts[f.name] = init;
            o.w(shell_line(f.line, f.pos));
            // A ".cpp" initializer can have a lambda that captures the shell ("[__self]"). The state block
            // starts with the owner, so the function finds the shell there. The lambda reads the state
            // at the time of the call, so the pointer "state" of the shell can be null now.
            const bool uses_self = f.raw && init.find("__self") != std::string::npos;
            if (uses_self && !state_of_declared)
            {
                o.w("HOT_HIDDEN " + S + "* state_of(" + shell + "* __self);\n");
                state_of_declared = true;
            }
            o.w("static void " + P + "init_" + f.name + (uses_self ? "(void* st, void* f) { " : "(void*, void* f) { ")
                + (uses_self ? "[[maybe_unused]] auto* __self = static_cast<" + shell + "*>(static_cast<" + S
                        + "*>(st)->__hot_owner); "
                             : std::string())
                + "using T = " + f.type + "; new (f) T"
                + (f.raw_brace_init ? init : init.empty() && f.raw && is_c_array_type(f.type) ? "{}" : "(" + init + ")")
                + "; }\n");
            reset();
        }
        // A convert hook of a field (design 4.7). The wrapper builds the new field from the old one.
        std::map<std::string, const Method*> converts; // by field name
        for (const Method& m : cd.methods)
            if (hook_of(m) == Hook::Convert)
                converts[m.name.substr(8)] = &m;
        for (const auto& [fname, m] : converts)
        {
            o.w(std::string(opt.aot_optimized ? "[[maybe_unused]] " : "") + "static " + m->ret + " " + P + m->name + "("
                + m->params[0].type + " " + m->params[0].name + ");\n");
            if (opt.aot_optimized)
                continue; // no reload: no hook wrapper
            mapped("static void " + P + m->name + "_hook(void* dst, const void* src)\n{\n    new (dst) " + m->ret + "("
                    + P + m->name + "(hot::convert_source<" + m->params[0].type + ">(src)));\n}\n",
                m->line, m->pos);
        }
        loop_timer.sub(11);
        if (opt.aot_optimized)
        {
            for (const Field& f : cd.fields)
                info.fields.insert(f.name);
            if (pinfo)
                info.fields.insert(pinfo->fields.begin(), pinfo->fields.end());
        }
        else
        {
        o.w("\n#if defined(__clang__)\n#pragma clang diagnostic push\n#pragma clang diagnostic ignored \"-Winvalid-offsetof\"\n#elif defined(__GNUC__)\n#pragma GCC diagnostic push\n#pragma GCC diagnostic ignored \"-Winvalid-offsetof\"\n#endif\n");
        o.w("static_assert(offsetof(" + S + ", __hot_owner) == 0, \"the owner pointer must be the first member\");\n");
        // The field table of a child has the rows of the parent first. "$S$" is the state struct.
        if (pinfo)
            info.rows = pinfo->rows;
        if (pinfo)
            info.fields = pinfo->fields;
        for (const Field& f : cd.fields)
        {
            info.fields.insert(f.name);
            const std::string T = f.type;
            const bool sub = types.is_script_value(T);
            std::string row = "    {\"" + f.name + "\", " + (f.alias.empty() ? "nullptr" : "\"" + f.alias + "\"") + ", "
                + field_key(T) + ", offsetof($S$, " + f.name + "), sizeof(" + T + "),\n     alignof(" + T
                + "), hot::" + (sub ? "value_field_flags" : "field_flags") + "<" + T + ">()"
                + (types.is_handle_value(f.script_type) ? " | hot::kNeverNull" : "") + ", " + P + "init_" + f.name
                + ", hot::move_field<" + T + ">, hot::field_destroyer<" + T + ">()";
            auto cv = converts.find(f.name);
            if (cv != converts.end())
                row += ", " + field_key(cv->second->params[0].type) + ", " + P + cv->second->name + "_hook";
            else
                row += ", nullptr, nullptr";
            // The last two members: the layout of a box field, and the copy function.
            std::string tag_tables;
            // A row without a tag leaves out the last member: FieldInfo::attributes is null then.
            const std::string tags = emit_field_tags(tag_tables, P, f);
            row += ", " + (sub ? "&" + T + "_layout" : std::string("nullptr")) + ", hot::field_copy<" + T + ">()"
                + (!f.attributes.empty() ? ", " + tags : opt.aot || !init_texts.count(f.name) ? "" : ", nullptr");
            // An AOT build has no reload, so it has no hash.
            if (!opt.aot && init_texts.count(f.name))
                row += ", " + std::to_string(token_hash(init_texts[f.name])) + "ull";
            o.w(tag_tables);
            info.rows.push_back(row + "},\n");
        }
        if (info.rows.empty())
        {
            o.w("static const hot::FieldInfo* const " + cn + "_fields = nullptr;\n");
        }
        else
        {
            o.w("static const hot::FieldInfo " + cn + "_fields[] = {\n");
            for (std::string row : info.rows)
            {
                const size_t at = row.find("$S$");
                if (at != std::string::npos)
                    row.replace(at, 3, S);
                o.w(row);
            }
            o.w("};\n");
        }
        o.w("#if defined(__clang__)\n#pragma clang diagnostic pop\n#elif defined(__GNUC__)\n#pragma GCC diagnostic pop\n#endif\n\n");
        // The properties with tags: the thunks come after the declarations of the accessors.
        std::string prop_rows;
        size_t prop_count = 0;
        for (const hotc::ast::Property& pr : cd.props)
        {
            // Optimized AOT code has no layout, so it has no property table and no thunks.
            if (pr.attributes.empty() || pr.is_static || !pr.has_get || !pr.has_set || opt.aot_optimized)
                continue;
            std::string tables;
            const std::string tags = emit_tag_table(tables, P + "pattrs_" + pr.name, pr.attributes);
            o.w(tables);
            o.w("static void " + P + "pget_" + pr.name + "(hot::ShellBase*, void*);\n");
            o.w("static void " + P + "pset_" + pr.name + "(hot::ShellBase*, const void*);\n");
            prop_rows += "    {\"" + pr.name + "\", " + field_key(pr.type) + ", " + P + "pget_" + pr.name + ", " + P
                + "pset_" + pr.name + ", " + tags + "},\n";
            ++prop_count;
        }
        if (prop_count)
            o.w("static const hot::PropertyInfo " + cn + "_props[] = {\n" + prop_rows + "};\n");
        if (!from_header) // the owner unit has the layout of an interface parent
        o.w(std::string(exported ? "" : "[[maybe_unused]] static ") + "const hot::StateLayout " + cn + "_layout = {\n    \"" + S
            + "\", sizeof(" + S + "), alignof(" + S + "), " + std::to_string(info.rows.size()) + ", " + cn + "_fields, true"
            + (prop_count ? ", " + cn + "_props, " + std::to_string(prop_count) : std::string()) + ",\n};\n\n");
        }

        loop_timer.sub(12);
        // ---- generation functions
        o.w("// ------------------------------------------------- generation functions\n");
        if (!opt.aot_optimized)
            o.w("HOT_HIDDEN " + S + "* state_of(" + shell + "* __self)\n{\n    return static_cast<" + S
                + "*>(__self->state);\n}\n\n");
        if (!direct_defs.empty() && !from_header) // the owner unit defines the members of the header shell
        {
            o.w("// Direct dispatch of optimized AOT code: the shell calls the state member, no slot.\n");
            mapped(direct_defs, cd.line, cd.pos);
        }

        auto type_list = [](const Method& m)
        {
            std::string r;
            for (const Param& p : m.params)
                r += ", " + p.type;
            return r;
        };
        auto arg_list = [&types](const Method& m)
        {
            std::string r;
            for (const Param& p : m.params)
                r += ", " + arg_expr(types, p.type, p.name);
            return r;
        };

        loop_timer.sub(13);
        loop_timer.lap(6);
        // ---- the interface of a class of an import. The owner unit holds the record, the state, the
        // slot table and the bodies. The importer gets the slot numbers, the shell and functions with
        // the names of the local forms: a method is a slot call, a field is hot::field, "new" is
        // hot::construct. The slot numbers come from the shared slot manifest (slots_in).
        // An interface parent keeps the state and the chain of the class, and gets the field access
        // of the interface. Its bodies forward to the owner unit (emit_body).
        // Optimized AOT code: a field is a member of the shell in the header.
        if (cd.iface_parent)
            for (const Field& f : cd.fields)
            {
                const std::string t = types.cpp_storage(f.type, hotc::TypeModel::StorageUse::Field);
                if (opt.aot_optimized)
                    // f.type is the storage type of the shell member already. A second mapping wraps a weak handle again.
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + f.type + "& " + P + "fld_" + f.name + "(" + shell
                        + "* __s)\n{\n    return __s->" + f.name + ";\n}\n");
                else
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + t + "& " + P + "fld_" + f.name
                        + "(hot::ShellBase* __s)\n{\n    static hot::FieldSite __site;\n    return hot::field<" + t
                        + ">(__s, __site, \"" + f.name + "\");\n}\n");
            }
        const size_t thunk_mark = thunk_regs.size();
        // The base for shared_from_this of the shell (see the use after the bodies), or an empty text.
        auto shared_this_base = [&](bool shares) -> std::string
        {
            const std::string storage = types.cpp_storage("$" + cn, hotc::TypeModel::StorageUse::Local);
            const bool placeholder = storage.rfind("std::shared_ptr<", 0) == 0;
            const bool cross_child = par && par->foreign_unit != cd.foreign_unit && !sc.is_cpp;
            if (!shares || (par && !cross_child) || root.base.empty() || from_header
                || !(placeholder || storage.rfind("std::shared_ptr<", 0) == 0))
                return {};
            return !par ? std::string(placeholder ? ", std::" : ", std::") + "enable_shared_from_this<" + shell + ">"
                        : ", hot::share_this_base<" + par->name + "_Shell, " + shell + ">";
        };
        loop_timer.sub(30);
        if (!cd.foreign_unit.empty() && !cd.iface_parent)
        {
            o.s.resize(from_header ? iface_begin : foreign_mark);
            o.segs.resize(from_header ? iface_segs : foreign_segs);
            // The copy of the shell has the base of the owner unit: the same layout in each unit.
            // The insert comes after the cut: the cut position is after the shell.
            if (const std::string b = shared_this_base(cd.bare_this || unit_parents.count(cn)); !b.empty() && shell_head_end < o.s.size())
                o.insert(shell_head_end, b);
            o.lines = from_header ? iface_lines : foreign_lines;
            reset();
            o.w("// ---------------------------------------------------------------- interface of " + cn + " (unit "
                + esc(cd.foreign_unit) + ")\n");
            auto fwd_args = [&forward_head](const std::vector<Param>& ps)
            {
                std::string r;
                for (const Param& p : ps)
                    r += ", " + forward_head() + "<decltype(" + p.name + ")>(" + p.name + ")";
                return r;
            };
            // Optimized AOT code: a method is a member of the shell in the header. The owner unit
            // defines it. A call of a virtual member goes through the vtable, as a slot call does.
            for (const Method& m : cd.methods)
                if (!m.overrides_virtual && hook_of(m) != Hook::Convert && opt.aot_optimized)
                {
                    std::string as;
                    for (const Param& p : m.params)
                        as += (as.empty() ? "" : ", ") + arg_expr(types, p.type, p.name);
                    for (const std::string& sfx : {std::string(), std::string("_virt")})
                        if (sfx.empty() || (m.vslot_owner == cn && !m.is_override))
                            o.w("[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.name + sfx + "(" + shell
                                + "* __self" + param_decl_def(m) + ")\n{\n    return __self->" + body_member(m) + "(" + as
                                + ");\n}\n");
                }
                else if (!m.overrides_virtual && hook_of(m) != Hook::Convert)
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.name + "(" + shell + "* __self"
                        + param_decl_def(m) + ")\n{\n    return hot::call_script<" + fn_ret(m) + "(" + B + "*" + type_list(m)
                        + ")>(__self, " + slot_id(m.name) + fwd_args(m.params) + ");\n}\n");
            loop_timer.sub(34);
            // The forwarders of an overload group (gap G17), as in the class of the unit.
            for (const Method& m : cd.methods)
                if (!m.src_name.empty() && !m.is_override && !m.overrides_virtual && hook_of(m) == Hook::None)
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.src_name + "(" + shell
                        + "* __self" + param_decl_def(m) + ")\n{\n    return " + P + m.name + "(__self"
                        + fwd_args(m.params) + ");\n}\n");
            loop_timer.sub(35);
            // The "base." forwarders of an overload group (gap G17): "<C>__<name>__ovbase". They
            // call the implementation that C sees, with a direct call. They cover the overloads
            // of C and of its script parents.
            {
                std::set<std::string> seen;
                for (const ClassDef* a = &cd; a; a = script_parent(*a))
                    for (const Method& m : a->methods)
                        if (!m.src_name.empty() && !m.overrides_virtual && hook_of(m) == Hook::None
                            && seen.insert(m.name).second)
                            o.w("[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.src_name + "__ovbase("
                                + shell + "* __self" + param_decl_def(m) + ")\n{\n    return " + a->name + "__" + m.name
                                + "(__self" + fwd_args(m.params) + ");\n}\n");
            }
            loop_timer.sub(36);
            for (const Field& f : cd.fields)
            {
                const std::string t = types.cpp_storage(f.type, hotc::TypeModel::StorageUse::Field);
                if (opt.aot_optimized)
                    // f.type is the storage type of the shell member already. A second mapping wraps a weak handle again.
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + f.type + "& " + P + "fld_" + f.name + "(" + shell
                        + "* __s)\n{\n    return __s->" + f.name + ";\n}\n");
                else
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + t + "& " + P + "fld_" + f.name
                        + "(hot::ShellBase* __s)\n{\n    static hot::FieldSite __site;\n    return hot::field<" + t
                        + ">(__s, __site, \"" + f.name + "\");\n}\n");
            }
            loop_timer.sub(37);
            std::vector<std::vector<Param>> overloads;
            for (const hotc::ast::Ctor& k : cd.ctors)
                overloads.push_back(k.params);
            if (overloads.empty())
                overloads.emplace_back();
            // HOT-159: a value object of this class is built in the memory of this unit by the owner unit.
            const bool value_able = !cd.is_value && !types.is_script_interface(cn)
                && !cd.is_abstract;
            bool value_dflt = false;
            for (const std::vector<Param>& ps : overloads)
            {
                value_dflt = value_dflt || std::all_of(ps.begin(), ps.end(), [](const Param& p) { return p.def != nullptr; });
                std::string decl, ptypes;
                for (const Param& p : ps)
                {
                    decl += std::string(decl.empty() ? "" : ", ") + name_in_type(p.type, p.name) + default_arg(p, ps, base_cx);
                    ptypes += ", " + p.type;
                }
                // Optimized AOT code: "new" calls the forwarder that the owner unit exports.
                if (opt.aot_optimized)
                {
                    std::string nodef, as;
                    for (const Param& p : ps)
                    {
                        nodef += std::string(nodef.empty() ? "" : ", ") + name_in_type(p.type, p.name);
                        as += std::string(as.empty() ? "" : ", ") + arg_expr(types, p.type, p.name);
                    }
                    const std::string fn = "hot_fn_" + unit_symbol(cd.foreign_unit) + "__" + P;
                    o.w(shell + "* " + fn + "new(" + nodef + ");\n");
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + shell + "* " + P + "new(" + decl + ")\n{\n    return " + fn
                        + "new(" + as + ");\n}\n");
                    // An imported class: the owner unit builds the object, so the handle comes after it.
                    o.w("template <class __H>\n[[maybe_unused]] HOT_HIDDEN static __H " + P + "new_as(" + decl
                        + ")\n{\n    return __H(" + fn + "new(" + as + "));\n}\n");
                    o.w("std::shared_ptr<" + shell + "> " + fn + "new_shared(" + nodef + ");\n");
                    o.w("[[maybe_unused]] HOT_HIDDEN static std::shared_ptr<" + shell + "> " + P + "new_shared(" + decl
                        + ")\n{\n    return " + fn + "new_shared(" + as + ");\n}\n");
                    if (value_able)
                    {
                        o.w(shell + "* " + fn + "build_value(void* __mem" + (nodef.empty() ? "" : ", " + nodef) + ");\n");
                        o.w("[[maybe_unused]] HOT_HIDDEN static " + shell + "* " + P + "build_value(void* __mem"
                            + (decl.empty() ? "" : ", " + decl) + ")\n{\n    return " + fn + "build_value(__mem"
                            + (as.empty() ? "" : ", " + as) + ");\n}\n");
                    }
                    continue;
                }
                if (value_able)
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + shell + "* " + P + "build_value(void* __mem"
                        + (decl.empty() ? "" : ", " + decl) + ")\n{\n    return hot::construct_at<" + shell + ptypes
                        + ">(__mem, hot::class_ref(\"" + cd.key_name() + "\")" + fwd_args(ps) + ");\n}\n");
                const std::string make = "hot::construct<" + shell + ptypes + ">(hot::class_ref(\"" + cd.key_name()
                    + "\")" + fwd_args(ps) + ")";
                o.w("[[maybe_unused]] HOT_HIDDEN static " + shell + "* " + P + "new(" + decl + ")\n{\n    return " + make
                    + ";\n}\n");
                o.w("template <class __H>\n[[maybe_unused]] HOT_HIDDEN static __H " + P + "new_as(" + decl
                    + ")\n{\n    return __H(" + make + ");\n}\n");
                o.w("[[maybe_unused]] HOT_HIDDEN static std::shared_ptr<" + shell + "> " + P + "new_shared(" + decl
                    + ")\n{\n    return std::shared_ptr<" + shell + ">(" + make + ");\n}\n");
            }
            if (value_able) // as for a class of this unit
                o.w(value_builders(P));
            o.w("\n");
            if (!cd.ns.empty())
                o.w("} // namespace " + hotc::ast::gen_namespace(cd.ns) + "\n");
            if (value_able && value_dflt)
            {
                const std::string q = cd.ns.empty() ? shell : hotc::ast::gen_namespace(cd.ns) + "::" + shell;
                const std::string fq = cd.ns.empty() ? P : hotc::ast::gen_namespace(cd.ns) + "::" + P;
                o.w("template <> struct hot::value_default<" + q + ">\n{\n    static " + q + "* build(void* __mem) { return "
                    + fq + "build_value(__mem); }\n};\n\n");
            }
            loop_timer.sub(31);
            reset();
            // A child in the same import needs the data of this class for its own parent link.
            // The later steps of the loop fill the same data. This branch does not reach them.
            info.ctor_entry = has_ctor || (pinfo && !pinfo->ctor_entry.empty()) ? P + "ctor_chain" : std::string();
            if (has_ctor)
                for (const hotc::ast::Ctor& k : cd.ctors)
                    info.ctor_arities.insert(k.params.size());
            else
                info.ctor_arities.insert(0);
            info.dtor_chain = has_dtor || (pinfo && pinfo->dtor_chain);
            for (const Method& m : cd.methods)
                if (!opt.aot_optimized && hook_of(m) == Hook::OnReload)
                    info.on_reload = P + "onReload_hook";
            if (info.on_reload.empty() && pinfo)
                info.on_reload = pinfo->on_reload;
            infos[cn] = std::move(info);
            continue;
        }

        // forward declarations of the script functions
        for (const Method& m : cd.methods)
            if (!m.overrides_virtual && hook_of(m) != Hook::Convert)
            {
                const std::string decl = "[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.name + "("
                    + shell + "* __self" + body_decl_def(m) + ");\n";
                o.head_segments(decl, P + m.name, m, all_text);
                o.w(decl);
            }
        o.w("\n");
        // The thunks of the properties with tags (PropertyInfo). The shell is the shell of this class.
        for (const hotc::ast::Property& pr : cd.props)
        {
            // Optimized AOT code has no layout, so it has no property table and no thunks.
            if (pr.attributes.empty() || pr.is_static || !pr.has_get || !pr.has_set || opt.aot_optimized)
                continue;
            o.w("static void " + P + "pget_" + pr.name + "(hot::ShellBase* __s, void* hot_out)\n{\n    *static_cast<"
                + pr.type + "*>(hot_out) = " + P + "get_" + pr.name + "(static_cast<" + shell + "*>(__s));\n}\n");
            o.w("static void " + P + "pset_" + pr.name + "(hot::ShellBase* __s, const void* hot_in)\n{\n    " + P
                + "set_" + pr.name + "(static_cast<" + shell + "*>(__s), *static_cast<const " + pr.type
                + "*>(hot_in));\n}\n\n");
        }
        // A script virtual function (design 7.6). A call reads the slot of the class of the object.
        for (const Method& m : cd.methods)
        {
            if (m.vslot_owner != cn || m.is_override)
                continue;
            if (opt.aot_optimized)
            {
                // The shell holds the virtual function "__b_<m>".
                std::string as;
                for (const Param& p : m.params)
                    as += (as.empty() ? "" : ", ") + arg_expr(types, p.type, p.name);
                o.w("[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.name + "_virt(" + shell + "* __self"
                    + param_decl(m) + ")\n{\n    return __self->" + body_member(m) + "(" + as + ");\n}\n\n");
                continue;
            }
            o.w("[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.name + "_virt(" + shell + "* __self"
                + param_decl(m) + ")\n{\n    return hot::call_script<" + fn_ret(m) + "(" + B + "*" + type_list(m)
                + ")>(__self, " + slot_id(m.name) + arg_list(m) + ");\n}\n\n");
        }
        // The forwarders of an overload group (gap G17): one C++ overload of the written name for
        // each member. C++ selects the member by the argument types. A virtual member forwards
        // to its dispatcher, so the call reads the slot.
        for (const Method& m : cd.methods)
        {
            if (m.src_name.empty() || m.is_override || m.overrides_virtual || hook_of(m) != Hook::None)
                continue;
            std::string as;
            for (const Param& p : m.params)
                as += ", " + forward_head() + "<decltype(" + p.name + ")>(" + p.name + ")";
            o.w("[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.src_name + "(" + shell + "* __self"
                + param_decl_def(m) + ")\n{\n    return " + P + m.name + (m.vslot_owner == cn ? "_virt" : "")
                + "(__self" + as + ");\n}\n\n");
        }
        // The "base." forwarders of an overload group (gap G17): "<C>__<name>__ovbase". They
        // call the implementation that C sees, with a direct call. They cover the overloads
        // of C and of its script parents.
        {
            std::set<std::string> seen;
            for (const ClassDef* a = &cd; a; a = script_parent(*a))
                for (const Method& m : a->methods)
                {
                    if (m.src_name.empty() || m.overrides_virtual || hook_of(m) != Hook::None || !seen.insert(m.name).second)
                        continue;
                    std::string as;
                    for (const Param& p : m.params)
                        as += ", " + forward_head() + "<decltype(" + p.name + ")>(" + p.name + ")";
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + fn_ret(m) + " " + P + m.src_name + "__ovbase(" + shell
                        + "* __self" + param_decl_def(m) + ")\n{\n    return " + a->name + "__" + m.name + "(__self" + as
                        + ");\n}\n\n");
                }
        }

        // The constructors (design 7.3). A constructor body is not a slot. A "new" function
        // builds the shell in the module that made the class, then runs the body here. Each
        // overload gets C++ overloads of the same functions, and C++ selects one by the argument
        // types. A class without a constructor has one overload without parameters and body.
        std::vector<Method> ctor_ms(has_ctor ? cd.ctors.size() : 1);
        for (size_t k = 0; has_ctor && k < cd.ctors.size(); ++k)
        {
            ctor_ms[k].name = cn;
            ctor_ms[k].params = cd.ctors[k].params;
            ctor_ms[k].pos = cd.ctors[k].pos;
            ctor_ms[k].line = cd.ctors[k].line;
            ctor_ms[k].end_line = cd.ctors[k].end_line;
            o.w("[[maybe_unused]] HOT_HIDDEN static void " + P + "ctor(" + shell + "* __self" + param_decl(ctor_ms[k])
                + ");\n");
        }
        // The default overload has the fewest parameters. The factory of the engine uses it.
        size_t dflt = 0;
        for (size_t k = 1; k < ctor_ms.size(); ++k)
            if (ctor_ms[k].params.size() < ctor_ms[dflt].params.size())
                dflt = k;
        // The default arguments of an overload. A "T&" parameter needs a variable.
        auto default_args = [&](const Method& m, std::string& locals)
        {
            bool vars = false;
            for (const Param& p : m.params)
                vars = vars || hotc::ast::is_ref_type(p.type);
            std::string r;
            for (size_t i = 0; i < m.params.size(); ++i)
            {
                const Param& p = m.params[i];
                const std::string v = "hot_a" + std::to_string(i);
                // The value of the factory is the default value of the parameter, if it has one.
                std::string init = "std::decay_t<" + p.type + ">()";
                if (p.def)
                {
                    const std::string d = default_arg(p, m.params, base_cx);
                    if (!d.empty())
                        init = d.substr(3);
                }
                if (vars)
                    locals += "    std::decay_t<" + p.type + "> " + v + " = " + init + ";\n";
                r += (i ? ", " : "") + (vars ? arg_expr(types, p.type, v) : init);
            }
            return r;
        };
        if (has_dtor)
            o.w("[[maybe_unused]] HOT_HIDDEN static void " + P + "dtor(" + shell + "* __self);\n");
        // The function that runs the constructors: the constructor of the parent first.
        const bool has_entry = has_ctor || (pinfo && !pinfo->ctor_entry.empty());
        const std::string entry = has_entry ? P + "ctor_chain" : std::string();
        info.ctor_entry = entry;
        // HOT-159: a class that can be a value object gets "build_value" and CtorEntry::make_at, so
        // an importer can build it in its own memory too. The test does not depend on the meaning of a
        // plain class name: an importer can have the other meaning.
        const bool value_able = !cd.is_value && !types.is_script_interface(cn)
            && !cd.is_abstract && !cd.iface_parent;
        for (const Method& m : ctor_ms)
            info.ctor_arities.insert(m.params.size());
        // The key type of overload k: the tuple of the native base arguments.
        auto sa_name = [&](size_t k) { return cn + "_SuperArgs" + (k ? "_" + std::to_string(k) : std::string()); };
        if (gen_new)
        {
            for (size_t k = 0; k < ctor_ms.size(); ++k)
            {
                const Method& cm = ctor_ms[k];
                const hotc::ast::Ctor* ctor = has_ctor ? &cd.ctors[k] : nullptr;
                // A "&&" parameter is a const reference in the plan: the plan only reads it. A "T&"
                // parameter stays a reference, and "base(x)" with the name of such a parameter or
                // "base(*p)" binds the parent parameter to the lvalue of the child (std::ref).
                std::string pd, pd_unused, names, declvals;
                for (size_t i = 0; i < cm.params.size(); ++i)
                {
                    const Param& p = cm.params[i];
                    const std::string n = norm(p.type);
                    const bool by_ref = n.size() > 2 && n.compare(n.size() - 2, 2, "&&") == 0;
                    const std::string decl =
                        name_in_type(by_ref ? "const std::remove_reference_t<" + p.type + ">&" : p.type, p.name);
                    pd += (i ? ", " : "") + decl;
                    pd_unused += (i ? ", [[maybe_unused]] " : "[[maybe_unused]] ") + decl;
                    names += (i ? ", " : "") + p.name;
                    declvals += (i ? ", " : "") + ("std::declval<" + p.type + ">()");
                }
                const std::string ctor_fwd = arg_list(cm);
                std::string sup_text;
                const bool has_base_call = ctor && ctor->has_base_call;
                const int sup_line = ctor ? ctor->line : cd.line;
                if (has_base_call && ctor->raw)
                    sup_text = ctor->raw_base_args;
                // The lowered text of the arguments of one base initializer.
                auto lower_args = [&](std::vector<ExprP>& args)
                {
                    RCtx fc = base_cx;
                    fc.allow_this = false;
                    fc.where = cd.key_name() + "::" + last_component(cd.key_name());
                    hotc::add_params(fc, cm.params);
                    std::vector<std::string> parts;
                    for (ExprP& a : args)
                    {
                        // The bare name of a "T&" parameter of this constructor binds by reference.
                        bool bind_ref = false;
                        if (const auto* nm = std::get_if<hotc::ast::NameExpr>(&a->v); nm && nm->parts.size() == 1)
                            for (const Param& p : cm.params)
                                bind_ref = bind_ref || (p.name == nm->parts[0] && hotc::ast::is_ref_type(p.type));
                        // "*p" of a borrowed pointer is a reference to the pointee: it binds by reference too.
                        if (const auto* un = std::get_if<hotc::ast::UnaryExpr>(&a->v);
                            un && !un->postfix && un->op == "*")
                            bind_ref = true;
                        hotc::lower_base_arg(a, fc, g_diag);
                        if (!g_diag.items.empty())
                            throw TranslateAbort{};
                        parts.push_back(bind_ref ? "std::ref(" + hotc::ast::print(*a) + ")" : hotc::ast::print(*a));
                    }
                    return str_join(parts, ", ");
                };
                if (has_base_call && !ctor->raw)
                    sup_text = lower_args(cd.ctors[k].base_args);
                else if (!has_base_call && !ctor_args.empty())
                    sup_text = ctor_args.substr(2);
                // The tuple of the native base arguments. With "piecewise": std::piecewise_construct,
                // then one tuple for each native base. "later(i)" gives the tuple of the later base i.
                auto first_tuple = [&](const std::string& primary, const std::function<std::string(size_t)>& later)
                {
                    if (!piecewise)
                        return "std::make_tuple(" + primary + ")";
                    std::string t = "std::make_tuple(std::piecewise_construct, std::make_tuple(" + primary + ")";
                    for (size_t i = 0; i < root.interfaces.size(); ++i)
                        t += ", " + later(i);
                    return t + ")";
                };
                // The plan of a construction evaluates each "base(...)" argument of the chain one
                // time. "first" is the tuple of the native base arguments. "second" is the chain: a
                // pair of the constructor arguments of the parent and the chain of the parent. The
                // chain of a root is an empty tuple.
                // Each line of the plan and of the chain maps to the line of the constructor.
                std::string plan_text;
                if (!par)
                {
                    auto later = [&](size_t i)
                    {
                        if (ctor)
                            for (hotc::ast::Ctor::BaseInit& b : cd.ctors[k].base_inits)
                                if (!b.type.empty() && hotc::ast::render(b.type) == root.interfaces[i])
                                    return "std::make_tuple(" + lower_args(b.exprs) + ")";
                        return std::string("std::make_tuple()");
                    };
                    plan_text += "[[maybe_unused]] HOT_HIDDEN static auto " + P + "super_args(" + pd_unused
                        + ")\n{\n    return " + first_tuple(sup_text, later) + ";\n}\n";
                    plan_text += "HOT_HIDDEN static auto " + P + "plan(" + pd + ")\n{\n    return std::make_pair(" + P
                        + "super_args(" + names + "), std::tuple<>());\n}\n";
                }
                else
                {
                    // The base arguments come from the plan of the parent, or from the name of this
                    // class when no class of the chain calls "base(...)" with arguments.
                    const bool own_base = (has_base_call ? (ctor->raw ? ctor->raw_base_args.size() : ctor->base_args.size()) : 0) == 0
                        && !root_super;
                    plan_text += "HOT_HIDDEN static auto " + P + "plan(" + pd + ")\n{\n    auto __up = std::make_tuple("
                        + (has_base_call ? sup_text : std::string())
                        + ");\n    auto __pp = std::apply([](auto&... x) { return " + PP
                        + "plan(x...); }, __up);\n    return std::make_pair("
                        + (own_base
                                ? first_tuple(ctor_args.empty() ? std::string() : ctor_args.substr(2),
                                      [](size_t i) { return "std::get<" + std::to_string(i + 2) + ">(std::move(__pp.first))"; })
                                : std::string("std::move(__pp.first)"))
                        + ", std::make_pair(std::move(__up), std::move(__pp.second)));\n}\n";
                }
                if (has_entry)
                {
                    // Runs the constructor of each parent first, with the arguments of the plan. The
                    // plan owns the arguments, so the parent can move them.
                    plan_text += "template <class Chain>\nHOT_HIDDEN static void " + P + "ctor_chain(" + shell
                        + "* __self, [[maybe_unused]] Chain& __chain" + param_decl(cm) + ")\n{\n";
                    if (pinfo && !pinfo->ctor_entry.empty())
                        plan_text += "    std::apply([&](auto&&... x) { " + pinfo->ctor_entry +
                                     "(__self, __chain.second, std::forward<decltype(x)>(x)...); }, std::move(__chain.first));\n";
                    if (ctor)
                        plan_text += "    " + P + "ctor(__self" + ctor_fwd + ");\n";
                    plan_text += "}\n";
                }
                mapped(plan_text, sup_line, ctor ? ctor->pos : cd.pos);
                if (!opt.aot_optimized)
                    o.w("using " + sa_name(k) + " = decltype(" + P + "plan(" + declvals + ").first);\n");
            }
            if (!opt.aot_optimized)
            {
                o.w("// Makes the shell with the base arguments. Only the first generation of the class runs it.\n");
                o.w("// \"key\" names the type of the arguments. An unknown key gives nullptr. \"mem\" null\n");
                o.w("// gives a shell from \"new\". Else the shell is made in \"mem\".\n");
                std::string construct_text = std::string((cd.iface_parent ? "[[maybe_unused]] " : "")) + "HOT_NODEBUG static hot::ShellBase* " + P
                    + "construct(void* mem, const char* key, const void* args)\n{\n";
                // The key of the same module is the same pointer, so the compare of the text is rare.
                for (size_t k = 0; k < ctor_ms.size(); ++k)
                    construct_text += "    if (key == typeid(" + sa_name(k) + ").name() || std::strcmp(key, typeid("
                        + sa_name(k) + ").name()) == 0) {\n        const auto& t = *static_cast<const " + sa_name(k)
                        + "*>(args);\n        return std::apply([mem](auto&... x) -> hot::ShellBase* {\n"
                        + "            return mem ? ::new (mem) " + shell + "(hot::Construct{}, x...) : new " + shell
                        + "(hot::Construct{}, x...);\n        }, t);\n    }\n";
                construct_text += "    return nullptr;\n}\n";
                mapped(construct_text, cd.line, cd.pos);
                o.w("\n");
                // The keys that "construct" accepts. The loader compares them with the keys of the
                // canonical record: a new key needs a new core module (S27).
                o.w("static const char* const " + P + "construct_keys[] = {");
                for (size_t k = 0; k < ctor_ms.size(); ++k)
                    o.w("typeid(" + sa_name(k) + ").name(), ");
                o.w("nullptr};\n\n");
                flag_regs.push_back("    " + cn + "_record.construct_keys = " + P + "construct_keys;\n");
            }
            // Only a class that the script writes in "Value<C>" gets "value" and value_default.
            const bool value_object = value_able
                && std::any_of(sc.surface_uses.begin(), sc.surface_uses.end(), [&](const auto& u)
                    {
                        if (u.is_box || u.handle_mark || u.is_ptr)
                            return false;
                        const auto it = bare_map.find(u.inner);
                        return (it == bare_map.end() ? u.inner : it->second) == cn;
                    });
            for (size_t k = 0; k < ctor_ms.size(); ++k)
            {
                const Method& cm = ctor_ms[k];
                std::string pd = param_decl(cm);
                if (!pd.empty())
                    pd = pd.substr(2);
                std::string pd_def = param_decl_def(cm);
                if (!pd_def.empty())
                    pd_def = pd_def.substr(2);
                const std::string ctor_fwd = arg_list(cm);
                // "new" and the factory both use this function. "note" is false for the factory: the
                // engine owns that object, so its handle has no code of this generation.
                // The functions of a constructor overload map to the line of the constructor.
                const int cline = cm.line > 0 ? cm.line : cd.line;
                const uint32_t cpos = cm.pos != 0 ? cm.pos : cd.pos;
                std::string build_text = "HOT_HIDDEN static " + shell + "* " + P + "build([[maybe_unused]] bool __note"
                    + param_decl(cm) + ")\n{\n";
                std::string create = "    auto __plan = " + P + "plan("
                    + (ctor_fwd.empty() ? std::string() : ctor_fwd.substr(2)) + ");\n";
                // The optimized code has one generation: the shell is a plain "new" of the class.
                if (opt.aot_optimized)
                    create += "    auto* __self = std::apply([](auto&... x) { return new " + shell
                        + "(hot::Construct{}, x...); }, __plan.first);\n";
                else
                    create += "    auto* __self = static_cast<" + shell + "*>(hot::construct_shell(&" + cn
                        + "_record, typeid(" + sa_name(k) + ").name(), &__plan.first, __note));\n";
                // Always claim the hook, also with no constructor body: the plan can build another object.
                build_text += "    [[maybe_unused]] hot::OwnerHook* __owner = hot::claim_owner();\n";
                build_text += create;
                if (has_entry)
                {
                    // A host hook (construct_owned) can own the object: then it destroys the object.
                    build_text += "    const bool __owned = hot::give_owner(__owner, static_cast<" + B
                        + "*>(__self));\n    try {\n        " + entry + "(__self, __plan.second" + ctor_fwd
                        + ");\n    } catch (...) {\n        if (!__owned)\n            delete static_cast<" + B
                        + "*>(__self);\n        throw;\n    }\n";
                }
                build_text += "    return __self;\n}\n";
                mapped(build_text, cline, cpos);
                std::string iface_make; // "new" of an interface parent: the owner unit builds the object
                if (cd.iface_parent && !opt.aot_optimized)
                {
                    std::string ptypes, fwd;
                    for (const Param& p : cm.params)
                    {
                        ptypes += ", " + p.type;
                        fwd += ", std::forward<decltype(" + p.name + ")>(" + p.name + ")";
                    }
                    iface_make = "hot::construct<" + shell + ptypes + ">(hot::class_ref(\"" + cd.key_name() + "\")" + fwd + ")";
                }
                // HOT-159: a value object of a class with a native base is built in "mem" (inline_value.h).
                // It has no owner, so no hook. An exception ends its tasks and destroys it in place.
                if (value_able && iface_make.empty())
                {
                    std::string v = "[[maybe_unused]] HOT_HIDDEN static " + shell + "* " + P + "build_value(void* __mem"
                        + param_decl_def(cm) + ")\n{\n    auto __plan = " + P + "plan("
                        + (ctor_fwd.empty() ? std::string() : ctor_fwd.substr(2)) + ");\n";
                    // The optimized shell has only ShellCore: it carries the mark for the owner gates and the tasks.
                    if (opt.aot_optimized)
                        v += "    auto* __self = std::apply([__mem](auto&... x) { return ::new (__mem) " + shell
                            + "(hot::Construct{}, x...); }, __plan.first);\n    __self->by_value = true;\n";
                    else
                        v += "    auto* __self = hot::construct_value<" + shell + ">(&" + cn + "_record, typeid(" + sa_name(k)
                            + ").name(), &__plan.first, __mem);\n";
                    if (has_entry)
                        v += "    try {\n        " + entry + "(__self, __plan.second" + ctor_fwd + ");\n    } catch (...) {\n        hot::end_value_tasks(__self);\n        __self->~"
                            + shell + "();\n        throw;\n    }\n";
                    mapped(v + "    return __self;\n}\n", cline, cpos);
                }
                mapped("[[maybe_unused]] HOT_HIDDEN static " + shell + "* " + P + "new(" + pd_def + ")\n{\n    return "
                        + (!iface_make.empty() ? iface_make : P + "build(true" + ctor_fwd + ")") + ";\n}\n",
                    cline, cpos);
                // "new" with a handle "__H" (not a std::shared_ptr): the handle owns the shell before the
                // constructor body runs, so a weak reference to the owner works in the body. An exception
                // of the body releases the handle, and the handle destroys the object one time.
                {
                    std::string as_text = "template <class __H>\n[[maybe_unused]] HOT_HIDDEN static __H " + P + "new_as("
                        + pd_def + ")\n{\n";
                    if (!iface_make.empty())
                        as_text += "    return __H(" + iface_make + ");\n}\n";
                    else
                    {
                        std::string made = create; // "new" always notes the creator
                        if (const size_t at = made.find("__note"); at != std::string::npos) // no note in optimized code
                            made.replace(at, 6, "true");
                        as_text += made + "    __H __h(__self);\n";
                        if (has_entry)
                            as_text += "    " + entry + "(__self, __plan.second" + ctor_fwd + ");\n";
                        as_text += "    return __h;\n}\n";
                    }
                    mapped(as_text, cline, cpos);
                }
                // "new" of a class with a std::shared_ptr handle: one block for the shell and the
                // control block (make_shared_shell). An exception of the constructor frees the object
                // through the handle. A template, so a class without such a "new" does not compile it.
                // A class with another handle, or the shared_ptr of another standard namespace, has
                // no such function: the body does not depend on the template, so it must compile.
                // The text is std::shared_ptr: make_shared_shell gives it.
                const std::string own_storage = types.cpp_storage("$" + cn, hotc::TypeModel::StorageUse::Local);
                const bool std_shared = own_storage.rfind("std::shared_ptr<", 0) == 0;
                std::string shared_text = "template <int = 0>\n[[maybe_unused]] HOT_HIDDEN static std::shared_ptr<"
                    + shell + "> " + P + "new_shared(" + pd_def + ")\n{\n";
                shared_text += "    auto __plan = " + P + "plan("
                    + (ctor_fwd.empty() ? std::string() : ctor_fwd.substr(2)) + ");\n";
                if (opt.aot_optimized)
                    shared_text += "    auto __h = std::apply([](auto&... x) { return hot::make_shared_plain<" + shell
                        + ">(x...); }, __plan.first);\n";
                else
                    shared_text += "    auto __h = hot::make_shared_shell<" + shell + ">(&" + cn + "_record, typeid("
                        + sa_name(k) + ").name(), &__plan.first);\n";
                if (has_entry)
                    shared_text += "    " + entry + "(__h.get(), __plan.second" + ctor_fwd + ");\n";
                shared_text += "    return __h;\n}\n";
                if (!iface_make.empty())
                    shared_text = "template <int = 0>\n[[maybe_unused]] HOT_HIDDEN static std::shared_ptr<" + shell + "> "
                        + P + "new_shared(" + pd_def + ")\n{\n    return std::shared_ptr<" + shell + ">(" + iface_make
                        + ");\n}\n";
                if (std_shared)
                    mapped(shared_text, cline, cpos);
                // Optimized AOT code: the exported forwarders of "new". An importer calls them.
                if (opt.aot_optimized && cd.foreign_unit.empty())
                {
                    const std::string fn = "hot_fn_" + unit_symbol(opt.unit)
                        + "__" + P;
                    const std::string as = ctor_fwd.empty() ? std::string() : ctor_fwd.substr(2);
                    o.w(shell + "* " + fn + "new(" + pd + ")\n{\n    return " + P + "new(" + as + ");\n}\n");
                    if (std_shared)
                        o.w("std::shared_ptr<" + shell + "> " + fn + "new_shared(" + pd + ")\n{\n    return " + P
                            + "new_shared(" + as + ");\n}\n");
                    if (value_able)
                        o.w(shell + "* " + fn + "build_value(void* __mem" + param_decl(cm) + ")\n{\n    return " + P
                            + "build_value(__mem" + ctor_fwd + ");\n}\n");
                }
                o.w("\n");
            }
            if (value_object)
            {
                // "hot::InlineValue<S> x(C__value(args))": the builder of a value object.
                std::string v = value_builders(P);
                bool dflt_ok = false;
                for (const Method& cm : ctor_ms)
                    dflt_ok = dflt_ok || std::all_of(cm.params.begin(), cm.params.end(), [](const Param& p) { return p.def != nullptr; });
                // "Value<C> x;" and a sized container use the default constructor (value_default).
                if (dflt_ok)
                {
                    const std::string q = cd.ns.empty() ? shell : hotc::ast::gen_namespace(cd.ns) + "::" + shell;
                    const std::string fq = cd.ns.empty() ? P : hotc::ast::gen_namespace(cd.ns) + "::" + P;
                    v += (cd.ns.empty() ? std::string() : "} // namespace " + hotc::ast::gen_namespace(cd.ns) + "\n")
                        + "template <> struct hot::value_default<" + q + ">\n{\n    static " + q + "* build(void* __mem) { return "
                        + fq + "build_value(__mem); }\n};\n"
                        + (cd.ns.empty() ? std::string() : "namespace " + hotc::ast::gen_namespace(cd.ns) + " {\n");
                }
                o.w(v + "\n");
            }
            if (has_entry)
            {
                std::string locals;
                const std::string defaults = default_args(ctor_ms[dflt], locals);
                o.w("// The factory of the engine calls it through the canonical record: the current generation\n"
                    "// gives the base arguments and the constructors.\n");
                const Method& dm = ctor_ms[dflt];
                mapped(std::string(cd.is_abstract || cd.iface_parent ? "[[maybe_unused]] " : "") + "HOT_NODEBUG static hot::ShellCore* " + P + "new_default()\n{\n" + locals + "    return " + P
                        + "build(false" + (defaults.empty() ? "" : ", " + defaults) + ");\n}\n",
                    dm.line > 0 ? dm.line : cd.line, dm.pos != 0 ? dm.pos : cd.pos);
                o.w("\n");
            }
        }
        // The destructor slot runs the destructor of the class, then the one of the parent.
        const bool dtor_chain = has_dtor || (pinfo && pinfo->dtor_chain);
        info.dtor_chain = dtor_chain;
        if (dtor_chain)
        {
            std::string slot_text = "static void " + P + "dtor_slot(hot::ShellCore* s)\n{\n";
            if (has_dtor)
                slot_text += "    " + P + "dtor(static_cast<" + shell + "*>(s));\n";
            if (pinfo && pinfo->dtor_chain)
                slot_text += "    " + PP + "dtor_slot(s);\n";
            slot_text += "}\n";
            mapped(slot_text, has_dtor ? cd.dtors[0].line : cd.line, has_dtor ? cd.dtors[0].pos : cd.pos);
            o.w("\n");
        }

        // A body is a member of the state struct. The slot table names the member, so no wrapper
        // frame exists for a slot call. The member checks the generation and holds the statements.
        // A script function also gets a wrapper for the direct calls of other script code.
        // The wrapper is hidden from the debugger. The member maps to the script lines.
        // A constructor with a base(...) call passes some parameters only to the base: the body may
        // not use them, so they get [[maybe_unused]].
        bool params_maybe_unused = false;
        auto emit_body = [&](Method& m, bool is_fn, const std::string& sym, const std::string& ret,
                             const std::string& what, const std::string& member)
        {
            RCtx cx = base_cx;
            cx.where = what;
            cx.lambda_base = opt.unit + ":" + cd.key_name() + "::" + (member == "ctor" ? overload_key("ctor", method_sig(m)) : member);
            cx.ret_type = m.script_ret;
            cx.ret_value = m.ret_value;
            cx.new_classes = body_new;
            cx.async_body = m.is_async;
            cx.in_dtor = member == "dtor";
            hotc::add_params(cx, m.params);
            const std::string file = esc(file_at(m.pos));
            // A method of an imported class has no body here: its lines are the lines of the generated file.
            const bool gen = imported(m.pos) && !cd.foreign_unit.empty();
            const int end_line = m.end_line > 0 ? m.end_line : m.line;
            int first_line = m.line;
            if (!m.body.stmts.empty() && hotc::ast::pos_of(*m.body.stmts.front()) != 0)
                first_line = map.line(hotc::ast::pos_of(*m.body.stmts.front()));
            // The text of the body comes after the last block (see "bodies"). The lowering is here.
            // The body of a coroutine has no trace frame: the frame is a guard of the thread.
            std::shared_ptr<hotc::ast::Emitter> em = cd.iface_parent ? nullptr : lower_body(m, cx, !m.is_async);
            if (!g_diag.items.empty())
                return;
            // The member of the shell. A plain member only in a ".cpp" body (see body_member).
            const std::string bmember = !opt.aot_optimized ? member
                : m.raw && !m.op.empty() ? hotc::cxx_member_name(m)
                : m.raw && !m.overrides_virtual && member == m.name ? member
                                                                    : "__b_" + member;
            // The wrapper of a script function: it only calls the member.
            std::string whead, wbody;
            if (is_fn)
            {
                std::string fwd;
                for (const Param& p : m.params)
                    fwd += std::string(fwd.empty() ? "" : ", ") + forward_head() + "<"
                        + (p.body_type.empty() ? p.type : p.body_type) + ">(" + p.name + ")";
                whead = "[[maybe_unused]] HOT_HIDDEN static " + ret + " " + sym + "(" + shell + "* __self" + body_decl(m);
                // A direct call of the member: no virtual dispatch, so "base.f()" reaches this class.
                wbody = opt.aot_optimized
                    ? "{\n    return __self->" + shell + "::" + bmember + "(" + fwd + ");\n}\n"
                    : "{\n    return state_of(__self)->" + member + "(" + fwd + ");\n}\n";
            }
            // The member of the state struct. It has the parameter forms of the slot signature. A
            // parameter with a body form gets the name "__<name>"; the first line copies or moves it.
            // An "async" method: the member makes the task. The coroutine is a function of the file.
            // The first parameter of the coroutine is the origin of the code (hot/runtime/task.h).
            // The coroutine owns its parameters: they are values.
            // An abstract method has no coroutine: the member traps before it would make a task.
            const bool is_async = m.is_async && !m.is_abstract && !cd.iface_parent;
            std::string co_head, co_call;
            if (is_async)
            {
                // The coroutine takes a handle of the object as a parameter: the frame holds it from the
                // call until the task ends, also before the first resume (as in C#).
                handle_this = true; // the class shares its handle
                const std::string hold_h = types.cpp_storage("$" + cd.name, hotc::TypeModel::StorageUse::Local);
                const std::string co_sym = sym + "_co";
                co_head = "[[maybe_unused]] static " + ret + " " + co_sym + "([[maybe_unused]] hot::detail::TaskOriginData __origin, " + shell
                    + "* __self, [[maybe_unused]] " + hold_h + " __hold";
                co_call = "    return " + co_sym + "(hot::detail::TaskOriginData{GEN, &hot_live, \"" + what
                    + "\"}, __self, hot::hold_this<" + hold_h + ">(__self)";
                for (const Param& p : m.params)
                {
                    co_head += ", " + name_in_type(coroutine_param_type(p.type), p.name);
                    co_call += ", " + forward_head() + "<" + p.type + ">(" + (p.body_type.empty() ? "" : "__") + p.name + ")";
                }
                co_head += ")\n";
                co_call += ");\n";
            }
            // The const inference gives "const" to a parameter that the body never writes. The text
            // has the "const" after the type ("T* const p"). A reference, a function pointer and an
            // array stay as they are. The slot does not change: it is the form of the declaration.
            auto body_const = [](const Param& p, const std::string& type)
            {
                const size_t e = type.find_last_not_of(" \t");
                // "hot::In<T>" is a "const T&" for a type that is not small: no "const" then.
                if (!p.body_const || e == std::string::npos || type[e] == '&' || type.find('(') != std::string::npos
                    || type.find('[') != std::string::npos || type.find("hot::In<") != std::string::npos)
                    return type;
                return type + " const";
            };
            std::string params, body_locals;
            for (const Param& p : m.params)
            {
                const bool conv = !p.body_type.empty();
                params += std::string(params.empty() ? "" : ", ") + (params_maybe_unused ? "[[maybe_unused]] " : "")
                    + name_in_type(conv ? p.type : body_const(p, p.type), (conv ? "__" : "") + p.name);
                if (is_async)
                    continue;
                if (conv && !p.bind_to.empty())
                    body_locals += "    " + body_const(p, p.body_type) + " " + p.name + " = hot::bind<" + p.bind_to
                        + ">(" + forward_head() + "<" + p.type + ">(__" + p.name + "));\n";
                else if (conv)
                    body_locals += "    " + body_const(p, p.body_type) + " " + p.name + " = " + forward_head() + "<" + p.type
                        + ">(__" + p.name + ");\n";
            }
            const std::string mhead = ret + " " + (opt.aot_optimized ? shell : S) + "::" + bmember + "(" + params;
            const size_t mhead_from = ret.size() + 1 + (opt.aot_optimized ? shell : S).size() + 2;
            // An operator of a ".cpp" script keeps the "const" of the C++ method (optimized AOT code).
            const std::string mconst = opt.aot_optimized && m.raw && !m.op.empty() && m.is_const ? " const" : "";
            // The frame of the traceback (hot/runtime/trace.h). The macro is empty when HOT_TRACEBACK is 0.
            // A generic instantiation shows its script name: "Box<int>.Get".
            std::string tname = hotc::show_generic_names(what.substr(0, what.find('(')), g_generic_display);
            for (size_t c; (c = tname.find("::")) != std::string::npos;)
                tname.replace(c, 2, ".");
            // A ".cpp" coroutine cannot "return". Its task is lazy, and the guard of the task checks the
            // generation before the body starts (hot/runtime/task.h). So this throw only keeps the form.
            const bool is_coroutine = m.is_coroutine;
            const bool is_dtor = is_fn && sym.size() >= 4 && sym.compare(sym.size() - 4, 4, "dtor") == 0 && member == "dtor";
            // An abstract method has no body: the member only traps (hot::abstract_called).
            // An interface parent: a method calls the slot of the canonical record of the parent. The
            // constructor and the destructor call the function that the owner unit exports.
            std::string iface_text;
            // Optimized AOT code: the wrapper calls the member of the shell. The owner unit defines it.
            if (cd.iface_parent && !opt.aot_optimized)
            {
                std::string types_text, fwd;
                for (const Param& p : m.params)
                {
                    types_text += (types_text.empty() ? "" : ", ") + p.type;
                    fwd += ", " + forward_head() + "<" + p.type + ">(" + (p.body_type.empty() ? "" : "__") + p.name + ")";
                }
                if (member == "ctor" || member == "dtor")
                {
                    const std::string call = "    static hot::FnSite __site;\n    return hot::call_fn<void(hot::ShellBase*"
                        + (types_text.empty() ? "" : ", " + types_text) + ")>(hot::unit_ref(\"" + esc(cd.foreign_unit)
                        + "\"), __site, \"" + cd.key_name() + "::" + member + "(" + types_text + ")\", ";
                    iface_text = call + "this->__hot_owner" + fwd + ");\n";
                    // Plain AOT code: the wrapper calls the function that the owner unit exports, so a
                    // reload of the owner applies to the constructor and the destructor of a child.
                    if (from_header && is_fn)
                    {
                        std::string wfwd;
                        for (const Param& p : m.params)
                            wfwd += ", " + forward_head() + "<" + (p.body_type.empty() ? p.type : p.body_type) + ">(" + p.name + ")";
                        wbody = "{\n" + call + "__self" + wfwd + ");\n}\n";
                    }
                }
                else
                {
                    const std::string call = "    return hot::call_parent<" + ret + "(" + types_text
                        + ")>(hot::class_ref(\"" + cd.key_name() + "\").record, ";
                    const std::string slot = (!m.vslot_owner.empty() && m.vslot_owner != cn
                                                     ? m.vslot_owner + "_SLOT_" + member
                                                     : slot_id(member));
                    iface_text = call + "this, " + slot + fwd + ");\n";
                    // Plain AOT code: the owner unit defines the members of the state struct. The
                    // wrapper calls the slot of the canonical record itself.
                    if (from_header && is_fn)
                    {
                        std::string wfwd;
                        for (const Param& p : m.params)
                            wfwd += ", " + forward_head() + "<" + (p.body_type.empty() ? p.type : p.body_type) + ">(" + p.name + ")";
                        wbody = "{\n" + call + "state_of(__self), " + slot + wfwd + ");\n}\n";
                    }
                }
            }
            // An interface parent of plain AOT code: the header declares the members of the state
            // struct and the owner unit defines them. This TU writes only the wrapper.
            const bool owner_members = from_header && cd.iface_parent;
            const std::string abstract_text = !iface_text.empty() ? iface_text
                : m.is_abstract
                ? "    hot::abstract_called(\"" + cd.key_name() + "\", \"" + m.name + "\");\n"
                : std::string();
            const std::string stale_ret = is_coroutine
                ? "        throw hot::TaskReloadCancelled(\"task cancelled by reload: " + what + "\");\n"
                // A [[noreturn]] function must not return: a stale call throws.
                : m.ret_value || (!ret.empty() && ret.back() == '&') || m.cpp_attr("NoReturn")
                    // A hot::Value has no empty state, and a reference has no null: a stale call of a
                    // function that returns one of them throws.
                    ? "        hot::detail::throw_null_reference(\"call of a retired generation: " + what + "\");\n"
                    : !ret.empty() && ret.back() == '*' ? std::string("        return nullptr;\n")
                    : "        return" + (ret == "void" ? std::string() : " " + ret + "()") + ";\n";
            bodies.keep_next = deduced_ret(m.ret);
            bodies.push_back({cd.ns.empty() ? std::string() : hotc::ast::gen_namespace(cd.ns),
                [&o, &all_text, &mapped, &reset, &line_of, gen, &write_stmts, h = body_head(m), em, file, end_line, first_line,
                    is_fn, sym, whead, wbody, bmember, mhead, mconst, mhead_from, what, shell, body_locals, tname, stale_ret,
                    is_async, is_coroutine, is_dtor, co_head, co_call, abstract_text, owner_members,
                    aot_optimized = opt.aot_optimized]
                {
                    const Method& m = *h;
                    auto line_at = [&](int l) { return line_of(l, file, gen); };
                    if (is_fn)
                    {
                        o.w(line_at(m.line));
                        o.head_segments(whead, sym, m, all_text);
                        o.w(whead + ")\n");
                        mapped(wbody, m.line, m.pos);
                    }
                    if (owner_members)
                        return;
                    if (is_async)
                    { // the coroutine comes before the member that calls it
                        o.w(line_at(m.line));
                        o.w(co_head);
                        o.w(line_at(m.line));
                        o.w("{\n");
                        // The frame holds a handle of the object until the task ends (as in C#).
                        o.w(line_at(first_line));
                        o.w(aot_optimized ? "    HOT_NODEBUG_LOCAL auto* __st = __self;\n"
                                          : "    HOT_NODEBUG_LOCAL auto* __st = state_of(__self);\n");
                        write_stmts(m, em.get());
                        o.w(line_at(end_line));
                        o.w("}\n");
                        reset();
                        o.w("\n");
                    }
                    o.w(line_at(m.line));
                    o.head_segments(mhead, bmember, m, all_text, mhead_from);
                    o.w(mhead + ")" + mconst + "\n");
                    // The brace and the check of the generation map to the line of the function. So
                    // the entry row and the prologue end are on this line, and a breakpoint on the
                    // first statement line does not resolve to the function line.
                    o.w(line_at(m.line));
                    o.w("{\n");
                    if (!abstract_text.empty())
                    {
                        o.w(line_at(m.line));
                        o.w(abstract_text);
                        o.w(line_at(end_line));
                        o.w("}\n");
                        reset();
                        o.w("\n");
                        return;
                    }
                    if (!aot_optimized)
                    {
                        o.w(line_at(m.line));
                        o.w("    if (HOT_UNLIKELY(!hot_live)) {\n");
                        o.w(line_at(m.line));
                        o.w("        hot::stale_call(\"" + hotc::show_generic_names(what, g_generic_display) + "\");\n");
                        o.w(line_at(m.line));
                        o.w(stale_ret);
                        o.w(line_at(m.line));
                        o.w("    }\n");
                    }
                    // The two local names and the body forms map to the first statement.
                    o.w(line_at(first_line));
                    if (aot_optimized)
                        o.w("    HOT_NODEBUG_LOCAL auto* __self = this;\n");
                    else
                        o.w("    HOT_NODEBUG_LOCAL auto* __self = static_cast<" + shell + "*>(this->__hot_owner);\n");
                    o.w(line_at(first_line));
                    o.w("    HOT_NODEBUG_LOCAL auto* __st = this;\n");
                    // The frame guard counts the script frames of the thread and throws "stack overflow"
                    // above the limit (hot/runtime/shell.h). It is a scope object like the trace frame, so a
                    // coroutine has none. A destructor has none: it must not throw.
                    if (!is_coroutine && !is_dtor)
                    {
                        o.w(line_at(first_line));
                        o.w("    HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame;\n");
                    }
                    // A trace frame is a scope object. A coroutine frame keeps it across a suspension,
                    // so the frames of the thread do not nest then: a coroutine has none.
                    if (!is_coroutine)
                    {
                        o.w(line_at(first_line));
                        o.w("    HOT_TRACE_FRAME(\"" + tname + "\", \"" + file + "\");\n");
                    }
                    for (size_t b = 0; b < body_locals.size();)
                    {
                        const size_t e = body_locals.find('\n', b) + 1;
                        o.w(line_at(first_line));
                        o.w(body_locals.substr(b, e - b));
                        b = e;
                    }
                    if (is_async)
                    {
                        o.w(line_at(first_line));
                        o.w(co_call);
                    }
                    else
                    {
                        write_stmts(m, em.get());
                    }
                    o.w(line_at(end_line));
                    o.w("}\n");
                    reset();
                    o.w("\n");
                }});
        };

        // A convert hook has no self and no state: the new block is not complete yet.
        auto emit_convert = [&](Method& m)
        {
            RCtx cx = base_cx;
            cx.where = body_what(cd.key_name(), m);
            cx.allow_this = false;
            cx.field_type.clear();
            cx.fns.clear();
            hotc::add_params(cx, m.params);
            std::shared_ptr<hotc::ast::Emitter> em = lower_body(m, cx, false);
            if (!g_diag.items.empty())
                return;
            const std::string file = esc(file_at(m.pos));
            // A hook of an imported class has no body here: its lines are the lines of the generated file.
            const bool gen = imported(m.pos) && !cd.foreign_unit.empty();
            const int end_line = m.end_line > 0 ? m.end_line : m.line;
            const std::string head =
                (opt.aot_optimized ? "[[maybe_unused]] static " : "static ") + m.ret + " " + P + m.name + "(" + m.params[0].type + " "
                + m.params[0].name + ")\n";
            bodies.keep_next = deduced_ret(m.ret);
            bodies.push_back({cd.ns.empty() ? std::string() : hotc::ast::gen_namespace(cd.ns),
                [&o, &reset, &line_of, gen, &write_stmts, h = body_head(m), em, file, end_line, head]
                {
                    o.w(line_of(h->line, file, gen));
                    o.w(head);
                    o.w(line_of(h->line, file, gen) + "{\n");
                    write_stmts(*h, em.get());
                    o.w(line_of(end_line, file, gen) + "}\n");
                    reset();
                    o.w("\n");
                }});
        };

        // The hash of all constructors (source text, so a change of a base(...) argument counts too).
        if (!opt.aot && has_ctor)
        {
            std::string text;
            for (const hotc::ast::Ctor& c : cd.ctors)
            {
                text += c.raw ? c.raw_body : std::string();
                for (const auto& a : c.base_args)
                    if (a)
                        text += hotc::ast::print(*a) + ",";
                for (const auto& st : c.body.stmts)
                    if (st)
                        text += hotc::ast::print(*st);
                text += ";";
            }
            gen_regs.push_back("    " + cn + "_record.ctor_hash = " + std::to_string(token_hash(text)) + "ull;\n");
        }
        for (size_t k = 0; has_ctor && k < cd.ctors.size(); ++k)
        {
            ctor_ms[k].body = std::move(cd.ctors[k].body);
            ctor_ms[k].raw = cd.ctors[k].raw;
            ctor_ms[k].raw_body = cd.ctors[k].raw_body;
            ctor_ms[k].raw_line = cd.ctors[k].raw_line;
            ctor_ms[k].raw_pre = cd.ctors[k].raw_pre;
            params_maybe_unused = cd.ctors[k].has_base_call;
            emit_body(ctor_ms[k], true, P + "ctor", "void", cd.key_name() + "::" + last_component(cd.key_name()), "ctor");
            params_maybe_unused = false;
        }
        if (has_dtor)
            emit_body(cd.dtors[0], true, P + "dtor", "void", cd.key_name() + "::~" + last_component(cd.key_name()), "dtor");
        // The constructors and the destructor of a class of this module for a child in another unit
        // (modules step 5): the function table of the unit has them (hot::call_fn).
        if (cd.foreign_unit.empty() && !cd.is_private && !opt.aot_optimized)
        {
            auto export_fn = [&](const std::string& what, const std::vector<Param>& ps, size_t k)
            {
                std::string decl, types_text, fwd;
                for (const Param& p : ps)
                {
                    decl += ", " + name_in_type(p.type, p.name);
                    types_text += (types_text.empty() ? "" : ", ") + p.type;
                    fwd += ", std::forward<" + p.type + ">(" + p.name + ")";
                }
                const std::string sym = P + what + "_export" + std::to_string(k);
                o.w("[[maybe_unused]] HOT_HIDDEN static void " + sym + "(hot::ShellBase* __s" + decl + ")\n{\n    " + P + what
                    + "(static_cast<" + shell + "*>(__s)" + fwd + ");\n}\n");
                flag_regs.push_back("    reg.add_fn(\"" + cd.key_name() + "::" + what + "(" + types_text
                    + ")\", typeid(void(hot::ShellBase*" + (types_text.empty() ? "" : ", " + types_text)
                    + ")).name(), reinterpret_cast<void*>(&" + (cd.ns.empty() ? std::string() : hotc::ast::gen_namespace(cd.ns) + "::")
                    + sym + "));\n");
            };
            for (size_t k = 0; has_ctor && k < cd.ctors.size(); ++k)
                export_fn("ctor", ctor_ms[k].params, k);
            if (has_dtor)
                export_fn("dtor", {}, 0);
        }
        for (Method& m : cd.methods)
        {
            if (hook_of(m) == Hook::Convert)
            {
                emit_convert(m);
            }
            else if (m.overrides_virtual)
            {
                const Slot* s = nullptr;
                for (const Slot& x : slots)
                    if (x.impl == &m)
                        s = &x;
                emit_body(m, false, P + s->id, s->nv->ret, body_what(cd.key_name(), m), s->id);
            }
            else
            {
                emit_body(m, true, P + m.name, fn_ret(m), body_what(cd.key_name(), m), m.name);
            }
        }

        // The native implementation that a child sees: "base.M()" in a child calls it.
        if (parent_shell)
            for (size_t i = 0; i < native_count; ++i)
            {
                const NativeVirtual& nv = *slots[i].nv;
                std::string ps, as;
                for (size_t k = 0; k < nv.ptypes.size(); ++k)
                {
                    ps += ", " + nv.ptypes[k] + " a" + std::to_string(k);
                    as += (k ? ", " : "") + arg_expr(types, nv.ptypes[k], "a" + std::to_string(k));
                }
                // An interface parent of plain AOT code: the owner unit defines the implementation. The
                // helper calls the slot of the canonical record, so a reload of the owner applies.
                std::string types_text;
                for (const std::string& t : nv.ptypes)
                    types_text += (types_text.empty() ? "" : ", ") + t;
                if (from_header && cd.iface_parent && !opt.aot_optimized)
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + nv.ret + " " + P + "base_" + nv.name + "(" + B + "* a" + ps
                        + ")\n{\n    return hot::call_parent<" + nv.ret + "(" + types_text + ")>(hot::class_ref(\""
                        + cd.key_name() + "\").record, state_of(static_cast<" + shell + "*>(a)), " + std::to_string(i)
                        + (as.empty() ? "" : ", " + as) + ");\n}\n\n");
                else
                    o.w("[[maybe_unused]] HOT_HIDDEN static " + nv.ret + " " + P + "base_" + nv.name + "(" + B + "* a" + ps
                        + ")\n{\n    return " + (opt.aot_optimized ? "" : "state_of(") + "static_cast<" + shell + "*>(a)"
                        + (opt.aot_optimized ? "->" : ")->") + table[i] + "(" + as + ");\n}\n\n");
            }

        // thunks for the script functions
        for (size_t i = native_count; i < slots.size(); ++i)
        {
            if (!slots[i].impl)
            {
                // A defunct slot has no thunk. Its signature line stays, so a later return of the
                // function with a new signature gets a keyed thunk.
                const std::string key = cd.key_name() + "::" + slots[i].id;
                auto old = old_sigs.find(key);
                if (old != old_sigs.end())
                    sig_lines.push_back("sig " + key + " " + old->second + "\n");
                continue;
            }
            const Method& m = *slots[i].impl;
            // A changed signature of an earlier function gets a new thunk with a signature key
            // (design 5.3). The thunk of the old signature detaches. The same signature emits nothing.
            // The slot file holds the real namespace, so the compare uses it too.
            const std::string sig = fn_ret(m) + "(" + B + "*" + type_list(m) + ")";
            sig_lines.push_back("sig " + cd.key_name() + "::" + m.name + " " + sig + "\n");
            bool changed = false;
            if (slots[i].intro_gen != opt.gen)
            {
                auto old = old_sigs.find(cd.key_name() + "::" + m.name);
                changed = old != old_sigs.end() && old->second != sig;
                if (!changed)
                    continue;
            }
            if (changed)
            {
                o.w("// The signature changed (design 5.3). This thunk serves the new signature. A\n"
                    "// delegate on the thunk of the old signature detaches.\n");
                mapped(std::string((cd.iface_parent ? "[[maybe_unused]] " : "")) + "static " + fn_ret(m) + " " + P + m.name + "__thunk(" + B + "* __a" + param_decl(m)
                        + ")\n{\n    HOT_NODEBUG_LOCAL auto* __self = static_cast<" + shell
                        + "*>(__a);\n    return hot::call<" + sig + ">(__self, " + slot_id(m.name) + arg_list(m)
                        + ");\n}\n",
                    m.line, m.pos);
                o.w("\n");
                thunk_regs.push_back("    reg.add_thunk(\"" + cd.key_name() + "::" + m.name + "\", reinterpret_cast<void*>(&" + P
                    + m.name + "__thunk), typeid(" + sig + ").name(), " + slot_id(m.name) + ");\n");
                continue;
            }
            if (opt.aot_optimized)
            {
                // A direct call of the function, or of its virtual wrapper. No slot, no signature key.
                o.w("// The thunk calls the script function directly (optimized AOT code).\n");
                std::string as;
                for (const Param& p : m.params)
                    as += (as.empty() ? "" : ", ") + arg_expr(types, p.type, p.name);
                const std::string call = "__self->" + body_member(m);
                mapped(std::string((cd.iface_parent ? "[[maybe_unused]] " : "")) + "static " + fn_ret(m) + " " + P + m.name + "__thunk(" + B + "* __a" + param_decl(m)
                        + ")\n{\n    HOT_NODEBUG_LOCAL auto* __self = static_cast<" + shell
                        + "*>(__a);\n    return hot::call_direct<" + fn_ret(m) + ">(__self, [&]() -> " + fn_ret(m)
                        + " { return " + call + "(" + as + "); });\n}\n",
                    m.line, m.pos);
                o.w("\n");
                thunk_regs.push_back("    reg.add_thunk(\"" + cd.key_name() + "::" + m.name
                    + "\", reinterpret_cast<void*>(&" + P + m.name + "__thunk));\n");
                continue;
            }
            o.w("// The thunk has the same address in each generation (section 4.11). The\n"
                "// generation that adds the function emits it. It reads the slot at call time.\n");
            mapped(std::string((cd.iface_parent ? "[[maybe_unused]] " : "")) + "static " + fn_ret(m) + " " + P + m.name + "__thunk(" + B + "* __a" + param_decl(m)
                    + ")\n{\n    HOT_NODEBUG_LOCAL auto* __self = static_cast<" + shell
                    + "*>(__a);\n    return hot::call<" + fn_ret(m) + "(" + B + "*" + type_list(m) + ")>(__self, "
                    + slot_id(m.name) + arg_list(m) + ");\n}\n",
                m.line, m.pos);
            o.w("\n");
            // AOT code gives the thunk its signature key too. So Loader::revert_unit can put the key of
            // the AOT signature back, and a delegate of an override signature detaches.
            thunk_regs.push_back("    reg.add_thunk(\"" + cd.key_name() + "::" + m.name + "\", reinterpret_cast<void*>(&" + P
                + m.name + "__thunk)"
                + (opt.aot ? ", typeid(" + sig + ").name(), " + slot_id(m.name) : std::string()) + ");\n");
        }

        // The native base of an object from its shell (Loader::each_object gives the shell). The
        // host finds it by the name "Cls::__native". The core module registers it first, so the
        // address stays. It takes a ShellCore, so the shell of optimized AOT code has it too.
        if (!cd.iface_parent)
        {
            o.w("static void* " + P + "_native__thunk(hot::ShellCore* __s)\n{\n    return static_cast<" + B
                + "*>(static_cast<" + shell + "*>(__s));\n}\n\n");
            thunk_regs.push_back("    reg.add_thunk(\"" + cd.key_name() + "::__native\", reinterpret_cast<void*>(&" + P
                + "_native__thunk));\n");
        }

        // A bare "this" used as a handle in a native-base class needs shared_from_this in the
        // shell. The insert stays in one line, so the line numbers do not change.
        // A shell with script children in its unit always gets it: a child cannot add it to the parent.
        // A ".hot" class decides from its own unit only (ClassDef::bare_this, unit_parents), so the
        // copy of a class in an importer has the layout of the owner. A child of a class of another
        // unit adds the base itself, if the shell of the parent has none (hot::share_this_base).
        const bool shares = sc.is_cpp ? handle_this || parent_shell
                                      : cd.bare_this || unit_parents.count(cn) || (cd.foreign_unit.empty() && handle_this);
        if (const std::string b = shared_this_base(shares); !b.empty())
        {
            o.insert(shell_head_end, b);
            // The loader names this cause when the shell hash changes (design 5.3).
            flag_regs.push_back("    " + cn + "_record.shares_this = true;\n");
        }

        // The script attributes of the class ("[Tag] class C"). The record keeps the names for a
        // query at run time (Loader::stats). An attribute name is a plain name: it needs no escape.
        if (!cd.attributes.empty())
        {
            o.w("static const char* const " + P + "attributes[] = {");
            for (const std::string& a : cd.attributes)
                o.w("\"" + a + "\", ");
            o.w("nullptr};\n\n");
            flag_regs.push_back("    " + cn + "_record.attributes = " + P + "attributes;\n");
        }

        // ---- record and entry
        // The owner unit has the slot table, the record and the constructors of an interface parent.
        const size_t record_mark = o.s.size(), record_segs = o.segs.size();
        const int record_lines = o.lines;
        o.w("// ------------------------------------------------------ record and entry\n");
        // ISO C++ has no array of size zero. A class without slots gets one null entry.
        if (opt.aot_optimized)
        {
            // No slot table: the shell calls the state members directly.
        }
        else if (table.empty())
        {
            o.w("static const hot::SlotFn " + cn + "_slots[1] = {nullptr};\n\n");
        }
        else
        {
            o.w("#if defined(__GNUC__) && !defined(__clang__)\n#pragma GCC diagnostic push\n#pragma GCC diagnostic ignored \"-Wcast-function-type\"\n#endif\n");
            o.w("static const hot::SlotFn " + cn + "_slots[" + slot_id("COUNT") + "] = {\n");
            // A slot of an interface parent is a hole: the loader fills it from the parent record.
            auto inherited = [&](const std::string& fn)
            {
                for (const ClassDef& c : sc.classes)
                    if (c.iface_parent && !cd.iface_parent && fn.rfind(hotc::state_struct_name(c.name) + "::", 0) == 0)
                        return true;
                return false;
            };
            for (const std::string& fn : table)
                o.w(fn.empty() || inherited(fn) ? std::string("    nullptr,\n") : "    reinterpret_cast<hot::SlotFn>(&" + fn + "),\n");
            o.w("};\n#if defined(__GNUC__) && !defined(__clang__)\n#pragma GCC diagnostic pop\n#endif\n\n");
        }
        // The interface rows of the class (design 41b, B5): all the interface methods of the class
        // and of its script parents, each with the slot of the implementation in this table. The
        // signature text is the text that hot::call_iface computes for the helper.
        {
            std::vector<std::string> iface_names, rows;
            auto slot_of = [&](const ClassDef& owner, const Method& m) -> long
            {
                if (m.overrides_virtual)
                {
                    for (size_t i = 0; i < native_count; ++i)
                        if (slots[i].impl == &m)
                            return static_cast<long>(i);
                    // A method inherited from a script parent has its own slot entry in the table
                    // of the parent: the exact key of the native method finds the slot here.
                    for (size_t i = 0; i < native_count; ++i)
                        if (slots[i].nv && !m.native_key.empty() && slots[i].nv->key() == m.native_key)
                            return static_cast<long>(i);
                    return -1;
                }
                const std::string& vo = m.is_override && !m.vslot_owner.empty() ? m.vslot_owner : owner.name;
                auto it = fam_index.find(vo + "::" + m.name);
                return it == fam_index.end() ? -1 : static_cast<long>(it->second);
            };
            auto ptype = [](const Param& p)
            { return (p.script_type.empty() ? p.type : p.script_type) + (p.weak ? "[weak]" : "") + (p.value ? "[box]" : ""); };
            auto rtype = [](const Method& m)
            {
                const std::string r = m.script_ret.empty() ? m.ret : m.script_ret;
                return r.empty() ? std::string("void") : r;
            };
            for (const ClassDef* a = &cd; a; a = script_parent(*a))
                for (const std::string& in : a->script_ifaces)
                {
                    if (std::find(iface_names.begin(), iface_names.end(), in) != iface_names.end())
                        continue;
                    iface_names.push_back(in);
                    const hotc::ast::InterfaceDef* idef = nullptr;
                    for (const hotc::ast::InterfaceDef& d : sc.interfaces)
                        if (d.name == in)
                            idef = &d;
                    if (!idef)
                        continue;
                    for (size_t k = 0; k < idef->methods.size(); ++k)
                    {
                        const Method& im = idef->methods[k];
                        const IfaceMethodTypes& it = iface_types.at(in)[k];
                        long slot = -1;
                        for (const ClassDef* a2 = &cd; a2 && slot < 0; a2 = script_parent(*a2))
                            for (const Method& m : a2->methods)
                            {
                                if (m.written_name() != im.name || m.access != hotc::ast::Access::Public
                                    || m.is_async != im.is_async || m.params.size() != im.params.size()
                                    || rtype(m) != rtype(im))
                                    continue;
                                bool same = true;
                                for (size_t i = 0; i < m.params.size(); ++i)
                                    same = same && ptype(m.params[i]) == ptype(im.params[i]);
                                if (!same)
                                    continue;
                                slot = slot_of(*a2, m);
                                if (slot < 0)
                                    fail_at(map, cd.pos,
                                        "internal error: the interface method '" + in + "." + im.name
                                            + "' has no slot in the class '" + cn + "'");
                                if (m.overrides_virtual)
                                {
                                    // The call goes through a pointer of the helper signature. The slot of a
                                    // native virtual method has the C++ types of that method, so they must be equal.
                                    const NativeVirtual* nvm = slots[size_t(slot)].nv;
                                    bool equal = nvm && nvm->ptypes.size() == it.params.size()
                                        && key_norm(nvm->ret) == key_norm(it.ret);
                                    for (size_t i = 0; equal && i < it.params.size(); ++i)
                                        equal = key_norm(nvm->ptypes[i]) == key_norm(it.params[i]);
                                    if (!equal)
                                        fail_at(map, m.pos,
                                            "class '" + a2->name + "' implements '" + in + "." + im.name
                                                + "' with the native virtual method '" + m.name
                                                + "', whose C++ signature differs from the interface; add a script method that calls it");
                                }
                                break;
                            }
                        if (slot < 0)
                            continue; // an abstract class may leave the method open
                        std::string sig = it.ret + "(";
                        for (size_t i = 0; i < it.params.size(); ++i)
                            sig += (i ? ", " : "") + it.params[i];
                        rows.push_back("    {\"" + in + "\", \"" + im.name + "\", typeid(" + sig + ")).name(), "
                            + std::to_string(slot) + "},\n");
                    }
                }
            if (!iface_names.empty())
            {
                o.w("static const hot::IfaceRow " + P + "iface_rows[] = {\n");
                for (const std::string& r : rows)
                    o.w(r);
                o.w("    {nullptr, nullptr, nullptr, 0}};\nstatic const char* const " + P + "ifaces[] = {");
                for (const std::string& n : iface_names)
                    o.w("\"" + n + "\", ");
                o.w("nullptr};\n\n");
                flag_regs.push_back("    " + cn + "_record.iface_rows = " + P + "iface_rows;\n    " + cn
                    + "_record.ifaces = " + P + "ifaces;\n");
            }
        }
        std::string on_reload_init;
        // Optimized AOT code never reloads, and its shell has no ShellBase: no hook.
        for (const Method& m : cd.methods)
            if (!opt.aot_optimized && hook_of(m) == Hook::OnReload)
            {
                mapped("static void " + P + "onReload_hook(hot::ShellBase* s, const hot::OldState& old)\n{\n    " + P
                        + "onReload(static_cast<" + shell + "*>(s), old);\n}\n",
                    m.line, m.pos);
                o.w("\n");
                on_reload_init = " " + P + "onReload_hook,\n";
                info.on_reload = P + "onReload_hook";
            }
        // A child without an onReload hook uses the hook of the parent.
        if (on_reload_init.empty() && pinfo && !pinfo->on_reload.empty())
        {
            on_reload_init = " " + pinfo->on_reload + ",\n";
            info.on_reload = pinfo->on_reload;
        }
        // After on_reload: construct, construct_key, new_default, canonical and dtor.
        std::string ctor_init;
        if (gen_new) // gen_new is always true (MSVC C4127 on "gen_new || dtor_chain")
            ctor_init = std::string(on_reload_init.empty() ? "    nullptr,\n" : "") + "    "
                + (gen_new && !opt.aot_optimized ? "&" + P + "construct, typeid(" + cn + "_SuperArgs).name()"
                                                 : std::string("nullptr, nullptr")) + ", "
                + (!entry.empty() && !cd.is_abstract ? "&" + P + "new_default" : std::string("nullptr")) + ", nullptr, "
                + (dtor_chain ? "&" + P + "dtor_slot" : std::string("nullptr")) + ",\n";
        // The record has generation 0 in the text. script_register sets it from GEN before reg.add.
        gen_regs.push_back("    " + cn + "_record.generation = GEN;\n");
        o.w("hot::ClassRecord " + cn + "_record = {\n    \"" + cd.key_name() + "\", 0, "
            + (opt.aot_optimized ? std::string("nullptr, 0") : cn + "_slots, " + slot_id("COUNT")) + ", " + (opt.aot_optimized ? std::string("nullptr") : "&" + cn + "_layout") + ", " + (par && !par->iface_parent ? "&" + par->name + "_record" : std::string("nullptr")) + ",\n    \"" + BL
            + "\", hot::shell_layout_hash(\"" + BL + "\", sizeof(" + shell + "), alignof(" + shell + "), "
            + std::to_string(native_count) + "),\n" + (on_reload_init.empty() ? "" : "   " + on_reload_init) + ctor_init
            + "};\n\n");
        if (!entry.empty())
        {
            // The factory of the engine has no arguments. The current generation builds the
            // object with default values (new_default). A removed class has no new_default: then
            // the factory builds the base with the plan of this generation and runs no constructor.
            // The plan takes a "T&" parameter by reference: default_args gives a variable.
            std::string plan_locals;
            const std::string defaults = default_args(ctor_ms[dflt], plan_locals);
            if (opt.aot_optimized)
                mapped("HOT_NODEBUG static hot::Instance " + cn
                        + "_create()\n{\n    hot::ScriptEntry entry;  // the creation is an entry (S27)\n    auto* p = static_cast<"
                        + shell + "*>(" + P + "new_default());\n    return {static_cast<" + B + "*>(p), p};\n}\n",
                    cd.line, cd.pos);
            else
            mapped("HOT_NODEBUG static hot::Instance " + cn + "_create()\n{\n    hot::ScriptEntry entry;  // the creation is an entry (S27)\n    hot::ShellCore* s = nullptr;\n    if (" + cn +
                       "_record.new_default) {\n        s = " + cn + "_record.new_default();\n    } else {\n" + plan_locals + "        auto plan = " + P +
                       "plan(" + defaults + ");\n        s = " + P + "construct(nullptr, typeid(" + sa_name(dflt) + ").name(), &plan.first);\n    }\n    auto* p = static_cast<" +
                       shell + "*>(s);\n    return {static_cast<" + B + "*>(p), p};\n}\n",
                   cd.line, cd.pos);
            o.w("\n");
        }
        else
        {
            mapped("HOT_NODEBUG static hot::Instance " + cn
                    + "_create()\n{\n    hot::ScriptEntry entry;  // the creation is an entry (S27)\n    (void)hot::claim_owner();\n    auto* p = new "
                    + shell + "(hot::Construct{}" + ctor_args + ");\n    return {static_cast<" + B + "*>(p), p};\n}\n",
                cd.line, cd.pos);
            o.w("\n");
        }
        // The constructor table (ClassEntry::construct): one thunk for each constructor overload.
        // A thunk casts each argument to the parameter type and calls the "build" function of
        // the overload. The cast to the function type selects the overload without conversions.
        // A class without a constructor chain has one overload without parameters: the factory.
        {
            std::string table = "static const hot::CtorEntry " + P + "constructors[] = {\n";
            for (size_t k = 0; k < ctor_ms.size(); ++k)
            {
                const Method& cm = ctor_ms[k];
                std::string types, args;
                for (size_t i = 0; i < cm.params.size(); ++i)
                {
                    types += (i ? ", " : "") + cm.params[i].type;
                    args += ", hot::ctor_arg<" + cm.params[i].type + ">(__a[" + std::to_string(i) + "])";
                }
                const std::string fn = P + "make_" + std::to_string(k);
                std::string body;
                if (entry.empty())
                    body = "    return " + cn + "_create();\n";
                else
                    body = "    hot::ScriptEntry entry;  // the creation is an entry (S27)\n    auto* p = static_cast<"
                        + shell + "* (*)(bool" + type_list(cm) + ")>(&" + P + "build)(false" + args
                        + ");\n    return {static_cast<" + B + "*>(p), p};\n";
                mapped("HOT_NODEBUG static hot::Instance " + fn + "([[maybe_unused]] void** __a)\n{\n" + body + "}\n",
                    cm.line > 0 ? cm.line : cd.line, cm.pos != 0 ? cm.pos : cd.pos);
                std::string at = "nullptr";
                if (value_able)
                {
                    at = "&" + P + "make_at_" + std::to_string(k);
                    mapped("HOT_NODEBUG static hot::ShellCore* " + at.substr(1) + "([[maybe_unused]] void* __mem, [[maybe_unused]] void** __a)\n{\n"
                            + "    hot::ScriptEntry entry;  // the creation is an entry (S27)\n    return static_cast<" + shell
                            + "* (*)(void*" + type_list(cm) + ")>(&" + P + "build_value)(__mem" + args + ");\n}\n",
                        cm.line > 0 ? cm.line : cd.line, cm.pos != 0 ? cm.pos : cd.pos);
                }
                table += "    {hot::ctor_key<" + types + ">(), &" + fn + ", hot::ctor_write_mask<" + types + ">(), " + at + "},\n";
            }
            o.w("\n" + table + "    {nullptr, nullptr, 0, nullptr}};\n\n");
            flag_regs.push_back("    " + cn + "_record.ctors = " + P + "constructors;\n");
        }
        if (from_header && cd.iface_parent)
        {
            if (!gen_regs.empty() && gen_regs.back().find(" " + cn + "_record.") != std::string::npos)
                gen_regs.pop_back(); // the record text goes
            o.s.resize(record_mark);
            o.segs.resize(record_segs);
            o.lines = record_lines;
            reset();
            flag_regs.resize(flag_mark); // the record is the one of the owner unit
        }
        if (cd.is_abstract)
            flag_regs.push_back("    " + cn + "_record.is_abstract = true;\n");
        if (par && par->iface_parent && !cd.iface_parent && !opt.aot_optimized)
            flag_regs.push_back("    " + cn + "_record.super_name = \"" + par->key_name() + "\";\n    " + cn
                + "_record.super_layout_hash = hot::layout_hash(&" + par->name + "_layout);\n");
        if (cd.iface_parent)
            thunk_regs.resize(thunk_mark); // the owner unit registers the class
        else
            registers.push_back({cn, true});
        infos[cn] = std::move(info);
        if (!cd.ns.empty())
            o.w("} // namespace " + hotc::ast::gen_namespace(cd.ns) + "\n");
    }
    for (const std::string& n : guard_names)
        res.use_info.names.push_back(hot::iface_name_hash(n));
    std::sort(res.use_info.names.begin(), res.use_info.names.end());
    res.use_info.names.erase(
        std::unique(res.use_info.names.begin(), res.use_info.names.end()), res.use_info.names.end());
    if (!g_diag.items.empty())
        throw TranslateAbort{};
    // The definitions of the interface helpers (see above). Each call site has its own cache.
    if (!sc.interfaces.empty())
    {
        o.w("// ---------------------------------------------------------------- script interface calls\n");
        for (const hotc::ast::InterfaceDef& d : sc.interfaces)
        {
            const size_t begin = o.s.size();
            for (const IfaceMethodTypes& t : iface_types[d.name])
            {
                std::string sig = t.ret + "(", args;
                std::string head = "inline " + t.ret + " " + d.name + "__" + t.name + "(const hot::Iface<" + d.name
                    + "__iface>& h";
                for (size_t i = 0; i < t.params.size(); ++i)
                {
                    const std::string a = "a" + std::to_string(i);
                    sig += (i ? ", " : "") + t.params[i];
                    head += ", " + name_in_type(t.params[i], a);
                    args += ", " + forward_head() + "<" + t.params[i] + ">(" + a + ")";
                }
                o.w(head + ")\n{\n    static std::atomic<uint32_t> site{0};\n    return hot::call_iface<" + sig + ")>(h, site, \""
                    + d.name + "." + t.name + "\"" + args + ");\n}\n\n");
            }
            if (!imported(d.pos))
                header_piece(begin);
        }
        reset();
    }
    // ---- the module variables of the imports (written before the own blocks in the split mode)
    if (!tail_done)
        emit_foreign_vars();
    // ---- optimized AOT code: the exported forwarders of the module variables of this unit. An
    // importer reads and writes a variable through them.
    if (g_diag.items.empty() && opt.aot_optimized && !sc.is_cpp)
        for (const ClassDef& c : sc.classes)
            if (c.name == kModuleName && c.foreign_unit.empty())
                for (const Field& f : c.fields)
                {
                    const std::string& t = f.type; // the storage type already
                    o.w(t + "& hot_mv_" + unit_symbol(opt.unit) + "__" + f.name
                        + "()\n{\n    return hot_mod()->" + f.name + ";\n}\n\n");
                    reset();
                }
    // ---- static_assert at file level and in class bodies (gap G08). Each one is a C++ "static_assert"
    // at file scope here, after the types: a struct is complete, so "sizeof" of it is valid. A class
    // item sees the names of its class (its constants) as a body of the class does.
    if (!sc.static_asserts.empty())
    {
        const ClassDef no_class;
        for (StaticAssert& a : sc.static_asserts)
        {
            if (a.args.size() != 2 || !std::holds_alternative<hotc::ast::StringExpr>(a.args[1]->v))
                fail_at(map, a.pos, "'static_assert' takes a condition and a text literal: static_assert(cond, \"message\")");
            const ClassDef* owner = &no_class;
            for (const ClassDef& c : sc.classes)
                if (!a.owner.empty() && c.name == a.owner)
                    owner = &c;
            RCtx ec = hotc::make_class_ctx(*owner);
            ec.aot_optimized = opt.aot_optimized;
            ec.map = &map;
            ec.types = &types;
            ec.allow_this = false;
            ec.format_lib = in.format_lib;
            ec.uses_format = &uses_format;
            CallExpr call;
            call.pos = a.pos;
            call.callee = hotc::ast::make_expr(hotc::ast::NameExpr{{"static_assert"}, "", {}, false, a.pos});
            call.args = std::move(a.args);
            ExprP e = hotc::ast::make_expr(std::move(call));
            hotc::lower_expr(e, ec, g_diag);
            if (!g_diag.items.empty())
                throw TranslateAbort{};
            o.w("\n#line " + std::to_string(a.line) + " \"" + esc(file_at(a.pos)) + "\"\n");
            o.w(hotc::ast::print(*e) + ";\n");
            reset();
        }
        o.w("\n");
    }

    // ---- static methods and free functions
    emit_statics(split_mode ? 2 : 0);
    phases.next(&res.timing.emit_ns); // the text of the bodies and the registration
    if (split_mode && !tail_done)
        emit_shell_tail();
    flush_bodies();
    write_texts(seq.size());

    // The type aliases of the module: "using Name = type;". The script code never writes the name
    // (the parser replaced it), but the C++ text of a native class can. The alias is the storage
    // type of its target, so it is a handle for a script class. It comes after all the classes.
    std::set<std::string> alias_done; // an alias of an imported script can repeat a name: the first one counts
    for (const hotc::ast::TypeAlias& a : sc.aliases)
        if (!a.resolved.empty() && alias_done.insert(a.name).second)
        {
            o.w("#line " + std::to_string(a.line) + " \"" + esc(file_at(a.pos)) + "\"\n");
            o.w("using " + a.name + " = " + types.cpp_storage(a.resolved, hotc::TypeModel::StorageUse::Local) + ";\n");
            reset();
        }

    // The entry point for the host. The arguments of the script are a view over a vector of strings.
    // An exception of the script is not caught here: it leaves the function (see doc/module-level.md).
    if (has_main && g_diag.items.empty())
    {
        const std::string span_type = main_args ? lowered_statics.at("main").method->params.front().type : "";
        o.w("#include <vector>\n");
        o.w("extern \"C\" HOT_MODULE_EXPORT int32_t hot_main(int32_t argc, const char* const* argv)\n{\n");
        if (main_args)
        {
            o.w("    using Args = " + span_type + ";\n");
            o.w("    std::vector<std::remove_cv_t<typename Args::value_type>> args;\n");
            o.w("    args.reserve(argc > 0 ? static_cast<size_t>(argc) : 0);\n");
            o.w("    for (int32_t i = 0; i < argc; ++i)\n");
            o.w("        args.emplace_back(argv[i]);\n");
        }
        else
            o.w("    (void)argc;\n    (void)argv;\n");
        const std::string call = std::string("hot_fn_main(") + (main_args ? "Args(args.data(), args.size())" : "") + ")";
        o.w(main_int ? "    return " + call + ";\n" : "    " + call + ";\n    return 0;\n");
        o.w("}\n\n");
    }

    if (opt.export_generation && !opt.aot && !opt.aot_optimized)
        o.w("extern \"C\" HOT_MODULE_EXPORT const uint32_t hot_module_generation = "
            + std::to_string(opt.gen) + ";\n\n");
    o.w("extern \"C\" void script_register(hot::Registry& reg)\n{\n");
    o.w("    GEN = reg.generation();\n");
    for (const auto& t : gen_regs)
        o.w(t);
    if (!opt.aot_optimized)
        o.w("    reg.set_live_flag(&hot_live);\n");
    if (has_module)
        o.w("    reg.set_module_state(&" + kModuleName + "_layout, &" + kModuleName + "_slot);\n");
    for (const auto& r : registers)
        o.w("    reg.add(&" + r.first + "_record, &" + r.first + "_create);\n");
    {
        std::string tags;
        for (const std::string& t : lambda_tags)
            tags += t;
        if (!tags.empty())
        {
            // The hash of the layouts of the script structs of the unit. A capture that can hold
            // a struct by value moves at a reload only when the hash is the same (lambda.h).
            std::string text;
            for (const ClassDef& c : sc.classes)
                if (types.is_script_value(c.name))
                    text += value_layout(c.name, 0);
            const uint64_t h = hash_text(text);
            char hex[17];
            std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
            o.insert(lambda_tag_at,
                std::string(" namespace { constexpr const char* hot_lambda_layout = \"") + hex + "\"; " + tags + "}");
        }
    }
    // A module with reloadable lambdas gives their records to the registry.
    if (!lambda_tags.empty() || o.s.find("hot::make_lambda") != std::string::npos)
        o.w("    hot::flush_lambdas(reg);\n");
    // The function table of the unit: an importer calls a public free function through it
    // (hot::call_fn). The key is the C++ function type.
    // The module attribute [fn_invoker("MACRO")]: "<name>@call" holds MACRO(hot_fn_<name>) for
    // each public free function without overloads. The key is the type of the macro result.
    // An optimized AOT unit with the attribute keeps its function table.
    std::string invoker;
    for (const hotc::ast::ModuleAttrs& ma : sc.module_attrs)
        if (ma.has_fn_invoker)
            invoker = ma.fn_invoker;
    res.keeps_fn_table = opt.aot_optimized && !invoker.empty();
    if (!opt.aot_optimized || !invoker.empty())
    {
        // A static method of a class has the key "C::F".
        for (const ClassDef& cd : sc.classes)
            if (cd.foreign_unit.empty() && !cd.is_private)
                for (const Method& m : cd.statics)
                    if (m.access != hotc::ast::Access::Private)
                        if (auto it = lowered_statics.find(cd.name + "::" + m.name); it != lowered_statics.end())
                            o.w("    reg.add_fn(\"" + cd.name + "::" + m.name + "\", typeid(decltype("
                                + (cd.ns.empty() ? std::string() : hotc::ast::gen_namespace(cd.ns) + "::") + it->second.symbol
                                + ")).name(), reinterpret_cast<void*>(&"
                                + (cd.ns.empty() ? std::string() : hotc::ast::gen_namespace(cd.ns) + "::") + it->second.symbol
                                + "));\n");
        for (const Method& m : fn_cls.statics)
            if (m.foreign_unit.empty() && m.access != hotc::ast::Access::Private && m.name != "main")
                if (auto it = lowered_statics.find(m.name); it != lowered_statics.end())
                    o.w("    reg.add_fn(\"" + m.name + "\", typeid(decltype(" + it->second.symbol + ")).name(), reinterpret_cast<void*>(&"
                        + it->second.symbol + "));\n");
        if (!invoker.empty())
        {
            std::set<std::string> generated;
            for (const auto& g : sc.generic_display)
                generated.insert(g.first);
            for (const Method& m : fn_cls.statics)
                if (m.foreign_unit.empty() && m.access != hotc::ast::Access::Private && m.name != "main"
                    && m.src_name.empty() && !generated.count(m.name))
                    if (auto it = lowered_statics.find(m.name); it != lowered_statics.end())
                        o.w("    { auto hot_inv = " + invoker + "(" + it->second.symbol + "); reg.add_fn(\"" + m.name
                            + "@call\", typeid(hot_inv).name(), reinterpret_cast<void*>(hot_inv)); }\n");
        }
    }
    // The type records of design 15: each public class, struct and enum of the unit. The tables are
    // statics of this function, so a static of another unit never reads them before they are made.
    if (!sc.is_cpp)
    {
        std::set<std::string> registered;
        for (const auto& r : registers)
            registered.insert(r.first);
        auto attrs = [&](const std::string& id, const std::vector<hotc::ast::AttrUse>& uses)
        {
            std::string rows;
            for (const hotc::ast::AttrUse& u : uses)
            {
                const ClassDef* a = hotc::attribute_struct(sc, u.name);
                if (!a)
                    continue;
                const std::string v = "hot_attr_" + id + "_" + a->name;
                o.w("    static const " + a->name + " " + v + " = [] {\n        " + a->name + " v{};\n");
                for (const hotc::AttrValue& f : hotc::attr_values(*a, u))
                    if (f.arg)
                        o.w("        v." + f.field->name + " = " + attr_constant(*f.arg) + ";\n");
                o.w("        return v;\n    }();\n");
                rows += "{\"" + a->key_name() + "\", &" + v + "}, ";
            }
            if (rows.empty())
                return std::string("nullptr");
            o.w("    static const hot::TypeAttr hot_tattrs_" + id + "[] = {" + rows + "{nullptr, nullptr}};\n");
            return "hot_tattrs_" + id;
        };
        for (const ClassDef& cd : sc.classes)
        {
            if (!cd.foreign_unit.empty() || cd.iface_parent || imported(cd.pos))
                continue;
            const std::string id = cd.name;
            const std::string at = attrs(id, cd.uses);
            // The keys of the class and its bases: a script name, or the typeid of the native root base.
            // Each native base of the chain has a cast from the shell (design 15:111). A base that is
            // two times in the tree is ambiguous: it has no entry.
            std::string supers, casts;
            const ClassDef* c = &cd;
            for (; c; c = script_parent(*c))
                supers += "\"" + c->key_name() + "\", ", casts += "nullptr, ";
            const bool cls = registered.count(cd.name) && !cd.is_value;
            if (cls && !script_root(cd)->base.empty())
            {
                std::vector<std::string> natives{script_root(cd)->base};
                if (auto it = bases.find(script_root(cd)->base); it != bases.end())
                    natives.insert(natives.end(), it->second.bases.begin(), it->second.bases.end());
                for (const std::string& b : natives)
                    if (std::count(natives.begin(), natives.end(), b) == 1)
                    {
                        supers += "typeid(" + b + ").name(), ";
                        casts += "[](hot::ShellCore* s) -> void* { return static_cast<" + b + "*>(static_cast<" + cd.name
                            + "_Shell*>(s)); }, ";
                    }
            }
            const ClassDef* par = script_parent(cd);
            o.w("    static const char* const hot_tsupers_" + id + "[] = {" + supers + "nullptr};\n");
            if (cls)
                o.w("    static void* (*const hot_tcasts_" + id + "[])(hot::ShellCore*) = {" + casts + "nullptr};\n");
            o.w("    static const hot::TypeRecord hot_trec_" + id + "{\"" + cd.key_name() + "\", "
                + (par ? "\"" + par->key_name() + "\"" : std::string("nullptr")) + ", hot_tsupers_" + id + ", " + at
                + ", " + (cls ? "&" + cd.name + "_record, hot_tcasts_" + id : std::string("nullptr, nullptr")) + "};\n");
            o.w("    reg.add_type(&hot_trec_" + id + ");\n");
        }
        for (const hotc::ast::EnumDef& en : sc.enums)
        {
            if (imported(en.pos))
                continue;
            const std::string at = attrs(en.name, en.uses);
            o.w("    static const char* const hot_tsupers_" + en.name + "[] = {\"" + en.name + "\", nullptr};\n");
            o.w("    static const hot::TypeRecord hot_trec_" + en.name + "{\"" + en.name + "\", nullptr, hot_tsupers_"
                + en.name + ", " + at + ", nullptr};\n");
            o.w("    reg.add_type(&hot_trec_" + en.name + ");\n");
        }
    }
    for (const auto& t : flag_regs)
        o.w(t);
    for (const auto& t : thunk_regs)
        o.w(t);
    o.w("}\n");

    // The headers of the used entries go to the blank line (format_include_pos). The default entries
    // need no line: the generated file has their headers. A second header needs a "#line" after it,
    // so the line numbers after it do not change.
    {
        const hotc::StdEntries& now = types.entries();
        // An index or a foreach of the unit can read a native vector that no written type names, for
        // example "native.GetItems()[i]": then the unit uses the entries with a bounds check (HOT-161).
        bool checked_access = false;
        {
            auto fe = [&](const hotc::ast::Expr& e) { checked_access = checked_access || std::holds_alternative<hotc::ast::IndexExpr>(e.v); };
            auto fs = [&](const hotc::ast::Stmt& st) { checked_access = checked_access || std::holds_alternative<hotc::ast::ForOfStmt>(st.v); };
            auto w = hotc::walk::make_walker(fe, fs);
            auto fields = [&](const std::vector<hotc::ast::Field>& fs_) { for (const auto& f : fs_) w.expr(f.init); };
            auto methods = [&](const std::vector<hotc::ast::Method>& ms) { for (const auto& m : ms) w.block(m.body); };
            fields(sc.consts);
            fields(sc.vars);
            methods(sc.fns);
            methods(sc.var_hooks);
            methods(fn_cls.statics); // the free functions: they move there from sc.fns (HOT-170)
            for (const hotc::ast::ClassDef& c : sc.classes)
            {
                fields(c.fields);
                methods(c.methods);
                methods(c.statics);
                methods(c.dtors);
                for (const auto& k : c.ctors)
                    w.block(k.body);
                for (const auto& p : c.props)
                {
                    if (p.get_body)
                        w.block(*p.get_body);
                    if (p.set_body)
                        w.block(*p.set_body);
                }
            }
        }
        if (checked_access)
            for (hotc::StdTypes m : {hotc::StdTypes::Vector, hotc::StdTypes::Array, hotc::StdTypes::Deque, hotc::StdTypes::Span})
                if (!query_answers[kHeadQuery + head_key(entries.entry[static_cast<size_t>(m)].type.path)].empty() && entry_moved(m))
                    entries.used[static_cast<size_t>(m)] = true;
        // A written type uses an entry when the probe gives both the same head: "ea.string" uses
        // the entry "eastl::string", because "ea" is an alias of "eastl" (HOT-157).
        for (size_t m = 0; m < hotc::kStdTypesCount; ++m)
            if (const std::string& head = query_answers[kHeadQuery + head_key(entries.entry[m].type.path)];
                !head.empty() && entry_moved(static_cast<hotc::StdTypes>(m)))
            {
                for (const std::vector<std::string>& path : entries.heads)
                    entries.used[m] = entries.used[m] || query_answers[kHeadQuery + head_key(path)] == head;
                // A "var" local from a native call has no written type: the probe gives its head (HOT-161).
                for (const auto& [d, q] : native_q.vars)
                    entries.used[m] = entries.used[m] || query_answers[kVarHeadQuery + q] == head;
                // The trait of a bare stub "[native, checked] eastl.vector;" names the type of the entry.
                entries.used[m] = entries.used[m] || std::find(stub_spec_heads.begin(), stub_spec_heads.end(), head) != stub_spec_heads.end();
            }
        // The trait of an entry needs the header: it fills its blank line only for a used entry.
        for (auto it = entry_specs.rbegin(); it != entry_specs.rend(); ++it)
            if (const size_t m = static_cast<size_t>(it->first->entry); now.used[m] || entries.used[m])
                o.insert(it->second, "namespace hot { " + it->first->text + " }");
        std::vector<std::string> heads;
        auto add = [&heads](const std::string& h)
        {
            if (!h.empty() && std::find(heads.begin(), heads.end(), h) == heads.end())
                heads.push_back(h);
        };
        if (uses_format)
            add(now.head(hotc::StdTypes::Format));
        for (size_t i = 0; i < hotc::kStdTypesCount; ++i)
            if ((now.used[i] || entries.used[i]) && now.entry[i].from_user)
                add(now.entry[i].header);
        std::string text;
        for (const std::string& h : heads)
            text += (text.empty() ? "" : "\n") + std::string("#include ") + h;
        if (heads.size() > 1)
            text += "\n#line " + std::to_string(std::count(o.s.begin(), o.s.begin() + format_include_pos, '\n') + 2)
                + " \"" + esc(opt.output) + "\"";
        if (!text.empty())
            o.insert(format_include_pos, text);
    }
    res.cpp = o.s;
    if (opt.aot)
    {
        std::string iface;
        for (const Out::Piece& p : o.pieces)
            iface += p.before + o.s.substr(p.begin, p.end - p.begin) + p.after;
        res.iface_header = iface;
    }
    // A segment of an imported script holds a position of the map. It becomes the file number
    // and the offset in the text of that file.
    for (const ImportedFile& f : imported_files)
        res.source_map.add_file(f.file, f.text);
    for (hotc::SourceSegment g : o.segs)
    {
        for (size_t i = imported_files.size(); i-- > 0;)
        {
            if (g.script_begin < imported_files[i].base)
                continue;
            g.file = static_cast<uint32_t>(i + 1);
            g.script_begin -= imported_files[i].base;
            break;
        }
        res.source_map.add(g);
    }
    res.source_map.build(in.script_text, res.cpp);
    res.slots_out = manifest_text(new_manifest);
    for (const auto& l : sig_lines)
        res.sigs_out += l;
    for (const auto& l : field_lines)
        res.sigs_out += l;
}

} // namespace

namespace hotc
{

namespace
{

std::vector<uint32_t> line_starts(std::string_view text)
{
    std::vector<uint32_t> v{0};
    for (size_t i = 0; i < text.size(); ++i)
        if (text[i] == '\n')
            v.push_back(static_cast<uint32_t>(i + 1));
    return v;
}

// The byte offset of a 1-based line and column, or no value when the line does not exist.
std::optional<uint32_t> offset_of(const std::vector<uint32_t>& starts, int line, int col)
{
    if (line < 1 || col < 1 || static_cast<size_t>(line) > starts.size())
        return std::nullopt;
    return starts[static_cast<size_t>(line) - 1] + static_cast<uint32_t>(col - 1);
}

SourcePos pos_of(const std::vector<uint32_t>& starts, uint32_t off)
{
    const auto it = std::upper_bound(starts.begin(), starts.end(), off);
    const int line = static_cast<int>(it - starts.begin());
    return {line, static_cast<int>(off - starts[static_cast<size_t>(line) - 1]) + 1};
}

} // namespace

void SourceMap::build(std::string_view script, std::string_view generated)
{
    std::stable_sort(segments_.begin(), segments_.end(),
        [](const SourceSegment& a, const SourceSegment& b) { return a.gen_begin < b.gen_begin; });
    by_script_.resize(segments_.size());
    for (size_t i = 0; i < by_script_.size(); ++i)
        by_script_[i] = static_cast<uint32_t>(i);
    std::stable_sort(by_script_.begin(), by_script_.end(), [&](uint32_t a, uint32_t b)
    {
        return std::tie(segments_[a].file, segments_[a].script_begin)
            < std::tie(segments_[b].file, segments_[b].script_begin);
    });
    max_end_.resize(by_script_.size());
    for (size_t i = 0; i < by_script_.size(); ++i)
    {
        const SourceSegment& g = segments_[by_script_[i]];
        const uint32_t end = g.script_begin + g.script_len;
        const bool same_file = i > 0 && segments_[by_script_[i - 1]].file == g.file;
        max_end_[i] = same_file ? std::max(max_end_[i - 1], end) : end;
    }
    script_lines_.clear();
    script_lines_.push_back(line_starts(script));
    for (const SourceFile& f : files_)
        script_lines_.push_back(line_starts(f.text));
    gen_lines_ = line_starts(generated);
}

std::optional<SourceLocation> SourceMap::locate(int gen_line, int gen_col) const
{
    const auto off = offset_of(gen_lines_, gen_line, gen_col);
    if (!off || segments_.empty())
        return std::nullopt;
    // The last segment that starts at or before the offset.
    auto it = std::upper_bound(
        segments_.begin(), segments_.end(), *off, [](uint32_t o, const SourceSegment& g) { return o < g.gen_begin; });
    if (it == segments_.begin())
        return std::nullopt;
    --it;
    if (*off >= it->gen_begin + it->gen_len)
        return std::nullopt;
    if (it->file >= script_lines_.size())
        return std::nullopt;
    const uint32_t d = *off - it->gen_begin;
    return SourceLocation{
        it->file, pos_of(script_lines_[it->file], it->script_begin + (it->script_len == it->gen_len ? d : 0))};
}

std::optional<SourcePos> SourceMap::map_to_script(int gen_line, int gen_col) const
{
    const auto loc = locate(gen_line, gen_col);
    if (!loc || loc->file != 0)
        return std::nullopt;
    return loc->pos;
}

std::optional<SourcePos> SourceMap::map_to_generated(int script_line, int script_col) const
{
    return map_to_generated(0, script_line, script_col);
}

std::optional<SourcePos> SourceMap::map_to_generated(uint32_t file, int script_line, int script_col) const
{
    if (file >= script_lines_.size())
        return std::nullopt;
    const auto off = offset_of(script_lines_[file], script_line, script_col);
    if (!off || by_script_.empty())
        return std::nullopt;
    // The segments of the file that start at or before the offset.
    auto it = std::upper_bound(by_script_.begin(), by_script_.end(), std::make_pair(file, *off),
        [&](const std::pair<uint32_t, uint32_t>& key, uint32_t i)
    { return key < std::make_pair(segments_[i].file, segments_[i].script_begin); });
    if (it == by_script_.begin() || segments_[*(it - 1)].file != file)
        return std::nullopt;
    // First look at the nearest segments: the innermost one that holds the offset wins.
    // Else a binary search on max_end_ (it never decreases) finds the outermost segment that holds
    // the offset. A walk back from the last candidate then finds the innermost one.
    auto hit = by_script_.end();
    int tries = 0;
    for (auto cur = it; cur != by_script_.begin() && tries < 16; ++tries)
    {
        --cur;
        const SourceSegment& g = segments_[*cur];
        if (g.file != file)
            break;
        if (*off < g.script_begin + g.script_len)
        {
            hit = cur;
            break;
        }
    }
    if (hit == by_script_.end())
    {
        const size_t last = static_cast<size_t>(it - by_script_.begin()) - 1;
        const auto file_first = std::lower_bound(by_script_.begin(), by_script_.end(), file,
            [&](uint32_t i, uint32_t f) { return segments_[i].file < f; });
        const auto first = static_cast<size_t>(file_first - by_script_.begin());
        // The first entry whose running maximum end is above the offset: it holds the offset.
        // No entry before it ends above the offset, so the walk back below stops at it.
        const auto m = std::upper_bound(max_end_.begin() + static_cast<std::ptrdiff_t>(first),
            max_end_.begin() + static_cast<std::ptrdiff_t>(last) + 1, *off);
        if (m == max_end_.begin() + static_cast<std::ptrdiff_t>(last) + 1)
            return std::nullopt;
        for (auto k = static_cast<std::ptrdiff_t>(last); k >= m - max_end_.begin(); --k)
        {
            const SourceSegment& c = segments_[by_script_[static_cast<size_t>(k)]];
            if (*off < c.script_begin + c.script_len)
            {
                hit = by_script_.begin() + k;
                break;
            }
        }
    }
    // Several segments can start at the same offset: take the first one in the generated text.
    const SourceSegment& g = segments_[*hit];
    auto first = hit;
    // A tied segment must hold the offset too.
    while (first != by_script_.begin() && segments_[*(first - 1)].file == file
        && segments_[*(first - 1)].script_begin == g.script_begin
        && *off < segments_[*(first - 1)].script_begin + segments_[*(first - 1)].script_len)
        --first;
    const SourceSegment& f = segments_[*first];
    // A segment with script_len != gen_len has no safe 1:1 column map (the text differs).
    // Such a segment maps only to its start. The same rule is in locate().
    const uint32_t d = *off - f.script_begin;
    return pos_of(gen_lines_, f.gen_begin + (f.script_len == f.gen_len ? d : 0));
}

namespace
{
// The target and the sysroot of the parse: the given values, else the defaults of the build.
std::pair<std::string, std::string> parse_target(const std::string& target_in, const std::string& sysroot_in)
{
    std::string target = target_in, sysroot = sysroot_in;
#ifdef HOT_PARSE_TARGET
    if (target.empty())
        target = HOT_PARSE_TARGET;
#endif
#ifdef HOT_PARSE_SYSROOT
    if (sysroot.empty())
        sysroot = HOT_PARSE_SYSROOT;
#endif
    return {target, sysroot};
}
} // namespace

std::string target_parse_error(const std::string& target_in, const std::string& sysroot_in)
{
    const auto [target, sysroot] = parse_target(target_in, sysroot_in);
    return hot::mingw_sysroot_error(target, sysroot);
}

std::vector<std::string> target_parse_args(const std::string& target_in, const std::string& sysroot_in)
{
    const auto [target, sysroot] = parse_target(target_in, sysroot_in);
    std::vector<std::string> args;
    if (!target.empty())
    {
        args.push_back("-target");
        args.push_back(target);
    }
    if (!sysroot.empty())
        args.push_back("--sysroot=" + clang_path(sysroot));
    // A MinGW target parses with the libstdc++ headers of the sysroot. The link flags do not apply.
    const std::vector<std::string> mingw = hot::mingw_target_flags(target, sysroot);
    for (size_t i = 0; i < mingw.size(); ++i)
    {
        if (mingw[i] == "-nostdinc++")
            args.push_back(mingw[i]);
        else if (mingw[i] == "-isystem" && i + 1 < mingw.size())
        {
            args.push_back(mingw[i]);
            args.push_back(clang_path(mingw[++i]));
        }
    }
    return args;
}

void register_llvm_targets()
{
    static std::once_flag flag;
    std::call_once(flag, [] { clang_disposeIndex(clang_createIndex(0, 0)); });
}

TranslateResult translate(const TranslateOptions& in)
{
    TranslatorSession session;
    session.set_tu_cache_limit(0); // one call: no preamble and no kept unit
    return translate(in, session);
}

TranslateResult translate(const TranslateOptions& in, TranslatorSession& session)
{
    TranslateResult res;
    g_diag.clear();
    g_generic_display.clear();
    g_script = in.script_name;
    try
    {
        translate_impl(in, *session.impl_, res);
        res.ok = true;
    }
    catch (const TranslateAbort&)
    {
        res.ok = false;
        res.cpp.clear();
        res.slots_out.clear();
        res.sigs_out.clear();
    }
    catch (const std::logic_error& e)
    { // an internal check of the translator failed: a diagnostic, no crash of a tool
        static const std::string prefix = "internal error: ";
        const std::string what = e.what();
        g_diag.add_line(0, what.compare(0, prefix.size(), prefix) == 0 ? what : prefix + what);
        res.ok = false;
        res.cpp.clear();
        res.slots_out.clear();
        res.sigs_out.clear();
    }
    res.slots_removed = false;
    // A message names an instantiation of a generic as the script writes it: "Box<int>".
    for (std::vector<hotc::Diag>* list : {&g_diag.items, &g_diag.warnings})
        for (hotc::Diag& d : *list)
            d.msg = show_generic_names(std::move(d.msg), g_generic_display);
    // The C++ compiler messages get the same names (rewrite_diagnostic()).
    res.source_map.set_generic_names(std::move(g_generic_display));
    g_generic_display.clear();
    res.diagnostics = g_diag.format(g_script);
    res.warnings = g_diag.format_warnings(g_script);
    return res;
}

} // namespace hotc

namespace hotc
{

namespace
{

SourcePos src_pos(const LineMap& map, uint32_t off)
{
    return {map.line(off), map.col(off)};
}

// Replaces the bytes of [begin, end) with spaces. The line breaks stay, so no position moves.
void blank(std::string& text, size_t begin, size_t end)
{
    end = std::min(end, text.size());
    for (size_t i = begin; i < end; ++i)
        if (text[i] != '\n')
            text[i] = ' ';
}

size_t line_begin(const std::string& text, size_t off)
{
    const size_t nl = off == 0 ? std::string::npos : text.rfind('\n', off - 1);
    return nl == std::string::npos ? 0 : nl + 1;
}

size_t line_end(const std::string& text, size_t off)
{
    const size_t nl = text.find('\n', off);
    return nl == std::string::npos ? text.size() : nl;
}

} // namespace

// The offset of the first whole word "name" at or after "from", or "from".
uint32_t find_word(const std::string& text, uint32_t from, const std::string& name)
{
    auto is_id = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (size_t at = text.find(name, from); at != std::string::npos; at = text.find(name, at + 1))
    {
        const bool left = at == 0 || !is_id(text[at - 1]);
        const bool right = at + name.size() >= text.size() || !is_id(text[at + name.size()]);
        if (left && right)
            return static_cast<uint32_t>(at);
    }
    return from;
}

// The depth of the braces in text[from, to): "{" counts 1, "}" counts -1. Strings, chars and comments
// have no braces. "first_open" gets the offset of the first "{" (npos: none).
static int brace_depth(const std::string& text, size_t from, size_t to, size_t* first_open = nullptr)
{
    int depth = 0;
    if (first_open)
        *first_open = std::string::npos;
    to = std::min(to, text.size());
    for (size_t i = from; i < to; ++i)
    {
        const char ch = text[i];
        if (ch == '"' || ch == '\'')
        {
            for (++i; i < to && text[i] != ch && text[i] != '\n'; ++i)
                if (text[i] == '\\')
                    ++i;
        }
        else if (ch == '/' && i + 1 < to && text[i + 1] == '/')
        {
            while (i < to && text[i] != '\n')
                ++i;
        }
        else if (ch == '/' && i + 1 < to && text[i + 1] == '*')
        {
            const size_t end = text.find("*/", i + 2);
            i = end == std::string::npos ? to : end + 1;
        }
        else if (ch == '{')
        {
            if (first_open && *first_open == std::string::npos)
                *first_open = i;
            ++depth;
        }
        else if (ch == '}')
            --depth;
    }
    return depth;
}

// A path with "/" separators, without "." segments and with ".." segments folded. A leading ".."
// goes away: the rest is compared at a separator boundary. The error text of libclang has the
// spelling of the include, so both sides use this form.
static std::string normalize_import_path(const std::string& path)
{
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= path.size())
    {
        size_t j = path.find_first_of("/\\", i);
        if (j == std::string::npos)
            j = path.size();
        const std::string seg = path.substr(i, j - i);
        if (seg == "..")
        {
            if (!parts.empty())
                parts.pop_back();
        }
        else if (!seg.empty() && seg != ".")
            parts.push_back(seg);
        i = j + 1;
    }
    std::string out;
    for (const std::string& seg : parts)
        out += (out.empty() ? "" : "/") + seg;
    return out;
}

AnalyzeResult analyze(const std::string& text, const TranslateOptions& options)
{
    TranslatorSession session;
    session.set_tu_cache_limit(0);
    return analyze(text, options, session);
}

std::string ref_file_id(const std::string& path)
{
    if (path.empty())
        return std::string();
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(path, ec);
    return (ec ? std::filesystem::path(path) : abs).lexically_normal().generic_string();
}

AnalyzeResult analyze(const std::string& text, const TranslateOptions& options, TranslatorSession& session)
{
    AnalyzeResult res;
    const LineMap map(text);
    Diagnostics diag;
    // The entries and the array template of the module: the default of the preludes, then the script.
    StdEntries entries = StdEntries::defaults(options.format_lib, options.view_type);
    for (const auto& [pname, ptext] : options.preludes)
    {
        const LineMap pmap(ptext);
        Diagnostics pd;
        apply_file_entries(entries, parse_script(ptext, pmap, pd));
    }
    const std::string host_array_tpl = array_tpl_of(entries.entry[static_cast<size_t>(StdTypes::Array)]);
    struct EntriesGuard // the template of "T[]" for this parse
    {
        StdEntries* old = surface_entries();
        ~EntriesGuard() { surface_entries() = old; }
    } entries_guard;
    surface_entries() = &entries;
    // MIGRATION-TEMP: remove after migration (marks for the migrate rules): only the main text gives marks
    const ast::Script sc = [&] {
        const MigrateMarksMainScope marks_main;
        return parse_script_array(text, map, diag, host_array_tpl);
    }();

    for (const Diag& d : diag.items)
        res.errors.push_back({{d.line, d.col}, d.pos, d.msg});
    for (uint32_t h : diag.member_holes)
        res.completion_points.push_back(src_pos(map, h));

    apply_file_entries(entries, sc);

    // The ranges of the members, as (begin, end) byte offsets. The class facts and the map use them.
    std::vector<std::pair<size_t, size_t>> ranges;
    // The same for all members, also the fields. The retry after a translation error uses it.
    std::vector<std::pair<size_t, size_t>> all_ranges;
    std::set<size_t> tail_begins; // the members whose body is one brace block
    for (const ast::ClassDef& c : sc.classes)
    {
        AnalyzedClass ac;
        ac.name = c.name;
        ac.base = c.base;
        ac.begin = src_pos(map, c.pos);
        ac.attributes = c.attributes;
        auto add = [&](const char* kind, const std::string& name, uint32_t begin, uint32_t end, bool body,
                       const std::string& alias = std::string(),
                       const std::vector<ast::FieldTag>* tags = nullptr)
        {
            uint32_t e = std::max(end, begin + static_cast<uint32_t>(name.size()));
            // The end of a property with accessor bodies is the end of the last accessor. The range
            // includes the closing brace of the property too.
            if (body && std::string_view(kind) == "property")
            {
                int depth = brace_depth(text, begin, e);
                for (uint32_t i = e; depth > 0 && i < text.size(); ++i)
                {
                    if (text[i] == '}')
                    {
                        e = i + 1;
                        --depth;
                    }
                    else if (text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n')
                        break;
                }
            }
            ac.members.push_back({kind, name, src_pos(map, begin), src_pos(map, e), alias, {}});
            if (tags)
                for (const ast::FieldTag& t : *tags)
                    ac.members.back().attributes.push_back(t.name);
            if (body)
                ranges.emplace_back(begin, e);
            if (body && std::string_view(kind) != "property")
                tail_begins.insert(begin); // a method, a constructor or a destructor
            all_ranges.emplace_back(begin, e);
        };
        for (const ast::Field& f : c.fields)
            add("field", f.name, f.pos, f.has_init ? f.init_span.end + 1 : 0, false, f.alias,
                &f.attributes);
        // The pos of a method is the start of its type. The name comes after it.
        for (const ast::Method& m : c.methods)
            add("method", m.name, find_word(text, m.pos, m.name), m.end_pos + 1, true);
        for (const ast::Ctor& k : c.ctors)
            add("constructor", c.name, k.pos, k.end_pos + 1, true);
        for (const ast::Method& d : c.dtors)
            add("destructor", d.name, d.pos, d.end_pos + 1, true);
        for (const ast::Property& p : c.props)
            add("property", p.name, p.pos,
                std::max({p.has_init ? p.init_span.end + 1 : 0, p.get_body ? p.get_span.end + 1 : 0,
                    p.set_body ? p.set_span.end + 1 : 0}),
                p.get_body || p.set_body, std::string(), &p.attributes);
        std::stable_sort(ac.members.begin(), ac.members.end(), [](const AnalyzedMember& a, const AnalyzedMember& b)
        { return std::tie(a.begin.line, a.begin.col) < std::tie(b.begin.line, b.begin.col); });
        // The static members. The parser moved a constant and a static field to the script lists,
        // with the owner and the name "Class__Name".
        auto add_static = [&](const char* kind, const std::string& name, uint32_t from)
        {
            const uint32_t b = find_word(text, from, name);
            if (text.compare(b, name.size(), name) != 0)
                return; // find_word gives "from" on a miss: no place, no entry
            ac.statics.push_back({kind, name, src_pos(map, b), src_pos(map, b + static_cast<uint32_t>(name.size())), ""});
        };
        const std::string prefix = c.name + "__";
        for (const ast::Field& f : sc.consts)
            if (f.owner == c.name && f.name.compare(0, prefix.size(), prefix) == 0)
                add_static("const", f.name.substr(prefix.size()), f.pos);
        for (const ast::Field& f : sc.vars)
            if (f.owner == c.name && f.name.compare(0, prefix.size(), prefix) == 0)
                add_static("static field", f.name.substr(prefix.size()), f.pos);
        for (const ast::Method& m : c.statics)
            add_static("static method", m.name, m.pos);
        std::stable_sort(ac.statics.begin(), ac.statics.end(), [](const AnalyzedMember& a, const AnalyzedMember& b)
        { return std::tie(a.begin.line, a.begin.col) < std::tie(b.begin.line, b.begin.col); });
        res.classes.push_back(std::move(ac));
    }
    // The script interfaces are facts of the kind "interface". Their methods are members.
    for (const ast::InterfaceDef& d : sc.interfaces)
    {
        AnalyzedClass ai;
        ai.name = d.name;
        ai.is_interface = true;
        ai.begin = src_pos(map, d.pos);
        for (const ast::Method& m : d.methods)
        {
            const uint32_t b = find_word(text, m.pos, m.name);
            ai.members.push_back({"method", m.name, src_pos(map, b), src_pos(map, b + static_cast<uint32_t>(m.name.size()))});
        }
        std::stable_sort(ai.members.begin(), ai.members.end(), [](const AnalyzedMember& a, const AnalyzedMember& b)
        { return std::tie(a.begin.line, a.begin.col) < std::tie(b.begin.line, b.begin.col); });
        res.classes.push_back(std::move(ai));
    }
    // The facts keep the source order of the types.
    std::stable_sort(res.classes.begin(), res.classes.end(), [](const AnalyzedClass& a, const AnalyzedClass& b)
    { return std::tie(a.begin.line, a.begin.col) < std::tie(b.begin.line, b.begin.col); });

    // The text for the translation. A member that holds an error, or a line that holds an
    // error outside a member, is replaced by white space. The offsets stay the same.
    std::string valid = text;
    // A syntax error in a method body blanks from the error statement to the end of the body, and
    // the closing braces stay. If this is not possible, the whole member goes. A later error of the
    // translation at this member blanks the whole member (the retry below).
    auto blank_tail = [&](size_t b, size_t e, size_t pos)
    {
        if (!tail_begins.count(b))
        {
            blank(valid, line_begin(valid, b), e); // a property: the accessors have more blocks
            return;
        }
        size_t st = std::min(pos, e - 1);
        while (st > b && text[st - 1] != ';' && text[st - 1] != '{' && text[st - 1] != '}')
            --st;
        size_t open = std::string::npos;
        const int depth = brace_depth(text, b, st, &open);
        if (open == std::string::npos || depth < 1 || text[e - 1] != '}' || e - st <= static_cast<size_t>(depth))
        {
            blank(valid, line_begin(valid, b), e);
            return;
        }
        blank(valid, st, e);
        for (int k = 1; k <= depth; ++k)
            valid[e - k] = '}';
    };
    std::map<size_t, std::pair<size_t, size_t>> first_error; // member begin: end, first error
    for (const Diag& d : diag.items)
    {
        bool in_member = false;
        for (const auto& [b, e] : ranges)
            if (d.pos >= b && d.pos < e)
            {
                auto it = first_error.emplace(b, std::make_pair(e, d.pos)).first;
                it->second.second = std::min<size_t>(it->second.second, d.pos);
                in_member = true;
            }
        if (!in_member)
            blank(valid, line_begin(valid, d.pos), line_end(valid, d.pos));
    }
    for (const auto& [b, v] : first_error)
        blank_tail(b, v.first, v.second);
    TranslateOptions o = options;
    o.script_text = valid;
    TranslateResult tr = translate(o, session);
    auto add_timing = [&res](const TranslateTiming& t)
    {
        res.timing.parse_ns += t.parse_ns;
        res.timing.parse_wait_ns += t.parse_wait_ns;
        res.timing.parses += t.parses;
        res.timing.reparse_ns += t.reparse_ns;
        res.timing.stamps_ns += t.stamps_ns;
        res.timing.walk_ns += t.walk_ns;
        res.timing.root_walks += t.root_walks;
        res.timing.unit_reused += t.unit_reused;
        res.timing.preamble_builds += t.preamble_builds;
        if (res.timing.absent == 0)
            res.timing.first_absent = t.first_absent;
        res.timing.absent += t.absent;
        res.timing.body_unknown += t.body_unknown;
        res.timing.front_ns += t.front_ns;
        res.timing.lower_ns += t.lower_ns;
        res.timing.check_ns += t.check_ns;
        res.timing.emit_ns += t.emit_ns;
        res.timing.import_read_ns += t.import_read_ns;
        res.timing.import_parse_ns += t.import_parse_ns;
        res.timing.import_view_ns += t.import_view_ns;
        res.timing.import_copy_ns += t.import_copy_ns;
        res.timing.import_cache_hits += t.import_cache_hits;
        res.timing.import_cache_misses += t.import_cache_misses;
        res.timing.foreign_class_ns += t.foreign_class_ns;
        res.timing.foreign_classes += t.foreign_classes;
        res.timing.own_class_ns += t.own_class_ns;
        res.timing.own_classes += t.own_classes;
        res.timing.check_class_ns += t.check_class_ns;
        for (int k = 0; k < 16; ++k)
            res.timing.front_step_ns[k] += t.front_step_ns[k];
        for (int f = 0; f < 2; ++f)
            for (int k = 0; k < 40; ++k)
                res.timing.step_ns[f][k] += t.step_ns[f][k];
        ++res.passes;
    };
    add_timing(tr.timing);
    if (!tr.base_virtuals.empty())
        res.base_virtuals = tr.base_virtuals;
    if (diag.items.empty())
    {
        res.ok = tr.ok;
        res.diagnostics = tr.diagnostics;
        res.warnings = tr.warnings;
    }
    // A semantic error in one member must not remove the text of the other members. After a failed
    // translation, the retry blanks the smallest region at each error position: the member, then
    // the base list of the class, then the whole class. The retry stops after 4 passes, or when no
    // new region is left. The result keeps "ok" and the diagnostics of the first translation.
    {
        std::set<std::pair<size_t, size_t>> blanked;
        // An empty name stays empty: the diagnostics then start with ":line:col", as in the translation.
        const std::string& script_name = options.script_name;
        bool lenient_tried = false;
        for (int pass = 0; pass < 4 && !tr.ok; ++pass)
        {
            // An error in another file: first one retry with lenient imports. The valid parts of an
            // import with a syntax error stay usable, so its "using" line stays. If the error is not
            // a syntax error, the retry gives the same error and the blank below handles it.
            if (!lenient_tried)
            {
                bool foreign = false;
                std::istringstream all(tr.diagnostics);
                for (std::string ln; std::getline(all, ln);)
                    foreign = foreign || (ln.compare(0, script_name.size() + 1, script_name + ":") != 0
                                             && ln.find(": error: ") != std::string::npos);
                if (foreign)
                {
                    lenient_tried = true;
                    o.lenient_imports = true;
                    tr = translate(o, session);
                    add_timing(tr.timing);
                    if (!tr.base_virtuals.empty())
                        res.base_virtuals = tr.base_virtuals;
                    if (tr.ok)
                        break;
                }
            }
            std::vector<std::pair<size_t, size_t>> regions;
            std::istringstream lines(tr.diagnostics);
            for (std::string ln; std::getline(lines, ln);)
            {
                // "name:line:col: error: text". Only an error in this script has a place here. An
                // error in another file blanks the "using" line of the import that holds it. If no
                // import matches (a nested include), all the imports go.
                if (ln.compare(0, script_name.size() + 1, script_name + ":") != 0)
                {
                    const size_t e = ln.find(": error: ");
                    const size_t e2 = ln.find(": fatal error: ");
                    const size_t at = std::min(e, e2);
                    if (at == std::string::npos)
                        continue;
                    // Cut the ":line:col" after the file name.
                    size_t cut = ln.rfind(':', at - 1);
                    cut = cut == std::string::npos || cut == 0 ? cut : ln.rfind(':', cut - 1);
                    if (cut == std::string::npos || cut == 0)
                        continue;
                    const std::string file = ln.substr(0, cut);
                    bool matched = false;
                    for (const ast::Import& im : sc.imports)
                    {
                        const std::string want = normalize_import_path(im.path);
                        const std::string have = normalize_import_path(file);
                        const bool hit = !im.path.empty() && im.path.front() != '<' && !want.empty() &&
                            have.size() >= want.size() &&
                            have.compare(have.size() - want.size(), want.size(), want) == 0 &&
                            (have.size() == want.size() || have[have.size() - want.size() - 1] == '/');
                        if (!hit)
                            continue;
                        matched = true;
                        const size_t b = line_begin(valid, im.pos), le = line_end(valid, im.pos);
                        if (!blanked.count({b, le}))
                            regions.emplace_back(b, le);
                    }
                    if (!matched)
                        for (const ast::Import& im : sc.imports)
                        {
                            const size_t b = line_begin(valid, im.pos), le = line_end(valid, im.pos);
                            if (im.path.empty() || im.path.front() == '<' || blanked.count({b, le}))
                                continue;
                            regions.emplace_back(b, le);
                        }
                    continue;
                }
                size_t line = 0, col = 0, used = 0;
                if (std::sscanf(ln.c_str() + script_name.size() + 1, "%zu:%zu:%zn", &line, &col, &used) < 2 || line == 0)
                    continue;
                size_t at = 0;
                for (size_t l = 1; l < line && at != std::string::npos; ++l)
                {
                    at = valid.find('\n', at);
                    if (at != std::string::npos)
                        ++at;
                }
                if (at == std::string::npos)
                    continue;
                const size_t pos = std::min(at + (col ? col - 1 : 0), valid.size());
                auto add_region = [&](size_t b, size_t e)
                {
                    if (!blanked.count({b, e}))
                    {
                        regions.emplace_back(b, e);
                        return true;
                    }
                    return false;
                };
                bool found = false;
                for (const auto& [b, e] : all_ranges)
                    if (!found && pos >= line_begin(valid, b) && pos < e) // the type before the name too
                        found = add_region(line_begin(valid, b), e);
                if (found)
                    continue;
                // The class that holds the position: the base list, then the whole class.
                for (const ast::ClassDef& c : sc.classes)
                {
                    const size_t open = text.find('{', c.pos);
                    if (open == std::string::npos || pos < c.pos)
                        continue;
                    // The end of the class: the brace scan skips strings, chars and comments.
                    size_t close = open;
                    for (int depth = 0; close < text.size(); ++close)
                    {
                        const char ch = text[close];
                        if (ch == '"' || ch == '\'')
                        {
                            for (++close; close < text.size() && text[close] != ch && text[close] != '\n'; ++close)
                                if (text[close] == '\\')
                                    ++close;
                        }
                        else if (ch == '/' && close + 1 < text.size() && text[close + 1] == '/')
                        {
                            while (close < text.size() && text[close] != '\n')
                                ++close;
                        }
                        else if (ch == '/' && close + 1 < text.size() && text[close + 1] == '*')
                        {
                            const size_t end = text.find("*/", close + 2);
                            close = end == std::string::npos ? text.size() : end + 1;
                        }
                        else if (ch == '{')
                            ++depth;
                        else if (ch == '}' && --depth == 0)
                            break;
                    }
                    if (pos > close)
                        continue;
                    // The base list only when the error is in it.
                    const size_t colon = text.find(':', c.pos);
                    if (colon != std::string::npos && colon < open && pos >= colon && pos < open && add_region(colon, open))
                        break;
                    add_region(line_begin(valid, c.pos), std::min(close + 1, text.size()));
                    break;
                }
            }
            if (regions.empty())
                break;
            for (const auto& [b, e] : regions)
            {
                blank(valid, b, e);
                blanked.insert({b, e});
            }
            o.script_text = valid;
            tr = translate(o, session);
            add_timing(tr.timing);
            if (!tr.base_virtuals.empty())
                res.base_virtuals = tr.base_virtuals;
        }
    }
    // The blank text has the same offsets and the same lines as "text". So the map is valid for it.
    res.refs = std::move(tr.refs);
    // The refs of a member that a lenient parse lost: no ref is better than the ref of an overload.
    if (!tr.import_lost.empty())
    {
        auto lost = [&](const ResolvedRef& r)
        {
            for (const auto& [file, cls] : tr.import_lost)
                if (((r.decl_file == file || file.empty()) && r.decl.compare(0, cls.size() + 1, cls + ".") == 0)
                    || ((r.near_file == file || file.empty()) && r.near_decl.compare(0, cls.size() + 1, cls + ".") == 0))
                    return true;
            return false;
        };
        res.refs.erase(std::remove_if(res.refs.begin(), res.refs.end(), lost), res.refs.end());
    }
    res.unresolved = std::move(tr.unresolved);
    res.indirect_names = std::move(tr.indirect_names);
    res.raw_ranges = std::move(tr.raw_ranges);
    if (tr.ok)
    {
        res.source_map = std::move(tr.source_map);
        res.cpp = std::move(tr.cpp);
    }
    return res;
}

std::vector<VirtualMethod> virtual_methods(const std::string& text, const TranslateOptions& options,
    TranslatorSession& session, const std::string& class_name)
{
    std::vector<VirtualMethod> out;
    Diagnostics diag;
    const LineMap map(text);
    const ast::Script sc = parse_script_array(text, map, diag, kDefaultArrayTpl);
    // The body of the class can be partly written ("override " and nothing more). A text without
    // that body translates, so the native bases get their facts.
    std::string clean = text;
    for (const ast::ClassDef& c : sc.classes)
        if (c.name == class_name)
        {
            const size_t open = clean.find('{', c.pos);
            int depth = 0;
            for (size_t i = open; open != std::string::npos && i < clean.size(); ++i)
            {
                if (clean[i] == '{')
                    ++depth;
                else if (clean[i] == '}' && --depth == 0)
                    break;
                else if (clean[i] != '\n' && depth > 0)
                    clean[i] = ' ';
            }
        }
    const AnalyzeResult facts = analyze(clean, options, session);
    auto find_class = [&](const std::string& n) -> const ast::ClassDef*
    {
        for (const ast::ClassDef& c : sc.classes)
            if (c.name == n)
                return &c;
        return nullptr;
    };
    auto sig_of = [&](const ast::Method& m, VirtualMethod& v)
    {
        std::string sig = "(";
        for (size_t i = 0; i < m.params.size(); ++i)
        {
            v.param_types.push_back(script_type_text(m.params[i].script_type.empty() ? m.params[i].type : m.params[i].script_type));
            v.param_names.push_back(m.params[i].name);
            sig += (i ? ", " : "") + v.param_types.back() + " " + v.param_names.back();
        }
        v.signature = sig + ")";
    };
    // The methods that the class and the parents that are done already declare: name and count.
    std::set<std::pair<std::string, size_t>> done;
    std::set<std::string> seen;
    const ast::ClassDef* cls = find_class(class_name);
    if (!cls)
        return out;
    for (const ast::Method& m : cls->methods)
        done.insert({m.written_name(), m.params.size()});
    std::vector<std::string> native_bases;
    for (const ast::ClassDef* c = cls; c && seen.insert(c->name).second;)
    {
        for (const std::string& i : c->interfaces)
            native_bases.push_back(i);
        if (c->base.empty())
            break;
        const ast::ClassDef* parent = find_class(c->base);
        if (!parent)
        {
            native_bases.insert(native_bases.begin(), c->base);
            break;
        }
        for (const ast::Method& m : parent->methods)
        {
            if (m.access == ast::Access::Private || !(m.is_virtual || m.is_abstract || m.is_override))
                continue;
            if (!done.insert({m.written_name(), m.params.size()}).second)
                continue;
            VirtualMethod v;
            v.name = m.written_name();
            v.owner = parent->name;
            v.ret_script = m.script_ret.empty() ? (m.ret.empty() ? "void" : script_type_text(m.ret)) : m.script_ret;
            v.pure = m.is_abstract;
            sig_of(m, v);
            out.push_back(std::move(v));
        }
        c = parent;
    }
    for (const std::string& b : native_bases)
    {
        const auto it = facts.base_virtuals.find(b);
        if (it == facts.base_virtuals.end())
            continue;
        for (const VirtualMethod& v : it->second)
            if (done.insert({v.name, v.param_types.size()}).second)
                out.push_back(v);
    }
    return out;
}

AnalyzeResult analyze_cpp(const std::string& text, const std::string& path, const TranslateOptions& options)
{
    TranslatorSession session;
    session.set_tu_cache_limit(0);
    return analyze_cpp(text, path, options, session);
}

AnalyzeResult analyze_cpp(
    const std::string& text, const std::string& path, const TranslateOptions& options, TranslatorSession& session)
{
    AnalyzeResult res;
    TranslateOptions o = options;
    o.script_name = path;
    o.script_text = text;
    if (path.size() < 4 || path.compare(path.size() - 4, 4, ".cpp") != 0)
    {
        res.errors.push_back({{1, 1}, 0, "the script '" + path + "' is not a .cpp file"});
        res.diagnostics = path + ":1:1: error: the script is not a .cpp file\n";
        return res;
    }
    const TranslateResult tr = translate(o, session);
    res.ok = tr.ok;
    res.diagnostics = tr.diagnostics;

    // The line table of the text: the byte offset of the start of each line.
    const std::vector<uint32_t> starts = line_starts(text);

    // Each line is "path:line:col: error: text", "path:line: error: text" or "hotc: error: text".
    const std::string head = path + ":";
    std::istringstream in(tr.diagnostics);
    for (std::string l; std::getline(in, l);)
    {
        int line = 1, col = 1;
        std::string rest;
        if (l.compare(0, head.size(), head) == 0)
        {
            size_t at = head.size();
            size_t used = 0;
            try
            {
                line = std::stoi(l.substr(at), &used);
                at += used;
                if (at < l.size() && l[at] == ':')
                {
                    ++at;
                    col = std::stoi(l.substr(at), &used);
                    at += used;
                }
            }
            catch (const std::exception&)
            {
                continue;
            }
            rest = l.substr(at);
        }
        else if (l.compare(0, 6, "hotc: ") == 0)
            rest = l.substr(4); // ": error: text"
        else
            continue; // an error in another file (a header that libclang reads)
        static const std::string tag = ": error: ";
        static const std::string note_tag = ": note: ";
        const bool is_note = rest.compare(0, note_tag.size(), note_tag) == 0;
        if (!is_note && rest.compare(0, tag.size(), tag) != 0)
            continue;
        line = std::max(line, 1);
        col = std::max(col, 1);
        uint32_t offset = 0;
        if (static_cast<size_t>(line) <= starts.size())
            offset = static_cast<uint32_t>(
                std::min<size_t>(starts[static_cast<size_t>(line) - 1] + static_cast<size_t>(col - 1), text.size()));
        res.errors.push_back({{line, col}, offset, rest.substr(is_note ? note_tag.size() : tag.size()), is_note});
    }
    return res;
}

bool find_import(const TranslateOptions& in, const std::string& path, const std::string& from_dir,
    const std::string& from_unit_dir, std::string& text, std::string& file, std::string& unit)
{
    for (const auto& [name, t] : in.modules)
        if (name == path)
        {
            text = t;
            file = name;
            unit = unit_name_of(std::string(), name);
            return true;
        }
    const std::string input = in.script_name;
    const std::string input_unit =
        in.unit_name.empty() ? std::filesystem::path(in.script_name).stem().string() : in.unit_name;
    // The directories with the unit directory that each one gives.
    std::vector<std::pair<std::string, std::string>> dirs;
    dirs.emplace_back(from_dir, from_unit_dir);
    if (from_dir != dir_of(input))
        dirs.emplace_back(dir_of(input), dir_of(input_unit));
    for (const std::string& d : in.include_dirs)
        dirs.emplace_back(d, std::string());
    // For each directory: the file system of the host first, then the disk.
    for (const auto& [d, unit_dir] : dirs)
    {
        const std::string full = d + "/" + path;
        if ((in.fs && in.fs->read(full, text)) || hot::disk_file_system()->read(full, text))
        {
            file = full;
            unit = unit_name_of(unit_dir, path);
            return true;
        }
    }
    return false;
}

bool shadow_exists(hot::FileSystem* fs, const std::string& path, bool disk)
{
    return (fs && host_stat(*fs, path).exists) || (disk && file_times(path).exists);
}

std::optional<ImportView> import_view(const std::string& text, const std::string& array_tpl)
{
    // The parse writes the state of the thread. A translate can be in progress on it.
    hotc::Diagnostics diag;
    std::vector<std::pair<std::string, std::string>> generic_display;
    std::swap(diag, g_diag);
    std::swap(generic_display, g_generic_display);
    std::optional<ImportView> out;
    try
    {
        const hotc::LineMap map(text);
        const Script sc = parse_structure(text, 0, map, array_tpl);
        out = import_view_of(sc, text, 0, map, array_tpl);
    }
    catch (const TranslateAbort&)
    {
        out.reset();
    }
    catch (const std::exception&)
    {
        out.reset();
    }
    std::swap(diag, g_diag);
    std::swap(generic_display, g_generic_display);
    return out;
}

std::optional<uint64_t> import_view_hash(const std::string& text, const std::string& array_tpl)
{
    const std::optional<ImportView> v = import_view(text, array_tpl);
    if (!v)
        return std::nullopt;
    return v->hash;
}

ImportFacts analyze_imports(const std::string& text, const std::string& array_tpl)
{
    ImportFacts out;
    hotc::Diagnostics diag;
    const hotc::LineMap map(text);
    const Script sc = hotc::parse_script_array(text, map, diag, array_tpl);
    auto ty = [&](const std::string& script_type, const std::string& type)
    { return script_type.empty() ? type : script_type; };
    auto sig = [&](const std::vector<ast::Param>& ps)
    {
        std::string r = "(";
        for (size_t i = 0; i < ps.size(); ++i)
            r += (i ? ", " : "") + ty(ps[i].script_type, ps[i].type) + " " + ps[i].name;
        return r + ")";
    };
    for (const ast::Import& i : sc.imports)
        out.imports.push_back(i.path);
    for (const ast::ClassDef& c : sc.classes)
    {
        if (c.is_private)
            continue;
        ImportClass ic;
        ic.name = c.name;
        ic.base = c.base;
        ic.is_struct = c.is_value;
        for (const ast::Field& f : c.fields)
            if (f.access == ast::Access::Public)
                ic.members.push_back({"field", f.name, ty(f.script_type, f.type), "", false, false});
        for (const ast::Property& p : c.props)
            if (p.access == ast::Access::Public)
                ic.members.push_back({"property", p.name, ty(p.script_type, p.type), "", false, false});
        for (const ast::Property& p : c.sprops)
            if (p.access == ast::Access::Public)
                ic.members.push_back({"property", p.name, ty(p.script_type, p.type), "", true, false});
        for (const ast::Method& m : c.methods)
            if (m.access == ast::Access::Public && !m.is_internal) // an internal method stays in its unit
                ic.members.push_back({"method", m.written_name(), ty(m.script_ret, m.ret), sig(m.params), false, false});
        for (const ast::Method& m : c.statics)
            if (m.access == ast::Access::Public && m.name.compare(0, 4, "get_") != 0 && m.name.compare(0, 4, "set_") != 0)
                ic.members.push_back({"method", m.written_name(), ty(m.script_ret, m.ret), sig(m.params), true, false});
        for (const ast::Ctor& k : c.ctors)
            ic.members.push_back({"constructor", c.name, "", sig(k.params), false, false});
        out.classes.push_back(std::move(ic));
    }
    for (const ast::InterfaceDef& i : sc.interfaces)
    {
        ImportClass ic;
        ic.name = i.name;
        ic.is_interface = true;
        for (const ast::Method& m : i.methods)
            ic.members.push_back({"method", m.written_name(), ty(m.script_ret, m.ret), sig(m.params), false, false});
        out.classes.push_back(std::move(ic));
    }
    // The constants and the static fields of a class carry the class name in "owner".
    auto add_var = [&](const ast::Field& f, bool is_const)
    {
        if (f.access != ast::Access::Public)
            return;
        if (f.owner.empty())
        {
            out.vars.push_back({f.name, ty(f.script_type, f.type), is_const});
            return;
        }
        for (ImportClass& ic : out.classes)
            if (ic.name == f.owner)
            {
                const std::string prefix = f.owner + "__";
                ic.members.push_back({"field", f.name.compare(0, prefix.size(), prefix) == 0 ? f.name.substr(prefix.size()) : f.name,
                    ty(f.script_type, f.type), "", true, is_const});
            }
    };
    for (const ast::Field& f : sc.consts)
        add_var(f, true);
    for (const ast::Field& f : sc.vars)
        add_var(f, false);
    for (const ast::Method& m : sc.fns)
        if (m.access == ast::Access::Public)
            out.functions.push_back({m.written_name(), ty(m.script_ret, m.ret), sig(m.params)});
    for (const ast::EnumDef& e : sc.enums)
    {
        if (e.is_private)
            continue;
        ImportEnum ie{e.name, {}};
        for (const ast::Enumerator& it : e.items)
            ie.enumerators.push_back(it.name);
        out.enums.push_back(std::move(ie));
    }
    return out;
}

uint64_t text_hash(const std::string& text)
{
    // FNV-1a over the length and the bytes, then the SplitMix64 finalizer.
    uint64_t h = 14695981039346656037ULL;
    auto add = [&h](unsigned char c)
    {
        h ^= c;
        h *= 1099511628211ULL;
    };
    for (int i = 0; i < 8; ++i)
        add(static_cast<unsigned char>(static_cast<uint64_t>(text.size()) >> (8 * i)));
    for (const char c : text)
        add(static_cast<unsigned char>(c));
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
    return h ^ (h >> 31);
}

SlotCarry carry_slots(const std::string& slots_in, const std::vector<std::string>& classes,
    const std::vector<std::string>& keys, int generation)
{
    const std::set<std::string> mine(classes.begin(), classes.end());
    SlotsIn r = read_slots_in(slots_in, mine, generation);
    SlotCarry c;
    c.manifest = manifest_text(r.old_manifest);
    for (const std::string& l : r.sig_lines)
        c.sigs += l;
    for (const std::string& l : r.field_lines)
        c.fields += l;
    // The lines that the translation can read: the class part of the name (before the first or
    // the last "::") is a class name or a key name of the script. This is more than
    // read_slots_in reads, so a change that it reads is always in "read".
    std::set<std::string> all(classes.begin(), classes.end());
    all.insert(keys.begin(), keys.end());
    std::istringstream f(slots_in);
    std::string line;
    while (std::getline(f, line))
    {
        size_t b = 0;
        if (line.rfind("sig ", 0) == 0)
            b = 4;
        else if (line.rfind("field ", 0) == 0)
            b = 6;
        const size_t e = line.find(' ', b);
        const std::string name = line.substr(b, e == std::string::npos ? std::string::npos : e - b);
        const size_t first = name.find("::");
        if (first == std::string::npos)
            continue;
        if (!all.count(name.substr(0, first)) && !all.count(name.substr(0, name.rfind("::"))))
            continue;
        c.read += line + "\n";
        // A manifest line as read_manifest reads it: the name and the generation. The rest of
        // the line has no effect. A "sig" or "field" line, or a line that read_manifest skips,
        // stays the same.
        std::istringstream ss(line);
        std::string mname;
        int mgen = 0;
        if (b == 0 && (ss >> mname >> mgen) && mname.find("::") != std::string::npos)
            c.relative += mname + (mgen < generation ? " <\n" : mgen == generation ? " =\n" : " >\n");
        else
            c.relative += "\x01" + line + "\n";
    }
    return c;
}

ProbeFactsResult probe_facts(const std::string& head, const std::vector<std::pair<std::string, std::vector<std::string>>>& asks)
{
    std::vector<FactReq> reqs;
    for (const auto& [t, ms] : asks)
        reqs.push_back({t, ms});
    std::map<std::string, BaseInfo> out;
    std::vector<FileStamp> files;
    Hierarchy hier;
    FactMap facts;
    std::map<std::string, std::string> answers;
    ProbeIndex index;
    TranslateTiming timing;
    Options opt;
    opt.std_version = "c++17";
    opt.resource_dir = HOT_RESOURCE_DIR;
    parse_bases(head, head, clang_args(opt), {}, {}, out, files, hier, reqs, facts, {}, answers, {}, nullptr, nullptr,
        std::string(), false, false, index, &timing, nullptr);
    ProbeFactsResult r;
    r.body_parses = timing.body_parses;
    for (const auto& [t, ms] : asks)
    {
        r.facts[t] = facts[t].known;
        for (const std::string& m : ms)
            r.facts[t + "|" + m] = facts[t].members[m];
    }
    return r;
}

} // namespace hotc
