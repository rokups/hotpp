// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The checks of the script AST. See check.h.
#include "check.h"

#include "ast_walk.h"
#include "builtin_types.h"
#include "cpp_attrs.h"
#include "cpp_form.h"
#include "const_infer.h"
#include "lambda_key.h"
#include "borrow_flow.h"
#include "operator_names.h"
#include "parser/migrate_marks.h" // MIGRATION-TEMP: remove after migration (rule "handle_value_init")

#include <algorithm>
#include <cctype>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace hotc
{

namespace
{

std::set<std::string> declared_names(const ast::Method& m);

using namespace ast;

using walk::make_walker;
using walk::Walker;

// ------------------------------------------------------------------ definite assignment
// A walk over the paths of a body for one name. "PathWalk" keeps one state: "assigned" says
// that the name has a value on the current path, and "alive" says that the path has not ended.
// A "return" or a "throw" ends the path. The merge of two paths keeps "assigned" only when each
// live path has it. A loop body can run zero times, so its assignments do not count after the loop.
// The null analyzer can reuse the walk: the rules for the paths are here, and the hooks give
// the events: a read of the name and a return (or the end of the body) with the state.
struct PathWalk
{
    struct State
    {
        bool assigned = false;
        bool alive = true;
    };

    const std::string& name;
    std::function<void(uint32_t pos)> on_read; // the name is read before it has a value
    std::function<void(uint32_t pos)> on_exit; // a path ends in a "return" with no value in the name
    State st;
    // The "break" states of the loops and the switches that are open: (some break seen, all assigned).
    std::vector<std::pair<bool, bool>> breaks;
    // One entry for each open loop: a "continue" was seen, and all "continue" states assigned.
    std::vector<std::pair<bool, bool>> continues = {};

    static bool is_name(const Expr& e, const std::string& n, bool whole)
    {
        auto* x = std::get_if<NameExpr>(&e.v);
        if (!x || x->parts.empty() || x->parts[0] != n)
            return false;
        return !whole || x->parts.size() == 1;
    }

    static State join(const State& a, const State& b)
    {
        if (!a.alive)
            return b;
        if (!b.alive)
            return a;
        return State{a.assigned && b.assigned, true};
    }

    // The nodes in a lambda body do not count: the lambda runs at another time.
    void reads(const ExprP& e)
    {
        if (e)
            expr(*e);
    }

    void expr(const Expr& e)
    {
        if (auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (!n->parts.empty() && n->parts[0] == name && !st.assigned)
                on_read(n->pos);
        }
        else if (auto* b = std::get_if<BinaryExpr>(&e.v))
        {
            const bool plain = b->op == "=";
            if (is_assign_op(b->op) && b->lhs && is_name(*b->lhs, name, true))
            {
                if (!plain)
                    expr(*b->lhs); // "x += 1" reads x
                reads(b->rhs);
                st.assigned = true;
            }
            else if (b->op == "&&" || b->op == "||")
            {
                reads(b->lhs);
                const bool before = st.assigned; // the right side runs only on some paths
                reads(b->rhs);
                st.assigned = before;
            }
            else
            {
                reads(b->lhs);
                reads(b->rhs);
            }
        }
        else if (auto* t = std::get_if<TernaryExpr>(&e.v))
        {
            reads(t->cond);
            const bool before = st.assigned;
            reads(t->a);
            const bool a = st.assigned;
            st.assigned = before;
            reads(t->b);
            st.assigned = a && st.assigned;
        }
        else if (auto* c = std::get_if<CallExpr>(&e.v))
        {
            reads(c->callee);
            // The call site does not show the mode of the callee. A name that is a whole
            // argument can bind to an "out" or "ref" parameter, so the walk takes it as assigned.
            for (const ExprP& a : c->args)
            {
                if (a && is_name(*a, name, true))
                    st.assigned = true;
                else
                    reads(a);
            }
        }
        else if (auto* m = std::get_if<MemberExpr>(&e.v))
        {
            reads(m->obj);
        }
        else if (auto* ix = std::get_if<IndexExpr>(&e.v))
        {
            reads(ix->obj);
            reads(ix->index);
        }
        else if (auto* u = std::get_if<UnaryExpr>(&e.v))
        {
            reads(u->operand);
        }
        else if (auto* p = std::get_if<ParenExpr>(&e.v))
        {
            reads(p->inner);
        }
        else if (auto* nw = std::get_if<NewExpr>(&e.v))
        {
            for (const ExprP& a : nw->args)
                reads(a);
        }
        else if (auto* tt = std::get_if<TypeTestExpr>(&e.v))
        {
            reads(tt->obj);
        }
        else if (auto* ip = std::get_if<InterpExpr>(&e.v))
        {
            for (const ExprP& a : ip->args)
                reads(a);
        }
        else if (auto* co = std::get_if<CollectionExpr>(&e.v))
        {
            for (const ExprP& a : co->elems)
                reads(a);
            for (const ExprP& a : co->values)
                reads(a);
        }
    }

    void block(const BlockStmt& b)
    {
        for (const StmtP& s : b.stmts)
            stmt(s);
    }

    void stmt(const StmtP& s)
    {
        if (s)
            stmt(*s);
    }

    // Run "f" and restore the state after it. The result is the state at the end of "f".
    template <class F> State branch(F&& f)
    {
        const State saved = st;
        f();
        const State out = st;
        st = saved;
        return out;
    }

    // A loop body can run zero times: its assignments are lost.
    template <class F> void maybe(F&& f)
    {
        const State saved = st;
        breaks.emplace_back(false, true);
        continues.emplace_back(false, true);
        f();
        continues.pop_back();
        breaks.pop_back();
        st = saved;
    }

    void stmt(const Stmt& s)
    {
        if (!st.alive)
            return; // dead code after a return, a throw, a break or a continue
        if (auto* b = std::get_if<BlockStmt>(&s.v))
        {
            block(*b);
        }
        else if (auto* es = std::get_if<ExprStmt>(&s.v))
        {
            reads(es->expr);
        }
        else if (auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            reads(d->init);
        }
        else if (auto* i = std::get_if<IfStmt>(&s.v))
        {
            reads(i->cond);
            const State a = branch([&] { stmt(i->then); });
            const State b = branch([&] { stmt(i->otherwise); });
            st = join(a, b);
        }
        else if (auto* w = std::get_if<WhileStmt>(&s.v))
        {
            reads(w->cond);
            maybe([&] { stmt(w->body); });
        }
        else if (auto* dw = std::get_if<DoWhileStmt>(&s.v))
        {
            // The body runs at least one time. A "continue" jumps to the condition. The state at
            // the condition is the meet of the end of the body and the "continue" states. The
            // state after the loop is the meet of the condition state and the "break" states.
            breaks.emplace_back(false, true);
            continues.emplace_back(false, true);
            stmt(dw->body);
            const auto brk = breaks.back();
            const auto cont = continues.back();
            breaks.pop_back();
            continues.pop_back();
            State end = st;
            if (cont.first)
            {
                if (end.alive)
                    end.assigned = end.assigned && cont.second;
                else
                    end = State{cont.second, true};
            }
            st = end;
            if (st.alive)
                reads(dw->cond);
            if (!st.alive && brk.first)
                st = State{brk.second, true};
            else if (st.alive && brk.first)
                st.assigned = st.assigned && brk.second;
            else if (!st.alive)
                st = State{false, true}; // no path leaves the loop: keep the safe side
        }
        else if (auto* f = std::get_if<ForStmt>(&s.v))
        {
            for (const StmtP& x : f->init)
                stmt(x);
            reads(f->cond);
            maybe(
                [&]
                {
                    stmt(f->body);
                    for (const ExprP& x : f->step)
                        reads(x);
                });
        }
        else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
        {
            reads(fo->range);
            maybe([&] { stmt(fo->body); });
        }
        else if (auto* r = std::get_if<ReturnStmt>(&s.v))
        {
            reads(r->expr);
            if (!st.assigned)
                on_exit(r->pos);
            st.alive = false;
        }
        else if (std::holds_alternative<BreakStmt>(s.v))
        {
            if (!breaks.empty())
            {
                breaks.back().first = true;
                breaks.back().second = breaks.back().second && st.assigned;
            }
            st.alive = false;
        }
        else if (std::holds_alternative<ContinueStmt>(s.v))
        {
            if (!continues.empty())
            {
                continues.back().first = true;
                continues.back().second = continues.back().second && st.assigned;
            }
            st.alive = false;
        }
        else if (auto* sw = std::get_if<SwitchStmt>(&s.v))
        {
            reads(sw->subject);
            const State start = st;
            bool has_default = false;
            State exit{false, false}; // no path yet
            breaks.emplace_back(false, true);
            for (const SwitchCase& c : sw->cases)
            {
                has_default = has_default || c.is_default;
                st = start; // a fall-through keeps at most what the start has
                for (const ExprP& l : c.labels)
                    reads(l);
                for (const StmtP& x : c.stmts)
                    stmt(x);
                if (&c == &sw->cases.back())
                    exit = join(exit, st);
            }
            const auto brk = breaks.back();
            breaks.pop_back();
            if (brk.first)
                exit = join(exit, State{brk.second, true});
            if (!has_default)
                exit = join(exit, start);
            st = exit;
        }
        else if (auto* t = std::get_if<ThrowStmt>(&s.v))
        {
            reads(t->expr);
            st.alive = false;
        }
        else if (auto* tr = std::get_if<TryStmt>(&s.v))
        {
            const State start = st;
            block(tr->block);
            State exit = st;
            for (const CatchClause& c : tr->catches)
            {
                st = start; // the try block can throw before any assignment
                block(c.block);
                exit = join(exit, st);
            }
            st = exit;
            if (tr->finally_block)
            {
                const bool live = st.alive;
                if (!live)
                    st = start;
                block(*tr->finally_block);
                st.alive = live && st.alive;
            }
        }
    }
};

// Report the "out" parameters that a body does not assign (design 7.10.1).
template <class Report>
void check_out_params(const std::vector<Param>& params, const BlockStmt& body, uint32_t end_pos, Report&& report)
{
    for (const Param& p : params)
    {
        if (p.mode != ParamMode::Out)
            continue;
        const std::string unassigned = "out parameter \"" + p.name + "\" is not assigned on every path";
        const std::string early = "out parameter \"" + p.name + "\" is read before it is assigned";
        PathWalk w{p.name, [&](uint32_t pos) { report(pos, early); }, [&](uint32_t pos) { report(pos, unassigned); }, {}, {}};
        w.block(body);
        if (w.st.alive && !w.st.assigned)
            report(end_pos, unassigned);
    }
}

// ------------------------------------------------------------------ type text
std::string trim(const std::string& s)
{
    size_t b = s.find_first_not_of(" \t");
    if (b == std::string::npos)
        return {};
    return s.substr(b, s.find_last_not_of(" \t") - b + 1);
}

bool starts_with(const std::string& s, const char* p)
{
    return s.compare(0, std::char_traits<char>::length(p), p) == 0;
}

// A trailing "*" or "&" of the type. Gives the type without it in "base".
bool is_borrowed_form(const std::string& type, std::string& base)
{
    std::string t = trim(type);
    if (t.empty() || (t.back() != '*' && t.back() != '&'))
        return false;
    while (!t.empty() && (t.back() == '*' || t.back() == '&' || t.back() == ' '))
        t.pop_back();
    if (starts_with(t, "const "))
        t = trim(t.substr(6));
    base = t;
    return true;
}

// The arguments of the top level template argument list of a type, for example
// "std::vector<Foo*>" gives "Foo*". Gives an empty vector when there is none.
std::vector<std::string> template_args(const std::string& type)
{
    std::vector<std::string> out;
    const size_t open = type.find('<');
    const size_t close = type.rfind('>');
    if (open == std::string::npos || close == std::string::npos || close < open)
        return out;
    int depth = 0;
    std::string cur;
    for (size_t i = open + 1; i < close; ++i)
    {
        const char c = type[i];
        if (c == '<' || c == '(')
            ++depth;
        if (c == '>' || c == ')')
            --depth;
        if (c == ',' && depth == 0)
        {
            out.push_back(trim(cur));
            cur.clear();
        }
        else
        {
            cur += c;
        }
    }
    if (!trim(cur).empty())
        out.push_back(trim(cur));
    return out;
}

// ------------------------------------------------------------------ the checker
// True when the type text has the word "ref" as a token: "ref T", "List<ref T>" or a tuple member.
bool has_ref_word(const std::string& type)
{
    auto word_char = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    size_t i = 0;
    while (i < type.size())
    {
        if (!word_char(type[i]))
        {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < type.size() && word_char(type[j]))
            ++j;
        if (type.compare(i, j - i, "ref") == 0)
            return true;
        i = j;
    }
    return false;
}

// True when the type text names a view: "T[]", "string_view" or "span<". A view stored in a field or a
// container can outlive its source.
// A "function<...>" part is skipped: a view in its signature is a parameter or a result, not storage.
bool has_view_word(const std::string& type)
{
    std::string t = type;
    for (size_t p = t.find("function<"); p != std::string::npos; p = t.find("function<"))
    {
        size_t i = p + 9;
        for (int depth = 1; i < t.size() && depth > 0; ++i)
            depth += t[i] == '<' ? 1 : t[i] == '>' ? -1 : 0;
        t.erase(p, i - p);
    }
    return t.find("[]") != std::string::npos || t.find("string_view") != std::string::npos
        || t.find("span<") != std::string::npos;
}

constexpr const char* kRefStorageError =
    "'ref' cannot be stored in a field, a collection, a 'T?', a tuple or a handle. A 'ref' lives only in a local, "
    "a 'foreach' variable, a parameter or a 'ref' return. Use a value or a handle 'T'";

// The place that a "ref" names (doc/type-design.md, "Lifetime of a ref"). "roots" are the names at the
// start of the place. A field of "this" has the root "this.name": it cannot collide with a local. "element"
// is true when the place can dangle after a change of its root: an element of a container, or a place
// behind a handle, a pointer, a "T?" or a "*". "any_field" is true for the result of a call of a "ref"
// method: it can be an element of any field of the object, so the change of the shape of any such field
// ends it.
struct Place
{
    std::set<std::string> roots;
    bool element = false;
    bool any_field = false;
    bool temporary = false;
    // Roots from an argument of a "ref" call that is not an element: a shape change of such a root does not
    // end the ref. A root in this set is also in "roots".
    std::set<std::string> plain_roots;

    // True when a shape change of the root "r" ends a ref with this place.
    bool shape_root(const std::string& r) const { return element && roots.count(r) && !plain_roots.count(r); }
};

// A live "ref" local or "foreach (ref ...)" variable. The "await" and lambda rules use each entry.
// The stale rule (borrow_flow.h) uses an entry with a "key" that is not "stable".
struct RefInfo
{
    Place place;
    uint32_t pos = 0;
    std::string type = {}; // the declared type of the initializer, or empty when not known
    const void* key = nullptr; // the declaration: a VarDeclStmt or a ForOfStmt
    bool stable = true; // no kill can free the target (design 06, "Stale borrows")
    bool indexed = false; // the place has an element step: an index, an element call or a call that is not stable
    bool view = false; // a view local ("Span<T> s = v;"): a borrow of the elements of its source
    bool whole = false; // "ref x = y" names the whole local "y" (not a ref): it is in no object
    std::string member = {}; // the first member of the path: "items" in "ref x = o.items[0]"
};

// A ".hot" script has no named casts. Calls "report(pos, message)" when the call is a named cast.
template <class Report>
void named_cast_error(const CallExpr& c, Report&& report)
{
    const auto* nm = c.callee ? std::get_if<NameExpr>(&c.callee->v) : nullptr;
    if (!nm || nm->parts.size() != 1)
        return;
    const std::string& n = nm->parts[0];
    if (n == "dynamic_cast")
        report(nm->pos, "'dynamic_cast' is not supported: use 'as' or 'is'");
    else if (n == "static_cast" || n == "const_cast" || n == "reinterpret_cast")
        report(nm->pos, "'" + n + "' is not supported: use a C style cast '(T)e' or 'T(e)'");
}

// Walks a whole expression of a ".hot" script for named casts. The
// expression is a default argument or an other expression that no body walk reaches.
template <class Report>
void check_default_casts(const ExprP& root, Report&& report)
{
    if (!root)
        return;
    auto fe = [&](const Expr& e)
    {
        if (const auto* c = std::get_if<CallExpr>(&e.v))
            named_cast_error(*c, report);
    };
    auto fs = [](const Stmt&) {};
    make_walker(fe, fs).expr(*root);
}

// The key of the libclang facts of a local container type (borrow_flow.h). Each plain type argument
// becomes "int": the probe cannot name a script type, a bare name gets its namespace only after the
// queries, and the constness of a container member does not depend on the element type. Empty: the
// type is not a template.
std::string container_fact_key(TypeRef t)
{
    if (t.kind != TypeRef::Kind::Name || !t.has_args || !t.marks.empty())
        return {};
    bool changed = false;
    for (TypeRef& a : t.args)
        if (a.kind == TypeRef::Kind::Name && !a.has_args && a.marks.empty())
        {
            TypeRef i;
            i.kind = TypeRef::Kind::Name;
            i.path = {"int"};
            a = i;
            changed = true;
        }
    t.mode = ParamMode::Plain;
    t.readonly = false;
    return changed ? render(t) : std::string();
}

// The same key for a field. A "T[]" field is a "std::vector<T>".
std::string field_fact_key(const Field& f)
{
    const TypeRef& t = f.type_tree;
    const bool list = t.marks.size() == 1 && t.marks[0].kind == TypeRef::Mark::Kind::Array && !t.marks[0].fixed();
    return list ? "std::vector<int>" : container_fact_key(t);
}

struct Checker
{
    const ClassDef& cd;
    const TypeModel& types;
    const LineMap& map;
    Diagnostics& diag;
    bool strict; // true: a borrowed-storage finding is an error. False: a warning.
    bool is_cpp; // true: the class is from a ".cpp" script
    bool std_below_20; // true: the C++ standard of the build is older than C++20

    std::set<std::pair<uint32_t, std::string>> reported = {};
    bool in_async = false; // true while the body of an "async" method is in progress
    bool in_async_void = false; // the same, and the value type of the method is "void"
    std::set<std::string> fn_names = {}, field_names = {};
    std::set<std::string> locals = {}; // parameters and locals of the body in progress
    std::set<std::string> borrowed = {}; // the locals that hold a borrowed pointer or a reference
    std::set<std::string> out_locals = {}; // the live "out" borrows: a write through them is an error
    std::vector<std::set<std::string>> out_stack = {}; // "out_locals" at the start of each open block
    struct Scope
    {
        std::set<std::string> locals;
        std::map<std::string, std::string> local_types = {};
        std::set<std::string> borrowed;
    };
    std::vector<Scope> scopes = {}; // the state at the start of each lambda that is open
    std::map<std::string, std::string> local_types = {}; // the declared type of a local ("": not known)
    std::set<std::string> owning_locals = {}; // the locals and by-value parameters that own their elements
    std::vector<std::set<std::string>> owning_stack = {}; // owning_locals at the start of each open block
    // The view locals ("T[] s = v;", "std.string_view w = t;") and the root of the container that they
    // view. Rule V2 uses it: a return of "s" is a view of a local owner. The stale rule covers a use after
    // a shape change (track_view_borrow).
    std::map<std::string, std::string> view_src = {};
    std::vector<std::map<std::string, std::string>> view_stack = {}; // view_src at the start of each open block
    // The roots of a fixed size "T[N]": the fields "this.f" of the class and the locals of the body. A view
    // of such a root is stable: its size cannot change.
    std::set<std::string> fixed_fields = {}, fixed_locals = {};
    std::string method_ret = {}; // the declared return type of the method in progress
    std::map<std::string, std::string> field_types = {}; // the declared type of each field
    std::set<const Expr*> property_targets = {}; // the property targets of "=": not reads
    std::set<const Expr*> ordered = {}; // the nodes that check_eval_order has seen
    std::set<const Expr*> callee_names = {}; // names in the callee place of a call
    std::set<const Expr*> arg_names = {}; // the arguments of a call: a method group is valid there
    std::map<std::string, RefInfo> refs = {}; // the "ref" locals that are live in the body in progress
    std::vector<std::map<std::string, RefInfo>> refs_stack = {}; // "refs" at the start of each open block
    std::set<std::string> ref_params = {}; // the "ref" and "out" parameters of the body in progress
    // The live "ref" entries that the variable of a "foreach" hides. The end of the loop gives them back.
    std::map<const Stmt*, std::vector<std::pair<std::string, RefInfo>>> hidden_refs = {};
    // The refs of a declaration that start at the end of the declaration statement.
    std::map<const VarDeclStmt*, std::vector<std::pair<std::string, RefInfo>>> pending_refs = {};
    std::set<std::string> copy_params = {}; // the plain, "in" and "[byval]" parameters of the body in progress
    bool method_ret_ref = false; // true while the body of a method with a "ref T" return is in progress
    std::set<std::string> this_locals = {}; // the locals that are "this" from the declaration on
    std::set<std::string> weak_fields = {}; // the "[weak]" fields of the class
    std::set<std::string> weak_locals = {}; // the "[weak]" parameters and locals of the body in progress
    const std::vector<ClassDef>* classes = nullptr; // the script classes of the unit, with the imported classes
    const NativeMethodFacts* facts = nullptr; // the libclang facts of native member functions, or null
    const ModuleFacts* module = nullptr; // the module variables and free functions of the unit, or null
    StaleInput stale = {}; // the borrows and the kills of the stale rule (borrow_flow.h)
    std::map<std::string, std::string> fact_keys = {}; // a local: the facts key of its container type
    std::set<std::string> in_params = {}; // the "in" parameters of the body in progress
    bool in_readonly = false; // true while the body of a "readonly" method is in progress

    // True when the method returns "ref T". The checker runs before and after the lowering of the return type.
    static bool is_ref_ret(const Method& m) { return m.ret_ref || is_ref_return_text(m.ret); }

    // The own method (a method or a static) with a name and a "ref" return, or null.
    const Method* own_ref_method(const std::string& name) const
    {
        for (const std::vector<Method>* list : {&cd.methods, &cd.statics})
            for (const Method& m : *list)
                if (m.written_name() == name && is_ref_ret(m))
                    return &m;
        return nullptr;
    }

    // True when the method is one of the statics of the class.
    bool is_own_static(const Method* m) const
    {
        for (const Method& s : cd.statics)
            if (&s == m)
                return true;
        return false;
    }

    // The root of a plain name: a field of this gets the tag "this.name". A local or a parameter keeps its name.
    std::string name_root(const std::string& n) const
    {
        return !locals.count(n) && field_names.count(n) ? "this." + n : n;
    }

    // The root of a dotted name. "me.xs" is the field "this.xs" when the local "me" is "this".
    std::string parts_root(const std::vector<std::string>& parts) const
    {
        return parts.size() > 1 && this_locals.count(parts[0]) && field_names.count(parts[1]) ? "this." + parts[1]
                                                                                              : name_root(parts[0]);
    }

    // The declared type of a local, a parameter or a field. Empty when not known (a "var" local).
    std::string name_type(const std::string& n) const
    {
        if (locals.count(n))
        {
            auto l = local_types.find(n);
            return l == local_types.end() ? std::string() : l->second;
        }
        auto f = field_types.find(n);
        return f == field_types.end() ? std::string() : f->second;
    }

    // The declared type of an object expression, or empty.
    std::string expr_type(const Expr& e) const
    {
        if (const auto* n = std::get_if<NameExpr>(&e.v))
            return n->parts.size() == 1 ? name_type(n->parts[0]) : std::string();
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
            {
                auto f = field_types.find(m->name);
                return f == field_types.end() ? std::string() : f->second;
            }
            return std::string();
        }
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner ? expr_type(*p->inner) : std::string();
        if (const auto* u = std::get_if<UnaryExpr>(&e.v); u && is_bang(*u))
            return expr_type(*u->operand);
        return std::string();
    }

    // The declared type of the field "a.b.c" of a class of the unit, or empty.
    std::string member_type(const MemberExpr& m) const
    {
        const auto* inner = m.obj ? std::get_if<MemberExpr>(&m.obj->v) : nullptr;
        std::string owner = m.obj ? expr_type(*m.obj) : std::string();
        if (owner.empty() && inner)
            owner = member_type(*inner);
        owner = bare_type(owner);
        if (classes)
            for (const ClassDef& k : *classes)
                if (k.name == owner)
                    for (const Field& f : k.fields)
                        if (f.name == m.name)
                            return f.type;
        return {};
    }

    // True when a place behind a value of this type can dangle after the value is replaced: a handle, a
    // pointer, a "T?" or a box of a script class. A struct and a builtin value are not.
    bool is_replaceable_type(const std::string& type) const
    {
        std::string t = trim(type);
        if (t.rfind("const ", 0) == 0)
            t = trim(t.substr(6));
        if (t.empty())
            return false;
        if (t.back() == '?' || t.back() == '*' || t[0] == '$')
            return true;
        return types.is_handle(t) || (types.is_script_class(t) && !types.is_script_value(t));
    }

    // True when a change of a field of this type can move or remove the places inside it: any type that is
    // not a builtin scalar (a container, a string, an array, a struct or a replaceable value).
    bool can_reshape(const std::string& type) const
    {
        const std::string t = trim(type);
        if (t.empty())
            return false;
        // Any type that is not a builtin scalar can hold a container: a struct, for example.
        for (const BuiltinType& b : builtin_types())
            if (t == b.script || (b.alias && t == b.alias) || t == b.cpp)
                return false;
        return true;
    }

    // True when the type is a type of the prelude of std or eastl: "std.vector<int>", "eastl::string".
    static bool is_prelude_container(const std::string& t)
    {
        for (const char* p : {"std.", "std::", "eastl.", "eastl::"})
            if (t.rfind(p, 0) == 0)
                return true;
        return false;
    }

    // The type text without "const ", "$" and the marks "&", "*" and "?".
    static std::string bare_type(const std::string& type)
    {
        std::string t = trim(type);
        if (t.rfind("const ", 0) == 0)
            t = trim(t.substr(6));
        while (!t.empty() && (t.back() == '&' || t.back() == '*' || t.back() == '?'))
            t = trim(t.substr(0, t.size() - 1));
        if (!t.empty() && t[0] == '$')
            t = trim(t.substr(1));
        return t;
    }

    // A method with a "ref" return of a script class. "is_static" is true for a static method.
    struct RefMethod
    {
        const Method* m = nullptr;
        bool is_static = false;
    };

    // The method "name" with a "ref" return of the script class of the type, else an empty result.
    RefMethod ref_method_of(const std::string& type, const std::string& name) const
    {
        const std::string t = bare_type(type);
        if (!classes || t.empty())
            return {};
        for (const ClassDef& c : *classes)
        {
            if (c.name != t && c.key_name() != t)
                continue;
            for (const Method& m : c.methods)
                if (m.written_name() == name && is_ref_ret(m))
                    return {&m, false};
            for (const Method& m : c.statics)
                if (m.written_name() == name && is_ref_ret(m))
                    return {&m, true};
            return {};
        }
        return {};
    }

    // True when the method returns "T*" where "T" is a value struct: a script struct or a native value
    // that is not a builtin scalar (a ".hot" script only).
    bool is_ptr_ret(const Method& m) const
    {
        std::string base;
        if (is_cpp || is_ref_ret(m) || !is_single_pointer(m.ret) || !is_borrowed_form(m.ret, base))
            return false;
        base = bare_type(base);
        if (base.empty() || is_prelude_container(base) || !can_reshape(base))
            return false;
        if (types.is_script_class(base))
            return types.is_script_value(base);
        return types.lookup(base).kind == Kind::Value;
    }

    // True when a call on a receiver of this type can give a reference into the receiver: a native class,
    // a handle or a pointer to one, or a type that is not known. A script class, a builtin scalar, a view,
    // an array and a type of the prelude give a temporary.
    bool is_native_receiver(const std::string& type) const
    {
        const std::string t = bare_type(type);
        if (t.empty())
            return true;
        if (t.find('[') != std::string::npos || is_prelude_container(t) || types.is_script_class(t))
            return false;
        return can_reshape(t); // false for a builtin scalar
    }

    // True when the chain of the expression starts at a "[weak]" handle. Each read of a weak handle locks it
    // and gives a temporary strong handle.
    bool starts_weak(const Expr& e) const
    {
        if (const auto* n = std::get_if<NameExpr>(&e.v))
            return !n->parts.empty() && (locals.count(n->parts[0]) ? weak_locals.count(n->parts[0]) != 0
                                                                   : weak_fields.count(n->parts[0]) != 0);
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (!m->obj)
                return false;
            if (std::holds_alternative<ThisExpr>(m->obj->v))
                return weak_fields.count(m->name) != 0;
            return starts_weak(*m->obj);
        }
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && starts_weak(*p->inner);
        if (const auto* u = std::get_if<UnaryExpr>(&e.v); u && is_bang(*u))
            return starts_weak(*u->operand);
        return false;
    }

    // The place of a plain name that starts a chain. "stepped" is true when the chain goes on with ".member".
    void name_place(const std::vector<std::string>& parts, bool stepped, Place& out) const
    {
        const std::string& first = parts[0];
        out = Place();
        auto it = refs.find(first);
        if (it != refs.end())
        {
            out = it->second.place; // a "ref" local: the place that it stores
            // The owner behind the ref can be replaced when its type is not known or is replaceable.
            if (stepped && (it->second.type.empty() || is_replaceable_type(it->second.type)))
                out.element = true;
            return;
        }
        out.roots.insert(name_root(first)); // an unknown name is a module variable: a valid root
        out.roots.insert(parts_root(parts)); // "me.xs": a new value of "me" and a change of "this.xs" end the ref
        if (stepped)
        {
            const std::string t = name_type(first);
            // A "var" local has no type text: treat it as a handle.
            if (is_replaceable_type(t) || (t.empty() && locals.count(first)))
                out.element = true;
        }
    }

    // R5 and D4: the place of the result of a call of the own "ref" method "m" is the shortest of the roots of
    // the object ("obj") and the roots of each argument at a "ref" or "out" parameter.
    bool call_place(const CallExpr& c, const Method& m, const Place& obj, Place& out) const
    {
        out = obj;
        out.element = true;
        out.any_field = true;
        for (size_t i = 0; i < c.args.size() && i < m.params.size(); ++i)
        {
            const ParamMode mode = m.params[i].mode;
            Place a;
            if (!c.args[i] || (mode != ParamMode::Ref && mode != ParamMode::Out) || !place_of(*c.args[i], a))
                continue;
            // The flags "element" and "any_field" are for the object only: an argument keeps its own flags.
            for (const std::string& r : a.roots)
            {
                if (out.roots.insert(r).second)
                {
                    if (!a.shape_root(r))
                        out.plain_roots.insert(r);
                }
                else if (a.shape_root(r))
                    out.plain_roots.erase(r);
            }
        }
        return true;
    }

    // Finds the place of an expression. Returns false for a temporary value: "out.temporary" is true.
    bool place_of(const Expr& e, Place& out) const
    {
        auto temp = [&]
        {
            out = Place();
            out.temporary = true;
            return false;
        };
        if (const auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (n->parts.empty())
                return temp();
            name_place(n->parts, n->parts.size() > 1, out);
            return true;
        }
        if (std::holds_alternative<ThisExpr>(e.v) || std::holds_alternative<BaseExpr>(e.v))
        {
            out = Place();
            out.roots.insert("this");
            return true;
        }
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (m->safe || !m->obj)
                return temp();
            if (std::holds_alternative<ThisExpr>(m->obj->v))
            { // a field of this: the field is the root
                out = Place();
                out.roots.insert("this." + m->name);
                return true;
            }
            if (!place_of(*m->obj, out))
                return temp();
            if (is_replaceable_type(expr_type(*m->obj)))
                out.element = true; // the owner can be replaced
            return true;
        }
        if (const auto* ix = std::get_if<IndexExpr>(&e.v))
        {
            if (!ix->obj || !place_of(*ix->obj, out))
                return temp();
            out.element = true;
            return true;
        }
        if (const auto* pe = std::get_if<ParenExpr>(&e.v))
            return pe->inner && place_of(*pe->inner, out) ? true : temp();
        if (const auto* u = std::get_if<UnaryExpr>(&e.v))
        {
            if (is_bang(*u))
                return place_of(*u->operand, out) ? true : temp();
            if (u->postfix || u->op != "*" || !u->operand || !place_of(*u->operand, out))
                return temp();
            out.element = true; // the target of a handle or a pointer: the owner can be replaced
            return true;
        }
        if (const auto* t = std::get_if<TernaryExpr>(&e.v))
        {
            Place a, b;
            if (!t->a || !t->b || !place_of(*t->a, a) || !place_of(*t->b, b))
                return temp();
            out = a;
            out.roots.insert(b.roots.begin(), b.roots.end());
            out.element = a.element || b.element;
            out.any_field = a.any_field || b.any_field;
            for (const Place* side : {&a, &b})
                for (const std::string& r : side->plain_roots)
                    if (!a.shape_root(r) && !b.shape_root(r))
                        out.plain_roots.insert(r);
            return true;
        }
        if (const auto* c = std::get_if<CallExpr>(&e.v))
        {
            if (!c->callee)
                return temp();
            if (const auto* cn = std::get_if<NameExpr>(&c->callee->v))
            {
                // "xs.back()": the container is the first part of the name.
                if (cn->parts.size() >= 2 && is_element_call(cn->parts.back()))
                {
                    name_place(cn->parts, true, out);
                    out.element = true;
                    return true;
                }
                if (const Method* om = own_ref_method(cn->parts.back());
                    om && (cn->parts.size() > 1 || !locals.count(cn->parts[0])))
                {
                    Place obj; // a static method has no object: only the arguments are roots
                    if (!is_own_static(om))
                    {
                        if (cn->parts.size() == 1)
                            obj.roots.insert("this");
                        else
                            name_place(cn->parts, true, obj);
                    }
                    return call_place(*c, *om, obj, out);
                }
                // "o.F()" or "Class.F()" where "F" of another script class returns "ref": the roots of "o",
                // as an element, and the roots of each "ref" argument.
                if (cn->parts.size() == 2 && !starts_weak(*c->callee))
                {
                    const std::string& first = cn->parts[0];
                    const bool is_var = locals.count(first) || field_names.count(first) || refs.count(first);
                    if (is_var || types.is_script_class(first))
                    {
                        const RefMethod rm = ref_method_of(is_var ? name_type(first) : first, cn->parts[1]);
                        if (rm.m && (is_var || rm.is_static))
                        {
                            Place obj; // a static method has no object: only the arguments are roots
                            if (!rm.is_static)
                                name_place(cn->parts, true, obj);
                            return call_place(*c, *rm.m, obj, out);
                        }
                    }
                }
                // A native call "o.G()" on a native receiver "o": the place is an element of "o". The checker
                // does not know the real owner of the reference. A value return fails in the C++ compile.
                if (cn->parts.size() >= 2 && !starts_weak(*c->callee))
                {
                    const std::string& first = cn->parts[0];
                    const bool is_var = locals.count(first) || field_names.count(first) || refs.count(first);
                    const std::string t = cn->parts.size() == 2 && is_var ? name_type(first) : std::string();
                    if ((is_var || !types.is_script_class(first)) && (cn->parts.size() > 2 || is_native_receiver(t)))
                    {
                        name_place(cn->parts, true, out);
                        out.element = true;
                        return true;
                    }
                }
                return temp();
            }
            if (const auto* cm = std::get_if<MemberExpr>(&c->callee->v))
            {
                if (!cm->safe && cm->obj && is_element_call(cm->name) && place_of(*cm->obj, out))
                {
                    out.element = true;
                    return true;
                }
                if (const Method* om = cm->safe || !cm->obj ? nullptr : own_ref_method(cm->name))
                {
                    Place obj;
                    if (!is_own_static(om) && !place_of(*cm->obj, obj))
                        return temp();
                    return call_place(*c, *om, obj, out);
                }
                // A "ref" call on an object of another script class: see the NameExpr form above.
                if (!cm->safe && cm->obj && !starts_weak(*cm->obj))
                    if (const RefMethod rm = ref_method_of(expr_type(*cm->obj), cm->name); rm.m)
                    {
                        Place obj;
                        if (!rm.is_static && !place_of(*cm->obj, obj))
                            return temp();
                        return call_place(*c, *rm.m, obj, out);
                    }
                // A native call on a native receiver: see the NameExpr form above.
                if (!cm->safe && cm->obj && !std::holds_alternative<ThisExpr>(cm->obj->v)
                    && !std::holds_alternative<BaseExpr>(cm->obj->v) && !starts_weak(*cm->obj)
                    && is_native_receiver(expr_type(*cm->obj)) && place_of(*cm->obj, out))
                {
                    out.element = true;
                    return true;
                }
                return temp();
            }
        }
        return temp();
    }

    // A view local over a container ("T[] s = v;") acts like a "ref" to an element of the root of "v": a
    // later shape change of "v" makes the view stale, and a use of a stale view is an error.
    void track_view(const VarDeclStmt& d)
    {
        for (const std::string& n : d.names)
            view_src.erase(n);
        if (d.names.empty())
            view_src.erase(d.name);
        if (is_cpp || scopes.size() || d.is_ref || !d.names.empty() || !d.init || !is_view_type(d.type))
            return;
        if (const std::string r = root_name(*d.init); !r.empty() && (r.rfind("this.", 0) == 0 || owning_locals.count(r)))
            view_src[d.name] = r;
    }

    // A fixed size array tree "T[N]": a "[]" is a vector and a span has its own mark.
    static bool is_fixed_tree(const TypeRef& t)
    {
        return !t.marks.empty() && t.marks.back().kind == TypeRef::Mark::Kind::Array && !t.marks.back().span;
    }

    // A view local of a place ("Span<int> s = this.xs;") is a borrow of the elements of the place (design
    // 05): a later shape change of the source makes it stale (borrow_flow.h). A view of a "T[N]" is stable.
    // A view of a call result has no place: it stays a plain view.
    void track_view_borrow(const VarDeclStmt& d)
    {
        Place pl;
        if (is_cpp || d.is_ref || !d.init || !d.names.empty() || !view_tree(d.type_tree))
            return;
        if (!place_of(*d.init, pl))
        {
            if (temp_under_step(*d.init) || owning_temp(*d.init))
                error(d.pos, "the view '" + d.name + "' binds to a temporary value: it ends at the end of the statement. "
                                 "Put the value in a local first");
            return;
        }
        pl.element = true; // the view points to the elements, not to the source variable
        const std::string r = root_name(*d.init);
        bool stable = !r.empty() && (fixed_fields.count(r) || fixed_locals.count(r));
        if (const auto* n = std::get_if<NameExpr>(&d.init->v); n && n->parts.size() == 1)
            if (auto it = refs.find(n->parts[0]); it != refs.end())
                stable = it->second.stable; // a view of a view
        stale.borrows.insert(&d);
        pending_refs[&d].emplace_back(d.name, RefInfo{pl, d.pos, d.type, &d, stable, true, true});
    }

    // True when "e" makes a new value that owns its elements: "new T[n]", or a call of a method of this
    // class that returns a value and not a view. A view result ("Span<T> Get()") has no owner here.
    bool owning_temp(const Expr& e) const
    {
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && owning_temp(*p->inner);
        if (std::holds_alternative<NewExpr>(e.v))
            return true;
        const auto* c = std::get_if<CallExpr>(&e.v);
        const Method* m = nullptr;
        if (const auto* n = c && c->callee ? std::get_if<NameExpr>(&c->callee->v) : nullptr;
            n && n->parts.size() == 1 && !locals.count(n->parts[0]))
            m = own_method(n->parts[0]);
        else if (const auto* mm = c && c->callee ? std::get_if<MemberExpr>(&c->callee->v) : nullptr;
                 mm && mm->obj && !mm->safe && std::holds_alternative<ThisExpr>(mm->obj->v))
            m = own_method(mm->name);
        return m && !m->ret_tree.empty() && (m->ret_tree.marks.empty() || is_fixed_tree(m->ret_tree)) && !view_tree(m->ret_tree)
            && m->ret_tree.mode == ParamMode::Plain && !m->ret_tree.handle;
    }

    // True when the object of the outer step of "e" (an index, a member, a method call) is a temporary.
    bool temp_under_step(const Expr& e)
    {
        const Expr* obj = nullptr;
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && temp_under_step(*p->inner);
        if (const auto* ix = std::get_if<IndexExpr>(&e.v))
            obj = ix->obj.get();
        else if (const auto* m = std::get_if<MemberExpr>(&e.v))
            obj = m->obj.get();
        else if (const auto* c = std::get_if<CallExpr>(&e.v); c && c->callee)
            if (const auto* cm = std::get_if<MemberExpr>(&c->callee->v))
                obj = cm->obj.get();
        Place p;
        return obj && !place_of(*obj, p);
    }

    // R1 and the place of a "ref" local. A temporary is an error.
    void track_ref(const VarDeclStmt& d)
    {
        if (is_cpp || !d.init)
            return;
        Place pl;
        if (!place_of(*d.init, pl))
        {
            const std::string n = ref_names_text(d.name, d.names);
            // "out var x = value": a temporary that lives for the scope, never stale. A part of a
            // temporary ("Make()[0]", "f().Get()") ends with the statement.
            if (d.is_out && !temp_under_step(*d.init))
                return;
            if (d.is_out)
            {
                error(d.pos, "'out " + n + "' borrows a part of a temporary value: it ends at the end of the statement. Use 'var "
                                 + n + "' to copy the value");
                return;
            }
            error(d.pos, "'ref " + n + "' binds to a temporary value: it ends at the end of the statement. Use 'var " + n
                             + "' to copy the value");
            return;
        }
        // An "in" parameter and a field in a "readonly" method are const: only a field path is sure.
        bool readonly = false;
        for (const std::string& r : pl.roots)
            readonly = readonly || in_params.count(r) || (in_readonly && (r == "this" || r.rfind("this.", 0) == 0));
        if (d.is_ref && !d.is_out && readonly && !pl.element)
            error(d.pos, "'ref var " + ref_names_text(d.name, d.names)
                    + "' needs a source that permits writes: use 'out var " + ref_names_text(d.name, d.names) + "'");
        // The ref starts after its own statement, so the call in its initializer does not hit it.
        RefInfo info{pl, d.pos, d.type.empty() ? expr_type(*d.init) : d.type, &d, !pl.element || stable_call(*d.init),
            has_element_step(*d.init)};
        const auto* whole = std::get_if<NameExpr>(&d.init->v);
        info.member = first_member(*d.init);
        info.whole = whole && whole->parts.size() == 1 && !refs.count(whole->parts[0]) && !fixed_fields.count(whole->parts[0])
            && local_types.count(whole->parts[0]);
        stale.borrows.insert(&d); // a stable borrow too: the interim rule of kill_root can end it
        auto& pending = pending_refs[&d];
        if (!d.name.empty())
            pending.emplace_back(d.name, info);
        for (const std::string& n : d.names)
            pending.emplace_back(n, info);
    }

    // The type text of a receiver for the facts: without the handle mark "$".
    static std::string fact_type(std::string t)
    {
        t = trim(t);
        return !t.empty() && t[0] == '$' ? trim(t.substr(1)) : t;
    }

    // True when the script method returns a field path of "this": its body is one "return f;".
    static bool returns_own_field(const Method& m)
    {
        if (m.body.stmts.size() != 1 || !m.body.stmts[0])
            return false;
        const auto* r = std::get_if<ReturnStmt>(&m.body.stmts[0]->v);
        const Expr* e = r && r->expr ? r->expr.get() : nullptr;
        if (const auto* me = e ? std::get_if<MemberExpr>(&e->v) : nullptr)
            return !me->safe && me->obj && std::holds_alternative<ThisExpr>(me->obj->v);
        const auto* n = e ? std::get_if<NameExpr>(&e->v) : nullptr;
        if (!n || n->parts.size() != 1)
            return false;
        for (const Param& p : m.params)
            if (p.name == n->parts[0])
                return false;
        return true;
    }

    // True when the result of the call is stable (design 06): a script "ref" method that returns a
    // field path of "this", or a native inline getter that returns a field path of "this".
    // True when the place of the expression has an element step: an index, a call that is not a stable
    // getter, or a "ref" local with such a step. A field step and a step through a handle are not.
    bool has_element_step(const Expr& e) const
    {
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return !p->inner || has_element_step(*p->inner);
        if (const auto* u = std::get_if<UnaryExpr>(&e.v))
            return !u->operand || (!is_bang(*u) && u->op != "*") || has_element_step(*u->operand);
        if (const auto* n = std::get_if<NameExpr>(&e.v))
        {
            auto it = n->parts.empty() ? refs.end() : refs.find(n->parts[0]);
            return it != refs.end() && it->second.indexed;
        }
        if (std::holds_alternative<ThisExpr>(e.v))
            return false;
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
            return m->safe || !m->obj || has_element_step(*m->obj);
        if (std::holds_alternative<CallExpr>(e.v))
            return !stable_call(e);
        return true; // an index or any other expression
    }

    bool stable_call(const Expr& e) const
    {
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && stable_call(*p->inner);
        const auto* c = std::get_if<CallExpr>(&e.v);
        if (!c || !c->callee)
            return false;
        std::string type, name;
        bool own = false;
        if (const auto* cn = std::get_if<NameExpr>(&c->callee->v))
        {
            name = cn->parts.empty() ? std::string() : cn->parts.back();
            own = cn->parts.size() == 1;
            if (cn->parts.size() == 2)
                type = name_type(cn->parts[0]);
            // the receiver "a" of "a.F()": a field path of a stable getter is stable only on a stable receiver
            if (!own && !cn->parts.empty())
            {
                auto it = refs.find(cn->parts[0]);
                if (it != refs.end() && it->second.indexed)
                    return false;
            }
        }
        else if (const auto* cm = std::get_if<MemberExpr>(&c->callee->v); cm && !cm->safe && cm->obj)
        {
            name = cm->name;
            own = std::holds_alternative<ThisExpr>(cm->obj->v);
            if (!own)
                type = expr_type(*cm->obj);
            if (!own && has_element_step(*cm->obj))
                return false;
        }
        if (own)
        {
            const Method* m = own_ref_method(name);
            return m && returns_own_field(*m);
        }
        if (type.empty())
            return false;
        if (const RefMethod rm = ref_method_of(type, name); rm.m)
            return returns_own_field(*rm.m);
        return facts && facts->stable && facts->stable(fact_type(type), name);
    }

    // The name text of a declaration for a message: "r", or "(a, b)" for a structured binding.
    static std::string ref_names_text(const std::string& name, const std::vector<std::string>& names)
    {
        if (names.empty())
            return name;
        std::string t = "(";
        for (size_t i = 0; i < names.size(); ++i)
            t += (i ? ", " : "") + names[i];
        return t + ")";
    }

    void forget_ref(const std::string& name) { refs.erase(name); }

    // The type text of a parameter without its own "ref" modifier.
    static std::string param_inner(const Param& p)
    {
        if ((p.mode == ParamMode::Ref || p.mode == ParamMode::Out) && p.type.compare(0, 4, "ref ") == 0)
            return p.type.substr(4);
        return p.type;
    }

    // A "ref" word inside a stored type is an error (a ".hot" script only).
    void ref_storage(const std::string& type, uint32_t pos)
    {
        if (!is_cpp && has_ref_word(type))
            error(pos, kRefStorageError);
    }

    void error(uint32_t pos, const std::string& msg)
    {
        if (reported.insert({pos, msg}).second)
            diag.add(pos, map, msg);
    }

    // A finding of the borrowed-storage rule (7.10.4 and 7.10.6).
    void borrowed_finding(uint32_t pos, const std::string& msg)
    {
        if (strict)
            error(pos, msg);
        else if (reported.insert({pos, msg}).second)
            diag.warn(pos, map, msg);
    }

    // The rules of a field (or a module variable) that are not for a return value or a collection.
    // Gives true when the type is handled: valid, or reported as an error.
    // - "T*" of a native class is stored as hot::CheckedPtr<T>: valid.
    // - A reference cannot change its target and has no null: error.
    // - A pointer to a builtin or an enumeration has no owner: error.
    // "T**" and "T*&" are not handled here: they keep the borrowed message.
    bool field_pointer_rule(const std::string& t, const std::string& base, uint32_t pos)
    {
        std::string stem = trim(t);
        if (!stem.empty() && stem.back() == '&')
        {
            while (!stem.empty() && (stem.back() == '&' || stem.back() == ' '))
                stem.pop_back();
            if (!stem.empty() && stem.back() == '*')
                return false;
            error(pos,
                "a field cannot be a reference: a reference cannot change its target and has no null. "
                "Use 'T*' (a checked pointer) or a value");
            return true;
        }
        if (types.is_value_pointer(t))
        {
            error(pos,
                "a field cannot hold a pointer to the value type '" + script_type_text(base)
                    + "': nothing owns it, so the pointer can dangle. "
                      "Use a value, or a pointer to the object that owns it");
            return true;
        }
        return !types.checked_ptr_storage(t).empty();
    }

    // ---- the storage rule (7.10.4 and 7.10.6)
    // "what" names the place: "a field", "a return value", "a collection element".
    void check_storage(const std::string& type, uint32_t pos, const std::string& what)
    {
        const std::string& t = type;
        std::string base;
        // A pointer to a data member ("int P::*") is not a borrowed pointer. It has an own message.
        if (is_cpp && what == "a field" && t.find("::*") != std::string::npos && t.find('(') == std::string::npos)
        {
            error(pos,
                "a field cannot be a pointer to a data member ('" + trim(t)
                    + "'): it is not supported in a .cpp script. Use a pointer to a member function, or an index");
            return;
        }
        if (is_borrowed_form(t, base))
        {
            if (base == "char")
                return; // "const char*": the text of a string literal
            if (script_pointer(t, pos))
                return;
            // A script object has a fixed address for its life: a reload moves only the state block.
            // So a return of "P&", "const P&" or "P*" of a script class is not a borrowed value.
            if (is_cpp && what == "a return value" && types.is_script_class(base) && is_single_ref_or_pointer(t))
                return;
            const TypeRule rule = types.lookup(base);
            // An intrusive stub: "T*" is the handle. A "T&" or a "T**" is still borrowed.
            if (rule.kind == Kind::Handle && !rule.intrusive_add.empty() && !types.is_script_class(base)
                && is_single_pointer(t))
                return;
            if (what == "a field" && field_pointer_rule(t, base, pos))
                return;
            const std::string name = script_type_text(base);
            if (is_cpp && what != "a field")
            { // the text for C++: a .cpp script has no stub with 'handle'
                borrowed_finding(pos,
                    what + " cannot hold a borrowed pointer or reference to '" + name
                        + "': the object can be gone when the caller uses it. Use a value or a smart pointer such as "
                          "'std::shared_ptr<" + name + ">'");
                return;
            }
            borrowed_finding(pos,
                what + " cannot hold a borrowed pointer or reference to '" + name
                    + "'. Declare a stub with 'handle' or 'intrusive' for '" + name + "', or use a value");
            return;
        }
        for (const std::string& arg : template_args(t))
            check_storage(arg, pos, "a collection element");
    }

    // A struct is a value: a copy of the struct copies each field. A struct field type must be
    // copyable. "std::unique_ptr" is the move-only type that a script can name. A class field can
    // be move-only: a reload moves it into the new state block (design 4.7).
    void check_copyable(const std::string& type, uint32_t pos)
    {
        std::string t = trim(type);
        if (t.compare(0, 5, "const") == 0 && t.size() > 5 && t[5] == ' ')
            t = trim(t.substr(6));
        for (const char* q : {"std.unique_ptr", "std::unique_ptr", "std::unique_ptr"})
        {
            const size_t n = std::string(q).size();
            if (t.compare(0, n, q) == 0 && (t.size() == n || t[n] == '<' || t[n] == ' '))
            {
                error(pos, "a struct field of move-only type '" + t + "' is not supported: a copy of a struct "
                               "copies each field. Use a class");
                return;
            }
        }
        for (const std::string& arg : template_args(t))
            check_copyable(arg, pos);
    }

    // True when the type is "T*" or "const T*" with one star and no reference.
    static bool is_single_pointer(const std::string& type)
    {
        const std::string t = trim(type);
        if (t.empty() || t.back() != '*')
            return false;
        const std::string rest = trim(t.substr(0, t.size() - 1));
        return rest.empty() || (rest.back() != '*' && rest.back() != '&');
    }


    // True when the type is "T&", "const T&", "T*" or "const T*": one trailing sign and no other sign.
    static bool is_single_ref_or_pointer(const std::string& type)
    {
        const std::string t = trim(type);
        if (t.empty() || (t.back() != '*' && t.back() != '&'))
            return false;
        const std::string rest = trim(t.substr(0, t.size() - 1));
        return !rest.empty() && rest.back() != '*' && rest.back() != '&';
    }

    // A single "T*" of a script class is always an error: the class is already a handle.
    // Gives true when the type is such a pointer. A ".cpp" script has no handles: there the
    // pointer is the valid form, and it is not a borrowed pointer.
    bool script_pointer(const std::string& type, uint32_t pos)
    {
        std::string base;
        if (!is_borrowed_form(type, base) || !is_single_pointer(type) || !types.is_script_class(base))
            return false;
        if (is_cpp)
            return true;
        error(pos, "a pointer to the script class '" + base + "' is not allowed: use '" + base + "' (a handle)");
        return true;
    }

    // True when a local of this declared type holds a borrowed pointer or a reference.
    static bool is_borrowed_type(const std::string& type)
    {
        std::string base;
        return is_borrowed_form(type, base) && base != "char";
    }

    // True for the declared type "char*" with no "const". A native "char**" parameter writes a pointer
    // into the text that the call reads, so the local borrows from that text. A "const char*" is a
    // plain text and is not borrowed.
    static bool is_out_char_pointer(const std::string& type)
    {
        std::string base;
        const std::string t = trim(type);
        return !starts_with(t, "const ") && is_single_pointer(t) && is_borrowed_form(t, base) && base == "char";
    }

    // True when libclang gives a "T*" of a type that is not a handle for a "var" local (S20b).
    // A handle type is a full owner, for example an intrusive "Actor*".
    bool is_borrowed_native(const std::string& type) const
    {
        std::string base;
        if (!is_borrowed_form(type, base) || base == "char")
            return false;
        return types.lookup(base).kind != Kind::Handle;
    }

    // ---- one body
    void body(const Method& m)
    {
        in_async = m.is_async && !is_cpp;
        in_async_void = in_async && (m.ret.empty() || m.ret == "void");
        method_ret = trim(m.ret);
        method_ret_ref = !is_cpp && is_ref_ret(m);
        in_readonly = m.is_readonly;
        body(m.params, m.body);
        in_readonly = false;
        method_ret.clear();
        method_ret_ref = false;
        // An import has no bodies here: its own unit checks them.
        if (!is_cpp && !m.is_abstract && cd.foreign_unit.empty() && m.foreign_unit.empty())
            check_out_params(m.params, m.body, m.body.end_pos ? m.body.end_pos : m.pos,
                [&](uint32_t pos, const std::string& msg) { error(pos, msg); });
        in_async = in_async_void = false;
    }

    // The rules of an "async" method (a ".hot" script only). The script writes the value type:
    // the method returns "hot::Task<T>" in the C++ code.
    void check_async(const Method& m)
    {
        if (!m.is_async || is_cpp)
            return;
        if (cd.is_value)
            error(m.pos, "'async' is only valid on a class method");
        if (std_below_20)
            error(m.pos, "'async' needs C++20: set CMAKE_CXX_STANDARD 20 before hot_add_scripts (hotc: --std=c++20)");
        const std::string ret = trim(m.ret);
        if (ret.rfind("hot::Task<", 0) == 0 || ret.rfind("Task<", 0) == 0)
            error(m.pos, "'async' method '" + m.name + "' returns a task: write the value type, 'async' makes the task");
        for (const Param& p : m.params)
        {
            std::string base;
            if (view_tree(p.type_tree))
                error(m.pos, "'async' method '" + m.name + "' cannot take the view parameter '" + p.name
                                 + "': the caller's elements can end before the task continues. Use 'T[]' or 'std.string'");
            else if (is_borrowed_form(p.type, base))
                error(m.pos, "'async' method '" + m.name + "' cannot take parameter '" + p.name
                                 + "' by reference: the caller's object can end before the task continues");
        }
    }

    void body(const std::vector<Param>& params, const BlockStmt& block)
    {
        locals.clear();
        borrowed.clear();
        out_locals.clear();
        out_stack.clear();
        local_types.clear();
        owning_locals.clear();
        owning_stack.clear();
        view_src.clear();
        view_stack.clear();
        fixed_locals.clear();
        refs.clear();
        refs_stack.clear();
        fact_keys.clear();
        ref_params.clear();
        copy_params.clear();
        in_params.clear();
        for (const Param& p : params)
        {
            if (p.mode == ParamMode::Ref || p.mode == ParamMode::Out)
                ref_params.insert(p.name);
            else
                copy_params.insert(p.name);
            if (p.mode == ParamMode::In)
                in_params.insert(p.name);
            record_local(p.name, p.type, p.weak);
            if (is_fixed_tree(p.type_tree))
                fixed_locals.insert(p.name);
            if (!p.weak && !p.value && is_owning_container(p.type))
                owning_locals.insert(p.name); // a parameter by value owns its copy
            if (is_borrowed_type(p.type))
                add_borrowed(p.name);
        }
        walk_block(block);
        stale.line_of = [this](uint32_t p) { return map.line(p); };
        for (const auto& [pos, msg] : find_stale_uses(block, stale))
            error(pos, msg);
    }

    // The hooks of the walk: a local, an owning name and a "ref" end with their block or statement.
    template <class W>
    void install_walk_hooks(W& w)
    {
        w.lambda_end = [&] { lambda_end(); };
        // A local ends at the end of its block: the owning names of the block do not leak out.
        w.block_begin = [&]
        {
            owning_stack.push_back(owning_locals);
            view_stack.push_back(view_src);
            refs_stack.push_back(refs);
            out_stack.push_back(out_locals);
        };
        w.block_end = [&]
        {
            owning_locals = std::move(owning_stack.back());
            owning_stack.pop_back();
            view_src = std::move(view_stack.back());
            view_stack.pop_back();
            refs = std::move(refs_stack.back());
            refs_stack.pop_back();
            out_locals = std::move(out_stack.back());
            out_stack.pop_back();
        };
        // The variable of "foreach (ref x in c)" ends with the loop.
        w.stmt_end = [&](const Stmt& st)
        {
            if (const auto* vd = std::get_if<VarDeclStmt>(&st.v))
                if (auto it = pending_refs.find(vd); it != pending_refs.end())
                {
                    for (auto& [n, info] : it->second)
                        refs[n] = std::move(info);
                    pending_refs.erase(it);
                }
            if (const auto* fo = std::get_if<ForOfStmt>(&st.v))
            {
                refs.erase(fo->name);
                out_locals.erase(fo->name);
                for (const std::string& n : fo->names)
                {
                    refs.erase(n);
                    out_locals.erase(n);
                }
                if (auto it = hidden_refs.find(&st); it != hidden_refs.end())
                {
                    for (auto& [n, info] : it->second)
                        refs[n] = std::move(info);
                    hidden_refs.erase(it);
                }
            }
        };
    }

    void walk_block(const BlockStmt& b)
    {
        auto fe = [&](const Expr& e) { on_expr(e); };
        auto fs = [&](const Stmt& s) { on_stmt(s); };
        auto w = make_walker(fe, fs);
        install_walk_hooks(w);
        w.block(b);
    }

    // Marks a local of a borrowed type.
    void add_borrowed(const std::string& name) { borrowed.insert(name); }

    void record_local(const std::string& name, const std::string& type, bool weak = false)
    {
        locals.insert(name);
        out_locals.erase(name); // a new local hides an "out" local of the same name
        local_types[name] = type;
        this_locals.erase(name);
        if (weak)
            weak_locals.insert(name);
        else
            weak_locals.erase(name);
    }

    // True for the type "T[]" (a view): the text of the script or the C++ text.
    static bool is_view_type(const std::string& type)
    {
        const std::string t = trim(type);
        return (t.size() >= 2 && t.compare(t.size() - 2, 2, "[]") == 0) || t.rfind("std::span<", 0) == 0 ||
            t.rfind("hot::span<", 0) == 0 || t == "std::string_view";
    }

    // True for the type of a local that owns its elements: "std.vector<T>" and "T[N]".
    static bool is_owning_container(const std::string& type)
    {
        std::string t = trim(type);
        if (t.rfind("const ", 0) == 0)
            t = trim(t.substr(6));
        if (t == "std::string")
            return true;
        // A pointer "std::vector<T>*" and a reference "std::vector<T>&" do not own the elements.
        if (t.empty() || t.back() != '>')
            return false;
        return t.rfind("std::vector<", 0) == 0 || t.rfind("std::array<", 0) == 0;
    }

    // The method of this class with a name, or null.
    const Method* own_method(const std::string& name) const
    {
        for (const Method& m : cd.methods)
            if (m.written_name() == name)
                return &m;
        return nullptr;
    }

    // True when the value of the expression owns its elements: a new vector or array, a call of a
    // method of this class that returns one, or a copy of a local that owns its elements. The type of a
    // "var" local comes from its initializer.
    bool owning_init(const Expr& e) const
    {
        if (auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner && owning_init(*p->inner);
        if (auto* u = std::get_if<UnaryExpr>(&e.v); u && is_bang(*u))
            return owning_init(*u->operand);
        if (auto* n = std::get_if<NameExpr>(&e.v))
            return n->parts.size() == 1 && n->template_args.empty() && owning_locals.count(n->parts[0]) != 0;
        if (auto* c = std::get_if<CallExpr>(&e.v); c && c->callee)
        {
            const Method* m = nullptr;
            if (auto* n = std::get_if<NameExpr>(&c->callee->v))
            {
                if (n->parts.size() == 2 && (n->parts[1] == "vector" || n->parts[1] == "array")
                    && n->parts[0] == "std")
                    return true;
                if (n->parts.size() == 1 && n->template_args.empty() && !locals.count(n->parts[0]))
                    m = own_method(n->parts[0]);
            }
            else if (auto* mm = std::get_if<MemberExpr>(&c->callee->v); mm && mm->obj && !mm->safe
                     && std::holds_alternative<ThisExpr>(mm->obj->v))
                m = own_method(mm->name);
            return m && is_owning_container(m->ret);
        }
        return false;
    }

    // R4: "return e;" in a method with a "ref T" return. Every root of the place must outlive the call.
    void check_ref_return(const ReturnStmt& r) { check_return_place(*r.expr, r.pos); }

    // The place of a "ref" return. Every root of the place must outlive the call.
    void check_return_place(const Expr& e, uint32_t pos)
    {
        const std::string what = "a 'ref'";
        Place pl;
        if (!place_of(e, pl))
        {
            error(pos, "'return' of a temporary from a 'ref' method: the value ends at the return. Return 'T' by "
                       "value");
            return;
        }
        for (const std::string& root : pl.roots)
        {
            if (root == "this" || root.rfind("this.", 0) == 0 || ref_params.count(root))
                continue;
            if (copy_params.count(root))
                error(pos, "'return' of " + what + " to the parameter '" + root
                               + "': the parameter is a copy and ends at the return. Return a value, or take the "
                                 "parameter by 'ref'");
            else if (locals.count(root))
                error(pos, "'return' of " + what + " to the local '" + root + "': it ends at the return. Return a value, or "
                               "a ref to a field or a 'ref' parameter");
        }
    }

    // The rules of the declaration of a method with a "ref T" return (a ".hot" script only).
    void check_ref_return_decl(const Method& m)
    {
        if (is_cpp || !is_ref_ret(m))
            return;
        if (m.is_async)
            error(m.pos, "an 'async' method cannot return 'ref': the task outlives the call");
        std::string base = trim(is_ref_return_text(m.ret) ? strip_ref_return_word(m.ret) : m.ret);
        while (!base.empty() && (base.back() == '&' || base.back() == ' '))
            base.pop_back();
        if ((types.is_script_class(base) && !types.is_script_value(base)) || types.is_handle(base))
        {
            const std::string t = !base.empty() && base[0] == '$' ? base.substr(1) : base;
            error(m.pos, (m.ret_out ? "'out " : "'ref ") + t + "' return is not allowed for a class type: return the handle '" + t + "'");
        }
    }

    void on_stmt(const Stmt& s)
    {
        // A method group is valid as a return value, an initializer and the right side of "=" (HOT-139).
        if (auto* r = std::get_if<ReturnStmt>(&s.v); r && r->expr)
            arg_names.insert(r->expr.get());
        if (auto* vd = std::get_if<VarDeclStmt>(&s.v); vd && vd->init)
            arg_names.insert(vd->init.get());
        if (auto* r = std::get_if<ReturnStmt>(&s.v))
        {
            if (in_async_void && scopes.empty() && r->expr)
                error(r->pos, "an 'async void' method cannot return a value");
            if (method_ret_ref && scopes.empty() && r->expr)
                check_ref_return(*r);
            // "return v;" in a method of the type "T[]": the view points into the local "v". The same holds
            // for a view local over such a local ("T[] s = v; return s;").
            if (scopes.empty() && r->expr && !is_cpp && is_view_type(method_ret))
            {
                std::string target; // the owner of the elements, as text for the message
                if (auto* n = std::get_if<NameExpr>(&r->expr->v))
                {
                    if (n->parts.size() == 1 && owning_locals.count(n->parts[0]))
                        target = "the local '" + n->parts[0] + "'";
                    else if (auto v = view_src.find(n->parts[0]);
                             n->parts.size() == 1 && v != view_src.end() && owning_locals.count(v->second))
                        target = "the local '" + v->second + "'";
                }
                else if (owning_init(*r->expr)) // "return std.vector<int>();"
                    target = "a temporary value";
                if (!target.empty())
                {
                    const bool text = trim(method_ret).back() != ']';
                    error(r->pos,
                        std::string("the view '") + (text ? "std.string_view" : "Span<T>") + "' points into " + target
                            + ", which ends at the return: return a " + (text ? "std.string" : "std.vector<T>")
                            + " instead");
                }
            }
        }
        if (auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            // The name can hide an outer local of another kind, so a name that does not own erases it.
            const bool owns = d->names.empty() && !d->is_ref
                && (d->type.empty() ? d->init && owning_init(*d->init) : is_owning_container(d->type));
            for (const std::string& n : d->names)
                owning_locals.erase(n);
            // design 05: "T[N]" and "T[]" do not convert to each other implicitly.
            if (const auto* nw = d->init ? std::get_if<NewExpr>(&d->init->v) : nullptr;
                nw && nw->array && !d->type_tree.marks.empty() && d->type_tree.marks.back().fixed())
                error(d->pos, "'new T[n]' makes a 'T[]', and a 'T[N]' does not convert from it: write 'new()'");
            track_view(*d);
            if (d->names.empty())
            {
                if (owns)
                    owning_locals.insert(d->name);
                else
                    owning_locals.erase(d->name);
            }
        }
        else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
        {
            owning_locals.erase(fo->name);
            for (const std::string& n : fo->names)
                owning_locals.erase(n);
        }
        if (auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            fact_keys.erase(d->name);
            if (const std::string k = container_fact_key(d->type_tree); !k.empty() && d->names.empty())
                fact_keys[d->name] = k;
            if (!d->names.empty())
            { // a structured binding: plain locals, "ref" borrows
                for (const std::string& n : d->names)
                {
                    record_local(n, std::string());
                    forget_ref(n);
                    if (d->is_ref)
                        borrowed.insert(n);
                    if (d->is_out)
                        out_locals.insert(n);
                }
                if (d->is_ref)
                    track_ref(*d);
                return;
            }
            record_local(d->name, d->type, d->weak);
            if (!cd.is_value && d->init && std::holds_alternative<ThisExpr>(d->init->v)) // a struct: a copy
                this_locals.insert(d->name);
            if (const auto* n = d->is_ref && d->init ? std::get_if<NameExpr>(&d->init->v) : nullptr;
                n && n->parts.size() == 1)
                this_locals.erase(n->parts[0]); // a write through the "ref" gives it a new value
            forget_ref(d->name);
            if (is_fixed_tree(d->type_tree))
                fixed_locals.insert(d->name);
            else
                fixed_locals.erase(d->name);
            track_view_borrow(*d);
            if (!d->type.empty())
            {
                script_pointer(d->type, d->pos);
                ref_storage(d->type, d->pos);
            }
            if (d->is_out)
                out_locals.insert(d->name);
            if (d->is_ref)
            {
                borrowed.insert(d->name); // "ref r = x": a local reference
                track_ref(*d);
            }
            else if (!d->type.empty() && is_borrowed_type(d->type))
            {
                add_borrowed(d->name);
            }
            else if (d->type.empty() && is_borrowed_native(d->native_type))
            {
                add_borrowed(d->name); // "var w = a.GetWeapon()" with a native "Weapon*" (S20b)
            }
            else if (is_out_char_pointer(d->type))
            {
                add_borrowed(d->name); // "char* end = null": the out-pointer of a native "char**" (S20b)
            }
        }
        else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
        {
            record_local(fo->name, fo->type);
            std::vector<std::string> loop_names{fo->name};
            loop_names.insert(loop_names.end(), fo->names.begin(), fo->names.end());
            for (const std::string& n : loop_names)
            {
                auto it = refs.find(n);
                if (it != refs.end())
                    hidden_refs[&s].emplace_back(n, it->second);
                forget_ref(n);
            }
            Place range;
            const bool placed = fo->is_ref && !is_cpp && fo->range && place_of(*fo->range, range);
            if (placed || (fo->is_ref && !is_cpp && fo->range && !std::holds_alternative<CallExpr>(fo->range->v)))
            { // The "await" rule sees the variable. The run-time guard checks the shape (foreach.h).
                range.element = true; // an element of the range is never stable
                RefInfo info{range, fo->pos, std::string(), fo, !placed, true};
                info.member = fo->range ? first_member(*fo->range) : std::string();
                if (placed)
                    stale.borrows.insert(fo);
                if (!fo->name.empty())
                    refs[fo->name] = info;
                for (const std::string& n : fo->names)
                    refs[n] = info;
            }
            if (!fo->type.empty())
            {
                script_pointer(fo->type, fo->pos);
                ref_storage(fo->type, fo->pos);
            }
            if (fo->is_ref)
                borrowed.insert(fo->name);
            if (fo->is_out)
                out_locals.insert(fo->name);
            for (const std::string& n : fo->names)
            {
                record_local(n, std::string());
                if (fo->is_ref)
                    borrowed.insert(n);
                if (fo->is_out)
                    out_locals.insert(n);
            }
        }
        else if (auto* tr = std::get_if<TryStmt>(&s.v))
        {
            for (const CatchClause& c : tr->catches)
                record_local(c.name, c.type);
        }
    }

    // The root of a container in an expression: "this.xs" or the field "xs" gives "this.xs", and a local
    // "v" gives "v". Else the result is empty. The roots of the places use the same names.
    std::string root_name(const Expr& e) const
    {
        if (const auto* n = std::get_if<NameExpr>(&e.v))
            return n->parts.size() == 1 && n->template_args.empty() ? name_root(n->parts[0]) : std::string();
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
            if (!m->safe && m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
                return "this." + m->name;
        return std::string();
    }

    // The name of a root in a message: the field "this.xs" is written "xs".
    static std::string root_text(const std::string& r) { return r.rfind("this.", 0) == 0 ? r.substr(5) : r; }

    // A kill of the stale rule (borrow_flow.h): the operation "node" can change the shape of the root "r"
    // while a borrow points to an element of it. "what" names the operation in the message.
    // A change through a "ref" local goes to its place, and does not end the "ref" itself ("except").
    // "replace": the operation replaces a handle or pointer root. Until the pin of a counted pointer
    // exists (phase 5 step 8), it ends the stable borrows below the root too: the old object can end.
    void kill_root(const Expr& node, uint32_t pos, const std::string& r, const std::string& what,
        const void* except = nullptr, bool replace = false)
    {
        if (auto it = refs.find(r); it != refs.end())
        {
            const std::set<std::string> roots = it->second.place.roots;
            const void* self = it->second.key;
            for (const std::string& x : roots)
                if (x != r)
                    kill_root(node, pos, x, what, self);
            return;
        }
        const std::string t = root_text(r);
        for (const auto& [n, info] : refs)
        {
            if ((info.stable && !(replace && info.place.element)) || !info.key || info.key == except)
                continue;
            // The result of a call of a "ref" method can be inside any field of the object that can change.
            bool hit = info.place.shape_root(r);
            if (!hit && info.place.any_field && r.rfind("this.", 0) == 0)
            {
                auto f = field_types.find(t);
                hit = f != field_types.end() && can_reshape(f->second);
            }
            if (hit)
                add_kill(node, info.key, what + " at line " + std::to_string(map.line(pos)));
        }
    }

    // HOT-159: "x = new C(...)" on a value object destroys the old object in place. Any ref into an
    // object can point into it (also through a base or a derived class), so each such ref is stale.
    // shortcut: the checker does not know the class of each object on the path of a ref, so it ends
    // each ref that is not a whole local; use the classes when the checker knows the path types.
    void kill_value_rebuild(const Expr& node, const BinaryExpr& b)
    {
        const auto* nw = b.op == "=" && b.lhs && b.rhs ? std::get_if<NewExpr>(&b.rhs->v) : nullptr;
        if (!nw || nw->array)
            return;
        // A field without the "Value<C>" mark is a handle: the assignment rule below covers it.
        // shortcut: a local handle of such a class also ends the refs; track value locals if it gives false errors
        std::string field, lhs_type;
        if (const auto* n = std::get_if<NameExpr>(&b.lhs->v); n && n->parts.size() == 1 && !locals.count(n->parts[0]))
            field = n->parts[0];
        else if (const auto* m = std::get_if<MemberExpr>(&b.lhs->v); m && m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
            field = m->name;
        else if (n && n->parts.size() == 1)
            lhs_type = local_types[n->parts[0]];
        if (!field.empty())
            for (const Field& f : cd.fields)
                if (f.name == field)
                {
                    if (!f.value)
                        return;
                    lhs_type = f.type;
                }
        // A bare native class is the handle: only a declared "Value<C>" of it is rebuilt in place.
        if (const auto* m = std::get_if<MemberExpr>(&b.lhs->v); m && lhs_type.empty())
            lhs_type = member_type(*m);
        // shortcut: a native value object behind an index or a "ref var" is not seen, add the element types when
        // the checker knows them
        if (types.value_object_shell(nw->type).empty() && !types.is_native_value_object(lhs_type))
            return;
        for (const auto& [n, info] : refs)
            if (info.key && !info.whole)
                add_kill(node, info.key, "'" + chain_text(*b.lhs) + " = new " + (starts_with(nw->type, "$") ? nw->type.substr(1) : nw->type) + "(...)' at line "
                        + std::to_string(map.line(b.pos)));
    }

    void add_kill(const Expr& node, const void* key, std::string cause)
    {
        auto& list = stale.kills[&node];
        for (const auto& k : list)
            if (k.first == key)
                return;
        list.emplace_back(key, std::move(cause));
    }

    // ---- What a call of a method of the object can change (the stale rule and the "readonly" check).

    // A method of a class, and the way to it. "accessor": a property use runs it, also through its calls.
    struct Target
    {
        const Method* m;
        const ClassDef* owner;
        bool accessor = false;
    };

    // The members that the body of a method of a class can name: its own, then those of its script
    // parents that it does not replace.
    struct Visible
    {
        std::map<std::string, std::vector<Target>> methods; // the written name; also the statics
        std::set<std::string> names; // the keys of "methods"
        std::map<std::string, const Field*> fields;
        std::set<std::string> props;
    };
    mutable std::map<const ClassDef*, Visible> visible_memo = {};

    const ClassDef* script_parent_of(const ClassDef& k) const
    {
        if (classes && !k.base.empty())
            for (const ClassDef& p : *classes)
                if (p.name == k.base && &p != &k)
                    return &p;
        return nullptr;
    }

    // The class and its script parents, the class first.
    std::vector<const ClassDef*> lineage(const ClassDef& k) const
    {
        std::vector<const ClassDef*> out;
        for (const ClassDef* d = &k; d && out.size() < 64; d = script_parent_of(*d))
            out.push_back(d);
        return out;
    }

    mutable std::map<const ClassDef*, std::vector<const ClassDef*>> derived_memo = {};

    // The classes of this unit that derive from "k", without "k". One pass finds a class after its parent.
    const std::vector<const ClassDef*>& derived(const ClassDef& k) const
    {
        const auto [it, added] = derived_memo.try_emplace(&k);
        if (!added || !classes)
            return it->second;
        std::set<std::string> names = {k.name};
        for (size_t before = 0; before != names.size();)
        {
            before = names.size();
            for (const ClassDef& d : *classes)
                if (!d.base.empty() && names.count(d.base) && names.insert(d.name).second && d.foreign_unit.empty())
                    it->second.push_back(&d);
        }
        return it->second;
    }

    const Visible& visible(const ClassDef& k) const
    {
        if (auto it = visible_memo.find(&k); it != visible_memo.end())
            return it->second;
        Visible v;
        std::set<std::string> seen;
        for (const ClassDef* d : lineage(k))
        {
            for (const std::vector<Method>* list : {&d->methods, &d->statics})
                for (const Method& m : *list)
                    if (m.op.empty() && seen.insert(m.name).second)
                    {
                        v.methods[m.written_name()].push_back({&m, d});
                        v.names.insert(m.written_name());
                    }
            for (const Field& f : d->fields)
                if (d == &k || f.access != Access::Private)
                    v.fields.emplace(f.name, &f);
            for (const Property& p : d->props)
                v.props.insert(p.name);
        }
        return visible_memo[&k] = std::move(v);
    }

    static const Method* method_with_key(const ClassDef& k, const std::string& key)
    {
        for (const Method& m : k.methods)
            if (m.name == key)
                return &m;
        return nullptr;
    }

    // True when a call with "argc" arguments can select the method.
    static bool takes(const Method& m, size_t argc)
    {
        return argc <= m.params.size() && (argc == m.params.size() || m.params[argc].def);
    }

    // The bodies that a call in a body of the class "from" reaches: each overload of the name that can take
    // "argc" arguments. "dyn" is the class of the object. The form: ' ' is "M()", '^' is "base.M()", '=' is a property
    // use.
    std::vector<Target> reach(
        const ClassDef& dyn, const ClassDef& from, const std::string& name, char form, size_t argc) const
    {
        const ClassDef* start = form == '^' ? script_parent_of(from) : &from;
        if (!start)
            return {};
        const auto& methods = visible(*start).methods;
        const auto it = methods.find(name);
        if (it == methods.end())
            return {};
        std::vector<Target> out;
        std::copy_if(it->second.begin(), it->second.end(), std::back_inserter(out),
            [&](const Target& t) { return it->second.size() == 1 || takes(*t.m, argc); });
        for (Target& t : out)
        {
            t.accessor = form == '=';
            if (form != '^')
                t = last_override(dyn, t);
        }
        return out;
    }

    // The override of the method that an object of the class "dyn" has. A "new" method ends the search.
    Target last_override(const ClassDef& dyn, Target t) const
    {
        const std::vector<const ClassDef*> line = lineage(dyn);
        const auto owner = std::find(line.begin(), line.end(), t.owner);
        if (owner == line.end())
            return t;
        for (auto d = owner; d != line.begin();)
            if (const Method* o = method_with_key(**--d, t.m->name))
            {
                if (!o->is_override)
                    break;
                t.m = o, t.owner = *d;
            }
        return t;
    }

    // The overrides in this unit that a body of an imported parent of "dyn" can run on the object.
    std::vector<Target> overrides_for_import(const ClassDef& dyn) const
    {
        std::vector<Target> out;
        const std::vector<const ClassDef*> line = lineage(dyn);
        for (auto d = line.begin(); d != line.end() && (*d)->foreign_unit.empty(); ++d)
            for (const Method& m : (*d)->methods)
            {
                // The class above that starts the virtual method: the import cannot name one of this unit.
                const auto first = std::find_if(d + 1, line.end(), [&](const ClassDef* p)
                {
                    const Method* o = method_with_key(*p, m.name);
                    return !p->foreign_unit.empty() || (o && !o->is_override);
                });
                if (m.is_override && (first == line.end() || !(*first)->foreign_unit.empty()))
                    out.push_back(last_override(dyn, {&m, *d}));
            }
        return out;
    }

    // Calls "visit" for each body that runs when the bodies of "todo" run on an object of the class "dyn".
    // The search does not go through a body when "visit" gives false.
    template <class Visit> void each_body(const ClassDef& dyn, std::vector<Target> todo, Visit&& visit) const
    {
        std::set<std::pair<const Method*, bool>> seen;
        while (!todo.empty())
        {
            const Target t = todo.back();
            todo.pop_back();
            if (!seen.insert({t.m, t.accessor}).second || !visit(t))
                continue;
            const auto add = [&](const std::vector<Target>& next)
            {
                for (Target n : next)
                {
                    n.accessor = n.accessor || t.accessor;
                    todo.push_back(n);
                }
            };
            for (const auto& [name, form, argc] : t.m->facts->calls)
                add(reach(dyn, *t.owner, name, form, argc));
            if (t.m->facts->unseen)
                add(overrides_for_import(dyn));
        }
    }

    // What a call can change on an object of the class "cd", through its calls too.
    struct CallEffects
    {
        bool writes = false; // the object can change
        NameWrites fields, vars;
    };
    std::map<std::tuple<const ClassDef*, std::string, char, size_t>, CallEffects> effects_memo = {};

    // The effects of the overrides in the classes of this unit that derive from "k": the object can be one of
    // them. Only a sure change of the shape counts, because the object can also be a "k".
    // shortcut: a call with more than one possible overload is not seen; compare the types when a script needs it.
    CallEffects override_effects(
        const ClassDef& k, const ClassDef& from, const std::string& name, char form, size_t argc) const
    {
        CallEffects out;
        if (derived(k).empty())
            return out;
        const std::vector<Target> first = reach(k, from, name, form, argc);
        if (first.size() != 1 || gives_ref(first))
            return out;
        const auto has = [](const std::vector<const ClassDef*>& line, const ClassDef* c)
        { return std::any_of(line.begin(), line.end(), [&](const ClassDef* d) { return d->name == c->name; }); };
        const std::vector<const ClassDef*> line = lineage(k);
        const auto field = [this](const ClassDef& c, const std::string& n)
        {
            const auto it = visible(c).fields.find(n);
            return it == visible(c).fields.end() ? nullptr : it->second;
        };
        for (const ClassDef* dp : derived(k))
        {
            const ClassDef& d = *dp;
            each_body(d, reach(d, from, name, form, argc), [&](const Target& t)
            {
                if (!t.owner->foreign_unit.empty() || has(line, t.owner))
                    return true;
                for (const std::string& n : t.m->facts->readonly.reshaped)
                    if (field(*t.owner, n) == field(k, n)) // not a new field with the same name
                        out.fields.names.insert(n);
                out.vars.names.insert(t.m->facts->vars.reshaped.begin(), t.m->facts->vars.reshaped.end());
                return true;
            });
        }
        out.writes = !out.fields.names.empty();
        return out;
    }

    // The class of this unit that a handle type names, or null.
    const ClassDef* unit_class(const std::string& type) const
    {
        std::string t = fact_type(type);
        if (!t.empty() && t.back() == '?')
            t.pop_back();
        if (classes)
            for (const ClassDef& k : *classes)
                if (k.name == t && k.foreign_unit.empty())
                    return &k;
        return nullptr;
    }

    // The module variables that the destructor of an object of the class "k" can write. The object can be of a
    // class of this unit that derives from "k".
    NameWrites dtor_writes(const ClassDef& k) const
    {
        NameWrites out;
        const auto run = [&](const ClassDef& dyn)
        {
            std::vector<Target> todo;
            for (const ClassDef* c : lineage(dyn))
                for (const Method& m : c->dtors)
                    if (m.facts)
                        todo.push_back({&m, c});
            each_body(dyn, todo, [&](const Target& t)
            {
                if (t.owner->foreign_unit.empty())
                    out.names.insert(t.m->facts->vars.reshaped.begin(), t.m->facts->vars.reshaped.end());
                return true;
            });
        };
        run(k);
        for (const ClassDef* d : derived(k))
            run(*d);
        return out;
    }

    // "from": the class where the lookup starts.
    const CallEffects& effects(const ClassDef& from, const std::string& name, char form, size_t argc)
    {
        const std::tuple<const ClassDef*, std::string, char, size_t> key{&from, name, form, argc};
        if (auto it = effects_memo.find(key); it != effects_memo.end())
            return it->second;
        CallEffects out;
        bool accessor_writes = false; // the const inference does not see the use of a property
        const std::vector<Target> first = reach(cd, from, name, form, argc);
        each_body(cd, first, [&](const Target& t)
        {
            const BodyFacts& f = *t.m->facts;
            out.writes = out.writes || f.writes || f.unseen;
            accessor_writes = accessor_writes || (t.accessor && (f.fields.all || !f.fields.names.empty()));
            merge(out.fields, f.fields);
            merge(out.vars, f.vars);
            return true;
        });
        out.writes = (out.writes && !gives_ref(first)) || accessor_writes;
        const CallEffects later = override_effects(cd, from, name, form, argc);
        if (later.writes)
        {
            if (!out.writes)
                out.fields = NameWrites();
            out.writes = true;
            merge(out.fields, later.fields);
        }
        merge(out.vars, later.vars);
        return effects_memo[key] = std::move(out);
    }

    // A method with a "ref" return counts as a writer in the const inference, but a call of it keeps a ref.
    static bool gives_ref(const std::vector<Target>& ts)
    {
        return std::any_of(ts.begin(), ts.end(), [](const Target& t) { return is_ref_ret(*t.m); });
    }

    // True when a call of the method on another object of the class "k" can change that object.
    // shortcut: a method of an import and an accessor that the method uses are not seen; add them when
    // the borrow of another object keeps the field that it points into.
    bool class_method_writes(const ClassDef& k, const std::string& name, size_t argc) const
    {
        return body_writes(k, reach(k, k, name, ' ', argc));
    }

    bool body_writes(const ClassDef& k, const std::vector<Target>& first) const
    {
        bool writes = false;
        each_body(k, first, [&](const Target& t)
        {
            writes = writes || (!t.accessor && t.m->facts->writes);
            return !t.accessor && !writes;
        });
        return writes && !gives_ref(first);
    }

    static void merge(NameWrites& to, const NameWrites& from)
    {
        to.all = to.all || from.all;
        to.names.insert(from.names.begin(), from.names.end());
        to.reshaped.insert(from.reshaped.begin(), from.reshaped.end());
    }

    ConstContext const_context(const ClassDef& k) const
    {
        ConstContext cc;
        cc.script_fn = [this, &k](const std::string& n) -> const Method*
        {
            const auto it = visible(k).methods.find(n);
            return it != visible(k).methods.end() && it->second.size() == 1 && !it->second[0].m->is_static
                ? it->second[0].m
                : nullptr;
        };
        cc.is_handle = [this](const std::string& t)
        {
            const size_t b = t.find_first_not_of(" \t");
            const size_t e = t.find_last_not_of(" \t");
            return b != std::string::npos && (t[b] == '$' || t[e] == '*' || types.is_handle(t));
        };
        return cc;
    }

    // The rules of the "readonly" check for the bodies of the class "k".
    ConstContext readonly_context(const ClassDef& k) const
    {
        ConstContext cc = const_context(k);
        cc.own = &k;
        cc.script_fn = [this, &k](const std::string& n) -> const Method*
        {
            const auto it = visible(k).methods.find(n);
            const Method* longest = nullptr;
            if (it != visible(k).methods.end())
                for (const Target& t : it->second)
                {
                    // shortcut: one overload with a "ref" parameter makes each argument of the name a write; compare
                    // the types when a script needs it.
                    if (it->second.size() > 1 && std::any_of(t.m->params.begin(), t.m->params.end(), is_ref_param))
                        return nullptr;
                    if (!longest || longest->params.size() < t.m->params.size())
                        longest = t.m;
                }
            return longest;
        };
        cc.call_write = [this, &k](const std::string& field, const std::string& method, size_t argc)
        {
            if (field == "this")
                return object_call_write(k, method, argc, true);
            const auto f = visible(k).fields.find(field);
            if (f == visible(k).fields.end())
                return CallWrite::Maybe;
            std::string t = fact_type(f->second->type);
            if (!t.empty() && t.back() == '?' && method != "reset" && method != "emplace" && method != "swap")
                t.pop_back(); // see "call_writes"
            if (classes)
                for (const ClassDef& o : *classes)
                    if (o.name == t)
                        return object_call_write(o, method, argc, false);
            if (types.is_script_class(t))
                return CallWrite::Maybe;
            // "ea" is the usual short name of "eastl".
            // shortcut: the name is a text, resolve the namespace alias when a project uses another name.
            const bool library = is_prelude_container(t) || t.rfind("ea.", 0) == 0 || t.rfind("ea::", 0) == 0;
            // The result can write the elements: "std.sort(xs.begin(), xs.end())". The other calls of a "std" type
            // with a const twin ("find", "end") are reads, so "m.find(k) != m.end()" is valid.
            if (library ? method == "begin" || method == "rbegin" || method == "data"
                        : facts && facts->twin && !is_element_call(method) && facts->twin(t, method))
                return CallWrite::Maybe;
            if (is_element_call(method) || !call_writes(t, method, argc))
                return CallWrite::None;
            // The probe cannot name a script type: a container of one has the facts of its key.
            const std::string key = field_fact_key(*f->second);
            const auto fact = [&](const std::string& type)
            { return facts && facts->method ? facts->method(type, method) : '?'; };
            const char w = fact(t) == '?' && !key.empty() ? fact(key) : fact(t);
            if (w == 'c')
                return CallWrite::None;
            return library && w == 'w' ? CallWrite::Sure : CallWrite::Maybe;
        };
        return cc;
    }

    // What the call "M()" on an object of the class "k" does to the object. "self": the object is "this", and
    // "check_readonly" follows a call that has a body here.
    CallWrite object_call_write(const ClassDef& k, const std::string& method, size_t argc, bool self) const
    {
        const std::vector<Target> ts = reach(k, k, method, ' ', argc);
        if (ts.empty())
        {
            const std::string base = fact_type(lineage(k).back()->base);
            return facts && facts->method && facts->method(base, method) == 'c' ? CallWrite::None : CallWrite::Maybe;
        }
        const auto reads = [&](const Target& t)
        { return t.m->is_readonly || (t.owner->foreign_unit.empty() && (self || !body_writes(k, {t}))); };
        return std::any_of(ts.begin(), ts.end(), reads) ? CallWrite::None : CallWrite::Maybe;
    }

    // The error of a "readonly" method that changes the object, also through the methods that it calls.
    // An own method counts each write that is possible. An inherited method and an accessor count a sure
    // write only: their unit can be correct without a "readonly".
    void check_readonly()
    {
        std::map<const Method*, ReadonlyFacts> found;
        std::vector<Target> bodies;
        for (const Method& m : cd.methods)
            if (m.is_readonly && m.op.empty())
                each_body(cd, {{&m, &cd}}, [&](const Target& t)
                {
                    if (found.emplace(t.m, t.m->facts->readonly).second)
                        bodies.push_back(t);
                    return true;
                });
        for (bool changed = true; changed;)
        {
            changed = false;
            for (const Target& t : bodies)
                for (const auto& [name, form, argc] : t.m->facts->calls)
                {
                    const std::vector<Target> next = reach(cd, *t.owner, name, form, argc);
                    ReadonlyFacts& f = found[t.m];
                    // More than one overload can take the call: it is a write when each one writes.
                    const bool sure = !next.empty()
                        && std::all_of(next.begin(), next.end(), [&](const Target& n) { return found[n.m].sure; });
                    const bool maybe = sure
                        || (!next.empty() && form == ' ' && std::all_of(next.begin(), next.end(), [&](const Target& n) {
                        return n.owner == &cd ? found[n.m].maybe : found[n.m].sure;
                    }));
                    if ((sure && !f.sure) || (maybe && !f.maybe))
                    {
                        if (!f.maybe)
                            f.what = form == '=' ? name.substr(4) : name + "()";
                        f.sure = f.sure || sure;
                        f.maybe = changed = true;
                    }
                }
        }
        for (const Method& m : cd.methods)
            if (const auto f = found.find(&m); m.is_readonly && f != found.end() && f->second.maybe)
                error(m.pos,
                    "readonly method '" + m.written_name() + "' changes the object"
                        + (f->second.what.empty() ? "" : " through '" + f->second.what + "'"));
    }

    // Fills the facts of each method of the unit. It runs before the lowering of the first class: a
    // lowered body does not show its writes.
    void fill_facts()
    {
        std::vector<Target> todo;
        const auto add = [&](const ClassDef& k)
        {
            for (const std::vector<Method>* list : {&k.methods, &k.statics, &k.dtors})
                for (const Method& m : *list)
                    if (!m.facts)
                    {
                        m.facts.emplace();
                        todo.push_back({&m, &k});
                    }
        };
        if (classes)
            for (const ClassDef& k : *classes)
                add(k);
        add(cd);
        for (const Target& t : todo)
            fill_calls(*t.m, *t.owner);
        // The write of a field through its method reads the facts of the class of the field.
        for (const Target& t : todo)
            fill_writes(*t.m, *t.owner);
    }

    void fill_calls(const Method& m, const ClassDef& k) const
    {
        BodyFacts& f = *m.facts;
        const Visible& v = visible(k);
        const std::set<std::string> names = declared_names(m);
        const auto local = [&](const std::string& n) { return names.count(n) != 0; };
        if (!m.is_static)
            f.writes = self_writes(m, v.fields, v.names, const_context(k)).object;
        std::set<const Expr*> targets;
        auto fe = [&](const Expr& x)
        {
            if (const std::string a = accessor_use(x, targets, local, k); !a.empty())
                f.calls.insert({a, '=', 0});
            const auto* c = std::get_if<CallExpr>(&x.v);
            if (!c || !c->callee)
                return;
            const auto* n = std::get_if<NameExpr>(&c->callee->v);
            const auto [callee, form] = own_callee(*c, k);
            if (!callee.empty() && !(n && local(n->parts[0])))
                f.calls.insert({callee, form, c->args.size()});
        };
        auto fs = [](const Stmt&) {};
        make_walker(fe, fs).block(m.body);
    }

    // The writes of a method of an imported class, which has no body here. The import cannot name a private
    // field for its child, and it cannot name a module variable of this unit.
    // shortcut: a delegate of this unit that the import holds is not seen; add the facts of the body to the
    // interface of the unit when a script needs it.
    void fill_import_writes(const Method& m, const ClassDef& k) const
    {
        BodyFacts& f = *m.facts;
        for (const Property& p : k.props)
            if (p.is_auto() && (m.name == "get_" + p.name || m.name == "set_" + p.name))
            {
                f = BodyFacts();
                if (m.name[0] == 's')
                    f.fields.names.insert("__p_" + p.name);
                f.writes = f.readonly.maybe = f.readonly.sure = m.name[0] == 's';
                return;
            }
        if (m.is_abstract)
            return;
        if (module)
            f.vars.names = module->foreign_vars;
        if (m.is_readonly) // the object only
            return;
        if (m.is_static)
            return;
        f.unseen = true;
        for (const ClassDef* d : lineage(k))
            for (const Field& fd : d->fields)
                if (fd.access != Access::Private)
                    f.fields.names.insert(fd.name);
    }

    // A kill of the stale rule: a call of a method that changes the object, for each borrow into the object.
    // "fw": the fields that the call can change, or null for any field.
    void kill_this(const Expr& node, uint32_t pos, const std::string& what, const NameWrites* fw = nullptr)
    {
        const bool all = !fw || fw->all;
        const bool some = all || !fw->names.empty();
        for (const auto& [n, info] : refs)
        {
            bool in_this = info.place.any_field && some;
            for (const std::string& r : info.place.roots)
                in_this = in_this || (r == "this" && some)
                    || (r.rfind("this.", 0) == 0 && (all || fw->names.count(r.substr(5))));
            if (!info.stable && info.key && info.place.element && in_this)
                add_kill(node, info.key, what + " at line " + std::to_string(map.line(pos)));
        }
    }

    // The receiver of an element call ("a.back" or "x.at" of "x.at(0)"), or null. The result is a place
    // inside the receiver.
    static const Expr* element_receiver(const Expr& e)
    {
        const auto* c = std::get_if<CallExpr>(&e.v);
        if (!c || !c->callee)
            return nullptr;
        if (const auto* n = std::get_if<NameExpr>(&c->callee->v))
            return n->parts.size() >= 2 && is_element_call(n->parts.back()) ? c->callee.get() : nullptr;
        const auto* m = std::get_if<MemberExpr>(&c->callee->v);
        return m && is_element_call(m->name) ? m->obj.get() : nullptr;
    }

    // The first member of a path on a local or a field: "items" in "o.items[0].x". Else empty.
    static std::string first_member(const Expr& e)
    {
        if (const auto* n = std::get_if<NameExpr>(&e.v))
            return n->parts.size() >= 2 ? n->parts[1] : std::string();
        if (const auto* m = std::get_if<MemberExpr>(&e.v); m && m->obj)
        {
            const std::string inner = first_member(*m->obj);
            return inner.empty() && !std::holds_alternative<ThisExpr>(m->obj->v) ? m->name : inner;
        }
        if (const auto* ix = std::get_if<IndexExpr>(&e.v); ix && ix->obj)
            return first_member(*ix->obj);
        if (const auto* p = std::get_if<ParenExpr>(&e.v); p && p->inner)
            return first_member(*p->inner);
        if (const Expr* o = element_receiver(e))
            return first_member(*o);
        return std::string();
    }

    // The field at the base of a place in a body of the class "k", or empty. "local": a local name.
    template <class Local> std::string field_base(const Expr* e, Local&& local, const ClassDef& k) const
    {
        while (e)
        {
            if (const auto* n = std::get_if<NameExpr>(&e->v))
                return !n->parts.empty() && !local(n->parts[0]) && visible(k).fields.count(n->parts[0]) ? n->parts[0]
                                                                                                        : std::string();
            if (const auto* m = std::get_if<MemberExpr>(&e->v))
            {
                if (m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
                    return m->name;
                e = m->obj.get();
            }
            else if (const auto* ix = std::get_if<IndexExpr>(&e->v))
                e = ix->obj.get();
            else if (const auto* p = std::get_if<ParenExpr>(&e->v))
                e = p->inner.get();
            else if (const auto* u = std::get_if<UnaryExpr>(&e->v))
                e = u->operand.get();
            else
                e = element_receiver(*e);
        }
        return std::string();
    }

    // True when a call of "method" on the field of the class "k" can change it. An element call reads like an index.
    bool field_call_writes(const ClassDef& k, const std::string& field, const std::string& method, size_t argc) const
    {
        const auto f = visible(k).fields.find(field);
        return f == visible(k).fields.end() || (!is_element_call(method) && call_writes(f->second->type, method, argc));
    }

    // The fields and the module variables that the body of the method "m" of the class "k" changes itself.
    void fill_writes(const Method& m, const ClassDef& k)
    {
        if (!k.foreign_unit.empty())
            return fill_import_writes(m, k);
        BodyFacts& f = *m.facts;
        f.vars.all = m.raw || !m.foreign_unit.empty();
        // shortcut: a name that is a local anywhere in the body hides the field everywhere in it.
        const std::set<std::string> names = declared_names(m);
        const auto local = [&](const std::string& n) { return names.count(n) != 0; };
        const auto add = [&](const Expr* e)
        {
            if (const std::string n = field_base(e, local, k); !n.empty())
                f.fields.names.insert(n);
        };
        std::set<const Expr*> member_objs; // the "this" of a member, the "base" of a call of a script parent
        auto fs = [&](const Stmt& st)
        {
            if (const auto* d = std::get_if<VarDeclStmt>(&st.v); d && d->is_ref)
                add(d->init.get());
            else if (const auto* fo = std::get_if<ForOfStmt>(&st.v); fo && fo->is_ref)
                add(fo->range.get());
        };
        auto fe = [&](const Expr& x)
        {
            if (const auto* me = std::get_if<MemberExpr>(&x.v))
            {
                if (me->obj && std::holds_alternative<ThisExpr>(me->obj->v))
                    member_objs.insert(me->obj.get());
            }
            else if ((std::holds_alternative<ThisExpr>(x.v) || std::holds_alternative<BaseExpr>(x.v))
                && !member_objs.count(&x))
                f.fields.all = true; // "this" leaves the method, or a member of a native base runs
            else if (const auto* b = std::get_if<BinaryExpr>(&x.v); b && is_assign_op(b->op))
            {
                add(b->lhs.get());
                add_module_write(b->lhs.get(), names, &k, f.vars);
            }
            else if (const auto* u = std::get_if<UnaryExpr>(&x.v); u && (u->op == "++" || u->op == "--"))
            {
                add(u->operand.get());
                add_module_write(u->operand.get(), names, &k, f.vars);
            }
            else if (const auto* c = std::get_if<CallExpr>(&x.v); c && c->callee)
            {
                merge(f.vars,
                    call_module_writes(*c, names, &k, [&](const Expr& o)
                {
                    const auto* n = std::get_if<NameExpr>(&o.v);
                    const auto fd = n && n->parts.size() == 1 && !local(n->parts[0])
                        ? visible(k).fields.find(n->parts[0])
                        : visible(k).fields.end();
                    return fd == visible(k).fields.end() ? std::string() : fd->second->type;
                }));
                for (const ExprP& a : c->args)
                    add(a.get()); // a field can go to a "ref" parameter
                const auto* cn = std::get_if<NameExpr>(&c->callee->v);
                const auto* cm = std::get_if<MemberExpr>(&c->callee->v);
                const auto [callee, form] = own_callee(*c, k);
                if (!callee.empty() && !(cn && local(cn->parts[0])))
                {
                    if (!reach(k, k, callee, form, c->args.size()).empty()) // "each_body" follows the call
                    {
                        if (form == '^')
                            member_objs.insert(cm->obj.get());
                    }
                    else if (form == ' ' && !k.base.empty() && !types.is_script_class(fact_type(k.base)))
                    { // a native base method, or a module function (no member of the base)
                        const char fact = facts && facts->method ? facts->method(fact_type(k.base), callee) : '?';
                        f.fields.all = f.fields.all || (fact != 'c' && fact != 'n');
                    }
                }
                else if (cn && cn->parts.size() >= 2)
                {
                    if (cn->parts.size() > 2 || field_call_writes(k, cn->parts[0], cn->parts[1], c->args.size()))
                        add(c->callee.get());
                }
                else if (cm)
                {
                    const auto* fm = cm->obj ? std::get_if<MemberExpr>(&cm->obj->v) : nullptr;
                    const bool field = fm && fm->obj && std::holds_alternative<ThisExpr>(fm->obj->v);
                    if (!is_element_call(cm->name)
                        && (!field || field_call_writes(k, fm->name, cm->name, c->args.size())))
                        add(cm->obj.get());
                }
            }
        };
        make_walker(fe, fs).block(m.body);
        if (m.is_static)
            f.fields = NameWrites(); // a static method has no object
        else
            f.readonly = self_writes(m, visible(k).fields, visible(k).names, readonly_context(k)).readonly;
    }

    // The accessor that the node "x" in a body of the class "k" runs, or empty. A write of "K" or "this.K"
    // runs the setter, and each other use runs the getter. "targets": the targets of "=".
    template <class Local>
    std::string accessor_use(const Expr& x, std::set<const Expr*>& targets, Local&& local, const ClassDef& k) const
    {
        const Expr* t = nullptr;
        bool setter = false;
        const auto* b = std::get_if<BinaryExpr>(&x.v);
        const auto* u = std::get_if<UnaryExpr>(&x.v);
        if (b && is_assign_op(b->op))
            t = b->lhs.get(), setter = true;
        else if (u && (u->op == "++" || u->op == "--"))
            t = u->operand.get(), setter = true;
        else if (!targets.count(&x))
            t = &x;
        while (t && std::holds_alternative<ParenExpr>(t->v))
            t = std::get<ParenExpr>(t->v).inner.get();
        if (!t)
            return {};
        std::string name;
        if (const auto* n = std::get_if<NameExpr>(&t->v))
        {
            if (!n->parts.empty() && (!setter || n->parts.size() == 1) && !local(n->parts[0]))
                name = n->parts[0];
        }
        else if (const auto* m = std::get_if<MemberExpr>(&t->v);
            m && m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
            name = m->name;
        if (!visible(k).props.count(name))
            return {};
        if (b && b->op == "=")
            targets.insert(t); // not a read
        return (setter ? "set_" : "get_") + name;
    }

    // True when the call "M()" on a receiver of the type can change the receiver: a method of a script
    // class that the const inference finds as a writer, a native method that is not const, or a
    // method of a type without facts.
    bool call_writes(const std::string& type, const std::string& method, size_t argc) const
    {
        std::string t = fact_type(type);
        // A call on "T?" is a call on the "T". These members change the optional itself.
        if (!t.empty() && t.back() == '?')
        {
            t.pop_back();
            if (method == "reset" || method == "emplace" || method == "swap")
                return true;
        }
        if (t.empty())
            return true;
        if (classes)
            for (const ClassDef& k : *classes)
                if (k.name == t)
                    return class_method_writes(k, method, argc);
        if (types.is_script_class(t))
            return true;
        const char f = facts && facts->method ? facts->method(t, method) : '?';
        return f != 'c';
    }

    // The root of the place that an expression changes: "a.b[i].c" gives the root of "a".
    std::string chain_root(const Expr& e) const
    {
        if (const auto* n = std::get_if<NameExpr>(&e.v))
            return n->parts.empty() || !n->template_args.empty() ? std::string() : parts_root(n->parts);
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (!m->obj)
                return std::string();
            if (std::holds_alternative<ThisExpr>(m->obj->v))
                return "this." + m->name;
            return chain_root(*m->obj);
        }
        if (const auto* ix = std::get_if<IndexExpr>(&e.v))
            return ix->obj ? chain_root(*ix->obj) : std::string();
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner ? chain_root(*p->inner) : std::string();
        if (const auto* u = std::get_if<UnaryExpr>(&e.v); u && is_bang(*u))
            return chain_root(*u->operand);
        if (const Expr* o = element_receiver(e))
            return chain_root(*o);
        return std::string();
    }

    // The own method (a method or a static) of the class that a call names, with a "ref" or "out"
    // parameter at the position "i".
    bool own_ref_param(const std::string& name, size_t argc, size_t i) const
    {
        for (const Target& t : reach(cd, cd, name, ' ', argc))
            if (t.m->params.size() >= argc && i < t.m->params.size()
                && (t.m->params[i].mode == ParamMode::Ref || t.m->params[i].mode == ParamMode::Out))
                return true;
        return false;
    }

    // The method of the object or the static that a call in the class "k" names, and the form (see "reach"):
    // "F()", "this.F()", "Class.F()" or "base.F()". Else the name is empty.
    static std::pair<std::string, char> own_callee(const CallExpr& c, const ClassDef& k)
    {
        if (const auto* cn = std::get_if<NameExpr>(&c.callee->v))
        {
            if (cn->parts.size() == 1)
                return {cn->parts[0], ' '};
            if (cn->parts.size() == 2 && cn->parts[0] == k.name)
                return {cn->parts[1], ' '};
        }
        else if (const auto* cm = std::get_if<MemberExpr>(&c.callee->v); cm && cm->obj)
        {
            if (std::holds_alternative<ThisExpr>(cm->obj->v))
                return {cm->name, ' '};
            if (std::holds_alternative<BaseExpr>(cm->obj->v))
                return {cm->name, '^'};
        }
        return {std::string(), ' '};
    }

    // The kills of the stale rule (borrow_flow.h). The flow pass gives the error at a later use.
    void check_invalidation(const Expr& e)
    {
        if (!is_cpp)
        {
            const auto local = [this](const std::string& n) { return locals.count(n) != 0; };
            if (const std::string a = accessor_use(e, property_targets, local, cd); !a.empty())
            {
                const CallEffects& fx = effects(cd, a, '=', 0);
                kill_this(e, pos_of(e), "the property '" + a.substr(4) + "'", &fx.fields);
                kill_module(e, pos_of(e), "the property '" + a.substr(4) + "'", fx.vars);
            }
        }
        if (const auto* c = std::get_if<CallExpr>(&e.v); c && c->callee)
        {
            // An unqualified call "M()" or "this.M()": an own method that writes, or a native base method.
            const auto [callee, form] = own_callee(*c, cd);
            const std::string own = form == ' ' ? callee : std::string();
            const bool base_call = !own.empty() && !own_ref_method(own) && !locals.count(own) && !is_cpp
                && !cd.base.empty() && !types.is_script_class(fact_type(cd.base)) && !has_own_method(own)
                && (!facts || !facts->method || facts->method(fact_type(cd.base), own) == 'w'
                    || facts->method(fact_type(cd.base), own) == '?');
            if (!own.empty() && !is_cpp && base_call)
                kill_this(e, c->pos, "'" + own + "()'");
            else if (!own.empty() && !is_cpp && !has_own_method(own) && (locals.count(own) || field_names.count(own)))
                kill_this(e, c->pos, "'" + own + "()'"); // a delegate can run any code
            if (!is_cpp)
            {
                NameWrites vars = call_module_writes(*c, locals, &cd, [this](const Expr& o)
                {
                    const auto* on = std::get_if<NameExpr>(&o.v);
                    return on && on->parts.size() == 1 ? name_type(on->parts[0]) : expr_type(o);
                });
                if (!callee.empty())
                {
                    const CallEffects& fx = effects(cd, callee, form, c->args.size());
                    if (fx.writes)
                        kill_this(e, c->pos, (form == '^' ? "'base." : "'") + callee + "()'", &fx.fields);
                    merge(vars, fx.vars);
                }
                else if (const auto* n = std::get_if<NameExpr>(&c->callee->v);
                    n && n->parts.size() == 2 && this_locals.count(n->parts[0]))
                {
                    const std::string type = fact_type(name_type(n->parts[0]));
                    const std::vector<const ClassDef*> line = lineage(cd);
                    const auto from =
                        std::find_if(line.begin(), line.end(), [&](const ClassDef* k) { return k->name == type; });
                    if (const CallEffects& fx =
                            effects(from == line.end() ? cd : **from, n->parts[1], ' ', c->args.size());
                        fx.writes)
                        kill_this(e, c->pos, "'" + chain_text(*c->callee) + "()'", &fx.fields);
                }
                kill_module(e, c->pos, "'" + chain_text(*c->callee) + "()'", vars);
            }
            // An argument at a "ref" or "out" parameter of an own method can change the shape of the container.
            if (!own.empty())
                for (size_t i = 0; i < c->args.size(); ++i)
                    if (c->args[i] && own_ref_param(own, c->args.size(), i))
                    {
                        const std::string a = chain_root(*c->args[i]);
                        if (!a.empty() && !(refs.count(a) && root_name(*c->args[i]) == a))
                            kill_root(e, c->pos, a, "'" + root_text(a) + "' passed by 'ref'");
                    }
            // The callee gets "this" or the owner object of a ref: it can change the object.
            if (!is_cpp)
                for (const ExprP& a : c->args)
                    kill_argument(e, *c, a.get());
            std::string r, method, type;
            if (const auto* cn = std::get_if<NameExpr>(&c->callee->v))
            {
                if (cn->parts.size() >= 2) // "c.items.push_back(x)" changes the shape of its root "c"
                {
                    r = parts_root(cn->parts);
                    method = cn->parts.back();
                    if (cn->parts.size() == 3 && this_locals.count(cn->parts[0]) && field_types.count(cn->parts[1]))
                        type = field_types[cn->parts[1]];
                    if (cn->parts.size() == 2)
                        type = fact_keys.count(cn->parts[0]) ? fact_keys[cn->parts[0]] : name_type(cn->parts[0]);
                }
            }
            else if (const auto* cm = std::get_if<MemberExpr>(&c->callee->v))
            {
                if (cm->obj && !std::holds_alternative<ThisExpr>(cm->obj->v)
                    && !std::holds_alternative<BaseExpr>(cm->obj->v))
                {
                    r = chain_root(*cm->obj);
                    method = cm->name;
                    const auto* on = std::get_if<NameExpr>(&cm->obj->v);
                    type = on && on->parts.size() == 1 && fact_keys.count(on->parts[0]) ? fact_keys[on->parts[0]]
                                                                                        : expr_type(*cm->obj);
                }
            }
            // An element call reads like an index: it is not a kill.
            if (!r.empty() && !is_cpp && !is_element_call(method) && call_writes(type, method, c->args.size()))
                kill_root(e, c->pos, r, "'" + chain_text(*c->callee) + "()'");
            else if (const ClassDef* k = r.empty() || is_cpp ? nullptr : unit_class(type))
            {
                // An override in a later class: only a ref into a field that it writes is stale.
                const CallEffects later = override_effects(*k, *k, method, ' ', c->args.size());
                for (const auto& [n, info] : refs)
                    if (!info.stable && info.key && info.place.shape_root(r) && later.fields.names.count(info.member))
                        add_kill(e, info.key,
                            "'" + chain_text(*c->callee) + "()' at line " + std::to_string(map.line(c->pos)));
            }
        }
        else if (const auto* b = std::get_if<BinaryExpr>(&e.v))
        {
            kill_value_rebuild(e, *b);
            // shortcut: an assignment to a handle counts as the release of its last owner, and a release in a called
            // body or at the end of a scope is not seen; add them when a script needs it.
            if (b->op == "=" && b->lhs && !is_cpp && !weak_target(*b->lhs))
                if (const ClassDef* k = is_replaceable_type(handle_target_type(*b->lhs))
                        ? unit_class(handle_target_type(*b->lhs))
                        : nullptr)
                    kill_module(e, b->pos, "the destructor of '" + k->name + "'", dtor_writes(*k));
            if (is_assign_op(b->op) && b->lhs && !std::holds_alternative<IndexExpr>(b->lhs->v)
                && !element_receiver(*b->lhs))
            {
                // shortcut: a write to an element keeps the shape of its container; a borrow into the old
                // element value is not seen. Upgrade when the checker knows element types.
                const std::string r = chain_root(*b->lhs);
                const std::string direct = root_name(*b->lhs);
                const std::string t = direct.empty() ? std::string() : name_type(root_text(direct));
                // A write through a whole "ref" local writes the element: the shape stays.
                if (!r.empty() && !(refs.count(r) && direct == r) && (t.empty() || can_reshape(t)))
                    kill_root(e, b->pos, r, "assignment to '" + root_text(r) + "'", nullptr,
                        direct == r && is_replaceable_type(t));
            }
        }
    }

    // True when the target is a weak local or a weak field: an assignment to it releases no object.
    bool weak_target(const Expr& e) const
    {
        const auto* n = std::get_if<NameExpr>(&e.v);
        const auto* m = std::get_if<MemberExpr>(&e.v);
        if (!n && !m)
            return false;
        const std::string& name = n ? n->parts.back() : m->name;
        if (n && locals.count(name))
            return weak_locals.count(name) != 0;
        const auto f = visible(cd).fields.find(name);
        return f != visible(cd).fields.end() && f->second->weak;
    }

    // The declared type of the target of an assignment: a local, a field or a module variable.
    std::string handle_target_type(const Expr& e) const
    {
        const auto* n = std::get_if<NameExpr>(&e.v);
        if (n && n->parts.size() == 1 && module && !locals.count(n->parts[0]) && !field_names.count(n->parts[0]))
            if (const auto v = module->vars.find(n->parts[0]); v != module->vars.end())
                return v->second;
        return expr_type(e);
    }

    void kill_argument(const Expr& node, const CallExpr& c, const Expr* a)
    {
        while (a)
        {
            if (const auto* p = std::get_if<ParenExpr>(&a->v))
                a = p->inner.get();
            else if (const auto* u = std::get_if<UnaryExpr>(&a->v); u && !u->op.empty() && u->op.front() == '(')
                a = u->operand.get();
            else if (const auto* b = std::get_if<BinaryExpr>(&a->v); b && b->op == "as")
                a = b->lhs.get();
            else
                break;
        }
        if (!a)
            return;
        if (std::holds_alternative<ThisExpr>(a->v))
        {
            kill_this(node, c.pos, "'" + chain_text(*c.callee) + "(this)'");
            return;
        }
        const auto* n = std::get_if<NameExpr>(&a->v);
        const auto* m = std::get_if<MemberExpr>(&a->v);
        if (!(n && n->parts.size() == 1) && !(m && m->obj && std::holds_alternative<ThisExpr>(m->obj->v)))
            return;
        const std::string type = n ? name_type(n->parts[0]) : expr_type(*a);
        const std::string r = chain_root(*a);
        if (!r.empty() && (type.empty() || is_replaceable_type(type)))
            kill_root(node, c.pos, r, "'" + chain_text(*c.callee) + "(" + root_text(r) + ")'");
    }

    // The locals that an expression changes and uses.
    struct Effects
    {
        std::set<std::string> changes, uses;
    };

    // C++ gives the operands of one expression no fixed order. So a local that one child changes must not
    // occur in a different child. "bad": the first such name. Only "&&", "||", "??", "?:" and "," have an order.
    Effects check_eval_order(const Expr& e, std::string& bad)
    {
        ordered.insert(&e);
        std::vector<Effects> kids;
        const auto kid = [&](const ExprP& x)
        {
            if (x)
                kids.push_back(check_eval_order(*x, bad));
        };
        const auto all = [&](const auto& list)
        {
            for (const ExprP& x : list)
                kid(x);
        };
        const auto whole_local = [this](const Expr* x) -> std::string
        {
            while (x && std::holds_alternative<ParenExpr>(x->v))
                x = std::get<ParenExpr>(x->v).inner.get();
            const auto* n = x ? std::get_if<NameExpr>(&x->v) : nullptr;
            return n && n->parts.size() == 1 && locals.count(n->parts[0]) ? n->parts[0] : std::string();
        };
        Effects out;
        bool in_order = std::holds_alternative<TernaryExpr>(e.v);
        if (const auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (!n->parts.empty() && locals.count(n->parts[0]))
                out.uses.insert(n->parts[0]);
        }
        else if (const auto* m = std::get_if<MemberExpr>(&e.v))
            kid(m->obj);
        else if (const auto* c = std::get_if<CallExpr>(&e.v))
        {
            kid(c->callee);
            all(c->args);
        }
        else if (const auto* ix = std::get_if<IndexExpr>(&e.v))
        {
            kid(ix->obj);
            kid(ix->index);
        }
        else if (const auto* u = std::get_if<UnaryExpr>(&e.v))
        {
            kid(u->operand);
            if (const std::string name = whole_local(u->operand.get());
                !name.empty() && (u->op == "++" || u->op == "--"))
                out.changes.insert(name);
        }
        else if (const auto* b = std::get_if<BinaryExpr>(&e.v))
        {
            kid(b->lhs);
            kid(b->rhs);
            in_order = b->op == "&&" || b->op == "||" || b->op == "??" || b->op == ",";
            if (const std::string name = whole_local(b->lhs.get()); !name.empty() && is_assign_op(b->op))
            {
                out.changes.insert(name);
                if (b->op == "=" && !kids.empty())
                    kids.front().uses.erase(name); // the target of "=" is not a use
            }
        }
        else if (const auto* t = std::get_if<TernaryExpr>(&e.v))
        {
            kid(t->cond);
            kid(t->a);
            kid(t->b);
        }
        else if (const auto* p = std::get_if<ParenExpr>(&e.v))
            kid(p->inner);
        else if (const auto* nw = std::get_if<NewExpr>(&e.v))
            all(nw->args);
        else if (const auto* tt = std::get_if<TypeTestExpr>(&e.v))
            kid(tt->obj);
        else if (const auto* ip = std::get_if<InterpExpr>(&e.v))
            all(ip->args);
        else if (const auto* co = std::get_if<CollectionExpr>(&e.v))
        {
            all(co->elems);
            all(co->values);
        }
        // A callee is a child too: the lowering passes the receiver of a script method as an argument.
        for (size_t i = 0; !in_order && bad.empty() && i < kids.size(); ++i)
            for (const std::string& name : kids[i].changes)
                for (size_t j = 0; j < kids.size(); ++j)
                    if (j != i && kids[j].uses.count(name))
                        bad = name;
        for (const Effects& k : kids)
        {
            out.changes.insert(k.changes.begin(), k.changes.end());
            out.uses.insert(k.uses.begin(), k.uses.end());
        }
        return out;
    }

    // The text of a callee chain for a message: "skeleton.SetNumBones" or "this.items.push_back".
    static std::string chain_text(const Expr& e)
    {
        if (const auto* n = std::get_if<NameExpr>(&e.v))
        {
            std::string t;
            for (const std::string& p : n->parts)
                t += (t.empty() ? "" : ".") + p;
            return t;
        }
        if (std::holds_alternative<ThisExpr>(e.v))
            return "this";
        if (const auto* m = std::get_if<MemberExpr>(&e.v))
            return (m->obj ? chain_text(*m->obj) : std::string()) + (m->safe ? "?." : ".") + m->name;
        if (const auto* ix = std::get_if<IndexExpr>(&e.v))
            return (ix->obj ? chain_text(*ix->obj) : std::string()) + "[]";
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner ? chain_text(*p->inner) : std::string();
        return "...";
    }

    // True when the class has a method or static of this name (any return form).
    bool has_own_method(const std::string& name) const { return visible(cd).names.count(name) != 0; }

    // ---- The module variables that a call can change (the stale rule of an element borrow of one).
    std::map<const Method*, NameWrites> module_writes_memo = {};

    // The module variable at the root of the place "e", or empty. "names": the locals that hide one.
    // "own": the class of the body, or null for a free function.
    std::string module_root(const Expr* e, const std::set<std::string>& names, const ClassDef* own) const
    {
        const auto field = [&](const std::string& n) { return own && visible(*own).fields.count(n) != 0; };
        while (e)
        {
            if (const auto* n = std::get_if<NameExpr>(&e->v))
            {
                if (n->parts.empty() || names.count(n->parts[0]) || field(n->parts[0]))
                    return std::string();
                return module && module->vars.count(n->parts[0]) ? n->parts[0] : std::string();
            }
            // A lowered body: the name of a module variable starts at "name_at" (lower.cpp, module_ref).
            if (const auto* r = std::get_if<RawExpr>(&e->v); r && r->name_at)
            {
                const std::string n = r->text.substr(r->name_at);
                return module && module->vars.count(n) && !field(n) ? n : std::string();
            }
            if (const auto* m = std::get_if<MemberExpr>(&e->v))
                e = m->obj.get();
            else if (const auto* ix = std::get_if<IndexExpr>(&e->v))
                e = ix->obj.get();
            else if (const auto* p = std::get_if<ParenExpr>(&e->v))
                e = p->inner.get();
            else if (const auto* u = std::get_if<UnaryExpr>(&e->v))
                e = u->operand.get();
            else
                e = element_receiver(*e);
        }
        return std::string();
    }
    // True when the place is a whole module variable: not an element or a member of it.
    static bool whole_name(const Expr& e)
    {
        const auto* n = std::get_if<NameExpr>(&e.v);
        return (n && n->parts.size() == 1) || std::holds_alternative<RawExpr>(e.v);
    }

    // The native fact of "v.M()" on a module variable of this unit (see NativeMethodFacts).
    char module_var_fact(const std::string& v, const std::string& method) const
    {
        if (!facts || !facts->method)
            return '?';
        const char f = facts->method(module->vars.at(v), method);
        if (f == '?' && classes)
            for (const ClassDef& k : *classes)
                if (k.name == kModuleClassName)
                    for (const Field& d : k.fields)
                        if (const std::string key = d.name == v ? field_fact_key(d) : std::string(); !key.empty())
                            return facts->method(key, method);
        return f;
    }

    // The module variables that the call "c" can change. "own": the class of the body, or
    // null. The result does not have the writes of an own method: "each_body" follows the call.
    // "type_of": the type of a receiver, or empty when not known. A delegate, a script object
    // receiver or a function without a body can change each one.
    NameWrites call_module_writes(const CallExpr& c, const std::set<std::string>& names, const ClassDef* own,
        const std::function<std::string(const Expr&)>& type_of)
    {
        NameWrites fw;
        if (!module || !c.callee)
            return fw;
        const auto field = [&](const std::string& n) { return own && visible(*own).fields.count(n) != 0; };
        if (own)
            if (const auto [n, form] = own_callee(c, *own);
                !names.count(n) && !reach(*own, *own, n, form, c.args.size()).empty())
                return fw;
        auto named = [&](const std::string& n)
        {
            for (const std::vector<Method>* list : module->fns)
                for (const Method& m : *list)
                    if (m.written_name() == n)
                        return merge(fw, module_writes(m));
            if (names.count(n) || field(n))
                fw.all = true; // a delegate
        };
        // A call on an object: a module variable changes by the facts of the method, a script object or
        // an object of an unknown type can change any.
        auto on_object = [&](const Expr* obj, const std::string& root, const std::string& method)
        {
            if (const std::string v = module_root(obj, names, own); !v.empty())
            {
                const auto* on = std::get_if<NameExpr>(&obj->v);
                if (method != "front" && method != "back" && method != "at"
                    && call_writes((on && on->parts.size() == 1) || std::holds_alternative<RawExpr>(obj->v)
                            ? module->vars.at(v)
                            : type_of(*obj),
                        method, c.args.size()))
                {
                    fw.names.insert(v);
                    if (whole_name(*obj) && module_var_fact(v, method) == 'w')
                        fw.reshaped.insert(v);
                }
                return;
            }
            const bool object = names.count(root) || field(root);
            const std::string t = obj ? type_of(*obj) : std::string();
            if (types.is_script_class(fact_type(root)) || (object && (t.empty() || types.is_script_class(fact_type(t)))))
                fw.all = true;
        };
        if (const auto* n = std::get_if<NameExpr>(&c.callee->v))
        {
            if (n->parts.size() == 1)
                named(n->parts[0]);
            else if (!n->parts.empty())
            {
                NameExpr head;
                head.parts.assign(n->parts.begin(), n->parts.end() - 1);
                Expr h;
                h.v = std::move(head);
                on_object(&h, n->parts[0], n->parts.back());
            }
        }
        else if (const auto* m = std::get_if<MemberExpr>(&c.callee->v); m && m->obj)
        {
            if (std::holds_alternative<ThisExpr>(m->obj->v))
                named(m->name);
            else
                on_object(m->obj.get(), std::string(), m->name);
        }
        else
            fw.all = true; // a call of a call result or of a lambda
        return fw;
    }
    // Adds the module variable that a write of the place "target" changes.
    void add_module_write(
        const Expr* target, const std::set<std::string>& names, const ClassDef* own, NameWrites& fw) const
    {
        if (const std::string v = module_root(target, names, own); !v.empty())
        {
            fw.names.insert(v);
            if (whole_name(*target))
                fw.reshaped.insert(v);
        }
        // A lowered body can hold the target as C++ text with no name ("a?.b = x"): each variable.
        while (target)
        {
            if (const auto* r = std::get_if<RawExpr>(&target->v); r && !r->name_at)
                fw.all = true;
            const auto* m = std::get_if<MemberExpr>(&target->v);
            const auto* ix = std::get_if<IndexExpr>(&target->v);
            target = m ? m->obj.get() : ix ? ix->obj.get() : nullptr;
        }
    }
    // The module variables that the free function "m" can change, through its calls too.
    // shortcut: a native function that takes a module variable by "T&" is not seen; add the parameter
    // facts of native functions when a script needs it.
    const NameWrites& module_writes(const Method& m)
    {
        if (auto it = module_writes_memo.find(&m); it != module_writes_memo.end())
            return it->second;
        module_writes_memo[&m].all = true; // a cycle: each variable
        NameWrites fw;
        fw.all = m.raw || !m.foreign_unit.empty();
        const std::set<std::string> names = declared_names(m);
        auto none = [](const Expr&) { return std::string(); };
        auto fe = [&](const Expr& e)
        {
            if (const auto* b = std::get_if<BinaryExpr>(&e.v); b && is_assign_op(b->op))
                add_module_write(b->lhs.get(), names, nullptr, fw);
            else if (const auto* u = std::get_if<UnaryExpr>(&e.v); u && (u->op == "++" || u->op == "--"))
                add_module_write(u->operand.get(), names, nullptr, fw);
            else if (const auto* c = std::get_if<CallExpr>(&e.v))
                merge(fw, call_module_writes(*c, names, nullptr, none));
        };
        auto fs = [](const Stmt&) {};
        make_walker(fe, fs).block(m.body);
        return module_writes_memo[&m] = fw;
    }
    // A kill of the stale rule for each element borrow with a root in "fw" (module variables).
    void kill_module(const Expr& node, uint32_t pos, const std::string& what, const NameWrites& fw)
    {
        if (!fw.all && fw.names.empty())
            return;
        for (const auto& [n, info] : refs)
        {
            if (info.stable || !info.key || !info.place.element)
                continue;
            for (const std::string& r : info.place.roots)
                if (r != "this" && r.rfind("this.", 0) != 0 && !locals.count(r) && (fw.all || fw.names.count(r)))
                {
                    add_kill(node, info.key, what + " at line " + std::to_string(map.line(pos)));
                    break;
                }
        }
    }

    // A cast "(T&)e" or "(T**)e" to a script class or a handle type is a C-style cast of the handle
    // storage in C++. It would reinterpret the handle. A cast "(T*)h" to a handle type is allowed.
    void check_cast(const UnaryExpr& u)
    {
        if (u.postfix || u.op.size() < 3 || u.op.front() != '(' || u.op.back() != ')')
            return;
        const std::string type = trim(u.op.substr(1, u.op.size() - 2));
        std::string base;
        if (!is_borrowed_form(type, base))
            return;
        // "(T*)h" of a handle type is the raw pointer of the object: "hot::cast_ptr" unwraps the handle.
        if (types.is_handle(base) && !types.is_script_class(base) && is_single_pointer(type))
            return;
        if (types.is_script_class(base) || types.is_handle(base))
            error(u.pos,
                "a cast to '" + type + "' of the script class or handle '" + base
                    + "' is not allowed: use 'as' or '(" + base + ")e'");
    }

    // A ".hot" script has no named casts. A C style cast "(T)e" or "T(e)" does the same work, and "as"
    // or "is" does the work of "dynamic_cast". The check sees only the parsed script: generated C++ text
    // with a named cast does not come here.
    void check_named_cast(const CallExpr& c)
    {
        named_cast_error(c, [&](uint32_t pos, const std::string& m) { error(pos, m); });
    }

    // A write through an "out" borrow: an assignment, "++" or "--" on the name or on a path from it.
    void check_out_write(const Expr& e)
    {
        const Expr* target = nullptr;
        if (const auto* b = std::get_if<BinaryExpr>(&e.v); b && is_assign_op(b->op))
            target = b->lhs.get();
        else if (const auto* u = std::get_if<UnaryExpr>(&e.v); u && (u->op == "++" || u->op == "--"))
            target = u->operand.get();
        while (target)
        {
            if (const auto* n = std::get_if<NameExpr>(&target->v))
            {
                if (!n->parts.empty() && out_locals.count(n->parts[0]))
                    error(pos_of(e), "'" + n->parts[0] + "' is an 'out' borrow: it is read-only. Use 'ref' to write");
                return;
            }
            if (const auto* m = std::get_if<MemberExpr>(&target->v))
                target = m->obj.get();
            else if (const auto* ix = std::get_if<IndexExpr>(&target->v))
                target = ix->obj.get();
            else if (const auto* p = std::get_if<ParenExpr>(&target->v))
                target = p->inner.get();
            else
                return;
        }
    }

    // A local that gets a new value, or goes to a call that can take it by "ref", is not "this" for sure.
    void forget_this_locals(const Expr& e)
    {
        const auto forget = [&](const Expr* x)
        {
            if (const auto* n = x ? std::get_if<NameExpr>(&x->v) : nullptr; n && n->parts.size() == 1)
                this_locals.erase(n->parts[0]);
        };
        if (const auto* b = std::get_if<BinaryExpr>(&e.v); b && is_assign_op(b->op))
            forget(b->lhs.get());
        else if (const auto* t = std::get_if<TypeTestExpr>(&e.v))
            this_locals.erase(t->bind); // "o is K me": a new local
        else if (const auto* c = std::get_if<CallExpr>(&e.v))
            for (const ExprP& a : c->args)
                forget(a.get());
    }

    void on_expr(const Expr& e)
    {
        if (!is_cpp && !out_locals.empty())
            check_out_write(e);
        if (!is_cpp && !this_locals.empty())
            forget_this_locals(e);
        if (!is_cpp && !refs.empty())
            check_invalidation(e);
        if (!is_cpp && !ordered.count(&e))
        {
            std::string bad;
            check_eval_order(e, bad);
            if (!bad.empty())
                error(pos_of(e),
                    "'" + bad + "' changes and is used again in one expression: put the change in its own statement");
        }
        if (auto* un = std::get_if<UnaryExpr>(&e.v))
        {
            check_cast(*un);
            if (!un->postfix && un->op == "await" && !is_cpp)
            {
                if (!scopes.empty())
                    error(un->pos, "'await' is only valid inside an 'async' method (a lambda cannot await yet)");
                else if (!in_async)
                    error(un->pos, "'await' is only valid inside an 'async' method");
                else
                    for (const auto& r : refs)
                        error(un->pos, r.second.view
                                ? "the view '" + r.first + "' is live across 'await': the elements can end before the "
                                  "task continues. Copy the elements, or put the view in a block that ends before the await"
                                : "the 'ref' '" + r.first + "' is live across 'await': the target can end before the task "
                                  "continues. Copy the value, or put the ref in a block that ends before the await");
            }
        }
        if (auto* as = std::get_if<BinaryExpr>(&e.v); as && as->op == "=" && as->rhs)
            arg_names.insert(as->rhs.get());
        // A view borrow keeps the place of its source: a new value would need a new borrow record.
        if (auto* as = std::get_if<BinaryExpr>(&e.v); as && is_assign_op(as->op) && as->lhs && !is_cpp)
            if (const auto* n = std::get_if<NameExpr>(&as->lhs->v); n && n->parts.size() == 1)
                if (auto it = refs.find(n->parts[0]); it != refs.end() && it->second.view)
                    error(as->pos != 0 ? as->pos : n->pos,
                        "the view '" + n->parts[0] + "' of a named owner cannot take a new value; declare a new view");
        if (auto* c = std::get_if<CallExpr>(&e.v))
        {
            if (!is_cpp)
                check_named_cast(*c);
            callee_names.insert(c->callee.get());
            for (const ExprP& a : c->args)
                arg_names.insert(a.get());
        }
        else if (auto* nm = std::get_if<NameExpr>(&e.v))
        {
            // 5.3: the script takes the address of a script function.
            if (nm->parts.size() == 1 && nm->template_args.empty() && fn_names.count(nm->parts[0])
                && !locals.count(nm->parts[0]) && !field_names.count(nm->parts[0]) && !callee_names.count(&e)
                && !arg_names.count(&e))
                error(nm->pos, method_group_error(nm->parts[0]));
        }
        else if (auto* l = std::get_if<LambdaExpr>(&e.v))
        {
            lambda(*l);
        }
    }

    // The lambda captures by value. A captured borrowed pointer or reference would outlive the call.
    void lambda(const LambdaExpr& l)
    {
        std::set<std::string> used, declared;
        for (const Param& p : l.params)
            declared.insert(p.name);
        auto fe = [&](const Expr& e)
        {
            if (auto* n = std::get_if<NameExpr>(&e.v))
                if (!n->parts.empty())
                    used.insert(n->parts[0]);
            if (auto* inner = std::get_if<LambdaExpr>(&e.v))
                for (const Param& p : inner->params)
                    declared.insert(p.name);
        };
        auto fs = [&](const Stmt& s)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&s.v))
            {
                declared.insert(d->name);
                declared.insert(d->names.begin(), d->names.end());
            }
            if (auto* fo = std::get_if<ForOfStmt>(&s.v))
            {
                declared.insert(fo->name);
                declared.insert(fo->names.begin(), fo->names.end());
            }
        };
        make_walker(fe, fs).block(l.body);
        for (const std::string& n : used)
            if (!declared.count(n) && !is_cpp && refs.count(n) && refs.at(n).view)
                error(l.pos, "the lambda captures the view '" + n
                                 + "'. The closure can outlive the elements. Copy the elements before the lambda");
            else if (!declared.count(n) && !is_cpp && (refs.count(n) || ref_params.count(n)))
                error(l.pos, "the lambda captures the 'ref' '" + n
                                 + "'. The closure can outlive the target. Copy the value before the lambda, or "
                                   "capture a handle 'T'");
            else if (!declared.count(n) && borrowed.count(n))
                borrowed_finding(l.pos, "the lambda captures '" + n + "', a borrowed pointer or reference. "
                             "A closure cannot keep it. Copy the value or use a handle");
        // The parameters and the locals of the body live only to the end of the lambda.
        scopes.push_back({locals, local_types, borrowed});
        for (const Param& p : l.params)
        {
            record_local(p.name, p.type, p.weak);
            if (is_borrowed_type(p.type))
                add_borrowed(p.name);
        }
    }

    // The walker calls this after the body of a lambda.
    void lambda_end()
    {
        if (scopes.empty())
            return;
        Scope& sc = scopes.back();
        locals = std::move(sc.locals);
        local_types = std::move(sc.local_types);
        borrowed = std::move(sc.borrowed);
        scopes.pop_back();
    }

    // True when the type holds a raw native pointer: "T*", or a template argument "T*" at any depth
    // ("std::vector<T*>", "std::map<K, T*>"). A "const char*" is the text of a literal. An intrusive
    // handle is a counted handle. A function type is not a stored pointer.
    bool holds_raw_pointer(const std::string& type) const
    {
        const std::string t = trim(type);
        if (t.empty() || t.find('(') != std::string::npos || t.find("::*") != std::string::npos)
            return false;
        std::string base;
        if (t.back() == '*' && is_borrowed_form(t, base))
        {
            if (base == "char")
                return false;
            const TypeRule rule = types.lookup(base);
            if (rule.kind == Kind::Handle && !rule.intrusive_add.empty() && !types.is_script_class(base))
                return false;
            return true;
        }
        for (const std::string& arg : template_args(t))
            if (holds_raw_pointer(arg))
                return true;
        return false;
    }

    // True when the text has the identifier "name". A comment and a string literal do not count.
    static bool text_uses_name(const std::string& text, const std::string& name)
    {
        const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        for (size_t i = 0; i < text.size();)
        {
            const char c = text[i];
            if (c == '/' && i + 1 < text.size() && text[i + 1] == '/')
            {
                while (i < text.size() && text[i] != '\n')
                    ++i;
            }
            else if (c == '/' && i + 1 < text.size() && text[i + 1] == '*')
            {
                const size_t e = text.find("*/", i + 2);
                i = e == std::string::npos ? text.size() : e + 2;
            }
            else if (c == '"' || c == '\'')
            {
                for (++i; i < text.size() && text[i] != c; ++i)
                    if (text[i] == '\\')
                        ++i;
                ++i;
            }
            else if (word(c))
            {
                size_t e = i;
                while (e < text.size() && word(text[e]))
                    ++e;
                if (text.compare(i, e - i, name) == 0 && e - i == name.size())
                    return true;
                i = e;
            }
            else
            {
                ++i;
            }
        }
        return false;
    }

    // True when the destructor body uses the field: "name" or "this.name".
    static bool dtor_uses(const Method& d, const std::string& name)
    {
        if (d.raw)
            return text_uses_name(d.raw_body, name);
        bool used = false;
        auto fe = [&](const Expr& e)
        {
            if (const auto* n = std::get_if<NameExpr>(&e.v))
            {
                if (!n->parts.empty() && n->parts[0] == name)
                    used = true;
                if (n->parts.size() > 1 && n->parts[0] == "this" && n->parts[1] == name)
                    used = true;
            }
            else if (const auto* m = std::get_if<MemberExpr>(&e.v))
            {
                if (m->name == name && m->obj && std::holds_alternative<ThisExpr>(m->obj->v))
                    used = true;
            }
        };
        auto fs = [&](const Stmt&) {};
        make_walker(fe, fs).block(d.body);
        return used;
    }

    // A field with a raw pointer, or a template with a raw pointer argument, needs a destructor that
    // uses the field. So the user handles the pointer and frees it when needed.
    void check_pointer_fields_in_dtor()
    {
        if (!cd.foreign_unit.empty() || cd.iface_parent)
            return;
        if (cd.is_value && cd.dtors.empty())
            return;
        for (const Field& f : cd.fields)
        {
            // A pointer to a value type is an error of the storage rule already.
            if (!holds_raw_pointer(f.type) || types.is_value_pointer(f.type))
                continue;
            // The hidden field of an auto property "T P { get; set; }" has the name "__p_P".
            const std::string name = f.name.rfind("__p_", 0) == 0 ? f.name.substr(4) : f.name;
            const std::string kind = cd.is_value ? "struct" : "class";
            if (cd.dtors.empty())
            {
                error(f.pos,
                    "the field '" + name + "' holds a raw pointer, but the " + kind + " '" + cd.key_name()
                        + "' has no destructor. Add a destructor that deletes the pointer, sets it to null or "
                          "passes it on");
                continue;
            }
            bool used = false;
            for (const Method& d : cd.dtors)
                used = used || dtor_uses(d, name);
            if (!used)
                error(f.pos,
                    "the field '" + name + "' holds a raw pointer, but the destructor of the " + kind + " '"
                        + cd.key_name()
                        + "' does not use it. Delete the pointer, set it to null or pass it on in the destructor");
        }
    }

    // The names and types of the fields that the class sees.
    void collect_fields()
    {
        for (const auto& [name, fp] : visible(cd).fields)
        {
            const Field& f = *fp;
            field_names.insert(f.name);
            field_types[f.name] = f.type;
            if (is_fixed_tree(f.type_tree))
                fixed_fields.insert("this." + f.name);
            if (f.weak)
                weak_fields.insert(f.name);
        }
    }

    void run()
    {
        // A field and a method with one name collide in the state struct (a ".hot" script only).
        // A method that overrides a native virtual has no other check of this name.
        if (!is_cpp)
            for (const Field& f : cd.fields)
                for (const Method& m : cd.methods)
                    if (m.name == f.name)
                        diag.add(f.pos, map, "the field '" + f.name + "' has the name of a method of the class");
        for (const Method& m : cd.methods)
            if (!m.overrides_virtual)
                fn_names.insert(m.name);
        collect_fields();

        for (const Field& f : cd.fields)
        {
            std::string weak_base;
            if (f.weak && is_borrowed_form(f.type, weak_base) && is_single_pointer(f.type)
                && !types.checked_ptr_storage(f.type).empty())
                error(f.pos, "a pointer field is already a weak reference: remove '[weak]'");
            else
                check_storage(f.type, f.pos, "a field");
            // A reload cancels a suspended task of the old code, so a field keeps a dead task (async.md).
            if (!is_cpp && (mentions_task_type(f.type) || mentions_task_type(f.script_type)))
                error(f.pos, "a 'Task' field is not supported: hold the task in a local variable or in a host object");
            // A reload moves a field that does not copy. A ".cpp" field is the C++ of the user.
            if (!is_cpp && cd.is_value)
                check_copyable(f.type, f.pos);
            if (!is_cpp && has_view_word(f.type) && !(f.init && std::holds_alternative<StringExpr>(f.init->v)))
                error(f.pos, "a view ('Span<T>' or 'std.string_view') cannot be stored in a field or a container: it can "
                             "outlive its source. Use std.vector<T> or std.string");
            if (f.init)
            {
                locals.clear();
                borrowed.clear();
                local_types.clear();
                refs.clear();
                auto fe = [&](const Expr& e) { on_expr(e); };
                auto fs = [&](const Stmt& s) { on_stmt(s); };
                auto w = make_walker(fe, fs);
                install_walk_hooks(w);
                w.expr(*f.init);
            }
        }
        // A static method has the same checks as a method.
        for (const std::vector<Method>* list : {&cd.methods, &cd.statics})
            for (const Method& m : *list)
            {
                check_async(m);
                for (const Param& p : m.params)
                {
                    script_pointer(p.type, m.pos);
                    ref_storage(param_inner(p), m.pos);
                }
                // A "ref" return type is valid. The type after it is a stored type.
                ref_storage(is_ref_return_text(m.ret) ? strip_ref_return_word(m.ret) : m.ret, m.pos);
                // An override keeps the native signature. The script cannot change its return type.
                if (!m.overrides_virtual && !m.ret.empty())
                {
                    // The hidden field of an auto property reports the type, so skip the getter.
                    const bool getter = m.name.rfind("get_", 0) == 0 && field_names.count("__p_" + m.name.substr(4));
                    if (!getter && !(is_ref_ret(m) && !is_cpp) && !is_ptr_ret(m))
                        check_storage(m.ret, m.pos, "a return value");
                }
                check_ref_return_decl(m);
                body(m);
            }
        for (const Ctor& c : cd.ctors)
        {
            for (const Param& p : c.params)
            {
                script_pointer(p.type, c.pos);
                ref_storage(param_inner(p), c.pos);
            }
            body(c.params, c.body);
            if (!is_cpp && cd.foreign_unit.empty())
                check_out_params(c.params, c.body, c.body.end_pos ? c.body.end_pos : c.pos,
                    [&](uint32_t pos, const std::string& msg) { error(pos, msg); });
        }
        for (const Method& d : cd.dtors)
            body(d);
        check_pointer_fields_in_dtor();
    }
};

} // namespace

