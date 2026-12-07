// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Case: member calls through a T* parameter and a T* local in a hot loop (T is a counted native class).
// The .cpp twin of raw_ptr_work.hot. It has two classes. BenchRawPtrWorkCpp uses raw pointers.
// BenchRawPtrWorkCheckedCpp is the model of the translator output for a weak local: one hot::AliveGuard
// for each pointer that has a use after a call, and one hot::alive at each such use. In Run each call
// can free the object, so each use checks. In Step no call comes before the uses: no guard.
// The host runs both classes in turn.
#include "BenchEngine.h"
#include "hot/runtime/checked_ptr.h"
#include "hot/runtime/deref.h"

#include <cstdint>

class BenchRawPtrWorkCpp : public BenchBase
{
public:
    int Step(BenchCounted* p, int x)
    {
        if (p == nullptr)
            return 0;
        return p->Work(x);
    }

    int64_t Run(int n) override
    {
        BenchCounted* p = CountedRaw();
        if (p == nullptr)
            return 0;
        int64_t s = 0;
        for (int i = 0; i < n; i++)
        {
            s += p->Work(i ^ static_cast<int>(s & 7));
            s += Step(p, i);
        }
        return s;
    }
};

class BenchRawPtrWorkCheckedCpp : public BenchBase
{
public:
    int Step(BenchCounted* p, int x)
    {
        if (p == nullptr)
            return 0;
        return hot::deref(p).Work(x);
    }

    int64_t Run(int n) override
    {
        BenchCounted* p = CountedRaw();
        hot::AliveGuard<BenchCounted> p__g(p);
        if (p == nullptr)
            return 0;
        int64_t s = 0;
        for (int i = 0; i < n; i++)
        {
            s += hot::deref(hot::alive(p, p__g)).Work(i ^ static_cast<int>(s & 7));
            s += Step(hot::alive(p, p__g), i);
        }
        return s;
    }
};
