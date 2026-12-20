// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Golden-output tests. The files in tests/golden/expected/ hold the generated C++ and the slot
// file of each example script. A later parser port must give the same bytes.
// Set HOT_UPDATE_GOLDEN to write the files and pass.
// CMake defines HOT_SOURCE_DIR.
#include "hot/hotc_lib.h"
#include "parser/migrate_marks.h" // MIGRATION-TEMP: remove after migration (old override forms)
#include "support/translator_test_support.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using namespace translator_test;

namespace
{

// The expected files are in tests/golden/expected/. HOT_UPDATE_GOLDEN writes them.
void check_golden(const std::string& name, const std::string& text)
{
    const fs::path path = fs::path(HOT_SOURCE_DIR) / "tests" / "golden" / "expected" / name;
    if (std::getenv("HOT_UPDATE_GOLDEN") != nullptr)
    {
        fs::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << text;
        return;
    }
    ASSERT_TRUE(fs::exists(path)) << "missing golden file: " << path;
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    EXPECT_EQ(ss.str(), text) << "golden file differs: " << name;
}

// Translates "<base>_v1" as generation 1 and "<base>_v2" as generation 2.
// The slot input of generation 2 is the slot output and the signature lines of generation 1.
// "ext" is the extension of the script files.
void golden_pair(const std::string& base, const std::string& ext = ".hot")
{
    std::string slots;
    for (int gen = 1; gen <= 2; ++gen)
    {
        const std::string file = base + "_v" + std::to_string(gen) + ext;
        hotc::TranslateOptions o = engine_options(file.c_str(), gen);
        o.script_name = file; // the file name only, so the output has no absolute path
        o.slots_in = slots;
        const hotc::TranslateResult r = hotc::translate(o);
        ASSERT_TRUE(r.ok) << r.diagnostics;
        const std::string stem = base + "_v" + std::to_string(gen) + ".g" + std::to_string(gen);
        check_golden(stem + ".cpp", r.cpp);
        check_golden(stem + ".slots", r.slots_out);
        slots = r.slots_out + r.sigs_out;
    }
}

// Translates one script as generation 1. The script has no second generation.
void golden_one(const std::string& base, const std::string& ext = ".hot", const std::string& std_version = "", const std::string& format_lib = "")
{
    const std::string file = base + ext;
    hotc::TranslateOptions o = engine_options(file.c_str(), 1);
    o.script_name = file;
    o.std_version = std_version;
    if (!format_lib.empty())
        o.format_lib = format_lib;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    check_golden(base + ".g1.cpp", r.cpp);
    check_golden(base + ".g1.slots", r.slots_out);
}

} // namespace

// A string $"{x:spec}" becomes std::format with the spec, and "{{" stays a brace.
TEST(GoldenTranslation, InterpolationSpec)
{
    golden_one("interp_spec_v1");
}

// With fmt, a hole that holds only a name stays in the text and gets a named argument.
TEST(GoldenTranslation, InterpolationNamedFmt)
{
    golden_one("interp_named_v1", ".hot", "", "fmt");
}

// A script enum prints its name. A [Flags] enum has bit operators, HasFlag and a joined ToString.
TEST(GoldenTranslation, EnumNames)
{
    golden_one("enum_names_v1");
}

// The non-null assertion "x!" becomes hot::nonnull with the place and the text.
TEST(GoldenTranslation, NonNullBasic)
{
    golden_one("nonnull_basic");
}

// A value "T?" where a "T" is needed becomes the hot::nonnull of "x!" with the place and the text.
TEST(GoldenTranslation, ImplicitUnwrap)
{
    golden_one("implicit_unwrap_v1");
}

// An async method is a coroutine that returns a hot::Task. The script needs C++20.
TEST(GoldenTranslation, AsyncBasic)
{
    golden_one("async_basic", ".hot", "c++20");
}

// A virtual async method and an override go through the _virt wrapper.
TEST(GoldenTranslation, AsyncVirtual)
{
    golden_one("async_virtual", ".hot", "c++20");
}

TEST(GoldenTranslation, Player)
{
    golden_pair("player");
}

TEST(GoldenTranslation, NativeStd)
{
    golden_pair("native_std");
}

