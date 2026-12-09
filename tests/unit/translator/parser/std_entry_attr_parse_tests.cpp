// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for the parser of the HOT-157 attributes: the entries [lib(StdTypes.X, type=, header=)],
// the old module attributes, the stub notes "checked" and "ptr_args", the bare stub and the
// placeholders of the attribute strings.
#include "parser/migrate_marks.h"
#include "parser/parser.h"
#include "support/script_parse_test_support.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

using namespace hotc;
using namespace script_test;

namespace
{

// A parse that collects the migrate marks of the main text.
struct MarkedParse
{
    std::vector<MigrateMark> marks;
    std::unique_ptr<StubParsed> p;

    explicit MarkedParse(std::string text)
    {
        g_migrate_marks = &marks;
        {
            MigrateMarksMainScope main;
            p = std::make_unique<StubParsed>(std::move(text));
        }
        g_migrate_marks = nullptr;
    }
    const ast::ModuleAttrs& attrs() const { return p->script.module_attrs.at(0); }
    size_t count(MigrateMarkKind k) const
    {
        size_t n = 0;
        for (const MigrateMark& m : marks)
            n += m.kind == k;
        return n;
    }
    bool has_error(const std::string& part) const
    {
        for (const Diag& d : p->diag.items)
            if (d.msg.find(part) != std::string::npos)
                return true;
        return false;
    }
};

} // namespace

TEST(ModuleAttrStdEntryParse, EntryWithHeader)
{
    const std::string text
        = "[lib(StdTypes.Map, type=\"eastl::unordered_map<{K}, {V}>\", header=\"<EASTL/unordered_map.h>\")];\n";
    MarkedParse p(text);
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_TRUE(p.marks.empty());
    ASSERT_EQ(p.attrs().entries.size(), 1u);
    const ast::StdEntryAttr& e = p.attrs().entries[0];
    EXPECT_EQ(e.member, "Map");
    EXPECT_EQ(e.type, "eastl::unordered_map<{K}, {V}>");
    EXPECT_EQ(e.header, "<EASTL/unordered_map.h>");
    EXPECT_EQ(text.substr(e.type_span.begin, e.type_span.end - e.type_span.begin), e.type);
    EXPECT_EQ(e.tree.path, (std::vector<std::string>{"eastl", "unordered_map"}));
    ASSERT_EQ(e.tree.args.size(), 2u);
    EXPECT_EQ(e.tree.args[0].path, (std::vector<std::string>{"{K}"}));
    EXPECT_EQ(e.tree.args[1].path, (std::vector<std::string>{"{V}"}));
}

