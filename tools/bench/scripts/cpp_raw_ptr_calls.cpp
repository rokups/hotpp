// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Case: member calls through a T* parameter and a T* local in a hot loop (T is a counted native class).
// The .cpp twin of raw_ptr_calls.hot. It has two classes. BenchRawPtrCpp uses raw pointers.
// BenchRawPtrCheckedCpp is the cost model of the weak local: it makes one hot::CheckedPtr for each
// local and each parameter, and each use checks that the object is alive. The host runs both classes
// in turn.
#include "BenchEngine.h"
#include "hot/runtime/checked_ptr.h"

#include <cstdint>

class BenchRawPtrCpp : public BenchBase
{
public:
    int Step(BenchCounted* p, int x)
    {
        if (p == nullptr)
            return 0;
        return p->Add(x);
    }

    int64_t Run(int n) override
    {
        BenchCounted* p = CountedRaw();
        if (p == nullptr)
            return 0;
        int64_t s = 0;
        for (int i = 0; i < n; i++)
        {
            s += p->Add(i ^ static_cast<int>(s & 7));
            s += Step(p, i);
        }
        return s;
    }
};

class BenchRawPtrCheckedCpp : public BenchBase
{
public:
    int Step(BenchCounted* raw, int x)
    {
        if (raw == nullptr)
            return 0;
        hot::CheckedPtr<BenchCounted> p = raw;
        return p->Add(x);
    }

    int64_t Run(int n) override
    {
        BenchCounted* raw = CountedRaw();
        if (raw == nullptr)
            return 0;
        hot::CheckedPtr<BenchCounted> p = raw;
        int64_t s = 0;
        for (int i = 0; i < n; i++)
        {
            s += p->Add(i ^ static_cast<int>(s & 7));
            s += Step(raw, i);
        }
        return s;
    }
};
