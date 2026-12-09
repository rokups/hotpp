// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The type grammar: the tokens of a type become an ast::TypeRef. The steps after the grammar
// (names, aliases, generics, surface types) work on the tree. render() makes the type text.
//
//   type   = base [params]           with params: a function type "int(int)"
//   base   = words [targs] marks
//   words  = word {word}             the last one is the name: "unsigned int", "ref $Weapon"
//                                    a first word "readonly" is the C++ "const": "readonly T*"
//   word   = ["$"] qname
//   qname  = id {"." id}             a "::" is an error and reads as "."
//   targs  = "<" [targ {"," targ}] ">"
//   targ   = digits | type
//   params = "(" [param {"," param}] ")"
//   param  = base [id]               the name of the parameter is optional: "int(int count)"
//   marks  = {"*" | "?" | "[" [digits | id] "]" | "&"}   the "&" is an error
#include "lexy_common.hpp"
#include "migrate_marks.h" // MIGRATION-TEMP: remove after migration (rule "const_ptr")

#include "../std_ns.h"

#include <type_traits>

namespace hotc
{

namespace ast
{

namespace
{

std::string join(const std::vector<TypeRef>& list, size_t from, bool raw_arrays)
{
    std::string out;
    for (size_t i = from; i < list.size(); ++i)
        out += (i > from ? ", " : "") + render(list[i], raw_arrays);
    return out;
}

} // namespace

bool view_tree(const TypeRef& t)
{
    if (!t.marks.empty())
        return t.marks.back().kind == TypeRef::Mark::Kind::Array && t.marks.back().span;
    return t.kind == TypeRef::Kind::Name && type_name(t) == "std::string_view";
}

std::string type_name(const TypeRef& t)
{
    std::string out;
    for (size_t i = 0; i < t.path.size(); ++i)
        out += (i ? "::" : "") + t.path[i];
    return out;
}

std::string render(const TypeRef& t, bool raw_arrays)
{
    std::string s;
    switch (t.kind)
    {
    case TypeRef::Kind::None:
        return s;
    case TypeRef::Kind::Number:
        s = t.path.empty() ? std::string() : t.path[0];
        break;
    case TypeRef::Kind::Func:
        s = render(t.args[0], raw_arrays) + "(";
        for (size_t i = 1; i < t.args.size(); ++i)
        {
            const TypeRef& a = t.args[i];
            // A space goes only between two words: "Foo* name" is "Foo*name", as the old text was.
            const bool word_end = a.kind == TypeRef::Kind::Name && a.marks.empty() && !a.has_args;
            s += (i > 1 ? ", " : "") + render(a, raw_arrays) + (a.name.empty() ? "" : (word_end ? " " : "") + a.name);
        }
        s += ")";
        break;
    case TypeRef::Kind::Name:
        for (const std::string& w : t.words)
            s += w + ' ';
        if (t.handle)
            s += '$';
        for (size_t i = 0; i < t.path.size(); ++i)
        {
            if (i)
                s += "::";
            else if (t.path.size() > 1 && t.path[0] == "std")
                s += '\x01'; // the configurable standard namespace (std_ns.h)
            s += t.path[i];
        }
        if (t.has_args)
            s += "<" + join(t.args, 0, raw_arrays) + ">";
        break;
    }
    for (size_t i = 0; i < t.marks.size();)
    {
        const TypeRef::Mark& m = t.marks[i];
        if (!raw_arrays && m.fixed())
        {
            // "T[M][N]" gives the template of the template: the last size is the inner one.
            size_t e = i;
            while (e < t.marks.size() && t.marks[e].fixed())
                ++e;
            for (size_t k = e; k-- > i;)
                s = array_type_text(t.array_tpl, s, std::to_string(t.marks[k].size));
            i = e;
            continue;
        }
        switch (m.kind)
        {
        case TypeRef::Mark::Kind::Pointer:
            s += '*';
            break;
        case TypeRef::Mark::Kind::Optional:
            s += '?';
            break;
        case TypeRef::Mark::Kind::Amp:
            s += '&';
            break;
        case TypeRef::Mark::Kind::Array:
            s += "[" + m.text + "]";
            break;
        }
        ++i;
    }
    if (t.mode == ParamMode::In)
        s = "const " + s + "&";
    else if (t.mode == ParamMode::Ref || t.mode == ParamMode::Out)
        s += "&";
    return s;
}

} // namespace ast

namespace parser
{

namespace
{

using ast::TypeRef;
using Mark = TypeRef::Mark;

HOT_ERROR_TAG(e_expected_type, "expected a type");

struct tg_ident : lexy::token_production
{
    static constexpr auto rule = id;
    static constexpr auto value = lexy::as_string<std::string>;
};

// "::" is an error: the script writes ".". The parse goes on.
struct tg_colons
{
    static constexpr auto rule = dsl::position + LEXY_LIT("::");
    static constexpr auto value = lexy::bind(
        lexy::callback<void>([](const ParseState& st, const char* p)
    {
        if (!st.cpp_type)
            st.error(p, e_use_dot_colons::name);
    }),
        lexy::parse_state, lexy::values);
};

// A part of a name and the end of its text: the end of a token is before the blanks after it.
struct Part
{
    std::string text;
    const char* end = nullptr;
};

struct tg_part : lexy::token_production
{
    static constexpr auto rule = id >> dsl::position; // a branch: the list sees a trailing "."
    static constexpr auto value =
        lexy::callback<Part>([](auto lexeme, const char* e) { return Part{std::string(lexeme.begin(), lexeme.end()), e}; });
};

// The placeholder "{Name}" of an entry type: one part. The script type grammar reports it.
struct tg_brace_part
{
    static constexpr auto rule
        = dsl::position + dsl::lit_c<'{'> + dsl::p<tg_ident> + dsl::lit_c<'}'> + dsl::position;
    static constexpr auto value = lexy::bind(
        lexy::callback<Part>([](const ParseState& st, const char* p, std::string&& name, const char* e)
    {
        if (!st.cpp_type)
            st.error(p, e_expected_type::name);
        return Part{"{" + name + "}", e};
    }),
        lexy::parse_state, lexy::values);
};

struct tg_qname
{
    static constexpr auto rule = dsl::list(
        dsl::peek(dsl::lit_c<'{'>) >> dsl::p<tg_brace_part> | dsl::p<tg_part>, dsl::sep(dsl::lit_c<'.'> | dsl::peek(LEXY_LIT("::")) >> dsl::p<tg_colons>));
    static constexpr auto value = lexy::as_list<std::vector<Part>>;
};

struct Word
{
    bool handle = false;
    std::vector<std::string> parts;
    uint32_t pos = 0, end = 0; // the script offsets of the "$" or the first part, and after the last part
};

struct tg_word
{
    static constexpr auto rule = dsl::position + dsl::flag(dsl::lit_c<'$'>) + dsl::p<tg_qname>;
    static constexpr auto value = lexy::bind(lexy::callback<Word>([](const ParseState& st, const char* p, bool handle,
                                                 std::vector<Part>&& parts)
    {
        Word w{handle, {}, st.offset(p), st.offset(parts.back().end)};
        for (Part& part : parts)
            w.parts.push_back(std::move(part.text));
        return w;
    }),
        lexy::parse_state, lexy::values);
};

struct tg_words
{
    static constexpr auto rule = dsl::list(dsl::peek(dsl::ascii::alpha_underscore / dsl::lit_c<'$'> / dsl::lit_c<'{'>) >> dsl::p<tg_word>);
    static constexpr auto value = lexy::as_list<std::vector<Word>>;
};

struct tg_number
{
    static constexpr auto rule = dsl::position + dsl::capture(dsl::digits<>);
    static constexpr auto value = lexy::bind(lexy::callback<TypeRef>([](const ParseState& st, const char* p, auto lex)
    {
        TypeRef t;
        t.kind = TypeRef::Kind::Number;
        t.path.emplace_back(lex.begin(), lex.end());
        t.pos = st.offset(p);
        return t;
    }),
        lexy::parse_state, lexy::values);
};

struct tg_type;

struct tg_targ
{
    static constexpr auto rule = dsl::peek(dsl::digit<>) >> dsl::p<tg_number> | dsl::else_ >> dsl::recurse<tg_type>;
    static constexpr auto value = lexy::forward<TypeRef>;
};

// The arguments and the position of the closing ">".
struct Targs
{
    std::vector<TypeRef> args;
    const char* close = nullptr;
};

struct tg_targs
{
    static constexpr auto rule = dsl::lit_c<'<'>
        + dsl::terminator(dsl::position(dsl::lit_c<'>'>)).opt_list(dsl::p<tg_targ>, dsl::sep(dsl::lit_c<','>));
    static constexpr auto value = lexy::as_list<std::vector<TypeRef>> >> lexy::callback<Targs>(
        [](std::vector<TypeRef>&& args, const char* close) { return Targs{std::move(args), close}; },
        [](lexy::nullopt, const char* close) { return Targs{{}, close}; });
};

struct tg_pointer
{
    static constexpr auto rule = dsl::lit_c<'*'>;
    static constexpr auto value = lexy::callback<Mark>([] { return Mark{Mark::Kind::Pointer}; });
};

struct tg_optional
{
    static constexpr auto rule = dsl::lit_c<'?'>;
    static constexpr auto value = lexy::callback<Mark>([] { return Mark{Mark::Kind::Optional}; });
};

struct tg_amp
{
    static constexpr auto rule = dsl::position + dsl::lit_c<'&'>;
    static constexpr auto value = lexy::bind(lexy::callback<Mark>([](const ParseState& st, const char* p)
    {
        st.error(p, "\"&\" is not a type suffix; write ref T x");
        return Mark{Mark::Kind::Amp};
    }),
        lexy::parse_state, lexy::values);
};

struct tg_size_literal
{
    static constexpr auto rule = dsl::capture(dsl::digits<>);
    static constexpr auto value = lexy::callback<Mark>([](auto lex)
    {
        Mark m{Mark::Kind::Array, true};
        m.text.assign(lex.begin(), lex.end());
        // The value stops growing above the limit, so a long digit string does not overflow.
        for (const char d : m.text)
            if (m.size <= max_array_size)
                m.size = m.size * 10 + static_cast<uint64_t>(d - '0');
        return m;
    });
};

struct tg_size_name
{
    static constexpr auto rule = dsl::p<tg_ident>;
    static constexpr auto value =
        lexy::callback<Mark>([](std::string&& name) { return Mark{Mark::Kind::Array, false, 0, std::move(name)}; });
};

struct tg_size_view
{
    static constexpr auto rule = dsl::position + dsl::lit_c<']'>;
    static constexpr auto value = lexy::bind(lexy::callback<Mark>([](const ParseState& st, const char* p)
    {
        Mark m{Mark::Kind::Array};
        m.pos = st.offset(p) - 1; // the "[" is the byte before the "]"
        return m;
    }),
        lexy::parse_state, lexy::values);
};

struct tg_array
{
    static constexpr auto rule = dsl::lit_c<'['>
        >> (dsl::peek(dsl::lit_c<']'>) >> dsl::p<tg_size_view>
            | dsl::else_ >> ((dsl::peek(dsl::digit<>) >> dsl::p<tg_size_literal> | dsl::else_ >> dsl::p<tg_size_name>)
                + dsl::lit_c<']'>));
    static constexpr auto value = lexy::forward<Mark>;
};

struct tg_marks
{
    static constexpr auto rule = dsl::opt(dsl::list(dsl::peek(dsl::lit_c<'*'>) >> dsl::p<tg_pointer>
        | dsl::peek(dsl::lit_c<'?'>) >> dsl::p<tg_optional> | dsl::peek(dsl::lit_c<'['>) >> dsl::p<tg_array>
        | dsl::peek(dsl::lit_c<'&'>) >> dsl::p<tg_amp>));
    static constexpr auto value = lexy::as_list<std::vector<Mark>>;
};

// The parts of a type before the parameters of a function type.
struct Base
{
    uint32_t pos = 0;
    uint32_t name_end = 0; // the offset after the name and its arguments
    uint32_t args_end = 0; // the offset of the closing ">"
    std::vector<Word> words;
    bool has_args = false;
    std::vector<TypeRef> args;
    std::vector<Mark> marks;
    std::string array_tpl;
};

TypeRef tree_of(Base&& b)
{
    TypeRef t;
    t.kind = TypeRef::Kind::Name;
    t.pos = b.pos;
    for (size_t i = 0; i < b.words.size(); ++i)
    {
        if (b.words[i].handle && !t.handle)
        { // MIGRATION-TEMP: remove after migration (rule "handle_mark")
            t.handle_pos = b.words[i].pos;
            // shortcut: with "<args>" the end is after the blanks behind ">"; upgrade when a generic struct box needs it.
            t.handle_end = b.has_args ? b.name_end : b.words[i].end;
        }
        t.handle = t.handle || b.words[i].handle;
        TypeRef part;
        part.path = std::move(b.words[i].parts);
        if (i == 0 && i + 1 < b.words.size() && !b.words[i].handle && part.path == std::vector<std::string>{"readonly"})
        {
            t.readonly = true;
            t.words.push_back("const");
        }
        else if (i + 1 < b.words.size())
            t.words.push_back(ast::type_name(part));
        else
            t.path = std::move(part.path);
    }
    t.has_args = b.has_args;
    t.args_end = b.args_end; // MIGRATION-TEMP: remove after migration (rule "counted_ptr_type")
    t.args = std::move(b.args);
    t.marks = std::move(b.marks);
    t.array_tpl = std::move(b.array_tpl);
    return t;
}

struct tg_base
{
    static constexpr auto rule = dsl::position
        + (dsl::peek(dsl::ascii::alpha_underscore / dsl::lit_c<'$'> / dsl::lit_c<'{'>) >> dsl::p<tg_words> | dsl::error<e_expected_type>)
        + dsl::opt(dsl::peek(dsl::lit_c<'<'>) >> dsl::p<tg_targs>) + dsl::position + dsl::p<tg_marks>;
    static constexpr auto value = lexy::bind(lexy::callback<Base>([](const ParseState& st, const char* p,
                                                 std::vector<Word>&& words, auto&& targs, const char* e, std::vector<Mark>&& marks)
    {
        Base b;
        b.pos = st.offset(p);
        b.name_end = st.offset(e);
        b.words = std::move(words);
        if constexpr (!std::is_same_v<std::decay_t<decltype(targs)>, lexy::nullopt>)
        {
            b.has_args = true;
            b.args = std::move(targs.args);
            b.args_end = st.offset(targs.close);
        }
        b.marks = std::move(marks);
        for (const Mark& m : b.marks)
            if (m.kind == Mark::Kind::Array)
                b.array_tpl = std::string(st.array_tpl);
        return b;
    }),
        lexy::parse_state, lexy::values);
};

// A parameter of a function type. Without a name after the marks, the last of two or more plain
// words is the name: "Foo foo".
struct tg_param
{
    static constexpr auto rule =
        dsl::p<tg_base> + dsl::opt(dsl::peek(dsl::ascii::alpha_underscore) >> dsl::p<tg_ident>);
    static constexpr auto value = lexy::callback<TypeRef>([](Base&& b, std::string&& name)
    {
        TypeRef t = tree_of(std::move(b));
        t.name = std::move(name);
        return t;
    },
        [](Base&& b, lexy::nullopt)
    {
        std::string name;
        if (b.words.size() >= 2 && !b.has_args && b.marks.empty() && !b.words.back().handle
            && b.words.back().parts.size() == 1)
        {
            name = std::move(b.words.back().parts[0]);
            b.words.pop_back();
        }
        TypeRef t = tree_of(std::move(b));
        t.name = std::move(name);
        return t;
    });
};

struct tg_params
{
    static constexpr auto rule =
        dsl::lit_c<'('> + dsl::terminator(dsl::lit_c<')'>).opt_list(dsl::p<tg_param>, dsl::sep(dsl::lit_c<','>));
    static constexpr auto value = lexy::as_list<std::vector<TypeRef>>;
};

struct tg_type
{
    static constexpr auto rule = dsl::p<tg_base> + dsl::opt(dsl::peek(dsl::lit_c<'('>) >> dsl::p<tg_params>);
    static constexpr auto value = lexy::callback<TypeRef>([](Base&& b, lexy::nullopt) { return tree_of(std::move(b)); },
        [](Base&& b, std::vector<TypeRef>&& params)
    {
        TypeRef f;
        f.kind = TypeRef::Kind::Func;
        f.pos = b.pos;
        f.args.push_back(tree_of(std::move(b)));
        for (TypeRef& a : params)
            f.args.push_back(std::move(a));
        return f;
    });
};

struct type_root
{
    static constexpr auto whitespace = ws_rule;
    static constexpr auto rule = dsl::whitespace(ws_rule) + dsl::p<tg_type> + dsl::eof;
    static constexpr auto value = lexy::forward<TypeRef>;
};

struct targs_root
{
    static constexpr auto whitespace = ws_rule;
    static constexpr auto rule = dsl::whitespace(ws_rule) + dsl::p<tg_targs> + dsl::eof;
    static constexpr auto value = lexy::callback<std::vector<TypeRef>>([](Targs&& t) { return std::move(t.args); });
};

lexy::string_input<Encoding> input_of(const ParseState& st, Span sp)
{
    return lexy::string_input<Encoding>(st.at(sp.begin), sp.end - sp.begin);
}

// The builtin names of a Name tree, as canonical_type maps them in a type text: the words and the
// first part of the path. A run of C++ integer words ("unsigned int") is an error and stays.
void canon_names(TypeRef& t, std::string* error)
{
    for (TypeRef& a : t.args)
        canon_names(a, error);
    if (t.kind != TypeRef::Kind::Name || t.path.empty())
        return;
    std::vector<std::string*> seq;
    for (std::string& w : t.words)
        seq.push_back(&w);
    seq.push_back(&t.path[0]);
    for (size_t i = 0; i < seq.size();)
    {
        std::string& w = *seq[i];
        if (!builtin_detail::is_cpp_int_word(w))
        {
            const char* cpp = builtin_cpp_name(w);
            // The built-in template "Task<T>" is the class hot::Task.
            if (!cpp && w == "Task" && i + 1 == seq.size() && t.path.size() == 1 && t.has_args)
                cpp = "hot::Task";
            if (cpp)
                w = cpp;
            ++i;
            continue;
        }
        size_t e = i + 1;
        while (e < seq.size() && builtin_detail::is_cpp_int_word(*seq[e]))
            ++e;
        if (e - i >= 2 || w == "unsigned" || w == "signed")
        {
            std::vector<std::string> run;
            std::string raw;
            for (size_t k = i; k < e; ++k)
            {
                run.push_back(*seq[k]);
                raw += (k > i ? " " : "") + *seq[k];
            }
            if (error && error->empty())
                *error = "'" + raw + "' is not a script type; use '" + builtin_detail::script_name_for_run(run) + "'";
        }
        else if (const char* cpp = builtin_cpp_name(w))
            w = cpp;
        i = e;
    }
}

// Replaces the alias name of a tree by the target tree.
void substitute(TypeRef& t, const TypeRef& target)
{
    TypeRef r = target;
    r.handle = r.handle || t.handle;
    r.words.insert(r.words.begin(), t.words.begin(), t.words.end());
    r.path.insert(r.path.end(), t.path.begin() + 1, t.path.end());
    if (t.has_args && !r.has_args)
    {
        r.has_args = true;
        r.args = std::move(t.args);
    }
    r.marks.insert(r.marks.end(), t.marks.begin(), t.marks.end());
    if (!t.array_tpl.empty())
        r.array_tpl = t.array_tpl;
    r.mode = t.mode;
    r.pos = t.pos;
    r.args_end = 0; // MIGRATION-TEMP: remove after migration (rule "counted_ptr_type"): the offsets of the target are elsewhere
    t = std::move(r);
}

// MIGRATION-TEMP: remove after migration (rule "const_ptr")
// The word "const" of each "const T*" in the tree. The word is the first token of its tree.
// Returns true when the tree has one.
bool record_const_ptr_marks(const TypeRef& t)
{
    if (g_no_const_ptr_marks)
        return false;
    bool found = false;
    for (const TypeRef& a : t.args)
        found = record_const_ptr_marks(a) || found;
    if (t.kind == TypeRef::Kind::Name && !t.readonly && !t.words.empty() && t.words[0] == "const" && !t.marks.empty()
        && t.marks[0].kind == Mark::Kind::Pointer)
    {
        add_migrate_mark(MigrateMarkKind::ConstPtr, t.pos, 5, "readonly");
        found = true;
    }
    return found;
}

} // namespace

void check_type_marks(const ParseState& st, const char* pos, const TypeRef& t)
{
    if (t.handle && t.kind == TypeRef::Kind::Name && t.words.empty())
    {
        const std::string& w = t.path[0];
        if (w == "void" || builtin_cpp_name(w))
        {
            st.error(pos, "\"$\" needs a class type");
            return;
        }
    }
    bool nullable = t.handle; // the last mark is a "*" or the base of a "$T"
    for (const Mark& m : t.marks)
    {
        if (m.kind == Mark::Kind::Pointer)
            nullable = true;
        else if (m.kind == Mark::Kind::Array)
            nullable = false;
        else if (m.kind == Mark::Kind::Optional && nullable)
        {
            st.error(pos, "\"?\" cannot follow a pointer or handle; T* and a class handle T are already nullable");
            return;
        }
    }
}

// "span_ok": a Span<T> is valid here. A container argument is not such a place.
void check_type_arrays(const ParseState& st, const char* pos, const TypeRef& t, bool view_ok, bool span_ok)
{
    for (size_t i = 0; i < t.marks.size(); ++i)
    {
        const Mark& m = t.marks[i];
        if (m.kind != Mark::Kind::Array)
            continue;
        const bool view = !m.literal && m.text.empty();
        const bool in_array = i + 1 < t.marks.size() && t.marks[i + 1].kind == Mark::Kind::Array;
        if (view && m.span && (!view_ok || !span_ok || in_array))
            st.error(pos, "Span<T> is not valid as a field, a container element or an array element");
        if (view) // a counted array "T[]" is valid in each place
            continue;
        if (!m.literal)
            st.error(pos, "the size of an array must be an integer literal");
        else if (m.size < 1 || m.size > max_array_size)
            st.error(pos,
                m.size < 1 ? "the size of an array must be at least 1"
                           : "the size of an array must be at most " + std::to_string(max_array_size));
    }
    for (size_t i = 0; i < t.args.size(); ++i)
    {
        const bool func_param = t.kind == TypeRef::Kind::Func && i > 0;
        check_type_arrays(st, pos, t.args[i], view_ok || func_param, t.kind == TypeRef::Kind::Func && (span_ok || i > 0));
    }
}

ast::TypeRef parse_type_tree(const ParseState& st, Span sp)
{
    auto r = parse_with_diag<type_root>(input_of(st, sp), st);
    return r.has_value() ? std::move(r).value() : ast::TypeRef{};
}

bool parse_type_args(const ParseState& st, Span sp, std::vector<ast::TypeRef>& out)
{
    auto r = parse_with_diag<targs_root>(input_of(st, sp), st);
    if (!r.has_value())
        return false;
    out = std::move(r).value();
    return true;
}

void apply_alias_tree(const AliasMap& aliases, ast::TypeRef& t, GenericContext* gen)
{
    for (TypeRef& a : t.args)
        apply_alias_tree(aliases, a, gen);
    // A name after a scope is a member name. The "std" scope is the standard namespace.
    if (t.kind != TypeRef::Kind::Name || t.path.empty() || (t.path.size() > 1 && t.path[0] == "std"))
        return;
    const std::string& word = t.path[0];
    // A use of a generic: "Box<int>" becomes the generated name (generics.h). The alias map wins
    // for a bare name: in an instantiation, the own name is an alias of the generated name.
    if (gen && gen->find(word))
    {
        if (t.has_args && t.path.size() == 1)
        {
            std::string name = gen->use(word, t.args, gen->at, true);
            if (!name.empty())
            {
                t.path = {std::move(name)};
                t.has_args = false;
                t.args.clear();
            }
            return;
        }
        if (!aliases.count(word))
            gen->bare(word, gen->at);
    }
    const auto it = aliases.find(word);
    if (it != aliases.end())
        substitute(t, it->second);
}

bool tree_mentions(const ast::TypeRef& t, const std::string& name)
{
    for (const TypeRef& a : t.args)
        if (tree_mentions(a, name))
            return true;
    if (t.kind != TypeRef::Kind::Name || t.path.empty())
        return false;
    for (const std::string& w : t.words)
        if (w == name)
            return true;
    return !(t.path.size() > 1 && t.path[0] == "std") && t.path[0] == name;
}

void canonical_tree(const ParseState& st, const char* pos, ast::TypeRef& t)
{
    std::string error;
    canon_names(t, &error);
    if (!error.empty())
        st.error(pos, error);
    if (GenericContext* gen = generic_context())
        gen->at = st.offset(pos);
    // MIGRATION-TEMP: remove after migration (rule "const_ptr": "const T*" is an error outside "hotc --migrate")
    if (record_const_ptr_marks(t) && g_old_interop_form_is_error && !g_migrate_marks)
        st.error(pos, "write 'readonly T*' for 'const T*' (rule 'const_ptr'): run hotc --migrate");
    // MIGRATION-TEMP: remove after migration (rule "handle_mark")
    // Before the aliases: an alias target has the offsets of its own declaration.
    // shortcut: "$A" of an alias or a generic of a struct gets "A", not Box<A>; upgrade when a script has one.
    record_handle_marks(t);
    if (st.aliases)
        apply_alias_tree(*st.aliases, t, generic_context());
    // Value<C>, Box<S> and Weak<T> (surface_types.h): the internal forms.
    std::string surface_error;
    map_surface_types(t, st.offset(pos), &surface_error);
    if (!surface_error.empty())
        st.error(pos, surface_error);
}

ast::TypeRef type_tree_of_span(const ParseState& st, Span sp, bool view_ok)
{
    ast::TypeRef t = parse_type_tree(st, sp);
    if (t.empty())
        return t;
    const char* pos = st.at(sp.begin);
    check_type_marks(st, pos, t);
    canonical_tree(st, pos, t);
    check_type_arrays(st, pos, t, view_ok, view_ok);
    return t;
}

} // namespace parser
} // namespace hotc
