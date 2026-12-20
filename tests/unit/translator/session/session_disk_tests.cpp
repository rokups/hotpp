// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the disk form of a session entry (session_disk.h).
#include "session_disk.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>

namespace
{
using hotc::detail::SessionDiskHeader;
using Entry = hotc::TranslatorSession::Impl::Entry;
using hotc::ast::TypeRef;

// The sizes catch a new field that the field lists of session_disk.cpp do not have.
// shortcut: the sizes are known only for 64-bit libstdc++, add other platforms when they build the tests.
#if defined(__GLIBCXX__) && UINTPTR_MAX == UINT64_MAX && _GLIBCXX_USE_CXX11_ABI
static_assert(sizeof(Entry) == 432, "Entry: update entry_fields in session_disk.cpp");
static_assert(sizeof(hotc::detail::BaseInfo) == 152, "BaseInfo: update base_fields in session_disk.cpp");
static_assert(sizeof(hotc::detail::NativeVirtual) == 448, "NativeVirtual: update virtual_fields in session_disk.cpp");
static_assert(sizeof(hotc::detail::TypeFacts) == 64, "TypeFacts: update facts_fields in session_disk.cpp");
static_assert(sizeof(hotc::detail::FileStamp) == 104, "FileStamp: update stamp_fields in session_disk.cpp");
static_assert(sizeof(hotc::detail::ProbeIndex) == 104, "ProbeIndex: update index_fields in session_disk.cpp");
static_assert(sizeof(hotc::detail::ProbeIndex::Decl) == 72, "ProbeIndex::Decl: update decl_fields in session_disk.cpp");
static_assert(sizeof(TypeRef) == 208, "TypeRef: update type_fields in session_disk.cpp");
static_assert(sizeof(TypeRef::Mark) == 56, "TypeRef::Mark: update mark_fields in session_disk.cpp");
#endif

SessionDiskHeader header()
{
    return {hotc::detail::kSessionDiskVersion, "clang version 19.1.7", "hotc 1734567890123 5242880",
        std::string("-std=c++17 -I/inc\0Urho3D/Core/Object.h", 38), "CPATH=/opt/inc\n", "/usr/include 1\n"};
}

TypeRef name_type(std::vector<std::string> path)
{
    TypeRef t;
    t.kind = TypeRef::Kind::Name;
    t.path = std::move(path);
    return t;
}

// "$std.vector<Urho3D.String?>[4]" and "int(float count)": all fields that the parser sets.
TypeRef rich_type(uint32_t i)
{
    TypeRef inner = name_type({"Urho3D", "String"});
    inner.marks.push_back({TypeRef::Mark::Kind::Optional});
    inner.pos = i + 12;
    TypeRef t = name_type({"std", "vector"});
    t.handle = true;
    t.has_args = true;
    t.args.push_back(inner);
    TypeRef::Mark arr{TypeRef::Mark::Kind::Array, true, 4, "4", false, i + 30};
    t.marks.push_back(arr);
    t.array_tpl = "hot::Array";
    t.mode = hotc::ast::ParamMode::In;
    t.words = {"const"};
    t.readonly = true;
    t.value_box = i % 2 == 0;
    t.from_value = i % 3 == 0;
    t.pos = i;
    t.handle_pos = i;
    t.handle_end = i + 29;
    t.args_end = i + 28;
    TypeRef fn;
    fn.kind = TypeRef::Kind::Func;
    fn.args = {name_type({"int"}), name_type({"float"})};
    fn.args[1].name = "count";
    TypeRef num;
    num.kind = TypeRef::Kind::Number;
    num.path = {"16"};
    t.args.push_back(fn);
    t.args.push_back(num);
    t.vector = true;
    return t;
}

// An entry with "n" bases and facts, with all field kinds set.
void fill(Entry& e, int n)
{
    for (int i = 0; i < n; ++i)
    {
        const std::string name = "Urho3D::Class" + std::to_string(i);
        hotc::detail::BaseInfo b;
        b.name = name;
        for (int k = 0; k < 4; ++k)
        {
            hotc::detail::NativeVirtual v;
            v.name = "OnEvent" + std::to_string(k);
            v.ret = "void";
            v.owner = name;
            v.param_names = {"eventType", "arg1"};
            v.from = "Urho3D::Object";
            v.ptypes = {"StringHash", "const String&"};
            v.canon = {"Urho3D::StringHash", "const Urho3D::String &"};
            v.forms.params = {name_type({"StringHash"}), rich_type(static_cast<uint32_t>(i))};
            v.forms.result = name_type({"void"});
            v.forms.ok = k != 3;
            v.is_const = k == 1;
            v.pure = k == 2;
            v.final_ = i % 5 == 0;
            v.no_except = true;
            v.host = k == 0;
            v.prot = k == 3;
            b.virtuals.push_back(v);
        }
        b.members = {"GetType", "SendEvent", "m" + std::to_string(i)};
        b.virtual_dtor = true;
        b.ctor_kind = i % 3;
        b.default_ctor = i % 2 == 0;
        b.any_ctor = true;
        b.final_cls = i % 7 == 0;
        b.too_deep = i == 1;
        b.bases = {"Urho3D::Object", "Urho3D::RefCounted"};
        b.walk_public = i % 4 != 0;
        e.bases[name] = b;
        e.hierarchy[name] = {"Urho3D::Object"};
        hotc::detail::TypeFacts f;
        f.known = f.is_class = f.copy = f.polymorphic = true;
        f.esft = i % 2 == 1;
        f.no_default_ctor = i % 3 == 1;
        f.members = {{"GetType", true}, {"Missing", false}};
        e.facts[name] = f;
        e.queries["@decl " + name] = "c";
        e.global_types[name] = "Urho3D/Header" + std::to_string(i % 50) + ".h";
        e.index.declared[name] = static_cast<char>('a' + i % 26);
        e.index.code["Class" + std::to_string(i)] = {{name, "Urho3D/Header.h", static_cast<unsigned>(i * 40)}};
    }
    for (int i = 0; i < n / 4 + 1; ++i)
    {
        hotc::detail::FileStamp s;
        s.path = "/usr/include/Urho3D/Header" + std::to_string(i) + ".h";
        s.mtime_ns = 1734567890123456789LL + i;
        s.ctime_ns = -1;
        s.size = 4096 + i;
        s.ino = 0xFFFFFFFFFFFF0000ull + i;
        s.hashed = i % 2 == 0;
        s.hash = 0x9E3779B97F4A7C15ull * (i + 1);
        s.virt = i == 0;
        s.version = 7;
        s.system = i % 3 == 0;
        s.stale = i == 2;
        e.files.push_back(s);
    }
    e.has_global_types = true;
    e.index.ready = true;
    e.parse_start_ns = -123456789012345LL;
}

std::string sample()
{
    Entry e;
    fill(e, 3);
    return hotc::detail::serialize_entry(header(), e);
}

} // namespace

