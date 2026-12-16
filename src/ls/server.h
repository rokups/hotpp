// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// hot-ls: a stdio Language Server (LSP 3.17) for Hot++ scripts (design 10.1, M12 to M14).
//
// The server is a proxy. It owns the text of each .hot document. It runs hotc::analyze() on the
// text and gets the generated C++ and the source map. It gives the generated C++ to a stock
// clangd child process as a virtual file "<script>.cpp" with the compile command of the backend
// (hot::compile_object_command). It maps the positions of each request and each answer between the
// script and the generated C++. The diag rewriter changes generated names to script names.
#pragma once

#include "format.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace hot::ls
{

// The factor for all time limits that end a request with a partial answer (not kShellHoldMs). Slow CI runners
// set HOT_TIME_SCALE (integer, 1..10, default 1). The value is read once.
inline int time_scale()
{
    static const int scale = [] {
        const char* v = std::getenv("HOT_TIME_SCALE");
        return v ? std::clamp(std::atoi(v), 1, 10) : 1;
    }();
    return scale;
}

// The minimum time (ms) after a change of the shell header in which the completion replies are not final (HOT-52).
// After it the server also asks clangd for a signal that the new preamble is ready.
inline constexpr int kShellHoldMs = 5000;

// The unit text of clangd: the include of the header, empty lines, then the own part of "cpp" after the offset "at".
// No value when the header path has a quote or a line break (the include has no escapes).
std::optional<std::string> shell_unit_with_include(const std::string& header, const std::string& cpp, size_t at, size_t stamp = 0);

// True for a clangd diagnostic that must not reach the script: it is on the include line (line 0) of a unit with a header.
bool is_shell_include_diagnostic(bool shell_active, int unit_line);

struct ServerOptions
{
    // For the tests: runs on the thread of the bodies parse, before the parse starts (it can hold the parse open).
    std::function<void()> body_warm_hook;
    std::string clangd = "clangd"; // the clangd binary. Empty: no clangd.
    std::vector<std::string> include_dirs; // for the script imports and for the compile
    std::string resource_dir; // the Clang resource dir (empty: the default)
    std::vector<std::string> extra_flags; // added to the compile command
    // The directory of a compile_commands.json from "hotc --compile-commands". clangd gets it
    // (--compile-commands-dir) and runs its background index on the generated files. The
    // server also reads the -I, -isystem and -D flags of the first entry.
    std::string compile_commands_dir;
    // Default (false): the clangd child uses compile_commands_dir directly. It shares the
    // background index "<compile_commands_dir>/.cache/clangd/index" with a C++ clangd, so the
    // project is indexed once. True: the child uses its own dir ".cache/hot/clangd" in the first
    // workspace folder, with a link (a copy on Windows) to compile_commands.json.
    bool private_clangd_dir = false;
    // The directory of the saved symbol index (S28). Empty: ".cache/hot/index" in the first
    // workspace folder.
    std::string index_dir;
    // The directory of the host files (hosts.h). Empty: ".cache/hot/hosts" in each workspace folder.
    std::string hosts_dir;
    // The prelude files for the scripts that have no host with preludes (initializationOptions "preludes").
    std::vector<std::string> preludes;
    // The suffix of the user preludes (initializationOptions "preludeSuffix"), for a host without
    // "preludeSuffix". The server searches the script dirs of the host, or the workspace folders
    // when no host is near.
    std::string prelude_suffix;
    std::string clangd_log; // the stderr of clangd. Empty: /dev/null.
    // False: the semantic tokens of the script have no tokens of native (C++) names, and the server
    // does not ask clangd for them (initializationOptions "nativeSemanticTokens").
    bool native_semantic_tokens = true;
    // The time in ms of one completion request. All its waits for clangd (the preamble and the answers)
    // end at this time after the start of the request. Then the reply has the items that are ready and
    // "isIncomplete": true.
    int completion_budget_ms = 900 * time_scale();
    // The time in ms that a semantic tokens request waits for the clangd answer. A late answer is
    // kept for the next request.
    int native_token_wait_ms = 300 * time_scale();
    // True: a native rename may edit a header of the host outside the workspace folders
    // (initializationOptions "renameHostHeaders"). The header must be in an include dir of the host,
    // in a source dir of the build and not in a SYSTEM dir or the build dir (hosts.h,
    // host_header_refusal). False: such a header is refused.
    bool rename_host_headers = true;
    // The time in ms for all clangd calls of one native rename. After it, the rename is refused.
    int rename_budget_ms = 10000 * time_scale();
    // The time in ms for the scan of the other scripts for a native references request. After it,
    // the list is partial and the server tells the user. The server is single-threaded: a long
    // budget blocks the other requests (HOT-36).
    int reference_budget_ms = 10000 * time_scale();
    // The identity of the translator build. It goes in the shard digest, so a shard of an older
    // translator is rejected (HOT-33). Empty: the size and the mtime of the running executable.
    std::string build_id;
    // The number of worker threads of the background index (HOT-34). 0: half of the cores, 1 at least.
    int index_threads = 0;
    // Default true: the translator keeps the parsed imports in memory (TranslateOptions::import_cache).
    // The environment variable HOT_LS_IMPORT_CACHE=0|1 overrides it.
    bool import_cache = true;
    // The brace style of textDocument/formatting (--brace-style, "braceStyle" in initializationOptions).
    BraceStyle brace_style = BraceStyle::Keep;
    // False: no background index (--no-background-index). Tests that count analyses use it.
    bool background_index = true;
    // A test hook of the script rename. It gets the stage name "before_places" or "before_final".
    // Empty in production.
    std::function<void(const char* stage)> rename_hook;
};

// Runs the server on two file descriptors until "exit" or the end of the input.
// Returns 0 after a "shutdown" request, else 1 (the LSP rule for "exit").
int run_server(int in_fd, int out_fd, const ServerOptions& options);

// The number of parses of imported scripts for completion since the process start. Tests read it.
int import_parse_count();

// The script place of a 0-based line of a generated C++ text, from its "#line" directives.
// "file" is the name in the directive. "line" is 0-based. Gives no value when no script
// directive comes before the line. A line in text that the translator writes by itself (after
// a directive that names the .cpp file) gets the line of the last script directive.
struct ScriptLine
{
    std::string file;
    int line = 0;
};
std::optional<ScriptLine> line_directive_target(const std::string& cpp, int line);

// Reads the command line of hot-ls (without argv[0]). Gives false and a message on an error.
bool parse_arguments(const std::vector<std::string>& args, ServerOptions& out, std::string& error);

// The brace style of a name: "keep", "same-line" or "next-line". False for another name.
bool parse_brace_style(const std::string& name, BraceStyle& out);

// The text of the usage message.
const char* usage_text();

} // namespace hot::ls