void check_class(const ClassDef& cd, const TypeModel& types, const LineMap& map, Diagnostics& diag,
    bool strict_borrowed, bool is_cpp, bool std_below_20, const std::vector<ClassDef>* classes,
    const NativeMethodFacts* facts, const ModuleFacts* module)
{
    Checker c{cd, types, map, diag, strict_borrowed, is_cpp, std_below_20};
    c.classes = classes;
    c.facts = facts;
    c.module = module;
    if (!is_cpp)
    {
        c.fill_facts();
        c.check_readonly();
    }
    c.run();
    if (!is_cpp)
        check_unsafe_gates(cd, types, map, diag);
}

bool cxx_std_below_20(const std::string& std_name)
{
    // "c++17", "gnu++14", "c++1z", "c++2b": the text after "++" says the year.
    const size_t p = std_name.find("++");
    if (p == std::string::npos)
        return false;
    const std::string v = std_name.substr(p + 2);
    for (const char* old : {"98", "03", "0x", "11", "14", "1y", "17", "1z"})
        if (v == old)
            return true;
    return false;
}

namespace
{

// True when the type text is a bare script class: a value object box. A struct,
// an interface, a handle "$C" and any other text are not. A reference is not bare. A "const" prefix is allowed.
bool is_box_type(const TypeModel& types, const std::string& type)
{
    std::string t = trim(type);
    if (starts_with(t, "const "))
        t = trim(t.substr(6));
    return !t.empty() && t[0] != '$' && !types.value_storage(t).empty();
}

// A local, field or foreach variable of a bare handle class is a value too: "T a;" builds the object.
bool is_object_type(const TypeModel& types, const std::string& type)
{
    return is_box_type(types, type) || types.is_handle_value(type);
}

// The type of a reference without the "const" and the "&": "const C&" gives "C".
std::string referent_type(const std::string& type)
{
    std::string t = trim(type);
    while (!t.empty() && t.back() == '&')
        t = trim(t.substr(0, t.size() - 1));
    if (starts_with(t, "const "))
        t = trim(t.substr(6));
    return t;
}

// The rules for one box use of a script class. "what" names the construct, for example "field
// 'f'". "needs_ctor" is true for a declaration without an initializer: C must have a constructor
// with no parameters (a field default runs "new C()").
struct ValueUseChecker
{
    const std::vector<ClassDef>& classes;
    const TypeModel& types;
    const LineMap& map;
    Diagnostics& diag;