TEST(ModuleAttrStdEntryParse, RepeatableWithoutHeader)
{
    MarkedParse p("[lib(StdTypes.Vector, type=\"eastl::vector<{T}>\"), lib(StdTypes.Helpers, type=\"eastl\")];\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    ASSERT_EQ(p.attrs().entries.size(), 2u);
    EXPECT_EQ(p.attrs().entries[0].member, "Vector");
    EXPECT_EQ(p.attrs().entries[0].header, "");
    EXPECT_EQ(p.attrs().entries[1].member, "Helpers");
    EXPECT_EQ(p.attrs().entries[1].tree.path, (std::vector<std::string>{"eastl"}));
}

// A newline, a comment or a blank line before the last "]" is whitespace (HOT-157).
TEST(ModuleAttrStdEntryParse, NewlineBeforeTheEndOfTheList)
{
    for (const char* text : {"[lib(StdTypes.Vector, type=\"x\"),\n lib(StdTypes.Helpers, type=\"eastl\")\n];\n",
             "[\n  lib(StdTypes.Vector, type=\"x\"), // one\n\n  lib(StdTypes.Helpers, type=\"eastl\") // two\n\n  /* end */\n];\n",
             "[lib(StdTypes.Vector, type=\"x\"), lib(StdTypes.Helpers, type=\"eastl\") ];\n"})
    {
        MarkedParse p(text);
        ASSERT_EQ(p.p->diag.items.size(), 0u) << text << p.p->diag.format("t");
        EXPECT_EQ(p.attrs().entries.size(), 2u) << text;
    }
}

TEST(ModuleAttrStdEntryParse, FunctionEntry)
{
    MarkedParse p("[lib(StdTypes.Function, type=\"eastl::function<{R}({Args})>\")];\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    ASSERT_EQ(p.attrs().entries.size(), 1u);
    const ast::TypeRef& t = p.attrs().entries[0].tree;
    ASSERT_EQ(t.args.size(), 1u);
    EXPECT_EQ(t.args[0].kind, ast::TypeRef::Kind::Func);
}

TEST(ModuleAttrStdEntryParse, EntryErrors)
{
    EXPECT_TRUE(MarkedParse("[lib(StdTypes.Foo, type=\"x\")];\n").has_error("unknown member"));
    EXPECT_TRUE(MarkedParse("[lib(StdTypes.Vector)];\n").has_error("needs 'type="));
    EXPECT_TRUE(MarkedParse("[lib(StdTypes.Vector, type=\"eastl::vector<{K}>\")];\n").has_error("unknown placeholder"));
    EXPECT_TRUE(MarkedParse("[lib(StdTypes.Vector, type=\"eastl::vector<{T}>\")] class A;\n").has_error("module attribute list"));
}

TEST(ModuleAttrStdEntryParse, StringLibIsError)
{
    MarkedParse p("[lib(\"eastl\")];\n");
    EXPECT_TRUE(p.has_error("run hotc --migrate")) << p.p->diag.format("t");
    EXPECT_EQ(p.marks.size(), 1u);
    EXPECT_EQ(p.count(MigrateMarkKind::LibNs), 1u);
}

TEST(ModuleAttrStdEntryParse, OldStdWarns)
{
    MarkedParse p("[std(\"eastl\")];\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_EQ(p.p->diag.warnings.size(), 1u);
    EXPECT_EQ(p.marks.size(), 1u);
    ASSERT_EQ(p.count(MigrateMarkKind::StdNs), 1u);
    EXPECT_EQ(p.marks[0].name, "lib(StdTypes.Helpers, type=\"eastl\")");
    EXPECT_EQ(p.attrs().std_ns, "eastl");
    ASSERT_EQ(p.attrs().entries.size(), 1u);
    EXPECT_EQ(p.attrs().entries[0].member, "Helpers");
    EXPECT_EQ(p.attrs().entries[0].type, "eastl");
}

TEST(ModuleAttrStdEntryParse, OldArrayWarns)
{
    MarkedParse p("[array(\"eastl::array<{T}, {N}>\")];\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_EQ(p.p->diag.warnings.size(), 1u);
    EXPECT_EQ(p.marks.size(), 1u);
    EXPECT_EQ(p.count(MigrateMarkKind::ArrayAttr), 1u);
    EXPECT_TRUE(p.attrs().has_array);
    ASSERT_EQ(p.attrs().entries.size(), 1u);
    EXPECT_EQ(p.attrs().entries[0].member, "Array");
    EXPECT_EQ(p.attrs().entries[0].type, "eastl::array<{T}, {N}>");
    EXPECT_EQ(p.attrs().entries[0].tree.path, (std::vector<std::string>{"eastl", "array"}));
}

TEST(ModuleAttrStdEntryParse, OldDynamicArrayWarns)
{
    MarkedParse p("[array(\"eastl::vector<{T}>\", dynamic=true)];\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_EQ(p.p->diag.warnings.size(), 1u);
    EXPECT_EQ(p.count(MigrateMarkKind::ArrayAttr), 1u);
    EXPECT_TRUE(p.attrs().has_vector);
    ASSERT_EQ(p.attrs().entries.size(), 1u);
    EXPECT_EQ(p.attrs().entries[0].member, "Vector");
    EXPECT_EQ(p.attrs().entries[0].type, "eastl::vector<{T}>");
}

TEST(ModuleAttrStdEntryParse, OldOptionalWarns)
{
    MarkedParse p("[optional(\"eastl\")];\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_EQ(p.p->diag.warnings.size(), 1u);
    EXPECT_EQ(p.marks.size(), 1u);
    EXPECT_EQ(p.count(MigrateMarkKind::OptionalAttr), 1u);
    ASSERT_EQ(p.attrs().entries.size(), 2u);
    EXPECT_EQ(p.attrs().entries[0].member, "Optional");
    EXPECT_EQ(p.attrs().entries[0].type, "eastl::optional<{T}>");
    EXPECT_EQ(p.attrs().entries[1].member, "Nullopt");
    EXPECT_EQ(p.attrs().entries[1].type, "eastl::nullopt");
}

TEST(ModuleAttrStdEntryParse, ModulePtrArgsIsError)
{
    MarkedParse p("[ptr_args(\"std::get\")];\n");
    EXPECT_TRUE(p.has_error("run hotc --migrate")) << p.p->diag.format("t");
    EXPECT_EQ(p.marks.size(), 1u);
    EXPECT_EQ(p.count(MigrateMarkKind::PtrArgsAttr), 1u);
    EXPECT_EQ(p.attrs().ptr_args, (std::vector<std::string>{"std::get"}));
}

TEST(StubNoteParse, Checked)
{
    MarkedParse p("[native, checked] class eastl.vector<*>;\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_TRUE(p.p->diag.warnings.empty());
    ASSERT_EQ(p.p->script.stubs.size(), 1u);
    EXPECT_TRUE(p.p->script.stubs[0].checked_index);
    EXPECT_FALSE(p.p->script.stubs[0].bare);
}

TEST(StubNoteParse, OldCheckedIndexWarns)
{
    MarkedParse p("[native, checked_index] class eastl.vector<*>;\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_EQ(p.p->diag.warnings.size(), 1u);
    EXPECT_EQ(p.marks.size(), 1u);
    EXPECT_EQ(p.count(MigrateMarkKind::CheckedNote), 1u);
    ASSERT_EQ(p.p->script.stubs.size(), 1u);
    EXPECT_TRUE(p.p->script.stubs[0].checked_index);
}

TEST(StubNoteParse, BareStubs)
{
    MarkedParse p("[native, checked] ea.vector;\n[native, ptr_args] std.get ;\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_TRUE(p.p->diag.warnings.empty());
    ASSERT_EQ(p.p->script.stubs.size(), 2u);
    EXPECT_EQ(p.p->script.stubs[0].name, "ea::vector");
    EXPECT_TRUE(p.p->script.stubs[0].bare);
    EXPECT_TRUE(p.p->script.stubs[0].checked_index);
    EXPECT_EQ(p.p->script.stubs[1].name, "\x01std::get");
    EXPECT_TRUE(p.p->script.stubs[1].bare);
    EXPECT_TRUE(p.p->script.stubs[1].ptr_args);
}

TEST(StubNoteParse, BareStubNeedsNative)
{
    MarkedParse p("[checked] ea.vector;\n");
    EXPECT_TRUE(p.has_error("native")) << p.p->diag.format("t");
}

TEST(StubNoteParse, PlaceholderBraces)
{
    MarkedParse p("[native, handle(\"std::shared_ptr<{T}>\")] class Weapon;\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_TRUE(p.p->diag.warnings.empty());
    EXPECT_TRUE(p.marks.empty());
    EXPECT_EQ(p.p->script.stubs.at(0).handle, "std::shared_ptr<$T>");
}

TEST(StubNoteParse, OldPlaceholderWarns)
{
    MarkedParse p("[native, handle(\"$T*\"), intrusive(\"AddRef\", \"Release\")] class Object;\n");
    ASSERT_EQ(p.p->diag.items.size(), 0u) << p.p->diag.format("t");
    EXPECT_EQ(p.p->diag.warnings.size(), 1u);
    ASSERT_EQ(p.marks.size(), 1u);
    EXPECT_EQ(p.marks[0].kind, MigrateMarkKind::Placeholder);
    EXPECT_EQ(p.marks[0].name, "\"{T}*\"");
    EXPECT_EQ(p.p->script.stubs.at(0).handle, "$T*");
}
