// Script generics: the scan of the declarations and the table of the instantiations (generics.h).
#include "generics.h"

#include "../ast_walk.h"
#include "../builtin_types.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace hotc
{

namespace
{

bool id0(char c)
{
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
bool idc(char c)
{
    return id0(c) || std::isdigit(static_cast<unsigned char>(c));
}

// The script name of one word of a canonical type: "int32_t" gives "int".
std::string script_word(const std::string& w)
{
    for (const BuiltinType& b : builtin_types())
        if (w == b.cpp)
            return b.script;
    return w;
}

// A lexical token of the scan: a word, a literal, or one punctuation character ("=>" is one token).
struct Tok
{
    std::string text;
    uint32_t pos = 0;
    bool word = false;
};

// The tokens of a ".hot" text without comments. A string or a character literal is one token "\"".
std::vector<Tok> tokens(const std::string& t, uint32_t origin)
{
    std::vector<Tok> out;
    const size_t n = t.size();
    size_t i = 0;
    while (i < n)
    {
        const char c = t[i];
        // The C locale blank characters. A long run of blanks (the import padding) costs one pass.
        if (c == ' ' || (c >= '\t' && c <= '\r'))
        {
            do
                ++i;
            while (i < n && (t[i] == ' ' || (t[i] >= '\t' && t[i] <= '\r')));
            continue;
        }
        if (c == '/' && i + 1 < n && t[i + 1] == '/')
        {
            while (i < n && t[i] != '\n')
                ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && t[i + 1] == '*')
        {
            const size_t e = t.find("*/", i + 2);
            i = e == std::string::npos ? n : e + 2;
            continue;
        }
        const uint32_t at = origin + static_cast<uint32_t>(i);
        if (c == '"' && i > 0 && t[i - 1] == '$')
        {
            // An interpolated string: "{expr}" can hold strings and braces.
            ++i;
            while (i < n && t[i] != '"')
            {
                if (t[i] == '\\')
                    i += 2;
                else if (t[i] == '{' && i + 1 < n && t[i + 1] == '{')
                    i += 2;
                else if (t[i] == '{')
                {
                    int depth = 1;
                    ++i;
                    while (i < n && depth > 0)
                    {
                        if (t[i] == '"')
                        {
                            ++i;
                            while (i < n && t[i] != '"')
                                i += t[i] == '\\' ? 2 : 1;
                        }
                        else if (t[i] == '{')
                            ++depth;
                        else if (t[i] == '}')
                            --depth;
                        ++i;
                    }
                }
                else
                    ++i;
            }
            ++i;
            out.push_back({"\"", at, false});
            continue;
        }
        if (c == '"' || (c == '\'' && (i == 0 || !idc(t[i - 1]))))
        {
            ++i;
            while (i < n && t[i] != c)
                i += t[i] == '\\' ? 2 : 1;
            ++i;
            out.push_back({"\"", at, false});
            continue;
        }
        if (id0(c))
        {
            const size_t b = i;
            while (i < n && idc(t[i]))
                ++i;
            out.push_back({t.substr(b, i - b), at, true});
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)))
        {
            while (i < n && (idc(t[i]) || t[i] == '.' || t[i] == '\''))
                ++i;
            out.push_back({"0", at, false});
            continue;
        }
        if (c == '=' && i + 1 < n && t[i + 1] == '>')
        {
            out.push_back({"=>", at, false});
            i += 2;
            continue;
        }
        out.push_back({std::string(1, c), at, false});
        ++i;
    }
    return out;
}

// "<" Name { "," Name } ">" at tokens[k] ("<" is tokens[k]). Gives the index after ">", or 0.
size_t param_list(const std::vector<Tok>& ts, size_t k, std::vector<std::string>* names)
{
    if (k >= ts.size() || ts[k].text != "<")
        return 0;
    ++k;
    for (;;)
    {
        if (k >= ts.size() || !ts[k].word)
            return 0;
        if (names)
            names->push_back(ts[k].text);
        ++k;
        if (k < ts.size() && ts[k].text == ">")
            return k + 1;
        if (k >= ts.size() || ts[k].text != ",")
            return 0;
        ++k;
    }
}

// The list "<T : Shape, U>" at "k" (a constraint in the list). Gives the index after the ">" and
// the parameter names, or 0 if the list is not a parameter list with a ":".
size_t constrained_list(const std::vector<Tok>& ts, size_t k, std::vector<std::string>* names = nullptr)
{
    if (k >= ts.size() || ts[k].text != "<")
        return 0;
    bool colon = false;
    std::vector<std::string> found;
    for (int depth = 0; k < ts.size(); ++k)
    {
        const std::string& x = ts[k].text;
        if (x == "<")
            ++depth;
        else if (x == ">" && --depth == 0)
        {
            if (colon && names)
                *names = std::move(found);
            return colon ? k + 1 : 0;
        }
        else if (x == ":")
            colon = true;
        else if (x == "(" || x == ")" || x == "{" || x == "}" || x == ";" || x == "=")
            return 0;
        else if (depth == 1 && ts[k].word && (ts[k - 1].text == "<" || ts[k - 1].text == ","))
            found.push_back(x);
    }
    return 0;
}

// A "where" clause after the head of a generic, from "k" up to the body ("{", "=>" or ";"). Gives
// the index of "where" and sets "body" to the index of the body token, or gives 0.
size_t where_clause(const std::vector<Tok>& ts, size_t k, size_t& body)
{
    size_t w = 0;
    for (int parens = 0; k < ts.size(); ++k)
    {
        const std::string& x = ts[k].text;
        if (x == "(")
            ++parens;
        else if (x == ")")
            --parens;
        else if (parens == 0 && (x == "{" || x == "=>" || x == ";"))
        {
            body = k;
            return w;
        }
        else if (parens == 0 && x == "where" && ts[k].word && w == 0)
            w = k;
    }
    return 0;
}

const char* const kNoConstraints =
    "a constraint in the type parameter list is not supported. Write a clause after the head: 'where T : Shape'";

// The clauses "where T : A, B where U : C" from the token "w" up to the body token "body". Each
// named type gives one constraint with the span of its tokens in "text".
std::vector<GenericConstraint> where_constraints(const std::vector<Tok>& ts, size_t w, size_t body, const std::string& text,
    uint32_t origin, const std::vector<std::string>& params, const GenericContext& err)
{
    std::vector<GenericConstraint> out;
    size_t k = w;
    while (k < body)
    {
        if (ts[k].text != "where" || k + 3 >= body || !ts[k + 1].word || ts[k + 2].text != ":")
        {
            err.error(ts[k].pos, "a constraint has the form 'where T : Shape, IDraw'");
            return out;
        }
        const std::string& param = ts[k + 1].text;
        if (std::find(params.begin(), params.end(), param) == params.end())
            err.error(ts[k + 1].pos, "'" + param + "' in the 'where' clause is not a type parameter of the generic");
        for (k += 3; k < body; ++k)
        {
            const size_t first = k;
            for (int angles = 0; k < body; ++k)
            {
                const std::string& x = ts[k].text;
                if (x == "<")
                    ++angles;
                else if (x == ">")
                    --angles;
                else if (angles == 0 && (x == "," || (x == "where" && ts[k].word)))
                    break;
            }
            const std::string& head = ts[first].text;
            if (k == first)
                err.error(ts[first].pos, "a constraint has the form 'where T : Shape, IDraw'");
            else if (head == "new" || ((head == "class" || head == "struct") && k == first + 1))
                err.error(ts[first].pos, "the constraint kind '" + (head == "new" ? std::string("new()") : head)
                        + "' is not supported. Name a base class or an interface: 'where T : Shape'");
            else
            {
                uint32_t end = ts[k].pos;
                while (end > ts[first].pos && std::isspace(static_cast<unsigned char>(text[end - origin - 1])))
                    --end;
                out.push_back({param, {}, ts[first].pos, end});
            }
            if (k >= body || ts[k].text != ",")
                break;
        }
    }
    return out;
}

bool is_keyword_before_call(const std::string& w)
{
    static const std::set<std::string> kw = {"return", "new", "await", "throw", "in", "is", "as", "case", "else", "operator"};
    return kw.count(w) != 0;
}

// True when the token before a function name ends a return type.
bool ends_type(const Tok& t)
{
    if (t.word)
        return !is_keyword_before_call(t.text);
    return t.text == ">" || t.text == "]" || t.text == "?" || t.text == "*" || t.text == "&";
}

void blank(std::string& text, uint32_t origin, uint32_t b, uint32_t e)
{
    for (uint32_t i = b - origin; i < e - origin && i < text.size(); ++i)
        if (text[i] != '\n')
            text[i] = ' ';
}

} // namespace

