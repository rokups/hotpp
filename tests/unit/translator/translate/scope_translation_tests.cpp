// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for hotc::translate with scopes. The script writes "." for a scope.
// The generated C++ uses "::".
#include "hot/hotc_lib.h"
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const char* kScopeHeader =
    "#include <string>\n#include <vector>\n"
    "namespace Engine { class Actor { public: virtual ~Actor() {} virtual void Tick(float dt) {} }; }\n";

} // namespace

TEST(ScopeTranslation, FieldTypesAndBaseClassUseDoubleColons)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kScopeHeader);
    const std::string script =
        "using \"w.h\";\nclass P : Engine.Actor {\n    public std.string title;\n"
        "    public std.vector<int> history;\n    public override void Tick(float dt) { }\n}\n";
    const hotc::TranslateResult r = hotc::translate(temp_options(dir, script));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("std::string title"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("std::vector<int32_t> history"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("Engine::Actor"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find("Engine.Actor"), std::string::npos) << r.cpp;
}

TEST(ScopeTranslation, MemberAccessUsesDeref)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kScopeHeader);
    const std::string script =
        "using \"w.h\";\nclass P : Engine.Actor {\n    public std.string title;\n"
        "    public override void Tick(float dt) { var n = this.title.size(); }\n}\n";
    const hotc::TranslateResult r = hotc::translate(temp_options(dir, script));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("hot::deref(__st->title).size()"), std::string::npos) << r.cpp;
}

TEST(ScopeTranslation, DoubleColonInABaseClassIsAnError)
{
    const hotc::TranslateResult r = translate_text("class P : Engine::Actor {\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("use '.' instead of '::'"), std::string::npos) << r.diagnostics;
    EXPECT_NE(r.diagnostics.find("t.hot:1:"), std::string::npos) << r.diagnostics;
}

TEST(ScopeTranslation, DoubleColonInAFieldTypeIsAnError)
{
    const hotc::TranslateResult r = translate_text("class P : B {\n    public std::string title;\n}\n");
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("use '.' instead of '::'"), std::string::npos) << r.diagnostics;
    EXPECT_NE(r.diagnostics.find("t.hot:2:"), std::string::npos) << r.diagnostics;
}

TEST(ScopeTranslation, ArrowInABodyIsAnError)
{
    TempDir dir;
    write_file(dir.path() / "w.h", kHeaderV1);
    const hotc::TranslateResult r = hotc::translate(temp_options(dir, lambda_script("        p->foo();")));
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.diagnostics.find("use '.' instead of '->'"), std::string::npos) << r.diagnostics;
    EXPECT_NE(r.diagnostics.find("t.hot:5:"), std::string::npos) << r.diagnostics;
}
