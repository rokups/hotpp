// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

#include "BenchEngine.h"

int64_t BenchBase::Run(int n)
{
    return n;
}

int BenchBase::Hook(int x)
{
    return x;
}

int64_t BenchBase::DriveHook(int n)
{
    int64_t s = 0;
    for (int i = 0; i < n; ++i)
        s += Hook(i);
    return s;
}

int BenchBase::NativeAdd(int a, int b)
{
    return a + b;
}

// The length of the chain of Work. About 30 ns on the machine of the bench.
static constexpr int WORK_STEPS = 40;

int BenchCounted::Work(int x)
{
    unsigned v = static_cast<unsigned>(x);
    for (int i = 0; i < WORK_STEPS; i++)
        v = v * 1664525u + static_cast<unsigned>(k) + (v >> 7);
    return static_cast<int>(v);
}

BenchCounted* CountedRaw()
{
    static std::shared_ptr<BenchCounted> owner = std::make_shared<BenchCounted>();
    return owner.get();
}
