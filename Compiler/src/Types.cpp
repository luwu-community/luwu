// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Types.h"

#include "Facts.h"

#include "Luau/BytecodeBuilder.h"

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuTryExpressions)

namespace Luau
{

using Compile::NodeIndex;
using Compile::NodeMap;
using Compile::ReplayStep;

static bool isGeneric(AstName name, const AstArray<AstGenericType*>& generics)
{
    for (const AstGenericType* gt : generics)
        if (gt->name == name)
            return true;

    return false;
}

// Luwu Integers (rfcs/integers.md): whether `name` is an integer mode's type, `int` or a sized one like `u8`
static bool isIntegerModeName(AstName name)
{
    for (int mode = 0; mode < kIntegerModeCount; ++mode)
    {
        if (name == integerModeSuffix(IntegerMode(mode)))
            return true;
    }

    return false;
}

static LuauBytecodeType getPrimitiveType(AstName name)
{
    if (name == "nil")
        return LBC_TYPE_NIL;
    else if (name == "boolean")
        return LBC_TYPE_BOOLEAN;
    else if (name == "number")
        return LBC_TYPE_NUMBER;
    else if (name == "integer")
        return LBC_TYPE_INTEGER;
    // Luwu Integers (rfcs/integers.md): a mode's type holds the same integers as `integer`. The userdata guess for an
    // unknown name would make every call of `function(a: u8)` fail its entry guard and run in the interpreter.
    else if (FFlag::DebugLuwuIntegers && isIntegerModeName(name))
        return LBC_TYPE_INTEGER;
    else if (name == "string")
        return LBC_TYPE_STRING;
    else if (name == "thread")
        return LBC_TYPE_THREAD;
    else if (name == "buffer")
        return LBC_TYPE_BUFFER;
    else if (name == "vector")
        return LBC_TYPE_VECTOR;
    else if (name == "none")
        return LBC_TYPE_SYMNONE;
    // Luwu Classes (rfcs/classes): the class tags are Luwu bytecode version 200 (see Bytecode.h), so they are only
    // emitted while classes are. Without classes these are ordinary type names, as they are upstream.
    else if (FFlag::LuwuClasses && name == "class")
        return LBC_TYPE_CLASS;
    else if (FFlag::LuwuClasses && name == "object")
        return LBC_TYPE_OBJECT;
    else if (name == "any" || name == "unknown")
        return LBC_TYPE_ANY;
    else
        return LBC_TYPE_INVALID;
}

// Luwu Try Expressions: the types of the result library that code names without a prefix
static bool isResultLibraryType(AstName name)
{
    return name == "Option" || name == "Some" || name == "Result" || name == "Ok" || name == "Err" || name == "Error";
}

// getType gives a type nested deeper than this type any. The parser limits how deep one type nests, but each alias in a
// chain adds more levels, and a long chain would overflow the native stack.
static constexpr unsigned kMaxTypeDepth = 1000;

// The aliases that getType has reached from one annotation.
struct SeenAliases
{
    // Each alias's type. An alias has type any until it's resolved, to end the search when it names itself.
    // Finished aliases stay here, unlike upstream: resolving A twice for `type B = A | A` would make a chain of such
    // aliases take exponential time.
    DenseHashMap<AstName, LuauBytecodeType> types{AstName()};
    unsigned depth = 0;
};

struct TypeDepthScope
{
    explicit TypeDepthScope(SeenAliases& seenAliases)
        : seenAliases(seenAliases)
    {
        seenAliases.depth++;
    }

    ~TypeDepthScope()
    {
        seenAliases.depth--;
    }

    TypeDepthScope(const TypeDepthScope&) = delete;
    TypeDepthScope& operator=(const TypeDepthScope&) = delete;

