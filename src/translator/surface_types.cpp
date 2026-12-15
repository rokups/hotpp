// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "surface_types.h"

#include "ast_walk.h"
#include "builtin_types.h"
#include "parser/generics.h"
#include "parser/migrate_marks.h"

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

StdEntries*& surface_entries()
{
    thread_local StdEntries* entries = nullptr;
    return entries;
}

void map_array_marks(TypeRef& t)
{
    // A written type with the head of an entry uses the entry: its trait needs the header (HOT-157).
    if (StdEntries* e = surface_entries(); e && t.kind == TypeRef::Kind::Name && !t.path.empty())
    {
        for (size_t m = 0; m < kStdTypesCount; ++m)
            e->used[m] = e->used[m] || e->entry[m].type.path == t.path;
        // The probe tells the entry of an alias ("ea.string") or of a bare name after "using ea;" at the end
        // of the translation.
        e->heads.insert(t.path);
    }
    for (size_t i = 0; i < t.marks.size(); ++i)
    {
        const TypeRef::Mark& m = t.marks[i];
        const bool fixed = m.kind == TypeRef::Mark::Kind::Array && !m.span && (m.literal || !m.text.empty());
        if (fixed && surface_entries())
            surface_entries()->used[static_cast<size_t>(StdTypes::Array)] = true; // "T[N]": the generated file needs the header
        if (m.kind != TypeRef::Mark::Kind::Array || m.literal || !m.text.empty() || m.span)
            continue;
        if (surface_entries())
            surface_entries()->used[static_cast<size_t>(StdTypes::Vector)] = true;
        TypeRef vec;
        vec.kind = TypeRef::Kind::Name;
        vec.path = surface_entries() ? surface_entries()->entry[static_cast<size_t>(StdTypes::Vector)].type.path
                                     : std::vector<std::string>{"std", "vector"};
        vec.has_args = true;
        vec.vector = true;
        vec.pos = t.pos;
        vec.mode = t.mode;
        vec.name = t.name;
        vec.array_tpl = t.array_tpl;
        vec.marks.assign(t.marks.begin() + static_cast<std::ptrdiff_t>(i) + 1, t.marks.end());
        TypeRef elem = std::move(t);
        elem.marks.resize(i);
        elem.mode = ParamMode::Plain;
        elem.name.clear();
        if (i == 0 && elem.readonly)
        { // "readonly int[]": the vector is const, not its elements ("std::vector<const T>" is not valid C++)
            elem.readonly = false;
            elem.words.erase(elem.words.begin());
            vec.readonly = true;
            vec.words.insert(vec.words.begin(), "const");
        }
        vec.args.push_back(std::move(elem));
        t = std::move(vec);
        map_array_marks(t); // "T[][]": the next "[]" wraps this vector
        return;
    }
}