GenericContext*& generic_context()
{
    static thread_local GenericContext* ctx = nullptr;
    return ctx;
}

const GenericDecl* GenericContext::find(const std::string& name) const
{
    for (const GenericDecl& d : decls)
        if (d.name == name)
            return &d;
    return nullptr;
}

void GenericContext::error(uint32_t pos, std::string msg) const
{
    if (!diag)
        return;
    for (const Diag& d : diag->items)
        if (d.pos == pos && d.msg == msg)
            return;
    if (map)
        diag->add(pos, *map, std::move(msg));
    else
    {
        Diag d;
        d.pos = pos;
        d.msg = std::move(msg);
        diag->items.push_back(std::move(d));
    }
}

std::string display_type(const std::string& t)
{
    std::string out;
    for (size_t i = 0; i < t.size();)
    {
        if (t[i] == '\x01')
        {
            ++i;
            continue;
        }
        if (t.compare(i, 2, "::") == 0)
        {
            out += '.';
            i += 2;
            continue;
        }
        if (id0(t[i]))
        {
            const size_t b = i;
            while (i < t.size() && idc(t[i]))
                ++i;
            out += script_word(t.substr(b, i - b));
            continue;
        }
        if (t[i] == ',')
        {
            out += ", ";
            ++i;
            while (i < t.size() && t[i] == ' ')
                ++i;
            continue;
        }
        out += t[i++];
    }
    return out;
}