    SeenAliases& seenAliases;
};

static LuauBytecodeType getType(
    const AstType* ty,
    const AstArray<AstGenericType*>& generics,
    const DenseHashMap<AstName, AstStatTypeAlias*>& typeAliases,
    const char* hostVectorType,
    const DenseHashMap<AstName, uint8_t>& userdataTypes,
    BytecodeBuilder& bytecode,
    SeenAliases& seenAliases,
    const DenseHashMap<AstName, LuauBytecodeType>& nominalTypes,
    const DenseHashSet<AstName>& classGenerics
)
{
    TypeDepthScope depthScope(seenAliases);

    if (seenAliases.depth > kMaxTypeDepth)
        return LBC_TYPE_ANY;

    if (const AstTypeReference* ref = ty->as<AstTypeReference>())
    {
        // Luwu Integers (rfcs/integers.md): the integer library's mode types, `integer.u8` and `integer.dynamic`
        const bool integerLibraryMode = ref->prefix == "integer" && (isIntegerModeName(ref->name) || ref->name == "dynamic");
        if (FFlag::DebugLuwuIntegers && integerLibraryMode)
            return LBC_TYPE_INTEGER;

        if (ref->prefix)
            return LBC_TYPE_ANY;

        // Luwu Nested Declarations (rfcs/nested-declarations.md): the name of a nested class or member type, which hides
        // an alias or class of the module with that name
        if (ref->nestedName.value)
        {
            bool isGenericName = isGeneric(ref->name, generics) || classGenerics.contains(ref->name);
            const LuauBytecodeType* nominal = isGenericName ? nullptr : nominalTypes.find(ref->nestedName);
            return nominal ? *nominal : LBC_TYPE_ANY;
        }

        if (AstStatTypeAlias* const* alias = typeAliases.find(ref->name); alias && *alias)
        {
            if (const LuauBytecodeType* seen = seenAliases.types.find(ref->name))
                return *seen;

            seenAliases.types[ref->name] = LBC_TYPE_ANY;
            LuauBytecodeType type =
                getType((*alias)->type, (*alias)->generics, typeAliases, hostVectorType, userdataTypes, bytecode, seenAliases, nominalTypes, classGenerics);
            seenAliases.types[ref->name] = type;
            return type;
        }

        // Luwu Classes (rfcs/classes): a generic of the enclosing class (`T` in `class List<T>`) is as
        // unknown as a function's own generic. The userdata guess below would give `push(self, value: T)` an
        // entry guard that every real argument fails, sending each call back to the interpreter.
        if (isGeneric(ref->name, generics) || classGenerics.contains(ref->name))
            return LBC_TYPE_ANY;

        if (hostVectorType && ref->name == hostVectorType)
            return LBC_TYPE_VECTOR;

        if (LuauBytecodeType prim = getPrimitiveType(ref->name); prim != LBC_TYPE_INVALID)
            return prim;

        // Luwu Classes (rfcs/classes): a type annotation naming a declared class (`x: Account`)
        // refers to an instance of that class, i.e. an object, not host userdata. The LBC_TYPE_USERDATA
        // guess below would make native codegen guard entry arguments against LUA_TUSERDATA, which every
        // real object fails. Luwu Tags (rfcs/tags.md): a tag is `any`, since no bytecode type tags it.
        if (const LuauBytecodeType* nominal = nominalTypes.find(ref->name))
            return *nominal;

        if (const uint8_t* userdataIndex = userdataTypes.find(ref->name))
        {
            bytecode.useUserdataType(*userdataIndex);
            return LuauBytecodeType(LBC_TYPE_TAGGED_USERDATA_BASE + *userdataIndex);
        }

        // The guess below would add an entry guard for host userdata, which every one of these values fails
        if (FFlag::LuwuNonePrimitive && ref->name == "None")
            return LBC_TYPE_SYMNONE;
        if (FFlag::DebugLuwuTryExpressions && isResultLibraryType(ref->name))
            return LBC_TYPE_ANY;

        // not primitive or alias or generic => host-provided, we assume userdata for now
        return LBC_TYPE_USERDATA;
    }
    else if (const AstTypeTable* table = ty->as<AstTypeTable>())
    {
        return LBC_TYPE_TABLE;
    }
    else if (const AstTypeFunction* func = ty->as<AstTypeFunction>())
    {
        return LBC_TYPE_FUNCTION;
    }
    else if (const AstTypeUnion* un = ty->as<AstTypeUnion>())
    {
        bool optional = false;
        LuauBytecodeType type = LBC_TYPE_INVALID;

        for (AstType* ty : un->types)
        {
            LuauBytecodeType et = getType(ty, generics, typeAliases, hostVectorType, userdataTypes, bytecode, seenAliases, nominalTypes, classGenerics);

            if (et == LBC_TYPE_NIL)
            {
                optional = true;
                continue;
            }

            if (type == LBC_TYPE_INVALID)
            {
                type = et;
                continue;
            }

            if (type != et)
                return LBC_TYPE_ANY;
        }

        if (type == LBC_TYPE_INVALID)
            return LBC_TYPE_ANY;

        return LuauBytecodeType(type | (optional && (type != LBC_TYPE_ANY) ? LBC_TYPE_OPTIONAL_BIT : 0));
    }
    else if (const AstTypeIntersection* inter = ty->as<AstTypeIntersection>())
    {
        return LBC_TYPE_ANY;
    }
    else if (const AstTypeGroup* group = ty->as<AstTypeGroup>())
    {
        return getType(group->type, generics, typeAliases, hostVectorType, userdataTypes, bytecode, seenAliases, nominalTypes, classGenerics);
    }
    else if (const AstTypeOptional* optional = ty->as<AstTypeOptional>())
    {
        return LBC_TYPE_NIL;
    }
    else if (ty->is<AstTypeSingletonBool>())
    {
        return LBC_TYPE_BOOLEAN;
    }
    else if (ty->is<AstTypeSingletonString>())
    {
        return LBC_TYPE_STRING;
    }

    return LBC_TYPE_ANY;
}

static std::string getFunctionType(
    const AstExprFunction* func,
    const DenseHashMap<AstName, AstStatTypeAlias*>& typeAliases,
    const char* hostVectorType,
    const DenseHashMap<AstName, uint8_t>& userdataTypes,
    BytecodeBuilder& bytecode,
    bool isClassMethod,
    const DenseHashMap<AstName, LuauBytecodeType>& nominalTypes,
    const DenseHashSet<AstName>& classGenerics
)
{
    bool self = func->self != 0;

    std::string typeInfo;
    typeInfo.reserve(func->args.size + self + 2);

    typeInfo.push_back(LBC_TYPE_FUNCTION);
    typeInfo.push_back(uint8_t(self + func->args.size));

    if (self)
        typeInfo.push_back(LBC_TYPE_TABLE);

    bool haveNonAnyParam = false;
    for (size_t i = 0; i < func->args.size; i++)
    {
        AstLocal* arg = func->args.data[i];

        LuauBytecodeType ty;
        // Luwu Classes (rfcs/classes): a method's leading unannotated `self` is always an
        // instance of the owning class, so type it as an object. `self` may not be annotated (the
        // parser rejects that), which is why this can't come through the annotation path below.
        if (isClassMethod && i == 0 && arg->name == "self" && arg->annotation == nullptr)
        {
            ty = LBC_TYPE_OBJECT;
        }
        else
        {
            SeenAliases seenAliases;
            ty = arg->annotation
                     ? getType(arg->annotation, func->generics, typeAliases, hostVectorType, userdataTypes, bytecode, seenAliases, nominalTypes, classGenerics)
                     : LBC_TYPE_ANY;
        }

        if (ty != LBC_TYPE_ANY)
            haveNonAnyParam = true;

        typeInfo.push_back(ty);
    }

    // If all parameters simplify to any, we can just omit type info for this function
    if (!haveNonAnyParam)
        return {};

    return typeInfo;
}

static bool isMatchingGlobal(const DenseHashMap<AstName, Compile::Global>& globals, AstExpr* node, const char* name)
{
    if (AstExprGlobal* expr = node->as<AstExprGlobal>())
        return Compile::getGlobalState(globals, expr->name) == Compile::Global::Default && expr->name == name;

    return false;
}

static bool isMatchingGlobalMember(
    const DenseHashMap<AstName, Compile::Global>& globals,
    AstExprIndexName* expr,
    const char* library,
    const char* member
)
{
    if (AstExprGlobal* object = expr->expr->as<AstExprGlobal>())
        return getGlobalState(globals, object->name) == Compile::Global::Default && object->name == library && expr->index == member;

    return false;
}

// Luwu unified AST walk: infers the types of locals and expressions from annotations. The replay goes through the
// module's numbering: most expressions get their type when the replay leaves them, from their children's types.
struct TypeMapper
{
    DenseHashMap<AstExprFunction*, std::string>& functionTypes;
    DenseHashMap<AstLocal*, LuauBytecodeType>& localTypes;
    NodeMap<AstExpr, LuauBytecodeType>& exprTypes;
    const char* hostVectorType = nullptr;
    const DenseHashMap<AstName, uint8_t>& userdataTypes;
    const BuiltinAstTypes& builtinTypes;
    const DenseHashMap<AstExprCall*, int>& builtinCalls;
    const DenseHashMap<AstName, Compile::Global>& globals;
    LibraryMemberTypeCallback libraryMemberTypeCb = nullptr;
    BytecodeBuilder& bytecode;

