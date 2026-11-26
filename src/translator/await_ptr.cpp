// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "await_ptr.h"

#include "ast_walk.h"

#include <set>
#include <variant>
#include <vector>

namespace hotc
{
namespace
{
using namespace ast;

// The state at a point of the body: the raw pointer locals that an "await" suspended since their last
// assignment. A state with "dead" set is a point that no path reaches (after return, break, throw).
struct State
{
    std::set<std::string> stale;
    bool dead = false;
};

State join(const State& a, const State& b)
{
    if (a.dead)
        return b;
    if (b.dead)
        return a;
    State r = a;
    r.stale.insert(b.stale.begin(), b.stale.end());
    return r;
}

bool is_pointer_type(const std::string& t)
{
    const size_t e = t.find_last_not_of(" \t");
    return e != std::string::npos && t[e] == '*';
}

class Analyzer
{
public:
    Analyzer(const LineMap& map, Diagnostics& diag)
        : map_(map), diag_(diag)
    {
    }

    void run(const BlockStmt& body)
    {
        State st;
        block(body, st);
    }

private:
    const LineMap& map_;
    Diagnostics& diag_;
    std::set<std::string> ptrs_; // the raw pointer locals in scope
    std::set<std::pair<uint32_t, std::string>> seen_;
    struct Ctx
    {
        bool loop = false;
        State exit; // the join of the states at "break"
        State next; // the join of the states at "continue"
        explicit Ctx(bool is_loop)
            : loop(is_loop)
        {
            exit.dead = next.dead = true;
        }
    };
    std::vector<Ctx> ctx_;
    int quiet_ = 0;

    void report(uint32_t pos, const std::string& name)
    {
        if (quiet_ > 0 || !seen_.insert({pos, name}).second)
            return;
        diag_.add(pos, map_,
            "the raw pointer '" + name
                + "' is used after 'await': the target can end while the task waits. "
                  "Keep a CheckedPtr or a handle, or get the pointer again after the 'await'");
    }

    // An expression: the reads use the state before it. Then an "await" in it suspends every pointer
    // local, and a pointer that it assigns is new (shortcut: the order inside one expression is not followed).
    void expr(const ExprP& e, State& st)
    {
        if (!e || st.dead)
            return;
        std::set<const Expr*> writes;
        std::set<std::string> assigned;
        bool awaited = false;
        auto on_expr = [&](const Expr& x)
        {
            if (auto* u = std::get_if<UnaryExpr>(&x.v))
            {
                if (!u->postfix && u->op == "await")
                    awaited = true;
            }
            else if (auto* b = std::get_if<BinaryExpr>(&x.v))
            {
                auto* n = b->op == "=" && b->lhs ? std::get_if<NameExpr>(&b->lhs->v) : nullptr;
                if (n && n->parts.size() == 1 && ptrs_.count(n->parts[0]))
                {
                    writes.insert(b->lhs.get());
                    assigned.insert(n->parts[0]);
                }
            }
            else if (auto* n = std::get_if<NameExpr>(&x.v))
            {
                if (!n->parts.empty() && ptrs_.count(n->parts[0]) && st.stale.count(n->parts[0]) && !writes.count(&x))
                    report(n->pos, n->parts[0]);
            }
        };
        auto on_stmt = [](const Stmt&) {};
        auto w = walk::make_walker(on_expr, on_stmt);
        w.expr(e);
        if (awaited)
            st.stale = ptrs_;
        for (const std::string& a : assigned)
            st.stale.erase(a);
    }

    void block(const BlockStmt& b, State& st)
    {
        const std::set<std::string> outer = ptrs_;
        for (const StmtP& s : b.stmts)
            stmt(s, st);
        for (const std::string& n : ptrs_)
            if (!outer.count(n))
                st.stale.erase(n); // a dead local: a later name like it is another variable
        ptrs_ = outer;
    }

    void stmt(const StmtP& s, State& st)
    {
        if (s)
            stmt(*s, st);
    }

    // The body of a loop runs twice: the second run sees the state of the back edge.
    template <class Run> void loop(State& st, Run&& run)
    {
        ctx_.emplace_back(true);
        State entry = st;
        State first = entry;
        ++quiet_;
        run(first);
        --quiet_;
        State back = join(first, ctx_.back().next);
        State again = join(entry, back);
        ctx_.back().exit.dead = ctx_.back().next.dead = true;
        ctx_.back().exit.stale.clear();
        ctx_.back().next.stale.clear();
        State second = again;
        run(second);
        st = join(join(again, second), ctx_.back().exit);
        st.dead = false;
        ctx_.pop_back();
    }

