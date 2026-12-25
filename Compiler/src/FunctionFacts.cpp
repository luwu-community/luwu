// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "FunctionFacts.h"

#include "Facts.h"

#include "Luau/DenseHash.h"

#include <algorithm>
#include <deque>

LUAU_FASTFLAG(LuwuDoExpr)

namespace Luau
{
namespace Compile
{

// The order functions are compiled in: a function is added when the walk leaves it, after every function inside it.
// Type function bodies aren't compiled, so nothing in them is added.
struct FunctionOrder
{
    static constexpr const char* kName = "FunctionOrder";

    using Handles = NodeKinds<AstExprFunction, AstStatClass, AstStatTypeFunction>;
    using Ignores = Concat<NodeKinds<AstExprGlobal>, OrdinaryNodeKinds>;

    // Luwu Classes (rfcs/classes): an explicit `__init` compiles every field default into its prologue
    // (classInitFieldDefaults), so a function expression in a default is used by `__init` and has to be added before
    // it: a class adds the functions in its defaults first, then its methods' in declaration order. The walk meets
    // them in declaration order, so each class buffers its methods' functions until the walk leaves the class.
    struct ClassFrame
    {
        AstStatClass* decl;
        DenseHashSet<AstExprFunction*> methods{nullptr};
        std::vector<AstExprFunction*> methodFunctions;
    };

    std::vector<AstExprFunction*>& functions;
    bool& hasNativeFunction;

    // `targets` points into these frames. A deque doesn't move them when a class declared inside a method adds a frame.
    std::deque<ClassFrame> classes;
    // Where a finished function goes: `functions`, or the method buffer of the class the function is a method of
    std::vector<std::vector<AstExprFunction*>*> targets;
    // How many type functions the walk is inside
    size_t typeFunctions = 0;
    // How many nodes of unknown kinds the walk is inside: functions in them are still added, in walk order
    size_t unknownNodes = 0;

    FunctionOrder(std::vector<AstExprFunction*>& functions, bool& hasNativeFunction)
        : functions(functions)
        , hasNativeFunction(hasNativeFunction)
    {
        // preallocate the result; this works around std::vector's inefficient growth policy for small arrays
        functions.reserve(16);
        targets.push_back(&functions);
    }

    bool isMethodOfInnermostClass(AstExprFunction* node) const
    {
        return !classes.empty() && classes.back().methods.contains(node);
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        if (typeFunctions > 0)
            return;

        if (isMethodOfInnermostClass(node))
            targets.push_back(&classes.back().methodFunctions);
    }

    void exit(AstExprFunction* node, WalkContext& context)
    {
        if (typeFunctions > 0)
            return;

        // this makes sure all functions that are used when compiling this one have been already added to the vector
        LUAU_ASSERT(functions.end() == std::find(functions.begin(), functions.end(), node));
        targets.back()->push_back(node);

        if (!hasNativeFunction && node->hasNativeAttribute())
            hasNativeFunction = true;

        if (isMethodOfInnermostClass(node))
            targets.pop_back();
    }

    void enter(AstStatClass* node, WalkContext& context)
    {
        if (typeFunctions > 0)
            return;

        ClassFrame& frame = classes.emplace_back();
        frame.decl = node;
        for (const AstClassMember& member : node->members)
        {
            if (const AstClassMethod* method = member.get_if<AstClassMethod>())
                frame.methods.insert(method->function);
        }
    }

    void exit(AstStatClass* node, WalkContext& context)
    {
        if (typeFunctions > 0)
            return;

        LUAU_ASSERT(!classes.empty() && classes.back().decl == node);
        std::vector<AstExprFunction*>& target = *targets.back();
        target.insert(target.end(), classes.back().methodFunctions.begin(), classes.back().methodFunctions.end());
        classes.pop_back();
    }

    void enter(AstStatTypeFunction* node, WalkContext& context)
    {
        typeFunctions++;
    }

    void exit(AstStatTypeFunction* node, WalkContext& context)
    {
        typeFunctions--;
    }

    // Functions inside an unknown node are still compiled, so they're added like any other
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(FunctionOrder);

std::unique_ptr<ErasedFact> makeFunctionOrderFact(std::vector<AstExprFunction*>& functions, bool& hasNativeFunction)
{
    return std::make_unique<ErasedFactOf<FunctionOrder>>(functions, hasNativeFunction);
}

void gatherFunctionsIn(AstNode* root, std::vector<AstExprFunction*>& functions)
{
    bool hasNativeFunction = false;
    FunctionOrder fact{functions, hasNativeFunction};
    NodeIndex index;
    FactsWalk<FunctionOrder> walk{index, fact};
    walk.run(root);
}

// Records the functions declared as `function name()`, whose name is a global
struct GlobalFunctions
{
    static constexpr const char* kName = "GlobalFunctions";

