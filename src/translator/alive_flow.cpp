// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "alive_flow.h"

#include "ast_walk.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>
#include <variant>
#include <vector>

namespace hotc
{
namespace
{
using namespace ast;

constexpr size_t kNone = static_cast<size_t>(-1);

// The state at a point of the body. "stale": the pointers that an operation can have freed since
// their last assignment. "defs": the assignments of each pointer that reach the point (null: the
// declaration, the entry or an assignment before the guard). "dead": no path reaches the point.
struct State
{
    std::set<int> stale;
    std::map<int, std::set<BinaryExpr*>> defs;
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
    for (const auto& [id, d] : b.defs)
        r.defs[id].insert(d.begin(), d.end());
    return r;
}

// One tracked pointer: a "T*" local or parameter, or a "ref T"/"in T" parameter.
struct Ptr
{
    std::string name;
    bool ref = false;
    BlockStmt* owner = nullptr; // the block of the scope; the guard goes into it
    size_t decl_at = kNone;     // the index of the declaration in "owner"; kNone: a parameter
    size_t first_kill = kNone;  // the index in "owner" of the first statement with a kill
    bool marked = false;
    std::set<BinaryExpr*> rearm; // the assignments that reach a checked read
    VarDeclStmt* decl = nullptr;
    Param* param = nullptr;
    StmtP* for_slot = nullptr; // a pointer of a "for" init: the place of the "for" statement
};

// A local name in scope: a tracked pointer (ptr >= 0), or another local.
struct Local
{
    int ptr = -1;
    bool owner = false; // a write or the end of the scope can free an object
};

bool is_literal(const ExprP& e)
{
    return e
        && (std::holds_alternative<NumberExpr>(e->v) || std::holds_alternative<StringExpr>(e->v)
            || std::holds_alternative<CharExpr>(e->v));
}

class Analyzer
{
public:
    explicit Analyzer(const AliveTypes& types)
        : types_(types)
    {
    }

    void run(Method& m)
    {
        lambda_writes(m.body);
        State st;
        pos_.push_back({&m.body, 0});
        for (Param& p : m.params)
        {
            bool ref = false;
            const std::string t = param_ptr(p, ref);
            if (!t.empty() && types_.tracked(t) && !lambda_written_.count(p.name))
            {
                Ptr x;
                x.name = p.name;
                x.ref = ref;
                x.owner = &m.body;
                x.param = &p;
                declare(x, st, &p);
            }
            else
                names_[p.name] = {-1, p.mode == ParamMode::Plain || p.mode == ParamMode::ByVal ? owner_tree(p.type_tree) : false};
        }
        pos_.pop_back();
        block(m.body, st);
        finish();
    }

private:
    const AliveTypes& types_;
    std::vector<Ptr> ptrs_;
    std::map<std::string, Local> names_;
    std::vector<int> live_; // the tracked pointers in scope, also when a local hides the name
    int owners_ = 0;        // the owner locals in scope
    std::vector<std::pair<BlockStmt*, size_t>> pos_; // the open blocks and the index of the statement
    std::map<BinaryExpr*, size_t> assign_at;          // an assignment: the index in the owner block
    std::set<std::string> lambda_written_;
    int for_init_ = 0;
    StmtP* for_slot_ = nullptr; // the "for" statement of the init in progress
    StmtP* slot_ = nullptr;            // the place of the statement in progress
    std::map<const void*, int> ids_;   // one id for each declaration: a loop body runs twice
    const BlockStmt* direct_ = nullptr; // the block whose statements run now; null in a "case"
    struct Ctx
    {
        bool loop = false;
        int owners = 0; // owners_ at the start of the statement
        State exit;     // the join of the states at "break"
        State next;     // the join of the states at "continue"
        Ctx(bool is_loop, int o)
            : loop(is_loop), owners(o)
        {
            exit.dead = next.dead = true;
        }
    };
    std::vector<Ctx> ctx_;

