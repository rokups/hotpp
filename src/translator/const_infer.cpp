// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The const inference. See const_infer.h for the rules.
#include "const_infer.h"

#include "ast_walk.h"
#include "builtin_types.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hotc
{

namespace
{

using namespace ast;

// The name at the root of an access path. "exact" is true when the path is the bare name
// (maybe in parentheses). A path through "*", "." or "[]" is not exact. A cast to a reference type
// keeps the path. Any other cast makes a value, so it has no root.
struct Root
{
    const std::string* name = nullptr;
    bool exact = false;
    bool of_this = false; // "this.f": a local cannot hide it
    size_t depth = 0; // the number of the steps after the name
};

// The calls that a path goes through: none, "front()", "back()" and "at()", or each call on an object.
enum class Through
{
    None,
    Element,
    Any
};

Root root_of(const Expr& e, bool this_paths = false, Through calls = Through::None)
{
    const auto step = [&](const ExprP& obj)
    {
        Root r = obj ? root_of(*obj, this_paths, calls) : Root{};
        r.exact = false;
        ++r.depth;
        return r;
    };
    // "this": with "this_paths" the root is the name "this".
    static const std::string kThis = "this";
    if (this_paths && std::holds_alternative<ThisExpr>(e.v))
        return {&kThis, true};
    if (auto* n = std::get_if<NameExpr>(&e.v))
    {
        if (n->parts.empty())
            return {};
        return {&n->parts[0], n->parts.size() == 1, false, n->parts.size() - 1};
    }
    if (auto* m = std::get_if<MemberExpr>(&e.v))
    {
        // "this.f": with "this_paths" the root is the field "f".
        if (this_paths && m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
            return {&m->name, true, true};
        return step(m->obj);
    }
    if (auto* ix = std::get_if<IndexExpr>(&e.v))
        return step(ix->obj);
    if (auto* c = std::get_if<CallExpr>(&e.v); c && c->callee && calls != Through::None)
    {
        auto* n = std::get_if<NameExpr>(&c->callee->v);
        auto* m = std::get_if<MemberExpr>(&c->callee->v);
        const bool on_object = n ? n->parts.size() >= 2 : m && m->obj && !std::holds_alternative<ThisExpr>(m->obj->v);
        const bool element = on_object && is_element_call(n ? n->parts.back() : m->name);
        if (element || (on_object && calls == Through::Any))
        {
            Root r = root_of(*c->callee, this_paths, calls); // the name of the method is the step
            r.depth += !element; // the result can be in another object
            return r;
        }
    }
    if (auto* p = std::get_if<ParenExpr>(&e.v))
        return p->inner ? root_of(*p->inner, this_paths, calls) : Root{};
    if (auto* u = std::get_if<UnaryExpr>(&e.v))
    {
        if (is_bang(*u))
            return root_of(*u->operand, this_paths, calls);
        if (u->postfix || !u->operand)
            return {};
        const bool ref_cast = u->op.size() > 2 && u->op.front() == '(' && u->op.compare(u->op.size() - 2, 2, "&)") == 0;
        if (u->op == "*" || ref_cast)
        {
            return step(u->operand);
        }
    }
    return {};
}

bool is_literal_scalar(const Expr& e)
{
    if (std::holds_alternative<NumberExpr>(e.v) || std::holds_alternative<CharExpr>(e.v))
        return true;
    if (auto* n = std::get_if<NameExpr>(&e.v))
        return n->parts.size() == 1 && (n->parts[0] == "true" || n->parts[0] == "false");
    return false;
}

bool is_builtin_scalar(const std::string& type)
{
    if (type.empty())
        return false;
    // The parser writes the C++ name ("int32_t"). The script name is also accepted.
    for (const BuiltinType& b : builtin_types())
        if (type == b.cpp || type == b.script || (b.alias && type == b.alias))
            return true;
    return false;
}

} // namespace

bool is_element_call(const std::string& method)
{
    return method == "front" || method == "back" || method == "at";
}

// True for the type "T[]" (a view of mutable elements). A "const T[]" and a "std::span<const T>"
// view cannot write. The parser can write the script text or the C++ text of the type.
bool is_mutable_view(const std::string& type)
{
    if (type.size() >= 2 && type.compare(type.size() - 2, 2, "[]") == 0)
        return type.compare(0, 6, "const ") != 0;
    if (type.compare(0, 10, "hot::span<") == 0)
        return type.compare(0, 16, "hot::span<const ") != 0;
    return type.compare(0, 10, "std::span<") == 0 && type.compare(0, 16, "std::span<const ") != 0;
}

bool is_ref_param(const Param& p)
{
    return p.mode == ParamMode::Ref || p.mode == ParamMode::Out || is_ref_type(p.type)
        || is_mutable_view(p.script_type.empty() ? p.type : p.script_type);
}

namespace
{

// What the pass knows about the names of one function body.
struct BodyInfo
{
    const ConstContext& ctx;
    std::set<std::string> declared;
    std::map<std::string, bool> handle; // true when each declaration of the name is a handle
    std::map<std::string, bool> copy_ok; // true when "return name;" copies at no risk
    std::map<std::string, bool> scalar; // true when each declaration of the name is a number
    std::set<std::string> written = {};
    // The names that an assignment, "++" or "--" writes (a subset of "written"). The check of a
    // lambda (G06) reads it: only such a write is sure.
    std::set<std::string> assigned = {};
    // False for a lambda body (G06): "return x;" in a lambda does not need a shared cell.
    bool return_writes = true;
    // The check of "Method::self_const". "this.f" has the root "f" and "this" has the root "this".
    // "self_methods" holds the names of the plain methods of the struct. A call of such a method on
    // the object goes to "self_calls" and not to "written".
    bool self_mode = false;
    const std::set<std::string>* self_methods = nullptr;
    const std::map<std::string, const Field*>* self_fields = nullptr;
    std::set<std::string> self_calls = {};
    ReadonlyFacts readonly = {};

    Root root(const Expr& e, Through calls = Through::Element) const
    {
        return root_of(e, self_mode, ctx.call_write ? calls : Through::None);
    }

    // The "readonly" check: a write of the object through the path. "method": the call that writes, or empty.
    void note(const Root& r, bool sure, const std::string& method = {})
    {
        if (!ctx.call_write || !r.name || (declared.count(*r.name) && !r.of_this))
            return;
        const bool own = *r.name == "this"
            || std::any_of(
                ctx.own->fields.begin(), ctx.own->fields.end(), [&](const Field& f) { return f.name == *r.name; });
        if (!own && !sure)
            return;
        if (!readonly.maybe && !readonly.sure)
            readonly.what = *r.name + (method.empty() ? "" : "." + method + "()");
        readonly.maybe = true;
        readonly.sure = readonly.sure || sure;
        if (sure && r.depth == 0)
            readonly.reshaped.insert(*r.name);
    }

    // True when an assignment to the path surely changes the field at its root, and not an object behind it.
    bool sure_target(const Root& r) const
    {
        if (!r.name || !self_fields || !self_fields->count(*r.name))
            return false;
        const Field* f = self_fields->at(*r.name);
        const std::string& t = f->script_type.empty() ? f->type : f->script_type;
        return r.exact || (r.depth == 1 && !f->weak && !handle_type(t, false) && t.find("_ptr<") == std::string::npos);
    }

    // True for a call "M()" or "this.M()" of a plain method of the struct.
    bool self_call(const CallExpr& c)
    {
        if (!self_mode || !self_methods || !c.callee)
            return false;
        const std::string* name = nullptr;
        if (auto* n = std::get_if<NameExpr>(&c.callee->v))
        {
            if (n->parts.size() == 1 && n->template_args.empty() && !declared.count(n->parts[0]))
                name = &n->parts[0];
        }
        else if (auto* m = std::get_if<MemberExpr>(&c.callee->v))
        {
            if (m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
                name = &m->name;
        }
        if (!name || !self_methods->count(*name))
            return false;
        self_calls.insert(*name);
        return true;
    }

    void declare(const std::string& name, bool is_handle, bool is_copy_ok)
    {
        declared.insert(name);
        auto h = handle.emplace(name, is_handle);
        if (!h.second)
            h.first->second = h.first->second && is_handle;
        auto c = copy_ok.emplace(name, is_copy_ok);
        if (!c.second)
            c.first->second = c.first->second && is_copy_ok;
    }

    bool handle_type(const std::string& type, bool value) const
    {
        return !type.empty() && !value && ctx.is_handle && ctx.is_handle(type);
    }

    void declare_typed(const std::string& name, const std::string& type, bool value, const Expr* init)
    {
        const bool h = handle_type(type, value);
        const bool is_scalar = type.empty() ? init && is_literal_scalar(*init) : is_builtin_scalar(type);
        declare(name, h, h || is_scalar);
        auto sc = scalar.emplace(name, is_scalar);
        if (!sc.second)
            sc.first->second = sc.first->second && is_scalar;
    }

    // True for a name that is declared in the body as a number: "x << 1" does not change it.
    bool is_scalar_name(const Root& r) const
    {
        if (!r.name)
            return false;
        auto it = scalar.find(*r.name);
        return it != scalar.end() && it->second;
    }

    bool is_handle_name(const std::string& name) const
    {
        auto it = handle.find(name);
        return it != handle.end() && it->second;
    }

    // A use that goes through the path of a name. A handle stays unchanged by a use that goes to
    // its target. Any other value is changed.
    void write_through(const Root& r)
    {
        if (!r.name)
            return;
        note(r, false);
        if (r.exact || !is_handle_name(*r.name))
            written.insert(*r.name);
    }

    // An assignment, "++" or "--" through the path of a name.
    void assign_through(const Root& r)
    {
        if (r.name && (r.exact || !is_handle_name(*r.name)))
            assigned.insert(*r.name);
        note(r, sure_target(r));
        write_through(r);
    }

    // The write that the call itself makes on the object. The arguments are not in it.
    void note_call(const CallExpr& c, bool own)
    {
        if (auto* n = std::get_if<NameExpr>(&c.callee->v))
        {
            if (n->parts.size() == 1 && !own)
                note({&n->parts[0], true}, false); // a delegate field can run any code
            else if (n->parts.size() >= 2)
                note_field_call({&n->parts[0], false, false, n->parts.size() - 2}, n->parts.back(), c.args.size());
        }
        else if (auto* m = std::get_if<MemberExpr>(&c.callee->v); m && m->obj)
            note_field_call(root(*m->obj, Through::Any), m->name, c.args.size());
    }

    void note_field_call(const Root& r, const std::string& method, size_t argc)
    {
        if (!r.name || (r.depth != 0 && is_element_call(method)))
            return;
        // shortcut: the type of a longer path is not known, so the call counts as a write; add the types when a
        // script needs it.
        const CallWrite w = r.depth == 0 ? ctx.call_write(*r.name, method, argc) : CallWrite::Maybe;
        if (w != CallWrite::None)
            note(r, w == CallWrite::Sure, method);
    }

    // The script function that a call names, when the callee is not a local.
    const Method* script_callee(const CallExpr& c) const
    {
        if (!ctx.script_fn || !c.callee)
            return nullptr;
        if (auto* n = std::get_if<NameExpr>(&c.callee->v))
        {
            if (n->parts.size() == 1 && n->template_args.empty() && !declared.count(n->parts[0]))
                return ctx.script_fn(n->parts[0]);
            if (ctx.own && n->parts.size() == 2 && n->parts[0] == ctx.own->name && !declared.count(n->parts[0]))
                return ctx.script_fn(n->parts[1]);
        }
        if (auto* m = std::get_if<MemberExpr>(&c.callee->v))
            if (m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
                return ctx.script_fn(m->name);
        return nullptr;
    }

    void collect_declarations(const std::vector<Param>& params, const BlockStmt& body)
    {
        for (const Param& p : params)
            declare_typed(p.name, p.script_type.empty() ? p.type : p.script_type, p.value, nullptr);
        auto fe = [&](const Expr& e)
        {
            if (auto* l = std::get_if<LambdaExpr>(&e.v))
                for (const Param& p : l->params)
                    declare_typed(p.name, p.script_type.empty() ? p.type : p.script_type, p.value, nullptr);
            else if (auto* t = std::get_if<TypeTestExpr>(&e.v))
            {
                if (!t->bind.empty())
                    declare(t->bind, false, false);
            }
        };
        auto fs = [&](const Stmt& s)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&s.v))
            {
                for (const std::string& n : d->names)
                    declare(n, false, false);
                if (d->names.empty())
                {
                    if (d->is_ref)
                        declare(d->name, false, false);
                    else
                        declare_typed(d->name, d->type, d->value, d->init.get());
                }
            }
            else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
            {
                for (const std::string& n : fo->names)
                    declare(n, false, false);
                if (fo->names.empty())
                    declare(fo->name, false, false);
            }
            else if (auto* tr = std::get_if<TryStmt>(&s.v))
                for (const CatchClause& c : tr->catches)
                    declare(c.name, false, false);
        };
        walk::make_walker(fe, fs).block(body);
    }

    void collect_writes(const BlockStmt& body)
    {
        auto fe = [&](const Expr& e)
        {
            if (auto* b = std::get_if<BinaryExpr>(&e.v))
            {
                if (is_assign_op(b->op) && b->lhs)
                    assign_through(root(*b->lhs, Through::Any));
                // "s << x" and "s >> x" can be stream operators: they change the left operand, and ">>" the
                // right operand. A number does not change.
                else if ((b->op == "<<" || b->op == ">>") && b->lhs && b->rhs)
                {
                    const Root l = root(*b->lhs);
                    if (is_scalar_name(l) || is_literal_scalar(*b->lhs))
                        return; // a shift of numbers
                    write_through(l);
                    if (b->op == ">>")
                        write_through(root(*b->rhs));
                }
            }
            else if (auto* u = std::get_if<UnaryExpr>(&e.v))
            {
                if (u->operand && (u->op == "++" || u->op == "--"))
                    assign_through(root(*u->operand, Through::Any));
                // "await t": the members of an awaiter are not const.
                else if (u->operand && u->op == "await" && !u->postfix)
                    write_through(root(*u->operand));
                // "&f" makes a pointer that can write the field.
                else if (u->operand && u->op == "&" && !u->postfix)
                    write_through(root(*u->operand));
            }
            else if (auto* ix = std::get_if<IndexExpr>(&e.v))
            {
                // "x[i]" can call a non-const operator[] (std::map inserts a missing key).
                // The "readonly" check takes it as a read: a read of a missing key throws.
                if (ix->obj && !ctx.call_write)
                {
                    Root r = root(*ix->obj);
                    r.exact = false;
                    write_through(r);
                }
            }
            else if (auto* c = std::get_if<CallExpr>(&e.v))
            {
                if (!c->callee)
                    return;
                // "M()" and "this.M()" of a plain method of the struct: the pass checks "M" later.
                const bool own = self_call(*c);
                if (ctx.call_write)
                    note_call(*c, own);
                // "x.M()": the member function can change the object.
                if (own || ctx.call_write)
                {
                }
                else if (auto* n = std::get_if<NameExpr>(&c->callee->v))
                {
                    if (n->parts.size() >= 2)
                        write_through({&n->parts[0], false});
                    else if (n->parts.size() == 1)
                        written.insert(n->parts[0]); // a callable local: the call can change it
                }
                else if (auto* m = std::get_if<MemberExpr>(&c->callee->v))
                {
                    if (m->obj)
                        write_through({root(*m->obj).name, false});
                }
                const Method* callee = script_callee(*c);
                for (size_t i = 0; i < c->args.size(); ++i)
                {
                    if (!c->args[i])
                        continue;
                    const Root r = root(*c->args[i]);
                    if (!r.name)
                        continue;
                    if (callee && i < callee->params.size())
                    {
                        if (!is_ref_param(callee->params[i]))
                            continue;
                    }
                    write_through(r);
                }
            }
            else if (auto* nw = std::get_if<NewExpr>(&e.v))
            {
                // The constructor is not known here: an argument can go to a reference.
                for (const ExprP& a : nw->args)
                    if (a)
                        write_through(root(*a));
            }
        };
        auto fs = [&](const Stmt& s)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&s.v))
            {
                // "ref r = x;" and "T& r = x;" bind a writable alias.
                // A local "T[] s = x;" is a view that can write "x".
                if (d->init
                    && ((d->is_ref && !(d->is_out && ctx.call_write)) || is_ref_type(d->type)
                        || is_mutable_view(d->type)))
                    write_through(root(*d->init, Through::Any));
            }
            else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
            {
                if (fo->is_ref && !(fo->is_out && ctx.call_write) && fo->range)
                    write_through(root(*fo->range, Through::Any));
            }
            else if (auto* r = std::get_if<ReturnStmt>(&s.v))
            {
                if (r->expr && return_writes)
                {
                    const Root rt = root(*r->expr);
                    // A return of a field or of "this" by value is a copy. A reference return is
                    // not const (see "infer_self_const").
                    if (rt.name && rt.exact && !(self_mode && !declared.count(*rt.name)))
                    {
                        auto it = copy_ok.find(*rt.name);
                        if (it == copy_ok.end() || !it->second)
                            written.insert(*rt.name);
                    }
                }
            }
        };
        walk::make_walker(fe, fs).block(body);
    }

    void run(const std::vector<Param>& params, const BlockStmt& body)
    {
        collect_declarations(params, body);
        collect_writes(body);
    }

    // Sets "is_const" on the locals that the body never writes.
    void mark_locals(const BlockStmt& body)
    {
        // The walker gives const nodes. The pass owns the class, so it can set the flag.
        auto fe = [](const Expr&) {};
        auto fs = [&](const Stmt& s)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&s.v))
            {
                if (d->names.empty() && d->init && !d->is_ref && !is_ref_type(d->type) && !d->weak
                    && !written.count(d->name))
                    const_cast<VarDeclStmt*>(d)->is_const = true;
            }
            else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
            {
                // A "ref" target that the body never writes binds a const reference.
                if (fo->names.empty() && fo->is_ref && !written.count(fo->name))
                    const_cast<ForOfStmt*>(fo)->is_const = true;
            }
        };
        walk::make_walker(fe, fs).block(body);
    }

    // The shared cells (G06). Each lambda gets "assigns": the names outside it that its body assigns.
    // A local or a plain parameter that a lambda captures and that the function or a lambda writes
    // lives in a shared cell, as in C#. The pass sets "VarDeclStmt::shared" on the local. A parameter
    // gets a new shared local with its name and value: the body becomes "{ var p = p; <body> }".
    // The C++ local hides the parameter. The capture matches the declaration, the write matches the name.
    // shortcut: a write before the capture also makes a cell, and so does a write of the same name in
    // another block. Both are safe and only cost a heap cell. Upgrade when a profile shows it.
    void mark_shared(std::vector<Param>* params, BlockStmt& body) const
    {
        BodyInfo fn = *this; // the handle and scalar facts of the function
        fn.written.clear();
        fn.assigned.clear();
        fn.return_writes = false;
        fn.collect_writes(body);
        // The scopes of the declarations in the script text. "nullptr" is a name that cannot be a cell.
        std::vector<std::map<std::string, const void*>> scopes(1);
        if (params)
            for (const Param& p : *params)
                scopes[0][p.name] = &p;
        std::vector<size_t> bases; // the scope index of each open lambda
        std::set<const void*> captured;
        auto fe = [&](const Expr& e)
        {
            if (auto* n = std::get_if<NameExpr>(&e.v))
            {
                if (bases.empty() || n->parts.empty())
                    return;
                for (size_t i = scopes.size(); i-- > 0;)
                {
                    auto it = scopes[i].find(n->parts[0]);
                    if (it == scopes[i].end())
                        continue;
                    if (i < bases.back() && it->second)
                        captured.insert(it->second);
                    return;
                }
                return;
            }
            if (auto* t = std::get_if<TypeTestExpr>(&e.v))
            {
                if (!t->bind.empty())
                    scopes.back()[t->bind] = nullptr;
                return;
            }
            auto* l = std::get_if<LambdaExpr>(&e.v);
            if (!l)
                return;
            bases.push_back(scopes.size());
            scopes.emplace_back();
            for (const Param& p : l->params)
                scopes.back()[p.name] = nullptr;
            BodyInfo own{ctx, {}, {}, {}, {}};
            own.collect_declarations(l->params, l->body);
            BodyInfo in = *this;
            in.written.clear();
            in.assigned.clear();
            in.return_writes = false;
            in.collect_writes(l->body);
            auto* ml = const_cast<LambdaExpr*>(l);
            ml->assigns.clear();
            for (const std::string& n : in.assigned)
                if (!own.declared.count(n))
                    ml->assigns.insert(n);
        };
        // A local in the init part of a "for" cannot be a cell: the C++ init part has one declaration.
        std::set<const VarDeclStmt*> for_init;
        auto fs = [&](const Stmt& s)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&s.v))
            {
                for (const std::string& n : d->names)
                    scopes.back()[n] = nullptr;
                if (d->names.empty())
                    scopes.back()[d->name] = d;
                return;
            }
            // A "for", a "foreach" and a "try" own the names of their header or catch clauses.
            if (auto* f = std::get_if<ForStmt>(&s.v))
            {
                scopes.emplace_back();
                for (const StmtP& i : f->init)
                    if (i)
                        if (auto* d = std::get_if<VarDeclStmt>(&i->v))
                            for_init.insert(d);
            }
            else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
            {
                scopes.emplace_back();
                for (const std::string& n : fo->names)
                    scopes.back()[n] = nullptr;
                scopes.back()[fo->name] = nullptr;
            }
            else if (auto* tr = std::get_if<TryStmt>(&s.v))
            {
                scopes.emplace_back();
                for (const CatchClause& c : tr->catches)
                    scopes.back()[c.name] = nullptr;
            }
        };
        auto none = [](const Expr&) {};
        auto walker = walk::make_walker(fe, fs);
        walker.block_begin = [&] { scopes.emplace_back(); };
        walker.block_end = [&] { scopes.pop_back(); };
        walker.lambda_end = [&]
        {
            scopes.pop_back();
            bases.pop_back();
        };
        walker.stmt_end = [&](const Stmt& s)
        {
            if (std::holds_alternative<ForStmt>(s.v) || std::holds_alternative<ForOfStmt>(s.v)
                || std::holds_alternative<TryStmt>(s.v))
                scopes.pop_back();
        };
        walker.block(body);
        if (fn.written.empty())
            return;
        const auto cell = [&](const void* key, const std::string& name)
        { return captured.count(key) && fn.written.count(name); };
        auto mark = [&](const Stmt& s)
        {
            auto* d = std::get_if<VarDeclStmt>(&s.v);
            if (d && d->names.empty() && !d->is_ref && !is_ref_type(d->type) && !d->weak && !d->value
                && !for_init.count(d) && cell(d, d->name))
                const_cast<VarDeclStmt*>(d)->shared = true;
        };
        walk::make_walker(none, mark).block(body);
        if (!params)
            return;
        std::vector<StmtP> cells;
        for (const Param& p : *params)
        {
            const bool plain = p.mode == ParamMode::Plain || p.mode == ParamMode::ByVal;
            if (!plain || p.weak || p.value || p.name.empty() || is_ref_type(p.type) || !cell(&p, p.name))
                continue;
            VarDeclStmt d;
            d.shared = true;
            d.name = p.name;
            d.type = p.script_type.empty() ? p.type : p.script_type;
            NameExpr n;
            n.parts = {p.name};
            n.pos = body.pos;
            d.init = make_expr(std::move(n));
            d.pos = body.pos;
            cells.push_back(make_stmt(std::move(d)));
        }
        if (cells.empty())
            return;
        BlockStmt inner;
        inner.pos = body.pos;
        inner.end_pos = body.end_pos;
        inner.stmts = std::move(cells);
        for (StmtP& s : body.stmts)
            inner.stmts.push_back(std::move(s));
        body.stmts.clear();
        body.stmts.push_back(make_stmt(std::move(inner)));
    }
};