void GenericContext::bare(const std::string& name, uint32_t pos)
{
    const GenericDecl* d = find(name);
    if (!d)
        return;
    if (d->kind == GenericDecl::Kind::Fn)
        bare_fns[pos] = name; // a call can infer the type arguments
    else
        error(pos, "the generic type '" + name + "' needs type arguments: write '" + name + "<...>'");
}

// The "*" and "?" marks of the tree that the instance name keeps: the pre-order index of each node
// with a mark, then "P" for "*" and "O" for "?". "MyGen<Node*>" and "MyGen<Node>" thus get two names.
static void mark_tags(const ast::TypeRef& t, size_t& index, std::string& out)
{
    const size_t at = index++;
    bool first = true;
    for (const ast::TypeRef::Mark& m : t.marks)
        if (m.kind == ast::TypeRef::Mark::Kind::Pointer || m.kind == ast::TypeRef::Mark::Kind::Optional)
        {
            if (std::exchange(first, false))
                out += std::to_string(at);
            out += m.kind == ast::TypeRef::Mark::Kind::Pointer ? 'P' : 'O';
        }
    for (const ast::TypeRef& a : t.args)
        mark_tags(a, index, out);
}

std::string GenericContext::use(const std::string& name, const std::vector<ast::TypeRef>& trees, uint32_t pos, bool raw_arrays)
{
    const GenericDecl* d = find(name);
    const std::string text;
    if (!d)
        return text;
    std::vector<std::string> args;
    for (const ast::TypeRef& t : trees)
        args.push_back(ast::render(t, raw_arrays));
    if (args.empty())
        args.emplace_back(); // "name<>": one empty argument
    if (args.size() != d->params.size())
    {
        error(pos, "the generic '" + name + "' has " + std::to_string(d->params.size()) + " type parameter"
            + (d->params.size() == 1 ? "" : "s") + ", not " + std::to_string(args.size()));
        return text;
    }
    std::string mangled = name, display = name + "<";
    for (size_t i = 0; i < args.size(); ++i)
    {
        if (args[i].empty())
        {
            error(pos, "a type argument of '" + name + "' is empty");
            return text;
        }
        const std::string shown = display_type(args[i]);
        display += (i ? ", " : "") + shown;
        // Each run of other characters becomes one "_". A "$" is "H" (a handle).
        mangled += "_G_";
        bool sep = false;
        for (char c : shown)
        {
            if (idc(c) && c != '_')
            {
                mangled += c;
                sep = false;
            }
            else if (c == '$')
                mangled += "H";
            else if (!sep && c != ' ')
            {
                mangled += '_';
                sep = true;
            }
        }
        while (!mangled.empty() && mangled.back() == '_')
            mangled.pop_back();
        std::string tags;
        size_t index = 0;
        if (i < trees.size())
            mark_tags(trees[i], index, tags);
        if (!tags.empty())
            mangled += "_M" + tags;
    }
    display += ">";
    for (const GenericInst& g : insts)
        if (g.mangled == mangled)
        {
            if (g.decl != static_cast<size_t>(d - decls.data()) || g.args != args)
            {
                error(pos, "the instantiations '" + g.display + "' and '" + display + "' get the same C++ name '" + mangled
                    + "'. Rename a type");
                return text;
            }
            return mangled;
        }
    if (!record)
    {
        // The syntax pass: the inference reads the type arguments of "Bag<T>" in a signature.
        if (std::none_of(dry.begin(), dry.end(), [&](const GenericInst& g) { return g.mangled == mangled; }))
            dry.push_back(GenericInst{static_cast<size_t>(d - decls.data()), {}, trees, mangled});
        return mangled;
    }
    if (names.count(mangled))
    {
        error(pos, "the instantiation '" + display + "' gets the C++ name '" + mangled
            + "', and a declaration of the module has this name. Rename the declaration");
        return text;
    }
    if (depth >= kMaxGenericDepth)
    {
        error(pos, "the instantiation '" + display + "' is too deep (more than " + std::to_string(kMaxGenericDepth)
            + " levels). A generic uses itself with a larger type argument");
        return text;
    }
    GenericInst g;
    g.decl = static_cast<size_t>(d - decls.data());
    g.args = std::move(args);
    g.arg_trees = trees;
    g.mangled = mangled;
    g.display = std::move(display);
    g.pos = pos;
    g.depth = depth + 1;
    insts.push_back(std::move(g));
    return mangled;
}