    // The C++ type "T*" of a parameter that can be tracked, or empty. "ref": "ref T" or "in T".
    std::string param_ptr(const Param& p, bool& ref) const
    {
        const TypeRef& t = p.type_tree;
        if (t.kind != TypeRef::Kind::Name || p.weak || p.value || !p.native_type.empty())
            return {};
        if ((p.mode == ParamMode::Ref || p.mode == ParamMode::In) && t.marks.empty())
        {
            TypeRef x = t;
            x.mode = ParamMode::Plain;
            x.marks.push_back({});
            ref = true;
            return render(x);
        }
        if ((p.mode == ParamMode::Plain || p.mode == ParamMode::ByVal) && t.marks.size() == 1
            && t.marks[0].kind == TypeRef::Mark::Kind::Pointer)
            return render(t);
        return {};
    }

    std::string local_ptr(const VarDeclStmt& d) const
    {
        if (d.is_ref || d.fwd_ref || d.weak || d.value || d.shared || d.path || !d.names.empty()
            || lambda_written_.count(d.name))
            return {};
        const TypeRef& t = d.type_tree;
        if (t.kind == TypeRef::Kind::Name)
            return t.mode == ParamMode::Plain && t.marks.size() == 1 && t.marks[0].kind == TypeRef::Mark::Kind::Pointer
                ? render(t)
                : std::string();
        return d.type.empty() ? d.native_type : std::string();
    }

    bool owner_tree(const TypeRef& t) const
    {
        if (t.kind != TypeRef::Kind::Name)
            return true;
        if (t.mode != ParamMode::Plain && t.mode != ParamMode::ByVal)
            return false; // a reference owns nothing
        if (!t.marks.empty())
            return t.marks.back().kind != TypeRef::Mark::Kind::Pointer;
        return !types_.plain(render(t));
    }

    bool owner_local(const VarDeclStmt& d) const
    {
        if (d.is_ref || d.fwd_ref)
            return false;
        if (d.type_tree.kind != TypeRef::Kind::None)
            return owner_tree(d.type_tree);
        if (is_literal(d.init))
            return false;
        if (!d.native_type.empty())
            return !types_.plain(d.native_type) && !types_.tracked(d.native_type);
        return true;
    }

    void lambda_writes(const BlockStmt& b)
    {
        auto on_expr = [&](const Expr& x)
        {
            if (auto* l = std::get_if<LambdaExpr>(&x.v))
                lambda_written_.insert(l->assigns.begin(), l->assigns.end());
        };
        auto on_stmt = [](const Stmt&) {};
        auto w = walk::make_walker(on_expr, on_stmt);
        w.block(b);
    }

    size_t index_in(const BlockStmt* b) const
    {
        for (auto it = pos_.rbegin(); it != pos_.rend(); ++it)
            if (it->first == b)
                return it->second;
        return kNone;
    }

    // "key": the declaration. A second run of a loop body finds the same pointer.
    void declare(Ptr x, State& st, const void* key)
    {
        auto [it, added] = ids_.emplace(key, static_cast<int>(ptrs_.size()));
        const int id = it->second;
        names_[x.name] = {id, false};
        if (added)
            ptrs_.push_back(std::move(x));
        live_.push_back(id);
        st.stale.erase(id);
        st.defs[id] = {nullptr};
    }

    // An operation that can free an object: each pointer in scope is maybe freed.
    void kill(State& st)
    {
        if (st.dead)
            return;
        for (int id : live_)
        {
            st.stale.insert(id);
            Ptr& p = ptrs_[id];
            p.first_kill = std::min(p.first_kill, index_in(p.owner));
        }
    }

    const Local* local(const std::string& name) const
    {
        auto it = names_.find(name);
        return it == names_.end() ? nullptr : &it->second;
    }

    void read(NameExpr& n, State& st)
    {
        const Local* l = n.parts.empty() ? nullptr : local(n.parts[0]);
        if (!l || l->ptr < 0 || st.dead || !st.stale.count(l->ptr))
            return;
        Ptr& p = ptrs_[l->ptr];
        n.alive = (p.ref ? "hot::alive_ref(" : "hot::alive(") + p.name + ", " + p.name + "__g)";
        p.marked = true;
        for (BinaryExpr* d : st.defs[l->ptr])
            if (d)
                p.rearm.insert(d);
    }