    const ClassDef* find(const std::string& name) const
    {
        for (const ClassDef& c : classes)
            if (c.name == name)
                return &c;
        return nullptr;
    }

    // True when the class can be built with no argument: it has no constructor, or one whose
    // parameters all have a default value.
    static bool has_default_ctor(const ClassDef& c)
    {
        if (c.ctors.empty())
            return true;
        for (const Ctor& k : c.ctors)
        {
            bool all_default = true;
            for (const Param& p : k.params)
                all_default = all_default && p.def;
            if (all_default)
                return true;
        }
        return false;
    }

    void use(const std::string& type, uint32_t pos, const std::string& what, bool needs_ctor)
    {
        if (!is_object_type(types, type))
            return;
        const std::string t = referent_type(type);
        const ClassDef* c = find(t);
        const std::string n = c ? t : types.value_object_class(t).empty() ? t : types.value_object_class(t);
        if (needs_ctor && (c ? !has_default_ctor(*c) : types.no_default_ctor(n)))
            diag.add(pos, map,
                "a value of the class '" + n + "' in " + what
                    + " has no initializer, so the class needs a constructor with no parameters. Add one, or write an "
                      "initializer");
    }

    // HOT-159: "Value<C>" of a class with a native base is a value object: it has one place for its life.
    bool value_object(const std::string& type) const { return !types.value_object_shell(referent_type(type)).empty(); }

