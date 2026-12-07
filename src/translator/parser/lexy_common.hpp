// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Shared lexy parts of the script grammars. Only .cpp files and this file include lexy.
//
// All grammars parse the same text buffer with lexy::string_input. A position is a pointer
// into this buffer. The offset of a position is "ptr - state.base". A sub-grammar in another
// translation unit works with "span then call": the parent grammar scans the span of a child
// construct, stores the begin and end offsets and calls a plain function for the span.
//
// The scan helpers (scan_balanced, scan_until, scan_type) never run past the end of the
// input. At the end of the input they raise the error "unexpected end of file".
#pragma once

#include "../ast.h"
#include "../builtin_types.h"
#include "../diag.h"
#include "generics.h"
#include "parser.h"
#include "span.h"

#include <cstdint>
#include <lexy/action/parse.hpp>
#include <lexy/callback.hpp>
#include <lexy/dsl.hpp>
#include <lexy/input/string_input.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace hotc
{
// Defined in surface_types.cpp.
std::string rewrite_surface_types(const std::string& type, uint32_t pos, std::string* error);
} // namespace hotc

namespace hotc::parser
{

namespace dsl = lexy::dsl;

// The error text of the removed attribute "value" on a type use.
inline constexpr const char* kValueRemoved = "[value] is removed; write the type without [value]";

// The state that lexy passes to the callbacks and to the error sink.
struct ParseState
{
    const char* data;  // the first byte of the text
    uint32_t origin;   // the position of the first byte: a position is origin + the index in the text
    const LineMap* map;
    Diagnostics* diag;
    size_t size = 0; // the size of the text that starts at data
    // The template of the type "T[N]" (the module attribute "array", std_ns.h). It is the internal form.
    std::string_view array_tpl = kDefaultArrayTpl;
    // The type aliases in scope, or null (see AliasMap).
    const AliasMap* aliases = nullptr;

