// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Out-of-line definitions: the shared library uses the copy in the executable.
#include "Object.h"
#include "RefPtr.h"

int Object::live = 0;
int RefBase::live = 0;
int RefBase::refs_at_death = -1;

Object::Object()
{
    ++live;
}
Object::~Object()
{
    --live;
}
void Object::AddRef()
{
    ++refs;
}
void Object::Release()
{
    if (--refs == 0)
        delete this;
}
