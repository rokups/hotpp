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

BenchCounted* CountedRaw()
{
    static std::shared_ptr<BenchCounted> owner = std::make_shared<BenchCounted>();
    return owner.get();
}
