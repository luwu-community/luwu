// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/Bytecode.h"
#include "Luau/Compiler.h"
#include "Luau/DenseHash.h"
#include "Facts.h"
#include "ValueTracking.h"

#include <string>

namespace Luau
{
class BytecodeBuilder;

struct BuiltinAstTypes
{
    BuiltinAstTypes(const char* hostVectorType)
        : hostVectorType{{}, std::nullopt, AstName{hostVectorType}, std::nullopt, {}}
    {
    }

    // AstName use here will not match the AstNameTable, but the way we use them here always forces a full string compare
    AstTypeReference booleanType{{}, std::nullopt, AstName{"boolean"}, std::nullopt, {}};
    AstTypeReference numberType{{}, std::nullopt, AstName{"number"}, std::nullopt, {}};
    AstTypeReference integerType{{}, std::nullopt, AstName{"integer"}, std::nullopt, {}};
    AstTypeReference stringType{{}, std::nullopt, AstName{"string"}, std::nullopt, {}};
    AstTypeReference vectorType{{}, std::nullopt, AstName{"vector"}, std::nullopt, {}};
    // Luwu Classes (rfcs/classes): used to type constructor-call results (`Account(...)`) as
    // objects without needing a real AstType node for the specific class.
    AstTypeReference objectType{{}, std::nullopt, AstName{"object"}, std::nullopt, {}};

    AstTypeReference hostVectorType;
};

void buildTypeMap(
    const Compile::NodeIndex& index,
    DenseHashMap<AstExprFunction*, std::string>& functionTypes,
    DenseHashMap<AstLocal*, LuauBytecodeType>& localTypes,
    Compile::NodeMap<AstExpr, LuauBytecodeType>& exprTypes,
    AstNode* root,
    const char* hostVectorType,
    const DenseHashMap<AstName, uint8_t>& userdataTypes,
    const BuiltinAstTypes& builtinTypes,
    const DenseHashMap<AstExprCall*, int>& builtinCalls,
    const DenseHashMap<AstName, Compile::Global>& globals,
    LibraryMemberTypeCallback libraryMemberTypeCb,
    BytecodeBuilder& bytecode,
    // Luwu: the result of trackValues. An unannotated local takes its initializer's type only when this says
    // the local is never written. When this is null, no unannotated local takes its initializer's type.
    const DenseHashMap<AstLocal*, Compile::Variable>* variables = nullptr,
    // whether a declared return type of a class's static method may type the call's result (see
    // DebugLuwuCompilerTrustsTypeAnnotations)
    bool trustsTypeAnnotations = false,
    // Luwu Classes (rfcs/classes): the blocks below the top level that declare classes, and the locals that hold a class
    const std::vector<AstStatBlock*>& classBlocks = {},
    const DenseHashMap<AstLocal*, AstStatClass*>* localClasses = nullptr
);

} // namespace Luau