    uint32_t offset(const char* p) const { return origin + static_cast<uint32_t>(p - data); }
    // The byte at a position.
    const char* at(uint32_t pos) const { return data + (pos - origin); }
    void error(const char* p, std::string msg) const { diag->add(offset(p), *map, std::move(msg)); }
};

// The input is bytes. No byte is wrong: the old lexer accepted any byte.
using Encoding = lexy::default_encoding;

// One byte of any value.
constexpr auto any_unit = -dsl::lit_b<0xFF> / dsl::lit_b<0xFF>;

// ---------------------------------------------------------------- error tags
// The name member is the text of the error.
#define HOT_ERROR_TAG(NAME, TEXT) \
    struct NAME \
    { \
        [[maybe_unused]] static constexpr auto name = TEXT; \
    }

HOT_ERROR_TAG(e_extern_reserved, "\"extern\" is a reserved word");
HOT_ERROR_TAG(e_unterminated_comment, "unterminated comment");
HOT_ERROR_TAG(e_unterminated_literal, "unterminated string or character literal");
HOT_ERROR_TAG(e_unexpected_eof, "unexpected end of file");
HOT_ERROR_TAG(e_interpolation, "string interpolation is not supported");
HOT_ERROR_TAG(e_use_dot_colons, "use '.' instead of '::'");
// The parse reads the "->" token before it raises this error. "rewind" is the size of the token:
// the report of the error (detail::report) moves back to the start of the token.
struct e_use_dot_arrow
{
    static constexpr auto name = "use '.' instead of '->'";
    static constexpr std::size_t rewind = 2;
};

// ---------------------------------------------------------------- white space
constexpr auto line_comment = LEXY_LIT("//") >> dsl::until(dsl::newline).or_eof();
constexpr auto block_comment = dsl::peek(LEXY_LIT("/*"))
    >> dsl::token(LEXY_LIT("/*") + dsl::until(LEXY_LIT("*/"))).error<e_unterminated_comment>;
// Space and the two comment forms.
constexpr auto ws_rule = dsl::ascii::space | line_comment | block_comment;

// ---------------------------------------------------------------- identifiers
// The same characters as the old lexer.
constexpr auto id = dsl::identifier(dsl::ascii::alpha_underscore, dsl::ascii::word);

constexpr auto kw_using = LEXY_KEYWORD("using", id);
constexpr auto kw_class = LEXY_KEYWORD("class", id);
constexpr auto kw_struct = LEXY_KEYWORD("struct", id);
constexpr auto kw_enum = LEXY_KEYWORD("enum", id);
constexpr auto kw_override = LEXY_KEYWORD("override", id);
constexpr auto kw_virtual = LEXY_KEYWORD("virtual", id);
// "abstract" is a class modifier and a method modifier in a .hot file.
constexpr auto kw_abstract = LEXY_KEYWORD("abstract", id);
// "interface" starts a top-level interface declaration in a .hot file.
constexpr auto kw_interface = LEXY_KEYWORD("interface", id);
// "async" is a method modifier. "await" is a prefix operator. Neither is a name in a .hot file.
constexpr auto kw_async = LEXY_KEYWORD("async", id);
constexpr auto kw_await = LEXY_KEYWORD("await", id);
constexpr auto kw_new = LEXY_KEYWORD("new", id);
constexpr auto kw_public = LEXY_KEYWORD("public", id);
constexpr auto kw_private = LEXY_KEYWORD("private", id);
constexpr auto kw_protected = LEXY_KEYWORD("protected", id);
constexpr auto kw_var = LEXY_KEYWORD("var", id);
constexpr auto kw_foreach = LEXY_KEYWORD("foreach", id);
constexpr auto kw_in = LEXY_KEYWORD("in", id);
// "get" and "set" are the accessor words of a property. They are not names.
// "finally" starts the last block of a try statement.
constexpr auto kw_get = LEXY_KEYWORD("get", id);
constexpr auto kw_set = LEXY_KEYWORD("set", id);
constexpr auto kw_finally = LEXY_KEYWORD("finally", id);
constexpr auto kw_void = LEXY_KEYWORD("void", id);
// "extern", "ref" and "out" are reserved for later use. They are not names.
constexpr auto kw_extern = LEXY_KEYWORD("extern", id);
constexpr auto kw_ref = LEXY_KEYWORD("ref", id);
constexpr auto kw_out = LEXY_KEYWORD("out", id);

// These words are reserved for later use (g_accept_new_reserved in parser.h).
// MIGRATION-TEMP: remove after migration (the new reserved words)
inline constexpr std::string_view kNewReservedWords[] = {
    "unsafe", "checked", "readonly", "internal", "sealed", "string", "object", "typeof", "where"};

inline void check_new_reserved(const ParseState& st, const char* pos, std::string_view name)
{
    if (!g_accept_new_reserved
        && std::find(std::begin(kNewReservedWords), std::end(kNewReservedWords), name) != std::end(kNewReservedWords))
        st.error(pos, "'" + std::string(name) + "' is a reserved word: run hotc --migrate --check to find the names");
}

// The modifier word of a parameter: "in", "ref" or "out". The rule gives a lexeme, or nothing.
constexpr auto param_mode_rule =
    dsl::capture(kw_in) | dsl::capture(kw_ref) | dsl::capture(kw_out) | dsl::else_ >> dsl::nullopt;

// The mode of a modifier word. A missing word (lexy::nullopt) gives "Plain".
inline ast::ParamMode param_mode_of(lexy::nullopt)
{
    return ast::ParamMode::Plain;
}
template <typename Lexeme> ast::ParamMode param_mode_of(const Lexeme& w)
{
    const std::string_view t(w.data(), w.size());
    return t == "in" ? ast::ParamMode::In : t == "ref" ? ast::ParamMode::Ref : ast::ParamMode::Out;
}

// Writes the C++ form of a modifier into the parameter type: "const T&" for In, "T&" for Ref and
// Out. The type text is the type as the script writes it, without the "&".
inline void apply_param_mode(ast::Param& p, ast::ParamMode mode)
{
    p.mode = mode;
    if (p.type.empty())
        return;
    if (mode == ast::ParamMode::In)
        p.type = "const " + p.type + "&";
    else if (mode == ast::ParamMode::Ref || mode == ast::ParamMode::Out)
        p.type += "&";
}

// ---------------------------------------------------------------- literals
// A string or character literal. It has two values: the position after the opening quote
// and the position of the closing quote. A backslash hides the next char. No newline inside.
// The text of "${ ... }" inside a string, after the "${". It ends at the matching "}". It skips
// nested strings, characters and braces, so a string can hold "${f("x")}". A newline is allowed.
struct interp_body : lexy::token_production
{
    static constexpr auto rule = []
    {
        auto str = dsl::lit_c<'"'> >> dsl::loop(dsl::lit_c<'"'> >> dsl::break_ | dsl::lit_c<'\\'> >> dsl::if_(any_unit)
                       | LEXY_LIT("${") >> dsl::recurse<interp_body> | dsl::eof >> dsl::error<e_unterminated_literal>
                       | dsl::else_ >> any_unit);
        auto chr =
            dsl::lit_c<'\''> >> dsl::loop(dsl::lit_c<'\''> >> dsl::break_ | dsl::lit_c<'\\'> >> dsl::if_(any_unit)
                | dsl::eof >> dsl::error<e_unterminated_literal> | dsl::else_ >> any_unit);
        return dsl::loop(dsl::lit_c<'}'> >> dsl::break_ | dsl::eof >> dsl::error<e_unterminated_literal> | str | chr
            | dsl::lit_c<'{'> >> dsl::recurse<interp_body> | dsl::else_ >> any_unit);
    }();
    static constexpr auto value = lexy::noop;
};

// A string literal also skips "${ ... }" (the interpolation, design 7.3).
template <char Quote>
constexpr auto quoted = []
{
    if constexpr (Quote == '"')
    {
        return dsl::lit_c<Quote> >> (dsl::position
                   + dsl::loop(dsl::peek(dsl::lit_c<Quote>) >> dsl::break_ | dsl::lit_c<'\\'> >> dsl::if_(any_unit)
                       | LEXY_LIT("${") >> dsl::p<interp_body>
                       | dsl::peek(dsl::newline) >> dsl::error<e_unterminated_literal>
                       | dsl::eof >> dsl::error<e_unterminated_literal> | dsl::else_ >> any_unit)
                   + dsl::position + dsl::lit_c<Quote>);
    }
    else
    {
        return dsl::lit_c<Quote> >> (dsl::position
                   + dsl::loop(dsl::peek(dsl::lit_c<Quote>) >> dsl::break_ | dsl::lit_c<'\\'> >> dsl::if_(any_unit)
                       | dsl::peek(dsl::newline) >> dsl::error<e_unterminated_literal>
                       | dsl::eof >> dsl::error<e_unterminated_literal> | dsl::else_ >> any_unit)
                   + dsl::position + dsl::lit_c<Quote>);
    }
}();

constexpr auto string_lit = quoted<'"'>;
constexpr auto char_lit = quoted<'\''>;

// ---------------------------------------------------------------- values
// The value of a scan production: the span between the two positions that it produces.
constexpr auto span_value = lexy::bind(lexy::callback<Span>([](const ParseState& st, const char* b, const char* e)
{ return Span{st.offset(b), st.offset(e)}; }),
    lexy::parse_state, lexy::values);

// ---------------------------------------------------------------- scan helpers
// scan_balanced: skips one item inside braces. It counts braces only and skips strings,
// characters and comments. The item is a nested block or one code point.
struct brace_item : lexy::token_production
{
    static constexpr auto rule = []
    {
        auto nested = dsl::lit_c<'{'> >> dsl::loop(dsl::lit_c<'}'> >> dsl::break_
                          | dsl::eof >> dsl::error<e_unexpected_eof> | dsl::else_ >> dsl::recurse<brace_item>);
        return string_lit | char_lit | line_comment | block_comment | nested | dsl::else_ >> any_unit;
    }();
    static constexpr auto value = lexy::noop;
};

// Skips one item for an error recovery: a block, a literal, a comment, a word or a code point.
struct skip_item : lexy::token_production
{
    static constexpr auto rule = dsl::peek(dsl::lit_c<'{'>) >> dsl::p<brace_item> | string_lit | char_lit | line_comment
        | block_comment | dsl::token(id) | dsl::else_ >> any_unit;
    static constexpr auto value = lexy::noop;
};

// Matches "{ ... }". The value is the span between the braces.
struct scan_balanced : lexy::token_production
{
    static constexpr auto rule = dsl::lit_c<'{'> + dsl::position
        + dsl::loop(dsl::peek(dsl::lit_c<'}'>) >> dsl::break_
            | dsl::eof >> dsl::error<e_unexpected_eof> | dsl::else_ >> dsl::p<brace_item>)
        + dsl::position + dsl::lit_c<'}'>;
    static constexpr auto value = span_value;
};

// scan_until: skips one item of an initializer. The depth counts (), [] and {} together.
struct until_item : lexy::token_production
{
    static constexpr auto rule = []
    {
        auto open = dsl::lit_c<'('> / dsl::lit_c<'['> / dsl::lit_c<'{'>;
        auto close = dsl::lit_c<')'> / dsl::lit_c<']'> / dsl::lit_c<'}'>;
        auto nested = open >> dsl::loop(close >> dsl::break_
                          | dsl::eof >> dsl::error<e_unexpected_eof> | dsl::else_ >> dsl::recurse<until_item>);
        return string_lit | char_lit | line_comment | block_comment | nested | dsl::else_ >> any_unit;
    }();
    static constexpr auto value = lexy::noop;
};

// Matches "<Open> ... " up to a terminator at depth zero. The Open rule is a literal.
// The terminator is the ";" of the Cfg type or a closer at depth zero. It stays in the input.
// The value is the span after the opener and before the terminator.
template <typename Cfg> struct scan_until : lexy::token_production
{
    static constexpr auto rule = Cfg::open + dsl::position
        + dsl::loop(dsl::peek(Cfg::term) >> dsl::break_
            | dsl::eof >> dsl::error<e_unexpected_eof> | dsl::else_ >> dsl::p<until_item>)
        + dsl::position;
    static constexpr auto value = span_value;
};

// scan_type: skips one item of a type. The depth counts <>, () and [] on its own.
// A ">>" counts as two closers. The tokens "->", ">=", ">>=" and so on are not closers.
constexpr auto type_ops = dsl::literal_set(LEXY_LIT("<<="), LEXY_LIT(">>="), LEXY_LIT("..."), LEXY_LIT("::"),
    LEXY_LIT("->"), LEXY_LIT("++"), LEXY_LIT("--"), LEXY_LIT("+="), LEXY_LIT("-="), LEXY_LIT("*="), LEXY_LIT("/="),
    LEXY_LIT("%="), LEXY_LIT("=="), LEXY_LIT("!="), LEXY_LIT("<="), LEXY_LIT(">="), LEXY_LIT("&&"), LEXY_LIT("||"),
    LEXY_LIT("<<"), LEXY_LIT("&="), LEXY_LIT("|="), LEXY_LIT("^="), LEXY_LIT("=>"));

struct type_item : lexy::token_production
{
    static constexpr auto rule = []
    {
        auto nest = [](auto open, auto close)
        {
            return open >> dsl::loop(close >> dsl::break_
                       | dsl::eof >> dsl::error<e_unexpected_eof> | dsl::else_ >> dsl::recurse<type_item>);
        };
        return string_lit | char_lit | line_comment | block_comment | type_ops | nest(dsl::lit_c<'('>, dsl::lit_c<')'>)
            | nest(dsl::lit_c<'['>, dsl::lit_c<']'>) | nest(dsl::lit_c<'<'>, dsl::lit_c<'>'>)
            | dsl::lit_c<'`'> >> dsl::error<e_interpolation> | dsl::else_ >> any_unit;
    }();
    static constexpr auto value = lexy::noop;
};

// Matches a type up to a terminator at depth zero. The terminator stays in the input.
// The value is the span of the type. The span can be empty.
template <typename Cfg> struct scan_type : lexy::token_production
{
    static constexpr auto rule = dsl::position
        + dsl::loop(type_ops | dsl::peek(Cfg::term) >> dsl::break_
            | dsl::eof >> dsl::error<e_unexpected_eof> | dsl::else_ >> dsl::p<type_item>)
        + dsl::position;
    static constexpr auto value = span_value;
};

// The name of a "Type name" parameter: an identifier before a "," or a ")".
// A "=" after the name starts a default value.
constexpr auto param_name_ahead = id + dsl::whitespace(ws_rule) + (dsl::lit_c<','> / dsl::lit_c<')'> / dsl::lit_c<'='>);

// Matches the type of a "Type name" parameter. The scan stops before the name.
// The name is the last identifier before a "," or a ")" at depth zero.
// An identifier after a "." is part of the type, so "std.string" is a type and not a name.
// The value is the span of the type. The span is empty when the parameter has no type.
struct scan_param_type : lexy::token_production
{
    static constexpr auto rule = dsl::position
        + dsl::loop(dsl::peek(param_name_ahead) >> dsl::break_
            | dsl::peek(dsl::lit_c<','> / dsl::lit_c<')'>) >> dsl::break_ | type_ops
            | dsl::lit_c<'.'> >> dsl::if_(dsl::token(id)) | dsl::token(id)
            | dsl::eof >> dsl::error<e_unexpected_eof> | dsl::else_ >> dsl::p<type_item>)
        + dsl::position;
    static constexpr auto value = span_value;
};

// ---------------------------------------------------------------- plain text helpers
inline bool is_id0(char c)
{
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
inline bool is_id(char c)
{
    return is_id0(c) || std::isdigit(static_cast<unsigned char>(c));
}
inline bool is_digit(char c)
{
    return std::isdigit(static_cast<unsigned char>(c)) != 0;
}

// A "." after the name "std" is a scope of the configurable standard namespace. The text then
// holds the placeholder "\x01std::" (see std_ns.h). The function marks the name that ends the text.
// A "std" after a "." or a "::" is a member name and stays.
inline void mark_std_scope(std::string& out)
{
    const std::size_t n = out.size();
    if (n >= 3 && out.compare(n - 3, 3, "std") == 0
        && (n == 3 || !(is_id(out[n - 4]) || out[n - 4] == ':' || out[n - 4] == '\x01')))
        out.insert(n - 3, "\x01");
}

// Appends the scope separator "::" to a qualified name.
inline void append_scope(std::string& out)
{
    mark_std_scope(out);
    out += "::";
}

// True when the text has only white space and comments.
inline bool only_blank(std::string_view s)
{
    size_t i = 0;
    while (i < s.size())
    {
        if (std::isspace(static_cast<unsigned char>(s[i])))
        {
            ++i;
        }
        else if (s.compare(i, 2, "//") == 0)
        {
            while (i < s.size() && s[i] != '\n')
                ++i;
        }
        else if (s.compare(i, 2, "/*") == 0)
        {
            size_t e = s.find("*/", i + 2);
            i = e == std::string_view::npos ? s.size() : e + 2;
        }
        else
        {
            return false;
        }
    }
    return true;
}

// The text of a type: the tokens, joined like the old join_type function.
// A space goes between two words and after a comma. The comments and the white space go away.
// A "." between two names is a scope separator in the script. The result has "::" in its place.
// So the type text is C++ text. The rest of the translator compares it with the spelling
// of libclang, which uses "::". The script has no "::". If the text has one, *colons is the
// offset of the first one. The caller reports the error.
inline std::string type_text(std::string_view s, std::size_t* colons = nullptr)
{
    static const char* const p3[] = {"<<=", ">>=", "...", nullptr};
    static const char* const p2[] = {"::", "->", "++", "--", "+=", "-=", "*=", "/=", "%=", "==", "!=", "<=", ">=", "&&",
        "||", "<<", ">>", "&=", "|=", "^=", "=>", nullptr};
    std::string out;
    bool prev_word = false, prev_comma = false, have_prev = false, prev_operand = false;
    size_t i = 0;
    const size_t n = s.size();
    while (i < n)
    {
        const char c = s[i];
        if (std::isspace(static_cast<unsigned char>(c)))
        {
            ++i;
            continue;
        }
        if (s.compare(i, 2, "//") == 0)
        {
            while (i < n && s[i] != '\n')
                ++i;
            continue;
        }
        if (s.compare(i, 2, "/*") == 0)
        {
            size_t e = s.find("*/", i + 2);
            i = e == std::string_view::npos ? n : e + 2;
            continue;
        }
        const size_t b = i;
        bool word = false;
        if (is_id0(c))
        {
            while (i < n && is_id(s[i]))
                ++i;
            word = true;
        }
        else if (is_digit(c) || (c == '.' && i + 1 < n && is_digit(s[i + 1]) && !prev_operand))
        {
            const bool hex = c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X');
            while (i < n)
            {
                const char d = s[i];
                if (is_id(d) || d == '.')
                    ++i;
                else if ((d == '+' || d == '-') && !hex && (s[i - 1] == 'e' || s[i - 1] == 'E'))
                    ++i;
                else
                    break;
            }
            word = true;
        }
        else if (c == '"' || c == '\'')
        {
            ++i;
            while (i < n && s[i] != c)
            {
                if (s[i] == '\\')
                    ++i;
                ++i;
            }
            i = i < n ? i + 1 : n;
        }
        else
        {
            size_t len = 1;
            for (int k = 0; p3[k]; ++k)
                if (s.compare(i, 3, p3[k]) == 0)
                    len = 3;
            if (len == 1)
                for (int k = 0; p2[k]; ++k)
                    if (s.compare(i, 2, p2[k]) == 0)
                        len = 2;
            i += len;
        }
        std::string_view tok = s.substr(b, i - b);
        if (tok == "::" && colons && *colons == std::string_view::npos)
            *colons = b;
        if (tok == ".")
        {
            tok = "::";
            mark_std_scope(out);
        }
        if (have_prev && ((prev_word && word) || prev_comma))
            out += ' ';
        out += tok;
        have_prev = true;
        prev_word = word;
        prev_comma = tok == ",";
        prev_operand = word || tok == ")" || tok == "]";
    }
    return out;
}

// Replaces each name in a type text by the target of its type alias ("using A = T;"). A name
// after "::" or after the std placeholder is a member name and stays. A number stays. The targets
// of the map are free of aliases, so one pass is enough.
inline std::string apply_aliases(const AliasMap& aliases, const std::string& t)
{
    GenericContext* gen = generic_context();
    if (aliases.empty() && !gen)
        return t;
    std::string out;
    std::size_t i = 0;
    const std::size_t n = t.size();
    while (i < n)
    {
        if (is_digit(t[i]))
        {
            while (i < n && (is_id(t[i]) || t[i] == '.'))
                out += t[i++];
            continue;
        }
        if (!is_id0(t[i]))
        {
            out += t[i++];
            continue;
        }
        const std::size_t b = i;
        while (i < n && is_id(t[i]))
            ++i;
        const std::string word = t.substr(b, i - b);
        const bool member = (out.size() >= 2 && out.compare(out.size() - 2, 2, "::") == 0)
            || (!out.empty() && out.back() == '\x01');
        // A use of a generic: "Box<int>" becomes the generated name (generics.h). The alias map
        // wins for a bare name: in an instantiation, the own name is an alias of the generated name.
        if (!member && gen && gen->find(word))
        {
            std::size_t k = i;
            while (k < n && t[k] == ' ')
                ++k;
            if (k < n && t[k] == '<')
            {
                int depth = 0;
                std::size_t e = k;
                for (; e < n; ++e)
                {
                    if (t[e] == '<')
                        ++depth;
                    else if (t[e] == '>' && --depth == 0)
                        break;
                }
                if (e < n)
                {
                    const std::string inner = apply_aliases(aliases, t.substr(k + 1, e - k - 1));
                    out += gen->use(word, inner, gen->at);
                    i = e + 1;
                    continue;
                }
            }
            else if (!aliases.count(word))
                gen->bare(word, gen->at);
        }
        const auto it = member ? aliases.end() : aliases.find(word);
        out += it == aliases.end() ? word : it->second;
    }
    return out;
}

// The canonical text of a type: the aliases become the C++ names ("ulong" and "uint64" give
// "uint64_t"). An old C++ spelling such as "unsigned int" is an error with a hint at "pos".
// A type alias of the script ("using A = T;") becomes its target.
inline std::string canonical_type_at(const ParseState& st, const char* pos, const std::string& t)
{
    std::string error;
    std::string r = canonical_type(t, &error);
    if (!error.empty())
        st.error(pos, error);
    if (GenericContext* gen = generic_context())
        gen->at = st.offset(pos);
    if (st.aliases)
        r = apply_aliases(*st.aliases, r);
    // Value<C>, Box<S> and Weak<T> (surface_types.h): the internal forms.
    std::string surface_error;
    r = hotc::rewrite_surface_types(r, st.offset(pos), &surface_error);
    if (!surface_error.empty())
        st.error(pos, surface_error);
    return r;
}

// The largest size of a fixed-size array: 1 << 24 values.
constexpr std::uint64_t max_array_size = std::uint64_t{1} << 24;

// Rewrites the fixed-size array types of a type text. "T[N]" becomes the array template of the
// state ("std::array<T, N>" by default). "T[M][N]" nests the template: the default gives
// "std::array<std::array<T, N>, M>". N is an integer literal. The element type starts at the
// beginning of the text or after a "<", a "," or a "(". A "[]", a size that is not an integer
// literal, a size of 0 and a size above "max_array_size" are errors at "pos". If "report" is
// false, the function does not report the errors and leaves the text of the bad array as it is.
inline std::string array_types(
    const ParseState& st, const char* pos, const std::string& t, bool report = true, bool view_ok = true)
{
    if (t.find('[') == std::string::npos)
        return t;
    std::string out;
    std::size_t start = 0; // the start of the current element type in "out"
    std::size_t i = 0;
    int paren = 0; // the depth inside "(...)": a function signature, where a "T[]" is a parameter and not storage
    while (i < t.size())
    {
        const char c = t[i];
        if (c != '[')
        {
            out += c;
            ++i;
            paren += c == '(' ? 1 : c == ')' ? -1 : 0;
            if (c == '<' || c == ',' || c == '(')
            {
                start = out.size();
                while (i < t.size() && t[i] == ' ')
                    out += t[i++];
                start = out.size();
            }
            continue;
        }
        std::vector<std::string> dims;
        std::size_t j = i;
        bool bad = false;
        while (j < t.size() && t[j] == '[')
        {
            const std::size_t e = t.find(']', j);
            if (e == std::string::npos)
            {
                bad = true;
                break;
            }
            const std::string size = t.substr(j + 1, e - j - 1);
            const bool literal = !size.empty() && std::all_of(size.begin(), size.end(), is_digit);
            if (!literal)
            {
                // "T[]" is a view. The text stays as it is. A later pass checks where it is legal.
                if (size.empty() && (view_ok || paren > 0))
                {
                    bad = true;
                    break;
                }
                if (report)
                    st.error(pos,
                        size.empty() ? "T[] is a view; a field needs std.vector<T> or T[N]"
                                     : "the size of an array must be an integer literal");
                bad = true;
                break;
            }
            // The value stops growing above the limit, so a long digit string does not overflow.
            std::uint64_t value = 0;
            for (const char d : size)
                if (value <= max_array_size)
                    value = value * 10 + static_cast<std::uint64_t>(d - '0');
            if (value < 1 || value > max_array_size)
            {
                if (report)
                    st.error(pos,
                        value < 1 ? "the size of an array must be at least 1"
                                  : "the size of an array must be at most " + std::to_string(max_array_size));
                bad = true;
                break;
            }
            dims.push_back(std::to_string(value)); // no leading zeros: C++ reads "010" as octal
            j = e + 1;
        }
        if (bad)
        {
            out += c;
            ++i;
            continue;
        }
        std::string elem = out.substr(start);
        for (std::size_t k = dims.size(); k-- > 0;)
            elem = array_type_text(st.array_tpl, elem, dims[k]);
        out.resize(start);
        out += elem;
        i = j;
    }
    return out;
}

// Checks the marks of a type text. A "$" needs a class type, so "$int" is an error. A "?" cannot
// follow a "*" or a "$T", because a pointer and a handle are already nullable. The text is the
// text of type_text, before the aliases. The errors are at "pos".
inline void check_type_marks(const ParseState& st, const char* pos, const std::string& t)
{
    const bool handle = !t.empty() && t[0] == '$';
    std::size_t i = 0;
    if (handle)
    {
        std::size_t e = 1;
        while (e < t.size() && is_id(t[e]))
            ++e;
        const std::string word = t.substr(1, e - 1);
        if (word == "void" || builtin_cpp_name(word))
        {
            st.error(pos, "\"$\" needs a class type");
            return;
        }
        i = 1;
    }
    bool nullable = handle; // the last mark at depth zero is a "*" or the base of a "$T"
    int depth = 0;
    for (; i < t.size(); ++i)
    {
        const char c = t[i];
        if (c == '<' || c == '(' || c == '[')
        {
            if (depth == 0 && c == '[')
                nullable = false;
            ++depth;
        }
        else if (c == '>' || c == ')' || c == ']')
        {
            --depth;
        }
        else if (depth == 0 && c == '*')
        {
            nullable = true;
        }
        else if (depth == 0 && c == '?')
        {
            if (nullable)
            {
                st.error(pos, "\"?\" cannot follow a pointer or handle; T* and $T are already nullable");
                return;
            }
        }
    }
}

// The type text of a span. An empty type is an error. A "::" is an error: the script uses ".".
// A "T[]" is an error when "view_ok" is false.
inline std::string type_of_span(const ParseState& st, Span sp, bool view_ok = true)
{
    const std::string_view raw(st.at(sp.begin), sp.end - sp.begin);
    if (only_blank(raw))
        st.error(st.at(sp.begin), "expected a type");
    std::size_t colons = std::string_view::npos;
    std::string t = type_text(raw, &colons);
    if (colons != std::string_view::npos)
        st.error(st.at(sp.begin + colons), e_use_dot_colons::name);
    const std::size_t amp = raw.find('&');
    if (amp != std::string_view::npos)
        st.error(st.at(sp.begin + amp), "\"&\" is not a type suffix; write ref T x");
    check_type_marks(st, st.at(sp.begin), t);
    return array_types(st, st.at(sp.begin), canonical_type_at(st, st.at(sp.begin), t), true, view_ok);
}

// Rewrites the scope separators of the raw text of template arguments: "." between two names
// becomes "::". A number such as "1.5" and a pack "..." stay. If the text has a "::", the
// function reports the error at the first one. "begin" is the position of the text.
inline std::string scope_text(const ParseState& st, const char* begin, std::string_view t)
{
    const std::size_t colons = t.find("::");
    if (colons != std::string_view::npos)
        st.error(begin + colons, e_use_dot_colons::name);
    std::string out;
    for (std::size_t i = 0; i < t.size(); ++i)
    {
        const bool scope =
            t[i] == '.' && i > 0 && i + 1 < t.size() && (is_id(t[i - 1]) || t[i - 1] == '>') && is_id0(t[i + 1]);
        if (scope)
            append_scope(out);
        else
            out += t[i];
    }
    return out;
}

// ---------------------------------------------------------------- error sink
namespace detail
{

inline void add_unique(const ParseState& st, const char* pos, std::string msg)
{
    const uint32_t off = st.offset(pos);
    // A recovery rule can raise the same error again at the same place. Keep one.
    if (!st.diag->items.empty() && st.diag->items.back().pos == off && st.diag->items.back().msg == msg)
        return;
    st.diag->add(off, *st.map, std::move(msg));
}

template <typename Reader> void report(const ParseState& st, const lexy::error<Reader, lexy::expected_literal>& e)
{
    add_unique(st, e.position(), "expected '" + std::string(e.string(), e.length()) + "'");
}

template <typename Reader> void report(const ParseState& st, const lexy::error<Reader, lexy::expected_keyword>& e)
{
    add_unique(st, e.position(), "expected '" + std::string(e.string(), e.length()) + "'");
}

template <typename Reader> void report(const ParseState& st, const lexy::error<Reader, lexy::expected_char_class>& e)
{
    add_unique(st, e.position(), std::string("expected ") + e.name());
}

// A generic error. A range that is not empty is the found text.
template <typename Reader, typename Tag> void report(const ParseState& st, const lexy::error<Reader, Tag>& e)
{
    std::string msg = e.message();
    // The found text is left out when it is empty or has a control char (a NUL or a line end).
    const std::string found(e.begin(), e.end());
    const bool plain = !found.empty() && std::none_of(found.begin(), found.end(), [](char c) {
        return static_cast<unsigned char>(c) < 0x20 || c == 0x7f;
    });
    if (plain)
        msg += ", found '" + found + "'";
    const char* pos = e.position();
    // The sink gets a generic error, so the code finds the tag by its text.
    if (e.template is<e_use_dot_arrow>())
        pos -= e_use_dot_arrow::rewind;
    add_unique(st, pos, std::move(msg));
}

} // namespace detail

// Parses the whole text with the root production. Each error goes to the diagnostics.
// The result has a value when the parse recovered from all errors.
template <typename Production, typename Input> auto parse_with_diag(const Input& input, const ParseState& st)
{
    auto sink = lexy::callback<void>([&st](const auto&, const auto& e) { detail::report(st, e); });
    return lexy::parse<Production>(input, st, sink);
}

} // namespace hotc::parser