    using Handles = NodeKinds<AstStatFunction>;
    using Ignores =
        Concat<NodeKinds<AstExprGlobal, AstExprFunction, AstStatClass, AstStatTypeFunction>, Without<OrdinaryNodeKinds, AstStatFunction>>;

    DenseHashSet<AstExprFunction*>& globalFunctions;

    explicit GlobalFunctions(DenseHashSet<AstExprFunction*>& globalFunctions)
        : globalFunctions(globalFunctions)
    {
    }

    void enter(AstStatFunction* node, WalkContext& context)
    {
        if (node->name->is<AstExprGlobal>())
            globalFunctions.insert(node->func);
    }

    // Only a function statement declares a global function. Every one is classified.
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(GlobalFunctions);

std::unique_ptr<ErasedFact> makeGlobalFunctionsFact(DenseHashSet<AstExprFunction*>& globalFunctions)
{
    return std::make_unique<ErasedFactOf<GlobalFunctions>>(globalFunctions);
}

// Records whether the code reads `getfenv` or `setfenv`
struct FenvUses
{
    static constexpr const char* kName = "FenvUses";

    using Handles = NodeKinds<AstExprGlobal>;
    using Ignores = Concat<NodeKinds<AstExprFunction, AstStatClass, AstStatTypeFunction>, OrdinaryNodeKinds>;

    bool& getfenvUsed;
    bool& setfenvUsed;

    FenvUses(bool& getfenvUsed, bool& setfenvUsed)
        : getfenvUsed(getfenvUsed)
        , setfenvUsed(setfenvUsed)
    {
    }

    void enter(AstExprGlobal* node, WalkContext& context)
    {
        if (node->name == "getfenv")
            getfenvUsed = true;
        if (node->name == "setfenv")
            setfenvUsed = true;
    }

    // Only globals name getfenv and setfenv, and every global is classified
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(FenvUses);

std::unique_ptr<ErasedFact> makeFenvUsesFact(bool& getfenvUsed, bool& setfenvUsed)
{
    return std::make_unique<ErasedFactOf<FenvUses>>(getfenvUsed, setfenvUsed);
}

// Collects what each function's body has, for FunctionContents
struct FunctionContentsFact
{
    static constexpr const char* kName = "FunctionContentsFact";

    using Handles = NodeKinds<AstExprLocal, AstExprFunction, AstStatClass, AstStatBlock, AstStatReturn>;
    using Ignores = Concat<NodeKinds<AstExprGlobal, AstStatTypeFunction>, Without<OrdinaryNodeKinds, AstStatBlock, AstExprLocal, AstStatReturn>>;

    using Contents = FunctionContents::Contents;

    struct Frame
    {
        AstExprFunction* function;
        // False for a function an earlier walk recorded
        bool records;
        // Whether the walk is in the function's body, past its parameters' defaults
        bool inBody;
        // How many classes the walk is inside in this function: their field defaults compile into other functions
        size_t classes;
    };

    DenseHashMap<AstExprFunction*, Contents>& functions;
    // Where the contents of code outside every function go, or null when the walk starts inside a function
    Contents* outside;
    // How many classes the walk is inside outside every function
    size_t outsideClasses = 0;
    std::vector<Frame> frames;

    FunctionContentsFact(DenseHashMap<AstExprFunction*, Contents>& functions, Contents* outside)
        : functions(functions)
        , outside(outside)
    {
    }

    // The contents of the function the walk is in; null for a function an earlier walk recorded
    Contents* current()
    {
        if (frames.empty())
            return outsideClasses == 0 ? outside : nullptr;

        // Looked up each time: inserting a function can move the map's entries
        Frame& frame = frames.back();
        bool recording = frame.records && frame.inBody && frame.classes == 0;
        return recording ? &functions[frame.function] : nullptr;
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        markNestedFunction();

        bool known = functions.contains(node);
        functions[node];
        frames.push_back({node, !known, false, 0});
    }

    void exit(AstExprFunction* node, WalkContext& context)
    {
        LUAU_ASSERT(!frames.empty() && frames.back().function == node);
        frames.pop_back();
    }

    // Marks the function around the walk's position as having a nested function, wherever in it the walk is
    void markNestedFunction()
    {
        if (frames.empty())
        {
            if (outside)
                outside->nestedFunctions = true;
        }
        else if (frames.back().records)
        {
            functions[frames.back().function].nestedFunctions = true;
        }
    }