std::vector<GenericDecl> scan_generics(std::string& text, uint32_t origin, const LineMap& map, Diagnostics& diag)
{
    std::vector<GenericDecl> out;
    const std::vector<Tok> ts = tokens(text, origin);
    GenericContext err;
    err.diag = &diag;
    err.map = &map;
    int braces = 0, parens = 0;
    bool in_init = false; // after "=" or "=>" of a declaration, up to the ";"
    bool type_body = false; // the brace of depth 1 is the body of a class, a struct or an interface
    bool item_is_type = false; // the item at depth 0 has the word class, struct or interface
    uint32_t item_begin = 0;
    GenericDecl* open = nullptr; // the generic declaration of the item at depth 0
    auto close_item = [&](uint32_t end)
    {
        if (open)
            open->item_end = end;
        open = nullptr;
        item_is_type = false;
        type_body = false;
        in_init = false;
        item_begin = end;
    };
    // The "where" clauses. The scan keeps their constraints and blanks them for the parse. A
    // clause of a generic method ("params" null) goes without a second error.
    auto take_where = [&](size_t from, const std::vector<std::string>* params)
    {
        std::vector<GenericConstraint> out;
        size_t body = 0;
        if (const size_t w = where_clause(ts, from, body))
        {
            if (params)
                out = where_constraints(ts, w, body, text, origin, *params, err);
            blank(text, origin, ts[w].pos, ts[body].pos);
        }
        return out;
    };
    for (size_t k = 0; k < ts.size(); ++k)
    {
        const Tok& t = ts[k];
        if (t.text == "(" || t.text == "[")
            ++parens;
        else if (t.text == ")" || t.text == "]")
            --parens;
        else if (t.text == "{")
        {
            if (braces == 0)
                type_body = item_is_type && !in_init;
            ++braces;
            continue;
        }
        else if (t.text == "}")
        {
            --braces;
            if (braces == 1)
                in_init = false;
            if (braces <= 0)
            {
                braces = 0;
                if (!in_init)
                    close_item(t.pos + 1);
            }
            continue;
        }
        const bool decl_depth = parens == 0 && (braces == 0 || (braces == 1 && type_body));
        if (!decl_depth)
            continue;
        if (t.text == ";")
        {
            if (braces == 0)
                close_item(t.pos + 1);
            in_init = false;
            continue;
        }
        if (t.text == "=" || t.text == "=>")
        {
            in_init = true;
            continue;
        }
        if (in_init || !t.word)
            continue;
        const bool is_type_kw = t.text == "class" || t.text == "struct";
        if (braces == 0 && (is_type_kw || t.text == "interface" || t.text == "enum"))
        {
            item_is_type = t.text != "enum";
            if (k + 2 >= ts.size() || !ts[k + 1].word || ts[k + 2].text != "<")
                continue;
            if (ts[k + 3 < ts.size() ? k + 3 : k + 2].text == "*")
                continue; // a stub "class Name<*>;"
            const Tok& name = ts[k + 1];
            std::vector<std::string> params;
            size_t after = param_list(ts, k + 2, &params);
            if (after == 0 && is_type_kw)
                if ((after = constrained_list(ts, k + 2, &params)) != 0)
                    err.error(ts[k + 2].pos, kNoConstraints);
            if (!is_type_kw)
            {
                err.error(name.pos, std::string("a generic ") + t.text + " is not supported. Only a struct, a class and a free function can be generic");
                if (after != 0)
                    blank(text, origin, ts[k + 2].pos, ts[after - 1].pos + 1);
                continue;
            }
            if (after == 0)
            {
                err.error(ts[k + 2].pos, "a type parameter of a generic is a plain name: 'struct Box<T>'");
                continue;
            }
            std::vector<GenericConstraint> constraints = take_where(after, &params);
            if (after < ts.size() && ts[after].text == ";")
            {
                err.error(name.pos, "a generic class needs a body");
                continue;
            }
            GenericDecl d;
            d.kind = t.text == "struct" ? GenericDecl::Kind::Struct : GenericDecl::Kind::Class;
            d.name = name.text;
            d.params = std::move(params);
            d.constraints = std::move(constraints);
            d.item_begin = item_begin;
            d.name_pos = name.pos;
            blank(text, origin, ts[k + 2].pos, ts[after - 1].pos + 1);
            out.push_back(std::move(d));
            open = &out.back();
            k = after - 1;
            continue;
        }
        // "Name<T>(" after a return type: a generic function, or a generic method in a type body.
        if (k == 0 || !ends_type(ts[k - 1]) || k + 1 >= ts.size() || ts[k + 1].text != "<")
            continue;
        std::vector<std::string> params;
        size_t after = param_list(ts, k + 1, &params);
        if (after == 0)
        {
            after = constrained_list(ts, k + 1, &params);
            if (after == 0 || after >= ts.size() || ts[after].text != "(")
                continue;
            err.error(ts[k + 1].pos, kNoConstraints);
        }
        if (after >= ts.size() || ts[after].text != "(")
            continue;
        std::vector<GenericConstraint> constraints = take_where(after, braces == 1 ? nullptr : &params);
        if (braces == 1)
        {
            err.error(t.pos, "a generic method is not supported. Use a generic free function or a generic class");
            blank(text, origin, ts[k + 1].pos, ts[after - 1].pos + 1);
            k = after - 1;
            continue;
        }
        if (t.text == "main")
        {
            err.error(t.pos, "the function 'main' cannot be generic");
            continue;
        }
        GenericDecl d;
        d.kind = GenericDecl::Kind::Fn;
        d.name = t.text;
        d.params = std::move(params);
        d.constraints = std::move(constraints);
        d.item_begin = item_begin;
        d.name_pos = t.pos;
        blank(text, origin, ts[k + 1].pos, ts[after - 1].pos + 1);
        out.push_back(std::move(d));
        open = &out.back();
        k = after - 1;
    }
    if (open)
        open->item_end = origin + static_cast<uint32_t>(text.size());
    // A parameter name is unique and is not a type of the language.
    for (GenericDecl& d : out)
    {
        std::set<std::string> seen;
        for (const std::string& p : d.params)
        {
            if (!seen.insert(p).second)
                err.error(d.name_pos, "the type parameter '" + p + "' of '" + d.name + "' is a duplicate");
            else if (builtin_cpp_name(p) || p == "void" || p == "var" || p == "string")
                err.error(d.name_pos, "the type parameter '" + p + "' of '" + d.name + "' is a type of the language. Use another name");
        }
    }
    return out;
}

