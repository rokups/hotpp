// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "borrow_flow.h"

#include <utility>
#include <variant>

namespace hotc
{
namespace
{
using namespace ast;

// The state at a point of the body. "stale": each borrow that a kill can have made stale, with the
// cause text of the kill. "dead": no path reaches the point.
struct State
{
    std::map<const void*, const std::string*> stale;
    std::map<std::string, uint32_t> moved; // a local or parameter after "std.move(x)": the position of the move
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
    r.moved.insert(b.moved.begin(), b.moved.end());
    return r;
}

class Analyzer
{
public:
    Analyzer(const StaleInput& in, std::vector<std::pair<uint32_t, std::string>>& out)
        : in_(in), out_(out)
    {
    }

    void run(const BlockStmt& b, State st = {}, State* outer = nullptr)
    {
        outer_ = outer;
        block(b, st);
    }

private:
    const StaleInput& in_;
    std::vector<std::pair<uint32_t, std::string>>& out_;
    std::map<std::string, const void*> names_; // a local name: its borrow, or null for another local
    struct Ctx
    {
        bool loop = false;
        State exit, next; // the joins of the states at "break" and at "continue"
        explicit Ctx(bool is_loop)
            : loop(is_loop)
        {
            exit.dead = next.dead = true;
        }
    };
    std::vector<Ctx> ctx_;
    std::vector<State*> tries_; // the open try blocks: each kill in them reaches the handlers
    State* outer_ = nullptr; // a lambda body: the state at the lambda

    void declare(const std::string& name, const void* borrow) { names_[name] = borrow; }

    // True for "std.move".
    static bool is_std_move(const CallExpr& c)
    {
        const auto* n = c.callee ? std::get_if<NameExpr>(&c.callee->v) : nullptr;
        return n && n->parts.size() == 2 && n->parts[0] == "std" && n->parts[1] == "move";
    }

    // The name of a whole local or parameter: "x". A member or an element is not tracked.
    static const std::string* whole_name(const ExprP& e)
    {
        const auto* n = e ? std::get_if<NameExpr>(&e->v) : nullptr;
        return n && n->parts.size() == 1 && n->template_args.empty() ? &n->parts[0] : nullptr;
    }

    // A read of a moved name is an error. A lambda body sees the moves before the lambda.
    void use_moved(const std::string& name, uint32_t pos, State& st)
    {
        auto m = st.moved.find(name);
        if (m == st.moved.end() || st.dead)
            return;
        const uint32_t line = in_.line_of ? in_.line_of(m->second) : 0;
        out_.emplace_back(pos, "'" + name + "' is unassigned after 'std.move(" + name + ")' at line " + std::to_string(line)
                + ": assign it before this use");
        if (outer_)
            outer_->moved.erase(name);
        st.moved.erase(m); // one error for each move
    }

    void use(const std::string& name, uint32_t pos, State& st)
    {
        use_moved(name, pos, st);
        auto n = names_.find(name);
        if (n == names_.end() || !n->second || st.dead)
            return;
        auto s = st.stale.find(n->second);
        if (s == st.stale.end())
            return;
        out_.emplace_back(pos, "'" + name + "' is stale: " + *s->second
                + " can free its target. Copy the value with 'var', or move the use before the call");
        st.stale.erase(s); // one error for each kill
    }

    void kill(const Expr& e, State& st)
    {
        auto k = in_.kills.find(&e);
        if (k == in_.kills.end() || st.dead)
            return;
        for (const auto& [borrow, cause] : k->second)
        {
            st.stale.emplace(borrow, &cause);
            for (State* t : tries_)
                t->stale.emplace(borrow, &cause);
        }
    }

