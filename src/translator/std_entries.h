// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The table of the STL types for the internal features of the translator (HOT-157). An entry
// "[lib(StdTypes.Map, type="eastl::unordered_map<{K}, {V}>", header="<EASTL/unordered_map.h>")]"
// sets the C++ type of one feature. The default table is the standard library. A user can still
// write "ea.vector<>" or "std.vector<>" in a script: the entries do not change that.
//
// An entry holds the type string (the text with "{T}" style placeholders) and the same type as
// an ast::TypeRef. The parser (step 2) builds the TypeRef from the string with the type grammar
// (parse_type_tree in parser/type_grammar.cpp). That function needs a parse state, so this header
// builds the default TypeRef values by hand.
#pragma once

#include "ast.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hotc
{

enum class StdTypes : uint8_t
{
    Vector, Array, Span, Optional, Nullopt, String, Function, Tuple, Pair, Map, UnorderedMap, Deque, List,
    SharedPtr, WeakPtr, MakeShared, Format, Formatter, Exception, Get, MakeTuple, MakePair, Apply, Move, Forward,
    Addressof, Data
};

inline constexpr size_t kStdTypesCount = 27;

inline constexpr std::array<std::string_view, kStdTypesCount> kStdTypesNames = {"Vector", "Array", "Span",
    "Optional", "Nullopt", "String", "Function", "Tuple", "Pair", "Map", "UnorderedMap", "Deque", "List",
    "SharedPtr", "WeakPtr", "MakeShared", "Format", "Formatter", "Exception", "Get", "MakeTuple", "MakePair", "Apply",
    "Move", "Forward", "Addressof", "Data"};

inline std::string_view std_types_name(StdTypes m) { return kStdTypesNames[static_cast<size_t>(m)]; }

struct StdEntry
{
    ast::TypeRef type;
    std::string text; // the type string with placeholders: "std::vector<{T}>"
    std::string header; // "<vector>"
    uint32_t pos = 0;
    bool from_user = false; // false: the default of the table
};

struct StdEntries
{
    std::array<StdEntry, kStdTypesCount> entry;
    std::array<bool, kStdTypesCount> used{}; // text() sets the bit of the member
    std::set<std::vector<std::string>> heads; // the qualified head paths of the written types (map_array_marks)

    // The standard table. "format_lib" is "std" or "fmt" (Format, Formatter). "view_type" is "hot" or
    // "std" (Span).
    static StdEntries defaults(std::string_view format_lib = "std", std::string_view view_type = "hot");

    // The placeholder names that the member allows, for example {"T", "N"} for Array.
    static std::vector<std::string_view> allowed_placeholders(StdTypes m);

    // Substitutes each "{X}" of the entry text with the value of the argument X, and sets the used
    // bit. False when the text has an unknown "{X}" or an allowed name has no argument: "err" tells it.
    bool text(StdTypes m, std::initializer_list<std::pair<std::string_view, std::string_view>> args,
        std::string& out, std::string& err);

    const std::string& head(StdTypes m) const { return entry[static_cast<size_t>(m)].header; }

    // True when the text has only allowed "{X}" names. "err" gets the first unknown name.
    static bool check_text(StdTypes m, std::string_view text, std::string& err);
};

namespace std_entries_detail
{
inline ast::TypeRef name_ref(std::vector<std::string> path, std::vector<ast::TypeRef> args = {}, bool has_args = false)
{
    ast::TypeRef t;
    t.kind = ast::TypeRef::Kind::Name;
    t.path = std::move(path);
    t.has_args = has_args || !args.empty();
    t.args = std::move(args);
    return t;
}
// A placeholder "{T}" is a one-word name.
inline ast::TypeRef ph(const char* name) { return name_ref({std::string("{") + name + "}"}); }
inline ast::TypeRef tpl(const char* ns, const char* name, std::vector<ast::TypeRef> args)
{
    return name_ref({ns, name}, std::move(args), true);
}
} // namespace std_entries_detail

inline std::vector<std::string_view> StdEntries::allowed_placeholders(StdTypes m)
{
    switch (m)
    {
    case StdTypes::Array: return {"T", "N"};
    case StdTypes::Function: return {"R", "Args"};
    case StdTypes::Tuple: return {"Args"};
    case StdTypes::Pair: return {"A", "B"};
    case StdTypes::Map:
    case StdTypes::UnorderedMap: return {"K", "V"};
    case StdTypes::Nullopt:
    case StdTypes::String:
    case StdTypes::Format:
    case StdTypes::Exception:
    case StdTypes::Get:
    case StdTypes::MakeTuple:
    case StdTypes::MakePair:
    case StdTypes::Apply:
    case StdTypes::Move:
    case StdTypes::Forward:
    case StdTypes::Addressof:
    case StdTypes::Data: return {};
    default: return {"T"};
    }
}

inline bool StdEntries::check_text(StdTypes m, std::string_view text, std::string& err)
{
    const auto ok = allowed_placeholders(m);
    for (size_t i = 0; (i = text.find('{', i)) != std::string_view::npos; ++i)
    {
        const size_t e = text.find('}', i);
        if (e == std::string_view::npos)
            break;
        const std::string_view n = text.substr(i + 1, e - i - 1);
        if (std::find(ok.begin(), ok.end(), n) == ok.end())
        {
            err = "unknown placeholder '{" + std::string(n) + "}' in the entry StdTypes." + std::string(std_types_name(m));
            return false;
        }
    }
    return true;
}

inline bool StdEntries::text(StdTypes m,
    std::initializer_list<std::pair<std::string_view, std::string_view>> args, std::string& out, std::string& err)
{
    const StdEntry& e = entry[static_cast<size_t>(m)];
    if (!check_text(m, e.text, err))
        return false;
    used[static_cast<size_t>(m)] = true;
    out.clear();
    for (size_t i = 0; i < e.text.size();)
    {
        const size_t end = e.text[i] == '{' ? e.text.find('}', i) : std::string::npos;
        if (end == std::string::npos)
        {
            out += e.text[i++];
            continue;
        }
        const std::string_view n = std::string_view(e.text).substr(i + 1, end - i - 1);
        const auto it = std::find_if(args.begin(), args.end(), [&](const auto& a) { return a.first == n; });
        if (it == args.end())
        {
            err = "no value for the placeholder '{" + std::string(n) + "}' of StdTypes." + std::string(std_types_name(m));
            return false;
        }
        out += it->second;
        i = end + 1;
    }
    return true;
}

inline StdEntries StdEntries::defaults(std::string_view format_lib, std::string_view view_type)
{
    using namespace std_entries_detail;
    const bool fmt = format_lib == "fmt";
    StdEntries t;
    auto set = [&](StdTypes m, std::string text, ast::TypeRef type, const char* header)
    {
        StdEntry& e = t.entry[static_cast<size_t>(m)];
        e.text = std::move(text);
        e.type = std::move(type);
        e.header = header;
    };
    set(StdTypes::Vector, "std::vector<{T}>", tpl("std", "vector", {ph("T")}), "<vector>");
    set(StdTypes::Array, "std::array<{T}, {N}>", tpl("std", "array", {ph("T"), ph("N")}), "<array>");
    if (view_type == "std")
        set(StdTypes::Span, "std::span<{T}>", tpl("std", "span", {ph("T")}), "<span>");
    else
        set(StdTypes::Span, "hot::span<{T}>", tpl("hot", "span", {ph("T")}), "\"hot/runtime/span.h\"");
    set(StdTypes::Optional, "std::optional<{T}>", tpl("std", "optional", {ph("T")}), "<optional>");
    set(StdTypes::Nullopt, "std::nullopt", name_ref({"std", "nullopt"}), "<optional>");
    set(StdTypes::String, "std::string", name_ref({"std", "string"}), "<string>");
    {
        ast::TypeRef f;
        f.kind = ast::TypeRef::Kind::Func;
        f.args = {ph("R"), ph("Args")};
        set(StdTypes::Function, "std::function<{R}({Args})>", tpl("std", "function", {std::move(f)}), "<functional>");
    }
    set(StdTypes::Tuple, "std::tuple<{Args}>", tpl("std", "tuple", {ph("Args")}), "<tuple>");
    set(StdTypes::Pair, "std::pair<{A}, {B}>", tpl("std", "pair", {ph("A"), ph("B")}), "<utility>");
    set(StdTypes::Map, "std::map<{K}, {V}>", tpl("std", "map", {ph("K"), ph("V")}), "<map>");
    set(StdTypes::UnorderedMap, "std::unordered_map<{K}, {V}>", tpl("std", "unordered_map", {ph("K"), ph("V")}),
        "<unordered_map>");
    set(StdTypes::Deque, "std::deque<{T}>", tpl("std", "deque", {ph("T")}), "<deque>");
    set(StdTypes::List, "std::list<{T}>", tpl("std", "list", {ph("T")}), "<list>");
    set(StdTypes::SharedPtr, "std::shared_ptr<{T}>", tpl("std", "shared_ptr", {ph("T")}), "<memory>");
    set(StdTypes::WeakPtr, "std::weak_ptr<{T}>", tpl("std", "weak_ptr", {ph("T")}), "<memory>");
    set(StdTypes::MakeShared, "std::make_shared<{T}>", tpl("std", "make_shared", {ph("T")}), "<memory>");
    if (fmt)
    {
        set(StdTypes::Format, "fmt::format", name_ref({"fmt", "format"}), "<fmt/format.h>");
        set(StdTypes::Formatter, "fmt::formatter<{T}>", tpl("fmt", "formatter", {ph("T")}), "<fmt/format.h>");
    }
    else
    {
        set(StdTypes::Format, "std::format", name_ref({"std", "format"}), "<format>");
        set(StdTypes::Formatter, "std::formatter<{T}>", tpl("std", "formatter", {ph("T")}), "<format>");
    }
    set(StdTypes::Exception, "std::exception", name_ref({"std", "exception"}), "<exception>");
    // The helper functions: "type=" is the full C++ name of the function.
    set(StdTypes::Get, "std::get", name_ref({"std", "get"}), "<tuple>");
    set(StdTypes::MakeTuple, "std::make_tuple", name_ref({"std", "make_tuple"}), "<tuple>");
    set(StdTypes::MakePair, "std::make_pair", name_ref({"std", "make_pair"}), "<utility>");
    set(StdTypes::Apply, "std::apply", name_ref({"std", "apply"}), "<tuple>");
    set(StdTypes::Move, "std::move", name_ref({"std", "move"}), "<utility>");
    set(StdTypes::Forward, "std::forward", name_ref({"std", "forward"}), "<utility>");
    set(StdTypes::Addressof, "std::addressof", name_ref({"std", "addressof"}), "<memory>");
    set(StdTypes::Data, "std::data", name_ref({"std", "data"}), "<iterator>");
    return t;
}

} // namespace hotc