    // "[weak] T" of a bare handle class: the value owns the object, so a weak reference needs the handle "$T".
    void weak_value(const std::string& type, bool weak, uint32_t pos)
    {
        if (weak && types.is_handle_value(type))
            diag.add(pos, map, "a weak reference needs a handle: write 'Weak<" + trim(type) + ">'");
    }

    void locals(const BlockStmt& body)
    {
        auto fe = [&](const Expr& x)
        {
            if (const auto* l = std::get_if<LambdaExpr>(&x.v))
                params(l->params, l->pos);
        };
        auto fs = [&](const Stmt& s)
        {
            const auto* d = std::get_if<VarDeclStmt>(&s.v);
            if (d)
            {
                weak_value(d->type, d->weak, d->pos);
            }
            if (d && d->value)
                use(d->type, d->pos, "local '" + d->name + "'", d->init == nullptr);
            const auto* fo = std::get_if<ForOfStmt>(&s.v);
            if (fo && fo->value)
                use(fo->type, fo->pos, "foreach variable '" + fo->name + "'", false);
        };
        make_walker(fe, fs).block(body);
    }

    // A "ref" or "out" parameter of a box type: the box has no reference form. An "in" parameter is the plain form.
    void params(const std::vector<Param>& ps, uint32_t pos)
    {
        for (const Param& p : ps)
        {
            weak_value(p.type, p.weak, pos);
            if (p.value && p.mode != ParamMode::In && value_object(p.type))
            {
                const std::string c = types.value_object_class(referent_type(p.type));
                diag.add(pos, map,
                    "'Value<" + c + ">' cannot be a parameter by value: write 'in Value<" + c + ">' or 'ref " + c + "'");
            }
            else if (p.value)
                use(p.type, pos, "parameter '" + p.name + "'", false);
            else if (p.mode != ParamMode::Plain && p.mode != ParamMode::ByVal && p.mode != ParamMode::In && !p.weak
                && is_box_type(types, referent_type(p.type)))
                diag.add(pos, map,
                    "a reference to a value of a class is not supported; write "
                        + types.value_object_class(referent_type(p.type)));
        }
    }

