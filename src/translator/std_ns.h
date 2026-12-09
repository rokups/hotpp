// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The forms of the attribute strings: the user form "{T}" and the internal form "$T". The
// translator writes literal "std::" for each name of the standard library that has no entry.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hotc
{

// The names that an attribute string may write in braces: "{T}", "{N}", "{B}" and so on.
using StdPlaceholders = std::vector<std::string_view>;

namespace std_ns_detail
{
inline bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
// The name of "{name}" or "$name" at the start of the text (after the first char), or empty.
inline std::string_view word_at(std::string_view text, size_t from)
{
    size_t e = from;
    while (e < text.size() && word_char(text[e]))
        ++e;
    return text.substr(from, e - from);
}
inline bool listed(const StdPlaceholders& names, std::string_view n)
{
    return !n.empty() && std::find(names.begin(), names.end(), n) != names.end();
}
} // namespace std_ns_detail

// Converts the user form of a stub string to the internal form. "{X}" of an allowed name X becomes
// "$X". Other brace text stays. The old forms "$std::", "{std}::" (both become "std::") and "$X" of
// an allowed name X are accepted: "old_form" gets true for each one. Call it where the translator
// reads the string, and nowhere else.
// MIGRATION-TEMP: remove the old forms and "old_form" after migration (the "$" and "{std}::" forms).
inline std::string std_from_user(std::string_view text, const StdPlaceholders& allowed = {}, bool* old_form = nullptr)
{
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();)
    {
        const std::string_view name = std_ns_detail::word_at(text, i + 1);
        if (text.compare(i, 6, "$std::") == 0)
        {
            out += "std::";
            i += 6;
            if (old_form)
                *old_form = true;
        }
        else if (text.compare(i, 7, "{std}::") == 0)
        {
            out += "std::";
            i += 7;
            if (old_form)
                *old_form = true;
        }
        else if (text[i] == '{' && std_ns_detail::listed(allowed, name) && text.compare(i + 1 + name.size(), 1, "}") == 0)
        {
            out += '$';
            out += name;
            i += name.size() + 2;
        }
        else if (text[i] == '$' && std_ns_detail::listed(allowed, name))
        {
            out += text.substr(i, name.size() + 1);
            i += name.size() + 1;
            if (old_form)
                *old_form = true;
        }
        else
            out += text[i++];
    }
    return out;
}

// Converts the internal form back to the user form: "$X" of an allowed name X becomes "{X}". A
// message uses it.
inline std::string std_to_user(std::string_view text, const StdPlaceholders& allowed = {})
{
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();)
    {
        const std::string_view name = std_ns_detail::word_at(text, i + 1);
        if (text[i] == '$' && std_ns_detail::listed(allowed, name))
        {
            out += '{';
            out += name;
            out += '}';
            i += name.size() + 1;
        }
        else
            out += text[i++];
    }
    return out;
}

// The default template of a fixed-size array type "T[N]" (the module attribute "array"). "$T" is
// the element type and "$N" is the size.
inline constexpr std::string_view kDefaultArrayTpl = "std::array<$T, $N>";

// True when the array template (the internal form) has "$T" and "$N" and no other "$" name. A
// letter, a digit or "_" after "$T" or "$N" makes a different name ("$Tag"), which is an error.
// The text "err" gets the reason when the result is false.
inline bool valid_array_tpl(std::string_view tpl, std::string& err)
{
    bool has_t = false, has_n = false;
    for (size_t i = 0; i < tpl.size(); ++i)
    {
        if (tpl[i] != '$')
            continue;
        const char next = i + 1 < tpl.size() ? tpl[i + 1] : ' ';
        const char after = i + 2 < tpl.size() ? tpl[i + 2] : ' ';
        const bool word_after = std::isalnum(static_cast<unsigned char>(after)) || after == '_';
        if (next == 'T' && !word_after)
            has_t = true;
        else if (next == 'N' && !word_after)
            has_n = true;
        else
        {
            err = "the array template has an unknown '$' name; use '$T' and '$N'";
            return false;
        }
    }
    if (!has_t || !has_n)
    {
        err = std::string("the array template needs ") + (has_t ? "'$N' (the size)" : "'$T' (the element type)");
        if (!has_t && !has_n)
            err = "the array template needs '$T' (the element type) and '$N' (the size)";
        return false;
    }
    return true;
}

// The array type for the element type and the size: each "$T" and "$N" of the template.
inline std::string array_type_text(std::string_view tpl, std::string_view elem, std::string_view size)
{
    std::string out;
    for (size_t i = 0; i < tpl.size(); ++i)
    {
        if (tpl[i] == '$' && i + 1 < tpl.size() && (tpl[i + 1] == 'T' || tpl[i + 1] == 'N'))
        {
            out += tpl[i + 1] == 'T' ? elem : size;
            ++i;
        }
        else
            out += tpl[i];
    }
    return out;
}

inline bool valid_std_ns(std::string_view ns);

// The template of "T[]" of a [array("ns::name<$T>", dynamic=true)]: "path" gets the name parts.
// The form is a qualified C++ name with the one argument "$T". "err" gets the reason of a false result.
inline bool vector_tpl_path(std::string_view tpl, std::vector<std::string>& path, std::string& err)
{
    const std::string_view tail = "<$T>";
    const size_t open = tpl.find('<');
    if (tpl.find("$N") != std::string_view::npos)
        err = "a 'dynamic=true' array template is for 'T[]': it takes '$T' (the element type) and no '$N'";
    else if (open == std::string_view::npos || tpl.substr(open) != tail)
        err = "a 'dynamic=true' array template has the form 'ns::name<$T>', for example 'eastl::vector<$T>'";
    else if (!valid_std_ns(tpl.substr(0, open)))
        err = "'" + std::string(tpl.substr(0, open)) + "' is not a C++ template name";
    if (!err.empty())
        return false;
    path.clear();
    for (size_t b = 0, e; b < open; b = e + 2)
    {
        e = std::min(tpl.find("::", b), open);
        path.emplace_back(tpl.substr(b, e - b));
    }
    return true;
}

// True for a C++ namespace name: identifiers that "::" joins, for example "eastl" or "a::b".
inline bool valid_std_ns(std::string_view ns)
{
    if (ns.empty())
        return false;
    size_t i = 0;
    while (true)
    {
        if (i >= ns.size() || !(std::isalpha(static_cast<unsigned char>(ns[i])) || ns[i] == '_'))
            return false;
        while (i < ns.size() && (std::isalnum(static_cast<unsigned char>(ns[i])) || ns[i] == '_'))
            ++i;
        if (i == ns.size())
            return true;
        if (ns.compare(i, 2, "::") != 0)
            return false;
        i += 2;
    }
}

} // namespace hotc