TEST(SessionDisk, RoundTripGivesTheSameBytesAndFields)
{
    Entry e;
    fill(e, 20);
    const std::string bytes = hotc::detail::serialize_entry(header(), e);
    Entry back;
    ASSERT_TRUE(hotc::detail::deserialize_entry(bytes, header(), back));
    EXPECT_EQ(hotc::detail::serialize_entry(header(), back), bytes);

    ASSERT_EQ(back.bases.size(), 20u);
    const auto& v = back.bases.at("Urho3D::Class6").virtuals.at(1);
    EXPECT_EQ(v.canon, e.bases.at("Urho3D::Class6").virtuals.at(1).canon);
    EXPECT_TRUE(v.is_const);
    const TypeRef& t = v.forms.params.at(1);
    EXPECT_EQ(t.kind, TypeRef::Kind::Name);
    EXPECT_EQ(t.mode, hotc::ast::ParamMode::In);
    EXPECT_EQ(t.args.at(0).path, (std::vector<std::string>{"Urho3D", "String"}));
    EXPECT_EQ(t.args.at(0).marks.at(0).kind, TypeRef::Mark::Kind::Optional);
    EXPECT_EQ(t.args.at(1).args.at(1).name, "count");
    EXPECT_EQ(t.args.at(2).kind, TypeRef::Kind::Number);
    EXPECT_TRUE(t.marks.at(0).fixed());
    EXPECT_EQ(t.marks.at(0).pos, 36u);
    EXPECT_EQ(t.handle_end, 35u);
    EXPECT_EQ(back.hierarchy, e.hierarchy);
    EXPECT_EQ(back.facts.at("Urho3D::Class1").members, e.facts.at("Urho3D::Class1").members);
    EXPECT_EQ(back.queries, e.queries);
    EXPECT_EQ(back.global_types, e.global_types);
    EXPECT_TRUE(back.has_global_types);
    EXPECT_EQ(back.index.declared, e.index.declared);
    EXPECT_EQ(back.index.code.at("Class3").at(0).offset, 120u);
    ASSERT_EQ(back.files.size(), e.files.size());
    EXPECT_EQ(back.files[1].ino, e.files[1].ino);
    EXPECT_EQ(back.files[1].hash, e.files[1].hash);
    EXPECT_EQ(back.files[0].ctime_ns, -1);
    EXPECT_TRUE(back.files[2].stale);
    EXPECT_EQ(back.parse_start_ns, e.parse_start_ns);
}