std::vector<uint32_t> find_generic_uses(const std::string& text, uint32_t origin, const std::string& name)
{
    std::vector<uint32_t> out;
    const std::vector<Tok> ts = tokens(text, origin);
    for (size_t k = 0; k + 1 < ts.size(); ++k)
        if (ts[k].word && ts[k].text == name && ts[k + 1].text == "<" && (k == 0 || ts[k - 1].text != "."))
            out.push_back(ts[k].pos);
    return out;
}

namespace
{

using ast::TypeRef;

TypeRef named(std::vector<std::string> path)
{
    TypeRef t;
    t.kind = TypeRef::Kind::Name;
    t.path = std::move(path);
    return t;
}

// True when the marks of "a" from the index "ab" on are the marks "b".
bool same_marks(const std::vector<TypeRef::Mark>& a, size_t ab, const std::vector<TypeRef::Mark>& b)
{
    if (a.size() - ab != b.size())
        return false;
    for (size_t i = 0; i < b.size(); ++i)
        if (a[ab + i].kind != b[i].kind || a[ab + i].text != b[i].text)
            return false;
    return true;
}

// The equality of two type trees. The positions and the parameter names do not count.
bool same_tree(const TypeRef& a, const TypeRef& b)
{
    if (a.kind != b.kind || a.handle != b.handle || a.words != b.words || a.path != b.path || a.has_args != b.has_args
        || a.args.size() != b.args.size() || !same_marks(a.marks, 0, b.marks))
        return false;
    for (size_t i = 0; i < a.args.size(); ++i)
        if (!same_tree(a.args[i], b.args[i]))
            return false;
    return true;
}

// The index of the type parameter that the tree "p" names, or npos.
size_t param_of(const TypeRef& p, const std::vector<std::string>& params)
{
    if (p.kind != TypeRef::Kind::Name || p.path.size() != 1 || p.has_args || !p.words.empty())
        return std::string::npos;
    const auto it = std::find(params.begin(), params.end(), p.path[0]);
    return it == params.end() ? std::string::npos : static_cast<size_t>(it - params.begin());
}

// The inference of one body (doc/generics.md). It walks the body in the order of the text and
// keeps the declared type tree of each local.
struct Infer
{
    GenericContext& gen;
    const ast::Script& script;
    const ast::ClassDef* cls;
    std::vector<std::map<std::string, TypeRef>> scopes{1};

