// Native bases that have std::enable_shared_from_this (HOT-230).
#pragma once
#include "Actor.h"
#include <memory>

class Amulet : public std::enable_shared_from_this<Amulet>
{
public:
    virtual ~Amulet() = default;
    virtual void Tick(float) {}
    int power = 0;
};

// The base is indirect.
class Relic : public Amulet
{
};

// A host object that the host owns.
class Watcher : public Actor, public std::enable_shared_from_this<Watcher>
{
};

// The base is private: a script cannot use "this" as a handle.
class Idol : std::enable_shared_from_this<Idol>
{
public:
    virtual ~Idol() = default;
};

// Only the name is equal to the std template.
namespace other
{
template <class T> struct enable_shared_from_this
{
};
} // namespace other
class Fake : public other::enable_shared_from_this<Fake>
{
public:
    virtual ~Fake() = default;
};

// The base has an alias name.
class Scroll;
using ScrollShare = std::enable_shared_from_this<Scroll>;
class Scroll : public ScrollShare
{
public:
    virtual ~Scroll() = default;
};

// A first base with no weak source, before "Amulet".
class Label
{
public:
    virtual ~Label() = default;
};
