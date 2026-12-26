// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Reload tests of a script family over two or three units (modules step 5). The child unit imports
// the parent unit with "using". Each unit is its own module. The child state derives from the
// parent state of the interface. The loader fills the inherited slots of the child from the parent.
#include "Invoker.h"
#include "RefPtr.h"
#include "hot/backend.h"
#include "support/backend_fixture.h"
#include "support/reload_assert.h"
#include "support/test_env.h"
#include "support/script_files.h"
#include "support/test_support.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <typeinfo>

#include <memory>
#include <string>
#include <cstdlib>
#include <utility>
#include <vector>

namespace
{

using test_support::kDt;
using test_support::Session;

template <class T> T* fld(Session& s, const char* name)
{
    return hot::field_ptr<T>(s.inst.shell, name);
}

void reload(Session& s, hot::LoadResult& r, uint32_t gen)
{
    ASSERT_TRUE(r) << r.error;
    std::string error;
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(*r.module)));
    s.world.Tick(kDt); // the commit happens at the end of this frame
    ASSERT_FALSE(s.commit_failed);
    EXPECT_EQ(hot::active_generation, gen);
}

// The root of a chain over three units: "c.hot".
const char* const kC1 = R"(
using "Actor.h";
class Root : Actor {
    public int r = 1;
    public virtual int Val() { return 1; }
    public override void Tick(float dt) { this.r = this.r + 1; }
}
)";

// A body change of the root: the interface stays the same.
const char* const kC2 = R"(
using "Actor.h";
class Root : Actor {
    public int r = 1;
    public virtual int Val() { return 5; }
    public override void Tick(float dt) { this.r = this.r + 2; }
}
)";

// The middle of the chain: "b.hot". It reads a field of the root and calls the root with "base".
const char* const kB = R"(
using "Actor.h";
using "c.hot";
class Mid : Root {
    public int m = 10;
    public override int Val() { return base.Val() + this.m + this.r * 0; }
}
)";

// The leaf of the chain: "a.hot". It imports only "b.hot".
const char* const kA = R"(
using "Actor.h";
using "b.hot";
class Leaf : Mid {
    public int total = 0;
    public override int Val() { return base.Val() + 100; }
    public override void Tick(float dt) {
        base.Tick(dt);
        this.total = Val() + this.r * 1000 + this.m;
    }
}
)";

class FamilyTests;
void check_two_changed_imports(FamilyTests& t, Session& s, bool use_x, bool use_y);

class FamilyTests : public ::testing::TestWithParam<hot::BackendKind>
{
    friend void check_two_changed_imports(FamilyTests&, Session&, bool, bool);

protected:
    void SetUp() override
    {
        if (!hot::backend_available(GetParam()))
            GTEST_SKIP() << "the backend is not in this build";
        hot::DefaultBackendOptions o;
        o.kind = GetParam();
        backend = hot::make_default_backend(o);
    }

    // Builds one unit. "deps" are the texts of the imported units, under their import names.
    hot::LoadResult build(const char* unit, const std::string& text,
        std::vector<std::pair<std::string, std::string>> deps, uint32_t gen)
    {
        // The unit name is the script name without ".hot" (doc/module-level.md, "Unit names").
        hot::ScriptSource src{unit, text, {}, std::filesystem::path(unit).replace_extension().generic_string()};
        for (auto& d : deps)
            src.modules.emplace_back(d.first, d.second);
        hot::LoadResult r = backend->load(src, gen);
        return r;
    }

    // Loads the units as one batch and makes an object of the class "cls".
    void start(Session& s, std::vector<hot::LoadResult> units, const char* cls)
    {
        std::vector<hot::Module> modules;
        for (hot::LoadResult& r : units)
        {
            ASSERT_TRUE(r) << r.error;
            modules.push_back(std::move(*r.module));
        }
        ASSERT_RELOAD_OK(s.loader.load(std::move(modules)));
        const hot::ClassEntry* e = s.loader.find(cls);
        ASSERT_NE(e, nullptr);
        s.inst = e->create();
        s.actor = static_cast<Actor*>(s.inst.native);
        s.world.Add(s.actor);
        s.commit_at_frame_boundary();
    }

    // Requests a batch reload and commits it at the next frame.
    void reload(Session& s, std::vector<hot::LoadResult> units)
    {
        for (const hot::LoadResult& r : units)
            ASSERT_TRUE(r) << r.error;
        ASSERT_RELOAD_OK(s.loader.request_reload(std::move(units)));
        s.world.Tick(kDt);
        ASSERT_FALSE(s.commit_failed);
        ASSERT_FALSE(s.loader.reload_pending());
    }

    std::unique_ptr<hot::Backend> backend;
};

std::string text_of(const char* file)
{
    return test_support::source(file).text;
}

std::vector<hot::LoadResult> batch_of(hot::LoadResult a, hot::LoadResult b)
{
    std::vector<hot::LoadResult> v;
    v.push_back(std::move(a));
    v.push_back(std::move(b));
    return v;
}

// "Grunt" of the child unit derives from "Unit" of the parent unit. A field change of the parent
// needs the child in the batch. A reload of the child alone keeps the parent. The live child object
// keeps its address and its values. The child override stays in its slot after the parent adds a slot.
TEST_P(FamilyTests, FamilyOverTwoUnitsReloadsEachUnit)
{
    const std::string p1 = text_of("xmod_parent_v1.hot"), p2 = text_of("xmod_parent_v2.hot");
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("xmod_child.hot", text_of("xmod_child_v1.hot"), {{"xmod_parent.hot", p1}}, 1),
            build("xmod_parent.hot", p1, {}, 1)),
        "Grunt"));
    ASSERT_NE(s.inst.shell->cls->super, nullptr);
    EXPECT_STREQ(s.inst.shell->cls->super->name, "Unit");
    EXPECT_EQ(s.loader.find("Unit")->record, s.inst.shell->cls->super) << "the parent record of the parent unit";
    EXPECT_EQ(*fld<int>(s, "ctor_log"), 12); // Unit(int) of the parent unit first, then Grunt(int)
    EXPECT_EQ(*fld<int>(s, "hp"), 1);
    *fld<int>(s, "rage") = 7;
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "ticks"), 1);
    EXPECT_EQ(*fld<int>(s, "power"), 7); // the parent Tick calls the child override
    void* const shell = s.inst.shell;

    // A new field of the parent changes its interface: the parent alone is rejected.
    std::vector<hot::LoadResult> alone;
    alone.push_back(build("xmod_parent.hot", p2, {}, 2));
    const hot::ReloadResult stale = s.loader.request_reload(std::move(alone));
    EXPECT_EQ(stale.status, hot::ReloadStatus::Failed);
    EXPECT_EQ(stale.reason, hot::ReloadReason::DependentsStale) << stale.error;

    // The parent and the rebuilt child in one batch: the child object migrates.
    ASSERT_NO_FATAL_FAILURE(reload(s,
        batch_of(build("xmod_parent.hot", p2, {}, 3),
            build("xmod_child.hot", text_of("xmod_child_v1.hot"), {{"xmod_parent.hot", p2}}, 3))));
    s.world.Tick(kDt);
    EXPECT_EQ(s.inst.shell, shell);
    EXPECT_EQ(*fld<int>(s, "power"), 107); // the Tick of parent v2 and the Power of child v1
    EXPECT_EQ(*fld<int>(s, "bonus"), 5); // the new parent virtual
    EXPECT_EQ(*fld<int>(s, "armor"), 9); // the new parent field of the old child object
    EXPECT_EQ(*fld<int>(s, "hp"), 1);
    EXPECT_EQ(*fld<int>(s, "rage"), 7);
    EXPECT_EQ(s.inst.shell->cls->super->generation, 3u);

    // The child alone: a changed override, a new override and a new field.
    std::vector<hot::LoadResult> child;
    child.push_back(build("xmod_child.hot", text_of("xmod_child_v2.hot"), {{"xmod_parent.hot", p2}}, 4));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(child)));
    s.world.Tick(kDt);
    EXPECT_EQ(s.inst.shell, shell);
    EXPECT_EQ(*fld<int>(s, "power"), 114); // rage * 2 + 100
    EXPECT_EQ(s.inst.shell->cls->slot_count, 5u);
    EXPECT_EQ(*fld<int>(s, "bonus"), 4); // the child override of Bonus reads the new field
    EXPECT_EQ(*fld<int>(s, "armor"), 9);
    EXPECT_EQ(*fld<int>(s, "ticks"), 5); // one tick in each frame, also in the two commit frames
    EXPECT_EQ(s.inst.shell->cls->super->generation, 3u) << "the parent unit is not in the batch";
}

// The child unit builds a child object with "new" and uses it through a parent handle.
TEST_P(FamilyTests, FamilyOverTwoUnitsNewAndIs)
{
    const std::string p1 = text_of("xmod_parent_v1.hot"), p2 = text_of("xmod_parent_v2.hot");
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("xmod_parent.hot", p1, {}, 1),
            build("xmod_child.hot", text_of("xmod_child_v1.hot"), {{"xmod_parent.hot", p1}}, 1)),
        "Spawner"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "made_power"), 6);
    EXPECT_TRUE(*fld<bool>(s, "made_unit"));
    ASSERT_NO_FATAL_FAILURE(reload(s,
        batch_of(build("xmod_parent.hot", p2, {}, 2),
            build("xmod_child.hot", text_of("xmod_child_v2.hot"), {{"xmod_parent.hot", p2}}, 2))));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "made_power"), 12);
}

// HOT-234: a "ref" local and a change that the stale rule does not see: a lambda that a method of the
// parent unit runs, and an override of another file.
TEST_P(FamilyTests, RefGuardSeesAChangeThroughAnotherFile)
{
    const std::string parent = R"(
using "Actor.h"; using <functional>;
class Parent {
    public void Each(std.function<void()> f) { f(); }
    public virtual void Hit() { }
}
)";
    const std::string child = R"(
using "Actor.h"; using "parent.hot"; using <vector>; using <functional>;
class Child : Parent {
    public std.vector<int> mine = [1, 2];
    public Parent? me = null; // the same object, through the parent type
    public override void Hit() { mine.clear(); mine.shrink_to_fit(); }
    public int Lambda() { ref var r = mine[0]; me.Each(() => { mine.clear(); mine.shrink_to_fit(); }); return r; }
    public int Over() { ref var r = mine[0]; me.Hit(); return r; }
}
// No override of its own writes "mine", so the stale rule sees nothing.
class Quiet : Parent {
    public std.vector<int> mine = [1, 2];
    public int Direct() { ref var r = mine[0]; Each(() => { mine.clear(); mine.shrink_to_fit(); }); return r; }
}
class Runner : Actor {
    public std.string log;
    public override void Tick(float dt) {
        log = "";
        Child c = new Child();
        c.me = c;
        try { log += $"direct={new Quiet().Direct()};"; } catch (InvalidOperationException e) { log += "direct=!;"; }
        try { log += $"lambda={c.Lambda()};"; } catch (InvalidOperationException e) { log += "lambda=!;"; }
        c.mine.push_back(1);
        try { log += $"over={c.Over()};"; } catch (InvalidOperationException e) { log += "over=!;"; }
        c.me = null; // end the cycle
    }
}
)";
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("parent.hot", parent, {}, 1), build("child.hot", child, {{"parent.hot", parent}}, 1)), "Runner"));
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<std::string>(s.inst.shell, "log"), "direct=!;lambda=!;over=!;");
}
TEST_P(FamilyTests, RefGuardSeesAnOverrideOfAnotherFile)
{
    const std::string parent = R"(
using "Actor.h"; using <vector>;
class VBase : Actor {
    protected std.vector<int> items = [1, 2];
    public std.string log;
    public virtual void Hit() { }
    public int F() { ref var r = items[0]; Hit(); return r; }
    public override void Tick(float dt) {
        log = "";
        try { log += $"virt={F()};"; } catch (InvalidOperationException e) { log += "virt=!;"; }
    }
}
)";
    const std::string child = R"(
using "Actor.h"; using "virt_parent.hot"; using <vector>;
class VKid : VBase { public override void Hit() { items.clear(); items.shrink_to_fit(); } }
)";
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("virt_parent.hot", parent, {}, 1), build("virt_child.hot", child, {{"virt_parent.hot", parent}}, 1)),
        "VKid"));
    s.world.Tick(kDt);
    EXPECT_EQ(*hot::field_ptr<std::string>(s.inst.shell, "log"), "virt=!;");
}

// A script interface of an imported unit. Both units load. The importer implements the interface
// and calls it. Each unit has its own copy of the interface helpers.
TEST_P(FamilyTests, ScriptInterfaceOfAnImportedUnit)
{
    const std::string lib = "using \"Actor.h\";\n"
                            "interface IShape {\n    int Area();\n}\n"
                            "class Sq : Actor, IShape {\n    public sealed override int Area() { return 9; }\n}\n";
    const std::string user = "using \"Actor.h\";\nusing \"shape.hot\";\n"
                             "class Disc : Actor, IShape {\n    public sealed override int Area() { return 31; }\n}\n"
                             "class Probe : Actor {\n    public int a = 0;\n    public int b = 0;\n"
                             "    public int Total(IShape s) { return s.Area(); }\n"
                             "    public override void Tick(float dt) {\n"
                             "        Disc d = new Disc();\n        Sq q = new Sq();\n"
                             "        this.a = this.Total(d);\n        this.b = this.Total(q);\n    }\n}\n";
    Session s;
    ASSERT_NO_FATAL_FAILURE(
        start(s, batch_of(build("shape.hot", lib, {}, 1), build("user.hot", user, {{"shape.hot", lib}}, 1)), "Probe"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "a"), 31);
    EXPECT_EQ(*fld<int>(s, "b"), 9);
}