    const ast::ClassDef* class_named(const TypeRef& t) const
    {
        if (t.kind != TypeRef::Kind::Name || t.path.size() != 1 || t.has_args || !t.marks.empty())
            return nullptr;
        if (cls && cls->name == t.path[0])
            return cls;
        for (const ast::ClassDef& c : script.classes)
            if (c.name == t.path[0])
                return &c;
        return nullptr;
    }

    // The field "name" of the class "c" or of its script bases.
    const TypeRef* field(const ast::ClassDef* c, const std::string& name) const
    {
        for (int guard = 0; c && guard < 64; ++guard, c = class_named(c->base_tree))
            for (const ast::Field& f : c->fields)
                if (f.name == name && !f.type_tree.empty())
                    return &f.type_tree;
        return nullptr;
    }

    // The return tree of the method "name" of "c" or of its script bases.
    // shortcut: the first overload gives the type, upgrade when overloads differ in the return type.
    const TypeRef* method(const ast::ClassDef* c, const std::string& name) const
    {
        for (int guard = 0; c && guard < 64; ++guard, c = class_named(c->base_tree))
            for (const auto* list : {&c->methods, &c->statics})
                for (const ast::Method& m : *list)
                    if (m.name == name && !m.ret_tree.empty())
                        return &m.ret_tree;
        return nullptr;
    }

    // The instantiation that the tree names: "Bag_G_int", or "Bag_G_T" of a signature.
    const GenericInst* inst_of(const TypeRef& t) const
    {
        if (t.kind != TypeRef::Kind::Name || t.path.size() != 1 || t.has_args)
            return nullptr;
        for (const auto* list : {&gen.insts, &gen.dry})
            for (const GenericInst& g : *list)
                if (g.mangled == t.path[0])
                    return &g;
        return nullptr;
    }

    // "t" with each type parameter of "d" replaced by its type argument. The marks of the use stay.
    TypeRef substitute(const TypeRef& t, const GenericDecl& d, const std::vector<TypeRef>& args, uint32_t pos)
    {
        const size_t k = param_of(t, d.params);
        if (k != std::string::npos && k < args.size())
        {
            TypeRef out = args[k];
            out.handle = out.handle || t.handle;
            out.marks.insert(out.marks.end(), t.marks.begin(), t.marks.end());
            return out;
        }
        TypeRef out = t;
        if (const GenericInst* g = inst_of(t))
        {
            const GenericInst copy = *g; // gen.use can grow the lists
            std::vector<TypeRef> inner;
            for (const TypeRef& a : copy.arg_trees)
                inner.push_back(substitute(a, d, args, pos));
            const std::string name = gen.use(gen.decls[copy.decl].name, inner, pos, false);
            if (name.empty())
                return {};
            out.path = {name};
            return out;
        }
        for (TypeRef& a : out.args)
            a = substitute(a, d, args, pos);
        return out;
    }

    TypeRef name_tree(const std::string& n) const
    {
        for (auto s = scopes.rbegin(); s != scopes.rend(); ++s)
            if (const auto it = s->find(n); it != s->end())
                return it->second;
        if (n == "true" || n == "false")
            return named({"bool"});
        if (const TypeRef* f = field(cls, n))
            return *f;
        for (const auto* list : {&script.vars, &script.consts})
            for (const ast::Field& f : *list)
                if (f.name == n)
                    return f.type_tree;
        return {};
    }

    TypeRef member(const TypeRef& owner, const std::string& name) const
    {
        const TypeRef* f = field(class_named(owner), name);
        return f ? *f : TypeRef{};
    }

    // The type tree of an expression. Empty: not known.
    TypeRef type(const ast::Expr& e)
    {
        using namespace ast;
        if (const auto* n = std::get_if<NumberExpr>(&e.v))
        {
            // The kind of the literal token: a suffix or a fraction. A literal with "u" or "L" is not known.
            const std::string& t = n->text;
            const bool hex = t.size() > 1 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
            if (!hex && t.find_first_of(".eE") != std::string::npos)
                return named({t.back() == 'f' || t.back() == 'F' ? "float" : "double"});
            return !t.empty() && std::isxdigit(static_cast<unsigned char>(t.back())) ? named({"int32_t"}) : TypeRef{};
        }
        if (std::holds_alternative<StringExpr>(e.v))
            return named({"std", "string"});
        if (std::holds_alternative<CharExpr>(e.v))
            return named({"char"});
        if (std::holds_alternative<ThisExpr>(e.v))
            return cls ? named({cls->name}) : TypeRef{};
        if (const auto* p = std::get_if<ParenExpr>(&e.v))
            return p->inner ? type(*p->inner) : TypeRef{};
        if (const auto* u = std::get_if<UnaryExpr>(&e.v))
            return !u->type_tree.empty() ? u->type_tree : is_bang(*u) ? type(*u->operand) : TypeRef{};
        if (const auto* nw = std::get_if<NewExpr>(&e.v))
            return nw->type_tree;
        if (const auto* t = std::get_if<TernaryExpr>(&e.v); t && t->a && t->b)
        {
            TypeRef a = type(*t->a);
            return same_tree(a, type(*t->b)) ? a : TypeRef{};
        }
        if (const auto* m = std::get_if<MemberExpr>(&e.v); m && m->obj && !m->safe)
            return member(type(*m->obj), m->name);
        if (const auto* n = std::get_if<NameExpr>(&e.v); n && !n->parts.empty() && n->template_args.empty())
        {
            TypeRef t = name_tree(n->parts[0]);
            for (size_t i = 1; i < n->parts.size() && !t.empty(); ++i)
                t = member(t, n->parts[i]);
            return t;
        }
        if (const auto* c = std::get_if<CallExpr>(&e.v); c && c->callee)
            return call(const_cast<CallExpr&>(*c));
        return {};
    }