    void ref_storage(const std::string& type, uint32_t pos)
    {
        if (has_ref_word(type))
            diag.add(pos, map, kRefStorageError);
    }

    void run()
    {
        for (const ClassDef& cd : classes)
        {
            for (const Property& p : cd.props)
                ref_storage(p.type, p.pos);
            for (const Field& f : cd.fields)
            {
                ref_storage(f.type, f.pos);
                weak_value(f.type, f.weak, f.pos);
                const TypeRef& ft = f.type_tree;
                // "C" of a value object tree, else empty. A native class has the tree "hot::Value<C>".
                auto value_class = [&](const TypeRef& t) -> std::string
                {
                    if (t.kind != TypeRef::Kind::Name || t.handle)
                        return {};
                    if (t.path == std::vector<std::string>{"hot", "Value"} && t.args.size() == 1)
                        return type_name(t.args[0]);
                    return value_object(type_name(t)) ? type_name(t) : std::string();
                };
                if (const std::string c = value_class(ft); !c.empty()
                    && std::any_of(ft.marks.begin(), ft.marks.end(), [](const TypeRef::Mark& m) { return m.fixed(); }))
                    diag.add(f.pos, map, "a fixed array of 'Value<" + c + ">' cannot be a field: the state block "
                        "moves at a reload, and a value object must not move. Write std.vector<Value<" + c + ">>");
                // Only a heap container keeps a value object in place when the state block moves (HOT-159).
                auto inline_values = [&](const TypeRef& t, auto& self) -> void
                {
                    static const std::set<std::string> heap = {"vector", "deque", "list", "forward_list", "map", "unordered_map"};
                    // A handle template ("RefP<C>", "Weak<C>") holds the class, not a value object.
                    const bool on_heap = (t.path.size() == 2 && (t.path[0] == "std" || t.path[0] == "eastl") && heap.count(t.path[1]))
                        || (!t.path.empty() && types.is_handle_template(t.path.back()));
                    for (const TypeRef& a : t.args)
                    {
                        if (const std::string c = value_class(a); !on_heap && a.marks.empty() && !c.empty())
                        {
                            std::string n;
                            for (const std::string& p : t.path)
                                n += (n.empty() ? "" : ".") + p;
                            diag.add(f.pos, map, "'" + n + "' holds 'Value<" + c + ">' in the field: the state block moves "
                                "at a reload, and a value object must not move. Use a heap container, for example std.vector");
                        }
                        self(a, self);
                    }
                };
                inline_values(ft, inline_values);
                if (!f.value)
                    continue;
                if (cd.is_value)
                {
                    const std::string c = types.value_object_class(f.type); // "Value<C>" of a native class: "C"
                    const std::string fix = script_type_text(c.empty() ? trim(f.type) : c) + " " + f.name;
                    diag.add(f.pos, map,
                        cd.name == kModuleClassName
                            ? "a module variable cannot hold a value of a class; write " + fix
                            : "the field '" + f.name + "' of the struct '" + cd.name
                                + "' cannot hold a value of a class; write " + fix);
                }
                else
                    use(f.type, f.pos, "field '" + f.name + "'", !f.has_init);
            }
            for (const std::vector<Method>* list : {&cd.methods, &cd.statics})
                for (const Method& m : *list)
                {
                    params(m.params, m.pos);
                    if (m.ret_value && value_object(m.ret))
                        diag.add(m.pos, map, "'Value<" + types.value_object_class(referent_type(m.ret)) + ">' cannot be a result: a value object cannot move");
                    else if (m.ret_value)
                        use(m.ret, m.pos, "the return type of '" + m.name + "'", false);
                    locals(m.body);
                }
            for (const Ctor& c : cd.ctors)
            {
                params(c.params, c.pos);
                locals(c.body);
            }
            for (const Method& d : cd.dtors)
                locals(d.body);
        }
    }
};

// Sets the flag of a box use on each declaration of the script whose type is a bare script class.
struct ValueResolver
{
    const TypeModel& types;