// A chain over three units: Leaf (a.hot) : Mid (b.hot) : Root (c.hot). "base" calls, overrides and
// parent fields cross the units. A body change of the root reloads the root alone: the live leaf
// keeps its state and runs the new root code.
TEST_P(FamilyTests, ChainOverThreeUnitsAndBodyReloadOfTheRoot)
{
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("a.hot", kA, {{"b.hot", kB}, {"c.hot", kC1}}, 1));
    first.push_back(build("b.hot", kB, {{"c.hot", kC1}}, 1));
    first.push_back(build("c.hot", kC1, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Leaf"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 111 + 2000 + 10);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 111 + 3000 + 10);
    const hot::ClassRecord* leaf = s.inst.shell->cls;
    ASSERT_NE(leaf->super, nullptr);
    ASSERT_NE(leaf->super->super, nullptr);
    EXPECT_STREQ(leaf->super->super->name, "Root");

    std::vector<hot::LoadResult> root;
    root.push_back(build("c.hot", kC2, {}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(root)));
    EXPECT_EQ(s.inst.shell->cls, leaf);
    EXPECT_EQ(leaf->generation, 1u) << "a.hot is not in the batch";
    s.world.Tick(kDt); // r: 4 with the old code in the commit frame, then 6 with the new code
    EXPECT_EQ(*fld<int>(s, "total"), 115 + 6000 + 10);
}

// HOT-225: "vbase.hot" declares virtual methods. "vtoy.hot" derives VToy2 and "vtoy3.hot" derives
// VToy3. "vkeeper.hot" calls the methods and derives none of these classes.
const char* const kVBase = R"(
using "Actor.h";
class VBase : Actor {
    public virtual int Twice() { return 2; }
    public virtual int Plus(int a) { return a + 1; }
    public virtual int Plus(int a, int b) { return a + b; }
    protected virtual int Hidden() { return 0; }
}
)";

const char* const kVToyPlain = R"(
using "Actor.h";
using "vbase.hot";
class VToy2 : VBase {
}
)";

const char* const kVToyOver = R"(
using "Actor.h";
using "vbase.hot";
class VToy2 : VBase {
    public override int Twice() { return base.Twice() + 20; }
}
)";

const char* const kVToy3 = R"(
using "Actor.h";
using "vtoy.hot";
class VToy3 : VToy2 {
    public override int Twice() { return base.Twice() + 300; }
}
)";

const char* const kVKeeper = R"(
using "Actor.h";
using "vtoy.hot";
using "vtoy3.hot";
class VKeeper : Actor {
    public VToy2 toy = new VToy2();
    public int direct = 0;
    public int viaBase = 0;
    public int third = 0;
    public int group = 0;
    public override void Tick(float dt) {
        VBase b = this.toy;
        this.direct = this.toy.Twice();
        this.viaBase = b.Twice();
        VToy3 t3 = new VToy3();
        VToy2 as2 = t3;
        this.third = t3.Twice() * 1000 + as2.Twice();
        this.group = this.toy.Plus(1) * 10 + b.Plus(2, 3);
    }
}
)";

class VirtualImportTests : public FamilyTests
{
public:
    std::vector<hot::LoadResult> units(const char* toy, uint32_t gen, const std::string& base = kVBase)
    {
        std::vector<hot::LoadResult> v;
        v.push_back(build("vbase.hot", base, {}, gen));
        v.push_back(build("vtoy.hot", toy, {{"vbase.hot", base}}, gen));
        v.push_back(build("vtoy3.hot", kVToy3, {{"vtoy.hot", toy}, {"vbase.hot", base}}, gen));
        v.push_back(build("vkeeper.hot", kVKeeper,
            {{"vtoy.hot", toy}, {"vtoy3.hot", kVToy3}, {"vbase.hot", base}}, gen));
        return v;
    }
    void expect(Session& s, int twice)
    {
        s.world.Tick(kDt);
        EXPECT_EQ(*fld<int>(s, "direct"), twice);
        EXPECT_EQ(*fld<int>(s, "viaBase"), twice);
        EXPECT_EQ(*fld<int>(s, "third"), (twice + 300) * 1001);
        EXPECT_EQ(*fld<int>(s, "group"), 25);
    }
};

TEST_P(VirtualImportTests, ImportedClassWithoutAnOverrideRunsTheBaseMethod)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s, units(kVToyPlain, 1), "VKeeper"));
    expect(s, 2);
}

TEST_P(VirtualImportTests, ImportedOverrideRunsAndAReloadChangesIt)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s, units(kVToyOver, 1), "VKeeper"));
    expect(s, 22);
    std::string changed = kVToyOver;
    changed.replace(changed.find("+ 20"), 4, "+ 40");
    std::vector<hot::LoadResult> toy;
    toy.push_back(build("vtoy.hot", changed, {{"vbase.hot", kVBase}}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(toy)));
    expect(s, 42); // the live VToy2 of the keeper runs the new override
}

// A new virtual method before "Twice": the call of the keeper still runs "Twice".
TEST_P(VirtualImportTests, NewVirtualMethodBeforeTheCalledOneKeepsTheImporter)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s, units(kVToyOver, 1), "VKeeper"));
    expect(s, 22);
    std::string base = kVBase;
    base.insert(base.find("    public virtual int Twice"), "    public virtual int First() { return 9; }\n");
    // The keeper has the same text. It makes objects of the children, so the loader needs it in the batch.
    ASSERT_NO_FATAL_FAILURE(reload(s, units(kVToyOver, 2, base)));
    expect(s, 22);
}

TEST_P(VirtualImportTests, ProtectedVirtualMethodOfAnImportStaysAnError)
{
    const std::string user = "using \"Actor.h\";\nusing \"vtoy.hot\";\n"
                             "class VPeek : Actor {\n    public int Peek(VToy2 t) { return t.Hidden(); }\n}\n";
    const hot::LoadResult r =
        build("vpeek.hot", user, {{"vtoy.hot", kVToyPlain}, {"vbase.hot", kVBase}}, 1);
    ASSERT_FALSE(r);
    EXPECT_NE(r.error.find("protected"), std::string::npos) << r.error;
}

// HOT-227: a child of an imported class forwards the by-value parameters of the parent methods.
const char* const kParamA = R"(
using "Actor.h";
using <memory>;
using <string>;
using <functional>;
class PItem {
    public int v = 4;
}
class PA : Actor {
    public int seed = 0;
    public PA(int a) { this.seed = a; }
    public int F(int a) { return a; }
    public int Zero() { return 1; }
    public int Text(std.string s) { return (int)s.size(); }
    public void Up(ref int r) { r = r + 1; }
    public int Item(PItem i) { return i.v; }
    public int Maybe(PItem? i) { return i != null ? 2 : 3; }
    public int Call(std.function<int(int)> f) { return f(2); }
    public int Owned(std.unique_ptr<int> p) { return p != null ? 5 : 6; }
    public int Over(int a) { return a + 1; }
    public int Over(int a, int b) { return a + b; }
    protected int Prot(int a) { return a + 7; }
    public static int Stat(int a) { return a + 8; }
}
)";

const char* const kParamB = R"(
using "Actor.h";
using "pa.hot";
class PB : PA {
    public PB(int a) : base(a) { }
}
)";

const char* const kParamC = R"(
using "Actor.h";
using <memory>;
using <string>;
using "pb.hot";
class PC : PB {
    public int own = 0;
    public int viaBase = 0;
    public int outside = 0;
    public PC() : base(100) { }
    public override void Tick(float dt) {
        PItem i = new PItem();
        int n = 0;
        Up(n);
        base.Up(n);
        this.own = F(1) + Zero() + Text("ab") + Item(i) + Maybe(i) + Call((int x) => x * 3)
            + Owned(std.make_unique<int>(1)) + Over(1) + Over(2, 3) + Prot(1) + PA.Stat(1) + n + this.seed;
        this.viaBase = base.F(1) + base.Zero() + base.Text("ab") + base.Item(i) + base.Maybe(i)
            + base.Call((int x) => x * 3) + base.Owned(std.make_unique<int>(1)) + base.Over(1) + base.Over(2, 3)
            + base.Prot(1);
        PB b = new PB(1);
        this.outside = b.F(1) + b.Zero() + b.Text("ab") + b.Item(i) + b.Maybe(i) + b.Call((int x) => x * 3)
            + b.Owned(std.make_unique<int>(1)) + b.Over(1) + b.Over(2, 3);
    }
}
)";

TEST_P(FamilyTests, ChildOfAnImportedClassForwardsValueParameters)
{
    Session s;
    std::vector<hot::LoadResult> units;
    units.push_back(build("pa.hot", kParamA, {}, 1));
    units.push_back(build("pb.hot", kParamB, {{"pa.hot", kParamA}}, 1));
    units.push_back(build("pc.hot", kParamC, {{"pb.hot", kParamB}, {"pa.hot", kParamA}}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(units), "PC"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "own"), 1 + 1 + 2 + 4 + 2 + 6 + 5 + 2 + 5 + 8 + 9 + 2 + 100);
    EXPECT_EQ(*fld<int>(s, "viaBase"), 1 + 1 + 2 + 4 + 2 + 6 + 5 + 2 + 5 + 8);
    EXPECT_EQ(*fld<int>(s, "outside"), 1 + 1 + 2 + 4 + 2 + 6 + 5 + 2 + 5);
}

// HOT-231: an import has no bodies, so only its own unit checks the "out" parameters.
const char* const kOutA = R"(
using "Actor.h";
class OA : Actor {
    public OA() { }
    public void G(out int o) { o = 1; }
    public static void St(out int o) { o = 2; }
}
void giveOut(out int o) { o = 3; }
)";

const char* const kOutB = R"(
using "Actor.h";
using "oa.hot";
class OB : OA {
    public int q = 0;
    public override void Tick(float dt) {
        int a = 0;
        int b = 0;
        int c = 0;
        int d = 0;
        OA other = new OA();
        other.G(a);
        base.G(b);
        OA.St(c);
        giveOut(d);
        this.q = a * 1000 + b * 100 + c * 10 + d;
    }
}
)";

TEST_P(FamilyTests, ImporterOfOutParametersCompilesAndRuns)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(
        s, batch_of(build("oa.hot", kOutA, {}, 1), build("ob.hot", kOutB, {{"oa.hot", kOutA}}, 1)), "OB"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "q"), 1123);
    std::string bad = kOutA;
    bad.replace(bad.find("o = 1;"), 6, "");
    const hot::LoadResult r = build("oa.hot", bad, {}, 2);
    ASSERT_FALSE(r);
    EXPECT_NE(r.error.find("is not assigned on every path"), std::string::npos) << r.error;
}

// HOT-232: an imported parent has no body here. A call of its method can write each field.
TEST_P(FamilyTests, RefMadeStaleByAMethodOfAnImportedParentIsAnError)
{
    const std::string a = "class SA {\n    public std.vector<int> items;\n"
                          "    public void Clear() { items.clear(); }\n"
                          "    public readonly int Size() { return (int)items.size(); }\n}\n";
    auto user = [](const char* call)
    {
        return std::string("using \"sa.hot\";\nclass SB : SA {\n    public int F() {\n        items.push_back(7);\n"
                           "        ref var r = items[0];\n        ")
            + call + ";\n        return r;\n    }\n}\n";
    };
    const hot::LoadResult stale = build("sb.hot", user("Clear()"), {{"sa.hot", a}}, 1);
    ASSERT_FALSE(stale);
    EXPECT_NE(stale.error.find("'r' is stale"), std::string::npos) << stale.error;
    const hot::LoadResult read = build("sb.hot", user("Size()"), {{"sa.hot", a}}, 1);
    EXPECT_TRUE(read) << read.error;
}

// G23: the owner unit "lib.hot" holds the static fields of "Counter" in its module block.
const char* kStaticLib1 = R"(
class Counter {
    public static int count_ = 0;
    private static int mark_ = 7;
    public static int Count { get { return count_; } set { count_ = value; } }
    public static int Bump(int by) { count_ += by; return count_; }
    public static int Mark() { mark_ += 1; return mark_; }
}
)";

// Generation 2: a new body of "Bump". The interface stays.
const char* kStaticLib2 = R"(
class Counter {
    public static int count_ = 0;
    private static int mark_ = 7;
    public static int Count { get { return count_; } set { count_ = value; } }
    public static int Bump(int by) { count_ += by * 2; return count_; }
    public static int Mark() { mark_ += 1; return mark_; }
}
)";

// Generation 3: the private static field "mark_" changes its type. A reload resets it to the
// initializer. The interface stays, because a private static field is not in it.
const char* kStaticLib3 = R"(
class Counter {
    public static int count_ = 0;
    private static float mark_ = 2.5f;
    public static int Count { get { return count_; } set { count_ = value; } }
    public static int Bump(int by) { count_ += by * 2; return count_; }
    public static int Mark() { mark_ += 1.0f; return mark_ < 4.0f ? 1 : 0; }
}
)";

