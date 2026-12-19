// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "FunctionFacts.h"

#include "Facts.h"

#include "Luau/DenseHash.h"

#include <algorithm>

namespace Luau
{
namespace Compile
{

// Every node kind but functions, classes, type functions and globals
using FunctionAndGlobalIgnores = NodeKinds<
    AstAttr,
    AstGenericType,
    AstGenericTypePack,
    AstExprGroup,
    AstExprConstantNil,
    AstExprConstantBool,
    AstExprConstantNumber,
    AstExprConstantInteger,
    AstExprConstantString,
    AstExprLocal,
    AstExprVarargs,
    AstExprCall,
    AstExprIndexName,
    AstExprIndexExpr,
    AstExprTable,
    AstExprUnary,
    AstExprBinary,
    AstExprTypeAssertion,
    AstExprIfElse,
    AstExprInterpString,
    AstExprInstantiate,
    AstExprError,
    AstStatBlock,
    AstStatIf,
    AstStatWhile,
    AstStatRepeat,
    AstStatBreak,
    AstStatContinue,
    AstStatReturn,
    AstStatExpr,
    AstStatLocal,
    AstStatFor,
    AstStatForIn,
    AstStatAssign,
    AstStatCompoundAssign,
    AstStatFunction,
    AstStatLocalFunction,
    AstStatTypeAlias,
    AstStatDeclareGlobal,
    AstStatDeclareFunction,
    AstStatDeclareExternType,
    AstStatError>;

// The order functions are compiled in: a function is added when the walk leaves it, after every function inside it.
// Type function bodies aren't compiled, so nothing in them is added.
struct FunctionOrder
{
    static constexpr const char* kName = "FunctionOrder";

    using Handles = NodeKinds<AstExprFunction, AstStatClass, AstStatTypeFunction>;
    using Ignores = Concat<NodeKinds<AstExprGlobal>, FunctionAndGlobalIgnores>;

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
    bool hasNativeFunction = false;

    std::vector<ClassFrame> classes;
    // Where a finished function goes: `functions`, or the method buffer of the class the function is a method of
    std::vector<std::vector<AstExprFunction*>*> targets;
    // How many type functions the walk is inside
    size_t typeFunctions = 0;
    // How many nodes of unknown kinds the walk is inside: functions in them are still added, in walk order
    size_t unknownNodes = 0;

    explicit FunctionOrder(std::vector<AstExprFunction*>& functions)
        : functions(functions)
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

void gatherFunctions(AstNode* root, std::vector<AstExprFunction*>& functions, bool& hasNativeFunction)
{
    FunctionOrder order{functions};
    NodeIndex index;
    FactsWalk<FunctionOrder> walk{index, order};
    walk.run(root);

    LUAU_ASSERT(order.classes.empty() && order.targets.size() == 1);
    hasNativeFunction = order.hasNativeFunction;
}

// Records whether the code reads `getfenv` or `setfenv`
struct FenvUses
{
    static constexpr const char* kName = "FenvUses";

    using Handles = NodeKinds<AstExprGlobal>;
    using Ignores = Concat<NodeKinds<AstExprFunction, AstStatClass, AstStatTypeFunction>, FunctionAndGlobalIgnores>;

    bool getfenvUsed = false;
    bool setfenvUsed = false;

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

void findFenvUses(AstNode* root, bool& getfenvUsed, bool& setfenvUsed)
{
    FenvUses uses;
    NodeIndex index;
    FactsWalk<FenvUses> walk{index, uses};
    walk.run(root);

    getfenvUsed = uses.getfenvUsed;
    setfenvUsed = uses.setfenvUsed;
}

// Collects the upvalue reads of each function's body
struct UpvalueReadsFact
{
    static constexpr const char* kName = "UpvalueReadsFact";

    using Handles = NodeKinds<AstExprLocal, AstExprFunction, AstStatClass, AstStatBlock>;
    using Ignores = Concat<NodeKinds<AstExprGlobal, AstStatTypeFunction>, Without<FunctionAndGlobalIgnores, AstStatBlock, AstExprLocal>>;

    struct Frame
    {
        AstExprFunction* function;
        // Whether the walk is in the function's body, past its parameters' defaults
        bool inBody;
        // How many classes the walk is inside in this function: their field defaults compile into other functions
        size_t classes;
        // False for a function an earlier walk recorded already
        bool records;
    };

    DenseHashMap<AstExprFunction*, std::vector<AstExprLocal*>>& reads;
    std::vector<Frame> frames;

    explicit UpvalueReadsFact(DenseHashMap<AstExprFunction*, std::vector<AstExprLocal*>>& reads)
        : reads(reads)
    {
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        bool known = reads.contains(node);
        frames.push_back({node, false, 0, !known});
        reads[node];
    }

    void exit(AstExprFunction* node, WalkContext& context)
    {
        LUAU_ASSERT(!frames.empty() && frames.back().function == node);
        frames.pop_back();
    }

    void enter(AstStatBlock* node, WalkContext& context)
    {
        if (!frames.empty() && frames.back().function->body == node)
            frames.back().inBody = true;
    }

    void enter(AstStatClass* node, WalkContext& context)
    {
        if (!frames.empty())
            frames.back().classes++;
    }

    void exit(AstStatClass* node, WalkContext& context)
    {
        if (!frames.empty())
            frames.back().classes--;
    }

    void enter(AstExprLocal* node, WalkContext& context)
    {
        if (!node->upvalue || frames.empty())
            return;

        Frame& frame = frames.back();
        if (frame.records && frame.inBody && frame.classes == 0)
            reads[frame.function].push_back(node);
    }

    // Reads in an unknown node are still reads of the function around it
    void fallback(AstNode* node, WalkContext& context, bool entering) {}
};

LUWU_REGISTER_FACT(UpvalueReadsFact);

void FunctionUpvalueReads::gather(AstNode* root)
{
    UpvalueReadsFact fact{reads};
    NodeIndex index;
    FactsWalk<UpvalueReadsFact> walk{index, fact};
    walk.run(root);
}

const std::vector<AstExprLocal*>& FunctionUpvalueReads::readsOf(AstExprFunction* func)
{
    if (func->body == root)
        return none;

    if (!gathered)
    {
        gather(root);
        gathered = true;
    }

    if (const std::vector<AstExprLocal*>* known = reads.find(func))
        return *known;

    gather(func);
    return reads[func];
}

// Collects the non-upvalue local reads and functions in an expression, without entering the functions
struct DirectLocalUsesFact
{
    static constexpr const char* kName = "DirectLocalUsesFact";

    using Handles = NodeKinds<AstExprLocal, AstExprFunction>;
    using Ignores = Concat<NodeKinds<AstExprGlobal, AstStatClass, AstStatTypeFunction>, Without<FunctionAndGlobalIgnores, AstExprLocal>>;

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
