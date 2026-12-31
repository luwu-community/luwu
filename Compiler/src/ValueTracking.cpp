// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "ValueTracking.h"

#include "Facts.h"

#include "Luau/Lexer.h"

namespace Luau
{
namespace Compile
{

// Luwu unified AST walk: a fact of the module walk, where upstream has a visitor. Records each local's initial value and
// whether it's written, and which globals are written
struct ValueFacts
{
    static constexpr const char* kName = "ValueFacts";

    using Handles = NodeKinds<AstExprLocal, AstExprGlobal, AstStatLocal, AstStatLocalFunction, AstExprFunction, AstStatClass>;
    using Ignores = NodeKinds<
        AstAttr,
        AstGenericType,
        AstGenericTypePack,
        AstExprGroup,
        AstExprConstantNil,
        AstExprConstantBool,
        AstExprConstantNumber,
        AstExprConstantInteger,
        AstExprConstantString,
        AstExprVarargs,
        AstExprCall,
        AstExprIndexName,
        AstExprIndexExpr,
        AstExprTable,
        AstExprUnary,
        AstExprBinary,
        AstExprCompareChain,
        AstExprTypeAssertion,
        AstExprIfElse,
        AstExprInterpString,
        AstExprInstantiate,
        AstExprSelfClass,
        AstExprDo,
        AstExprMatchPattern,
        AstExprMatch,
        AstExprTableComprehension,
        AstExprTry,
        AstExprPop,
        AstStatPush,
        AstExprOkStep,
        AstExprOkTest,
        AstExprOkChain,
        AstExprOkCoalesce,
        AstStatOkAssign,
        AstExprGlobDestructure,
        AstExprError,
        AstStatBlock,
        AstStatIf,
        AstStatWhile,
        AstStatRepeat,
        AstStatBreak,
        AstStatContinue,
        AstStatReturn,
        AstStatExpr,
        AstStatFor,
        AstStatForIn,
        AstStatAssign,
        AstStatCompoundAssign,
        AstStatFunction,
        AstStatTypeAlias,
        AstStatTypeFunction,
        AstStatDeclareGlobal,
        AstStatDeclareFunction,
        AstStatDeclareExternType,
        AstStatDeclareClass,
        AstStatGive,
        AstStatComprehensionItem,
        AstStatMatch,
        AstStatError>;

    DenseHashMap<AstName, Global>& globals;
    DenseHashMap<AstLocal*, Variable>& variables;
    DenseHashMap<AstName, AstLocal*>& classLocals;

    // How many class declarations the walk is inside while classes are disabled: nothing in them is recorded
    size_t disabledClasses = 0;
    // How many nodes the walk is inside whose kind this fact doesn't know
    size_t unknownNodes = 0;

    ValueFacts(DenseHashMap<AstName, Global>& globals, DenseHashMap<AstLocal*, Variable>& variables, DenseHashMap<AstName, AstLocal*>& classLocals)
        : globals(globals)
        , variables(variables)
        , classLocals(classLocals)
    {
    }

    void enter(AstExprLocal* node, WalkContext& context)
    {
        // A const local can't be written by any syntax, so an unknown node doesn't write it either
        bool mayBeWritten = unknownNodes > 0 && !node->local->isConst;
        bool written = context.isWriteTarget() || mayBeWritten;
        if (disabledClasses > 0 || !written)
            return;

        Variable& variable = variables[node->local];
        variable.written = true;

        // an upvalue reference is a write from a function nested inside the declaring one, which can
        // run whenever that function is called -- no region of the declaring function excludes it
        if (node->upvalue)
            variable.writtenByNestedFunction = true;
    }

    void enter(AstExprGlobal* node, WalkContext& context)
    {
        bool written = context.isWriteTarget() || unknownNodes > 0;
        if (disabledClasses > 0 || !written)
            return;

        globals[node->name] = Global::Written;
    }

    void enter(AstStatLocal* node, WalkContext& context)
    {
        if (disabledClasses > 0)
            return;

        for (size_t i = 0; i < node->vars.size && i < node->values.size; ++i)
            variables[node->vars.data[i]].init = node->values.data[i];

        for (size_t i = node->values.size; i < node->vars.size; ++i)
            variables[node->vars.data[i]].init = nullptr;
    }

    void enter(AstStatLocalFunction* node, WalkContext& context)
    {
        if (disabledClasses > 0)
            return;

        variables[node->name].init = node->func;
    }

    void enter(AstExprFunction* node, WalkContext& context)
    {
        if (disabledClasses > 0)
            return;

        for (AstLocal* arg : node->args)
            variables[arg].init = nullptr;
    }

    void enter(AstStatClass* decl, WalkContext& context)
    {
        if (disabledClasses > 0 || !FFlag::LuwuClasses)
        {
            disabledClasses++;
            return;
        }

        // Luwu Classes (rfcs/classes): code reads a declaration in a function or block through its local, not by name
        if (decl->bindsLocal())
        {
            (void)variables[decl->name];
            return;
        }

        // Unlike AstStatLocalFunction, we don't mark this local written just for existing --
        // a class's own hoisting placeholder write is not a real mutation (see
        // Compiler::classLocalFinalized). Only a genuine reassignment via AstStatAssign/
        // AstStatCompoundAssign elsewhere should mark this local written. We still have to touch
        // `variables` so the entry exists (defaulting to unwritten) for shouldShareClosure's lookup.
        classLocals[decl->name->name] = decl->name;
        (void)variables[decl->name];
    }

    void exit(AstStatClass* decl, WalkContext& context)
    {
        if (disabledClasses > 0)
            disabledClasses--;
    }

    // A node kind this fact doesn't know might write any local or global in it, so they all count as written, except
    // const locals. Upvalues among them count as written by a nested function.
    void fallback(AstNode* node, WalkContext& context, bool entering)
    {
        if (entering)
            unknownNodes++;
        else
            unknownNodes--;
    }
};

LUWU_REGISTER_FACT(ValueFacts);

void assignMutable(DenseHashMap<AstName, Global>& globals, const AstNameTable& names, const char* const* mutableGlobals)
{
    if (AstName name = names.get("_G"); name.value)
        globals[name] = Global::Mutable;

    if (mutableGlobals)
        for (const char* const* ptr = mutableGlobals; *ptr; ++ptr)
            if (AstName name = names.get(*ptr); name.value)
                globals[name] = Global::Mutable;
}

std::unique_ptr<ErasedFact> makeValueFact(
    DenseHashMap<AstName, Global>& globals,
    DenseHashMap<AstLocal*, Variable>& variables,
    DenseHashMap<AstName, AstLocal*>& classLocals
)
{
    return std::make_unique<ErasedFactOf<ValueFacts>>(globals, variables, classLocals);
}

} // namespace Compile
} // namespace Luau
