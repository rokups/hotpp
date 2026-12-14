// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The parser of the script structure. This header has no parser-library include.
#pragma once

#include "../ast.h"
#include "../diag.h"

#include <string>
#include <string_view>

namespace hotc
{

// "hotc --migrate" sets this flag. It must read a script that still uses a reserved word, so that it
// can report each name. The parser then gives no error for the word.
// MIGRATION-TEMP: remove after migration (the new reserved words)
inline thread_local bool g_accept_new_reserved = false;

// True when the name is a C++ keyword.
bool is_cpp_keyword(const std::string& n);

// Parses the imports, classes, fields and methods of a script.
// The bodies of the methods and the initializers of the fields stay raw spans.
// The function adds each error to the diagnostics. It never throws for a bad script.
// The map must belong to the same text. The offsets in the errors are positions: the "origin" plus the
// index of the byte in the text. The text of an import has the origin of its file in the map.
// "array_tpl" is the template of the type "T[N]" (the Array entry) in the internal "$T" form of std_ns.h.
ast::Script parse_script(std::string_view text, const LineMap& map, Diagnostics& diag,
    std::string_view array_tpl = kDefaultArrayTpl, uint32_t origin = 0);

// Like parse_script. The module attribute list of the file can set another array template than
// "host_array_tpl". The first parse cannot know it, so the function parses the text again with the
// template of the file. The errors of the second parse replace the errors of the first.
ast::Script parse_script_array(std::string_view text, const LineMap& map, Diagnostics& diag,
    std::string_view host_array_tpl, uint32_t origin = 0);

} // namespace hotc
