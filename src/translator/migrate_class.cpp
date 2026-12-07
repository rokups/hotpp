// MIGRATION-TEMP: remove after migration (rules "class_value", "handle_value_init", "weak_attr", "box_struct" and "handle_mark")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The migrate rules for the surface type names Value<C>, Weak<T> and Box<S>. Each rule keeps the
// generated C++ the same. The rules read the text with the comments and the literals blanked.
#include "migrate.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace hotc
{

namespace
{

bool id_char(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool blank(char c)
{
    return std::isspace(static_cast<unsigned char>(c));
}

// The text with each comment and each literal blanked. The size and the line breaks stay.
// shortcut: an interpolation hole that holds a quote can confuse the scan, a person fixes the rare case.
std::string masked(const std::string& t)
{
    std::string m = t;
    const size_t n = t.size();
    const auto clear = [&](size_t from, size_t to)
    {
        for (size_t k = from; k < to && k < n; ++k)
            if (m[k] != '\n')
                m[k] = ' ';
    };
    for (size_t i = 0; i < n;)
    {
        const char c = t[i];
        if (c == '/' && i + 1 < n && (t[i + 1] == '/' || t[i + 1] == '*'))
        {
            const size_t e = t[i + 1] == '/' ? t.find('\n', i) : t.find("*/", i + 2);
            const size_t end = e == std::string::npos ? n : (t[i + 1] == '/' ? e : e + 2);
            clear(i, end);
            i = end;
        }
        else if (c == '"' || c == '\'')
        {
            size_t e = i + 1;
            for (; e < n && t[e] != c; ++e)
                if (t[e] == '\\')
                    ++e;
            clear(i + 1, e);
            i = e + 1;
        }
        else
            ++i;
    }
    return m;
}

// The index after the blanks that precede "p" (a position just after a token).
size_t skip_back(const std::string& m, size_t p)
{
    while (p > 0 && blank(m[p - 1]))
        --p;
    return p;
}

size_t skip_fwd(const std::string& m, size_t p)
{
    while (p < m.size() && blank(m[p]))
        ++p;
    return p;
}

// The word that ends at "end" (the position after the last character). Empty when there is none.
std::string word_before(const std::string& m, size_t end)
{
    size_t b = end;
    while (b > 0 && id_char(m[b - 1]))
        --b;
    return m.substr(b, end - b);
}

// The index of the bracket that closes the one at "open" ("(", "[" or "<"). npos when there is none.
size_t close_of(const std::string& m, size_t open)
{
    const char o = m[open];
    const char c = o == '(' ? ')' : o == '[' ? ']' : '>';
    int depth = 0;
    for (size_t i = open; i < m.size(); ++i)
    {
        if (m[i] == o)
            ++depth;
        else if (m[i] == c && --depth == 0)
            return i;
    }
    return std::string::npos;
}

// The text range "[b, e)" of the type after "[weak]" and the edits that remove "weak" from its list.
struct WeakUse
{
    bool ok = false;
    size_t type_begin = 0; // the "$" of "$T", or the first character of another type
    size_t type_end = 0;
    bool handle = false; // the type starts with "$"
    size_t list_begin = 0, list_remove = 0; // the range of the text that goes away
};

// Reads the attribute list that holds the word "weak" at "w". "ok" is false when the type after the
// list is not "$T".
WeakUse read_weak(const std::string& m, size_t w)
{
    WeakUse u;
    size_t lb = w;
    while (lb > 0 && m[lb] != '[')
        --lb;
    if (m[lb] != '[')
        return u;
    const size_t rb = close_of(m, lb);
    if (rb == std::string::npos || rb < w)
        return u;
    // The items of the list, split at the commas of the top level.
    std::vector<std::pair<size_t, size_t>> items;
    size_t from = lb + 1;
    int depth = 0;
    for (size_t i = lb + 1; i <= rb; ++i)
    {
        if (m[i] == '(' || m[i] == '[')
            ++depth;
        else if ((m[i] == ')' || m[i] == ']') && i < rb)
            --depth;
        else if ((m[i] == ',' && depth == 0) || i == rb)
        {
            items.emplace_back(from, i);
            from = i + 1;
        }
    }
    size_t k = 0;
    while (k < items.size() && !(items[k].first <= w && w < items[k].second))
        ++k;
    if (k == items.size())
        return u;
    if (items.size() == 1)
    {
        // The whole list. A list alone on its line takes the line. Else the blanks after it go too.
        size_t b = lb, e = rb + 1;
        size_t lbk = b, le = e;
        while (lbk > 0 && (m[lbk - 1] == ' ' || m[lbk - 1] == '\t'))
            --lbk;
        while (le < m.size() && (m[le] == ' ' || m[le] == '\t' || m[le] == '\r'))
            ++le;
        if ((lbk == 0 || m[lbk - 1] == '\n') && le < m.size() && m[le] == '\n')
        {
            b = lbk;
            e = le + 1;
        }
        else
            e = le;
        u.list_begin = b;
        u.list_remove = e - b;
    }
    else if (k == 0)
    {
        u.list_begin = items[0].first;
        u.list_remove = skip_fwd(m, items[1].first) - items[0].first;
    }
    else
    {
        u.list_begin = items[k - 1].second;
        u.list_remove = items[k].second - items[k - 1].second;
    }
    // The type: the modifiers, then "$T" or "$ns.T<args>".
    size_t p = skip_fwd(m, rb + 1);
    while (p < m.size() && std::isalpha(static_cast<unsigned char>(m[p])))
    {
        size_t e = p;
        while (e < m.size() && id_char(m[e]))
            ++e;
        const size_t next = skip_fwd(m, e);
        if (next == e || next >= m.size() || !(std::isalpha(static_cast<unsigned char>(m[next])) || m[next] == '$'))
            break;
        p = next;
    }
    u.type_begin = p;
    if (p >= m.size() || m[p] != '$')
    {
        u.type_end = p;
        return u;
    }
    size_t e = p + 1;
    while (e < m.size() && (id_char(m[e]) || m[e] == '.' || (m[e] == ':' && e + 1 < m.size() && m[e + 1] == ':')))
        e += m[e] == ':' ? 2 : 1;
    if (e == p + 1)
        return u;
    if (e < m.size() && m[e] == '<')
    {
        const size_t c = close_of(m, e);
        if (c == std::string::npos)
            return u;
        e = c + 1;
    }
    u.type_end = e;
    u.handle = true;
    u.ok = true;
    return u;
}

// The line and the column of a byte offset.
SourcePos pos_at(const std::string& text, size_t offset)
{
    SourcePos pos{1, 1};
    for (size_t i = 0; i < offset; ++i)
        if (text[i] == '\n')
            pos = {pos.line + 1, 1};
        else
            ++pos.col;
    return pos;
}

// The names that the marks of one kind give.
std::set<std::string> names_of(const MigrateInput& in, MigrateMarkKind kind)
{
    std::set<std::string> out;
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == kind)
            out.insert(mk.name);
    return out;
}

// The start of the type after each "[weak]" list: the rules for "C" and "$S" leave it to "weak_attr".
std::set<size_t> weak_types(const MigrateInput& in, const std::string& m)
{
    std::set<size_t> out;
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == MigrateMarkKind::WeakAttr && mk.offset < m.size())
            out.insert(read_weak(m, mk.offset).type_begin);
    return out;
}

// True when the class name at "r" is in the header of a class: its own name or a base.
bool in_class_header(const std::string& m, size_t at)
{
    size_t b = at;
    while (b > 0 && m[b - 1] != '{' && m[b - 1] != '}' && m[b - 1] != ';')
        --b;
    for (size_t i = b; i < at; ++i)
    {
        if (!id_char(m[i]) || (i > 0 && id_char(m[i - 1])))
            continue;
        size_t e = i;
        while (e < at && id_char(m[e]))
            ++e;
        const std::string w = m.substr(i, e - i);
        if (w == "class" || w == "struct" || w == "interface")
            return true;
        i = e - 1;
    }
    return false;
}

} // namespace

