// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Tests for "w.Get()" on a weak handle of a native counted class. "Get" is the raw pointer member of
// the weak pointer, not a member of the object. The call is the read of the weak handle.
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <string>

using namespace translator_test;

TEST(WeakGetLowering, GetOnNativeWeakHandleIsTheLockedHandle)
{
    TempDir dir;
    write_file(dir.path() / "n.h",
        "template <class T> class SharedPtr { public: SharedPtr() {} explicit SharedPtr(T* p) : p_(p) {}\n"
        "    T* Get() const { return p_; } T* operator->() const { return p_; } private: T* p_ = nullptr; };\n"
        "template <class T> class WeakPtr { public: WeakPtr() {} explicit WeakPtr(const SharedPtr<T>& p) : p_(p.Get()) {}\n"
        "    T* Get() const { return p_; } SharedPtr<T> Lock() const { return SharedPtr<T>(p_); }\n"
        "    void Reset() { p_ = nullptr; } private: T* p_ = nullptr; };\n"
        "class Model { public: virtual ~Model() {} void SetShadows(bool) {} };\n");
    const hotc::TranslateResult r = hotc::translate(temp_options(dir,
        "using \"n.h\";\n"
        "[native, handle(\"SharedPtr<{T}>\"), weak_handle(\"WeakPtr<{T}>\"), raw_pointer(\"Get\")] class Model;\n"
        "class Foo {\n"
        "    private Weak<Model> model_;\n"
        "    public void Set(Model m) { model_ = m; }\n"
        "    public bool Run() {\n"
        "        var model = model_.Get();\n"
        "        model?.SetShadows(true);\n"
        "        return this.model_.Get() == null;\n"
        "    }\n"
        "}\n"));
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("auto model = hot::lock(model_);"), std::string::npos) << r.cpp;
    EXPECT_NE(r.cpp.find("return hot::lock(__st->model_) == nullptr;"), std::string::npos) << r.cpp;
    EXPECT_EQ(r.cpp.find(").Get()"), std::string::npos) << r.cpp;
}
