// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The attribute table of hot-ls (M5, step 19).
//
// The table lists the attribute names that the parser knows. Each row has a short doc text and
// the argument forms. A test compares the names with the parser, so the table cannot drift.
#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hot::ls
{

struct AttributeInfo
{
    std::string name;
    std::string doc;
    // The count of string arguments. An argument is free-form text.
    int arity = 0;
    // The names of the named arguments. Only "array" has one: "dynamic".
    std::vector<std::string> named;
    // The place where the attribute is valid, for the detail text.
    std::string where;
    // An old form: the hover tells to run "hotc --migrate".
    bool deprecated = false;
};

// All attributes of the parser, in a fixed order.
const std::vector<AttributeInfo>& attribute_table();

// The row of a name, or null.
const AttributeInfo* find_attribute(const std::string& name);

// The hover text of an attribute row, or of "StdTypes.<member>" when "member" is not empty. Empty: no text.
std::string attribute_hover(const AttributeInfo& a);
std::string std_types_hover(std::string_view member);

// The placeholders of a "lib(StdTypes.X, type = "...{")" string at the offset. No value: the offset is
// not after "{" in such a string.
std::optional<nlohmann::json> lib_type_completion(std::string_view text, std::size_t offset, std::size_t prefix_start);

// The completion list at the offset. "arg" is false after "[" (the names) and true inside the
// parentheses of an attribute (the named arguments). The list is an LSP CompletionList.
// "user" holds the names of the attribute structs of the script. The C++ attribute names are in the list too.
nlohmann::json attribute_completion(std::string_view text, std::size_t offset, std::size_t prefix_start, bool arg,
    const std::vector<std::string>& user = {});

} // namespace hot::ls