    // A "ref" or "out" parameter and a weak parameter get no flag. An "in" parameter of a box
    // type is the plain form: the parser wrote "const C&", and the type becomes "C". The box
    // parameter is a reference to the object.
    void params_of(Param& p)
    {
        if (p.mode == ParamMode::In && !p.weak && is_box_type(types, referent_type(p.type)))
        {
            p.type = referent_type(p.type);
            p.value = true;
            return;
        }
        const bool plain = p.mode == ParamMode::Plain || p.mode == ParamMode::ByVal;
        p.value = plain && !p.weak && is_box_type(types, p.type);
    }

    void fn_types(Method& m)
    {
        for (Param& p : m.params)
            params_of(p);
        m.ret_value = is_box_type(types, m.ret);
    }

    void locals(BlockStmt& body)
    {
        // The walker reads the tree as const. This pass owns the tree and sets the flags.
        auto fe = [&](const Expr& x)
        {
            if (const auto* l = std::get_if<LambdaExpr>(&x.v))
                for (Param& p : const_cast<LambdaExpr*>(l)->params)
                    params_of(p);
        };
        auto fs = [&](const Stmt& s)
        {
            auto* d = std::get_if<VarDeclStmt>(&const_cast<Stmt&>(s).v);
            if (d && !d->weak && !d->is_ref && d->names.empty() && is_object_type(types, d->type))
            {
                d->value = true;
                // MIGRATION-TEMP: remove after migration (rule "handle_value_init")
                if (!d->init && d->name_pos && types.is_handle_value(d->type))
                    add_migrate_mark_resolved(MigrateMarkKind::HandleValueInit, d->name_pos, d->name);
            }
            auto* fo = std::get_if<ForOfStmt>(&const_cast<Stmt&>(s).v);
            if (fo && !fo->is_ref && fo->names.empty() && is_box_type(types, fo->type))
                fo->value = true;
        };
        make_walker(fe, fs).block(body);
    }

    void run(ClassDef& cd)
    {
        for (Field& f : cd.fields)
        {
            f.value = !f.weak && is_object_type(types, f.type);
            // MIGRATION-TEMP: remove after migration (rule "handle_value_init")
            if (f.value && !f.has_init && !f.init && types.is_handle_value(f.type))
                add_migrate_mark_resolved(MigrateMarkKind::HandleValueInit, f.pos, f.name);
        }
        for (std::vector<Method>* list : {&cd.methods, &cd.statics})
            for (Method& m : *list)
            {
                fn_types(m);
                locals(m.body);
            }
        for (Ctor& c : cd.ctors)
        {
            for (Param& p : c.params)
                params_of(p);
            locals(c.body);
        }
        for (Method& d : cd.dtors)
            locals(d.body);
    }

    void run(InterfaceDef& d)
    {
        for (Method& m : d.methods)
            fn_types(m);
    }
};

} // namespace

void resolve_value_uses(ClassDef& cd, const TypeModel& types)
{
    ValueResolver{types}.run(cd);
}

void resolve_value_uses(InterfaceDef& d, const TypeModel& types)
{
    ValueResolver{types}.run(d);
}

void check_value_uses(const std::vector<ClassDef>& classes, const TypeModel& types, const LineMap& map, Diagnostics& diag)
{
    ValueUseChecker{classes, types, map, diag}.run();
}

void check_ctors(const ClassDef& cd, const LineMap& map, Diagnostics& diag)
{
    std::set<std::string> members; // the names that a base argument cannot use
    for (const Field& f : cd.fields)
        members.insert(f.name);
    for (const Method& m : cd.methods)
        members.insert(m.written_name());
    for (const Property& p : cd.props)
        members.insert(p.name);
    if (cd.dtors.size() > 1)
        diag.add(cd.dtors[1].pos, map, "class '" + cd.name + "' has more than one destructor");
    // Overloads (S20a): C++ picks one by the argument types. Two overloads need other types.
    std::set<std::vector<std::string>> sigs;
    for (const Ctor& c : cd.ctors)
    {
        std::vector<std::string> sig;
        // "int" and "int&" are not two overloads: a call with a variable is ambiguous. A handle
        // "Bar", "Bar&" and "const Bar&" all lower to "const std::shared_ptr<Bar>&" (a redefinition).
        for (const Param& p : c.params)
        {
            std::string t = trim(p.type);
            if (t.size() > 1 && t.back() == '&' && t[t.size() - 2] != '&')
                t = trim(t.substr(0, t.size() - 1));
            if (starts_with(t, "const "))
                t = trim(t.substr(6));
            sig.push_back(t);
        }
        if (!sigs.insert(sig).second)
            diag.add(c.pos, map, "class '" + cd.name + "' has two constructors with the same parameter types");
    }
    for (const Ctor& c : cd.ctors)
    {
        std::set<std::string> params;
        for (const Param& p : c.params)
        {
            if (!params.insert(p.name).second)
                diag.add(c.pos, map, "constructor parameter '" + p.name + "' is declared twice");
        }
        if (c.base_args.empty() && std::all_of(c.base_inits.begin(), c.base_inits.end(),
                [](const Ctor::BaseInit& b) { return b.exprs.empty(); }))
            continue;
        const std::string rule = "the arguments of 'base(...)' may use the constructor parameters only";
        std::set<std::pair<uint32_t, std::string>> seen;
        auto bad = [&](uint32_t pos, const std::string& what)
        {
            if (seen.insert({pos, what}).second)
                diag.add(pos, map, what + ": " + rule);
        };
        auto fe = [&](const Expr& e)
        {
            if (auto* t = std::get_if<ThisExpr>(&e.v))
                bad(t->pos, "'this' is not allowed");
            else if (auto* sp = std::get_if<BaseExpr>(&e.v))
                bad(sp->pos, "'base' is not allowed");
            else if (auto* l = std::get_if<LambdaExpr>(&e.v))
                bad(l->pos, "a lambda is not allowed");
            else if (auto* n = std::get_if<NameExpr>(&e.v))
            {
                if (!n->parts.empty() && !params.count(n->parts[0]) && members.count(n->parts[0]))
                    bad(n->pos, "'" + n->parts[0] + "' is a member of the class");
            }
        };
        auto fs = [](const Stmt&) {};
        auto w = make_walker(fe, fs);
        for (const ExprP& a : c.base_args)
            w.expr(a);
        for (const Ctor::BaseInit& b : c.base_inits)
            for (const ExprP& a : b.exprs)
                w.expr(a);
    }
}

namespace
{
// A call by the identifier of an operator ("a.op_add(b)"). The script writes "a + b". The check does
// not know the type of the object: any member call with such a name is an error. "syms" holds the
// symbols that the own class defines: only these have the call "op_add(b)" with no object.
auto operator_call_check(std::set<std::string> syms, const LineMap& map, Diagnostics& diag)
{
    return [syms = std::move(syms), &map, &diag](const Expr& e)
    {
        const auto* c = std::get_if<CallExpr>(&e.v);
        if (!c || !c->callee)
            return;
        std::string name;
        uint32_t pos = c->pos;
        if (const auto* me = std::get_if<MemberExpr>(&c->callee->v))
        {
            name = me->name;
            pos = me->name_pos;
        }
        else if (const auto* ne = std::get_if<NameExpr>(&c->callee->v))
        {
            if (ne->parts.size() > 1)
                name = ne->parts.back();
            else if (!ne->parts.empty() && syms.count(op_symbol(ne->parts[0])))
                name = ne->parts[0];
            if (ne->last_pos)
                pos = ne->last_pos;
        }
        const std::string sym = op_symbol(name);
        if (!sym.empty())
        {
            const bool binary = is_binary_op_ident(name) || is_compare_op_ident(name);
            const std::string use = binary ? "write 'a " + sym + " b'"
                : name == "op_index"       ? "write 'a[i]'"
                                           : "write '" + sym + "a'";
            diag.add(pos, map, "'" + name + "' is an operator; " + use);
        }
    };
}

// True when the field type is stored in the object and a write through "f[i]" or "f.g" changes the
// object: a C array or a standard container. A handle, a box or a struct field is not known here.
bool field_holds_elements(const Field& f)
{
    const std::string& t = f.script_type.empty() ? f.type : f.script_type;
    if (t.find('$') != std::string::npos || t.find('*') != std::string::npos)
        return false;
    if (t.size() >= 2 && t.back() == ']' && std::isdigit(static_cast<unsigned char>(t[t.size() - 2])))
        return true;
    for (const char* p : {"std::vector<", "std::array<", "std::map<", "std::unordered_map<", "std::string"})
        if (t.rfind(p, 0) == 0)
            return true;
    return false;
}

// True when the body of "m", or the body of a function of the class that it calls, writes a field.
bool writes_field(const ClassDef& cd, const Method& m, std::set<const Method*>& seen)
{
    if (!seen.insert(&m).second)
        return false;
    const DirectWrites w = direct_writes(m);
    for (const auto& [name, exact] : w.roots)
        for (const Field& f : cd.fields)
            if (f.name == name && (exact || field_holds_elements(f)))
                return true;
    for (const std::string& call : w.calls)
        for (const Method& c : cd.methods)
            if (c.op.empty() && c.name == call && writes_field(cd, c, seen))
                return true;
    return false;
}
} // namespace

void check_operators(const ClassDef& cd, const LineMap& map, Diagnostics& diag)
{
    std::set<std::string> syms;
    for (const Method& m : cd.methods)
        if (!m.op.empty())
            syms.insert(m.op);
    static const std::set<std::string> compound = {"+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>="};
    for (const Method& m : cd.methods)
    {
        if (m.op.empty())
        {
            // The identifier of an operator is the name of the member in the generated code.
            if (const std::string sym = op_symbol(m.name); !sym.empty())
                diag.add(m.pos, map, "'" + m.name + "' is reserved for an operator; write 'operator" + sym + "'");
            continue;
        }
        const std::string& sym = m.op;
        const std::string head = "operator '" + sym + "'";
        const size_t n = m.params.size();
        // The symbol: only the operators of the table are allowed.
        if (!op_ident(sym, 0) && !op_ident(sym, 1))
        {
            if (sym == "!=")
                diag.add(m.pos, map, head + " is generated from 'operator=='; remove it");
            else if (compound.count(sym))
                diag.add(m.pos, map,
                    head + " is generated from 'operator" + sym.substr(0, sym.size() - 1) + "'; remove it");
            else
                diag.add(m.pos, map, head + " cannot be declared in a script");
            continue;
        }
        // The parameter count.
        const bool unary_only = sym == "!" || sym == "~";
        const bool both = sym == "+" || sym == "-";
        if (unary_only && n != 0)
            diag.add(m.pos, map, head + " takes no parameter");
        else if (both && n > 1)
            diag.add(m.pos, map, head + " takes no parameter or one parameter");
        else if (!unary_only && !both && n != 1)
            diag.add(m.pos, map, head + " takes one parameter");
        // The return type.
        if (sym == "==" || sym == "<" || sym == ">" || sym == "<=" || sym == ">=")
        {
            if (m.ret != "bool")
                diag.add(m.pos, map, head + " must return bool");
        }
        else if (m.ret.empty() || m.ret == "void")
        {
            diag.add(m.pos, map, head + " cannot return void");
        }
        // The generated member of a compare or of an operator with a value return is const. It
        // casts the const away to call the function, so a write to a field is wrong for an object
        // that is const. A "ref" return gives a non-const member: it can write.
        if (!m.ret.empty() && (is_compare_op_ident(m.name) || !(m.ret.compare(0, 4, "ref ") == 0 || is_ref_type(m.ret))))
        {
            std::set<const Method*> seen;
            if (writes_field(cd, m, seen))
                diag.add(m.pos, map, head + " cannot change the object; return a new value instead");
        }
        // The ordering pair: C# rule.
        static const std::pair<const char*, const char*> pairs[] = {{"<", ">"}, {">", "<"}, {"<=", ">="}, {">=", "<="}};
        for (const auto& pr : pairs)
            if (sym == pr.first && !syms.count(pr.second))
                diag.add(m.pos, map, head + " needs 'operator" + pr.second + "'");
    }
    auto fe = operator_call_check(syms, map, diag);
    auto fs = [](const Stmt&) {};
    auto w = make_walker(fe, fs);
    for (const Field& f : cd.fields)
        w.expr(f.init);
    for (const Method& m : cd.methods)
        w.block(m.body);
    for (const Method& d : cd.dtors)
        w.block(d.body);
    for (const Ctor& c : cd.ctors)
    {
        w.block(c.body);
        for (const ExprP& a : c.base_args)
            w.expr(a);
        for (const Ctor::BaseInit& b : c.base_inits)
            for (const ExprP& a : b.exprs)
                w.expr(a);
    }
    for (const Property& p : cd.props)
    {
        w.expr(p.init);
        if (p.get_body)
            w.block(*p.get_body);
        if (p.set_body)
            w.block(*p.set_body);
    }
}

void check_named_casts_outside_bodies(const ast::Script& sc, const LineMap& map, Diagnostics& diag)
{
    if (sc.is_cpp)
        return;
    std::set<std::pair<uint32_t, std::string>> seen;
    auto report = [&](uint32_t pos, const std::string& msg)
    {
        if (seen.insert({pos, msg}).second)
            diag.add(pos, map, msg);
    };
    auto params = [&](const std::vector<Param>& ps)
    {
        for (const Param& p : ps)
            if (p.def)
                check_default_casts(p.def->expr, report);
    };
    auto methods = [&](const std::vector<Method>& ms)
    {
        for (const Method& m : ms)
            params(m.params);
    };
    for (const ClassDef& cd : sc.classes)
    {
        methods(cd.methods);
        methods(cd.statics);
        for (const Ctor& c : cd.ctors)
        {
            params(c.params);
            for (const ExprP& a : c.base_args)
                check_default_casts(a, report);
        }
        for (const Field& f : cd.consts)
            check_default_casts(f.init, report);
    }
    for (const InterfaceDef& i : sc.interfaces)
        methods(i.methods);
    methods(sc.fns);
    methods(sc.var_hooks);
    for (const Field& f : sc.consts)
        check_default_casts(f.init, report);
    for (const EnumDef& en : sc.enums)
        for (const Enumerator& it : en.items)
            check_default_casts(it.value, report);
    for (const StaticAssert& a : sc.static_asserts)
        for (const ExprP& e : a.args)
            check_default_casts(e, report);
}

const ClassDef* attribute_struct(const ast::Script& sc, const std::string& name)
{
    for (const ClassDef& cd : sc.classes)
        if (cd.is_attribute_struct && cd.name == name)
            return &cd;
    return nullptr;
}

static const EnumDef* attr_field_enum(const ast::Script& sc, const Field& f)
{
    const TypeRef& t = f.type_tree;
    if (t.kind != TypeRef::Kind::Name || t.path.empty() || t.has_args || !t.marks.empty() || t.handle)
        return nullptr;
    for (const EnumDef& en : sc.enums)
        if (en.name == t.path.back())
            return &en;
    return nullptr;
}

// The kind of value that a field of an attribute holds (design 15:78), or 0 for a bad type:
// 'n' a number, 'b' bool, 's' string, 'e' an enum.
static char attr_field_kind(const ast::Script& sc, const Field& f)
{
    const TypeRef& t = f.type_tree;
    if (t.kind != TypeRef::Kind::Name || t.path.empty() || !t.words.empty() || t.has_args || !t.marks.empty()
        || t.handle)
        return 0;
    if (t.path.size() == 2 && t.path[0] == "std" && t.path[1] == "string")
        return 's';
    if (t.path.size() != 1)
        return attr_field_enum(sc, f) ? 'e' : 0;
    if (t.path[0] == "bool")
        return 'b';
    if (t.path[0] == "string")
        return 's';
    if (builtin_cpp_name(t.path[0]))
        return 'n';
    for (const BuiltinType& b : builtin_types()) // an earlier pass can give the C++ name
        if (t.path[0] == b.cpp)
            return 'n';
    return attr_field_enum(sc, f) ? 'e' : 0;
}

// The kind of a constant argument ('n', 'b', 's', 'e' as above), or 0 when it is not a constant.
// "en" gets the enum of an enum member.
static char attr_arg_kind(const ast::Script& sc, const Expr& e, const EnumDef** en)
{
    if (std::holds_alternative<NumberExpr>(e.v) || std::holds_alternative<CharExpr>(e.v))
        return 'n';
    if (auto* u = std::get_if<UnaryExpr>(&e.v); u && !u->postfix && u->op == "-" && u->operand)
        return std::holds_alternative<NumberExpr>(u->operand->v) ? 'n' : 0;
    if (std::holds_alternative<StringExpr>(e.v))
        return 's';
    auto* nm = std::get_if<NameExpr>(&e.v);
    if (!nm || !nm->template_args.empty())
        return 0;
    if (nm->parts.size() == 1 && (nm->parts[0] == "true" || nm->parts[0] == "false"))
        return 'b';
    if (nm->parts.size() == 2)
        for (const EnumDef& d : sc.enums)
            if (d.name == nm->parts[0])
                for (const Enumerator& it : d.items)
                    if (it.name == nm->parts[1])
                        return *en = &d, 'e';
    return 0;
}

std::vector<AttrValue> attr_values(const ClassDef& a, const AttrUse& u)
{
    std::vector<AttrValue> out;
    for (const Field& f : a.fields)
        out.push_back({&f, nullptr});
    size_t next = 0;
    for (const ExprP& arg : u.args)
    {
        const auto* b = arg ? std::get_if<BinaryExpr>(&arg->v) : nullptr;
        const auto* lhs = b && b->op == "=" && b->lhs ? std::get_if<NameExpr>(&b->lhs->v) : nullptr;
        if (lhs && lhs->parts.size() == 1)
        {
            for (AttrValue& v : out)
                if (v.field->name == lhs->parts[0])
                    v.arg = b->rhs.get();
        }
        else if (next < out.size())
            out[next++].arg = arg.get();
    }
    return out;
}

void check_user_attributes(const ast::Script& sc, const LineMap& map, Diagnostics& diag)
{
    // The arguments: constants that convert to the fields, in order, then "Name = value".
    auto value = [&](const ClassDef& a, const Field& f, const Expr& e)
    {
        const EnumDef* en = nullptr;
        const char k = attr_arg_kind(sc, e, &en);
        const char want = attr_field_kind(sc, f);
        if (!k)
            diag.add(pos_of(e), map,
                "the value of the attribute field '" + a.name + "." + f.name
                    + "' must be a constant: a number, 'true', 'false', a text literal or an enum member");
        else if (want && (k != want || (k == 'e' && en != attr_field_enum(sc, f))))
            diag.add(pos_of(e), map,
                "the value does not convert to the type '" + form_text(f.type_tree) + "' of the attribute field '" + a.name + "." + f.name + "'");
    };
    // An attribute is constant data (design 15:15, 15:75): it has no code.
    for (const ClassDef& a : sc.classes)
        if (a.is_attribute_struct && a.foreign_unit.empty())
        {
            for (const Ctor& c : a.ctors)
                diag.add(c.pos ? c.pos : a.pos, map,
                    "the attribute '" + a.name + "' has a constructor: an attribute holds constants only; give the values as 'Name = value'");
            for (const auto* ms : {&a.methods, &a.statics})
                for (const Method& m : *ms)
                    diag.add(m.pos ? m.pos : a.pos, map,
                        "the attribute '" + a.name + "' has the method '" + m.name + "': an attribute holds constants only");
        }
    for (const ClassDef& a : sc.classes)
        if (a.is_attribute_struct && a.foreign_unit.empty())
            for (const Field& f : a.fields)
            {
                if (!attr_field_kind(sc, f))
                    diag.add(f.pos, map,
                        "the field '" + a.name + "." + f.name
                            + "' of an attribute must have a number, 'bool', enum or 'std.string' type");
                else if (f.init)
                    value(a, f, *f.init);
            }
    auto uses = [&](const std::vector<AttrUse>& us, const std::string& target)
    {
        std::set<std::string> seen;
        for (const AttrUse& u : us)
        {
            const ClassDef* a = attribute_struct(sc, u.name);
            if (a && find_cpp_attr(u.name))
            {
                diag.add(u.pos, map,
                    "the attribute '" + u.name
                        + "' is ambiguous: it names a C++ attribute and a script attribute; rename the script attribute");
                continue;
            }
            if (!a)
            {
                diag.add(u.pos, map,
                    "unknown attribute '" + u.name + "' on '" + target + "': declare it as 'struct " + u.name
                        + " : Attribute'");
                continue;
            }
            if (!seen.insert(u.name).second)
                diag.add(u.pos, map,
                    "the attribute '" + u.name + "' is on '" + target
                        + "' two times: a type has one attribute of each attribute type");
            size_t positional = 0;
            bool named = false;
            std::set<std::string> given;
            for (const ExprP& arg : u.args)
            {
                if (!arg)
                    continue;
                const auto* b = std::get_if<BinaryExpr>(&arg->v);
                const auto* lhs = b && b->op == "=" && b->lhs ? std::get_if<NameExpr>(&b->lhs->v) : nullptr;
                if (lhs && lhs->parts.size() == 1)
                {
                    named = true;
                    const Field* f = nullptr;
                    for (const Field& x : a->fields)
                        if (x.name == lhs->parts[0])
                            f = &x;
                    if (!f)
                        diag.add(lhs->pos, map, "the attribute '" + u.name + "' has no field '" + lhs->parts[0] + "'");
                    else if (!given.insert(f->name).second)
                        diag.add(lhs->pos, map, "the attribute field '" + u.name + "." + f->name + "' has two values");
                    else if (b->rhs)
                        value(*a, *f, *b->rhs);
                    continue;
                }
                if (named)
                {
                    diag.add(pos_of(*arg), map, "a value without a name cannot follow 'Name = value'");
                    continue;
                }
                if (positional >= a->fields.size())
                {
                    diag.add(pos_of(*arg), map,
                        "the attribute '" + u.name + "' has " + std::to_string(a->fields.size())
                            + " fields: the value has no field");
                    continue;
                }
                const Field& f = a->fields[positional++];
                given.insert(f.name);
                value(*a, f, *arg);
            }
        }
    };
    for (const ClassDef& cd : sc.classes)
    {
        if (!cd.foreign_unit.empty())
            continue;
        uses(cd.uses, cd.name);
    }
    for (const EnumDef& en : sc.enums)
        uses(en.uses, en.name);
}

void check_operator_vars(const std::vector<ast::Field>& vars, const LineMap& map, Diagnostics& diag)
{
    auto fe = operator_call_check({}, map, diag);
    auto fs = [](const Stmt&) {};
    auto w = make_walker(fe, fs);
    for (const Field& f : vars)
        w.expr(f.init);
}

void check_base_ctor_access(const ClassDef& cd, const ClassDef& parent, const LineMap& map, Diagnostics& diag)
{
    if (parent.ctors.empty())
        return; // a public default constructor
    // A private constructor of the parent is for the parent only. A protected one is for
    // the subclass. The candidates are the constructors with this number of arguments.
    auto check = [&](size_t n, uint32_t pos)
    {
        bool any = false, usable = false;
        for (const Ctor& c : parent.ctors)
        {
            size_t required = 0;
            for (const Param& p : c.params)
                if (!p.def)
                    ++required;
            if (n < required || n > c.params.size())
                continue;
            any = true;
            usable = usable || c.access != Access::Private;
        }
        if (any && !usable)
            diag.add(pos, map, "the constructor is private in '" + parent.name + "'");
    };
    if (cd.ctors.empty())
    {
        check(0, cd.pos);
        return;
    }
    for (const Ctor& c : cd.ctors)
    {
        if (c.has_base_call)
            check(c.raw ? c.raw_base_argc : c.base_args.size(), c.base_pos);
        else
            check(0, c.pos);
    }
}

namespace
{

// The name at the root of an access path: "p", "p.x" (NameExpr with parts), "(p).x[1]".
const std::string* root_name(const Expr& e)
{
    if (auto* n = std::get_if<NameExpr>(&e.v))
        return n->parts.empty() ? nullptr : &n->parts[0];
    if (auto* m = std::get_if<MemberExpr>(&e.v))
        return root_name(*m->obj);
    if (auto* ix = std::get_if<IndexExpr>(&e.v))
        return root_name(*ix->obj);
    if (auto* p = std::get_if<ParenExpr>(&e.v))
        return root_name(*p->inner);
    if (auto* u = std::get_if<UnaryExpr>(&e.v); u && is_bang(*u))
        return root_name(*u->operand);
    return nullptr;
}

// True when the expression is exactly the name (maybe in parentheses).
bool is_exactly(const Expr& e, const std::string& name)
{
    if (auto* n = std::get_if<NameExpr>(&e.v))
        return n->parts.size() == 1 && n->parts[0] == name;
    if (auto* p = std::get_if<ParenExpr>(&e.v))
        return is_exactly(*p->inner, name);
    if (auto* u = std::get_if<UnaryExpr>(&e.v); u && is_bang(*u))
        return is_exactly(*u->operand, name);
    return false;
}

} // namespace

