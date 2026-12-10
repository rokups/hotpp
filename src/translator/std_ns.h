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
// "$X". Other brace text stays. The removed forms "$std::", "{std}::" (both become "std::") and "$X"
// of an allowed name X set "removed" to true: the caller reports an error. Call it where the
// translator reads the string, and nowhere else.
inline std::string std_from_user(std::string_view text, const StdPlaceholders& allowed = {}, bool* removed = nullptr)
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
            if (removed)
                *removed = true;
        }
        else if (text.compare(i, 7, "{std}::") == 0)
        {
            out += "std::";
            i += 7;
            if (removed)
                *removed = true;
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
            if (removed)
                *removed = true;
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

} // namespace hotc