bool params_default_ok(const Method& m)
{
    return !m.is_virtual && !m.is_override && !m.overrides_virtual && !m.is_abstract && !m.is_async && !m.raw;
}

// True when the return type can give a writable access to the object: a reference, a pointer or a
// "T[]" view.
bool returns_access(const Method& m)
{
    for (const std::string* t : {&m.ret, &m.script_ret})
        if (is_ref_type(*t) || is_ref_return_text(*t) || is_mutable_view(*t) || t->find('*') != std::string::npos)
            return true;
    return m.ret_ref;
}

} // namespace

SelfWrites self_writes(const Method& m, const std::map<std::string, const Field*>& fields,
    const std::set<std::string>& methods, const ConstContext& ctx)
{
    SelfWrites out;
    if (m.raw || m.is_async || m.is_coroutine || m.is_static || returns_access(m))
    {
        out.object = true;
        out.readonly.maybe = !m.is_static;
        return out;
    }
    BodyInfo info{ctx, {}, {}, {}, {}};
    info.self_mode = true;
    info.self_methods = &methods;
    info.self_fields = &fields;
    // The facts of the fields: a handle field keeps its value when the code changes its
    // target. A local with the same name joins the facts (see "declare").
    for (const auto& [name, f] : fields)
    {
        const std::string& t = f->script_type.empty() ? f->type : f->script_type;
        info.handle[name] = !f->weak && info.handle_type(t, false);
        info.scalar[name] = is_builtin_scalar(t);
    }
    info.run(m.params, m.body);
    const auto own = [&](const std::string& n) { return n == "this" || fields.count(n) != 0; };
    out.object = std::any_of(info.written.begin(), info.written.end(), own);
    out.calls = std::move(info.self_calls);
    out.readonly = std::move(info.readonly);
    return out;
}