    // The return tree of a call. A call of a generic function with no type arguments gets them.
    TypeRef call(ast::CallExpr& c)
    {
        using namespace ast;
        if (auto* cm = std::get_if<MemberExpr>(&c.callee->v); cm && cm->obj && !cm->safe)
        {
            const TypeRef* r = method(class_named(type(*cm->obj)), cm->name);
            return r ? *r : TypeRef{};
        }
        auto* n = std::get_if<NameExpr>(&c.callee->v);
        if (!n || n->parts.empty() || !n->template_args.empty())
            return {};
        if (n->parts.size() > 1)
        {
            // "obj.f.M(...)" or "Cls.M(...)"
            TypeRef owner = name_tree(n->parts[0]);
            for (size_t i = 1; i + 1 < n->parts.size() && !owner.empty(); ++i)
                owner = member(owner, n->parts[i]);
            const ClassDef* oc = class_named(owner.empty() ? named({n->parts[0]}) : owner);
            const TypeRef* r = n->parts.size() == 2 || !owner.empty() ? method(oc, n->parts.back()) : nullptr;
            return r ? *r : TypeRef{};
        }
        const std::string& name = n->parts[0];
        const uint32_t pos = n->part_pos.empty() ? n->pos : n->part_pos[0];
        if (const auto it = gen.bare_fns.find(pos); it != gen.bare_fns.end() && it->second == name)
            return infer(c, *n, pos);
        for (const GenericInst& g : gen.insts)
            if (g.mangled == name)
            {
                const GenericInst copy = g;
                return substitute(gen.decls[copy.decl].ret_tree, gen.decls[copy.decl], copy.arg_trees, pos);
            }
        if (const TypeRef* r = method(cls, name))
            return *r;
        for (const Method& f : script.fns)
            if (f.name == name && !f.ret_tree.empty())
                return f.ret_tree;
        return {};
    }

    // Binds the type parameters in "p" from the argument tree "a". A shape that does not match
    // gives no binding: the check of the instantiation reports the wrong argument.
    void unify(const TypeRef& p, const TypeRef& a, const GenericDecl& d, std::vector<TypeRef>& bound, size_t& conflict,
        TypeRef& other) const
    {
        if (conflict != std::string::npos)
            return;
        const size_t k = param_of(p, d.params);
        if (k != std::string::npos)
        {
            TypeRef v = a;
            const bool view = p.marks.size() == 1 && p.marks[0].kind == TypeRef::Mark::Kind::Array && p.marks[0].text.empty();
            if (p.marks.size() <= v.marks.size() && same_marks(v.marks, v.marks.size() - p.marks.size(), p.marks))
                v.marks.resize(v.marks.size() - p.marks.size());
            else if (view && v.vector && v.args.size() == 1 && v.marks.empty())
                v = TypeRef(v.args[0]); // the view "Span<T>" from a vector "int[]"
            else if (!std::all_of(p.marks.begin(), p.marks.end(),
                         [](const TypeRef::Mark& m) { return m.kind == TypeRef::Mark::Kind::Optional; }))
                return;
            if (p.handle && !std::exchange(v.handle, false))
                return;
            if (bound[k].empty())
                bound[k] = std::move(v);
            else if (!same_tree(bound[k], v))
                conflict = k, other = std::move(v);
            return;
        }
        if (!same_marks(p.marks, 0, a.marks))
            return;
        const GenericInst* pi = inst_of(p);
        const GenericInst* ai = pi ? inst_of(a) : nullptr;
        if (pi && ai && pi->decl == ai->decl && pi->arg_trees.size() == ai->arg_trees.size())
        {
            for (size_t i = 0; i < pi->arg_trees.size(); ++i) // "Bag<T>" from "Bag<Child>"
                unify(pi->arg_trees[i], ai->arg_trees[i], d, bound, conflict, other);
            return;
        }
        if (p.kind != a.kind || p.path != a.path || p.args.size() != a.args.size())
            return;
        for (size_t i = 0; i < p.args.size(); ++i)
            unify(p.args[i], a.args[i], d, bound, conflict, other);
    }

