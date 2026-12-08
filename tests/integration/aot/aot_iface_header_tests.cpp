// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Host code that includes the interface header of a script and uses its public types: a struct, an
// enum, an interface and an attribute struct. The header holds a copy of the text of the owner TU.
#include "aot_shape_lib.iface.h"

#include "hot/aot.h"

#include <gtest/gtest.h>

#include <memory>

namespace
{

TEST(AotIfaceHeader, HostCodeUsesTheScriptTypes)
{
    Size s;
    s.W = 3;
    s.H = 4;
    EXPECT_EQ(s.Area(), 12);
    EXPECT_TRUE(s == s);
    EXPECT_EQ(static_cast<int>(Tint::Blue), 5);
    EXPECT_EQ(hot_enum_name(Tint::Red), "Red");
    Mark m;
    EXPECT_EQ(m.Level, 0);

    // The interface: a handle of a script object calls the method of the script class.
    hot::AotRegistry reg(hot::aot_table);
    std::shared_ptr<Actor> square(reg.create_as<Actor>("LibSquare"));
    ASSERT_NE(square, nullptr);
    const hot::Iface<IShape__iface> h = hot::to_iface<IShape__iface>(square);
    EXPECT_EQ(IShape__Area(h), 9);
}

} // namespace
