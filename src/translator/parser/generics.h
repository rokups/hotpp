// Script generics (doc/generics.md). The parser instantiates each generic declaration once for
// each set of type arguments that the module uses (monomorphization). An instantiation is a plain
// struct, class or free function with a generated name ("Box_G_int"). The later passes see only
// plain declarations.
#pragma once

#include "../ast.h"
#include "../diag.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hotc
{

// A generic declaration at file level: "struct Box<T> { }", "class Stack<T> { }" or
// "T first<T>(T a, T b) { }". The scan removes the parameter list from the parse text.
// One named type of a clause "where T : Shape, IDraw" (doc/generics.md). The scan keeps the span
// of the type in the script. The parser reads the tree from it. Each instantiation is checked.
struct GenericConstraint
{
    std::string param;
    ast::TypeRef type;
    uint32_t begin = 0, end = 0; // the span of the type
};

struct GenericDecl
{
    enum class Kind
    {
        Struct,
        Class,
        Fn
    };
    Kind kind = Kind::Struct;
    std::string name;
    std::vector<std::string> params;
    std::vector<GenericConstraint> constraints;
    uint32_t item_begin = 0, item_end = 0; // the byte range of the whole declaration
    uint32_t name_pos = 0;
    // Fn: the trees of the parameters and of the return type. A type parameter is a plain name in
    // them. The syntax pass sets them. The inference of a call reads them.
    std::vector<ast::TypeRef> param_trees;
    ast::TypeRef ret_tree;
};

// One instantiation: a generic and the canonical text of each type argument.
struct GenericInst
{
    size_t decl = 0;
    std::vector<std::string> args;
    std::vector<ast::TypeRef> arg_trees; // the trees of "args": the type aliases of the instantiation
    std::string mangled; // the name of the plain declaration
    std::string display = {}; // the name in messages: "Box<int>"
    uint32_t pos = 0; // the first use
    int depth = 0; // 1 for a use in plain code, n + 1 for a use in an instantiation of depth n
};

// The largest depth of an instantiation in an instantiation.
inline constexpr int kMaxGenericDepth = 16;

// The generics of one parse. The parser makes it current (generic_context) while it reads the
// types and the bodies. apply_aliases and split_name then replace each use by the generated name.
struct GenericContext
{
    std::vector<GenericDecl> decls;
    std::vector<GenericInst> insts;
    std::vector<GenericInst> dry; // the uses of the syntax pass: they add no instantiation
    Diagnostics* diag = nullptr;
    const LineMap* map = nullptr;
    // The names of the file-level declarations. A generated name must not be one of them.
    std::set<std::string> names;
    // False while the parser reads a generic declaration for its syntax only: a use is then
    // checked but it adds no instantiation.
    bool record = true;
    int depth = 0; // the depth of the instantiation that the parser reads now, 0 for plain code
    uint32_t at = 0; // the position for an error of a use that has no own position
    // The generic functions with no type arguments, by position. The inference removes each call
    // (infer_generic_calls). Each other use is an error (report_bare_fns).
    std::map<uint32_t, std::string> bare_fns;

    const GenericDecl* find(const std::string& name) const;
    // A use "name<args>". "args" are the canonical trees of the type arguments. The key of an
    // argument is render(arg, raw_arrays). The result is the generated name, or empty when the
    // use has an error.
    std::string use(const std::string& name, const std::vector<ast::TypeRef>& args, uint32_t pos, bool raw_arrays);
    // A use of the generic "name" with no type arguments: an error.
    void bare(const std::string& name, uint32_t pos);
    void error(uint32_t pos, std::string msg) const;
};

// Infers the type arguments of each call "name(args)" of a generic function with no type
// arguments, in the bodies of "cls" or in "fn" (doc/generics.md). The trees of the arguments
// give the type arguments. The callee then names the instantiation. "script" gives the
// declarations. When gen.record is false, the calls are only removed from gen.bare_fns.
void infer_generic_calls(GenericContext& gen, const ast::Script& script, ast::ClassDef* cls, ast::Method* fn);
// Reports each use in gen.bare_fns that is not a call with inferred type arguments.
void report_bare_fns(GenericContext& gen);

// The current context of this thread, or null.
GenericContext*& generic_context();

// Finds the generic declarations of a ".hot" text. The first byte has the position "origin". Each parameter list of a declaration becomes
// blank in "text" (the offsets stay). Reports the forms that version 1 does not support.
std::vector<GenericDecl> scan_generics(std::string& text, uint32_t origin, const LineMap& map, Diagnostics& diag);

// The positions of each use "name<" in a ".hot" text, outside comments and literals.
std::vector<uint32_t> find_generic_uses(const std::string& text, uint32_t origin, const std::string& name);

// The display form of a canonical type text: "std::string" gives "std.string".
std::string display_type(const std::string& t);

} // namespace hotc
