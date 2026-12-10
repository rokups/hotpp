// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "attributes.h"

#include "cpp_attrs.h"
#include "semantic.h"
#include "std_entries.h"
#include "types.h"

#include <algorithm>
#include <cctype>
#include <regex>
#include <set>

namespace hot::ls
{

const std::vector<AttributeInfo>& attribute_table()
{
    static const std::vector<AttributeInfo> t = {
        {"native", "The stub names a native class.", 0, {}, "stub"},
        {"value", "The stub names a value type.", 0, {}, "stub"},
        {"self", "The rule is for this type only, not for the subclasses.", 0, {}, "stub"},
        {"checked", "The index operator of the type has a bounds test.", 0, {}, "stub"},
        {"checked_index", "The index operator has a bounds test.", 0, {}, "stub", true},
        {"nonnull", "A native call that returns the type gives a non null value.", 0, {}, "stub"},
        {"weak", "A weak reference to a script object.", 0, {}, "field, parameter, stub"},
        {"attribute", "Declares a script attribute class: [attribute] class Name;", 0, {}, "class"},
        {"handle", "The handle template of the type.", 1, {}, "stub, module"},
        {"default_handle", "The default handle template of the stubs.", 1, {}, "stub"},
        {"weak_handle", "The weak handle template of the type.", 1, {}, "stub"},
        {"weak_source", "The traits base of a weak source type.", 1, {}, "stub"},
        {"factory", "The factory that makes an object of the type.", 1, {}, "stub"},
        {"raw_pointer", "The member of the handle that gives the raw pointer. Default: get.", 1, {}, "stub"},
        {"alias", "The old key of a renamed member, class or lambda.", 1, {}, "class, member, lambda"},
        {"cpp_prelude", "C++ text for this class only.", 1, {}, "class, stub"},
        {"cpp_overrides", "The names of the native virtuals that the prelude overrides.", 1, {}, "stub"},
        {"std", "Removed: write one lib(StdTypes.X, ...) entry per feature; run hotc --migrate for the hint.", 1, {}, "module", true},
        {"lib", "A STL entry: lib(StdTypes.Member, type=\"...\", header=\"...\").", 0, {"type", "header"}, "module"},
        {"ptr_args", "The function template takes types: a plain counted class is the counted pointer. Use: [native, ptr_args] ns.name;", 0, {}, "stub"},
        {"array", "The C++ template of an array type. dynamic=true: the template of T[].", 1, {"dynamic"}, "module", true},
        {"optional", "The namespace of the optional type T? and of null for a T?.", 1, {}, "module", true},
        {"fn_invoker", "A macro that makes the call entry <name>@call of each public free function.", 1, {}, "module"},
        {"intrusive", "The add and release functions of an intrusive handle.", 2, {}, "stub"},
        {"byval", "The parameter passes by value.", 0, {}, "parameter"},
        {"name", "The key of a reloadable lambda.", 1, {}, "lambda"},
    };
    return t;
}

const AttributeInfo* find_attribute(const std::string& name)
{
    for (const AttributeInfo& a : attribute_table())
        if (a.name == name)
            return &a;
    return nullptr;
}

std::string attribute_hover(const AttributeInfo& a)
{
    return "**" + a.name + "**: " + a.doc + (a.deprecated ? "\n\nThis is the old form. Run `hotc --migrate`." : "");
}

std::string std_types_hover(std::string_view member)
{
    const auto m = hotc::std_types_member(member);
    if (!m)
        return {};
    const hotc::StdEntries table = hotc::StdEntries::defaults();
    const auto& e = table.entry[static_cast<size_t>(*m)];
    std::string r = "**StdTypes." + std::string(member) + "**\n\nDefault type: `" + e.text + "`, header: `" + e.header + "`.\n\nPlaceholders:";
    const auto ph = hotc::StdEntries::allowed_placeholders(*m);
    if (ph.empty())
        r += " none.";
    for (std::size_t i = 0; i < ph.size(); ++i)
        r += (i ? ", `{" : " `{") + std::string(ph[i]) + "}`";
    return r;
}

namespace
{

bool id_char(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The names of the arguments that the list before the offset already has: "name =".
std::set<std::string> used_named(std::string_view list)
{
    std::set<std::string> r;
    const std::string s(list);
    const std::regex re("(\\w+)\\s*=");
    for (std::sregex_iterator it(s.begin(), s.end(), re), end; it != end; ++it)
        r.insert((*it)[1].str());
    return r;
}

} // namespace

std::optional<nlohmann::json> lib_type_completion(std::string_view text, std::size_t offset, std::size_t prefix_start)
{
    if (prefix_start == 0 || text[prefix_start - 1] != '{')
        return std::nullopt;
    // The "x" at the cursor stays in the last token only when the cursor is in a string.
    const std::vector<std::string> toks = script_token_texts(std::string(text.substr(0, offset)) + "x", true);
    const std::size_t n = toks.size();
    if (n < 3 || toks[n - 1].front() != '"' || toks[n - 1].back() != 'x' || toks[n - 2] != "=" || toks[n - 3] != "type")
        return std::nullopt;
    std::size_t open = n - 3;
    while (open > 0 && toks[open] != "(" && toks[open] != ")" && toks[open] != "[" && toks[open] != "]")
        --open;
    if (open == 0 || open + 3 >= n || toks[open] != "(" || toks[open - 1] != "lib" || toks[open + 1] != "StdTypes"
        || toks[open + 2] != ".")
        return std::nullopt;
    const auto m = hotc::std_types_member(toks[open + 3]);
    if (!m)
        return std::nullopt;
    const std::string prefix(text.substr(prefix_start, offset - prefix_start));
    std::size_t e = offset;
    while (e < text.size() && id_char(text[e]))
        ++e;
    const bool close = e >= text.size() || text[e] != '}';
    nlohmann::json items = nlohmann::json::array();
    int order = 0;
    for (std::string_view ph : hotc::StdEntries::allowed_placeholders(*m))
    {
        const std::string name(ph);
        if (name.compare(0, prefix.size(), prefix) == 0)
            items.push_back({{"label", "{" + name + "}"}, {"kind", 12}, {"filterText", name},
                {"sortText", std::to_string(order++)}, {"insertText", close ? name + "}" : name}});
    }
    return nlohmann::json{{"isIncomplete", false}, {"items", items}};
}

nlohmann::json attribute_completion(std::string_view text, std::size_t offset, std::size_t prefix_start, bool arg,
    const std::vector<std::string>& user)
{
    using nlohmann::json;
    json items = json::array();
    offset = std::min(offset, text.size());
    if (arg)
    {
        // Find the "(" that is not closed before the cursor, then the name before it.
        int depth = 0;
        std::size_t open = std::string_view::npos;
        for (std::size_t i = offset; i-- > 0;)
        {
            if (text[i] == ')' || text[i] == ']')
                ++depth;
            else if (text[i] == '[' && depth == 0)
                break;
            else if (text[i] == '[')
                --depth;
            else if (text[i] == '(' && depth == 0)
            {
                open = i;
                break;
            }
            else if (text[i] == '(')
                --depth;
        }
        if (open != std::string_view::npos)
        {
            std::size_t b = open;
            while (b > 0 && text[b - 1] == ' ')
                --b;
            std::size_t a = b;
            while (a > 0 && id_char(text[a - 1]))
                --a;
            const AttributeInfo* info = find_attribute(std::string(text.substr(a, b - a)));
            // The members of the entry names, after "StdTypes.".
            const std::vector<std::string> toks = script_token_texts(std::string(text.substr(open, prefix_start - open)));
            const bool after_std_types = toks.size() >= 2 && toks[toks.size() - 2] == "StdTypes" && toks.back() == ".";
            if (info && info->name == "lib" && after_std_types)
            {
                const std::string prefix(text.substr(prefix_start, offset - prefix_start));
                for (std::string_view n : hotc::kStdTypesNames)
                    if (n.compare(0, prefix.size(), prefix) == 0)
                        items.push_back({{"label", std::string(n)}, {"kind", 20}, {"filterText", std::string(n)},
                            {"sortText", "0" + std::string(n)}, {"documentation", std_types_hover(n)}});
            }
            else if (info)
            {
                const std::set<std::string> used = used_named(text.substr(open + 1, prefix_start - open - 1));
                const std::string prefix(text.substr(prefix_start, offset - prefix_start));
                for (const std::string& n : info->named)
                    if (!used.count(n) && n.compare(0, prefix.size(), prefix) == 0)
                        items.push_back({{"label", n}, {"kind", 5}, {"filterText", n}, {"sortText", "0" + n},
                            {"insertText", n + " = "}});
                if (info->name == "lib" && prefix.size() <= 8 && std::string_view("StdTypes").compare(0, prefix.size(), prefix) == 0
                    && std::find(toks.begin(), toks.end(), "StdTypes") == toks.end())
                    items.push_back({{"label", "StdTypes"}, {"kind", 7}, {"filterText", "StdTypes"}, {"sortText", "0"},
                        {"insertText", "StdTypes."}});
            }
        }
        return {{"isIncomplete", false}, {"items", items}};
    }

    const std::string prefix(text.substr(prefix_start, offset - prefix_start));
    // The word end. A "]" or "(" after the word means that the user has the closing part.
    std::size_t e = offset;
    while (e < text.size() && id_char(text[e]))
        ++e;
    while (e < text.size() && (text[e] == ' ' || text[e] == '\t'))
        ++e;
    const bool close = e >= text.size() || (text[e] != ']' && text[e] != '(' && text[e] != ',');
    std::set<std::string> seen;
    auto add = [&](const std::string& name, const std::string& doc, const std::string& detail, int arity, bool user)
    {
        if (name.compare(0, prefix.size(), prefix) != 0 || !seen.insert(name).second)
            return;
        std::string snippet = name;
        for (int i = 0; i < arity; ++i)
            snippet += (i ? ", \"$" : "(\"$") + std::to_string(i + 1) + "\"";
        if (arity > 0)
            snippet += ")";
        if (close)
            snippet += "]";
        snippet += "$0";
        json item = {{"label", name}, {"kind", 20}, {"detail", detail}, {"filterText", name},
            {"sortText", (user ? "0" : "1") + name}, {"insertTextFormat", 2}, {"insertText", snippet}};
        if (!doc.empty())
            item["documentation"] = doc;
        items.push_back(std::move(item));
    };
    // The attribute structs of the document first.
    for (const std::string& n : user)
        add(n, "A script attribute struct of this file.", "script attribute", 0, true);
    for (const AttributeInfo& a : attribute_table())
        add(a.name, a.doc, a.where, a.arity, false);
    for (const hotc::CppAttr& a : hotc::kCppAttrs)
        add(std::string(a.name), "A C++ attribute of a function or a method.", "C++ attribute", 0, false);
    return {{"isIncomplete", false}, {"items", items}};
}

} // namespace hot::ls