// The importer: a static field, a static property and a static method of "Counter" (also from a
// lambda), and a static method and a static property of its own class.
const char* kStaticApp = R"(
using "Actor.h";
using "lib.hot";

class Hero : Actor {
    public static int Ticks { get; set; } = 0;
    public int seen = 0;
    public int got = 0;
    public int mark = 0;
    public int twice = 0;
    public int ticks = 0;

    public static int Twice(int v) => v * 2;

    public override void Tick(float dt) {
        Counter.count_ += 1;
        Counter.Count = Counter.Count + 10;
        std.function<int()> f = () => Counter.Bump(100);
        this.got = f();
        this.seen = Counter.count_;
        this.mark = Counter.Mark();
        this.twice = Twice(3) + Hero.Twice(1);
        Ticks++;
        this.ticks = Hero.Ticks;
    }
}
)";

// G23: static members over two units. A reload of the owner keeps the values of the static fields
// and runs the new body of a static method. A new type of a static field resets it to the initializer.
// "this" as a handle in a child of a class of another unit. The unit of the parent decides the
// shell of the parent alone: the copy in the importer has the same layout. The child adds
// std::enable_shared_from_this itself, and its own child in the unit uses that base. SSolo uses
// "this" as a handle in its own unit: the copy in the importer has the base of the owner too.
const char* const kShareRoot1 = R"(
using "Actor.h";
class SRoot : Actor {
    public int r = 1;
    public virtual int Val() { return 1; }
}
class SSolo : Actor {
    public int r = 3;
    public int Probe() { SSolo me = this; if (me != null) { return me.r; } return 0; }
}
)";

const char* const kShareRoot2 = R"(
using "Actor.h";
class SRoot : Actor {
    public int r = 1;
    public virtual int Val() { return 5; }
}
class SSolo : Actor {
    public int r = 3;
    public int Probe() { SSolo me = this; if (me != null) { return me.r; } return 0; }
}
)";

const char* const kShareKids1 = R"(
using "Actor.h";
using "sroot.hot";
class SMid : SRoot {
    public int m = 10;
    public int seen = 0;
    public void Poke() { SMid me = this; if (me != null) { this.seen = me.Val() + me.m; } }
}
class SLeaf : SMid {
    public override int Val() { return base.Val() + 100; }
}
class SHost : Actor {
    public int got = 0;
    public override void Tick(float dt) {
        SLeaf k = new SLeaf();
        k.Poke();
        SMid mid = new SMid();
        mid.Poke();
        SSolo solo = new SSolo();
        this.got = k.seen * 1000 + mid.seen + solo.Probe() * 1000000;
    }
}
)";

const char* const kShareKids2 = R"(
using "Actor.h";
using "sroot.hot";
class SMid : SRoot {
    public int m = 10;
    public int seen = 0;
    public void Poke() { SMid me = this; if (me != null) { this.seen = me.Val() + me.m; } }
}
class SLeaf : SMid {
    public override int Val() { return base.Val() + 200; }
}
class SHost : Actor {
    public int got = 0;
    public override void Tick(float dt) {
        SLeaf k = new SLeaf();
        k.Poke();
        SMid mid = new SMid();
        mid.Poke();
        SSolo solo = new SSolo();
        this.got = k.seen * 1000 + mid.seen + solo.Probe() * 1000000;
    }
}
)";

std::vector<hot::LoadResult> one_of(hot::LoadResult a)
{
    std::vector<hot::LoadResult> v;
    v.push_back(std::move(a));
    return v;
}

TEST_P(FamilyTests, ThisAsAHandleInAChildOfAnotherUnit)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("sroot.hot", kShareRoot1, {}, 1),
            build("skids.hot", kShareKids1, {{"sroot.hot", kShareRoot1}}, 1)),
        "SHost"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "got"), 3000000 + 111 * 1000 + 11);
    // A body change of the parent unit keeps the importer.
    ASSERT_NO_FATAL_FAILURE(reload(s, one_of(build("sroot.hot", kShareRoot2, {}, 2))));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "got"), 3000000 + 115 * 1000 + 15);
    // A body change of the child unit.
    ASSERT_NO_FATAL_FAILURE(reload(s, one_of(build("skids.hot", kShareKids2, {{"sroot.hot", kShareRoot2}}, 3))));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "got"), 3000000 + 215 * 1000 + 15);
}

TEST_P(FamilyTests, StaticMembersOverTwoUnits)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("app.hot", kStaticApp, {{"lib.hot", kStaticLib1}}, 1), build("lib.hot", kStaticLib1, {}, 1)),
        "Hero"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "got"), 111);
    EXPECT_EQ(*fld<int>(s, "seen"), 111);
    EXPECT_EQ(*fld<int>(s, "mark"), 8);
    EXPECT_EQ(*fld<int>(s, "twice"), 8);
    EXPECT_EQ(*fld<int>(s, "ticks"), 1);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "seen"), 222);
    EXPECT_EQ(*fld<int>(s, "mark"), 9);

    std::vector<hot::LoadResult> v2;
    v2.push_back(build("lib.hot", kStaticLib2, {}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(v2))); // the commit frame runs the old code
    EXPECT_EQ(*fld<int>(s, "seen"), 333);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "seen"), 333 + 11 + 200) << "the value survives and the new body runs";
    EXPECT_EQ(*fld<int>(s, "mark"), 11);
    EXPECT_EQ(*fld<int>(s, "ticks"), 4);

    std::vector<hot::LoadResult> v3;
    v3.push_back(build("lib.hot", kStaticLib3, {}, 3));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(v3)));
    EXPECT_EQ(*fld<int>(s, "mark"), 12);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "mark"), 1) << "the new type resets 'mark_' to 2.5";
    EXPECT_EQ(*fld<int>(s, "seen"), 544 + 211 + 211);
    EXPECT_EQ(*fld<int>(s, "ticks"), 6);
}

// G17: overloads over two units. "ovlib.hot" has overloads of a free function, of a static method
// and of a virtual method. The importer calls each one, and "base." calls the parent overload.
const char* kOvLib1 = R"(
using "Actor.h";

int Half(int v) { return v / 2; }
int Half(std.string s) { return 70; }

class Calc {
    public static int Twice(int v) { return v * 2; }
    public static int Twice(float v) { return 500; }
}

class OvParent : Actor {
    public virtual int Pick(int x) { return 1; }
    public virtual int Pick(std.string s) { return 2; }
}
)";

// Generation 2: new bodies. The interface stays, so the importer stays.
const char* kOvLib2 = R"(
using "Actor.h";

int Half(int v) { return v / 2 + 1; }
int Half(std.string s) { return 80; }

class Calc {
    public static int Twice(int v) { return v * 3; }
    public static int Twice(float v) { return 600; }
}

class OvParent : Actor {
    public virtual int Pick(int x) { return 3; }
    public virtual int Pick(std.string s) { return 4; }
}
)";

const char* kOvApp = R"(
using "Actor.h";
using "ovlib.hot";

class OvUser : OvParent {
    public int free = 0;
    public int stat = 0;
    public int based = 0;
    public int ticks = 0;

    public override int Pick(int x) { return base.Pick(x) + 10; }
    public override int Pick(std.string s) { return base.Pick(s) + 20; }

    public override void Tick(float dt) {
        this.ticks = this.ticks + 1;
        float f = 0.5;
        this.free = Half(8) + Half("ab");
        this.stat = Calc.Twice(3) + Calc.Twice(f);
        this.based = this.Pick(1) + this.Pick("a");
    }
}
)";

TEST_P(FamilyTests, OverloadsOverTwoUnits)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("app.hot", kOvApp, {{"ovlib.hot", kOvLib1}}, 1), build("ovlib.hot", kOvLib1, {}, 1)),
        "OvUser"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "free"), 4 + 70);
    EXPECT_EQ(*fld<int>(s, "stat"), 6 + 500);
    EXPECT_EQ(*fld<int>(s, "based"), (1 + 10) + (2 + 20));

    std::vector<hot::LoadResult> v2;
    v2.push_back(build("ovlib.hot", kOvLib2, {}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(v2)));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "ticks"), 3) << "the live object keeps its state";
    EXPECT_EQ(*fld<int>(s, "free"), 5 + 80);
    EXPECT_EQ(*fld<int>(s, "stat"), 9 + 600);
    EXPECT_EQ(*fld<int>(s, "based"), (3 + 10) + (4 + 20));
}

// The module attribute [fn_invoker("TEST_INVOKER")]. The unit "inv.hot" gets "<name>@call" in the
// function table for each public free function without overloads. A host calls an invoker through
// hot::unit_ref. A reload gives a new table id and the new body.
const char* kInv1 = R"(
using "Actor.h";
using "Invoker.h";
[fn_invoker("TEST_INVOKER")];

int calls = 0;
int Triple(int v) { calls = calls + 1; return v * 3; }
void Count() { calls = calls + 1; }
int Calls() { return calls; }
private int Hidden(int v) { return v; }
int Half(int v) { return v / 2; }
int Half(std.string s) { return 70; }
int Scaled(int v, int k = 3) { return v * k; }
void Inc(ref int v) { v = v + 1; }
int Weight(InvActor a) { return 1; }

class InvActor : Actor { }
)";

const char* kInv2 = R"(
using "Actor.h";
using "Invoker.h";
[fn_invoker("TEST_INVOKER")];

int calls = 0;
int Triple(int v) { calls = calls + 1; return v * 30; }
void Count() { calls = calls + 1; }
int Calls() { return calls; }
private int Hidden(int v) { return v; }
int Half(int v) { return v / 2; }
int Half(std.string s) { return 70; }
int Scaled(int v, int k = 3) { return v * k; }
void Inc(ref int v) { v = v + 1; }
int Weight(InvActor a) { return 1; }

class InvActor : Actor { }
)";

bool call_invoker(const hot::FnTable& fns, const char* name, int in, int& out)
{
    const hot::FnEntry* e = fns.find(name);
    if (!e)
        return false;
    EXPECT_EQ(e->sig, typeid(TestInvoker).name());
    TestInvokeArgs a;
    a.in = in;
    const bool ok = reinterpret_cast<TestInvoker>(e->fn)(a);
    out = a.out;
    return ok;
}

TEST_P(FamilyTests, FnInvokerGivesTheCallEntriesAndSurvivesReload)
{
    Session s;
    std::vector<hot::LoadResult> v1;
    v1.push_back(build("inv.hot", kInv1, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(v1), "InvActor"));
    const hot::UnitInfo u1 = hot::unit_ref("inv").info;
    ASSERT_NE(u1.fns, nullptr);
    EXPECT_NE(u1.fns->find("Triple"), nullptr) << "the normal entry stays";
    EXPECT_EQ(u1.fns->find("Hidden@call"), nullptr);
    EXPECT_EQ(u1.fns->find("Half@call"), nullptr);
    EXPECT_EQ(u1.fns->find("main@call"), nullptr);
    int out = 0;
    ASSERT_TRUE(call_invoker(*u1.fns, "Triple@call", 5, out));
    EXPECT_EQ(out, 15);
    ASSERT_TRUE(call_invoker(*u1.fns, "Count@call", 0, out));
    ASSERT_TRUE(call_invoker(*u1.fns, "Calls@call", 0, out));
    EXPECT_EQ(out, 2) << "the invoker calls the function of the unit and shares its module variable";
    // A default argument gives an entry that the invoker calls with all arguments. A ref parameter
    // and a handle parameter give an entry that the test invoker refuses (false).
    ASSERT_TRUE(call_invoker(*u1.fns, "Scaled@call", 4, out));
    EXPECT_EQ(out, 16);
    EXPECT_FALSE(call_invoker(*u1.fns, "Inc@call", 4, out));
    EXPECT_NE(u1.fns->find("Inc@call"), nullptr);
    EXPECT_FALSE(call_invoker(*u1.fns, "Weight@call", 4, out));
    EXPECT_NE(u1.fns->find("Weight@call"), nullptr);
    const uint64_t id1 = u1.fns->id;

    std::vector<hot::LoadResult> v2;
    v2.push_back(build("inv.hot", kInv2, {}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(v2)));
    const hot::UnitInfo u2 = hot::unit_ref("inv").info;
    ASSERT_NE(u2.fns, nullptr);
    EXPECT_NE(u2.fns->id, id1) << "a reload gives a new function table";
    ASSERT_TRUE(call_invoker(*u2.fns, "Triple@call", 5, out));
    EXPECT_EQ(out, 150) << "the new body";
    ASSERT_TRUE(call_invoker(*u2.fns, "Calls@call", 0, out));
    EXPECT_EQ(out, 3) << "the module variable keeps its value";
}

// A missing parent module is a translation error at the "using" line.
TEST_P(BackendTests, FamilyOverTwoModulesMissingParent)
{
    hot::LoadResult r = backend->load(test_support::source("xmod_child_v1.hot"), 1);
    ASSERT_FALSE(r);
    EXPECT_NE(r.error.find("the script 'xmod_parent.hot' is not found"), std::string::npos) << r.error;
}