    DenseHashMap<AstName, AstStatTypeAlias*> typeAliases;
    std::vector<std::pair<AstName, AstStatTypeAlias*>> typeAliasStack;
    DenseHashMap<AstLocal*, const AstType*> resolvedLocals;
    NodeMap<AstExpr, const AstType*> resolvedExprs;
    DenseHashMap<AstLocal*, const AstType*> functionReturnTypes{nullptr};
    // Luwu Classes (rfcs/classes): method functions whose leading `self` param is a class
    // instance; populated in enterClass before the replay reaches the method bodies.
    DenseHashSet<AstExprFunction*> classMethods{nullptr};
    // Names of the module's declared classes, so a type annotation naming a class (`x: Account`) or a
    // direct constructor call (`Account(...)`) resolves to an object, not the LBC_TYPE_USERDATA guess
    // used for unrecognized type names. Filled by declareClasses before the walk.
    // allow(crowded-struct): the compiler owns this map and fills it before the walk
    // The locals that hold a class. A block-scoped class has one, and Compiler::classHeldBy finds more by their assignment.
    const DenseHashMap<AstLocal*, AstStatClass*>* localClasses = nullptr;
    DenseHashSet<AstName> classNames{AstName()};
    // The bytecode type an annotation naming a class or tag gets: `object`, or `any` for a tag (Luwu Tags,
    // rfcs/tags.md)
    DenseHashMap<AstName, LuauBytecodeType> nominalTypes{AstName()};
    // The generics in scope in each class being replayed, innermost class last (see enterClass). The first set is empty and
    // is the one for code outside classes. getType treats the last set like the generics of a function.
    std::vector<DenseHashSet<AstName>> classGenerics{DenseHashSet<AstName>{AstName()}};
    // Maps a declared class's name to its declaration, so a static call (`Account.new(...)`) can find the
    // method's return type. Filled by declareClasses before the walk.
    DenseHashMap<AstName, AstStatClass*> classDecls{AstName()};
    // Filled by trackValues; null when the caller doesn't track values, which leaves every local counted as written. A
    // written local doesn't take its initializer's type (see exitLocal).
    const DenseHashMap<AstLocal*, Compile::Variable>* variables = nullptr;
    // May a declared type decide something here? See DebugLuwuCompilerTrustsTypeAnnotations in Compiler.cpp.
    bool trustsTypeAnnotations = false;
    // The alias stack's height before each open block pushed its aliases
    std::vector<size_t> aliasStackTops;

    TypeMapper(
        const NodeIndex& index,
        DenseHashMap<AstExprFunction*, std::string>& functionTypes,
        DenseHashMap<AstLocal*, LuauBytecodeType>& localTypes,
        NodeMap<AstExpr, LuauBytecodeType>& exprTypes,
        const char* hostVectorType,
        const DenseHashMap<AstName, uint8_t>& userdataTypes,
        const BuiltinAstTypes& builtinTypes,
        const DenseHashMap<AstExprCall*, int>& builtinCalls,
        const DenseHashMap<AstName, Compile::Global>& globals,
        LibraryMemberTypeCallback libraryMemberTypeCb,
        BytecodeBuilder& bytecode
    )
        : functionTypes(functionTypes)
        , localTypes(localTypes)
        , exprTypes(exprTypes)
        , hostVectorType(hostVectorType)
        , userdataTypes(userdataTypes)
        , builtinTypes(builtinTypes)
        , builtinCalls(builtinCalls)
        , globals(globals)
        , libraryMemberTypeCb(libraryMemberTypeCb)
        , bytecode(bytecode)
        , typeAliases(AstName())
        , resolvedLocals(nullptr)
        , resolvedExprs(index)
    {
    }

    size_t pushTypeAliases(AstStatBlock* block)
    {
        size_t aliasStackTop = typeAliasStack.size();

        for (AstStat* stat : block->body)
            if (AstStatTypeAlias* alias = stat->as<AstStatTypeAlias>())
            {
                AstStatTypeAlias*& prevAlias = typeAliases[alias->name];

                typeAliasStack.push_back(std::make_pair(alias->name, prevAlias));
                prevAlias = alias;
            }

        return aliasStackTop;
    }

    void popTypeAliases(size_t aliasStackTop)
    {
        while (typeAliasStack.size() > aliasStackTop)
        {
            std::pair<AstName, AstStatTypeAlias*>& top = typeAliasStack.back();

            typeAliases[top.first] = top.second;
            typeAliasStack.pop_back();
        }
    }