TEST(SessionDisk, HeaderMismatchFails)
{
    const std::string bytes = sample();
    for (int field = 0; field < 5; ++field)
    {
        SessionDiskHeader h = header();
        if (field == 0)
            ++h.version;
        else if (field == 1)
            h.libclang_version += "x";
        else if (field == 2)
            h.exe_stamp = "hotc 0 0";
        else if (field == 3)
            h.key.back() = 'x';
        else
            h.env.clear();
        Entry out;
        EXPECT_FALSE(hotc::detail::deserialize_entry(bytes, h, out)) << field;
        EXPECT_TRUE(out.bases.empty());
    }
}

TEST(SessionDisk, EachTruncationFails)
{
    const std::string bytes = sample();
    for (size_t len = 0; len < bytes.size(); ++len)
    {
        Entry out;
        ASSERT_FALSE(hotc::detail::deserialize_entry(std::string_view(bytes).substr(0, len), header(), out)) << len;
        ASSERT_TRUE(out.bases.empty() && out.files.empty() && out.facts.empty()) << len;
    }
}

TEST(SessionDisk, TrailingByteFails)
{
    Entry out;
    EXPECT_FALSE(hotc::detail::deserialize_entry(sample() + '\0', header(), out));
}

TEST(SessionDisk, RandomByteFlipsDoNotCrash)
{
    const std::string bytes = sample();
    std::mt19937 rng(20261219);
    int accepted = 0;
    for (int i = 0; i < 2000; ++i)
    {
        std::string bad = bytes;
        bad[rng() % bad.size()] ^= static_cast<char>(1 + rng() % 255);
        Entry out;
        if (hotc::detail::deserialize_entry(bad, header(), out))
            ++accepted;
        else
            ASSERT_TRUE(out.bases.empty() && out.files.empty());
    }
    std::cout << "[ flips    ] " << accepted << " of 2000 corrupt files were accepted\n";
}

TEST(SessionDisk, LargeEntryTime)
{
    Entry e;
    fill(e, 5000);
    const auto start = std::chrono::steady_clock::now();
    const std::string bytes = hotc::detail::serialize_entry(header(), e);
    const auto mid = std::chrono::steady_clock::now();
    Entry back;
    ASSERT_TRUE(hotc::detail::deserialize_entry(bytes, header(), back));
    const auto end = std::chrono::steady_clock::now();
    using ms = std::chrono::duration<double, std::milli>;
    std::cout << "[ timing   ] " << bytes.size() << " bytes: serialize " << ms(mid - start).count()
              << " ms, deserialize " << ms(end - mid).count() << " ms\n";
    EXPECT_EQ(back.bases.size(), 5000u);
}