    // "lhs = rhs": the value comes first (C++17), then the target.
    void assign(BinaryExpr& b, State& st)
    {
        expr(b.rhs, st);
        auto* n = b.lhs ? std::get_if<NameExpr>(&b.lhs->v) : nullptr;
        const Local* l = n && n->parts.size() == 1 ? local(n->parts[0]) : nullptr;
        if (l && l->ptr >= 0 && !ptrs_[l->ptr].ref)
        {
            if (st.dead)
                return;
            st.stale.erase(l->ptr);
            st.defs[l->ptr] = {&b};
            assign_at[&b] = index_in(ptrs_[l->ptr].owner);
            return;
        }
        expr(b.lhs, st);
        if (!l || l->owner || l->ptr >= 0) // a non-local, an owner local, or the object of a "ref T"
            kill(st);
    }

    void expr(ExprP& e, State& st)
    {
        if (!e || st.dead)
            return;
        Expr& x = *e;
        if (auto* n = std::get_if<NameExpr>(&x.v))
            read(*n, st);
        else if (auto* m = std::get_if<MemberExpr>(&x.v))
            expr(m->obj, st);
        else if (auto* c = std::get_if<CallExpr>(&x.v))
        {
            expr(c->callee, st);
            for (ExprP& a : c->args)
                expr(a, st);
            kill(st);
        }
        else if (auto* ix = std::get_if<IndexExpr>(&x.v))
        {
            expr(ix->obj, st);
            expr(ix->index, st);
        }
        else if (auto* u = std::get_if<UnaryExpr>(&x.v))
        {
            expr(u->operand, st);
            if (!u->postfix && u->op == "await")
                kill(st);
        }
        else if (auto* b = std::get_if<BinaryExpr>(&x.v))
        {
            if (b->op == "=")
                assign(*b, st);
            else if (b->op == "&&" || b->op == "||" || b->op == "??")
            {
                expr(b->lhs, st);
                State r = st;
                expr(b->rhs, r);
                st = join(st, r);
            }
            else
            {
                expr(b->lhs, st);
                expr(b->rhs, st);
            }
        }
        else if (auto* t = std::get_if<TernaryExpr>(&x.v))
        {
            expr(t->cond, st);
            State a = st, b2 = st;
            expr(t->a, a);
            expr(t->b, b2);
            st = join(a, b2);
        }
        else if (auto* p = std::get_if<ParenExpr>(&x.v))
            expr(p->inner, st);
        else if (auto* nw = std::get_if<NewExpr>(&x.v))
        {
            for (ExprP& a : nw->args)
                expr(a, st);
            kill(st);
        }
        else if (auto* tt = std::get_if<TypeTestExpr>(&x.v))
            expr(tt->obj, st);
        else if (auto* ip = std::get_if<InterpExpr>(&x.v))
        {
            for (ExprP& a : ip->args)
                expr(a, st);
        }
        else if (auto* co = std::get_if<CollectionExpr>(&x.v))
        {
            for (ExprP& a : co->elems)
                expr(a, st);
            for (ExprP& a : co->values)
                expr(a, st);
        }
        // A lambda body is another function: its reads are not checked.
    }

    // The scope of a block or a "for": the locals end, an owner local can free an object.
    struct Scope
    {
        std::map<std::string, Local> names;
        size_t live = 0;
        int owners = 0;
    };
    Scope open() const { return {names_, live_.size(), owners_}; }
    void close(const Scope& s, State& st)
    {
        for (size_t i = s.live; i < live_.size(); ++i)
        {
            st.stale.erase(live_[i]);
            st.defs.erase(live_[i]);
        }
        live_.resize(s.live);
        names_ = s.names;
        if (owners_ > s.owners)
            kill(st);
        owners_ = s.owners;
    }

    void block(BlockStmt& b, State& st)
    {
        const Scope s = open();
        pos_.push_back({&b, 0});
        const BlockStmt* outer = std::exchange(direct_, &b);
        for (size_t i = 0; i < b.stmts.size(); ++i)
        {
            pos_.back().second = i;
            stmt(b.stmts[i], st);
        }
        direct_ = outer;
        pos_.pop_back();
        close(s, st);
    }