namespace
{

// The plain methods of the class that change its own fields, also through its own methods. The pass is
// conservative: a use that is not surely a read changes the object.
std::set<const Method*> self_writers(const ClassDef& cd, const ConstContext& ctx)
{
    std::map<std::string, const Field*> fields;
    for (const Field& f : cd.fields)
        fields.emplace(f.name, &f);
    std::set<std::string> names; // the plain methods
    for (const Method& m : cd.methods)
        if (m.op.empty())
            names.insert(m.name);
    std::map<const Method*, SelfWrites> writes;
    std::set<std::string> writers;
    for (const Method& m : cd.methods)
        if (m.op.empty() && (writes[&m] = self_writes(m, fields, names, ctx)).object)
            writers.insert(m.name);
    // A call of a method that changes the object changes the object. An overload counts too.
    for (bool changed = true; changed;)
    {
        changed = false;
        for (auto& [m, w] : writes)
            for (const std::string& c : w.calls)
                if (!w.object && writers.count(c))
                {
                    w.object = changed = true;
                    writers.insert(m->name);
                }
    }
    std::set<const Method*> out;
    for (const auto& [m, w] : writes)
        if (w.object)
            out.insert(m);
    return out;
}

// Sets "Method::self_const" on each plain method of a struct that never changes the object.
void infer_self_const(ClassDef& cd, const ConstContext& ctx)
{
    const std::set<const Method*> writers = self_writers(cd, ctx);
    for (Method& m : cd.methods)
        m.self_const = m.op.empty() && !writers.count(&m);
}

} // namespace

