// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "surface_types.h"

#include "ast_walk.h"
#include "parser/generics.h"

#include <cctype>
#include <set>
#include <tuple>

namespace hotc
{

using namespace ast;

std::vector<SurfaceUse>*& surface_use_sink()
{
    thread_local std::vector<SurfaceUse>* sink = nullptr;
    return sink;
}

const GenericContext*& surface_generics()
{
    thread_local const GenericContext* gen = nullptr;
    return gen;
}

namespace
{

constexpr const char* kWeakPlace = "Weak<T> is valid only as the full type of a field, a parameter or a local";

bool id_char(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The index of the ">" that closes the "<" at "open". The text size when there is none.
size_t close_angle(const std::string& t, size_t open)
{
    int depth = 0;
    for (size_t i = open; i < t.size(); ++i)
    {
        if (t[i] == '<')
            ++depth;
        else if (t[i] == '>' && --depth == 0)
            return i;
    }
    return t.size();
}

// True when the text names a type parameter of a generic declaration. The use is then not known
// yet: the instantiation reads the declaration again with the real type.
bool has_type_param(const GenericContext& gen, const std::string& t)
{
    for (size_t i = 0; i < t.size();)
    {
        if (!id_char(t[i]))
        {
            ++i;
            continue;
        }
        size_t e = i;
        while (e < t.size() && id_char(t[e]))
            ++e;
        const std::string word = t.substr(i, e - i);
        for (const GenericDecl& d : gen.decls)
            for (const std::string& p : d.params)
                if (p == word)
                    return true;
        i = e;
    }
    return false;
}

std::string rewrite(const std::string& t, uint32_t pos, bool whole, std::string* error)
{
    std::string out;
    size_t i = 0;
    while (i < t.size())
    {
        const char c = t[i];
        const bool start = std::isalpha(static_cast<unsigned char>(c)) || c == '_';
        const bool bound = i == 0 || !(id_char(t[i - 1]) || t[i - 1] == ':' || t[i - 1] == '$' || t[i - 1] == '.');
        if (!start || !bound)
        {
            out += c;
            ++i;
            continue;
        }
        size_t e = i;
        while (e < t.size() && id_char(t[e]))
            ++e;
        const std::string word = t.substr(i, e - i);
        size_t open = e;
        while (open < t.size() && t[open] == ' ')
            ++open;
        const GenericContext* gen = surface_generics();
        const bool known = word == "Value" || word == "Weak" || word == "Box";
        if (!known || open >= t.size() || t[open] != '<' || (gen && gen->find(word)))
        {
            out += word;
            i = e;
            continue;
        }
        const size_t close = close_angle(t, open);
        if (close >= t.size())
        {
            out += word;
            i = e;
            continue;
        }
        const std::string inner = rewrite(t.substr(open + 1, close - open - 1), pos, false, error);
        if (word == "Weak")
        {
            if (!(whole && i == 0 && close + 1 == t.size()) && error && error->empty())
                *error = kWeakPlace;
            out += "Weak<" + inner + ">";
        }
        else
        {
            std::vector<SurfaceUse>* sink = surface_use_sink();
            if (sink && (!gen || (gen->record && !has_type_param(*gen, inner))))
                sink->push_back({word == "Box", inner, pos});
            out += (word == "Box" ? "$" : "") + inner;
        }
        i = close + 1;
    }
    return out;
}

// The index of a "Weak<" word in the text, or npos.
size_t find_weak(const std::string& t)
{
    for (size_t i = t.find("Weak<"); i != std::string::npos; i = t.find("Weak<", i + 1))
        if (i == 0 || !(id_char(t[i - 1]) || t[i - 1] == ':' || t[i - 1] == '$' || t[i - 1] == '.'))
            return i;
    return std::string::npos;
}

struct WeakPass
{
    const LineMap& map;
    Diagnostics& diag;

    void bad(uint32_t pos) { diag.add(pos, map, kWeakPlace); }

    // A declaration that can hold a weak handle: "Weak<T>" becomes "$T" and the flag.
    void slot(std::string& type, bool& weak, uint32_t pos, bool plain = true)
    {
        const size_t w = find_weak(type);
        if (w == std::string::npos)
            return;
        if (!plain || w != 0 || type.back() != '>' || close_angle(type, 4) + 1 != type.size())
            return bad(pos);
        std::string inner = type.substr(5, type.size() - 6);
        type = (!inner.empty() && inner[0] == '$' ? "" : "$") + inner;
        weak = true;
    }

    // A place that cannot hold a weak handle.
    void none(const std::string& type, uint32_t pos)
    {
        if (find_weak(type) != std::string::npos)
            bad(pos);
    }

    void param(Param& p)
    {
        slot(p.type, p.weak, p.type_pos ? p.type_pos : p.pos, p.mode == ParamMode::Plain || p.mode == ParamMode::ByVal);
    }

    void body(BlockStmt& b)
    {
        // The walker reads the tree as const. This pass owns the tree.
        auto fe = [&](const Expr& x)
        {
            if (const auto* l = std::get_if<LambdaExpr>(&x.v))
                for (Param& p : const_cast<LambdaExpr*>(l)->params)
                    none(p.type, p.type_pos ? p.type_pos : l->pos);
            else if (const auto* n = std::get_if<NewExpr>(&x.v))
                none(n->type, n->pos);
            else if (const auto* t = std::get_if<TypeTestExpr>(&x.v))
                none(t->type, t->pos);
        };
        auto fs = [&](const Stmt& s)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&const_cast<Stmt&>(s).v))
                slot(d->type, d->weak, d->pos, !d->is_ref);
            else if (const auto* f = std::get_if<ForOfStmt>(&s.v))
                none(f->type, f->pos);
        };
        walk::make_walker(fe, fs).block(b);
    }