// Constructor overloads, a "ref" constructor parameter and parent overloads from "base(...)".
// Generation 2 uses "new" for a class without a constructor and without "new" in generation 1.
TEST_P(BackendTests, ConstructorOverloadsAndALaterNew)
{
    hot::LoadResult g1 = backend->load(test_support::source("ctor_overload_v1.hot"), 1);
    ASSERT_TRUE(g1) << g1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*g1.module), "Spawner"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "k0"), 1);
    EXPECT_EQ(*fld<int>(s, "k1"), 7);
    EXPECT_EQ(*fld<int>(s, "k2"), 3);
    EXPECT_EQ(*fld<int>(s, "k3"), 4);
    EXPECT_EQ(*fld<int>(s, "seen"), 8);
    EXPECT_EQ(*fld<int>(s, "elite"), 309); // Elite() selects Unit(float), Elite(8) selects Unit(int)
    hot::LoadResult g2 = backend->load(test_support::source("ctor_overload_v2.hot"), 2);
    ASSERT_NO_FATAL_FAILURE(reload(s, g2, 2));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "plain"), 3);
}

// A "base(...)" argument binds to a "ref" or "out" parameter of a script parent (S23). The
// "ref" reaches the parent through two levels. A "&&" constructor parameter takes a temporary.
TEST_P(BackendTests, SuperArgumentBindsToARefParameter)
{
    hot::LoadResult g1 = backend->load(test_support::source("ctor_ref_v1.hot"), 1);
    ASSERT_TRUE(g1) << g1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*g1.module), "Spawner"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "mid_hp"), 5);
    EXPECT_EQ(*fld<int>(s, "seen"), 10); // Base wrote 5 * 2 into the "ref" of Mid
    EXPECT_EQ(*fld<int>(s, "leaf_hp"), 12);
    EXPECT_EQ(*fld<int>(s, "leaf_seen"), 24);
    EXPECT_EQ(*fld<int>(s, "made"), 100); // "out" through Wrap
    EXPECT_EQ(*fld<std::string>(s, "named"), "abc");
}

// S27: an overload added in a later generation has a new key type (the types of the "base(...)"
// arguments). The generation makes a new core module, and its "construct" becomes canonical.
// Generation 3 changes nothing in the keys, so it makes no new core.
TEST_P(BackendTests, ConstructorOverloadWithANewKeyTypeInALaterGeneration)
{
    hot::LoadResult g1 = backend->load(test_support::source("ctor_newkey_v1.hot"), 1);
    ASSERT_TRUE(g1) << g1.error;
    Session s;
    ASSERT_NO_FATAL_FAILURE(s.start(std::move(*g1.module), "Spawner"));
    s.commit_at_frame_boundary();
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "hp_int"), 3);
    EXPECT_EQ(*fld<int>(s, "hp_float"), 0);
    const size_t cores1 = s.loader.stats().core_modules;

    hot::LoadResult g2 = backend->load(test_support::source("ctor_newkey_v2.hot"), 2);
    ASSERT_NO_FATAL_FAILURE(reload(s, g2, 2));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "hp_int"), 3);
    EXPECT_EQ(*fld<int>(s, "hp_float"), 40); // the new overload ran
    EXPECT_EQ(*fld<int>(s, "kind_float"), 2);
    EXPECT_EQ(s.loader.stats().core_modules, cores1 + 1);
    // The object of the new key uses the canonical record: a later reload reaches it.
    hot::Instance made = s.loader.find("Unit")->create();
    EXPECT_EQ(made.shell->cls, s.loader.find("Unit")->record);
    delete static_cast<Actor*>(made.native);

    hot::LoadResult g3 = backend->load(test_support::source("ctor_newkey_v2.hot"), 3);
    ASSERT_NO_FATAL_FAILURE(reload(s, g3, 3));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "hp_float"), 40);
    EXPECT_EQ(s.loader.stats().core_modules, cores1 + 1);
}

// The parent unit "priv.hot": the public class "Shown" derives from a private class.
const char* const kPriv1 = R"(
using "Actor.h";
private class Hidden : Actor {
    public int a = 1;
}
class Shown : Hidden {
    public int b = 2;
}
)";

// The child unit "kid.hot": it derives from "Shown" and adds a field after the parent state.
const char* const kPrivKid = R"(
using "Actor.h";
using "priv.hot";
class Kid : Shown {
    public int z = 7;
}
)";

// Requests a reload of "unit" alone and expects the rejection DependentsStale for "dependent".
void expect_stale(Session& s, hot::LoadResult r, const std::string& dependent)
{
    ASSERT_TRUE(r) << r.error;
    std::vector<hot::LoadResult> alone;
    alone.push_back(std::move(r));
    const hot::ReloadResult stale = s.loader.request_reload(std::move(alone));
    EXPECT_EQ(stale.status, hot::ReloadStatus::Failed);
    EXPECT_EQ(stale.reason, hot::ReloadReason::DependentsStale) << stale.error;
    EXPECT_EQ(stale.units, std::vector<std::string>{dependent});
    EXPECT_FALSE(s.loader.reload_pending());
}

// A new field of a private parent changes the state layout of the public class. The live child
// in another unit compiled against the old layout: a reload of the parent unit alone is rejected.
TEST_P(FamilyTests, PrivateParentChangeNeedsTheChildInTheBatch)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("kid.hot", kPrivKid, {{"priv.hot", kPriv1}}, 1), build("priv.hot", kPriv1, {}, 1)), "Kid"));
    std::string p2 = kPriv1;
    p2.replace(p2.find("int a = 1;"), 10, "int a = 1;\n    public int c = 3;");
    ASSERT_NO_FATAL_FAILURE(expect_stale(s, build("priv.hot", p2, {}, 2), "kid"));
    EXPECT_EQ(*fld<int>(s, "z"), 7);
}

// The loader checks the parent layout of a live child outside the batch, also when the interface
// hash of the parent unit stays the same. The test gives the new module the old hash.
TEST_P(FamilyTests, ParentLayoutChangeWithTheSameHashNeedsTheChildInTheBatch)
{
    Session s;
    hot::LoadResult p1 = build("priv.hot", kPriv1, {}, 1);
    ASSERT_TRUE(p1) << p1.error;
    const uint64_t hash = p1.iface_hash;
    ASSERT_NO_FATAL_FAILURE(start(s, batch_of(build("kid.hot", kPrivKid, {{"priv.hot", kPriv1}}, 1), std::move(p1)), "Kid"));
    std::string text = kPriv1;
    text.replace(text.find("int b = 2;"), 10, "int b = 2;\n    public int d = 4;");
    hot::LoadResult p2 = build("priv.hot", text, {}, 2);
    ASSERT_TRUE(p2) << p2.error;
    p2.iface_hash = hash;
    p2.module->iface_hash = hash;
    ASSERT_NO_FATAL_FAILURE(expect_stale(s, std::move(p2), "kid"));
    EXPECT_EQ(*fld<int>(s, "z"), 7);
}

// An importer has a copy of each struct with the method bodies. A body change of a struct changes
// the interface: a reload of the owner unit alone is rejected.
TEST_P(FamilyTests, StructBodyChangeNeedsTheImporterInTheBatch)
{
    const std::string pt1 = "struct Pt {\n    public int v = 1;\n    public int Get() { return this.v + 1; }\n}\n";
    const std::string user = R"(
using "Actor.h";
using "pt.hot";
class User : Actor {
    public Pt p;
    public int g = 0;
    public override void Tick(float dt) { this.g = this.p.Get(); }
}
)";
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s, batch_of(build("user.hot", user, {{"pt.hot", pt1}}, 1), build("pt.hot", pt1, {}, 1)), "User"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 2);
    std::string pt2 = pt1;
    pt2.replace(pt2.find("+ 1"), 3, "+ 5");
    ASSERT_NO_FATAL_FAILURE(expect_stale(s, build("pt.hot", pt2, {}, 2), "user"));
}

// A struct of an import of an import. "num_user.hot" imports "num_fn.hot", which imports "num.hot"
// with the struct. Each importer copies the struct, so "num_user" depends on "num.hot" too.
const char* const kNumPt = "struct Pt {\n    public int v = 3;\n}\n";
const char* const kNumFn = "using \"num.hot\";\nint Twice(Pt p) { return p.v * 2; }\n";
const char* const kNumUser = R"(
using "Actor.h";
using "num_fn.hot";
class NumUser : Actor {
    public Pt p;
    public int g = 0;
    public override void Tick(float dt) { this.g = Twice(this.p); }
}
)";

// A new field of the struct changes the layout that "Twice" reads. The unit "num_fn" keeps its
// own text, but the live user copied the old struct: the batch without the user is rejected.
TEST_P(FamilyTests, StructChangeOfAnImportOfAnImportNeedsTheImporterInTheBatch)
{
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("num_user.hot", kNumUser, {{"num_fn.hot", kNumFn}, {"num.hot", kNumPt}}, 1));
    first.push_back(build("num_fn.hot", kNumFn, {{"num.hot", kNumPt}}, 1));
    first.push_back(build("num.hot", kNumPt, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "NumUser"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 6);
    std::string pt2 = kNumPt;
    pt2.replace(pt2.find("int v"), 5, "int w = 0;\n    public int v");
    std::vector<hot::LoadResult> batch;
    batch.push_back(build("num.hot", pt2, {}, 2));
    batch.push_back(build("num_fn.hot", kNumFn, {{"num.hot", pt2}}, 2));
    for (const hot::LoadResult& r : batch)
        ASSERT_TRUE(r) << r.error;
    const hot::ReloadResult stale = s.loader.request_reload(std::move(batch));
    EXPECT_EQ(stale.status, hot::ReloadStatus::Failed);
    EXPECT_EQ(stale.reason, hot::ReloadReason::DependentsStale) << stale.error;
    EXPECT_EQ(stale.units, std::vector<std::string>{"num_user"});
    EXPECT_FALSE(s.loader.reload_pending());
    EXPECT_EQ(*fld<int>(s, "g"), 6);
}

// The stale rule of the importers (include/hot/iface_compat.h). The unit "u.hot" has a free function and
// a class. The unit "i.hot" imports it and calls the free function. The units "k.hot" and "k2.hot" have
// a child class of the class of "u.hot".
const char* const kRuleU = R"(
using "Actor.h";
int twice(int v) { return v * 2; }
class Base : Actor {
    public int x = 1;
    public Base() { }
    public int Get() { return this.x; }
}
)";

const char* const kRuleI = R"(
using "Actor.h";
using "u.hot";
class User : Actor {
    public int g = 0;
    public Base h;
    public override void Tick(float dt) {
        Base b = this.h;
        if (b == null) {
            b = new Base();
            this.h = b;
        }
        b.Move(Vec3(1.0f, 0.0f, 0.0f));
        this.g = twice(this.g + 1) + b.Get() * 0;
    }
}
)";

const char* const kRuleK = "using \"Actor.h\";\nusing \"u.hot\";\nclass Kid : Base { public int k = 5; }\n";
const char* const kRuleK2 = "using \"Actor.h\";\nusing \"u.hot\";\nclass Kid2 : Base { public int k2 = 6; }\n";

// "u.hot" with a new non-virtual method and a new free function: a pure addition.
std::string rule_u_with(const char* in_class, const char* free_fn)
{
    std::string t = kRuleU;
    t.replace(t.find("    public int Get()"), 0, std::string("    ") + in_class + "\n");
    t += std::string(free_fn) + "\n";
    return t;
}

// Sets HOT_STRICT_IFACE for the scope of a test.
struct StrictEnv
{
    explicit StrictEnv(bool on)
    {
        if (on)
            test_support::set_env("HOT_STRICT_IFACE", "1");
        else
            test_support::unset_env("HOT_STRICT_IFACE"); // the test needs the new rule, also when the shell sets the switch
    }
    ~StrictEnv() { test_support::unset_env("HOT_STRICT_IFACE"); }
};

// The batch "u" alone must fail with DependentsStale for the units "expect".
void expect_alone_stale(Session& s, hot::LoadResult r, std::vector<std::string> expect)
{
    ASSERT_TRUE(r) << r.error;
    std::vector<hot::LoadResult> alone;
    alone.push_back(std::move(r));
    const hot::ReloadResult res = s.loader.request_reload(std::move(alone));
    EXPECT_EQ(res.status, hot::ReloadStatus::Failed);
    EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << res.error;
    EXPECT_EQ(res.units, expect);
    EXPECT_FALSE(s.loader.reload_pending());
}