    TypeRef infer(ast::CallExpr& c, ast::NameExpr& n, uint32_t pos)
    {
        const std::string name = n.parts[0];
        gen.bare_fns.erase(pos);
        const GenericDecl* d = gen.find(name);
        if (!gen.record || !d)
            return {};
        std::vector<TypeRef> bound(d->params.size());
        size_t conflict = std::string::npos;
        TypeRef other;
        for (size_t i = 0; i < c.args.size() && i < d->param_trees.size(); ++i)
            if (c.args[i])
                if (const TypeRef a = type(*c.args[i]); !a.empty())
                    unify(d->param_trees[i], a, *d, bound, conflict, other);
        auto shown = [](const TypeRef& t) { return display_type(ast::render(t)); };
        std::string hint = name + "<";
        for (size_t k = 0; k < bound.size(); ++k)
            hint += (k ? ", " : "") + (bound[k].empty() ? std::string("...") : shown(bound[k]));
        hint += ">(...)";
        if (conflict != std::string::npos)
        {
            gen.error(pos, "cannot infer '" + d->params[conflict] + "' for '" + name + "': arguments give '"
                + shown(bound[conflict]) + "' and '" + shown(other) + "'; write '" + hint + "'");
            return {};
        }
        for (size_t k = 0; k < bound.size(); ++k)
            if (bound[k].empty())
            {
                gen.error(pos, "cannot infer '" + d->params[k] + "' for '" + name + "' from the arguments; write '" + hint + "'");
                return {};
            }
        const std::string mangled = gen.use(name, bound, pos, false);
        if (mangled.empty())
            return {};
        n.parts[0] = mangled;
        return substitute(d->ret_tree, *d, bound, pos);
    }

    void params(const std::vector<ast::Param>& ps)
    {
        for (const ast::Param& p : ps)
            scopes.back()[p.name] = p.type_tree;
    }

    void body(const ast::BlockStmt& b)
    {
        using namespace ast;
        auto on_expr = [&](const Expr& e)
        {
            if (const auto* c = std::get_if<CallExpr>(&e.v); c && c->callee)
                call(const_cast<CallExpr&>(*c));
            else if (const auto* l = std::get_if<LambdaExpr>(&e.v))
                for (const Param& p : l->params)
                    scopes.back()[p.name] = TypeRef{}; // shortcut: a lambda parameter stays in the outer scope with no type
        };
        auto on_stmt = [&](const Stmt& s)
        {
            if (const auto* f = std::get_if<ForOfStmt>(&s.v))
                scopes.back()[f->name] = TypeRef{};
            else if (const auto* t = std::get_if<TryStmt>(&s.v))
                for (const CatchClause& k : t->catches)
                    scopes.back()[k.name] = TypeRef{};
        };
        auto w = walk::make_walker(on_expr, on_stmt);
        w.block_begin = [&] { scopes.emplace_back(); };
        w.block_end = [&] { scopes.pop_back(); };
        w.stmt_end = [&](const Stmt& s)
        {
            if (const auto* v = std::get_if<VarDeclStmt>(&s.v))
            {
                TypeRef t = v->type_tree.empty() && v->init ? type(*v->init) : v->type_tree;
                if (!v->name.empty())
                    scopes.back()[v->name] = std::move(t);
                for (const std::string& b2 : v->names)
                    scopes.back()[b2] = TypeRef{};
            }
        };
        w.block(b);
    }

    void fn_body(const ast::Method& m)
    {
        scopes.emplace_back();
        params(m.params);
        body(m.body);
        scopes.pop_back();
    }
};

} // namespace

void infer_generic_calls(GenericContext& gen, const ast::Script& script, ast::ClassDef* cls, ast::Method* fn)
{
    if (gen.bare_fns.empty())
        return;
    Infer in{gen, script, cls};
    if (fn)
        in.fn_body(*fn);
    if (!cls)
        return;
    for (const auto* list : {&cls->methods, &cls->statics, &cls->dtors})
        for (const ast::Method& m : *list)
            in.fn_body(m);
    for (const ast::Ctor& k : cls->ctors)
    {
        in.scopes.emplace_back();
        in.params(k.params);
        in.body(k.body);
        in.scopes.pop_back();
    }
}

void report_bare_fns(GenericContext& gen)
{
    for (const auto& [pos, name] : gen.bare_fns)
        gen.error(pos, "the generic function '" + name + "' needs explicit type arguments: write '" + name + "<...>(...)'");
    gen.bare_fns.clear();
}

} // namespace hotc
