// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The lowering pass. See lower.h.
#include "lower.h"


#include "ast_walk.h"
#include "builtin_types.h"
#include "check.h"
#include "emit.h"
#include "lambda_key.h"
#include "operator_names.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <cstring>
#include <optional>
#include <set>
#include <utility>

namespace hotc
{

namespace
{

// The value of a decimal integer literal text (with "_" separators). False when it is not a decimal or above UINT64_MAX.
bool decimal_value(const std::string& core, uint64_t& v)
{
    v = 0;
    unsigned base = 10;
    size_t i = 0;
    if (core.size() > 2 && core[0] == '0' && (core[1] == 'x' || core[1] == 'X'))
        base = 16, i = 2;
    else if (core.size() > 2 && core[0] == '0' && (core[1] == 'b' || core[1] == 'B'))
        base = 2, i = 2;
    for (; i < core.size(); ++i)
    {
        const char ch = core[i];
        if (ch == '_')
            continue;
        unsigned d = 0;
        if (ch >= '0' && ch <= '9')
            d = static_cast<unsigned>(ch - '0');
        else if (base == 16 && std::isxdigit(static_cast<unsigned char>(ch)))
            d = static_cast<unsigned>(std::tolower(static_cast<unsigned char>(ch)) - 'a' + 10);
        else
            return false;
        if (d >= base)
            return false;
        if (v > (UINT64_MAX - d) / base)
            return false;
        v = v * base + d;
    }
    return true;
}

// The text of an integer literal of the context type "target" (int8_t .. uint64_t), or "n" when the size
// does not change. A 64-bit context gives the literal its size: "1 << 40" is a 64-bit shift. A value above
// INT64_MAX and an unsigned type need the suffix "u" (the C++ compiler rejects the literal otherwise).
std::string sized_literal(const std::string& n, const std::string& core, const std::string& target,
    uint64_t v, bool force_unsigned)
{
    const bool is_unsigned = target[0] == 'u';
    const unsigned bits = static_cast<unsigned>(std::atoi(target.c_str() + (is_unsigned ? 4 : 3)));
    if (bits != 64)
        return n;
    const bool u = force_unsigned || is_unsigned || v > static_cast<uint64_t>(INT64_MAX);
    return target + "{" + core + (u ? "u" : "") + "}";
}

} // namespace

std::string rewrite_number(
    const std::string& text, std::string* error, const std::string& target, bool negative, bool direct,
    std::string* changed_type)
{
    std::string n = text;
    n.erase(std::remove(n.begin(), n.end(), '_'), n.end()); // the digit separators
    if (n.size() > 1 && n[0] == '0' && (n[1] == 'x' || n[1] == 'X' || n[1] == 'b' || n[1] == 'B'))
    {
        uint64_t v = 0;
        const bool int_ctx = target.compare(0, 3, "int") == 0 || target.compare(0, 4, "uint") == 0;
        if (!decimal_value(n, v))
            return n;
        // Rule 4 of the design: "var" gives an integer literal the type int, or long if it does not fit. C++ gives
        // unsigned to a hex literal from 0x80000000 to 0xFFFFFFFF.
        if (target == "var" && v > INT32_MAX && v <= UINT32_MAX)
        {
            if (changed_type)
                *changed_type = "long"; // MIGRATION-TEMP: remove after migration (the warning of a new literal type)
            return "int64_t{" + n + "}";
        }
        if (!int_ctx)
            return n;
        return sized_literal(n, n, target, v, false); // a hex literal keeps its value: the range is not checked
    }
    // Find the end of the digits: digits, a dot, and an exponent. The rest is the suffix.
    size_t i = 0;
    bool fp = false;
    while (i < n.size() && (std::isdigit(static_cast<unsigned char>(n[i])) || n[i] == '.' || n[i] == '_'))
    {
        fp = fp || n[i] == '.';
        ++i;
    }
    if (i < n.size() && (n[i] == 'e' || n[i] == 'E'))
    {
        size_t j = i + 1;
        if (j < n.size() && (n[j] == '+' || n[j] == '-'))
            ++j;
        if (j < n.size() && std::isdigit(static_cast<unsigned char>(n[j])))
        {
            fp = true;
            while (j < n.size() && std::isdigit(static_cast<unsigned char>(n[j])))
                ++j;
            i = j;
        }
    }
    const std::string core = n.substr(0, i);
    const std::string suffix = n.substr(i);
    const bool is_f = suffix == "f" || suffix == "F";
    const bool is_d = suffix == "d" || suffix == "D";
    const bool int_target = target.compare(0, 3, "int") == 0 || target.compare(0, 4, "uint") == 0;
    if (fp)
    {
        if (suffix.empty())
        {
            const bool var_ctx = target == "var"; // "var x = 1.5;": rule 4 of the design gives double
            if (target == "double" || var_ctx || (int_target && !direct))
            { // a real literal is double next to an integer value too (as in C#)
                if (changed_type && target != "double")
                    *changed_type = "double"; // MIGRATION-TEMP: remove after migration (the warning of a new literal type)
                return n;
            }
            if (int_target)
            {
                if (error)
                    *error = "'" + n + "' has a fraction: it does not fit the type " + target;
                return n;
            }
            return n + "f"; // a float context, or no context that the translator can see
        }
        if (is_f)
            return n;
        if (is_d)
            return core;
    }
    else
    {
        if (suffix.empty() && int_target)
        {
            uint64_t v = 0;
            if (!decimal_value(core, v))
                return n;
            const bool is_unsigned = target[0] == 'u';
            const unsigned bits = static_cast<unsigned>(std::atoi(target.c_str() + (is_unsigned ? 4 : 3)));
            if (direct)
            {
                if (is_unsigned && negative && v != 0)
                {
                    if (error)
                        *error = "'-" + n + "' is negative: it does not fit the unsigned type " + target;
                    return n;
                }
                const unsigned nb = is_unsigned ? bits : bits - 1;
                const uint64_t max = nb == 64 ? UINT64_MAX : (static_cast<uint64_t>(1) << nb) - (is_unsigned || negative ? 0 : 1);
                if (v > max)
                {
                    if (error)
                        *error = "'" + n + "' is out of range for the type " + target;
                    return n;
                }
            }
            return sized_literal(n, core, target, v, false);
        }
        if (suffix.empty())
        { // "var": a value above INT64_MAX is a ulong (rule 4 of the design)
            uint64_t v = 0;
            return target == "var" && decimal_value(core, v) && v > static_cast<uint64_t>(INT64_MAX) ? n + "u" : n;
        }
        if ((suffix == "u" || suffix == "U") && int_target)
        { // the suffix "u" gives an unsigned type with the size of the context
            uint64_t v = 0;
            if (!decimal_value(core, v))
                return n;
            return sized_literal(n, core, target, v, true);
        }
        if (is_f)
            return core + ".0f";
        if (is_d)
            return core + ".0";
        if (suffix == "l" || suffix == "L")
            return "int64_t{" + core + "}";
        if (suffix == "ul" || suffix == "UL" || suffix == "Ul" || suffix == "uL" || suffix == "lu" || suffix == "LU"
            || suffix == "Lu" || suffix == "lU")
            return "uint64_t{" + core + "u}";
        if (suffix.find_first_not_of("uUlL") == std::string::npos)
            return n;
    }
    if (error)
        *error = "'" + n + "' is not a valid number: a floating literal ends in 'f' or 'd' or has no suffix";
    return n;
}

// The array form of a type tree: "T[N]", a span ("T[]" is a std.vector by now). Else null.
static std::optional<RCtx::ArrayInfo> array_info(const ast::TypeRef& t)
{
    if (t.kind != ast::TypeRef::Kind::Name)
        return std::nullopt;
    ast::TypeRef plain = t;
    plain.mode = ast::ParamMode::Plain;
    RCtx::ArrayInfo a;
    a.text = render(plain, true);
    a.tree = t;
    if (!t.marks.empty() && t.marks.back().kind == ast::TypeRef::Mark::Kind::Array
        && (t.marks.back().fixed() || t.marks.back().span))
    {
        if (t.marks.back().fixed() && t.marks.size() == 1) // shortcut: "T[N][M]" has no size check
            a.size = static_cast<int64_t>(t.marks.back().size);
        plain.marks.pop_back();
        a.elem = render(plain);
        return a;
    }
    if (t.marks.empty() && t.has_args && t.args.size() >= 1
        && (t.vector || (t.path.size() == 2 && t.path[0] == "std" && t.path[1] == "vector")))
    {
        a.elem = render(t.args[0]);
        return a;
    }
    return std::nullopt;
}

RCtx make_class_ctx(const ast::ClassDef& cd)
{
    RCtx cx;
    cx.cls = &cd;
    for (const ast::Field& f : cd.fields)
    {
        cx.field_type[f.name] = f.type;
        if (auto a = array_info(f.type_tree))
            cx.array_fields[f.name] = *a;
        if (f.weak)
            cx.weak_fields.insert(f.name);
        if (f.value)
            cx.value_fields.insert(f.name);
    }
    for (const ast::Method& m : cd.methods)
        if (!m.overrides_virtual)
            cx.fns.insert(m.written_name());
    for (const ast::Property& p : cd.props)
        cx.props[p.name] = {p.has_get, p.has_set};
    return cx;
}

// The type of the object that a reference type names: "const T&" and "T&" give "T". "T*&" gives
// "T", because a reference to a script class pointer is a reference to the handle. Other types stay.
static std::string object_type(const std::string& type)
{
    size_t e = type.find_last_not_of(" \t");
    if (e == std::string::npos || type[e] != '&' || (e > 0 && type[e - 1] == '&'))
        return type;
    std::string t = type.substr(0, e);
    if (t.compare(0, 6, "const ") == 0)
        t = t.substr(6);
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t'))
        t.pop_back();
    if (!t.empty() && t.back() == '*')
        t.pop_back();
    return t;
}

// True for the type "T*&" (a reference to a pointer).
static bool is_ptr_ref_type(const std::string& type)
{
    const size_t e = type.find_last_not_of(" \t");
    if (e == std::string::npos || type[e] != '&' || (e > 0 && type[e - 1] == '&') || e == 0)
        return false;
    const size_t p = type.find_last_not_of(" \t", e - 1);
    return p != std::string::npos && type[p] == '*';
}

// True when the tree is the entry type. Without a type model the entries are the default table.
bool is_entry_type(const RCtx& cx, StdTypes m, const ast::TypeRef& t)
{
    return cx.types ? cx.types->is_entry(m, t) : TypeModel().is_entry(m, t);
}

// A container tree whose element is a std tuple or pair: a "ref" destructure writes literal "std::get",
// as the Get entry (for example "eastl::get") does not take a std type. The element is the argument of
// a one-argument container ("T[]" with a mark keeps the head of T). Else the container names the library
// of its pair (a map).
static bool std_get_tree(const ast::TypeRef& t)
{
    const ast::TypeRef& el = !t.marks.empty() || t.args.size() != 1 ? t : t.args[0];
    return el.kind == ast::TypeRef::Kind::Name && !el.path.empty() && el.path[0] == "std";
}

void add_params(RCtx& cx, const std::vector<ast::Param>& params)
{
    for (const ast::Param& p : params)
    {
        cx.locals.insert(p.name);
        if (p.weak)
            cx.weak_locals.insert(p.name);
        else
            cx.weak_locals.erase(p.name);
        if (p.value)
            cx.value_locals.insert(p.name), cx.value_params.insert(p.name);
        else
            cx.value_locals.erase(p.name), cx.value_params.erase(p.name);
        cx.cell_locals.erase(p.name);
        if (is_ptr_ref_type(p.script_type.empty() ? p.type : p.script_type))
            cx.ptr_ref_locals.insert(p.name);
        else
            cx.ptr_ref_locals.erase(p.name);
        cx.array_locals.erase(p.name);
        cx.function_locals.erase(p.name);
        if (is_entry_type(cx, StdTypes::Function, p.type_tree))
            cx.function_locals.insert(p.name);
        cx.std_get_locals.erase(p.name);
        if (!p.type_tree.empty())
            cx.std_get_locals[p.name] = std_get_tree(p.type_tree);
        if (auto a = array_info(p.type_tree))
            cx.array_locals[p.name] = *a;
        const std::string t = object_type(p.script_type.empty() ? p.type : p.script_type);
        if (t.empty())
            cx.local_type.erase(p.name);
        else
            cx.local_type[p.name] = t;
    }
}

namespace
{

using namespace ast;

// A name with one part and no template arguments. Gives the part or null.
const std::string* simple_name(const Expr& e)
{
    const auto* n = std::get_if<NameExpr>(&e.v);
    if (!n || n->parts.size() != 1 || !n->template_args.empty())
        return nullptr;
    return &n->parts[0];
}

// True for the name of an exception type of the runtime, new or old (an old name is an error elsewhere).
bool is_runtime_exception_name(const std::string& t)
{
    static const std::set<std::string> kNew = {"Exception", "NullReferenceException", "InvalidCastException",
        "KeyNotFoundException", "DivideByZeroException", "TaskCanceledException", "TaskReloadCanceledException",
        "IndexOutOfRangeException", "InvalidOperationException", "OverflowException", "StackOverflowException",
        "OutOfMemoryException"};
    return kNew.count(t) || new_exception_name(t);
}

bool is_script_error_name(const std::string& t)
{
    return t == "Exception" || t == "ScriptError";
}

// MIGRATION-TEMP: remove after migration (the old exception names)
// The text of the error for an old exception name, or empty. "name" has no "hot." in front.
std::string old_exception_error(const std::string& name)
{
    const char* now = g_accept_old_exceptions ? nullptr : new_exception_name(name);
    return now ? "the exception name '" + name + "' is old: write '" + now + "' (run 'hotc --migrate')" : std::string();
}

// A catch clause for an exception type of the runtime (include/hot/runtime/errors.h): the type
// text "NullReference", "hot.IndexOutOfRange" or "const hot::ScriptError &" becomes
// "const hot::X&". Another type text becomes a const reference too, so the handler never slices an
// exception. A type with a "&" or a "*" stays as it is.
void normalize_runtime_catch_type(std::string& type)
{
    std::string t = type;
    auto trim = [&t]()
    {
        const size_t b = t.find_first_not_of(" \t");
        const size_t e = t.find_last_not_of(" \t");
        t = b == std::string::npos ? std::string() : t.substr(b, e - b + 1);
    };
    trim();
    if (t.compare(0, 6, "const ") == 0)
    {
        t.erase(0, 6);
        trim();
    }
    if (!t.empty() && t.back() == '&')
    {
        t.pop_back();
        trim();
    }
    for (const char* prefix : {"hot::", "hot."})
    {
        const size_t n = std::char_traits<char>::length(prefix);
        if (t.compare(0, n, prefix) == 0)
        {
            t.erase(0, n);
            break;
        }
    }
    if (is_runtime_exception_name(t))
        type = "const hot::" + t + "&";
    else if (!type.empty() && type.find_first_of("&*") == std::string::npos)
        type = "const " + type + "&";
}

// The member of "this". Gives the node or null.
const MemberExpr* this_member(const Expr& e)
{
    const auto* m = std::get_if<MemberExpr>(&e.v);
    if (!m || !std::holds_alternative<ThisExpr>(m->obj->v))
        return nullptr;
    return m;
}

struct Lowerer
{
    RCtx& cx;
    Diagnostics& diag;

    // The state of a finally block. The body of a finally block is a C++ lambda, so a jump
    // out of it is an error. A "return" in it is always an error. A "break" or "continue"
    // is an error when its target is outside the finally block.
    struct FinallyState
    {
        bool inside = false; // true in the body of a finally block
        int loops = 0; // the loops in the finally body around the current statement
        int switches = 0; // the switches in the finally body around the current statement
    };
    FinallyState fin = {};

    // The collection literals that have a declared type. Only these are allowed.
    std::set<const Expr*> typed_collections = {};
    // The nesting of "checked { }" blocks: "+", "-", "*" and unary "-" call hot::checked_*.
    int checked_depth = 0;

    // The number of the next string switch. It makes the name of the local that holds the value.
    int string_switches = 0;

    void error(uint32_t pos, const std::string& msg)
    {
        if (cx.map)
            diag.add(pos, *cx.map, msg);
        else
            diag.add_line(0, msg);
    }

    // A cast to the type of its operand does nothing. The warning does not change the generated code.
    void warn_same_cast(uint32_t pos)
    {
        if (cx.map)
            diag.warn(pos, *cx.map, "a cast to the same type has no effect");
    }

    ExprP raw(std::string text, uint32_t pos) { return make_expr(RawExpr{std::move(text), pos}); }

    // The C++ string literal of a text. A byte that is not a printable ASCII char becomes an octal
    // escape, so the literal is safe in any source charset.
    static std::string cpp_string(const std::string& t)
    {
        std::string r = "\"";
        for (const unsigned char c : t)
        {
            if (c == '\\' || c == '"' || c == '?')
                r += '\\', r += static_cast<char>(c);
            else if (c == '\n')
                r += "\\n";
            else if (c == '\t')
                r += "\\t";
            else if (c < 0x20 || c >= 0x7F)
            {
                r += '\\';
                r += static_cast<char>('0' + (c >> 6));
                r += static_cast<char>('0' + ((c >> 3) & 7));
                r += static_cast<char>('0' + (c & 7));
            }
            else
                r += static_cast<char>(c);
        }
        return r + "\"";
    }

    // The message of the assertion "x!": "file:line: 'text' is null". The text of the operand has at
    // most 60 bytes, then "...".
    std::string nonnull_message(const UnaryExpr& u) const
    {
        std::string text = u.text;
        if (text.size() > 60)
        {
            size_t n = 60;
            while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80)
                --n;
            text = text.substr(0, n) + "...";
        }
        std::string file;
        int line = 0;
        if (cx.map)
        {
            file = cx.map->file(u.op_pos);
            if (file.empty())
                file = cx.map->main_file;
            line = cx.map->line(u.op_pos);
        }
        // The base name only: the output must not hold the path of the build machine.
        file = std::filesystem::path(file).filename().string();
        return cpp_string(file + ":" + std::to_string(line) + ": '" + text + "' is null");
    }

    // The place that each pin copies: a message names the place, not the pin.
    std::map<std::string, std::string> pin_texts = {};

    // The script text of an expression before the lowering, for the message of an implicit unwrap.
    // The parser keeps the source text only for "x!". The usual forms give the same text.
    std::string script_text(const Expr& e) const
    {
        const auto t = [this](const ExprP& p) { return p ? script_text(*p) : std::string(); };
        if (std::holds_alternative<ThisExpr>(e.v))
            return "this";
        if (const auto* n = std::get_if<NameExpr>(&e.v))
        {
            std::string s;
            for (const std::string& p : n->parts)
            {
                const auto pin = pin_texts.find(p);
                s += (s.empty() ? "" : ".") + (pin != pin_texts.end() ? pin->second : p);
            }
            return s + n->template_args;
        }
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
            return t(m->obj) + (m->safe ? "?." : ".") + m->name;
        if (const auto* c = std::get_if<CallExpr>(&e.v))
        {
            std::string s = t(c->callee) + "(";
            for (size_t i = 0; i < c->args.size(); ++i)
                s += (i ? ", " : "") + t(c->args[i]);
            return s + ")";
        }
        if (const auto* ix = std::get_if<IndexExpr>(&e.v))
            return t(ix->obj) + "[" + t(ix->index) + "]";
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return "(" + t(p->inner) + ")";
        if (const auto* num = std::get_if<NumberExpr>(&e.v))
            return num->text;
        if (const auto* u = std::get_if<UnaryExpr>(&e.v))
            return u->postfix ? t(u->operand) + u->op : u->op + t(u->operand);
        if (const auto* b = std::get_if<BinaryExpr>(&e.v))
            return t(b->lhs) + " " + b->op + " " + t(b->rhs);
        return "value";
    }

    // A value "T?" (a C++ optional), not a handle and not a pointer.
    bool is_value_optional(const std::string& t) const
    {
        return is_optional(t) && !is_handle_optional(t) && !is_class_handle_text(t) && t.find('*') == std::string::npos;
    }
    // A "T?" of a class: the optional of the handle "$T". It has two null levels (07-null-safety).
    static bool is_handle_optional(const std::string& t) { return is_optional(t) && t.compare(0, 1, "$") == 0; }

    // A "T?" where a "T" is needed (07-null-safety: the conversion does the check). The node
    // is the postfix "!" at the place of the value, so the lowering writes the same hot::nonnull.
    // The unwrap of a handle "T?" checks the outer level only: the handle in it can be null.
    void implicit_unwrap(ExprP& e)
    {
        if (!e || !(is_value_optional(type_of(*e)) || is_handle_optional(type_of(*e))))
            return;
        UnaryExpr u{"!", nullptr, true, pos_of(*e)};
        u.op_pos = u.pos;
        u.text = script_text(*e);
        u.operand = std::move(e);
        e = make_expr(std::move(u));
    }

    // The unwrap for a target of the type "type": only a target that cannot hold the optional,
    // the base type itself or a number type for a number base.
    void implicit_unwrap(ExprP& e, std::string type)
    {
        if (!e || is_optional(type))
            return;
        // Both branches of "c ? a : b" and the inside of parentheses get the same target.
        if (auto* p = std::get_if<ParenExpr>(&e->v))
            return implicit_unwrap(p->inner, type);
        if (auto* t = std::get_if<TernaryExpr>(&e->v))
        {
            implicit_unwrap(t->a, type);
            implicit_unwrap(t->b, type);
            return;
        }
        std::string from = type_of(*e);
        const bool handle_opt = is_handle_optional(from);
        if (!handle_opt && !is_value_optional(from))
            return;
        while (!from.empty() && (from.back() == '&' || from.back() == ' ' || from.back() == '?'))
            from.pop_back();
        if (type.compare(0, 6, "const ") == 0)
            type.erase(0, 6);
        bool by_ref = false;
        while (!type.empty() && (type.back() == '&' || type.back() == ' '))
            by_ref |= type.back() == '&', type.pop_back();
        if (type.empty())
            return;
        if (handle_opt)
            return handle_optional_to(e, type, by_ref);
        const bool numbers = !number_target(from).empty() && !number_target(type).empty();
        if (numbers || canonical_type(from) == canonical_type(type))
            implicit_unwrap(e);
    }

    // A handle "T?" for the target "type" (no "const", no "&"). A class, interface or native handle
    // target, or a pointer, takes the handle: the outer level is checked. A "ref" or "in" target
    // checks the handle too. A "bool" target is the presence, as in "if (f)". Other targets stay.
    void handle_optional_to(ExprP& e, const std::string& type, bool by_ref)
    {
        if (type == "bool")
        {
            const uint32_t pos = pos_of(*e);
            e = call_of("static_cast<bool>", args_of(std::move(e)), pos);
            return;
        }
        std::string native = type;
        drop_handle_mark(native);
        const ClassDef* d = class_named(type);
        if (!((d && !d->is_value) || iface_named(type) || native != type || (cx.types && cx.types->is_nullable(type))))
            return;
        implicit_unwrap(e);
        if (!by_ref)
            return;
        UnaryExpr u{"!", nullptr, true, pos_of(*e)};
        u.op_pos = u.pos;
        u.text = script_text(*e);
        u.operand = std::move(e);
        e = make_expr(std::move(u));
    }

    // The operators that take the value of a "T?": each operator but "==" and "!=" (07-null-safety). Hot++ has
    // no lifted operators, so "a < b" on an empty "int?" throws.
    static bool unwrap_operator(const std::string& op)
    {
        static const std::set<std::string> ops = {
            "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "<", ">", "<=", ">="};
        return ops.count(op) != 0;
    }
    // The unwrap of a condition or of the operand of "!", "&&" and "||" when it is a "bool?" (07-null-safety).
    // The conversion to bool does the check. Other optionals keep the test of presence.
    void unwrap_bool_optional(ExprP& e)
    {
        std::string t = e ? type_of(*e) : std::string();
        while (!t.empty() && (t.back() == '&' || t.back() == ' ' || t.back() == '\t'))
            t.pop_back();
        if (t == "bool?" && is_value_optional(t))
            implicit_unwrap(e);
    }
    // Raw text "prefix + name" where the name comes from the script name at name_pos.
    ExprP raw_named(const std::string& prefix, const std::string& name, uint32_t pos, uint32_t name_pos)
    {
        return make_expr(RawExpr{prefix + name, pos, name_pos, static_cast<uint32_t>(prefix.size())});
    }

    // A property of the class. "obj" is null for "this.P" and a bare "P". Else it is the
    // object of "obj.P": another object of the class, before the lowering.
    struct PropRef
    {
        std::string name;
        ExprP* obj = nullptr;
        const ClassDef* cls = nullptr; // the class that has the property
        const ClassDef* via = nullptr; // the static class of "obj", or null for "this"
    };

    // ---- type information (see RCtx)
    const ClassDef* class_named(const std::string& t) const
    {
        auto it = cx.classes.find(t.compare(0, 1, "$") == 0 ? t.substr(1) : t);
        return it == cx.classes.end() ? nullptr : it->second;
    }

    // True when the form of the expression shows that it is null, a number, a text or a bool.
    static bool plain_value(const Expr& e)
    {
        if (std::holds_alternative<NullExpr>(e.v) || std::holds_alternative<StringExpr>(e.v)
            || std::holds_alternative<CharExpr>(e.v) || std::holds_alternative<InterpExpr>(e.v) || constant_tree(e))
            return true;
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && plain_value(*p->inner);
        if (const auto* n = std::get_if<NameExpr>(&e.v))
            return n->parts.size() == 1 && (n->parts[0] == "true" || n->parts[0] == "false");
        if (const auto* u = std::get_if<UnaryExpr>(&e.v))
            return !u->postfix && u->op == "!";
        const auto* b = std::get_if<BinaryExpr>(&e.v);
        return b && (b->op == "==" || b->op == "!=" || b->op == "&&" || b->op == "||");
    }

    // True when the argument "a" can give a script object to a static function. A known argument type
    // decides. Else each overload that takes "argc" arguments counts, so no case stays open.
    bool passes_script_object(const Expr& a, size_t i, size_t argc, const Method& fn, const std::vector<Method>* group)
    {
        if (plain_value(a))
            return false;
        if (const std::string t = type_of(a); !t.empty())
            return names_script_object(t);
        const auto takes_one = [&](const Method& m)
        {
            if (i >= m.params.size())
                return false;
            const Param& p = m.params[i];
            return names_script_object(p.script_type.empty() ? p.type : p.script_type);
        };
        if (fn.src_name.empty() || !group)
            return takes_one(fn);
        return std::any_of(group->begin(), group->end(),
            [&](const Method& o) { return o.src_name == fn.src_name && takes(o, argc) && takes_one(o); });
    }

    // True when the type text names a script class or a script interface, also as an argument of a
    // container or of "?". A qualified name must match as a whole: "Eng.Item" is not "Item".
    bool names_script_object(const std::string& t) const
    {
        static const char* const word = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$.:";
        for (size_t b = t.find_first_of(word); b != std::string::npos; b = t.find_first_of(word, b))
        {
            const size_t e = std::min(t.find_first_not_of(word, b), t.size());
            const std::string name = t.substr(b, e - b);
            if (const ClassDef* d = class_named(name); (d && !d->is_value) || iface_named(name))
                return true;
            b = e;
        }
        return false;
    }

    // The C++ head text of an entry. Without a type model it is the default table.
    std::string head(StdTypes m) const { return cx.types ? cx.types->entry_head(m) : TypeModel().entry_head(m); }

    bool is_entry(StdTypes m, const ast::TypeRef& t) const { return is_entry_type(cx, m, t); }

    // True when the expression has the type of the Function entry, a reference or a const form too. The
    // null test of such a value is a test of its bool conversion.
    bool is_function_expr(const Expr& e) const
    {
        if (const std::string* n = simple_name(e); n && cx.locals.count(*n))
            return cx.function_locals.count(*n) > 0;
        const std::optional<ast::TypeRef> t = tree_of(e);
        return t && is_entry(StdTypes::Function, *t);
    }

    // True when the script type text is "T?": an optional. A "const" prefix and a "&" suffix do not count.
    static bool is_optional(const std::string& type)
    {
        std::string t = type;
        while (!t.empty() && (t.back() == '&' || t.back() == ' ' || t.back() == '\t'))
            t.pop_back();
        return !t.empty() && t.back() == '?';
    }

    // "$C" names the handle of a script class, an interface or a native handle class. A bare "C" is
    // the same handle in this step, so the lowering drops the mark and goes on with "C".
    void drop_handle_mark(std::string& type) const
    {
        if (type.compare(0, 1, "$") != 0 || !cx.types)
            return;
        const std::string base = type.substr(1);
        if (cx.types->is_handle(base) || cx.types->is_script_interface(base))
            type = base;
    }

    // The script parent of a class, or null (design 4.5).
    const ClassDef* parent_of(const ClassDef& c) const
    {
        return c.base.empty() || c.base == c.name ? nullptr : class_named(c.base);
    }

    // A property of the class or of a script parent. The nearest class wins. "owner" gets the
    // class that declares the property (it has the accessor functions).
    const Property* find_prop(const ClassDef& c, const std::string& n, const ClassDef** owner = nullptr) const
    {
        int depth = 0;
        for (const ClassDef* d = &c; d && depth < 64; d = parent_of(*d), ++depth)
            for (const Property& p : d->props)
                if (p.name == n)
                {
                    if (owner)
                        *owner = d;
                    return &p;
                }
        return nullptr;
    }

    // A field of the class or of a script parent.
    const Field* find_field(const ClassDef& c, const std::string& n, const ClassDef** owner = nullptr) const
    {
        int depth = 0;
        for (const ClassDef* d = &c; d && depth < 64; d = parent_of(*d), ++depth)
            for (const Field& f : d->fields)
                if (f.name == n)
                {
                    if (owner)
                        *owner = d;
                    return &f;
                }
        return nullptr;
    }

    // ---- access words (design: public, protected, private)
    // True when the code that the pass lowers can use a member with the access "a" that the
    // class "owner" declares. A private member is for the class itself. A protected member is
    // also for the script subclasses, but only through an object of the subclass or of a
    // subclass of it ("via" is the static class of the object; null is "this"). A lambda in the
    // class has the same class. The pass does not check a native member.
    bool can_access(Access a, const ClassDef& owner, const ClassDef* via = nullptr) const
    {
        if (a == Access::Public)
            return true;
        if (!cx.cls)
            return false;
        if (cx.cls == &owner || (!owner.name.empty() && cx.cls->name == owner.name))
            return true;
        if (a == Access::Protected)
        {
            int depth = 0;
            for (const ClassDef* p = parent_of(*cx.cls); p && depth < 64; p = parent_of(*p), ++depth)
                if (p == &owner || p->name == owner.name)
                    return !via || is_same_or_sub(*via, *cx.cls);
        }
        return false;
    }

    // True when "c" is the class "base" or has "base" as a script ancestor.
    bool is_same_or_sub(const ClassDef& c, const ClassDef& base) const
    {
        int depth = 0;
        for (const ClassDef* p = &c; p && depth < 64; p = parent_of(*p), ++depth)
            if (p == &base || p->name == base.name)
                return true;
        return false;
    }

    // Reports a use of a private or protected member from a place that cannot use it.
    // "what" is the text before "is": "'name'", or "the 'set' accessor of 'name'".
    void check_access(
        Access a, const ClassDef& owner, const std::string& what, uint32_t pos, const ClassDef* via = nullptr)
    {
        if (can_access(a, owner, via))
            return;
        std::string msg = what + " is " + (a == Access::Private ? "private" : "protected") + " in '" + owner.name + "'";
        // The class may use the member, but not through this object.
        if (a == Access::Protected && can_access(a, owner))
            msg += " (use it through '" + cx.cls->name + "' or a subclass)";
        error(pos, msg);
    }
    void check_member(
        Access a, const ClassDef& owner, const std::string& name, uint32_t pos, const ClassDef* via = nullptr)
    {
        check_access(a, owner, "'" + name + "'", pos, via);
    }

    // A script function of the class or of a script parent: not an override of a native
    // virtual and not a hook. The nearest class wins. "owner" gets the class of the function.
    const Method* find_fn(const ClassDef& c, const std::string& n, const ClassDef** owner = nullptr) const
    {
        if (n == "onReload" || n.rfind("convert_", 0) == 0)
            return nullptr;
        int depth = 0;
        for (const ClassDef* d = &c; d && depth < 64; d = parent_of(*d), ++depth)
            for (const Method& m : d->methods)
                if ((m.name == n || m.src_name == n) && !m.overrides_virtual)
                {
                    if (owner)
                        *owner = d;
                    return &m;
                }
        return nullptr;
    }

    // The overload of "m" (found by find_fn) for a call with "argc" arguments (gap G17): the one
    // overload that takes this number of arguments. Else null: C++ selects the overload, and
    // the arguments get no coercion.
    static const Method* overload_for(const ClassDef& owner, const Method* m, size_t argc)
    {
        return overload_in(owner.methods, m, argc);
    }

    static bool takes(const Method& m, size_t argc)
    {
        size_t req = 0;
        for (const Param& p : m.params)
            req += p.def ? 0 : 1;
        return argc >= req && argc <= m.params.size();
    }

    // The same for a list of methods: the static methods of a class or the free functions.
    static const Method* overload_in(const std::vector<Method>& list, const Method* m, size_t argc)
    {
        if (!m || m->src_name.empty())
            return m;
        const Method* hit = nullptr;
        int n = 0;
        for (const Method& o : list)
        {
            if (o.src_name == m->src_name && takes(o, argc))
            {
                hit = &o;
                ++n;
            }
        }
        return n == 1 ? hit : nullptr;
    }

    // A static method of the class or of a script parent. The nearest class wins. "owner" gets
    // the class of the method.
    const Method* find_static(const ClassDef& c, const std::string& n, const ClassDef** owner = nullptr) const
    {
        int depth = 0;
        for (const ClassDef* d = &c; d && depth < 64; d = parent_of(*d), ++depth)
            for (const Method& m : d->statics)
                if (m.written_name() == n)
                {
                    if (owner)
                        *owner = d;
                    return &m;
                }
        return nullptr;
    }

    // A function that a bare name can call: a static method of the class chain, then a free
    // function. A local and an instance method of the class hide it. "owner" is null for a free function.
    const Method* bare_function(const std::string& n, const ClassDef** owner = nullptr) const
    {
        if (cx.locals.count(n) || cx.fns.count(n))
            return nullptr;
        if (owner)
            *owner = nullptr;
        // The class of a free function is the synthetic class of the free functions: skip it.
        if (cx.cls && !cx.in_free_fn)
            if (const Method* m = find_static(*cx.cls, n, owner))
                return m;
        // A field, a property and a member of the native base hide a free function.
        if (is_this_member(n))
            return nullptr;
        if (cx.free_fns)
            for (const Method& m : *cx.free_fns)
                if (m.written_name() == n)
                    return &m;
        return nullptr;
    }

    // The static method that the name "C.F" calls: "C" is a script class that no local, field or
    // module variable hides.
    const Method* scope_static(const NameExpr& n, const ClassDef** owner = nullptr) const
    {
        if (n.parts.size() != 2 || !n.template_args.empty() || cx.locals.count(n.parts[0]) || is_module_var(n.parts[0]))
            return nullptr;
        const ClassDef* d = class_named(n.parts[0]);
        if (!d || d->name.empty() || n.parts[0] != d->name
            || (is_this_member(n.parts[0]) && !(member_of_own_type(*d) && !find_fn(*d, n.parts[1]))))
            return nullptr;
        return find_static(*d, n.parts[1], owner);
    }

    // True when the class "d" is also the name of a field or a property of the type "d" or "d?".
    // "d.M" is then the static method "M" if "d" has no method "M" of the object (the C# rule).
    bool member_of_own_type(const ClassDef& d) const
    {
        if (!cx.cls)
            return false;
        std::string t;
        if (const Field* f = find_field(*cx.cls, d.name))
            t = type_text(*f);
        else if (const Property* p = find_prop(*cx.cls, d.name))
            t = p->script_type.empty() ? p->type : p->script_type;
        else
            for (const Property& sp : cx.cls->sprops)
                if (sp.name == d.name)
                    t = sp.script_type.empty() ? sp.type : sp.script_type;
        if (!t.empty() && t.back() == '?') // "Item? Item": the class is the same
            t.pop_back();
        return class_named(t) == &d;
    }

    static std::string static_hint(const ClassDef& owner, const std::string& n)
    {
        return "'" + n + "' is a static method; call it as '" + owner.name + "." + n + "(...)'";
    }

    // The error for the use of "this" where no object exists.
    void no_this_error(uint32_t pos)
    {
        if (cx.in_static)
            error(pos, cx.in_free_fn ? "'this' is not allowed in a free function"
                                     : "'this' is not allowed in a static method");
        else
            error(pos, "'this' is not allowed in a field initializer");
    }

    // The error for a bare member of the class in a static method.
    void needs_object_error(const std::string& n, uint32_t pos)
    {
        error(pos, "'" + n + "' needs an object: '" + cx.static_name + "' is a static method");
    }

    // The C++ name of a static method ("C__s_F") or of a free function ("hot_fn_F").
    static std::string static_symbol(const ClassDef* owner, const std::string& name)
    {
        return static_fn_symbol(owner ? owner->name : std::string(), name);
    }

    // A call of a static method or of a free function. The callee becomes the generated name. The
    // call has no "__self" argument. The arguments get the checks of a method call. "name_pos" is
    // the script offset of the member name in "C.F(...)": the name in the symbol gets its own
    // segment. 0: the symbol has one segment at "pos".
    void static_call(CallExpr& c, const Method& fn, const ClassDef* owner, const std::string& name, uint32_t pos,
        uint32_t name_pos = 0)
    {
        // These errors come first: the symbol of the callee can be wrong in these places.
        if (cx.in_module_init)
            error(pos,
                "a module variable initializer cannot call the function '" + name
                    + "': the module state is not complete yet");
        else if (cx.in_module_hook)
            error(pos,
                "a convert hook cannot call the function '" + name + "': the new module state is not complete yet");
        else if (cx.in_field_init)
            error(pos,
                "a field initializer cannot call the function '" + name
                    + "': the prototype of the function comes after the class");
        else if (cx.in_default)
            error(pos,
                "a default argument cannot call the function '" + name
                    + "': the prototype of the function comes after the declaration");
        if (owner)
            check_member(fn.access, *owner, name, pos);
        // A static function has no stale test: it runs the new code on a block with the old layout.
        const std::vector<Method>* group = owner ? &owner->statics : cx.free_fns;
        if (cx.convert_hook)
            for (size_t i = 0; i < c.args.size(); ++i)
            {
                if (!passes_script_object(*c.args[i], i, c.args.size(), fn, group))
                    continue;
                error(pos,
                    "a 'convert_' hook cannot pass a script object to '" + (owner ? owner->name + "." : "") + name
                        + "': the object can have the old layout. Do this in 'onReload'");
                break;
            }
        // An overload group has C++ forwarders of the written name (see the emitter). The
        // arguments get the coercion of the one overload that fits their number.
        // The symbol ends with the written name ("C__s_F"). The prefix keeps the segment at "pos".
        std::string sym = static_symbol(owner, fn.written_name());
        const auto name_at = static_cast<uint32_t>(name_pos ? sym.size() - fn.written_name().size() : 0);
        c.callee = make_expr(RawExpr{std::move(sym), pos, name_pos, name_at});
        coerce_args(c, group ? overload_in(*group, &fn, c.args.size()) : &fn, 0);
        exprs(c.args);
    }

    // The C++ name for a call of the script function "m" of "owner". A virtual function goes
    // through the dispatcher of its slot (design 7.6). Else the call is direct.
    static std::string fn_symbol(const ClassDef& owner, const Method& m)
    {
        // An overload group has C++ forwarders "<owner>__<name>" (see the emitter).
        if (!m.src_name.empty())
            return (m.vslot_owner.empty() ? owner.name : m.vslot_owner) + "__" + m.src_name;
        return m.vslot_owner.empty() ? owner.name + "__" + m.name : m.vslot_owner + "__" + m.name + "_virt";
    }

    static const std::string& type_text(const Field& f) { return f.script_type.empty() ? f.type : f.script_type; }

    // The type of an element of a standard container type (task 48): a script class that is a
    // handle, or a container type (it has an element again). Else empty: the element is a native
    // value and the C++ code finds its type.
    // "sequence_only": a map gives no element, because a loop over a map gives pairs.
    std::string element_type(const std::string& container, bool sequence_only = false) const
    {
        const std::string t = container_element_type(container, sequence_only);
        if (t.empty())
            return {};
        const ClassDef* d = class_named(t);
        return (d && !d->is_value) || is_handle_optional(t) || iface_named(t) || is_type_text(t)
                || !container_element_type(t).empty() || is_value_object(t)
                || (shared_elements && strong_handle_text(t))
            ? t
            : std::string();
    }

    // The type of a borrowed place or a local, also for an element "std.shared_ptr<T>". "type_of" gives
    // no type for such an element: a type there changes when a call reads its receiver (HOT-210).
    mutable bool shared_elements = false;
    std::string place_type(const Expr& e) const
    {
        const bool old = std::exchange(shared_elements, true);
        std::string t = type_of(e);
        shared_elements = old;
        return t;
    }

    // ---- script interfaces (design 41b)
    // The script interface that the type text names ("I", "const I&"), or null.
    const InterfaceDef* iface_named(const std::string& t) const
    {
        if (cx.iface_defs.empty())
            return nullptr;
        std::string b = t;
        while (!b.empty() && (b.back() == '&' || b.back() == ' ' || b.back() == '\t'))
            b.pop_back();
        if (b.compare(0, 6, "const ") == 0)
            b.erase(0, 6);
        if (b.compare(0, 1, "$") == 0)
            b.erase(0, 1);
        const auto it = cx.iface_defs.find(b);
        return it == cx.iface_defs.end() ? nullptr : it->second;
    }

    static const Method* iface_method(const InterfaceDef& d, const std::string& name)
    {
        for (const Method& m : d.methods)
            if (m.name == name)
                return &m;
        return nullptr;
    }

    static std::string ret_text(const Method& m) { return m.script_ret.empty() ? m.ret : m.script_ret; }

    // True when the class "c" or a script parent of it lists the interface.
    bool class_lists_iface(const ClassDef& c, const std::string& iface) const
    {
        int depth = 0;
        for (const ClassDef* d = &c; d && depth < 64; d = parent_of(*d), ++depth)
            if (std::find(d->script_ifaces.begin(), d->script_ifaces.end(), iface) != d->script_ifaces.end())
                return true;
        return false;
    }

    // The type of "a?.b" when the member "b" has the type "t". A handle stays a handle (null when "a"
    // is null). Any other type becomes an optional in the C++ code, so it is not known here.
    std::string safe_result_type(const std::string& t) const
    {
        // A "T?" member stays "T?": the next step of the chain unwraps it.
        if (iface_named(t) || is_handle_optional(t))
            return t;
        const ClassDef* d = class_named(t);
        return d && !d->is_value ? t : std::string();
    }

    // True when the type text names the handle of a script class ("$C").
    bool is_class_handle_text(const std::string& t) const
    {
        const ClassDef* d = t.compare(0, 1, "$") == 0 ? class_named(t) : nullptr;
        return d && !d->is_value;
    }

    // The operator method that the use "e" calls on a value of a script class or struct (operator_names.h),
    // or null. A handle operand has no operator, and "x != y" uses the method of "x == y".
    const Method* op_use(const Expr& e) const
    {
        std::optional<std::string> ident;
        std::string lt;
        if (auto* b = std::get_if<BinaryExpr>(&e.v))
        {
            if (!b->lhs || !b->rhs)
                return nullptr;
            ident = b->op == "!=" ? std::optional<std::string>("op_eq") : op_ident(b->op, 1);
            if (ident && *ident != "op_index")
                lt = type_of(*b->lhs);
        }
        else if (auto* u = std::get_if<UnaryExpr>(&e.v))
        {
            if (u->postfix || !u->operand)
                return nullptr;
            ident = op_ident(u->op, 0);
            if (ident)
                lt = type_of(*u->operand);
        }
        else if (auto* ix = std::get_if<IndexExpr>(&e.v))
        {
            if (!ix->obj)
                return nullptr;
            ident = "op_index";
            lt = type_of(*ix->obj);
        }
        if (!ident || lt.empty() || lt[0] == '$')
            return nullptr;
        const ClassDef* d = class_named(lt);
        return d ? find_fn(*d, *ident) : nullptr;
    }

    // An operator on a handle of a script class has no meaning: the operators are for values. Reports
    // the error and returns true. "==" and "!=" compare the identity of two handles, so they are fine.
    bool op_on_handle(const Expr& operand, const std::string& sym, size_t arity, uint32_t pos)
    {
        if ((sym == "==" || sym == "!=") && arity == 1)
            return false;
        if (!op_ident(sym, arity))
            return false;
        const std::string t = type_of(operand);
        if (!is_class_handle_text(t))
        {
            // "T?" is a C++ optional: the C++ operator of the optional is not the operator of the script type.
            if (!is_optional(t))
                return false;
            std::string base = t;
            while (!base.empty() && (base.back() == '&' || base.back() == ' ' || base.back() == '?'))
                base.pop_back();
            const ClassDef* d = class_named(base);
            if (!d || !find_fn(*d, *op_ident(sym, arity)))
                return false;
            error(pos, "operator '" + sym + "' needs a value, not an optional");
            return true;
        }
        error(pos, "operator '" + sym + "' needs a value, not a handle");
        return true;
    }

    // The text of a parameter type as a type name: no "const", no "&".
    static std::string param_class_text(const Param& p)
    {
        std::string t = p.script_type.empty() ? p.type : p.script_type;
        if (t.compare(0, 6, "const ") == 0)
            t.erase(0, 6);
        while (!t.empty() && (t.back() == '&' || t.back() == ' '))
            t.pop_back();
        return t;
    }

    // Why the right operand "rhs" of the operator method "m" is not a value: "null", "a handle" or
    // "an optional". Empty: the operand can be a value. A class of an unrelated type is "a value of another class".
    std::string op_rhs_problem(const Method& m, const Expr& rhs) const
    {
        if (std::holds_alternative<NullExpr>(rhs.v))
            return "null";
        const std::string t = type_of(rhs);
        if (is_class_handle_text(t))
            return "a handle";
        if (is_optional(t))
            return "an optional";
        const ClassDef* c = class_named(t);
        if (c && !m.params.empty())
        {
            const std::string want = param_class_text(m.params[0]);
            if (class_named(want))
            {
                int depth = 0;
                for (const ClassDef* d = c; d && depth < 64; d = class_named(d->base), ++depth)
                    if (d->name == want)
                        return {};
                return "a value of another class";
            }
        }
        return {};
    }

    // The operator uses "a + b", "a == b" and the others on a value of a script class or struct: a
    // right operand that is null, a handle or an optional is an error. Reports it and returns true.
    // "==" and "!=" have the message of the box compare, so they are not here.
    bool op_rhs_error(const Expr& e, const BinaryExpr& b, uint32_t pos)
    {
        if (b.op == "==" || b.op == "!=" || !b.rhs)
            return false;
        const Method* m = op_use(e);
        if (!m)
            return false;
        const std::string why = op_rhs_problem(*m, *b.rhs);
        if (why.empty())
            return false;
        if (why == "a value of another class")
            error(pos, "operator '" + b.op + "' of the type does not take a value of this class");
        else
            error(pos, "operator '" + b.op + "' needs a value, not " + why);
        return true;
    }

    // "a += b": the compound operator is generated from the operator "+" of the class of "a", when
    // "+" returns the class and the class itself declares it. Any other use is an error. Reports it
    // and returns true.
    bool op_compound_error(const BinaryExpr& b, uint32_t pos)
    {
        if (!b.lhs || !b.rhs || b.op.size() < 2 || b.op.back() != '=')
            return false;
        const std::string base = b.op.substr(0, b.op.size() - 1);
        const std::optional<std::string> ident = op_ident(base, 1);
        if (!ident || !is_binary_op_ident(*ident))
            return false;
        const std::string lt = type_of(*b.lhs);
        if (is_class_handle_text(lt))
        {
            error(pos, "operator '" + b.op + "' needs a value, not a handle");
            return true;
        }
        std::string name = lt;
        const bool opt = is_optional(lt);
        while (!name.empty() && (name.back() == '&' || name.back() == ' ' || name.back() == '?'))
            name.pop_back();
        const ClassDef* d = class_named(name);
        if (!d)
            return false;
        const ClassDef* owner = nullptr;
        const Method* m = find_fn(*d, *ident, &owner);
        if (opt)
        {
            if (!m)
                return false;
            error(pos, "operator '" + b.op + "' needs a value, not an optional");
            return true;
        }
        const std::string head = "operator '" + b.op + "'";
        if (!m || m->op.empty())
        {
            error(pos, head + " needs 'operator" + base + "' in '" + d->name + "'");
            return true;
        }
        if (owner != d)
        {
            error(pos,
                head + " is not available on '" + d->name + "': 'operator" + base + "' comes from the parent '"
                    + owner->name + "'. Declare 'operator" + base + "' in '" + d->name + "'");
            return true;
        }
        const std::string ret = ret_text(*m);
        if (!d->is_value) // a class operator cannot return "Value<C>" (HOT-159), so only a struct has the compound form
        {
            error(pos, head + " is not available on the class '" + d->name + "': an operator of a class cannot return 'Value<"
                    + d->name + ">'. Use a struct for a compound operator");
            return true;
        }
        if (m->params.size() != 1 || ret != d->name)
        {
            error(pos, head + " needs 'operator" + base + "' of '" + d->name + "' to return '" + d->name + "'");
            return true;
        }
        if (const std::string why = op_rhs_problem(*m, *b.rhs); !why.empty() && why != "a value of another class")
        {
            error(pos, head + " needs a value, not " + why);
            return true;
        }
        return false;
    }

    // The target "t" of an assignment, "++" or "--" is "a[i]" of an index operator that returns a value:
    // the code would write a temporary. Reports it and returns true.
    bool op_index_target_error(const Expr& t, uint32_t pos)
    {
        const Expr* x = &t;
        while (auto* p = std::get_if<ParenExpr>(&x->v))
        {
            if (!p->inner)
                return false;
            x = p->inner.get();
        }
        if (!std::holds_alternative<IndexExpr>(x->v))
            return false;
        const Method* m = op_use(*x);
        if (!m || m->ret.compare(0, 4, "ref ") == 0 || ast::is_ref_type(m->ret))
            return false;
        error(pos, "operator '[]' must return 'ref T' to be assigned");
        return true;
    }

    // HOT-176 (design 12, "Struct values"): a "get" gives a copy. These helpers find the property of
    // a value type that a write changes through that copy. Each step between the property and the
    // written place must be a value field of a script struct. Another step (a pointer, a handle, a
    // native member) can pass the write to another object, so it ends the search. HOT-183: an
    // element of a container that holds its elements by value is a step in the copy too.
    bool holds_value(const ast::TypeRef& tree, const std::string& t) const
    {
        if (std::optional<ast::TypeRef> in = optional_inner(tree))
            return holds_value(*in, render(*in)); // a value optional holds what its value holds
        for (const ast::TypeRef::Mark& m : tree.marks)
            if (m.kind == ast::TypeRef::Mark::Kind::Pointer)
                return false;
        if (tree.handle || counted_text(t))
            return false;
        if (value_elem(tree)) // the probe has no facts for a container of a script struct
            return true;
        if (const ClassDef* d = class_named(t))
            return d->is_value;
        return cx.native_value && cx.native_value(t);
    }
    // A "ref" to an element of this type changes the copy: a value or a builtin scalar. A handle, a
    // pointer or a smart pointer element passes a write through the "ref" to its object.
    bool bound_value(const ast::TypeRef& tree, const std::string& t) const
    {
        return holds_value(tree, t) || (tree.marks.empty() && !tree.handle && is_builtin_type(t));
    }
    // The value of the optional "T?" or "std.optional<T>", else null.
    static std::optional<ast::TypeRef> optional_inner(const ast::TypeRef& t)
    {
        if (!t.marks.empty() && t.marks.back().kind == ast::TypeRef::Mark::Kind::Optional)
        {
            ast::TypeRef in = t;
            in.marks.pop_back();
            return in;
        }
        if (t.marks.empty() && t.kind == ast::TypeRef::Kind::Name && t.args.size() == 1 && t.path.size() == 2
            && t.path[0] == "std" && t.path[1] == "optional")
            return t.args[0];
        return std::nullopt;
    }
    // The element of a container that holds its elements by value: a vector, a deque, an array, a
    // fixed array "T[N]" or the value of a map. Else null (a span, a view, another type).
    static std::optional<ast::TypeRef> value_elem(const ast::TypeRef& t)
    {
        if (!t.marks.empty())
            return t.marks.back().fixed() ? elem_tree(t) : std::nullopt;
        if (t.kind != ast::TypeRef::Kind::Name || t.args.empty())
            return std::nullopt;
        if (t.vector)
            return t.args[0];
        if (t.path.size() != 2 || (t.path[0] != "std" && t.path[0] != "ea"))
            return std::nullopt;
        const std::string& n = t.path[1];
        if (n == "vector" || n == "deque" || n == "array")
            return t.args[0];
        if ((n == "map" || n == "unordered_map") && t.args.size() == 2)
            return t.args[1];
        return std::nullopt;
    }
    // The object of "x" when "x" is "c.front()", "c.back()" or "c.at(i)": a call that gives a
    // reference to an element of a by-value container (value_path checks the container). A name
    // object goes to "views". Else null.
    static const Expr* elem_call(const Expr& x, std::deque<Expr>& views, std::string& fn)
    {
        auto* c = std::get_if<CallExpr>(&x.v);
        if (!c || !c->callee)
            return nullptr;
        const Expr* obj = nullptr;
        if (auto* m = std::get_if<MemberExpr>(&c->callee->v); m && !m->safe && m->obj)
        {
            fn = m->name;
            obj = m->obj.get();
        }
        else if (auto* n = std::get_if<NameExpr>(&c->callee->v); n && n->parts.size() >= 2)
        {
            fn = n->parts.back();
            obj = &views.emplace_back(NameExprView(*n, n->parts.size() - 1));
        }
        const size_t want = fn == "at" ? 1 : fn == "front" || fn == "back" ? 0 : 2;
        return obj && c->args.size() == want ? obj : nullptr;
    }
    // The type after the steps "fields" from the property "p". A step is a value field of a script
    // struct, "[]" (an index) or "(fn" (elem_call). Empty: a step can pass the write to another
    // object. "last" tells how to check the type of the last step: kStep (a value, as each step),
    // kPlace (the written place itself, no check) or kBound (a "ref" binds to it: bound_value).
    enum Last { kStep, kPlace, kBound };
    std::string value_path(const Property& p, const std::vector<std::string>& fields, Last last = kStep) const
    {
        if (!holds_value(p.type_tree, p.type))
            return {};
        ast::TypeRef tree = p.type_tree;
        std::string t = p.type;
        auto unwrap = [&]
        {
            if (std::optional<ast::TypeRef> in = optional_inner(tree))
            {
                tree = std::move(*in);
                t = render(tree);
            }
        };
        for (size_t i = 0; i < fields.size(); ++i)
        {
            const std::string& f = fields[i];
            unwrap();
            if (f[0] == '[' || f[0] == '(')
            {
                std::optional<ast::TypeRef> e = value_elem(tree);
                // The tree names a standard container, so "front", "back" and "at" have the non-const
                // overload that gives a reference. The probe has no facts for a script element type.
                if (!e)
                    return {};
                tree = std::move(*e);
                t = render(tree);
                const Last how = i + 1 == fields.size() ? last : kStep;
                if ((how == kStep && !holds_value(tree, t)) || (how == kBound && !bound_value(tree, t)))
                    return {};
                continue;
            }
            const ClassDef* d = class_named(t);
            const Field* fd = nullptr;
            for (const ClassDef* c = d && d->is_value ? d : nullptr; c && !fd; c = parent_of(*c))
                for (const Field& x : c->fields)
                    if (x.name == f)
                        fd = &x;
            if (!fd || !holds_value(fd->type_tree, fd->type))
                return {};
            t = fd->type;
            tree = fd->type_tree;
        }
        unwrap(); // a method of "Q.M()" for "S? Q" is a method of "S"
        return t;
    }
    // The static property that the read "C.get_P()" gives (the resolve step rewrites a read of a
    // static property to this call), or null.
    const Property* static_prop_read(const Expr& e) const
    {
        auto* c = std::get_if<CallExpr>(&e.v);
        auto* n = c && c->callee && c->args.empty() ? std::get_if<NameExpr>(&c->callee->v) : nullptr;
        const ClassDef* d = n && n->parts.size() == 2 && n->parts[1].rfind("get_", 0) == 0 ? class_named(n->parts[0]) : nullptr;
        if (d)
            for (const Property& p : d->sprops)
                if (p.name == n->parts[1].substr(4) && p.has_get)
                    return &p;
        return nullptr;
    }
    // The property that the first "k" parts of the name "n" name, or null.
    const Property* name_prop(const NameExpr& n, size_t k) const
    {
        const std::string& nm = n.parts[k - 1];
        const ClassDef* d = k > 1 ? prop_class(type_of(NameExprView(n, k - 1)))
            : cx.locals.count(nm) ? nullptr
                                  : cx.cls;
        return d ? find_prop(*d, nm) : nullptr;
    }
    // The type of "e". A bare property name has a type here too.
    std::string range_type(const Expr& e) const
    {
        const auto* n = std::get_if<NameExpr>(&e.v);
        const Property* p = n && !n->parts.empty() ? name_prop(*n, n->parts.size()) : nullptr;
        return p ? p->type : type_of(e);
    }
    // The place "t". "whole": "t" itself can be the property (a "ref" binding, the object of a
    // call). "call": "t" is the object of a call, so its own step is a step to check. "type" gets
    // the type of "t". "elems": a "ref" binds to each element of "t" ("foreach (ref var e in t)").
    const Property* copy_prop(const Expr& t, bool whole, bool call = false, std::string* type = nullptr, bool elems = false)
    {
        std::vector<std::string> fields; // the field steps after the property, the first step first
        std::deque<Expr> views; // the objects of elem_call steps
        std::string fn;
        Last last = kStep;
        const Expr* x = &t;
        for (bool self = whole;; self = true)
        {
            while (auto* p = std::get_if<ParenExpr>(&x->v))
            {
                if (!p->inner)
                    return nullptr;
                x = p->inner.get();
            }
            const bool step = call || x != &t; // the step of "x" leads to the written place
            const Property* p = nullptr;
            if (auto* n = std::get_if<NameExpr>(&x->v))
            {
                const size_t last = n->parts.size() - (self ? 0 : 1);
                size_t k = last;
                while (k >= 1 && !(p = name_prop(*n, k)))
                    --k;
                if (!p)
                    return nullptr;
                // The last part is the written place itself, unless it is the object of a call.
                const size_t end = step ? n->parts.size() : std::max(k, n->parts.size() - 1);
                fields.insert(fields.begin(), n->parts.begin() + k, n->parts.begin() + end);
            }
            else if (std::optional<PropRef> r = self ? prop_ref(const_cast<Expr&>(*x)) : std::nullopt)
                p = find_prop(*r->cls, r->name);
            if (!p && self)
                p = static_prop_read(*x);
            if (p)
            {
                if (elems)
                {
                    fields.push_back("[]");
                    last = kBound;
                }
                std::string pt = value_path(*p, fields, last);
                if (type)
                    *type = pt;
                return pt.empty() ? nullptr : p;
            }
            if (std::holds_alternative<NameExpr>(x->v))
                return nullptr;
            if (auto* m = std::get_if<MemberExpr>(&x->v); m && !m->safe && m->obj)
            {
                if (step)
                    fields.insert(fields.begin(), m->name);
                x = m->obj.get();
            }
            else if (auto* ix = std::get_if<IndexExpr>(&x->v); ix && ix->obj)
            {
                // "L[0].x": the element is a step. "ref var r = L[0]" binds to the element. "L[0] = 1"
                // writes the container itself.
                if (step || whole)
                    fields.insert(fields.begin(), "[]");
                if (!step && whole)
                    last = kBound;
                x = ix->obj.get();
            }
            else if (const Expr* o = elem_call(*x, views, fn))
            {
                if (!step) // "V.front() = 1" writes the element itself
                    last = whole ? kBound : kPlace;
                fields.insert(fields.begin(), "(" + fn);
                x = o;
            }
            else
                return nullptr;
        }
    }
    void copy_write_error(const Property& p, uint32_t pos)
    {
        error(pos, "the property '" + p.name
                + "' gives a copy of its value, so this change has no effect. Copy the value to a local, change the "
                  "local, then assign the local to '"
                + p.name + "'");
    }
    // A write to the place "t" through a property copy. Gives true after the error.
    bool copy_write_target(const Expr& t, bool whole, uint32_t pos, bool elems = false)
    {
        const Property* p = copy_prop(t, whole, false, nullptr, elems);
        if (p)
            copy_write_error(*p, pos);
        return p;
    }
    // True when "M" of the type "ot" can change a value: a script struct method that is not const,
    // or a native method that the probe knows as a writer.
    bool writer_method(const std::string& ot, const std::string& fn, size_t argc)
    {
        if (const ClassDef* d = class_named(ot))
        {
            const ClassDef* owner = nullptr;
            const Method* f = d->is_value ? find_fn(*d, fn, &owner) : nullptr;
            if (!f)
                return false;
            // Each overload that takes "argc" arguments must be a writer. Else C++ can select a reader.
            bool writes = false;
            for (const Method& m : owner->methods)
            {
                if ((m.name != fn && m.src_name != fn) || m.overrides_virtual)
                    continue;
                size_t req = 0;
                for (const Param& p : m.params)
                    req += p.def ? 0 : 1;
                if (argc < req || argc > m.params.size())
                    continue;
                if (m.is_readonly || m.self_const)
                    return false;
                writes = true;
            }
            return writes;
        }
        return cx.native_method && cx.native_method(ot, fn) == 'w';
    }
    // "P.M()" where "M" can change the copy that "P" gives.
    bool copy_write_call(const CallExpr& c)
    {
        if (!c.callee)
            return false;
        const Property* p = nullptr;
        std::string ot, fn;
        if (auto* n = std::get_if<NameExpr>(&c.callee->v); n && n->parts.size() >= 2)
        {
            p = copy_prop(*c.callee, false, false, &ot); // the parts before the method name
            fn = n->parts.back();
        }
        else if (auto* m = std::get_if<MemberExpr>(&c.callee->v); m && !m->safe && m->obj)
        {
            p = copy_prop(*m->obj, true, true, &ot);
            fn = m->name;
        }
        if (!p)
            return false;
        const bool writes = writer_method(ot, fn, c.args.size());
        if (writes)
            copy_write_error(*p, c.pos != 0 ? c.pos : pos_of(*c.callee));
        return writes;
    }

    // The type of the use "e" of an operator: the type that the operator method returns. A compare
    // gives "bool". Empty: "e" is no operator use.
    std::string op_result_type(const Expr& e) const
    {
        const Method* m = op_use(e);
        if (!m)
            return {};
        if (is_compare_op_ident(m->name))
            return "bool";
        std::string t = ret_text(*m);
        while (!t.empty() && (t.back() == '&' || t.back() == ' '))
            t.pop_back();
        return t;
    }

    // ---- checked integer divide and modulo (runtime/arith.h)
    enum class NumKind
    {
        Unknown, // the pass does not know the type: the helper decides at C++ compile time
        Int,
        Float,
        Other // another known type, for example a class with its own operator
    };

    // The C++ name of the numeric type "t" (int8_t .. uint64_t, float, double). Empty: not a plain number type.
    std::string number_target(std::string t) const
    {
        if (t.compare(0, 6, "const ") == 0)
            t.erase(0, 6);
        while (!t.empty() && (t.back() == '&' || t.back() == ' '))
            t.pop_back();
        if (const char* cpp = builtin_cpp_name(t))
            t = cpp;
        static const std::set<std::string> ok = {"int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t",
            "uint32_t", "uint64_t", "float", "double"};
        return ok.count(t) ? t : std::string();
    }

    // True when "e" has only literals, signs, parentheses and arithmetic operators.
    static bool constant_tree(const Expr& e)
    {
        if (std::holds_alternative<NumberExpr>(e.v))
            return true;
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && constant_tree(*p->inner);
        if (const auto* u = std::get_if<UnaryExpr>(&e.v))
            return !u->postfix && (u->op == "-" || u->op == "+") && u->operand && constant_tree(*u->operand);
        if (const auto* b = std::get_if<BinaryExpr>(&e.v))
            return b->lhs && b->rhs && constant_tree(*b->lhs) && constant_tree(*b->rhs)
                && (b->op == "+" || b->op == "-" || b->op == "*" || b->op == "/" || b->op == "%" || b->op == "<<"
                    || b->op == ">>" || b->op == "&" || b->op == "|" || b->op == "^");
        return false;
    }

    // ---- literal arithmetic (rule 3 of the design): an expression of only literals has an exact value without a size
    struct ConstVal
    {
        bool real = false;
        bool u = false; // a literal had the suffix "u"
        bool l = false; // a literal had the suffix "l"
        bool sf = false; // a real literal had the suffix "f"
        bool sd = false; // a real literal had the suffix "d"
        // The integer value is "neg" and "mag": it is in the range -UINT64_MAX .. UINT64_MAX (MSVC has no int128).
        bool neg = false;
        uint64_t mag = 0;
        double d = 0;
        int64_t i64() const { return static_cast<int64_t>(neg ? 0 - mag : mag); } // only for mag <= INT64_MAX + 1
        void set(int64_t v)
        {
            neg = v < 0;
            mag = neg ? 0 - static_cast<uint64_t>(v) : static_cast<uint64_t>(v);
        }
        double as_real() const { return real ? d : neg ? -static_cast<double>(mag) : static_cast<double>(mag); }
    };

    static bool literal_const(const std::string& text, ConstVal& v)
    {
        std::string t;
        for (char c : text)
            if (c != '_')
                t += c;
        const bool prefixed = t.size() > 2 && t[0] == '0' && std::strchr("xXbB", t[1]);
        size_t end = t.size();
        while (end > 0 && std::strchr("uUlL", t[end - 1]))
        {
            v.u = v.u || t[end - 1] == 'u' || t[end - 1] == 'U';
            v.l = v.l || t[end - 1] == 'l' || t[end - 1] == 'L';
            --end;
        }
        if (!prefixed && end > 0 && std::strchr("fFdD", t[end - 1]))
        { // "1.5f", "1d": a real number
            v.sf = t[end - 1] == 'f' || t[end - 1] == 'F';
            v.sd = !v.sf;
            --end;
            v.real = true;
        }
        const std::string core = t.substr(0, end);
        if (core.empty())
            return false;
        if (!prefixed && (v.real || core.find_first_of(".eE") != std::string::npos))
        {
            v.real = true;
            v.d = std::strtod(core.c_str(), nullptr);
            return std::isfinite(v.d);
        }
        uint64_t x = 0;
        if (!decimal_value(core, x))
            return false;
        v.mag = x;
        return true;
    }

    // The exact value of "e" (only literals, signs and the operators of constant_tree). False: no value (a
    // zero divisor, a value that is too large). "err" gets the text of a shift that does not fit ulong.
    static bool const_value(const Expr& e, ConstVal& out, std::string* err)
    {
        const auto small = [&](const ConstVal& v) { return v.real || v.mag < (uint64_t{1} << 63); }; // fits int64
        if (const auto* n = std::get_if<NumberExpr>(&e.v))
            return literal_const(n->text, out);
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && const_value(*p->inner, out, err);
        if (const auto* u = std::get_if<UnaryExpr>(&e.v))
        {
            if (!u->operand || !const_value(*u->operand, out, err))
                return false;
            if (u->op == "-")
                out.neg = !out.neg && out.mag != 0, out.d = -out.d;
            return true;
        }
        const auto* b = std::get_if<BinaryExpr>(&e.v);
        ConstVal l, r;
        if (!b || !b->lhs || !b->rhs || !const_value(*b->lhs, l, err) || !const_value(*b->rhs, r, err) || !small(l) || !small(r))
            return false;
        out = ConstVal{};
        out.u = l.u || r.u;
        out.l = l.l || r.l;
        out.sf = l.sf || r.sf;
        out.sd = l.sd || r.sd;
        const std::string& op = b->op;
        if (l.real || r.real)
        {
            const double x = l.as_real(), y = r.as_real();
            out.real = true;
            if (op == "+")
                out.d = x + y;
            else if (op == "-")
                out.d = x - y;
            else if (op == "*")
                out.d = x * y;
            else if (op == "/" && y != 0)
                out.d = x / y;
            else
                return false;
            return std::isfinite(out.d);
        }
        const int64_t x = l.i64(), y = r.i64(); // the operands are small
        if (op == "+" || op == "-")
        { // the sum of two values below 2^63 fits the magnitude
            const bool yneg = op == "-" ? !r.neg && r.mag != 0 : r.neg;
            if (l.neg == yneg)
                out.neg = l.neg, out.mag = l.mag + r.mag;
            else if (l.mag >= r.mag)
                out.neg = l.neg, out.mag = l.mag - r.mag;
            else
                out.neg = yneg, out.mag = r.mag - l.mag;
            out.neg = out.neg && out.mag != 0;
        }
        else if (op == "*")
        {
            if (r.mag != 0 && l.mag > UINT64_MAX / r.mag)
                return false; // above the range
            out.mag = l.mag * r.mag;
            out.neg = l.neg != r.neg && out.mag != 0;
        }
        else if ((op == "/" || op == "%") && y != 0)
            out.set(op == "/" ? x / y : x % y);
        else if (op == "<<" && !r.neg && !l.neg)
        { // rule 3: the result is exact, and it has the type long or ulong
            if (l.mag != 0 && (r.mag >= 64 || l.mag > (UINT64_MAX >> r.mag)))
            {
                if (err)
                    *err = "the value of this shift does not fit the type ulong";
                return false;
            }
            out.mag = l.mag == 0 ? 0 : l.mag << r.mag;
            if (l.l && !l.u && out.mag > INT64_MAX) // a signed long keeps the low 64 bits: "1L << 63" is long.MinValue
                out.neg = true, out.mag = 0 - out.mag;
        }
        else if (op == ">>" && !r.neg && r.mag < 100)
            out.set(x >> (r.mag > 63 ? 63 : static_cast<int>(r.mag)));
        else if (op == "&")
            out.set(x & y);
        else if (op == "|")
            out.set(x | y);
        else if (op == "^")
            out.set(x ^ y);
        else
            return false;
        return true;
    }

    // Replaces the operation "e" of only literals with its exact value: "1 << 40" becomes "1099511627776".
    void fold_literals(Expr& e)
    {
        if (!std::holds_alternative<BinaryExpr>(e.v) || !constant_tree(e))
            return;
        ConstVal v;
        std::string err;
        const uint32_t pos = pos_of(e);
        if (!const_value(e, v, &err))
        {
            if (!err.empty())
            { // the value is gone: the expression is a literal, so the error shows one time
                error(pos, err);
                e.v = NumberExpr{"0", pos};
            }
            return;
        }
        if (!v.real && v.neg && v.mag == uint64_t{1} << 63)
        { // C++ has no literal for the smallest long
            e.v = RawExpr{"INT64_MIN", pos};
            return;
        }
        bool negative = false;
        std::string text;
        if (v.real)
        {
            negative = std::signbit(v.d) && v.d != 0;
            const double a = std::fabs(v.d);
            char buf[40];
            for (int prec = 15; prec <= 17; ++prec)
            {
                std::snprintf(buf, sizeof buf, "%.*g", prec, a);
                if (std::strtod(buf, nullptr) == a)
                    break;
            }
            text = buf;
            if (text.find_first_of(".e") == std::string::npos)
                text += ".0";
            text += v.sd ? "d" : v.sf ? "f" : ""; // the widest suffix of the literals stays
        }
        else
        {
            negative = v.neg;
            uint64_t a = v.mag;
            do
                text.insert(text.begin(), static_cast<char>('0' + static_cast<int>(a % 10)));
            while (a /= 10);
            text += std::string(v.u ? "u" : "") + (v.l ? "l" : ""); // the suffixes of the literals stay
        }
        ExprP num = make_expr(NumberExpr{text, pos});
        if (negative)
            e.v = UnaryExpr{"-", std::move(num), false, pos};
        else
            e.v = NumberExpr{text, pos};
    }

    // The literals of "e" take the numeric type "type" of the context (call it before the lowering).
    // "direct": the type is the declared type of the whole value, so a literal that does not fit is an error.
    void lit_target(Expr& e, const std::string& type, bool direct = true, bool negative = false)
    {
        fold_literals(e);
        if (auto* col = std::get_if<CollectionExpr>(&e.v))
        { // "std.vector<double> v = [0.1];": the element type is the context of each element
            if (!col->is_map)
                if (const std::string el = container_element_type(type, true); !el.empty())
                    for (ExprP& x : col->elems)
                        if (x)
                            lit_target(*x, el);
            return;
        }
        const std::string t = number_target(type);
        if (t.empty())
            return;
        if (auto* n = std::get_if<NumberExpr>(&e.v))
        {
            n->target = t;
            n->negative = negative;
            n->direct = direct;
        }
        else if (auto* p = std::get_if<ParenExpr>(&e.v); p && p->inner)
            lit_target(*p->inner, type, direct, negative);
        else if (auto* u = std::get_if<UnaryExpr>(&e.v); u && !u->postfix && u->operand && (u->op == "-" || u->op == "+"))
            lit_target(*u->operand, type, direct, negative != (u->op == "-"));
        else if (auto* b = std::get_if<BinaryExpr>(&e.v); b && b->lhs && b->rhs && constant_tree(e))
        { // "int64 y = 1 << 40;": the size of the context reaches all literals, not the shift count
            lit_target(*b->lhs, type, false);
            if (b->op != "<<" && b->op != ">>")
                lit_target(*b->rhs, type, false);
        }
    }

    // "var x = <literals>;": no context. The literals get the default types of rule 4 of the design.
    void lit_var(Expr& e)
    {
        if (!constant_tree(e))
            return;
        fold_literals(e);
        if (auto* n = std::get_if<NumberExpr>(&e.v))
            n->target = "var";
        else if (auto* p = std::get_if<ParenExpr>(&e.v); p && p->inner)
            lit_var(*p->inner);
        else if (auto* u = std::get_if<UnaryExpr>(&e.v); u && u->operand)
            lit_var(*u->operand);
    }

    // A literal next to an operand of a known numeric type takes that type ("x * 0.1" with a double "x").
    void lit_neighbor(Expr* lit, const Expr* other)
    {
        if (!lit || !other || !constant_tree(*lit) || constant_tree(*other))
            return;
        const std::string t = operand_type(*other);
        if (t.empty() || type_kind(t) == NumKind::Other)
            return;
        lit_target(*lit, t, false);
    }

    // The kind of a type text.
    NumKind type_kind(std::string t) const
    {
        if (t.compare(0, 6, "const ") == 0)
            t.erase(0, 6);
        while (!t.empty() && (t.back() == '&' || t.back() == ' '))
            t.pop_back();
        if (t.empty())
            return NumKind::Unknown;
        if (t == "float" || t == "double" || t == "long double")
            return NumKind::Float;
        static const std::set<std::string> ints = {"bool", "char", "wchar_t", "signed char", "unsigned char", "short",
            "unsigned short", "int", "unsigned", "unsigned int", "long", "unsigned long", "long long",
            "unsigned long long", "size_t", "std::size_t", "ptrdiff_t", "std::ptrdiff_t", "ssize_t"};
        if (ints.count(t))
            return NumKind::Int;
        if (const char* cpp = builtin_cpp_name(t))
        {
            const std::string c = cpp;
            return c == "float" || c == "double" ? NumKind::Float : NumKind::Int;
        }
        if ((t.compare(0, 3, "int") == 0 || t.compare(0, 4, "uint") == 0) && t.size() > 5
            && t.compare(t.size() - 2, 2, "_t") == 0)
            return NumKind::Int; // int32_t, uint64_t, intptr_t and the others
        // A script class has its own operator. Any other name can be an alias of an integer type.
        return class_named(t) ? NumKind::Other : NumKind::Unknown;
    }

    // The text of an integer literal without a sign, or empty for any other expression.
    static std::string int_literal(const Expr& e)
    {
        const auto* n = std::get_if<NumberExpr>(&e.v);
        if (!n)
            return {};
        const std::string& t = n->text;
        const bool hex = t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
        if (!hex && t.find_first_of(".eEfFdD") != std::string::npos)
            return {}; // "d" and "D" are float suffixes
        return t;
    }

    // The literal "e" without parentheses and a sign: gives the sign too.
    static const Expr& strip_sign(const Expr& e, bool& negative)
    {
        const Expr* x = &e;
        for (;;)
        {
            if (auto* p = std::get_if<ParenExpr>(&x->v); p && p->inner)
                x = p->inner.get();
            else if (auto* u = std::get_if<UnaryExpr>(&x->v); u && !u->postfix && u->operand && (u->op == "-" || u->op == "+"))
            {
                negative = negative != (u->op == "-");
                x = u->operand.get();
            }
            else
                return *x;
        }
    }

    // True when the divisor is an integer literal that is not 0 and not -1: no check is needed.
    static bool safe_divisor_literal(const Expr& e)
    {
        bool negative = false;
        const std::string t = int_literal(strip_sign(e, negative));
        if (t.empty())
            return false;
        size_t i = t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X' || t[1] == 'b' || t[1] == 'B') ? 2 : 0;
        std::string digits; // without the prefix, the separators and the suffix
        for (; i < t.size(); ++i)
            if (t[i] != '\'' && t[i] != 'u' && t[i] != 'U' && t[i] != 'l' && t[i] != 'L')
                digits += t[i];
        const size_t first = digits.find_first_not_of('0');
        if (first == std::string::npos)
            return false; // zero
        return !(negative && digits.compare(first, std::string::npos, "1") == 0);
    }

    // The type text of the operand "e" (before its lowering). Empty: not known.
    std::string operand_type(const Expr& e) const
    {
        if (const std::string* n = simple_name(e); n && !cx.locals.count(*n) && cx.cls && cx.allow_this)
            if (const Property* p = find_prop(*cx.cls, *n))
                return p->script_type.empty() ? p->type : p->script_type;
        if (const MemberExpr* m = this_member(e); m && cx.allow_this && cx.cls)
        { // this.name: a field or a property of the class
            if (const Field* f = find_field(*cx.cls, m->name))
                return type_text(*f);
            if (const Property* p = find_prop(*cx.cls, m->name))
                return p->script_type.empty() ? p->type : p->script_type;
        }
        return type_of(e);
    }

    // The kind of the operand "e" (before its lowering).
    NumKind num_kind(const Expr& e) const
    {
        bool negative = false;
        const Expr& x = strip_sign(e, negative);
        if (const auto* n = std::get_if<NumberExpr>(&x.v))
            return int_literal(x).empty() && !n->text.empty() ? NumKind::Float : NumKind::Int;
        return type_kind(operand_type(x));
    }

    static const Expr& strip_parens(const Expr& e)
    {
        const auto* p = std::get_if<ParenExpr>(&e.v);
        return p && p->inner ? strip_parens(*p->inner) : e;
    }

    // True when "e" is a number, a char, a bool or an enum (before its lowering).
    bool is_number_value(const Expr& e) const
    {
        const Expr& x = strip_parens(e);
        if (std::holds_alternative<NumberExpr>(x.v) || std::holds_alternative<CharExpr>(x.v))
            return true;
        if (const std::string* n = simple_name(x); n && !cx.locals.count(*n) && (*n == "true" || *n == "false"))
            return true;
        if (const auto* b = std::get_if<BinaryExpr>(&x.v); b && b->lhs && b->rhs && checked_helper(b->op))
            return !is_assign_op(b->op) && is_number_value(*b->lhs) && is_number_value(*b->rhs);
        if (const auto* nm = std::get_if<NameExpr>(&x.v);
            nm && nm->parts.size() == 2 && !cx.locals.count(nm->parts[0]) && cx.script_enums.count(nm->parts[0]))
            return true; // "Color.Red"
        const NumKind k = num_kind(x);
        return k == NumKind::Int || k == NumKind::Float || cx.script_enums.count(operand_type(x));
    }

    // True when the type text names a string: "string", "std.string", "const ea::string&", "String".
    static bool is_string_text(std::string t)
    {
        while (!t.empty() && (t.back() == '&' || t.back() == ' '))
            t.pop_back();
        return t.size() >= 6
            && (t.compare(t.size() - 6, 6, "string") == 0 || t.compare(t.size() - 6, 6, "String") == 0);
    }

    // "lit + e" and "lit - e": C++ moves the pointer of the literal (design 02). Gives an error for a
    // value that does not make text. "add" is true when the type of "e" is not known: hot::lit_add
    // then checks it in the C++ compile.
    bool literal_sum(const BinaryExpr& b, bool& add)
    {
        const bool lhs = std::holds_alternative<StringExpr>(strip_parens(*b.lhs).v);
        const bool rhs = std::holds_alternative<StringExpr>(strip_parens(*b.rhs).v);
        if (!lhs && !rhs)
            return true;
        const Expr& other = strip_parens(lhs ? *b.rhs : *b.lhs);
        const uint32_t pos = b.pos != 0 ? b.pos : pos_of(*b.lhs);
        if (lhs && rhs)
            error(pos, "write one string literal");
        else if ((b.op == "-" && lhs) || is_number_value(other))
            error(pos, "a string literal plus a number does not make text: write $\"abc{k}\"");
        else
        {
            add = b.op == "+" && !std::holds_alternative<InterpExpr>(other.v) && !is_string_text(operand_type(other));
            return true;
        }
        return false;
    }

    // True when the shift "l op r" is an integer shift: it calls hot::shl or hot::shr. "lk" is the kind of
    // the left operand. A count wraps to the width, so each integer shift needs the helper.
    bool is_int_shift(NumKind lk, const Expr& r) const
    {
        const NumKind rk = num_kind(r);
        if (lk == NumKind::Float || lk == NumKind::Other || rk == NumKind::Float || rk == NumKind::Other)
            return false;
        // A stream manipulator such as std::endl is a function template: it has no type to deduce.
        if (const auto* raw = std::get_if<RawExpr>(&r.v); raw && raw->text.find("std::") != std::string::npos
            && raw->text.find_first_of("()") == std::string::npos)
            return false;
        if (const auto* nm = std::get_if<NameExpr>(&r.v); nm && nm->parts.size() > 1 && nm->parts[0] == "std")
            return false;
        if (const auto* mem = std::get_if<MemberExpr>(&r.v); mem && mem->obj)
        {
            const Expr* root = mem->obj.get();
            while (const auto* m2 = std::get_if<MemberExpr>(&root->v))
                root = m2->obj.get();
            if (const std::string* rn = root ? simple_name(*root) : nullptr; rn && *rn == "std")
                return false;
        }
        return true;
    }

    // The name of the helper (hot::checked_<name>) of the operator "op" in a checked block. Null: no helper.
    static const char* checked_helper(const std::string& op)
    {
        static const std::map<std::string, const char*> names = {{"+", "add"}, {"-", "sub"}, {"*", "mul"},
            {"+=", "add_assign"}, {"-=", "sub_assign"}, {"*=", "mul_assign"}};
        const auto it = names.find(op);
        return it == names.end() ? nullptr : it->second;
    }

    // The operands of "int op uint" give long (as in C#). C++ gives unsigned. Returns 1 when the left
    // operand must be widened to long, 2 for the right operand, else 0. Only operands of a known type count.
    int mixed_sign_operand(const BinaryExpr& b) const
    {
        static const std::set<std::string> ops = {"+", "-", "*", "/", "%", "&", "|", "^", "<", ">", "<=", ">=", "==", "!="};
        if (!b.lhs || !b.rhs || !ops.count(b.op))
            return 0;
        const auto type_of_side = [&](const Expr& side) -> std::string
        {
            bool negative = false;
            const Expr& c = strip_sign(side, negative);
            if (const auto* n = std::get_if<NumberExpr>(&c.v))
            { // the suffix "u" is a uint
                const bool u = n->text.find_first_of("uU") != std::string::npos
                    && n->text.find_first_of("lL") == std::string::npos && int_literal(c) == n->text;
                return u ? "uint32_t" : "";
            }
            return number_target(operand_type(side));
        };
        const auto small_signed = [](const std::string& t) { return t == "int8_t" || t == "int16_t" || t == "int32_t"; };
        const std::string l = type_of_side(*b.lhs), r = type_of_side(*b.rhs);
        if (small_signed(l) && r == "uint32_t")
            return 1;
        return l == "uint32_t" && small_signed(r) ? 2 : 0;
    }

    // Widens the lowered operand "side" to long.
    void widen_operand(ExprP& side)
    {
        const uint32_t pos = pos_of(*side);
        side = call_of("static_cast<int64_t>", args_of(std::move(side)), pos);
    }

    // MIGRATION-TEMP: remove after migration (the warning of a new result type)
    void warn_new_type(uint32_t pos, const std::string& text, const char* type, const char* why)
    {
        if (cx.map)
            diag.warn(pos, *cx.map, "the type of '" + text + "' is " + type + " now: " + why);
    }

    // True when "l op r" needs hot::div or hot::mod. "r" is the right operand.
    bool div_checked(NumKind l, const Expr& r) const
    {
        const NumKind rk = num_kind(r);
        if (l == NumKind::Float || l == NumKind::Other || rk == NumKind::Float || rk == NumKind::Other)
            return false;
        return !safe_divisor_literal(r);
    }

    // The script type of an expression before its lowering. Empty: not known.
    std::string type_of(const Expr& e) const
    {
        if (std::string t = type_api_type(e); !t.empty())
            return t;
        if (auto* ix = std::get_if<IndexExpr>(&e.v))
        {
            if (const std::string t = op_result_type(e); !t.empty())
                return t;
            return ix->obj ? element_type(type_of(*ix->obj)) : std::string();
        }
        if (std::holds_alternative<ThisExpr>(e.v))
            return cx.allow_this && cx.cls ? cx.cls->name : std::string();
        if (const std::string* n = simple_name(e))
        {
            if (!cx.locals.count(*n))
            { // a field of the class (S20b)
                const Field* f = cx.allow_this && cx.cls ? find_field(*cx.cls, *n) : nullptr;
                if (f)
                    return type_text(*f);
                // A bare property name is a read through the getter, so it has the type of the property.
                if (cx.cls)
                {
                    const Property* pr = cx.allow_this ? find_prop(*cx.cls, *n) : nullptr;
                    for (const Property& sp : cx.cls->sprops)
                        if (sp.name == *n)
                            pr = &sp;
                    if (pr)
                        return pr->script_type.empty() ? pr->type : pr->script_type;
                }
                // A module variable (G11): its script type can hold a script class handle.
                auto mv = cx.module_vars.find(*n);
                return mv != cx.module_vars.end() ? mv->second : std::string();
            }
            auto it = cx.local_type.find(*n);
            return it == cx.local_type.end() ? std::string() : it->second;
        }
        if (auto* nw = std::get_if<NewExpr>(&e.v))
            return class_named(nw->type) ? nw->type : std::string();
        if (auto* p = std::get_if<ParenExpr>(&e.v))
            return type_of(*p->inner);
        if (auto* aw = std::get_if<UnaryExpr>(&e.v); aw && !aw->postfix && aw->op == "await" && aw->operand)
            return task_value_type(type_of(*aw->operand)); // "await" of a "Task<T>" gives T
        if (auto* tn = std::get_if<TernaryExpr>(&e.v))
        { // both branches must have the same known type
            if (!tn->a || !tn->b)
                return {};
            const std::string ta = type_of(*tn->a);
            return !ta.empty() && ta == type_of(*tn->b) ? ta : std::string();
        }
        if (auto* u = std::get_if<UnaryExpr>(&e.v))
        {
            if (u->postfix)
            {
                if (u->op != "!" || !u->operand)
                    return {};
                std::string t = type_of(*u->operand);
                if (is_value_optional(t) || is_handle_optional(t))
                { // the unwrap of a "T?" gives "T"
                    while (!t.empty() && (t.back() == '&' || t.back() == ' '))
                        t.pop_back();
                    t.pop_back();
                }
                return t;
            }
            if (u->op == "++" || u->op == "--") // the value of "++x" on a value "T?" is "x"
                if (const std::string t = type_of(*u->operand); is_value_optional(t))
                    return t;
            // "($C)h" has the class "C" when "C" is a script class: a member call on it is a script call.
            if (u->op.size() > 3 && u->op[0] == '(' && u->op[1] == '$' && u->op.back() == ')')
                if (const std::string to = u->op.substr(2, u->op.size() - 3); class_named(to))
                    return to;
            return op_result_type(e);
        }
        if (auto* b = std::get_if<BinaryExpr>(&e.v))
        {
            if (b->op != "??" && b->lhs && b->rhs)
            { // the value of "x = v" and "x op= v" on a value "T?" is "x"
                if (is_assign_op(b->op))
                    if (const std::string t = type_of(*b->lhs); is_value_optional(t))
                        return t;
                return op_result_type(e);
            }
            if (b->op != "??" || !b->lhs || !b->rhs)
                return {};
            if (std::holds_alternative<NullExpr>(b->rhs->v)) // "x ?? null" keeps the type "T?" of "x"
                if (std::string t = type_of(*b->lhs); is_optional(t))
                    return t;
            const std::string t = common_type(type_of(*b->lhs), type_of(*b->rhs));
            const ClassDef* d = class_named(t);
            return d && !d->is_value ? t : std::string();
        }
        if (auto* tt = std::get_if<TypeTestExpr>(&e.v))
        {
            const ClassDef* d = tt->is_as ? class_named(tt->type) : nullptr;
            if (tt->is_as && iface_named(tt->type))
                return tt->type;
            return d && !d->is_value ? tt->type : std::string();
        }
        if (auto* nm = std::get_if<NameExpr>(&e.v))
        { // a.b.c with a local or field head, before member_chain
            if (nm->parts.size() < 2)
                return {};
            std::string t = type_of(NameExprView(*nm, 1));
            for (size_t i = 1; i < nm->parts.size() && !t.empty(); ++i)
                t = member_type(t, nm->parts[i]);
            return t;
        }
        if (auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (std::holds_alternative<BaseExpr>(m->obj->v))
                return {};
            const std::string mt = member_type(type_of(*m->obj), m->name);
            return m->safe ? safe_result_type(mt) : mt;
        }
        if (auto* c = std::get_if<CallExpr>(&e.v))
        {
            if (const std::string* n = simple_name(*c->callee))
            {
                if (cx.locals.count(*n))
                    return {};
                if (const Method* st = bare_function(*n))
                    return st->script_ret;
                const Method* fn = cx.cls ? find_fn(*cx.cls, *n) : nullptr;
                return fn ? fn->script_ret : std::string();
            }
            if (auto* m = std::get_if<MemberExpr>(&c->callee->v))
            {
                const std::string ot = type_of(*m->obj);
                if (m->name == "front" || m->name == "back" || m->name == "at")
                    if (const std::string el = element_type(ot); !el.empty())
                        return el;
                if (const std::string l = locked_type(ot, m->name); !l.empty())
                    return l;
                if (const InterfaceDef* id = iface_named(ot))
                {
                    const Method* im = iface_method(*id, m->name);
                    return im ? ret_text(*im) : std::string();
                }
                const ClassDef* d = class_named(ot);
                const Method* fn = d ? find_fn(*d, m->name) : nullptr;
                const std::string rt = fn ? fn->script_ret : std::string();
                return m->safe ? safe_result_type(rt) : rt;
            }
            if (auto* nm = std::get_if<NameExpr>(&c->callee->v))
            {
                if (nm->parts.size() < 2)
                    return {};
                if (nm->parts == std::vector<std::string>{"std", "weak_ptr"} && !nm->template_args.empty())
                    return "std::weak_ptr" + nm->template_args; // "std.weak_ptr<C>(x)"
                if (nm->parts.size() == 2 && nm->parts[0] == "std" && nm->parts[1] == "get" && c->args.size() == 1)
                    return tuple_get_type(nm->template_args, *c->args[0]);
                if (const Method* st = scope_static(*nm))
                    return st->script_ret;
                std::string t = type_of(NameExprView(*nm, nm->parts.size() - 1));
                const std::string& last = nm->parts.back();
                if (last == "front" || last == "back" || last == "at")
                    if (const std::string el = element_type(t); !el.empty())
                        return el;
                if (const std::string l = locked_type(t, nm->parts.back()); !l.empty())
                    return l;
                if (const InterfaceDef* id = iface_named(t))
                {
                    const Method* im = iface_method(*id, nm->parts.back());
                    return im ? ret_text(*im) : std::string();
                }
                const ClassDef* d = class_named(t);
                const Method* fn = d ? find_fn(*d, nm->parts.back()) : nullptr;
                return fn ? fn->script_ret : std::string();
            }
        }
        return {};
    }

    // True when the script class "anc" is the class "c" or one of its script parents.
    bool is_ancestor_or_same(const std::string& anc, const std::string& c) const
    {
        int depth = 0;
        for (const ClassDef* d = class_named(c); d && depth < 64; d = parent_of(*d), ++depth)
            if (d->name == anc)
                return true;
        return false;
    }

    // The type of "x ?? y" before its lowering. An unknown side gives the type of the other side.
    // Two different script classes give the nearest common script parent of the left class. When
    // there is no such parent, the type is the left type.
    std::string common_type(const std::string& l, const std::string& r) const
    {
        if (l.empty())
            return r;
        if (r.empty() || l == r)
            return l;
        int depth = 0;
        for (const ClassDef* d = class_named(l); d && depth < 64; d = parent_of(*d), ++depth)
            if (is_ancestor_or_same(d->name, r))
                return d->name;
        return l;
    }

    // A type that the pass tracks: the same filter as element_type, for a member of a pair.
    std::string element_of_type(const std::string& t) const
    {
        return t.empty() ? t : element_type("std::vector<" + t + ">");
    }

    // "w.lock()" of a "std.weak_ptr<C>" of a script class C gives the handle "$C". Else empty.
    std::string locked_type(const std::string& type, const std::string& method) const
    {
        std::vector<std::string> args;
        if (method != "lock" || template_parts(type, args) != "weak_ptr" || args.size() != 1)
            return {};
        const ClassDef* d = class_named(args[0]);
        return d && !d->is_value ? "$" + d->name : std::string();
    }

    // True for a call "std.get<N>(t)" with a known element type: a place for "&" (HOT-184).
    bool is_typed_std_get(const Expr& e) const
    {
        const auto* c = std::get_if<CallExpr>(&e.v);
        const auto* n = c ? std::get_if<NameExpr>(&c->callee->v) : nullptr;
        return n && n->parts == std::vector<std::string>{"std", "get"} && !type_of(e).empty();
    }

    // The type of "std.get<N>(t)" and "std.get<N>(std.move(t))" for a std tuple or pair "t". Else empty.
    std::string tuple_get_type(const std::string& targs, const Expr& arg) const
    {
        const Expr* a = &arg;
        if (auto* mv = std::get_if<CallExpr>(&a->v); mv && mv->args.size() == 1)
            if (auto* mn = std::get_if<NameExpr>(&mv->callee->v); mn && mn->parts == std::vector<std::string>{"std", "move"})
                a = mv->args[0].get();
        std::vector<std::string> args;
        const std::string type = type_of(*a); // the head views it
        const std::string_view head = template_parts(type, args);
        if ((head != "tuple" && head != "pair") || targs.size() != 3 || targs[1] < '0' || targs[1] > '9')
            return {};
        const size_t n = targs[1] - '0'; // shortcut: one digit, upgrade for tuples over 10 elements
        return n < args.size() ? element_of_type(args[n]) : std::string();
    }

    // The type of the member "name" of an object of the type "t": a field or a property.
    std::string member_type(const std::string& t, const std::string& name) const
    {
        // "n.kid" on an "N?" unwraps n, so the member is the one of N.
        const ClassDef* d = class_named(!t.empty() && t.back() == '?' ? t.substr(0, t.size() - 1) : t);
        if (!d)
            return element_of_type(pair_member_type(t, name));
        if (const Field* f = find_field(*d, name))
            return type_text(*f);
        if (const Property* p = find_prop(*d, name))
            return p->script_type.empty() ? p->type : p->script_type;
        return {};
    }

    // The type of the first "n" parts of a name, as a temporary expression.
    static Expr NameExprView(const NameExpr& nm, size_t n)
    {
        NameExpr head;
        head.parts.assign(nm.parts.begin(), nm.parts.begin() + static_cast<std::ptrdiff_t>(n));
        Expr e;
        e.v = std::move(head);
        return e;
    }

    // Records the type of a local. An empty type removes an older entry of the same name.
    void declare(const std::string& name, const std::string& type)
    {
        cx.locals.insert(name);
        cx.path_names.erase(name); // a new local hides a "foreach" variable
        cx.value_loops.erase(name);
        cx.weak_locals.erase(name); // a "[weak]" local adds the name again after this call
        cx.value_locals.erase(name); // a box local adds the name again after this call
        cx.cell_locals.erase(name); // a shared local adds the name again after this call
        cx.const_locals.erase(name); // a const local adds the name again after this call
        cx.array_locals.erase(name); // an array local adds the name again after this call
        cx.function_locals.erase(name);
        cx.std_get_locals.erase(name);
        cx.plain_locals.erase(name); // a by-value local adds the name again after this call
        if (is_ptr_ref_type(type))
            cx.ptr_ref_locals.insert(name);
        else
            cx.ptr_ref_locals.erase(name);
        if (type.empty())
            cx.local_type.erase(name);
        else
            cx.local_type[name] = object_type(type);
    }

    // ---- weak handles (task 38)
    // True for the next name() or member() call when the node is the target of "=". A target
    // is not locked: the assignment writes the weak_ptr itself.
    bool weak_target = false;
    // Method groups (doc/lambdas.md, "Method groups"). "key_stack" has the keys of the lambdas
    // around the current expression. "group_seen" counts the equal "m:" parts of the function.
    // "callees" has the callee of each call: a method name there is a call, not a group.
    std::vector<std::string> key_stack = {};
    std::map<std::string, int> group_seen = {};
    std::set<const Expr*> callees = {};
    std::set<const Expr*> amp_ok = {}; // the '&' markers that are a call argument
    bool target_next = false; // the same for the next expr() call

    // A field of the class "c" (or of a script parent) that has "[weak]".
    bool weak_field_of(const ClassDef& c, const std::string& n) const
    {
        const Field* f = find_field(c, n);
        return f && f->weak;
    }

    // A bare name that names a "[weak]" parameter, local or field of the current class.
    bool weak_bare(const std::string& n) const
    {
        if (cx.locals.count(n))
            return cx.weak_locals.count(n) != 0;
        // A script member wins over a module variable (the rule of name_inner).
        if (!cx.cls || !cx.allow_this || (is_module_var(n) && !is_script_member(n)))
            return false;
        return cx.weak_fields.count(n) != 0 || weak_field_of(*cx.cls, n);
    }

    // The member "name" of an object of the script type "t" is a "[weak]" field.
    bool weak_member(const std::string& t, const std::string& name) const
    {
        const ClassDef* d = class_named(t);
        return d && weak_field_of(*d, name);
    }

    // The name of the weak handle that the expression reads (the root of "x", "x.f", "x[i].f"
    // and "this.x"), else an empty string. Call it before the lowering of the expression.
    std::string weak_root(const Expr& e) const
    {
        if (auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (n->parts.empty() || !n->template_args.empty())
                return {};
            if (weak_bare(n->parts[0]))
                return n->parts[0];
            // "a.w": the field "w" of the script object "a"
            for (size_t i = 1; i < n->parts.size(); ++i)
            {
                const Expr head = NameExprView(*n, i);
                if (weak_member(type_of(head), n->parts[i]))
                    return n->parts[i];
            }
            return {};
        }
        if (auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (!m->obj)
                return {};
            if (std::holds_alternative<ThisExpr>(m->obj->v))
                return cx.cls && cx.allow_this && weak_field_of(*cx.cls, m->name) ? m->name : std::string();
            if (weak_member(type_of(*m->obj), m->name))
                return m->name;
            return weak_root(*m->obj);
        }
        if (auto* ix = std::get_if<IndexExpr>(&e.v))
            return ix->obj ? weak_root(*ix->obj) : std::string();
        if (auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner ? weak_root(*p->inner) : std::string();
        return {};
    }

    // True when the expression is the weak handle itself: "x", "this.x" or "obj.x".
    bool is_weak_handle(const Expr& e) const
    {
        if (auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (n->parts.size() == 1)
                return n->template_args.empty() && weak_bare(n->parts[0]);
            if (n->parts.size() < 2 || !n->template_args.empty())
                return false;
            const Expr head = NameExprView(*n, n->parts.size() - 1);
            return weak_member(type_of(head), n->parts.back());
        }
        if (auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (!m->obj)
                return false;
            if (std::holds_alternative<ThisExpr>(m->obj->v))
                return cx.cls && cx.allow_this && weak_field_of(*cx.cls, m->name);
            return weak_member(type_of(*m->obj), m->name);
        }
        return false;
    }

    // A reference into a weak handle dangles: the locked handle ends with the statement.
    void weak_ref_error(uint32_t pos, const std::string& name)
    {
        error(pos,
            "a reference into the weak handle '" + name
                + "' dangles: the lock ends with the statement. Copy the handle to a local first: 'T h = "
                + name + ";'");
    }

    // "new C()" as the whole value of a weak handle. The new object has no strong handle, so it
    // dies at once and the weak handle reads null.
    void reject_weak_new(const ExprP& e)
    {
        const Expr* x = e.get();
        while (x)
        {
            if (auto* p = std::get_if<ParenExpr>(&x->v))
                x = p->inner.get();
            else
                break;
        }
        if (!x)
            return;
        if (auto* n = std::get_if<NewExpr>(&x->v))
            error(n->pos ? n->pos : pos_of(*x),
                "'new' cannot be stored in a weak handle: the new object dies at once and the handle is null. "
                "Store it in a strong handle first: 'T h = new T(); w = h;'");
    }

    // The C++ type of a script type text, by TypeModel::cpp_storage(). An error is reported at "pos"
    // and the type stays as it is. The model must exist.
    std::string cpp_type(const std::string& type, TypeModel::StorageUse use, uint32_t pos)
    {
        std::string message;
        std::string r = cx.types->cpp_storage(type, use, &message);
        if (!message.empty())
        {
            error(pos, message);
            return type;
        }
        return r;
    }

    // The C++ type of a "[weak] T" parameter. The translator can rewrite "type" to it before the pass.
    std::string weak_param_type(const Param& p) const
    {
        if (p.type.find("weak_ptr<") != std::string::npos)
            return p.type;
        if (!cx.types)
            return {};
        const std::string& t = p.script_type.empty() ? p.type : p.script_type;
        // A type that is no handle is the weak storage already (a custom weak_handle template).
        return cx.types->is_handle(t) ? cx.types->weak_storage(t) : p.type;
    }

    // ---- box uses (V7)
    // A field of the class "c" (or of a script parent) that has box.
    bool value_field_of(const ClassDef& c, const std::string& n) const
    {
        const Field* f = find_field(c, n);
        return f && f->value;
    }

    // A bare name that names a box parameter, local or field of the current class.
    bool value_bare(const std::string& n) const
    {
        if (cx.locals.count(n))
            return cx.value_locals.count(n) != 0;
        if (!cx.cls || !cx.allow_this || (is_module_var(n) && !is_script_member(n)))
            return false;
        return cx.value_fields.count(n) != 0 || value_field_of(*cx.cls, n);
    }

    // The script function that a call names, when the pass knows it (the rules of type_of).
    const Method* callee_fn(const CallExpr& c) const
    {
        if (!c.callee)
            return nullptr;
        if (const std::string* n = simple_name(*c.callee))
        {
            if (cx.locals.count(*n))
                return nullptr;
            // A free function and a static method have no class to search (the rules of type_of).
            if (const Method* st = bare_function(*n))
                return st;
            return cx.cls ? find_fn(*cx.cls, *n) : nullptr;
        }
        if (auto* m = std::get_if<MemberExpr>(&c.callee->v))
        {
            if (!m->obj || std::holds_alternative<BaseExpr>(m->obj->v))
                return nullptr;
            const ClassDef* d = class_named(type_of(*m->obj));
            return d ? find_fn(*d, m->name) : nullptr;
        }
        if (auto* nm = std::get_if<NameExpr>(&c.callee->v))
        {
            if (nm->parts.size() < 2)
                return nullptr;
            if (const Method* st = scope_static(*nm))
                return st;
            const ClassDef* d = class_named(type_of(NameExprView(*nm, nm->parts.size() - 1)));
            return d ? find_fn(*d, nm->parts.back()) : nullptr;
        }
        return nullptr;
    }

    // The receiver of "x.Clone()". No built-in Clone exists: a class that has no "Clone" gets an error.
    const Expr* clone_recv(const Expr& e, size_t* name_parts = nullptr) const
    {
        const auto* c = std::get_if<CallExpr>(&e.v);
        if (!c || !c->args.empty() || !c->callee)
            return nullptr;
        if (const auto* m = std::get_if<MemberExpr>(&c->callee->v))
            return m->name == "Clone" && m->obj && !std::holds_alternative<BaseExpr>(m->obj->v) ? m->obj.get() : nullptr;
        if (const auto* nm = std::get_if<NameExpr>(&c->callee->v))
            if (nm->parts.size() >= 2 && nm->parts.back() == "Clone" && nm->template_args.empty())
            {
                *name_parts = nm->parts.size() - 1;
                return c->callee.get();
            }
        return nullptr;
    }

    // True when the expression is a box storage or reads one: a name, "this.f", "obj.f" of
    // a box field or a box local, or a call of a function that returns "C" (a bare script class).
    // Call it before the lowering of the expression.
    bool is_value_ref(const Expr& e) const
    {
        if (auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (n->parts.empty() || !n->template_args.empty())
                return false;
            if (n->parts.size() == 1)
                return value_bare(n->parts[0]);
            const ClassDef* d = class_named(type_of(NameExprView(*n, n->parts.size() - 1)));
            return d && value_field_of(*d, n->parts.back());
        }
        if (auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (!m->obj)
                return false;
            if (std::holds_alternative<ThisExpr>(m->obj->v))
                return cx.cls && cx.allow_this && value_field_of(*cx.cls, m->name);
            const ClassDef* d = class_named(type_of(*m->obj));
            return d && value_field_of(*d, m->name);
        }
        if (auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && is_value_ref(*p->inner);
        if (auto* c = std::get_if<CallExpr>(&e.v))
        {
            const Method* fn = callee_fn(*c);
            return fn && fn->ret_value;
        }
        if (std::holds_alternative<BinaryExpr>(e.v) || std::holds_alternative<UnaryExpr>(e.v)
            || std::holds_alternative<IndexExpr>(e.v))
        { // an operator of a script class that returns "C" gives a box
            const Method* m = op_use(e);
            return m && m->ret_value;
        }
        return false;
    }

    // A box goes to a handle: the code must copy the object into a box first, or the target
    // must be a box itself. The text is the hint of the error.
    void value_to_handle_error(uint32_t pos)
    {
        error(pos,
            "a value cannot convert to a handle: the box owns the object. Declare the target as 'Value<C>' to copy "
            "it");
    }

    // A value object or a box goes to an owner (a plain "C", "C?" or "Weak<C>").
    void value_owner_error(const Expr& e)
    {
        if (const std::string t = type_of(e); is_value_object(t))
            error(pos_of(e), "a value object has no owner: it cannot convert to a counted pointer. Write 'in Value<"
                    + script_type_text(cx.types->value_object_class(object_type(t))) + ">' to borrow it");
        else
            value_to_handle_error(pos_of(e));
    }

    // True when "e" is the name of a local box (not a field, not a "ref" local).
    bool value_local_name(const Expr& e) const
    {
        const auto* n = std::get_if<NameExpr>(&e.v);
        return n && n->parts.size() == 1 && cx.locals.count(n->parts[0])
            && !cx.ref_value_locals.count(n->parts[0]) && value_bare(n->parts[0]);
    }

    // True when "e" reads an existing object: a name, a member, "this" and so on. A new object, a call
    // result and an operator result are moves. The text of the translator (RawExpr) is not a source.
    bool copies_implicitly(const Expr& e) const
    {
        if (std::holds_alternative<NewExpr>(e.v) || std::holds_alternative<CallExpr>(e.v)
            || std::holds_alternative<RawExpr>(e.v))
            return false;
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && copies_implicitly(*p->inner);
        if (std::holds_alternative<BinaryExpr>(e.v) || std::holds_alternative<UnaryExpr>(e.v)
            || std::holds_alternative<IndexExpr>(e.v))
            return !op_use(e);
        return true;
    }

    // Prepares "e" for a "Value<C>" target (call it before the lowering of "e"). A value object takes
    // only "new C(args)" (value_object_init). A handle value (a bare native handle class) takes the handle.
    void value_wrap(ExprP& e, const std::string& type, bool moved = false)
    {
        if (is_value_object(type))
            return value_object_init(e, type, false);
        if (!e || !cx.types || !cx.types->is_handle_value(object_type(type)))
            return;
        const uint32_t pos = pos_of(*e);
        if (std::holds_alternative<NullExpr>(e->v))
        {
            error(pos, kNullValueError);
            return;
        }
        if (!moved && copies_implicitly(*e))
            error(pos, "an implicit copy of a class value is not valid: write '" + object_type(type) + "' to share the object");
        // a handle value is the handle: a new object and a call result go in, a call result must not be null
        if (!std::holds_alternative<NewExpr>(e->v) && !is_value_ref(*e))
        {
            std::string file = cx.map ? cx.map->file(pos) : std::string();
            if (file.empty() && cx.map)
                file = cx.map->main_file;
            file = std::filesystem::path(file).filename().string();
            const std::string where = file + ":" + std::to_string(cx.map ? cx.map->line(pos) : 0);
            std::vector<ExprP> a;
            a.push_back(std::move(e));
            a.push_back(raw(cpp_string(where + ": a value of '" + object_type(type) + "' cannot be null"), 0));
            e = call_of("hot::nonnull", std::move(a), pos);
        }
    }

    // True for "Value<C>" of a script class: a value object (HOT-159, inline_value.h).
    bool is_value_object(const std::string& type) const
    {
        return cx.types && !type.empty() && type[0] != '$' && !cx.types->value_object_shell(object_type(type)).empty();
    }

    // "x = new C(args)" on a value object (HOT-159): "hot::rebuild_value(x, C__value_kept(args))". The
    // builder copies the arguments first, then the old object dies and the new one takes its storage.
    void value_object_assign(ExprP& e, BinaryExpr& b)
    {
        const std::string type = type_of(*b.lhs);
        const auto* n = std::get_if<NameExpr>(&b.lhs->v);
        if (n && n->parts.size() == 1 && cx.value_params.count(n->parts[0]))
            return error(b.pos, "a borrowed value object cannot get a new object: '" + n->parts[0] + "' is a parameter");
        // A copy cannot write back, and a borrowed value object can be in the old object.
        if (const ClassDef* d = class_named(object_type(type)); d && b.rhs)
            if (const auto* nw = std::get_if<NewExpr>(&b.rhs->v))
                for (const Ctor& k : d->ctors)
                    for (size_t i = 0; nw->args.size() <= k.params.size() && i < nw->args.size(); ++i)
                    {
                        const Param& p = k.params[i];
                        if (p.mode == ParamMode::Ref || p.mode == ParamMode::Out
                            || (p.value && is_value_object(p.script_type.empty() ? p.type : p.script_type)))
                            return error(b.pos, "'x = new C(...)' copies the arguments before the old object dies: a "
                                    "constructor with a 'ref', 'out' or 'in Value<C>' parameter is not valid here");
                    }
        value_object_init(b.rhs, type, false, b.lhs.get());
        if (!b.rhs)
            return;
        member_chain(b.lhs);
        expr(b.lhs);
        expr(b.rhs);
        e = call_of("hot::rebuild_value", args_of(std::move(b.lhs), std::move(b.rhs)), b.pos);
    }

    // True for an argument of "target = new T(args)" that the old object cannot contain: a plain local, or a
    // field of "this" ("field", "this.field"). Its name is not a name in the target.
    bool outside_old_object(const Expr& arg, const Expr& target) const
    {
        const std::string* name = simple_name(arg);
        bool local = name && cx.plain_locals.count(*name);
        bool field = name && is_script_member(*name) && find_field(*cx.cls, *name);
        const std::string* member = nullptr;
        if (const auto* n = std::get_if<NameExpr>(&arg.v))
            member = n->parts.size() == 2 && n->parts[0] == "this" && n->template_args.empty() ? &n->parts[1] : nullptr;
        else if (const auto* m = std::get_if<MemberExpr>(&arg.v))
            member = std::holds_alternative<ThisExpr>(m->obj->v) ? &m->name : nullptr;
        if (member && cx.allow_this && cx.cls && find_field(*cx.cls, *member))
            name = member, field = true;
        if (!local && !field)
            return false;
        bool in_target = false;
        auto on_expr = [&](const Expr& x)
        {
            if (const auto* n = std::get_if<NameExpr>(&x.v))
                in_target = in_target || std::count(n->parts.begin(), n->parts.end(), *name);
            else if (const auto* m = std::get_if<MemberExpr>(&x.v))
                in_target = in_target || m->name == *name;
        };
        auto on_stmt = [](const Stmt&) {};
        walk::Walker<decltype(on_expr), decltype(on_stmt)>{on_expr, on_stmt, {}, {}, {}, {}}.expr(target);
        return !in_target;
    }

    // The initializer of a value object. "new(args)" and "new C(args)" build the object in its storage:
    // "S(C__value(args))", where S is the storage of a field or of a local. Null keeps the default constructor.
    // "target" is the left side of an assignment: the result is then only the builder (value_object_assign).
    // The builder is "C__value_kept(args)", or "hot::native_value<T>(args)" for a native class.
    void value_object_init(ExprP& e, const std::string& type, bool field, const Expr* target = nullptr)
    {
        if (!e)
            return;
        const std::string vt = object_type(type);
        const std::string c = cx.types->value_object_class(vt);
        const uint32_t pos = pos_of(*e);
        auto* n = std::get_if<NewExpr>(&e->v);
        if (std::holds_alternative<NullExpr>(e->v))
        {
            error(pos, kNullValueError);
            e = nullptr;
            return;
        }
        if (!n || n->array)
        {
            error(pos, copies_implicitly(*e)
                    ? "a value object cannot be copied: write 'new " + c + "(...)' to make a new object"
                    : "the initializer of 'Value<" + c + ">' must be 'new " + c + "(...)'");
            e = nullptr;
            return;
        }
        const std::string made = object_type(n->type[0] == '$' ? n->type.substr(1) : n->type);
        if (made != c)
        {
            error(pos, "'Value<" + c + ">' holds exactly a '" + c + "': the initializer makes a '" + made + "'");
            e = nullptr;
            return;
        }
        CallExpr b;
        b.pos = pos;
        // A native class has no generated builder: the runtime has a template (inline_value.h).
        const bool native = cx.types->is_native_value_object(vt);
        b.callee = raw(native ? "hot::native_value<" + cx.types->value_object_shell(vt) + ">"
                              : c + (target ? "__value_kept" : "__value"), pos);
        b.args = std::move(n->args);
        if (native && target)
        {
            for (ExprP& a : b.args)
                if (a && !outside_old_object(*a, *target))
                {
                    const uint32_t at = pos_of(*a);
                    a = call_of("hot::kept_value", args_of(std::move(a)), at);
                }
        }
        if (target)
        {
            e = make_expr(std::move(b));
            return;
        }
        e = call_of(cx.types->value_storage(vt, field ? TypeModel::StorageUse::Field : TypeModel::StorageUse::Local),
            args_of(make_expr(std::move(b))), pos);
    }

    // A parameter or a return of a bare handle class is a value too: the literal "null" is not valid.
    // shortcut: only the literal "null" is checked, a null handle from a call passes, add hot::nonnull at the boundary if a defect shows
    void null_to_handle_value(const ExprP& e, const std::string& type)
    {
        if (e && std::holds_alternative<NullExpr>(e->v) && cx.types && cx.types->is_handle_value(object_type(type)))
            error(pos_of(*e), kNullValueError);
    }

    // The expression "e" goes to the target of the script type "type", which is not a box.
    void value_not_to_handle(const ExprP& e, const std::string& type)
    {
        if (!e || type.empty())
            return;
        if (is_value_ref(*e) && is_value_object(type_of(*e)))
            return value_owner_error(*e); // also "C?": a value object has no owner
        const ClassDef* d = class_named(object_type(type));
        if (d && !d->is_value && is_value_ref(*e))
            value_owner_error(*e);
    }

    // "hot::lock(e)": the read of a weak handle.
    void lock(ExprP& e)
    {
        const uint32_t pos = pos_of(*e);
        std::vector<ExprP> a;
        a.push_back(std::move(e));
        e = call_of("hot::lock", std::move(a), pos);
    }

    // "hot::shell_of<C_Shell>(obj, "C")" for the lowered text of the object.
    std::string shell_text(const ClassDef& d, const std::string& obj_text) const
    {
        return "hot::shell_of<" + d.name + "_Shell>(" + obj_text + ", \"" + d.name + "\")";
    }

    // The name of the interface when "type" is an interface value type ("I" or "const I&"). A
    // "I&" that is not const is a reference to the handle: nothing converts to it.
    std::string iface_target(const std::string& type) const
    {
        const InterfaceDef* d = iface_named(type);
        if (!d)
            return {};
        std::string t = type;
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t'))
            t.pop_back();
        if (!t.empty() && t.back() == '&' && t.compare(0, 6, "const ") != 0)
            return {};
        return d->name;
    }

    // The expression "e" goes to a target of the interface type "iface" (D5). The result is
    // "hot::to_iface<I__iface>(e)". "null" becomes the empty handle. A bare "this" first becomes
    // the handle of the class. A class that does not list the interface is an error. A value
    // of an unknown type is wrapped: to_iface keeps an interface handle as it is.
    void to_iface_conv(ExprP& e, const std::string& iface)
    {
        const uint32_t pos = pos_of(*e);
        const std::string storage = cx.types ? cx.types->iface_storage(iface) : "hot::Iface<" + iface + "__iface>";
        if (std::holds_alternative<NullExpr>(e->v))
        {
            e = raw(storage + "()", pos);
            return;
        }
        if (std::holds_alternative<ThisExpr>(e->v))
        {
            if (!cx.allow_this || !cx.cls)
                return;
            if (!class_lists_iface(*cx.cls, iface))
            {
                error(pos, "the class '" + cx.cls->name + "' does not implement the interface '" + iface + "'");
                return;
            }
            coerce(e, cx.cls->name); // "this" becomes the handle of the object
        }
        else if (const std::string t = object_type(type_of(*e)); !t.empty())
        {
            if (t == iface)
                return;
            if (iface_named(t))
            {
                error(pos, "the interface '" + t + "' does not convert to the interface '" + iface + "': use 'as "
                    + iface + "'");
                return;
            }
            if (const ClassDef* d = class_named(t))
            {
                if (d->is_value)
                {
                    error(pos, "the struct '" + t + "' does not convert to the interface '" + iface + "'");
                    return;
                }
                if (!class_lists_iface(*d, iface))
                {
                    error(pos, "the class '" + t + "' does not implement the interface '" + iface + "'");
                    return;
                }
            }
        }
        e = call_of("hot::to_iface<" + iface + "__iface>", args_of(std::move(e)), pos);
    }

    // The type text of the handle of a script class: "C" gives "$C". Another text stays.
    std::string handle_form(const std::string& type) const
    {
        const ClassDef* d = class_named(type);
        return d && !d->is_value && type.compare(0, 1, "$") != 0 ? "$" + type : type;
    }

    // The class T of a handle type text: "$T", "const $T&", "std::shared_ptr<T>" or a bare native handle
    // class. Empty when the text is not a handle type. A bare script class is a box, so it is not a handle.
    std::string handle_class(const std::string& type_in) const
    {
        std::string t = type_in;
        auto trim = [&]()
        {
            while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '&'))
                t.pop_back();
            while (!t.empty() && (t[0] == ' ' || t[0] == '\t'))
                t.erase(0, 1);
        };
        trim();
        if (t.compare(0, 6, "const ") == 0)
            t.erase(0, 6);
        trim();
        if (t.empty())
            return {};
        if (t[0] == '$')
            t.erase(0, 1);
        else if (const size_t sp = t.find("shared_ptr<"); sp != std::string::npos && t.back() == '>')
        {
            t = t.substr(sp + 11, t.size() - sp - 12);
            trim();
        }
        else if (class_named(t) || !cx.types || !cx.types->is_handle(t))
            return {};
        for (char ch : t)
            if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == ':' || ch == '.'))
                return {};
        return t;
    }

    // True when "this" or a "C*" typed name or member gives the expression (a raw pointer).
    bool raw_pointer_source(const Expr& e) const
    {
        if (std::holds_alternative<ThisExpr>(e.v))
            return cx.allow_this && cx.cls;
        if (auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && raw_pointer_source(*p->inner);
        std::string t;
        if (auto* u = std::get_if<UnaryExpr>(&e.v); u && !u->postfix && u->operand)
        {
            if (u->op.size() > 2 && u->op.front() == '(' && u->op.back() == ')')
            { // a cast "(T*)x" to a raw pointer type gives a raw pointer
                std::string c = u->op.substr(1, u->op.size() - 2);
                while (!c.empty() && c.back() == ' ')
                    c.pop_back();
                return c.size() > 1 && c.back() == '*' && c[0] != '$';
            }
            if (u->op == "*")
            { // "*pp" of a "T**" gives a raw pointer
                t = type_of(*u->operand);
                while (!t.empty() && t.back() == ' ')
                    t.pop_back();
                return t.size() > 2 && t.compare(t.size() - 2, 2, "**") == 0 && t[0] != '$';
            }
        }
        t = type_of(e);
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t'))
            t.pop_back();
        return t.size() > 1 && t.back() == '*' && t[0] != '$';
    }

    // The class C of "$C" can give a shared pointer from "this" through a weak source: a script
    // class (its shell has hot::weak_ref_traits), or a native class with std::enable_shared_from_this.
    bool has_weak_source(const std::string& cls) const
    {
        const ClassDef* d = class_named(cls);
        if (d)
            return !d->is_value;
        return cx.types && cx.types->has_shared_from_this(cls);
    }

    // A native class C whose handle takes a raw pointer (TypeModel::handle_takes_raw): "$C x = p" is not an
    // error (design 04, decision 4). The raw constructor can be explicit, so the value goes through hot::handle_from_raw.
    bool native_takes_raw(const std::string& cls) const
    {
        return !class_named(cls) && cx.types->handle_takes_raw(cls);
    }

    // "$C x = p" with a raw pointer "p" is an error, unless C has a weak source.
    void check_raw_to_handle(const ExprP& e, const std::string& type)
    {
        if (!e || type.empty() || !cx.types)
            return;
        const std::string cls = handle_class(type);
        // An intrusive count lives in the object: "T*" converts to "T" and takes a count (design 04).
        if (cls.empty() || !raw_pointer_source(*e) || has_weak_source(cls) || native_takes_raw(cls)
            || !cx.types->lookup(cls).intrusive_add.empty())
            return;
        error(pos_of(*e), kRawToSharedError);
    }

    // "$C x = node.GetComponent<C>()" and "$C x = p as $C" of a script class or a native class C: the source is a raw
    // pointer of C (a native call, or "as" on a raw pointer or on a non-std handle). The raw pointer
    // cannot initialize the handle in C++, so "hot::handle_from_raw<H>(...)" makes the handle at run time.
    // A source of an unknown type is wrapped too: the helper passes a value that converts to H through.
    void wrap_native_to_script_handle(ExprP& e, const std::string& type)
    {
        if (!e || type.empty() || !cx.types || type.compare(0, 1, "$") != 0)
            return;
        if (std::holds_alternative<ThisExpr>(e->v) || std::holds_alternative<NullExpr>(e->v))
            return;
        const std::string cls = handle_class(type);
        if (cls.empty())
            return;
        const ClassDef* d = class_named(cls);
        if (d && d->is_value)
            return;
        // "$C x = obj.F<D>()" (gap G09): a native template gives "D*". D must be C or a script child of C.
        if (const auto* call = d ? std::get_if<CallExpr>(&e->v) : nullptr)
            if (const auto* cn = call->callee ? std::get_if<NameExpr>(&call->callee->v) : nullptr;
                cn && cn->template_args.size() > 2 && cn->template_args.find(',') == std::string::npos)
            {
                std::string arg = cn->template_args.substr(1, cn->template_args.size() - 2);
                if (!arg.empty() && arg[0] == '$')
                    arg.erase(0, 1);
                const ClassDef* src = class_named(arg);
                bool related = false;
                for (const ClassDef* c = src; c && !related; c = c->base.empty() ? nullptr : class_named(c->base))
                    related = c == d || c->name == d->name;
                if (src && !src->is_value && !related)
                    error(pos_of(*e),
                        "'" + cn->parts.back() + "<" + arg + ">' gives a '" + arg + "', and '" + arg
                            + "' is not '" + d->name + "' or a script child of it: the value cannot become '"
                            + d->name + "'");
            }
        const auto* tt = std::get_if<TypeTestExpr>(&e->v);
        const bool as_cast = tt && tt->is_as;
        const std::string src = type_of(*e);
        if (!as_cast && !src.empty() && !raw_pointer_source(*e))
            return; // a known type: a handle, or a value that the C++ compiler checks
        if (!as_cast && (std::holds_alternative<UnaryExpr>(e->v) || std::holds_alternative<NewExpr>(e->v)))
            return;
        const std::string h = cx.types->cpp_storage(handle_form(type), TypeModel::StorageUse::Local);
        if (h == type)
            return;
        const uint32_t pos = pos_of(*e);
        std::vector<ExprP> a;
        a.push_back(std::move(e));
        e = call_of("hot::handle_from_raw<" + h + ">", std::move(a), pos);
    }

    // "$Derived x = b" with a "$Base" value "b" needs a cast. "$Base x = d" needs nothing.
    void check_downcast(const ExprP& e, const std::string& type)
    {
        if (!e || type.empty() || !cx.types)
            return;
        const std::string target = handle_class(type);
        if (target.empty() || std::holds_alternative<NullExpr>(e->v) || raw_pointer_source(*e))
            return;
        const std::string source = handle_class(type_of(*e));
        if (source.empty() || source == target || !cx.types->derives_from(target, source))
            return;
        error(pos_of(*e),
            "cannot convert the base handle '" + source + "' to the derived handle '" + target
                + "' without a cast; write (" + target + ")x");
    }

    // "h.reset(p)" on a "$C" or a "std::shared_ptr<C>" with a raw pointer "p" is an error.
    void check_reset(const CallExpr& c)
    {
        if (c.args.size() != 1 || !c.args[0] || !c.callee || !cx.types)
            return;
        std::string obj_type;
        bool weak = false;
        if (auto* m = std::get_if<MemberExpr>(&c.callee->v); m && m->name == "reset" && m->obj)
        {
            if (!std::holds_alternative<BaseExpr>(m->obj->v))
            {
                obj_type = type_of(*m->obj);
                weak = is_weak_handle(*m->obj);
            }
        }
        else if (auto* nm = std::get_if<NameExpr>(&c.callee->v);
                 nm && nm->parts.size() >= 2 && nm->parts.back() == "reset" && nm->template_args.empty())
        {
            const Expr head = NameExprView(*nm, nm->parts.size() - 1);
            obj_type = type_of(head);
            weak = is_weak_handle(head);
        }
        if (weak || handle_class(obj_type).empty() || !raw_pointer_source(*c.args[0]))
            return;
        error(pos_of(*c.args[0]), kRawToSharedError);
    }

    // Where a handle type is expected, a bare "this" becomes a handle (design 7.10.1).
    // HOT-125: "i += f" with an integer local "i" and a floating value "f" is "i = (int)(i + f)". Another
    // target (a field, an element) only gets the warning, because the target would be read twice.
    void narrow_compound(BinaryExpr& b)
    {
        const std::string lt = type_of(*b.lhs), to = number_target(lt), from = number_target(type_of(*b.rhs));
        if (to.empty() || from.empty() || to == "float" || to == "double" || (from != "float" && from != "double"))
            return;
        if (cx.map)
            diag.warn(b.pos != 0 ? b.pos : pos_of(*b.lhs), *cx.map,
                "implicit conversion from '" + type_of(*b.rhs) + "' to '" + lt + "' in '" + b.op + "': write '" + b.op.substr(0, 1) + "' with the cast '(" + lt + ")'");
        const auto* n = std::get_if<NameExpr>(&b.lhs->v);
        if (!n || n->parts.size() != 1 || !n->template_args.empty() || !cx.locals.count(n->parts[0]))
            return;
        NameExpr again;
        again.parts = n->parts;
        again.pos = n->pos;
        BinaryExpr sum;
        sum.op = b.op.substr(0, 1);
        sum.pos = b.pos;
        sum.lhs = make_expr(std::move(again));
        sum.rhs = std::move(b.rhs);
        CallExpr c;
        c.pos = b.pos;
        c.callee = raw("hot::float_to_int<" + to + ">", b.pos);
        c.args.push_back(make_expr(std::move(sum)));
        b.op = "=";
        b.rhs = make_expr(std::move(c));
    }

    // The floating type of "a + b", "a * 2.0f" and the like: "double" when a side is a double, "float" when
    // a side is a float. A literal has no type here. Empty: not known or not floating.
    std::string float_arith_type(const Expr& e) const
    {
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner ? float_arith_type(*p->inner) : std::string();
        const auto* b = std::get_if<BinaryExpr>(&e.v);
        if (!b || !b->lhs || !b->rhs || b->op.size() != 1 || !std::strchr("+-*/", b->op[0]))
            return std::string();
        const auto side = [&](const Expr& x)
        {
            std::string t = number_target(type_of(x));
            return t.empty() ? number_target(float_arith_type(x)) : t;
        };
        const std::string l = side(*b->lhs), r = side(*b->rhs);
        if (l == "double" || r == "double")
            return "double";
        return l == "float" || r == "float" ? "float" : std::string();
    }

    // HOT-125: an implicit narrowing conversion. A floating value for an integer target gets the
    // result of the cast ("hot::float_to_int"); each narrowing gives a warning that names the cast.
    // A literal is not here: the check of the literals (lit_target) owns it.
    // "wrap" false: only the warning (the caller rewrites the value).
    bool narrow_implicit(ExprP& e, const std::string& type, bool wrap = true)
    {
        if (!e || type.empty() || constant_tree(*e))
            return false;
        std::string from_text = type_of(*e);
        if (from_text.empty())
            from_text = float_arith_type(*e);
        const std::string to = number_target(type), from = number_target(from_text);
        if (to.empty() || from.empty() || to == from)
            return false;
        const auto is_float = [](const std::string& t) { return t == "float" || t == "double"; };
        const auto bits = [](const std::string& t)
        { return t == "int8_t" || t == "uint8_t" ? 8 : t == "int16_t" || t == "uint16_t" ? 16 : t == "int32_t" || t == "uint32_t" ? 32 : 64; };
        const bool float_to_integer = is_float(from) && !is_float(to);
        const bool narrower = is_float(from) ? from == "double" && to == "float"
                                             : !is_float(to) && bits(from) > bits(to);
        if (!float_to_integer && !narrower)
            return false;
        const uint32_t pos = pos_of(*e);
        if (cx.map)
            diag.warn(pos, *cx.map,
                "implicit conversion from '" + from_text + "' to '" + type + "': write the cast '(" + type + ")'");
        if (float_to_integer && wrap)
        {
            CallExpr c;
            c.pos = pos;
            c.callee = raw("hot::float_to_int<" + to + ">", pos);
            c.args.push_back(std::move(e));
            e = make_expr(std::move(c));
        }
        return float_to_integer;
    }

    // A plain counted "C" to a "T*" or "readonly T*" is implicit: "hot::as_ptr(x)" gives the pointer, or
    // nullptr for a null handle. Only a std::shared_ptr handle needs it: an intrusive handle converts in C++.
    // A local and a script call argument use it. A field does not: a CheckedPtr takes the handle.
    // "t" is the declared tree: a "T*" with one star.
    void handle_to_pointer(ExprP& e, const TypeRef& t)
    {
        const bool single = t.kind == TypeRef::Kind::Name && t.mode == ParamMode::Plain && t.marks.size() == 1
            && t.marks[0].kind == TypeRef::Mark::Kind::Pointer;
        if (!e || !cx.types || std::holds_alternative<NullExpr>(e->v) || !single)
            return;
        const std::string cls = handle_class(type_of(*e));
        if (cls.empty() || cx.types->weak_storage("$" + cls).empty())
            return;
        const uint32_t pos = pos_of(*e);
        e = call_of("hot::as_ptr", args_of(std::move(e)), pos);
    }

    // The target "I?" is the optional of an interface handle. A source of a script class gives the handle of
    // the object, or the empty optional for a null handle. "this" is never null.
    bool class_to_nullable_iface(ExprP& e, const std::string& type)
    {
        const std::string iface = iface_target(type.substr(0, type.size() - 1));
        if (iface.empty() || !cx.types)
            return false;
        if (std::holds_alternative<ThisExpr>(e->v))
        {
            to_iface_conv(e, iface);
            return true;
        }
        std::string from = object_type(type_of(*e));
        const bool optional = is_handle_optional(from);
        if (optional)
            from.pop_back();
        const ClassDef* d = class_named(from);
        if (!d || d->is_value)
            return false;
        const uint32_t pos = pos_of(*e);
        if (!class_lists_iface(*d, iface))
        {
            error(pos, "the class '" + d->name + "' does not implement the interface '" + iface + "'");
            return true;
        }
        const std::string lambda = "[](auto&& __o) { return "
            + cx.types->cpp_storage(type, TypeModel::StorageUse::Local) + "(hot::to_iface<" + iface + "__iface>("
            + (optional ? "*__o" : "__o") + ")); }";
        const std::string fn = cx.types->optional_custom()
            ? "hot::safe_access<" + cx.types->optional_ns() + "::optional>"
            : "hot::safe_access";
        e = call_of(fn, args_of(std::move(e), raw(lambda, pos)), pos);
        return true;
    }

    // "unwrap" false: the type is not a declared target ("var"), so a "T?" stays a "T?".
    void coerce(ExprP& e, const std::string& type, bool unwrap = true)
    {
        if (unwrap)
            implicit_unwrap(e, type);
        if (e)
            lit_target(*e, type);
        narrow_implicit(e, type);
        if (e && is_optional(type) && std::holds_alternative<NullExpr>(e->v))
        { // "null" for a "T?" is the empty optional
            e = raw(head(StdTypes::Nullopt), pos_of(*e));
            return;
        }
        if (e && std::holds_alternative<NullExpr>(e->v) && type.compare(0, 1, "$") != 0)
            if (const ClassDef* sd = class_named(type); sd && sd->is_value)
            { // a struct is a value: it is never null
                error(pos_of(*e), kNullValueError);
                return;
            }
        if (e && !type.empty() && type.back() == '?' && class_to_nullable_iface(e, type))
            return;
        if (e && !type.empty())
            if (const std::string iface = iface_target(type); !iface.empty())
            {
                to_iface_conv(e, iface);
                return;
            }
        check_raw_to_handle(e, type);
        check_downcast(e, type);
        wrap_native_to_script_handle(e, type);
        if (!e || type.empty() || !cx.types || !cx.allow_this)
            return;
        if (!std::holds_alternative<ThisExpr>(e->v))
            return;
        const std::string h = cx.types->cpp_storage(handle_form(type), TypeModel::StorageUse::Local);
        if (h == type)
            return; // not a handle type: "this" stays the pointer
        const uint32_t pos = std::get<ThisExpr>(e->v).pos;
        std::vector<ExprP> a;
        a.push_back(raw("__self", 0));
        if (cx.handle_this)
            *cx.handle_this = true;
        e = call_of("hot::handle_from_this<" + h + ">", std::move(a), pos);
    }

    // The arguments of a call of the script function "fn" (null: no information).
    void coerce_args(CallExpr& c, const Method* fn, size_t first)
    {
        if (fn)
            coerce_args(c, fn->params, first);
    }

    void coerce_args(CallExpr& c, const std::vector<Param>& params, size_t first)
    {
        check_ref_args_of_loop_vars(c, params, first);
        for (size_t i = first; i < c.args.size() && i - first < params.size(); ++i)
        {
            const Param& p = params[i - first];
            const std::string& t = p.script_type.empty() ? p.type : p.script_type;
            if (p.value && is_value_object(t) && c.args[i])
            { // "in Value<C>" of a value object takes the object: a value object or a handle
                const std::string s = cx.types->value_object_shell(object_type(t));
                const uint32_t pos = pos_of(*c.args[i]);
                std::vector<ExprP> a;
                a.push_back(std::move(c.args[i]));
                a.push_back(raw(cpp_string(object_type(t)), pos));
                c.args[i] = call_of("*hot::shell_of<" + s + ">", std::move(a), pos);
                continue;
            }
            if (p.value)
            { // "C" (a bare script class): the argument is copied into the parameter
                value_wrap(c.args[i], t);
                continue;
            }
            if (!p.weak)
            {
                null_to_handle_value(c.args[i], t);
                value_not_to_handle(c.args[i], t);
            }
            if (p.weak)
            { // "null" for a "[weak] T" parameter: the empty weak_ptr (a weak_ptr has no nullptr form)
                reject_weak_new(c.args[i]);
                if (c.args[i] && std::holds_alternative<NullExpr>(c.args[i]->v))
                {
                    const std::string w = weak_param_type(p);
                    if (!w.empty())
                        c.args[i] = raw(w + "()", pos_of(*c.args[i]));
                }
                else if (!p.script_type.empty())
                {
                    coerce(c.args[i], p.script_type); // "this" becomes the strong handle of the script type
                }
                continue;
            }
            if (!is_ref_type(t))
            {
                coerce(c.args[i], t);
                handle_to_pointer(c.args[i], p.type_tree);
            }
            else if (c.args[i] && std::holds_alternative<ThisExpr>(c.args[i]->v) && class_named(object_type(t)))
            {
                // "T&" of a script class is a reference to a handle. "this" is not a variable.
                error(std::get<ThisExpr>(c.args[i]->v).pos,
                    "'this' cannot bind to the reference parameter '" + p.name + "' of the script class '"
                        + object_type(t) + "'. Copy it to a local first: '" + object_type(t) + " me = this;'");
            }
        }
    }

    // The native base of the root of the script family of the current class. It is empty for a
    // class without a native base.
    std::string root_native_base() const
    {
        if (!cx.native_base.empty() || !cx.cls)
            return cx.native_base;
        const ClassDef* r = cx.cls;
        while (const ClassDef* p = class_named(r->base))
        {
            if (p == r)
                break;
            r = p;
        }
        return r->base;
    }

    // The class whose properties "obj.P" can name, from the type "t" of obj. A script class
    // gives itself. A known native type gives nullptr (S20b): "obj.P" is the native member.
    // The native base of the family is the exception: the object can be a script object of the
    // class, so the old name rule checks it at run time. An unknown type keeps the old rule too.
    const ClassDef* prop_class(const std::string& t) const
    {
        std::string base = t;
        while (!base.empty() && (base.back() == '*' || base.back() == '&' || base.back() == ' ' || base.back() == '?'))
            base.pop_back();
        if (base.rfind("const ", 0) == 0)
            base = base.substr(6);
        if (const ClassDef* td = class_named(base))
            return td;
        if (!t.empty() && base != root_native_base())
            return nullptr;
        return cx.cls;
    }

    // The property that "this.P", a bare "P" or "obj.P" names. A local hides a bare "P".
    // "obj.P" uses the type of obj (see prop_class). An unknown type keeps the name rule: P
    // must be a property of the current class.
    std::optional<PropRef> prop_ref(Expr& e) const
    {
        const std::string* n = nullptr;
        ExprP* obj = nullptr;
        const ClassDef* d = cx.cls;
        if (const MemberExpr* m = this_member(e))
        {
            n = &m->name;
        }
        else if (auto* m2 = std::get_if<MemberExpr>(&e.v))
        {
            if (std::holds_alternative<BaseExpr>(m2->obj->v))
                return std::nullopt;
            n = &m2->name;
            obj = &m2->obj;
            if (!(d = prop_class(type_of(*m2->obj))))
                return std::nullopt;
        }
        else if ((n = simple_name(e)) && cx.locals.count(*n))
        {
            n = nullptr;
        }
        const ClassDef* owner = nullptr;
        if (!n || !d || !find_prop(*d, *n, &owner))
            return std::nullopt;
        return PropRef{*n, obj, owner, obj ? d : nullptr};
    }

    // The checks of an accessor use. Gives the name of the accessor fn: "Cls__get_P".
    std::string accessor(
        const ClassDef& d, const std::string& prop, bool is_get, uint32_t pos, const ClassDef* via = nullptr)
    {
        const char* word = is_get ? "get" : "set";
        const Property* p = find_prop(d, prop);
        if (cx.in_static && !via)
            needs_object_error(prop, pos); // the property of another object ("obj.P") is allowed
        else if (!cx.allow_this && !cx.in_static)
            error(pos, "property '" + prop + "' is not allowed in a field initializer");
        else if (p && !(is_get ? p->has_get : p->has_set))
            error(pos, "property '" + prop + "' has no '" + word + "' accessor");
        else if (p)
        {
            // An accessor with its own access word has its own message.
            const Access a = is_get ? p->get_access : p->set_access;
            check_access(a, d,
                a == p->access ? "'" + prop + "'" : std::string("the '") + word + "' accessor of '" + prop + "'", pos,
                via);
        }
        return d.name + "__" + word + "_" + prop;
    }

    // The first argument of an accessor: "self", or "hot::shell_of<Cls_Shell>(obj, "Cls")"
    // for another object. The helper checks the class of the object at run time.
    ExprP receiver(PropRef& r, uint32_t pos)
    {
        if (!r.obj)
            return raw("__self", 0);
        // "n.P" on a null "N?" throws (design 07). "N??" has two levels, so unwrap each one.
        for (const Expr* before = nullptr; before != r.obj->get();)
        {
            before = r.obj->get();
            implicit_unwrap(*r.obj);
        }
        expr(*r.obj);
        CallExpr c;
        c.pos = pos;
        if (r.cls->is_value)
        { // a box object: the address of the struct
            c.callee = raw("hot::value_ptr", pos);
            c.args.push_back(std::move(*r.obj));
            return make_expr(std::move(c));
        }
        c.callee = raw("hot::shell_of<" + r.cls->name + "_Shell>", pos);
        c.args.push_back(std::move(*r.obj));
        c.args.push_back(raw("\"" + r.cls->name + "\"", 0));
        return make_expr(std::move(c));
    }

    bool has_prop(const std::string& type, const std::string& name) const
    {
        std::string t = object_type(type);
        while (!t.empty() && (t.back() == '?' || t.back() == ' '))
            t.pop_back();
        const ClassDef* d = class_named(t);
        return d && find_prop(*d, name);
    }

    // True when the member is a property of a script class: a read calls the getter.
    bool getter(const MemberExpr& m) const
    {
        if (m.obj && std::holds_alternative<ThisExpr>(m.obj->v))
            return cx.cls && find_prop(*cx.cls, m.name);
        return m.obj && has_prop(type_of(*m.obj), m.name);
    }

    // Moves each "await" in "e" to "out" and leaves the name "__awN": a lambda cannot hold an "await".
    // An argument always runs, so a conditional "await" is an error.
    void take_awaits(ExprP& e, std::vector<ExprP>& out, bool conditional = false)
    {
        if (!e)
            return;
        Expr& x = *e;
        if (auto* u = std::get_if<UnaryExpr>(&x.v))
        {
            if (u->op != "await" || u->postfix)
                return take_awaits(u->operand, out, conditional);
            const uint32_t pos = u->pos;
            if (conditional)
                return error(pos, "a conditional 'await' cannot be in this assignment target: put the 'await' in a local first");
            out.push_back(std::move(e));
            e = raw("__aw" + std::to_string(out.size() - 1), pos);
        }
        else if (auto* m = std::get_if<MemberExpr>(&x.v))
            take_awaits(m->obj, out, conditional);
        else if (auto* ix = std::get_if<IndexExpr>(&x.v))
        {
            take_awaits(ix->obj, out, conditional);
            take_awaits(ix->index, out, conditional);
        }
        else if (auto* c = std::get_if<CallExpr>(&x.v))
        {
            take_awaits(c->callee, out, conditional);
            for (ExprP& a : c->args)
                take_awaits(a, out, conditional);
        }
        else if (auto* p = std::get_if<ParenExpr>(&x.v))
            take_awaits(p->inner, out, conditional);
        else if (auto* b = std::get_if<BinaryExpr>(&x.v))
        {
            take_awaits(b->lhs, out, conditional);
            take_awaits(b->rhs, out, conditional || b->op == "&&" || b->op == "||");
        }
        else if (auto* t = std::get_if<TernaryExpr>(&x.v))
        {
            take_awaits(t->cond, out, conditional);
            take_awaits(t->a, out, true);
            take_awaits(t->b, out, true);
        }
    }

    // True when "x" has no side effect: names, literals, members, indexes and operators on them.
    bool pure_value(const Expr& x) const
    {
        const auto pure = [this](const ExprP& p) { return !p || pure_value(*p); };
        if (const auto* n = std::get_if<NameExpr>(&x.v)) // a property is a call of its getter
        {
            if (!n->parts.empty() && !cx.locals.count(n->parts[0]) && cx.cls && find_prop(*cx.cls, n->parts[0]))
                return false;
            for (size_t i = 1; i < n->parts.size(); ++i)
                if (has_prop(type_of(NameExprView(*n, i)), n->parts[i]))
                    return false;
            return true;
        }
        if (const auto* m = std::get_if<MemberExpr>(&x.v))
            return !getter(*m) && pure(m->obj);
        if (const auto* ix = std::get_if<IndexExpr>(&x.v))
            return pure(ix->obj) && pure(ix->index);
        if (const auto* p = std::get_if<ParenExpr>(&x.v))
            return pure(p->inner);
        if (const auto* u = std::get_if<UnaryExpr>(&x.v))
            return u->op != "++" && u->op != "--" && u->op != "await" && pure(u->operand);
        if (const auto* b = std::get_if<BinaryExpr>(&x.v))
            return !is_assign_op(b->op) && pure(b->lhs) && pure(b->rhs);
        if (const auto* t = std::get_if<TernaryExpr>(&x.v))
            return pure(t->cond) && pure(t->a) && pure(t->b);
        // A lowered name or constant is a RawExpr. A lowered call is a CallExpr, which is not pure.
        return std::holds_alternative<RawExpr>(x.v) || std::holds_alternative<ThisExpr>(x.v) || std::holds_alternative<NullExpr>(x.v)
            || std::holds_alternative<NumberExpr>(x.v) || std::holds_alternative<StringExpr>(x.v)
            || std::holds_alternative<CharExpr>(x.v);
    }

    // True for a name or a member chain of a name: such a target is not in a container element.
    static bool plain_place(const Expr& x)
    {
        if (const auto* m = std::get_if<MemberExpr>(&x.v))
            return m->obj && plain_place(*m->obj);
        return std::holds_alternative<NameExpr>(x.v) || std::holds_alternative<ThisExpr>(x.v);
    }

    // A call "fn(lhs, rhs)" of an arithmetic helper. A compound form passes the target by reference, and
    // C++ does not order the arguments. So a right side with an effect runs first: it can move the
    // element that the target names. "[&](auto __rhs) { return fn(lhs, std::move(__rhs)); }(rhs)".
    ExprP target_call(std::string fn, ExprP lhs, ExprP rhs, bool assign, uint32_t pos)
    {
        if (!assign || plain_place(*lhs) || pure_value(*rhs))
            return call_of(std::move(fn), args_of(std::move(lhs), std::move(rhs)), pos);
        std::vector<ExprP> awaits;
        take_awaits(lhs, awaits);
        std::string params = "auto __rhs";
        for (size_t i = 0; i < awaits.size(); ++i)
            params += ", auto&& __aw" + std::to_string(i);
        ExprP inner = call_of(std::move(fn), args_of(std::move(lhs), raw("std::move(__rhs)", pos)), pos);
        std::vector<ExprP> args;
        args.push_back(std::move(rhs));
        for (ExprP& a : awaits)
            args.push_back(std::move(a));
        return apply(lambda_of("", params, std::move(inner)), std::move(args), pos);
    }

    // True for an argument that can grow a container. A lambda only makes a function value.
    bool effect_arg(const ExprP& a) const
    {
        return a && !std::holds_alternative<LambdaExpr>(a->v) && !pure_value(*a);
    }

    // The member of "c.at(i)", "c.front()" or "c.back()" of a container, which names an element.
    MemberExpr* element_access(Expr& x)
    {
        auto* c = std::get_if<CallExpr>(&x.v);
        if (!c || !c->callee)
            return nullptr;
        member_chain(c->callee);
        auto* m = std::get_if<MemberExpr>(&c->callee->v);
        if (!m || !m->obj || (m->name != "at" && m->name != "front" && m->name != "back"))
            return nullptr;
        return class_named(object_type(type_of(*m->obj))) ? nullptr : m;
    }

    // True when the object "e" is in a container element.
    bool in_element(ExprP& e)
    {
        for (ExprP* cur = &e; *cur;)
        {
            member_chain(*cur);
            if (std::holds_alternative<IndexExpr>((*cur)->v) || element_access(**cur))
                return true;
            if (auto* m = std::get_if<MemberExpr>(&(*cur)->v))
                cur = &m->obj;
            else if (auto* p = std::get_if<ParenExpr>(&(*cur)->v))
                cur = &p->inner;
            else
                break;
        }
        return false;
    }

    // The script method or free function that "c" calls. Null when the translator does not know it.
    const Method* callee_method(CallExpr& c)
    {
        if (!c.callee)
            return nullptr;
        member_chain(c.callee);
        const ClassDef* d = nullptr;
        const Method* fn = nullptr;
        if (const std::string* n = simple_name(*c.callee))
        {
            if (cx.fns.count(*n) && !cx.locals.count(*n))
                fn = find_fn(*cx.cls, *n, &d);
            else
                fn = bare_function(*n, &d);
        }
        else if (const auto* sn = std::get_if<NameExpr>(&c.callee->v); sn && (fn = scope_static(*sn, &d)))
            return overload_in(d->statics, fn, c.args.size()); // "C.F" stays a name
        else if (const MemberExpr* m = this_member(*c.callee))
            fn = cx.cls ? find_fn(*cx.cls, m->name, &d) : nullptr;
        else if (auto* mm = std::get_if<MemberExpr>(&c.callee->v); mm && mm->obj)
        {
            if (const ClassDef* od = class_named(object_type(object_text(*mm->obj)))) // also "T?" without "?."
                fn = find_fn(*od, mm->name, &d);
        }
        if (!fn)
            return nullptr;
        return overload_in(!d ? *cx.free_fns : fn->is_static ? d->statics : d->methods, fn, c.args.size());
    }

    // The arguments that bind to a reference parameter and that a different argument with an effect
    // can move: 1 for a container element, 2 for a reference that a method of an element returns.
    std::vector<char> element_refs(CallExpr& c)
    {
        std::vector<char> out(c.args.size());
        const auto effects = std::count_if(c.args.begin(), c.args.end(), [&](const ExprP& a) { return effect_arg(a); });
        if (!effects)
            return out;
        const Method* fn = callee_method(c);
        if (!fn)
            return out;
        for (size_t i = 0; i < c.args.size() && i < fn->params.size(); ++i)
        {
            const Param& p = fn->params[i];
            const std::string& t = p.script_type.empty() ? p.type : p.script_type;
            if (t.empty() || t.back() != '&' || !c.args[i] || effects <= (effect_arg(c.args[i]) ? 1 : 0))
                continue;
            out[i] = element_ref(c.args[i]) ? 2 : in_element(c.args[i]) ? 1 : 0;
        }
        return out;
    }

    // True for a call with an effect in an argument, and with an object or a reference argument in
    // a container element. C++ binds these before it runs the arguments, so an effect can move them.
    bool element_call(Expr& x)
    {
        auto* c = std::get_if<CallExpr>(&x.v);
        if (!c || !c->callee || std::none_of(c->args.begin(), c->args.end(), [&](const ExprP& a) { return effect_arg(a); }))
            return false;
        member_chain(c->callee);
        auto* m = std::get_if<MemberExpr>(&c->callee->v);
        if (in_element(m ? m->obj : c->callee) || (m && element_ref(m->obj)))
            return true;
        const std::vector<char> refs = element_refs(*c);
        return std::any_of(refs.begin(), refs.end(), [](char r) { return r != 0; });
    }

    // True when "e" is in the reference that a script method of a container element returns. A local
    // cannot replace it in the lowering without a change of the call order.
    bool element_ref(ExprP& e)
    {
        ExprP* cur = &e;
        while (*cur)
        {
            member_chain(*cur);
            if (auto* mm = std::get_if<MemberExpr>(&(*cur)->v))
                cur = &mm->obj;
            else if (auto* p = std::get_if<ParenExpr>(&(*cur)->v))
                cur = &p->inner;
            else if (auto* ix = std::get_if<IndexExpr>(&(*cur)->v))
                cur = &ix->obj;
            else if (MemberExpr* am = element_access(**cur))
                cur = &am->obj;
            else
                break;
        }
        auto* c = *cur ? std::get_if<CallExpr>(&(*cur)->v) : nullptr;
        const Method* fn = c ? callee_method(*c) : nullptr;
        if (!fn || (fn->ret.compare(0, 4, "ref ") != 0 && !ast::is_ref_type(fn->ret)))
            return false;
        auto* from = std::get_if<MemberExpr>(&c->callee->v);
        if (!from)
            return false;
        // The object of a handle does not move, so a reference into it stays.
        for (ExprP* obj = &from->obj; *obj;)
        {
            member_chain(*obj);
            if (handle_object(**obj))
                return false;
            if (std::holds_alternative<IndexExpr>((*obj)->v) || element_access(**obj))
                return true;
            if (auto* mm = std::get_if<MemberExpr>(&(*obj)->v))
                obj = &mm->obj;
            else if (auto* p = std::get_if<ParenExpr>(&(*obj)->v))
                obj = &p->inner;
            else
                break;
        }
        return element_ref(from->obj);
    }

    // The type of "x". "type_of" does not know an element.
    std::string object_text(Expr& x)
    {
        std::optional<ast::TypeRef> tree = tree_of(x);
        if (MemberExpr* am = element_access(x); am && !tree) // the element of "c" in "c.back()"
            if (const std::optional<ast::TypeRef> c = tree_of(*am->obj))
                tree = elem_tree(*c);
        while (tree && optional_inner(*tree)) // a nullable handle is a handle too
            tree = optional_inner(*tree);
        std::string t = tree ? render(*tree) : type_of(x);
        while (!t.empty() && t.back() == '?') // a local can have a type text and no tree
            t.pop_back();
        return t;
    }

    // True when "x" is a handle: its object does not move with the place that holds it.
    bool handle_object(Expr& x)
    {
        const std::optional<ast::TypeRef> tree = tree_of(x);
        const std::string t = object_text(x);
        const ClassDef* d = class_named(t);
        const bool pointer = tree && !tree->marks.empty() && tree->marks.back().kind == ast::TypeRef::Mark::Kind::Pointer;
        return !is_value_object(t)
            && (pointer || (tree && tree->handle) || counted_text(t) || (d && !d->is_value) || strong_handle_text(t));
    }

    // A value that the object of an element reads before it is named: an index that is not a literal,
    // because a later effect can change it, a root with an effect, so that it runs one time, and for
    // a call the handle in an element, which selects the object before the arguments.
    struct Once
    {
        std::string name;
        ExprP value; // not lowered
        std::string type;
        bool ref; // a root is bound in place
    };

    // Moves these values out of the object "recv" of an element and leaves their names.
    std::vector<Once> element_parts(ExprP& recv, bool call, uint32_t pos)
    {
        std::vector<std::pair<ExprP*, bool>> once; // the node, and true when it is bound in place
        const auto index = [&](ExprP& i) {
            if (!std::holds_alternative<NumberExpr>(i->v) && !std::holds_alternative<StringExpr>(i->v)
                && !std::holds_alternative<CharExpr>(i->v))
                once.push_back({&i, false});
        };
        for (ExprP* cur = &recv;;)
        {
            member_chain(*cur);
            // The object of a handle does not move, so a copy of the handle is enough.
            if (call && (std::holds_alternative<IndexExpr>((*cur)->v) || element_access(**cur)) && handle_object(**cur))
            {
                once.push_back({cur, false});
                break;
            }
            if (auto* mm = std::get_if<MemberExpr>(&(*cur)->v); mm && !getter(*mm))
                cur = &mm->obj;
            else if (auto* ix = std::get_if<IndexExpr>(&(*cur)->v))
            {
                index(ix->index);
                cur = &ix->obj;
            }
            else if (auto* p = std::get_if<ParenExpr>(&(*cur)->v))
                cur = &p->inner;
            else if (MemberExpr* am = element_access(**cur))
            {
                for (ExprP& a : std::get<CallExpr>((*cur)->v).args)
                    index(a);
                cur = &am->obj;
            }
            else
            {
                if (!pure_value(**cur))
                    once.push_back({cur, true});
                break;
            }
        }
        std::vector<Once> out;
        for (auto it = once.rbegin(); it != once.rend(); ++it)
        {
            NameExpr tmp;
            tmp.parts.push_back("__safe" + std::to_string(safe_count++));
            tmp.pos = tmp.last_pos = pos;
            out.push_back({tmp.parts[0], nullptr, type_of(**it->first), it->second});
            out.back().value = std::move(*it->first);
            *it->first = copy_name(tmp);
        }
        return out;
    }

    // "[&, captures](params) mutable -> decltype(auto) { return body; }", not called.
    ExprP lambda_of(const std::string& captures, const std::string& params, ExprP body)
    {
        // A lambda at namespace scope cannot have a capture default.
        std::string capture = cx.in_default || cx.in_module_init ? "" : "&" + binding_captures(bindings, print(*body), true);
        capture += capture.empty() && !captures.empty() ? captures.substr(2) : captures;
        const std::string open = "[" + capture + "](" + params + ") mutable -> decltype(auto) { return ";
        ExprP head = make_expr(UnaryExpr{open, std::move(body), false, 0});
        return make_expr(UnaryExpr{"; }", std::move(head), true, 0});
    }

    ExprP apply(ExprP fn, std::vector<ExprP> args, uint32_t pos)
    {
        CallExpr c;
        c.pos = pos;
        c.callee = std::move(fn);
        c.args = std::move(args);
        return make_expr(std::move(c));
    }

    // Lowers a call of element_call. The arguments with an effect are the parameters of a lambda, so
    // the body binds the object after them. An effect of the object runs first, in an outer lambda.
    // An element argument of a reference parameter stays in the body, so it also binds after them.
    // shortcut: the parameters of a native function and of a constructor are not known, so a
    // reference there still binds before the effects. Read the stubs when a script needs this.
    void lower_element_call(ExprP& e, bool discard)
    {
        CallExpr& c = std::get<CallExpr>(e->v);
        const uint32_t pos = c.pos;
        auto* m = std::get_if<MemberExpr>(&c.callee->v);
        const char* const moved = "returns a reference into a container element, and an argument can move the element; "
                                  "put that argument in a local first";
        if (m && element_ref(m->obj))
            return error(pos, "the object of '" + m->name + "' comes from a method that " + moved);
        const std::vector<char> refs = element_refs(c);
        if (std::find(refs.begin(), refs.end(), 2) != refs.end())
            return error(pos, std::string("a reference argument comes from a method that ") + moved);
        const Method* fn = callee_method(c);
        std::vector<Once> once;
        // A name of a function is not an object.
        if (in_element(m ? m->obj : c.callee))
            once = element_parts(m ? m->obj : c.callee, true, pos);
        else if (m && fn && !fn->is_static && !std::holds_alternative<ThisExpr>(m->obj->v)
            && !std::holds_alternative<BaseExpr>(m->obj->v))
        { // the object is selected before the arguments: a copy of a handle, else the object in place
            NameExpr tmp;
            tmp.parts.push_back("__safe" + std::to_string(safe_count++));
            tmp.pos = tmp.last_pos = pos;
            const std::optional<ast::TypeRef> tree = tree_of(*m->obj); // a "?" stays: the call checks for null
            once.push_back({tmp.parts[0], nullptr, tree ? render(*tree) : type_of(*m->obj), !handle_object(*m->obj)});
            once.back().value = std::move(m->obj);
            m->obj = copy_name(tmp);
        }
        std::vector<char> effects;
        for (size_t i = 0; i < c.args.size(); ++i)
        {
            effects.push_back(!refs[i] && effect_arg(c.args[i]));
            if (refs[i]) // the body names the element after the effects; its index runs first
                for (Once& o : element_parts(c.args[i], false, pos))
                    once.push_back(std::move(o));
        }
        const ScopeSave scope(cx);
        for (Once& o : once)
        {
            expr(o.value);
            declare(o.name, o.type);
        }
        cpp_attr_use(c, discard);
        call(c);
        std::string params;
        std::vector<ExprP> args;
        // The call can add a "self" argument in front of the script arguments.
        const size_t first = c.args.size() >= effects.size() ? c.args.size() - effects.size() : 0;
        for (size_t i = 0; i < effects.size() && first + i < c.args.size(); ++i)
        {
            if (!effects[i])
                continue;
            const std::string n = "__a" + std::to_string(args.size());
            params += (params.empty() ? "auto&& " : ", auto&& ") + n;
            args.push_back(std::move(c.args[first + i]));
            c.args[first + i] = raw("std::forward<decltype(" + n + ")>(" + n + ")", pos);
        }
        with_once(e, once, &params, std::move(args), pos);
    }

    // "f(v0)(v1)(args)": one lambda for each value of element_parts, then one for "args" when
    // "params" is set. C++ evaluates "f(v0)" before "v1", so the values and the arguments run in order.
    // Each one is at the call, so it can hold an "await".
    void with_once(ExprP& e, std::vector<Once>& once, const std::string* params, std::vector<ExprP> args, uint32_t pos)
    {
        std::vector<std::string> captures(once.size() + 1);
        for (size_t i = 0; i < once.size(); ++i)
        {
            const std::string& n = once[i].name;
            captures[i + 1] = captures[i] + (once[i].ref ? ", &" + n + " = " + n : ", " + n + " = std::move(" + n + ")");
        }
        if (params)
            e = lambda_of(captures.back(), *params, std::move(e));
        for (size_t i = once.size(); i-- > 0;)
            e = lambda_of(captures[i], std::string(once[i].ref ? "auto&& " : "auto ") + once[i].name, std::move(e));
        for (Once& o : once)
        {
            std::vector<ExprP> value;
            value.push_back(std::move(o.value));
            e = apply(std::move(e), std::move(value), pos);
        }
        if (params)
            e = apply(std::move(e), std::move(args), pos);
    }

    ExprP call_of(std::string callee, std::vector<ExprP> args, uint32_t pos)
    {
        CallExpr c;
        c.pos = pos;
        c.callee = raw(std::move(callee), pos);
        c.args = std::move(args);
        return make_expr(std::move(c));
    }

    template <class... A> static std::vector<ExprP> args_of(A&&... a)
    {
        std::vector<ExprP> v;
        (v.push_back(std::move(a)), ...);
        return v;
    }

    // A read of a property: "Cls__get_P(receiver)".
    ExprP prop_read(PropRef r, uint32_t pos)
    {
        const std::string get = accessor(*r.cls, r.name, true, pos, r.via);
        return call_of(get, args_of(receiver(r, pos)), pos);
    }

    // "P = e", "P op= e", "++P", "--P", "P++" and "P--" on a property of "this" or of
    // another object. Gives false when the target is not a property.
    // In a statement ("discard" is true) the write is a call of the setter. Then a compound
    // write on "this" is "Cls__set_P(self, Cls__get_P(self) op (e))".
    // Else a helper of runtime.h makes the write. The helper gives the C# value and
    // evaluates the object once: hot::prop_set, hot::prop_update or hot::prop_post.
    // "a op= b", "++a" and "a--" on a value "T?" become "a = a op b": a null "a" throws (07-null-safety).
    // The new form reads the receiver of "a" two times, so the receiver must have no effect.
    // C++ does not order "a + b", and "b" can move or clear what "a" reads. So a "b" with an effect runs
    // first, as in target_call. True: "e" is then lowered already.
    bool lifted_write(ExprP& e, bool discard)
    {
        static const std::set<std::string> ops = {"+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>="};
        auto* b = std::get_if<BinaryExpr>(&e->v);
        auto* u = std::get_if<UnaryExpr>(&e->v);
        const bool inc = u && (u->op == "++" || u->op == "--");
        if (!inc && !(b && ops.count(b->op)))
            return false;
        ExprP& target = inc ? u->operand : b->lhs;
        if (!target)
            return false;
        std::string type = object_type(type_of(*target));
        // type_of does not give the type of an "int?" element: unwrap the read of the element here.
        const auto* ix = std::get_if<IndexExpr>(&target->v);
        const bool element = type.empty() && ix && ix->obj;
        if (element)
            type = container_element_type(object_type(type_of(*ix->obj)), false);
        if (!is_value_optional(type))
            return false;
        const std::string written = inc ? u->op : b->op;
        const std::string op = inc ? u->op.substr(0, 1) : b->op.substr(0, b->op.size() - 1);
        const uint32_t pos = pos_of(*target);
        bool simple = false;
        if (const auto* n = std::get_if<NameExpr>(&target->v))
            simple = n->parts.size() < 2 || pure_value(NameExprView(*n, n->parts.size() - 1));
        else if (const auto* m = std::get_if<MemberExpr>(&target->v))
            simple = m->obj && pure_value(*m->obj);
        else
            simple = pure_value(*target);
        if (!simple || (inc && u->postfix && !discard))
        {
            // "v[0] = v[0] + 1" does not compile for an element: its type is not known.
            error(pos,
                "'" + written + "' on a 'T?' needs a simple target: "
                    + (ix ? std::string("copy the index or the container to a local first")
                          : "write 'x = x " + op + " " + (inc ? "1" : "e") + "'"));
            return false;
        }
        BinaryExpr value;
        value.op = op;
        value.lhs = target; // a deep copy
        if (element)
        {
            UnaryExpr unwrap{"!", nullptr, true, pos};
            unwrap.op_pos = pos;
            unwrap.text = script_text(*value.lhs);
            unwrap.operand = std::move(value.lhs);
            value.lhs = make_expr(std::move(unwrap));
        }
        ExprP first; // the right side that runs before the read of "a"
        std::string first_type;
        // The name is the text in the C++ code: a move-only value moves into the operator.
        const std::string held = "std::move(__rhs)";
        if (inc)
            value.rhs = make_expr(NumberExpr{"1", pos});
        else if (pure_value(*b->rhs))
            value.rhs = make_expr(ParenExpr{std::move(b->rhs), pos});
        else
        {
            first_type = type_of(*b->rhs);
            first = std::move(b->rhs);
            NameExpr name;
            name.parts = {held};
            name.pos = name.last_pos = pos;
            value.rhs = make_expr(std::move(name));
        }
        value.pos = pos;
        BinaryExpr assign;
        assign.op = "=";
        assign.lhs = std::move(target);
        assign.rhs = make_expr(std::move(value));
        assign.pos = pos;
        e = make_expr(std::move(assign));
        if (!first)
            return false;
        expr(first);
        {
            const ScopeSave scope(cx);
            declare(held, first_type);
            expr(e);
        }
        std::vector<ExprP> args;
        args.push_back(std::move(first));
        e = apply(lambda_of("", "auto __rhs", std::move(e)), std::move(args), pos);
        return true;
    }

    bool prop_write(ExprP& e, bool discard)
    {
        static const std::map<std::string, std::string> op_names = {{"+", "op_add"}, {"-", "op_sub"}, {"*", "op_mul"},
            {"/", "op_div"}, {"%", "op_mod"}, {"&", "op_and"}, {"|", "op_or"}, {"^", "op_xor"}, {"<<", "op_shl"},
            {">>", "op_shr"}};
        std::optional<PropRef> r;
        std::string op; // empty for "=", else the operator without "="
        bool postfix = false, is_inc = false;
        ExprP value;
        uint32_t pos = 0;
        if (auto* b = std::get_if<BinaryExpr>(&e->v))
        {
            const std::string& o = b->op;
            if (o != "=" && !(o.size() >= 2 && o.back() == '=' && op_names.count(o.substr(0, o.size() - 1))))
                return false;
            member_chain(b->lhs);
            // "x = (a?.P = v)" is an error. A statement "a?.P = v" has no "?." here (safe_stmt).
            if (safe_target(*b->lhs) || !(r = prop_ref(*b->lhs)))
                return false;
            op = o.substr(0, o.size() - 1);
            pos = pos_of(*b->lhs);
            if (op.empty())
            {
                const Property* pr = find_prop(*r->cls, r->name);
                if (pr)
                    coerce(b->rhs, pr->script_type.empty() ? pr->type : pr->script_type);
            }
            expr(b->rhs);
            value = std::move(b->rhs);
        }
        else if (auto* u = std::get_if<UnaryExpr>(&e->v))
        {
            if (u->op != "++" && u->op != "--")
                return false;
            member_chain(u->operand);
            if (safe_target(*u->operand) || !(r = prop_ref(*u->operand)))
                return false;
            op = u->op.substr(0, 1);
            postfix = u->postfix;
            is_inc = true;
            pos = pos_of(*u->operand);
            value = make_expr(NumberExpr{"1", pos});
        }
        else
        {
            return false;
        }
        const bool on_this = !r->obj;
        const std::string get = op.empty() ? std::string() : accessor(*r->cls, r->name, true, pos, r->via);
        const std::string set = accessor(*r->cls, r->name, false, pos, r->via);
        ExprP recv = receiver(*r, pos);
        const Property* pr = find_prop(*r->cls, r->name);
        const NumKind lk = pr ? type_kind(pr->script_type.empty() ? pr->type : pr->script_type) : NumKind::Unknown;
        if (discard && (op.empty() || on_this))
        {
            if (!op.empty())
            {
                BinaryExpr bin;
                bin.op = op;
                bin.lhs = call_of(get, args_of(raw("__self", 0)), pos);
                // "++P" adds 1 without parentheses. "P op= e" puts e in parentheses.
                bin.rhs = is_inc ? std::move(value) : make_expr(ParenExpr{std::move(value), pos});
                bin.pos = pos;
                if ((op == "/" || op == "%") && div_checked(lk, *bin.rhs))
                    value =
                        call_of(checked_depth > 0 ? std::string("hot::op_checked_") + (op == "/" ? "div{}" : "mod{}")
                                                  : std::string(op == "/" ? "hot::div" : "hot::mod"),
                            args_of(std::move(bin.lhs), std::move(bin.rhs)), pos);
                else if ((op == "<<" || op == ">>") && is_int_shift(lk, *bin.rhs))
                    value = call_of(op == "<<" ? "hot::shl" : "hot::shr", args_of(std::move(bin.lhs), std::move(bin.rhs)), pos);
                else if (checked_depth > 0 && checked_helper(op) && lk != NumKind::Float && lk != NumKind::Other)
                    value = call_of(std::string("hot::op_checked_") + checked_helper(op) + "{}",
                        args_of(std::move(bin.lhs), std::move(bin.rhs)), pos);
                else
                    value = make_expr(std::move(bin));
            }
            e = call_of(set, args_of(std::move(recv), std::move(value)), pos);
        }
        else if (op.empty())
        {
            e = call_of("hot::prop_set", args_of(raw(set, pos), std::move(recv), std::move(value)), pos);
        }
        else
        {
            const std::string helper = postfix && !discard ? "hot::prop_post" : "hot::prop_update";
            std::string functor = op_names.at(op);
            if (checked_depth > 0 && lk != NumKind::Float && lk != NumKind::Other)
            {
                if (checked_helper(op))
                    functor = std::string("op_checked_") + checked_helper(op);
                else if (op == "/" || op == "%")
                    functor = op == "/" ? "op_checked_div" : "op_checked_mod";
            }
            e = call_of(helper + "<hot::" + functor + ">",
                args_of(raw(get, pos), raw(set, pos), std::move(recv), std::move(value)), pos);
        }
        return true;
    }

    void exprs(std::vector<ExprP>& v)
    {
        for (ExprP& x : v)
            expr(x);
    }

    // True for the bare name of a helper of the runtime ("enumerate" or "range"), if nothing else
    // has the name. This is the last choice of the name rules: a local, a parameter, a member, a
    // module variable, a type or a native global of the same name wins.
    bool is_helper_name(const std::string& n) const
    {
        if (n != "enumerate" && n != "range")
            return false;
        if (cx.locals.count(n) || cx.module_vars.count(n) || cx.fns.count(n) || cx.field_type.count(n))
            return false;
        if (cx.props.count(n) || cx.native_members.count(n) || cx.classes.count(n) || cx.script_classes.count(n))
            return false;
        if (cx.cls && (find_field(*cx.cls, n) || find_prop(*cx.cls, n) || find_fn(*cx.cls, n)))
            return false;
        return !(cx.types && (cx.types->is_native_global(n) || cx.types->is_script_class(n)));
    }

    // A script fn that "this.f" or "f" names. The call gets the "self" argument.
    void script_call(CallExpr& c, const std::string& fn, uint32_t pos, uint32_t name_pos = 0)
    {
        const ClassDef* owner = cx.cls;
        const Method* m = find_fn(*cx.cls, fn, &owner);
        c.callee = raw_named("", m ? fn_symbol(*owner, *m) : cx.cls->name + "__" + fn, pos, name_pos);
        c.args.insert(c.args.begin(), raw("__self", 0));
    }

    // True when "T(args)" is a call of the name of a handle class. A handle needs "new".
    // A script class is a handle, unless it is a struct. A native class is a handle
    // when its own stub says so. The text is the hint for the error.
    std::string handle_call_hint(const std::string& n) const
    {
        if (cx.locals.count(n) || cx.fns.count(n))
            return {};
        const ClassDef* d = class_named(n);
        if (d && !d->is_value)
            return "'" + n + "' is a script class. Create it with 'new " + n + "()'.";
        if (!d && cx.types && !cx.script_classes.count(n))
        {
            const TypeRule r = cx.types->lookup(n);
            if (r.kind == Kind::Handle && r.native && r.owner == n && cx.types->is_handle(n))
                return "'" + n + "' is a native class with a handle. Create it with 'new " + n + "()'.";
        }
        return {};
    }

    // "i.M(a)" of an interface value "i": the call "I__M(i, a)" (D9). The helper of the interface
    // method throws a ScriptError for a null handle. An argument that is a class handle goes to an
    // interface parameter with to_iface.
    void iface_call(CallExpr& c, MemberExpr& mm, const InterfaceDef& d)
    {
        const uint32_t pos = pos_of(*mm.obj);
        const Method* m = iface_method(d, mm.name);
        if (!m)
        {
            error(mm.name_pos ? mm.name_pos : pos, "the interface '" + d.name + "' has no method '" + mm.name + "'");
            return;
        }
        if (c.args.size() != m->params.size())
        {
            error(pos, "the interface method '" + d.name + "." + mm.name + "' takes " + std::to_string(m->params.size())
                + " arguments, and the call has " + std::to_string(c.args.size()));
            return;
        }
        const std::string symbol = d.name + "__" + mm.name;
        ExprP recv = std::move(mm.obj);
        expr(recv);
        c.callee = raw(symbol, pos); // "mm" is gone now
        c.args.insert(c.args.begin(), std::move(recv));
        coerce_args(c, m->params, 1);
        for (size_t i = 1; i < c.args.size(); ++i)
            expr(c.args[i]);
    }

    // "a == b" or "a != b" where one side is an interface value: the objects are the same (D9).
    // The result is "hot::iface_same(a, b)". A class handle, an interface value and "null" compare.
    void iface_compare(ExprP& e, BinaryExpr& b)
    {
        const uint32_t pos = b.pos != 0 ? b.pos : pos_of(*b.lhs);
        const bool negate = b.op == "!=";
        // A bare "this" becomes the handle of the object, so the identity has a handle to read.
        for (ExprP* side : {&b.lhs, &b.rhs})
            if (std::holds_alternative<ThisExpr>((*side)->v) && cx.allow_this && cx.cls)
                coerce(*side, cx.cls->name);
        expr(b.lhs);
        expr(b.rhs);
        ExprP res = call_of("hot::iface_same", args_of(std::move(b.lhs), std::move(b.rhs)), pos);
        e = negate ? make_expr(UnaryExpr{"!", std::move(res), false, pos}) : std::move(res); // "b" is gone now
    }

    // True for a call that has a checked helper: "c.front()", "c.back()", "c.top()", "c.pop()",
    // "c.pop_back()", "c.pop_front()" and "c.at(k)".
    static bool checked_container_call(const std::string& name, size_t args)
    {
        if (args == 0)
            return name == "front" || name == "back" || name == "top" || name == "pop" || name == "pop_back"
                || name == "pop_front";
        return args == 1 && name == "at";
    }

    // True when the receiver type is known and it is not a script class or an interface. An unknown
    // type keeps the plain member call.
    bool checked_receiver_type(std::string t) const
    {
        while (!t.empty() && (t.back() == '?' || t.back() == ' '))
            t.pop_back();
        return !t.empty() && !iface_named(t) && !class_named(t);
    }

    // The builtins of gap G08: "sizeof(T)", "assert(cond)", "assert(cond, "message")" and
    // "static_assert(cond, "message")" in a body. A local or a script function of the same name
    // hides the builtin. True when the call is a builtin.
    bool builtin_call(CallExpr& c, const std::string& n)
    {
        if ((n != "sizeof" && n != "assert" && n != "static_assert") || cx.locals.count(n) || cx.fns.count(n))
            return false;
        const uint32_t at = std::get<NameExpr>(c.callee->v).pos;
        if (n == "sizeof")
        {
            const NameExpr* t = c.args.size() == 1 ? std::get_if<NameExpr>(&c.args[0]->v) : nullptr;
            if (!t || t->parts.empty())
            {
                error(at, "'sizeof' takes one type: sizeof(T)");
                return true;
            }
            std::string text;
            for (const std::string& part : t->parts)
                text += (text.empty() ? "" : ".") + part;
            const std::string& head = t->parts[0];
            if (t->parts.size() == 1 && t->template_args.empty()
                && (cx.locals.count(head) || cx.field_type.count(head) || is_module_var(head)))
            {
                error(at, "'sizeof' takes a type, not the value '" + head + "'");
                return true;
            }
            // A struct holds only native types and structs, so its layout is fixed in one generation.
            // The state of a script class is not: a reload can add or remove fields.
            if (t->parts.size() == 1 && cx.types->is_script_class(head) && !cx.types->is_script_value(head))
            {
                error(at, "'sizeof' of the script class '" + head + "' is not valid: a reload can change the layout of its state");
                return true;
            }
            std::string bad;
            text = canonical_type(text, &bad);
            c.args[0] = raw(cpp_type(text + t->template_args, TypeModel::StorageUse::Local, t->pos), t->pos);
            return true;
        }
        const bool is_static = n == "static_assert";
        const bool msg_ok = c.args.size() == 2 && std::holds_alternative<StringExpr>(c.args[1]->v);
        if (c.args.empty() || c.args.size() > 2 || (c.args.size() == 2 && !msg_ok) || (is_static && !msg_ok))
        {
            error(at, is_static ? "'static_assert' takes a condition and a text literal: static_assert(cond, \"message\")"
                                : "'assert' takes a condition and an optional text literal: assert(cond, \"message\")");
            return true;
        }
        expr(c.args[0]);
        if (!is_static && c.args.size() == 2)
        {
            // "assert(cond, "m")" is the C++ form "assert((cond) && "m")": the message is in the text of the failure.
            const std::string m = std::get<StringExpr>(c.args[1]->v).text;
            c.args[0] = raw("(" + print(*c.args[0]) + ") && " + m, at);
            c.args.pop_back();
        }
        return true;
    }

    // The explicit marker "&place" is valid only as a whole call argument. This pass accepts the
    // marker and checks the operand. Parentheses around the marker are valid.
    void amp_args(const std::vector<ExprP>& args)
    {
        for (const ExprP& a : args)
        {
            const Expr* x = a.get();
            while (x)
            {
                const auto* p = std::get_if<ParenExpr>(&x->v);
                if (!p)
                    break;
                x = p->inner.get();
            }
            const auto* u = x ? std::get_if<UnaryExpr>(&x->v) : nullptr;
            if (!u || u->postfix || u->op != "&" || !u->operand)
                continue;
            amp_ok.insert(x);
            const Expr& o = *u->operand;
            const uint32_t pos = u->pos ? u->pos : pos_of(o);
            const bool place = std::holds_alternative<NameExpr>(o.v) || std::holds_alternative<MemberExpr>(o.v)
                || std::holds_alternative<IndexExpr>(o.v)
                || std::holds_alternative<ThisExpr>(o.v) || is_typed_std_get(o)
                || (std::holds_alternative<UnaryExpr>(o.v) && std::get<UnaryExpr>(o.v).op == "*"
                    && !std::get<UnaryExpr>(o.v).postfix);
            if (!place)
                error(pos, "'&' needs a name, a field, an index or '*p'");
            else if (const std::string t = type_of(o); !t.empty() && cx.types && cx.types->is_handle(t))
                error(pos, "'&' on the handle '" + print(o) + "': pass " + print(o) + " or (T*)" + print(o));
            else if (const std::string w = weak_root(o); !w.empty())
                weak_ref_error(pos, w);
        }
    }

    // "&place" lowers to the raw address of the call of the Addressof entry. A native "T*" parameter takes the
    // marker as a form of native_arg_forms before this point.
    // The marker node of an argument "&x" that the pass accepted (no parentheses), else null.
    UnaryExpr* amp_marker(const Expr& a) const
    {
        const auto* u = std::get_if<UnaryExpr>(&a.v);
        return u && !u->postfix && u->op == "&" && u->operand && amp_ok.count(&a)
            ? const_cast<UnaryExpr*>(u) : nullptr;
    }

    void amp_expr(ExprP& e, UnaryExpr& u)
    {
        const uint32_t pos = u.pos ? u.pos : pos_of(*u.operand);
        if (!amp_ok.count(e.get()))
        {
            error(pos, "'&' is valid only as a call argument; write ref name = expr for a local");
            return;
        }
        // A value object is a storage around the object: "&x" is the address of the object.
        const bool storage = is_value_object(type_of(*u.operand));
        expr(u.operand);
        if (storage)
            deref(u.operand);
        CallExpr c;
        c.pos = pos;
        c.callee = raw(head(StdTypes::Addressof), pos);
        c.args.push_back(std::move(u.operand));
        e = make_expr(std::move(c));
    }

    // "w.Get()" on a weak handle "w", where "Get" is the raw pointer member of the handle ([raw_pointer],
    // else "get"): the member of the weak pointer, not of the object. It is the read "hot::lock(w)", a
    // nullable strong handle. A script class with its own method of that name keeps the method call.
    bool weak_get_call(ExprP& e, CallExpr& c)
    {
        if (!c.args.empty() || !cx.types)
            return false;
        ExprP obj;
        std::string name;
        if (auto* m = std::get_if<MemberExpr>(&c.callee->v))
        {
            if (!m->obj || !is_weak_handle(*m->obj))
                return false;
            name = m->name;
            obj = std::move(m->obj);
        }
        else if (auto* nm = std::get_if<NameExpr>(&c.callee->v); nm && nm->parts.size() >= 2 && nm->template_args.empty())
        {
            NameExpr head;
            head.parts.assign(nm->parts.begin(), nm->parts.end() - 1);
            head.pos = nm->pos;
            obj = make_expr(std::move(head));
            if (!is_weak_handle(*obj))
                return false;
            name = nm->parts.back();
        }
        else
            return false;
        std::string cls = object_type(type_of(*obj));
        if (!cls.empty() && cls[0] == '$')
            cls.erase(0, 1);
        const ClassDef* d = class_named(cls);
        if (name != cx.types->raw_pointer_member(cls) || (d && find_fn(*d, name)))
        {
            if (std::holds_alternative<MemberExpr>(c.callee->v))
                std::get<MemberExpr>(c.callee->v).obj = std::move(obj);
            return false;
        }
        e = std::move(obj);
        expr(e);
        return true;
    }

    // ---- the Type API of design 15: typeof(T), Types.With<A>(), and on a Type value: Name, BaseType,
    // Has<A>(), Get<A>() and New<TBase>(args). The forms lower to the calls of hot/runtime/registry.h.
    // The built-in "Type", unless a script class, struct or enum (also of an import) has the name.
    bool is_type_text(const std::string& t) const
    {
        return t == "hot::Type" || (t == "Type" && !class_named("Type") && !cx.script_enums.count("Type"));
    }

    // The receiver, the member name and the type arguments of "recv.member<targs>". A dotted name
    // keeps the head in one NameExpr. "targs" are the trees of the type arguments.
    struct TypeApiParts
    {
        ExprP recv;
        std::string member;
        const std::vector<TypeRef>* targs = nullptr;
        uint32_t pos = 0;
    };
    // The one plain type argument "<T>", or null.
    static const TypeRef* one_targ(const std::vector<TypeRef>* t)
    {
        if (!t || t->size() != 1)
            return nullptr;
        const TypeRef& r = (*t)[0];
        return r.kind == TypeRef::Kind::Name && !r.path.empty() && !r.has_args && r.marks.empty() && !r.handle ? &r : nullptr;
    }
    static std::optional<TypeApiParts> type_api_parts(const Expr& x)
    {
        if (const auto* nm = std::get_if<NameExpr>(&x.v); nm && nm->parts.size() >= 2)
        {
            NameExpr head;
            head.parts.assign(nm->parts.begin(), nm->parts.end() - 1);
            head.part_pos.assign(nm->part_pos.begin(), nm->part_pos.begin() + std::min(nm->part_pos.size(), head.parts.size()));
            head.pos = nm->pos;
            const uint32_t at = nm->part_pos.size() == nm->parts.size() ? nm->part_pos.back() : nm->pos;
            return TypeApiParts{make_expr(std::move(head)), nm->parts.back(), &nm->targ_trees, at};
        }
        if (const auto* m = std::get_if<MemberExpr>(&x.v); m && m->obj && !m->safe)
            return TypeApiParts{nullptr, m->bare.empty() ? m->name : m->bare, &m->targ_trees, m->name_pos ? m->name_pos : m->pos};
        return std::nullopt;
    }
    const Expr& type_api_recv(const Expr& x, const TypeApiParts& p) const
    {
        return p.recv ? *p.recv : *std::get<MemberExpr>(x.v).obj;
    }

    // The script type of a Type API expression ("Type", "string", "bool", "A?", the list of Type), or empty.
    std::string type_api_type(const Expr& x) const
    {
        if (std::holds_alternative<TypeofExpr>(x.v))
            return "Type";
        const auto* c = std::get_if<CallExpr>(&x.v);
        const auto p = type_api_parts(c ? *c->callee : x);
        if (p && c && p->member == "With" && p->recv && types_name(*p->recv))
        { // the tree of "std.vector<Type>"
            TypeRef list, elem;
            list.kind = elem.kind = TypeRef::Kind::Name;
            list.path = {"std", "vector"};
            elem.path = {"Type"};
            list.has_args = true;
            list.args.push_back(std::move(elem));
            return render(list);
        }
        if (!p || !is_type_text(type_of(type_api_recv(c ? *c->callee : x, *p))))
            return {};
        if (!c)
            return p->member == "Name" ? "string" : p->member == "BaseType" ? "Type" : std::string();
        if (p->member == "Has")
            return "bool";
        if (const TypeRef* a = p->member == "Get" ? one_targ(p->targs) : nullptr)
            return type_name(*a) + "?";
        return {};
    }
    // "Types": the built-in name unless a local or a member has it.
    bool types_name(const Expr& e) const
    {
        const auto* tn = std::get_if<NameExpr>(&e.v);
        return tn && tn->parts.size() == 1 && tn->parts[0] == "Types" && !cx.locals.count("Types") && !is_this_member("Types");
    }

    // The type key of the attribute struct in "<A>" (the key of its record), or empty after an error.
    std::string attr_key(const std::vector<TypeRef>* targs, uint32_t at)
    {
        const TypeRef* a = one_targ(targs);
        const ClassDef* d = a ? class_named(type_name(*a)) : nullptr;
        if (!d || !d->is_attribute_struct)
        {
            error(at, "the type argument must be an attribute: a 'struct A : Attribute'");
            return {};
        }
        return d->key_name();
    }

    bool type_api(ExprP& e)
    {
        if (auto* t = std::get_if<TypeofExpr>(&e->v))
        {
            const TypeRef& tr = t->type_tree;
            const std::string n = tr.kind == TypeRef::Kind::Name && tr.path.size() == 1 && !tr.has_args && tr.marks.empty()
                ? tr.path[0]
                : std::string();
            const ClassDef* d = class_named(n);
            if (!d && !cx.script_enums.count(n))
            {
                error(t->pos, "'typeof' takes a script class, struct or enum");
                return true;
            }
            e = raw("hot::type_of(\"" + (d ? d->key_name() : n) + "\")", t->pos);
            return true;
        }
        auto* c = std::get_if<CallExpr>(&e->v);
        Expr& head = c ? *c->callee : *e;
        auto p = type_api_parts(head);
        if (!p)
            return false;
        // "Types.With<A>()": "Types" is the built-in name unless a local or a member has it.
        if (c && p->member == "With" && p->recv && types_name(*p->recv))
        {
            if (!c->args.empty())
                error(p->pos, "'Types.With<A>()' takes no arguments");
            else if (const std::string key = attr_key(p->targs, p->pos); !key.empty())
                e = raw("hot::types_with(\"" + key + "\")", p->pos);
            return true;
        }
        if (!is_type_text(type_of(type_api_recv(head, *p))))
            return false;
        if (!p->recv)
            p->recv = std::move(std::get<MemberExpr>(head.v).obj);
        expr(p->recv);
        if (!c && (p->member == "Name" || p->member == "BaseType"))
        {
            e = call_of(p->member == "Name" ? "hot::type_name" : "hot::type_base", args_of(std::move(p->recv)), p->pos);
            return true;
        }
        if (!c || (p->member != "Has" && p->member != "Get" && p->member != "New"))
        {
            error(p->pos, "'" + p->member + "' is not a member of 'Type': it has Name, BaseType, Has<A>(), Get<A>() and New<T>()");
            return true;
        }
        if (p->member != "New")
        {
            if (!c->args.empty())
                error(p->pos, "'" + p->member + "<A>()' takes no arguments");
            const std::string key = attr_key(p->targs, p->pos);
            if (key.empty() || !c->args.empty())
                return true;
            std::vector<ExprP> args = args_of(std::move(p->recv));
            args.push_back(raw("\"" + key + "\"", p->pos));
            const TypeRef* a = one_targ(p->targs);
            e = call_of(p->member == "Has" ? "hot::type_has" : "hot::type_get_value<" + cpp_type(type_name(*a), TypeModel::StorageUse::Local, p->pos) + ">",
                std::move(args), p->pos);
            return true;
        }
        // "New<TBase>(args)": the key of a script TBase is its name, the key of a native TBase is its typeid.
        const TypeRef* b = one_targ(p->targs);
        if (!b)
        {
            error(p->pos, "'New' takes one type argument: type.New<TBase>(args)");
            return true;
        }
        const std::string text = type_name(*b);
        const ClassDef* d = class_named(text);
        if (d && d->is_value)
        {
            error(p->pos, "'New' makes an object of a class: '" + text + "' is a struct");
            return true;
        }
        // shortcut: a record knows the script bases and the native root base only. Add the interfaces to the supers to allow one.
        if (iface_named(text))
        {
            error(p->pos, "'New' takes a class, not the interface '" + text + "': name the class or its native root base");
            return true;
        }
        const std::string cpp = cpp_type(canonical_type(text), TypeModel::StorageUse::Local, p->pos);
        const std::string owner = cpp_type("$" + canonical_type(text), TypeModel::StorageUse::Local, p->pos);
        std::vector<ExprP> args = args_of(std::move(p->recv));
        args.push_back(raw(d ? "\"" + d->key_name() + "\"" : "typeid(" + cpp + ").name()", p->pos));
        for (ExprP& a : c->args)
        {
            expr(a);
            args.push_back(std::move(a));
        }
        e = call_of("hot::type_new_as<" + owner + ">", std::move(args), p->pos);
        return true;
    }

    // "e.ToString()" and "e.HasFlag(f)" on a script enum.
    bool enum_member_call(CallExpr& c)
    {
        ExprP obj;
        std::string name;
        if (const auto* m = std::get_if<MemberExpr>(&c.callee->v))
        {
            if (!m->obj || enum_type(*m->obj).empty())
                return false;
            name = m->name;
            obj = std::move(std::get<MemberExpr>(c.callee->v).obj);
        }
        else if (const auto* nm = std::get_if<NameExpr>(&c.callee->v); nm && nm->parts.size() == 2)
        { // "access.HasFlag": the parser keeps a dotted name as one NameExpr
            NameExpr first;
            first.parts = {nm->parts[0]};
            first.pos = nm->pos;
            ExprP probe = make_expr(std::move(first));
            if (enum_type(*probe).empty())
                return false;
            name = nm->parts[1];
            obj = std::move(probe);
        }
        else
            return false;
        const bool str = name == "ToString";
        if ((!str && name != "HasFlag") || c.args.size() != (str ? 0u : 1u))
            return false; // shortcut: an enum has no other member call; the later passes report it
        std::vector<ExprP> args;
        args.push_back(std::move(obj));
        for (ExprP& a : c.args)
            args.push_back(std::move(a));
        for (ExprP& a : args)
            expr(a);
        c.callee = raw(str ? "hot_enum_str" : "hot::has_flag", c.pos);
        c.args = std::move(args);
        return true;
    }

    void call(CallExpr& c)
    {
        callees.insert(c.callee.get());
        if (const auto* sn = std::get_if<NameExpr>(&c.callee->v);
            sn && sn->parts.size() == 2 && sn->parts[0] == "std" && sn->parts[1] == "addressof")
        {
            error(sn->pos, "write &x");
            return;
        }
        amp_args(c.args);
        method_groups(c);
        check_reset(c);
        if (enum_member_call(c))
            return;
        if (const std::string* n = simple_name(*c.callee))
        {
            if (builtin_call(c, *n))
                return;
            if (const std::string hint = handle_call_hint(*n); !hint.empty())
            {
                error(std::get<NameExpr>(c.callee->v).pos, hint);
                return;
            }
            if (default_banned(*n))
            {
                error(std::get<NameExpr>(c.callee->v).pos, kDefaultBan);
                return;
            }
            if (cx.in_static && cx.fns.count(*n) && !cx.locals.count(*n))
            {
                needs_object_error(*n, std::get<NameExpr>(c.callee->v).pos);
                exprs(c.args);
                return;
            }
            if (const ClassDef* so = nullptr; const Method* st = bare_function(*n, &so))
            {
                static_call(c, *st, so, *n, std::get<NameExpr>(c.callee->v).pos);
                return;
            }
            if (cx.fns.count(*n) && !cx.locals.count(*n))
            {
                const ClassDef* owner = nullptr;
                const Method* fn = find_fn(*cx.cls, *n, &owner);
                if (fn)
                    check_member(fn->access, *owner, *n, std::get<NameExpr>(c.callee->v).pos);
                script_call(c, *n, std::get<NameExpr>(c.callee->v).pos);
                coerce_args(c, owner ? overload_for(*owner, fn, c.args.size() - 1) : fn, 1);
                exprs(c.args);
                return;
            }
        }
        if (const MemberExpr* m = this_member(*c.callee))
        {
            if (const ClassDef* so = nullptr; cx.allow_this && cx.cls && !cx.field_type.count(m->name)
                && !cx.fns.count(m->name) && find_static(*cx.cls, m->name, &so))
            {
                error(m->name_pos ? m->name_pos : pos_of(*m->obj), static_hint(*so, m->name));
                exprs(c.args);
                return;
            }
            if (cx.allow_this && !cx.field_type.count(m->name) && cx.fns.count(m->name))
            {
                const ClassDef* owner = nullptr;
                const Method* fn = find_fn(*cx.cls, m->name, &owner);
                if (fn)
                    check_member(fn->access, *owner, m->name, m->name_pos ? m->name_pos : pos_of(*m->obj));
                script_call(c, m->name, pos_of(*m->obj), m->name_pos);
                coerce_args(c, owner ? overload_for(*owner, fn, c.args.size() - 1) : fn, 1);
                exprs(c.args);
                return;
            }
        }
        if (auto* am = std::get_if<MemberExpr>(&c.callee->v); am && cx.cls && cx.allow_this)
            if (const auto* be = std::get_if<BaseExpr>(&am->obj->v); be && ambiguous_base(*be, am->name))
                return;
        // "base.M(args)" in a class with a native base only: a pure method has no body to call.
        if (auto* bm = std::get_if<MemberExpr>(&c.callee->v);
            bm && std::holds_alternative<BaseExpr>(bm->obj->v) && cx.cls && cx.allow_this && !parent_of(*cx.cls)
            && [&]
        {
            const BaseExpr& be = std::get<BaseExpr>(bm->obj->v);
            if (be.type.empty())
                return abstract_base_call(bm->name, c.args.size());
            const std::string sel = base_of(be);
            return !sel.empty() && abstract_base_call(bm->name, c.args.size(), sel);
        }())
        {
            error(pos_of(*bm->obj), "cannot call the abstract method '" + bm->name + "' through 'base'");
            return;
        }
        // "base.M(args)" in a class with a script parent P (design 4.5): the implementation
        // that P sees, with a direct call. A native virtual M uses the helper "P__base_M".
        if (auto* sm = std::get_if<MemberExpr>(&c.callee->v); sm && std::holds_alternative<BaseExpr>(sm->obj->v)
            && cx.cls && cx.allow_this && base_of(std::get<BaseExpr>(sm->obj->v)) == cx.cls->base)
        {
            if (const ClassDef* par = parent_of(*cx.cls))
            {
                const ClassDef* owner = nullptr;
                const Method* fn = find_fn(*par, sm->name, &owner);
                if (fn)
                    check_member(fn->access, *owner, sm->name, sm->name_pos ? sm->name_pos : pos_of(*sm->obj));
                if ((fn && fn->is_abstract) || (!fn && abstract_base_call(sm->name, c.args.size())))
                {
                    error(pos_of(*sm->obj), "cannot call the abstract method '" + sm->name + "' through 'base'");
                    return;
                }
                std::string callee;
                // An overload group: the "base." forwarders of the parent select the overload
                // (gap G17). The forwarder of the written name reads the slot, so it is not usable here.
                if (fn && !fn->src_name.empty())
                    callee = par->name + "__" + sm->name + "__ovbase";
                else if (fn)
                    callee = owner->name + "__" + sm->name;
                else if (cx.native_virtuals.count(sm->name))
                    callee = par->name + "__base_" + sm->name;
                if (!callee.empty())
                {
                    c.callee = raw(callee, pos_of(*sm->obj));
                    c.args.insert(c.args.begin(), raw("__self", 0));
                    if (fn)
                        coerce_args(c, overload_for(*owner, fn, c.args.size() - 1), 1);
                    for (size_t i = 1; i < c.args.size(); ++i)
                        expr(c.args[i]);
                    return;
                }
            }
        }
        // A bare "enumerate(xs)" or "range(n)" is the helper of the runtime, if nothing else has
        // the name. The call is explicit: "hot::enumerate(xs)".
        if (const std::string* n = simple_name(*c.callee); n && is_helper_name(*n))
        {
            const uint32_t pos = std::get<NameExpr>(c.callee->v).pos;
            c.callee = raw_named("hot::", *n, pos, pos);
        }
        // "obj.M(args)" where obj has the type of a script class (not a struct) and M is
        // a script function of it: a direct call of the generation function.
        if (auto* sn = std::get_if<NameExpr>(&c.callee->v))
            if (const ClassDef* so = nullptr; const Method* st = scope_static(*sn, &so))
            {
                const uint32_t np = sn->part_pos.size() == sn->parts.size() ? sn->part_pos[1] : sn->last_pos;
                static_call(c, *st, so, sn->parts[1], sn->pos, np);
                return;
            }
        member_chain(c.callee);
        if (auto* mm = std::get_if<MemberExpr>(&c.callee->v))
        {
            if (!std::holds_alternative<ThisExpr>(mm->obj->v) && !std::holds_alternative<BaseExpr>(mm->obj->v))
            {
                if (is_handle_optional(type_of(*mm->obj)))
                    implicit_unwrap(mm->obj); // "h.M()" on a handle "T?": the receiver is the handle
                if (const InterfaceDef* idef = iface_named(type_of(*mm->obj)))
                {
                    iface_call(c, *mm, *idef);
                    return;
                }
                const ClassDef* d = class_named(type_of(*mm->obj));
                const ClassDef* owner = d;
                const Method* fn =
                    d && !d->is_value && !find_prop(*d, mm->name) ? find_fn(*d, mm->name, &owner) : nullptr;
                if (!fn && d && !find_prop(*d, mm->name))
                    if (const ClassDef* so = nullptr; find_static(*d, mm->name, &so))
                    {
                        error(mm->name_pos ? mm->name_pos : pos_of(*mm->obj), static_hint(*so, mm->name));
                        exprs(c.args);
                        return;
                    }
                if (fn)
                    check_member(fn->access, *owner, mm->name, mm->name_pos ? mm->name_pos : pos_of(*mm->obj), d);
                if (fn)
                {
                    const uint32_t pos = pos_of(*mm->obj);
                    const std::string name = fn_symbol(*owner, *fn);
                    expr(mm->obj);
                    ExprP recv = raw(shell_text(*d, print(*mm->obj)), pos);
                    c.callee = raw(name, pos);
                    c.args.insert(c.args.begin(), std::move(recv));
                    coerce_args(c, overload_for(*owner, fn, c.args.size() - 1), 1);
                    for (size_t i = 1; i < c.args.size(); ++i)
                        expr(c.args[i]);
                    return;
                }
            }
        }
        // A handle that goes to a native parameter "T*" or "T&": the call-site conversion
        // (task 33). The types are from before the lowering of the arguments.
        // "xs.push_back(c)" of a container of interface values: the class handle converts.
        if (auto* pm = std::get_if<MemberExpr>(&c.callee->v);
            pm && c.args.size() == 1 && (pm->name == "push_back" || pm->name == "push_front")
            && !std::holds_alternative<ThisExpr>(pm->obj->v) && !std::holds_alternative<BaseExpr>(pm->obj->v))
            if (const std::string el = element_type(type_of(*pm->obj), true); iface_named(el))
                coerce(c.args[0], el);
        // "xs.back()" and the like: the checked helper of the runtime (container_ops.h).
        if (auto* cm = std::get_if<MemberExpr>(&c.callee->v);
            cm && checked_container_call(cm->name, c.args.size())
            && !std::holds_alternative<ThisExpr>(cm->obj->v) && !std::holds_alternative<BaseExpr>(cm->obj->v)
            && cm->name.find('<') == std::string::npos && checked_receiver_type(type_of(*cm->obj)))
        {
            const uint32_t pos = pos_of(*cm->obj);
            ExprP recv = std::move(cm->obj);
            const std::string helper = "hot::" + cm->name;
            expr(recv);
            exprs(c.args);
            c.callee = raw(helper, pos);
            c.args.insert(c.args.begin(), std::move(recv));
            return;
        }
        std::vector<char> forms = native_arg_forms(c);
        for (size_t i = 0; i < forms.size(); ++i)
            if (UnaryExpr* m = amp_marker(*c.args[i]))
            { // "&x" to a known native "T*" or "T**": the form wraps the operand, else the raw address stays
                if (forms[i] != 'p' && forms[i] != 'o' && forms[i] != 'P')
                    forms[i] = 0;
                else
                    c.args[i] = std::move(m->operand);
            }
        // HOT-159: a value object has no owner. Only a native "B*" or "B&" of a known form takes it.
        // A method of a container or an optional ("hs.emplace_back(f)") has no native key: its element can be an owner.
        const auto* cm = std::get_if<MemberExpr>(&c.callee->v);
        const bool holder = cm && cm->obj && !std::holds_alternative<ThisExpr>(cm->obj->v)
            && !std::holds_alternative<BaseExpr>(cm->obj->v) && !class_named(object_type(type_of(*cm->obj)))
            && !iface_named(type_of(*cm->obj)) && !type_of(*cm->obj).empty();
        for (size_t i = 0; i < forms.size(); ++i)
            if (holder && !forms[i] && c.args[i] && is_value_ref(*c.args[i]) && is_value_object(type_of(*c.args[i])))
                forms[i] = 'E';
        for (size_t i = 0; i < forms.size(); ++i)
            if (forms[i] == 'E' && (forms[i] = 0, true))
                error(pos_of(*c.args[i]), "a value object goes to a native function only as a 'B*' or 'B&' parameter of "
                                          "its class or a base: this parameter can take an owner");
        unwrap_native_args(c);
        expr(c.callee);
        exprs(c.args);
        for (size_t i = 0; i < forms.size(); ++i)
        {
            if (!forms[i])
                continue;
            const uint32_t pos = pos_of(*c.args[i]);
            CallExpr w;
            w.pos = pos;
            w.callee = raw(forms[i] == 's' ? std::string("hot::span_as")
                    : forms[i] == 'd'      ? head(StdTypes::Data)
                    : forms[i] == 'p'      ? "hot::as_ptr"
                    : forms[i] == 'P'      ? "&hot::deref"
                    : forms[i] == 'R'      ? "hot::deref"
                    : forms[i] == 'o'      ? "hot::as_out_ptr"
                                           : "hot::as_ref",
                pos);
            w.args.push_back(std::move(c.args[i]));
            c.args[i] = make_expr(std::move(w));
        }
    }

    // True when "shorter" is the end of "longer" after a "::".
    static bool scope_suffix(const std::string& longer, const std::string& shorter)
    {
        return longer.size() > shorter.size() + 2
            && longer.compare(longer.size() - shorter.size(), shorter.size(), shorter) == 0
            && longer.compare(longer.size() - shorter.size() - 2, 2, "::") == 0;
    }

    // The type text of the script side or of a native parameter without "const", "&" and space, in
    // the canonical C++ spelling. "T?" loses the "?".
    std::string bare_type(std::string t, bool native) const
    {
        const auto trim = [&t]
        {
            while (!t.empty() && (t.back() == '&' || t.back() == ' ' || t.back() == '\t'))
                t.pop_back();
        };
        trim();
        if (!native && !t.empty() && t.back() == '?')
            t.pop_back();
        trim();
        if (t.compare(0, 6, "const ") == 0)
            t.erase(0, 6);
        std::string out;
        for (char ch : t)
            out += ch == '.' ? std::string("::") : std::string(1, ch);
        std::string r;
        for (char ch : canonical_type(out, nullptr, native))
            if (ch != ' ' && ch != '\t')
                r += ch;
        return r;
    }

    // True when a native parameter of the spelling "p" takes a "T" ("from" is the bare type of the
    // argument) without a change: the same type, a number for a number, a string for a string view.
    // A non-const "T&" does not take it: the call needs an lvalue. The scope of a name can differ
    // ("Vector3" and "Urho3D::Vector3").
    bool native_takes(const std::string& p, const std::string& from) const
    {
        std::string t = p;
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t'))
            t.pop_back();
        const bool ref = !t.empty() && t.back() == '&' && !(t.size() > 1 && t[t.size() - 2] == '&');
        if (ref && t.compare(0, 6, "const ") != 0)
            return false;
        const std::string to = bare_type(t, true);
        if (to.empty() || from.empty())
            return false;
        if (to == from || scope_suffix(to, from) || scope_suffix(from, to))
            return true;
        if (!number_target(from).empty() && !number_target(to).empty())
            return true;
        const auto tail = [](const std::string& n) { return n.substr(n.rfind("::") == std::string::npos ? 0 : n.rfind("::") + 2); };
        return tail(from) == "string" && tail(to) == "string_view";
    }

    // The parameter types "A..." of a function object type "ns.function<R(A...)>" (std, ea or eastl),
    // else empty. A name after a type, as in "ea.string address", is dropped.
    static std::vector<std::string> function_params(const std::string& type)
    {
        std::vector<std::string> out;
        std::string t;
        for (size_t i = type.compare(0, 6, "const ") == 0 ? 6 : 0; i < type.size(); ++i)
            t += type[i];
        while (!t.empty() && (t.back() == '&' || t.back() == ' '))
            t.pop_back();
        const size_t lt = t.find('<');
        if (lt == std::string::npos || t.back() != '>')
            return out;
        const std::string head = t.substr(0, lt);
        if (head.size() < 8 || head.compare(head.size() - 8, 8, "function") != 0
            || (head.size() > 8 && head[head.size() - 9] != '.' && head[head.size() - 9] != ':'))
            return out;
        int angle = 0;
        size_t open = std::string::npos;
        for (size_t i = lt + 1; i < t.size() && open == std::string::npos; ++i)
            if (t[i] == '<')
                ++angle;
            else if (t[i] == '>')
                --angle;
            else if (t[i] == '(' && angle == 0)
                open = i;
        if (open == std::string::npos)
            return out;
        int depth = 0;
        std::string cur;
        const auto flush = [&]
        {
            while (!cur.empty() && cur.back() == ' ')
                cur.pop_back();
            // A last word that is a plain name after a type: the parameter name.
            const size_t sp = cur.rfind(' ');
            if (sp != std::string::npos && sp + 1 < cur.size())
            {
                const std::string last = cur.substr(sp + 1), first = cur.substr(0, sp);
                const bool word = std::all_of(last.begin(), last.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; });
                if (word && first != "const" && first != "ref" && first != "in" && first != "out")
                    cur = first;
            }
            if (!cur.empty())
                out.push_back(cur);
            cur.clear();
        };
        for (size_t i = open + 1; i < t.size(); ++i)
        {
            const char ch = t[i];
            if (depth == 0 && (ch == ')' || ch == ','))
            {
                flush();
                if (ch == ')')
                    break;
                continue;
            }
            depth += ch == '<' || ch == '(' ? 1 : ch == '>' || ch == ')' ? -1 : 0;
            if (ch != ' ' || !cur.empty())
                cur += ch;
        }
        return out;
    }

    // The implicit unwrap (07-null-safety) of the arguments of a call that has no script
    // parameters. A "std.function<R(A...)>" callee converts each argument to its "A". For a native
    // callee, an argument of the known type "T?" unwraps when an overload takes a "T" at this place
    // and no overload takes an optional there. A pack place counts only after a string parameter.
    void unwrap_native_args(CallExpr& c)
    {
        if (!c.callee)
            return;
        if (const std::vector<std::string> ps = function_params(type_of(*c.callee)); !ps.empty())
        {
            for (size_t i = 0; i < c.args.size() && i < ps.size(); ++i)
                coerce(c.args[i], ps[i]);
            return;
        }
        if (!cx.native_key || !cx.native_overloads
            || std::none_of(c.args.begin(), c.args.end(),
                [&](const ExprP& a) { return a && !amp_marker(*a) && is_value_optional(type_of(*a)); }))
            return;
        const std::string key = cx.native_key(c);
        if (key.empty())
            return;
        const std::vector<std::vector<std::string>> overloads = cx.native_overloads(key, c.args.size());
        const auto string_like = [](const std::string& p)
        {
            std::string l;
            for (char ch : p)
                l += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return l.find("string") != std::string::npos || l.find("char *") != std::string::npos
                || l.find("char*") != std::string::npos;
        };
        for (size_t i = 0; i < c.args.size(); ++i)
        {
            if (!c.args[i] || amp_marker(*c.args[i]) || !is_value_optional(type_of(*c.args[i])))
                continue;
            const std::string from = bare_type(type_of(*c.args[i]), false);
            bool takes = false, keeps = false;
            for (std::vector<std::string> ps : overloads)
            {
                const bool pack = !ps.empty() && ps.back() == "+";
                if (pack)
                    ps.pop_back();
                if (i < ps.size() && ps[i].find("...") == std::string::npos)
                {
                    if (ps[i].find("optional<") != std::string::npos)
                        keeps = true;
                    else if (native_takes(ps[i], from))
                        takes = true;
                }
                else if (pack && std::any_of(ps.begin(), ps.begin() + std::min(i, ps.size()), string_like))
                {
                    takes = true;
                }
            }
            if (takes && !keeps)
                implicit_unwrap(c.args[i]);
        }
    }

    // For each argument of the native call: 'p' (hot::as_ptr), 'r' (hot::as_ref) or 0 (keep). An
    // argument converts when its script type is a handle type T, the form of the parameter is
    // "T*" or "T&" and all overloads of the native function agree (hook "native_carrier").
    // A value lvalue of type T converts with 'p' when the parameter is "T*" or "const T*" (not
    // "const S*" of a scalar S: native code can read past one element, so that is an error).
    // A local of type "T*" converts with 'o' when the parameter is "T**" (an out-pointer).
    // Only an argument with a known type that is a name, a member access or (for a value) an
    // index converts.
    std::vector<char> native_arg_forms(const CallExpr& c)
    {
        std::vector<char> forms(c.args.size(), 0);
        if (!cx.native_key || !cx.native_carrier || !cx.types)
            return forms;
        const std::string key = cx.native_key(c);
        if (key.empty())
            return forms;
        for (size_t i = 0; i < c.args.size(); ++i)
        {
            const Expr* a = c.args[i].get();
            if (!a)
                continue;
            // The marker "&x" is the explicit form: the operand decides, as for the implicit form.
            const bool marked = amp_marker(*a) != nullptr;
            if (marked)
                a = amp_marker(*a)->operand.get();
            const bool value_form = std::holds_alternative<IndexExpr>(a->v);
            if (!(std::holds_alternative<NameExpr>(a->v) || std::holds_alternative<MemberExpr>(a->v) || value_form))
                continue;
            const std::string t = type_of(*a);
            if (t.empty())
                continue;
            // HOT-159: a value object to a native "B*" or "B&" in each overload: the object, as for "C foo;"
            // in C++. Any other parameter (a pack, a value, an "&&") can take an owner: 'E', an error.
            if (is_value_object(t))
            {
                char form = 0;
                for (const std::vector<std::string>& ps : cx.native_overloads(key, c.args.size()))
                {
                    std::string p = i < ps.size() && ps[i] != "+" ? ps[i] : std::string();
                    while (!p.empty() && (p.back() == ' ' || static_cast<unsigned char>(p.back()) < 0x20))
                        p.pop_back();
                    const char f = p.empty() || (p.size() > 1 && p.compare(p.size() - 2, 2, "&&") == 0) ? 'E'
                        : p.back() == '*'                                                        ? 'P'
                        : p.back() == '&'                                                        ? 'R'
                                                                                                 : 'E';
                    form = form && form != f ? 'E' : f;
                }
                forms[i] = form ? form : 'E';
                continue;
            }
            const std::string r = cx.native_carrier(key, i, c.args.size());
            // A "T[N]" to a native "T*" or "const T*" parameter: the pointer to the first element.
            if (const auto ai = array_of(*a); ai && ai->size >= 0 && r.size() > 2 && (r[0] == 'v' || r[0] == 'x') && r[1] == ':')
            {
                // The element tree gives the C++ name: a builtin "int" is "int32_t", like the native key.
                const std::optional<ast::TypeRef> et = elem_tree(ai->tree);
                if (!et || et->kind != ast::TypeRef::Kind::Name || !et->marks.empty() || et->has_args || et->handle
                    || !et->words.empty())
                    continue;
                const char* builtin = et->path.size() == 1 ? builtin_cpp_name(et->path[0]) : nullptr;
                const std::string core = builtin ? builtin : ast::type_name(*et);
                const std::string want = r.substr(2);
                if (core == want || scope_suffix(want, core) || scope_suffix(core, want))
                    forms[i] = 'd';
                continue;
            }
            // A value lvalue to a native "T*" or "const T*" parameter of the same type: "hot::as_ptr(x)".
            if (r.size() > 2 && (r[0] == 'v' || r[0] == 'x') && r[1] == ':')
            {
                std::string core;
                for (char ch : canonical_type(t))
                    if (ch != ' ' && ch != '\t')
                        core += ch;
                const std::string want = r.substr(2);
                // The parameter spelling and the script type can differ in the scope: libclang spells a
                // parameter of a class in a namespace without the namespace ("Variant *"), and the
                // script type has it ("Urho3D::Variant"). One name can end with the other after "::".
                if (!core.empty() && core[0] != '$' && !is_optional(t) && !cx.types->is_handle(t)
                    && (core == want || scope_suffix(want, core) || scope_suffix(core, want)))
                {
                    if (r[0] == 'x')
                        error(pos_of(*a),
                            "a native parameter 'const " + want + "*' takes a data pointer: native code can read past one '"
                                + want + "'. Use an array type such as '" + want
                                + "[]' or a C++ helper that takes the value");
                    else
                        forms[i] = 'p';
                }
                continue;
            }
            // A local of type "T*" to a native "T**" parameter: "hot::as_out_ptr(x)".
            if (r.size() > 2 && r[0] == 'o' && r[1] == ':')
            {
                std::string core;
                for (char ch : canonical_type(t))
                    if (ch != ' ' && ch != '\t')
                        core += ch;
                const std::string want = r.substr(2);
                const std::string* local = simple_name(*a);
                if ((core == want || scope_suffix(want, core) || scope_suffix(core, want)) && local
                    && cx.locals.count(*local))
                    forms[i] = 'o';
                else if (!marked && !core.empty() && core.find('*') != std::string::npos)
                    error(pos_of(*a),
                        "a native out-pointer parameter '" + want + "*' needs a local variable of type '" + want
                            + "'. Declare 'T* p = null;' and pass 'p'");
                continue;
            }
            if (value_form)
                continue;
            // A view to a native span parameter (gap G22): "hot::span_as".
            if (r == "s:" && t.size() > 2 && t.compare(t.size() - 2, 2, "[]") == 0)
            {
                forms[i] = 's';
                continue;
            }
            if (r.size() > 2 && r[1] == ':' && (r[0] == 'p' || r[0] == 'r') && r.compare(2, std::string::npos, t) == 0
                && cx.types->is_handle(t))
                forms[i] = r[0];
        }
        return forms;
    }

    // True when "base.name(args)" with this number of arguments can only be a pure native method.
    // The pass has no argument types. A pure F(int) next to a concrete F(string) passes here and traps at run time.
    // "base" is the name of the base of "base<A>": then only the virtuals of that base count.
    bool abstract_base_call(const std::string& name, size_t argc, const std::string& base = {}) const
    {
        static const std::map<std::string, std::set<size_t>> none;
        auto of = [&](const auto& by_base, const auto& all) -> const std::map<std::string, std::set<size_t>>&
        {
            if (base.empty())
                return all;
            const auto it = by_base.find(base);
            return it == by_base.end() ? none : it->second;
        };
        const auto& abs = of(cx.base_abstract, cx.abstract_natives);
        const auto& con = of(cx.base_concrete, cx.concrete_natives);
        const auto a = abs.find(name);
        if (a == abs.end() || !a->second.count(argc))
            return false;
        const auto c = con.find(name);
        return c == con.end() || !c->second.count(argc);
    }

    // A plain "base.M" with a member named M in two native bases does not select one (design 10).
    // Reports the error and gives true.
    bool ambiguous_base(const BaseExpr& b, const std::string& name)
    {
        if (!b.type.empty() || parent_of(*cx.cls))
            return false;
        std::vector<std::string> owners;
        for (const auto& [base, names] : cx.base_members)
            if (names.count(name))
                owners.push_back(base);
        if (owners.size() < 2)
            return false;
        error(b.pos, "'base." + name + "' is ambiguous: the bases '" + owners[0] + "' and '" + owners[1] + "' have '"
                + name + "'; write 'base<" + owners[0] + ">." + name + "()'");
        return true;
    }

    // The base that "base<A>" names: "A", or the first base for a plain "base". Empty when "A" is
    // not a C++ base of the class (no error here: the member access reports it).
    std::string base_of(const BaseExpr& b) const
    {
        if (b.type.empty())
            return cx.cls->base;
        const std::string a = render(b.type);
        const auto& ifs = cx.cls->interfaces;
        return a == cx.cls->base || std::find(ifs.begin(), ifs.end(), a) != ifs.end() ? a : std::string();
    }

    // "new C(args)" of a script class. The constructors that take this number of arguments are
    // the candidates (the pass has no argument types). If all candidates are private or
    // protected and the code cannot use them, this is an error. A class with no constructor has
    // a public default constructor.
    void check_ctor_access(const NewExpr& n)
    {
        const ClassDef* d = class_named(n.type);
        if (!d || d->ctors.empty())
            return;
        bool any = false, usable = false;
        Access first = Access::Public;
        for (const Ctor& c : d->ctors)
        {
            size_t required = 0;
            for (const Param& p : c.params)
                if (!p.def)
                    ++required;
            if (n.args.size() < required || n.args.size() > c.params.size())
                continue;
            if (!any)
                first = c.access;
            any = true;
            usable = usable || can_access(c.access, *d);
        }
        if (any && !usable)
            check_access(first, *d, "the constructor", n.pos);
    }

    // new T(args). The type model gives the callee: a handle, a value or a raw type.
    void new_expr(ExprP& e, NewExpr& n)
    {
        const uint32_t pos = n.pos;
        amp_args(n.args);
        drop_handle_mark(n.type);
        const std::string type = n.type; // "n" is gone after "e" gets a new node
        const bool implicit = n.implicit;
        if (cx.script_interfaces.count(n.type))
        {
            error(pos, "cannot create an instance of the interface '" + n.type + "'");
            return;
        }
        if (cx.script_classes.count(n.type))
        {
            if (!cx.new_classes.count(n.type))
            {
                error(pos, "class '" + n.type + "' must come before the class that builds it with 'new'");
                return;
            }
            if (const ClassDef* ad = class_named(n.type); ad && ad->is_abstract)
            {
                error(pos, "cannot create an instance of the abstract class '" + n.type + "'");
                return;
            }
            check_ctor_access(n);
            CallExpr c;
            c.pos = pos;
            c.args = std::move(n.args);
            // One constructor takes this number of arguments: its parameter types direct the
            // arguments. A "null" for a "[weak] T" parameter becomes an empty weak_ptr.
            if (const ClassDef* d = class_named(type))
            {
                const Ctor* only = nullptr;
                size_t found = 0;
                for (const Ctor& k : d->ctors)
                {
                    size_t required = 0;
                    for (const Param& p : k.params)
                        if (!p.def)
                            ++required;
                    if (c.args.size() >= required && c.args.size() <= k.params.size())
                        only = &k, ++found;
                }
                if (found == 1)
                    coerce_args(c, only->params, 0);
            }
            exprs(c.args);
            if (cx.types && cx.types->is_script_value(n.type))
            {
                // A struct: "new Stats(args)" is the value "Stats(args)" (design 7.10.1).
                c.callee = raw(n.type, pos);
                e = make_expr(std::move(c));
                return;
            }
            // A script class is a handle (design 7.10.1): "H(Name__new(args))". A std::shared_ptr
            // handle uses "H(Name__new_shared(args))": one block for the shell and the control block.
            // make_shared_shell gives a std::shared_ptr. Another shared pointer
            // uses "H(Name__new(args))".
            const std::string h = cx.types ? cx.types->cpp_storage("$" + type, TypeModel::StorageUse::Local) : type;
            const bool shared = h.rfind("std::shared_ptr<", 0) == 0;

            // Another handle owns the shell before the body runs: "Name__new_as<H>(args)".
            const bool owned = !shared && cx.types && h != type;
            c.callee = raw(owned ? n.type + "__new_as<" + h + ">" : n.type + (shared ? "__new_shared" : "__new"), pos);
            e = make_expr(std::move(c));
            if (cx.types)
            {
                if (h != type && !owned)
                {
                    CallExpr w;
                    w.pos = pos;
                    w.callee = raw(h, pos);
                    w.args.push_back(std::move(e));
                    e = make_expr(std::move(w));
                }
            }
            return;
        }
        exprs(n.args);
        TypeModel::Callee callee{n.type, false};
        if (cx.types)
            callee = cx.types->make_callee(n.type);
        const bool pure_value = !cx.types || !cx.types->is_handle(type); // a plain native value has no handle
        CallExpr c;
        c.pos = pos;
        if (!callee.wrap_new)
        {
            // A template type ("std.vector<$C>") maps its arguments as a declaration does.
            if (callee.text == n.type && n.type_tree.has_args && cx.types)
                callee.text = cpp_type(n.type, TypeModel::StorageUse::Local, pos);
            c.callee = raw(callee.text, pos);
            c.args = std::move(n.args);
        }
        else
        {
            CallExpr inner;
            inner.pos = pos;
            inner.callee = raw("new " + n.type, pos);
            inner.args = std::move(n.args);
            c.callee = raw(callee.text, pos);
            c.args.push_back(make_expr(std::move(inner)));
        }
        e = make_expr(std::move(c));
        if (implicit && !pure_value)
        { // "T a;": the lambda asserts a constructor without arguments, in the code of the script
            BinaryExpr b;
            b.op = ",";
            b.pos = pos;
            b.lhs = raw("[] { static_assert(std::is_default_constructible_v<" + type + "> || std::is_abstract_v<" + type + ">, \"hot: no default constructor\"); }()", pos);
            b.rhs = std::move(e);
            ParenExpr p;
            p.pos = pos;
            p.inner = make_expr(std::move(b));
            e = make_expr(std::move(p));
        }
    }

    // Wraps an object in "hot::deref(...)". The helper gives a reference for a pointer and
    // for a reference. So the member access after it is the same for both.
    void deref(ExprP& obj)
    {
        const uint32_t pos = pos_of(*obj);
        CallExpr c;
        c.pos = pos;
        c.callee = raw("hot::deref", pos);
        c.args.push_back(std::move(obj));
        obj = make_expr(std::move(c));
    }

    // The array form of an expression, from its type tree. Null: not known or not an array.
    std::optional<RCtx::ArrayInfo> array_of(const Expr& e) const
    {
        const std::optional<ast::TypeRef> t = tree_of(e);
        return t ? array_info(*t) : std::nullopt;
    }

    // The element tree of an array tree: the argument of a vector, else the tree without its last mark.
    static std::optional<ast::TypeRef> elem_tree(const ast::TypeRef& t)
    {
        if (!array_info(t))
            return std::nullopt;
        if (t.marks.empty())
            return t.args[0];
        ast::TypeRef e = t;
        // "T[2][3]" is two arrays of three (design 05): the element drops the first size of the last run.
        size_t first = e.marks.size() - 1;
        while (first > 0 && e.marks.back().fixed() && e.marks[first - 1].fixed())
            --first;
        e.marks.erase(e.marks.begin() + static_cast<std::ptrdiff_t>(first));
        e.mode = ast::ParamMode::Plain;
        e.name.clear();
        return e;
    }

    // Null: the range has no tree (a native call), so the library of the element is not known.
    std::optional<bool> std_get_range(const Expr& range) const
    {
        if (const std::string* n = simple_name(range); n && cx.locals.count(*n))
        {
            const auto it = cx.std_get_locals.find(*n);
            return it != cx.std_get_locals.end() ? std::optional<bool>(it->second) : std::nullopt;
        }
        const std::optional<ast::TypeRef> t = tree_of(range);
        return t ? std::optional<bool>(std_get_tree(*t)) : std::nullopt;
    }

    // The tree of the field "name" of the script class of the type text "owner".
    std::optional<ast::TypeRef> field_tree(const std::string& owner, const std::string& name) const
    {
        const ClassDef* c = class_named(object_type(owner));
        const Field* f = c ? find_field(*c, name) : nullptr;
        // A "var" field has the type of its initializer: no tree.
        return f && !f->type_tree.empty() && f->type_tree.path != std::vector<std::string>{"var"}
            ? std::optional<ast::TypeRef>(f->type_tree)
            : std::nullopt;
    }

    // The type tree of an expression before its lowering: a local, a field, a member, an element, a
    // call of a script method, or "new T[n]". Empty: not known.
    std::optional<ast::TypeRef> tree_of(const Expr& e) const
    {
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner ? tree_of(*p->inner) : std::nullopt;
        if (const auto* nw = std::get_if<NewExpr>(&e.v))
            return nw->array ? std::optional<ast::TypeRef>(nw->type_tree) : std::nullopt;
        if (const auto* ix = std::get_if<IndexExpr>(&e.v))
        {
            const std::optional<ast::TypeRef> t = ix->obj ? tree_of(*ix->obj) : std::nullopt;
            return t ? elem_tree(*t) : std::nullopt;
        }
        if (const std::string* n = simple_name(e))
        {
            if (const RCtx::ArrayInfo* a = array_named(*n))
                return a->tree;
            return !cx.locals.count(*n) && cx.allow_this && cx.cls ? field_tree(cx.cls->name, *n) : std::nullopt;
        }
        if (const MemberExpr* m = this_member(e))
            return cx.allow_this && cx.cls ? field_tree(cx.cls->name, m->name) : std::nullopt;
        if (const auto* m = std::get_if<MemberExpr>(&e.v); m && m->obj && !m->safe)
            return field_tree(type_of(*m->obj), m->name);
        if (const auto* nm = std::get_if<NameExpr>(&e.v); nm && nm->parts.size() >= 2)
            return field_tree(type_of(NameExprView(*nm, nm->parts.size() - 1)), nm->parts.back());
        if (const auto* c = std::get_if<CallExpr>(&e.v); c && c->callee)
        {
            const ClassDef* owner = nullptr;
            std::string fn;
            if (const std::string* n = simple_name(*c->callee))
                owner = cx.cls, fn = *n;
            else if (const auto* cm = std::get_if<MemberExpr>(&c->callee->v); cm && cm->obj && !cm->safe)
                owner = class_named(object_type(type_of(*cm->obj))), fn = cm->name;
            const Method* m = owner ? find_fn(*owner, fn) : nullptr;
            return m && !m->ret_tree.empty() ? std::optional<ast::TypeRef>(m->ret_tree) : std::nullopt;
        }
        return std::nullopt;
    }

    const RCtx::ArrayInfo* array_named(const std::string& name) const
    {
        const bool local = cx.locals.count(name);
        const std::string* n = &name;
        if (!local && !cx.allow_this)
            return nullptr;
        const auto& map = local ? cx.array_locals : cx.array_fields;
        const auto it = map.find(*n);
        return it == map.end() ? nullptr : &it->second;
    }

    void member(ExprP& e, MemberExpr& m)
    {
        const bool target = std::exchange(weak_target, false);
        // "e.Message" of a catch variable of std::exception type is what() (design 08).
        if (m.name == "Message")
            if (const std::string* v = simple_name(*m.obj))
                if (auto it = cx.local_type.find(*v); it != cx.local_type.end() && it->second == head(StdTypes::Exception))
                {
                    e = raw("hot::exception_message(" + *v + ")", m.pos);
                    return;
                }
        if (e && group_outside_call(*e, m.pos))
            return;
        if (m.name.find('<') != std::string::npos)
        {
            plain_class_marks(m.name);
            // The body of a lambda is a generic C++ lambda: the object is a dependent expression.
            if (in_lambda || in_safe_lambda)
                m.name = "template " + m.name;
        }
        const uint32_t obj_pos = pos_of(*m.obj);
        if (const InterfaceDef* idef = iface_named(type_of(*m.obj)))
        {
            error(m.name_pos ? m.name_pos : obj_pos,
                "'" + m.name + "' is not a call of a method of the interface '" + idef->name
                    + "': an interface has methods only");
            return;
        }
        if (cx.in_default && (std::holds_alternative<ThisExpr>(m.obj->v) || std::holds_alternative<BaseExpr>(m.obj->v)))
        {
            error(obj_pos, kDefaultBan);
            return;
        }
        if (cx.in_static && std::holds_alternative<BaseExpr>(m.obj->v))
        {
            error(obj_pos, cx.in_free_fn ? "'base' is not allowed in a free function"
                                         : "'base' is not allowed in a static method");
            return;
        }
        // "Length" of a "T[N]", a vector ("T[]") or a span: hot::length. The type tree of the receiver decides.
        if (m.name == "Length" && !m.safe && array_of(*m.obj))
        {
            const std::string* n = simple_name(*m.obj);
            const bool opt = n && safe_opt_arrays.count(*n);
            expr(m.obj);
            if (opt)
                deref(m.obj);
            e = call_of("hot::length", args_of(std::move(m.obj)), obj_pos); // "m" is gone now
            return;
        }
        if (std::holds_alternative<ThisExpr>(m.obj->v))
        {
            const ClassDef* prop_owner = nullptr;
            if (cx.in_static)
            {
                no_this_error(obj_pos);
            }
            else if (cx.cls && find_prop(*cx.cls, m.name, &prop_owner))
            {
                e = prop_read({m.name, nullptr, prop_owner}, obj_pos); // "m" is gone now
            }
            else if (!cx.allow_this)
            {
                error(obj_pos, "'this' is not allowed in a field initializer");
            }
            else if (cx.field_type.count(m.name))
            {
                const ClassDef* owner = nullptr;
                if (const Field* f = find_field(*cx.cls, m.name, &owner))
                    check_member(f->access, *owner, m.name, m.name_pos ? m.name_pos : obj_pos);
                const bool weak = !target && weak_field_of(*cx.cls, m.name);
                e = raw_named("__st->", m.name, obj_pos, m.name_pos); // "m" is gone now
                if (weak)
                    lock(e);
            }
            else if (cx.fns.count(m.name))
            {
                error(obj_pos, "script function '" + m.name + "' must be called");
                e = raw_named("", cx.cls->name + "__" + m.name, obj_pos, m.name_pos);
            }
            else
            {
                e = raw_named("__self->", m.name, obj_pos, m.name_pos);
            }
            return;
        }
        if (const auto* be = std::get_if<BaseExpr>(&m.obj->v))
        {
            const std::string sel = base_of(*be);
            if (!be->type.empty() && sel.empty())
            {
                const std::string a = render(be->type);
                const auto& sif = cx.cls->script_ifaces;
                if (std::find(sif.begin(), sif.end(), a) != sif.end())
                    error(obj_pos, "cannot call the abstract method '" + m.name + "' through 'base<" + a
                            + ">': an interface method has no body");
                else
                    error(obj_pos, "'" + a + "' is not a base of '" + cx.cls->name + "'");
                return;
            }
            if (cx.cls->base.empty())
            {
                error(obj_pos, "'base' needs a base class: '" + cx.cls->name + "' has none");
                return;
            }
            if (ambiguous_base(*be, m.name))
                return;
            const auto abs = cx.base_abstract.find(sel);
            const auto con = cx.base_concrete.find(sel);
            if (be->type.empty() ? cx.abstract_natives.count(m.name) && !cx.concrete_natives.count(m.name)
                                 : abs != cx.base_abstract.end() && abs->second.count(m.name)
                                       && (con == cx.base_concrete.end() || !con->second.count(m.name)))
            {
                error(obj_pos, "cannot call the abstract method '" + m.name + "' through 'base'");
                return;
            }
            if (!be->type.empty() && !parent_of(*cx.cls))
            {
                const auto pr = cx.base_protected.find(sel);
                const bool prot = sel == cx.cls->base && pr != cx.base_protected.end() && pr->second.count(m.name);
                e = raw(prot ? "__self->__hot_base_" + m.name : "__self->" + sel + "::" + m.name, obj_pos);
                return;
            }
            // With a script parent, the member is a member of the native base of the root.
            if (parent_of(*cx.cls))
            {
                if (cx.native_base.empty())
                {
                    error(obj_pos,
                        "'base." + m.name + "' needs a native base: the classes of '" + cx.cls->name + "' have none");
                    return;
                }
                auto iv = cx.interface_virtuals.find(m.name);
                e = raw("__self->" + (iv == cx.interface_virtuals.end() ? cx.native_base : iv->second) + "::" + m.name,
                    obj_pos);
                return;
            }
            auto iv = cx.interface_virtuals.find(m.name);
            // A protected native virtual: only the shell can call it. The shell has a public forwarder.
            if (cx.protected_natives.count(m.name) && iv == cx.interface_virtuals.end())
            {
                e = raw("__self->__hot_base_" + m.name, obj_pos);
                return;
            }
            e = raw(
                "__self->" + (iv == cx.interface_virtuals.end() ? cx.cls->base : iv->second) + "::" + m.name, obj_pos);
            return;
        }
        // "obj.P", "obj.f": the type of obj decides. Without a type, P is a property of the
        // current class (the old rule). "." on a handle "T?" checks the outer level, then the handle.
        if (is_handle_optional(type_of(*m.obj)))
            implicit_unwrap(m.obj);
        const std::string t = type_of(*m.obj);
        const ClassDef* td = class_named(t);
        const ClassDef* d = td ? td : prop_class(t); // nullptr for a known native type
        const ClassDef* prop_owner = nullptr;
        if (d && find_prop(*d, m.name, &prop_owner))
        {
            e = prop_read({m.name, &m.obj, prop_owner, d}, obj_pos); // "m" is gone now
            return;
        }
        if (td)
        {
            const ClassDef* owner = nullptr;
            if (const Field* f = find_field(*td, m.name, &owner))
                check_member(f->access, *owner, m.name, m.name_pos ? m.name_pos : obj_pos, td);
        }
        if (td && !td->is_value)
        {
            if (find_field(*d, m.name))
            { // a field of a script object behind a handle
                if (cx.convert_hook)
                    error(m.name_pos ? m.name_pos : obj_pos, "a 'convert_' hook cannot use the field '" + m.name
                            + "' of a script object: the object can have the old layout. Use only the argument, "
                              "or do this in 'onReload'");
                const bool weak = weak_field_of(*d, m.name);
                expr(m.obj);
                const ClassDef* fowner = nullptr;
                find_field(*d, m.name, &fowner);
                // A field of a class of an import: the owner unit has the state (hot::field).
                if (fowner && !fowner->foreign_unit.empty())
                    e = raw(fowner->name + "__fld_" + m.name + "(" + shell_text(*d, print(*m.obj)) + ")", obj_pos);
                else
                    e = raw(cx.aot_optimized ? shell_text(*d, print(*m.obj)) + "->" + m.name
                                             : "state_of(" + shell_text(*d, print(*m.obj)) + ")->" + m.name,
                        obj_pos);
                if (weak && !target)
                    lock(e);
                return;
            }
            if (find_fn(*d, m.name))
            {
                error(obj_pos, "script function '" + m.name + "' must be called");
                return;
            }
            if (const ClassDef* so = nullptr; find_static(*d, m.name, &so))
            {
                error(m.name_pos ? m.name_pos : obj_pos, static_hint(*so, m.name));
                return;
            }
        }
        // A "[weak]" field of a script struct: "hot::lock(hot::deref(s).w)".
        const bool weak_value = td && td->is_value && weak_field_of(*td, m.name) && !target;
        expr(m.obj);
        deref(m.obj); // an empty std::optional throws hot::NullReference, as a null handle does
        if (weak_value)
            lock(e);
    }

    // True while the pass lowers the body of a lambda.
    bool in_lambda = false;
    // The code is in the generic lambda of hot::safe_access: the receiver is a dependent expression.
    bool in_safe_lambda = false;

    // The state of the places where C++ does not allow "co_await". A catch handler is one. The
    // body of a finally block and the right side of "??" are lambdas in the C++ code.
    int catch_depth = 0;
    int lazy_depth = 0;
    void check_await(uint32_t pos)
    {
        if (catch_depth > 0)
            error(pos, "'await' is not supported inside a 'catch' block yet");
        else if (fin.inside)
            error(pos, "'await' is not supported inside a 'finally' block yet");
        else if (lazy_depth > 0)
            error(pos, "'await' cannot be used inside this expression yet");
    }

    void lambda(ExprP& e, LambdaExpr& l)
    {
        if (!cx.allow_this && !cx.in_static)
        {
            error(l.pos, "a lambda is not allowed in a field initializer");
            return;
        }
        if (cx.cls && cx.cls->is_value)
        {
            error(l.pos, "a lambda is not allowed in a struct: a value can move");
            return;
        }
        const ScopeSave scope(cx); // a parameter can hide a "[weak]" name of the function
        cx.plain_locals.clear(); // a capture lives in the closure, which can be in an old object
        for (const Param& p : l.params)
        {
            // An empty type is "auto". Only a parameter without a name is an error.
            if (p.name.empty())
                error(l.pos, "a lambda parameter needs a name");
            declare(p.name, l.cpp_params && !p.script_type.empty() ? p.script_type : p.type);
            if (p.value)
                cx.value_locals.insert(p.name); // a bare script class parameter holds a box
        }
        if (cx.types && !l.cpp_params)
            for (Param& p : l.params)
                if (!p.type.empty())
                    p.type = cpp_type(p.type, TypeModel::StorageUse::LambdaParam, l.pos);
        // A "return" in a lambda leaves only the lambda. So it is correct in a finally block.
        const FinallyState outer = fin;
        const std::string outer_ret = std::exchange(cx.ret_type, std::string());
        const bool outer_ret_value = std::exchange(cx.ret_value, false);
        fin = {};
        // A lambda captures by value. A write needs a shared cell (G06): a plain local or parameter
        // of the function gets one. Another name (a loop variable, a binding) cannot.
        for (const std::string& n : l.assigns)
            if (cx.locals.count(n) && !cx.cell_locals.count(n))
                error(l.pos, "the lambda writes '" + n + "', and '" + n + "' cannot be a shared cell. "
                             "Only a local or a plain parameter of a function can. Copy the value into a local before the lambda");
        const bool outer_lambda = std::exchange(in_lambda, true);
        key_stack.push_back(l.key);
        block(l.body);
        key_stack.pop_back();
        in_lambda = outer_lambda;
        std::set<std::string> param_names;
        for (const Param& p : l.params)
            param_names.insert(p.name);
        const std::string body_text = text_of(l.body);
        l.captures = binding_captures(bindings, body_text, false, param_names);
        // The lambda captures the cell "__cell_x" by value and binds "x" to it again. So the
        // lambda does not copy the value of "x".
        for (auto it = cx.cell_locals.rbegin(); it != cx.cell_locals.rend(); ++it)
            if (!binding_captures({*it}, body_text, false, param_names).empty())
                l.body.stmts.insert(l.body.stmts.begin(),
                    make_stmt(RawStmt{"[[maybe_unused]] auto& " + *it + " = *__cell_" + *it + ";", 0}));
        fin = outer;
        cx.ret_type = outer_ret;
        cx.ret_value = outer_ret_value;
        // The lambda captures by value. "self" is a pointer to the shell. The state pointer
        // is read again inside, so a lambda never keeps the pointer to a block.
        // A static method has no "__self", so its lambda has no state pointer.
        // The state pointer is only for a body that uses the object: a body that does not use it can run after the owner died.
        lambda_uses_owner = !binding_captures({"__self", "__st"}, body_text, false, param_names).empty();
        if (cx.allow_this && cx.cls && (lambda_uses_owner || !cx.lambda_tags))
            l.body.stmts.insert(
                l.body.stmts.begin(), make_stmt(RawStmt{cx.aot_optimized ? "HOT_NODEBUG_LOCAL auto* __st = __self;"
                                               : "HOT_NODEBUG_LOCAL auto* __st = state_of(__self);",
                    0}));
        // A closure body counts its frame for the recursion limit, as a method does (shell.h).
        if (!cx.in_dtor)
            l.body.stmts.insert(l.body.stmts.begin(), make_stmt(RawStmt{"HOT_NODEBUG_LOCAL hot::detail::FrameGuard __hot_frame;", 0}));
        const uint32_t pos = l.pos;
        CallExpr c;
        c.pos = pos;
        if (cx.lambda_tags)
        {
            box_lambda(c, l, param_names);
            c.args.push_back(std::move(e));
            e = make_expr(std::move(c));
            return;
        }
        c.callee = raw("hot::make_closure", pos);
        c.args.push_back(raw("GEN", 0));
        c.args.push_back(raw("&hot_live", 0));
        c.args.push_back(raw("\"" + cx.where + " lambda\"", 0));
        c.args.push_back(std::move(e));
        e = make_expr(std::move(c));
    }

    // The box form of a lambda (hot/runtime/lambda.h):
    //   hot::make_lambda_deduced<__LamTag_N>(GEN, hot::caps(a, b), [](auto& __c, P p) { ... })
    // The body lambda has no capture, so its code can change at a reload while the runtime keeps
    // the capture tuple. The tuple holds a copy of each outer name that the body uses: a local, a
    // parameter, a binding, the cell "__cell_x" of a shared local and "__self". The body binds
    // each name to its tuple element, then runs the old body in an inner block. So a local of
    // the body can hide a captured name. The tag struct holds the key, the alias keys and the
    // capture names. A lambda with an "auto" parameter has no signature of its own:
    // hot::make_lambda_deferred waits for the target type.
    bool lambda_uses_owner = false; // set by the lowering of a lambda for box_lambda
    void box_lambda(CallExpr& c, LambdaExpr& l, const std::set<std::string>& param_names)
    {
        std::set<std::string> scope;
        for (const std::string& n : cx.locals)
            if (!cx.cell_locals.count(n))
                scope.insert(n);
        for (const std::string& n : bindings)
            scope.insert(n);
        for (const std::string& n : cx.cell_locals)
            scope.insert("__cell_" + n);
        const bool has_self = cx.allow_this && cx.cls;
        // The lambda of a class object holds a weak reference to the owner (hot::OwnerCap): a call
        // after the owner died is a stale call. A value class has no handle: it keeps the raw pointer.
        const bool owner_cap = has_self && !cx.cls->is_value;
        // A class with a custom weak handle (a "weak_handle" stub) gives that weak type: the runtime
        // makes the weak handle from the raw pointer when the handle has such a constructor.
        // The shell is the type in the lambda body: the text names "Class_Shell". The std::weak_ptr form
        // has no constructor from a raw pointer: the plain capture does the same with its base.
        std::string owner_weak_type = owner_cap && cx.types ? cx.types->weak_storage(cx.cls->name) : std::string();
        if (owner_weak_type.find("weak_ptr<") != std::string::npos)
            owner_weak_type.clear();
        if (const size_t at = owner_weak_type.find("<" + cx.cls->name + ">"); at != std::string::npos)
            owner_weak_type.replace(at, cx.cls->name.size() + 2, "<" + cx.cls->name + "_Shell>");
        const std::string owner_weak = owner_weak_type.empty() ? std::string() : "<" + owner_weak_type + ">";
        std::vector<std::string> names;
        const std::string text = text_of(l.body);
        const bool uses_self = has_self && lambda_uses_owner;
        // A struct value can move or die: the lambda would keep a pointer to a dead value.
        if (uses_self && cx.cls->is_value)
            error(l.pos, "a lambda in a method of a struct cannot use 'this'. Copy the members into locals first");
        // The owner slot is always the first capture: a later edit that first uses 'this' keeps the layout.
        if (owner_cap || uses_self)
            names.push_back("__self");
        for (const std::string& n : scope)
            if (n != "__self" && !param_names.count(n) && !binding_captures({n}, text, false, param_names).empty())
                names.push_back(n);
        for (const std::string& n : names)
            if (cx.value_locals.count(n))
                error(c.pos,
                    "an implicit copy of a class value is not valid: the lambda captures '" + n
                        + "' by copy. Capture a handle ('T') or a reference ('T*')");
        if (!names.empty())
        {
            BlockStmt inner = std::move(l.body);
            l.body = BlockStmt{};
            l.body.pos = inner.pos;
            l.body.end_pos = inner.end_pos;
            // The capture block is the std::tuple of the runtime (hot::caps): a literal std::get.
            for (size_t i = 0; i < names.size(); ++i)
                l.body.stmts.push_back(make_stmt(RawStmt{
                    names[i] == "__self" && owner_cap
                        ? "[[maybe_unused]] auto* __self = std::get<" + std::to_string(i) + ">(__c).raw;"
                        : "[[maybe_unused]] auto& " + names[i] + " = std::get<" + std::to_string(i) + ">(__c);",
                    0}));
            l.body.stmts.push_back(make_stmt(std::move(inner)));
        }
        l.boxed = true;
        l.captures.clear();
        auto quote = [](const std::string& t)
        {
            std::string r = "\"";
            for (char ch : t)
            {
                if (ch == '\\' || ch == '"')
                    r += '\\';
                r += ch;
            }
            return r + "\"";
        };
        const std::string tag = "__LamTag_" + std::to_string(cx.lambda_tags->size());
        const std::string what = cx.where + " lambda";
        std::string t = "struct " + tag + " { ";
        t += "static constexpr const char* key = " + quote(l.key.empty() ? what + "#" + tag.substr(9) : l.key) + "; ";
        t += "static constexpr const char* what = " + quote(what) + "; ";
        if (owner_cap && !uses_self)
            t += "static constexpr bool owner_used = false; ";
        t += "static constexpr const char* names[] = {";
        for (const std::string& n : names)
            t += quote(n) + ", ";
        t += "nullptr}; ";
        t += "static constexpr const char* aliases[] = {";
        for (const std::string& a : l.alias_keys)
            t += quote(a) + ", ";
        t += "nullptr}; ";
        t += "static const uint32_t* live() { return &hot_live; } ";
        t += "static const char* layout() { return hot_lambda_layout; } }; ";
        cx.lambda_tags->push_back(std::move(t));
        bool deferred = false;
        for (const Param& p : l.params)
            deferred = deferred || p.type.empty();
        c.callee = raw(std::string(deferred ? "hot::make_lambda_deferred<" : "hot::make_lambda_deduced<") + tag + ">", c.pos);
        c.args.push_back(raw("GEN", 0));
        std::string caps = "hot::caps(";
        for (size_t i = 0; i < names.size(); ++i)
            caps += (i ? ", " : "")
                + (names[i] == "__self" && owner_cap ? "hot::owner_cap" + owner_weak + "(__self)" : names[i]);
        c.args.push_back(raw(caps + ")", 0));
    }

    // ---- method groups (doc/lambdas.md, "Method groups")
    // A method group names a script method without a call. "object" is "this", the name of a
    // local, or the class name of an unbound group. "obj" is the object expression of a bound
    // group on a local. "bad_object" is true when the object is another expression.
    struct Group
    {
        const Method* m = nullptr;
        const ClassDef* owner = nullptr;
        std::string object;
        std::string text; // the script text: "Hit", "this.Hit", "o.Hit", "Foo.Hit"
        bool unbound = false;
        bool bad_object = false;
    };

    // The instance method "n" of the class of the pass, when no local, field or property hides it.
    std::optional<Group> this_group(const std::string& n, const std::string& text) const
    {
        if (!cx.cls || cx.cls->is_value || cx.in_static || cx.locals.count(n) || !cx.fns.count(n)
            || is_script_member(n) || find_field(*cx.cls, n) || find_prop(*cx.cls, n))
            return std::nullopt;
        Group g;
        g.m = find_fn(*cx.cls, n, &g.owner);
        if (!g.m || g.m->is_static)
            return std::nullopt;
        g.object = "this";
        g.text = text;
        return g;
    }

    // The instance method "n" of the script class of the type text "t", when no field or
    // property of that name hides it.
    std::optional<Group> class_group(const std::string& t, const std::string& n) const
    {
        std::string type = t;
        while (!type.empty() && (type.back() == '?' || type.back() == '&'))
            type.pop_back();
        const ClassDef* d = class_named(type);
        if (!d || d->is_value || find_field(*d, n) || find_prop(*d, n))
            return std::nullopt;
        Group g;
        g.m = find_fn(*d, n, &g.owner);
        if (!g.m || g.m->is_static)
            return std::nullopt;
        return g;
    }

    std::optional<Group> group_of(const Expr& e) const
    {
        if (const auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (!n->template_args.empty() || n->parts.empty() || n->parts.size() > 2)
                return std::nullopt;
            if (n->parts.size() == 1)
                return this_group(n->parts[0], n->parts[0]);
            const std::string& head = n->parts[0];
            const std::string& name = n->parts[1];
            if (head == "this")
                return this_group(name, "this." + name);
            std::optional<Group> g;
            if (cx.locals.count(head))
            {
                g = class_group(type_of(NameExprView(*n, 1)), name);
                if (g)
                    g->object = head;
            }
            else if (!is_module_var(head) && !is_this_member(head) && class_named(head)
                && class_named(head)->name == head)
            {
                g = class_group(head, name);
                if (g)
                {
                    g->object = head;
                    g->unbound = true;
                }
            }
            else if (is_script_member(head))
            {
                g = class_group(type_of(NameExprView(*n, 1)), name);
                if (g)
                    g->bad_object = true;
            }
            if (g)
                g->text = head + "." + name;
            return g;
        }
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (!m->obj || m->safe || m->name.empty())
                return std::nullopt;
            if (std::holds_alternative<ThisExpr>(m->obj->v))
                return this_group(m->name, "this." + m->name);
            std::optional<Group> g = class_group(type_of(*m->obj), m->name);
            if (!g)
                return std::nullopt;
            const auto* on = std::get_if<NameExpr>(&m->obj->v);
            if (on && on->parts.size() == 1 && on->template_args.empty() && cx.locals.count(on->parts[0]))
                g->object = on->parts[0];
            else
                g->bad_object = true;
            g->text = (on ? print(*m->obj) : std::string("<object>")) + "." + m->name;
            return g;
        }
        return std::nullopt;
    }

    // The error for a group outside a call argument. True when "e" is a group.
    bool group_outside_call(const Expr& e, uint32_t pos)
    {
        if (callees.count(&e))
            return false;
        const std::optional<Group> g = group_of(e);
        if (!g)
            return false;
        error(pos, method_group_error(g->m->written_name()));
        return true;
    }

    // Each call argument that is a method group becomes its lowering form. A bound group
    // ("M", "this.M", "o.M") becomes the lambda "(P... a) => o.M(a...)" with the key
    // "m:<object>.<M>". An unbound group "C.M" of the class of the pass becomes a hot::MethodRef.
    void method_groups(CallExpr& c)
    {
        for (ExprP& a : c.args)
            method_group(a, true);
    }

    // The same for one expression. A bound group is also valid as an initializer, the right side of
    // an assignment and a return value ("arg" is false). An unbound group stays an error there.
    void method_group(ExprP& a, bool arg)
    {
        if (!a)
            return;
        const std::optional<Group> g = group_of(*a);
        if (!g || (!arg && g->unbound))
            return;
        const uint32_t pos = pos_of(*a);
        const std::string name = g->m->written_name();
        if (!g->m->src_name.empty())
        {
            error(pos, "ambiguous method group '" + name + "': the method has overloads. Write a lambda");
            return;
        }
        if (g->bad_object)
        {
            error(pos,
                "the method group '" + g->text + "' needs 'this' or a local as its object. Copy the object into a local");
            return;
        }
        if (g->unbound)
        {
            if (!cx.cls || g->owner != cx.cls || g->object != cx.cls->name)
            {
                error(pos, "the unbound method group '" + g->text + "' needs a method of the class '"
                               + (cx.cls ? cx.cls->name : std::string()) + "'");
                return;
            }
            if (!cx.method_ref)
            {
                error(pos, "the unbound method group '" + g->text + "' needs a class with a slot table");
                return;
            }
            a = raw(cx.method_ref(*g->m), pos);
            return;
        }
        a = bound_group(*g, pos);
    }

    // The lambda of a bound group. The parameters have the C++ types of the method. The body
    // calls the method with the normal lowering, so a virtual method dispatches.
    ExprP bound_group(const Group& g, uint32_t pos)
    {
        LambdaExpr l;
        l.pos = pos;
        l.cpp_params = true;
        CallExpr call;
        call.pos = pos;
        if (g.object == "this")
        {
            MemberExpr me;
            me.obj = make_expr(ThisExpr{pos});
            me.name = g.m->written_name();
            me.pos = pos;
            me.name_pos = pos;
            call.callee = make_expr(std::move(me));
        }
        else
        {
            NameExpr ne;
            ne.parts = {g.object, g.m->written_name()};
            ne.pos = pos;
            ne.last_pos = pos;
            ne.part_pos = {pos, pos};
            call.callee = make_expr(std::move(ne));
        }
        for (size_t i = 0; i < g.m->params.size(); ++i)
        {
            Param p = g.m->params[i];
            p.name = "__mg" + std::to_string(i);
            p.def = nullptr;
            l.params.push_back(p);
            NameExpr arg;
            arg.parts = {p.name};
            arg.pos = pos;
            arg.last_pos = pos;
            arg.part_pos = {pos};
            call.args.push_back(make_expr(std::move(arg)));
        }
        const bool is_void = g.m->script_ret.empty() || g.m->script_ret == "void";
        if (is_void)
            l.body.stmts.push_back(make_stmt(ExprStmt{make_expr(std::move(call)), pos}));
        else
        {
            ReturnStmt r;
            r.expr = make_expr(std::move(call));
            r.pos = pos;
            l.body.stmts.push_back(make_stmt(std::move(r)));
        }
        l.body.pos = pos;
        l.body.end_pos = pos;
        const std::string prefix = !key_stack.empty() ? key_stack.back() : cx.lambda_base;
        if (!prefix.empty())
            l.key = method_group_key(prefix, g.object, g.m->written_name(), group_seen);
        return make_expr(std::move(l));
    }

    // The template arguments that are expressions get the same lowering as other expressions.
    // The text changes only when the lowering changes an argument. So a type keeps its text.
    // The parser already wrote the type text with "::" for each scope.
    // The result has the lowered text of each argument that the lowering changed (a constant), else "".
    std::vector<std::string> targs(NameExpr& n)
    {
        if (!n.targ_parsed)
            return {};
        std::vector<std::string> before, lowered;
        for (const ExprP& a : n.targ_exprs)
            before.push_back(print(*a));
        exprs(n.targ_exprs);
        std::string after;
        bool changed = false;
        for (size_t i = 0; i < n.targ_exprs.size(); ++i)
        {
            const std::string t = print(*n.targ_exprs[i]);
            after += (i ? ", " : "") + t;
            lowered.push_back(t == before[i] ? std::string() : t);
            changed = changed || !lowered.back().empty();
        }
        if (!changed)
            return {};
        n.template_args = "<" + canonical_type(after) + ">";
        return lowered;
    }

    // The explicit template arguments of a native function template (gap G09): "obj.F<C>()",
    // "MakeShared<C>()". A script class "C" or "$C" there is the plain class "C". The native code
    // gives "C*" (or its smart pointer), and hot::handle_from_raw makes the handle "$C" of it.
    void plain_class_targs(NameExpr& n) const { plain_class_marks(n.template_args); }
    // The same for the text "F<$C>" of a member name (gap G24).
    void plain_class_marks(std::string& t) const
    {
        if (t.find('$') == std::string::npos || !cx.types)
            return;
        std::string out;
        for (size_t i = 0; i < t.size(); ++i)
        {
            if (t[i] == '$' && (i == 0 || !(std::isalnum(static_cast<unsigned char>(t[i - 1])) || t[i - 1] == '_')))
            {
                size_t j = i + 1;
                while (j < t.size() && (std::isalnum(static_cast<unsigned char>(t[j])) || t[j] == '_'))
                    ++j;
                if (j > i + 1 && cx.types->is_script_class(t.substr(i + 1, j - i - 1)))
                    continue; // drop the "$"
            }
            out += t[i];
        }
        t = out;
    }

    // The C++ of the template arguments, from the trees. The flip (surface_types.cpp) has made each
    // counted pointer the handle "$C", so a plain script class at the top is the class: "make_shared<C>".
    // "lowered" (targs()) has the text of each constant argument that the lowering changed: it stays.
    void handle_targs(NameExpr& n, const std::vector<std::string>& lowered = {})
    {
        if (!cx.types || n.template_args.empty() || n.parts.empty() || n.parts[0] == "hot")
            return;
        const std::string& last = n.parts.back();
        if (n.targ_trees.empty() || (!lowered.empty() && lowered.size() != n.targ_trees.size()))
        {
            n.template_args = cpp_type(last + n.template_args, TypeModel::StorageUse::Local, n.pos).substr(last.size());
            return;
        }
        std::string out;
        for (size_t i = 0; i < n.targ_trees.size(); ++i)
        {
            const TypeRef& a = n.targ_trees[i];
            if (!lowered.empty() && !lowered[i].empty())
            {
                out += (out.empty() ? "" : ", ") + canonical_type(lowered[i]);
                continue;
            }
            const bool cls = a.kind == TypeRef::Kind::Name && !a.handle && !a.value_box && !a.has_args && a.marks.empty()
                && a.words.empty() && cx.types->is_script_class(type_name(a));
            // A native class keeps its name as the argument of a template ("Find<Node>"), not its handle.
            const std::string t = cls ? std::string() : cpp_type(last + "<" + render(a) + ">", TypeModel::StorageUse::Local, n.pos);
            out += (out.empty() ? "" : ", ") + (cls ? type_name(a) : t.substr(last.size() + 1, t.size() - last.size() - 2));
        }
        n.template_args = "<" + out + ">";
    }

    // A bare name. A property of the class becomes a call of the getter.
    // True when the name is a module variable that no local hides.
    bool is_module_var(const std::string& n) const { return cx.module_vars.count(n) != 0 && cx.locals.count(n) == 0; }

    // True when a bare name is a member of the native base of the class. A local, a field, a
    // property and a script fn of the class (or of a script parent) hide it.
    bool native_member_name(const std::string& n) const
    {
        if (!cx.cls || cx.cls->is_value || !cx.native_members.count(n))
            return false;
        if (cx.locals.count(n) || cx.field_type.count(n) || cx.fns.count(n) || cx.props.count(n))
            return false;
        return !find_field(*cx.cls, n) && !find_prop(*cx.cls, n) && !find_fn(*cx.cls, n);
    }

    bool is_native_member(const std::string& n) const { return cx.allow_this && native_member_name(n); }

    // True when a bare name is a script member of "this": a field or a property of the class or
    // of a script parent. A local hides it. It wins over a module variable.
    bool is_script_member(const std::string& n) const
    {
        if (!cx.cls || cx.locals.count(n))
            return false;
        // The class of the module variables has them as fields. Here they are module variables.
        if (cx.in_module_init || cx.in_module_hook)
            return false;
        return cx.field_type.count(n) || find_field(*cx.cls, n) || find_prop(*cx.cls, n);
    }

    // True when a bare name is a member of "this": a script member, or a member of the native
    // base. A local hides it. A module variable wins over a native member only. This is true
    // also in a field initializer, where the use of "this" is an error.
    bool is_this_member(const std::string& n) const
    {
        if (is_script_member(n))
            return true;
        return !is_module_var(n) && native_member_name(n);
    }

    // The access to a module variable: "hot_mod()->name".
    ExprP module_ref(const std::string& n, uint32_t pos)
    {
        if (cx.foreign_vars.count(n)) // a variable of an imported module: the accessor of the importer
            return raw("hot_mv_" + n + "()", pos);
        if (cx.in_module_init && !cx.module_earlier.count(n))
            error(pos, "the module variable '" + n +
                           "' is not declared before this variable. An initializer of a module variable can use only "
                           "the module variables declared before it");
        if (cx.in_module_hook)
            error(pos,
                "the module variable '" + n
                    + "' cannot be used in a convert hook: the new module state is not complete yet");
        return raw_named("hot_mod()->", n, pos, 0); // the stale rule reads the name at "name_at"
    }

    static constexpr const char* kDefaultBan = "a default value cannot use a field, a parameter or 'this'";

    // In a default value: true when the first part of the name is a script member or a parameter.
    bool default_banned(const std::string& head) const
    {
        if (!cx.in_default)
            return false;
        if (cx.locals.count(head) || is_module_var(head) || cx.fns.count(head) || cx.field_type.count(head))
            return true;
        // A member of the native base (a static member too) is a member of the shell.
        if (cx.native_members.count(head))
            return true;
        return cx.cls && (find_field(*cx.cls, head) || find_prop(*cx.cls, head));
    }

    void name(ExprP& e, NameExpr& n)
    {
        const bool target = std::exchange(weak_target, false);
        // A read of a "[weak]" name locks it. The node of the name can change below, so the
        // flag comes first.
        if (n.parts.size() == 1 && n.template_args.empty())
        {
            if (!n.alive.empty())
            { // a raw pointer local after an operation that can free the object (alive_flow.h)
                n.emit_as = n.alive;
                return;
            }
            if (auto it = cx.path_names.find(n.parts[0]); it != cx.path_names.end())
            {
                n.emit_as = it->second;
                return;
            }
        }
        const bool weak = !target && n.parts.size() == 1 && n.template_args.empty() && weak_bare(n.parts[0]);
        name_inner(e, n);
        if (weak && e)
            lock(e);
    }

    void name_inner(ExprP& e, NameExpr& n)
    {
        if (!n.parts.empty() && default_banned(n.parts[0]))
        {
            error(n.pos, kDefaultBan);
            return;
        }
        if (e && group_outside_call(*e, n.pos))
            return;
        if (n.parts.size() == 1 || (n.parts.size() == 2 && n.parts[0] == "hot"))
            if (const std::string msg = old_exception_error(n.parts.back()); !msg.empty())
            {
                error(n.pos, msg);
                return;
            }
        const std::vector<std::string> lowered = targs(n);
        // A bare member template of the native base ("GetSubsystem<C>()") takes the plain class C,
        // as the form "this.GetSubsystem<C>()" does.
        if (n.parts.size() == 1 && is_native_member(n.parts[0]))
            plain_class_targs(n);
        else
            handle_targs(n, lowered);
        const bool bare = n.parts.size() == 1 && !cx.locals.count(n.parts[0]);
        // A function name that is not a call. A script function has no address (a reload replaces it).
        if ((bare && !is_this_member(n.parts[0]) && !is_module_var(n.parts[0]) && bare_function(n.parts[0]))
            || scope_static(n))
        {
            error(n.pos, "'" + n.parts.back() + "' is a function; call it, or write a lambda");
            return;
        }
        // A script member wins over a module variable. A module variable wins over a native member.
        if (bare && is_module_var(n.parts[0]) && !is_script_member(n.parts[0]))
        {
            e = module_ref(n.parts[0], n.pos);
            return;
        }
        if (std::optional<PropRef> r = prop_ref(*e))
        {
            e = prop_read(std::move(*r), n.pos);
            return;
        }
        // A bare member in a field initializer: there is no "this".
        if (bare && !cx.allow_this && !cx.in_default && is_this_member(n.parts[0]))
        {
            if (cx.in_static)
                needs_object_error(n.parts[0], n.pos);
            else
                error(n.pos, "'this' is not allowed in a field initializer");
            return;
        }
        if (bare)
        {
            // A bare field of a struct: its functions are free functions, "__st" is the object.
            // In a lambda, a field of a class reads "__st" too: the lambda must not capture "this".
            if (cx.cls && cx.allow_this && (cx.cls->is_value || in_lambda)
                && (cx.field_type.count(n.parts[0]) || find_field(*cx.cls, n.parts[0])))
            {
                e = raw_named("__st->", n.parts[0], n.pos, n.pos);
                return;
            }
            // A bare member of the native base: the member of the shell.
            if (is_native_member(n.parts[0]))
            {
                // The explicit template arguments of a native member template ("GetSubsystem<T>()") stay.
                plain_class_targs(n);
                // In a lambda body "__self" is a dependent expression: the call needs "template".
                const bool dependent = in_lambda && !n.template_args.empty();
                e = raw_named(dependent ? "__self->template " : "__self->", n.parts[0] + n.template_args, n.pos, n.pos);
                return;
            }
        }
        // A bare name of a field of a script parent: a private field of the parent is an error.
        if (cx.cls && cx.allow_this && !n.parts.empty() && !cx.locals.count(n.parts[0]))
        {
            const ClassDef* owner = nullptr;
            if (const Field* f = find_field(*cx.cls, n.parts[0], &owner))
                check_member(f->access, *owner, n.parts[0], n.pos);
        }
    }

    // A name with more than one part. If the first part is a local, the name is a member
    // chain: "a.b.c" becomes the node of "a.b.c" with MemberExpr. The lowering of it is
    // "hot::deref(hot::deref(a).b).c". Else it is a scope chain: the printer joins the
    // parts with "::". The change comes before the property rewrite, so "p.P" is "obj.P".
    void member_chain(ExprP& e)
    {
        auto* np = std::get_if<NameExpr>(&e->v);
        if (!np || np->parts.size() < 2)
            return;
        // A member of "this" is the head of "m.x": a field or a property of the class, or a
        // member of the native base. The member wins over a type or a namespace of that name.
        // A script member wins over a module variable. A module variable wins over a native member.
        const bool module_head = is_module_var(np->parts[0]) && !is_script_member(np->parts[0]);
        const bool this_head = !module_head && !cx.locals.count(np->parts[0]) && is_this_member(np->parts[0]);
        if (!module_head && !this_head && !cx.locals.count(np->parts[0]))
            return;
        NameExpr& n = *np;
        targs(n);
        plain_class_targs(n);
        const uint32_t pos = n.pos;
        NameExpr head;
        head.parts = {n.parts[0]};
        head.pos = pos;
        head.alive = n.alive;
        // A module variable head stays a name: type_of knows its type, and expr() gives module_ref.
        ExprP chain = make_expr(std::move(head));
        if (this_head)
            chain = make_expr(MemberExpr{make_expr(ThisExpr{pos}), n.parts[0], pos, pos});
        for (size_t i = 1; i < n.parts.size(); ++i)
        {
            std::string member_name = n.parts[i];
            if (i + 1 == n.parts.size())
                member_name += n.template_args;
            const uint32_t name_pos = i < n.part_pos.size() ? n.part_pos[i] : pos;
            chain = make_expr(MemberExpr{std::move(chain), std::move(member_name), pos, name_pos});
        }
        e = std::move(chain); // "n" is gone now
    }

    // True for the next expr() call when the value of the expression is not used: the
    // expression of a statement and a step of a for loop.
    bool discard_next = false;

    void expr(ExprP& e)
    {
        const bool discard = std::exchange(discard_next, false);
        const bool target = std::exchange(target_next, false);
        if (!e)
            return;
        check_value_loop_write(*e); // before the lowering changes the node
        if (type_api(e))
            return;
        if (auto* c = std::get_if<CallExpr>(&e->v); c && copy_write_call(*c))
            return;
        if (lifted_write(e, discard))
            return;
        member_chain(e);
        if (prop_write(e, discard))
            return;
        if (safe_expr(e))
            return;
        fold_literals(*e);
        Expr& x = *e;
        if (auto* n = std::get_if<ThisExpr>(&x.v))
        {
            if (cx.in_default)
                error(n->pos, kDefaultBan);
            else if (!cx.allow_this)
                no_this_error(n->pos);
            else if (cx.cls && cx.cls->is_value)
                e = raw("(*__self)", n->pos); // the object of a struct is a value, "__self" is its pointer
            else
                e = raw("__self", n->pos);
        }
        else if (auto* n2 = std::get_if<NullExpr>(&x.v))
        {
            e = raw("nullptr", n2->pos);
        }
        else if (auto* nm = std::get_if<NameExpr>(&x.v))
        {
            weak_target = target;
            name(e, *nm);
        }
        else if (auto* num = std::get_if<NumberExpr>(&x.v))
        {
            std::string bad;
            std::string changed; // MIGRATION-TEMP: remove after migration (the warning of a new literal type)
            const std::string before = num->text;
            num->text = rewrite_number(num->text, &bad, num->target, num->negative, num->direct, &changed);
            if (!bad.empty())
                error(num->pos, bad);
            else if (!changed.empty())
                warn_new_type(num->pos, before, changed.c_str(), "a literal gets its type from the context (rule 4)");
        }
        else if (auto* m = std::get_if<MemberExpr>(&x.v))
        {
            weak_target = target;
            member(e, *m);
        }
        else if (auto* c = std::get_if<CallExpr>(&x.v))
        {
            size_t clone_np = 0;
            if (const Expr* r = clone_recv(x, &clone_np))
            { // HOT-159: no built-in Clone exists (a value object cannot be copied)
                const auto* nm = clone_np ? std::get_if<NameExpr>(&r->v) : nullptr;
                std::string t = object_type(nm ? type_of(NameExprView(*nm, clone_np)) : type_of(*r));
                if (!t.empty() && t[0] == '$')
                    t.erase(0, 1);
                const ClassDef* d = class_named(t);
                if (d && !d->is_value && cx.types && !cx.types->value_object_shell(t).empty() && !find_fn(*d, "Clone"))
                    return error(pos_of(x), "the class '" + script_type_text(t) + "' has no built-in 'Clone': pass the object "
                            "itself, or write a 'Clone' method");
            }
            if (weak_get_call(e, *c))
                return;
            // "int(f)" and "static_cast<int>(f)" are casts too.
            std::string to = functional_int_cast(*c);
            if (!to.empty())
            {
                member_chain(c->args[0]);
                if (num_kind(*c->args[0]) != NumKind::Int)
                {
                    expr(c->args[0]);
                    CallExpr h;
                    h.pos = c->pos;
                    h.callee = raw("hot::float_to_int<" + canonical_type(to) + ">", c->pos);
                    h.args.push_back(std::move(c->args[0]));
                    e = make_expr(std::move(h));
                    return;
                }
            }
            hold_ref_args(*c);
            if (element_call(x))
                return lower_element_call(e, discard);
            cpp_attr_use(*c, discard);
            call(*c);
        }
        else if (auto* ix = std::get_if<IndexExpr>(&x.v))
        {
            if (ix->obj && op_on_handle(*ix->obj, "[]", 1, pos_of(*ix->obj)))
                return;
            if (const auto a = ix->obj && ix->index ? array_of(*ix->obj) : std::nullopt; a && a->size >= 0)
                if (ConstVal v; const_value(*ix->index, v, nullptr) && !v.real && (v.neg || v.mag >= static_cast<uint64_t>(a->size)))
                    error(pos_of(*ix->index), "the index " + std::string(v.neg ? "-" : "") + std::to_string(v.mag)
                            + " is out of range for '" + a->text + "'");
            if (ix->obj && !container_element_type(type_of(*ix->obj), true).empty())
                implicit_unwrap(ix->index); // the index of a sequence is a number
            // HOT-125: a floating index of a sequence (vector, array, deque) is the cast to an integer.
            if (ix->obj && ix->index && !container_element_type(type_of(*ix->obj), true).empty())
                narrow_implicit(ix->index, "int64_t");
            expr(ix->obj);
            expr(ix->index);
        }
        else if (auto* u = std::get_if<UnaryExpr>(&x.v))
        {
            if (!u->postfix && u->op == "&" && u->operand)
            {
                amp_expr(e, *u);
                return;
            }
            if (!u->postfix && (u->op == "-" || u->op == "+" || u->op == "~"))
                implicit_unwrap(u->operand);
            if (!u->postfix && u->op == "!")
                unwrap_bool_optional(u->operand);
            if (!u->postfix && u->op != "!" && u->operand
                && op_on_handle(*u->operand, u->op, 0, u->pos != 0 ? u->pos : pos_of(*u->operand)))
                return;
            if ((u->op == "++" || u->op == "--") && u->operand && safe_target(*u->operand))
            {
                error(pos_of(*u->operand), "'?.' cannot be the target of an assignment inside an expression");
                return;
            }
            if ((u->op == "++" || u->op == "--") && u->operand
                && op_index_target_error(*u->operand, u->pos != 0 ? u->pos : pos_of(*u->operand)))
                return;
            if ((u->op == "++" || u->op == "--") && u->operand
                && copy_write_target(*u->operand, false, pos_of(*u->operand)))
                return;
            if (u->postfix && u->op == "!" && u->operand)
            { // "x!": a checked unwrap with the message of the place (hot::nonnull)
                expr(u->operand);
                CallExpr c;
                c.pos = u->pos;
                c.callee = raw("hot::nonnull", u->pos);
                c.args.push_back(std::move(u->operand));
                c.args.push_back(raw(nonnull_message(*u), 0));
                e = make_expr(std::move(c));
                return;
            }
            if (u->op == "await" && !u->postfix)
            {
                check_await(u->pos);
                if (!in_lambda)
                    ++cx.co_keywords;
            }
            if (!u->postfix && cx.types && u->op.size() > 3 && u->op[0] == '(' && u->op[1] == '$' && u->op.back() == ')')
            { // "($C)h": the cast to the handle of "C", written with the C++ type of the handle
                const std::string h = cpp_type(u->op.substr(1, u->op.size() - 2), TypeModel::StorageUse::Local, u->pos);
                const std::string to = u->op.substr(2, u->op.size() - 3);
                std::string from = u->operand ? object_type(type_of(*u->operand)) : std::string();
                if (!from.empty() && from[0] == '$')
                    from.erase(0, 1);
                // A cast to the same type is the operand. An upcast cannot fail: "static_pointer_cast".
                // Every other cast is checked with the class record, as "as" is: a wrong class throws
                // hot::InvalidCast. A null handle stays null.
                bool upcast = false;
                for (const ClassDef* d = class_named(from); d && !upcast; d = class_named(d->base))
                    upcast = d->name == to;
                const bool same = !from.empty() && from == to;
                const bool checked = !upcast && !same && class_named(to) != nullptr;
                expr(u->operand);
                u->op = "(" + h + ")";
                static constexpr const char* sp = "std::shared_ptr<";
                if (h.rfind(sp, 0) == 0 && h.back() == '>')
                    { // a shared handle
                        CallExpr c;
                        c.pos = u->pos;
                        if (checked)
                        {
                            c.callee = raw("hot::cast_script<" + to + "_Shell>", u->pos);
                            c.args.push_back(std::move(u->operand));
                            c.args.push_back(raw("\"" + to + "\"", u->pos));
                        }
                        else if (same)
                        {
                            warn_same_cast(u->pos);
                            e = std::move(u->operand);
                            return;
                        }
                        else
                        {
                            c.callee = raw(std::string(sp, std::strlen(sp) - std::strlen("shared_ptr<")) + "static_pointer_cast<"
                                    + h.substr(std::strlen(sp), h.size() - std::strlen(sp) - 1) + ">", u->pos);
                            c.args.push_back(std::move(u->operand));
                        }
                        e = make_expr(std::move(c));
                        return;
                    }
                // Another handle (an intrusive pointer, or a raw pointer): the same checks, then the C cast.
                if (same)
                {
                    warn_same_cast(u->pos);
                    e = std::move(u->operand);
                    return;
                }
                if (checked)
                {
                    CallExpr c;
                    c.pos = u->pos;
                    c.callee = raw("hot::cast_script<" + to + "_Shell>", u->pos);
                    c.args.push_back(std::move(u->operand));
                    c.args.push_back(raw("\"" + to + "\"", u->pos));
                    u->operand = make_expr(std::move(c));
                }
                return;
            }
            if (!u->postfix && is_ptr_cast(u->op))
            { // "(T*)p": a cast that never throws (hot::cast_ptr)
                std::string accessor; // the member of a handle that gives the raw pointer ([raw_pointer], default "get")
                if (u->operand)
                {
                    std::string ft = type_of(*u->operand);
                    while (!ft.empty() && ft.back() == ' ')
                        ft.pop_back();
                    if (!ft.empty() && ft == u->op.substr(1, u->op.size() - 2))
                        warn_same_cast(u->pos);
                    std::string obj = object_type(ft);
                    if (!obj.empty() && obj[0] == '$')
                        obj.erase(0, 1);
                    // A pointer, also "T*&", has no accessor. A weak read is "hot::lock(w)": a strong handle.
                    const auto* nm = std::get_if<NameExpr>(&u->operand->v);
                    const bool ptr_ref = nm && nm->parts.size() == 1 && cx.locals.count(nm->parts[0]) != 0
                        && cx.ptr_ref_locals.count(nm->parts[0]) != 0;
                    if (cx.types && !obj.empty() && ft.find('*') == std::string::npos && !ptr_ref)
                        accessor = cx.types->raw_pointer_member(obj);
                }
                expr(u->operand);
                if (!accessor.empty())
                { // "(T*)h": the cast gets the raw pointer of the handle: a null handle gives nullptr
                    MemberExpr me;
                    me.pos = u->pos;
                    me.name_pos = u->pos;
                    me.name = accessor;
                    me.obj = std::move(u->operand);
                    CallExpr get;
                    get.pos = u->pos;
                    get.callee = make_expr(std::move(me));
                    u->operand = make_expr(std::move(get));
                }
                CallExpr c;
                c.pos = u->pos;
                c.callee = raw("hot::cast_ptr<" + u->op.substr(1, u->op.size() - 2) + ">", u->pos);
                c.args.push_back(std::move(u->operand));
                e = make_expr(std::move(c));
                return;
            }
            if (!u->postfix && u->operand && u->op.size() > 2 && u->op.front() == '(' && u->op.back() == ')')
            { // "(T)v" of a value of the type "T"
                std::string ft = type_of(*u->operand);
                while (!ft.empty() && ft.back() == ' ')
                    ft.pop_back();
                if (!ft.empty() && ft == u->op.substr(1, u->op.size() - 2))
                    warn_same_cast(u->pos);
            }
            if (!u->postfix && u->operand && is_int_cast(u->op))
            { // "(int)f": a float out of the range gives the nearest limit, NaN gives 0
                member_chain(u->operand);
                if (num_kind(*u->operand) != NumKind::Int)
                {
                    expr(u->operand);
                    CallExpr c;
                    c.pos = u->pos;
                    c.callee = raw("hot::float_to_int<" + canonical_type(u->op.substr(1, u->op.size() - 2)) + ">", u->pos);
                    c.args.push_back(std::move(u->operand));
                    e = make_expr(std::move(c));
                    return;
                }
            }
            if (checked_depth > 0 && !u->postfix && u->op == "-" && u->operand
                && !std::holds_alternative<NumberExpr>(u->operand->v))
            { // in a checked block "-x" throws OverflowException for the smallest value
                member_chain(u->operand);
                const NumKind k = num_kind(*u->operand);
                expr(u->operand);
                if (k != NumKind::Float && k != NumKind::Other)
                    e = call_of("hot::checked_neg", args_of(std::move(u->operand)), u->pos);
                return;
            }
            if (checked_depth > 0 && (u->op == "++" || u->op == "--") && u->operand)
            { // in a checked block "i++" is "i += 1": the helper throws OverflowException. A used "i++" gives the old value.
                member_chain(u->operand);
                const NumKind k = num_kind(*u->operand);
                expr(u->operand);
                if (k == NumKind::Unknown)
                { // an iterator has no "+= 1": the helper falls back to the plain "++" or "--"
                    const std::string name = std::string("hot::checked_") + (u->postfix && !discard ? "post_" : "")
                        + (u->op == "++" ? "inc" : "dec");
                    e = call_of(name, args_of(std::move(u->operand)), u->pos);
                }
                else if (k == NumKind::Int)
                {
                    const std::string name = std::string("hot::checked_") + (u->op == "++" ? "add" : "sub")
                        + (u->postfix && !discard ? "_post_assign" : "_assign");
                    e = call_of(name, args_of(std::move(u->operand), make_expr(NumberExpr{"1", u->pos})), u->pos);
                }
                return;
            }
            expr(u->operand);
        }
        else if (auto* b = std::get_if<BinaryExpr>(&x.v))
        {
            binary_expr(e, b);
        }
        else if (auto* t = std::get_if<TernaryExpr>(&x.v))
        {
            lit_neighbor(t->a.get(), t->b.get());
            lit_neighbor(t->b.get(), t->a.get());
            unwrap_bool_optional(t->cond);
            expr(t->cond);
            expr(t->a);
            expr(t->b);
        }
        else if (auto* p = std::get_if<ParenExpr>(&x.v))
        {
            expr(p->inner);
        }
        else if (auto* nw = std::get_if<NewExpr>(&x.v))
        {
            new_expr(e, *nw);
        }
        else if (auto* l = std::get_if<LambdaExpr>(&x.v))
        {
            lambda(e, *l);
        }
        else if (auto* tt = std::get_if<TypeTestExpr>(&x.v))
        {
            type_test(e, *tt);
        }
        else if (auto* ip = std::get_if<InterpExpr>(&x.v))
        {
            interp(e, *ip);
        }
        else if (auto* co = std::get_if<CollectionExpr>(&x.v))
        {
            if (!typed_collections.count(&x))
                error(co->pos, "a collection literal needs a declared type");
            // A literal inside a typed literal gets its type from the C++ braces.
            for (ExprP& a : co->elems)
                nested_collection(a);
            for (ExprP& a : co->values)
                nested_collection(a);
            exprs(co->elems);
            exprs(co->values);
        }
    }

    // The binary operator branch of expr(). "b" is the node of "e".
    void binary_expr(ExprP& e, BinaryExpr* b)
    {
        Expr& x = *e;
        if (b->lhs && b->rhs && unwrap_operator(b->op))
        {
            implicit_unwrap(b->lhs);
            implicit_unwrap(b->rhs);
        }
        if (b->lhs && b->rhs && (b->op == "&&" || b->op == "||"))
        {
            unwrap_bool_optional(b->lhs);
            unwrap_bool_optional(b->rhs);
        }
        if (b->op == "=" && b->lhs && b->rhs)
        {
            // A cast "(C)x" is a handle, never the storage of a value object.
            if (is_value_object(type_of(*b->lhs)) && !std::holds_alternative<UnaryExpr>(b->lhs->v))
                return value_object_assign(e, *b);
            else if (is_value_ref(*b->lhs))
                value_wrap(b->rhs, type_of(*b->lhs)); // the object is copied into the box
            else
            {
                coerce(b->rhs, type_of(*b->lhs));
                value_not_to_handle(b->rhs, type_of(*b->lhs));
            }
        }
        else if (b->lhs && b->rhs && b->op.size() == 2 && b->op[1] == '=' && std::strchr("+-*/", b->op[0]))
            narrow_compound(*b);
        if ((b->op == "==" || b->op == "!=") && b->lhs && b->rhs)
        { // "x == null" and "x != null" on a "T?" compare with the empty optional
            if (std::holds_alternative<NullExpr>(b->rhs->v) && is_optional(type_of(*b->lhs)))
                coerce(b->rhs, type_of(*b->lhs));
            else if (std::holds_alternative<NullExpr>(b->lhs->v) && is_optional(type_of(*b->rhs)))
                coerce(b->lhs, type_of(*b->rhs));
        }
        // "f == null" and "f != null" on a std.function: "!f" and "static_cast<bool>(f)".
        if ((b->op == "==" || b->op == "!=") && b->lhs && b->rhs)
        {
            ExprP* fn = nullptr;
            if (std::holds_alternative<NullExpr>(b->rhs->v) && is_function_expr(*b->lhs))
                fn = &b->lhs;
            else if (std::holds_alternative<NullExpr>(b->lhs->v) && is_function_expr(*b->rhs))
                fn = &b->rhs;
            if (fn)
            {
                const uint32_t pos = pos_of(**fn);
                expr(*fn);
                const std::string text = print(**fn);
                const bool plain =
                    text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:->")
                    == std::string::npos;
                e = raw(
                    b->op == "==" ? "!" + (plain ? text : "(" + text + ")") : "static_cast<bool>(" + text + ")", pos);
                return;
            }
        }
        if (b->lhs && b->rhs && op_on_handle(*b->lhs, b->op, 1, b->pos != 0 ? b->pos : pos_of(*b->lhs)))
            return;
        if (b->lhs && b->rhs && is_assign_op(b->op)
            && op_index_target_error(*b->lhs, b->pos != 0 ? b->pos : pos_of(*b->lhs)))
            return;
        if (b->lhs && b->rhs && op_compound_error(*b, b->pos != 0 ? b->pos : pos_of(*b->lhs)))
            return;
        if (b->lhs && b->rhs && op_rhs_error(x, *b, b->pos != 0 ? b->pos : pos_of(*b->lhs)))
            return;
        if ((b->op == "==" || b->op == "!=") && b->lhs && b->rhs && (is_value_ref(*b->lhs) || is_value_ref(*b->rhs))
            && !(op_use(x) && op_rhs_problem(*op_use(x), *b->rhs).empty()))
        {
            error(b->pos != 0 ? b->pos : pos_of(*b->lhs),
                "'" + b->op + "' is not valid for a value of a class: it is never null and it has no identity");
            return;
        }
        if ((b->op == "==" || b->op == "!=") && b->lhs && b->rhs
            && (iface_named(type_of(*b->lhs)) || iface_named(type_of(*b->rhs))))
        {
            iface_compare(e, *b);
            return;
        }
        if (is_assign_op(b->op) && b->lhs && safe_target(*b->lhs))
        {
            error(pos_of(*b->lhs), "'?.' cannot be the target of an assignment inside an expression");
            return;
        }
        if (is_assign_op(b->op) && b->lhs && copy_write_target(*b->lhs, false, pos_of(*b->lhs)))
            return;
        if (b->op == "??" && b->lhs && b->rhs
            && (is_value_object(type_of(*b->lhs)) || is_value_object(type_of(*b->rhs))))
        {
            error(b->pos, "a value object is never null: '?\?' does not apply to it");
            return;
        }
        if (b->op == "??" && b->lhs && b->rhs && std::holds_alternative<NullExpr>(b->rhs->v)
            && is_optional(type_of(*b->lhs)))
        { // "x ?? null" on a "T?" is "x": the empty optional adds nothing
            ExprP lhs = std::move(b->lhs);
            expr(lhs);
            e = std::move(lhs);
            return;
        }
        // "w = e" writes the weak handle "w": the target is not locked. "w = null" resets it.
        if (b->op == "=")
            method_group(b->rhs, false);
        if (b->op == "=" && b->lhs)
            member_chain(b->lhs);
        bool use_lit_add = false;
        if ((b->op == "+" || b->op == "-") && b->lhs && b->rhs)
        {
            member_chain(b->lhs);
            member_chain(b->rhs);
            if (!literal_sum(*b, use_lit_add))
                return;
        }
        const int widen = mixed_sign_operand(*b);
        // MIGRATION-TEMP: remove after migration (the text of the int with uint warning)
        const std::string widen_text = widen != 0 ? print(x) : std::string();
        if (b->lhs && b->rhs && b->op != "<<" && b->op != ">>" && b->op != "<<=" && b->op != ">>=" && b->op != "=")
        { // a literal takes the type of the other operand
            lit_neighbor(b->lhs.get(), b->rhs.get());
            lit_neighbor(b->rhs.get(), b->lhs.get());
        }
        const char* checked_name = checked_depth > 0 && b->lhs && b->rhs ? checked_helper(b->op) : nullptr;
        const bool div_op = (b->op == "/" || b->op == "%" || b->op == "/=" || b->op == "%=") && b->lhs && b->rhs;
        const bool shift_op = (b->op == "<<" || b->op == ">>" || b->op == "<<=" || b->op == ">>=") && b->lhs && b->rhs;
        if (div_op || shift_op || checked_name)
        { // the kinds need the form that the lowering of the name chain gives
            member_chain(b->lhs);
            member_chain(b->rhs);
        }
        const bool use_checked = checked_name && num_kind(*b->lhs) != NumKind::Float
            && num_kind(*b->lhs) != NumKind::Other && num_kind(*b->rhs) != NumKind::Float
            && num_kind(*b->rhs) != NumKind::Other;
        const bool use_div = div_op && div_checked(num_kind(*b->lhs), *b->rhs);
        const bool use_shift = shift_op && is_int_shift(num_kind(*b->lhs), *b->rhs);
        const bool weak_lhs = b->op == "=" && b->lhs && is_weak_handle(*b->lhs);
        const bool reset = weak_lhs && b->rhs && std::holds_alternative<NullExpr>(b->rhs->v);
        if (weak_lhs)
            reject_weak_new(b->rhs);
        if (b->lhs && is_assign_op(b->op))
        { // "Length" of an array is read-only
            const auto* nm = std::get_if<NameExpr>(&b->lhs->v);
            const auto* mm = std::get_if<MemberExpr>(&b->lhs->v);
            if ((nm && nm->parts.size() == 2 && nm->parts[1] == "Length" && array_named(nm->parts[0]))
                || (mm && mm->name == "Length" && mm->obj && array_of(*mm->obj)))
            {
                error(pos_of(*b->lhs),
                    "'Length' of an array is read-only: a fixed array has a constant length, and a vector changes it "
                    "with 'Resize' or 'Add'");
                return;
            }
        }
        target_next = weak_lhs;
        expr(b->lhs);
        if (reset)
        {
            const uint32_t reset_pos = b->pos;
            std::vector<ExprP> reset_args;
            reset_args.push_back(std::move(b->lhs));
            e = call_of("hot::reset_weak", std::move(reset_args), reset_pos);
            return;
        }
        // The right side of "??" is in a lambda: it cannot hold an "await".
        if (b->op == "??")
            ++lazy_depth;
        expr(b->rhs);
        if (b->op == "??")
            --lazy_depth;
        if (widen != 0)
        {
            ExprP& side = widen == 1 ? b->lhs : b->rhs;
            const uint32_t widen_pos = pos_of(*side);
            widen_operand(side);
            // MIGRATION-TEMP: remove after migration (the warning of the int with uint rule)
            warn_new_type(widen_pos, widen_text, "long", "int with uint gives long");
        }
        if (use_lit_add)
        {
            const uint32_t pos = b->pos != 0 ? b->pos : pos_of(*b->lhs);
            e = call_of("hot::lit_add", args_of(std::move(b->lhs), std::move(b->rhs)), pos);
            return;
        }
        // In a checked block "+", "-" and "*" call hot::checked_add, hot::checked_sub and hot::checked_mul. A
        // compound form passes the target by reference.
        if (use_checked)
        {
            const uint32_t pos = b->pos != 0 ? b->pos : pos_of(*b->lhs);
            const bool assign = b->op.back() == '=';
            e = target_call(
                std::string("hot::checked_") + checked_name, std::move(b->lhs), std::move(b->rhs), assign, pos);
            return;
        }
        // An integer "/" and "%" call the checked helper. A compound form passes the target by
        // reference, so the helper evaluates it one time.
        if (use_div)
        {
            const bool assign = b->op.back() == '=';
            const std::string name = std::string(checked_depth > 0 ? "checked_" : "")
                + (b->op[0] == '/' ? "div" : "mod") + (assign ? "_assign" : "");
            const uint32_t pos = b->pos != 0 ? b->pos : pos_of(*b->lhs);
            e = target_call("hot::" + name, std::move(b->lhs), std::move(b->rhs), assign, pos);
            return;
        }
        // The shifts do the same with hot::shl and hot::shr.
        if (use_shift)
        {
            const bool assign = b->op.back() == '=';
            const std::string name = std::string(b->op[0] == '<' ? "shl" : "shr") + (assign ? "_assign" : "");
            const uint32_t pos = b->pos != 0 ? b->pos : pos_of(*b->lhs);
            e = target_call("hot::" + name, std::move(b->lhs), std::move(b->rhs), assign, pos);
            return;
        }
        // "x ?? y" is a call of the runtime helper. The helper reads x one time. The
        // second argument is a lambda, so y runs only when x is false.
        if (b->op == "??" && b->lhs && b->rhs)
        {
            const uint32_t pos = b->pos != 0 ? b->pos : pos_of(*b->lhs);
            ExprP inner = make_expr(ParenExpr{std::move(b->rhs), 0});
            // A default value is not in a function, so its lambda has no capture. The lambda gives a
            // value (not a reference), so a temporary on the right side cannot dangle.
            const std::string open = cx.in_default
                ? std::string("[]() -> auto { return ")
                : "[&" + binding_captures(bindings, print(*inner), true) + "]() -> auto { return ";
            ExprP head = make_expr(UnaryExpr{open, std::move(inner), false, 0});
            ExprP lazy = make_expr(UnaryExpr{"; }", std::move(head), true, 0});
            e = call_of("hot::coalesce", args_of(std::move(b->lhs), std::move(lazy)), pos);
            return;
        }
    }

    void nested_collection(const ExprP& a)
    {
        if (a && std::holds_alternative<CollectionExpr>(a->v))
            typed_collections.insert(a.get());
    }

    // The name of the script enum that "x" has, or an empty text.
    std::string enum_type(const Expr& x) const
    {
        // A conditional or parentheses: both branches must have the same enum underlying type.
        if (auto* p = std::get_if<ParenExpr>(&x.v))
            return p->inner ? enum_type(*p->inner) : std::string();
        if (auto* tn = std::get_if<TernaryExpr>(&x.v))
        {
            if (!tn->a || !tn->b)
                return {};
            const std::string ua = enum_type(*tn->a);
            return ua == enum_type(*tn->b) ? ua : std::string();
        }
        std::string t = type_of(x);
        if (t.empty())
            if (auto* nm = std::get_if<NameExpr>(&x.v))
                if (nm->parts.size() == 2 && !cx.locals.count(nm->parts[0]) && !cx.field_type.count(nm->parts[0]))
                    t = nm->parts[0]; // Mode.Walk
        return cx.script_enums.count(t) ? t : std::string();
    }

    // A string with $"{...}" (design 7.3, DECISIONS item 10) becomes a call of std::format or
    // fmt::format. The literal parts become the format string: "{" and "}" are doubled and the
    // escape "\$" gives "$". A string with no argument stays a plain literal.
    void interp(ExprP& e, InterpExpr& n)
    {
        const uint32_t pos = n.pos;
        // A name-only hole ({x}, {x:.2f}) of a local, a parameter or a field stays in the text with
        // fmt: the argument is fmt::arg("x", x). A name that the lowering changes (a conversion, a
        // prefix) is an expression hole. known limit: std::format has no named arguments.
        // The Format entry gives the function. A lowering without a type model keeps format_lib.
        const std::string format_fn = cx.types || cx.format_lib != "fmt" ? head(StdTypes::Format)
                                                                         : "fmt::format"; // MIGRATION-TEMP: format_lib
        const bool named_ok = format_fn == "fmt::format";
        std::vector<std::string> hole(n.args.size()); // the name of a named hole, else empty
        for (size_t i = 0; i < n.args.size(); ++i)
        {
            std::string name;
            if (auto* nm = std::get_if<NameExpr>(&n.args[i]->v))
                if (nm->parts.size() == 1 && nm->template_args.empty() && (cx.locals.count(nm->parts[0]) || cx.field_type.count(nm->parts[0])))
                    name = nm->parts[0];
            implicit_unwrap(n.args[i]); // fmt cannot format a "T?"
            expr(n.args[i]);
            if (named_ok && !name.empty() && print(*n.args[i]) == name)
                hole[i] = name;
        }
        // fmt rejects a named hole together with an automatic "{}" hole. When a string has both
        // kinds, each expression hole gets a generated name that no hole of the string uses.
        const bool any_named = std::any_of(hole.begin(), hole.end(), [](const std::string& h) { return !h.empty(); });
        const bool any_positional = std::any_of(hole.begin(), hole.end(), [](const std::string& h) { return h.empty(); });
        if (any_named && any_positional)
        {
            const std::set<std::string> used(hole.begin(), hole.end());
            size_t next = 0;
            for (std::string& h : hole)
                while (h.empty())
                    if (std::string g = "_h" + std::to_string(next++); !used.count(g))
                        h = std::move(g);
        }
        const bool has_args = !n.args.empty();
        std::string f = "\"";
        for (size_t i = 0; i < n.lits.size(); ++i)
        {
            const std::string& t = n.lits[i];
            for (size_t k = 0; k < t.size(); ++k)
            {
                if (t[k] == '\\' && k + 1 < t.size())
                {
                    if (t[k + 1] != '$')
                        f += t[k];
                    f += t[k + 1];
                    ++k;
                }
                else if (has_args && (t[k] == '{' || t[k] == '}'))
                {
                    f += t[k];
                    f += t[k];
                }
                else
                {
                    f += t[k];
                }
            }
            if (i < n.args.size())
                f += "{" + hole[i] + (n.specs[i].empty() ? "" : ":" + n.specs[i]) + "}";
        }
        f += "\"";
        if (!has_args)
        {
            e = raw(std::move(f), pos);
            return;
        }
        if (cx.uses_format)
            *cx.uses_format = true;
        CallExpr c;
        c.pos = pos;
        c.callee = raw(format_fn, pos);
        c.args.push_back(raw(std::move(f), pos));
        // The positional arguments come first: "{}" counts the named arguments too. fmt takes one
        // named argument for each name.
        for (size_t i = 0; i < n.args.size(); ++i)
            if (hole[i].empty())
                c.args.push_back(std::move(n.args[i]));
        std::set<std::string> sent;
        for (size_t i = 0; i < n.args.size(); ++i)
            if (!hole[i].empty() && sent.insert(hole[i]).second)
                c.args.push_back(call_of("fmt::arg", args_of(raw("\"" + hole[i] + "\"", pos), std::move(n.args[i])), pos));
        e = make_expr(std::move(c));
    }

    // "obj is T" and "obj as T" (design 7.7). A script class T uses the class records:
    // "hot::is_script(obj, "T")" and "hot::as_script<T_Shell>(obj, "T")". A native type T uses
    // RTTI: "hot::is_native<T>(obj)" and "hot::as_native<T>(obj)" (dynamic_cast).
    void type_test(ExprP& e, TypeTestExpr& t)
    {
        const uint32_t pos = t.pos;
        const bool bare = t.type.compare(0, 1, "$") != 0;
        drop_handle_mark(t.type);
        const std::string type = t.type;
        if (!t.bind.empty())
            error(t.bind_pos, "a 'is T name' binding is allowed only at the start of an if or while condition");
        const ClassDef* d = class_named(type);
        if (d && d->is_value)
        {
            error(pos,
                std::string("'") + (t.is_as ? "as" : "is") + "' needs a class with a handle: '" + type
                    + "' is a struct");
            return;
        }
        if (d && bare)
        { // a bare script class is a box: the test needs the handle
            const std::string kw = t.is_as ? "as" : "is";
            error(pos, "'" + kw + " Value<" + type + ">' names a value; write '" + kw + " " + type + "'");
            return;
        }
        const std::string obj_type = object_type(type_of(*t.obj)); // before the lowering of the object
        const bool optional = is_optional(obj_type);
        const std::string value_type = optional ? obj_type.substr(0, obj_type.size() - 1) : obj_type;
        const bool from_iface = iface_named(value_type) != nullptr;
        expr(t.obj);
        CallExpr c;
        c.pos = pos;
        // The tests take a handle, not the optional of a "T?". An empty optional gives an empty handle.
        if (optional && (from_iface || is_handle_optional(obj_type)))
            t.obj = call_of("hot::handle_or_empty", args_of(std::move(t.obj)), pos);
        if (iface_named(type))
        { // "x is I" and "x as I" use the interface list of the class record
            c.callee = raw(t.is_as ? "hot::as_iface<" + type + "__iface>" : std::string("hot::is_iface"), pos);
            c.args.push_back(std::move(t.obj));
            c.args.push_back(raw("\"" + type + "\"", pos));
            e = make_expr(std::move(c));
            return;
        }
        if (d && from_iface && t.is_as && cx.types)
        { // "i as C": the class handle of the object behind the interface value
            c.callee = raw("hot::iface_as<" + cx.types->cpp_storage(handle_form(type), TypeModel::StorageUse::Local) + ", " + type + "_Shell>", pos);
            c.args.push_back(std::move(t.obj));
            c.args.push_back(raw("\"" + type + "\"", pos));
            e = make_expr(std::move(c));
            return;
        }
        if (d)
            c.callee = raw(t.is_as ? "hot::as_script<" + type + "_Shell>" : std::string("hot::is_script"), pos);
        else
            c.callee = raw((t.is_as ? "hot::as_native<" : "hot::is_native<") + type + ">", pos);
        c.args.push_back(std::move(t.obj));
        if (d)
            c.args.push_back(raw("\"" + type + "\"", pos));
        e = make_expr(std::move(c));
    }

    // "if (x is T g && rest)": the binding is the leftmost operand of the condition. The
    // lowering takes it out and gives the declaration "auto g = <x as T>;". The first operand
    // of the condition is then the name "g". This is a take of the first operand only.
    struct Binding
    {
        std::string name, type;
        uint32_t pos = 0, name_pos = 0;
        ExprP init;
    };
    static std::optional<Binding> take_binding(ExprP& cond)
    {
        ExprP* leaf = &cond;
        while (*leaf)
        {
            auto* b = std::get_if<BinaryExpr>(&(*leaf)->v);
            if (!b || b->op != "&&" || !b->lhs)
                break;
            leaf = &b->lhs;
        }
        auto* t = *leaf ? std::get_if<TypeTestExpr>(&(*leaf)->v) : nullptr;
        if (!t || t->is_as || t->bind.empty())
            return std::nullopt;
        Binding bd;
        bd.name = t->bind;
        bd.type = t->type;
        bd.pos = t->pos;
        bd.name_pos = t->bind_pos;
        bd.init = make_expr(TypeTestExpr{std::move(t->obj), t->type, true, t->pos});
        NameExpr nm;
        nm.parts.push_back(bd.name);
        nm.pos = nm.last_pos = t->bind_pos;
        *leaf = make_expr(std::move(nm)); // "t" is gone now
        return bd;
    }

    // The innermost "?." in the leftmost chain of the expression of a statement. The chain goes
    // down the callee of a call, the object of a member or an index, the operand of a postfix
    // operator and the left side of an assignment.
    static MemberExpr* find_safe(ExprP& root)
    {
        MemberExpr* found = nullptr;
        ExprP* cur = &root;
        while (cur && *cur)
        {
            ExprP* next = nullptr;
            Expr& x = **cur;
            if (auto* m = std::get_if<MemberExpr>(&x.v))
            {
                if (m->safe)
                    found = m;
                next = &m->obj;
            }
            else if (auto* c = std::get_if<CallExpr>(&x.v))
            {
                next = &c->callee;
            }
            else if (auto* ix = std::get_if<IndexExpr>(&x.v))
            {
                next = &ix->obj;
            }
            else if (auto* u = std::get_if<UnaryExpr>(&x.v))
            {
                if (u->postfix)
                    next = &u->operand;
            }
            else if (auto* b = std::get_if<BinaryExpr>(&x.v))
            {
                if (is_assign_op(b->op))
                    next = &b->lhs;
            }
            cur = next;
        }
        return found;
    }

    // True for the operator text of a cast to a builtin integer type other than bool: "(int)".
    bool is_int_cast(const std::string& op) const
    {
        if (op.size() < 3 || op.front() != '(' || op.back() != ')')
            return false;
        std::string t = op.substr(1, op.size() - 2);
        if (t.find_first_of("*&$?()[]<>:") != std::string::npos)
            return false;
        while (!t.empty() && t.back() == ' ')
            t.pop_back();
        if (t == "bool" || t == "float" || t == "double")
            return false;
        if (const char* cpp = builtin_cpp_name(t); cpp && std::string(cpp) == "bool")
            return false;
        return type_kind(t) == NumKind::Int;
    }

    // The integer type of the call "int(x)" or "static_cast<int>(x)", or empty for any other call.
    std::string functional_int_cast(const CallExpr& c) const
    {
        const auto* nm = c.callee ? std::get_if<NameExpr>(&c.callee->v) : nullptr;
        if (!nm || c.args.size() != 1 || !c.args[0] || nm->parts.size() != 1)
            return {};
        std::string to;
        if (nm->parts[0] == "static_cast" && nm->template_args.size() > 2 && nm->template_args.front() == '<'
            && nm->template_args.back() == '>')
            to = nm->template_args.substr(1, nm->template_args.size() - 2);
        else if (nm->template_args.empty())
            to = nm->parts[0];
        while (!to.empty() && to.front() == ' ')
            to.erase(0, 1);
        while (!to.empty() && to.back() == ' ')
            to.pop_back();
        return !to.empty() && is_int_cast("(" + to + ")") ? to : std::string();
    }

    // True for the operator text of a cast to a plain pointer type: "(T*)", not "(const T*)" and
    // not a handle, a reference or an optional.
    static bool is_ptr_cast(const std::string& op)
    {
        if (op.size() < 4 || op.front() != '(' || op.back() != ')' || op[op.size() - 2] != '*')
            return false;
        const std::string t = op.substr(1, op.size() - 2);
        if (t.find_first_of("$&?()[]") != std::string::npos || t.compare(0, 6, "const ") == 0
            || t.find(" const") != std::string::npos)
            return false;
        return true;
    }

    // True when the expression is "a?.b" or "a?.f(x)": a value that is not a place.
    // True when "x" has a "?." step in its chain: the value is a temporary, so a write is lost.
    static bool safe_target(const Expr& x) { return chain_safe(const_cast<Expr&>(x)) != nullptr; }

    // A new node for a name without template arguments.
    static ExprP copy_name(const NameExpr& n)
    {
        NameExpr c;
        c.parts = n.parts;
        c.pos = n.pos;
        c.last_pos = n.last_pos;
        return make_expr(std::move(c));
    }

    // True when the type is a counted pointer: a handle of a script class, or a type that the type
    // model holds as a handle (a native handle class). A "T*", a "ref T" and a container are not.
    // True for a written strong shared handle: "std.shared_ptr<T>" or the strong handle template of a
    // stub. A "unique_ptr" cannot be copied.
    bool strong_handle_text(const std::string& t) const
    {
        const size_t open = t.find('<');
        if (open == std::string::npos || t.back() != '>')
            return false;
        const size_t sep = t.find_last_of(".:", open);
        const std::string head = t.substr(sep == std::string::npos ? 0 : sep + 1, open - (sep == std::string::npos ? 0 : sep + 1));
        return head == "shared_ptr" || (cx.types && cx.types->handle_role(head, t.substr(open + 1, t.size() - open - 2)) == 's');
    }
    bool counted_text(const std::string& t) const
    {
        if (const ClassDef* c = class_named(t))
            return !c->is_value;
        return cx.types && cx.types->is_handle(t);
    }
    // True when the object "e" of a step needs a pin: a counted pointer that is not "this" and not a
    // local that the body never writes (design 06, "Pin").
    bool pin_object(const Expr& e) const
    {
        if (std::holds_alternative<ThisExpr>(e.v))
            return false;
        const auto* n = std::get_if<NameExpr>(&e.v);
        if (n && n->parts.size() == 1 && cx.const_locals.count(n->parts[0]))
            return false;
        // shortcut: a native base field has no type here ("this.held"), so it gets no pin; add the
        // native field types to RCtx when a game needs a borrow through one.
        // A value object is no counted pointer: the pin goes to the pointer before it (HOT-159).
        std::string t = place_type(e);
        if (is_handle_optional(t)) // a "C?" holds the same counted pointer as a "C"
            t.pop_back();
        return !is_value_object(t) && (counted_text(t) || strong_handle_text(t));
    }
    // Design 06, "Pin": a borrow of the place "e" through a counted pointer holds a strong copy of
    // the deepest such pointer for its scope. The copy goes into "pre" as "const auto <pin> = p;"
    // and "e" names the pin in its place, so the pointer is evaluated one time.
    void pin_place(ExprP& e, const std::string& name, std::vector<StmtP>& pre, uint32_t pos)
    {
        auto pin_name = [&] { return name.empty() ? "__pin" + std::to_string(safe_count++) : name + "__pin"; };
        std::string pin;
        ExprP sub;
        for (ExprP* at = &e; *at && !sub;)
        {
            ExprP* obj = nullptr;
            if (auto* p = std::get_if<ParenExpr>(&(*at)->v))
            {
                at = &p->inner;
                continue;
            }
            if (auto* m = std::get_if<MemberExpr>(&(*at)->v); m && !m->safe)
                obj = &m->obj;
            else if (auto* ix = std::get_if<IndexExpr>(&(*at)->v))
                obj = &ix->obj;
            else if (auto* c = std::get_if<CallExpr>(&(*at)->v); c && c->callee)
            {
                if (auto* cm = std::get_if<MemberExpr>(&c->callee->v); cm && !cm->safe)
                    obj = &cm->obj;
                else if (std::holds_alternative<NameExpr>(c->callee->v))
                { // "a.b.F()": the heads of the callee name are the objects
                    at = &c->callee;
                    continue;
                }
            }
            else if (auto* n = std::get_if<NameExpr>(&(*at)->v); n && n->template_args.empty())
            { // "a.b.c": the heads "a.b", then "a"
                for (size_t i = n->parts.size() - 1; i >= 1 && !sub; --i)
                {
                    Expr head = NameExprView(*n, i);
                    if (!pin_object(head))
                        continue;
                    NameExpr hn = std::move(std::get<NameExpr>(head.v));
                    hn.pos = n->pos;
                    sub = make_expr(std::move(hn));
                    n->parts.erase(n->parts.begin(), n->parts.begin() + static_cast<std::ptrdiff_t>(i));
                    n->parts.insert(n->parts.begin(), pin = pin_name());
                    if (n->part_pos.size() > i)
                        n->part_pos.erase(n->part_pos.begin() + 1, n->part_pos.begin() + static_cast<std::ptrdiff_t>(i));
                    else
                        n->part_pos.clear();
                }
            }
            if (!obj || !*obj)
                break;
            if (pin_object(**obj))
            {
                sub = std::move(*obj);
                NameExpr n;
                n.parts = {pin = pin_name()};
                n.pos = pos_of(*sub);
                *obj = make_expr(std::move(n));
            }
            at = obj;
        }
        if (!sub)
            return;
        const std::string t = place_type(*sub);
        const auto* bare = std::get_if<NameExpr>(&sub->v);
        const bool member = bare && bare->parts.size() == 1 && !cx.locals.count(bare->parts[0])
            && !is_module_var(bare->parts[0]) && is_this_member(bare->parts[0]);
        pin_texts[pin] = (member ? "this." : "") + script_text(*sub);
        VarDeclStmt c;
        c.name = pin;
        c.is_const = true;
        c.init = std::move(sub);
        c.pos = pos;
        expr(c.init);
        auto st = std::make_unique<Stmt>();
        st->v = std::move(c);
        pre.push_back(std::move(st));
        declare(pin, t);
    }

    // A script call "Set(g.V)" with a reference parameter: the callee can release "g". The argument
    // names a copy of the handle, "hot::held(g)", which lives to the end of the full expression.
    // shortcut: a native call and a constructor get no copy; add them when a script needs it.
    void hold_ref_args(CallExpr& c)
    {
        const auto* name = c.callee ? std::get_if<NameExpr>(&c.callee->v) : nullptr;
        const std::optional<NameExpr> written = name ? std::optional<NameExpr>(*name) : std::nullopt;
        const Method* fn = callee_method(c);
        if (written) // callee_method makes a chain of members of "a.b"
            c.callee = make_expr(NameExpr(*written));
        const auto by_ref = [](const auto& p) { return !p.type.empty() && p.type.back() == '&'; };
        const auto refs = fn ? std::count_if(fn->params.begin(), fn->params.end(), by_ref) : 0;
        for (size_t i = 0; fn && i < c.args.size() && i < fn->params.size(); ++i)
        {
            std::vector<StmtP> pre;
            if (!by_ref(fn->params[i]) || !c.args[i] || !weak_root(*c.args[i]).empty())
                continue;
            pin_place(c.args[i], std::string(), pre, c.pos);
            if (pre.empty())
                continue;
            const auto& pin = std::get<VarDeclStmt>(pre[0]->v);
            const auto* n = std::get_if<NameExpr>(&pin.init->v);
            // Only a by-value local holds the handle for the call. A "ref" local, a loop variable, a
            // parameter and a local that a lambda or another argument changes refer to a handle that can go.
            const bool local = n && n->parts.size() == 1 && refs == 1 && cx.plain_locals.count(n->parts[0])
                && !cx.path_names.count(n->parts[0]) && !cx.cell_locals.count(n->parts[0]);
            cx.path_names[pin.name] = local ? print(*pin.init) : "hot::held(" + print(*pin.init) + ")";
        }
    }

    // "enumerate" or "range" for a call of the global helper, else empty.
    std::string range_helper(const Expr& r) const
    {
        const auto* call = std::get_if<CallExpr>(&r.v);
        const auto* callee = call ? std::get_if<NameExpr>(&call->callee->v) : nullptr;
        if (!callee || !callee->template_args.empty())
            return std::string();
        const bool bare = callee->parts.size() == 1 && is_helper_name(callee->parts[0]);
        const bool scoped = callee->parts.size() == 2 && callee->parts[0] == "hot";
        if (!bare && !scoped)
            return std::string();
        const std::string& helper = callee->parts.back();
        return helper == "enumerate" || helper == "range" ? helper : std::string();
    }

    // A range with a simple root cannot move during the loop: a local, a parameter, a field of
    // "this". Other ranges are checked paths (foreach.h). A name of a checked path (a "ref" local,
    // a view of a named owner, a "ref" foreach variable) is a path too. A range that is a call is
    // evaluated one time.
    bool simple_range(const Expr& r) const
    {
        if (const auto* p = std::get_if<ParenExpr>(&r.v))
            return p->inner && simple_range(*p->inner);
        if (const auto* n = std::get_if<NameExpr>(&r.v))
            return n->parts.size() == 1 && !cx.path_names.count(n->parts[0]);
        if (const auto* m = std::get_if<MemberExpr>(&r.v))
            return m->obj && std::holds_alternative<ThisExpr>(m->obj->v);
        return std::holds_alternative<CallExpr>(r.v);
    }

    // True when a member of "x" is outside the place that holds "x": a handle, "T*", a unique_ptr.
    bool owner_object(Expr& x)
    {
        const std::string t = object_text(x);
        const size_t at = t.find("unique_ptr<");
        return handle_object(x) || (at != std::string::npos && t.find('<') > at);
    }

    // True when the place "e" of a "ref" local can have the guard hot::Elem (foreach.h): members,
    // elements and at the root a name or "this". "step" is set for an element step, and for a root
    // that has a guard. A call at the root, a property and "*p" have no guard. A place behind an
    // owner in the last element is not a part of the element, so a guard would check nothing.
    bool element_place(ExprP& e, bool& step)
    {
        member_chain(e);
        if (auto* p = std::get_if<ParenExpr>(&e->v))
            return element_place(p->inner, step);
        if (auto* m = std::get_if<MemberExpr>(&e->v))
            return m->obj && !m->safe && !getter(*m) && (step || !owner_object(*m->obj)) && element_place(m->obj, step);
        MemberExpr* am = element_access(*e);
        if (auto* ix = std::get_if<IndexExpr>(&e->v); ix || am)
        {
            step = true;
            return element_place(ix ? ix->obj : am->obj, step);
        }
        if (const auto* n = std::get_if<NameExpr>(&e->v))
        {
            step = step || (n->parts.size() == 1 && cx.path_names.count(n->parts[0]));
            return pure_value(*e);
        }
        return std::holds_alternative<ThisExpr>(e->v) || std::holds_alternative<RawExpr>(e->v);
    }

    // Takes each element step out of the lowered place "e" into a guard, the inner container first.
    // The place keeps "<guard>.ref()". A root that has a guard gets one with the step "Same".
    void take_steps(ExprP& e, std::vector<ast::ElemGuard>& out, uint32_t pos)
    {
        ast::ElemGuard g;
        ExprP* obj = nullptr;
        if (auto* p = std::get_if<ParenExpr>(&e->v))
            return take_steps(p->inner, out, pos);
        if (auto* m = std::get_if<MemberExpr>(&e->v))
            return take_steps(m->obj, out, pos);
        if (auto* ix = std::get_if<IndexExpr>(&e->v))
        {
            g.step = "Index";
            obj = &ix->obj;
            g.key = std::move(ix->index);
        }
        else if (auto* c = std::get_if<CallExpr>(&e->v); c && std::holds_alternative<MemberExpr>(c->callee->v))
        { // "hot::deref(xs).at(i)": the type of "xs" is not known
            auto& cm = std::get<MemberExpr>(c->callee->v);
            g.step = cm.name == "at" ? "At" : cm.name == "front" ? "Front" : "Back";
            obj = &cm.obj;
            if (!c->args.empty())
                g.key = std::move(c->args[0]);
        }
        else if (c && !c->args.empty())
        {
            const auto* fn = std::get_if<RawExpr>(&c->callee->v);
            const std::string t = fn ? fn->text : std::string();
            g.step = t == "hot::at" ? "At" : t == "hot::front" ? "Front" : t == "hot::back" ? "Back" : "";
            if (g.step.empty()) // "hot::deref(x)"
                return take_steps(c->args[0], out, pos);
            obj = &c->args[0];
            if (c->args.size() > 1)
                g.key = std::move(c->args[1]);
        }
        else if (const auto* n = std::get_if<NameExpr>(&e->v); n && !n->emit_as.empty())
        {
            g.step = "Same";
            obj = &e;
        }
        if (!obj)
            return;
        if (g.step != "Same")
            take_steps(*obj, out, pos);
        g.container = std::move(*obj);
        const auto* root = std::get_if<NameExpr>(&g.container->v);
        g.path = !root || !root->emit_as.empty();
        if (g.path)
            g.captures = binding_captures(bindings, print(*g.container), true);
        g.name = "__el" + std::to_string(safe_count++);
        e = raw(g.name + ".ref()", pos);
        out.push_back(std::move(g));
    }

    // The lowered "ref" local "d" names a container element: each use of the local goes through the guard.
    void guard_element(VarDeclStmt& d)
    {
        take_steps(d.init, d.guards, pos_of(*d.init));
        if (d.guards.empty())
            return;
        for (const std::string& n : d.names)
            cx.path_names[n] = d.guards.back().name + "(" + n + ")";
        if (d.names.empty())
            cx.path_names[d.name] = d.guards.back().name + "(" + d.name + ")";
    }

    // The call or the "new" at the root of a member or index chain, with one step or more above
    // it: "this.Make().items". Null: no such root.
    static ExprP* temp_root(ExprP& r)
    {
        ExprP* at = &r;
        bool step = false;
        while (*at)
        {
            if (auto* p = std::get_if<ParenExpr>(&(*at)->v))
                at = &p->inner;
            else if (auto* m = std::get_if<MemberExpr>(&(*at)->v))
                at = &m->obj, step = true;
            else if (auto* ix = std::get_if<IndexExpr>(&(*at)->v))
                at = &ix->obj, step = true;
            else
                break;
        }
        if (!step || !*at)
            return nullptr;
        const auto& v = (*at)->v;
        return std::holds_alternative<CallExpr>(v) || std::holds_alternative<NewExpr>(v) ? at : nullptr;
    }

    // The run-time guard of a "foreach" (foreach.h). "range(a, b)" gives values: it keeps the
    // plain loop. "enumerate(c)" walks "c" with an index.
    // ---- HOT-135: a write to the copy that "var x" or "T x" of a foreach holds.
    // True when the type text is a handle: "$C", a pointer, a smart pointer or a native handle class.
    bool handle_text(const std::string& t) const
    {
        std::string low = t;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char ch) { return std::tolower(ch); });
        return (!t.empty() && t[0] == '$') || t.find('*') != std::string::npos || low.find("ptr<") != std::string::npos
            || (cx.types && cx.types->is_handle(t));
    }
    // True when the type is known and is a value (not a handle).
    bool value_text(const std::string& t) const { return !t.empty() && !handle_text(t); }

    // Follows the path of "e" down to the loop variable "name". Gives 0 when the path does not start at the
    // name, 1 for the bare name, 2 for a path from it ("x.f", "x[i]"). "values" is cleared when an object
    // on the path (not the last part) is not a known value: the write then goes through a handle or the
    // type is not known.
    int loop_path(const Expr* e, const std::string& name, bool& values) const
    {
        if (!e)
            return 0;
        if (const auto* n = std::get_if<NameExpr>(&e->v))
        {
            if (n->parts.empty() || n->parts[0] != name)
                return 0;
            for (size_t k = 1; k < n->parts.size(); ++k)
            {
                NameExpr prefix;
                prefix.parts.assign(n->parts.begin(), n->parts.begin() + k);
                const Expr as_expr{prefix};
                values = values && value_text(type_of(as_expr));
            }
            return n->parts.size() == 1 ? 1 : 2;
        }
        const Expr* obj = nullptr;
        if (const auto* m = std::get_if<MemberExpr>(&e->v))
            obj = m->obj.get();
        else if (const auto* ix = std::get_if<IndexExpr>(&e->v))
            obj = ix->obj.get();
        else if (const auto* pe = std::get_if<ParenExpr>(&e->v))
            return loop_path(pe->inner.get(), name, values);
        else
            return 0;
        if (!loop_path(obj, name, values))
            return 0;
        values = values && value_text(type_of(*obj));
        return 2;
    }

    // True for a container method that changes the container: a call of it on a copy of a loop
    // variable has no effect on the element (doc/statements.md, "foreach").
    static bool changes_container(std::string_view name)
    {
        for (std::string_view m : {"push_back", "emplace_back", "pop_back", "push_front", "pop_front", "emplace_front",
                 "emplace", "insert", "erase", "clear", "resize", "assign", "swap", "append", "replace", "remove"})
            if (m == name)
                return true;
        return false;
    }

    // True when a write to "target" changes the copy of the loop variable "name". "self_value": the
    // target must be a known value too (a call of a method that changes it).
    bool writes_copy(const Expr* target, const std::string& name, bool self_value) const
    {
        bool values = true;
        const int kind = loop_path(target, name, values);
        if (kind == 0)
            return false;
        if (self_value && !value_text(type_of(*target)))
            return false;
        return kind == 1 ? true : values;
    }

    void value_loop_error(uint32_t pos, const char* what, const std::string& name)
    {
        error(pos,
            std::string(what) + " the loop variable '" + name + "' changes a copy of the element: write 'ref "
                + name + "' to change the element, or 'var y = " + name + ";' for a copy");
    }

    // A write in "e" to the copy that a value loop variable holds.
    void check_value_loop_write(const Expr& e)
    {
        for (const auto& [name, elem] : cx.value_loops)
        {
            if (const auto* b = std::get_if<BinaryExpr>(&e.v))
            {
                if (is_assign_op(b->op) && writes_copy(b->lhs.get(), name, false))
                    value_loop_error(b->pos != 0 ? b->pos : pos_of(*b->lhs), "a write to", name);
            }
            else if (const auto* u = std::get_if<UnaryExpr>(&e.v))
            {
                if ((u->op == "++" || u->op == "--") && writes_copy(u->operand.get(), name, false))
                    value_loop_error(u->pos, "a change of", name);
            }
            else if (const auto* c = std::get_if<CallExpr>(&e.v); c && c->callee)
            {
                // A call of a method that changes the value: a struct, a container or a string.
                const auto check = [&, &name = name, &elem = elem](const Expr& recv, const std::string& fn)
                {
                    std::string t = type_of(recv);
                    // HOT-205: type_of has no type for a native value. A handle or pointer passes the write on.
                    const std::vector<std::string> path = t.empty() ? member_path(recv) : std::vector<std::string>();
                    bool native = !path.empty() && path[0] == name && cx.native_value && cx.native_value(elem);
                    if (native)
                    {
                        t = elem;
                        // HOT-215: each member step must be a native value too.
                        for (size_t i = 1; i < path.size() && native; ++i)
                            native = cx.native_value(t = member_type_key(t, path[i]));
                        if (!native)
                            return;
                    }
                    else if (!writes_copy(&recv, name, false))
                        return;
                    if (!value_text(t))
                        return;
                    if (writer_method(t, fn, c->args.size()) || (!native && !class_named(t) && changes_container(fn)))
                        value_loop_error(c->pos, "a call of a method that changes", name);
                };
                if (const auto* m = std::get_if<MemberExpr>(&c->callee->v); m && m->obj)
                    check(*m->obj, m->name);
                else if (const auto* n = std::get_if<NameExpr>(&c->callee->v); n && n->parts.size() >= 2)
                    check(NameExprView(*n, n->parts.size() - 1), n->parts.back());
            }
        }
    }

    // A script call "f(x)" where the parameter is "ref" or "out" and "x" is a value loop variable.
    void check_ref_args_of_loop_vars(const CallExpr& c, const std::vector<Param>& params, size_t first)
    {
        if (cx.value_loops.empty())
            return;
        for (size_t i = first; i < c.args.size() && i - first < params.size(); ++i)
        {
            const Param& p = params[i - first];
            if (p.mode != ParamMode::Ref && p.mode != ParamMode::Out)
                continue;
            for (const auto& [name, elem] : cx.value_loops)
                if (writes_copy(c.args[i].get(), name, false))
                    error(pos_of(*c.args[i]),
                        "the loop variable '" + name + "' is a copy of the element and the parameter '" + p.name
                            + "' is a reference: write 'ref " + name + "' to change the element");
        }
    }

    void guard_foreach(ForOfStmt& fo)
    {
        if (!fo.range)
            return;
        const std::string helper = range_helper(*fo.range);
        if (helper == "range" || (helper == "enumerate" && fo.is_ref))
            return;
        if (helper == "enumerate")
        {
            auto& call = std::get<CallExpr>(fo.range->v);
            if (call.args.size() != 1 || fo.names.size() > 2 || fo.names.size() == 1)
                return;
            ExprP inner = std::move(call.args[0]);
            fo.range = std::move(inner);
            fo.guard_enum = true;
        }
        fo.guard = "__it" + std::to_string(safe_count++);
        fo.guard_path = !simple_range(*fo.range);
        if (ExprP* root = temp_root(fo.range))
        {
            // The guard keeps the temporary root alive. The range names it in its place.
            NameExpr held;
            held.parts = {fo.guard + "_root"};
            held.pos = pos_of(**root);
            fo.guard_root_name = fo.guard + "_root";
            declare(fo.guard_root_name, type_of(**root));
            fo.guard_root = std::move(*root);
            *root = make_expr(std::move(held));
        }
    }

    // The names that the guard gives at each use. They are set after the range is lowered.
    void guard_names(ForOfStmt& fo, std::optional<bool> std_get)
    {
        if (fo.guard.empty())
            return;
        const std::string ref = fo.guard + ".ref()";
        if (fo.guard_enum)
        {
            if (fo.names.size() == 2)
                cx.path_names[fo.names[1]] = ref;
            else if (!fo.name.empty())
                cx.path_names[fo.name] = fo.guard + ".item()";
            return;
        }
        if (!fo.is_ref)
            return;
        if (fo.names.empty())
            cx.path_names[fo.name] = ref;
        std::string get = std_get.value_or(false) ? "std::get" : head(StdTypes::Get);
        // An unknown element library: "using std::get;" and an unqualified "get", so the argument lookup picks the get.
        if (!std_get && get != "std::get" && !fo.names.empty())
        {
            fo.adl_get = true;
            get = "get";
        }
        for (size_t i = 0; i < fo.names.size(); ++i)
            cx.path_names[fo.names[i]] = get + "<" + std::to_string(i) + ">(" + ref + ")";
    }

    void check_ref_range(const ForOfStmt& fo)
    {
        if (!fo.is_ref || !fo.range)
            return;
        const auto* call = std::get_if<CallExpr>(&fo.range->v);
        const auto* callee = call ? std::get_if<NameExpr>(&call->callee->v) : nullptr;
        const std::string helper = range_helper(*fo.range);
        if (helper.empty())
            return;
        std::string use = "var ";
        if (fo.names.empty())
        {
            use += fo.name;
        }
        else
        {
            use += "(";
            for (size_t i = 0; i < fo.names.size(); ++i)
                use += (i ? ", " : "") + fo.names[i];
            use += ")";
        }
        error(callee->pos, "'ref' cannot bind to the temporary value of '" + helper + "'; use '" + use + "'");
    }

    // "h?.f(a);" becomes "{ if (h) h.f(a); }". When the receiver is not a simple name, the
    // receiver goes in a temporary local, so it runs one time:
    // "{ auto __safeN = recv; if (__safeN) __safeN.f(a); }". The new statement is lowered here.
    // A second "?." in the chain is lowered by the new statement.
    bool safe_stmt(StmtP& s, ExprStmt& es)
    {
        MemberExpr* m = find_safe(es.expr);
        if (!m)
            return false;
        const uint32_t pos = m->pos;
        BlockStmt blk;
        blk.pos = es.pos;
        ExprP cond;
        // A property is a call of the getter, so it goes in a temporary too. "P?.x" is "this.P?.x":
        // the temporary then has the type of the property.
        if (const auto* pn = std::get_if<NameExpr>(&m->obj->v);
            pn && pn->parts.size() == 1 && !cx.locals.count(pn->parts[0]) && cx.cls && find_prop(*cx.cls, pn->parts[0]))
        {
            const std::string name = pn->parts[0];
            const uint32_t at = pn->pos;
            m->obj = make_expr(MemberExpr{make_expr(ThisExpr{at}), name, at, at});
        }
        const auto* nm = std::get_if<NameExpr>(&m->obj->v);
        if (element_receiver(es, m->obj))
        {
            // No reference to the element lives across the right side or an argument: the statement
            // names the element again.
            for (Once& o : element_parts(m->obj, std::holds_alternative<CallExpr>(es.expr->v), pos))
            {
                VarDeclStmt tv{false, false, false, o.name, std::string(), std::move(o.value), pos, pos};
                tv.fwd_ref = o.ref;
                blk.stmts.push_back(make_stmt(std::move(tv)));
            }
            cond = m->obj; // a deep copy
        }
        else if (nm && nm->parts.size() == 1 && nm->template_args.empty())
        {
            cond = copy_name(*nm);
        }
        else
        {
            NameExpr tmp;
            tmp.parts.push_back("__safe" + std::to_string(safe_count++));
            tmp.pos = tmp.last_pos = pos;
            VarDeclStmt tv{false, false, false, tmp.parts[0], std::string(), std::move(m->obj), pos, pos};
            tv.fwd_ref = true; // binds the receiver in place: a write reaches it
            blk.stmts.push_back(make_stmt(std::move(tv)));
            m->obj = copy_name(tmp);
            cond = copy_name(tmp);
        }
        m->safe = false;
        ExprStmt inner = std::move(es);
        const uint32_t spos = inner.pos;
        blk.stmts.push_back(make_stmt(IfStmt{std::move(cond), make_stmt(std::move(inner)), nullptr, spos, 0}));
        s->v = std::move(blk);
        stmt(s);
        return true;
    }
    // True when the statement assigns or calls through a receiver in a container element and the
    // right side or an argument has an effect.
    bool element_receiver(const ExprStmt& es, ExprP& recv)
    {
        if (!es.expr)
            return false;
        if (const auto* b = std::get_if<BinaryExpr>(&es.expr->v))
            return is_assign_op(b->op) && b->rhs && !pure_value(*b->rhs) && in_element(recv);
        const auto* c = std::get_if<CallExpr>(&es.expr->v);
        return c && std::any_of(c->args.begin(), c->args.end(), [&](const ExprP& a) { return effect_arg(a); })
            && in_element(recv);
    }
    int safe_count = 0;
    std::set<std::string> safe_opt_arrays = {}; // the receivers "__safeN" of "a?.Length" for an "a" of type "T[]?"

    // "a?.b" and "a?.f(x)" inside an expression. The receiver "a" is the first argument of
    // "hot::safe_access". The second argument is a lambda that has the receiver as its parameter, so
    // "a" runs one time: "hot::safe_access(a, [&](auto&& __safe0) { return hot::deref(__safe0).b; })".
    // The lambda body is the member access (or the call) with the parameter as the receiver. The
    // result is the member type made nullable (see hot::safe_access). A "?." after the first one
    // is in the receiver, so it is lowered by the same function. Returns true when it did so.
    // The outermost "?." of the chain of "x": members, calls and indexes, down the receiver. A
    // parenthesis and a postfix "!" end the chain, so "(a?.b).c" and "a?.b!.c" keep their meaning.
    static MemberExpr* chain_safe(Expr& x)
    {
        for (Expr* cur = &x;;)
        {
            MemberExpr* m = std::get_if<MemberExpr>(&cur->v);
            if (auto* c = std::get_if<CallExpr>(&cur->v); c && c->callee)
                m = std::get_if<MemberExpr>(&c->callee->v);
            Expr* next = nullptr;
            if (m)
            {
                if (m->safe)
                    return m;
                next = m->obj.get();
            }
            else if (auto* ix = std::get_if<IndexExpr>(&cur->v))
                next = ix->obj.get();
            if (!next)
                return nullptr;
            cur = next;
        }
    }

    // A "?." stops the rest of its chain: "a?.b.c" is null when "a" is null (C# rule). The lambda holds
    // the whole chain, so the tail and its arguments do not run for a null receiver.
    bool safe_expr(ExprP& e)
    {
        MemberExpr* m = chain_safe(*e);
        if (!m || !m->obj)
            return false;
        const uint32_t pos = m->pos;
        std::string recv_type = type_of(*m->obj);
        // "maybe?.Length" of a "T[]?": the receiver in the lambda is the array without the "?"
        std::optional<ast::TypeRef> recv_tree = tree_of(*m->obj);
        const bool opt_tree =
            recv_tree && !recv_tree->marks.empty() && recv_tree->marks.back().kind == ast::TypeRef::Mark::Kind::Optional;
        if (opt_tree)
            recv_tree->marks.pop_back();
        const std::optional<RCtx::ArrayInfo> recv_array = recv_tree ? array_info(*recv_tree) : std::nullopt;
        // "?." on a handle "T?" tests the outer level. The handle in it gets the check of ".".
        const bool handle_opt = is_handle_optional(recv_type);
        if (!handle_opt && !recv_type.empty() && recv_type.back() == '?')
            recv_type.pop_back();
        // An argument can move an element: the body then names the element again, and "tmp" is only
        // the test.
        // The argument can be in a later step: "a?.f(x).y" and "a?.b.f(x)".
        bool grows = false;
        for (const Expr* cur = e.get(); cur && !grows;)
        {
            if (const auto* c = std::get_if<CallExpr>(&cur->v))
            {
                grows = std::any_of(c->args.begin(), c->args.end(), [&](const ExprP& a) { return effect_arg(a); });
                cur = c->callee.get();
            }
            else if (const auto* mm = std::get_if<MemberExpr>(&cur->v))
                cur = mm == m ? nullptr : mm->obj.get();
            else if (const auto* ix = std::get_if<IndexExpr>(&cur->v))
                cur = ix->obj.get();
            else
                break;
        }
        const bool element = grows && in_element(m->obj);
        const ScopeSave once_scope(cx);
        std::vector<Once> once = element ? element_parts(m->obj, true, pos) : std::vector<Once>{};
        for (Once& o : once)
        {
            expr(o.value);
            declare(o.name, o.type);
        }
        const bool renamed = element && in_element(m->obj); // false after a copy of a handle
        ExprP recv = renamed ? ExprP(m->obj) : std::move(m->obj); // a deep copy for an element
        expr(recv);
        const std::string tmp = "__safe" + std::to_string(safe_count++);
        NameExpr tn;
        tn.parts.push_back(tmp);
        tn.pos = tn.last_pos = pos;
        if (!renamed)
            m->obj = make_expr(std::move(tn));
        m->safe = false;
        {
            const ScopeSave scope(cx);
            declare(tmp, recv_type);
            if (recv_array)
                cx.array_locals[tmp] = *recv_array;
            if (recv_array && opt_tree)
                safe_opt_arrays.insert(tmp); // the lambda gets the optional: "Length" reads hot::deref of it
            if (handle_opt && !renamed)
                implicit_unwrap(m->obj);
            ++lazy_depth; // the code is in a lambda: it cannot hold an "await"
            const bool outer_safe = std::exchange(in_safe_lambda, true);
            expr(e);
            in_safe_lambda = outer_safe;
            --lazy_depth;
        }
        ExprP inner = make_expr(ParenExpr{std::move(e), 0});
        const std::string param = "(auto&& " + tmp + ") { return ";
        const std::string open = cx.in_default ? "[]" + param : "[&" + binding_captures(bindings, print(*inner), true) + "]" + param;
        ExprP head = make_expr(UnaryExpr{open, std::move(inner), false, 0});
        ExprP lazy = make_expr(UnaryExpr{"; }", std::move(head), true, 0});
        const std::string safe_fn = cx.types && cx.types->optional_custom()
            ? "hot::safe_access<" + cx.types->optional_ns() + "::optional>"
            : "hot::safe_access";
        e = call_of(safe_fn, args_of(std::move(recv), std::move(lazy)), pos);
        with_once(e, once, nullptr, {}, pos);
        return true;
    }

    // The statement "s" is an if or a while with a binding in the condition. An if becomes
    // "{ auto g = ...; if (g && rest) ... }". A while becomes
    // "for (;;) { auto g = ...; if (!(g && rest)) break; body }". Returns true when it did so.
    // The new statement is lowered here.
    bool bind_stmt(StmtP& s, ExprP& cond)
    {
        std::optional<Binding> bd = take_binding(cond);
        if (!bd)
            return false;
        auto decl =
            make_stmt(VarDeclStmt{false, false, false, bd->name, std::string(), std::move(bd->init), bd->pos, bd->name_pos});
        BlockStmt blk;
        blk.stmts.push_back(std::move(decl));
        if (auto* i = std::get_if<IfStmt>(&s->v))
        {
            blk.pos = i->pos;
            blk.stmts.push_back(make_stmt(std::move(*i)));
            s->v = std::move(blk);
        }
        else
        {
            WhileStmt& w = std::get<WhileStmt>(s->v);
            blk.pos = w.pos;
            auto unary = make_expr(UnaryExpr{"!", make_expr(ParenExpr{std::move(w.cond), 0}), false, 0});
            blk.stmts.push_back(make_stmt(IfStmt{std::move(unary), make_stmt(BreakStmt{w.pos}), nullptr, w.pos, 0}));
            blk.stmts.push_back(std::move(w.body));
            ForStmt f;
            f.pos = w.pos;
            f.body = make_stmt(std::move(blk));
            s->v = std::move(f);
        }
        stmt(s);
        return true;
    }

    // The script function with "[NoReturn]" that the statement "f(...);" calls, or null (design 15:69).
    const Method* noreturn_call(const Stmt& s) const
    {
        const auto* es = std::get_if<ExprStmt>(&s.v);
        const auto* c = es && es->expr ? std::get_if<CallExpr>(&es->expr->v) : nullptr;
        const Method* fn = c ? callee_fn(*c) : nullptr;
        return fn && fn->cpp_attr("NoReturn") ? fn : nullptr;
    }

    void stmts(std::vector<StmtP>& v)
    {
        const Method* stop = nullptr; // an earlier statement calls a "[NoReturn]" function
        bool warned = false;
        for (StmtP& s : v)
        {
            if (s && !std::holds_alternative<EmptyStmt>(s->v))
            {
                const uint32_t pos = std::visit([](const auto& n) -> uint32_t { return n.pos; }, s->v);
                if (stop && !warned && pos != 0)
                {
                    diag.warn(pos, *cx.map,
                        "unreachable code: this statement follows a call of the [NoReturn] function '"
                            + stop->written_name() + "' and never runs");
                    warned = true; // one warning for each block, as for "return"
                }
                if (!stop)
                    stop = noreturn_call(*s);
            }
            stmt(s);
        }
    }

    // The analyses of design 15:63-71 at a call of a script function: "[NoDiscard]" and "[Deprecated]".
    void cpp_attr_use(const CallExpr& c, bool discard)
    {
        const Method* fn = callee_fn(c);
        if (!fn)
            return;
        const uint32_t pos = c.callee ? pos_of(*c.callee) : c.pos;
        if (const FieldTag* d = fn->cpp_attr("Deprecated"))
            diag.warn(pos, *cx.map,
                "'" + fn->written_name() + "' is deprecated" + (d->args.empty() ? "" : ": " + d->args[0]));
        if (discard && fn->cpp_attr("NoDiscard"))
            diag.warn(pos, *cx.map, "the result of the [NoDiscard] function '" + fn->written_name() + "' is not used");
    }

    // A binding name goes out of scope at the end of its block.
    // The names that a block, a loop, a catch clause or a lambda declares end with it. A local
    // can hide a "[weak]" name only inside the scope. After the scope the old meaning is back.
    struct ScopeSave
    {
        RCtx& cx;
        std::set<std::string> locals, weak_locals, value_locals, cell_locals, const_locals, ptr_ref_locals, function_locals, plain_locals;
        std::map<std::string, std::string> value_loops;
        std::map<std::string, bool> std_get_locals;
        std::map<std::string, std::string> local_type, path_names;
        std::map<std::string, RCtx::ArrayInfo> array_locals;
        explicit ScopeSave(RCtx& c)
            : cx(c)
            , locals(c.locals)
            , weak_locals(c.weak_locals)
            , value_locals(c.value_locals)
            , cell_locals(c.cell_locals)
            , const_locals(c.const_locals)
            , ptr_ref_locals(c.ptr_ref_locals)
            , function_locals(c.function_locals)
            , plain_locals(c.plain_locals)
            , value_loops(c.value_loops)
            , std_get_locals(c.std_get_locals)
            , local_type(c.local_type)
            , path_names(c.path_names)
            , array_locals(c.array_locals)
        {
        }
        ~ScopeSave()
        {
            cx.locals = std::move(locals);
            cx.weak_locals = std::move(weak_locals);
            cx.value_locals = std::move(value_locals);
            cx.cell_locals = std::move(cell_locals);
            cx.const_locals = std::move(const_locals);
            cx.ptr_ref_locals = std::move(ptr_ref_locals);
            cx.function_locals = std::move(function_locals);
            cx.plain_locals = std::move(plain_locals);
            cx.value_loops = std::move(value_loops);
            cx.std_get_locals = std::move(std_get_locals);
            cx.local_type = std::move(local_type);
            cx.array_locals = std::move(array_locals);
            cx.path_names = std::move(path_names);
        }
    };

    void block(BlockStmt& b)
    {
        const ScopeSave scope(cx);
        const size_t mark = bindings.size();
        checked_depth += b.checked ? 1 : 0;
        stmts(b.stmts);
        checked_depth -= b.checked ? 1 : 0;
        bindings.resize(mark);
    }

    // The names of the structured bindings in scope ("var (a, b) = e" and "foreach (var (k, v)
    // in c)"). C++17 cannot capture a structured binding in a lambda (C++20 can). So a lambda
    // that uses a binding gets an init-capture "a = a" (or "&a = a"). An init-capture is C++14.
    std::vector<std::string> bindings = {};

    // The init-captures for the names in "scope" that the C++ text uses, for example ", a = a".
    // "by_ref" gives ", &a = a". A name in "skip" (a lambda parameter) gets no capture. A name
    // after ".", "->" or "::" and a name in a literal are not a use. An extra capture of an
    // unused name is not an error: it only makes a copy.
    static std::string binding_captures(const std::vector<std::string>& scope, const std::string& text, bool by_ref,
        const std::set<std::string>& skip = {})
    {
        if (scope.empty())
            return {};
        std::set<std::string> used;
        auto ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        for (size_t i = 0; i < text.size();)
        {
            const char c = text[i];
            if (c == '"' || c == '\'')
            {
                for (++i; i < text.size() && text[i] != c; ++i)
                    if (text[i] == '\\')
                        ++i;
                ++i;
            }
            else if (std::isdigit(static_cast<unsigned char>(c)))
            {
                while (i < text.size() && (ident(text[i]) || text[i] == '.'))
                    ++i;
            }
            else if (ident(c))
            {
                const size_t start = i;
                while (i < text.size() && ident(text[i]))
                    ++i;
                size_t k = start;
                while (k > 0 && (text[k - 1] == ' ' || text[k - 1] == '\t' || text[k - 1] == '\n'))
                    --k;
                const bool member = k > 0
                    && (text[k - 1] == '.' || (k > 1 && text[k - 1] == '>' && text[k - 2] == '-')
                        || (k > 1 && text[k - 1] == ':' && text[k - 2] == ':'));
                if (!member)
                    used.insert(text.substr(start, i - start));
            }
            else
            {
                ++i;
            }
        }
        std::string r;
        std::set<std::string> done;
        for (const std::string& n : scope)
            if (used.count(n) && !skip.count(n) && done.insert(n).second)
                r += std::string(", ") + (by_ref ? "&" : "") + n + " = " + n;
        return r;
    }
    static std::string text_of(const BlockStmt& b)
    {
        std::string t;
        for (const StmtP& s : b.stmts)
            if (s)
                t += print(*s) + "\n";
        return t;
    }

    // The body of a loop. A "break" or "continue" in it targets the loop.
    void loop_body(StmtP& s)
    {
        ++fin.loops;
        stmt(s);
        --fin.loops;
    }

    void stmt(StmtP& s)
    {
        if (!s)
            return;
        Stmt& x = *s;
        if (auto* b = std::get_if<BlockStmt>(&x.v))
        {
            block(*b);
        }
        else if (auto* es = std::get_if<ExprStmt>(&x.v))
        {
            if (safe_stmt(s, *es))
                return;
            discard_next = true;
            expr(es->expr);
        }
        else if (auto* d = std::get_if<VarDeclStmt>(&x.v))
        {
            method_group(d->init, false);
            if (d->is_ref && !d->is_out && d->init && copy_write_target(*d->init, true, d->pos))
                return;
            // A view local is a borrow too (design 05): "Span<int> s = a.xs;" pins "a".
            if ((d->is_ref || view_tree(d->type_tree)) && d->init && weak_root(*d->init).empty())
                pin_place(d->init, d->name, d->pre, d->pos);
            bool guarded = false;
            guarded = d->is_ref && d->init && element_place(d->init, guarded) && guarded;
            if (!d->names.empty())
            { // a structured binding: the names are plain locals
                for (const std::string& n : d->names)
                    declare(n, std::string());
                expr(d->init);
                if (guarded)
                    guard_element(*d);
                bindings.insert(bindings.end(), d->names.begin(), d->names.end());
                return;
            }
            std::string t = d->type;
            // "var a = new int[3]": the tree of the initializer, before its lowering
            const std::optional<ast::TypeRef> tree =
                d->type_tree.empty() && d->init ? tree_of(*d->init) : std::optional<ast::TypeRef>(d->type_tree);
            // "var g = f" with a function value "f" has the same type, before the lowering of the init
            const bool fn_local = d->type.empty() && d->init ? is_function_expr(*d->init)
                                                             : is_entry(StdTypes::Function, d->type_tree);
            if (t.empty() && d->init)
                t = place_type(*d->init); // "var x = new C()"
            // "C x" and "var x = valueExpr" hold a hot::Value. "var x = valueExpr" copies it.
            bool value_local = false;
            if (d->type.empty() && d->init && !d->is_ref && std::holds_alternative<NullExpr>(d->init->v))
            {
                error(pos_of(*d->init), kNullTypeError);
                d->init = nullptr;
                declare(d->name, std::string());
                return;
            }
            if (d->is_ref && !d->is_out && d->init && !d->type_tree.readonly)
                for (const auto& [name, elem] : cx.value_loops)
                    if (writes_copy(d->init.get(), name, false))
                        value_loop_error(d->pos, "a 'ref' binding to", name);
            if (d->value && is_value_object(d->type))
            {
                value_local = true;
                value_object_init(d->init, d->type, false); // no initializer: the default constructor of the storage
            }
            else if (d->value)
            {
                if (!d->init)
                { // "C x;" runs "new C()"
                    NewExpr n;
                    n.type = d->type;
                    n.pos = d->pos;
                    n.implicit = true;
                    d->init = make_expr(std::move(n));
                }
                value_local = true;
                value_wrap(d->init, d->type);
            }
            else if (d->type.empty() && d->init && !d->is_ref && is_value_ref(*d->init))
            {
                value_local = true;
                if (copies_implicitly(*d->init))
                    error(pos_of(*d->init),
                        "a value object cannot be copied: write 'ref var " + d->name + " = ...' to borrow it");
            }
            else if (d->type.empty() && d->init && d->is_ref && is_value_ref(*d->init))
            {
                value_local = true; // "ref r = valueExpr" names the same box
            }
            else
            {
                value_not_to_handle(d->init, d->type);
            }
            if (t.empty())
                t = d->native_type; // a native call or member (S20b)
            // A collection literal needs the declared type: it is the C++ type of the braces.
            if (d->init && !d->type.empty())
                nested_collection(d->init);
            if (d->type.empty() && d->init)
                lit_var(*d->init);
            // "var me = this;" holds a handle of the current class.
            coerce(d->init, d->type.empty() && cx.cls ? cx.cls->name : d->type, !d->type.empty());
            handle_to_pointer(d->init, d->type_tree);
            // "ref r = w.f" or "ref r = w" of a weak handle: the lock is a temporary.
            if (d->is_ref && d->init)
                if (const std::string w = weak_root(*d->init); !w.empty())
                    weak_ref_error(d->pos, w);
            declare(d->name, t);
            if (!d->is_ref && (d->type.empty() || d->type.back() != '&'))
                cx.plain_locals.insert(d->name);
            if (auto a = tree ? array_info(*tree) : std::nullopt)
                cx.array_locals[d->name] = *a;
            if (fn_local)
                cx.function_locals.insert(d->name);
            if (tree)
                cx.std_get_locals[d->name] = std_get_tree(*tree);
            if (d->is_const)
                cx.const_locals.insert(d->name);
            if (d->shared && (value_local || d->weak))
                d->shared = false;
            if (d->shared)
                cx.cell_locals.insert(d->name);
            if (value_local)
            {
                cx.value_locals.insert(d->name);
                if (d->is_ref)
                    cx.ref_value_locals.insert(d->name);
                else
                    cx.ref_value_locals.erase(d->name);
                if (d->value && cx.types)
                    d->type = cx.types->is_handle_value(object_type(d->type))
                        ? cx.types->cpp_storage("$" + object_type(d->type), TypeModel::StorageUse::Local)
                        : cx.types->value_storage(object_type(d->type));
                expr(d->init);
                if (guarded)
                    guard_element(*d);
                return;
            }
            if (d->weak)
            {
                // "[weak] T x": a weak_ptr of the shared handle of T. "= null" is the empty weak_ptr.
                cx.weak_locals.insert(d->name);
                reject_weak_new(d->init);
                if (d->init && is_value_ref(*d->init))
                    value_owner_error(*d->init);
                if (d->init && std::holds_alternative<NullExpr>(d->init->v))
                    d->init = nullptr;
                if (cx.script_interfaces.count(object_type(d->type)))
                    error(d->weak_pos ? d->weak_pos : d->pos,
                        interface_attribute_error("weak", script_type_text(d->type)));
                else if (cx.types)
                {
                    const std::string w = cx.types->weak_storage(d->type);
                    if (w.empty())
                        error(d->weak_pos ? d->weak_pos : d->pos, weak_handle_error(script_type_text(d->type)));
                    else
                        d->type = w;
                }
            }
            else if (cx.types && !d->type.empty())
                d->type = cpp_type(d->type, TypeModel::StorageUse::Local, d->pos);
            expr(d->init);
            if (guarded)
                guard_element(*d);
        }
        else if (auto* i = std::get_if<IfStmt>(&x.v))
        {
            if (bind_stmt(s, i->cond))
                return;
            unwrap_bool_optional(i->cond);
            expr(i->cond);
            stmt(i->then);
            stmt(i->otherwise);
        }
        else if (auto* w = std::get_if<WhileStmt>(&x.v))
        {
            if (bind_stmt(s, w->cond))
                return;
            unwrap_bool_optional(w->cond);
            expr(w->cond);
            loop_body(w->body);
        }
        else if (auto* dw = std::get_if<DoWhileStmt>(&x.v))
        {
            loop_body(dw->body);
            unwrap_bool_optional(dw->cond);
            expr(dw->cond);
        }
        else if (auto* f = std::get_if<ForStmt>(&x.v))
        {
            const ScopeSave scope(cx);
            stmts(f->init);
            unwrap_bool_optional(f->cond);
            expr(f->cond);
            for (ExprP& step : f->step)
            {
                discard_next = true;
                expr(step);
            }
            loop_body(f->body);
        }
        else if (auto* fo = std::get_if<ForOfStmt>(&x.v))
        {
            // "foreach (var x in w.items)" of a weak handle "w": the lock ends before the loop.
            if (fo->range)
                if (const std::string weak = weak_root(*fo->range); !weak.empty())
                    weak_ref_error(pos_of(*fo->range), weak);
            if (fo->is_ref && !fo->is_out && fo->range && copy_write_target(*fo->range, true, pos_of(*fo->range), true))
                return;
            const ScopeSave scope(cx);
            if (fo->is_ref && fo->range && weak_root(*fo->range).empty())
                pin_place(fo->range, fo->name, fo->pre, fo->pos);
            // The type of the variable: the declared script class, else the element of a container.
            std::string elem;
            if (fo->range && fo->name.size())
                elem = element_type(type_of(*fo->range), true);
            if (fo->range && fo->name.size())
                if (const std::string el = container_element_type(type_of(*fo->range), true); strong_handle_text(el))
                    elem = el;
            if (elem.empty() && fo->range && fo->name.size() && fo->type.empty())
                elem = map_pair_type(type_of(*fo->range)); // the pair of a map loop
            if (!fo->type.empty())
                elem = class_named(object_type(fo->type)) || is_type_text(fo->type) ? fo->type : std::string();
            // "var v" over script structs: the copy check needs the type, to find "v.Hit()".
            if (elem.empty() && fo->range && fo->name.size() && fo->type.empty() && !fo->is_ref)
                if (const std::string t = container_element_type(range_type(*fo->range), true); class_named(t))
                    if (class_named(t)->is_value)
                        elem = t;
            // The element as the range names it, also a native type (HOT-205). Read it before the lowering.
            const std::string raw_elem = !fo->type.empty() ? fo->type
                : fo->range ? container_element_type(range_type(*fo->range), true) : std::string();
            declare(fo->name, elem);
            if (fo->range && fo->names.empty())
            { // "foreach (var row in grid)": the element tree of the range
                const std::optional<ast::TypeRef> rt = fo->type_tree.empty() ? tree_of(*fo->range) : std::nullopt;
                const std::optional<ast::TypeRef> et = rt ? elem_tree(*rt) : std::optional<ast::TypeRef>(fo->type_tree);
                if (auto a = et ? array_info(*et) : std::nullopt)
                    cx.array_locals[fo->name] = *a;
            }
            // A value object cannot be copied (HOT-159): "ref x" borrows it.
            if (!fo->is_ref && fo->names.empty() && fo->range && !fo->name.empty()
                && is_value_object(element_type(type_of(*fo->range), true)))
                error(fo->pos, "a value object cannot be copied: write 'foreach (ref var " + fo->name + " in ...)' to borrow the element");
            // Each pass copies an element that is a class value: "ref x" borrows it.
            else if (!fo->is_ref && fo->names.empty() && fo->range && fo->value)
                error(fo->pos, "a value object cannot be copied: write 'foreach (ref var " + fo->name + " in ...)' to borrow the element");
            if (fo->value)
            { // a bare script class variable holds a box: the range must hold boxes too
                cx.value_locals.insert(fo->name);
                const std::string held = fo->range ? container_element_type(type_of(*fo->range), true) : std::string();
                if (!held.empty() && held[0] == '$')
                    error(fo->pos, "foreach element type Value<" + script_type_text(cx.types->value_object_class(fo->type)) + "> does not match "
                            + held.substr(1) + "; write " + held.substr(1) + " " + fo->name);
            }
            for (const std::string& n : fo->names)
                declare(n, std::string());
            if (cx.types && !fo->type.empty())
                fo->type = cpp_type(fo->type, TypeModel::StorageUse::Local, fo->pos);
            check_ref_range(*fo);
            // Before the lowering: the range tree names the library of the element.
            const std::optional<bool> std_get = fo->range ? std_get_range(*fo->range) : std::optional<bool>(false);
            guard_foreach(*fo);
            if (fo->guard_root)
                expr(fo->guard_root);
            expr(fo->range);
            guard_names(*fo, std_get);
            const size_t mark = bindings.size();
            bindings.insert(bindings.end(), fo->names.begin(), fo->names.end());
            if (!fo->is_ref && fo->names.empty() && !fo->name.empty())
                cx.value_loops[fo->name] = raw_elem; // the ScopeSave of the loop removes it
            loop_body(fo->body);
            bindings.resize(mark);
        }
        else if (auto* r = std::get_if<ReturnStmt>(&x.v))
        {
            if (fin.inside)
                error(r->pos, "'return' is not allowed in a 'finally' block");
            method_group(r->expr, false);
            r->co = cx.async_body && !in_lambda;
            if (r->co)
                ++cx.co_keywords;
            if (cx.ret_value && !in_lambda)
                // The return of a local is a move: the local ends with the function.
                value_wrap(r->expr, cx.ret_type, r->expr && value_local_name(*r->expr));
            else
            {
                if (!in_lambda)
                    null_to_handle_value(r->expr, cx.ret_type);
                coerce(r->expr, cx.ret_type);
                if (!in_lambda)
                    value_not_to_handle(r->expr, cx.ret_type);
            }
            expr(r->expr);
        }
        else if (auto* br = std::get_if<BreakStmt>(&x.v))
        {
            if (fin.inside && fin.loops == 0 && fin.switches == 0)
                error(br->pos, "'break' is not allowed in a 'finally' block");
        }
        else if (auto* co = std::get_if<ContinueStmt>(&x.v))
        {
            if (fin.inside && fin.loops == 0)
                error(co->pos, "'continue' is not allowed in a 'finally' block");
        }
        else if (auto* th = std::get_if<ThrowStmt>(&x.v))
        {
            // A script class is not an exception type. Only a struct with the base ScriptError is.
            if (th->expr)
            {
                const ClassDef* thrown = class_named(type_of(*th->expr));
                if (thrown && !thrown->is_value)
                    error(th->pos,
                        "cannot throw the script class '" + thrown->name + "': declare 'struct " + thrown->name
                            + " : Exception' for an exception");
            }
            expr(th->expr);
        }
        else if (auto* tr = std::get_if<TryStmt>(&x.v))
        {
            block(tr->block);
            // The clauses apply in source order. A clause that an earlier clause always takes is an error.
            std::string taken_by; // the text of the earlier clause that takes the exception, or empty
            const auto is_script_error_subclass = [&](std::string bare)
            {
                if (is_runtime_exception_name(bare) && !is_script_error_name(bare))
                    return true;
                int depth = 0; // a cycle of bases ends at the limit
                for (const ClassDef* cd = class_named(bare); cd && depth < 64; cd = class_named(cd->base), ++depth)
                    if (is_exception_base(cd->base))
                        return true;
                return false;
            };
            bool seen_script_error = false;
            for (CatchClause& c : tr->catches)
            {
                const ScopeSave scope(cx);
                std::string bare;
                if (!c.is_all)
                {
                    declare(c.name, std::string());
                    std::string old_type = c.type;
                    old_type.erase(std::remove_if(old_type.begin(), old_type.end(), [](unsigned char ch) { return ch <= ' ' || ch == '&'; }), old_type.end());
                    if (old_type.compare(0, 5, "const") == 0)
                        old_type.erase(0, 5);
                    if (const std::string msg = old_exception_error(old_type.compare(0, 4, "hot.") == 0 ? old_type.substr(4) : old_type); !msg.empty())
                        error(c.pos, msg);
                    normalize_runtime_catch_type(c.type);
                    bare = c.type;
                    if (bare.compare(0, 6, "const ") == 0)
                        bare.erase(0, 6);
                    while (!bare.empty() && (bare.back() == '&' || bare.back() == ' '))
                        bare.pop_back();
                    bare.erase(std::remove_if(bare.begin(), bare.end(), [](unsigned char ch) { return ch <= ' '; }), bare.end()); // drop spaces and marker bytes
                    if (bare.compare(0, 5, "hot::") == 0)
                        bare.erase(0, 5);
                    // "Exception" is std::exception (design 08). "Message" of a catch variable is what().
                    if (c.type == "const hot::Exception&" || c.type == "const hot::OutOfMemoryException&")
                    {
                        if (c.type == "const hot::Exception&")
                            c.type = "const ::" + head(StdTypes::Exception) + "&";
                        cx.local_type[c.name] = head(StdTypes::Exception);
                    }
                }
                if (!taken_by.empty())
                    error(c.pos, "this catch clause cannot run: the clause for " + taken_by + " before it takes each exception");
                else if (seen_script_error && is_script_error_subclass(bare))
                    error(c.pos, "this catch clause cannot run: the clause for Exception before it takes '" + bare + "'");
                if (c.is_all)
                    taken_by = "'...'";
                else if (is_entry(StdTypes::Exception, c.type_tree))
                    taken_by = "'std.exception'";
                else if (is_script_error_name(bare))
                    seen_script_error = true;
                ++catch_depth;
                block(c.block);
                --catch_depth;
            }
            if (tr->finally_block)
            {
                const FinallyState outer = fin;
                fin = {true, 0, 0};
                block(*tr->finally_block);
                fin = outer;
                tr->finally_captures = binding_captures(bindings, text_of(*tr->finally_block), true);
                // In an async body the guard of a finally block can run when a reload cancelled
                // the frame: the owner destroys the frame later. Then the state block of the
                // generation is gone, so the body must not run. "hot_live" is a variable of the
                // file: the lambda sees it without a capture. The body must not run either when the
                // object of the frame died (hot::detail::origin_gone): it can use the object.
                if (cx.async_body && !in_lambda)
                    tr->finally_block->stmts.insert(tr->finally_block->stmts.begin(),
                        make_stmt(RawStmt{"if (HOT_UNLIKELY(!hot_live || hot::detail::origin_gone(__origin))) return;", 0}));
            }
        }
        else if (auto* sw = std::get_if<SwitchStmt>(&x.v))
        {
            const bool strings = classify_labels(*sw);
            expr(sw->subject);
            // No case falls through, as in C#. The last case can end with no jump.
            for (size_t i = 0; i + 1 < sw->cases.size(); ++i)
                if (!ends_with_jump(sw->cases[i].stmts))
                    error(sw->cases[i].pos, "a switch case must end with break, return, throw or continue");
            ++fin.switches;
            {
                const ScopeSave scope(cx); // the body of the switch is one scope
                for (SwitchCase& c : sw->cases)
                {
                    exprs(c.labels);
                    stmts(c.stmts);
                }
            }
            --fin.switches;
            if (strings)
                string_switch(s);
        }
    }

    // ---- switch on a string (DECISIONS item on string switch)
    // True when each label is a string literal. An error when only some labels are.
    bool classify_labels(const SwitchStmt& sw)
    {
        size_t strings = 0, others = 0;
        for (const SwitchCase& c : sw.cases)
            for (const ExprP& l : c.labels)
                (l && std::holds_alternative<StringExpr>(l->v) ? strings : others)++;
        if (strings == 0)
            return false;
        if (others == 0)
            return true;
        for (const SwitchCase& c : sw.cases)
            for (size_t i = 0; i < c.labels.size(); ++i)
                if (!c.labels[i] || !std::holds_alternative<StringExpr>(c.labels[i]->v))
                {
                    error(i < c.label_pos.size() ? c.label_pos[i] : c.pos,
                        "a switch cannot mix string labels and other labels");
                    return false;
                }
        return false;
    }

    // True when a jump out of the case makes the end of the statements unreachable, as in C#.
    // Statements after the jump are dead code: the lint warns about them.
    // shortcut: a nested switch or an endless loop at the end does not count, add it when a script needs it.
    static bool ends_with_jump(const std::vector<StmtP>& v)
    {
        return std::any_of(v.begin(), v.end(), [](const StmtP& s) { return ends_with_jump(s); });
    }
    static bool ends_with_jump(const StmtP& s)
    {
        if (!s)
            return false;
        const Stmt& l = *s;
        if (std::holds_alternative<BreakStmt>(l.v) || std::holds_alternative<ReturnStmt>(l.v)
            || std::holds_alternative<ThrowStmt>(l.v) || std::holds_alternative<ContinueStmt>(l.v))
            return true;
        if (auto* b = std::get_if<BlockStmt>(&l.v))
            return ends_with_jump(b->stmts);
        if (auto* i = std::get_if<IfStmt>(&l.v))
            return ends_with_jump(i->then) && ends_with_jump(i->otherwise);
        if (auto* t = std::get_if<TryStmt>(&l.v))
        {
            if (t->finally_block && ends_with_jump(t->finally_block->stmts))
                return true;
            return ends_with_jump(t->block.stmts)
                && std::all_of(t->catches.begin(), t->catches.end(),
                    [](const CatchClause& c) { return ends_with_jump(c.block.stmts); });
        }
        return false;
    }

    // Looks for a "break" that leaves the switch, or a "continue" that leaves the switch for an
    // outer loop. A loop owns the "break" and the "continue" in it. A nested switch owns the
    // "break" in it, but a "continue" in it goes to the outer loop.
    struct Jumps
    {
        bool brk = false, cont = false;
    };
    static void find_jumps(const std::vector<StmtP>& v, bool in_switch, Jumps& j)
    {
        for (const StmtP& s : v)
            find_jumps(s, in_switch, j);
    }
    static void find_jumps(const StmtP& s, bool in_switch, Jumps& j)
    {
        if (!s)
            return;
        const Stmt& x = *s;
        if (std::holds_alternative<BreakStmt>(x.v))
        {
            if (!in_switch)
                j.brk = true;
        }
        else if (std::holds_alternative<ContinueStmt>(x.v))
        {
            j.cont = true;
        }
        else if (auto* b = std::get_if<BlockStmt>(&x.v))
        {
            find_jumps(b->stmts, in_switch, j);
        }
        else if (auto* i = std::get_if<IfStmt>(&x.v))
        {
            find_jumps(i->then, in_switch, j);
            find_jumps(i->otherwise, in_switch, j);
        }
        else if (auto* t = std::get_if<TryStmt>(&x.v))
        {
            find_jumps(t->block.stmts, in_switch, j);
            for (const CatchClause& c : t->catches)
                find_jumps(c.block.stmts, in_switch, j);
            if (t->finally_block)
                find_jumps(t->finally_block->stmts, in_switch, j);
        }
        else if (auto* sw = std::get_if<SwitchStmt>(&x.v))
        {
            for (const SwitchCase& c : sw->cases)
                find_jumps(c.stmts, true, j);
        }
        // A loop owns its "break" and its "continue".
    }

    // A switch with string labels becomes a block. The block has a local with the value and an
    // if / else-if chain. C++ cannot switch on a string.
    //   { const auto& __sw_1 = s; if (__sw_1 == "a" || __sw_1 == "b") { ... } else { ... } }
    // A "break" at the end of a case is dropped. Another "break" that leaves the switch needs
    // a C++ construct, so the chain goes in "do { ... } while (false);".
    void string_switch(StmtP& s)
    {
        SwitchStmt& sw = std::get<SwitchStmt>(s->v);
        std::vector<SwitchCase>& cs = sw.cases;
        std::set<std::string> seen;
        Jumps jumps;
        for (size_t i = 0; i < cs.size(); ++i)
        {
            SwitchCase& c = cs[i];
            for (size_t k = 0; k < c.labels.size(); ++k)
            {
                const std::string& t = std::get<StringExpr>(c.labels[k]->v).text;
                if (!c.is_default && !seen.insert(t).second)
                    error(k < c.label_pos.size() ? c.label_pos[k] : c.pos, "duplicate case label " + t);
            }
            if (!c.stmts.empty() && c.stmts.back() && std::holds_alternative<BreakStmt>(c.stmts.back()->v))
                c.stmts.pop_back();
            find_jumps(c.stmts, false, jumps);
        }
        if (jumps.brk && jumps.cont)
        {
            error(sw.pos, "a string switch cannot have both a nested 'break' and a 'continue'");
            return;
        }
        const std::string name = "__sw_" + std::to_string(++string_switches);
        auto body_of = [](SwitchCase& c, uint32_t pos)
        {
            BlockStmt b;
            b.pos = pos;
            b.stmts = std::move(c.stmts);
            return make_stmt(std::move(b));
        };
        StmtP chain;
        for (SwitchCase& c : cs)
            if (c.is_default)
                chain = body_of(c, c.default_pos != 0 ? c.default_pos : c.pos);
        for (size_t i = cs.size(); i-- > 0;)
        {
            SwitchCase& c = cs[i];
            if (c.is_default)
                continue;
            ExprP cond;
            for (ExprP& l : c.labels)
            {
                ExprP eq = make_expr(CallExpr{raw("hot::case_eq", 0), {}, 0});
                std::get<CallExpr>(eq->v).args.push_back(raw(name, 0));
                std::get<CallExpr>(eq->v).args.push_back(std::move(l));
                cond = cond ? make_expr(BinaryExpr{"||", std::move(cond), std::move(eq), 0}) : std::move(eq);
            }
            IfStmt n;
            n.cond = std::move(cond);
            n.then = body_of(c, 0);
            n.otherwise = std::move(chain);
            n.pos = c.pos;
            chain = make_stmt(std::move(n));
        }
        BlockStmt out;
        out.pos = sw.pos;
        out.end_pos = sw.end_pos;
        VarDeclStmt v;
        v.type = "const auto&";
        v.name = name;
        v.init = std::move(sw.subject);
        out.stmts.push_back(make_stmt(std::move(v)));
        if (chain && jumps.brk)
        {
            BlockStmt inner;
            inner.stmts.push_back(std::move(chain));
            DoWhileStmt dw;
            dw.body = make_stmt(std::move(inner));
            dw.cond = raw("false", 0);
            chain = make_stmt(std::move(dw));
        }
        if (chain)
            out.stmts.push_back(std::move(chain));
        s->v = std::move(out);
    }
};

} // namespace

std::string static_fn_symbol(const std::string& owner, const std::string& name)
{
    return owner.empty() ? "hot_fn_" + name : owner + "__s_" + name;
}

void lower_block(ast::BlockStmt& b, RCtx& cx, Diagnostics& diag)
{
    Lowerer{cx, diag}.block(b);
}

void lower_expr(ast::ExprP& e, RCtx& cx, Diagnostics& diag, const std::string& target_type)
{
    Lowerer lw{cx, diag};
    if (!target_type.empty())
        lw.coerce(e, target_type); // a class handle to an interface field or parameter
    if (cx.typed_init && e)
        lw.nested_collection(e);
    lw.expr(e);
}

void lower_base_arg(ast::ExprP& e, RCtx& cx, Diagnostics& diag)
{
    const Expr* x = e.get();
    while (x && std::holds_alternative<ParenExpr>(x->v))
        x = std::get<ParenExpr>(x->v).inner.get();
    if (const auto* u = x ? std::get_if<UnaryExpr>(&x->v) : nullptr; u && !u->postfix && u->op == "&" && u->operand)
    {
        Lowerer{cx, diag}.error(u->pos ? u->pos : pos_of(*u->operand),
            "'&' is not allowed in base(...): a constructor parameter ends with the constructor");
        return;
    }
    lower_expr(e, cx, diag);
}

void check_weak_new(const ast::ExprP& e, RCtx& cx, Diagnostics& diag)
{
    Lowerer{cx, diag}.reject_weak_new(e);
}

void lower_value_init(ast::ExprP& e, const std::string& type, RCtx& cx, Diagnostics& diag)
{
    Lowerer lw{cx, diag};
    if (lw.is_value_object(type))
    { // a value object field: null keeps the default constructor of hot::CellValue
        lw.value_object_init(e, type, true);
        lw.expr(e);
        return;
    }
    if (!e)
    { // a "box T f;" field runs "new T()"
        ast::NewExpr n;
        n.type = type;
        n.implicit = true;
        e = make_expr(std::move(n));
    }
    lw.value_wrap(e, type);
    lw.expr(e);
}

} // namespace hotc