// Rule "class_value": a bare script class (the old box) in a type becomes Value<C>. The uses
// "new C(", "C.Member", "$C", a class header, a constructor name and a type test stay. "var x = new C(..);"
// becomes "Value<C> x = new C(..);".
void migrate_class_value(const MigrateInput& in, MigrateOutput& out)
{
    const std::set<std::string> boxes = names_of(in, MigrateMarkKind::BoxClass);
    if (boxes.empty())
        return;
    const std::string m = masked(in.text);
    const std::set<size_t> weak = weak_types(in, m);
    for (const ResolvedRef& r : in.refs)
    {
        if (r.kind != RefKind::Class || r.is_decl || r.offset + r.length > m.size())
            continue;
        const std::string name = in.text.substr(r.offset, r.length);
        if (!boxes.count(name))
            continue;
        const size_t before = skip_back(m, r.offset);
        const size_t after = skip_fwd(m, r.offset + r.length);
        const char prev = before > 0 ? m[before - 1] : 0;
        const char next = after < m.size() ? m[after] : 0;
        const std::string prev_word = id_char(prev) ? word_before(m, before) : std::string();
        if (weak.count(r.offset))
        {
            out.findings.push_back({r.pos, "a weak reference of the class '" + name + "' needs the handle form: write [weak] $"
                + name + " and run the migration again"});
            continue;
        }
        if (prev == '$' || prev_word == "is" || prev_word == "as" || prev_word == "operator" || prev == '~')
            continue;
        if (next == '.' || next == '(' || (next == ':' && after + 1 < m.size() && m[after + 1] == ':'))
        {
            // "new C(" with "var x =" before it: the local is the box.
            if (next == '(' && prev_word == "new")
            {
                const size_t nw = before - 3;
                const size_t eq = skip_back(m, nw);
                const size_t var_end = eq > 0 && m[eq - 1] == '=' ? skip_back(m, eq - 1) : 0;
                const size_t id_end = var_end;
                size_t id_begin = id_end;
                while (id_begin > 0 && id_char(m[id_begin - 1]))
                    --id_begin;
                const size_t var_at = skip_back(m, id_begin);
                const size_t close = close_of(m, after);
                if (id_begin < id_end && var_at >= 3 && word_before(m, var_at) == "var" && close != std::string::npos
                    && skip_fwd(m, close + 1) < m.size() && m[skip_fwd(m, close + 1)] == ';')
                    out.edits.push_back({static_cast<uint32_t>(var_at - 3), 3, "Value<" + name + ">"});
            }
            continue;
        }
        if (prev == '<')
        {
            const size_t open = before - 1;
            const std::string g = word_before(m, skip_back(m, open));
            if (g == "Value" || g == "Box" || g == "Weak")
                continue;
        }
        if (prev == '(' && word_before(m, skip_back(m, before - 1)) == "nameof")
            continue;
        if (in_class_header(m, r.offset))
            continue;
        out.edits.push_back({r.offset, r.length, "Value<" + name + ">"});
    }
}

