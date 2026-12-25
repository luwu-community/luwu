// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include <memory>
#include <vector>

namespace Luau
{
namespace Compile
{

class ErasedFact;

// The functions to compile, in an order where every function comes after the functions it creates. For example,
// `function foo() return function() end end` gives [0] = the anonymous function and [1] = foo. Sets
// `hasNativeFunction` when one of them has the `@native` attribute.
std::unique_ptr<ErasedFact> makeFunctionOrderFact(std::vector<AstExprFunction*>& functions, bool& hasNativeFunction);

// The functions declared as `function name()`, whose name is a global
std::unique_ptr<ErasedFact> makeGlobalFunctionsFact(DenseHashSet<AstExprFunction*>& globalFunctions);

// The functions in `root`'s subtree, `root` included, in the order makeFunctionOrderFact's fact gives
void gatherFunctionsIn(AstNode* root, std::vector<AstExprFunction*>& functions);

// Whether the code reads the globals `getfenv` and `setfenv`, which disable some optimizations
std::unique_ptr<ErasedFact> makeFenvUsesFact(bool& getfenvUsed, bool& setfenvUsed);

// What each function's body has: its reads of upvalues and its return statements, in walk order. What a nested
// function has belongs to that function, and reads in a class's field defaults belong to the functions the defaults
// compile into.
class FunctionContents
{
public:
    // The module's statements. The walk happens the first time a function's contents are asked for.
    explicit FunctionContents(AstStatBlock* root)
        : root(root)
    {
    }

    // The lists below stay valid only until the next call: asking about a function the module doesn't have adds it.

    // The function's reads of upvalues.
    const std::vector<AstExprLocal*>& upvalueReadsOf(AstExprFunction* func);

    // The function's return statements that only statements separate from its body, the ones that return from it
    const std::vector<AstStatReturn*>& returnsOf(AstExprFunction* func);

    // Whether a function expression is in the function's body or its parameters' defaults, class members included
    bool hasNestedFunctions(AstExprFunction* func);

    // The fact that records the module's functions, for a walk of the module that other facts share. Without it, the
    // first question walks the module.
    std::unique_ptr<ErasedFact> moduleFact();

    struct Contents
    {
        std::vector<AstExprLocal*> upvalueReads;
        std::vector<AstStatReturn*> returns;
        bool nestedFunctions = false;
    };

private:
    // A function the module doesn't have, like one the compiler synthesized, is walked on its own
    const Contents& contentsOf(AstExprFunction* func);
    void gather(AstNode* node);

    AstStatBlock* root;
    bool gathered = false;
    DenseHashMap<AstExprFunction*, Contents> functions{nullptr};
    // The main function's, from the module walk
    Contents main;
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
