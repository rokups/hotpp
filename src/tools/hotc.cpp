// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// hotc: the command line tool of Hot++. It has two modes.
//
// Build mode (default): compile .hot files ahead of time into one shared library for each file.
//   hotc <file.hot>... --gen N --out-dir DIR [-I dir]... [--resource-dir dir]
//        [--cxx command] [--cxxflag flag]... [--slots file] [--raw-diagnostics] [--cache-dir dir]
//   hotc <file.hot> --gen N -o x.so [-I dir]... [--resource-dir dir]
//        [--cxx command] [--cxxflag flag]... [--slots file]
// For each file the tool writes DIR/<name>.g<N>.cpp and DIR/<name>.g<N>.so.
// <name> is the file name without the extension. With -o, the tool writes the one
// library to x.so and the C++ file to the directory of x.so.
// A program loads the .so with hot::module_from_library and gives the Module to the Loader.
// The slot file (default DIR/slots.txt) keeps the slot order between generations.
// Build the generations of one class in order: 1, then 2, and so on.
// The tool needs no CMake.
// The option --sdk-identity FILE (build mode) reads the line "build_id <hex>" of the file
// hot_aot_identity.txt of a game (AOT mode writes it). Each library then exports the build
// identity of the game as the symbol "hot_build_id".
// The option --mod-library PATH (build mode, with --out-dir and --sdk-identity) links all scripts
// into the one library PATH. This makes a mod library (hot_add_mod). The library has no
// "script_register". It exports the table "hot_mod_table" (hot::AotTable, one script for each unit),
// "hot_build_id" and "hot_mod_abi". The register function of a unit is hot::mod_register_symbol.
// A compile error speaks script names (design 4.2). --raw-diagnostics prints the text of the
// compiler as it is. Emit mode has no compiler, so the option has no effect there.
//
// Build mode can write a compile database for clangd (design M14):
//   hotc <file.hot>... --gen N --out-dir DIR --compile-commands CDIR
// The tool writes CDIR/compile_commands.json with one entry for each generated .cpp. The entry
// has the compile command of the backend (the compiler, the include paths and the flags).
// The tool writes the entries also when a compile fails, because the .cpp exists then.
//
// Emit mode (--emit-cpp): translate one .hot file to C++. The tool does not compile it.
//   hotc --emit-cpp <file.hot> --gen N [-o out.cpp] [-I dir]... [--prelude file]...
//        [--slots file] [--resource-dir dir]
// Without -o, the tool prints the C++ to the standard output.
//
// AOT mode (--aot): translate scripts for an AOT build (design M7).
//   hotc --aot <file.hot>... --out-dir DIR [-I dir]... [--prelude file]...
//        [--no-strict-borrowed] [--view=hot|std] [--resource-dir dir] [--aot-optimized]
//        [--no-lean-structs]
// The flag --no-lean-structs gives a full copy of each imported struct (no lean forward declaration).
// The flag --aot-optimized builds optimized AOT code. It needs --aot.
// The option --pch FILE gives a PCH of the fixed probe head. The parse of the C++ headers then is faster.
// A PCH that does not fit the flags is not used. The output is the same with and without the PCH.
//   hotc --make-pch --out FILE [the options of --aot]
// makes that PCH, with FILE.txt beside it (the flags and the headers of the PCH).
// The option --unit-name NAME gives the unit name of a script (doc/module-level.md, "Unit names").
// The n-th option is for the n-th file. Without it, the unit name of a file is its name without
// ".hot" (a ".cpp" script keeps ".cpp"). A name that ends with ".cpp.hot" is an error. The
// option is for each mode. The AOT table names each script by its unit name. In build mode the
// output files get the unit name (DIR/<unit name>.g<N>.so), and the module gets the unit name.
// The option --scripts-file FILE reads scripts from a list file. Each line is PATH or
// PATH<TAB>UNIT_NAME. The tool drops empty lines. A relative PATH is relative to the current
// directory. The list has no comments. A line without a unit name uses the default. The scripts of
// the list and the scripts of the command line keep the order of the command line. The option
// --unit-name with --scripts-file is an error (exit code 1).
// An empty list file is valid. The table then has no script.
// The options --aot-include PATTERN, --aot-exclude PATTERN and --aot-prelude-name NAME (each one
// can repeat) write their text into the fields include_patterns, exclude_patterns and prelude_names
// of the table. The tool does not use the text.
// The options --embedded-suffix SUFFIX, --embedded-prefix FILE, --embedded-handlers FILE and
// --embedded-tag TAG (default "script") give one embedded rule. An input with the suffix is a
// document. The tool masks it as --mask-embedded does and translates the masked text. A document
// with no block and no stub gives a unit with only the prefix. The suffix needs the prefix file.
// The option --jobs N (1..4096) sets the count of threads that translate the scripts. Without it,
// the environment variable HOT_JOBS sets the count. Else the count is min(cores, 16). On Windows the count is 1 and HOT_JOBS has no effect. The tool
// prints the progress line "[i/N] <unit name><ext>" (ext: the extension of the input file) and the diagnostics of each script in the order
// of the scripts, so the output is the same for each count of threads.
// For each file the tool writes DIR/<unit name>.aot.cpp (generation 1). It also writes
// DIR/hot_aot_registry.cpp, which defines the constant table hot::aot_table
// (include/hot/aot.h), and DIR/hot_aot_identity.txt and DIR/hot_aot_slots.txt for the mod SDK.
// The tool does not compile.
//
// Unit mode (--aot-unit) and registry mode (--aot-registry) split the AOT build into one command
// for each script and one last command. The outputs are the same as the outputs of --aot.
//   hotc --aot-unit <file.hot> --unit-name NAME --out-dir DIR [--depfile f] [the options of --aot]
//   hotc --aot-registry --scripts-file F --out-dir DIR [the options of --aot]
// Unit mode translates the one script as --aot does. It writes DIR/<unit name>.aot.cpp,
// DIR/<unit name>.iface.h, DIR/<unit name>.shell.h and DIR/<unit name>.aot.meta. The meta file holds the data of the
// registry for the unit, and each dependency with the hash of its content. Unit mode does not check
// that an import is in the input list. It prints no progress line. The depfile has one rule.
// Registry mode reads the meta file of each script of F and writes the registry, the identity,
// the slot manifest and the preludes. It checks that each import is in the list. It uses no parse.
// A missing meta file is an error that names the unit.
// The CMake function
// hot_add_scripts with AOT builds a static library from these files. The program links the
// library and hot_aot. It has no loader.
//
// The build of hotc fixes the default of the Format and Formatter entries (include/hot/config.h). A
// prelude entry can set another one.
//
// The flag --view=hot|std is also a flag for build systems. It names the view type of "T[]"
// (hot::span or std::span). In build mode the build of hotc fixes the view type, and a different
// --view is an error (exit code 2). --view=std with --std=c++17 is a translation error.
//
// The flag --std=c++17|c++20|c++23 sets the C++ standard of the parse of the native headers and
// of the compile of the generated code. The default is the C++ standard of the host (HOT_CXX_STANDARD
// in include/hot/config.h). The flag is useful when hotc is built apart from the host.
//
// The flag --depfile <path> writes a dependency file in the Make format after a success:
// "<output>: dep1 dep2 ...". The dependencies are the native headers and the imported scripts
// that the translation read. A space in a path gets a backslash. In AOT mode the file has one
// rule for each script, and the output of the rule is the .aot.cpp file. Each rule lists the
// dependencies of all scripts: one command makes all outputs. In build mode the
// output is the .so file. In emit mode it needs -o. CMake and Ninja read the file.
//
// Mask mode (--mask-embedded): mask the script blocks of a host file (HOT-60, include/hot/embedded_script.h).
//   hotc --mask-embedded <in.rml> <prefix-file> -o <out.hot> [--tag script] [--handlers <template-file>]
// The tool reads the input and the prefix file as bytes (no line end translation). It writes
// hot::mask_embedded_scripts(input, tag, &found, prefix) to the output as bytes. The prefix is the
// content of the prefix file without one final line end (LF or CRLF), because the prefix has no
// line end. The default tag is "script".
// With --handlers <template-file> the tool also applies hot::append_handler_stubs (HOT-79) with the
// content of the template file. It writes the output when a block or a stub exists.
// A file with no block gives no output. The tool deletes an old file at the output path, so a
// build rule does not keep a stale unit. It prints "hotc: no script block in <in>" on stdout and
// exits with code 0. CMake checks the output file, so the exit code 0 suits a custom command.
// A read or write error prints a message and exits with code 1.
//
// Exit code: 0 success, 1 error, 2 bad usage.
#include "hot/backend.h"
#include "hot/clang_files_backend.h"
#include "hot/config.h"
#include "hot/file_lock.h"
#include "hot/embedded_script.h"
#include "hot/hotc_lib.h"
#include "hot/paths.h"
#include "hot/runtime/hashing.h"
#include "hot/runtime/process.h"
#include "migrate.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