namespace
{

// An inline object that handles can reach cannot be destroyed by "= null".
constexpr const char* kValueOptional = "Value<C>? is not a valid type: write 'C?' for a class handle that can be null";
constexpr const char* kWeakPlace = "Weak<T> is valid only as the full type of a field, a parameter or a local";

using ast::TypeRef;

// The wrapper of a tree "Name<...>" (builtin_types.h). A handle is no wrapper.
WrapperKind tree_wrapper(const TypeRef& t)
{
    return !t.handle && t.kind == TypeRef::Kind::Name && t.has_args && t.path.size() == 1 ? wrapper_kind(t.path[0])
                                                                                          : WrapperKind::None;
}

// The path of the head of the value object tree of a native class: "hot", "Value".
std::vector<std::string> native_value_path()
{
    const size_t sep = kNativeValueHead.find("::");
    return {std::string(kNativeValueHead.substr(0, sep)), std::string(kNativeValueHead.substr(sep + 2))};
}

// True when a name of the trees is a type parameter of a generic declaration. The use is then not
// known yet: the instantiation reads the declaration again with the real type.
bool has_type_param(const GenericContext& gen, const std::vector<TypeRef>& list)
{
    auto param = [&](const std::string& w)
    {
        for (const GenericDecl& d : gen.decls)
            for (const std::string& p : d.params)
                if (p == w)
                    return true;
        return false;
    };
    for (const TypeRef& t : list)
    {
        if (has_type_param(gen, t.args))
            return true;
        if (t.kind != TypeRef::Kind::Name)
            continue;
        for (const std::vector<std::string>* names : {&t.words, &t.path})
            for (const std::string& w : *names)
                if (param(w))
                    return true;
    }
    return false;
}

// Puts the outer parts of "outer" ("const", the marks, the mode) on the tree "inner" and makes
// it the tree of "outer".
void unwrap(TypeRef& outer, TypeRef&& inner)
{
    inner.words.insert(inner.words.begin(), outer.words.begin(), outer.words.end());
    inner.readonly = inner.readonly || outer.readonly;
    inner.marks.insert(inner.marks.end(), outer.marks.begin(), outer.marks.end());
    if (!outer.array_tpl.empty())
        inner.array_tpl = outer.array_tpl;
    inner.mode = outer.mode;
    outer = std::move(inner);
}

void map_tree(TypeRef& t, uint32_t pos, bool whole, std::string* error)
{
    map_array_marks(t);
    for (TypeRef& a : t.args)
        map_tree(a, pos, false, error);
    // Only the second flip makes the value object tree of a native class: the script writes "Value<C>".
    if (t.kind == TypeRef::Kind::Name && t.has_args && t.path == native_value_path() && error && error->empty())
        *error = "write 'Value<C>' for the value object of a class: 'hot.Value' is not a script type";
    const GenericContext* gen = surface_generics();
    const WrapperKind kind = tree_wrapper(t);
    if (kind == WrapperKind::None || (gen && gen->find(t.path[0])))
        return;
    // "Span<T>" and "ReadOnlySpan<T>" are the view "T[]" (const elements for ReadOnlySpan): the type model is the same.
    if (is_view_wrapper(kind))
    {
        if (t.args.size() != 1 || t.args[0].kind != TypeRef::Kind::Name)
            return;
        TypeRef inner = std::move(t.args[0]);
        if (kind == WrapperKind::ReadOnlySpan)
            inner.words.insert(inner.words.begin(), "const");
        TypeRef::Mark view{TypeRef::Mark::Kind::Array};
        view.span = true;
        inner.marks.push_back(view);
        unwrap(t, std::move(inner));
        return;
    }
    // "Ptr<T>" is the counted pointer of T at each place: the handle "$T". check_surface_uses() checks T.
    if (kind == WrapperKind::Ptr)
    {
        if (t.args.size() != 1)
            return;
        std::vector<SurfaceUse>* sink = surface_use_sink();
        if (sink && (!gen || (gen->record && !has_type_param(*gen, t.args))))
        {
            SurfaceUse u{false, render(t.args[0], true), pos};
            u.is_ptr = true;
            sink->push_back(std::move(u));
        }
        TypeRef inner = std::move(t.args[0]);
        inner.handle = true;
        unwrap(t, std::move(inner));
        return;
    }
    if (kind == WrapperKind::Weak)
    {
        if (!(whole && t.words.empty() && t.marks.empty()) && error && error->empty())
            *error = kWeakPlace;
        return;
    }
    const bool box = kind == WrapperKind::Box;
    if (!box && !t.marks.empty() && t.marks[0].kind == TypeRef::Mark::Kind::Optional && error && error->empty())
        *error = kValueOptional;
    std::vector<SurfaceUse>* sink = surface_use_sink();
    if (sink && (!gen || (gen->record && !has_type_param(*gen, t.args))))
    {
        std::string inner;
        for (size_t i = 0; i < t.args.size(); ++i)
            inner += (i ? ", " : "") + render(t.args[i], true);
        sink->push_back({box, std::move(inner), pos});
    }
    // Value<C> stays: flip_counted_types() needs the type model to tell it from a plain "C".
    if (box && t.args.size() == 1)
    {
        TypeRef inner = std::move(t.args[0]);
        inner.handle = true;
        unwrap(t, std::move(inner));
    }
}

// True when the tree has a "Weak<T>".
bool has_weak(const TypeRef& t)
{
    if (tree_wrapper(t) == WrapperKind::Weak)
        return true;
    for (const TypeRef& a : t.args)
        if (has_weak(a))
            return true;
    return false;
}

struct WeakPass
{
    const LineMap& map;
    Diagnostics& diag;

