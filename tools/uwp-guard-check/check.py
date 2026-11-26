#!/usr/bin/env python3
# Copyright (c) 2026 the Hot++ project.
# This work is licensed under the terms of the MIT license.
# For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

# A text scan of the runtime for Win32 calls that WindowsStore (UWP) forbids. No Windows SDK is necessary.
#
# A forbidden call is valid only in a branch that a store build does not compile:
#   - the positive branch of HOT_WIN_DESKTOP (include/hot/config.h), or
#   - the branch of a build without HOT_AOT_ONLY (a store build is AOT-only), or
#   - the branch of a build without HOT_WIN_STORE.
# A comment and a string are not scanned. The list of names is a subset of the Microsoft list of
# APIs that a store app cannot call. What it does not prove: that no other forbidden call exists, that
# the code compiles for the store, or that it runs. Not tested on the target.
#
# Usage: tools/uwp-guard-check/check.py [file...]   (exit code 1 when a call is outside a gate)

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent

# The code of hot_runtime_core, hot_runtime and hot_aot, and the headers that it includes.
SOURCES = [
    "src/runtime/threads.cpp", "src/runtime/registry.cpp", "src/runtime/errors.cpp", "src/runtime/trace.cpp",
    "src/runtime/iface.cpp", "src/runtime/lambda.cpp", "src/runtime/weak_registry.cpp", "src/runtime/state.cpp",
    "src/runtime/migration.cpp", "src/runtime/loader.cpp", "src/runtime/module.cpp", "src/runtime/scratch.cpp",
    "src/runtime/paths.cpp", "src/runtime/command_line.cpp", "src/runtime/object_cache.cpp", "src/runtime/aot.cpp",
]
HEADER_DIRS = ["include/hot/runtime"]
HEADERS = ["include/hot/module.h", "include/hot/paths.h", "include/hot/command_line.h", "include/hot/config.h",
           "include/hot/aot.h"]

NAMES = (
    r"LoadLibrary\w*|FreeLibrary|GetModuleHandle\w*|GetModuleFileName\w*|CreateProcess\w*|ShellExecute\w*|"
    r"_popen|_wpopen|popen|system|_getpid|FormatMessage\w*|LocalFree|CreateFile[AW]?|CreateFileMapping\w*|"
    r"Reg(?:Open|Create|Query|Set|Close|Get)\w*|GetStdHandle|SetConsole\w*|GetConsole\w*|AllocConsole|"
    r"SetUnhandledExceptionFilter|ExpandEnvironmentStrings\w*|SHGet\w*|GetVersion(?:Ex)?\w*|"
    r"SetCurrentDirectory\w*|GetCurrentDirectory\w*|GetTempPath\w*|SetDllDirectory\w*|AddDllDirectory")
# A call "Name(" or an address "&Name".
FORBIDDEN = re.compile(r"\b(" + NAMES + r")\b\s*\(|&\s*(?:::)?\s*(" + NAMES + r")\b")

DESKTOP, AOT_ONLY, STORE = "HOT_WIN_DESKTOP", "HOT_AOT_ONLY", "HOT_WIN_STORE"


def strip(line):
    line = re.sub(r'"(\\.|[^"\\])*"', '""', line)
    return re.sub(r"//.*", "", line)


def senses(cond, negate):
    """The symbols that the branch fixes: {symbol: +1 when true, -1 when false}.

    A condition with "||" fixes nothing (any term can be the true one). A condition with "&&" fixes its
    terms when true, but its negation fixes nothing: the "_compound" key marks it.
    """
    if "||" in cond:
        return {"_compound": 1}
    r = {"_compound": 1} if "&&" in cond else {}
    for sym in (DESKTOP, AOT_ONLY, STORE):
        m = re.search(r"(!\s*)?(defined\s*\(\s*)?\b" + sym + r"\b", cond)
        if m:
            neg = bool(m.group(1))
            r[sym] = -1 if neg != negate else 1
    return r


def safe(stack):
    for acc, cur in stack:
        s = {**acc, **cur}
        if s.get(DESKTOP) == 1 or s.get(AOT_ONLY) == -1 or s.get(STORE) == -1:
            return True
    return False


def negated(d):
    if "_compound" in d:
        return {}
    return {k: -v for k, v in d.items()}


def scan(path):
    bad = []
    stack = []  # one entry for each open #if: (the symbols that the earlier branches deny, the active branch fixes)
    in_block = False
    for no, raw in enumerate(path.read_text(errors="replace").splitlines(), 1):
        line = raw
        if in_block:
            if "*/" in line:
                in_block = False
                line = line.split("*/", 1)[1]
            else:
                continue
        while "/*" in line:
            head, _, tail = line.partition("/*")
            if "*/" in tail:
                line = head + tail.split("*/", 1)[1]
            else:
                line = head
                in_block = True
        d = re.match(r"\s*#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)", line)
        if d:
            kind, rest = d.group(1), d.group(2)
            if kind == "ifdef":
                cond, neg = "defined(" + rest.strip() + ")", False
            elif kind == "ifndef":
                cond, neg = "defined(" + rest.strip() + ")", True
            else:
                cond, neg = rest, False
            if kind in ("if", "ifdef", "ifndef"):
                stack.append(({}, senses(cond, neg)))
            elif kind == "elif" and stack:
                acc, cur = stack[-1]
                stack[-1] = ({**acc, **negated(cur)}, senses(cond, False))
            elif kind == "else" and stack:
                acc, cur = stack[-1]
                stack[-1] = ({**acc, **negated(cur)}, {})
            elif kind == "endif" and stack:
                stack.pop()
            continue
        code = strip(line)
        m = FORBIDDEN.search(code)
        if m and not safe(stack):
            bad.append((no, m.group(1) or m.group(2)))
    return bad


def rel(f):
    return f.relative_to(ROOT) if ROOT in f.parents else f


def main():
    if len(sys.argv) > 1:  # the files of a test fixture
        files = [pathlib.Path(a).resolve() for a in sys.argv[1:]]
    else:
        files = [ROOT / s for s in SOURCES] + [ROOT / h for h in HEADERS]
        for d in HEADER_DIRS:
            files += sorted((ROOT / d).glob("*.h"))
    failed = 0
    for f in files:
        if not f.exists():
            print("missing: " + str(rel(f)))
            failed += 1
            continue
        for no, name in scan(f):
            print(f"{rel(f)}:{no}: '{name}' is not in a gate of the WindowsStore build")
            failed += 1
    print("uwp-guard-check: " + ("FAILED" if failed else "ok") + f" ({len(files)} files)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
