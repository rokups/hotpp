// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// A native class that has no constructor without arguments.
#pragma once

class NoDefault
{
public:
    explicit NoDefault(int v) : value(v) {}
    void AddRef() { ++refs; }
    void Release() { --refs; }
    int value;
    int refs = 0;
};
