// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for a native raw pointer of a counted class that goes into its handle (phase 4, decision 12).
// The raw constructor of SharedPtr is explicit, so each place uses hot::handle_from_raw.
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

namespace
{

const char* kHeader = "template <class T> class SharedPtr { public: SharedPtr() {} explicit SharedPtr(T* p) : p_(p) {}\n"
                      "    T* Get() const { return p_; } T* operator->() const { return p_; } private: T* p_ = nullptr; };\n"
                      "class Node { public: virtual ~Node() {} Node* CreateChild() { return nullptr; } };\n"
                      "inline void Use(SharedPtr<Node> n) {}\n";

const char* kStubs = "[native, handle(\"SharedPtr<{T}>\")] class Node;\n";

hotc::TranslateResult translate(const std::string& members)
{
    static TempDir* dir = nullptr;
    if (!dir)
    {
        dir = new TempDir();
        write_file(dir->path() / "n.h", kHeader);
    }
    return hotc::translate(
        temp_options(*dir, "using \"n.h\";\n" + std::string(kStubs) + "class Foo {\n    public Node f;\n" + members + "\n}\n"));
}

size_t count(const std::string& text, const std::string& part)
{
    size_t n = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
        ++n;
    return n;
}

} // namespace

TEST(RawToHandle, ReturnLocalArgumentAndAssignmentWrapTheRawPointer)
{
    const hotc::TranslateResult r = translate("    public void Take(Node n) { }\n"
                                              "    public Node Make(Node s) {\n"
                                              "        Node a = s.CreateChild();\n"
                                              "        Take(s.CreateChild());\n"
                                              "        f = s.CreateChild();\n"
                                              "        return s.CreateChild();\n"
                                              "    }");
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(count(r.cpp, "hot::handle_from_raw<SharedPtr<Node>>("), 4u) << r.cpp;
}