// Case 1 and the sibling: a new method of the unit. The importer stays. Each child class in another
// unit is stale, also a sibling in a third unit: the classes of a family share one slot numbering.
TEST_P(FamilyTests, NewMethodKeepsTheImporterAndStalesEachChild)
{
    StrictEnv env(false);
    const std::string u2 = rule_u_with("public int Extra() { return this.x + 40; }", "");
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("i.hot", kRuleI, {{"u.hot", kRuleU}}, 1));
    first.push_back(build("k.hot", kRuleK, {{"u.hot", kRuleU}}, 1));
    first.push_back(build("k2.hot", kRuleK2, {{"u.hot", kRuleU}}, 1));
    first.push_back(build("u.hot", kRuleU, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 2);
    const hot::ClassRecord* user = s.inst.shell->cls;
    ASSERT_NO_FATAL_FAILURE(expect_alone_stale(s, build("u.hot", u2, {}, 2), {"k", "k2"}));
    // The sibling in the third unit is stale when only one child is in the batch.
    std::vector<hot::LoadResult> one_kid;
    one_kid.push_back(build("u.hot", u2, {}, 3));
    one_kid.push_back(build("k.hot", kRuleK, {{"u.hot", u2}}, 3));
    for (const hot::LoadResult& r : one_kid)
        ASSERT_TRUE(r) << r.error;
    const hot::ReloadResult res = s.loader.request_reload(std::move(one_kid));
    EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << res.error;
    EXPECT_EQ(res.units, std::vector<std::string>{"k2"});
    // Both children in the batch: the commit works and the importer keeps its code and its state.
    std::vector<hot::LoadResult> kids;
    kids.push_back(build("u.hot", u2, {}, 4));
    kids.push_back(build("k.hot", kRuleK, {{"u.hot", u2}}, 4));
    kids.push_back(build("k2.hot", kRuleK2, {{"u.hot", u2}}, 4));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(kids)));
    s.world.Tick(kDt);
    EXPECT_EQ(s.inst.shell->cls, user);
    EXPECT_EQ(user->generation, 1u) << "the importer is not in the batch";
    EXPECT_EQ(*fld<int>(s, "g"), 14); // the ticks of the commit frame and of the next frame: 2, 6, 14
    const hot::ClassEntry* kid = s.loader.find("Kid");
    ASSERT_NE(kid, nullptr);
    EXPECT_NE(kid->record->super, nullptr);
}

// The negative proof of case 1: with HOT_STRICT_IFACE=1 each importer is stale after the new method.
TEST_P(FamilyTests, StrictSwitchKeepsTheWholeHashRuleForANewMethod)
{
    StrictEnv env(true);
    const std::string u2 = rule_u_with("public int Extra() { return this.x + 40; }", "");
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("i.hot", kRuleI, {{"u.hot", kRuleU}}, 1));
    first.push_back(build("k.hot", kRuleK, {{"u.hot", kRuleU}}, 1));
    first.push_back(build("u.hot", kRuleU, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    ASSERT_NO_FATAL_FAILURE(expect_alone_stale(s, build("u.hot", u2, {}, 2), {"i", "k"}));
}

// Case 3: a new overload of a function that the importer calls. The importer is stale.
TEST_P(FamilyTests, NewOverloadOfACalledFunctionStalesTheImporter)
{
    StrictEnv env(false);
    const std::string u2 = rule_u_with("", "int twice(int v, int w) { return v + w; }");
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("i.hot", kRuleI, {{"u.hot", kRuleU}}, 1));
    first.push_back(build("u.hot", kRuleU, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    ASSERT_NO_FATAL_FAILURE(expect_alone_stale(s, build("u.hot", u2, {}, 2), {"i"}));
}

// Case 4: a new script method with the name of a native method of the base class that the importer
// calls. A call can bind to the new method, so the importer is stale.
TEST_P(FamilyTests, NewMethodNamedLikeANativeBaseMethodStalesTheImporter)
{
    StrictEnv env(false);
    const std::string u2 = rule_u_with("public void Move(int n) { this.x = n; }", "");
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("i.hot", kRuleI, {{"u.hot", kRuleU}}, 1));
    first.push_back(build("u.hot", kRuleU, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    ASSERT_NO_FATAL_FAILURE(expect_alone_stale(s, build("u.hot", u2, {}, 2), {"i"}));
}

// Case 5: a changed struct. Each importer copies the struct, so the importer is stale.
TEST_P(FamilyTests, StructChangeOfTheUnitStalesTheImporterByTheShape)
{
    StrictEnv env(false);
    const std::string pt1 = "struct Pt {\n    public int v = 1;\n    public int Get() { return this.v + 1; }\n}\n";
    const std::string user = "using \"Actor.h\";\nusing \"pt.hot\";\nclass User : Actor {\n    public Pt p;\n    public int g = 0;\n"
                             "    public override void Tick(float dt) { this.g = this.p.Get(); }\n}\n";
    Session s;
    ASSERT_NO_FATAL_FAILURE(
        start(s, batch_of(build("user.hot", user, {{"pt.hot", pt1}}, 1), build("pt.hot", pt1, {}, 1)), "User"));
    std::string pt2 = pt1;
    pt2.replace(pt2.find("+ 1"), 3, "+ 5");
    ASSERT_NO_FATAL_FAILURE(expect_alone_stale(s, build("pt.hot", pt2, {}, 2), {"user"}));
}

// Case 6: "i.hot" imports "m.hot", and "m.hot" has a struct with a body that calls "a" of "u.hot".
// A new overload of "a" makes the importer stale: it copies the struct body of "m.hot".
TEST_P(FamilyTests, StructBodyOfAnImportThatCallsTheUnitStalesTheImporter)
{
    StrictEnv env(false);
    const std::string u1 = "int a(int v) { return v + 1; }\n";
    const std::string u2 = u1 + "int a(int v, int w) { return v + w; }\n";
    const std::string m = "using \"u.hot\";\nstruct S {\n    public int v = 1;\n    public int G() { return a(this.v); }\n}\n";
    const std::string i = "using \"Actor.h\";\nusing \"m.hot\";\nusing \"u.hot\";\nclass User : Actor {\n    public S s;\n    public int g = 0;\n"
                          "    public override void Tick(float dt) { this.g = this.s.G(); }\n}\n";
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("i.hot", i, {{"m.hot", m}, {"u.hot", u1}}, 1));
    first.push_back(build("m.hot", m, {{"u.hot", u1}}, 1));
    first.push_back(build("u.hot", u1, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 2);
    ASSERT_NO_FATAL_FAILURE(expect_alone_stale(s, build("u.hot", u2, {}, 2), {"i", "m"}));
}

// An importer of two units that both change in one batch. Each unit gets a new overload of its
// function. The importer is stale when it names the function of one of the units, and it stays
// when it names none of them.
void check_two_changed_imports(FamilyTests& t, Session& s, bool use_x, bool use_y)
{
    const std::string x1 = "int tx(int v) { return v + 1; }\n";
    const std::string y1 = "int ty(int v) { return v + 2; }\n";
    const std::string x2 = x1 + "int tx(int v, int w) { return v + w; }\n";
    const std::string y2 = y1 + "int ty(int v, int w) { return v + w; }\n";
    const std::string a = std::string("using \"Actor.h\";\nusing \"x.hot\";\nusing \"y.hot\";\nclass User : Actor {\n    public int g = 0;\n"
                                      "    public override void Tick(float dt) { this.g = ")
        + (use_x ? "tx(1)" : "0") + " + " + (use_y ? "ty(1)" : "0") + "; }\n}\n";
    std::vector<hot::LoadResult> first;
    first.push_back(t.build("a.hot", a, {{"x.hot", x1}, {"y.hot", y1}}, 1));
    first.push_back(t.build("x.hot", x1, {}, 1));
    first.push_back(t.build("y.hot", y1, {}, 1));
    ASSERT_NO_FATAL_FAILURE(t.start(s, std::move(first), "User"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), (use_x ? 2 : 0) + (use_y ? 3 : 0));
    const hot::ClassRecord* user = s.inst.shell->cls;
    std::vector<hot::LoadResult> batch;
    batch.push_back(t.build("x.hot", x2, {}, 2));
    batch.push_back(t.build("y.hot", y2, {}, 2));
    if (use_x || use_y)
    {
        for (const hot::LoadResult& r : batch)
            ASSERT_TRUE(r) << r.error;
        const hot::ReloadResult res = s.loader.request_reload(std::move(batch));
        EXPECT_EQ(res.status, hot::ReloadStatus::Failed);
        EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << res.error;
        EXPECT_EQ(res.units, std::vector<std::string>{"a"});
        EXPECT_FALSE(s.loader.reload_pending());
    }
    else
    {
        ASSERT_NO_FATAL_FAILURE(t.reload(s, std::move(batch)));
        s.world.Tick(kDt);
        EXPECT_EQ(s.inst.shell->cls, user);
        EXPECT_EQ(user->generation, 1u) << "the importer is not in the batch";
        EXPECT_EQ(*fld<int>(s, "g"), 0);
    }
}

TEST_P(FamilyTests, TwoChangedImportsFirstUnusedSecondUsedStalesTheImporter)
{
    StrictEnv env(false);
    Session s;
    check_two_changed_imports(*this, s, false, true);
}

TEST_P(FamilyTests, TwoChangedImportsFirstUsedSecondUnusedStalesTheImporter)
{
    StrictEnv env(false);
    Session s;
    check_two_changed_imports(*this, s, true, false);
}

TEST_P(FamilyTests, TwoChangedImportsNeitherUsedKeepsTheImporter)
{
    StrictEnv env(false);
    Session s;
    check_two_changed_imports(*this, s, false, false);
}

// HOT-185: "u.hot" and "w.hot" do not import each other. The slot state keeps the lines of the two
// units, so a later generation of "u.hot" keeps its slot numbers. "i.hot" is not in the reloads: its
// code calls "a" and "b" by the slot numbers of generation 1.
TEST_P(FamilyTests, IndependentUnitsKeepTheirSlotsOverSignatureChangeAndReorder)
{
    StrictEnv env(false);
    const std::string head = "using \"Actor.h\";\nclass Base : Actor {\n";
    const std::string a = "    public int a() { return 1; }\n";
    const std::string b = "    public int b() { return 2; }\n";
    const std::string u1 = head + a + b + "    public int c() { return 3; }\n}\n";
    const std::string u2 = head + "    public int c(int v) { return v; }\n" + b + a + "}\n";
    const std::string w = "using \"Actor.h\";\nclass Other : Actor {\n    public int z() { return 7; }\n}\n";
    const std::string i = "using \"Actor.h\";\nusing \"u.hot\";\nclass User : Actor {\n    public Base h;\n    public int g = 0;\n"
                          "    public override void Tick(float dt) {\n        if (this.h == null) this.h = new Base();\n"
                          "        this.g = this.h.a() * 10 + this.h.b();\n    }\n}\n";
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("i.hot", i, {{"u.hot", u1}}, 1));
    first.push_back(build("u.hot", u1, {}, 1));
    first.push_back(build("w.hot", w, {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 12);
    ASSERT_NO_FATAL_FAILURE(reload(s, batch_of(build("u.hot", u2, {}, 2), build("w.hot", w, {}, 2))));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 12);
}

// HOT-185: "u1.hot" and "u2.hot" share the parent of "p.hot". The caller imports only "p.hot". A new
// method of "u1.hot" keeps the slot number of "a".
TEST_P(FamilyTests, ChildUnitReloadKeepsTheSlotsOfTheSharedParent)
{
    StrictEnv env(false);
    const std::string p = "using \"Actor.h\";\nclass P : Actor {\n    public int a() { return 1; }\n}\n";
    const std::string c1 = "using \"p.hot\";\nclass C1 : P {\n    public int b() { return 2; }\n}\n";
    const std::string c1v2 = "using \"p.hot\";\nclass C1 : P {\n    public int d() { return 4; }\n    public int b() { return 2; }\n}\n";
    const std::string c2 = "using \"p.hot\";\nclass C2 : P {\n    public int c() { return 3; }\n}\n";
    const std::string i = "using \"Actor.h\";\nusing \"p.hot\";\nclass User : Actor {\n    public P h;\n    public int g = 0;\n"
                          "    public override void Tick(float dt) {\n        if (this.h == null) this.h = new P();\n"
                          "        this.g = this.h.a();\n    }\n}\n";
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("p.hot", p, {}, 1));
    first.push_back(build("u1.hot", c1, {{"p.hot", p}}, 1));
    first.push_back(build("u2.hot", c2, {{"p.hot", p}}, 1));
    first.push_back(build("i.hot", i, {{"p.hot", p}}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 1);
    std::vector<hot::LoadResult> child;
    child.push_back(build("u1.hot", c1v2, {{"p.hot", p}}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(child)));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 1);
}

// HOT-203: two units that do not import each other see different classes of one family. They must
// give the same slot numbers.
TEST_P(FamilyTests, IndependentUnitsOfOneFamilyAgreeOnNewSlots)
{
    StrictEnv env(false);
    const std::string base1 = "using \"Actor.h\";\nclass Base : Actor {\n    public int a() { return 1; }\n}\n";
    const std::string base2 = "using \"Actor.h\";\nclass Base : Actor {\n    public int a() { return this.b() * 10; }\n"
                              "    public int b() { return 2; }\n}\n";
    const std::string head = "using \"base.hot\";\nusing \"Actor.h\";\nclass Kid : Base {\n    public int x() { return 5; }\n";
    const std::string kid1 = head + "}\n";
    const std::string kid2 = head + "    public int y() { return this.b(); }\n}\n";
    auto user = [](const char* call)
    {
        return std::string("using \"Actor.h\";\nusing \"kid.hot\";\nclass User : Actor {\n    public Kid h;\n    public int g = 0;\n"
                           "    public override void Tick(float dt) {\n        if (this.h == null) this.h = new Kid();\n"
                           "        this.g = ")
            + call + ";\n    }\n}\n";
    };
    const std::string i1 = user("this.h.a() + this.h.x()");
    const std::string i2 = user("this.h.a() + this.h.y() + this.h.x()");
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("base.hot", base1, {}, 1));
    first.push_back(build("kid.hot", kid1, {{"base.hot", base1}}, 1));
    first.push_back(build("i.hot", i1, {{"kid.hot", kid1}, {"base.hot", base1}}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 6);
    std::vector<hot::LoadResult> next;
    next.push_back(build("base.hot", base2, {}, 2));
    next.push_back(build("kid.hot", kid2, {{"base.hot", base2}}, 2));
    next.push_back(build("i.hot", i2, {{"kid.hot", kid2}, {"base.hot", base2}}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(next)));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 27);
}

// HOT-203: a chain of three units. "Base" has more methods than one slot block (16). Each class gets
// one new method in one batch. "User" calls an old and a new method of each class on a "Grand".
TEST_P(FamilyTests, AGrandchildAndALargeBaseAgreeOnSlots)
{
    StrictEnv env(false);
    std::string methods;
    for (int i = 0; i < 17; ++i)
        methods += "    public int m" + std::to_string(i) + "() { return " + std::to_string(i) + "; }\n";
    const std::string base1 = "using \"Actor.h\";\nclass Base : Actor {\n" + methods + "}\n";
    const std::string base2 = "using \"Actor.h\";\nclass Base : Actor {\n" + methods + "    public int nb() { return 100; }\n}\n";
    const std::string kidHead = "using \"base.hot\";\nusing \"Actor.h\";\nclass Kid : Base {\n    public int k() { return 200; }\n";
    const std::string kid1 = kidHead + "}\n";
    const std::string kid2 = kidHead + "    public int nk() { return 300; }\n}\n";
    const std::string grandHead = "using \"kid.hot\";\nusing \"Actor.h\";\nclass Grand : Kid {\n    public int g1() { return 400; }\n";
    const std::string grand1 = grandHead + "}\n";
    const std::string grand2 = grandHead + "    public int ng() { return 500; }\n}\n";
    auto user = [](const char* call)
    {
        return std::string("using \"Actor.h\";\nusing \"grand.hot\";\nclass User : Actor {\n    public Grand h;\n    public int g = 0;\n"
                           "    public override void Tick(float dt) {\n        if (this.h == null) this.h = new Grand();\n"
                           "        this.g = ")
            + call + ";\n    }\n}\n";
    };
    const std::string i1 = user("this.h.m16() + this.h.k() + this.h.g1()");
    const std::string i2 = user("this.h.m16() + this.h.nb() + this.h.k() + this.h.nk() + this.h.g1() + this.h.ng()");
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("base.hot", base1, {}, 1));
    first.push_back(build("kid.hot", kid1, {{"base.hot", base1}}, 1));
    first.push_back(build("grand.hot", grand1, {{"kid.hot", kid1}, {"base.hot", base1}}, 1));
    first.push_back(build("i.hot", i1, {{"grand.hot", grand1}, {"kid.hot", kid1}, {"base.hot", base1}}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "User"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 616);
    std::vector<hot::LoadResult> next;
    next.push_back(build("base.hot", base2, {}, 2));
    next.push_back(build("kid.hot", kid2, {{"base.hot", base2}}, 2));
    next.push_back(build("grand.hot", grand2, {{"kid.hot", kid2}, {"base.hot", base2}}, 2));
    next.push_back(build("i.hot", i2, {{"grand.hot", grand2}, {"kid.hot", kid2}, {"base.hot", base2}}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(next)));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 1516);
}