namespace
{

// The name of the script function that a call names: "G(...)" or "this.G(...)". Else empty.
std::string script_callee(const CallExpr& c, const std::set<std::string>& locals)
{
    if (auto* n = std::get_if<NameExpr>(&c.callee->v))
        if (n->parts.size() == 1 && n->template_args.empty() && !locals.count(n->parts[0]))
            return n->parts[0];
    if (auto* m = std::get_if<MemberExpr>(&c.callee->v))
        if (std::holds_alternative<ThisExpr>(m->obj->v))
            return m->name;
    return {};
}

// The names that a function declares: the parameters and the locals of the body.
// "lambda_params" false leaves out the parameters of lambdas: the name can be a field in another scope.
std::set<std::string> declared_names(const std::vector<Param>& params, const BlockStmt& body, bool lambda_params = true)
{
    std::set<std::string> out;
    for (const Param& p : params)
        out.insert(p.name);
    auto fe = [&](const Expr& e)
    {
        if (auto* l = std::get_if<LambdaExpr>(&e.v); l && lambda_params)
            for (const Param& p : l->params)
                out.insert(p.name);
    };
    auto fs = [&](const Stmt& s)
    {
        if (auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            out.insert(d->name);
            out.insert(d->names.begin(), d->names.end());
        }
        else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
        {
            out.insert(fo->name);
            out.insert(fo->names.begin(), fo->names.end());
        }
        else if (auto* tr = std::get_if<TryStmt>(&s.v))
            for (const CatchClause& c : tr->catches)
                out.insert(c.name);
    };
    make_walker(fe, fs).block(body);
    return out;
}

std::set<std::string> declared_names(const Method& m)
{
    return declared_names(m.params, m.body);
}

// True when a value of the type "param" can be a part of a field of the type "field": the same
// type, a template argument (for example an element of a std::vector), or a field of a script
// struct, value object or handle. "seen" stops a recursive type. A native aggregate stays closed.
bool can_alias(const ParamContext& ctx, const std::string& param, const std::string& field, std::set<std::string>& seen)
{
    // "C" and "$C" are the same type here: a recorded module variable has the type as written (HOT-174).
    auto bare = [](std::string s)
    {
        s.erase(std::remove(s.begin(), s.end(), '$'), s.end());
        return trim(s);
    };
    const std::string p = bare(param);
    std::string f = bare(field);
    if (!f.empty() && f[0] == '~') // a weak field owns nothing: only the field itself can be the argument
        return p == trim(f.substr(1));
    if (p == f)
        return true;
    // "T?" and "T[N]" hold a T.
    while (!f.empty() && (f.back() == '?' || f.back() == ']'))
    {
        f = trim(f.substr(0, f.back() == '?' ? f.size() - 1 : f.rfind('[')));
        if (p == f)
            return true;
    }
    for (const std::string& a : template_args(f))
        if (can_alias(ctx, param, a, seen))
            return true;
    if (ctx.class_fields && seen.insert(f).second)
        for (const std::string& t : ctx.class_fields(f))
            if (can_alias(ctx, param, t, seen))
                return true;
    return false;
}

// The member that an access path writes through an object that is not "this": "a.m", "a.b.m",
// "a.m[1]". Gives the name of the member or null.
const std::string* foreign_member(const Expr& e)
{
    if (auto* n = std::get_if<NameExpr>(&e.v))
        return n->parts.size() >= 2 ? &n->parts.back() : nullptr;
    if (auto* m = std::get_if<MemberExpr>(&e.v))
        return std::holds_alternative<ThisExpr>(m->obj->v) ? nullptr : &m->name;
    if (auto* ix = std::get_if<IndexExpr>(&e.v))
        return foreign_member(*ix->obj);
    if (auto* p = std::get_if<ParenExpr>(&e.v))
        return foreign_member(*p->inner);
    if (auto* u = std::get_if<UnaryExpr>(&e.v); u && is_bang(*u))
        return foreign_member(*u->operand);
    return nullptr;
}

struct ParamAnalysis
{
    const ParamContext& ctx;
    std::set<std::pair<const void*, std::string>> visiting; // stops a cycle of calls

    static void merge(ParamUse& use, const ParamUse& sub)
    {
        use.stored = use.stored || sub.stored;
        use.mutated = use.mutated || sub.mutated || sub.rebound;
    }

    // The parameter is the argument "i" of a call that is not a script function of the class
    // (S25). The call can go to a local lambda, to a method of a script handle or to a native
    // function. The analysis follows the parameter into the callee. When it cannot, the
    // parameter counts as stored: the body takes a copy.
    void call_arg(ParamUse& use, const CallExpr& c, size_t i, const std::map<std::string, const LambdaExpr*>& lambdas,
        const std::set<std::string>& declared)
    {
        if (auto* n = std::get_if<NameExpr>(&c.callee->v))
        {
            if (n->parts.size() == 1 && declared.count(n->parts[0]))
            {
                auto it = lambdas.find(n->parts[0]);
                if (it != lambdas.end() && i < it->second->params.size() && !is_ref_type(it->second->params[i].type))
                {
                    const LambdaExpr* l = it->second;
                    merge(use, run_fn(l, l->params, l->body, l->params[i].name, nullptr));
                    return;
                }
                if (it != lambdas.end() && i < it->second->params.size())
                { // a "T&" parameter
                    use.mutated = use.rebound = true;
                    return;
                }
                use.stored = true; // a callable value that the analysis cannot see
                return;
            }
        }
        const CallTarget* t = ctx.call_target ? ctx.call_target(c) : nullptr;
        if (t && t->script && ctx.for_class)
        {
            // A call on a script handle: the declared method gives the mode and the body.
            const ParamContext& other = ctx.for_class(*t->script);
            const Method* tm = other.script_fn ? other.script_fn(t->name) : nullptr;
            if (tm)
            {
                if (i >= tm->params.size())
                    return;
                if (is_ref_type(tm->params[i].script_type.empty() ? tm->params[i].type : tm->params[i].script_type))
                {
                    use.mutated = use.rebound = true; // a "T&" parameter: the callee can write it
                    return;
                }
                if (tm->is_virtual || tm->is_override || tm->is_abstract)
                { // an override can do more: be careful
                    use.stored = true;
                    return;
                }
                ParamAnalysis sub{other, visiting};
                merge(use, sub.run(*tm, tm->params[i].name));
                return;
            }
        }
        if (t && !t->native.empty() && ctx.native_arg)
        {
            const char k = ctx.native_arg(t->native, i, c.args.size());
            if (k == 'c')
                return; // "const T&": no change and no store
            use.stored = true;
            if (k == 'm')
                use.mutated = true;
            return;
        }
        use.stored = true; // the callee is not known
    }

    // The callee copies its plain parameter before it writes it: the writes do not reach our parameter (HOT-171).
    // An override has its own body, so only a function that no override replaces counts.
    bool callee_copies(const Method& gm, const Param& gp, const ParamUse& sub) const
    {
        return ctx.value_copy && gp.mode == ParamMode::Plain && !gp.weak && !gm.is_virtual && !gm.is_override
            && !gm.is_abstract && !gm.overrides_virtual && (sub.mutated || sub.aliased)
            && ctx.value_copy(gp.script_type.empty() ? gp.type : gp.script_type);
    }

    // The use of a parameter of a script function. The lowering changes the body of a class
    // after its analysis, so the memo has the result of a class that is done (S25).
    ParamUse run(const Method& m, const std::string& name)
    {
        if (ctx.memo)
        {
            auto it = ctx.memo->find({&m, name});
            if (it != ctx.memo->end())
                return it->second;
        }
        return run_fn(&m, m.params, m.body, name, &m);
    }

    // The own script function G when the only use of "name" is one argument of the one call "G(.., name, ..)"
    // of the body, outside a loop and a lambda, and G copies that parameter at its start. The writes of
    // that call then cannot reach "name": the value is copied before them, and no use comes after
    // them (HOT-178). Empty otherwise.
    std::string sole_pass(const BlockStmt& body, const std::string& name, const std::set<std::string>& declared)
    {
        size_t uses = 0;
        std::map<std::string, size_t> calls;
        const CallExpr* hit = nullptr;
        const Expr* hit_expr = nullptr;
        size_t hit_arg = 0;
        std::set<const Expr*> nested; // the expressions in a loop or a lambda
        auto mark = [&](const Expr& x) { nested.insert(&x); };
        auto none = [](const Stmt&) {};
        auto fe = [&](const Expr& e)
        {
            if (auto* n = std::get_if<NameExpr>(&e.v); n && !n->parts.empty() && n->parts[0] == name)
                ++uses;
            if (auto* l = std::get_if<LambdaExpr>(&e.v))
                make_walker(mark, none).block(l->body);
            if (auto* c = std::get_if<CallExpr>(&e.v))
            {
                const std::string g = ctx.script_fn ? script_callee(*c, declared) : std::string();
                ++calls[g];
                for (size_t i = 0; i < c->args.size(); ++i)
                    if (c->args[i] && is_exactly(*c->args[i], name))
                    {
                        hit = g.empty() ? nullptr : c;
                        hit_expr = &e;
                        hit_arg = i;
                    }
            }
        };
        auto fs = [&](const Stmt& s)
        {
            if (std::holds_alternative<WhileStmt>(s.v) || std::holds_alternative<DoWhileStmt>(s.v)
                || std::holds_alternative<ForStmt>(s.v) || std::holds_alternative<ForOfStmt>(s.v))
                make_walker(mark, none).stmt(s);
        };
        make_walker(fe, fs).block(body);
        if (uses != 1 || !hit || nested.count(hit_expr))
            return {};
        const std::string g = script_callee(*hit, declared);
        const Method* gm = ctx.script_fn(g);
        // An import has no body here: its copy comes from the facts of its own unit, not from ours.
        if (!gm || gm->body.stmts.empty() || calls[g] != 1 || hit_arg >= gm->params.size())
            return {};
        const Param& gp = gm->params[hit_arg];
        if (is_ref_type(gp.script_type.empty() ? gp.type : gp.script_type) || !callee_copies(*gm, gp, run(*gm, gp.name)))
            return {};
        return g;
    }

    // The use of the parameter "name" in a function body. "m" is the method, or null for a
    // lambda. A lambda gets no alias check: the method that holds it has the check (S25).
    ParamUse run_fn(const void* key, const std::vector<Param>& params, const BlockStmt& body, const std::string& name,
        const Method* m)
    {
        ParamUse use;
        if (!visiting.insert({key, name}).second)
            return use; // a recursive call adds nothing new
        std::string ptype;
        for (const Param& p : params)
            if (p.name == name)
                ptype = p.script_type.empty() ? p.type : p.script_type;
        // The local lambdas by name: a call "f(p)" of one follows the parameter into the lambda.
        std::map<std::string, const LambdaExpr*> lambdas;
        {
            auto le = [](const Expr&) {};
            auto ls = [&](const Stmt& s)
            {
                if (auto* d = std::get_if<VarDeclStmt>(&s.v))
                    if (d->init)
                        if (auto* l = std::get_if<LambdaExpr>(&d->init->v))
                            lambdas[d->name] = l;
            };
            make_walker(le, ls).block(body);
        }
        const std::set<std::string> declared = declared_names(params, body);
        auto rooted = [&](const ExprP& e)
        {
            if (!e)
                return false;
            const std::string* r = root_name(*e);
            return r && *r == name;
        };
        // "p.M()" of a const native member function does not change "p".
        auto const_call = [&](const std::string& method)
        { return ctx.const_method && !ptype.empty() && ctx.const_method(ptype, method); };
        auto fe = [&](const Expr& e)
        {
            if (auto* b = std::get_if<BinaryExpr>(&e.v))
            {
                if (!is_assign_op(b->op))
                    return;
                if (rooted(b->lhs))
                    use.mutated = true;
                if (b->lhs && is_exactly(*b->lhs, name))
                    use.rebound = true;
                if (b->op == "=" && b->rhs && is_exactly(*b->rhs, name))
                    use.stored = true;
            }
            else if (auto* u = std::get_if<UnaryExpr>(&e.v))
            {
                if ((u->op == "++" || u->op == "--") && rooted(u->operand))
                {
                    use.mutated = true;
                    if (is_exactly(*u->operand, name))
                        use.rebound = true;
                }
            }
            else if (auto* c = std::get_if<CallExpr>(&e.v))
            {
                // "p.M()": a member function can change the object, unless it is const.
                if (auto* n = std::get_if<NameExpr>(&c->callee->v))
                {
                    if (n->parts.size() >= 2 && n->parts[0] == name
                        && !(n->parts.size() == 2 && const_call(n->parts[1])))
                        use.mutated = true;
                }
                else if (auto* mm = std::get_if<MemberExpr>(&c->callee->v))
                {
                    if (rooted(mm->obj) && !(is_exactly(*mm->obj, name) && const_call(mm->name)))
                        use.mutated = true;
                }
                // "G(p)" of a script function G: the use of the parameter of G counts (S20b).
                const std::string g = ctx.script_fn ? script_callee(*c, {name}) : std::string();
                const Method* gm = g.empty() ? nullptr : ctx.script_fn(g);
                for (size_t i = 0; i < c->args.size(); ++i)
                {
                    if (!c->args[i] || !is_exactly(*c->args[i], name))
                        continue;
                    if (gm)
                    {
                        if (i >= gm->params.size())
                            continue;
                        const Param& gp = gm->params[i];
                        if (is_ref_type(gp.script_type.empty() ? gp.type : gp.script_type))
                            use.mutated = use.rebound = true; // a "T&" parameter: the callee can write it
                        else if (const ParamUse sub = run(*gm, gp.name); !callee_copies(*gm, gp, sub))
                            merge(use, sub);
                        continue;
                    }
                    call_arg(use, *c, i, lambdas, declared);
                }
            }
            else if (auto* nw = std::get_if<NewExpr>(&e.v))
            {
                for (const ExprP& a : nw->args)
                    if (a && is_exactly(*a, name))
                        use.stored = true;
            }
            else if (auto* l = std::get_if<LambdaExpr>(&e.v))
            {
                auto inner_e = [&](const Expr& x)
                {
                    if (auto* n = std::get_if<NameExpr>(&x.v))
                        if (!n->parts.empty() && n->parts[0] == name)
                            use.stored = true;
                };
                auto inner_s = [](const Stmt&) {};
                make_walker(inner_e, inner_s).block(l->body);
            }
        };
        auto fs = [&](const Stmt& s)
        {
            if (auto* r = std::get_if<ReturnStmt>(&s.v))
                if (r->expr && is_exactly(*r->expr, name))
                    use.stored = true;
            // "T& r = p;" and "ref r = p;" bind a writable alias to the parameter.
            if (auto* d = std::get_if<VarDeclStmt>(&s.v))
                if (d->init && (is_ref_type(d->type) || d->is_ref)
                    && rooted(d->init))
                {
                    use.mutated = true;
                    if (is_exactly(*d->init, name))
                        use.rebound = true;
                }
            // "foreach (ref e in p)" binds a writable alias to an element of the parameter.
            if (auto* fo = std::get_if<ForOfStmt>(&s.v))
                if (fo->is_ref && rooted(fo->range))
                    use.mutated = true;
        };
        make_walker(fe, fs).block(body);
        // The same for the writes of the calls of the function, from the recorded facts (HOT-174).
        if (m && !ptype.empty() && ctx.writes)
            for (const std::string& t : *ctx.writes(*m))
                if (std::set<std::string> types; can_alias(ctx, ptype, t, types))
                    use.aliased = true;
        if (use.aliased && !use.mutated && m && ctx.writes_without)
            if (const std::string g = sole_pass(body, name, declared); !g.empty())
                if (const auto rest = ctx.writes_without(*m, g))
                {
                    use.aliased = false;
                    for (const std::string& t : *rest)
                        if (std::set<std::string> types; can_alias(ctx, ptype, t, types))
                            use.aliased = true;
                }
        visiting.erase({key, name});
        return use;
    }
};

} // namespace

ParamUse analyze_param_use(const Method& m, const std::string& name, const ParamContext& ctx)
{
    ParamAnalysis a{ctx, {}};
    const ParamUse use = a.run_fn(&m, m.params, m.body, name, &m);
    if (ctx.memo)
        (*ctx.memo)[{&m, name}] = use;
    return use;
}

// ------------------------------------------------------------------ function facts
namespace
{
// The written name that is not a local: "f", "f.x", "this.f.x", "f[1]". Gives the name or null.
const std::string* written_root(const Expr& e, const std::set<std::string>& locals)
{
    if (auto* n = std::get_if<NameExpr>(&e.v))
        return n->parts.empty() || locals.count(n->parts[0]) ? nullptr : &n->parts[0];
    if (auto* m = std::get_if<MemberExpr>(&e.v))
        return std::holds_alternative<ThisExpr>(m->obj->v) || std::holds_alternative<BaseExpr>(m->obj->v)
            ? &m->name
            : written_root(*m->obj, locals);
    if (auto* ix = std::get_if<IndexExpr>(&e.v))
        return written_root(*ix->obj, locals);
    if (auto* p = std::get_if<ParenExpr>(&e.v))
        return written_root(*p->inner, locals);
    // A pointer to the field or a deref of it can write the field (HOT-179).
    if (auto* u = std::get_if<UnaryExpr>(&e.v); u && (is_bang(*u) || (!u->postfix && (u->op == "&" || u->op == "*"))))
        return written_root(*u->operand, locals);
    return nullptr;
}

// The name of the function whose call result is the base of "e": "F()", "F().x", "F()[1]". Else null.
const std::string* call_root(const Expr& e)
{
    if (auto* c = std::get_if<CallExpr>(&e.v))
    {
        if (auto* n = std::get_if<NameExpr>(&c->callee->v))
            return n->parts.empty() ? nullptr : &n->parts.back();
        if (auto* m = std::get_if<MemberExpr>(&c->callee->v))
            return m->bare.empty() ? &m->name : &m->bare;
        return nullptr;
    }
    if (auto* m = std::get_if<MemberExpr>(&e.v))
        return call_root(*m->obj);
    if (auto* ix = std::get_if<IndexExpr>(&e.v))
        return call_root(*ix->obj);
    if (auto* p = std::get_if<ParenExpr>(&e.v))
        return call_root(*p->inner);
    return nullptr;
}
} // namespace

FnFacts collect_fn_facts(const std::vector<Param>& params, const BlockStmt& body, bool ref_return)
{
    FnFacts f;
    // A lambda parameter can have the name of a field in another scope: it does not hide a write (HOT-174).
    const std::set<std::string> locals = declared_names(params, body, false);
    for (size_t i = 0; i < params.size(); ++i)
        if (params[i].mode == ParamMode::Ref || params[i].mode == ParamMode::Out)
            f.refs.insert(i);
    auto pass = [&](const std::string& callee, const std::vector<ExprP>& args)
    {
        for (size_t i = 0; i < args.size(); ++i)
        {
            if (!args[i])
                continue;
            const std::string* r = written_root(*args[i], locals);
            const std::string* g = foreign_member(*args[i]);
            if (r || g)
                f.ref_args.emplace(callee, i, r ? *r : "", g ? *g : "");
        }
    };
    auto write = [&](const ExprP& e)
    {
        if (!e)
            return;
        if (const std::string* r = written_root(*e, locals))
        {
            f.own.insert(*r);
            // A direct write of a property runs the setter.
            auto* n = std::get_if<NameExpr>(&e->v);
            auto* m = std::get_if<MemberExpr>(&e->v);
            if ((n && n->parts.size() == 1) || (m && std::holds_alternative<ThisExpr>(m->obj->v)))
                f.calls_own.insert("set_" + *r);
        }
        if (const std::string* g = foreign_member(*e))
        {
            f.foreign.insert(*g);
            f.calls_any.insert("set_" + *g);
        }
        if (const std::string* c = call_root(*e))
            f.ref_calls.insert(*c);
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
            if (u->op == "++" || u->op == "--" || (!u->postfix && u->op == "&"))
                write(u->operand);
        }
        else if (auto* ne = std::get_if<NewExpr>(&e.v))
        {
            std::string cls = ne->type.substr(0, ne->type.find('<'));
            cls = cls.substr(cls.find_last_of(":.") + 1); // npos + 1 is 0
            f.calls_any.insert(cls);
            pass(cls, ne->args);
        }
        else if (auto* c = std::get_if<CallExpr>(&e.v))
        {
            if (auto* n = std::get_if<NameExpr>(&c->callee->v))
            {
                if (n->parts.size() == 1 && !locals.count(n->parts[0]))
                {
                    f.calls_own.insert(n->parts[0]); // also "F<T>()"
                    pass(n->parts[0], c->args);
                }
                else if (n->parts.size() >= 2)
                {
                    pass(n->parts.back(), c->args);
                    if (n->parts.size() == 2 && !locals.count(n->parts[0]))
                        f.own_calls.emplace(n->parts[0], n->parts[1]);
                    else if (!locals.count(n->parts[0]))
                        f.own.insert(n->parts[0]);
                    if (n->parts.size() >= 3)
                        f.foreign.insert(n->parts[n->parts.size() - 2]);
                    f.calls_any.insert(n->parts.back());
                }
            }
            else if (auto* mm = std::get_if<MemberExpr>(&c->callee->v))
            {
                const std::string& name = mm->bare.empty() ? mm->name : mm->bare;
                pass(name, c->args);
                if (std::holds_alternative<ThisExpr>(mm->obj->v))
                    f.calls_own.insert(name);
                else
                {
                    if (const std::string* c = call_root(*mm->obj))
                        f.ref_calls.insert(*c);
                    const auto* on = std::get_if<NameExpr>(&mm->obj->v);
                    const auto* om = std::get_if<MemberExpr>(&mm->obj->v);
                    if (on && on->parts.size() == 1 && !locals.count(on->parts[0]))
                        f.own_calls.emplace(on->parts[0], name);
                    else if (om && std::holds_alternative<ThisExpr>(om->obj->v))
                        f.own_calls.emplace(om->name, name);
                    else if (const std::string* r = written_root(*mm->obj, locals))
                        f.own.insert(*r);
                    if (const std::string* g = foreign_member(*mm->obj))
                        f.foreign.insert(*g);
                    f.calls_any.insert(name);
                }
            }
        }
    };
    auto fs = [&](const Stmt& s)
    {
        if (auto* rs = std::get_if<ReturnStmt>(&s.v); rs && ref_return && rs->expr)
        {
            if (const std::string* r = written_root(*rs->expr, locals))
                f.ref_ret.insert(*r);
            if (const std::string* g = foreign_member(*rs->expr))
                f.ref_ret_members.insert(*g);
            // "return Inner();": the result of Inner is the result of this function.
            if (const std::string* c = call_root(*rs->expr))
                f.ref_calls.insert(*c);
        }
        // A "ref" local or a "ref" loop variable can write its source.
        if (auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            if (d->is_ref && !d->is_out)
                write(d->init);
        }
        else if (auto* fo = std::get_if<ForOfStmt>(&s.v))
        {
            if (fo->is_ref && !fo->is_out)
                write(fo->range);
        }
    };
    make_walker(fe, fs).block(body);
    return f;
}

std::string fn_facts_text(const FnFacts& f)
{
    std::string out;
    for (const std::set<std::string>* s : {&f.own, &f.foreign, &f.calls_own, &f.calls_any})
    {
        for (const std::string& n : *s)
            out += n + ',';
        out += ';';
    }
    for (size_t i : f.refs)
        out += std::to_string(i) + ',';
    out += ';';
    for (const auto& [callee, i, root, member] : f.ref_args)
        out += callee + ',' + std::to_string(i) + ',' + root + ',' + member + ';';
    if (!f.own_calls.empty())
    {
        out += "#o";
        for (const auto& [root, method] : f.own_calls)
            out += root + '.' + method + ',';
    }
    // One marker for each set: the same names in two sets give two texts.
    const std::pair<const char*, const std::set<std::string>*> extra[] = {
        {"#r", &f.ref_ret}, {"#m", &f.ref_ret_members}, {"#c", &f.ref_calls}};
    for (const auto& [marker, s] : extra)
        if (!s->empty())
        {
            out += marker;
            for (const std::string& n : *s)
                out += n + ',';
        }
    return out;
}