    const AstType* resolveAliases_DEPRECATED(const AstType* ty)
    {
        if (const AstTypeReference* ref = ty->as<AstTypeReference>())
        {
            if (ref->prefix)
                return ty;

            if (AstStatTypeAlias* const* alias = typeAliases.find(ref->name); alias && *alias)
                return (*alias)->type;
        }

        return ty;
    }

    const AstTableIndexer* tryGetTableIndexer(AstExpr* expr)
    {
        if (const AstType** typePtr = resolvedExprs.find(expr))
        {
            if (const AstTypeTable* tableTy = (*typePtr)->as<AstTypeTable>())
                return tableTy->indexer;
        }

        return nullptr;
    }

    LuauBytecodeType recordResolvedType(AstExpr* expr, const AstType* ty)
    {
        ty = resolveAliases_DEPRECATED(ty);

        resolvedExprs[expr] = ty;

        SeenAliases seenAliases;
        LuauBytecodeType bty = getType(ty, {}, typeAliases, hostVectorType, userdataTypes, bytecode, seenAliases, nominalTypes, classGenerics.back());
        exprTypes[expr] = bty;
        return bty;
    }

    LuauBytecodeType recordResolvedType(AstLocal* local, const AstType* ty)
    {
        ty = resolveAliases_DEPRECATED(ty);

        resolvedLocals[local] = ty;

        SeenAliases seenAliases;
        LuauBytecodeType bty = getType(ty, {}, typeAliases, hostVectorType, userdataTypes, bytecode, seenAliases, nominalTypes, classGenerics.back());

        if (bty != LBC_TYPE_ANY)
            localTypes[local] = bty;

        return bty;
    }

    ReplayStep enter(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        AstNode* node = index.nodeAt(number);

        // the loop's values are done when the replay reaches its body
        if (AstStatForIn* loop = parent ? parent->as<AstStatForIn>() : nullptr; loop && loop->body == node)
            inferForInVars(loop);

        if (AstExprLocal* local = node->as<AstExprLocal>())
            enterLocal(local);
        else if (AstExprCall* call = node->as<AstExprCall>())
            enterCall(call);
        else if (AstExprConstantNumber* number = node->as<AstExprConstantNumber>())
            recordResolvedType(number, &builtinTypes.numberType);
        else if (AstExprConstantString* string = node->as<AstExprConstantString>())
            recordResolvedType(string, &builtinTypes.stringType);
        else if (AstExprConstantBool* boolean = node->as<AstExprConstantBool>())
            recordResolvedType(boolean, &builtinTypes.booleanType);
        else if (AstExprConstantInteger* integer = node->as<AstExprConstantInteger>())
            recordResolvedType(integer, &builtinTypes.integerType);
        else if (AstExprFunction* function = node->as<AstExprFunction>())
            enterFunction(function);
        else if (AstStatBlock* block = node->as<AstStatBlock>())
            aliasStackTops.push_back(pushTypeAliases(block));
        // repeat..until scoping rules are such that condition (along with any possible functions declared in it) has aliases from repeat body in scope
        else if (AstStatRepeat* loop = node->as<AstStatRepeat>())
            aliasStackTops.push_back(pushTypeAliases(loop->body));
        else if (AstStatFor* loop = node->as<AstStatFor>())
            recordResolvedType(loop->var, &builtinTypes.numberType);
        else if (AstStatLocalFunction* function = node->as<AstStatLocalFunction>())
            enterLocalFunction(function);
        else if (AstStatClass* decl = node->as<AstStatClass>())
            enterClass(decl);
        else if (AstExprInterpString* string = node->as<AstExprInterpString>())
        {
            // the expressions in an interpolated string aren't typed
            recordResolvedType(string, &builtinTypes.stringType);
            return ReplayStep::Skip;
        }

        return ReplayStep::Descend;
    }

    void exit(const NodeIndex& index, uint32_t number, AstNode* parent)
    {
        AstNode* node = index.nodeAt(number);

        if (AstExprIndexName* indexName = node->as<AstExprIndexName>())
            exitIndexName(indexName);
        else if (AstExprBinary* binary = node->as<AstExprBinary>())
            exitBinary(binary);
        else if (AstExprCompareChain* chain = node->as<AstExprCompareChain>())
            exitCompareChain(chain);
        else if (AstExprIndexExpr* indexExpr = node->as<AstExprIndexExpr>())
            exitIndexExpr(indexExpr);
        else if (AstExprGroup* group = node->as<AstExprGroup>())
            exitGroup(group);
        else if (AstExprUnary* unary = node->as<AstExprUnary>())
            exitUnary(unary);
        else if (AstExprTypeAssertion* assertion = node->as<AstExprTypeAssertion>())
            exitTypeAssertion(assertion);
        else if (AstExprIfElse* ifElse = node->as<AstExprIfElse>())
            exitIfElse(ifElse);
        else if (AstStatLocal* local = node->as<AstStatLocal>())
            exitLocal(local);
        else if (node->is<AstStatBlock>() || node->is<AstStatRepeat>())
        {
            popTypeAliases(aliasStackTops.back());
            aliasStackTops.pop_back();
        }
        else if (node->is<AstStatClass>())
        {
            classGenerics.pop_back();
        }
    }