// The merge rules of the slot state (slots_merge).
TEST(SlotsMerge, AFreshLoadKeepsTheChildOfAnotherUnit)
{
    EXPECT_EQ(hot::slots_merge("P::a 1\nC1::x 1\n", "", "P::a 1\nC2::y 1\n"), "P::a 1\nC1::x 1\nC2::y 1\n");
}

TEST(SlotsMerge, TwoWritersWithOneBaseKeepAllLines)
{
    const std::string base = "P::a 1\nP::b 1\n";
    const std::string one = hot::slots_merge(base, base, "P::a 1\nP::b 1\nC1::x 2\n");
    EXPECT_EQ(hot::slots_merge(one, base, "P::a 1\nP::b 1\nC2::y 2\n"), "P::a 1\nP::b 1\nC1::x 2\nC2::y 2\n");
}

TEST(SlotsMerge, TheSameGenerationCanReorderAndDropLines)
{
    const std::string base = "P::a 1\nP::b 2\nP::c 2\n", next = "P::a 1\nP::c 2\nP::b 2\n";
    EXPECT_EQ(hot::slots_merge(base, base, next), next);
    EXPECT_EQ(hot::slots_merge(base + "P::tmp 2\n", base + "P::tmp 2\n", base), base);
}

TEST(SlotsMerge, AFreshLoadDropsTheOldLinesOfItsClasses)
{
    const std::string next = "P::a 1\nP::b 1\n";
    EXPECT_EQ(hot::slots_merge("P::a 1\nP::old 2\nP::b 1\nsig P::old void()\n", "", next), next);
    // Another class of the same namespace keeps its lines.
    EXPECT_EQ(hot::slots_merge("n::C1::x 1\n", "", "n::C2::y 1\n"), "n::C1::x 1\nn::C2::y 1\n");
}

TEST(SlotsMerge, TheSigLinesOfAnotherUnitStay)
{
    const std::string state = "P::a 1\nsig P::a int()\n";
    EXPECT_EQ(hot::slots_merge(state, state, "P::a 1\n"), state); // an importer of the owner
    const std::string player = "game::Player::f 1\nsig game::Player::f int()\n";
    EXPECT_EQ(hot::slots_merge(player, "", "Other::z 1\n"), "game::Player::f 1\nOther::z 1\nsig game::Player::f int()\n");
}

std::string kind_name(const ::testing::TestParamInfo<hot::BackendKind>& info)
{
    return info.param == hot::BackendKind::Jit ? "Jit" : "ClangFiles";
}

// A user attribute struct of a library unit (design 15). The importer keeps the constant of its
// use. A layout change of the struct changes the interface of the library: the library alone is
// rejected, and the batch with the importer makes the constant again.
const char* kAttrLib1 = "struct Info : Attribute { public int Order; }\n";
const char* kAttrLib2 = "struct Info : Attribute { public std.string Name = \"n\"; public int Order; }\n";
const char* kAttrUser = "using \"alib.hot\";\nusing \"Actor.h\";\n"
                        "[Info(Order = 4)] class Holder : Actor {\n"
                        "    public int order = 0;\n"
                        "    public override void Tick(float dt) { Info i = typeof(Holder).Get<Info>(); order = i.Order; }\n"
                        "}\n";

TEST_P(FamilyTests, AttributeStructLayoutChangeInALibraryUnit)
{
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("auser.hot", kAttrUser, {{"alib.hot", kAttrLib1}}, 1), build("alib.hot", kAttrLib1, {}, 1)),
        "Holder"));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "order"), 4);

    std::vector<hot::LoadResult> alone;
    alone.push_back(build("alib.hot", kAttrLib2, {}, 2));
    const hot::ReloadResult stale = s.loader.request_reload(std::move(alone));
    EXPECT_EQ(stale.status, hot::ReloadStatus::Failed);
    EXPECT_EQ(stale.reason, hot::ReloadReason::DependentsStale) << stale.error;

    ASSERT_NO_FATAL_FAILURE(reload(s,
        batch_of(build("alib.hot", kAttrLib2, {}, 3), build("auser.hot", kAttrUser, {{"alib.hot", kAttrLib2}}, 3))));
    *fld<int>(s, "order") = 0;
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "order"), 4);
}

// HOT-159: "Value<Gem>" of a class of another unit. The importer holds a field (hot::CellValue), a
// field with "new", a local and an "in Value<Gem>" parameter. The owner unit builds each object in
// the memory of the importer (CtorEntry::make_at).
const char* const kGemLib1 = R"(
using "RefPtr.h";
[native, handle("RefPtr<{T}>"), weak_handle("WeakRef<{T}>"), raw_pointer("Get")] class RefBase;
class Gem : RefBase {
    public int n = 2;
    public Gem() { }
    public Gem(int n0) { n = n0; }
    public int Worth() { return n; }
}
)";

// A reload of the owner unit: a new field and a new body. The objects keep their addresses.
const char* const kGemLib2 = R"(
using "RefPtr.h";
[native, handle("RefPtr<{T}>"), weak_handle("WeakRef<{T}>"), raw_pointer("Get")] class RefBase;
class Gem : RefBase {
    public int extra = 100;
    public int n = 2;
    public Gem() { }
    public Gem(int n0) { n = n0; }
    public int Worth() { return n + extra; }
}
)";

const char* const kGemUser = R"(
using "Actor.h";
using "RefPtr.h";
using "gem.hot";
class Keeper : Actor {
    public Value<Gem> gem;
    public Value<Gem> big = new Gem(5);
    public int a;
    public int b;
    public int c;
    public int Read(in Value<Gem> g) { return g.Worth(); }
    public override void Tick(float dt) {
        Value<Gem> loc = new Gem(3);
        gem.n = gem.n + 1;
        a = Read(gem);
        b = Read(big);
        c = Read(loc);
    }
}
)";

TEST_P(FamilyTests, ValueObjectOfAnImportedClassSurvivesTheReloadOfItsUnit)
{
    const int liveBefore = RefBase::live;
    {
        Session s;
        ASSERT_NO_FATAL_FAILURE(start(s,
            batch_of(build("gem.hot", kGemLib1, {}, 1), build("keeper.hot", kGemUser, {{"gem.hot", kGemLib1}}, 1)),
            "Keeper"));
        auto object = [&]() -> RefBase*
        {
            auto* sb = static_cast<hot::ShellBase*>(s.inst.shell);
            const hot::FieldInfo* f = hot::find_field(sb->cls, "gem");
            return f ? *reinterpret_cast<RefBase**>(static_cast<char*>(sb->state) + f->offset) : nullptr;
        };
        s.world.Tick(kDt);
        EXPECT_EQ(*fld<int>(s, "a"), 3);
        EXPECT_EQ(*fld<int>(s, "b"), 5);
        EXPECT_EQ(*fld<int>(s, "c"), 3);
        EXPECT_EQ(RefBase::live, liveBefore + 2); // the local is gone, the two fields stay
        RefBase* before = object();
        ASSERT_NE(before, nullptr);
        EXPECT_EQ(before->Refs(), 0);

        hot::LoadResult lib2 = build("gem.hot", kGemLib2, {}, 2);
        ASSERT_TRUE(lib2) << lib2.error;
        std::vector<hot::LoadResult> one;
        one.push_back(std::move(lib2));
        ASSERT_NO_FATAL_FAILURE(reload(s, std::move(one)));
        EXPECT_EQ(object(), before);
        s.world.Tick(kDt);
        EXPECT_EQ(*fld<int>(s, "a"), 105); // the object keeps its n (two more ticks: 5) and gets the new field
        EXPECT_EQ(*fld<int>(s, "b"), 105);
        EXPECT_EQ(*fld<int>(s, "c"), 103);
        EXPECT_EQ(RefBase::live, liveBefore + 2);
    }
    EXPECT_EQ(RefBase::live, liveBefore);
}

// A body edit that adds a write changes the alias answer of a caller two units away (HOT-174).
const char* const kAliasB = R"(
using <string>;
using <vector>;
class Store {
    public static std.vector<std.string> names;
    public static void G() { }
}
class Other { }
)";

const char* const kAliasA = R"(
using <vector>;
using "b.hot";
class Mid {
    public static void Do() {
        Store.G();
        var v = std.vector<int>();
        v.clear();
    }
}
)";

const char* const kAliasC = R"(
using "Actor.h";
using <string>;
using <vector>;
using "a.hot";
using "b.hot";
class Top : Actor {
    public int g = 0;
    public override void Tick(float dt) {
        if (Store.names.size() == 0) Store.names.push_back("a name that is too long for the small buffer");
        this.Probe(Store.names[0]);
    }
    private void Probe(std.string s) {
        Mid.Do();
        this.g = int(s.size());
    }
}
)";

// A change of the field that a "ref" return gives changes the alias answer of the importer (HOT-179).
const char* const kRefRetB = R"(
using <string>;
using <vector>;
class Store {
    public static std.vector<std.string> names;
    public static std.vector<std.string> spare;
    public static ref std.vector<std.string> Names() { return names; }
}
)";

const char* const kRefRetC = R"(
using "Actor.h";
using <string>;
using <vector>;
using "b.hot";
class Top : Actor {
    public int g = 0;
    public override void Tick(float dt) { this.Probe("a name that is too long for the small buffer"); }
    private void Probe(std.string s) {
        Store.Names().clear();
        this.g = int(s.size());
    }
}
)";

TEST_P(FamilyTests, ChangedRefReturnFieldStalesTheImporter)
{
    StrictEnv env(false);
    auto b = [&](const std::string& text, uint32_t gen) { return build("b.hot", text, {}, gen); };
    auto edit = [](const char* from, const char* to)
    {
        std::string t = kRefRetB;
        t.replace(t.find(from), std::string(from).size(), to);
        return t;
    };
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("c.hot", kRefRetC, {{"b.hot", kRefRetB}}, 1));
    first.push_back(b(kRefRetB, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Top"));

    // The same facts: no importer is stale.
    std::vector<hot::LoadResult> one;
    one.push_back(b(edit("{ return names; }", "{ int unused = 1; return names; }"), 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(one)));

    const std::string other = edit("{ return names; }", "{ return spare; }");
    std::vector<hot::LoadResult> alone;
    alone.push_back(b(other, 3));
    ASSERT_TRUE(alone[0]) << alone[0].error;
    const hot::ReloadResult res = s.loader.request_reload(std::move(alone));
    EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << res.error;
    EXPECT_NE(std::find(res.units.begin(), res.units.end(), "c"), res.units.end());
}

// "next.Poke()" on a field of a script class of an import: a new write in Poke and a change of Poke to
// virtual change the alias answer of the caller (HOT-178).
const char* const kPokeB = R"(
using <string>;
class Holder {
    public std.string name;
    public void Poke() { }
}
)";