    void stmt(StmtP& s, State& st)
    {
        slot_ = &s;
        if (s)
            stmt(*s, st);
    }

    // The body of a loop runs twice: the second run sees the state of the back edge.
    template <class Run> void loop(State& st, Run&& run)
    {
        ctx_.emplace_back(true, owners_);
        State entry = st;
        State first = entry;
        run(first);
        State back = join(first, ctx_.back().next);
        State again = join(entry, back);
        ctx_.back().exit = State{};
        ctx_.back().next = State{};
        ctx_.back().exit.dead = ctx_.back().next.dead = true;
        State second = again;
        run(second);
        st = join(join(again, second), ctx_.back().exit);
        st.dead = false;
        ctx_.pop_back();
    }

    // "break" and "continue" end the owner locals of the inner scopes.
    State jump(State st, const Ctx& c)
    {
        if (owners_ > c.owners)
            kill(st);
        return st;
    }

    void stmt(Stmt& s, State& st)
    {
        if (st.dead)
            return;
        if (auto* b = std::get_if<BlockStmt>(&s.v))
            block(*b, st);
        else if (auto* es = std::get_if<ExprStmt>(&s.v))
            expr(es->expr, st);
        else if (auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            expr(d->init, st);
            const std::string t = local_ptr(*d);
            // A declaration in a "case" has no block for the guard: it is not tracked.
            if (!t.empty() && direct_ == pos_.back().first && types_.tracked(t))
            {
                Ptr x;
                x.name = d->name;
                x.decl = d;
                if (for_init_ > 0)
                    x.for_slot = for_slot_; // finish() puts the init into a block before the "for"
                else
                    x.owner = pos_.back().first;
                declare(x, st, d);
            }
            else
            {
                const bool owner = owner_local(*d);
                owners_ += owner ? 1 : 0;
                if (d->names.empty())
                    names_[d->name] = {-1, owner};
                for (const std::string& n : d->names)
                    names_[n] = {-1, owner};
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
            loop(st, [&](State& x) { expr(w->cond, x); stmt(w->body, x); });
        else if (auto* dw = std::get_if<DoWhileStmt>(&s.v))
            loop(st, [&](State& x) { stmt(dw->body, x); expr(dw->cond, x); });
        else if (auto* f = std::get_if<ForStmt>(&s.v))
        {
            const Scope sc = open();
            StmtP* const slot = slot_;
            ++for_init_;
            for_slot_ = slot;
            for (StmtP& x : f->init)
                stmt(x, st);
            --for_init_;
            loop(st, [&](State& x)
                {
                    expr(f->cond, x);
                    stmt(f->body, x);
                    for (ExprP& e : f->step)
                        expr(e, x);
                });
            close(sc, st);
        }
        else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
        {
            expr(fo->range, st);
            const Scope sc = open();
            // A "T*" variable: one value for each step, the guard comes into the body.
            auto* body = fo->body ? std::get_if<BlockStmt>(&fo->body->v) : nullptr;
            const TypeRef& t = fo->type_tree;
            const bool track = body && !fo->is_ref && !fo->value && fo->names.empty() && !lambda_written_.count(fo->name)
                && t.kind == TypeRef::Kind::Name && t.mode == ParamMode::Plain && t.marks.size() == 1
                && t.marks[0].kind == TypeRef::Mark::Kind::Pointer && types_.tracked(render(t));
            names_[fo->name] = {-1, !fo->is_ref && !track};
            owners_ += fo->is_ref || track ? 0 : 1;
            loop(st, [&](State& x)
                {
                    if (track && !x.dead)
                    {
                        Ptr p;
                        p.name = fo->name;
                        p.owner = body;
                        declare(p, x, fo);
                    }
                    stmt(fo->body, x);
                });
            close(sc, st);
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
                ctx_.back().exit = join(ctx_.back().exit, jump(st, ctx_.back()));
            st.dead = true;
        }
        else if (std::holds_alternative<ContinueStmt>(s.v))
        {
            for (auto it = ctx_.rbegin(); it != ctx_.rend(); ++it)
                if (it->loop)
                {
                    it->next = join(it->next, jump(st, *it));
                    break;
                }
            st.dead = true;
        }
        else if (auto* sw = std::get_if<SwitchStmt>(&s.v))
        {
            expr(sw->subject, st);
            ctx_.emplace_back(false, owners_);
            const State entry = st;
            State cur;
            cur.dead = true;
            for (SwitchCase& c : sw->cases)
            {
                cur = join(cur, entry); // a case is reached by the jump or by the fall through
                for (ExprP& l : c.labels)
                    expr(l, cur);
                const BlockStmt* outer = std::exchange(direct_, nullptr);
                for (StmtP& x : c.stmts)
                    stmt(x, cur);
                direct_ = outer;
            }
            st = join(join(cur, ctx_.back().exit), entry); // no case may match
            ctx_.pop_back();
        }
        else if (auto* tr = std::get_if<TryStmt>(&s.v))
        {
            const State entry = st;
            State t = entry;
            block(tr->block, t);
            // A handler can start after any operation of the try block: each pointer is maybe freed.
            State handler = join(entry, t);
            handler.dead = false;
            kill(handler);
            State out = t;
            for (CatchClause& c : tr->catches)
            {
                State h = handler;
                const Scope sc = open();
                names_[c.name] = {-1, true};
                block(c.block, h);
                close(sc, h);
                out = join(out, h);
            }
            if (tr->finally_block)
            {
                State f = join(out, handler);
                f.dead = false;
                block(*tr->finally_block, f);
                if (!out.dead)
                {
                    out.stale.insert(f.stale.begin(), f.stale.end());
                    for (const auto& [id, d] : f.defs)
                        out.defs[id].insert(d.begin(), d.end());
                }
            }
            st = out;
        }
    }

    // The guards and the re-arms of the pointers with a checked read.
    void finish()
    {
        // A checked pointer of a "for" init: "{ init; for (; c; s) body }". The guard comes before the
        // "for", after the init. This comes before the inserts below: they move the places.
        std::map<StmtP*, BlockStmt*> wrapped;
        for (Ptr& p : ptrs_)
        {
            if (!p.marked || !p.for_slot)
                continue;
            auto it = wrapped.find(p.for_slot);
            if (it == wrapped.end())
            {
                StmtP& slot = *p.for_slot;
                ForStmt& f = std::get<ForStmt>(slot->v);
                BlockStmt b;
                b.pos = f.pos;
                for (StmtP& x : f.init)
                    b.stmts.push_back(std::move(x));
                f.init.clear();
                b.stmts.push_back(std::move(slot));
                slot = make_stmt(std::move(b));
                it = wrapped.emplace(p.for_slot, &std::get<BlockStmt>(slot->v)).first;
            }
            p.owner = it->second;
            p.first_kill = p.owner->stmts.size() - 1; // the "for"
            for (BinaryExpr* b : p.rearm)
                assign_at[b] = p.first_kill; // each assignment is in the "for"
        }
        std::vector<const Ptr*> order;
        for (Ptr& p : ptrs_)
        {
            if (!p.marked || p.first_kill == kNone)
                continue;
            for (BinaryExpr* b : p.rearm)
                if (assign_at[b] != kNone && assign_at[b] >= p.first_kill)
                    b->alive_rearm = p.name + "__g";
            // "hot::alive" writes the pointer: it cannot be const.
            if (p.decl)
                p.decl->is_const = false;
            if (p.param)
                p.param->body_const = false;
            order.push_back(&p);
        }
        // From the last index to the first: an insert does not move the next places.
        std::stable_sort(order.begin(), order.end(), [](const Ptr* a, const Ptr* b) { return a->first_kill > b->first_kill; });
        for (const Ptr* p : order)
        {
            const std::string text =
                "hot::AliveGuard " + p->name + "__g(" + (p->ref ? "&" : "") + p->name + ");";
            p->owner->stmts.insert(p->owner->stmts.begin() + static_cast<std::ptrdiff_t>(p->first_kill),
                make_stmt(RawStmt{text, 0}));
        }
    }
};

} // namespace

void mark_alive_reads(Method& m, const AliveTypes& types)
{
    if (m.raw || m.is_abstract)
        return;
    Analyzer(types).run(m);
}

} // namespace hotc