    // for...in statement can contain type annotations on locals (we might even infer some for ipairs/pairs/generalized iteration)
    void inferForInVars(AstStatForIn* node)
    {
        // This is similar to how Compiler matches builtin iteration, but we also handle generalized iteration case
        if (node->vars.size == 2 && node->values.size == 1)
        {
            if (AstExprCall* call = node->values.data[0]->as<AstExprCall>(); call && call->args.size == 1)
            {
                AstExpr* func = call->func;
                AstExpr* arg = call->args.data[0];

                if (isMatchingGlobal(globals, func, "ipairs"))
                {
                    if (const AstTableIndexer* indexer = tryGetTableIndexer(arg))
                    {
                        recordResolvedType(node->vars.data[0], &builtinTypes.numberType);
                        recordResolvedType(node->vars.data[1], indexer->resultType);
                    }
                }
                else if (isMatchingGlobal(globals, func, "pairs"))
                {
                    if (const AstTableIndexer* indexer = tryGetTableIndexer(arg))
                    {
                        recordResolvedType(node->vars.data[0], indexer->indexType);
                        recordResolvedType(node->vars.data[1], indexer->resultType);
                    }
                }
            }
            else if (const AstTableIndexer* indexer = tryGetTableIndexer(node->values.data[0]))
            {
                recordResolvedType(node->vars.data[0], indexer->indexType);
                recordResolvedType(node->vars.data[1], indexer->resultType);
            }
        }

        for (size_t i = 0; i < node->vars.size; i++)
        {
            AstLocal* var = node->vars.data[i];

            if (AstType* annotation = var->annotation)
                recordResolvedType(var, annotation);
        }
    }

    void enterLocalFunction(AstStatLocalFunction* node)
    {
        if (node->func->returnAnnotation != nullptr)
        {
            if (AstTypePackExplicit* type = node->func->returnAnnotation->as<AstTypePackExplicit>())
            {
                if (type->typeList.types.size >= 1)
                    functionReturnTypes[node->name] = type->typeList.types.data[0];
            }
        }
    }

    void enterFunction(AstExprFunction* node)
    {
        std::string type = getFunctionType(node, typeAliases, hostVectorType, userdataTypes, bytecode, classMethods.contains(node), nominalTypes, classGenerics.back());

        if (!type.empty())
            functionTypes[node] = std::move(type);
    }

    // Luwu Classes (rfcs/classes): classes are hoisted, so a class is in scope for the whole module,
    // including code above its declaration. Recording them all before the walk types an annotation or a
    // constructor call that precedes the declaration the same as one that follows it. The type names aren't scoped: when
    // classes and tags in different blocks share a name, annotations with that name get no type.
    void declareClasses(AstStatBlock* root)
    {
        for (AstStat* stat : root->body)
        {
            AstStatClass* decl = stat->as<AstStatClass>();
            if (!decl || !decl->name)
                continue;

            // Luwu Tags (rfcs/tags.md): a tag declared in a function or block is a local and hides no class's type
            if (decl->tagStatement.isLocal)
                continue;

            // Luwu Tags (rfcs/tags.md): the local of a tag holds a tag, not a class
            LuauBytecodeType valueType = decl->isTag() ? LBC_TYPE_ANY : LBC_TYPE_OBJECT;
            const LuauBytecodeType* sameName = nominalTypes.find(decl->name->name);
            nominalTypes[decl->name->name] = sameName && *sameName != valueType ? LBC_TYPE_ANY : valueType;
            if (decl->isTag())
                continue;

            // The class value itself (the module-scoped `ClassName` local) is a `class`; typing it lets
            // static-member access (`ClassName.method`) take the class fast path in native codegen.
            localTypes[decl->name] = LBC_TYPE_CLASS;

            classNames.insert(decl->name->name);
            if (!decl->isBlockScoped())
                classDecls[decl->name->name] = decl;
        }
    }

    // The class a call of `name` makes an object of, or null
    const AstStatClass* classOfName(AstExpr* name) const
    {
        if (AstExprLocal* local = name->as<AstExprLocal>())
        {
            AstStatClass* const* decl = localClasses ? localClasses->find(local->local) : nullptr;
            return decl ? *decl : nullptr;
        }

        AstExprGlobal* global = name->as<AstExprGlobal>();
        AstStatClass* const* decl = global ? classDecls.find(global->name) : nullptr;
        return decl ? *decl : nullptr;
    }

    bool namesClass(const AstType* type) const
    {
        const AstTypeReference* ref = type->as<AstTypeReference>();
        return ref && !ref->prefix && !ref->nestedName.value && classNames.contains(ref->name);
    }

    bool isWritten(AstLocal* local) const
    {
        const Compile::Variable* variable = variables ? variables->find(local) : nullptr;
        return !variable || variable->written;
    }

    // The function `name` that reads through the class value find: one with `own` or `classes` in its placement, since a
    // function only objects read may share its name
    static const AstClassMethod* findClassMethod(const AstStatClass* decl, AstName name)
    {
        for (const AstClassMember& member : decl->members)
        {
            const AstClassMethod* method = Luau::get_if<AstClassMethod>(&member);
            bool onValue = method && method->placement.isOnValue();
            if (onValue && method->functionName == name && !method->qualifiedTrait && !method->scopedLocation)
                return method;
        }

        return nullptr;
    }

    // Whether `method`'s first declared return type names a class. A generic of the class or of the method
    // (`function get(self): T`) is unknown even when it shares a class's name, and an optional (`Account?`)
    // may be nil.
    bool returnsClassInstance(const AstStatClass* decl, const AstClassMethod* method) const
    {
        const AstTypePackExplicit* retPack =
            method->function->returnAnnotation ? method->function->returnAnnotation->as<AstTypePackExplicit>() : nullptr;
        if (!retPack || retPack->typeList.types.size == 0)
            return false;

        const AstTypeReference* ref = retPack->typeList.types.data[0]->as<AstTypeReference>();
        if (!ref || ref->prefix || ref->nestedName.value || !classNames.contains(ref->name))
            return false;

        return !isGeneric(ref->name, decl->generics) && !isGeneric(ref->name, method->function->generics);
    }

