// MIGRATION-TEMP: remove after migration (tests of the rule "iface_override")
// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the migrate rule "iface_override": a method that implements a script interface method
// gets "override". "virtual" becomes "override". A method with no word gets "sealed override".
#include "migrate.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

// "text" has the "using" line already.
hotc::MigrateResult run_full(const std::string& text)
{
    TempDir dir;
    write_file(dir.path() / "w.h", "class Widget { public: virtual ~Widget() {} virtual void Update(float dt) {} };\n");
    return hotc::migrate(temp_options(dir, text));
}

hotc::MigrateResult run(const std::string& text)
{
    return run_full("using \"w.h\";\n" + text);
}

const std::string kHead = "interface IShape {\n    int Area();\n}\n";
const std::string kUsing = "using \"w.h\";\n";

void expect_migrates(const std::string& before, const std::string& after)
{
    const hotc::MigrateResult r = run(kHead + before);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, kUsing + kHead + after);
    const hotc::MigrateResult again = run_full(r.text);
    ASSERT_TRUE(again.ok) << again.diagnostics;
    EXPECT_EQ(again.text, r.text); // the second run gives no edit
}

} // namespace

TEST(MigrateIfaceOverride, NonVirtual)
{
    expect_migrates("class Sq : Widget, IShape {\n    public int Area() { return 1; }\n}\n",
        "class Sq : Widget, IShape {\n    public sealed override int Area() { return 1; }\n}\n");
}

TEST(MigrateIfaceOverride, Virtual)
{
    expect_migrates("class Sq : Widget, IShape {\n    public virtual int Area() { return 1; }\n}\n",
        "class Sq : Widget, IShape {\n    public override int Area() { return 1; }\n}\n");
}

TEST(MigrateIfaceOverride, NoInterfaceUnchanged)
{
    const std::string text = kHead + "class Sq : Widget {\n    public int Area() { return 1; }\n}\n";
    const hotc::MigrateResult r = run(text);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, kUsing + text);
}

TEST(MigrateIfaceOverride, WrittenOverrideUnchanged)
{
    const std::string text = kHead + "class Sq : Widget, IShape {\n    public override int Area() { return 1; }\n}\n";
    const hotc::MigrateResult r = run(text);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.text, kUsing + text);
}