// Rule "handle_value_init": a field or a local of a handle class with no initializer gets
// "= new T()". The marks come from the resolver.
void migrate_handle_value_init(const MigrateInput& in, MigrateOutput& out)
{
    const std::string m = masked(in.text);
    const auto first = [&](size_t offset) { return std::lower_bound(in.refs.begin(), in.refs.end(), offset,
        [](const ResolvedRef& r, size_t o) { return r.offset < o; }); };
    for (const MigrateMark& mk : in.marks)
    {
        if (mk.kind != MigrateMarkKind::HandleValueInit || mk.offset >= m.size())
            continue;
        // The ref of the declared name: at the mark for a local, near it for a field.
        const ResolvedRef* ref = nullptr;
        for (auto it = first(mk.offset); it != in.refs.end() && it->offset <= mk.offset + 64; ++it)
            if (it->is_decl && it->length == mk.name.size() && in.text.compare(it->offset, it->length, mk.name) == 0)
            {
                ref = &*it;
                break;
            }
        if (!ref)
            continue;
        // The type text before the name: "Node", "ns.Node", "Handle<Node>".
        size_t p = skip_back(m, ref->offset);
        const size_t end = p;
        if (p == 0 || m[p - 1] == ',')
        {
            out.findings.push_back({ref->pos, "the declaration of '" + mk.name + "' has no initializer: write '= new T()' by hand"});
            continue;
        }
        while (p > 0)
        {
            if (id_char(m[p - 1]) || m[p - 1] == '.' || m[p - 1] == ':')
                --p;
            else if (m[p - 1] == '>')
            {
                size_t depth = 0, q = p;
                while (q > 0)
                {
                    --q;
                    if (m[q] == '>')
                        ++depth;
                    else if (m[q] == '<' && --depth == 0)
                        break;
                }
                if (depth != 0)
                    break;
                p = q;
            }
            else
                break;
        }
        if (p == end || !(std::isalpha(static_cast<unsigned char>(m[p])) || m[p] == '_'))
        {
            out.findings.push_back({ref->pos, "the declaration of '" + mk.name + "' has no initializer: write '= new T()' by hand"});
            continue;
        }
        out.edits.push_back({ref->offset + ref->length, 0, " = new " + in.text.substr(p, end - p) + "()"});
    }
}

