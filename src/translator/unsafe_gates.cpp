// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The "unsafe" gates (design 06 "Unsafe code"). Safe code is the code outside an "unsafe { }" block.
// The gates read the declared type trees of the locals, the parameters and the fields. A name with
// no tree ("var", an import) has no known type: it passes.
#include "check.h"

#include "ast_walk.h"

#include <map>
#include <utility>
#include <string>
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
            declare(d->name, d->type_tree);
        else if (const auto* fo = std::get_if<ForOfStmt>(&s.v))
            declare(fo->name, fo->type_tree);
        else if (const auto* b = std::get_if<BlockStmt>(&s.v); b && b->is_unsafe)
            ++unsafe_depth;
    }

    // Walks a body or a field initializer ("block" or "init") with the parameters in scope.
    void body(const std::vector<Param>& params, const BlockStmt* block, const Expr* init = nullptr)
    {
        scopes.assign(1, {});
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
    UnsafeGates{cd, types, map, diag, {}, {}, nullptr, 0}.run();
}

} // namespace hotc