// HOT_TIMING_ALL=1: all TranslateTiming fields of one translate call to stderr.
static void print_timing_all(const hotc::TranslateTiming& t, std::chrono::steady_clock::duration wall)
{
    const auto ms = [](int64_t ns) { return static_cast<double>(ns) / 1e6; };
    const auto L = [&](const char* n, int64_t ns) { std::fprintf(stderr, "timing %-18s %9.1f ms\n", n, ms(ns)); };
    const auto C = [&](const char* n, int64_t v) { std::fprintf(stderr, "timing %-18s %9lld\n", n, static_cast<long long>(v)); };
    L("front_ns", t.front_ns); L("parse_ns", t.parse_ns); L("parse_wait_ns", t.parse_wait_ns);
    L("reparse_ns", t.reparse_ns); L("stamps_ns", t.stamps_ns); L("disk_load_ns", t.disk_load_ns); L("walk_ns", t.walk_ns);
    L("body_parse_ns", t.body_parse_ns); L("lower_ns", t.lower_ns); L("check_ns", t.check_ns);
    L("emit_ns", t.emit_ns); L("import_read_ns", t.import_read_ns); L("import_parse_ns", t.import_parse_ns);
    L("import_view_ns", t.import_view_ns); L("import_copy_ns", t.import_copy_ns);
    L("foreign_class_ns", t.foreign_class_ns); L("own_class_ns", t.own_class_ns); L("check_class_ns", t.check_class_ns);
    C("parses", t.parses); C("absent", t.absent); C("body_parses", t.body_parses); C("body_unknown", t.body_unknown);
    C("root_walks", t.root_walks); C("unit_reused", t.unit_reused); C("preamble_builds", t.preamble_builds);
    C("import_cache_hits", t.import_cache_hits); C("import_cache_misses", t.import_cache_misses);
    C("foreign_classes", t.foreign_classes); C("own_classes", t.own_classes);
    std::fprintf(stderr, "timing first_absent        %s\n", t.first_absent.empty() ? "-" : t.first_absent.c_str());
    for (int i = 0; i < 16; ++i)
        if (t.front_step_ns[i])
            std::fprintf(stderr, "timing front_step[%d]       %9.1f ms\n", i, ms(t.front_step_ns[i]));
    for (int r = 0; r < 2; ++r)
        for (int i = 0; i < 40; ++i)
            if (t.step_ns[r][i])
                std::fprintf(stderr, "timing step[%d][%d]          %9.1f ms\n", r, i, ms(t.step_ns[r][i]));
    L("sum(f+lo+ch+em)", t.front_ns + t.lower_ns + t.check_ns + t.emit_ns);
    std::fprintf(stderr, "timing wall                %9.1f ms\n",
        std::chrono::duration<double, std::milli>(wall).count());
}

namespace
{

[[noreturn]] void usage()
{
    std::fprintf(stderr,
        "usage: hotc <file.hot>... --gen N (--out-dir DIR | -o x.so) [-I dir]... [--resource-dir dir]\n"
        "            [--cxx command] [--cxxflag flag]... [--slots file] [--no-strict-borrowed] [--view=hot|std]\n"
        "            [--raw-diagnostics] [--compile-commands dir] [--std=c++17|c++20|c++23]\n"
        "       hotc --emit-cpp <file.hot> --gen N [-o out.cpp] [-I dir]... [--prelude file]... [--no-strict-borrowed] "
        "[--view=hot|std]\n"
        "            [--slots file] [--resource-dir dir] [--std=c++17|c++20|c++23]\n"
        "       hotc --aot <file.hot>... --out-dir DIR [-I dir]... [--prelude file]... [--no-strict-borrowed]\n"
        "            [--view=hot|std] [--resource-dir dir] [--std=c++17|c++20|c++23] [--aot-optimized]\n"
        "            [--no-lean-structs]\n"
        "            [-D<name>[=value]]... [-U<name>]... [--defines-file file] [--includes-file file]\n"
        "            [--scripts-file file] [--jobs N] [--aot-include pattern]... [--aot-exclude pattern]...\n"
        "            [--aot-prelude-name name]... [--embedded-suffix suffix --embedded-prefix file\n"
        "            [--embedded-handlers file] [--embedded-tag tag]]\n"
        "       hotc --aot-unit <file.hot> [--unit-name name] --out-dir DIR [--depfile f] [the options of --aot]\n"
        "       hotc --aot-registry --scripts-file file --out-dir DIR [the options of --aot]\n"
        "       hotc --make-pch --out file [the options of --aot]   (use it with --pch file)\n"
        "       hotc --migrate [--check] <file.hot>... [-I dir]... [--prelude file]... [-D<name>[=value]]...\n"
        "       hotc --mask-embedded <in.rml> <prefix-file> -o <out.hot> [--tag script] [--handlers <template-file>]\n"
        "  --defines-file <file> (--aot) one define for each line: NAME or NAME=value; -D and -U lines also work\n"
        "  --includes-file <file> (--aot) one include directory for each line, as -I\n"
        "  --scripts-file <file> (--aot) one script for each line: PATH or PATH<TAB>UNIT_NAME; not with --unit-name\n"
        "  --aot-include, --aot-exclude <pattern>, --aot-prelude-name <name> (--aot) text for the table fields\n"
        "  --embedded-suffix <suffix> (--aot) an input with the suffix is a document: mask it, then translate\n"
        "  --embedded-prefix, --embedded-handlers <file>, --embedded-tag <tag> (--aot) the rule of the documents\n"
        "  --jobs <N>           (--aot) translate on N threads, 1..4096 (default: HOT_JOBS or min(cores, 16); 1 on Windows)\n"
        "  --unit-name <name>   (--aot, --emit-cpp) the unit name of the n-th script (default: the stem)\n"
        "  --mask-embedded      mask the <script> blocks of <in>, write <out.hot>; no block: no file, exit code 0\n"
        "Each mode also accepts:\n"
        "  --depfile <path>     write the headers and imported scripts that the translation read (Make format)\n"
        "  --facts-cache <dir>  keep the native facts of the parse in <dir>; a later run reads them\n"
        "  --target <triple>    the target triple of the parse and of the modules (-target)\n"
        "  --sysroot <dir>      the sysroot of the parse and of the modules (--sysroot=)\n"
        "  --host-implib <path> the import library of the host for the link of a module DLL (build mode)\n"
        "  --mod-library <path> (build mode) link all scripts into one mod library with a unit table\n"
        "  --cache-dir <dir>    (build mode) reuse the object files of the directory; HOT_CACHE=0 turns it off\n");
    std::exit(2);
}

// Reads a whole file as bytes. A false result means a read error. Without "keep_cr", Windows
// changes CRLF to LF, as a text stream does.
// On Windows changes CRLF to LF, as a text stream does. Other systems keep the text.
void drop_crlf([[maybe_unused]] std::string& text)
{
#ifdef _WIN32
    for (size_t at = 0; (at = text.find("\r\n", at)) != std::string::npos; ++at)
        text.erase(at, 1);
#endif
}

bool read_file(const std::string& path, std::string& text, bool keep_cr = false)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    if (f.bad())
        return false;
    text = ss.str();
    if (!keep_cr)
        drop_crlf(text);
    return true;
}

// Removes one final line end (LF or CRLF). The prefix and the handler template have no line end.
void drop_final_eol(std::string& text)
{
    if (!text.empty() && text.back() == '\n')
    {
        text.pop_back();
        if (!text.empty() && text.back() == '\r')
            text.pop_back();
    }
}

// The unit text of a document with embedded scripts: the masked blocks, then the handler stubs
// when "tpl" is not null. "found" is true when a block or a stub exists. --mask-embedded and the
// AOT documents share it, so the text and the hash agree with the run time.
std::string mask_document(const std::string& text, const std::string& tag, std::string prefix,
    const std::string* tpl, bool& found)
{
    drop_final_eol(prefix);
    found = false;
    std::string masked = hot::mask_embedded_scripts(text, tag, &found, prefix);
    if (tpl)
    {
        std::string stubs = *tpl;
        drop_final_eol(stubs);
        bool stubbed = false;
        masked = hot::append_handler_stubs(text, std::move(masked), prefix, stubs, &stubbed);
        found = found || stubbed;
    }
    return masked;
}

struct Args
{
    bool emit_cpp = false;
    bool aot = false;
    bool migrate = false; // --migrate
    bool check = false; // --check: with --migrate, change no file
    bool aot_optimized = false; // --aot-optimized: needs --aot
    bool aot_unit = false; // --aot-unit: translate one script, write <unit>.aot.meta and no registry
    bool aot_registry = false; // --aot-registry: write the registry from the .aot.meta files
    bool make_pch = false; // --make-pch: write the PCH of the probe head to "out"
    std::string out; // --out
    std::string pch; // --pch
    std::string facts_cache; // --facts-cache
    bool has_compiler_option = false; // --cxx, --cxxflag, --slots, --gen, -o
    std::vector<std::string> inputs;
    std::vector<std::string> unit_names; // --unit-name: one for each input, in the order of the inputs
    std::vector<std::string> input_units; // one for each input: the unit name from --scripts-file, or empty
    unsigned jobs = 0; // --jobs: the count of threads of --aot (0: HOT_JOBS or the default)
    bool has_scripts_file = false; // the flag --scripts-file is present
    std::string out_dir, output, slots, resource_dir;
    std::string target, sysroot; // --target, --sysroot: empty means the default of the build
    std::string host_implib; // --host-implib: the import library of the host (build mode)
    std::string cache_dir; // --cache-dir: the object cache (build mode)
    std::string sdk_identity; // --sdk-identity: hot_aot_identity.txt of the game (build mode, a mod library)
    std::string mod_library; // --mod-library: the one library of all scripts (build mode)
    std::string std_version; // --std=: empty means the standard of the host
    std::vector<std::string> include_dirs, preludes, cxxflags;
    // --aot-include, --aot-exclude, --aot-prelude-name: the text of the table fields (include/hot/aot.h)
    std::vector<std::string> aot_includes, aot_excludes, aot_prelude_names;
    std::string cxx;
    int gen = 0;
    // Options that only one mode accepts.
    bool has_build_only = false; // --out-dir, --cxx, --cxxflag
    bool has_emit_only = false; // --prelude
    bool has_aot_only = false; // -D, -U, --defines-file, --includes-file
    std::vector<std::string> defines; // "-DNAME[=value]" and "-UNAME", in the order of the command line
    bool bad_list_file = false; // a --defines-file, --includes-file or --scripts-file that cannot be read
    std::string format_lib = hot::format_lib_name(); // the default of the Format and Formatter entries
    std::string view_type = hot::view_type_name(); // --view=hot|std (default: the view type of this build)
    bool view_given = false; // the flag --view is present
    bool strict_borrowed = true; // --no-strict-borrowed turns it off
    bool lean_structs = true; // --no-lean-structs turns it off
    bool raw_diagnostics = false; // --raw-diagnostics: the compiler text as it is
    std::string compile_commands; // --compile-commands: the directory of compile_commands.json
    std::string depfile; // --depfile: the dependency file of the build system
    // --embedded-suffix, --embedded-prefix, --embedded-handlers, --embedded-tag (--aot)
    std::string embedded_suffix, embedded_prefix, embedded_handlers, embedded_tag = "script";
};