DirectWrites direct_writes(const ast::Method& m)
{
    static const ConstContext no_context;
    BodyInfo info{no_context, {}, {}, {}, {}};
    info.collect_declarations(m.params, m.body);
    DirectWrites out;
    auto write = [&](const ExprP& target)
    {
        if (!target)
            return;
        const Root r = root_of(*target, true);
        if (r.name && !info.declared.count(*r.name))
        {
            auto it = out.roots.emplace(*r.name, r.exact);
            it.first->second = it.first->second || r.exact;
        }
    };
    auto fe = [&](const Expr& e)
    {
        if (auto* b = std::get_if<BinaryExpr>(&e.v))
        {
            if (is_assign_op(b->op))
                write(b->lhs);
        }
        else if (auto* u = std::get_if<UnaryExpr>(&e.v))
        {
            if (u->op == "++" || u->op == "--")
                write(u->operand);
        }
        else if (auto* c = std::get_if<CallExpr>(&e.v))
        {
            if (!c->callee)
                return;
            if (auto* n = std::get_if<NameExpr>(&c->callee->v))
            {
                if (n->parts.size() == 1 && !info.declared.count(n->parts[0]))
                    out.calls.insert(n->parts[0]);
            }
            else if (auto* mem = std::get_if<MemberExpr>(&c->callee->v))
            {
                if (mem->obj && std::holds_alternative<ThisExpr>(mem->obj->v))
                    out.calls.insert(mem->name);
            }
        }
    };
    auto fs = [](const Stmt&) {};
    walk::make_walker(fe, fs).block(m.body);
    return out;
}