    void expr(const ExprP& e, State& st)
    {
        if (!e || st.dead)
            return;
        const Expr& x = *e;
        if (const auto* n = std::get_if<NameExpr>(&x.v))
        {
            if (!n->parts.empty())
                use(n->parts[0], n->pos, st);
        }
        else if (const auto* m = std::get_if<MemberExpr>(&x.v))
            expr(m->obj, st);
        else if (const auto* c = std::get_if<CallExpr>(&x.v))
        {
            expr(c->callee, st);
            const bool mv = is_std_move(*c);
            for (const ExprP& a : c->args)
            {
                // The call site does not show "out": a whole name argument can bind to one, so it is assigned.
                if (const std::string* w = !mv ? whole_name(a) : nullptr)
                    st.moved.erase(*w);
                else
                    expr(a, st);
            }
            if (mv && c->args.size() == 1)
                if (const std::string* w = whole_name(c->args[0]))
                    st.moved.emplace(*w, c->pos);
        }
        else if (const auto* ix = std::get_if<IndexExpr>(&x.v))
        {
            expr(ix->obj, st);
            expr(ix->index, st);
        }
        else if (const auto* u = std::get_if<UnaryExpr>(&x.v))
            expr(u->operand, st);
        else if (const auto* b = std::get_if<BinaryExpr>(&x.v))
        {
            if (b->op == "&&" || b->op == "||" || b->op == "??")
            {
                expr(b->lhs, st);
                State r = st;
                expr(b->rhs, r);
                st = join(st, r);
            }
            else if (const std::string* w = b->op == "=" ? whole_name(b->lhs) : nullptr)
            { // "x = e" gives the local a new value: the target is no read of a moved local
                const auto was = st.moved;
                st.moved.erase(*w);
                expr(b->lhs, st);
                st.moved = was;
                expr(b->rhs, st);
                st.moved.erase(*w);
            }
            else if (b->op.size() > 1 && b->op.back() == '=' && b->op != "==" && b->op != "!=" && b->op != "<="
                && b->op != ">=")
            { // "lhs = rhs": the value comes first (C++17), then the target
                expr(b->rhs, st);
                expr(b->lhs, st);
            }
            else
            {
                expr(b->lhs, st);
                expr(b->rhs, st);
            }
        }
        else if (const auto* t = std::get_if<TernaryExpr>(&x.v))
        {
            expr(t->cond, st);
            State a = st, b2 = st;
            expr(t->a, a);
            expr(t->b, b2);
            st = join(a, b2);
        }
        else if (const auto* p = std::get_if<ParenExpr>(&x.v))
            expr(p->inner, st);
        else if (const auto* nw = std::get_if<NewExpr>(&x.v))
        {
            for (const ExprP& a : nw->args)
                expr(a, st);
        }
        else if (const auto* tt = std::get_if<TypeTestExpr>(&x.v))
            expr(tt->obj, st);
        else if (const auto* ip = std::get_if<InterpExpr>(&x.v))
        {
            for (const ExprP& a : ip->args)
                expr(a, st);
        }
        else if (const auto* co = std::get_if<CollectionExpr>(&x.v))
        {
            for (const ExprP& a : co->elems)
                expr(a, st);
            for (const ExprP& a : co->values)
                expr(a, st);
        }
        else if (const auto* l = std::get_if<LambdaExpr>(&x.v))
        { // another function: its own borrows only. It copies its captures here, so it sees the moves.
            State seed;
            seed.moved = st.moved;
            for (const Param& p : l->params)
                seed.moved.erase(p.name);
            Analyzer(in_, out_).run(l->body, std::move(seed), &st);
        }
        kill(x, st);
    }

    void block(const BlockStmt& b, State& st)
    {
        const auto names = names_;
        for (const StmtP& s : b.stmts)
            stmt(s, st);
        names_ = names;
    }

    // The exit of a loop when its condition is false: the state after the condition.
    void exit(const State& x) { ctx_.back().exit = join(ctx_.back().exit, x); }

    // The body of a loop runs twice: the second run sees the state of the back edge.
    template <class Run> void loop(State& st, Run&& run)
    {
        ctx_.emplace_back(true);
        State first = st;
        run(first);
        State again = join(st, join(first, ctx_.back().next));
        ctx_.back() = Ctx(true);
        State second = again;
        run(second);
        st = join(join(again, second), ctx_.back().exit);
        st.dead = false;
        ctx_.pop_back();
    }

