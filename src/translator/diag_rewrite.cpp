// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The diagnostic rewriter (design 4.2, experiment F2). See rewrite_diagnostic in hotc_lib.h.
//
// The input is the text that Clang prints for the generated C++. The rewriter works on lines.
// A header line has the form "file:line:col: level: message". Clang writes the lines of the
// source snippet after it. This file does these steps:
//   1. Find the header lines and group each error with its notes.
//   2. Rewrite the message: a plain text rule first, then the generated names.
//   3. Replace or drop the snippet lines that show generated code.
// The table of the common mistakes is kMistakes. Each row has a test in
// tests/golden/diagnostics (one script and one expected text).
#include "hot/hotc_lib.h"
#include "operator_names.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace hotc
{

namespace
{

// A message longer than this gets the plain-text steps only. A regex on a very long line
// can use too much stack, and a message of that size is a template dump.
constexpr size_t kMaxRegexMessage = 3000;

bool ends_with(const std::string& s, const char* suffix)
{
    const std::string x(suffix);
    return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0;
}

void replace_all(std::string& s, const std::string& from, const std::string& to)
{
    if (from.empty())
        return;
    for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size()))
        s.replace(p, from.size(), to);
}

// ------------------------------------------------------------------ header lines

struct Header
{
    std::string file;
    int line = 0;
    int col = 0;
    std::string level; // "error", "fatal error", "warning", "note" or "remark"
    std::string message;
};

// Reads "file:line:col" that ends at "end" (the position of ": level: ").
bool split_location(const std::string& l, size_t end, Header& h)
{
    auto digits_back = [&](size_t e, size_t& begin)
    {
        begin = e;
        while (begin > 0 && std::isdigit(static_cast<unsigned char>(l[begin - 1])))
            --begin;
        return begin < e && e - begin <= 9;
    };
    size_t col_begin = 0;
    if (!digits_back(end, col_begin) || col_begin < 2 || l[col_begin - 1] != ':')
        return false;
    const size_t line_end = col_begin - 1;
    size_t line_begin = 0;
    if (!digits_back(line_end, line_begin) || line_begin < 2 || l[line_begin - 1] != ':')
        return false;
    h.file = l.substr(0, line_begin - 1);
    h.line = std::atoi(l.substr(line_begin, line_end - line_begin).c_str());
    h.col = std::atoi(l.substr(col_begin, end - col_begin).c_str());
    return true;
}

bool parse_header(const std::string& l, Header& h)
{
    static const char* const kLevels[] = {"fatal error", "error", "warning", "note", "remark"};
    size_t best = std::string::npos;
    const char* best_level = nullptr;
    for (const char* level : kLevels)
    {
        const std::string tag = std::string(": ") + level + ": ";
        for (size_t p = l.find(tag); p != std::string::npos && p < best; p = l.find(tag, p + 1))
        {
            Header probe;
            if (!split_location(l, p, probe))
                continue;
            best = p;
            best_level = level;
            break;
        }
    }
    if (!best_level)
        return false;
    split_location(l, best, h);
    h.level = best_level;
    h.message = l.substr(best + 4 + h.level.size());
    return true;
}

// A source line of a snippet starts with "  12 |". The caret line starts with "     |".
bool parse_gutter(const std::string& l, int& number, size_t& text_begin)
{
    size_t i = 0;
    while (i < l.size() && l[i] == ' ')
        ++i;
    size_t d = i;
    while (d < l.size() && std::isdigit(static_cast<unsigned char>(l[d])))
        ++d;
    const int n = d > i && d - i <= 9 ? std::atoi(l.substr(i, d - i).c_str()) : 0;
    size_t b = d;
    while (b < l.size() && l[b] == ' ')
        ++b;
    if (b >= l.size() || l[b] != '|')
        return false;
    number = n;
    text_begin = b + 1 < l.size() && l[b + 1] == ' ' ? b + 2 : b + 1;
    return true;
}

enum class Place
{
    Script,
    Generated,
    System,
    Other
};

Place classify(const std::string& file, const std::map<std::string, std::vector<std::string>>& scripts)
{
    if (scripts.count(file) || ends_with(file, ".hot"))
        return Place::Script;
    // A Windows path can have "\\". The markers use "/". "/include/fmt/" is the format library
    // when it is not in a system path (a CPM cache or a build directory). The last two markers are
    // the MSVC STL and the Windows SDK (the UCRT headers).
    std::string path = file;
    std::replace(path.begin(), path.end(), '\\', '/');
    static const char* const kSystem[] = {"/include/c++/", "/lib/gcc/", "/lib64/gcc/", "/usr/include/",
        "/lib/clang/", "/lib64/clang/", "/lib/llvm", "/include/fmt/", "/VC/Tools/MSVC/", "/Windows Kits/"};
    for (const char* m : kSystem)
        if (path.find(m) != std::string::npos)
            return Place::System;
    if (ends_with(file, ".cpp"))
        return Place::Generated;
    return Place::Other;
}

// ------------------------------------------------------------------ names

const char* script_type_name(const std::string& t)
{
    static const std::map<std::string, const char*> kTypes = {
        {"int8_t", "sbyte"},
        {"uint8_t", "byte"},
        {"int16_t", "short"},
        {"uint16_t", "ushort"},
        {"int32_t", "int"},
        {"uint32_t", "uint"},
        {"int64_t", "long"},
        {"uint64_t", "ulong"},
        {"intptr_t", "nint"},
        {"uintptr_t", "nuint"},
        {"char16_t", "wchar"},
        {"nullptr_t", "null"},
    };
    auto it = kTypes.find(t);
    return it == kTypes.end() ? nullptr : it->second;
}

