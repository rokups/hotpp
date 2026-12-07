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

} // namespace hotc