// The lines of a list file without the empty lines and the line end characters. Gives false when
// the file cannot be read.
bool read_lines(const std::string& path, std::vector<std::string>& lines)
{
    std::string text;
    if (!read_file(path, text))
    {
        std::fprintf(stderr, "hotc: error: cannot read %s\n", path.c_str());
        return false;
    }
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
    {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        if (!line.empty())
            lines.push_back(line);
    }
    return true;
}

Args parse_args(int argc, char** argv)
{
    Args r;
    for (int i = 1; i < argc; ++i)
    {
        std::string a = argv[i];
        auto next = [&]() -> std::string
        {
            if (i + 1 >= argc)
                usage();
            return argv[++i];
        };
        if (a == "--emit-cpp")
            r.emit_cpp = true;
        else if (a == "--migrate")
            r.migrate = true;
        else if (a == "--check")
            r.check = true;
        else if (a == "--aot")
            r.aot = true;
        else if (a == "--aot-optimized")
            r.aot_optimized = true;
        else if (a == "--aot-unit")
        {
            r.aot_unit = true;
            r.inputs.push_back(next());
            r.input_units.push_back(std::string());
        }
        else if (a == "--aot-registry")
            r.aot_registry = true;
        else if (a == "--aot-include" || a == "--aot-exclude" || a == "--aot-prelude-name")
        {
            (a == "--aot-include" ? r.aot_includes : a == "--aot-exclude" ? r.aot_excludes : r.aot_prelude_names)
                .push_back(next());
            r.has_aot_only = true;
        }
        else if (a == "--embedded-suffix" || a == "--embedded-prefix" || a == "--embedded-handlers"
            || a == "--embedded-tag")
        {
            (a == "--embedded-suffix"     ? r.embedded_suffix
                : a == "--embedded-prefix" ? r.embedded_prefix
                : a == "--embedded-handlers" ? r.embedded_handlers
                                             : r.embedded_tag) = next();
            r.has_aot_only = true;
        }
        else if (a == "--sdk-identity")
        {
            r.sdk_identity = next();
            r.has_build_only = true;
        }
        else if (a == "--mod-library")
        {
            r.mod_library = next();
            r.has_build_only = true;
        }
        else if (a == "--gen")
        {
            r.gen = std::atoi(next().c_str());
            r.has_compiler_option = true;
        }
        else if (a == "-o")
        {
            r.output = next();
            r.has_compiler_option = true;
        }
        else if (a == "--slots")
        {
            r.slots = next();
            r.has_compiler_option = true;
        }
        else if (a == "--resource-dir")
            r.resource_dir = next();
        else if (a == "--make-pch")
            r.make_pch = true;
        else if (a == "--out")
            r.out = next();
        else if (a == "--pch")
            r.pch = next();
        else if (a == "--facts-cache")
            r.facts_cache = next();
        else if (a == "--depfile")
            r.depfile = next();
        else if (a == "--target")
            r.target = next();
        else if (a == "--sysroot")
            r.sysroot = next();
        else if (a == "--host-implib")
        {
            r.host_implib = next();
            r.has_build_only = true;
        }
        else if (a == "--cache-dir")
        {
            r.cache_dir = next();
            r.has_build_only = true;
        }
        else if (a == "--out-dir")
        {
            r.out_dir = next();
            r.has_build_only = true;
        }
        else if (a == "--cxx")
        {
            r.cxx = next();
            r.has_build_only = true;
            r.has_compiler_option = true;
        }
        else if (a == "--cxxflag")
        {
            r.cxxflags.push_back(next());
            r.has_build_only = true;
            r.has_compiler_option = true;
        }
        else if (a == "--prelude")
        {
            r.preludes.push_back(next());
        }
        else if (a == "--unit-name")
        {
            r.unit_names.push_back(next());
        }
        else if (a == "--strict-borrowed")
            r.strict_borrowed = true;
        else if (a == "--no-strict-borrowed")
            r.strict_borrowed = false;
        else if (a == "--no-lean-structs")
            r.lean_structs = false;
        else if (a == "--raw-diagnostics")
            r.raw_diagnostics = true;
        else if (a == "--compile-commands")
        {
            r.compile_commands = next();
            r.has_build_only = true;
        }
        else if (a == "--view=hot")
        {
            r.view_type = "hot";
            r.view_given = true;
        }
        else if (a == "--view=std")
        {
            r.view_type = "std";
            r.view_given = true;
        }
        else if (a == "--std=c++17" || a == "--std=c++20" || a == "--std=c++23")
            r.std_version = a.substr(6);
        else if (a == "-D" || a == "-U")
        {
            r.defines.push_back(a + next());
            r.has_aot_only = true;
        }
        else if (a.rfind("-D", 0) == 0 || a.rfind("-U", 0) == 0)
        {
            r.defines.push_back(a);
            r.has_aot_only = true;
        }
        else if (a == "--defines-file" || a == "--includes-file")
        {
            const std::string file = next();
            std::vector<std::string> lines;
            if (!read_lines(file, lines))
                r.bad_list_file = true;
            for (const std::string& l : lines)
            {
                if (a == "--includes-file")
                    r.include_dirs.push_back(l);
                else
                    r.defines.push_back(l.rfind("-D", 0) == 0 || l.rfind("-U", 0) == 0 ? l : "-D" + l);
            }
            r.has_aot_only = true;
        }
        else if (a == "--jobs")
        {
            const std::string v = next();
            char* end = nullptr;
            const unsigned long n = std::strtoul(v.c_str(), &end, 10);
            if (v.empty() || *end != '\0' || n < 1 || n > 4096)
                usage();
            r.jobs = static_cast<unsigned>(n);
            r.has_aot_only = true;
        }
        else if (a == "--scripts-file")
        {
            const std::string file = next();
            std::vector<std::string> lines;
            if (!read_lines(file, lines))
                r.bad_list_file = true;
            for (const std::string& l : lines)
            {
                const size_t tab = l.find('\t');
                r.inputs.push_back(l.substr(0, tab));
                r.input_units.push_back(tab == std::string::npos ? std::string() : l.substr(tab + 1));
            }
            r.has_scripts_file = true;
            r.has_aot_only = true;
        }
        else if (a == "-I")
            r.include_dirs.push_back(next());
        else if (a.rfind("-I", 0) == 0)
            r.include_dirs.push_back(a.substr(2));
        else if (!a.empty() && a[0] == '-')
        {
            std::fprintf(stderr, "hotc: unknown option %s\n", a.c_str());
            usage();
        }
        else
        {
            r.inputs.push_back(a);
            r.input_units.push_back(std::string());
        }
    }
    return r;
}

// Prints the errors and the warnings of the translator. The default form is the form of a
// rewritten compiler diagnostic. --raw-diagnostics prints the text as it is.
std::string diagnostics_text(const Args& args, const hotc::TranslateOptions& opt, const hotc::TranslateResult& r)
{
    std::string all;
    hotc::ScriptTexts scripts = hotc::script_texts(opt.script_name, opt.script_text, r);
    scripts.insert(scripts.end(), opt.modules.begin(), opt.modules.end());
    for (const std::string* text : {&r.diagnostics, &r.warnings})
    {
        const std::string out = args.raw_diagnostics ? *text : hotc::rewrite_translator_diagnostic(*text, scripts);
        all += out;
    }
    return all;
}

void print_diagnostics(const Args& args, const hotc::TranslateOptions& opt, const hotc::TranslateResult& r)
{
    std::fputs(diagnostics_text(args, opt, r).c_str(), stderr);
}

// The C++ identifier of a script name: letters, digits and "_".
std::string identifier(const std::string& name)
{
    std::string id;
    for (char c : name)
        id += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    return id;
}

// The unit name of a script file when no name is given: the file name without ".hot".
// Returns an empty text for a file name that ends with ".cpp.hot".
std::string default_unit(const std::string& path)
{
    std::string name = fs::path(path).filename().string();
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".hot") == 0)
        name.resize(name.size() - 4);
    else
        return name;
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".cpp") == 0)
        return {};
    return name;
}