// "Player_Shell" -> "Player". "hot_state_Player" (the state struct) -> "Player". "PlayerState_g3"
// (a hand-written module) -> "Player". Gives false for any other name.
bool class_of_generated(const std::string& t, std::string& cls)
{
    if (t.size() > 10 && t.compare(0, 10, "hot_state_") == 0)
    {
        cls = t.substr(10);
        return true;
    }
    if (t.size() > 6 && ends_with(t, "_Shell"))
    {
        cls = t.substr(0, t.size() - 6);
        return true;
    }
    const size_t st = t.rfind("State_g");
    if (st != std::string::npos && st > 0 && st + 7 < t.size()
        && std::all_of(t.begin() + static_cast<long>(st) + 7, t.end(),
            [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
    {
        cls = t.substr(0, st);
        return true;
    }
    return false;
}

// "Player_Shell" -> "Player". "hot_state_Player" -> "Player". "Player__heal" -> "Player.heal".
std::string script_name(const std::string& t)
{
    if (const char* s = script_type_name(t))
        return s;
    if (t.empty() || !std::isalpha(static_cast<unsigned char>(t[0])))
        return t;
    std::string cls;
    if (class_of_generated(t, cls))
        return cls;
    // A free function: "hot_fn_F" -> "F". An overload key: "F__ov_int32_Ut" -> "F" (gap G17).
    if (t.rfind("hot_fn_", 0) == 0 && t.size() > 7)
    {
        const std::string f = t.substr(7);
        return f.substr(0, f.find("__ov_"));
    }
    const size_t us = t.find("__");
    if (us != std::string::npos && us > 0 && us + 2 < t.size())
    {
        std::string member = t.substr(us + 2);
        if (member.size() > 5 && ends_with(member, "_virt"))
            member.resize(member.size() - 5);
        // The overload key, the "base." forwarder of an overload group and the prefix of a static
        // method (gap G17): "C__s_F__ov_int32_Ut" and "C__F__ovbase" give "C.F".
        if (ends_with(member, "__ovbase"))
            member.resize(member.size() - 8);
        if (const size_t ov = member.find("__ov_"); ov != std::string::npos && ov > 0)
            member.resize(ov);
        if (member.size() > 2 && member.rfind("s_", 0) == 0)
            member.erase(0, 2);
        if (const std::string sym = hotc::cpp_op_symbol(member); !sym.empty())
            member = "operator" + sym;
        return t.substr(0, us) + "." + member;
    }
    return t;
}

// Removes " (aka 'type')". The script has no alias for a type.
void drop_aka(std::string& s)
{
    for (size_t p = s.find(" (aka '"); p != std::string::npos; p = s.find(" (aka '", p))
    {
        const size_t e = s.find("')", p);
        if (e == std::string::npos)
            break;
        s.erase(p, e + 2 - p);
    }
}

// "const char[5]" -> "string".
void rename_char_arrays(std::string& s)
{
    for (size_t p = s.find("const char["); p != std::string::npos; p = s.find("const char[", p + 1))
    {
        size_t e = p + 11;
        while (e < s.size() && std::isdigit(static_cast<unsigned char>(s[e])))
            ++e;
        if (e == p + 11 || e >= s.size() || s[e] != ']')
            continue;
        s.replace(p, e + 1 - p, "string");
    }
}

// "hot::In<T>" -> "T". A plain parameter has this type in the generated code. The script writes "T".
// The argument can have angle brackets of its own: the matching bracket ends it.
void drop_in(std::string& s)
{
    const std::string head = "hot::In<";
    for (size_t p = s.find(head); p != std::string::npos; p = s.find(head, p))
    {
        size_t depth = 1, e = p + head.size();
        for (; e < s.size() && depth > 0; ++e)
            depth += s[e] == '<' ? 1 : s[e] == '>' ? -1 : 0;
        if (depth > 0)
            break; // an incomplete name: keep the rest
        s.replace(p, e - p, s.substr(p + head.size(), e - p - head.size() - 1));
    }
}

// The names of the classes that the scripts declare ("class X" or "struct X"). A generated
// name is a script name only when its class is in this set. A name of the user is then safe.
std::set<std::string> declared_classes(const std::map<std::string, std::vector<std::string>>& script_lines)
{
    std::set<std::string> classes;
    auto is_word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (const auto& script : script_lines)
    {
        for (const std::string& line : script.second)
            for (const char* keyword : {"class", "struct"})
            {
                const size_t n = std::char_traits<char>::length(keyword);
                for (size_t p = line.find(keyword); p != std::string::npos; p = line.find(keyword, p + n))
                {
                    const bool word_start = p == 0 || !is_word(line[p - 1]);
                    const bool blank_after = p + n < line.size() && (line[p + n] == ' ' || line[p + n] == '\t');
                    if (!word_start || !blank_after)
                        continue;
                    size_t b = line.find_first_not_of(" \t", p + n);
                    size_t e = b;
                    while (e != std::string::npos && e < line.size() && is_word(line[e]))
                        ++e;
                    if (b != std::string::npos && e > b && !std::isdigit(static_cast<unsigned char>(line[b])))
                        classes.insert(line.substr(b, e - b));
                }
            }
    }
    return classes;
}

// A generated name to the name in a C++ script: "Player_Shell" -> "Player", "Player__heal" ->
// "Player::heal", "Player__ctor" -> "Player::Player", "__self" -> "this". A type keeps its spelling.
// "classes" are the classes of the scripts. A name with another class stays: it is a name of the user.
std::string cpp_script_name(const std::string& t, const std::set<std::string>& classes)
{
    if (t == "__self" || t == "__st")
        return "this";
    if (t.empty() || !std::isalpha(static_cast<unsigned char>(t[0])))
        return t;
    std::string cls;
    if (class_of_generated(t, cls))
        return classes.count(cls) ? cls : t;
    const size_t us = t.find("__");
    if (us == std::string::npos || us == 0 || us + 2 >= t.size())
        return t;
    cls = t.substr(0, us);
    if (!classes.count(cls))
        return t;
    std::string member = t.substr(us + 2);
    if (member.size() > 5 && ends_with(member, "_virt"))
        member.resize(member.size() - 5);
    if (const std::string sym = hotc::cpp_op_symbol(member); !sym.empty())
        member = "operator" + sym;
    if (member == "ctor")
        return cls + "::" + cls;
    if (member == "dtor")
        return cls + "::~" + cls;
    return cls + "::" + member;
}

// Generated names to script names, in any text of a message. "cpp": the script is a .cpp file.
// The message then keeps the spelling of C++.
std::string rename_generated(std::string s, bool cpp, const std::set<std::string>& classes)
{
    if (cpp)
    {
        replace_all(s, "state_of(__self)->", "this->");
        replace_all(s, "state_of(this)->", "this->");
    }
    else
    {
        drop_aka(s);
        drop_in(s);
        replace_all(s, "std::__cxx11::basic_string<char>", "std::string");
        replace_all(s, "std::basic_string<char>", "std::string");
        replace_all(s, "std::nullptr_t", "nullptr_t");
        rename_char_arrays(s);
    }
    std::string out;
    size_t i = 0;
    while (i < s.size())
    {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (!std::isalnum(c) && c != '_')
        {
            out += s[i++];
            continue;
        }
        size_t e = i;
        while (e < s.size() && (std::isalnum(static_cast<unsigned char>(s[e])) || s[e] == '_'))
            ++e;
        const std::string token = s.substr(i, e - i);
        if (std::isdigit(c)) // a number or "1st" stays
            out += token;
        else
            out += cpp ? cpp_script_name(token, classes) : script_name(token);
        i = e;
    }
    if (!cpp)
        replace_all(out, "::", ".");
    return out;
}

std::string rename_generated(std::string s)
{
    return rename_generated(std::move(s), false, {});
}

// ------------------------------------------------------------------ messages

std::string ordinal(int n)
{
    const int t = n % 100;
    const char* suffix = (t >= 11 && t <= 13) ? "th"
        : n % 10 == 1                         ? "st"
        : n % 10 == 2                         ? "nd"
        : n % 10 == 3                         ? "rd"
                                              : "th";
    return std::to_string(n) + suffix;
}

// Calls "fn" on each match of "re" in "s". The result of "fn" replaces the match.
std::string replace_matches(
    const std::string& s, const std::regex& re, const std::function<std::string(const std::smatch&)>& fn)
{
    std::string out;
    auto last = s.cbegin();
    for (std::sregex_iterator it(s.begin(), s.end(), re), end; it != end; ++it)
    {
        out.append(last, (*it)[0].first);
        out += fn(*it);
        last = (*it)[0].second;
    }
    out.append(last, s.cend());
    return out;
}

// The number words of a call. A script function has a hidden first argument "self" (the object).
// The script does not write this argument, so the function removes it from the counts and the positions.
std::string fix_counts(const std::string& msg, bool script_function)
{
    static const std::regex expected(R"(expected (\d+), have (\d+))");
    static const std::regex requires_(
        R"(requires (at least |at most )?(\d+) arguments?, but (\d+) (?:was|were) provided)");
    static const std::regex position(R"(for (\d+)(?:st|nd|rd|th) argument)");
    auto minus = [&](const std::string& n) { return std::max(std::atoi(n.c_str()) - (script_function ? 1 : 0), 0); };
    std::string out = replace_matches(msg, requires_, [&](const std::smatch& m)
    {
        const int n = minus(m[2]);
        const int given = minus(m[3]);
        return "takes " + m[1].str() + std::to_string(n) + (n == 1 ? " argument" : " arguments") + ", but "
            + std::to_string(given) + (given == 1 ? " was" : " were") + " given";
    });
    if (script_function)
    {
        out = replace_matches(out, expected, [&](const std::smatch& m)
        { return "expected " + std::to_string(minus(m[1])) + ", have " + std::to_string(minus(m[2])); });
        out = replace_matches(out, position, [&](const std::smatch& m)
        {
            const int k = std::atoi(m[1].str().c_str()) - 1;
            return k < 1 ? std::string("for the object") : "for " + ordinal(k) + " argument";
        });
    }
    return out;
}

struct Rule
{
    std::regex re;
    const char* replacement;
};

// The table of the common mistakes. The match is at the start of the message. Names in the
// replacement are renamed afterwards, so 'Player__heal' shows as 'Player.heal'.
// Order matters: a specific row comes before a general row.
const std::vector<Rule>& mistakes()
{
    static const std::vector<Rule> kMistakes = {
        // 0. "T a;" of a native class that has no constructor without arguments.
        {std::regex(R"(^static assertion failed due to requirement 'std::is_default_constructible_v<([^<>']+)>.*hot: no default constructor)"),
            "class '$1' has no constructor without arguments; write $1 a = new $1(args)"},
        // 0a. A std::shared_ptr member: "std.shared_ptr<C>" of a script class C is the type "C" (design 01).
        {std::regex(R"(^no member named '(use_count|reset|get|unique)' in '(\w+?)(?:_Shell|State_g\d+)')"),
            "script class '$2' has no member '$1'. 'std.shared_ptr<$2>' is the type '$2', "
            "which has no std::shared_ptr members"},
        // 1. A typo in a member name of a script class (field, property or method).
        {std::regex(R"(^no member named '([^']+)' in '(\w+?)(?:_Shell|State_g\d+)')"),
            "script class '$2' has no member '$1'"},
        // 2. A typo in a member name, or a native method that does not exist.
        {std::regex(R"(^no member named '([^']+)' in '([^']+)')"), "'$2' has no member '$1'"},
        // 3. A call of a script method that does not exist.
        {std::regex(R"(^use of undeclared identifier '([A-Za-z]\w*?)__(\w+)')"),
            "script class '$1' has no method '$2'"},
        // 4. A name that is not declared.
        {std::regex(R"(^use of undeclared identifier '([^']+)')"),
            "unknown name '$1': it is not a local, a parameter, a field or a type"},
        // 5. A type that is not known.
        {std::regex(R"(^unknown type name '([^']+)')"), "unknown type '$1': add a 'using' line or a native stub"},
        // 6. Too few arguments.
        {std::regex(R"(^too few arguments to function call, single argument '([^']+)' was not specified)"),
            "missing argument '$1'"},
        {std::regex(R"(^too few arguments to function call, expected (\d+), have (\d+))"),
            "too few arguments: expected $1, got $2"},
        // 7. Too many arguments.
        {std::regex(R"(^too many arguments to function call, expected (\d+), have (\d+))"),
            "too many arguments: expected $1, got $2"},
        // 8. No overload fits the call.
        {std::regex(R"(^no matching (?:member )?function for call to '([^']+)')"),
            "no method or function '$1' fits these arguments"},
        // 8a. More than one overload fits the call (gap G17).
        {std::regex(R"(^call to (?:member function )?'([^']+)' is ambiguous)"),
            "the call of '$1' fits more than one overload. Convert the argument to the parameter type of one overload"},
        {std::regex(R"(^no matching constructor for initialization of '([^']+)')"),
            "no constructor of '$1' fits these arguments"},
        {std::regex(R"(^candidate does not fit: no known conversion from '([^']+)' to '([^']+)' for (.+?) argument)"),
            "candidate does not fit: the $3 argument needs '$2', but it has type '$1'"},
        // 9. A value of the wrong type.
        {std::regex(R"(^assigning to '([^']+)' from incompatible type '([^']+)')"),
            "cannot assign a value of type '$2' to '$1'"},
        {std::regex(R"(^cannot initialize a variable of type '[^']+' with an? [lr]value of type 'void')"),
            "the method returns void: its result is not a value"},
        {std::regex(R"(^cannot initialize a variable of type '([^']+)' with an? [lr]value of type '([^']+)')"),
            "cannot initialize a variable of type '$1' with a value of type '$2'"},
        {std::regex(R"(^cannot initialize return object of type '([^']+)' with an? [lr]value of type '([^']+)')"),
            "wrong return type: the method returns '$1', but the value has type '$2'"},
        {std::regex(R"(^cannot initialize a parameter of type '([^']+)' with an? [lr]value of type '([^']+)')"),
            "wrong argument type: the parameter has type '$1', but the value has type '$2'"},
        {std::regex(R"(^no viable conversion from '([^']+)' to '([^']+)')"), "cannot convert '$1' to '$2'"},
        {std::regex(R"(^no viable overloaded '=')"), "cannot assign: no assignment fits these types"},
        {std::regex(R"(^invalid operands to binary expression \((.*)\))"),
            "the operator does not fit these operand types ($1)"},
        // 9b. A temporary value where the code needs a variable.
        {std::regex(R"(^cannot take the address of an rvalue of type '([^']+)')"),
            "cannot take the address of a temporary value of type '$1'. Store the value in a local first, "
            "then use '&' on the local"},
        {std::regex(R"(^non-const lvalue reference to type '([^']+)' cannot bind to a temporary of type '([^']+)')"),
            "a 'T&' needs a variable, but this is a temporary value (type '$2'). Store the value in a local first, "
            "or use 'const $1&'"},
        {std::regex(
             R"(^non-const lvalue reference to type '([^']+)' cannot bind to a value of unrelated type '([^']+)')"),
            "a 'T&' needs a variable of the type '$1', but the value has type '$2'. Use a variable of the type '$1', "
            "or use 'const $1&'"},
        {std::regex(R"(^candidate does not fit: expects an lvalue for (.+?) argument)"),
            "candidate does not fit: the $1 argument is a 'T&' parameter and needs a variable. Store the value in "
            "a local first"},
        // 10. A method that does not return a value on each path.
        {std::regex(R"(^non-void function does not return a value( in all control paths)?)"),
            "the method does not return a value on every path"},
        // 11. A const value that the code changes.
        {std::regex(R"(^cannot assign to variable '([^']+)' with const-qualified type '([^']+)')"),
            "cannot assign to '$1': it is const (type '$2')"},
        {std::regex(R"(^variable '([^']+)' declared const here)"), "'$1' is declared const here"},
        {std::regex(
             R"(^'this' argument to member function '([^']+)' has type '([^']+)', but function is not marked const)"),
            "'$1' changes the object, but the object is const (type '$2')"},
        // 12. A name that is declared two times.
        {std::regex(R"(^redefinition of '([^']+)')"), "'$1' is already declared in this scope"},
        {std::regex(R"(^previous definition is here)"), "the first declaration is here"},
    };
    return kMistakes;
}

// "T a;" of a class with no constructor without arguments gives the hint of rule 0 and then the
// compiler error of the call itself at the same place. The second error says the same: drop it.
void drop_constructor_follow_up(std::vector<std::string>& out)
{
    static const std::regex header(R"(^(\S+:\d+:\d+): (error|note|warning): (.*)$)");
    static const std::regex total(R"(^(\d+) errors? generated\.$)");
    std::vector<std::string> kept;
    std::string hint_at;
    size_t dropped = 0;
    bool skipping = false;
    for (const std::string& l : out)
    {
        std::smatch m;
        if (std::regex_match(l, m, header))
        {
            const std::string where = m[1], level = m[2], msg = m[3];
            if (level == "error")
            {
                skipping = !hint_at.empty() && where == hint_at
                    && (msg.rfind("no constructor of '", 0) == 0 || msg.rfind("no matching constructor", 0) == 0);
                if (skipping)
                {
                    ++dropped;
                    continue;
                }
                if (msg.rfind("class '", 0) == 0 && msg.find("has no constructor without arguments") != std::string::npos)
                    hint_at = where;
            }
            else if (skipping)
                continue;
        }
        else if (skipping && !std::regex_match(l, total))
            continue;
        else if (std::regex_match(l, m, total) && dropped)
        {
            skipping = false;
            const size_t n = std::stoul(m[1]) - dropped;
            kept.push_back(std::to_string(n) + (n == 1 ? " error generated." : " errors generated."));
            continue;
        }
        kept.push_back(l);
    }
    out = std::move(kept);
}

// The first quoted name with "__" in it: a generated script function such as 'Player__heal'.
bool has_script_function(const std::string& msg)
{
    if (msg.size() > kMaxRegexMessage)
        return false;
    static const std::regex fn(R"('[A-Za-z]\w*?__\w+')");
    return std::regex_search(msg, fn);
}

std::string rewrite_message(
    std::string msg, bool script_function, bool cpp = false, const std::set<std::string>& classes = {},
    const IndirectNames* indirect = nullptr)
{
    if (cpp)
    {
        // A C++ script keeps the words of the compiler. Only the generated names and the counts
        // of the hidden argument "self" change.
        if (msg.size() <= kMaxRegexMessage)
            msg = fix_counts(msg, script_function);
        return rename_generated(msg, true, classes);
    }
    drop_aka(msg);
    drop_in(msg);
    // The warning flag, for example " [-Werror,-Wreturn-type]". A script has no such switch.
    if (!msg.empty() && msg.back() == ']')
    {
        const size_t flag = msg.rfind(" [-W");
        if (flag != std::string::npos && msg.find(' ', flag + 1) == std::string::npos)
            msg.erase(flag);
    }
    replace_all(msg, "candidate function not viable: ", "candidate does not fit: ");
    if (msg.size() <= kMaxRegexMessage)
    {
        msg = fix_counts(msg, script_function);
        // A typo in a member of the state struct of a script class.
        static const std::regex state_member(R"(^no member named '([^']+)' in 'hot_state_(\w+)')");
        std::smatch m;
        if (std::regex_search(msg, m, state_member))
            return rename_generated(m.prefix().str() + "script class '" + m[2].str() + "' has no member '"
                    + m[1].str() + "'" + m.suffix().str(),
                false, classes);
        // The hint of a name from an import of an import. It fires only on the "undeclared" message.
        std::string hint;
        if (indirect && !indirect->empty())
        {
            static const std::regex undeclared(R"(^use of undeclared identifier '([^']+)')");
            std::smatch um;
            if (std::regex_search(msg, um, undeclared))
            {
                const auto it = indirect->find(um[1].str());
                if (it != indirect->end())
                    hint = ". '" + it->first + "' is " + (it->second.is_var ? "a variable" : "a function") + " of '"
                        + it->second.unit + "'. The import is not transitive. Add 'using \"" + it->second.unit
                        + "\";'";
            }
        }
        for (const Rule& r : mistakes())
        {
            if (!std::regex_search(msg, r.re))
                continue;
            msg = std::regex_replace(msg, r.re, r.replacement, std::regex_constants::format_first_only);
            if (!hint.empty() && msg.rfind("unknown name '", 0) == 0)
                msg += hint;
            break;
        }
    }
    return rename_generated(msg, false, classes);
}

// ------------------------------------------------------------------ unformattable values

// The type in the error of a library header that says: this type has no formatter. A native
// "enum class" has none. The text of the error depends on the format library. Empty: another error.
std::string unformattable_type(const std::string& msg)
{
    if (msg.size() > kMaxRegexMessage)
        return {};
    static const std::regex fmt_lib(
        R"(^implicit instantiation of undefined template '[\w:]*type_is_unformattable_for<(.+), char>')");
    static const std::regex std_assert(
        R"(^static assertion failed due to requirement 'is_default_constructible_v<std::formatter<(.+), char>>')");
    static const std::regex std_deleted(
        R"(^call to (?:implicitly-)?deleted (?:default )?constructor of 'std::formatter<(.+?)(?:, char)?>')");
    std::smatch m;
    for (const std::regex* re : {&fmt_lib, &std_assert, &std_deleted})
        if (std::regex_search(msg, m, *re))
            return m[1].str();
    return {};
}

// The new message of an error in a library header that has a script note. Empty: keep the error.
std::string promoted_message(const std::string& message)
{
    // The assert text of a value builder (inline_value.h).
    const size_t p = message.find("hot: Value<T>: ");
    if (p != std::string::npos && message.rfind("static assertion", 0) == 0)
        return message.substr(p + 5);
    const std::string type = unformattable_type(message);
    if (type.empty())
        return {};
    return "'" + type
        + "' cannot be printed in a $-string: it has no formatter. For an enum class, cast the "
          "value to its integer type, for example '(int)value'";
}

// The format library reports a value without a formatter inside its own header, and a value builder
// asserts inside the runtime header. The error then
// has no script position, but a note "requested here" has one. This pass moves the error to the
// position of the first script note and gives it a message about the script text. It drops the
// notes in the library headers of this error. The same error at the same position shows once.
std::vector<std::string> promote_format_errors(
    const std::vector<std::string>& lines, const std::map<std::string, std::vector<std::string>>& scripts)
{
    std::vector<Header> headers(lines.size());
    std::vector<bool> is_header(lines.size(), false);
    for (size_t i = 0; i < lines.size(); ++i)
        is_header[i] = parse_header(lines[i], headers[i]);

    std::vector<std::string> out;
    std::vector<std::string> shown; // the promoted errors that are already in the output
    size_t i = 0;
    while (i < lines.size())
    {
        const std::string message = is_header[i] && headers[i].level != "note"
                && (classify(headers[i].file, scripts) == Place::System || ends_with(headers[i].file, "inline_value.h"))
            ? promoted_message(headers[i].message)
            : std::string();
        if (message.empty())
        {
            out.push_back(lines[i++]);
            continue;
        }
        // The group: this error and the notes after it.
        size_t end = i + 1;
        while (end < lines.size() && (!is_header[end] || headers[end].level == "note"))
            ++end;
        size_t script_note = end;
        for (size_t k = i + 1; k < end && script_note == end; ++k)
            if (is_header[k] && classify(headers[k].file, scripts) == Place::Script)
                script_note = k;
        if (script_note == end)
        {
            for (; i < end; ++i)
                out.push_back(lines[i]);
            continue;
        }
        // The lines "In file included from ..." before the error name the library header.
        while (!out.empty() && out.back().rfind("In file included from ", 0) == 0)
            out.pop_back();
        const Header& at = headers[script_note];
        const std::string head = at.file + ":" + std::to_string(at.line) + ":" + std::to_string(at.col) + ": error: ";
        const bool again = std::find(shown.begin(), shown.end(), head) != shown.end();
        shown.push_back(head);
        // Keep the script note and its snippet, and the notes that are not in a system header.
        // Lines before the script note and the system notes after it go away.
        bool keep = !again;
        for (size_t k = script_note; k < end; ++k)
        {
            if (is_header[k])
            {
                keep = !again && (k == script_note || classify(headers[k].file, scripts) != Place::System);
                if (keep)
                    out.push_back(k == script_note ? head + message : lines[k]);
            }
            else if (keep)
            {
                out.push_back(lines[k]);
            }
        }
        i = end;
    }
    return out;
}

// ------------------------------------------------------------------ the pass over the lines

std::vector<std::string> split_lines(const std::string& text, bool& final_newline)
{
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text)
    {
        if (c == '\n')
        {
            // A Windows line end (the compiler output on Windows, a script with CRLF) is "\r\n".
            if (!cur.empty() && cur.back() == '\r')
                cur.pop_back();
            lines.push_back(cur);
            cur.clear();
        }
        else
        {
            cur += c;
        }
    }
    final_newline = cur.empty();
    if (!cur.empty())
        lines.push_back(cur);
    return lines;
}

// The last "#line N "script"" before the line "before" (a 1-based line of the generated text).
// A directive that names the generated file itself (the reset) does not count.
// A directive with the name of a generated file does not count. A directive with a ".cpp" name
// counts only when the name is a script (a .cpp script).
bool last_script_line(const std::vector<std::string>& gen, size_t before,
    const std::map<std::string, std::vector<std::string>>& generated_lines,
    const std::map<std::string, std::vector<std::string>>& script_lines, std::string& file, int& line)
{
    for (size_t i = std::min(before, gen.size() + 1); i-- > 1;)
    {
        const std::string& l = gen[i - 1];
        if (l.rfind("#line ", 0) != 0)
            continue;
        const size_t q1 = l.find('"');
        const size_t q2 = l.rfind('"');
        if (q1 == std::string::npos || q2 <= q1)
            continue;
        const std::string name = l.substr(q1 + 1, q2 - q1 - 1);
        if (generated_lines.count(name) || (ends_with(name, ".cpp") && !script_lines.count(name)))
            continue;
        file = name;
        line = std::atoi(l.c_str() + 6);
        return line > 0;
    }
    return false;
}

enum class Snippet
{
    None,
    Keep,
    Replace,
    Drop
};

// The physical lines of a generated text, by the script location that "#line" gives them.
// The key is the name and the presumed line.
using LineIndex = std::map<std::pair<std::string, int>, std::vector<int>>;

LineIndex index_generated(const std::vector<std::string>& gen)
{
    LineIndex index;
    std::string name;
    int next = 0; // the presumed line of the next physical line; 0: no directive yet
    for (size_t i = 0; i < gen.size(); ++i)
    {
        const std::string& l = gen[i];
        if (l.rfind("#line ", 0) == 0)
        {
            const size_t q1 = l.find('"');
            const size_t q2 = l.rfind('"');
            if (q1 != std::string::npos && q2 > q1)
            {
                name = l.substr(q1 + 1, q2 - q1 - 1);
                next = std::atoi(l.c_str() + 6);
            }
            continue;
        }
        if (next > 0)
            index[{name, next}].push_back(static_cast<int>(i) + 1);
        if (next > 0)
            ++next;
    }
    return index;
}

std::string trimmed(const std::string& t)
{
    const size_t b = t.find_first_not_of(" \t");
    return b == std::string::npos ? std::string() : t.substr(b, t.find_last_not_of(" \t\r") - b + 1);
}

// The physical lines of one script line that the compiler can show as "snippet". When no line
// has the text of the snippet, all lines are candidates, and "exact" is false.
std::vector<int> candidate_lines(const std::vector<int>& physical_lines, const std::vector<std::string>& gen,
    const std::string& snippet, bool* exact = nullptr)
{
    std::vector<int> candidates;
    if (!trimmed(snippet).empty())
        for (int physical : physical_lines)
            if (trimmed(gen[static_cast<size_t>(physical) - 1]) == trimmed(snippet))
                candidates.push_back(physical);
    if (exact)
        *exact = !candidates.empty();
    return candidates.empty() ? physical_lines : candidates;
}

// The column of an error in a .cpp script. The translator copies a body as it is. The column of
// the compiler is right when the first "col - 1" characters of the generated line and of the
// script line are equal. The function then gives "col". Otherwise it gives zero (the column is
// not known). "equal" is true when the line that the compiler shows (the "snippet") is equal to
// the script line. The caret line and the fix-it lines are then right too.
int raw_column(const LineIndex& index, const std::vector<std::string>& gen, const std::vector<std::string>& script,
    const std::string& file, int line, int col, const std::string& snippet, bool& equal)
{
    equal = false;
    auto it = index.find({file, line});
    if (it == index.end() || col < 1 || line < 1 || static_cast<size_t>(line) > script.size())
        return 0;
    const std::string& want = script[static_cast<size_t>(line) - 1];
    bool prefix = false;
    bool exact = false;
    for (int physical : candidate_lines(it->second, gen, snippet, &exact))
    {
        const std::string& have = gen[static_cast<size_t>(physical) - 1];
        if (have == want)
        {
            equal = exact;
            return col;
        }
        const size_t n = static_cast<size_t>(col) - 1;
        if (n <= have.size() && n <= want.size() && have.compare(0, n, want, 0, n) == 0)
            prefix = true;
    }
    return prefix ? col : 0;
}

// The script column of a generated column on the script line "line". Zero: the column is not
// known. A text that the translator writes by itself (for example "hot::deref(") has no segment
// in the map. For such a column the function looks at the next columns of the same generated
// line. Several generated lines can have the same script line (a generation function, a member
// head, a body). "snippet" is the generated line that the compiler shows. It selects the right one.
int script_column(const SourceMap& map, const LineIndex& index, const std::vector<std::string>& gen,
    const std::string& file, int line, int col, const std::string& snippet)
{
    auto it = index.find({file, line});
    if (it == index.end() || col < 1)
        return 0;
    const std::vector<int> candidates = candidate_lines(it->second, gen, snippet);
    // The file number in the map: 0 is the main script, else an imported script.
    uint32_t want = 0;
    for (size_t i = 0; i < map.files().size(); ++i)
        if (map.files()[i].name == file)
            want = static_cast<uint32_t>(i + 1);
    for (int physical : candidates)
    {
        const size_t width = gen[static_cast<size_t>(physical) - 1].size();
        for (size_t c = static_cast<size_t>(col); c <= width && c < static_cast<size_t>(col) + 80; ++c)
        {
            const auto p = map.locate(physical, static_cast<int>(c));
            if (p && p->file == want && p->pos.line == line)
                return p->pos.col;
        }
    }
    return 0;
}

} // namespace

std::string rewrite_diagnostic(
    const std::string& text, const ScriptTexts& scripts, const ScriptTexts& generated, const SourceMap* map, const IndirectNames* indirect)
{
    bool final_newline = true;
    std::vector<std::string> lines = split_lines(text, final_newline);

    std::map<std::string, std::vector<std::string>> script_lines;
    for (const auto& s : scripts)
    {
        bool nl = true;
        script_lines[s.first] = split_lines(s.second, nl);
    }
    // The imported scripts of the source map. The caller needs not list them.
    if (map)
        for (const SourceFile& f : map->files())
        {
            bool nl = true;
            if (!script_lines.count(f.name))
                script_lines[f.name] = split_lines(f.text, nl);
        }
    lines = promote_format_errors(lines, script_lines);

    std::map<std::string, std::vector<std::string>> generated_lines;
    for (const auto& g : generated)
    {
        bool nl = true;
        generated_lines[g.first] = split_lines(g.second, nl);
    }

    // A .cpp script: the translator copies a body as it is, so the column of the compiler is
    // often right. The messages about this script then keep the spelling of C++. Each header
    // selects the dialect by its script file ("cur_cpp"). A header with no script file uses the
    // dialect of the last script header. At the start, this is the C++ dialect only when all
    // scripts are .cpp scripts.
    const bool any_cpp = std::any_of(scripts.begin(), scripts.end(),
        [](const std::pair<std::string, std::string>& s) { return ends_with(s.first, ".cpp"); });
    bool cur_cpp = any_cpp
        && std::all_of(scripts.begin(), scripts.end(),
            [](const std::pair<std::string, std::string>& s) { return ends_with(s.first, ".cpp"); });
    const std::set<std::string> classes = declared_classes(script_lines);

    LineIndex line_index;
    const std::vector<std::string>* front_gen = nullptr; // the first generated text
    const std::vector<std::string>* map_gen = nullptr; // the generated text that "map" describes
    const bool has_map = map && !map->empty();
    if ((has_map || any_cpp) && !generated.empty())
    {
        front_gen = &generated_lines[generated.front().first];
        line_index = index_generated(*front_gen);
        if (has_map)
            map_gen = front_gen;
    }

    // Pass 1: the headers, and for each error group whether it calls a script function.
    std::vector<Header> headers(lines.size());
    std::vector<bool> is_header(lines.size(), false);
    std::vector<bool> script_function(lines.size(), false);
    for (size_t i = 0; i < lines.size(); ++i)
        is_header[i] = parse_header(lines[i], headers[i]);
    for (size_t i = 0; i < lines.size(); ++i)
    {
        if (!is_header[i] || headers[i].level == "note")
            continue;
        size_t end = i + 1;
        bool found = has_script_function(headers[i].message);
        for (; end < lines.size() && (!is_header[end] || headers[end].level == "note"); ++end)
            if (is_header[end] && !found)
                found = has_script_function(headers[end].message);
        for (size_t k = i; k < end; ++k)
            script_function[k] = found;
    }

    // Pass 2: rewrite.
    std::vector<std::string> out;
    std::string primary_location; // "file:line:col" of the last error that points into a script
    Snippet snippet = Snippet::None;
    bool keep_caret = false; // the caret and fix-it lines of the snippet are right
    int hidden = 0;
    const std::vector<std::string>* snippet_script = nullptr;

    auto flush_hidden = [&]
    {
        if (hidden == 0)
            return;
        out.push_back((primary_location.empty() ? std::string() : primary_location + ": ")
            + "note: " + std::to_string(hidden) + (hidden == 1 ? " note" : " notes")
            + " in system headers hidden (use --raw-diagnostics to see them)");
        hidden = 0;
    };

    for (size_t i = 0; i < lines.size(); ++i)
    {
        const std::string& l = lines[i];
        if (is_header[i])
        {
            Header h = headers[i];
            const bool note = h.level == "note";
            Place place = classify(h.file, script_lines);
            if (!note)
            {
                flush_hidden();
                primary_location.clear();
            }
            if (note && place == Place::System)
            {
                ++hidden;
                snippet = Snippet::Drop;
                continue;
            }
            keep_caret = false;
            bool mapped = false; // the snippet numbers are then lines of the generated file
            if (place == Place::Generated && !note)
            {
                // Use the last script line before the position in the generated file.
                auto g = generated_lines.find(h.file);
                if (g != generated_lines.end() && h.line > 0)
                {
                    std::string file;
                    int script_line = 0;
                    if (last_script_line(g->second, static_cast<size_t>(h.line), generated_lines, script_lines, file, script_line))
                    {
                        h.file = file;
                        h.line = script_line;
                        place = Place::Script;
                        mapped = true;
                    }
                }
            }
            if (place == Place::Script)
            {
                // The generated column means nothing here, unless the source map gives the real one.
                std::string shown; // the generated line that the compiler shows under the header
                int shown_number = 0;
                size_t shown_begin = 0;
                if (i + 1 < lines.size() && parse_gutter(lines[i + 1], shown_number, shown_begin))
                    shown = lines[i + 1].substr(shown_begin);
                int real =
                    map_gen && !mapped ? script_column(*map, line_index, *map_gen, h.file, h.line, h.col, shown) : 0;
                cur_cpp = ends_with(h.file, ".cpp");
                if (cur_cpp && !mapped && real == 0 && front_gen)
                {
                    auto sl = script_lines.find(h.file);
                    if (sl != script_lines.end())
                        real = raw_column(
                            line_index, *front_gen, sl->second, h.file, h.line, h.col, shown, keep_caret);
                }
                h.col = real > 0 ? real : 1;
            }
            std::string location = h.file + ":" + std::to_string(h.line) + ":" + std::to_string(h.col);
            if (place == Place::Script && !note)
                primary_location = location;
            if (place == Place::Generated && note && !primary_location.empty())
                location = primary_location;
            out.push_back(location + ": " + h.level + ": " + rewrite_message(h.message, script_function[i], cur_cpp, classes, indirect));
            if (cur_cpp && mapped && place == Place::Script)
            {
                // An error in the glue: show the script line of the last "#line".
                auto sl = script_lines.find(h.file);
                if (sl != script_lines.end() && h.line >= 1 && static_cast<size_t>(h.line) <= sl->second.size())
                {
                    char gutter[32];
                    std::snprintf(gutter, sizeof gutter, "%5d | ", h.line);
                    out.push_back(gutter + sl->second[static_cast<size_t>(h.line) - 1]);
                }
            }
            switch (place)
            {
            case Place::Script:
            {
                auto it = script_lines.find(h.file);
                snippet_script = it == script_lines.end() ? nullptr : &it->second;
                snippet = snippet_script && !mapped ? Snippet::Replace : Snippet::Drop;
                break;
            }
            case Place::Generated: snippet = Snippet::Drop; break;
            default: snippet = Snippet::Keep; break;
            }
            continue;
        }

        int number = 0;
        size_t text_begin = 0;
        const bool gutter = snippet != Snippet::None && parse_gutter(l, number, text_begin);
        if (snippet == Snippet::Keep && gutter)
        {
            out.push_back(l);
            continue;
        }
        if (gutter)
        {
            // A numbered line is a source line. A line without a number is the caret line or a
            // fix-it line. Both show generated code.
            if (snippet == Snippet::Replace && number == 0 && keep_caret)
            {
                out.push_back(l);
            }
            else if (snippet == Snippet::Replace && number > 0 && snippet_script
                && static_cast<size_t>(number) <= snippet_script->size())
            {
                out.push_back(l.substr(0, text_begin) + (*snippet_script)[static_cast<size_t>(number) - 1]);
            }
            continue;
        }
        // Any other line: "In file included from ...", "1 error generated." and so on.
        snippet = Snippet::None;
        flush_hidden();
        out.push_back(l.rfind("In ", 0) == 0 ? rename_generated(l, cur_cpp, classes) : l);
    }
    flush_hidden();
    drop_constructor_follow_up(out);

    std::string result;
    for (size_t i = 0; i < out.size(); ++i)
    {
        result += out[i];
        if (i + 1 < out.size() || final_newline)
            result += '\n';
    }
    if (map)
        result = show_generic_names(std::move(result), map->generic_names());
    return result;
}

std::string show_generic_names(std::string text, const SourceMap::GenericNames& names)
{
    if (names.empty())
        return text;
    // The longest name first: "Box_G_Box_G_int" before "Box_G_int".
    SourceMap::GenericNames sorted = names;
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    auto idc = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (const auto& [mangled, shown] : sorted)
        for (size_t at = text.find(mangled); at != std::string::npos; at = text.find(mangled, at))
        {
            const size_t end = at + mangled.size();
            if ((at > 0 && idc(text[at - 1])) || (end < text.size() && idc(text[end])))
            {
                at = end;
                continue;
            }
            text.replace(at, mangled.size(), shown);
            at += shown.size();
        }
    return text;
}

std::string rewrite_translator_diagnostic(const std::string& text, const ScriptTexts& scripts)
{
    bool final_newline = true;
    const std::vector<std::string> lines = split_lines(text, final_newline);
    std::map<std::string, std::vector<std::string>> script_lines;
    for (const auto& s : scripts)
    {
        bool nl = true;
        script_lines[s.first] = split_lines(s.second, nl);
    }

    std::vector<std::string> out;
    int errors = 0, warnings = 0;
    for (const std::string& l : lines)
    {
        Header h;
        const bool header = parse_header(l, h);
        if (!header && l.rfind("hotc: error: ", 0) == 0)
            ++errors;
        if (!header)
        {
            out.push_back(l);
            continue;
        }
        if (h.level == "warning")
            ++warnings;
        if (h.level == "error" || h.level == "fatal error")
            ++errors;
        out.push_back(l);
        auto it = script_lines.find(h.file);
        if (it == script_lines.end() || h.line < 1 || static_cast<size_t>(h.line) > it->second.size())
            continue;
        char gutter[32];
        std::snprintf(gutter, sizeof gutter, "%5d | ", h.line);
        out.push_back(gutter + it->second[static_cast<size_t>(h.line) - 1]);
    }
    auto plural = [](int n, const char* word) { return std::to_string(n) + " " + word + (n == 1 ? "" : "s"); };
    if (errors > 0 || warnings > 0)
    {
        std::string count;
        if (warnings > 0)
            count += plural(warnings, "warning");
        if (warnings > 0 && errors > 0)
            count += " and ";
        if (errors > 0)
            count += plural(errors, "error");
        out.push_back(count + " generated.");
    }
    std::string result;
    for (size_t i = 0; i < out.size(); ++i)
    {
        result += out[i];
        if (i + 1 < out.size() || final_newline)
            result += '\n';
    }
    return result;
}

std::string rewrite_generated_names(const std::string& text)
{
    return rename_generated(text);
}

std::string rewrite_clang_message(const std::string& message, const IndirectNames* indirect)
{
    return rewrite_message(message, has_script_function(message), false, {}, indirect);
}

} // namespace hotc