    void stmt(const Stmt& s, State& st)
    {
        if (st.dead)
            return;
        if (auto* b = std::get_if<BlockStmt>(&s.v))
        {
            block(*b, st);
        }
        else if (auto* es = std::get_if<ExprStmt>(&s.v))
        {
            expr(es->expr, st);
        }
        else if (auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            expr(d->init, st);
            const std::string& t = d->type.empty() ? d->native_type : d->type;
            if (!d->is_ref && d->names.empty() && is_pointer_type(t))
            {
                ptrs_.insert(d->name);
                st.stale.erase(d->name);
            }
            else
            {
                ptrs_.erase(d->name); // a new local with this name hides a pointer
                st.stale.erase(d->name);
            }
        }
        else if (auto* i = std::get_if<IfStmt>(&s.v))
        {
            expr(i->cond, st);
            State a = st, b = st;
            stmt(i->then, a);
            stmt(i->otherwise, b);
            st = join(a, b);
        }
        else if (auto* w = std::get_if<WhileStmt>(&s.v))
        {
            loop(st, [&](State& x) { expr(w->cond, x); stmt(w->body, x); });
        }
        else if (auto* dw = std::get_if<DoWhileStmt>(&s.v))
        {
            loop(st, [&](State& x) { stmt(dw->body, x); expr(dw->cond, x); });
        }
        else if (auto* f = std::get_if<ForStmt>(&s.v))
        {
            const std::set<std::string> outer = ptrs_;
            for (const StmtP& x : f->init)
                stmt(x, st);
            loop(st, [&](State& x)
                {
                    expr(f->cond, x);
                    stmt(f->body, x);
                    for (const ExprP& e : f->step)
                        expr(e, x);
                });
            for (const std::string& n : ptrs_)
                if (!outer.count(n))
                    st.stale.erase(n);
            ptrs_ = outer;
        }
        else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
        {
            expr(fo->range, st);
            loop(st, [&](State& x) { stmt(fo->body, x); });
        }
        else if (auto* r = std::get_if<ReturnStmt>(&s.v))
        {
            expr(r->expr, st);
            st.dead = true;
        }
        else if (auto* t = std::get_if<ThrowStmt>(&s.v))
        {
            expr(t->expr, st);
            st.dead = true;
        }
        else if (std::holds_alternative<BreakStmt>(s.v))
        {
            if (!ctx_.empty())
                ctx_.back().exit = join(ctx_.back().exit, st);
            st.dead = true;
        }
        else if (std::holds_alternative<ContinueStmt>(s.v))
        {
            for (auto it = ctx_.rbegin(); it != ctx_.rend(); ++it)
                if (it->loop)
                {
                    it->next = join(it->next, st);
                    break;
                }
            st.dead = true;
        }
        else if (auto* sw = std::get_if<SwitchStmt>(&s.v))
        {
            expr(sw->subject, st);
            ctx_.emplace_back(false);
            const State entry = st;
            State cur;
            cur.dead = true;
            for (const SwitchCase& c : sw->cases)
            {
                cur = join(cur, entry); // a case is reached by the jump or by the fall through
                for (const ExprP& l : c.labels)
                    expr(l, cur);
                for (const StmtP& x : c.stmts)
                    stmt(x, cur);
            }
            st = join(join(cur, ctx_.back().exit), entry); // no case may match
            ctx_.pop_back();
        }
        else if (auto* tr = std::get_if<TryStmt>(&s.v))
        {
            const State entry = st;
            State t = entry;
            block(tr->block, t);
            // A catch or a finally block can start after any "await" of the try block.
            std::set<std::string> any = entry.stale;
            if (has_await(tr->block))
                any = ptrs_;
            State handler = join(entry, t);
            handler.stale.insert(any.begin(), any.end());
            handler.dead = false;
            State out = t;
            for (const CatchClause& c : tr->catches)
            {
                State h = handler;
                block(c.block, h);
                out = join(out, h);
            }
            if (tr->finally_block)
            {
                State f = join(out, handler);
                f.dead = false;
                block(*tr->finally_block, f);
                out.stale.insert(f.stale.begin(), f.stale.end());
            }
            st = out;
        }
    }

    bool has_await(const BlockStmt& b) const
    {
        bool found = false;
        auto on_expr = [&](const Expr& x)
        {
            if (auto* u = std::get_if<UnaryExpr>(&x.v); u && !u->postfix && u->op == "await")
                found = true;
        };
        auto on_stmt = [](const Stmt&) {};
        auto w = walk::make_walker(on_expr, on_stmt);
        w.block(b);
        return found;
    }
};

} // namespace

void check_await_ptrs(const ClassDef& cd, const LineMap& map, Diagnostics& diag)
{
    for (const Method& m : cd.methods)
        if (m.is_async && !m.raw && !m.is_abstract)
            Analyzer(map, diag).run(m.body);
}

} // namespace hotc
