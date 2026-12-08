// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The reverse mapper: a C++ type of libclang to the Hot++ form of the type (design 04, table
// "Result for each C++ type"). The mapper reads the clang type and builds a TypeRef. It does not
// read type text. render() (ast.h) makes the text of the result.
#pragma once

#include "ast.h"
#include "types.h"

#include <clang-c/Index.h>

namespace hotc
{

// Where the C++ type is written. A "const T&" is "in T" for a parameter and "out T" for a result.
enum class FormPos
{
    Param,
    Result,
    Field
};

using Types = TypeModel;

// The Hot++ form of the C++ type "t". The modifier of the form ("ref", "in", "out") is in "mode".
// A "const" of a pointee is the word "readonly" in "words".
ast::TypeRef hot_form(CXType t, FormPos pos, const Types& types);

// The form "r" of hot_form() with an empty model, mapped again with the model "types": a counted
// pointer becomes "T" or "Weak<T>", a counted class by value becomes "Value<T>", the optional of the
// project becomes "X?". A mode keeps the form. The parse of the native bases has no stubs.
ast::TypeRef with_model(ast::TypeRef r, const Types& types);

// The script text of a form: "in Urho3D.Node", "readonly char*", "std.vector<int>".
std::string form_text(const ast::TypeRef& t);

// True when the method has an inline body that is one "return" of a field path of "this":
// no call and no pointer step. Out-of-line and other bodies are not stable.
bool is_stable_getter(CXCursor method);

} // namespace hotc
