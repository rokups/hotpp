// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The "unsafe" gates (design 06 "Unsafe code"). Safe code is the code outside an "unsafe { }" block.
// The gates read the declared type trees of the locals, the parameters and the fields. A name with
// no tree has no known type: it passes. A "var" local takes the tree of its initializer, else the raw
// pointer type that libclang gives for it.
// shortcut: an index or arithmetic directly on a native call ("a.Find()[5]") passes; add a libclang
// query for each such call when the AST can keep the answer.
#include "check.h"

#include "ast_walk.h"
#include "builtin_types.h"

#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace hotc
{

namespace
{

using namespace ast;
using Mark = TypeRef::Mark;

bool is_pointer(const TypeRef* t)
{
    return t && t->kind == TypeRef::Kind::Name && !t->marks.empty() && t->marks.back().kind == Mark::Kind::Pointer;
}

struct UnsafeGates
{
    const ClassDef& cd;
    const TypeModel& types;
    const LineMap& map;
    Diagnostics& diag;
    std::map<std::string, const TypeRef*> fields;
    std::vector<std::map<std::string, const TypeRef*>> scopes;
    const std::vector<Param>* lambda_params = nullptr; // the parameters of the next block
    int unsafe_depth = 0;
    std::deque<TypeRef> natives = {}; // the trees that come from a libclang type text
    std::set<std::string> iterators = {}; // the "var" locals that hold a container iterator

    void gate(uint32_t pos, const std::string& what)
    {
        if (unsafe_depth == 0)
            diag.add(pos, map, what + " needs an 'unsafe { }' block");
    }

    // "auto" has no known type, as "var".
    void declare(const std::string& name, const TypeRef& t)
    {
        const bool known = !t.empty() && !(t.path.size() == 1 && t.path[0] == "auto" && t.marks.empty());
        if (!scopes.empty())
            scopes.back()[name] = known ? &t : nullptr;
    }

    // The raw pointer tree of the libclang type text "text", or null. A counted handle is not raw.
    const TypeRef* native_pointer(std::string text)
    {
        while (!text.empty() && (text.back() == '&' || text.back() == ' '))
            text.pop_back();
        if (text.empty() || text.back() != '*')
            return nullptr;
        text.pop_back();
        while (!text.empty() && text.back() == ' ')
            text.pop_back();
        if (text.rfind("const ", 0) == 0)
            text.erase(0, 6);
        if (types.is_handle(text) && !types.is_script_class(text))
            return nullptr;
        TypeRef t;
        t.kind = TypeRef::Kind::Name;
        t.path = {text};
        t.marks.emplace_back();
        natives.push_back(std::move(t));
        return &natives.back();
    }

    bool is_native(const TypeRef* t) const
    {
        for (const TypeRef& n : natives)
            if (&n == t)
                return true;
        return false;
    }

    static bool builtin(const std::string& name)
    {
        for (const BuiltinType& b : builtin_types())
            if (name == b.script || (b.alias && name == b.alias) || name == b.cpp)
                return true;
        return false;
    }

    // libclang gives "T*" for a pointer iterator ("eastl::vector<T>::iterator"), so the name of the
    // call tells an iterator from a raw pointer.
    // shortcut: a list of names; ask libclang for the written return type when this list is wrong.
    bool is_iterator(const Expr& e) const
    {
        if (const auto* b = std::get_if<BinaryExpr>(&e.v))
            return b->lhs && is_iterator(*b->lhs);
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && is_iterator(*p->inner);
        if (const auto* n = std::get_if<NameExpr>(&e.v))
            return n->parts.size() == 1 && iterators.count(n->parts[0]) != 0;
        const auto* c = std::get_if<CallExpr>(&e.v);
        if (!c || !c->callee)
            return false;
        static const std::set<std::string> names{"begin", "end", "cbegin", "cend", "rbegin", "rend", "find", "find_if",
            "find_as", "lower_bound", "upper_bound", "erase", "insert", "emplace", "min_element", "max_element",
            "remove", "remove_if", "unique", "partition", "erase_first", "erase_first_unsorted", "erase_last",
            "erase_last_unsorted", "erase_unsorted", "find_first_of", "adjacent_find", "next", "prev"};
        const auto* n = std::get_if<NameExpr>(&c->callee->v);
        const auto* m = std::get_if<MemberExpr>(&c->callee->v);
        return (n && !n->parts.empty() && names.count(n->parts.back())) || (m && names.count(m->name));
    }

    // The tree of a "var" local, or null.
    const TypeRef* var_tree(const VarDeclStmt& d)
    {
        const TypeRef* t = d.init ? tree_of(*d.init) : nullptr;
        if (!t && d.init && is_iterator(*d.init))
        {
            iterators.insert(d.name); // shortcut: the set has no scopes; a later same name is not gated
            return nullptr;
        }
        return t ? t : native_pointer(d.native_type);
    }

    const TypeRef* name_tree(const std::string& n) const
    {
        for (auto s = scopes.rbegin(); s != scopes.rend(); ++s)
            if (auto it = s->find(n); it != s->end())
                return it->second;
        auto f = fields.find(n);
        return f == fields.end() ? nullptr : f->second;
    }

    // The declared tree of an expression, or null.
    const TypeRef* tree_of(const Expr& e) const
    {
        if (const auto* n = std::get_if<NameExpr>(&e.v))
            return n->parts.size() == 1 ? name_tree(n->parts[0]) : nullptr;
        if (const auto* m = std::get_if<MemberExpr>(&e.v); m && m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
        {
            auto f = fields.find(m->name);
            return f == fields.end() ? nullptr : f->second;
        }
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner ? tree_of(*p->inner) : nullptr;
        if (const auto* u = std::get_if<UnaryExpr>(&e.v); u && !u->type_tree.empty())
            return &u->type_tree; // a cast "(T)x"
        if (const auto* c = std::get_if<CallExpr>(&e.v); c && c->callee)
            return return_tree(*c);
        return nullptr;
    }

    // The declared return tree of a call of an own method ("M()" or "this.M()"), or null.
    const TypeRef* return_tree(const CallExpr& c) const
    {
        std::string name;
        if (const auto* n = std::get_if<NameExpr>(&c.callee->v); n && n->parts.size() == 1 && !name_tree(n->parts[0]))
            name = n->parts[0];
        else if (const auto* m = std::get_if<MemberExpr>(&c.callee->v);
            m && m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
            name = m->name;
        for (const std::vector<Method>* list : {&cd.methods, &cd.statics})
            for (const Method& m : *list)
                if (!name.empty() && m.written_name() == name && m.params.size() >= c.args.size()
                    && !m.ret_tree.empty())
                    return &m.ret_tree;
        return nullptr;
    }

    bool related(const std::string& a, const std::string& b) const
    {
        return a == b || types.derives_from(a, b) || types.derives_from(b, a);
    }

    // The class that a value of the tree points to or holds: "T*", a handle "T", or a smart pointer
    // "X<T>" of a handle template ("shared_ptr", "unique_ptr", a stub template). Empty: none.
    std::string pointee(const TypeRef& t) const
    {
        if (t.kind != TypeRef::Kind::Name)
            return {};
        if (t.marks.size() == 1 && t.marks[0].kind == Mark::Kind::Pointer)
            return type_name(t);
        if (!t.marks.empty())
            return {};
        if (t.has_args)
            return !t.path.empty() && !t.args.empty() && types.is_handle_template(t.path.back()) ? type_name(t.args[0])
                                                                                                  : std::string();
        const std::string n = type_name(t);
        return types.is_handle(n) ? n : std::string();
    }

    // "(T*)x": safe when x is a "U*", a handle or a smart pointer of a class U related to T.
    void cast(const UnaryExpr& u)
    {
        const TypeRef& to = u.type_tree;
        if (!is_pointer(&to) || !u.operand)
            return;
        const TypeRef* from = tree_of(*u.operand);
        if (!from)
            return; // shortcut: an operand with no declared tree passes; gate it when expressions have trees
        const std::string a = pointee(*from);
        if (a == "void")
            gate(u.pos, "a cast from 'void*'");
        // The libclang name of a class can differ from the script name: such a class is not known.
        else if (is_native(from) && !(builtin(a) && builtin(type_name(to))))
            return;
        else if (to.marks.size() != 1 || a.empty() || !related(a, type_name(to)))
            gate(u.pos, "a pointer cast");
    }

    // "*x" of a class calls its operator*. Safe for a pointer, a "T?", a handle and a smart pointer.
    void star(const UnaryExpr& u)
    {
        const TypeRef* t = u.operand ? tree_of(*u.operand) : nullptr;
        if (t && t->kind == TypeRef::Kind::Name && t->marks.empty() && !t->handle && pointee(*t).empty()
            && !types.is_shared_like(type_name(*t)))
            gate(u.pos, "'operator*' of a type without a safety contract");
    }

    // A field of a union: "u.x" with "u" a union or a pointer to a union.
    void union_field(const TypeRef* t, uint32_t pos)
    {
        if (t && t->kind == TypeRef::Kind::Name && (t->marks.empty() || is_pointer(t)) && t->marks.size() <= 1
            && types.is_union(type_name(*t)))
            gate(pos, "a union field");
    }

    void on_expr(const Expr& e)
    {
        if (const auto* b = std::get_if<BinaryExpr>(&e.v))
        {
            const bool add = b->op == "+" || b->op == "-" || b->op == "+=" || b->op == "-=";
            if (add && b->lhs && b->rhs && (is_pointer(tree_of(*b->lhs)) || (b->op == "+" && is_pointer(tree_of(*b->rhs)))))
                gate(b->pos, "pointer arithmetic");
        }
        else if (const auto* u = std::get_if<UnaryExpr>(&e.v))
        {
            if ((u->op == "++" || u->op == "--") && u->operand && is_pointer(tree_of(*u->operand)))
                gate(u->pos, "pointer arithmetic");
            else if (!u->type_tree.empty())
                cast(*u);
            else if (u->op == "*" && !u->postfix)
                star(*u);
        }
        else if (const auto* ix = std::get_if<IndexExpr>(&e.v))
        {
            if (ix->obj && is_pointer(tree_of(*ix->obj)))
                gate(ix->pos, "a pointer index");
        }
        else if (const auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (m->obj)
                union_field(tree_of(*m->obj), m->pos);
        }
        else if (const auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (n->parts.size() > 1)
                union_field(name_tree(n->parts[0]), n->pos);
        }
        else if (const auto* l = std::get_if<LambdaExpr>(&e.v))
            lambda_params = &l->params;
    }

    void on_stmt(const Stmt& s)
    {
        if (const auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            const TypeRef& t = d->type_tree;
            const bool var = t.empty() || (t.path.size() == 1 && t.path[0] == "auto" && t.marks.empty());
            const TypeRef* v = var && !scopes.empty() ? var_tree(*d) : nullptr;
            if (v)
                scopes.back()[d->name] = v;
            else
                declare(d->name, t);
        }
        else if (const auto* fo = std::get_if<ForOfStmt>(&s.v))
            declare(fo->name, fo->type_tree);
        else if (const auto* b = std::get_if<BlockStmt>(&s.v); b && b->is_unsafe)
            ++unsafe_depth;
    }

    // Walks a body or a field initializer ("block" or "init") with the parameters in scope.
    void body(const std::vector<Param>& params, const BlockStmt* block, const Expr* init = nullptr)
    {
        scopes.assign(1, {});
        iterators.clear();
        for (const Param& p : params)
            declare(p.name, p.type_tree);
        auto fe = [&](const Expr& e) { on_expr(e); };
        auto fs = [&](const Stmt& s) { on_stmt(s); };
        auto w = walk::make_walker(fe, fs);
        w.block_begin = [&]
        {
            scopes.emplace_back();
            if (lambda_params)
                for (const Param& p : *std::exchange(lambda_params, nullptr))
                    declare(p.name, p.type_tree);
        };
        w.block_end = [&] { scopes.pop_back(); };
        w.stmt_end = [&](const Stmt& s)
        {
            if (const auto* b = std::get_if<BlockStmt>(&s.v); b && b->is_unsafe)
                --unsafe_depth;
        };
        if (block)
            w.block(*block);
        if (init)
            w.expr(*init);
    }

    void run()
    {
        for (const Field& f : cd.fields)
            fields[f.name] = f.type_tree.empty() ? nullptr : &f.type_tree;
        for (const std::vector<Method>* list : {&cd.methods, &cd.statics, &cd.dtors})
            for (const Method& m : *list)
                body(m.params, &m.body);
        for (const Ctor& c : cd.ctors)
            body(c.params, &c.body);
        for (const std::vector<Property>* list : {&cd.props, &cd.sprops})
            for (const Property& p : *list)
            {
                if (p.init)
                    body({}, nullptr, p.init.get());
                if (p.get_body)
                    body({}, &*p.get_body);
                if (p.set_body)
                {
                    Param value; // the setter has the implicit parameter "value"
                    value.name = "value";
                    value.type_tree = p.type_tree;
                    body({value}, &*p.set_body);
                }
            }
        for (const std::vector<Field>* list : {&cd.fields, &cd.svars, &cd.consts})
            for (const Field& f : *list)
                if (f.init)
                    body({}, nullptr, f.init.get());
    }
};

} // namespace

void check_unsafe_gates(const ClassDef& cd, const TypeModel& types, const LineMap& map, Diagnostics& diag)
{
    UnsafeGates{cd, types, map, diag, {}, {}, nullptr, 0, {}, {}}.run();
}

} // namespace hotc