void infer_const(ClassDef& cd, const ConstContext& ctx)
{
    if (ctx.self_const)
        infer_self_const(cd, ctx);
    for (std::vector<Method>* list : {&cd.methods, &cd.statics})
        for (Method& m : *list)
        {
            if (m.raw)
                continue;
            BodyInfo info{ctx, {}, {}, {}, {}};
            info.run(m.params, m.body);
            info.mark_locals(m.body);
            info.mark_shared(&m.params, m.body);
            if (ctx.params_ok ? !ctx.params_ok(m) : !params_default_ok(m))
                continue;
            for (Param& p : m.params)
            {
                const bool plain = p.mode == ParamMode::Plain || p.mode == ParamMode::ByVal;
                if (plain && !p.weak && !p.value && !is_ref_type(p.type) && !info.written.count(p.name))
                    p.body_const = true;
            }
        }
    for (Ctor& c : cd.ctors)
    {
        if (c.raw)
            continue;
        BodyInfo info{ctx, {}, {}, {}, {}};
        info.run(c.params, c.body);
        info.mark_locals(c.body);
        info.mark_shared(&c.params, c.body);
    }
    for (Method& m : cd.dtors)
    {
        if (m.raw)
            continue;
        BodyInfo info{ctx, {}, {}, {}, {}};
        info.run(m.params, m.body);
        info.mark_locals(m.body);
        info.mark_shared(&m.params, m.body);
    }
}

} // namespace hotc