    void enterClass(AstStatClass* node)
    {
        // Record each method's function so getFunctionType (invoked when the replay reaches it)
        // types the leading `self` param as an object. See getFunctionType.
        for (const AstClassMember& member : node->members)
        {
            const AstClassMethod* method = Luau::get_if<AstClassMethod>(&member);

            if (method && method->function->args.size > 0 && method->function->args.data[0]->name == "self")
                classMethods.insert(method->function);
        }

        // The class's generics are in scope for exactly its body: method parameter types, locals inside
        // methods and field default expressions. Leaving the class brings back the ones around it.
        DenseHashSet<AstName> generics = classGenerics.back();
        for (AstGenericType* generic : node->generics)
            generics.insert(generic->name);
        classGenerics.push_back(std::move(generics));
    }

    void enterLocal(AstExprLocal* node)
    {
        AstLocal* local = node->local;

        if (AstType* annotation = local->annotation)
        {
            LuauBytecodeType ty = recordResolvedType(node, annotation);

            if (ty != LBC_TYPE_ANY)
                localTypes[local] = ty;
        }
        else if (const AstType** typePtr = resolvedLocals.find(local))
        {
            localTypes[local] = recordResolvedType(node, *typePtr);
        }
    }

    void exitLocal(AstStatLocal* node)
    {
        for (size_t i = 0; i < node->vars.size; i++)
        {
            AstLocal* var = node->vars.data[i];

            // Propagate from the value that's being assigned
            // This simple propagation doesn't handle type packs in tail position
            if (var->annotation == nullptr)
            {
                if (i < node->values.size)
                {
                    // Luwu Classes (rfcs/classes): a class-typed initializer is propagated only to a local that
                    // is never written; the type covers the whole range and codegen guards it with a VM exit.
                    // That includes a construction (`Cat()`), whose result is typed `object`.
                    const AstType** typePtr = resolvedExprs.find(node->values.data[i]);
                    bool isClassType = typePtr && (namesClass(*typePtr) || *typePtr == &builtinTypes.objectType);
                    bool skipClassTypeOfWrittenLocal = isClassType && isWritten(var);
                    if (typePtr && !skipClassTypeOfWrittenLocal)
                        resolvedLocals[var] = *typePtr;
                }
            }
        }
    }

    void exitIndexExpr(AstExprIndexExpr* node)
    {
        if (const AstTableIndexer* indexer = tryGetTableIndexer(node->expr))
            recordResolvedType(node, indexer->resultType);
    }

    void exitIndexName(AstExprIndexName* node)
    {
        if (const AstType** typePtr = resolvedExprs.find(node->expr))
        {
            if (const AstTypeTable* tableTy = (*typePtr)->as<AstTypeTable>())
            {
                for (const AstTableProp& prop : tableTy->props)
                {
                    if (prop.name == node->index)
                    {
                        recordResolvedType(node, prop.type);
                        return;
                    }
                }
            }
        }

        if (LuauBytecodeType* typeBcPtr = exprTypes.find(node->expr))
        {
            if (*typeBcPtr == LBC_TYPE_VECTOR)
            {
                if (node->index == "X" || node->index == "Y" || node->index == "Z")
                {
                    recordResolvedType(node, &builtinTypes.numberType);
                    return;
                }
                else if (node->index == "x" || node->index == "y" || node->index == "z")
                {
                    recordResolvedType(node, &builtinTypes.numberType);
                    return;
                }
            }
        }

        if (isMatchingGlobalMember(globals, node, "vector", "zero") || isMatchingGlobalMember(globals, node, "vector", "one"))
        {
            recordResolvedType(node, &builtinTypes.vectorType);
            return;
        }

        if (libraryMemberTypeCb)
        {
            if (AstExprGlobal* object = node->expr->as<AstExprGlobal>())
            {
                if (LuauBytecodeType ty = LuauBytecodeType(libraryMemberTypeCb(object->name.value, node->index.value)); ty != LBC_TYPE_ANY)
                {
                    // TODO: 'resolvedExprs' is more limited than 'exprTypes' which limits full inference of more complex types that a user
                    // callback can return
                    switch (ty)
                    {
                    case LBC_TYPE_BOOLEAN:
                        resolvedExprs[node] = &builtinTypes.booleanType;
                        break;
                    case LBC_TYPE_NUMBER:
                        resolvedExprs[node] = &builtinTypes.numberType;
                        break;
                    case LBC_TYPE_INTEGER:
                        resolvedExprs[node] = &builtinTypes.integerType;
                        break;
                    case LBC_TYPE_STRING:
                        resolvedExprs[node] = &builtinTypes.stringType;
                        break;
                    case LBC_TYPE_VECTOR:
                        resolvedExprs[node] = &builtinTypes.vectorType;
                        break;
                    default:
                        break;
                    }

                    exprTypes[node] = ty;
                    return;
                }
            }
        }
    }

    void exitUnary(AstExprUnary* node)
    {

        switch (node->op)
        {
        case AstExprUnary::Op::Not:
            recordResolvedType(node, &builtinTypes.booleanType);
            break;
        case AstExprUnary::Op::Minus:
        {
            const AstType** typePtr = resolvedExprs.find(node->expr);
            LuauBytecodeType* bcTypePtr = exprTypes.find(node->expr);

            if (!typePtr || !bcTypePtr)
                return;

            if (*bcTypePtr == LBC_TYPE_VECTOR)
                recordResolvedType(node, *typePtr);
            else if (*bcTypePtr == LBC_TYPE_NUMBER)
                recordResolvedType(node, *typePtr);

            break;
        }
        case AstExprUnary::Op::Len:
            recordResolvedType(node, &builtinTypes.numberType);
            break;
        }
    }