TEST(GoldenTranslation, Timer)
{
    golden_pair("timer");
}

// Fixed-size array types: fields, locals, parameters, a return type and a generic argument.
TEST(GoldenTranslation, Array)
{
    golden_pair("array");
}

// The runtime checks: "a[i]" is hot::index, "*p" is hot::star, and the catch types of the runtime.
TEST(GoldenTranslation, Checks)
{
    golden_one("checks_v1");
}

// A "ref T" return of a method, a static method and a virtual method: the C++ return type is "T&".
// Task 2: a ref to a local is a C++ reference. An element ref, an owner ref and a view of a named
// owner are checked paths. A foreach has the run-time guard (foreach.h).
TEST(GoldenTranslation, CheckedPaths)
{
    golden_one("checked_paths_v1");
}

// "T[]" is std.vector<T>: "new T[n]", the index, "foreach", a span argument and "T[][]".
TEST(GoldenTranslation, VectorArray)
{
    golden_one("vector_array_v1");
}

TEST(GoldenTranslation, RefReturn)
{
    golden_one("ref_return_v1");
}

// A native "T&" getter binds to a "ref" local: "auto& m = anim.GetMotion();".
TEST(GoldenTranslation, NativeRefGetter)
{
    golden_one("native_ref_getter_v1");
}

// A "ref" call on an object of another script class, a "ref" parameter and a static method.
TEST(GoldenTranslation, RefReturnOtherClass)
{
    golden_one("ref_return_xclass_v1");
}

// A lambda that writes a captured local or parameter: the variable is a shared cell (G06).
TEST(GoldenTranslation, SharedCell)
{
    golden_one("shared_cell_v1");
}

// The script exception types: a struct with the base ScriptError, and a struct with such a parent.
TEST(GoldenTranslation, Exceptions)
{
    golden_one("exceptions_v1");
}

// Each exception name and the Message of an exception.
TEST(GoldenTranslation, ExceptionNames)
{
    golden_one("exception_names_v1");
}

// The built-in names of the C++ types that have no fixed-width name.
TEST(GoldenTranslation, BuiltinAliases)
{
    golden_one("builtin_aliases_v1");
}

// The scoped stub rules and cpp_prelude: "self", "class : Base" and the text in the shell.
TEST(GoldenTranslation, Prelude)
{
    golden_one("prelude_v1");
}

// An override with the native forms T*, in T, std::shared_ptr<T> and an intrusive T*. The slot keeps
// the native type. A store of a T* into a handle field takes a count (hot::handle_from_raw).
TEST(GoldenTranslation, HandleOverride)
{
    golden_one("handle_override_v1");
}

// A handle passed to a native "T*" or "const T&" parameter converts (hot::as_ptr, hot::as_ref).
// Two overloads that disagree keep the explicit form.
TEST(GoldenTranslation, HandleCall)
{
    golden_one("handle_call_v1");
}

// Weak handles: "[weak] T" fields, parameters and locals. A read locks the handle.
TEST(GoldenTranslation, WeakHandle)
{
    golden_one("weak_handle_v1");
}

// Script generics (doc/generics.md): one plain class, struct and function for each instantiation.
TEST(GoldenTranslation, Generics)
{
    golden_one("generics_v1");
}

// Classes that use each other through handles: a weak back handle, a strong pair, a self
// reference and an intrusive pair. The forward block declares each class first.
TEST(GoldenTranslation, CycleHandles)
{
    golden_one("cycle_handles_v1");
}

// A borrowed value (T&, T*, ref, or a value lvalue to a native T*) is an argument of every call form: a method, a native call, a
// constructor, new, a lambda, a ternary, a cast and a nested call.
TEST(GoldenTranslation, BorrowedArgs)
{
    golden_one("borrowed_args_v1");
}

// A local "T*" goes to a native "T**" out-pointer parameter ("hot::as_out_ptr"). A local value goes to
// a native scalar "T*" out-parameter ("hot::as_ptr").
TEST(GoldenTranslation, OutPointer)
{
    golden_one("out_ptr_v1");
}

TEST(GoldenTranslation, Props)
{
    golden_one("props_v1");
}