    void bad(uint32_t pos) { diag.add(pos, map, kWeakPlace); }

    // A declaration that can hold a weak handle: "Weak<T>" becomes "$T" and the flag.
    void slot(std::string& type, TypeRef& tree, bool& weak, uint32_t pos, bool plain = true)
    {
        if (!has_weak(tree))
            return;
        if (!plain || tree_wrapper(tree) != WrapperKind::Weak || tree.args.size() != 1 || !tree.words.empty()
            || !tree.marks.empty() || tree.mode != ParamMode::Plain)
            return bad(pos);
        TypeRef inner = std::move(tree.args[0]);
        inner.handle = true;
        unwrap(tree, std::move(inner));
        type = render(tree);
        weak = true;
    }

    // A place that cannot hold a weak handle.
    void none(const TypeRef& tree, uint32_t pos)
    {
        if (has_weak(tree))
            bad(pos);
    }

    void param(Param& p)
    {
        slot(p.type, p.type_tree, p.weak, p.type_pos ? p.type_pos : p.pos,
            p.mode == ParamMode::Plain || p.mode == ParamMode::ByVal);
    }

    void body(BlockStmt& b)
    {
        // The walker reads the tree as const. This pass owns the tree.
        auto fe = [&](const Expr& x)
        {
            if (const auto* l = std::get_if<LambdaExpr>(&x.v))
                for (const Param& p : l->params)
                    none(p.type_tree, p.type_pos ? p.type_pos : l->pos);
            else if (const auto* n = std::get_if<NewExpr>(&x.v))
                none(n->type_tree, n->pos);
            else if (const auto* t = std::get_if<TypeTestExpr>(&x.v))
                none(t->type_tree, t->pos);
        };
        auto fs = [&](const Stmt& s)
        {
            if (auto* d = std::get_if<VarDeclStmt>(&const_cast<Stmt&>(s).v))
                slot(d->type, d->type_tree, d->weak, d->pos, !d->is_ref);
            else if (const auto* f = std::get_if<ForOfStmt>(&s.v))
                none(f->type_tree, f->pos);
        };
        walk::make_walker(fe, fs).block(b);
    }

    void fn(Method& m)
    {
        none(m.ret_tree, m.pos);
        for (Param& p : m.params)
            param(p);
        body(m.body);
    }

    void field(Field& f) { slot(f.type, f.type_tree, f.weak, f.pos); }