    void stmt(const StmtP& s, State& st)
    {
        if (!s || st.dead)
            return;
        if (const auto* b = std::get_if<BlockStmt>(&s->v))
            block(*b, st);
        else if (const auto* es = std::get_if<ExprStmt>(&s->v))
            expr(es->expr, st);
        else if (const auto* d = std::get_if<VarDeclStmt>(&s->v))
        {
            expr(d->init, st);
            const void* borrow = in_.borrows.count(d) ? d : nullptr;
            st.moved.erase(d->name);
            for (const std::string& n : d->names)
                st.moved.erase(n);
            if (borrow)
                st.stale.erase(borrow);
            if (d->names.empty())
                declare(d->name, borrow);
            for (const std::string& n : d->names)
                declare(n, borrow);
        }
        else if (const auto* i = std::get_if<IfStmt>(&s->v))
        {
            expr(i->cond, st);
            State a = st, b = st;
            stmt(i->then, a);
            stmt(i->otherwise, b);
            st = join(a, b);
        }
        else if (const auto* w = std::get_if<WhileStmt>(&s->v))
            loop(st, [&](State& x) { expr(w->cond, x); exit(x); stmt(w->body, x); });
        else if (const auto* dw = std::get_if<DoWhileStmt>(&s->v))
            loop(st, [&](State& x) { stmt(dw->body, x); expr(dw->cond, x); exit(x); });
        else if (const auto* f = std::get_if<ForStmt>(&s->v))
        {
            const auto names = names_;
            for (const StmtP& x : f->init)
                stmt(x, st);
            loop(st, [&](State& x)
                {
                    expr(f->cond, x);
                    exit(x);
                    stmt(f->body, x);
                    for (const ExprP& e : f->step)
                        expr(e, x);
                });
            names_ = names;
        }
        else if (const auto* fo = std::get_if<ForOfStmt>(&s->v))
        {
            expr(fo->range, st);
            const auto names = names_;
            const void* borrow = in_.borrows.count(fo) ? fo : nullptr;
            st.stale.erase(borrow); // a kill in the range comes before the first step
            declare(fo->name, borrow);
            st.moved.erase(fo->name);
            for (const std::string& n : fo->names)
            {
                declare(n, borrow);
                st.moved.erase(n);
            }
            loop(st, [&](State& x)
                {
                    // The next step of the loop reads the range: a use of the borrow.
                    use(fo->name.empty() && !fo->names.empty() ? fo->names[0] : fo->name, fo->pos, x);
                    if (borrow)
                        x.stale.erase(borrow);
                    // The guard reads the range at each step: a borrow at its root is in use in the loop.
                    for (const Expr* r = fo->range.get(); r;)
                    {
                        if (const auto* n = std::get_if<NameExpr>(&r->v))
                        {
                            if (!n->parts.empty())
                                use(n->parts[0], n->pos, x);
                            break;
                        }
                        if (const auto* m = std::get_if<MemberExpr>(&r->v))
                            r = m->obj.get();
                        else if (const auto* ix = std::get_if<IndexExpr>(&r->v))
                            r = ix->obj.get();
                        else if (const auto* p = std::get_if<ParenExpr>(&r->v))
                            r = p->inner.get();
                        else
                            break;
                    }
                    stmt(fo->body, x);
                });
            names_ = names;
        }
        else if (const auto* r = std::get_if<ReturnStmt>(&s->v))
        {
            expr(r->expr, st);
            st.dead = true;
        }
        else if (const auto* t = std::get_if<ThrowStmt>(&s->v))
        {
            expr(t->expr, st);
            st.dead = true;
        }
        else if (std::holds_alternative<BreakStmt>(s->v))
        {
            if (!ctx_.empty())
                ctx_.back().exit = join(ctx_.back().exit, st);
            st.dead = true;
        }
        else if (std::holds_alternative<ContinueStmt>(s->v))
        {
            for (auto it = ctx_.rbegin(); it != ctx_.rend(); ++it)
                if (it->loop)
                {
                    it->next = join(it->next, st);
                    break;
                }
            st.dead = true;
        }
        else if (const auto* sw = std::get_if<SwitchStmt>(&s->v))
        {
            expr(sw->subject, st);
            ctx_.emplace_back(false);
            const State entry = st;
            State cur;
            cur.dead = true;
            const auto names = names_;
            for (const SwitchCase& c : sw->cases)
            {
                cur = join(cur, entry); // a case is reached by the jump or by the fall through
                for (const ExprP& l : c.labels)
                    expr(l, cur);
                for (const StmtP& x : c.stmts)
                    stmt(x, cur);
            }
            names_ = names;
            st = join(join(cur, ctx_.back().exit), entry); // no case may match
            ctx_.pop_back();
        }
        else if (const auto* tr = std::get_if<TryStmt>(&s->v))
        {
            State t = st;
            State any = st; // the kills of the try block on any path, also on a path that returns
            tries_.push_back(&any);
            block(tr->block, t);
            tries_.pop_back();
            // A handler can start after any operation of the try block.
            State handler = join(any, t);
            handler.dead = false;
            State out = t;
            for (const CatchClause& c : tr->catches)
            {
                State h = handler;
                const auto names = names_;
                declare(c.name, nullptr);
                h.moved.erase(c.name);
                block(c.block, h);
                names_ = names;
                out = join(out, h);
            }
            if (tr->finally_block)
            {
                State f = join(out, handler);
                f.dead = false;
                block(*tr->finally_block, f);
                if (!out.dead)
                    out.stale.insert(f.stale.begin(), f.stale.end());
            }
            st = out;
        }
    }
};

} // namespace

std::vector<std::pair<uint32_t, std::string>> find_stale_uses(const BlockStmt& body, const StaleInput& in)
{
    std::vector<std::pair<uint32_t, std::string>> out;
    Analyzer(in, out).run(body);
    return out;
}

} // namespace hotc