TEST(GoldenTranslation, AbiChild)
{
    golden_pair("abi_child");
}

// C array fields: the state keeps "int data[4]"; the init and the migration row use the array type.
TEST(GoldenTranslation, CppArrayFields)
{
    golden_pair("cpp_array", ".cpp");
}

TEST(GoldenTranslation, CppPlayer)
{
    golden_pair("cpp_player", ".cpp");
}

// A .cpp script with static members: a static data member is a module variable, a static method
// is a free function, and a static constant is a const before the class block.
TEST(GoldenTranslation, CppStatic)
{
    golden_pair("cpp_static", ".cpp");
}

// A .cpp script with methods, a constructor and a destructor that are defined outside the class.
// The body goes to the member in the class block, and the definition text does not stay.
TEST(GoldenTranslation, CppOutOfClass)
{
    golden_pair("cpp_outofclass", ".cpp");
}

// A .cpp script with a constructor member initializer list. Each entry of a field becomes a
// statement at the start of the body, in the order of the field declarations.
TEST(GoldenTranslation, CppCtorInit)
{
    golden_pair("cpp_ctor_init", ".cpp");
}

// A .cpp script uses a script class as a type: "new", pointers, references, field access,
// method calls and casts on another script object.
TEST(GoldenTranslation, CppObjects)
{
    golden_pair("cpp_objects", ".cpp");
}

// A .cpp script class method returns "P&", "const P&" or "P*" of a script class (fluent style).
// The stale stub of a reference throws, and the stale stub of a pointer returns null.
TEST(GoldenTranslation, CppFluent)
{
    golden_pair("cpp_fluent", ".cpp");
}

// A .cpp script class has operator members. The frontend mangles the names (op_add_assign). The
// shell has the written operators only. Generation 2 changes the signature of "operator()".
TEST(GoldenTranslation, CppOperators)
{
    golden_pair("cpp_operators", ".cpp");
}

// A .cpp script class derives from a script class. The parent declares a virtual method.
// Generation 2 adds an override of a native virtual and a new virtual method in the child.
TEST(GoldenTranslation, CppInherit)
{
    golden_pair("cpp_inherit", ".cpp");
}

// A .cpp script with lambdas that use the object: the capture of "this" becomes the capture of
// the shell, and a field reads through the state of the shell.
TEST(GoldenTranslation, CppLambda)
{
    golden_pair("cpp_lambda", ".cpp");
}

// A .cpp script with default arguments: the prototype has them and the definition does not.
TEST(GoldenTranslation, CppDefaults)
{
    golden_one("cpp_defaults", ".cpp");
}

// A .cpp script with free functions that use a module variable: the prototype comes first and
// the definition comes after the module block.
TEST(GoldenTranslation, CppFreeFunction)
{
    golden_one("cpp_freefn", ".cpp");
}

// A .cpp script with a function template that uses a module variable. The template stays in its
// place, after the module block.
TEST(GoldenTranslation, CppTemplateFunction)
{
    golden_one("cpp_template_fn", ".cpp");
}

// A .cpp script with a function in a namespace that uses a module variable.
TEST(GoldenTranslation, CppNamespaceFunction)
{
    golden_one("cpp_namespace_fn", ".cpp");
}

// A .cpp script with classes and module variables in namespaces, one nested with the compact form.
// Two classes have the same name in two namespaces. Generation 2 changes a variable type.
TEST(GoldenTranslation, CppNamespaces)
{
    golden_pair("cpp_ns", ".cpp");
}

// A .cpp script with a constexpr function that reads a module variable only at runtime.
TEST(GoldenTranslation, CppConstexprFunction)
{
    golden_one("cpp_constexpr", ".cpp");
}