    void fn(Method& m)
    {
        none(m.ret, m.pos);
        for (Param& p : m.params)
            param(p);
        body(m.body);
    }

    void field(Field& f) { slot(f.type, f.weak, f.pos); }

    void run(ClassDef& cd)
    {
        for (Field& f : cd.fields)
            field(f);
        for (Property& p : cd.props)
            none(p.type, p.pos);
        for (std::vector<Method>* list : {&cd.methods, &cd.statics})
            for (Method& m : *list)
                fn(m);
        for (Ctor& c : cd.ctors)
        {
            for (Param& p : c.params)
                param(p);
            body(c.body);
        }
        for (Method& d : cd.dtors)
            body(d.body);
    }
};

} // namespace

std::string rewrite_surface_types(const std::string& type, uint32_t pos, std::string* error)
{
    return rewrite(type, pos, true, error);
}

void surface_types(Script& sc, const LineMap& map, Diagnostics& diag)
{
    WeakPass pass{map, diag};
    for (ClassDef& cd : sc.classes)
        pass.run(cd);
    for (InterfaceDef& d : sc.interfaces)
        for (Method& m : d.methods)
        {
            pass.none(m.ret, m.pos);
            for (Param& p : m.params)
                pass.param(p);
        }
    for (Method& m : sc.fns)
        pass.fn(m);
    for (Field& f : sc.vars)
        pass.field(f);
    for (Field& f : sc.consts)
        pass.none(f.type, f.pos);
}

void check_surface_uses(const Script& sc, const TypeModel& types, const LineMap& map, Diagnostics& diag)
{
    std::set<std::tuple<uint32_t, bool, std::string>> seen;
    for (const SurfaceUse& u : sc.surface_uses)
    {
        if (!seen.emplace(u.pos, u.is_box, u.inner).second)
            continue;
        if (u.is_box)
        {
            if (!types.is_script_value(u.inner))
                diag.add(u.pos, map, "Box<S> needs a struct of the script: '" + u.inner + "' is not one");
        }
        else if (types.value_storage(u.inner).empty())
        {
            diag.add(u.pos, map,
                types.is_script_value(u.inner)
                    ? "Value<C> needs a script class: '" + u.inner + "' is a struct. Write '" + u.inner
                        + "' for the value, or 'Box<" + u.inner + ">' for a box"
                    : "Value<C> needs a script class with no native base: '" + u.inner + "' is not one");
        }
    }
}

} // namespace hotc