// Rule "weak_attr": "[weak] $T name" becomes "Weak<T> name". The other attributes of the list stay.
void migrate_weak_attr(const MigrateInput& in, MigrateOutput& out)
{
    const std::string m = masked(in.text);
    for (const MigrateMark& mk : in.marks)
    {
        if (mk.kind != MigrateMarkKind::WeakAttr || mk.offset >= m.size())
            continue;
        const WeakUse u = read_weak(m, mk.offset);
        if (!u.ok)
        {
            out.findings.push_back({pos_at(in.text, mk.offset), "[weak] needs the handle form '$T': write it by hand"});
            continue;
        }
        out.edits.push_back({static_cast<uint32_t>(u.list_begin), static_cast<uint32_t>(u.list_remove), ""});
        out.edits.push_back({static_cast<uint32_t>(u.type_begin), static_cast<uint32_t>(u.type_end - u.type_begin),
            "Weak<" + in.text.substr(u.type_begin + 1, u.type_end - u.type_begin - 1) + ">"});
    }
}

// Rule "box_struct": "$S" of a script struct becomes Box<S>. "new $S(" stays. The "$S" after "[weak]"
// goes to the rule "weak_attr".
void migrate_box_struct(const MigrateInput& in, MigrateOutput& out)
{
    const std::set<std::string> structs = names_of(in, MigrateMarkKind::BoxStruct);
    if (structs.empty())
        return;
    const std::string m = masked(in.text);
    const std::set<size_t> weak = weak_types(in, m);
    for (const ResolvedRef& r : in.refs)
    {
        if (r.kind != RefKind::Class || r.is_decl || r.offset == 0 || r.offset + r.length > m.size()
            || m[r.offset - 1] != '$' || weak.count(r.offset - 1))
            continue;
        const std::string name = in.text.substr(r.offset, r.length);
        if (!structs.count(name))
            continue;
        const size_t before = skip_back(m, r.offset - 1);
        if (before >= 3 && word_before(m, before) == "new")
            continue;
        out.edits.push_back({r.offset - 1, r.length + 1, "Box<" + name + ">"});
    }
}

// Rule "handle_mark": "$T" becomes "T", a class name is the handle. The parser gives the "$" and the
// name of each handle type tree. "$S" of a script struct becomes "Box<S>": the same edit as the rule
// "box_struct" gives, so the tool applies only one of the two. The type after "[weak]" goes to the
// rule "weak_attr". The cast "($T)x" of a class has no new form yet: the rule reports it.
void migrate_handle_mark(const MigrateInput& in, MigrateOutput& out)
{
    const std::set<std::string> structs = names_of(in, MigrateMarkKind::BoxStruct);
    std::set<size_t> casts;
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == MigrateMarkKind::HandleCast)
            casts.insert(mk.offset);
    const std::string m = masked(in.text);
    std::vector<std::pair<size_t, size_t>> weak;
    for (const MigrateMark& mk : in.marks)
        if (mk.kind == MigrateMarkKind::WeakAttr && mk.offset < m.size())
            if (const WeakUse u = read_weak(m, mk.offset); u.ok)
                weak.emplace_back(u.type_begin, u.type_end);
    for (const MigrateMark& mk : in.marks)
    {
        if (mk.kind != MigrateMarkKind::HandleMark || mk.length == 0 || mk.offset + mk.length > in.text.size()
            || std::any_of(weak.begin(), weak.end(), [&](const auto& w) { return w.first <= mk.offset && mk.offset < w.second; }))
            continue;
        const auto at = static_cast<uint32_t>(mk.offset);
        if (structs.count(mk.name))
            out.edits.push_back({at, static_cast<uint32_t>(mk.length), "Box<" + in.text.substr(mk.offset + 1, mk.length - 1) + ">"});
        else if (casts.count(mk.offset))
            out.findings.push_back({pos_at(in.text, mk.offset), "the cast to the handle '($" + mk.name + ")' has no new form yet: keep it"});
        else
            out.edits.push_back({at, 1, ""});
    }
}

} // namespace hotc