// ------------------------------------------------------------------ native type queries
namespace
{

bool is_ident_char(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The type of an expression for the probe. "cpp" is a C++ type text that libclang can read.
// "script" is a script class (the type of "this", or a type that the script declares).
struct QType
{
    std::string cpp;
    const ClassDef* script = nullptr;
    bool known() const { return script || !cpp.empty(); }
};

struct QueryCollector
{
    Script& sc;
    std::map<std::string, const ClassDef*> classes;
    std::set<std::string> script_names; // the script classes and the script enums
    NativeQueries out;

    const ClassDef* cls = nullptr;
    bool allow_this = true;
    std::set<std::string> locals = {};
    std::map<std::string, QType> env = {};
    std::map<std::string, std::string> value_params = {}; // name to the type: the parameters for "methods"
    bool borrow_body = false; // the body in progress has a "ref" or "out" local or "foreach" variable
    // A body of a class has a borrow, or a method is "readonly": the checks read the calls of each body then.
    bool class_borrows = false;
    std::map<std::string, std::string> fact_keys = {}; // a local: container_fact_key of its type
    std::set<std::string> param_names = {}; // the by-value parameters of the body in progress

    // True when the type text names a script class or a script enum.
    bool mentions_script(const std::string& t) const
    {
        for (size_t i = 0; i < t.size();)
        {
            if (!is_ident_char(t[i]))
            {
                ++i;
                continue;
            }
            size_t j = i;
            while (j < t.size() && is_ident_char(t[j]))
                ++j;
            const bool scoped = i >= 2 && t.compare(i - 2, 2, "::") == 0;
            if (!scoped && script_names.count(t.substr(i, j - i)))
                return true;
            i = j;
        }
        return false;
    }

    const ClassDef* parent_of(const ClassDef& c) const
    {
        auto it = classes.find(c.base);
        return c.base.empty() || it == classes.end() || it->second == &c ? nullptr : it->second;
    }

    // The native base of the root of a script class. Empty: none.
    std::string native_root(const ClassDef& c) const
    {
        const ClassDef* d = &c;
        for (int depth = 0; parent_of(*d) && depth < 64; ++depth)
            d = parent_of(*d);
        return d->base.empty() || classes.count(d->base) ? std::string() : d->base;
    }

    // The type of a declaration as the script writes it.
    QType of_text(const std::string& type) const
    {
        QType q;
        std::string t = trim(type);
        if (!t.empty() && t[0] == '$')
            t = trim(t.substr(1)); // "$C" is the handle of the class "C"
        std::string base = t;
        if (t.empty())
            return q;
        is_borrowed_form(t, base);
        auto it = classes.find(trim(base));
        if (it != classes.end())
        {
            q.script = it->second;
            return q;
        }
        if (!mentions_script(t))
            q.cpp = t;
        return q;
    }

    template <class FieldT> static const std::string& stype(const FieldT& f)
    {
        return f.script_type.empty() ? f.type : f.script_type;
    }

    // The member "name" of an object of the type "obj" (not a call).
    QType member(const QType& obj, const std::string& name) const
    {
        if (obj.script)
        {
            int depth = 0;
            for (const ClassDef* d = obj.script; d && depth < 64; d = parent_of(*d), ++depth)
            {
                for (const Field& f : d->fields)
                    if (f.name == name)
                        return of_text(stype(f));
                for (const Property& p : d->props)
                    if (p.name == name)
                        return of_text(stype(p));
            }
            const std::string nb = native_root(*obj.script);
            return nb.empty() ? QType{} : QType{"decltype(std::declval<" + nb + "&>()." + name + ")"};
        }
        if (obj.cpp.empty())
            return {};
        return QType{"decltype(std::declval<hotc_obj<" + obj.cpp + ">&>()." + name + ")"};
    }

    // The result of a call of the member function "name" of an object of the type "obj".
    QType method(const QType& obj, const std::string& name) const
    {
        if (obj.script)
        {
            int depth = 0;
            for (const ClassDef* d = obj.script; d && depth < 64; d = parent_of(*d), ++depth)
                for (const Method& m : d->methods)
                    if (m.written_name() == name && !m.overrides_virtual)
                        return of_text(m.script_ret.empty() ? m.ret : m.script_ret);
            const std::string nb = native_root(*obj.script);
            return nb.empty() ? QType{} : QType{"decltype(hotc_ret_f(&" + nb + "::" + name + "))"};
        }
        if (obj.cpp.empty())
            return {};
        return QType{"decltype(hotc_ret_f(&hotc_obj<" + obj.cpp + ">::" + name + "))"};
    }

    // The type of a bare name: a local, a field of the class or a module variable.
    QType name_type(const std::string& n) const
    {
        if (locals.count(n))
        {
            auto it = env.find(n);
            return it == env.end() ? QType{} : it->second;
        }
        if (cls && allow_this)
        {
            QType self;
            self.script = cls;
            QType f = member(self, n);
            if (f.script || (!f.cpp.empty() && f.cpp.rfind("decltype", 0) != 0))
                return f;
        }
        for (const std::vector<Field>* list : {&sc.vars, &sc.consts})
            for (const Field& v : *list)
                if (v.name == n)
                    return of_text(stype(v));
        return {};
    }

    // A scope chain "A.B.c": a static member or a name in a namespace. Gives "A::B::c" or empty.
    std::string scope_text(const std::vector<std::string>& parts, size_t n) const
    {
        if (n == 0 || script_names.count(parts[0]))
            return {};
        std::string r;
        for (size_t i = 0; i < n; ++i)
            r += (i ? "::" : "") + parts[i];
        return r;
    }

    bool is_head_value(const std::string& n) const { return locals.count(n) || name_type(n).known(); }

    QType type_of(const Expr& e) const
    {
        if (std::holds_alternative<ThisExpr>(e.v))
        {
            QType q;
            q.script = allow_this ? cls : nullptr;
            return q;
        }
        if (auto* p = std::get_if<ParenExpr>(&e.v))
            return type_of(*p->inner);
        if (auto* u = std::get_if<UnaryExpr>(&e.v); u && is_bang(*u))
            return type_of(*u->operand);
        if (auto* aw = std::get_if<UnaryExpr>(&e.v); aw && !aw->postfix && aw->op == "await" && aw->operand)
        { // "await" of a "Task<T>" gives T
            const std::string v = task_value_type(type_of(*aw->operand).cpp);
            return v.empty() ? QType{} : QType{v};
        }
        if (auto* n = std::get_if<NameExpr>(&e.v))
        {
            if (n->parts.empty() || !n->template_args.empty())
                return {};
            if (n->parts.size() == 1)
                return name_type(n->parts[0]);
            if (is_head_value(n->parts[0]))
            {
                QType q = name_type(n->parts[0]);
                for (size_t i = 1; i < n->parts.size() && q.known(); ++i)
                    q = member(q, n->parts[i]);
                return q;
            }
            const std::string s = scope_text(n->parts, n->parts.size());
            return s.empty() ? QType{} : QType{"decltype(" + s + ")"};
        }
        if (auto* m = std::get_if<MemberExpr>(&e.v))
        {
            if (m->name.empty() || std::holds_alternative<BaseExpr>(m->obj->v))
                return {};
            return member(type_of(*m->obj), m->name);
        }
        if (auto* c = std::get_if<CallExpr>(&e.v))
        {
            if (auto* n = std::get_if<NameExpr>(&c->callee->v))
            {
                if (n->parts.empty() || !n->template_args.empty())
                    return {};
                if (n->parts.size() == 1)
                {
                    const std::string& f = n->parts[0];
                    if (locals.count(f))
                        return {};
                    if (cls)
                    {
                        QType self;
                        self.script = cls;
                        int depth = 0;
                        for (const ClassDef* d = cls; d && depth < 64; d = parent_of(*d), ++depth)
                            for (const Method& m : d->methods)
                                if (m.written_name() == f && !m.overrides_virtual)
                                    return method(self, f);
                    }
                    return script_names.count(f) ? QType{} : QType{"decltype(hotc_ret_f(&" + f + "))"};
                }
                if (is_head_value(n->parts[0]))
                {
                    QType q = name_type(n->parts[0]);
                    for (size_t i = 1; i + 1 < n->parts.size() && q.known(); ++i)
                        q = member(q, n->parts[i]);
                    return q.known() ? method(q, n->parts.back()) : QType{};
                }
                const std::string s = scope_text(n->parts, n->parts.size());
                return s.empty() ? QType{} : QType{"decltype(hotc_ret_f(&" + s + "))"};
            }
            if (auto* m = std::get_if<MemberExpr>(&c->callee->v))
            {
                if (m->name.empty() || std::holds_alternative<BaseExpr>(m->obj->v))
                    return {};
                return method(type_of(*m->obj), m->name);
            }
        }
        return {};
    }

    void declare(const std::string& name, const QType& q)
    {
        locals.insert(name);
        if (q.known())
            env[name] = q;
        else
            env.erase(name);
    }

    // The call "o.M()" that initializes a "ref" or "out" local: the stale rule asks if "M" is stable.
    void note_stable(const Expr& init)
    {
        const Expr* e = &init;
        while (const auto* p = std::get_if<ParenExpr>(&e->v))
            if (!(e = p->inner.get()))
                return;
        const auto* c = std::get_if<CallExpr>(&e->v);
        if (!c || !c->callee)
            return;
        std::string obj, fn;
        if (const auto* n = std::get_if<NameExpr>(&c->callee->v); n && n->parts.size() == 2)
        {
            obj = n->parts[0];
            fn = n->parts[1];
        }
        else if (const auto* m = std::get_if<MemberExpr>(&c->callee->v); m && m->obj)
        {
            const std::string* r = simple_name_of(*m->obj);
            if (!r)
                return;
            obj = *r;
            fn = m->name;
        }
        if (fn.empty())
            return;
        if (auto k = fact_keys.find(obj); k != fact_keys.end())
            out.stable_methods[k->second].insert(fn);
        else if (const QType q = name_type(obj); !q.cpp.empty() && q.cpp.rfind("decltype", 0) != 0 && !mentions_script(q.cpp))
            out.stable_methods[without_reference(q.cpp)].insert(fn);
    }

    // HOT-176: the facts of the native type of a property (a pointer-like type passes a write
    // through), and the constness of "fn" on it. The key is the C++ type of the lowering.
    void prop_facts(const Property& p, const std::string& fn = {})
    {
        if (p.type.empty() || p.type.rfind("decltype", 0) == 0 || mentions_script(p.type))
            return;
        std::set<std::string>& ms = out.methods[without_reference(p.type)];
        if (!fn.empty())
            ms.insert(fn);
    }

    // The member function "p.M()" on a value parameter "p".
    void note_method_call(const CallExpr& c)
    {
        std::string obj, fn;
        // HOT-215: "v.a.M()" on a value: ask the facts of each step of the path.
        std::vector<std::string> path = member_path(*c.callee);
        if (path.size() > 2)
            if (auto it = value_params.find(path[0]); it != value_params.end() && !mentions_script(it->second))
            {
                std::string t = it->second;
                out.methods[t];
                for (size_t i = 1; i + 1 < path.size(); ++i)
                    out.methods[t = member_type_key(t, path[i])];
                out.methods[t].insert(path.back());
            }
        if (auto* n = std::get_if<NameExpr>(&c.callee->v))
        {
            // "M()" of a native base in a body with a borrow: the stale rule asks the base
            if (n->parts.size() == 1 && (borrow_body || class_borrows) && cls && !cls->base.empty()
                && !locals.count(n->parts[0]))
                out.methods[cls->base].insert(n->parts[0]);
            // "me.xs.M()": "me" can be a name of "this"
            if (n->parts.size() == 3 && locals.count(n->parts[0]) && name_type(n->parts[0]).script)
                ask_receiver(member(name_type(n->parts[0]), n->parts[1]), n->parts[2]);
            if (n->parts.size() != 2)
                return;
            obj = n->parts[0];
            fn = n->parts[1];
        }
        else if (auto* m = std::get_if<MemberExpr>(&c.callee->v))
        {
            // "C.P.M()": the resolve step made the read of the static property "P" a call "C.get_P()" (HOT-181).
            if (auto* gc = std::get_if<CallExpr>(&m->obj->v); gc && gc->callee)
                if (auto* gn = std::get_if<NameExpr>(&gc->callee->v);
                    gn && gn->parts.size() == 2 && gn->parts[1].rfind("get_", 0) == 0 && classes.count(gn->parts[0]))
                    for (const Property& p : classes[gn->parts[0]]->sprops)
                        if (p.name == gn->parts[1].substr(4))
                            prop_facts(p, m->name);
            const std::string* r = simple_name_of(*m->obj);
            const auto* tm = r ? nullptr : std::get_if<MemberExpr>(&m->obj->v);
            if (tm && tm->obj && std::holds_alternative<ThisExpr>(tm->obj->v))
                r = &tm->name; // "this.P.M()": the property "P" (HOT-176)
            if (!r)
                return;
            obj = *r;
            fn = m->name;
        }
        // "P.M()" on a property of a native value type: the lowering rejects a writer (HOT-176).
        if (cls && !fn.empty() && !locals.count(obj))
            for (const Property& p : cls->props)
                if (p.name == obj)
                    prop_facts(p, fn);
        auto it = value_params.find(obj);
        if (it != value_params.end() && !fn.empty())
            out.methods[it->second].insert(fn);
        else if ((borrow_body || class_borrows) && !fn.empty() && fact_keys.count(obj))
            out.methods[fact_keys[obj]].insert(fn);
        else if (!fn.empty() && !obj.empty())
        {
            const Field* f = cls && !locals.count(obj) ? field_of(*cls, obj) : nullptr;
            if (const auto mod = classes.find(kModuleClassName); !f && mod != classes.end() && !locals.count(obj))
                f = field_of(*mod->second, obj); // a module variable
            ask_receiver(f && !name_type(obj).known() ? of_text(stype(*f)) : name_type(obj), fn);
            if (class_borrows && f)
                if (const std::string k = field_fact_key(*f); !k.empty() && !mentions_script(k))
                    out.methods[k].insert(fn);
        }
    }

    const Field* field_of(const ClassDef& c, const std::string& name) const
    {
        int depth = 0;
        for (const ClassDef* d = &c; d && depth < 64; d = parent_of(*d), ++depth)
            for (const Field& f : d->fields)
                if (f.name == name)
                    return &f;
        return nullptr;
    }

    // The stale rule asks the receiver of each call (borrow_flow.h).
    void ask_receiver(const QType& q, const std::string& fn)
    {
        // a script type in the text would break the probe of all facts
        if ((borrow_body || class_borrows) && !q.cpp.empty() && q.cpp.rfind("decltype", 0) != 0
            && !mentions_script(q.cpp))
            out.methods[without_reference(q.cpp)].insert(fn);
    }

    // The type without a trailing "&" or "&&" and without the "const" in front. The probe asks about
    // the class: a "const std::vector<int>&" would give "T*" of a reference in the facts.
    static std::string without_reference(const std::string& cpp)
    {
        std::string t = trim(cpp);
        while (!t.empty() && t.back() == '&')
            t.pop_back();
        t = trim(t);
        if (t.rfind("const ", 0) == 0)
            t = trim(t.substr(6));
        return t;
    }

    // The key of a native class for the lookup of its functions: no "const", no "*" or "&" and no
    // template arguments ("std::vector<int>" gives "std::vector"). Empty: not a plain name.
    static std::string type_key(const std::string& cpp)
    {
        std::string t = trim(cpp), r;
        if (t.rfind("const ", 0) == 0)
            t = trim(t.substr(6));
        int depth = 0;
        for (char ch : t)
        {
            if (ch == '<')
                ++depth;
            else if (ch == '>')
                --depth;
            else if (depth == 0 && ch != '*' && ch != '&' && ch != ' ')
                r += ch;
        }
        return r.find("decltype") != std::string::npos || r.find('(') != std::string::npos ? std::string() : r;
    }

    bool has_script_method(const ClassDef& c, const std::string& name) const
    {
        int depth = 0;
        for (const ClassDef* d = &c; d && depth < 64; d = parent_of(*d), ++depth)
            for (const Method& m : d->methods)
                if (m.written_name() == name && !m.overrides_virtual)
                    return true;
        return false;
    }

    // What a call with a parameter as an argument calls (S25). Nothing is recorded for a call of
    // a script function of the class: the parameter analysis reads its body.
    void note_call_target(const CallExpr& c)
    {
        // The parameter analysis needs the calls that get a parameter. The call-site conversion
        // of a handle to a native parameter (task 33) needs the key of any call with arguments.
        bool has = false;
        for (const ExprP& a : c.args)
            has = has || a;
        if (!has)
            return;
        CallTarget t;
        auto from_receiver = [&](const QType& q, const std::string& fn)
        {
            if (q.script)
            {
                t.script = q.script;
                t.name = fn;
                const std::string nb = native_root(*q.script);
                if (!nb.empty())
                    t.native = type_key(nb) + "::" + fn;
            }
            else if (!q.cpp.empty())
            {
                const std::string k = type_key(q.cpp);
                if (!k.empty())
                    t.native = k + "::" + fn;
            }
        };
        if (auto* n = std::get_if<NameExpr>(&c.callee->v))
        {
            if (n->parts.empty() || !n->template_args.empty())
                return;
            if (n->parts.size() == 1)
            {
                const std::string& f = n->parts[0];
                if (locals.count(f) || script_names.count(f) || (cls && has_script_method(*cls, f)))
                    return;
                t.native = f;
            }
            else if (is_head_value(n->parts[0]))
            {
                QType q = name_type(n->parts[0]);
                for (size_t i = 1; i + 1 < n->parts.size() && q.known(); ++i)
                    q = member(q, n->parts[i]);
                if (q.known())
                    from_receiver(q, n->parts.back());
            }
            else
            {
                t.native = scope_text(n->parts, n->parts.size());
            }
        }
        else if (auto* m = std::get_if<MemberExpr>(&c.callee->v))
        {
            if (m->name.empty() || std::holds_alternative<BaseExpr>(m->obj->v))
                return;
            const QType q = type_of(*m->obj);
            if (std::holds_alternative<ThisExpr>(m->obj->v) && q.script && has_script_method(*q.script, m->name))
                return;
            if (q.known())
                from_receiver(q, m->name);
        }
        if (!t.script && t.native.empty())
            return;
        if (!t.native.empty())
            out.fn_keys.insert(t.native);
        out.calls[&c] = t;
    }

    static const std::string* simple_name_of(const Expr& e)
    {
        if (auto* p = std::get_if<ParenExpr>(&e.v); p && p->inner)
            return simple_name_of(*p->inner); // "(v).M()"
        auto* n = std::get_if<NameExpr>(&e.v);
        return n && n->parts.size() == 1 ? &n->parts[0] : nullptr;
    }

    static bool has_borrow(const BlockStmt& block)
    {
        bool found = false;
        auto be = [](const Expr&) {};
        auto bs = [&](const Stmt& st)
        {
            const auto* d = std::get_if<VarDeclStmt>(&st.v);
            const auto* fo = std::get_if<ForOfStmt>(&st.v);
            found = found || (d && d->is_ref) || (fo && fo->is_ref);
        };
        make_walker(be, bs).block(block);
        return found;
    }

    void body(const std::vector<Param>& params, const BlockStmt& block, const std::vector<Param>* extra = nullptr)
    {
        locals.clear();
        env.clear();
        value_params.clear();
        param_names.clear();
        fact_keys.clear();
        borrow_body = has_borrow(block);
        auto add = [&](const Param& p)
        {
            const std::string& t = p.script_type.empty() ? p.type : p.script_type;
            if (!is_ref_type(t))
                param_names.insert(p.name);
            declare(p.name, of_text(t));
            const QType q = of_text(t);
            if (!is_ref_type(t) && !q.cpp.empty())
                value_params[p.name] = without_reference(q.cpp);
        };
        for (const Param& p : params)
            add(p);
        if (extra)
            for (const Param& p : *extra)
                add(p);
        auto fe = [&](const Expr& e)
        {
            if (auto* l = std::get_if<LambdaExpr>(&e.v))
            {
                for (const Param& p : l->params)
                {
                    declare(p.name, of_text(p.type));
                    value_params.erase(p.name);
                }
            }
            else if (auto* c = std::get_if<CallExpr>(&e.v))
            {
                note_method_call(*c);
                note_call_target(*c);
            }
        };
        auto fs = [&](const Stmt& st)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&st.v))
            {
                for (const std::string& n : d->names)
                {
                    value_params.erase(n);
                    declare(n, QType{});
                }
                if (!d->names.empty())
                    return;
                value_params.erase(d->name);
                fact_keys.erase(d->name);
                if (const std::string k = container_fact_key(d->type_tree); !k.empty())
                    fact_keys[d->name] = k;
                if (d->is_ref && d->init)
                    note_stable(*d->init);
                if (!d->type.empty())
                {
                    declare(d->name, of_text(d->type));
                    return;
                }
                QType q;
                if (d->init)
                    q = type_of(*d->init);
                if (!q.cpp.empty())
                    out.vars.emplace_back(const_cast<VarDeclStmt*>(d), q.cpp);
                declare(d->name, q);
            }
            else if (auto* fo = std::get_if<ForOfStmt>(&st.v))
            {
                for (const std::string& n : fo->names)
                {
                    value_params.erase(n);
                    declare(n, QType{});
                }
                value_params.erase(fo->name);
                declare(fo->name, of_text(fo->type));
                // HOT-205: the lowering asks if "v.M()" writes to the copy that a value loop variable holds.
                if (!fo->is_ref && fo->names.empty() && !fo->name.empty() && fo->range)
                {
                    std::string t = of_text(fo->type).cpp;
                    if (fo->type.empty())
                        t = container_element_type(without_reference(type_of(*fo->range).cpp), true);
                    if (!t.empty() && t.rfind("decltype", 0) != 0 && !mentions_script(t))
                        value_params[fo->name] = without_reference(t);
                }
            }
            else if (auto* tr = std::get_if<TryStmt>(&st.v))
            {
                for (const CatchClause& c : tr->catches)
                    declare(c.name, QType{});
            }
        };
        make_walker(fe, fs).block(block);
    }

    void run()
    {
        for (const ClassDef& c : sc.classes)
        {
            classes[c.name] = &c;
            script_names.insert(c.name);
        }
        for (const EnumDef& en : sc.enums)
            script_names.insert(en.name);
        // A borrow needs the facts of the calls in the parents, in the overrides and in the destructors.
        class_borrows = std::any_of(sc.classes.begin(), sc.classes.end(), [](const ClassDef& c)
        {
            return std::any_of(c.methods.begin(), c.methods.end(),
                [](const Method& m) { return m.is_readonly || has_borrow(m.body); });
        });
        for (const ClassDef& c : sc.classes)
        {
            cls = &c;
            allow_this = true;
            for (const Method& m : c.methods)
                body(m.params, m.body);
            // A static method has no object: a bare name is never a member of the class.
            allow_this = false;
            for (const Method& m : c.statics)
                body(m.params, m.body);
            allow_this = true;
            for (const Ctor& k : c.ctors)
                body(k.params, k.body);
            for (const Method& d : c.dtors)
                body(d.params, d.body);
            for (const Property& p : c.sprops)
                prop_facts(p);
            for (const Property& p : c.props)
            {
                prop_facts(p);
                if (p.get_body)
                    body({}, *p.get_body);
                if (p.set_body)
                {
                    Param v;
                    v.name = "value";
                    v.type = stype(p);
                    body({v}, *p.set_body);
                }
            }
        }
        // A free function has no class and no object.
        cls = nullptr;
        allow_this = false;
        for (const Method& m : sc.fns)
            body(m.params, m.body);
    }
};

} // namespace

std::vector<std::string> member_path(const Expr& e)
{
    if (const auto* n = std::get_if<NameExpr>(&e.v))
        return n->parts;
    if (const auto* p = std::get_if<ParenExpr>(&e.v); p && p->inner)
        return member_path(*p->inner);
    const auto* m = std::get_if<MemberExpr>(&e.v);
    if (!m || !m->obj)
        return {};
    std::vector<std::string> out = member_path(*m->obj);
    if (!out.empty())
        out.push_back(m->name);
    return out;
}

std::string member_type_key(const std::string& type, const std::string& member)
{
    return "decltype(std::declval<" + type + "&>()." + member + ")";
}

NativeQueries collect_native_queries(Script& sc)
{
    QueryCollector q{sc, {}, {}, {}};
    q.run();
    return std::move(q.out);
}

bool uses_bare_this(const ClassDef& cd)
{
    std::set<const Expr*> member_objs;
    bool found = false;
    auto fe = [&](const Expr& e)
    {
        if (auto* m = std::get_if<MemberExpr>(&e.v))
            member_objs.insert(m->obj.get());
        if (std::holds_alternative<ThisExpr>(e.v) && !member_objs.count(&e))
            found = true;
    };
    auto fs = [](const Stmt&) {};
    auto w = make_walker(fe, fs);
    for (const Field& f : cd.fields)
        w.expr(f.init);
    for (const Method& m : cd.methods)
        w.block(m.body);
    for (const Method& d : cd.dtors)
        w.block(d.body);
    for (const Ctor& c : cd.ctors)
        w.block(c.body);
    for (const Property& p : cd.props)
    {
        if (p.get_body)
            w.block(*p.get_body);
        if (p.set_body)
            w.block(*p.set_body);
    }
    return found;
}

namespace
{
// The handle mark "$" does not belong to the class name.
std::string strip_handle_mark(const std::string& t)
{
    return !t.empty() && t[0] == '$' ? t.substr(1) : t;
}
} // namespace

std::set<std::string> block_new_targets(const ClassDef& cd)
{
    std::set<std::string> out;
    auto fe = [&](const Expr& e)
    {
        if (auto* n = std::get_if<NewExpr>(&e.v))
            out.insert(strip_handle_mark(n->type));
    };
    auto fs = [](const Stmt&) {};
    auto w = make_walker(fe, fs);
    for (const Field& f : cd.fields)
        w.expr(f.init);
    for (const Ctor& c : cd.ctors)
    {
        for (const ExprP& a : c.base_args)
            w.expr(a);
        for (const Ctor::BaseInit& b : c.base_inits)
            for (const ExprP& a : b.exprs)
                w.expr(a);
    }
    return out;
}

std::set<std::string> new_targets(const Script& sc)
{
    std::set<std::string> out;
    auto fe = [&](const Expr& e)
    {
        if (auto* n = std::get_if<NewExpr>(&e.v))
            out.insert(strip_handle_mark(n->type));
    };
    auto fs = [](const Stmt&) {};
    auto w = make_walker(fe, fs);
    for (const ClassDef& cd : sc.classes)
    {
        for (const Field& f : cd.fields)
            w.expr(f.init);
        for (const Method& m : cd.methods)
            w.block(m.body);
        for (const Method& m : cd.statics)
            w.block(m.body);
        for (const Method& d : cd.dtors)
            w.block(d.body);
        for (const Ctor& c : cd.ctors)
        {
            w.block(c.body);
            for (const ExprP& a : c.base_args)
                w.expr(a);
            for (const Ctor::BaseInit& b : c.base_inits)
                for (const ExprP& a : b.exprs)
                    w.expr(a);
        }
        for (const Property& p : cd.props)
        {
            w.expr(p.init);
            if (p.get_body)
                w.block(*p.get_body);
            if (p.set_body)
                w.block(*p.set_body);
        }
    }
    for (const Method& m : sc.fns)
        w.block(m.body);
    return out;
}

namespace
{
// The type names of a class, of a list of free functions and of a list of fields. Each one can be null.
// With "names", the set also has the parts of each name expression and the template arguments of a member name.
// It then also has the parameter defaults, the base, the static members and the aliases of the class.
std::set<std::string> collect_type_names(const ClassDef* cdp, const std::vector<Method>* fns,
    const std::vector<Field>* fields = nullptr, bool names = false)
{
    static const ClassDef none;
    const ClassDef& cd = cdp ? *cdp : none;
    std::set<std::string> out;
    auto add = [&](const std::string& t) { add_type_names(out, t); };
    // With "names", also the names in the type tree: the text can still be the script form ("S?").
    auto tree = [&](const TypeRef& t)
    {
        if (names)
            add_tree_names(out, t);
    };
    auto fe = [&](const Expr& e)
    {
        if (names)
        {
            if (auto* n = std::get_if<NewExpr>(&e.v))
                tree(n->type_tree);
            if (auto* tt = std::get_if<TypeTestExpr>(&e.v))
                tree(tt->type_tree);
            if (auto* u = std::get_if<UnaryExpr>(&e.v))
                tree(u->type_tree);
            if (auto* l = std::get_if<LambdaExpr>(&e.v))
                for (const Param& p : l->params)
                    tree(p.type_tree);
            if (auto* n = std::get_if<NameExpr>(&e.v))
            {
                out.insert(n->parts.begin(), n->parts.end());
                if (!n->parts.empty() && !n->template_args.empty())
                    add(n->parts.back() + n->template_args);
            }
            if (auto* m = std::get_if<MemberExpr>(&e.v); m && !m->bare.empty())
                add(m->name);
        }
        if (auto* n = std::get_if<NewExpr>(&e.v))
            add(n->type);
        if (auto* tt = std::get_if<TypeTestExpr>(&e.v); tt && (tt->is_as || !tt->bind.empty()))
            add(tt->type);
        if (auto* u = std::get_if<UnaryExpr>(&e.v); u && !u->postfix && u->op.size() > 2 && u->op[0] == '('
            && u->op.back() == ')')
            add(u->op.substr(1, u->op.size() - 2));
        if (auto* l = std::get_if<LambdaExpr>(&e.v))
            for (const Param& p : l->params)
                add(p.type);
    };
    auto fs = [&](const Stmt& s)
    {
        if (auto* d = std::get_if<VarDeclStmt>(&s.v))
        {
            add(d->type);
            tree(d->type_tree);
        }
        if (auto* fo = std::get_if<ForOfStmt>(&s.v))
        {
            add(fo->type);
            tree(fo->type_tree);
        }
    };
    auto w = make_walker(fe, fs);
    auto field = [&](const Field& f)
    {
        add(f.type);
        tree(f.type_tree);
        w.expr(f.init);
    };
    for (const Field& f : cd.fields)
        field(f);
    auto params = [&](const std::vector<Param>& ps)
    {
        for (const Param& p : ps)
        {
            add(p.type);
            tree(p.type_tree);
            if (names && p.def && p.def->expr)
                w.expr(p.def->expr);
        }
    };
    auto method = [&](const Method& m)
    {
        add(m.ret);
        tree(m.ret_tree);
        params(m.params);
        w.block(m.body);
    };
    if (fields)
        for (const Field& f : *fields)
            field(f);
    if (names)
    {
        add(cd.base);
        for (const Field& f : cd.svars)
            field(f);
        for (const Field& f : cd.consts)
            field(f);
        for (const Property& p : cd.sprops)
        {
            add(p.type);
            tree(p.type_tree);
        }
        for (const TypeAlias& al : cd.aliases)
        {
            add(al.type);
            add(al.resolved);
            tree(al.type_tree); // the text does not split a function type: "void(Row)"
            tree(al.resolved_tree);
        }
    }
    for (const Method& m : cd.methods)
        method(m);
    for (const Method& m : cd.statics)
        method(m);
    if (fns)
        for (const Method& m : *fns)
            method(m);
    for (const Method& d : cd.dtors)
        w.block(d.body);
    for (const Ctor& c : cd.ctors)
    {
        params(c.params);
        w.block(c.body);
    }
    for (const Property& p : cd.props)
    {
        add(p.type);
        tree(p.type_tree);
        w.expr(p.init);
        if (p.get_body)
            w.block(*p.get_body);
        if (p.set_body)
            w.block(*p.set_body);
    }
    return out;
}

} // namespace

void add_tree_names(std::set<std::string>& out, const TypeRef& tree)
{
    if (!tree.path.empty())
        out.insert(tree.path.back());
    for (const TypeRef& a : tree.args)
        add_tree_names(out, a);
}

void add_type_names(std::set<std::string>& out, const std::string& type)
{
    if (type.empty())
        return;
    std::string t = strip_handle_mark(type);
    while (!t.empty() && t.back() == '?') // "N?" uses N: the translator declares N for it
        t.pop_back();
    out.insert(t);
    // Also the type behind a "*" or "&", and the template arguments: the check of a
    // borrowed pointer asks for the rule of the type behind it.
    std::string base;
    if (is_borrowed_form(t, base))
        add_type_names(out, base);
    else
        for (const std::string& a : template_args(t))
            add_type_names(out, a);
}

bool is_borrowed_type(const std::string& type)
{
    std::string base;
    return is_borrowed_form(type, base);
}

std::set<std::string> named_types(
    const ClassDef* cd, const std::vector<Method>* fns, const std::vector<Field>* fields)
{
    return collect_type_names(cd, fns, fields, true);
}

std::set<std::string> used_type_names(const ClassDef& cd)
{
    return collect_type_names(&cd, nullptr);
}

namespace
{
// The parser makes the op "(T)" for a cast only. A postfix operator is never a cast.
bool is_cast_op(const UnaryExpr& u)
{
    return !u.postfix && u.op.size() > 2 && u.op[0] == '(' && u.op.back() == ')';
}
} // namespace

void edit_type_texts(Script& sc, const std::function<void(std::string&)>& fn,
    const std::vector<std::vector<Method>*>& extra_fns)
{
    // A parameter, a field or a property keeps the type that the script wrote in "script_type".
    // It is empty or the same text as "type" before the translator rewrites "type".
    auto param = [&](Param& p)
    {
        fn(p.type);
        fn(p.script_type);
    };
    auto fe = [&](const Expr& e)
    {
        // The walk is read-only. The edit changes the type text only, not the shape of the tree.
        Expr& m = const_cast<Expr&>(e);
        if (auto* n = std::get_if<NewExpr>(&m.v))
            fn(n->type);
        if (auto* tt = std::get_if<TypeTestExpr>(&m.v))
            fn(tt->type);
        if (auto* l = std::get_if<LambdaExpr>(&m.v))
            for (Param& p : l->params)
                param(p);
        // A cast "(T)x" is a prefix operator with the op "(T)". The type is the text in the parentheses.
        if (auto* u = std::get_if<UnaryExpr>(&m.v); u && is_cast_op(*u))
        {
            std::string inner = u->op.substr(1, u->op.size() - 2);
            fn(inner);
            u->op = "(" + inner + ")";
        }
        // The explicit template arguments of "f<Node>()". A changed text drops the parsed nodes:
        // the lowering would print them again with the old text.
        if (auto* n = std::get_if<NameExpr>(&m.v); n && !n->template_args.empty())
        {
            const std::string before = n->template_args;
            fn(n->template_args);
            if (n->template_args != before)
            {
                n->targ_exprs.clear();
                n->targ_parsed = false;
            }
            // The trees follow: the lowering maps the arguments from them. A name of one part is one type name.
            std::function<void(TypeRef&)> tree = [&](TypeRef& t)
            {
                if (t.kind == TypeRef::Kind::Name && t.path.size() == 1)
                    fn(t.path[0]);
                for (TypeRef& a : t.args)
                    tree(a);
            };
            for (TypeRef& t : n->targ_trees)
                tree(t);
        }
    };
    auto fs = [&](const Stmt& s)
    {
        Stmt& m = const_cast<Stmt&>(s);
        if (auto* d = std::get_if<VarDeclStmt>(&m.v))
            fn(d->type);
        if (auto* fo = std::get_if<ForOfStmt>(&m.v))
            fn(fo->type);
        if (auto* t = std::get_if<TryStmt>(&m.v))
            for (CatchClause& c : t->catches)
                fn(c.type);
    };
    auto w = make_walker(fe, fs);
    auto field = [&](Field& f)
    {
        fn(f.type);
        fn(f.script_type);
        w.expr(f.init);
    };
    auto method = [&](Method& m)
    {
        fn(m.ret);
        fn(m.script_ret);
        for (Param& p : m.params)
            param(p);
        w.block(m.body);
    };
    auto prop = [&](Property& p)
    {
        fn(p.type);
        fn(p.script_type);
        w.expr(p.init);
        if (p.get_body)
            w.block(*p.get_body);
        if (p.set_body)
            w.block(*p.set_body);
    };
    for (TypeAlias& al : sc.aliases)
    {
        fn(al.type);
        fn(al.resolved);
    }
    for (Field& f : sc.vars)
        field(f);
    for (Field& f : sc.consts)
        field(f);
    for (Method& m : sc.fns)
        method(m);
    for (std::vector<Method>* list : extra_fns)
        for (Method& m : *list)
            method(m);
    for (ClassDef& cd : sc.classes)
    {
        for (Field& f : cd.fields)
            field(f);
        for (Method& m : cd.methods)
            method(m);
        for (Method& m : cd.statics)
            method(m);
        for (Method& d : cd.dtors)
            w.block(d.body);
        for (Ctor& c : cd.ctors)
        {
            for (Param& p : c.params)
                param(p);
            w.block(c.body);
        }
        for (Property& p : cd.props)
            prop(p);
        for (Property& p : cd.sprops)
            prop(p);
        for (TypeAlias& al : cd.aliases)
        {
            fn(al.type);
            fn(al.resolved);
        }
    }
}

std::set<std::string> used_type_names(const Script& sc)
{
    std::set<std::string> out = collect_type_names(nullptr, &sc.fns);
    for (const ClassDef& cd : sc.classes)
    {
        std::set<std::string> one = used_type_names(cd);
        out.insert(one.begin(), one.end());
    }
    return out;
}

} // namespace hotc