    void exitBinary(AstExprBinary* node)
    {

        // Comparisons result in a boolean
        if (node->op == AstExprBinary::CompareNe || node->op == AstExprBinary::CompareEq || node->op == AstExprBinary::CompareLt ||
            node->op == AstExprBinary::CompareLe || node->op == AstExprBinary::CompareGt || node->op == AstExprBinary::CompareGe)
        {
            recordResolvedType(node, &builtinTypes.booleanType);
            return;
        }

        if (node->op == AstExprBinary::Concat || node->op == AstExprBinary::And || node->op == AstExprBinary::Or)
            return;

        const AstType** leftTypePtr = resolvedExprs.find(node->left);
        LuauBytecodeType* leftBcTypePtr = exprTypes.find(node->left);

        if (!leftTypePtr || !leftBcTypePtr)
            return;

        const AstType** rightTypePtr = resolvedExprs.find(node->right);
        LuauBytecodeType* rightBcTypePtr = exprTypes.find(node->right);

        if (!rightTypePtr || !rightBcTypePtr)
            return;

        if (*leftBcTypePtr == LBC_TYPE_VECTOR)
            recordResolvedType(node, *leftTypePtr);
        else if (*rightBcTypePtr == LBC_TYPE_VECTOR)
            recordResolvedType(node, *rightTypePtr);
        else if (*leftBcTypePtr == LBC_TYPE_NUMBER && *rightBcTypePtr == LBC_TYPE_NUMBER)
            recordResolvedType(node, *leftTypePtr);
    }

    void exitCompareChain(AstExprCompareChain* node)
    {
        recordResolvedType(node, &builtinTypes.booleanType);
    }

    void exitGroup(AstExprGroup* node)
    {

        if (const AstType** typePtr = resolvedExprs.find(node->expr))
            recordResolvedType(node, *typePtr);
    }

    void exitTypeAssertion(AstExprTypeAssertion* node)
    {

        recordResolvedType(node, node->annotation);
    }

    void exitIfElse(AstExprIfElse* node)
    {

        const AstType** trueTypePtr = resolvedExprs.find(node->trueExpr);
        LuauBytecodeType* trueBcTypePtr = exprTypes.find(node->trueExpr);
        LuauBytecodeType* falseBcTypePtr = exprTypes.find(node->falseExpr);

        // Optimistic check that both expressions are of the same kind, as AstType* cannot be compared
        if (trueTypePtr && trueBcTypePtr && falseBcTypePtr && *trueBcTypePtr == *falseBcTypePtr)
            recordResolvedType(node, *trueTypePtr);
    }

    void enterCall(AstExprCall* node)
    {
        if (const int* bfid = builtinCalls.find(node))
        {
            switch (LuauBuiltinFunction(*bfid))
            {
            case LBF_NONE:
            case LBF_ASSERT:
            case LBF_RAWSET:
            case LBF_RAWGET:
            case LBF_TABLE_INSERT:
            case LBF_TABLE_UNPACK:
            case LBF_SELECT_VARARG:
            case LBF_GETMETATABLE:
            case LBF_SETMETATABLE:
            case LBF_BUFFER_WRITEU8:
            case LBF_BUFFER_WRITEU16:
            case LBF_BUFFER_WRITEU32:
            case LBF_BUFFER_WRITEF32:
            case LBF_BUFFER_WRITEF64:
            case LBF_CLASS_OF:
            case LBF_OPTION_SOME:
            case LBF_RESULT_OK:
            case LBF_RESULT_ERR:
            case LBF_BUNDLE_PACK:
            case LBF_BUNDLE_UNPACK:
            case LBF_VEC_PUSH:
            case LBF_VEC_POP:
            case LBF_COLLECTION_AT:
            case LBF_COLLECTION_GET:
            case LBF_COLLECTION_SET:
            case LBF_VECDEQUE_PUSHBACK:
            case LBF_VECDEQUE_PUSHFRONT:
            case LBF_VECDEQUE_POPBACK:
            case LBF_VECDEQUE_POPFRONT:
            case LBF_COLLECTION_FRONT:
            case LBF_COLLECTION_BACK:
            case LBF_INTEGER_MODE:
            case LBF_INTEGER_CAST:
            case LBF_INTEGER_BAND:
            case LBF_INTEGER_BOR:
            case LBF_INTEGER_BXOR:
            case LBF_INTEGER_BNOT:
            case LBF_INTEGER_LSHIFT:
            case LBF_INTEGER_RSHIFT:
            case LBF_INTEGER_LROTATE:
            case LBF_INTEGER_RROTATE:
            case LBF_INTEGER_BTEST:
            case LBF_INTEGER_EXTRACT:
            case LBF_INTEGER_COUNTLZ:
            case LBF_INTEGER_COUNTRZ:
            case LBF_INTEGER_POPCOUNT:
            case LBF_INTEGER_BSWAP:
                break;
            case LBF_MATH_ABS:
            case LBF_MATH_ACOS:
            case LBF_MATH_ASIN:
            case LBF_MATH_ATAN2:
            case LBF_MATH_ATAN:
            case LBF_MATH_CEIL:
            case LBF_MATH_COSH:
            case LBF_MATH_COS:
            case LBF_MATH_DEG:
            case LBF_MATH_EXP:
            case LBF_MATH_FLOOR:
            case LBF_MATH_FMOD:
            case LBF_MATH_FREXP:
            case LBF_MATH_LDEXP:
            case LBF_MATH_LOG10:
            case LBF_MATH_LOG:
            case LBF_MATH_MAX:
            case LBF_MATH_MIN:
            case LBF_MATH_MODF:
            case LBF_MATH_POW:
            case LBF_MATH_RAD:
            case LBF_MATH_SINH:
            case LBF_MATH_SIN:
            case LBF_MATH_SQRT:
            case LBF_MATH_TANH:
            case LBF_MATH_TAN:
            case LBF_BIT32_ARSHIFT:
            case LBF_BIT32_BAND:
            case LBF_BIT32_BNOT:
            case LBF_BIT32_BOR:
            case LBF_BIT32_BXOR:
            case LBF_BIT32_BTEST:
            case LBF_BIT32_EXTRACT:
            case LBF_BIT32_LROTATE:
            case LBF_BIT32_LSHIFT:
            case LBF_BIT32_REPLACE:
            case LBF_BIT32_RROTATE:
            case LBF_BIT32_RSHIFT:
            case LBF_STRING_BYTE:
            case LBF_STRING_LEN:
            case LBF_MATH_CLAMP:
            case LBF_MATH_SIGN:
            case LBF_MATH_ROUND:
            case LBF_BIT32_COUNTLZ:
            case LBF_BIT32_COUNTRZ:
            case LBF_RAWLEN:
            case LBF_BIT32_EXTRACTK:
            case LBF_TONUMBER:
            case LBF_BIT32_BYTESWAP:
            case LBF_BUFFER_READI8:
            case LBF_BUFFER_READU8:
            case LBF_BUFFER_READI16:
            case LBF_BUFFER_READU16:
            case LBF_BUFFER_READI32:
            case LBF_BUFFER_READU32:
            case LBF_BUFFER_READF32:
            case LBF_BUFFER_READF64:
            case LBF_VECTOR_MAGNITUDE:
            case LBF_VECTOR_DOT:
            case LBF_MATH_LERP:
                recordResolvedType(node, &builtinTypes.numberType);
                break;


            case LBF_TYPE:
            case LBF_STRING_CHAR:
            case LBF_TYPEOF:
            case LBF_STRING_SUB:
            case LBF_TOSTRING:
            case LBF_STRING_FORMAT:
                recordResolvedType(node, &builtinTypes.stringType);
                break;

            case LBF_MATH_ISNAN:
            case LBF_MATH_ISINF:
            case LBF_MATH_ISFINITE:
            case LBF_RAWEQUAL:
            case LBF_BUFFER_ISFROZEN:
            case LBF_CLASS_ISINSTANCE:
            case LBF_STRING_STARTSWITH:
            case LBF_STRING_ENDSWITH:
            case LBF_STRING_CONTAINS:
                recordResolvedType(node, &builtinTypes.booleanType);
                break;

            case LBF_VECTOR:
            case LBF_VECTOR_NORMALIZE:
            case LBF_VECTOR_CROSS:
            case LBF_VECTOR_FLOOR:
            case LBF_VECTOR_CEIL:
            case LBF_VECTOR_ABS:
            case LBF_VECTOR_SIGN:
            case LBF_VECTOR_CLAMP:
            case LBF_VECTOR_MIN:
            case LBF_VECTOR_MAX:
            case LBF_VECTOR_LERP:
                recordResolvedType(node, &builtinTypes.vectorType);
                break;


            }
        }
        else
        {
            if (AstExprLocal* local = node->func->as<AstExprLocal>())
            {
                if (const AstType** typePtr = functionReturnTypes.find(local->local))
                    recordResolvedType(node, *typePtr);
                else if (classOfName(local))
                    recordResolvedType(node, &builtinTypes.objectType);
            }
            else if (AstExprGlobal* global = node->func->as<AstExprGlobal>(); global && classOfName(global))
            {
                // Luwu Classes (rfcs/classes): a class is referenced by name (the parser doesn't bind it as a
                // local, which is what lets it hoist), and calling it constructs a new instance
                // (`Account(...)`), so the call result is an object.
                recordResolvedType(node, &builtinTypes.objectType);
            }
            else if (AstExprIndexName* indexName = node->func->as<AstExprIndexName>())
            {
                // Luwu Classes (rfcs/classes): a static call on a class (`Account.new(...)`) whose declared
                // return type names a class returns an object. Nothing checks that declared type. If it is
                // wrong, codegen's guard on the hint fails and the rest of each calling function runs
                // interpreted. So the result is only typed when annotations are trusted.
                if (!indexName->qualifiedTrait && trustsTypeAnnotations)
                {
                    if (const AstStatClass* classDecl = classOfName(indexName->expr))
                    {
                        if (const AstClassMethod* method = findClassMethod(classDecl, indexName->index);
                            method && returnsClassInstance(classDecl, method))
                            recordResolvedType(node, &builtinTypes.objectType);
                    }
                }
            }
        }

        return;
    }