    void enter(AstStatBlock* node, WalkContext& context)
    {
        if (!frames.empty() && frames.back().function->body == node)
            frames.back().inBody = true;
    }

    void enter(AstStatClass* node, WalkContext& context)
    {
        if (frames.empty())
            outsideClasses++;
        else
            frames.back().classes++;
    }

    void exit(AstStatClass* node, WalkContext& context)
    {
        if (frames.empty())
            outsideClasses--;
        else
            frames.back().classes--;
    }

    void enter(AstExprLocal* node, WalkContext& context)
    {
        if (!node->upvalue)
            return;

        if (Contents* contents = current())
            contents->upvalueReads.push_back(node);
    }

    void enter(AstStatReturn* node, WalkContext& context)
    {
        if (!returnsFromFunction(context))
            return;

        if (Contents* contents = current())
            contents->returns.push_back(node);
    }

    // Whether only statements separate the return from the function around it. A return in an expression that holds
    // statements doesn't return from the function.
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a `do` expression can `return` from anywhere inside an
    // expression, so with LuwuDoExpr every return belongs to the innermost function around it.
    static bool returnsFromFunction(WalkContext& context)
    {
        if (FFlag::LuwuDoExpr)
            return true;

        const std::vector<WalkedNode>& nodes = context.index.nodes();
        for (uint32_t number = nodes[context.number()].parent; number != kNoNode; number = nodes[number].parent)
        {
            AstNode* ancestor = nodes[number].node;
            if (ancestor->is<AstExprFunction>())
                return true;
            if (ancestor->asExpr())
                return false;
        }
        return true;
    }

    // An unknown node's contents are still found below it. A return under an unknown expression doesn't count, since
    // returnsFromFunction stops at any expression.
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(FunctionContentsFact);

void FunctionContents::gather(AstNode* node)
{
    FunctionContentsFact fact{functions, node == root ? &main : nullptr};
    NodeIndex index;
    FactsWalk<FunctionContentsFact> walk{index, fact};
    walk.run(node);
}

const FunctionContents::Contents& FunctionContents::contentsOf(AstExprFunction* func)
{
    if (!gathered)
    {
        gather(root);
        gathered = true;
    }

    if (func->body == root)
        return main;

    if (const Contents* known = functions.find(func))
        return *known;

    gather(func);
    return functions[func];
}

const std::vector<AstExprLocal*>& FunctionContents::upvalueReadsOf(AstExprFunction* func)
{
    return contentsOf(func).upvalueReads;
}

const std::vector<AstStatReturn*>& FunctionContents::returnsOf(AstExprFunction* func)
{
    return contentsOf(func).returns;
}

bool FunctionContents::hasNestedFunctions(AstExprFunction* func)
{
    return contentsOf(func).nestedFunctions;
}

std::unique_ptr<ErasedFact> FunctionContents::moduleFact()
{
    LUAU_ASSERT(!gathered);
    gathered = true;
    return std::make_unique<ErasedFactOf<FunctionContentsFact>>(functions, &main);
}

// Collects the non-upvalue local reads and functions in an expression, without entering the functions
struct DirectLocalUsesFact
{
    static constexpr const char* kName = "DirectLocalUsesFact";

    using Handles = NodeKinds<AstExprLocal, AstExprFunction>;
    using Ignores = Concat<NodeKinds<AstExprGlobal, AstStatClass, AstStatTypeFunction>, Without<OrdinaryNodeKinds, AstExprLocal>>;

    std::vector<DirectLocalUse>& uses;
    // How many functions the walk is inside
    size_t functions = 0;

    explicit DirectLocalUsesFact(std::vector<DirectLocalUse>& uses)
        : uses(uses)
    {
    }

    void enter(AstExprLocal* node, WalkContext& context)
    {
        if (functions == 0 && !node->upvalue)
            uses.push_back({node, nullptr});
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        if (functions == 0)
            uses.push_back({nullptr, node});
        functions++;
    }

    void exit(AstExprFunction* node, WalkContext& context)
    {
        functions--;
    }

    // An unknown node's local reads are still found below it
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(DirectLocalUsesFact);

void findDirectLocalUses(AstExpr* expr, std::vector<DirectLocalUse>& uses)
{
    DirectLocalUsesFact fact{uses};
    NodeIndex index;
    FactsWalk<DirectLocalUsesFact> walk{index, fact};
    walk.run(expr);
}

} // namespace Compile
} // namespace Luau