// Writes the file. With "only_if_changed" an existing file with the same content stays as it is,
// so its time stamp stays. With "err" an error text goes to "err" and not to stderr.
bool write_file(const std::string& path, const std::string& text, bool only_if_changed = false,
    std::string* err = nullptr)
{
    auto report = [&](const std::string& message)
    {
        if (err)
            *err += message;
        else
            std::fputs(message.c_str(), stderr);
    };
    if (only_if_changed)
    {
        std::string old;
        if (read_file(path, old) && old == text)
            return true;
    }
    // The text goes to "path.<pid>.tmp" first, then the rename replaces the file. A reader never sees half a file.
    const std::string tmp = path + "." + std::to_string(hot::detail::process_id()) + ".tmp";
    {
        std::ofstream of(tmp, std::ios::binary); // binary: LF line ends on each platform
        if (of)
            of << text;
        if (!of || (of.close(), of.fail()))
        {
            report("hotc: error: cannot write " + path + "\n");
            std::error_code ec;
            fs::remove(tmp, ec);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec)
    {
        report("hotc: error: cannot write " + path + ": " + ec.message() + "\n");
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

// One rule of a dependency file: an output and the files that it depends on.
struct DepRule
{
    std::string target;
    std::vector<std::string> deps;
};

// A path in the Make format. A space and a '#' get a backslash. A '$' is doubled.
std::string depfile_path(const std::string& path)
{
    std::string r;
    for (char c : path)
    {
        if (c == ' ' || c == '#')
            r += '\\';
        else if (c == '$')
            r += '$';
        r += c;
    }
    return r;
}

// Writes the dependency file: one line for each rule. A dependency is an absolute path, so the
// working directory of the build system does not matter. All outputs of one call come from one
// command, and a change of any dependency must run it again. Some build systems (the CMake
// Makefile generators) read only the first rule. So each rule lists the dependencies of all rules.
bool write_depfile(const std::string& path, const std::vector<DepRule>& rules)
{
    std::vector<std::string> all;
    std::set<std::string> seen;
    for (const DepRule& rule : rules)
        for (const std::string& d : rule.deps)
        {
            // The file system resolves ".." here. A lexical form is wrong when a directory is a link.
            std::error_code ec;
            fs::path p = fs::weakly_canonical(fs::absolute(d, ec), ec);
            if (ec)
                p = fs::path(d);
            if (seen.insert(p.generic_string()).second)
                all.push_back(p.generic_string());
        }
    std::string text;
    for (const DepRule& rule : rules)
    {
        text += depfile_path(rule.target) + ":";
        for (const std::string& d : all)
            text += " " + depfile_path(d);
        text += "\n";
    }
    return write_file(path, text);
}

// Writes the text as a C++ string literal, one literal for each line (adjacent literals join).
std::string cpp_string_literal(const std::string& text)
{
    std::string out;
    size_t pos = 0;
    while (pos < text.size())
    {
        const size_t eol = text.find('\n', pos);
        const size_t end = eol == std::string::npos ? text.size() : eol + 1;
        out += "    \"";
        for (size_t i = pos; i < end; ++i)
        {
            const char c = text[i];
            if (c == '\n')
                out += "\\n";
            else if (c == '\\' || c == '"')
            {
                out += '\\';
                out += c;
            }
            else
                out += c;
        }
        out += "\"\n";
        pos = end;
    }
    return out.empty() ? "    \"\"\n" : out;
}

// The options of each mode that translates, with the preludes. False: a prelude cannot be read.
bool set_translate_options(const Args& args, hotc::TranslateOptions& opt)
{
    opt.generation = 1;
    opt.strict_borrowed = args.strict_borrowed;
    opt.lean_structs = args.lean_structs;
    opt.format_lib = args.format_lib;
    opt.view_type = args.view_type;
    // Without --resource-dir the translator needs the default. A portable build finds it at run time.
    opt.resource_dir = args.resource_dir.empty() ? hot::default_paths().resource_dir : args.resource_dir;
    opt.target = args.target;
    opt.sysroot = args.sysroot;
    opt.std_version = args.std_version;
    opt.include_dirs = args.include_dirs;
    opt.defines = args.defines;
    opt.pch = args.pch;
    opt.facts_cache_dir = args.facts_cache;
    for (const std::string& file : args.preludes)
    {
        std::string text;
        if (!read_file(file, text))
        {
            std::fprintf(stderr, "hotc: error: cannot read %s\n", file.c_str());
            return false;
        }
        opt.preludes.emplace_back(file, std::move(text));
    }
    return true;
}

// The unit name of each input. The C++ names of two units must differ, and so must the file
// names of the outputs (the unit names). False: an error message is printed.
bool unit_names_of(const Args& args, std::vector<std::string>& unit_names)
{
    if (args.has_scripts_file && !args.unit_names.empty())
    {
        std::fprintf(stderr, "hotc: error: --unit-name does not work with --scripts-file\n");
        return false;
    }
    if (!args.unit_names.empty() && args.unit_names.size() != args.inputs.size())
    {
        std::fprintf(stderr, "hotc: error: give one --unit-name for each script or none\n");
        return false;
    }
    std::set<std::string> ids, folded; // "folded" holds the lower-case unit names
    auto fold = [](std::string text)
    {
        for (char& c : text)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        return text;
    };
    for (size_t i = 0; i < args.inputs.size(); ++i)
    {
        const std::string given = !args.unit_names.empty() ? args.unit_names[i] : args.input_units[i];
        const std::string unit = given.empty() ? default_unit(args.inputs[i]) : given;
        if (unit.empty())
        {
            std::fprintf(stderr, "hotc: error: the name %s ends with .cpp.hot\n", args.inputs[i].c_str());
            return false;
        }
        unit_names.push_back(unit);
        if (!ids.insert(identifier(unit)).second || !folded.insert(fold(unit)).second)
        {
            std::fprintf(stderr, "hotc: error: two scripts have the name %s\n", unit_names.back().c_str());
            return false;
        }
    }
    return true;
}

// The data of one translated unit that write_registry needs. --aot-unit writes it to the file
// <unit>.aot.meta, and --aot-registry reads it.
struct UnitRecord
{
    std::string unit;
    uint64_t iface_hash = 0;
    uint64_t source_hash = 0;
    std::vector<std::pair<std::string, uint64_t>> import_hashes;
    hot::IfaceInfo iface_info;
    hot::UseInfo use_info;
    std::vector<std::string> slot_lines; // the lines of slots_out and then of sigs_out
    bool keeps_fn_table = false;
    std::vector<std::pair<std::string, uint64_t>> deps; // each dependency: the path and the content hash
};

UnitRecord make_record(const hotc::TranslateResult& r, uint64_t source_hash)
{
    UnitRecord u{r.unit, r.iface_hash, source_hash, r.import_hashes, r.iface_info, r.use_info, {}, r.keeps_fn_table, {}};
    std::istringstream lines(r.slots_out + r.sigs_out);
    for (std::string line; std::getline(lines, line);)
        u.slot_lines.push_back(line);
    for (const std::string& dep : r.dependencies)
    {
        std::string text;
        read_file(dep, text); // a file that cannot be read has the hash of an empty text
        u.deps.push_back({dep, hot::hash_script_text(text)});
    }
    return u;
}

// The text of <unit>.aot.meta: one "key value" line for each field. A list has one line for each item.
std::string encode_record(const UnitRecord& u)
{
    std::string t = "unit " + u.unit + "\niface_hash " + std::to_string(u.iface_hash) + "\nsource_hash "
        + std::to_string(u.source_hash) + "\nkeeps_fn_table " + (u.keeps_fn_table ? "1" : "0") + "\n";
    if (u.iface_info.known)
        t += "iface_info " + hot::encode_iface_info(u.iface_info) + "\n";
    if (u.use_info.known)
        t += "use_names " + hot::encode_use_names(u.use_info.names) + "\n";
    for (const std::string& s : u.use_info.strong)
        t += "use_strong " + s + "\n";
    for (const auto& [unit, hash] : u.import_hashes)
        t += "import " + std::to_string(hash) + " " + unit + "\n";
    for (const std::string& line : u.slot_lines)
        t += "slot " + line + "\n";
    for (const auto& [path, hash] : u.deps)
        t += "dep " + std::to_string(hash) + " " + path + "\n";
    return t;
}

// The inverse of encode_record. False for a bad text.
bool decode_record(const std::string& text, UnitRecord& u)
{
    auto number = [](const std::string& s, uint64_t& v)
    {
        char* end = nullptr;
        v = std::strtoull(s.c_str(), &end, 10);
        return !s.empty() && *end == '\0';
    };
    // "<number> <text>": the form of an import and of a dependency.
    auto pair = [&](const std::string& s, std::vector<std::pair<std::string, uint64_t>>& list)
    {
        const size_t sp = s.find(' ');
        uint64_t v = 0;
        if (sp == std::string::npos || !number(s.substr(0, sp), v))
            return false;
        list.push_back({s.substr(sp + 1), v});
        return true;
    };
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
    {
        const size_t sp = line.find(' ');
        if (sp == std::string::npos)
            return false;
        const std::string key = line.substr(0, sp), value = line.substr(sp + 1);
        uint64_t v = 0;
        bool ok = true;
        if (key == "unit")
            u.unit = value;
        else if (key == "iface_hash")
            ok = number(value, u.iface_hash);
        else if (key == "source_hash")
            ok = number(value, u.source_hash);
        else if (key == "keeps_fn_table")
            ok = number(value, v) && v <= 1 && ((u.keeps_fn_table = v == 1), true);
        else if (key == "iface_info")
            ok = hot::decode_iface_info(value, u.iface_info) && u.iface_info.known;
        else if (key == "use_names")
            ok = hot::decode_use_names(value, u.use_info.names) && (u.use_info.known = true);
        else if (key == "use_strong")
            u.use_info.strong.push_back(value);
        else if (key == "import")
            ok = pair(value, u.import_hashes);
        else if (key == "slot")
            u.slot_lines.push_back(value);
        else if (key == "dep")
            ok = pair(value, u.deps);
        else
            ok = false;
        if (!ok)
            return false;
    }
    return !u.unit.empty();
}

int write_registry(const Args& args, const hotc::TranslateOptions& base, const std::vector<UnitRecord>& records);

int run_aot(const Args& args)
{
    if (args.has_compiler_option || args.out_dir.empty())
        usage();
    if (args.aot_unit && (args.inputs.size() != 1 || args.has_scripts_file))
        usage();
    if (args.bad_list_file)
        return 1;
    // An empty list file is valid: the program then has a table with no script.
    if (args.inputs.empty() && !args.has_scripts_file)
        usage();
    hotc::TranslateOptions base;
    if (!set_translate_options(args, base))
        return 1;
    base.aot = true;
    base.aot_optimized = args.aot_optimized;
    // The embedded rule: the files are read once for all documents.
    std::string embedded_prefix, embedded_tpl;
    if (!args.embedded_suffix.empty())
    {
        if (args.embedded_prefix.empty() || args.embedded_tag.empty())
        {
            std::fprintf(stderr, "hotc: error: --embedded-suffix needs --embedded-prefix and a tag\n");
            return 1;
        }
        for (const auto& [file, text] : {std::pair{&args.embedded_prefix, &embedded_prefix},
                 std::pair{&args.embedded_handlers, &embedded_tpl}})
            if (!file->empty() && !read_file(*file, *text, true))
            {
                std::fprintf(stderr, "hotc: error: cannot read %s\n", file->c_str());
                return 1;
            }
    }
    auto is_document = [&](const std::string& path)
    {
        const std::string& suffix = args.embedded_suffix;
        return !suffix.empty() && path.size() >= suffix.size()
            && path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    std::vector<std::string> unit_names;
    if (!unit_names_of(args, unit_names))
        return 1;
    std::error_code ec;
    fs::create_directories(args.out_dir, ec);
    for (const std::string& unit : unit_names) // a unit name can hold directories
        fs::create_directories(fs::path(args.out_dir + "/" + unit).parent_path(), ec);

    hotc::TranslatorSession session;
    session.set_tu_cache_limit(0); // the batch parses each script once
    std::vector<DepRule> dep_rules;
    bool failed = false;
    // The result of one script. A worker fills its own slot only.
    struct Slot
    {
        hotc::TranslateOptions opt;
        hotc::TranslateResult r;
        std::string out; // the path of the .aot.cpp file
        std::string diag; // the text for stderr: a read error or the diagnostics
        bool read_ok = false;
        bool write_failed = false;
        uint64_t source_hash = 0;
    };
    const size_t count = args.inputs.size();
    std::vector<Slot> results(count);
    std::vector<char> done(count, 0);
    std::mutex mutex;
    size_t printed = 0; // the scripts that have a progress line; guarded by "mutex"
    std::atomic<size_t> next_index{0};

    auto translate_one = [&](size_t input)
    {
        Slot& slot = results[input];
        const std::string& path = args.inputs[input];
        const std::string id = identifier(unit_names[input]);
        slot.out = args.out_dir + "/" + unit_names[input] + ".aot.cpp";
        hotc::TranslateOptions& opt = slot.opt;
        opt = base;
        opt.script_name = path;
        opt.unit_name = unit_names[input];
        opt.output_name = slot.out;
        const bool document = is_document(path);
        if (!read_file(path, opt.script_text, document))
        {
            slot.diag = "hotc: error: cannot read " + path + "\n";
            return;
        }
        if (document)
        {
            // A document with no code is a unit with only the prefix: the table lists each document.
            bool found = false;
            std::string unit = mask_document(opt.script_text, args.embedded_tag, embedded_prefix,
                args.embedded_handlers.empty() ? nullptr : &embedded_tpl, found);
            if (!found)
            {
                unit = embedded_prefix;
                drop_final_eol(unit);
            }
            drop_crlf(unit); // the rule of read_file for a script
            opt.script_text = std::move(unit);
        }
        slot.read_ok = true;
        const auto wall_start = std::chrono::steady_clock::now();
        slot.r = hotc::translate(opt, session);
        if (const char* e = std::getenv("HOT_TIMING_ALL"); e && std::string(e) == "1")
            print_timing_all(slot.r.timing, std::chrono::steady_clock::now() - wall_start);
        slot.diag = diagnostics_text(args, opt, slot.r);
        if (!slot.r.ok)
            return;
        // Each script gets its own register function, so the scripts link into one program.
        std::string cpp = slot.r.cpp;
        const size_t eol = cpp.find('\n');
        cpp.insert(eol == std::string::npos ? cpp.size() : eol + 1,
            "#define script_register hot_script_register_" + id + "\n");
        cpp += "#undef script_register\n";
        if (!write_file(slot.out, cpp, true, &slot.diag))
            slot.write_failed = true;
        // The interface header of the script: the importers include it. The TU does not include it.
        if (!write_file(args.out_dir + "/" + unit_names[input] + ".iface.h", slot.r.iface_header, true, &slot.diag))
            slot.write_failed = true;
        // The shell header (empty for optimized AOT code). The build lists it as an output of each unit.
        if (!write_file(args.out_dir + "/" + unit_names[input] + ".shell.h", slot.r.shell_header, true, &slot.diag))
            slot.write_failed = true;
        slot.source_hash = hot::hash_script_text(opt.script_text);
    };
    // Prints the progress line and the text of each finished script, in the order of the scripts.
    auto print_ready = [&]()
    {
        while (printed < count && done[printed])
        {
            // The progress line names the script with the extension of its input file (.hot or .cpp).
            std::string name = unit_names[printed];
            const std::string ext = fs::path(args.inputs[printed]).extension().string();
            if (name.size() < ext.size() || name.compare(name.size() - ext.size(), ext.size(), ext) != 0)
                name += ext;
            if (!args.aot_unit)
                std::fprintf(stderr, "[%zu/%zu] %s\n", printed + 1, count, name.c_str());
            std::fputs(results[printed].diag.c_str(), stderr);
            ++printed;
        }
        std::fflush(stderr);
    };
    auto work = [&]()
    {
        for (size_t input; (input = next_index.fetch_add(1)) < count;)
        {
            try
            {
                translate_one(input);
            }
            catch (const std::exception& e)
            {
                results[input].read_ok = false;
                results[input].diag += std::string("hotc: error: internal error: ") + e.what() + "\n";
            }
            catch (...)
            {
                results[input].read_ok = false;
                results[input].diag += "hotc: error: internal error\n";
            }
            std::lock_guard<std::mutex> lock(mutex);
            done[input] = 1;
            print_ready();
        }
    };
    {
        const unsigned jobs = args.jobs ? args.jobs : hot::build_jobs();
        const size_t threads = std::min<size_t>(jobs, count);
        // The guard joins all threads on each path.
        struct Pool
        {
            std::vector<std::thread> threads;
            ~Pool()
            {
                for (std::thread& t : threads)
                    if (t.joinable())
                        t.join();
            }
        } pool;
        for (size_t t = 1; t < threads; ++t)
        {
            try
            {
                pool.threads.emplace_back(work);
            }
            catch (const std::system_error&)
            {
                break; // the caller thread runs the remaining work
            }
        }
        work();
    }
    // The records, in the order of the scripts.
    std::vector<UnitRecord> records;
    for (size_t input = 0; input < count; ++input)
    {
        Slot& slot = results[input];
        if (!slot.read_ok || !slot.r.ok || slot.write_failed)
        {
            failed = true;
            continue;
        }
        records.push_back(make_record(slot.r, slot.source_hash));
        dep_rules.push_back({slot.out, slot.r.dependencies});
    }
    if (failed)
        return 1;
    if (args.aot_unit)
    {
        if (!write_file(args.out_dir + "/" + unit_names[0] + ".aot.meta", encode_record(records[0]), true))
            return 1;
    }
    else if (write_registry(args, base, records) != 0)
        return 1;
    if (!args.depfile.empty() && !write_depfile(args.depfile, dep_rules))
        return 1;
    return 0;
}

// Writes the global outputs of an AOT build from the records of all units, in the order of the
// scripts: hot_aot_registry.cpp, hot_aot_identity.txt, hot_aot_slots.txt and hot_aot_preludes/.
int write_registry(const Args& args, const hotc::TranslateOptions& base, const std::vector<UnitRecord>& records)
{
    std::vector<std::string> names;
    // The interface hash and the imports of each script, in the order of "names".
    std::vector<std::pair<uint64_t, std::vector<std::pair<std::string, uint64_t>>>> units;
    std::vector<uint64_t> source_hashes; // the hash of the text of each script, in the order of "names"
    std::vector<hot::IfaceInfo> iface_infos; // the fine data of each script, in the order of "names"
    std::vector<hot::UseInfo> use_infos;
    std::string slots; // the manifests of all scripts: a class belongs to one script
    std::set<std::string> seen_slot_lines;
    std::vector<std::string> kept_tables; // the units that keep the function table in optimized AOT
    bool failed = false;
    std::error_code ec;
    for (const UnitRecord& r : records)
    {
        // An importer has the lines of the classes of its imports too. A line is in the manifest
        // once: a backend seeds its slot file with it and makes one enumerator for each line.
        for (const std::string& line : r.slot_lines)
            if (seen_slot_lines.insert(line).second)
                slots += line + "\n";
        if (r.keeps_fn_table)
            kept_tables.push_back(r.unit);
        names.push_back(r.unit);
        source_hashes.push_back(r.source_hash);
        iface_infos.push_back(r.iface_info);
        use_infos.push_back(r.use_info);
        units.push_back({r.iface_hash, r.import_hashes});
    }
    if (!kept_tables.empty())
    {
        std::string line = "hotc: optimized AOT keeps the function table of " + std::to_string(kept_tables.size()) + " unit(s): ";
        for (size_t i = 0; i < kept_tables.size(); ++i)
            line += (i ? ", " : "") + kept_tables[i];
        std::fprintf(stderr, "%s\n", line.c_str());
    }
    // An import must be a script of the input list: the table has to hold its unit.
    for (size_t i = 0; i < names.size(); ++i)
        for (const auto& imp : units[i].second)
            if (std::find(names.begin(), names.end(), imp.first) == names.end())
            {
                std::fprintf(stderr, "hotc: error: the script %s imports the script %s, which is not in the input list\n",
                    names[i].c_str(), imp.first.c_str());
                failed = true;
            }
    if (failed)
        return 1;
    std::vector<std::string> prelude_texts;
    for (const auto& p : base.preludes)
        prelude_texts.push_back(p.second);
    const uint64_t env_hash = hot::aot_env_hash(prelude_texts, base.format_lib, base.view_type, base.std_version);

    std::string reg = "// Generated by hotc --aot. Do not edit.\n#include \"hot/aot.h\"\n\n";
    for (const std::string& n : names)
        reg += "extern \"C\" void hot_script_register_" + identifier(n) + "(hot::Registry&);\n";
    reg += "\nnamespace hot {\nnamespace {\n";
    // The imports of each script: the loader checks the interface hashes (Module::imports).
    for (size_t i = 0; i < names.size(); ++i)
    {
        if (units[i].second.empty())
            continue;
        reg += "const AotImport kImports_" + identifier(names[i]) + "[] = {\n";
        for (const auto& [unit, hash] : units[i].second)
            reg += "    {\"" + unit + "\", " + std::to_string(hash) + "ull},\n";
        reg += "};\n";
    }
    // The fine interface data: constant arrays (AotIface, AotUse). Unknown data gives no table: the
    // field of AotScript stays null.
    auto u64_array = [&](const std::string& var, const std::vector<uint64_t>& v)
    {
        if (v.empty())
            return;
        reg += "const uint64_t " + var + "[] = {";
        size_t n = 0;
        for (uint64_t x : v)
            reg += std::to_string(x) + (++n % 64 == 0 ? "ull,\n" : "ull, ");
        reg += "};\n";
    };
    for (size_t i = 0; i < names.size(); ++i)
    {
        const std::string id = identifier(names[i]);
        const hot::IfaceInfo& f = iface_infos[i];
        if (f.known)
        {
            if (!f.members.empty())
            {
                reg += "const AotMember kMembers_" + id + "[] = {";
                size_t n = 0;
                for (const hot::IfaceMember& m : f.members)
                    reg += "{" + std::to_string(m.name) + "ull, " + std::to_string(m.decl) + "ull}"
                        + (++n % 64 == 0 ? ",\n" : ", ");
                reg += "};\n";
            }
            u64_array("kIfaceNames_" + id, f.names);
            u64_array("kCopiedNames_" + id, f.copied_names);
            const auto ptr = [&](const char* prefix, bool has)
            { return has ? std::string(prefix) + id : std::string("nullptr"); };
            reg += "const AotIface kIface_" + id + " = {" + std::to_string(f.shape) + "ull, "
                + ptr("kMembers_", !f.members.empty()) + ", " + std::to_string(f.members.size()) + ", "
                + ptr("kIfaceNames_", !f.names.empty()) + ", " + std::to_string(f.names.size()) + ", "
                + ptr("kCopiedNames_", !f.copied_names.empty()) + ", " + std::to_string(f.copied_names.size())
                + "};\n";
        }
        const hot::UseInfo& u = use_infos[i];
        if (u.known)
        {
            u64_array("kUseNames_" + id, u.names);
            if (!u.strong.empty())
            {
                reg += "const char* const kUseStrong_" + id + "[] = {";
                size_t n = 0;
                for (const std::string& s : u.strong)
                    reg += "\"" + s + "\"" + (++n % 64 == 0 ? ",\n" : ", ");
                reg += "};\n";
            }
            reg += "const AotUse kUse_" + id + " = {" + (u.names.empty() ? std::string("nullptr") : "kUseNames_" + id)
                + ", " + std::to_string(u.names.size()) + ", "
                + (u.strong.empty() ? std::string("nullptr") : "kUseStrong_" + id) + ", "
                + std::to_string(u.strong.size()) + "};\n";
        }
    }
    // C++ has no array of size 0: a table with no script has a null pointer.
    reg += names.empty() ? "const AotScript* const kAotScripts = nullptr;\n" : "const AotScript kAotScripts[] = {\n";
    for (size_t i = 0; i < names.size(); ++i)
    {
        const std::string& n = names[i];
        const std::string id = identifier(n);
        reg += "    {\"" + n + "\", &hot_script_register_" + id + ", " + std::to_string(units[i].first) + "ull, "
            + (units[i].second.empty() ? std::string("nullptr, 0")
                                       : "kImports_" + id + ", " + std::to_string(units[i].second.size()))
            + ", " + std::to_string(source_hashes[i]) + "ull, "
            + (iface_infos[i].known ? "&kIface_" + id : std::string("nullptr")) + ", "
            + (use_infos[i].known ? "&kUse_" + id : std::string("nullptr")) + "},\n";
    }
    if (!names.empty())
        reg += "};\n";
    reg += "\n// The slot manifest of all scripts. A run-time backend seeds its slot file with it.\n";
    // Optimized AOT code has no slots: the manifest is empty.
    reg += "const char kAotSlots[] =\n" + cpp_string_literal(args.aot_optimized ? std::string() : slots) + ";\n";
    // Writes the array "id" of "texts" and gives the pointer and the count for the table.
    auto text_array = [&reg](const std::string& id, const std::vector<std::string>& texts)
    {
        if (texts.empty())
            return std::string("nullptr, 0");
        reg += "const char* const " + id + "[] = {";
        for (const std::string& t : texts)
            reg += cpp_string_literal(t) + ", ";
        reg += "};\n";
        return id + ", " + std::to_string(texts.size());
    };
    const std::string includes = text_array("kAotIncludes", args.aot_includes);
    const std::string excludes = text_array("kAotExcludes", args.aot_excludes);
    const std::string prelude_names = text_array("kAotPreludeNames", args.aot_prelude_names);
    // The build identity (decision 21 of doc/plan-single-aot-mode.md): the registry text, the parse
    // flags and the content of each native header and imported script. A mod library must have the same value.
    uint64_t id_hash = hot::hash_script_text(reg);
    for (const std::string& f : args.cxxflags)
        id_hash = hot::hash_text(f.c_str(), id_hash);
    {
        std::map<std::string, uint64_t> deps; // the path and the content hash, in the order of the paths
        for (const UnitRecord& r : records)
            deps.insert(r.deps.begin(), r.deps.end());
        for (const auto& [dep, hash] : deps)
            id_hash = hot::hash_text(dep.c_str(), hash ^ id_hash);
    }
    char build_id[17];
    std::snprintf(build_id, sizeof build_id, "%016llx", static_cast<unsigned long long>(id_hash));
    reg += "}  // namespace\n\nextern const AotTable aot_table;\n";
    reg += "const AotTable aot_table = {kAotScripts, " + std::to_string(names.size()) + ", kAotSlots, "
        + (args.aot_optimized ? "true" : "false") + ", " + std::to_string(env_hash) + "ull, " + includes + ", "
        + excludes + ", " + prelude_names + ", \"" + build_id + "\"};\n";
    reg += "}  // namespace hot\n";
    if (!write_file(args.out_dir + "/hot_aot_registry.cpp", reg, true))
        return 1;
    // The identity and the slot manifest for the mod SDK (hot_add_mod reads them).
    if (!write_file(args.out_dir + "/hot_aot_identity.txt",
            std::string("build_id ") + build_id + "\nenv_hash " + std::to_string(env_hash) + "\nplatform "
                + (args.target.empty() ? std::string(hot::platform_name()) : hot::platform_of_triple(args.target)) + "\nabi " + std::to_string(hot::kModAbiVersion) + "\n",
            true)
        || !write_file(args.out_dir + "/hot_aot_slots.txt", args.aot_optimized ? std::string() : slots, true))
        return 1;
    // The preludes in the order of the env hash, for the mod SDK: "<index>_<file name>".
    // Remove the files of an older run: a mod must compile with the current preludes only.
    fs::remove_all(args.out_dir + "/hot_aot_preludes", ec);
    for (size_t i = 0; i < base.preludes.size(); ++i)
    {
        char index[8];
        std::snprintf(index, sizeof index, "%03zu_", i);
        fs::create_directories(args.out_dir + "/hot_aot_preludes", ec);
        if (!write_file(args.out_dir + "/hot_aot_preludes/" + index + fs::path(base.preludes[i].first).filename().string(),
                base.preludes[i].second, true))
            return 1;
    }
    return 0;
}

// --aot-registry: the global outputs from the <unit>.aot.meta files of --aot-unit. No translation.
// Makes the PCH of the probe head: the headers that each script with these options parses first.
int run_make_pch(const Args& args)
{
    if (args.out.empty() || !args.inputs.empty() || args.has_compiler_option)
        usage();
    if (args.bad_list_file)
        return 1;
    hotc::TranslateOptions opt;
    if (!set_translate_options(args, opt))
        return 1;
    opt.script_name = "hotc_pch.hot";
    opt.pch = args.out;
    opt.make_pch = true;
    hotc::TranslateResult r = hotc::translate(opt);
    std::string text;
    DepRule rule{args.out, {}};
    if (!r.ok)
    { // the PCH is only for speed: empty outputs, and the units parse without it
        const std::string why = r.diagnostics.substr(0, r.diagnostics.find('\n'));
        std::fprintf(stderr, "hotc: warning: no probe PCH %s (%s); the units parse without it\n", args.out.c_str(),
            why.c_str());
        if (!write_file(args.out, "") || !write_file(args.out + ".txt", ""))
            return 1;
    }
    // The headers of the PCH: a change of one makes the PCH again.
    if (!args.depfile.empty() && (!r.ok || read_file(args.out + ".txt", text)))
    {
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);)
            if (line.rfind("file ", 0) == 0)
                rule.deps.push_back(line.substr(5));
        if (!write_depfile(args.depfile, {rule}))
            return 1;
    }
    return 0;
}

int run_registry(const Args& args)
{
    if (args.has_compiler_option || args.out_dir.empty() || !args.has_scripts_file || args.aot_unit)
        usage();
    if (args.bad_list_file)
        return 1;
    hotc::TranslateOptions base;
    std::vector<std::string> unit_names;
    if (!set_translate_options(args, base) || !unit_names_of(args, unit_names))
        return 1;
    std::vector<UnitRecord> records(unit_names.size());
    for (size_t i = 0; i < unit_names.size(); ++i)
    {
        const std::string path = args.out_dir + "/" + unit_names[i] + ".aot.meta";
        std::string text;
        if (!read_file(path, text))
        {
            std::fprintf(stderr, "hotc: error: the unit %s has no meta file %s\n", unit_names[i].c_str(), path.c_str());
            return 1;
        }
        if (!decode_record(text, records[i]))
        {
            std::fprintf(stderr, "hotc: error: the meta file %s is not valid\n", path.c_str());
            return 1;
        }
    }
    return write_registry(args, base, records);
}

// True when the two paths name the same existing file. A missing file is never the same file.
bool same_file(const std::string& a, const std::string& b)
{
    std::error_code ec;
    return fs::exists(a, ec) && fs::exists(b, ec) && fs::equivalent(a, b, ec);
}

// Fails when the path "out" is the same file as one input. The tool must never overwrite a script.
bool check_not_input(const Args& args, const std::string& out)
{
    for (const std::string& in : args.inputs)
        if (same_file(in, out))
        {
            std::fprintf(stderr, "hotc: error: the output file %s is the input file %s\n", out.c_str(), in.c_str());
            return false;
        }
    return true;
}

int run_emit(const Args& args)
{
    if (args.has_build_only || args.has_aot_only || args.inputs.size() != 1 || args.gen < 1)
        usage();
    hotc::TranslateOptions opt;
    if (!set_translate_options(args, opt))
        return 1;
    opt.generation = args.gen;
    opt.export_generation = true; // "--gen N" is explicit: the module names its generation
    const std::string& input = args.inputs[0];
    opt.script_name = input;
    if (args.unit_names.size() > 1)
    {
        std::fprintf(stderr, "hotc: error: --emit-cpp takes one --unit-name\n");
        return 1;
    }
    if (!args.unit_names.empty())
        opt.unit_name = args.unit_names[0];
    opt.output_name = args.output; // empty: the default name
    if (!args.output.empty() && !check_not_input(args, args.output))
        return 1;
    if (!args.depfile.empty() && args.output.empty())
    {
        std::fprintf(stderr, "hotc: error: --depfile needs -o in the mode --emit-cpp\n");
        return 2;
    }
    if (!read_file(input, opt.script_text))
    {
        std::fprintf(stderr, "hotc: error: cannot read %s\n", input.c_str());
        return 1;
    }
    if (!args.slots.empty())
    {
        const hot::FileLock lock(args.slots);
        read_file(args.slots, opt.slots_in); // a missing slot file is empty
    }

    hotc::TranslateResult r = hotc::translate(opt);
    print_diagnostics(args, opt, r);
    if (!r.ok)
        return 1;

    if (args.output.empty())
    {
        std::fputs(r.cpp.c_str(), stdout);
    }
    else
    {
        if (!write_file(args.output, r.cpp))
            return 1;
    }
    if (!args.slots.empty())
    {
        // Parallel hotc runs can share one slot file: lock, read it again and merge.
        const hot::FileLock lock(args.slots);
        std::string have;
        read_file(args.slots, have);
        if (!write_file(args.slots, hot::slots_merge(have, opt.slots_in, r.slots_out + r.sigs_out)))
            return 1;
    }
    const std::vector<DepRule> dep_rules{{args.output, r.dependencies}};
    if (!args.depfile.empty() && !write_depfile(args.depfile, dep_rules))
        return 1;
    return 0;
}

// Runs the migration rules on each script. Gives 1 when a script has a finding (with --check, also
// when a rule would change the text), or when a script has an error.
int run_migrate(const Args& args)
{
    if (args.inputs.empty() || args.aot || args.emit_cpp)
        usage();
    int status = 0;
    for (const std::string& input : args.inputs)
    {
        hotc::TranslateOptions opt;
        if (!set_translate_options(args, opt))
            return 1;
        opt.script_name = input;
        if (!read_file(input, opt.script_text, true))
        {
            std::fprintf(stderr, "hotc: error: cannot read %s\n", input.c_str());
            return 1;
        }
        const std::string before = opt.script_text;
        const hotc::MigrateResult m = hotc::migrate(std::move(opt));
        if (!m.ok)
        {
            std::fprintf(stderr, "%s: %s\n", input.c_str(), m.diagnostics.c_str());
            status = 1;
            continue;
        }
        for (const hotc::MigrateFinding& f : m.findings)
            std::printf("%s:%d:%d: migrate: %s\n", input.c_str(), f.pos.line, f.pos.col, f.message.c_str());
        if (!m.findings.empty())
            status = 1;
        if (m.text != before)
        {
            if (args.check)
            {
                std::printf("%s: migrate: the script needs edits\n", input.c_str());
                status = 1;
            }
            else if (!write_file(input, m.text))
                return 1;
        }
    }
    return status;
}

int run_build(const Args& args)
{
    const bool single_so = !args.output.empty();
    if (args.has_emit_only || args.has_aot_only || args.inputs.empty() || args.gen < 1)
        usage();
    if (single_so == !args.out_dir.empty())
        usage(); // exactly one of -o and --out-dir
    if (single_so && args.inputs.size() != 1)
        usage();

    // Build mode uses the view type of "T[]" that the build of hotc selected (--view=hot|std). The
    // flag --view must agree with it. This catches a build system that mixes two choices.
    if (args.view_given && args.view_type != hot::view_type_name())
    {
        std::fprintf(stderr, "hotc: error: this hotc is built for --view=%s, not --view=%s\n", hot::view_type_name(),
            args.view_type.c_str());
        return 2;
    }

    hot::ClangFilesOptions opt;
    opt.slots_file = args.slots;
    opt.resource_dir = args.resource_dir;
    opt.target_triple = args.target;
    opt.sysroot = args.sysroot;
    opt.host_import_library = args.host_implib;
    opt.std_version = args.std_version;
    if (!args.cxx.empty())
        opt.compiler = args.cxx;
    opt.extra_flags = args.cxxflags;
    opt.include_dirs = args.include_dirs;
    opt.strict_borrowed = args.strict_borrowed;
    opt.raw_diagnostics = args.raw_diagnostics;
    std::string out_dir = args.out_dir;
    if (single_so)
    {
        // Absolute: the object cache does not know its own generated file below ".".
        out_dir = fs::absolute(args.output).parent_path().string();
    }
    opt.work_dir = out_dir;
    opt.cache_dir = args.cache_dir;

    if (!args.unit_names.empty() && args.unit_names.size() != args.inputs.size())
    {
        std::fprintf(stderr, "hotc: error: give one --unit-name for each script or none\n");
        return 1;
    }
    // The name of the output files: the unit name, else the stem of the script.
    auto name_of = [&](size_t i)
    { return args.unit_names.empty() ? fs::path(args.inputs[i]).stem().string() : args.unit_names[i]; };
    std::set<std::string> seen;
    for (size_t i = 0; i < args.inputs.size(); ++i)
    {
        if (!seen.insert(name_of(i)).second)
        {
            std::fprintf(stderr, "hotc: error: two scripts have the name %s\n", name_of(i).c_str());
            return 1;
        }
    }
    // One mod library needs the identity of the game and the object of each unit (no cache).
    if (!args.mod_library.empty() && (single_so || args.sdk_identity.empty() || !args.cache_dir.empty()))
    {
        std::fprintf(stderr, "hotc: error: --mod-library needs --out-dir and --sdk-identity, and not --cache-dir\n");
        return 1;
    }
    opt.mod_member = !args.mod_library.empty();
    if (opt.mod_member)
    {
        std::set<std::string> symbols;
        for (size_t i = 0; i < args.inputs.size(); ++i)
            if (!symbols.insert(hot::mod_register_symbol(name_of(i))).second)
            {
                std::fprintf(stderr, "hotc: error: two scripts have the C++ name %s\n", hot::mod_register_symbol(name_of(i)).c_str());
                return 1;
            }
    }
    // A mod library names the build identity of the game (the line "build_id <hex>").
    if (!args.sdk_identity.empty())
    {
        std::ifstream in(args.sdk_identity);
        for (std::string key; in >> key;)
            if (key == "build_id")
                in >> opt.build_id;
            else
                in.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
        if (opt.build_id.empty())
        {
            std::fprintf(stderr, "hotc: error: %s names no build_id\n", args.sdk_identity.c_str());
            return 1;
        }
    }

    // The tool writes the .so and the .cpp, .o and .d next to it. None may be an input file.
    for (size_t i = 0; i < args.inputs.size(); ++i)
    {
        const std::string so = single_so
            ? args.output
            : out_dir + "/" + name_of(i) + ".g" + std::to_string(args.gen) + hot::module_suffix();
        for (const char* ext : {"", ".cpp", ".o", ".d"})
            if (!check_not_input(args, *ext ? fs::path(so).replace_extension(ext).string() : so))
                return 1;
        // The cache compiles a private copy "<out_dir>/<unit>.cpp".
        if (!args.cache_dir.empty() && !check_not_input(args, out_dir + "/" + name_of(i) + ".cpp"))
            return 1;
    }

    hot::ClangFilesBackend backend(opt);
    // The preludes of the game (a mod library, hot_add_mod).
    if (!args.preludes.empty())
    {
        hotc::TranslateOptions with_preludes;
        if (!set_translate_options(args, with_preludes))
            return 1;
        backend.set_preludes(std::move(with_preludes.preludes));
    }
    std::vector<hot::CompileCommandEntry> db;
    std::vector<DepRule> dep_rules;
    bool failed = false;
    for (size_t i = 0; i < args.inputs.size(); ++i)
    {
        const std::string& path = args.inputs[i];
        std::string text;
        if (!read_file(path, text))
        {
            std::fprintf(stderr, "hotc: error: cannot read %s\n", path.c_str());
            failed = true;
            continue;
        }
        const std::string so =
            single_so ? args.output : out_dir + "/" + name_of(i) + ".g" + std::to_string(args.gen) + hot::module_suffix();
        std::string error;
        std::vector<std::string> deps;
        const std::string unit = args.unit_names.empty() ? std::string() : args.unit_names[i];
        const bool built = backend.build({path, text, {}, unit}, static_cast<uint32_t>(args.gen), so, error, &deps);
        if (!built)
        {
            std::fputs(error.c_str(), stderr);
            failed = true;
        }
        else
            dep_rules.push_back({so, std::move(deps)});
        // The .cpp exists after a failed compile too. A translation error leaves no .cpp.
        const fs::path cpp = fs::path(so).replace_extension(".cpp");
        if (!args.compile_commands.empty() && fs::exists(cpp))
        {
            const std::string abs_cpp = fs::absolute(cpp).string();
            const std::string abs_obj = fs::absolute(fs::path(so).replace_extension(".o")).string();
            const std::string abs_dep = fs::absolute(fs::path(so).replace_extension(".d")).string();
            db.push_back({fs::current_path().string(), abs_cpp,
                hot::compile_object_command(opt, abs_cpp, abs_obj, abs_dep), abs_obj});
        }
    }
    if (!args.compile_commands.empty())
    {
        std::error_code ec;
        fs::create_directories(args.compile_commands, ec);
        if (!write_file(args.compile_commands + "/compile_commands.json", hot::compile_commands_json(db)))
            failed = true;
    }
    if (!failed && !args.depfile.empty() && !write_depfile(args.depfile, dep_rules))
        failed = true;
    if (!failed && opt.mod_member)
    {
        // The table of the units, the build identity and the ABI version in one more object.
        std::string table = "// Generated by hotc --mod-library. Do not edit.\n#include \"hot/aot.h\"\n#include \"hot/runtime/export.h\"\n\n";
        std::string rows;
        std::vector<std::string> objects;
        for (size_t i = 0; i < args.inputs.size(); ++i)
        {
            const std::string symbol = hot::mod_register_symbol(name_of(i));
            table += "extern \"C\" void " + symbol + "(hot::Registry&);\n";
            std::string unit;
            for (char c : name_of(i))
                unit += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
            rows += "    {\"" + unit + "\", &" + symbol + "},\n";
            objects.push_back(out_dir + "/" + name_of(i) + ".g" + std::to_string(args.gen) + ".o");
        }
        table += "\nstatic const hot::AotScript hot_mod_scripts[] = {\n" + rows + "};\n"
            "extern \"C\" HOT_MODULE_EXPORT const char hot_build_id[] = \"" + opt.build_id + "\";\n"
            "extern \"C\" HOT_MODULE_EXPORT const unsigned hot_mod_abi = " + std::to_string(hot::kModAbiVersion) + ";\n"
            "extern \"C\" HOT_MODULE_EXPORT const hot::AotTable hot_mod_table = {hot_mod_scripts, "
            + std::to_string(args.inputs.size()) + "};\n";
        const std::string table_cpp = out_dir + "/hot_mod_table.cpp";
        const std::string table_obj = out_dir + "/hot_mod_table.o";
        std::string output;
        if (!write_file(table_cpp, table)
            || hot::run_command(hot::compile_object_command(opt, table_cpp, table_obj, out_dir + "/hot_mod_table.d"), output) != 0)
        {
            std::fprintf(stderr, "%shotc: error: the compile of %s failed\n", output.c_str(), table_cpp.c_str());
            return 1;
        }
        std::vector<std::string> link = hot::link_module_command(opt, table_obj, args.mod_library, std::string());
        link.insert(std::find(link.begin(), link.end(), table_obj) + 1, objects.begin(), objects.end());
        if (hot::run_command(link, output) != 0)
        {
            std::fprintf(stderr, "%shotc: error: the link of %s failed\n", output.c_str(), args.mod_library.c_str());
            return 1;
        }
    }
    return failed ? 1 : 0;
}

// The mode --mask-embedded. The arguments after the flag are: <in> <prefix-file> -o <out> [--tag T].
int run_mask(int argc, char** argv)
{
    std::vector<std::string> positional;
    std::string out, tag = "script", handlers;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--mask-embedded")
            continue;
        if (a == "-o" || a == "--tag" || a == "--handlers")
        {
            if (i + 1 >= argc)
                usage();
            (a == "-o" ? out : a == "--tag" ? tag : handlers) = argv[++i];
        }
        else if (a == "--target" || a == "--sysroot" || a == "--host-implib")
        {
            // The build passes these to every mode. The mask mode ignores them.
            if (++i >= argc)
                usage();
        }
        else if (!a.empty() && a[0] == '-')
            usage();
        else
            positional.push_back(a);
    }
    if (positional.size() != 2 || out.empty() || tag.empty())
        usage();
    std::error_code same_ec;
    for (const std::string& in : positional)
    {
        // A missing output file gives an error code: it is not the same file.
        if (fs::equivalent(fs::path(out), fs::path(in), same_ec) && !same_ec)
        {
            std::fprintf(stderr, "hotc: error: output path is the same as an input file\n");
            return 2;
        }
    }
    std::string text, prefix;
    if (!read_file(positional[0], text, true))
    {
        std::fprintf(stderr, "hotc: error: cannot read %s\n", positional[0].c_str());
        return 1;
    }
    if (!read_file(positional[1], prefix, true))
    {
        std::fprintf(stderr, "hotc: error: cannot read %s\n", positional[1].c_str());
        return 1;
    }
    std::string tpl;
    if (!handlers.empty() && !read_file(handlers, tpl, true))
    {
        std::fprintf(stderr, "hotc: error: cannot read %s\n", handlers.c_str());
        return 1;
    }
    bool found = false;
    const std::string masked = mask_document(text, tag, std::move(prefix), handlers.empty() ? nullptr : &tpl, found);
    std::error_code ec;
    if (!found)
    {
        fs::remove(fs::path(out), ec); // a stale output must not stay
        if (ec)
        {
            std::fprintf(stderr, "hotc: error: cannot remove %s: %s\n", out.c_str(), ec.message().c_str());
            return 1;
        }
        std::printf("hotc: no script block in %s\n", positional[0].c_str());
        return 0;
    }
    return write_file(out, masked) ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--print-abi")
        {
            std::printf("%u\n", hot::kModAbiVersion);
            return 0;
        }
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--mask-embedded")
            return run_mask(argc, argv);
    const Args args = parse_args(argc, argv);
    if (args.migrate)
        return run_migrate(args);
    if (args.check)
        usage();
    if (int(args.aot) + int(args.aot_unit) + int(args.aot_registry) + int(args.emit_cpp) + int(args.make_pch) > 1)
        usage();
    if (args.make_pch)
        return run_make_pch(args);
    if (args.aot_optimized && !args.aot && !args.aot_unit && !args.aot_registry)
    {
        std::fprintf(stderr, "hotc: --aot-optimized needs --aot\n");
        usage();
    }
    if (args.aot || args.aot_unit)
        return run_aot(args);
    if (args.aot_registry)
        return run_registry(args);
    return args.emit_cpp ? run_emit(args) : run_build(args);
}