    // AstExpr classes that are not covered:
    // * AstExprConstantNil is not resolved to 'nil' because that doesn't help codegen operations and often used as an initializer before real value
    // * AstExprGlobal is not supported as we don't have info on globals
    // * AstExprVarargs cannot be resolved to a testable type
    // * AstExprTable cannot be reconstructed into a specific AstTypeTable and table annotations don't really help codegen
    // * AstExprCall is very complex (especially if builtins and registered globals are included), will be extended in the future
};

void buildTypeMap(
    const Compile::NodeIndex& index,
    DenseHashMap<AstExprFunction*, std::string>& functionTypes,
    DenseHashMap<AstLocal*, LuauBytecodeType>& localTypes,
    NodeMap<AstExpr, LuauBytecodeType>& exprTypes,
    AstNode* root,
    const char* hostVectorType,
    const DenseHashMap<AstName, uint8_t>& userdataTypes,
    const BuiltinAstTypes& builtinTypes,
    const DenseHashMap<AstExprCall*, int>& builtinCalls,
    const DenseHashMap<AstName, Compile::Global>& globals,
    LibraryMemberTypeCallback libraryMemberTypeCb,
    BytecodeBuilder& bytecode,
    const DenseHashMap<AstLocal*, Compile::Variable>* variables,
    bool trustsTypeAnnotations,
    const std::vector<AstStatBlock*>& classBlocks,
    const DenseHashMap<AstLocal*, AstStatClass*>* localClasses
)
{
    TypeMapper mapper(
        index, functionTypes, localTypes, exprTypes, hostVectorType, userdataTypes, builtinTypes, builtinCalls, globals, libraryMemberTypeCb, bytecode
    );
    mapper.variables = variables;
    mapper.trustsTypeAnnotations = trustsTypeAnnotations;

    mapper.localClasses = localClasses;

    if (AstStatBlock* block = root->as<AstStatBlock>())
        mapper.declareClasses(block);
    for (AstStatBlock* block : classBlocks)
        mapper.declareClasses(block);

    index.replay(root, mapper);
}

} // namespace Luau