    void run(ClassDef& cd)
    {
        for (Field& f : cd.fields)
            field(f);
        for (Property& p : cd.props)
            none(p.type_tree, p.pos);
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

// The flip of one tree. "Value<C>" becomes the internal box "C". A plain counted class becomes
// the handle "$T": at the top of the type ("top") and in a template argument. A handle template
// ("SharedPtr<T>", "std.weak_ptr<T>") reads a native class as the class ("in_handle").
// "native": the second pass. It flips only a native class that the predicate names a handle class.
// "fn_targs": "t" is a template argument of a function template call. A script class flips there.
void flip(TypeRef& t, const TypeModel& types, bool top, bool old_meaning, int depth, bool in_handle = false,
    const NativeHandleFn* native = nullptr, bool* changed = nullptr, bool fn_targs = false)
{
    if (t.kind == TypeRef::Kind::Func)
    {
        for (TypeRef& a : t.args)
            flip(a, types, top, old_meaning, depth, in_handle, native, changed, fn_targs);
        return;
    }
    if (t.kind != TypeRef::Kind::Name)
        return;
    const bool optional = !t.marks.empty() && t.marks[0].kind == TypeRef::Mark::Kind::Optional;
    // Each fixed size "[N]" is a template around the type ("std::array<T, N>").
    for (const TypeRef::Mark& m : t.marks)
        depth += m.fixed();
    if (t.has_args)
    {
        if (t.path == native_value_path())
            return; // the value object of a native class: the second flip made it
        if (!native && tree_wrapper(t) == WrapperKind::Value && t.args.size() == 1)
        { // "Value<C>" of a class with a box is the box "C". "Value<X>" of another type is X ("Value<int>" is int).
            TypeRef inner = std::move(t.args[0]);
            const bool plain = inner.kind == TypeRef::Kind::Name && !inner.handle && !inner.has_args && inner.marks.empty();
            const bool box = plain && !types.value_storage(type_name(inner)).empty();
            unwrap(t, std::move(inner));
            t.value_box = box;
            t.from_value = plain;
        }
        else
        {
            const bool handle_tpl = !t.path.empty() && types.is_handle_template(t.path.back());
            for (TypeRef& a : t.args)
                flip(a, types, top, old_meaning, depth + 1, handle_tpl, native, changed);
            // "SharedPtr<C>" is "C" when it is the handle of C. "SharedPtr<C>?" is then the optional "C?".
            if (handle_tpl && !old_meaning && t.args.size() == 1 && t.args[0].kind == TypeRef::Kind::Name
                && !t.args[0].has_args && t.args[0].marks.empty() && t.args[0].words.empty()
                && (optional || (types.is_script_class(type_name(t.args[0])) && !types.is_script_value(type_name(t.args[0])))))
            {
                TypeRef whole = t, handle = t.args[0];
                whole.marks.clear();
                whole.args[0].handle = false;
                handle.handle = true;
                if (types.cpp_storage(render(whole), TypeModel::StorageUse::Local)
                    == types.cpp_storage(render(handle), TypeModel::StorageUse::Local))
                {
                    unwrap(t, std::move(handle));
                    if (changed)
                        *changed = true;
                }
            }
        }
        return;
    }
    if (t.handle || t.value_box)
        return;
    if (t.from_value)
    { // "Value<X>" of a native counted class is its value object "hot::Value<X>", never the handle "$X"
        if (native && !types.is_script_class(type_name(t)) && (*native)(type_name(t), true))
        {
            TypeRef outer;
            outer.kind = TypeRef::Kind::Name;
            outer.path = native_value_path();
            outer.has_args = true;
            std::swap(outer.words, t.words);
            std::swap(outer.marks, t.marks);
            std::swap(outer.array_tpl, t.array_tpl);
            std::swap(outer.mode, t.mode);
            std::swap(outer.readonly, t.readonly);
            std::swap(outer.name, t.name);
            outer.pos = t.pos;
            t.from_value = false;
            outer.args.push_back(std::move(t));
            t = std::move(outer);
            if (changed)
                *changed = true;
        }
        return;
    }
    const std::string word = type_name(t);
    // "I?" of an interface is the optional of the handle ("$I?"), as "T?" of a class.
    if (optional && !native && !old_meaning && types.is_script_interface(word))
    {
        t.handle = true;
        return;
    }
    // "T*" points to the object and stays. "T?" of a class is the optional of the handle ("$T?").
    const bool pointer = !t.marks.empty() && t.marks[0].kind == TypeRef::Mark::Kind::Pointer;
    if (native)
    {
        t.handle = !old_meaning && !pointer && !types.is_script_class(word) && (*native)(word, false) && (depth == 0 ? top : !in_handle);
        if (t.handle && changed)
            *changed = true;
        return;
    }
    const bool object = !old_meaning && !pointer && (types.is_handle_value(word) || !types.value_storage(word).empty());
    // A handle template ("std.shared_ptr<C>") holds the class C, also a script class.
    t.handle = object
        && ((depth == 0 && top) || (types.is_script_class(word) && (fn_targs || !in_handle)) || (depth > 0 && !in_handle));
}

struct FlipPass
{
    const TypeModel& types;
    bool old_meaning;
    const NativeHandleFn* native = nullptr;
    const TypeCalleeFn* type_callee = nullptr;
    std::set<std::vector<std::string>>* callees = nullptr;
    const HandleRoleFn* roles = nullptr; // second pass: TypeModel::handle_role with the native bases
    std::set<std::string> script_types{}; // the structs, enums, aliases and interfaces of the script

    // The role ('s' or 'w', TypeModel::handle_role) of "SharedPtr<T>" or "WeakPtr<T>" of a native class T:
    // the strong or the weak handle template of T. 0 for each other tree. "std.shared_ptr<T>" keeps its
    // form without std::enable_shared_from_this (design 04): 0.
    char counted_role(const TypeRef& t) const
    {
        if (!roles || t.kind != TypeRef::Kind::Name || !t.has_args || t.args.size() != 1 || !t.words.empty() || !t.marks.empty()
            || t.handle || t.mode != ParamMode::Plain || t.path.empty() || t.path[0] == "std")
            return 0;
        const TypeRef& a = t.args[0];
        if (a.kind != TypeRef::Kind::Name || a.has_args || !a.words.empty() || !a.marks.empty() || a.handle)
            return 0;
        const std::string word = type_name(a);
        return types.is_script_class(word) ? 0 : (*roles)(t.path.back(), word);
    }

    // Decision 4 of design 04: at a top-level type position, "SharedPtr<T>" is the same type as the handle
    // "T", and "WeakPtr<T>" is the weak handle "Weak<T>". The tree becomes the handle, and "weak" gets the
    // flag of the weak handle. "weak" null: the place cannot hold a weak handle. True: the tree changed.
    bool same_handle(TypeRef& t, bool* weak)
    {
        const char role = counted_role(t);
        if (!role || (role == 'w' && !weak))
            return false;
        const TypeRef& a = t.args[0];
        if (t.pos < a.pos && a.pos < t.args_end)
        { // MIGRATION-TEMP: remove after migration (rule "counted_ptr_type")
            add_migrate_mark_resolved(MigrateMarkKind::CountedPtr, t.pos, role == 's' ? "" : "Weak<", a.pos - t.pos);
            if (role == 's')
                add_migrate_mark_resolved(MigrateMarkKind::CountedPtr, t.args_end, "", 1);
        }
        TypeRef inner = std::move(t.args[0]);
        inner.handle = true;
        unwrap(t, std::move(inner));
        if (role == 'w')
            *weak = true;
        return true;
    }

    // "script": the copy of the type text that the translator keeps (snapshot_types). It follows
    // the new text while it is the same as the old one.
    // "counted": a top-level place of a counted pointer (same_handle). "weak": the flag of a weak handle place.
    void slot(std::string& type, TypeRef& tree, bool top = true, std::string* script = nullptr, bool counted = false,
        bool* weak = nullptr)
    {
        if (tree.empty())
            return;
        bool changed = counted && same_handle(tree, weak);
        flip(tree, types, top, old_meaning, 0, false, native, &changed);
        if (native && !changed)
            return; // the second pass keeps the text edits of the passes between the two
        const std::string old = std::move(type);
        type = render(tree);
        if (script && *script == old)
            *script = type;
    }

    void params(std::vector<Param>& ps)
    {
        for (Param& p : ps)
        {
            // "ref T", "in T" and "out T" of a native class name the object in the old language: the
            // second pass keeps them.
            const bool plain = p.mode == ParamMode::Plain;
            slot(p.type, p.type_tree, !native || plain, &p.script_type, plain, plain ? &p.weak : nullptr);
            if (p.def && p.def->expr)
                exprs(*p.def->expr);
        }
    }

    void exprs(const Expr& x)
    {
        auto fe = [&](const Expr& e) { on_expr(e); };
        auto fs = [&](const Stmt& s) { on_stmt(s); };
        walk::make_walker(fe, fs).expr(x);
    }

    // "(T)(x)" parses as a call of the group "(T)". When "T" names a type (a class, a struct, an enum,
    // an alias, a stub type or a native type of the probe), it is the cast "(T)x". A local or a field
    // with a callable value stays a call: no type has its name.
    void class_call_to_cast(Expr& x, CallExpr& c)
    {
        const auto* p = c.callee ? std::get_if<ParenExpr>(&c.callee->v) : nullptr;
        const auto* n = p && p->inner ? std::get_if<NameExpr>(&p->inner->v) : nullptr;
        if (!n || c.args.size() != 1 || !c.args[0])
            return;
        TypeRef t;
        t.kind = TypeRef::Kind::Name;
        t.path = n->parts;
        t.has_args = !n->targ_trees.empty();
        t.args = n->targ_trees;
        if (callees)
            callees->insert(n->parts);
        const std::string word = type_name(t);
        const bool type = types.is_script_class(word) || types.is_handle_value(word) || (native && (*native)(word, false))
            || script_types.count(word) || !types.lookup(word).owner.empty() || (type_callee && (*type_callee)(n->parts) == 't');
        if (!type)
            return;
        // The operand keeps its group: "($C)(x)" reads "(x)" as a group too.
        const uint32_t arg_pos = c.pos;
        UnaryExpr u{"", make_expr(ParenExpr{std::move(c.args[0]), arg_pos}), false, p->pos};
        u.type_tree = std::move(t);
        std::string inner;
        slot(inner, u.type_tree);
        u.op = "(" + (inner.empty() ? render(u.type_tree) : inner) + ")";
        x.v = std::move(u);
    }

    // The walker reads the tree as const. This pass owns the tree.
    void on_expr(const Expr& x)
    {
        if (const auto* l = std::get_if<LambdaExpr>(&x.v))
            params(const_cast<LambdaExpr*>(l)->params);
        else if (const auto* n = std::get_if<NewExpr>(&x.v))
            slot(const_cast<NewExpr*>(n)->type, const_cast<NewExpr*>(n)->type_tree, false);
        else if (const auto* call = std::get_if<CallExpr>(&x.v))
            class_call_to_cast(const_cast<Expr&>(x), *const_cast<CallExpr*>(call));
        else if (const auto* nm = std::get_if<NameExpr>(&x.v); nm && !nm->targ_trees.empty())
        { // "X<A>()": a nested type argument flips as in a declaration in both passes. A top-level counted
            // class flips in the second pass, when the callee is a type ("std.vector<C>()") or has the note
            // [ptr_args] ("std.get<C>(v)"). A C++ function template ("GetComponent<C>()") reads the class.
            // A callee that the probe does not answer keeps the old rule: only a script class flips.
            auto* n = const_cast<NameExpr*>(nm);
            if (callees)
                callees->insert(n->parts);
            const char kind = native && type_callee ? (*type_callee)(n->parts) : 'f';
            TypeRef list;
            list.kind = TypeRef::Kind::Name;
            list.has_args = true;
            list.args = n->targ_trees;
            const bool handle_tpl = !n->parts.empty() && types.is_handle_template(n->parts.back());
            const std::string before = render(list);
            for (TypeRef& a : list.args)
            {
                if (native && kind != 'f' && !handle_tpl) // "std.weak_ptr<C>(x)" holds the class C, not "$C"
                    flip(a, types, true, old_meaning, 1, true, nullptr, nullptr, true);
                flip(a, types, true, old_meaning, 1, kind == 't' ? handle_tpl : true, native);
            }
            if (std::string after = render(list); after != before)
            {
                n->template_args = std::move(after);
                n->targ_trees = std::move(list.args);
            }
        }
        else if (const auto* t = std::get_if<TypeTestExpr>(&x.v))
            slot(const_cast<TypeTestExpr*>(t)->type, const_cast<TypeTestExpr*>(t)->type_tree);
        else if (const auto* u = std::get_if<UnaryExpr>(&x.v); u && !u->type_tree.empty())
        { // a cast "(T)x": the parser makes the op "(T)"
            auto* c = const_cast<UnaryExpr*>(u);
            std::string inner;
            slot(inner, c->type_tree, true, nullptr, true);
            if (!inner.empty()) // the second pass leaves "inner" empty when the tree stays
                c->op = "(" + inner + ")";
        }
    }

    void on_stmt(const Stmt& s)
    {
        if (auto* d = std::get_if<VarDeclStmt>(&const_cast<Stmt&>(s).v))
            slot(d->type, d->type_tree, true, nullptr, !d->is_ref, d->is_ref ? nullptr : &d->weak);
        else if (auto* f = std::get_if<ForOfStmt>(&const_cast<Stmt&>(s).v))
            slot(f->type, f->type_tree, true, nullptr, true);
    }

    void body(BlockStmt& b)
    {
        auto fe = [&](const Expr& e) { on_expr(e); };
        auto fs = [&](const Stmt& s) { on_stmt(s); };
        walk::make_walker(fe, fs).block(b);
    }

    void fn(Method& m)
    {
        slot(m.ret, m.ret_tree, true, &m.script_ret, true);
        params(m.params);
        body(m.body);
    }

    void field(Field& f)
    {
        slot(f.type, f.type_tree, true, &f.script_type, true, &f.weak);
        if (f.init)
            exprs(*f.init);
    }

    void alias(TypeAlias& a)
    {
        slot(a.type, a.type_tree);
        slot(a.resolved, a.resolved_tree);
    }

    void run(ClassDef& cd)
    {
        for (TypeAlias& a : cd.aliases)
            alias(a);
        for (Field& f : cd.fields)
            field(f);
        for (Property& p : cd.props)
        {
            slot(p.type, p.type_tree, true, &p.script_type, true);
            for (std::optional<BlockStmt>* b : {&p.get_body, &p.set_body})
                if (*b)
                    body(**b);
            if (p.init)
                exprs(*p.init);
        }
        for (std::vector<Method>* list : {&cd.methods, &cd.statics})
            for (Method& m : *list)
                fn(m);
        for (Ctor& c : cd.ctors)
        {
            params(c.params);
            for (const ExprP& a : c.base_args)
                if (a)
                    exprs(*a);
            body(c.body);
        }
        for (Method& d : cd.dtors)
            body(d.body);
    }
};

} // namespace

void flip_counted_field(Field& f, const TypeModel& types, bool old_meaning, const NativeHandleFn* native)
{
    FlipPass{types, old_meaning, native}.field(f);
}

void flip_counted_types(Script& sc, const TypeModel& types, bool old_meaning, const std::vector<std::vector<Method>*>& extra_fns,
    const NativeHandleFn* native, const TypeCalleeFn* type_callee, std::set<std::vector<std::string>>* callees,
    const HandleRoleFn* roles)
{
    FlipPass pass{types, old_meaning, native, type_callee, callees, roles};
    for (const ClassDef& cd : sc.classes)
        pass.script_types.insert(cd.name);
    for (const EnumDef& en : sc.enums)
        pass.script_types.insert(en.name);
    for (const TypeAlias& a : sc.aliases)
        pass.script_types.insert(a.name);
    for (const InterfaceDef& d : sc.interfaces)
        pass.script_types.insert(d.name);
    for (std::vector<Method>* list : extra_fns)
        for (Method& m : *list)
            pass.fn(m);
    for (ClassDef& cd : sc.classes)
        pass.run(cd);
    for (InterfaceDef& d : sc.interfaces)
        for (Method& m : d.methods)
            pass.fn(m);
    for (Method& m : sc.fns)
        pass.fn(m);
    for (Field& f : sc.vars)
        pass.field(f);
    for (Field& f : sc.consts)
        pass.field(f);
    for (TypeAlias& a : sc.aliases)
        pass.alias(a);
}

void map_surface_types(ast::TypeRef& t, uint32_t pos, std::string* error)
{
    map_tree(t, pos, true, error);
}

// MIGRATION-TEMP: remove after migration (rule "handle_mark")
void record_handle_mark(const TypeRef& t, bool in_new)
{
    if (!t.handle || !t.handle_end)
        return;
    const std::string name = type_name(t);
    add_migrate_mark(MigrateMarkKind::HandleMark, t.handle_pos, t.handle_end - t.handle_pos, name);
    std::vector<SurfaceUse>* sink = surface_use_sink();
    const GenericContext* gen = surface_generics();
    if (sink && (!gen || gen->record))
        sink->push_back({false, name, t.handle_pos, true, in_new});
}

// MIGRATION-TEMP: remove after migration (rule "handle_mark")
void record_handle_marks(const TypeRef& t)
{
    for (const TypeRef& a : t.args)
        record_handle_marks(a);
    record_handle_mark(t, false);
}

void surface_types(Script& sc, const LineMap& map, Diagnostics& diag)
{
    WeakPass pass{map, diag};
    for (ClassDef& cd : sc.classes)
        pass.run(cd);
    for (InterfaceDef& d : sc.interfaces)
        for (Method& m : d.methods)
        {
            pass.none(m.ret_tree, m.pos);
            for (Param& p : m.params)
                pass.param(p);
        }
    for (Method& m : sc.fns)
        pass.fn(m);
    for (Field& f : sc.vars)
        pass.field(f);
    for (Field& f : sc.consts)
        pass.none(f.type_tree, f.pos);
}

void check_surface_uses(const Script& sc, const TypeModel& types, const LineMap& map, Diagnostics& diag,
    const std::function<std::string(const std::string&)>* qualify)
{
    std::set<std::tuple<uint32_t, bool, std::string>> seen;
    for (const SurfaceUse& u : sc.surface_uses)
    {
        if (!seen.emplace(u.pos, u.is_box, u.inner).second)
            continue;
        if (u.handle_mark)
        {
            // MIGRATION-TEMP: remove after migration (the old handle mark is an error outside "hotc --migrate")
            if (!g_old_handle_mark_is_error || g_migrate_marks)
                continue;
            const bool box = types.is_script_value(u.inner);
            const std::string now = box ? "Box<" + u.inner + ">" : u.inner;
            const std::string written = u.in_new ? "new $" + u.inner + "(" : "$" + u.inner;
            const std::string fix = u.in_new ? "new " + now + "(" : now;
            diag.add(u.pos, map, "write '" + fix + "' for '" + written + "': "
                + (box ? "a box of a struct is Box<S> (rule 'box_struct')" : "a class name is the handle (rule 'handle_mark')")
                + ": run hotc --migrate");
            continue;
        }
        if (u.is_ptr)
        {
            const std::string inner = qualify ? (*qualify)(u.inner) : u.inner;
            if (!types.is_handle_value(inner) && types.value_storage(inner).empty() && !types.is_script_interface(inner))
                diag.add(u.pos, map, "Ptr<T> needs a counted class: '" + u.inner + "' has no counted pointer");
            continue;
        }
        if (u.is_box)
        {
            if (!types.is_script_value(u.inner))
                diag.add(u.pos, map, "Box<S> needs a struct of the script: '" + u.inner + "' is not one");
        }
        // "Value<X>" of a struct or a builtin is X. An interface has no object.
        else if (types.is_script_interface(qualify ? (*qualify)(u.inner) : u.inner))
            diag.add(u.pos, map, "Value<C> needs a class: '" + u.inner + "' is an interface");
    }
}

} // namespace hotc