// The helper entries "mystd::..." in a prelude. A script name "std.x" stays "std::x".
TEST(GoldenTranslation, ModuleAttrsStd)
{
    hotc::TranslateOptions o = engine_options("module_attrs_std_v1.hot", 1);
    o.script_name = "module_attrs_std_v1.hot";
    o.preludes.emplace_back("module.prelude", "[lib(StdTypes.Forward, type=\"mystd::forward\"), lib(StdTypes.Move, type=\"mystd::move\")];\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    check_golden("module_attrs_std_v1.g1.cpp", r.cpp);
    check_golden("module_attrs_std_v1.g1.slots", r.slots_out);
}

// The helper entry of the script overrides the entry of the prelude for the script.
TEST(GoldenTranslation, ModuleAttrsOverride)
{
    hotc::TranslateOptions o = engine_options("module_attrs_override_v1.hot", 1);
    o.script_name = "module_attrs_override_v1.hot";
    o.preludes.emplace_back("module.prelude", "[lib(StdTypes.Forward, type=\"mystd::forward\"), lib(StdTypes.Move, type=\"mystd::move\")];\n");
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    check_golden("module_attrs_override_v1.g1.cpp", r.cpp);
    check_golden("module_attrs_override_v1.g1.slots", r.slots_out);
}

// The Array entry of the script: the text has the template of the host for "T[N]".
TEST(GoldenTranslation, ModuleAttrsArray)
{
    hotc::TranslateOptions o = engine_options("module_attrs_array_v1.hot", 1);
    o.script_name = "module_attrs_array_v1.hot";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    check_golden("module_attrs_array_v1.g1.cpp", r.cpp);
    check_golden("module_attrs_array_v1.g1.slots", r.slots_out);
}

// The entries Optional and Nullopt of the script: "T?" and "null" use the types of the entries.
TEST(GoldenTranslation, OptionalAttr)
{
    hotc::TranslateOptions o = engine_options("optional_attr_v1.hot", 1);
    o.script_name = "optional_attr_v1.hot";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    check_golden("optional_attr_v1.g1.cpp", r.cpp);
    check_golden("optional_attr_v1.g1.slots", r.slots_out);
}

// The removed attribute optional is an error in each form.
TEST(GoldenTranslation, OptionalAttrDiagnostics)
{
    hotc::TranslateOptions o = engine_options("optional_attr_bad.hot", 1);
    o.script_name = "optional_attr_bad.hot";
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_FALSE(r.ok);
    check_golden("optional_attr_bad.diag", r.diagnostics);
}

// A stub with checked and the Array entry give a specialization of
// hot::checked_index. A name that the headers do not declare gets none.
TEST(GoldenTranslation, CheckedIndexStubs)
{
    hotc::TranslateOptions o = engine_options("checked_index_v1.hot", 1);
    o.script_name = "checked_index_v1.hot";
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    check_golden("checked_index_v1.g1.cpp", r.cpp);
    check_golden("checked_index_v1.g1.slots", r.slots_out);
}

// A script struct with operators: the members, the generated "==", "!=" and the compound operators.
TEST(GoldenTranslation, StructOperators)
{
    golden_one("operators_struct");
}

// A script class with operators: the shell members, the borrowed "in" parameter and the Value return.
// Generation 2 changes the body of operator+ only.
TEST(GoldenTranslation, ClassOperators)
{
    golden_pair("operators_class");
}

// Script code that uses the operators of a script class on boxes: "a + b", "a == b", "a += b", "-a", "a[i]".
TEST(GoldenTranslation, ClassOperatorUse)
{
    golden_one("operators_use_class");
}

// Free functions and static methods: the prototypes come before the bodies, and the manifest has no entry.
// Generation 2 changes two bodies.
// Method overloads (gap G17): the keys of the slots and the C++ forwarders of the written name.
TEST(GoldenTranslation, MethodOverload) { golden_pair("method_overload"); }

// Overloads of static methods, free functions, struct methods and constructors, and the "base."
// forwarders of a parent overload (gap G17).
TEST(GoldenTranslation, FnOverload) { golden_pair("fn_overload"); }

TEST(GoldenTranslation, StaticFunctions)
{
    golden_pair("functions");
}

// A native stub with the name of a header type is not a script type. It gives no name clash error.
TEST(GoldenTranslation, NativeStubWithAHeaderTypeNameIsNotAClash)
{
    hotc::TranslateOptions o = engine_options("player_v1.hot", 1);
    o.script_name = "stub_item.hot";
    o.script_text =
        "using \"Actor.h\";\nusing \"Object.h\";\n\n[native] class Item;\n\nclass Bag : Actor {\n    public int count = 0;\n\n"
        "    public override void Tick(float dt) { this.count = this.count + 1; }\n}\n";
    const hotc::TranslateResult r = hotc::translate(o);
    EXPECT_TRUE(r.ok) << r.diagnostics;
    EXPECT_EQ(r.diagnostics.find("has the same name"), std::string::npos) << r.diagnostics;
}

namespace
{
// Translates aot_demo.hot as AOT code (generation 1) and checks the golden file "name".
// The interface header of the script has the golden file "iface_name".
void golden_aot(const std::string& name, const std::string& iface_name, bool optimized)
{
    hotc::TranslateOptions o = engine_options("aot_demo.hot", 1);
    o.script_name = "aot_demo.hot";
    o.aot = true;
    o.aot_optimized = optimized;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    check_golden(name, r.cpp);
    check_golden(iface_name, r.iface_header);
    // Plain AOT code: the shells are in the shell header, with no "#line" and no state struct.
    std::string tu = r.cpp;
    if (!optimized)
    {
        check_golden("aot_demo.g1.shell.h", r.shell_header);
        EXPECT_EQ(r.shell_header.find("#line"), std::string::npos);
        EXPECT_EQ(r.shell_header.find("\nstruct hot_state_"), std::string::npos); // only the friend line names it
        EXPECT_NE(r.iface_header.find("#include \"aot_demo.shell.h\"\n"), std::string::npos);
        // The TU without its "#line" lines, for the ODR guard below. A "#line" does not change a definition.
        std::string bare;
        for (size_t b = 0; b < tu.size();)
        {
            const size_t e = std::min(tu.find('\n', b), tu.size() - 1) + 1;
            if (tu.compare(b, 6, "#line ") != 0)
                bare += tu.substr(b, e - b);
            b = e;
        }
        tu = bare;
    }
    // The ODR guard: the text of each class in the header is the same text as in the TU.
    // The owner TU does not include the header, so a class has one definition in each TU.
    const std::string mark = "\n// ---------------------------------------------------------------- class ";
    const std::string& h = optimized ? r.iface_header : r.shell_header;
    size_t count = 0;
    for (size_t b = h.find(mark); b != std::string::npos; ++count)
    {
        const size_t next = h.find(mark, b + 1);
        std::string piece = h.substr(b, next == std::string::npos ? std::string::npos : next - b);
        const size_t ns_end = piece.find("\n} // namespace ");
        if (ns_end != std::string::npos)
            piece.resize(ns_end + 1);
        EXPECT_NE(tu.find(piece), std::string::npos) << "the class text is not in the TU:\n" << piece;
        b = next;
    }
    EXPECT_EQ(count, 3u) << h; // Fighter, Veteran and Spawner
    EXPECT_NE(h.find("#pragma once\n"), std::string::npos) << h;
}
} // namespace

// The plain AOT output of the demo. The shape of plain AOT code must not change.
TEST(GoldenTranslation, AotDemoAot)
{
    golden_aot("aot_demo_aot.g1.cpp", "aot_demo.g1.iface.h", false);
}

// The optimized AOT output of the demo (hotc --aot-optimized): direct dispatch, no slot.
TEST(GoldenTranslation, AotDemoOptimized)
{
    golden_aot("aot_demo_opt.g1.cpp", "aot_demo.g1.opt.iface.h", true);
}

// Plain AOT code: a new field and a new line above the class do not change the shell header.
// The state struct in the interface header changes. So an importer of the shell header does not compile again.
TEST(GoldenTranslation, AotShellHeaderStaysOnAFieldEdit)
{
    hotc::TranslateOptions o = engine_options("aot_demo.hot", 1);
    o.script_name = "aot_demo.hot";
    o.aot = true;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const size_t at = o.script_text.find("    public int hp = 100;\n");
    ASSERT_NE(at, std::string::npos);
    o.script_text.insert(at, "    public int added = 1;\n");
    o.script_text.insert(0, "\n");
    const hotc::TranslateResult r2 = hotc::translate(o);
    ASSERT_TRUE(r2.ok) << r2.diagnostics;
    EXPECT_FALSE(r.shell_header.empty());
    EXPECT_EQ(r2.shell_header, r.shell_header);
    EXPECT_NE(r2.iface_header, r.iface_header);
    EXPECT_NE(r2.iface_header.find("int32_t added;"), std::string::npos) << r2.iface_header;
}

// The interface header has each public type: a struct, an enum, an interface and an attribute struct.
// A body edit of a class method does not change the header, so the host code does not compile again.
TEST(GoldenTranslation, AotIfaceHeaderHasAllPublicTypes)
{
    hotc::TranslateOptions o = engine_options("aot_iface_units/aot_shape_lib.hot", 1);
    o.aot = true;
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    const std::string& h = r.iface_header;
    for (const char* part : {"struct Size {", "static int32_t Size__Area(Size* __self)\n", "enum class Tint",
             "struct Mark {", "struct IShape__iface;", "inline int32_t IShape__Area(", "#ifndef HOT_IFACE_CLASSES_ONLY"})
        EXPECT_NE(h.find(part), std::string::npos) << part << "\n" << h;
    const size_t at = o.script_text.find("return 9;");
    ASSERT_NE(at, std::string::npos);
    o.script_text.replace(at, 9, "return 7;");
    const hotc::TranslateResult r2 = hotc::translate(o);
    ASSERT_TRUE(r2.ok) << r2.diagnostics;
    EXPECT_NE(r2.cpp, r.cpp);
    EXPECT_EQ(r2.iface_header, h);
}

// Cross-module access (modules step 3). "xmod_use.hot" imports "xmod_lib.hot". The owner registers
// its free functions and static methods (Registry::add_fn). The importer calls them through
// hot::call_fn and reads and writes the module variable through hot::mod_var. A method and a
// property of the imported class are slot calls, a field is hot::field and "new" is hot::construct.
// The importer has no record, no state and no body of the imported class.
// The import text comes from TranslateOptions::modules, so the unit name has no absolute path.
TEST(GoldenTranslation, CrossModuleOwner)
{
    golden_one("xmod_lib");
}

// A "ref" call on an object of an imported class binds to a "ref" local. An assignment to the
// receiver ends the ref.
TEST(GoldenTranslation, CrossModuleRefCall)
{
    const std::string lib = read_file(std::string(HOT_SOURCE_DIR) + "/tests/scripts/xmod_ref_lib.hot");
    hotc::TranslateOptions o = engine_options("xmod_ref_use.hot", 1);
    o.script_name = "xmod_ref_use.hot";
    o.modules = {{"xmod_ref_lib.hot", lib}};
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    EXPECT_NE(r.cpp.find("auto& s = "), std::string::npos);

    hotc::TranslateOptions bad = o;
    bad.script_text = "using \"xmod_ref_lib.hot\";\n"
                             "class Reader {\n"
                             "    public void Touch() {\n"
                             "        Shelf shelf = new Shelf();\n"
                             "        ref var s = shelf.At(0);\n"
                             "        shelf = new Shelf();\n"
                             "        s.x = 1;\n"
                             "    }\n"
                             "}\n";
    const hotc::TranslateResult rb = hotc::translate(bad);
    ASSERT_FALSE(rb.ok);
    EXPECT_NE(rb.diagnostics.find("'s' is stale: 'shelf = new Shelf(...)'"), std::string::npos) << rb.diagnostics;
}

TEST(GoldenTranslation, CrossModuleImporter)
{
    hotc::TranslateOptions o = engine_options("xmod_use.hot", 1);
    o.script_name = "xmod_use.hot";
    o.modules = {{"xmod_lib.hot", read_file(std::string(HOT_SOURCE_DIR) + "/tests/scripts/xmod_lib.hot")}};
    const hotc::TranslateResult r = hotc::translate(o);
    ASSERT_TRUE(r.ok) << r.diagnostics;
    check_golden("xmod_use.g1.cpp", r.cpp);
    check_golden("xmod_use.g1.slots", r.slots_out);
    EXPECT_NE(r.cpp.find("hot::call_fn<decltype(hot_fn_twice)>(hot::unit_ref(\"xmod_lib\"), __site, \"twice\""),
        std::string::npos);
    EXPECT_NE(r.cpp.find("hot::mod_var<int32_t>(hot::unit_ref(\"xmod_lib\"), __site, \"counter\")"), std::string::npos);
    EXPECT_NE(r.cpp.find("hot_mv_counter() = hot_mv_counter() + 1;"), std::string::npos);
    EXPECT_NE(r.cpp.find("return hot::call_script<void(hot::PlainObject*, int32_t)>(__self, Box_SLOT_grow, "),
        std::string::npos);
    EXPECT_NE(r.cpp.find("return hot::call_script<int32_t(hot::PlainObject*)>(__self, Box_SLOT_get_Doubled);"),
        std::string::npos);
    EXPECT_NE(r.cpp.find("return hot::field<int32_t>(__s, __site, \"size\");"), std::string::npos);
    EXPECT_NE(r.cpp.find("Box__fld_size(hot::shell_of<Box_Shell>(b, \"Box\")) = "), std::string::npos);
    EXPECT_NE(r.cpp.find("hot::construct<Box_Shell, int32_t>(hot::class_ref(\"Box\"), "), std::string::npos);
    EXPECT_NE(r.cpp.find("__site, \"Box::unit\");"), std::string::npos);
    EXPECT_EQ(r.cpp.find("reg.add(&Box_record"), std::string::npos);
    EXPECT_EQ(r.cpp.find("BoxState_g1"), std::string::npos);
    EXPECT_EQ(r.cpp.find("reg.add_fn(\"Box::unit\""), std::string::npos);
}

// The method modifiers "sealed", "readonly" and "internal".
TEST(GoldenTranslation, ModifierSealed)
{
    golden_one("modifier_sealed_v1");
}

// "sealed class" gives a final shell.
TEST(GoldenTranslation, SealedClass)
{
    golden_one("class_sealed_v1");
}

TEST(GoldenTranslation, ModifierReadonly)
{
    golden_one("modifier_readonly_v1");
}

TEST(GoldenTranslation, ModifierInternal)
{
    golden_one("modifier_internal_v1");
}

// A derived class cannot override a sealed method. A readonly method cannot change the object.
TEST(GoldenTranslation, ModifierDiagnostics)
{
    for (const char* base : {"modifier_sealed_bad", "modifier_readonly_bad"})
    {
        const std::string file = std::string(base) + ".hot";
        hotc::TranslateOptions o = engine_options(file.c_str(), 1);
        o.script_name = file;
        const hotc::TranslateResult r = hotc::translate(o);
        EXPECT_FALSE(r.ok);
        check_golden(std::string(base) + ".diag", r.diagnostics);
    }
}

// An importer calls get_Level and set_Level of a property. It cannot see an internal method.
TEST(GoldenTranslation, ModifierInternalImporter)
{
    for (const char* base : {"modifier_internal_user", "modifier_internal_bad"})
    {
        const std::string file = std::string(base) + ".hot";
        hotc::TranslateOptions o = engine_options(file.c_str(), 1);
        o.script_name = file;
        o.modules = {{"modifier_internal_v1.hot", read_file(std::string(HOT_SOURCE_DIR) + "/tests/scripts/modifier_internal_v1.hot")}};
        const hotc::TranslateResult r = hotc::translate(o);
        if (std::string(base) == "modifier_internal_bad")
        {
            EXPECT_FALSE(r.ok);
            check_golden("modifier_internal_bad.diag", r.diagnostics);
            continue;
        }
        ASSERT_TRUE(r.ok) << r.diagnostics;
        EXPECT_NE(r.cpp.find("Gauge_SLOT_get_Level"), std::string::npos) << r.cpp;
        EXPECT_NE(r.cpp.find("Gauge_SLOT_set_Level"), std::string::npos) << r.cpp;
    }
}

// A readonly method cannot write through a handle or a pointer field, a "ref" return or a "ref" argument.
// A write through a parameter and a read are legal.
TEST(GoldenTranslation, ModifierReadonlyIndirect)
{
    const std::string file = "modifier_readonly_indirect.hot";
    hotc::TranslateOptions o = engine_options(file.c_str(), 1);
    o.script_name = file;
    const hotc::TranslateResult r = hotc::translate(o);
    check_golden("modifier_readonly_indirect.diag", r.diagnostics);
}
