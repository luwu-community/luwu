// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include <vector>

namespace Luau
{
namespace Compile
{

// The functions to compile, in an order where every function comes after the functions it creates. For example,
// `function foo() return function() end end` gives [0] = the anonymous function and [1] = foo. Sets
// `hasNativeFunction` when one of them has the `@native` attribute.
void gatherFunctions(AstNode* root, std::vector<AstExprFunction*>& functions, bool& hasNativeFunction);

// Whether the code reads the globals `getfenv` and `setfenv`, which disable some optimizations
void findFenvUses(AstNode* root, bool& getfenvUsed, bool& setfenvUsed);

// Each function's reads of upvalues in its body, in walk order. Reads in a nested function belong to that function, and
// reads in a class's field defaults belong to the functions the defaults compile into.
class FunctionUpvalueReads
{
public:
    // The module's statements. The walk happens the first time a function's reads are asked for.
    explicit FunctionUpvalueReads(AstStatBlock* root)
        : root(root)
    {
    }

    // The function's reads. A function the module doesn't have, like one the compiler synthesized, is walked on its
    // own. The main function, whose body is the module, reads no upvalues.
    const std::vector<AstExprLocal*>& readsOf(AstExprFunction* func);

private:
    void gather(AstNode* node);

    AstStatBlock* root;
    bool gathered = false;
    DenseHashMap<AstExprFunction*, std::vector<AstExprLocal*>> reads{nullptr};
    std::vector<AstExprLocal*> none;
};

// A local read in an expression or a function the expression creates, without looking inside the function
struct DirectLocalUse
{
    AstExprLocal* read = nullptr;
    AstExprFunction* function = nullptr;
};

// The reads of non-upvalue locals and the functions directly in `expr`, in walk order
void findDirectLocalUses(AstExpr* expr, std::vector<DirectLocalUse>& uses);

} // namespace Compile
} // namespace Luau
