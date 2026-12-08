// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the type records of the session (design 15): types_add, types_drop and the Type API.
// The tests call types_add and types_drop as the loader does at a commit and at a retire.
#include "hot/runtime.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace
{

struct Info
{
    int order;
};
constexpr const char* kInfo = "Info";
constexpr const char* kOther = "Other";

bool contains(const std::vector<hot::Type>& list, hot::Type t)
{
    return std::find(list.begin(), list.end(), t) != list.end();
}

int g_made = 0;
hot::Instance make_one(void**)
{
    ++g_made;
    return hot::Instance{nullptr, nullptr};
}

TEST(TypeRecords, AddAndDropAcrossTwoGenerations)
{
    uint32_t live1 = 1, live2 = 1;
    static const Info v1{1}, v2{2};
    static const hot::TypeAttr a1[] = {{kInfo, &v1}, {nullptr, nullptr}};
    static const hot::TypeAttr a2[] = {{kInfo, &v2}, {nullptr, nullptr}};
    const hot::TypeRecord g1{"Gen.Follower", nullptr, nullptr, a1, nullptr};
    const hot::TypeRecord g2{"Gen.Follower", nullptr, nullptr, a2, nullptr};
    const hot::TypeRecord gone{"Gen.Gone", nullptr, nullptr, a1, nullptr};

    hot::types_add(&g1, &live1);
    hot::types_add(&gone, &live1);
    const hot::Type t = hot::type_of("Gen.Follower");
    ASSERT_TRUE(t);
    EXPECT_EQ(static_cast<const Info*>(hot::type_get(t, kInfo))->order, 1);

    // The commit of generation 2 adds its records, then the retire drops generation 1.
    hot::types_add(&g2, &live2);
    hot::types_drop(&live1);
    EXPECT_EQ(hot::type_of("Gen.Follower"), t); // a kept Type stays valid
    EXPECT_EQ(static_cast<const Info*>(hot::type_get(t, kInfo))->order, 2);
    EXPECT_THROW(hot::type_get(hot::type_of("Gen.Gone"), kInfo), hot::MissingMethodException);
    hot::types_drop(&live2);
}

TEST(TypeRecords, StaleTypeAfterUnload)
{
    uint32_t live = 1;
    static const Info v{3};
    static const hot::TypeAttr attrs[] = {{kInfo, &v}, {nullptr, nullptr}};
    std::string name = "Stale.Base"; // the session copies the text
    const hot::TypeRecord base{name.c_str(), nullptr, nullptr, attrs, nullptr};
    const hot::TypeRecord rec{"Stale.Derived", "Stale.Base", nullptr, attrs, nullptr};
    hot::types_add(&base, &live);
    hot::types_add(&rec, &live);
    const hot::Type t = hot::type_of("Stale.Derived");
    EXPECT_EQ(hot::type_name(hot::type_base(t)), "Stale.Base");

    hot::types_drop(&live);
    name.assign("xxxxxxxxxx");
    EXPECT_EQ(hot::type_name(t), "Stale.Derived");
    EXPECT_EQ(hot::type_name(hot::type_of("Stale.Base")), "Stale.Base");
    EXPECT_FALSE(hot::type_base(t)); // the base has no live record
    EXPECT_THROW(hot::type_has(t, kInfo), hot::MissingMethodException);
    EXPECT_THROW(hot::type_get(t, kInfo), hot::MissingMethodException);
    EXPECT_THROW(hot::type_new(t, "Stale.Derived", "", nullptr, 0, 0), hot::MissingMethodException);
    EXPECT_THROW(hot::type_name(hot::Type{}), hot::NullReferenceException);
}

TEST(TypeRecords, WithListsOnlyLiveRecords)
{
    uint32_t live1 = 1, live2 = 1;
    static const Info v{4};
    static const hot::TypeAttr info[] = {{kInfo, &v}, {nullptr, nullptr}};
    static const hot::TypeAttr other[] = {{kOther, &v}, {nullptr, nullptr}};
    const hot::TypeRecord a{"With.A", nullptr, nullptr, info, nullptr};
    const hot::TypeRecord b{"With.B", nullptr, nullptr, info, nullptr};
    const hot::TypeRecord c{"With.C", nullptr, nullptr, other, nullptr};
    hot::types_add(&a, &live1);
    hot::types_add(&b, &live2);
    hot::types_add(&c, &live2);
    hot::types_drop(&live1);
    const std::vector<hot::Type> list = hot::types_with(kInfo);
    EXPECT_FALSE(contains(list, hot::type_of("With.A")));
    EXPECT_TRUE(contains(list, hot::type_of("With.B")));
    EXPECT_FALSE(contains(list, hot::type_of("With.C")));
    EXPECT_TRUE(hot::type_has(hot::type_of("With.C"), kOther));
    EXPECT_FALSE(hot::type_has(hot::type_of("With.C"), kInfo));
    EXPECT_EQ(hot::type_get(hot::type_of("With.C"), kInfo), nullptr);
    hot::types_drop(&live2);
}

TEST(TypeRecords, NewChecksClassBaseAndConstructor)
{
    uint32_t live = 1;
    static const char* const supers[] = {"New.Cls", "LogicComponent", nullptr};
    static const hot::CtorEntry ctors[] = {{"i", &make_one, 0}, {nullptr, nullptr, 0}};
    hot::ClassRecord cls;
    cls.name = "New.Cls";
    cls.ctors = ctors;
    const hot::TypeRecord klass{"New.Cls", nullptr, supers, nullptr, &cls};
    const hot::TypeRecord strukt{"New.Struct", nullptr, supers, nullptr, nullptr};
    hot::types_add(&klass, &live);
    hot::types_add(&strukt, &live);
    int arg = 5;
    void* args[] = {&arg};

    g_made = 0;
    hot::type_new(hot::type_of("New.Cls"), "LogicComponent", "i", args, 1, 0);
    EXPECT_EQ(g_made, 1);
    EXPECT_THROW(hot::type_new(hot::type_of("New.Cls"), "Node", "i", args, 1, 0), hot::InvalidCastException);
    EXPECT_THROW(hot::type_new(hot::type_of("New.Cls"), "LogicComponent", "f", args, 1, 0),
        hot::MissingMethodException);
    EXPECT_THROW(hot::type_new(hot::type_of("New.Struct"), "LogicComponent", "i", args, 1, 0),
        hot::MissingMethodException);
    hot::types_drop(&live);
}

TEST(TypeRecords, QueriesOnOtherThreadsDuringAddAndDrop)
{
    static const Info v{5};
    static const hot::TypeAttr attrs[] = {{kInfo, &v}, {nullptr, nullptr}};
    std::vector<std::string> names;
    std::vector<hot::TypeRecord> recs;
    for (int i = 0; i < 64; ++i)
        names.push_back("Thread.T" + std::to_string(i));
    for (const std::string& n : names)
        recs.push_back(hot::TypeRecord{n.c_str(), nullptr, nullptr, attrs, nullptr});
    std::atomic<bool> stop{false};
    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r)
        readers.emplace_back([&] {
            while (!stop.load())
                for (hot::Type t : hot::types_with(kInfo))
                {
                    EXPECT_FALSE(hot::type_name(t).empty());
                    try
                    {
                        hot::type_get(t, kInfo); // a drop can come between the list and the call
                    }
                    catch (const hot::MissingMethodException&)
                    {
                    }
                }
        });
    uint32_t live = 1;
    for (int round = 0; round < 50; ++round)
    {
        for (const hot::TypeRecord& rec : recs)
            hot::types_add(&rec, &live);
        hot::types_drop(&live);
    }
    stop = true;
    for (std::thread& t : readers)
        t.join();
}

} // namespace