const char* const kPokeC = R"(
using "Actor.h";
using <string>;
using "b.hot";
class Top : Actor {
    public int g = 0;
    public Holder next;
    public override void Tick(float dt) {
        if (g == 0) { next = new Holder(); next.name = "a name that is too long for the small buffer"; }
        this.Probe(next.name);
    }
    private void Probe(std.string s) {
        next.Poke();
        this.g = int(s.size());
    }
}
)";

TEST_P(FamilyTests, ChangedFieldCallTargetStalesTheCaller)
{
    StrictEnv env(false);
    auto b = [&](const std::string& text, uint32_t gen) { return build("b.hot", text, {}, gen); };
    auto edit = [](const char* from, const char* to)
    {
        std::string t = kPokeB;
        t.replace(t.find(from), std::string(from).size(), to);
        return t;
    };
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("c.hot", kPokeC, {{"b.hot", kPokeB}}, 1));
    first.push_back(b(kPokeB, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Top"));

    // The same facts: no importer is stale.
    std::vector<hot::LoadResult> one;
    one.push_back(b(edit("Poke() { }", "Poke() { int unused = 1; }"), 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(one)));

    uint32_t gen = 3;
    // A new write in Poke, Poke made virtual, a native base of Holder.
    const std::pair<const char*, const char*> edits[] = {{"Poke() { }", "Poke() { name = \"\"; }"},
        {"void Poke() { }", "virtual void Poke() { }"},
        {"using <string>;\nclass Holder {", "using \"Actor.h\";\nusing <string>;\nclass Holder : Actor {"}};
    for (const auto& [from, to] : edits)
    {
        std::vector<hot::LoadResult> alone;
        alone.push_back(b(edit(from, to), gen++));
        ASSERT_TRUE(alone[0]) << alone[0].error;
        const hot::ReloadResult res = s.loader.request_reload(std::move(alone));
        EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << to << res.error;
        EXPECT_NE(std::find(res.units.begin(), res.units.end(), "c"), res.units.end()) << to;
    }
}

TEST_P(FamilyTests, NewAliasingWriteOfAnImportOfAnImportStalesTheCaller)
{
    StrictEnv env(false);
    auto b = [&](const std::string& text, uint32_t gen) { return build("b.hot", text, {}, gen); };
    auto edit = [](const char* from, const char* to)
    {
        std::string t = kAliasB;
        t.replace(t.find(from), std::string(from).size(), to);
        return t;
    };
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("c.hot", kAliasC, {{"a.hot", kAliasA}, {"b.hot", kAliasB}}, 1));
    first.push_back(build("a.hot", kAliasA, {{"b.hot", kAliasB}}, 1));
    first.push_back(b(kAliasB, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Top"));

    // The same facts: no importer is stale.
    const std::string same = edit("G() { }", "G() { int unused = 1; }");
    std::vector<hot::LoadResult> one;
    one.push_back(b(same, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(one)));

    // A new method "clear": "Mid.Do" calls "clear" on a native object, so "c" looked up the name.
    const std::string method = edit("class Other { }", "class Other { public void clear() { } }");
    std::vector<hot::LoadResult> alone;
    alone.push_back(b(method, 3));
    ASSERT_TRUE(alone[0]) << alone[0].error;
    hot::ReloadResult res = s.loader.request_reload(std::move(alone));
    EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << res.error;
    EXPECT_NE(std::find(res.units.begin(), res.units.end(), "c"), res.units.end());

    const std::string writes = edit("G() { }", "G() { Store.names.clear(); Store.names.push_back(\"x\"); }");
    alone.clear();
    alone.push_back(b(writes, 4));
    ASSERT_TRUE(alone[0]) << alone[0].error;
    res = s.loader.request_reload(std::move(alone));
    EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << res.error;
    EXPECT_NE(std::find(res.units.begin(), res.units.end(), "c"), res.units.end());

    std::vector<hot::LoadResult> batch;
    batch.push_back(b(writes, 5));
    batch.push_back(build("a.hot", kAliasA, {{"b.hot", writes}}, 5));
    batch.push_back(build("c.hot", kAliasC, {{"a.hot", kAliasA}, {"b.hot", writes}}, 5));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(batch)));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "g"), 44); // "G" clears the vector: "c" reads its own copy of the old name
}

// A read only "next.Tick()" needs no copy of a parameter. A virtual "Tick" or a native base of the class makes
// it a write, so an edit of that in the library script makes the importer stale (HOT-171).
const char* const kReadB = R"(
using "Actor.h";
using <string>;
using <vector>;
class Holder { public std.vector<std.string> names; public void Poke() { } }
)";

const char* const kReadA = R"(
using <vector>;
using "b.hot";
class Mid { public Holder next; public void Do() { next.Poke(); } }
)";

// "c" names neither "Holder" nor "Poke": only the closure of "Mid.Do" reaches them.
const char* const kReadC = R"(
using "Actor.h";
using <string>;
using "a.hot";
using "b.hot";
class Top : Actor {
    public int g = 0;
    public Mid mid;
    public override void Tick(float dt) { this.Probe("a name that is too long for the small buffer"); }
    private void Probe(std.string s) { mid.Do(); this.g = 1; }
}
)";

TEST_P(FamilyTests, ClassChainChangeOfAReadOnlyCallStalesTheCaller)
{
    StrictEnv env(false);
    auto b = [&](const std::string& text, uint32_t gen) { return build("b.hot", text, {}, gen); };
    auto edit = [](const char* from, const char* to)
    {
        std::string t = kReadB;
        t.replace(t.find(from), std::string(from).size(), to);
        return t;
    };
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("c.hot", kReadC, {{"a.hot", kReadA}, {"b.hot", kReadB}}, 1));
    first.push_back(build("a.hot", kReadA, {{"b.hot", kReadB}}, 1));
    first.push_back(b(kReadB, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Top"));
    const std::string edits[] = {
        edit("public void Poke() { }", "public virtual void Poke() { }"),
        edit("class Holder {", "class Holder : Actor {"),
    };
    uint32_t gen = 2;
    for (const std::string& text : edits)
    {
        std::vector<hot::LoadResult> alone;
        alone.push_back(b(text, gen++));
        ASSERT_TRUE(alone[0]) << alone[0].error;
        const hot::ReloadResult res = s.loader.request_reload(std::move(alone));
        EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << text << res.error;
        EXPECT_NE(std::find(res.units.begin(), res.units.end(), "c"), res.units.end()) << text;
    }
}

const char* const kFieldB = R"(
using <string>;
struct Info { public std.string name; }
class Base { }
class Derived : Base {
    public int n;
    public void Poke() { }
}
)";

const char* const kFieldC = R"(
using "Actor.h";
using "b.hot";
Base hold;
class Top : Actor {
    public int g = 0;
    public override void Tick(float dt) { this.Probe(Info()); }
    private void Probe(Info s) { hold = null; this.g = 1; }
}
)";

// The alias guard of "c" walks the fields of "Derived" by the handle "Base". A new field of the derived
// class makes "c" stale, also when no name of "c" is new. A body edit of the class does not.
TEST_P(FamilyTests, NewFieldOfADerivedClassStalesTheImporterThatWalkedIt)
{
    StrictEnv env(false);
    auto b = [&](const std::string& text, uint32_t gen) { return build("b.hot", text, {}, gen); };
    auto edit = [](const char* from, const char* to)
    {
        std::string t = kFieldB;
        t.replace(t.find(from), std::string(from).size(), to);
        return t;
    };
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("c.hot", kFieldC, {{"b.hot", kFieldB}}, 1));
    first.push_back(b(kFieldB, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Top"));

    std::vector<hot::LoadResult> one;
    one.push_back(b(edit("Poke() { }", "Poke() { int unused = 1; }"), 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(one)));

    std::vector<hot::LoadResult> alone;
    alone.push_back(b(edit("public int n;", "public int n;\n    public Info keep;"), 3));
    ASSERT_TRUE(alone[0]) << alone[0].error;
    const hot::ReloadResult res = s.loader.request_reload(std::move(alone));
    EXPECT_EQ(res.reason, hot::ReloadReason::DependentsStale) << res.error;
    EXPECT_NE(std::find(res.units.begin(), res.units.end(), "c"), res.units.end());
}

// HOT-177: a type change of a static field of "B" makes the importer stale. The entry key of a static
// field is "B__v" and an importer names "B" and "v".
struct StaticFieldCase
{
    const char* label;
    const char* b_from;
    const char* b_to;
    const char* c_use;
    const char* pre_from = ""; // module variable text, outside of the class
    const char* pre_to = "";
    bool stale = true; // false: the edit keeps the importer fresh
};

TEST_P(FamilyTests, StaticFieldChangesStaleTheImporter)
{
    auto static_field_case = [&](const StaticFieldCase& k)
    {
        StrictEnv env(false);
        auto b = [&](const std::string& text, uint32_t gen) { return build("b.hot", text, {}, gen); };
        const std::string b_text = std::string("using <string>;\n") + k.pre_from + "class B {\n    " + k.b_from + "\n}\n";
        const std::string b_new = std::string("using <string>;\n") + k.pre_to + "class B {\n    " + k.b_to + "\n}\n";
        const std::string c_text = std::string("using \"Actor.h\";\nusing <string>;\nusing \"b.hot\";\n") +
            "class Top : Actor {\n    public int g = 0;\n    public override void Tick(float dt) { this.Use(); }\n" +
            "    private void Use() { " + k.c_use + " }\n}\n";
        Session s;
        std::vector<hot::LoadResult> first;
        first.push_back(build("c.hot", c_text, {{"b.hot", b_text}}, 1));
        first.push_back(b(b_text, 1));
        ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Top")) << k.label;
        std::vector<hot::LoadResult> alone;
        alone.push_back(b(b_new, 2));
        ASSERT_TRUE(alone[0]) << k.label << alone[0].error;
        const hot::ReloadResult res = s.loader.request_reload(std::move(alone));
        EXPECT_EQ(res.reason == hot::ReloadReason::DependentsStale, k.stale) << k.label << res.error;
        EXPECT_EQ(std::find(res.units.begin(), res.units.end(), "c") != res.units.end(), k.stale) << k.label;
    };
    const StaticFieldCase cases[] = {
        {"type, read", "public static int v;", "public static std.string v;", "this.g = int(B.v);"},
        {"type, write", "public static int v;", "public static std.string v;", "B.v = 1; this.g = 1;"},
        {"removed", "public static int v;\n    public static int w;", "public static int w;", "this.g = int(B.v);"},
        {"auto property", "public static int v { get; set; }", "public static std.string v { get; set; }",
            "this.g = int(B.v);"},
        {"module variable", "public int unused;", "public int unused;", "this.g = int(v);", "int v;\n",
            "std.string v;\n"},
        {"constant type", "public static const int X = 1;", "public static const long X = 1;", "this.g = int(B.X);"},
        {"constant value", "public static const int X = 1;", "public static const int X = 2;", "this.g = int(B.X);"},
        {"unrelated body", "public static int v;\n    public static void F() { }",
            "public static int v;\n    public static void F() { int unused = 1; }", "this.g = int(B.v);", "", "", false},
        {"unrelated private static", "public static int v;", "public static int v;\n    private static int p;",
            "this.g = int(B.v);", "", "", false},
        {"unrelated public static", "public static int v;", "public static int v;\n    public static int w;",
            "this.g = int(B.v);", "", "", false},
    };
    for (const StaticFieldCase& k : cases)
        static_field_case(k);
}

// A new field initializer makes an object of an imported class that the batch also changes. The object
// has the new layout from the start. Run the test under ASan.
TEST_P(FamilyTests, InitializerObjectOfAnImportedClassHasTheNewLayout)
{
    const std::string toy1 =
        "class Toy { public int id = 7; public int Len() { return this.id; }\n"
        "    public void Set() { } }\n";
    const std::string toy2 =
        "using <string>;\n"
        "class Toy { public int id = 7;\n"
        "    public std.string name = \"a long string that does not fit in small string storage\";\n"
        "    public int Len() { return this.id + (int)this.name.size(); }\n"
        "    public void Set() { this.name = this.name + \"!\"; } }\n";
    const auto keeper = [](bool two)
    {
        std::string s = "using \"Actor.h\";\nusing \"toy.hot\";\nclass Keeper : Actor {\n    public int total = 0;\n";
        if (two)
            s += "    public Toy toy = new Toy();\n"
                 "    public override void Tick(float dt) { this.toy.Set(); this.total = this.toy.Len(); }\n";
        else
            s += "    public override void Tick(float dt) { }\n";
        return s + "}\n";
    };
    Session s;
    std::vector<hot::LoadResult> v1 =
        batch_of(build("toy.hot", toy1, {}, 1), build("keeper.hot", keeper(false), {{"toy.hot", toy1}}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(v1), "Keeper"));
    ASSERT_NO_FATAL_FAILURE(
        reload(s, batch_of(build("toy.hot", toy2, {}, 2), build("keeper.hot", keeper(true), {{"toy.hot", toy2}}, 2))));
    s.world.Tick(kDt);
    const int* total = hot::field_ptr<int>(s.inst.shell, "total");
    ASSERT_NE(total, nullptr);
    EXPECT_GT(*total, 60);
}

// A new field initializer calls a new method of an imported class. The slot is past the slot table of
// the old record. The initializer runs after the switch, so the call works. Run the test under ASan.
TEST_P(FamilyTests, InitializerCallsANewMethodOfAnImportedClass)
{
    const std::string toy1 = "class Toy { public int id = 7; public int Len() { return this.id; } }\n";
    const std::string toy2 = "class Toy { public int id = 7; public int Len() { return this.id; }\n"
                             "    public int Power() { return 9; } }\n";
    const auto keeper = [](const char* field)
    {
        return std::string("using \"Actor.h\";\nusing \"toy.hot\";\nclass Keeper : Actor {\n    public int total = 0;\n")
            + field + "    public override void Tick(float dt) { this.total = this.total + new Toy().Len(); }\n}\n";
    };
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("toy.hot", toy1, {}, 1), build("keeper.hot", keeper(""), {{"toy.hot", toy1}}, 1)), "Keeper"));
    std::vector<hot::LoadResult> v2 = batch_of(build("toy.hot", toy2, {}, 2),
        build("keeper.hot", keeper("    public int p = new Toy().Power();\n"), {{"toy.hot", toy2}}, 2));
    ASSERT_NO_FATAL_FAILURE(reload(s, std::move(v2)));
    EXPECT_EQ(*fld<int>(s, "p"), 9);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 14);
}

