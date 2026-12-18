// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// A native class with a member that depends on the build configuration, and the flags of the
// compile that sees this header. Each compile (the host, the AOT code, a run-time override)
// gets its own values. Tests of step 1 in doc/plan-single-aot-mode.md use it.
#pragma once

struct ConfigProbe
{
    int a = 0;
#ifndef NDEBUG
    int debug_only = 0;
#endif
};

struct ConfigFacts
{
    int ndebug;
    int optimize;
    int probe_size;
};

// "static": each compile keeps its own copy, so a module cannot use the copy of the host.
static inline ConfigFacts config_facts()
{
    return {
#ifdef NDEBUG
        1,
#else
        0,
#endif
#ifdef __OPTIMIZE__
        1,
#else
        0,
#endif
        static_cast<int>(sizeof(ConfigProbe))};
}