// An initializer throws after another one made an object. The commit logs it and goes on, and the
// handle stays null: its use throws. The next reload works. Run the test under ASan.
TEST_P(FamilyTests, ThrowOfAnInitializerDoesNotStopTheCommit)
{
    const auto text = [](const char* fields, const std::string& number, const char* tick)
    {
        return std::string("using \"Actor.h\";\nusing <string>;\nclass Toy { public int id = 7; }\n"
                           "class Bad { public int n = std.stoi(\"") + number + "\"); public int Get() { return this.n; } }\n"
                             "class Keeper : Actor {\n    public int total = 1;\n"
            + fields + "    public override void Tick(float dt) { " + tick + " }\n}\n";
    };
    const auto one = [&](const std::string& t, uint32_t gen)
    {
        std::vector<hot::LoadResult> v;
        v.push_back(build("keeper.hot", t, {}, gen));
        return v;
    };
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s, one(text("", "1", "this.total = 1;"), 1), "Keeper"));
    const char* const fields = "    public Toy toy = new Toy();\n    public Bad bad = new Bad();\n";
    std::vector<hot::LoadResult> bad = one(text(fields, "no value",
                                               "this.total = this.toy.id; try { this.total = this.bad.Get(); } catch "
                                               "(NullReferenceException e) { this.total = 100; }"),
        2);
    ASSERT_TRUE(bad[0]) << bad[0].error;
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(bad)));
    testing::internal::CaptureStderr();
    const hot::ReloadResult r = s.loader.commit_pending();
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_EQ(r.status, hot::ReloadStatus::Applied) << r.error;
    EXPECT_EQ(hot::active_generation, 2u);
    EXPECT_NE(log.find("ERROR: the initializer of Keeper.bad threw"), std::string::npos) << log;
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 100) << "the use of the null handle throws";

    ASSERT_NO_FATAL_FAILURE(reload(s, one(text(fields, "12", "this.total = this.bad == null ? this.toy.id : 0;"), 3)));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 7);
    for (int i = 0; i < 3; ++i)
        s.world.Tick(kDt);
    s.loader.frame_boundary();
    s.world.Clear();
    std::string error;
    EXPECT_TRUE(s.loader.reset(error)) << error;
}

// HOT-226, effect b: a new object of a child of an imported class has the new layout from the start.
TEST_P(FamilyTests, InitializerMakesAChildOfAnImportedClassWithANewLayout)
{
    const auto animal = [](bool two)
    {
        return std::string("using <string>;\nclass Animal {\n")
            + (two ? "    public std.string name = \"a long string that does not fit in small string storage\";\n" : "")
            + "    public int legs = 4;\n    public virtual int Legs() { return this.legs; }\n}\n";
    };
    const auto keeper = [](bool two)
    {
        return std::string(
                   "using \"Actor.h\";\nusing \"animal.hot\";\nclass Dog : Animal { public int tail = 1; }\n"
                   "class Keeper : Actor {\n    public int total = 0;\n")
            + (two ? "    public Dog? d = new Dog();\n    public int n = new Dog().Legs();\n" : "")
            + "    public override void Tick(float dt) { this.total = "
            + (two ? "this.d.Legs() * 10 + this.d.tail" : "0") + "; }\n}\n";
    };
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("animal.hot", animal(false), {}, 1),
            build("keeper.hot", keeper(false), {{"animal.hot", animal(false)}}, 1)),
        "Keeper"));
    ASSERT_NO_FATAL_FAILURE(reload(s,
        batch_of(build("animal.hot", animal(true), {}, 2),
            build("keeper.hot", keeper(true), {{"animal.hot", animal(true)}}, 2))));
    EXPECT_EQ(*fld<int>(s, "n"), 4);
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 41);
}

// HOT-226, effect c: an initializer uses each kind of name that the same reload adds to an import.
TEST_P(FamilyTests, InitializerUsesNewNamesOfAnImportedUnit)
{
    const auto lib = [](bool two)
    {
        return std::string("class Toy {\n    public int id = 7;\n    public Toy() { }\n")
            + (two ? "    public Toy(int v) { this.id = v; }\n    public int Power() { return 9; }\n" : "") + "}\n"
            + (two ? "class Fresh { public int v = 11; }\nint g_new = 5;\n" : "");
    };
    const auto keeper = [](bool two)
    {
        return std::string(
                   "using \"Actor.h\";\nusing \"lib.hot\";\nclass Keeper : Actor {\n    public int total = 0;\n"
                   "    public Toy toy = new Toy();\n")
            + (two ? "    public int a = new Fresh().v;\n    public int b = new Toy(3).id;\n    public int c = new "
                     "Toy().Power();\n"
                     "    public int d = g_new;\n"
                   : "")
            + "    public override void Tick(float dt) { }\n}\n";
    };
    Session s;
    ASSERT_NO_FATAL_FAILURE(start(s,
        batch_of(build("lib.hot", lib(false), {}, 1), build("keeper.hot", keeper(false), {{"lib.hot", lib(false)}}, 1)),
        "Keeper"));
    ASSERT_NO_FATAL_FAILURE(reload(s,
        batch_of(build("lib.hot", lib(true), {}, 2), build("keeper.hot", keeper(true), {{"lib.hot", lib(true)}}, 2))));
    EXPECT_EQ(*fld<int>(s, "a"), 11);
    EXPECT_EQ(*fld<int>(s, "b"), 3);
    EXPECT_EQ(*fld<int>(s, "c"), 9);
    EXPECT_EQ(*fld<int>(s, "d"), 5);
}

// HOT-226: a new module variable or static field can read a new one of an import. The initializers
// run in the import order, and the order of the batch has no effect.
TEST_P(FamilyTests, ModuleInitializersRunInTheImportOrder)
{
    const auto lib = [](bool two)
    {
        return std::string("using <memory>;\nint g_old = 1;\n")
            + (two ? "int g_lib = g_old + 4;\nstd.shared_ptr<int> g_ptr = std.make_shared<int>(9);\n" : "")
            + "class LibBox {\n    public static int s = 2;\n" + (two ? "    public static int t = 20;\n" : "") + "}\n";
    };
    const auto mid = [](bool two)
    {
        return std::string("using \"lib.hot\";\n") + (two ? "int g_mid = g_lib + 1;\n" : "")
            + "class MidBox {\n    public static int s = 2;\n"
            + (two ? "    public static int t = LibBox.t + 1;\n" : "") + "}\n";
    };
    const auto app = [](bool two)
    {
        return std::string("using \"Actor.h\";\nusing <memory>;\nusing \"lib.hot\";\nusing \"mid.hot\";\n")
            + (two ? "int g_app = g_mid + 1;\nstd.shared_ptr<int> g_alias = g_ptr;\n" : "")
            + "class Keeper : Actor {\n    public int total = 0;\n    public int stat = 0;\n    public bool alias = false;\n"
            + (two ? "    public static int t = MidBox.t + 1;\n" : "") + "    public override void Tick(float dt) { "
            + (two ? "this.total = g_app; this.stat = t; this.alias = g_alias != null && g_alias == g_ptr;" : "") + " }\n}\n";
    };
    for (const std::vector<int>& order : {std::vector<int>{2, 1, 0}, {0, 1, 2}, {1, 2, 0}})
    {
        SCOPED_TRACE("first unit " + std::to_string(order[0]));
        const auto units = [&](bool two)
        {
            const uint32_t gen = two ? 2 : 1;
            std::vector<hot::LoadResult> v;
            for (int i : order)
                v.push_back(i == 0 ? build("lib.hot", lib(two), {}, gen)
                        : i == 1   ? build("mid.hot", mid(two), {{"lib.hot", lib(two)}}, gen)
                                   : build("app.hot", app(two), {{"lib.hot", lib(two)}, {"mid.hot", mid(two)}}, gen));
            return v;
        };
        Session s;
        ASSERT_NO_FATAL_FAILURE(start(s, units(false), "Keeper"));
        ASSERT_NO_FATAL_FAILURE(reload(s, units(true)));
        s.world.Tick(kDt);
        EXPECT_EQ(*fld<int>(s, "total"), 7);
        EXPECT_EQ(*fld<int>(s, "stat"), 22);
        EXPECT_TRUE(*fld<bool>(s, "alias"));
    }
}

// HOT-226: the live importer "mid.hot" is not in the batch. Its variable keeps its value.
TEST_P(FamilyTests, ModuleInitializersIgnoreALiveImporterOutsideTheBatch)
{
    const std::string lib1 = "int g_old = 1;\n", lib2 = lib1 + "int g_lib = 5;\n";
    const std::string mid = "using \"lib.hot\";\nint g_mid = g_old + 1;\n";
    const auto app = [](const char* var, const char* tick)
    {
        return std::string("using \"Actor.h\";\nusing \"lib.hot\";\nusing \"mid.hot\";\n") + var
            + "class Keeper : Actor {\n    public int total = 0;\n    public override void Tick(float dt) { " + tick
            + " }\n}\n";
    };
    Session s;
    std::vector<hot::LoadResult> first =
        batch_of(build("lib.hot", lib1, {}, 1), build("mid.hot", mid, {{"lib.hot", lib1}}, 1));
    first.push_back(build("app.hot", app("", "g_mid = 40;"), {{"lib.hot", lib1}, {"mid.hot", mid}}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Keeper"));
    s.world.Tick(kDt);
    ASSERT_NO_FATAL_FAILURE(reload(s,
        batch_of(build("app.hot", app("int g_app = g_lib + g_mid;\n", "this.total = g_app;"),
                     {{"lib.hot", lib2}, {"mid.hot", mid}}, 2),
            build("lib.hot", lib2, {}, 2))));
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 45);
}

TEST_P(FamilyTests, ThrowOfAModuleInitializerDoesNotStopTheCommit)
{
    const auto text = [](const char* vars, const char* tick)
    {
        return std::string("using \"Actor.h\";\nusing <string>;\n") + vars
            + "class Keeper : Actor {\n    public int total = 1;\n    public override void Tick(float dt) { " + tick
            + " }\n}\n";
    };
    Session s;
    std::vector<hot::LoadResult> first;
    first.push_back(build("keeper.hot", text("", ""), {}, 1));
    ASSERT_NO_FATAL_FAILURE(start(s, std::move(first), "Keeper"));
    hot::LoadResult bad = build("keeper.hot",
        text("int g_bad = std.stoi(\"no value\");\nint g_next = g_bad + 3;\n", "this.total = g_bad * 10 + g_next;"), {},
        2);
    ASSERT_TRUE(bad) << bad.error;
    ASSERT_RELOAD_OK(s.loader.request_reload(std::move(bad)));
    testing::internal::CaptureStderr();
    const hot::ReloadResult r = s.loader.commit_pending();
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_EQ(r.status, hot::ReloadStatus::Applied) << r.error;
    EXPECT_NE(log.find("g_bad threw"), std::string::npos) << log;
    s.world.Tick(kDt);
    EXPECT_EQ(*fld<int>(s, "total"), 3);
}

INSTANTIATE_TEST_SUITE_P(
    Backends, FamilyTests, ::testing::Values(hot::BackendKind::Jit, hot::BackendKind::ClangFiles), kind_name);
INSTANTIATE_TEST_SUITE_P(
    Backends, VirtualImportTests, ::testing::Values(hot::BackendKind::Jit, hot::BackendKind::ClangFiles), kind_name);

} // namespace
