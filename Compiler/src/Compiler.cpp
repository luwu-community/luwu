// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Compiler.h"

#include "Luau/Ast.h"
#include "Luau/BytecodeBuilder.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/CollectionMethods.h"
#include "Luau/IntegerBuiltins.h"
#include "Luau/Common.h"
#include "Luau/Parser.h"
#include "Luau/PrettyPrinter.h"
#include "Luau/InsertionOrderedMap.h"
#include "Luau/StringUtils.h"
#include "Luau/TagIdentity.h"
#include "Luau/TimeTrace.h"

#include "Builtins.h"
#include "ClassFacts.h"
#include "ConstantFolding.h"
#include "CostModel.h"
#include "Facts.h"
#include "FunctionFacts.h"
#include "IntegerProofs.h"
#include "LocalFacts.h"
#include "TableShape.h"
#include "Types.h"
#include "Utils.h"
#include "ValueTracking.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <math.h>
#include <stdlib.h>

LUAU_FASTINTVARIABLE(LuauCompileLoopUnrollThreshold, 25)
LUAU_FASTINTVARIABLE(LuauCompileLoopUnrollThresholdMaxBoost, 300)

LUAU_FASTINTVARIABLE(LuauCompileInlineThreshold, 25)
LUAU_FASTINTVARIABLE(LuauCompileInlineThresholdMaxBoost, 300)
LUAU_FASTINTVARIABLE(LuauCompileInlineDepth, 5)
// Luwu: what the inliner's cost model counts a call as, the saving an inline weighs against the body's cost. Upstream
// uses 3.
LUAU_FASTINTVARIABLE(LuwuCompileInlineCallCost, 3)
// Luwu: the call cost for a function compiled for native code (`--!native` or `@native`), where a call costs more next to
// the code around it
LUAU_FASTINTVARIABLE(LuwuCompileInlineNativeCallCost, 16)
// Luwu: a loop-free function with fewer direct call sites than this gets a higher inlining threshold, scaled by this over
// its call sites (2 call sites with 4 here: twice the threshold). Inlining adds a copy of the body per call site, so
// fewer sites can afford a bigger body. 1 turns it off.
LUAU_FASTINTVARIABLE(LuwuCompileInlineFewCallSites, 6)
// Luwu: the most instructions inlining may add to one function, however the thresholds and the only-call-site rule are
// set. It keeps bytecode size bounded: a module grows by at most this much per function. The cost model can't do that
// on its own because it saturates at 127 and doesn't measure real size. A lower budget refuses inlines native code gains
// from: at 512, bench/tests' sha3_bit32 runs 2.7x slower native.
LUAU_FASTINTVARIABLE(LuwuCompileInlineBudget, 4096)
// Luwu: the most a function marked @[inline(reason)] may weigh at its call sites, in instructions (see
// encouragedInlineSize). It replaces the cost model's threshold for such a function.
LUAU_FASTINTVARIABLE(LuwuCompileEncouragedInlineLimit, 256)

LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAGVARIABLE(LuauCompileStringInterpTargetTop)
LUAU_FASTFLAG(LuwuNoinlineAttribute)
LUAU_FASTFLAG(DebugLuwuEncourageInline)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuStringFormatFastcall)
LUAU_FASTFLAGVARIABLE(LuwuExportedClassIsNilWorkaround)
LUAU_FASTFLAG(LuwuStringExtensions)
LUAU_FASTFLAG(LuwuNoFenv)
LUAU_FASTFLAG(DebugLuwuProperTailCalls)

// May a file use the `--!trust` directive, which lets the compiler act on type annotations it cannot
// verify (Compiler::trustsTypeAnnotations)? The flag only permits the directive; it never enables trust
// by itself. A file is trusted only when the embedder sets this flag *and* the file says `--!trust`, so an
// embedder can't switch the behavior on for code whose author didn't ask for it, short of prepending the
// directive to that code's source on purpose.
//
// Today the flag only affects class receivers, so the rest of this comment is about them.
//
// Off (the default), only a *proven* receiver inlines. A receiver is proven when a runtime check on the
// path reaching it establishes its class. There are four:
//
//   - a method's own `self`, checked by the method's prologue
//   - a local guarded by `if class.isinstance(x, C) then`
//   - a local guarded by `assert(class.isinstance(x, C))`
//   - a local holding an object this code constructed
//
// A receiver whose class is known only from a declared type -- `function f(p: Path)`, or a class field
// declared `v: Vec` -- is not proven. It compiles to an ordinary NAMECALL and cached member access, so a
// value that does not match its annotation behaves as it does at O0/O1 instead of raising.
//
// Trusted, those annotations pick the method to inline, and the inline site's CHECKSELFCLASS turns a wrong
// annotation into a runtime error rather than a wrong body. That is a real speedup on annotation-heavy
// code, and a real behavior change. Hence a per-file opt-in behind a flag that is off by default.
LUAU_FASTFLAGVARIABLE(DebugLuwuCompilerTrustsTypeAnnotations)

namespace Luau
{

using namespace Luau::Compile;

static const uint32_t kDefaultAllocPc = ~0u;
static const size_t kNoClosureEdge = ~size_t(0);

void escapeAndAppend(std::string& buffer, const char* str, size_t len)
{
    if (memchr(str, '%', len))
    {
        for (size_t characterIndex = 0; characterIndex < len; ++characterIndex)
        {
            char character = str[characterIndex];
            buffer.push_back(character);

            if (character == '%')
                buffer.push_back('%');
        }
    }
    else
        buffer.append(str, len);
}

CompileError::CompileError(const Location& location, std::string message)
    : location(location)
    , message(std::move(message))
{
}

CompileError::~CompileError() throw() {}

const char* CompileError::what() const throw()
{
    return message.c_str();
}

const Location& CompileError::getLocation() const
{
    return location;
}

// NOINLINE is used to limit the stack cost of this function due to std::string object / exception plumbing
LUAU_NOINLINE void CompileError::raise(const Location& location, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    std::string message = vformat(format, args);
    va_end(args);

    throw CompileError(location, message);
}

static BytecodeBuilder::StringRef sref(AstName name)
{
    LUAU_ASSERT(name.value);
    return {name.value, strlen(name.value)};
}

static BytecodeBuilder::StringRef sref(AstArray<char> data)
{
    LUAU_ASSERT(data.data);
    return {data.data, data.size};
}

static BytecodeBuilder::StringRef sref(AstArray<const char> data)
{
    LUAU_ASSERT(data.data);
    return {data.data, data.size};
}

// Luwu Traits (rfcs/classes/traits.md): a field a trait provides with a constant default. The default goes in the trait's
// shape, and implementing classes copy it into their own, so `__traitinit` doesn't compute it. A default wins over a
// trait parameter restating the field (see ClassMemberSynthesis::visitTrait).
static bool isTraitConstantField(const AstClassProperty& prop)
{
    return !prop.expectLocation && prop.defaultValue && isConstantClassDefault(prop.defaultValue);
}

// Luwu Traits (rfcs/classes/traits.md): whether a field is one of each object's, rather than one value on the class or
// trait (`shared`, `static`, `own`), which lives in a static slot like a function. A scoped field and a class's
// value for one (`Animal.species = value`) aren't the class's fields either.
// Luwu Traits (rfcs/classes/traits.md): a trait's scoped field that each object has a value of, and whose default isn't a
// constant. Every object gets a fresh value, like a field default: the trait's `__traitinit` writes it, qualified.
static bool isComputedScopedObjectField(const AstClassProperty& prop)
{
    bool perObject = prop.scopedLocation && isScopedPerObject(prop);
    return perObject && !prop.expectLocation && prop.defaultValue && !isConstantClassDefault(prop.defaultValue);
}

// Luwu Classes (rfcs/classes): whether the class or trait body declares a field `name`, which restates the primary
// constructor parameter of that name
static bool classBodyDeclaresProperty(AstStatClass* decl, AstName name)
{
    for (const AstClassMember& member : decl->members)
    {
        if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->name == name && isObjectField(*prop))
            return true;
    }

    return false;
}

// Luwu Traits (rfcs/classes/traits.md): a class's value of a trait's per-object scoped field, `Animal.items = {}`. Each
// object holds it in an unnamed slot of the class's own fields, and the class's constructors compute it like a field
// default.
static bool isScopedObjectValue(const AstClassProperty& prop)
{
    return prop.qualifiedTrait && isScopedPerObject(prop);
}

// Luwu Classes (rfcs/classes): how many named fields of its own a class has: its body's fields, then the primary
// constructor parameters the body doesn't restate. Its scoped values' slots come after them (classScopedValueSlots).
static uint32_t classNamedFieldCount(AstStatClass* decl)
{
    uint32_t count = 0;
    for (const AstClassMember& member : decl->members)
    {
        if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && isObjectField(*prop))
            count++;
    }

    if (decl->primaryConstructor)
    {
        for (AstLocal* param : decl->primaryConstructor->args)
            if (!classBodyDeclaresProperty(decl, param->name))
                count++;
    }

    return count;
}

// Luwu Traits (rfcs/classes/traits.md): the class's per-object scoped values (isScopedObjectValue) in declaration order,
// each with its object slot
static std::vector<std::pair<const AstClassProperty*, uint32_t>> classScopedValueSlots(AstStatClass* decl)
{
    std::vector<std::pair<const AstClassProperty*, uint32_t>> values;
    uint32_t slot = classNamedFieldCount(decl);

    for (const AstClassMember& member : decl->members)
    {
        if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && isScopedObjectValue(*prop))
            values.emplace_back(prop, slot++);
    }

    return values;
}

// Luwu Traits (rfcs/classes/traits.md): the object slot of the class's per-object scoped value `prop`
static uint32_t classScopedValueSlot(AstStatClass* decl, const AstClassProperty* prop)
{
    for (const auto& [value, slot] : classScopedValueSlots(decl))
        if (value == prop)
            return slot;

    LUAU_ASSERT(!"not a scoped value of the class");
    return 0;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): the class `decl` is nested in that an `implements` or `needs`
// entry names by its path (`implements Outer.Inner`), or nullptr. The entry reads that class's binding
// (DeclarationBindings) because the outer class only gets `Inner` as a member after `Inner` is built.
static const AstStatClass* enclosingClassNamed(AstExpr* expr, const AstStatClass* decl)
{
    AstExprIndexName* member = expr->as<AstExprIndexName>();
    if (!member)
        return nullptr;

    std::optional<std::string> path = dottedGlobalName(expr);
    for (const AstStatClass* outer = decl->outerClass; outer; outer = outer->outerClass)
    {
        if (path && *path == outer->name->name.value)
            return outer;

        // Luwu Classes (rfcs/classes): in a block, the path starts at the local of the outermost class
        AstExprLocal* root = member->expr->as<AstExprLocal>();
        const AstStatClass* around = outer->outerClass;
        bool namesOuter = around && member->index == outer->memberName();
        if (namesOuter && (root ? root->local == around->name : enclosingClassNamed(member->expr, outer) == around))
            return outer;
    }

    return nullptr;
}

struct Compiler
{
    struct RegScope;

    // Luwu Classes (rfcs/classes): the locals that class, trait, enum, and tag statements bind. See declarationOf.
    struct DeclarationBindings
    {
        // The local that a top-level declaration binds. Code reads it by name.
        DenseHashMap<AstName, AstLocal*> topLevel{AstName{}};
        // The declaration that binds each local, in any scope
        DenseHashMap<AstLocal*, AstStatClass*> declarations{nullptr};
        // The classes with each name. classNamedAt looks up the class that a type annotation names here, to inline the methods
        // called on a typed receiver.
        DenseHashMap<AstName, std::vector<AstStatClass*>> byName{AstName{}};
        // The block each block-scoped class is declared in
        DenseHashMap<AstStatClass*, Location> blocks{nullptr};

        // A local that holds a class because of an assignment
        struct ClassAssignment
        {
            AstStatClass* decl = nullptr;
            AstExpr* value = nullptr;
            Location location;
            // code after the assignment, in the local's scope, always runs after it
            bool alwaysRuns = false;
        };

        // The locals declared without a value whose only assignment is a class (see classHeldBy)
        DenseHashMap<AstLocal*, ClassAssignment> assignments{nullptr};
        // the innermost function around each class statement, or null at the top level
        DenseHashMap<AstStatClass*, AstExprFunction*> enclosingFunctions{nullptr};
        // some class statement is in a function or loop (AstStatClass::isNewEachRun)
        bool anyIsNewEachRun = false;
    };

    // Data compileFunction needs to emit a method's CHECKSELFCLASS: an expression that evaluates to
    // the owning class (for the check's class register), and the method's name for the error the
    // check raises when it fails.
    //
    // No error string is built here. The VM formats the message at runtime from the instruction's
    // operands: the method's class from the class operand, the receiver's actual class or type from
    // the checked register, and the `.`/`:` spelling of the call from operand C.
    struct SelfClassCheck
    {
        AstExpr* classExpr;
        AstName methodName;
    };

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a class or trait declared in a class's body, and the
    // statement it's compiled as (hoistNestedClasses)
    struct NestedClassMember
    {
        const AstClassNestedDeclaration* declaration;
        AstStatClass* decl;
    };

    // Luwu Traits (rfcs/classes/traits.md): a class's copy of one of its traits' functions, compiled as the class's own
    // method and handed to the VM with LBC_NEWCLASSMEMBER_TRAITCOPY. See buildTraitFunctionCopies.
    struct TraitFunctionCopy
    {
        AstStatClass* trait;
        AstName name;
        AstExprFunction* function;
        // a copy of a scoped function, which may share its name with an unscoped one
        bool scoped = false;
        // a copy of a function that the class value doesn't read. One that only the class value reads may have the same name.
        bool instancesOnly = false;
    };

    // Luwu Traits (rfcs/classes/traits.md): what the compiler knows of the traits a class implements
    struct ClassTraits
    {
        // The traits declared before the class in this file, ordered as the runtime attaches them (sameFileTraits)
        std::vector<AstStatClass*> traits;
        // Whether `traits` has every trait of the class. The names the class can get from a trait are known then.
        bool complete = true;
        std::vector<TraitFunctionCopy> copies;
    };

    Compiler(BytecodeBuilder& bytecode, const CompileOptions& options, AstNameTable& names)
        : bytecode(bytecode)
        , options(options)
        , functions(nullptr)
        , classInitFieldDefaults(nullptr)
        , classPodDefaultsFn(nullptr)
        , classPrimaryInitFn(nullptr)
        , traitInitFn(nullptr)
        , traitNeedsFn(nullptr)
        , classImplementsFn(nullptr)
        , classConstructors(nullptr)
        , constructorClass(nullptr)
        , traitInitHosts(nullptr)
        , classPrimaryInitCost(nullptr)
        , classPodConstDefaults(nullptr)
        , classMethodSelfChecks(nullptr)
        , classLocalFinalized(nullptr)
        , locals(nullptr)
        , globals(AstName())
        , variables(nullptr)
        , constants(moduleIndex)
        , locstants(nullptr)
        , tableShapes(nullptr)
        , builtins(nullptr)
        , userdataTypes(AstName())
        , functionTypes(nullptr)
        , localTypes(nullptr)
        , exprTypes(moduleIndex)
        , builtinTypes(options.vectorType)
        , names(names)
        , exportTableLocal(names.getOrAdd("__EXP"), Location(), nullptr, 0, 0, nullptr, true)
    {
        // preallocate some buffers that are very likely to grow anyway; this works around std::vector's inefficient growth policy for small arrays
        localStack.reserve(16);
        upvals.reserve(16);
    }

    void checkConstant(int32_t constant, const Location& location)
    {
        if (constant < 0)
            CompileError::raise(location, "Exceeded constant limit; simplify the code to compile");
    }

    // Luwu Tags (rfcs/tags.md): the current function's constant for a tag statement without a class. At the top level it's the
    // tag. In a function or block, each run of the statement declares a new tag like it (DECLARETAG).
    int32_t addTagConstant(AstStatClass* decl)
    {
        uint32_t& declaration = tagDeclarationIds[decl];
        if (declaration == 0)
            declaration = uint32_t(tagDeclarationIds.size());

        BytecodeBuilder::StringRef field = {nullptr, 0};
        if (decl->tagKind == AstTagKind::OneValue)
            field = sref(decl->primaryConstructor->args.data[0]->name);

        uint32_t flags = 0;
        if (decl->hasPrivateTagField())
            flags |= LBC_TAG_PRIVATEFIELD;
        if (decl->hasPrivateTagConstructor())
            flags |= LBC_TAG_PRIVATECONSTRUCTOR;
        if (decl->tagKind != AstTagKind::OneValue && decl->implements.size == 0 && !decl->outerClass)
            flags |= LBC_TAG_PLAIN;

        int32_t cid = bytecode.addConstantTag(sref(AstName(decl->declaredName())), field, flags, declaration);
        checkConstant(cid, decl->name->location);
        return cid;
    }

    // Luwu Tags (rfcs/tags.md): whether each run of the tag statement `decl` makes a new tag, a copy of its constant
    static bool declaresNewTag(const AstStatClass* decl)
    {
        return decl->tagStatement.isLocal || decl->isNewEachRun();
    }

    // Luwu Tags (rfcs/tags.md): the rest of a tag statement, once `reg` holds the tag, or everything with `declaresNew`. A
    // default that some call can't compile in place is stored with the tag, as a function. The function is a closure over the
    // locals in scope here.
    void emitDeclareTag(AstStatClass* decl, uint8_t reg, bool declaresNew)
    {
        AstExprFunction** fielddefault = tagDefaultFn.find(decl);
        if (!declaresNew && !fielddefault)
            return;

        RegScope rs(this);
        uint8_t flags = 0;
        uint8_t defaultReg = 0;
        uint32_t cid = 0;

        if (declaresNew)
        {
            flags |= LBC_DECLARETAG_NEW;
            cid = uint32_t(addTagConstant(decl));
        }

        if (fielddefault)
        {
            flags |= LBC_DECLARETAG_DEFAULT;
            defaultReg = allocReg(decl, 1u);

            // a default that reads the tag captures this register before the tag is made
            const std::vector<AstLocal*>& upvals = functions[*fielddefault].upvals;
            if (declaresNew && std::find(upvals.begin(), upvals.end(), decl->name) != upvals.end())
                bytecode.emitABC(LOP_LOADNIL, reg, 0, 0);

            compileExprFunction(*fielddefault, defaultReg);
        }

        bytecode.emitABC(LOP_DECLARETAG, reg, flags, defaultReg);
        bytecode.emitAux(cid);
    }

    // Luwu Classes (rfcs/classes): the shape flags of the field a primary constructor's parameter declares. The parameter
    // gives its field a value (LBC_CLASSMEMBER_HASDEFAULT), through the synthesized `__init` rather than a default in the
    // class shape.
    static uint32_t parameterFieldFlags(const AstStatClass* decl, const AstClassPrimaryConstructorParamQualifiers& qualifiers)
    {
        uint32_t flags = LBC_CLASSMEMBER_FIELD | uint32_t(decl->instanceWord()) | LBC_CLASSMEMBER_HASDEFAULT;
        if (qualifiers.visibility == AstClassMemberVisibility::Private)
            flags |= LBC_CLASSMEMBER_PRIVATE;
        if (qualifiers.isConst)
            flags |= LBC_CLASSMEMBER_CONST;
        return flags;
    }

    int getLocalReg(AstLocal* local)
    {
        Local* l = locals.find(local);

        if (!l || !l->allocated)
            return -1;

        // Luwu: markUnreadClosures finds the local functions whose closures nothing reads
        l->read = true;
        return l->reg;
    }

    uint8_t getUpval(AstLocal* local)
    {
        for (size_t uid = 0; uid < upvals.size(); ++uid)
            if (upvals[uid] == local)
                return uint8_t(uid);

        if (upvals.size() >= kMaxUpvalueCount)
            CompileError::raise(
                local->location, "Out of upvalue registers when trying to allocate %s: exceeded limit %d", local->name.value, kMaxUpvalueCount
            );

        // mark local as captured so that closeLocals emits LOP_CLOSEUPVALS accordingly
        // note: this can't account for classLocalFinalized (see its declaration) -- nested function
        // bodies are all compiled up front, before any class has been compiled/finalized, so that
        // ordering information doesn't exist yet here. The REF-capture case for hoisted class
        // locals is instead marked explicitly where it's actually decided, in compileExprFunction.
        Variable* v = variables.find(local);

        if (v && v->written)
        {
            Local& l = locals[local];
            l.captured = true;

            if (l.allocated)
                regCaptured[l.reg] = true;
        }

        upvals.push_back(local);

        return uint8_t(upvals.size() - 1);
    }

    bool atTopLevel() const
    {
        return currentFunction != nullptr && currentFunction->functionDepth == 0 && blockDepth == 0 && loops.empty();
    }

    void checkExportedLocal(AstLocal* local, const Location& location)
    {
        if (local->isExported)
        {
            if (!atTopLevel())
            {
                // We can catch some non top-level usages in the parser, but for others, like in loops, we also catch them here
                CompileError::raise(location, "'export' may only be applied to top-level statements");
            }

            exportedLocals.push_back(local);
        }
    }

    void ensureExportTable(AstNode* node)
    {
        if (locals.contains(&exportTableLocal))
            return;

        LUAU_ASSERT(atTopLevel());

        uint8_t tableReg = allocReg(node, 1u);
        bytecode.emitABC(LOP_NEWTABLE, tableReg, encodeHashSize(0), 0);
        bytecode.emitAux(0);

        pushLocal(&exportTableLocal, tableReg, kDefaultAllocPc);
    }

    uint8_t getExportTableReg(AstNode* node)
    {
        if (int reg = getLocalReg(&exportTableLocal); reg >= 0)
            return uint8_t(reg);

        uint8_t upval = getUpval(&exportTableLocal);
        uint8_t reg = allocReg(node, 1u);
        bytecode.emitABC(LOP_GETUPVAL, reg, upval, 0);
        return reg;
    }

    bool alwaysTerminates(AstStat* node) const
    {
        return Compile::alwaysTerminates(constants, node);
    }

    void emitLoadK(uint8_t target, int32_t cid)
    {
        LUAU_ASSERT(cid >= 0);

        if (cid < 32768)
        {
            bytecode.emitAD(LOP_LOADK, target, int16_t(cid));
        }
        else
        {
            bytecode.emitAD(LOP_LOADKX, target, 0);
            bytecode.emitAux(cid);
        }
    }

    AstExpr* tryIndexConstantTable(AstExprIndexName* expr)
    {
        // If we are referring to a local
        AstExprLocal* tableLocal = unwrapExprOfType<AstExprLocal>(expr->expr);
        if (!tableLocal)
            return nullptr;

        // And it's not mutable and has an initializer
        AstExpr* init = getKnownInit(variables, tableLocal);
        if (!init)
            return nullptr;

        // And the local is a constant table
        TableConstantKind* tableKind = tableConstants.find(tableLocal->local);
        if (!tableKind || *tableKind != ConstantTable)
            return nullptr;

        AstExprTable* table = unwrapExprOfType<AstExprTable>(init);
        if (!table)
            return nullptr;

        // Look into the initializer to find the function value
        AstExpr* match = nullptr;

        for (const AstExprTable::Item& item : table->items)
        {
            if (item.kind == AstExprTable::Item::Kind::Record || item.kind == AstExprTable::Item::Kind::General)
            {
                Constant* keyConstant = constants.find(item.key);

                // Dynamic key can alias any of the constant keys
                if (!keyConstant)
                {
                    match = nullptr;
                }
                else if (keyConstant->type == Constant::Type_String && keyConstant->stringLength != 0)
                {
                    AstName keyName = names.getOrAdd(keyConstant->valueString, keyConstant->stringLength);

                    // No break as last match determines the lookup result if there are duplicates
                    if (keyName == expr->index)
                        match = item.value;
                }
            }
        }

        return match;
    }

    AstExprFunction* getFunctionExpr(AstExpr* node)
    {
        if (AstExprLocal* expr = node->as<AstExprLocal>())
        {
            AstExpr* init = getKnownInit(variables, expr);

            return init ? getFunctionExpr(init) : nullptr;
        }
        else if (AstExprIndexName* expr = node->as<AstExprIndexName>(); expr && !expr->qualifiedTrait)
        {
            if (AstExpr* value = tryIndexConstantTable(expr))
                return getFunctionExpr(value);

            return nullptr;
        }
        else if (AstExprGroup* expr = node->as<AstExprGroup>())
            return getFunctionExpr(expr->expr);
        else if (AstExprTypeAssertion* expr = node->as<AstExprTypeAssertion>())
            return getFunctionExpr(expr->expr);
        else if (AstExprInstantiate* expr = node->as<AstExprInstantiate>())
            return getFunctionExpr(expr->expr);
        else
            return node->as<AstExprFunction>();
    }

    bool isExportedClass(const AstLocal* local) const
    {
        return std::any_of(
            exportedClasses.begin(),
            exportedClasses.end(),
            [local](const auto& entry)
            {
                return entry.first == local;
            }
        );
    }

    void compileExportTable()
    {
        LUAU_ASSERT(!exportedLocals.empty() || !exportedClasses.empty());
        LUAU_ASSERT(currentFunction);

        // this arises when we have a module that is only exporting classes
        if (!locals.contains(&exportTableLocal))
        {
            uint8_t tableReg = allocReg(currentFunction, 1u);
            bytecode.emitABC(LOP_NEWTABLE, tableReg, encodeHashSize(unsigned(exportedLocals.size() + exportedClasses.size())), 0);
            bytecode.emitAux(0);
            pushLocal(&exportTableLocal, tableReg, kDefaultAllocPc);
        }

        AstExprFunction* locNode = currentFunction;
        int exportReg = getLocalReg(&exportTableLocal);
        LUAU_ASSERT(exportReg >= 0);
        uint8_t tableReg = uint8_t(exportReg);

        if (FFlag::LuwuClasses)
        {
            for (auto& [classLocal, classReg] : exportedClasses)
            {
                BytecodeBuilder::StringRef classNameRef = sref(classLocal->name);
                int32_t classNameCid = bytecode.addConstantString(classNameRef);
                if (classNameCid < 0)
                    CompileError::raise(locNode->location, "Exceeded constant limit; simplify the code to compile");

                bytecode.emitABC(LOP_SETTABLEKS, classReg, tableReg, uint8_t(BytecodeBuilder::getStringHash(classNameRef)));
                bytecode.emitAux(classNameCid);
            }
        }

        uint8_t freezeReg = allocReg(locNode, 2u);
        AstName freezeName = names.getOrAdd("freeze");
        int32_t freezeCid = bytecode.addConstantString(sref(freezeName));
        if (freezeCid < 0)
            CompileError::raise(locNode->location, "Exceeded constant limit; simplify the code to compile");

        AstName tableName = names.getOrAdd("table");
        int32_t tableCid = bytecode.addConstantString(sref(tableName));
        if (tableCid < 0)
            CompileError::raise(locNode->location, "Exceeded constant limit; simplify the code to compile");

        // GETIMPORT encodes each constant index in 10 bits; past that, read `table.freeze` with a global lookup
        int32_t cid = -1;
        uint32_t iid = 0;
        if (tableCid < 1024 && freezeCid < 1024)
        {
            iid = BytecodeBuilder::getImportId(tableCid, freezeCid);
            cid = bytecode.addImport(iid);
        }

        if (cid >= 0 && cid < 32768)
        {
            bytecode.emitAD(LOP_GETIMPORT, freezeReg, int16_t(cid));
            bytecode.emitAux(iid);
        }
        else
        {
            bytecode.emitABC(LOP_GETGLOBAL, freezeReg, 0, uint8_t(BytecodeBuilder::getStringHash(sref(tableName))));
            bytecode.emitAux(tableCid);
            bytecode.emitABC(LOP_GETTABLEKS, freezeReg, freezeReg, uint8_t(BytecodeBuilder::getStringHash(sref(freezeName))));
            bytecode.emitAux(freezeCid);
        }

        bytecode.emitABC(LOP_MOVE, uint8_t(freezeReg + 1), tableReg, 0);
        bytecode.emitABC(LOP_CALL, freezeReg, 2, 2);

        closeLocals(0);
        bytecode.emitABC(LOP_RETURN, freezeReg, 2, 0);
    }

    void compileFunctionArgDefaults(AstExprFunction* func)
    {
        for (size_t i = 0; i < func->argsDefaults.size; ++i)
        {
            AstExpr* defaultValue = func->argsDefaults.data[i];
            if (defaultValue == nullptr)
                continue;

            // Guaranteed to have been allocated by the caller.
            AstLocal* param = func->args.data[i];
            const Local* l = locals.find(param);
            LUAU_ASSERT(l && l->allocated);

            // compiling the default can add locals, which moves every record in `locals` and leaves `l` dangling
            const uint8_t reg = l->reg;

            size_t jumpLabel = bytecode.emitLabel();
            // Compare our register to nil.
            bytecode.emitAD(LOP_JUMPXEQKNIL, reg, 0);
            // Invert condition.
            bytecode.emitAux(0 | 0x80000000);

            { // Make a new scope to save on registers.
                RegScope rs_expr(this);
                compileExpr(defaultValue, reg, true);
            }

            patchJump(defaultValue, jumpLabel, bytecode.emitLabel());

            // Luwu Function Default Arguments (rfcs/function-default-arguments.md): the default is computed in the
            // parameter's register, and the parameter's debug range starts after that code. Error messages and
            // debuggers then never show a half-computed value under the parameter's name.
            locals[param].debugpc = bytecode.getDebugPC();
        }
    }

    uint32_t compileFunction(AstExprFunction* func, uint8_t& protoflags)
    {
        LUAU_TIMETRACE_SCOPE("Compiler::compileFunction", "Compiler");

        if (func->debugname.value)
            LUAU_TIMETRACE_ARGUMENT("name", func->debugname.value);

        LUAU_ASSERT(!functions.contains(func));
        LUAU_ASSERT(regTop == 0 && stackSize == 0 && localStack.empty() && upvals.empty());
        inlinedInstructions = 0;
        if (FFlag::LuauExportValueSyntax)
            currentFunction = func;

        // Luwu Traits (rfcs/classes/traits.md): a function of a trait function copy creates closures from the copies
        const FunctionCopies* const* copies = functionCopiesOf.find(func);
        activeFunctionCopies = copies ? *copies : nullptr;

        RegScope rs(this);

        bool self = func->self != 0;
        uint32_t fid = bytecode.beginFunction(uint8_t(self + func->args.size), func->vararg);
        currentFunctionId = fid;

        setDebugLine(func);

        if (func->vararg)
            bytecode.emitABC(LOP_PREPVARARGS, uint8_t(self + func->args.size), 0, 0);

        uint8_t args = allocReg(func, self + unsigned(func->args.size));

        if (func->self)
            pushLocal(func->self, args, kDefaultAllocPc);

        for (size_t i = 0; i < func->args.size; ++i)
            pushLocal(func->args.data[i], uint8_t(args + self + i), kDefaultAllocPc);

        argCount = localStack.size();

        currentFunction = func;

        // Luwu Classes (rfcs/classes): the VM reads the class from upvalue 0 for private access (LPF_CLASS_UPVALUE)
        AstStatClass* codeOf = FFlag::LuwuClasses ? lexicalClassOf(func) : nullptr;
        if (codeOf && codeOf->isNewEachRun())
        {
            uint8_t uid = getUpval(codeOf->name);
            LUAU_ASSERT(uid == 0);
        }

        // Runtime checking of `self` for methods (see rfcs/classes): verify `self` is actually
        // an instance of this method's own class before running anything else in the body,
        // including field defaults below -- an invalid `self` shouldn't get that far. A single
        // CHECKSELFCLASS opcode: falls through on success, raises on mismatch.
        //
        // A well-formed `obj:method()` can't reach this: the namecall resolves the method on the
        // receiver's own class, so `self` is an instance by construction. Only a `.`-call with an
        // explicit receiver (`SomeClass.method(x)`, or a method value called later) gets here, hence
        // `selfCall= false`. Inline sites pass the real spelling; see compileInlinedCall.
        if (FFlag::LuwuClasses)
        {
            if (const SelfClassCheck* selfCheck = classMethodSelfChecks.find(func))
            {
                // The class is a constant of this very proto, so the check reads it from
                // Proto::ownerclass rather than a register: no GETUPVAL per call, and no upvalue
                // capture forced on a method that would otherwise have none (which would cost it
                // DUPCLOSURE sharing). See LBC_SELFCLASS_OWNER. Inline sites cannot use this form --
                // they run under the caller's proto -- and still pass a register.
                emitSelfClassCheck(selfCheck->methodName, args, selfClassOperand(func), /* selfCall= */ false, func->location);
            }
            else if (const AstClassMethod* classMethod = classMethodOf(func))
            {
                // Luwu Traits (rfcs/classes/traits.md): a class method's `Self` is the class it belongs to, checked the
                // same way
                emitSelfClassCheck(classMethod->functionName, args, selfClassOperand(func), /* selfCall= */ false, func->location, true);
            }
        }

        // Luwu Traits (rfcs/classes/traits.md): a class's trait fields are initialized before its own fields, so its
        // own initializers can override them. A primary constructor's `__init` does it after its parameter defaults,
        // which its `implements` arguments may use; any other host does it first thing.
        AstStatClass* const* traitInitClass = FFlag::LuwuClasses ? traitInitHosts.find(func) : nullptr;
        bool traitInitAfterArgDefaults = traitInitClass && (*traitInitClass)->primaryConstructor;

        // every host takes the object under construction as its first parameter
        LUAU_ASSERT(!traitInitClass || func->args.size > 0);

        if (traitInitClass && !traitInitAfterArgDefaults)
            compileTraitInit(*traitInitClass, args);

        // Inline this class's field defaults ("self.field = defaultExpr") as the very first
        // statements of a user-defined `__init`, ahead of the user's own body. This makes
        // defaults re-evaluate on every construction (each is ordinary bytecode running inside
        // `__init` itself) with no extra closure or call, and lets `const` fields set here still
        // be reassigned later in the same `__init` body per the class RFC.
        if (FFlag::LuwuClasses)
        {
            if (const std::vector<ClassFieldDefault>* defaults = classInitFieldDefaults.find(func))
            {
                LUAU_ASSERT(func->args.size > 0);
                uint8_t selfReg = args;

                for (const ClassFieldDefault& fd : *defaults)
                {
                    RegScope rsDefault(this);
                    setDebugLine(fd.value);
                    uint8_t valueReg = compileExprAuto(fd.value, rsDefault);

                    LValue lv{LValue::Kind_IndexName};
                    lv.reg = selfReg;
                    lv.name = sref(fd.name);
                    lv.location = fd.value->location;
                    // Luwu Traits (rfcs/classes/traits.md): the prologue's CHECKSELFCLASS proved `self` is an object of
                    // the class, whose own slots are where the compiler put them
                    lv.objectMember = fd.slot;

                    compileAssign(lv, valueReg, nullptr);
                }
            }
        }

        if (FFlag::LuwuDefaultArguments)
            compileFunctionArgDefaults(func);

        if (traitInitClass && traitInitAfterArgDefaults)
            compileTraitInit(*traitInitClass, args);

        // Luwu Classes (rfcs/classes): a class's constructor has an empty body in the tree; its construction is emitted here
        if (FFlag::LuwuClasses)
        {
            if (AstStatClass* const* constructed = constructorClass.find(func))
                compileClassConstructor(*constructed);
        }

        AstStatBlock* stat = func->body;

        bool terminatesEarly = false;
        Location terminationLocation;

        preallocateHoistedBindings(stat);

        std::vector<AssertProof> assertProofs;

        for (size_t i = 0; i < stat->body.size; ++i)
        {
            AstStat* bodyStat = stat->body.data[i];
            compileStat(bodyStat);

            if (alwaysTerminates(bodyStat))
            {
                terminatesEarly = true;
                break;
            }

            noteAssertProof(bodyStat, stat->body, i, assertProofs);
        }

        restoreAssertProofs(assertProofs);

        // valid function bytecode must always end with RETURN
        // we elide this if we're guaranteed to hit a RETURN statement regardless of the control flow
        if (FFlag::LuauExportValueSyntax)
        {
            setDebugLineEnd(stat);
            // in main
            if ((!exportedLocals.empty() || !exportedClasses.empty()) && atTopLevel())
            {
                compileExportTable();
            }
            else
            {
                if (!terminatesEarly)
                {
                    closeLocals(0);

                    bytecode.emitABC(LOP_RETURN, 0, 1, 0);
                }
            }
        }
        else
        {
            if (!terminatesEarly)
            {
                setDebugLineEnd(stat);
                closeLocals(0);

                bytecode.emitABC(LOP_RETURN, 0, 1, 0);
            }
        }

        // constant folding may remove some upvalue refs from bytecode, so this puts them back
        if (options.optimizationLevel >= 1 && options.debugLevel >= 2)
            gatherConstUpvals(func);

        bytecode.setDebugFunctionLineDefined(func->location.begin.line + 1);

        if (options.debugLevel >= 1 && func->debugname.value)
            bytecode.setDebugFunctionName(sref(func->debugname));

        // Luwu structured runtime errors: upvalue and local names are kept from debug level 1, the default, where upstream
        // only keeps them at level 2. Runtime errors name the value they're about with them (`(upvalue 'foo')`). They
        // only add to the bytecode's debug section, so nothing at runtime gets slower.
        if (options.debugLevel >= 1 && !upvals.empty())
        {
            for (AstLocal* l : upvals)
                bytecode.pushDebugUpval(sref(l->name));
        }

        if (options.typeInfoLevel >= 1)
        {
            for (AstLocal* l : upvals)
            {
                LuauBytecodeType ty = LBC_TYPE_ANY;

                if (LuauBytecodeType* recordedTy = localTypes.find(l))
                    ty = *recordedTy;

                bytecode.pushUpvalTypeInfo(ty);
            }
        }

        if (options.optimizationLevel >= 1)
            bytecode.foldJumps();

        bool hasLongJumpError = false;
        bytecode.expandJumps(hasLongJumpError);

        if (hasLongJumpError)
            CompileError::raise(func->location, "Exceeded jump distance limit; simplify the code to compile");

        popLocals(0);

        if (bytecode.getInstructionCount() > kMaxInstructionCount)
            CompileError::raise(func->location, "Exceeded function instruction limit; split the function into parts to compile");

        // note: we move types out of typeMap which is safe because compileFunction is only called once per function
        if (std::string* funcType = functionTypes.find(func))
            bytecode.setFunctionTypeInfo(std::move(*funcType));

        // top-level code only executes once so it can be marked as cold if it has no loops; code with loops might be profitable to compile natively
        if (func->functionDepth == 0 && !hasLoops)
            protoflags |= LPF_NATIVE_COLD;

        if (func->hasNativeAttribute())
            protoflags |= LPF_NATIVE_FUNCTION;

        // Luwu @noinline (rfcs/noinline-attribute.md): upstream marks every function without multret or fenv use
        // LPF_INLINABLE, for a native-code inliner to read. A `@noinline` function is left unmarked so that
        // inliner honors the attribute too.
        const bool isNoinline = FFlag::LuwuNoinlineAttribute && func->hasAttribute(AstAttr::Type::Noinline);
        // A function that calls require can't be inlined: require resolves paths from the chunk of the function that calls it.
        // debug.info and debug.traceback read the call stack. An inlined function has no frame on it.
        // Luwu: runtime inlining skips global functions and code compiled below -O2. Upstream inlines both.
        bool isInlinable = options.optimizationLevel >= 2 && !hasMultiRet && !hasRequire && !readsCallStack && !getfenvUsed && !setfenvUsed &&
                           !isNoinline && !globalFunctions.contains(func);
        uint64_t costModel = 0;
        if (isInlinable && upvals.empty())
        {
            protoflags |= LPF_INLINABLE;
            costModel = modelCost(moduleIndex, func->body, func->args.data, func->args.size, builtins, constants);
        }
        else if (isInlinable)
        {
            protoflags |= LPF_INLINABLE_WITH_UPVALUES;
        }

        if (isInlinable && encouragesInline(func))
            protoflags |= LPF_INLINE_ENCOURAGED;

        uint32_t instructionCount = uint32_t(bytecode.getInstructionCount());
        bytecode.endFunction(uint8_t(stackSize), uint8_t(upvals.size()), protoflags, costModel);

        Function& f = functions[func];
        f.id = fid;
        f.upvals = upvals;
        f.instructionCount = instructionCount;
        f.hasLoops = hasLoops;
        f.readsCallStack = readsCallStack;

        // record information for inlining
        if (options.optimizationLevel >= 2 && !func->vararg && !func->self && !getfenvUsed && !setfenvUsed)
        {
            f.canInline = !readsCallStack && !isNoinline && !declaresClass;
            f.stackSize = stackSize;
            f.costModel = costModel == 0 ? modelCost(moduleIndex, func->body, func->args.data, func->args.size, builtins, constants) : costModel;

            // track functions that only ever return a single value so that we can convert multret calls to fixedret calls
            if (alwaysTerminates(func->body))
            {
                ReturnAnalysis returns(this, func);
                for (AstStatReturn* ret : functionContents.returnsOf(func))
                    returns.add(ret);

                f.returnsOne = returns.returnsOne;
                f.returnKind = returns.returnKind;
                f.returnLocal = returns.returnLocal;

                if (f.returnLocal)
                {
                    if (Local* lc = locals.find(f.returnLocal); lc && lc->captured)
                        f.returnLocalCaptured = true;
                }
            }
        }

        upvals.clear(); // note: instead of std::move above, we copy & clear to preserve capacity for future pushes
        stackSize = 0;

        argCount = 0;

        hasLoops = false;
        declaresClass = false;
        hasMultiRet = false;
        hasRequire = false;
        readsCallStack = false;
        currentFunction = nullptr;
        activeFunctionCopies = nullptr;

        return fid;
    }

    // returns true if node can return multiple values; may conservatively return true even if expr is known to return just a single value
    bool isExprMultRet(AstExpr* node)
    {
        AstExprCall* expr = node->as<AstExprCall>();
        if (!expr)
            return node->is<AstExprVarargs>();

        // Luwu try expressions: compiled to one value (compileTryResultMethod, compileTryResultVariantTest)
        // Luwu Tags (rfcs/tags.md): so is a call that makes a tag (compileTagCall)
        if (isTryResultCall(expr) || valueTags.direct.contains(expr))
            return false;

        // conservative version, optimized for compilation throughput
        if (options.optimizationLevel <= 1)
            return true;

        // handles builtin calls that can be constant-folded
        // without this we may omit some optimizations eg compiling fast calls without use of FASTCALL2K
        if (isConstant(expr))
            return false;

        // Luwu Classes (rfcs/classes): constructing an instance always yields exactly one value,
        // whether it goes through NEWOBJECT or the class's default constructor. Saying so here is what
        // lets `return ClassName(...)` and similar multret positions use the fixed-result path.
        if (FFlag::LuwuClasses && !expr->self && isKnownClassExpr(expr->func))
            return false;

        // Luwu Integers (rfcs/integers.md): a bit method of an integer returns one value
        if (FFlag::DebugLuwuIntegers && integerProofs.bitMethod(expr))
            return false;

        // handles builtin calls that can't be constant-folded but are known to return one value
        // note: optimizationLevel check is technically redundant but it's important that we never optimize based on builtins in O1
        if (options.optimizationLevel >= 2)
        {
            if (int* bfid = builtins.find(expr); bfid && *bfid != LBF_NONE)
                return getBuiltinInfo(*bfid).results != 1;
        }

        // handles local function calls where we know only one argument is returned
        AstExprFunction* func = getFunctionExpr(expr->func);
        Function* fi = func ? functions.find(func) : nullptr;

        if (fi && fi->returnsOne)
            return false;

        // Luwu Classes (rfcs/classes): a class's static function and a method on a proven receiver are known the same way
        if (FFlag::LuwuClasses)
        {
            AstExprFunction* member = knownClassCallee(expr);
            Function* mfi = member ? functions.find(member) : nullptr;
            if (mfi && mfi->returnsOne)
                return false;
        }

        // unrecognized call, so we conservatively assume multret
        return true;
    }

    // Luwu Classes (rfcs/classes): the function a `Cls.f(...)` or `obj:m(...)` call always runs, or null. A class binding
    // is const and its members can't be replaced. Before the declaration runs `Cls.f` raises, so its results don't
    // matter. A method counts only on a proven receiver: an annotation can lie about the object's class.
    AstExprFunction* knownClassCallee(AstExprCall* expr)
    {
        AstExprIndexName* idx = expr->func->as<AstExprIndexName>();
        // Luwu Traits (rfcs/classes/traits.md): `Cls:Trait.f` isn't the class's `f`
        if (!idx || idx->qualifiedTrait)
            return nullptr;

        if (!expr->self)
        {
            AstStatClass* cls = classBindingOf(idx->expr);
            return cls ? findStaticFunction(cls, idx->index) : nullptr;
        }

        ReceiverClass receiver = resolveReceiverClass(idx->expr);
        if (!receiver || !receiver.proven)
            return nullptr;

        // Luwu Tags (rfcs/tags.md): a tag runs the functions written in its traits
        if (receiver.cls->isTag())
        {
            const AstClassMethod* method = findTagMethod(receiver.cls, idx->index).method;
            return method ? method->function : nullptr;
        }

        return findInstanceMethod(receiver.cls, idx->index);
    }

    // note: this doesn't just clobber target (assuming it's temp), but also clobbers *all* allocated registers >= target!
    // this is important to be able to support "multret" semantics due to Lua call frame structure
    // Luwu: where a multret value is compiled, for the advice in an `@[inline]` call's error
    enum class MultRetUse
    {
        Return,
        Argument,
        ListItem,
    };
    MultRetUse multRetUse = MultRetUse::Return;

    bool compileExprTempMultRet(AstExpr* node, uint8_t target, MultRetUse use = MultRetUse::Return)
    {
        if (AstExprCall* expr = node->as<AstExprCall>())
        {
            multRetUse = use;

            // Luwu try expressions: compiled to one value (compileTryResultMethod, compileTryResultVariantTest)
            // Luwu Tags (rfcs/tags.md): so is a call that makes a tag (compileTagCall)
            if (isTryResultCall(expr) || valueTags.direct.contains(expr))
            {
                compileExprTemp(node, target);
                return false;
            }

            // Optimization: convert multret calls that always return one value to fixedret calls; this facilitates inlining/constant folding
            if (options.optimizationLevel >= 2 && !isExprMultRet(node))
            {
                compileExprTemp(node, target);
                return false;
            }

            // We temporarily swap out regTop to have targetTop work correctly...
            // This is a crude hack but it's necessary for correctness :(
            RegScope rs(this, target);
            compileExprCall(expr, target, /* targetCount= */ 0, /* targetTop= */ true, /* multRet= */ true);
            return true;
        }
        else if (AstExprVarargs* expr = node->as<AstExprVarargs>())
        {
            // We temporarily swap out regTop to have targetTop work correctly...
            // This is a crude hack but it's necessary for correctness :(
            RegScope rs(this, target);
            compileExprVarargs(expr, target, /* targetCount= */ 0, /* multRet= */ true);
            return true;
        }
        else
        {
            compileExprTemp(node, target);
            return false;
        }
    }

    // note: this doesn't just clobber target (assuming it's temp), but also clobbers *all* allocated registers >= target!
    // this is important to be able to emit code that takes fewer registers and runs faster
    void compileExprTempTop(AstExpr* node, uint8_t target)
    {
        // We temporarily swap out regTop to have targetTop work correctly...
        // This is a crude hack but it's necessary for performance :(
        // It makes sure that nested call expressions can use targetTop optimization and don't need to have too many registers
        RegScope rs(this, target + 1);
        compileExprTemp(node, target);
    }

    void compileExprVarargs(AstExprVarargs* expr, uint8_t target, uint8_t targetCount, bool multRet = false)
    {
        LUAU_ASSERT(targetCount < 255);
        LUAU_ASSERT(!multRet || unsigned(target + targetCount) == regTop);

        setDebugLine(expr); // normally compileExpr sets up line info, but compileExprVarargs can be called directly

        bytecode.emitABC(LOP_GETVARARGS, target, multRet ? 0 : uint8_t(targetCount + 1), 0);
    }

    void compileExprSelectVararg(AstExprCall* expr, uint8_t target, uint8_t targetCount, bool targetTop, bool multRet, uint8_t regs)
    {
        LUAU_ASSERT(targetCount == 1);
        LUAU_ASSERT(!expr->self);
        LUAU_ASSERT(expr->args.size == 2 && expr->args.data[1]->is<AstExprVarargs>());

        AstExpr* arg = expr->args.data[0];

        uint8_t argreg;

        if (int reg = getExprLocalReg(arg); reg >= 0)
            argreg = uint8_t(reg);
        else
        {
            argreg = uint8_t(regs + 1);
            compileExprTempTop(arg, argreg);
        }

        size_t fastcallLabel = bytecode.emitLabel();

        bytecode.emitABC(LOP_FASTCALL1, LBF_SELECT_VARARG, argreg, 0);

        // note, these instructions are normally not executed and are used as a fallback for FASTCALL
        // we can't use TempTop variant here because we need to make sure the arguments we already computed aren't overwritten
        compileExprTemp(expr->func, regs);

        if (argreg != regs + 1)
            bytecode.emitABC(LOP_MOVE, uint8_t(regs + 1), argreg, 0);

        bytecode.emitABC(LOP_GETVARARGS, uint8_t(regs + 2), 0, 0);

        size_t callLabel = bytecode.emitLabel();
        if (!bytecode.patchSkipC(fastcallLabel, callLabel))
            CompileError::raise(expr->func->location, "Exceeded jump distance limit; simplify the code to compile");

        // note, this is always multCall (last argument is variadic)
        bytecode.emitABC(LOP_CALL, regs, 0, multRet ? 0 : uint8_t(targetCount + 1));

        // if we didn't output results directly to target, we need to move them
        if (!targetTop)
        {
            for (size_t i = 0; i < targetCount; ++i)
                bytecode.emitABC(LOP_MOVE, uint8_t(target + i), uint8_t(regs + i), 0);
        }
    }

    // The FASTCALL form for a call with `argCount` arguments (1 to 3). `secondIsConstant` picks FASTCALL2K, whose aux is a
    // constant: the second argument, or a builtin's own constant (bit32.extract's packed field and width).
    static LuauOpcode fastcallOpcode(size_t argCount, bool secondIsConstant)
    {
        if (argCount == 1)
            return LOP_FASTCALL1;
        if (secondIsConstant)
            return LOP_FASTCALL2K;
        if (argCount == 2)
            return LOP_FASTCALL2;
        return LOP_FASTCALL3;
    }

    // Emits `opc` for `bfid` with operands `args`: registers, or for FASTCALL2K a register and a constant index. `aux2K`,
    // when set, replaces FASTCALL2K's constant.
    void emitFastcallN(LuauOpcode opc, int bfid, const uint32_t args[3], int aux2K = -1)
    {
        bytecode.emitABC(opc, uint8_t(bfid), uint8_t(args[0]), 0);

        if (opc == LOP_FASTCALL3)
            bytecode.emitAux(args[1] | (args[2] << 8));
        else if (opc != LOP_FASTCALL1)
            bytecode.emitAux(aux2K >= 0 ? uint32_t(aux2K) : args[1]);
    }

    // Emits the NAMECALL that looks up `method` on the receiver in `selfreg`, leaving the function in `regs` and the
    // receiver after it
    void emitNamecall(AstExprIndexName* method, uint8_t regs, uint8_t selfreg)
    {
        setDebugLine(method->indexLocation);

        BytecodeBuilder::StringRef iname = sref(method->index);
        int32_t cid = bytecode.addConstantString(iname);
        if (cid < 0)
            CompileError::raise(method->location, "Exceeded constant limit; simplify the code to compile");

        bytecode.emitABC(LOP_NAMECALL, regs, selfreg, uint8_t(BytecodeBuilder::getStringHash(iname)));
        bytecode.emitAux(cid);
    }

    void compileExprFastcallN(
        AstExprCall* expr,
        uint8_t target,
        uint8_t targetCount,
        bool targetTop,
        bool multRet,
        uint8_t regs,
        int bfid,
        int bfK = -1,
        bool tailCall = false
    )
    {
        LUAU_ASSERT(!expr->self);
        LUAU_ASSERT(expr->args.size >= 1);
        LUAU_ASSERT(expr->args.size <= 3);
        LUAU_ASSERT(bfid == LBF_BIT32_EXTRACTK ? bfK >= 0 : bfK < 0);
        LUAU_ASSERT(targetCount < 255);

        bool secondIsConstant = bfK >= 0 || (expr->args.size == 2 && isConstant(expr->args.data[1]));
        LuauOpcode opc = fastcallOpcode(expr->args.size, secondIsConstant);

        uint32_t args[3] = {};

        for (size_t i = 0; i < expr->args.size; ++i)
        {
            // Luwu Integers (rfcs/integers.md): a cast's mode is loaded by the import native code reads it from
            bool castMode = bfid == LBF_INTEGER_CAST && i == 1 && opc != LOP_FASTCALL2K;
            bool modeImported = castMode && compileIntegerModeImport(expr->args.data[i], uint8_t(regs + 1 + i));

            if (i > 0 && opc == LOP_FASTCALL2K)
            {
                int32_t cid = getConstantIndex(expr->args.data[i]);
                if (cid < 0)
                    CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

                args[i] = cid;
            }
            else if (modeImported)
            {
                args[i] = uint8_t(regs + 1 + i);
            }
            else if (int reg = getExprLocalReg(expr->args.data[i]); reg >= 0)
            {
                args[i] = uint8_t(reg);
            }
            else
            {
                args[i] = uint8_t(regs + 1 + i);

                // We temporarily swap out regTop to have targetTop work correctly here, see compileExprTempTop for info
                RegScope rs(this, args[i] + 1);
                args[i] = compileExprAutoTemp(expr->args.data[i], uint8_t(args[i]));
            }
        }

        if (tailCall)
            closeLocals(0);

        size_t fastcallLabel = bytecode.emitLabel();

        LUAU_ASSERT(opc != LOP_FASTCALL3 || bfK < 0);
        emitFastcallN(opc, bfid, args, bfK);

        // Set up a traditional Lua stack for the subsequent LOP_CALL / LOP_TAILCALL.
        // Note, as with other instructions that immediately follow FASTCALL, these are normally not executed and are used as a fallback for
        // these FASTCALL variants.
        for (size_t i = 0; i < expr->args.size; ++i)
        {
            if (i > 0 && opc == LOP_FASTCALL2K)
                emitLoadK(uint8_t(regs + 1 + i), args[i]);
            else if (args[i] != regs + 1 + i)
                bytecode.emitABC(LOP_MOVE, uint8_t(regs + 1 + i), uint8_t(args[i]), 0);
        }

        // note, these instructions are normally not executed and are used as a fallback for FASTCALL
        // we can't use TempTop variant here because we need to make sure the arguments we already computed aren't overwritten
        compileExprTemp(expr->func, regs);

        size_t callLabel = bytecode.emitLabel();

        // FASTCALL will skip over the instructions needed to compute function and jump over CALL which must immediately follow the instruction
        // sequence after FASTCALL
        if (!bytecode.patchSkipC(fastcallLabel, callLabel))
            CompileError::raise(expr->func->location, "Exceeded jump distance limit; simplify the code to compile");

        if (tailCall)
        {
            bytecode.emitABC(LOP_TAILCALL, regs, uint8_t(expr->args.size + 1), 0);
            bytecode.emitABC(LOP_RETURN, regs, 0, 0);
            tailCallEmitted = true;
        }
        else
        {
            bytecode.emitABC(LOP_CALL, regs, uint8_t(expr->args.size + 1), multRet ? 0 : uint8_t(targetCount + 1));
        }

        // if we didn't output results directly to target, we need to move them
        if (!targetTop && !tailCall)
        {
            for (size_t i = 0; i < targetCount; ++i)
                bytecode.emitABC(LOP_MOVE, uint8_t(target + i), uint8_t(regs + i), 0);
        }
    }

    // Luwu: `@[inline(reason)]` weighs a function's size at a third (DebugLuwuEncourageInline, encouragedInlineSize)
    static constexpr int kEncouragedInlineFactor = 3;

    // Luwu: whether `func` is marked `@[inline(reason)]`, which asks for every call the compiler can inline to be inlined
    bool encouragesInline(AstExprFunction* func) const
    {
        return FFlag::DebugLuwuEncourageInline && func->hasAttribute(AstAttr::Type::Inline);
    }

    // Luwu: a call to a function marked `@[inline]` that isn't inlined is a compile error at the call, since the attribute
    // asked for it. `because` says why, after "can't be inlined here because".
    void refuseEncouragedInline(AstExprCall* call, AstExprFunction* func, const std::string& because)
    {
        if (!encouragesInline(func))
            return;

        const char* owner = nullptr;
        char separator = 0;
        const char* name = describeInlineTarget(func, owner, separator);
        std::string written = owner ? format("%s%c%s", owner, separator, name) : name;
        CompileError::raise(call->location, "'%s' is marked @[inline] but cannot be inlined here because %s", written.c_str(), because.c_str());
    }

    // Luwu: why an `@[inline]` call that passes on all its values can't be inlined, and how to keep one
    const char* multRetRefusal() const
    {
        switch (multRetUse)
        {
        case MultRetUse::Argument:
            return "a last argument accepts multiple values; wrap this call in parentheses, pass another argument after it, or "
                   "otherwise truncate it to its first return value to prove this expression evaluates to exactly 1 value at "
                   "runtime";
        case MultRetUse::ListItem:
            return "a table's last item accepts multiple values; wrap this call in parentheses or otherwise truncate it to its "
                   "first return value to prove this expression evaluates to exactly 1 value at runtime";
        case MultRetUse::Return:
            break;
        }
        return "a return accepts multiple values; wrap this call in parentheses or otherwise truncate it to its first return "
               "value to prove this expression evaluates to exactly 1 value at runtime";
    }

    // Luwu Classes (rfcs/classes): the class `func` is a static function of, or null
    AstStatClass* staticFunctionClass(AstExprFunction* func)
    {
        AstStatClass* cls = FFlag::LuwuClasses ? lexicalClassOf(func) : nullptr;
        if (!cls)
            return nullptr;

        for (const AstClassMember& member : cls->members)
        {
            const AstClassMethod* m = member.get_if<AstClassMethod>();
            if (m && m->function == writtenFunction(func))
                return cls;
        }
        return nullptr;
    }

    // Luwu: how many calls of `func` the module has. A class method's are its name's method calls (`x:name()`), which
    // also counts calls of other classes' methods of that name: never fewer than the real number.
    unsigned encouragedCallSites(AstExprFunction* func)
    {
        const char* owner = nullptr;
        char separator = 0;
        const char* name = describeInlineTarget(func, owner, separator);
        bool method = owner && separator == ':';
        const unsigned* sites = method ? methodCallSites.find(names.getOrAdd(name)) : directCallSites.find(func);
        return sites ? std::max(*sites, 1u) : 1u;
    }

    // Luwu: what inlining a function marked @[inline] at all its call sites weighs, in instructions: a third of its size
    // (kEncouragedInlineFactor), times its copies, with each copy past the first counting two thirds. The cost model
    // can't be used for this, since it caps every cost at 127.
    int encouragedInlineSize(uint32_t instructionCount, unsigned callSites)
    {
        return int(instructionCount * (3 + 2 * (callSites - 1)) / (3 * kEncouragedInlineFactor));
    }

    void refuseEncouragedInlineTooBig(AstExprCall* call, AstExprFunction* func, uint32_t instructionCount, unsigned callSites)
    {
        if (callSites == 1)
            refuseEncouragedInline(
                call, func, format("it's too big even with %dx encouragement (%u instructions)", kEncouragedInlineFactor, instructionCount)
            );
        else
            refuseEncouragedInline(
                call,
                func,
                format(
                    "it's too big to copy to its %u call sites even with %dx encouragement (%u instructions)",
                    callSites,
                    kEncouragedInlineFactor,
                    instructionCount
                )
            );
    }

    // Luwu: why `func` never inlines, which its declaration decided (see compileFunction), so an inline of it isn't even
    // attempted. `compiled` is false for a call inside the function's own body, before the function is finished.
    std::string whyNeverInlined(AstExprFunction* func, bool compiled)
    {
        if (!compiled)
            return "it's called inside its own body";
        if (func->vararg)
            return "it's variadic";
        if (func->self)
            return "it's declared with ':' outside a class";
        if (getfenvUsed || setfenvUsed)
            return "the module uses getfenv or setfenv";
        if (const Function* fi = functions.find(func); fi && fi->readsCallStack)
            return "it calls debug.info or debug.traceback";
        return "it's also marked @noinline";
    }

    // Luwu: whether `call` calls debug.info or debug.traceback. A local alias of either function counts.
    bool isCallStackRead(AstExprCall* call) const
    {
        if (call->self)
            return false;

        Builtin builtin = getBuiltin(call->func, globals, variables);
        return builtin.isMethod("debug", "info") || builtin.isMethod("debug", "traceback");
    }

    void remarkCallStackRead(AstExprFunction* func)
    {
        if (const Function* fi = functions.find(func); fi && fi->readsCallStack)
            bytecode.addDebugRemark("inlining failed: function calls debug.info or debug.traceback");
    }

    void reportInlineTooExpensive(AstExprFunction* func, int inlinedCost, int inlineProfit)
    {
        const char* owner = nullptr;
        char separator = 0;
        const char* name = describeInlineTarget(func, owner, separator);

        if (owner)
            bytecode.addDebugRemark(
                "inlining failed: %s%c%s is too expensive (cost %d, profit %.2fx)", owner, separator, name, inlinedCost, double(inlineProfit) / 100
            );
        else
            bytecode.addDebugRemark("inlining failed: %s is too expensive (cost %d, profit %.2fx)", name, inlinedCost, double(inlineProfit) / 100);
    }

    // Luwu Traits (rfcs/classes/traits.md): is `func` a copy of a trait's function whose body, or a function in it, is being
    // compiled now, as the trait's function or as any class's copy?
    bool sharesBodyBeingCompiled(AstExprFunction* func)
    {
        const FunctionCopies* const* copies = functionCopiesOf.find(func);
        if (!copies)
            return false;

        if (currentFunction && (*copies)->contains(writtenFunction(currentFunction)))
            return true;

        return std::any_of(
            inlineFrames.begin(),
            inlineFrames.end(),
            [&](const InlineFrame& frame)
            {
                return (*copies)->contains(writtenFunction(frame.func));
            }
        );
    }

    bool tryCompileInlinedCall(
        AstExprCall* expr,
        AstExprFunction* func,
        uint8_t target,
        uint8_t targetCount,
        bool multRet,
        int thresholdBase,
        int thresholdMaxBoost,
        int depthLimit,
        AstExpr* selfExpr = nullptr,
        const char* receiverKnownBy = nullptr
    )
    {
        spendBudget(expr->location);

        Function* fi = functions.find(func);
        LUAU_ASSERT(fi);

        // For an inlined `self:method()` call, the receiver (selfExpr) is a logical extra argument
        // bound to the method's first parameter (`self`), ahead of the explicit call arguments.
        size_t selfCount = selfExpr ? 1 : 0;
        size_t providedArgs = expr->args.size + selfCount;
        auto argAt = [&](size_t i) -> AstExpr*
        {
            if (selfExpr && i == 0)
                return selfExpr;
            size_t j = i - selfCount;
            return j < expr->args.size ? expr->args.data[j] : nullptr;
        };

        // make sure we have enough register space
        if (regTop > 128 || fi->stackSize > 32)
        {
            bytecode.addDebugRemark("inlining failed: high register pressure");
            refuseEncouragedInline(expr, func, "the call needs too many registers");
            return false;
        }

        // we should ideally aggregate the costs during recursive inlining, but for now simply limit the depth
        if (int(inlineFrames.size()) >= depthLimit)
        {
            bytecode.addDebugRemark("inlining failed: too many inlined frames");
            refuseEncouragedInline(expr, func, "the call is nested in too many inlined calls");
            return false;
        }

        // compiling recursive inlining is difficult because we share constant/variable state but need to bind variables to different registers
        for (InlineFrame& frame : inlineFrames)
            if (frame.func == func)
            {
                bytecode.addDebugRemark("inlining failed: can't inline recursive calls");
                refuseEncouragedInline(expr, func, "it's called inside its own body");
                return false;
            }

        // Luwu Traits (rfcs/classes/traits.md): the copies of a trait's function share its locals. A local can only be bound to
        // one register at a time.
        if (sharesBodyBeingCompiled(func))
        {
            bytecode.addDebugRemark("inlining failed: can't inline a trait's function into itself");
            refuseEncouragedInline(expr, func, "it's called inside its own body");
            return false;
        }

        // Luwu Classes (rfcs/classes): a function expression inside the inlined body is one proto, and it
        // becomes a child of both the caller and the callee. luaR_stampownerclass stamps every child proto of a
        // class's methods with that class. So inlining the body into a different class, from outside any class
        // into a class, or from a class to outside, gives that one shared proto the wrong `ownerclass`. The
        // wrong stamp applies everywhere the proto is used, not just at this call site. For example, a free
        // function's inner closure would get private access to the class it was inlined into, from any caller.
        if (FFlag::LuwuClasses && currentFunction && lexicalClassOf(func) != lexicalClassOf(currentFunction) &&
            functionContents.hasNestedFunctions(func))
        {
            bytecode.addDebugRemark("inlining failed: nested function would change class ownership");
            refuseEncouragedInline(expr, func, "a function inside it would get another class's private access");
            return false;
        }

        // Luwu Classes (rfcs/classes): a `const` field may be written only by its class's `__init`, checked against
        // the running closure. Inlined into `__init`, another function's write would pass that check.
        if (FFlag::LuwuClasses && currentFunction)
        {
            if (AstStatClass* initClass = classOfInit(currentFunction); initClass && bodyMayWriteConstMember(func, initClass))
            {
                bytecode.addDebugRemark("inlining failed: body may write a const field of %s", initClass->name->name.value);
                refuseEncouragedInline(expr, func, format("it may write a const field of %s inside %s's __init", initClass->name->name.value, initClass->name->name.value));
                return false;
            }
        }

        // we can't inline multret functions because the caller expects L->top to be adjusted:
        // - inlined return compiles to a JUMP, and we don't have an instruction that adjusts L->top arbitrarily
        // - even if we did, right now all L->top adjustments are immediately consumed by the next instruction, and for now we want to preserve that
        // - additionally, we can't easily compile multret expressions into designated target as computed call arguments will get clobbered
        if (multRet)
        {
            bytecode.addDebugRemark("inlining failed: can't convert fixed returns to multret");
            refuseEncouragedInline(expr, func, multRetRefusal());
            return false;
        }

        // compute constant bitvector for all arguments to feed the cost model
        bool varc[8] = {};
        bool hasConstant = false;
        for (size_t i = 0; i < func->args.size && i < providedArgs && i < 8; ++i)
        {
            if (AstExpr* a = argAt(i); a && isConstant(a))
            {
                varc[i] = true;
                hasConstant = true;
            }
        }

        // if the last argument only returns a single value, all following arguments are nil
        if (providedArgs != 0 && (expr->args.size == 0 || !isExprMultRet(argAt(providedArgs - 1))))
        {
            for (size_t i = providedArgs; i < func->args.size && i < 8; ++i)
            {
                varc[i] = true;
                hasConstant = true;
            }
        }

        // If we had constant arguments that can affect the cost model of this specific call in non-trivial ways
        uint64_t callCostModel = fi->costModel;

        if (hasConstant)
            callCostModel = costModelInlinedCall(expr, func, selfExpr);

        // we use a dynamic cost threshold that's based on the fixed limit boosted by the cost advantage we gain due to inlining
        int inlinedCost = computeCost(callCostModel, varc, std::min(int(func->args.size), 8));
        bool compilingNative = nativeModule || (currentFunction && currentFunction->hasNativeAttribute());
        int callCost = compilingNative ? FInt::LuwuCompileInlineNativeCallCost : FInt::LuwuCompileInlineCallCost;
        int baselineCost = computeCost(fi->costModel, nullptr, 0) + callCost;
        int inlineProfit = (inlinedCost == 0) ? thresholdMaxBoost : std::min(thresholdMaxBoost, 100 * baselineCost / inlinedCost);

        int threshold = thresholdBase * inlineProfit / 100;

        // Luwu: fewer call sites raise the threshold of a loop-free function (LuwuCompileInlineFewCallSites). A loop in
        // the body does enough work per call that the call itself costs little next to it, and a call that runs once
        // saves nothing worth a bigger body. The count is of calls in the source, so it only holds where the call is
        // compiled once: a call in a body inlined at two sites makes two copies of the callee.
        const unsigned* callSites = directCallSites.find(func);
        bool fewCallSites = callSites && *callSites > 0 && int(*callSites) < FInt::LuwuCompileInlineFewCallSites;
        if (fewCallSites && !fi->hasLoops && !callRunsOnce() && callCompiledOnce())
            threshold = threshold * FInt::LuwuCompileInlineFewCallSites / int(*callSites);

        // Luwu: a function with one call site inlines whatever it costs (isOnlyCallSite). Upstream inlines past the cost
        // only an immediately called function expression.
        bool onlyCallSite = isOnlyCallSite(func);

        // Luwu: a function marked @[inline] is weighed by its size at all its call sites instead of by the cost model
        bool encouraged = encouragesInline(func);
        unsigned encouragedSites = encouraged ? encouragedCallSites(func) : 0;
        bool overLimit = encouraged ? encouragedInlineSize(fi->instructionCount, encouragedSites) > FInt::LuwuCompileEncouragedInlineLimit
                                    : inlinedCost > threshold;

        bool isIife = unwrapExprOfType<AstExprFunction>(expr->func) != nullptr;

        if (overLimit && !isIife && !onlyCallSite)
        {
            reportInlineTooExpensive(func, inlinedCost, inlineProfit);
            refuseEncouragedInlineTooBig(expr, func, fi->instructionCount, encouragedSites);
            return false;
        }

        const char* inlinedOwner = nullptr;
        char inlinedSeparator = 0;
        const char* inlinedName = describeInlineTarget(func, inlinedOwner, inlinedSeparator);

        // Luwu: the instructions inlining has added to this function so far, counting an inline still being compiled
        uint32_t spent = inlinedInstructions;
        if (!inlineFrames.empty())
            spent += bytecode.getDebugPC() - outermostInlineStartPc;

        if (spent + fi->instructionCount > uint32_t(FInt::LuwuCompileInlineBudget))
        {
            bytecode.addDebugRemark(
                "inlining failed: %s would pass the function's inlining budget (%u of %d instructions spent)",
                inlinedName,
                spent,
                FInt::LuwuCompileInlineBudget.value
            );
            refuseEncouragedInline(expr, func, "it would pass the inlining budget of the function it's called in");
            return false;
        }

        if (onlyCallSite && overLimit)
            bytecode.addDebugRemark("inlining past the cost model: the only call site of a function (cost %d)", inlinedCost);

        // Luwu: a call @[inline] decided says so, and whether the cost model would have inlined it anyway
        if (encouraged && bytecode.needsDebugRemarks())
        {
            std::string written = inlinedOwner ? format("%s%c%s", inlinedOwner, inlinedSeparator, inlinedName) : inlinedName;
            if (inlinedCost <= threshold || onlyCallSite)
                bytecode.addDebugRemark("inlining forced by @inline: %s (it would have inlined without it)", written.c_str());
            else
                bytecode.addDebugRemark(
                    "inlining forced by @inline: %s (without it, cost %d is over the threshold of %d)", written.c_str(), inlinedCost, threshold
                );
        }

        // Luwu Classes: a method call's remark says how its receiver's class was known, `proven` or `trusted` (from an
        // annotation under `--!trust`), since only a trusted one turns a wrong annotation into a runtime error
        if (inlinedOwner && receiverKnownBy)
            bytecode.addDebugRemark(
                "inlining succeeded: %s%c%s (cost %d, profit %.2fx, depth %d, %s)",
                inlinedOwner,
                inlinedSeparator,
                inlinedName,
                inlinedCost,
                double(inlineProfit) / 100,
                int(inlineFrames.size()),
                receiverKnownBy
            );
        else if (inlinedOwner)
            bytecode.addDebugRemark(
                "inlining succeeded: %s%c%s (cost %d, profit %.2fx, depth %d)",
                inlinedOwner,
                inlinedSeparator,
                inlinedName,
                inlinedCost,
                double(inlineProfit) / 100,
                int(inlineFrames.size())
            );
        else
            bytecode.addDebugRemark(
                "inlining succeeded: %s (cost %d, profit %.2fx, depth %d)",
                inlinedName,
                inlinedCost,
                double(inlineProfit) / 100,
                int(inlineFrames.size())
            );

        bool outermost = inlineFrames.empty();
        if (outermost)
            outermostInlineStartPc = bytecode.getDebugPC();

        fi->inlined = true;
        compileInlinedCall(expr, func, target, targetCount, selfExpr, onlyCallSite);

        if (outermost)
            inlinedInstructions += bytecode.getDebugPC() - outermostInlineStartPc;
        return true;
    }

    // Luwu: whether this call is the only time `func`'s body gets compiled into a caller. The function has one direct
    // call in the module, and that call isn't compiled more than once: not in an unrolled loop and not in a body
    // inlined at several call sites. The call must also be the only use of the function: it calls a local that isn't
    // exported and that nothing else reads, so the inlined body replaces the function (stubUncalledFunctions) instead
    // of copying it. A class field's default that calls a function getFunctionExpr finds names a local besides the
    // constructor's parameters. Such a default stays in `__init` instead of every construction site.
    // A `@native` function called from code that isn't is left to the cost model: inlining would run its body
    // interpreted. So is a call in top-level code outside any loop. That call runs once and saves no meaningful call
    // overhead. A loop-free chunk also runs interpreted (LPF_NATIVE_COLD).
    bool isOnlyCallSite(AstExprFunction* func)
    {
        const unsigned* calls = directCallSites.find(func);
        if (!calls || *calls != 1 || !callCompiledOnce())
            return false;

        AstLocal* const* callee = onlyCallSiteCallees.find(func);
        if (!callee || !*callee || (*callee)->isExported)
            return false;

        const unsigned* reads = localReads.find(*callee);
        bool callIsOnlyUse = reads && *reads == 1;
        if (!callIsOnlyUse)
            return false;

        if (callRunsOnce())
            return false;

        bool leavesNativeCode = func->hasNativeAttribute() && currentFunction && !currentFunction->hasNativeAttribute();
        return !leavesNativeCode;
    }

    // Luwu: the call being compiled appears once in the output: it isn't in an unrolled loop or in a body inlined at
    // several call sites
    bool callCompiledOnce() const
    {
        if (repeatedCompileDepth > 0)
            return false;

        for (const InlineFrame& frame : inlineFrames)
        {
            if (!frame.onlyCallSite)
                return false;
        }
        return true;
    }

    // Luwu: the call being compiled is in top-level code outside any loop, so it runs once
    bool callRunsOnce() const
    {
        return currentFunction && currentFunction->functionDepth == 0 && loops.empty();
    }

    // Luwu: counts the direct calls to each function (see isOnlyCallSite), after the passes getFunctionExpr reads
    void countCallSites(AstStatBlock* root)
    {
        moduleIndex.forEachIn<AstExprCall>(
            root,
            [&](AstExprCall* call)
            {
                countCallSite(call);
            }
        );

        moduleIndex.forEachIn<AstExprLocal>(
            root,
            [&](AstExprLocal* node)
            {
                localReads[node->local]++;
            }
        );
    }

    // Luwu: counts a direct call to a function the compiler can identify (see isOnlyCallSite)
    void countCallSite(AstExprCall* node)
    {
        // a method call counts for every method of its name (encouragedCallSites)
        if (AstExprIndexName* method = node->self ? node->func->as<AstExprIndexName>() : nullptr)
            methodCallSites[method->index]++;

        AstExprFunction* func = node->self ? nullptr : getFunctionExpr(node->func);

        // a class's static function, `Cls.f(...)`
        AstExprIndexName* member = node->self ? nullptr : node->func->as<AstExprIndexName>();
        AstStatClass* cls = member && !member->qualifiedTrait && FFlag::LuwuClasses ? classBindingOf(member->expr) : nullptr;
        if (!func && cls)
            func = findStaticFunction(cls, member->index);

        if (!func)
            return;

        directCallSites[func]++;

        // a callee reached any other way (a constant table's field, a cast) may be used elsewhere
        AstExprLocal* callee = node->func->as<AstExprLocal>();
        onlyCallSiteCallees[func] = callee ? callee->local : nullptr;
    }

    // Luwu pretty bytecode dumps: the instructions of an inlined call, its arguments included, sit under the call
    struct InlinedCallDumpScope
    {
        BytecodeBuilder& bytecode;

        InlinedCallDumpScope(BytecodeBuilder& bytecode, AstExprFunction* func)
            : bytecode(bytecode)
        {
            bytecode.pushInlinedDumpScope(func->location.begin.line + 1, func->location.end.line + 1);
        }

        ~InlinedCallDumpScope()
        {
            bytecode.popInlinedDumpScope();
        }
    };

    // Luwu: marks code compiled more than once (an unrolled loop's body) while it's compiled. isOnlyCallSite never
    // takes a call there for its function's only call site.
    struct RepeatedCompile
    {
        Compiler* self;

        explicit RepeatedCompile(Compiler* self)
            : self(self)
        {
            self->repeatedCompileDepth++;
        }

        ~RepeatedCompile()
        {
            self->repeatedCompileDepth--;
        }
    };

    // Whether argument `i` of an inlined call gives every parameter from `i` on a value, like the last `g()` in `f(g())`. The
    // receiver of a method call is argument 0 and always one value, also when it's a call (`Cat():meow()`).
    bool fillsRemainingParameters(
        AstExprCall* call,
        AstExprFunction* func,
        AstExpr* selfExpr,
        size_t i
    )
    {
        size_t selfCount = selfExpr ? 1 : 0;
        size_t providedArgs = call->args.size + selfCount;
        bool isLastArgument = i >= selfCount && i + 1 == providedArgs;

        return isLastArgument && func->args.size > providedArgs && isExprMultRet(call->args.data[i - selfCount]);
    }

    uint64_t costModelInlinedCall(AstExprCall* expr, AstExprFunction* func, AstExpr* selfExpr = nullptr)
    {
        size_t selfCount = selfExpr ? 1 : 0;
        auto argAt = [&](size_t i) -> AstExpr*
        {
            if (selfExpr && i == 0)
                return selfExpr;
            size_t j = i - selfCount;
            return j < expr->args.size ? expr->args.data[j] : nullptr;
        };

        for (size_t i = 0; i < func->args.size; ++i)
        {
            AstLocal* var = func->args.data[i];
            AstExpr* arg = argAt(i);

            // last expression is a multret, there are no constant for it and it will fill all values
            if (fillsRemainingParameters(expr, func, selfExpr, i))
                break;

            // variable gets mutated at some point, so we do not have a constant for it
            if (Variable* vv = variables.find(var); vv && vv->written)
                continue;

            if (arg == nullptr)
                locstants[var] = {Constant::Type_Nil};
            else if (const Constant* cv = constants.find(arg); cv && cv->type != Constant::Type_Unknown)
                locstants[var] = *cv;
        }

        // fold constant values updated above into expressions in the function body, recording changes for undo; an enclosing
        // inlined call or unrolled loop may still be logging into the same logs
        size_t exprChangeSize = exprChanges.size();
        size_t localChangeSize = localChanges.size();

        foldConstants(
            moduleIndex,
            constants,
            variables,
            locstants,
            builtinsFold,
            builtinsFoldLibraryK,
            options.vectorPrecision == 1,
            options.libraryMemberConstantCb,
            func->body,
            names,
            tableConstants,
            classConstants,
            &exprChanges,
            &localChanges
        );

        // model the cost of the function evaluated with current constants
        uint64_t cost = modelCost(moduleIndex, func->body, func->args.data, func->args.size, builtins, constants);

        // clean up constant state for future inlining attempts
        for (size_t i = 0; i < func->args.size; ++i)
        {
            if (Constant* var = locstants.find(func->args.data[i]))
                var->type = Constant::Type_Unknown;
        }

        Compile::undoChanges(constants, exprChanges, exprChangeSize);
        Compile::undoChanges(locstants, localChanges, localChangeSize);

        return cost;
    }

    // Luwu Classes (rfcs/classes): the class of a receiver whose class is *proven*, not inferred. That is
    // one of:
    //  - the enclosing method's own `self`. The method prologue's CHECKSELFCLASS has already checked that it
    //    is an instance of the method's class, and it is const (the parser rejects every write to it).
    //  - an inlined method's `self` that its inline site proved (inlineProvenSelfClass).
    //
    // This deliberately doesn't use resolveReceiverClass, which also believes type annotations, and an
    // annotation can lie (see the inlining tests). GETOBJECTMEMBER and SETOBJECTMEMBER use a constant member
    // offset with no class check of their own. They are sound only because nothing here trusts anything the
    // runtime hasn't checked.
    AstStatClass* provenSelfClass(AstExpr* recv)
    {
        if (!FFlag::LuwuClasses || !currentFunction)
            return nullptr;

        if (AstStatClass* inlined = inlineProvenSelfClass(recv))
            return inlined;

        if (currentFunction->args.size == 0)
            return nullptr;

        AstExprLocal* le = recv->as<AstExprLocal>();

        if (!le || le->local != currentFunction->args.data[0])
            return nullptr;

        // the proof is the prologue's check; a method without one proves nothing
        if (!classMethodSelfChecks.contains(currentFunction))
            return nullptr;

        assertSelfIsConst(le->local);

        AstStatClass** owner = classMethodOwner.find(currentFunction);

        return owner ? *owner : nullptr;
    }

    // Luwu Classes (rfcs/classes): a method's `self` is const, so the parser has rejected every write to it
    // and the proofs about it need no write tracking.
    void assertSelfIsConst(AstLocal* self)
    {
        LUAU_ASSERT(self->isConst);
        LUAU_ASSERT(!variables.contains(self) || !variables[self].written);
    }

    // Luwu Classes (rfcs/classes): the offset of an instance member within a class, which is its
    // index in declaration order. **Must agree with the order compileClassDeclaration emits members
    // in**: the class body's properties first, then a primary constructor's parameters that the body
    // doesn't restate. Returns -1 for anything that isn't an instance field of this class -- a method
    // (those are static members, at offsets past the instance ones), an unknown name, or a `const`
    // member being written, which has to keep going through SETTABLEKS so luaR_checkconstassign can
    // decide whether this closure may write it.
    int classInstanceMemberOffset(AstStatClass* decl, const AstName& name, bool forWrite)
    {
        // Luwu Tags (rfcs/tags.md): a tag holds its field in the TValue, not at an offset
        if (decl->tagKind != AstTagKind::None)
            return -1;

        int offset = 0;

        for (const AstClassMember& member : decl->members)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();

            // Luwu Traits (rfcs/classes/traits.md): a field on the class value has no object slot, and a static one may
            // share its name with an object field
            if (!prop || !isObjectField(*prop))
                continue;

            if (prop->name == name)
                return forWrite && prop->isConst ? -1 : offset;

            offset++;
        }

        if (decl->primaryConstructor)
        {
            const AstClassPrimaryConstructor* ctor = decl->primaryConstructor;
            bool hasQualifiers = ctor->argsQualifiers.size == ctor->args.size;

            for (size_t i = 0; i < ctor->args.size; i++)
            {
                AstLocal* param = ctor->args.data[i];
                bool restated = false;

                for (const AstClassMember& member : decl->members)
                    if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->name == param->name && isObjectField(*prop))
                    {
                        restated = true;
                        break;
                    }

                if (restated)
                    continue;

                if (param->name == name)
                    return forWrite && hasQualifiers && ctor->argsQualifiers.data[i].isConst ? -1 : offset;

                offset++;
            }
        }

        return -1;
    }

    // Luwu Classes (rfcs/classes): whether the instance member `name` of `decl` is private, from the class
    // body or a primary constructor parameter's qualifiers. Only meaningful for a name
    // classInstanceMemberOffset found.
    bool classInstanceMemberIsPrivate(AstStatClass* decl, const AstName& name)
    {
        for (const AstClassMember& member : decl->members)
        {
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->name == name && isObjectField(*prop))
                return prop->visibility == AstClassMemberVisibility::Private;
        }

        if (decl->primaryConstructor && decl->primaryConstructor->argsQualifiers.size == decl->primaryConstructor->args.size)
        {
            for (size_t i = 0; i < decl->primaryConstructor->args.size; i++)
            {
                if (decl->primaryConstructor->args.data[i]->name == name)
                    return decl->primaryConstructor->argsQualifiers.data[i].visibility == AstClassMemberVisibility::Private;
            }
        }

        return false;
    }

    // Luwu Classes (rfcs/classes): is `le` a register of the frame being compiled? An upvalue is a
    // different function's register, and a `class.isinstance` proof is about this frame only. A local of
    // an inlined function's body is bound to a register of this frame like any other.
    bool isFrameLocal(AstExprLocal* le)
    {
        return le && !le->upvalue && getLocalReg(le->local) >= 0;
    }

    // Luwu Classes (rfcs/classes): the class a local is proven to be an exact instance of, because the code
    // being compiled sits in a region guarded by `class.isinstance(local, C)` for a statically known `C`: the
    // then-branch of an `if` (compileStatIf), or the statements after an `assert` (noteAssertProof). Like
    // provenSelfClass this trusts only the runtime check, never an annotation, and the proof is refused when
    // the region can write the local (matchIsinstanceProvenLocal, matchAssertIsinstanceProof).
    AstStatClass* provenIsinstanceClass(AstExpr* recv)
    {
        if (!FFlag::LuwuClasses || !currentFunction)
            return nullptr;

        AstExprLocal* le = recv->as<AstExprLocal>();

        if (!isFrameLocal(le))
            return nullptr;

        AstStatClass** decl = isinstanceProvenLocals.find(le->local);

        return decl ? *decl : nullptr;
    }

    // The constant offset to use for `recv.<name>`, or -1 to compile the access the ordinary way. `recv` must
    // be a proven `self` (a method's own, or an inlined method's; see provenSelfClass), or a local proven by
    // `class.isinstance` in an enclosing `if` or a preceding `assert` (see provenIsinstanceClass).
    //
    // Access by constant offset skips GETTABLEKS's private-access check. So for an isinstance-proven local, a
    // private member only gets an offset when the code being compiled is one of the class's own methods.
    int provenSelfMemberOffset(AstExpr* recv, const AstName& name, bool forWrite)
    {
        if (AstStatClass* decl = provenSelfClass(recv))
            return classInstanceMemberOffset(decl, name, forWrite);

        if (AstStatClass* decl = provenIsinstanceClass(recv))
        {
            int offset = classInstanceMemberOffset(decl, name, forWrite);

            if (offset >= 0 && classInstanceMemberIsPrivate(decl, name))
            {
                AstStatClass** owner = classMethodOwner.find(currentFunction);

                if (!owner || *owner != decl)
                    return -1;
            }

            return offset;
        }

        return -1;
    }

    // Luwu Classes (rfcs/classes): the class of an inlined method's `self`, when the inline site proved it and the
    // body never reassigns it (see compileInlinedCall). Treating it like a method's own `self` is sound for private
    // members too: the only code that can name this local is the method's own body, which is lexically the class's.
    // The proof only holds in the function the method was inlined into. A closure nested in the body runs in a
    // different frame, so it gets nothing here.
    AstStatClass* inlineProvenSelfClass(AstExpr* recv)
    {
        AstExprLocal* le = recv->as<AstExprLocal>();

        if (!le || le->upvalue)
            return nullptr;

        for (auto it = inlineFrames.rbegin(); it != inlineFrames.rend(); ++it)
        {
            if (it->provenSelf != le->local)
                continue;

            if (it->caller != currentFunction)
                return nullptr;

            assertSelfIsConst(le->local);
            return it->provenSelfClass;
        }

        return nullptr;
    }

    // Luwu Tags (rfcs/tags.md): whether `cls` is the `with` body of a tag with a private field or constructor
    static bool readsPrivateTag(const AstStatClass* cls)
    {
        const AstStatClass* tag = cls->tagStatement.bodyOf;
        return tag && (tag->hasPrivateTagField() || tag->hasPrivateTagConstructor());
    }

    // Luwu Classes (rfcs/classes): whether code in `cls` may use something that code outside it can't: a private member, or
    // the private constructor of a class nested in it
    bool grantsPrivateAccess(AstStatClass* cls)
    {
        if (!cls->isTrait)
            return classesWithPrivateMembers.contains(cls);

        if (readsPrivateTag(cls))
            return true;

        for (const AstClassMember& member : cls->members)
        {
            if (member.modifiers().visibility == AstClassMemberVisibility::Private)
                return true;
        }

        for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
        {
            bool isPrivate = nested.visibility == AstClassMemberVisibility::Private;
            if (isPrivate || (nested.classDecl && !nested.classDecl->isTag()))
                return true;
        }

        return false;
    }

    bool isPrivateClassMethod(AstStatClass* cls, AstExprFunction* func)
    {
        // Luwu Traits (rfcs/classes/traits.md): a copy is a member of the trait it was copied from
        AstExprFunction* written = writtenFunction(func);
        AstStatClass* owner = written == func ? cls : lexicalClassOf(written);
        for (const AstClassMember& member : owner->members)
            if (const AstClassMethod* m = member.get_if<AstClassMethod>(); m && m->function == written)
                return m->visibility == AstClassMemberVisibility::Private;

        return false;
    }

    // How to name an inlined function in a debug remark. A class method is named `Class:method`, since
    // its own debug name is just `method` and several classes usually have one of those. Returns the
    // owning class name through `owner`, or leaves it null for a plain function.
    //
    // Cheap enough to call unconditionally: remarks are dropped unless Dump_Remarks is set, but the
    // arguments are still evaluated, so this does lookups rather than building a string.
    // `owner` is the class of a method (written `Class:method`, `separator` ':') or a static function (`Class.f`, '.'),
    // and null for any other function.
    const char* describeInlineTarget(AstExprFunction* func, const char*& owner, char& separator)
    {
        owner = nullptr;
        separator = 0;

        if (FFlag::LuwuClasses)
        {
            if (AstStatClass** cls = classMethodOwner.find(func); cls && *cls)
            {
                owner = (*cls)->name->name.value;
                separator = ':';
            }
            else if (AstStatClass* cls = staticFunctionClass(func))
            {
                owner = cls->name->name.value;
                separator = '.';
            }
        }

        return func->debugname.value ? func->debugname.value : "<anonymous>";
    }

    // Luwu @noinline (rfcs/noinline-attribute.md): the remark for a call that `@noinline` kept from inlining. False
    // when the callee isn't marked.
    bool remarkNoinline(AstExprFunction* func)
    {
        if (!FFlag::LuwuNoinlineAttribute || !func->hasAttribute(AstAttr::Type::Noinline))
            return false;

        const char* owner = nullptr;
        char separator = 0;
        const char* name = describeInlineTarget(func, owner, separator);

        if (owner)
            bytecode.addDebugRemark("inlining failed: %s%c%s is marked @noinline", owner, separator, name);
        else
            bytecode.addDebugRemark("inlining failed: %s is marked @noinline", name);
        return true;
    }

    // May this compilation act on a type annotation nothing verified? Only when the file says so with
    // `--!trust` and the embedder allows that directive (DebugLuwuCompilerTrustsTypeAnnotations).
    //
    // The per-file half is a member rather than a CompileOptions field, because that struct is memcpy'd
    // from its C counterpart and the two are asserted to be the same size (lcode.cpp). That placement also
    // fits the feature: `--!trust` is a promise about the annotations in one file, so the file is what
    // makes the promise.
    bool trustTypeAnnotations = false;

    bool trustsTypeAnnotations() const
    {
        return FFlag::DebugLuwuCompilerTrustsTypeAnnotations && trustTypeAnnotations;
    }

    AstStatClass* lexicalClassOf(AstExprFunction* func)
    {
        AstStatClass** owner = func ? classLexicalOwner.find(func) : nullptr;
        return owner ? *owner : nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): the function in the source that `func` is or is a copy of
    AstExprFunction* writtenFunction(AstExprFunction* func)
    {
        AstExprFunction** original = copiedFunctionOriginal.find(func);
        return original ? *original : func;
    }

    // Luwu Traits (rfcs/classes/traits.md): the trait whose code `func` is, or null. A class's copy of a trait's function is
    // the trait's code, and so are the functions nested in it. The VM keeps the same trait in Proto::trait.
    AstStatClass* traitWrittenIn(AstExprFunction* func)
    {
        if (!func)
            return nullptr;

        AstStatClass* owner = lexicalClassOf(writtenFunction(func));
        return owner && owner->isTrait ? owner : nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): might a call of `callee` construct a class whose constructor is private? A trait's
    // code may do that for the classes implementing the trait. Those can come from another module, and any value the compiler
    // can't identify might be one.
    bool mayCallPrivateConstructor(AstExpr* callee)
    {
        callee = unwrapGroup(callee);

        if (AstStatClass* constructed = classBindingOf(callee))
            return classConstructorIsPrivate(constructed);

        if (getFunctionExpr(callee))
            return false;

        // a global the module never writes is the environment's, and so are the functions in it (`math.max`)
        while (AstExprIndexName* idx = callee->as<AstExprIndexName>())
            callee = unwrapGroup(idx->expr);

        AstExprGlobal* global = callee->as<AstExprGlobal>();
        bool isEnvironment = global && getGlobalState(globals, global->name) == Global::Default && !bindings.topLevel.contains(global->name);
        return !isEnvironment;
    }

    // Luwu Traits (rfcs/classes/traits.md): the class or trait member `func` is when it's a class method, a function whose
    // first parameter is `Self`. A class's copy of a trait's function is the trait's member.
    const AstClassMethod* classMethodOf(AstExprFunction* func)
    {
        if (!FFlag::LuwuTraits || func->args.size == 0 || func->args.data[0]->name != "Self")
            return nullptr;

        AstExprFunction* declared = writtenFunction(func);
        AstStatClass* owner = lexicalClassOf(declared);
        if (!owner)
            return nullptr;

        for (const AstClassMember& member : owner->members)
        {
            if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && method->function == declared)
                return method;
        }

        return nullptr;
    }


    // Luwu Nested Declarations (rfcs/nested-declarations.md): whether `name` is a private nested class that `cls`'s code can
    // use: one declared in its body, or in the body of a class or trait around it
    bool isPrivateNestedClassName(const AstStatClass* cls, AstName name)
    {
        for (const AstStatClass* outer = cls; outer; outer = outer->outerClass)
        {
            const std::vector<AstName>* privateNames = privateNestedClassNames.find(outer->name);
            if (privateNames && std::find(privateNames->begin(), privateNames->end(), name) != privateNames->end())
                return true;
        }
        return false;
    }

    // Luwu Classes (rfcs/classes): whether the member `name` of `cls` is private: a field (in the class body, or
    // declared by a primary constructor parameter), a method or static, or `__init`, the constructor.
    // Luwu Traits (rfcs/classes/traits.md): a static member and an object field may share a name, and then the name is
    // private when either member is.
    bool classMemberIsPrivate(AstStatClass* cls, AstName name)
    {
        if (isPrivateNestedClassName(cls, name))
            return true;

        bool declared = false;
        bool isPrivate = false;

        for (const AstClassMember& member : cls->members)
        {
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->name == name)
            {
                declared = true;
                isPrivate |= prop->visibility == AstClassMemberVisibility::Private;
            }

            if (const AstClassMethod* m = member.get_if<AstClassMethod>(); m && m->functionName == name && !m->qualifiedTrait)
            {
                declared = true;
                isPrivate |= m->visibility == AstClassMemberVisibility::Private;
            }
        }

        if (declared)
            return isPrivate;

        if (AstClassPrimaryConstructor* ctor = cls->primaryConstructor)
        {
            if (name == "__init")
                return ctor->visibility == AstClassMemberVisibility::Private;

            if (ctor->argsQualifiers.size == ctor->args.size)
            {
                for (size_t i = 0; i < ctor->args.size; i++)
                    if (ctor->args.data[i]->name == name)
                        return ctor->argsQualifiers.data[i].visibility == AstClassMemberVisibility::Private;
            }
        }

        // Luwu Traits (rfcs/classes/traits.md): any other name may be a private member the class gets from a trait. Only the
        // runtime knows the members of a trait from another module. Traits never provide `__init`.
        if (cls->implements.size == 0 || name == "__init")
            return false;

        const ClassTraits* known = traitsOf(cls);
        if (!known->complete)
            return true;

        return std::any_of(
            known->traits.begin(),
            known->traits.end(),
            [&](AstStatClass* trait)
            {
                return classMemberIsPrivate(trait, name);
            }
        );
    }

    // Luwu Classes (rfcs/classes): whether the instance field `name` of `cls` is `const`, from the class body or a
    // primary constructor parameter's qualifiers.
    bool classMemberIsConst(AstStatClass* cls, AstName name)
    {
        if (const AstClassProperty* prop = findClassProperty(cls, name))
            return prop->isConst;

        if (AstClassPrimaryConstructor* ctor = cls->primaryConstructor; ctor && ctor->argsQualifiers.size == ctor->args.size)
        {
            for (size_t i = 0; i < ctor->args.size; i++)
                if (ctor->args.data[i]->name == name)
                    return ctor->argsQualifiers.data[i].isConst;
        }

        return false;
    }

    // Luwu Classes (rfcs/classes): the class `func` is the `__init` of (explicit or synthesized from a primary
    // constructor), or null.
    AstStatClass* classOfInit(AstExprFunction* func)
    {
        AstStatClass* cls = lexicalClassOf(func);

        if (!cls)
            return nullptr;

        if (const AstClassMethod* init = findClassInit(cls); init && init->function == writtenFunction(func))
            return cls;

        AstExprFunction* const* primaryInit = classPrimaryInitFn.find(cls);
        return primaryInit && *primaryInit == func ? cls : nullptr;
    }

    // Luwu Classes (rfcs/classes): might `func`'s body write a `const` field of `cls`? A write with a runtime key
    // might.
    bool bodyMayWriteConstMember(AstExprFunction* func, AstStatClass* cls)
    {
        // Every target is looked at even after a match: getConstantStringKey adds the key to the name table
        bool found = false;
        for (AstExpr* target : memberWrites.writesIn(moduleIndex, func))
        {
            AstName key;

            if (AstExprIndexName* idx = target->as<AstExprIndexName>())
                found |= classMemberIsConst(cls, idx->index);
            else if (AstExprIndexExpr* idx = target->as<AstExprIndexExpr>())
                found |= !getConstantStringKey(idx->index, key) || classMemberIsConst(cls, key);
        }

        return found;
    }

    bool classConstructorIsPrivate(AstStatClass* cls)
    {
        return classMemberIsPrivate(cls, names.getOrAdd("__init"));
    }

    // The member name an index key names when it is a string known at compile time.
    bool getConstantStringKey(AstExpr* index, AstName& name)
    {
        if (AstExprConstantString* key = index->as<AstExprConstantString>())
        {
            name = names.getOrAdd(key->value.data, key->value.size);
            return true;
        }

        if (const Constant* key = constants.find(index); key && key->type == Constant::Type_String)
        {
            name = names.getOrAdd(key->valueString, key->stringLength);
            return true;
        }

        return false;
    }

    // Luwu Classes (rfcs/classes): a POD class's constructor reads the fields of an object argument by name,
    // using the private access of the nearest Lua frame.
    //
    // Some code is compiled into a different frame than the one it was written in: an inlined method body, or a
    // primary constructor's initializers compiled at the construction site. That code gets the new frame's
    // private access instead. So it must not pass anything that might be an object to anything that might be a
    // POD construction. That means a POD class called directly, a POD class used as a value (`pcall(Pod, obj)`,
    // an alias), or a callee the compiler can't identify. The check sets `mayConstructPod` when it finds one.
    //
    // Subclasses add what they know: which `x:name()` calls certainly reach a method, and which values a
    // declaration says are not objects. They go through the code's nodes in walk order with
    // NodeIndex::forEachNodeIn and hand calls and names to `checkCall` and `checkClassName`.
    struct PodConstructionCheck
    {
        Compiler* self;
        bool mayConstructPod = false;
        DenseHashSet<AstExpr*> podCallees{nullptr};

        explicit PodConstructionCheck(Compiler* self)
            : self(self)
        {
        }

        virtual ~PodConstructionCheck() = default;

        virtual bool callsKnownMethod(AstExprCall* call)
        {
            return false;
        }

        virtual bool isDeclaredNonObject(AstExpr* expr)
        {
            return false;
        }

        bool isKnownNonObject(AstExpr* expr, int depth = 0)
        {
            for (;;)
            {
                if (AstExprGroup* g = expr->as<AstExprGroup>())
                    expr = g->expr;
                else if (AstExprTypeAssertion* t = expr->as<AstExprTypeAssertion>())
                {
                    if (isDeclaredNonObject(t))
                        return true;

                    expr = t->expr;
                }
                else
                    break;
            }

            if (expr->is<AstExprTable>() || expr->is<AstExprConstantString>() || expr->is<AstExprConstantNumber>())
                return true;

            // a folded constant, an interpolated string, and a comparison or `not`, which always yield a boolean
            if (self->isConstant(expr) || expr->is<AstExprInterpString>())
                return true;

            if (AstExprUnary* unary = expr->as<AstExprUnary>(); unary && unary->op == AstExprUnary::Op::Not)
                return true;

            if (AstExprBinary* binary = expr->as<AstExprBinary>(); binary && isComparison(binary->op))
                return true;

            if (expr->is<AstExprCompareChain>())
                return true;

            if (isDeclaredNonObject(expr))
                return true;

            if (AstExprLocal* le = expr->as<AstExprLocal>())
            {
                AstExpr* init = getKnownInit(self->variables, le);
                bool followsInit = depth < 4 && init && init != expr;

                if (followsInit)
                    return isKnownNonObject(init, depth + 1);
            }

            return false;
        }

        bool isPodClass(AstStatClass* decl)
        {
            return !decl->primaryConstructor && !self->findClassInit(decl);
        }

        // Is `call` certainly not a POD construction, reached directly or through a C function such as `pcall`?
        // A builtin, a Lua function the compiler can see, a known method, and a class with its own `__init` all run
        // something other than a POD constructor on the arguments.
        bool callsKnownNonPodTarget(AstExprCall* call)
        {
            if (call->self)
                return callsKnownMethod(call);

            if (const int* bfid = self->builtins.find(call); bfid && *bfid != LBF_NONE)
                return true;

            if (AstStatClass* constructed = self->classBindingOf(call->func))
                return !isPodClass(constructed);

            return self->getFunctionExpr(call->func) != nullptr;
        }

        // Runs before the call's callee is checked, so a class named as the callee isn't also counted as a value
        void checkCall(AstExprCall* node)
        {
            // a class named directly as the callee is covered here, by the call's arguments
            if (!node->self && self->classBindingOf(node->func))
                podCallees.insert(node->func);

            if (callsKnownNonPodTarget(node))
                return;

            if (node->self)
            {
                if (AstExprIndexName* idx = node->func->as<AstExprIndexName>(); idx && !isKnownNonObject(idx->expr))
                    mayConstructPod = true;
            }

            for (AstExpr* arg : node->args)
                if (!isKnownNonObject(arg))
                    mayConstructPod = true;
        }

        // a POD class used as a value can be constructed from anywhere, e.g. `pcall(Pod, obj)`
        void checkClassName(AstExpr* node)
        {
            AstStatClass* decl = self->classBindingOf(node);
            bool podAsValue = decl && isPodClass(decl) && !podCallees.contains(node);

            if (podAsValue)
                mayConstructPod = true;
        }
    };

    // Luwu Classes (rfcs/classes): finds code that may list a class's private members. Such code can't be inlined outside
    // its class. `class.fields`, `class.members`, and `class.children` raise when a function outside the class passes
    // `true` as their second argument, even for a class with no private members. `class.member` raises when a function outside
    // the class names a private member. Visit a call before its callee.
    struct PrivateListingCheck
    {
        Compiler* self;
        // callees of calls that only say what to list
        DenseHashSet<AstExpr*> publicCallees{nullptr};

        static bool isListingName(AstName name)
        {
            return name == "fields" || name == "members" || name == "children" || name == "member";
        }

        // Whether `expr` is `class`, in parentheses or a cast included
        bool isClassLibrary(AstExpr* expr)
        {
            for (;;)
            {
                if (AstExprGroup* group = expr->as<AstExprGroup>())
                    expr = group->expr;
                else if (AstExprTypeAssertion* cast = expr->as<AstExprTypeAssertion>())
                    expr = cast->expr;
                else
                    return getBuiltin(expr, self->globals, self->variables).isGlobal("class");
            }
        }

        bool isListing(AstExpr* expr)
        {
            // `class[key]` can be any of these functions
            if (AstExprIndexExpr* index = expr->as<AstExprIndexExpr>())
                return isClassLibrary(index->expr);
            if (AstExprIndexName* index = expr->as<AstExprIndexName>(); index && isListingName(index->index) && isClassLibrary(index->expr))
                return true;

            Builtin builtin = getBuiltin(expr, self->globals, self->variables);
            return builtin.object == "class" && isListingName(builtin.method);
        }

        // `lib.fields(x, true)` where `lib` may hold the class library
        bool callsListingName(AstExprCall* call)
        {
            AstExprIndexName* index = call->func->as<AstExprIndexName>();
            return !call->self && index && isListingName(index->index);
        }

        bool mayListPrivate(AstNode* node)
        {
            if (AstExprCall* call = node->as<AstExprCall>())
            {
                bool oneArgument = !call->self && call->args.size == 1;

                // `...` or a call may expand to the second argument too
                if (oneArgument && !call->args.data[0]->is<AstExprCall>() && !call->args.data[0]->is<AstExprVarargs>())
                    publicCallees.insert(call->func);

                return callsListingName(call) && !publicCallees.contains(call->func);
            }

            // any other use, like `pcall(class.fields, x, true)`, may pass true
            AstExpr* expr = node->asExpr();
            return expr && !publicCallees.contains(expr) && isListing(expr);
        }
    };

    bool classBodyMayListPrivate(AstExprFunction* method)
    {
        PrivateListingCheck listing{this};
        bool lists = false;
        auto check = [&](AstNode* node, bool isWriteTarget)
        {
            lists = lists || listing.mayListPrivate(node);
            return true;
        };

        moduleIndex.forEachNodeIn(method->body, check);

        for (AstExpr* argDefault : method->argsDefaults)
            if (argDefault)
                moduleIndex.forEachNodeIn(argDefault, check);

        return lists;
    }

    // Luwu Classes (rfcs/classes): if `method` of `cls` is inlined into code outside `cls`, does it still
    // behave exactly as the call would, as far as `accessClass`'s private members go?
    //
    // Private access is authorized at runtime against the *running* closure. For inlined code, that is the
    // caller's closure, not the method's. This goes wrong in two ways:
    //  - With `accessClass` = cls: a runtime-checked access in the body that could reach one of cls's private
    //    members would raise, where the call would have succeeded.
    //  - With `accessClass` = the caller's class: a runtime-checked access that could reach one of the caller's
    //    private members would succeed, where the call would have raised.
    //
    // The body may touch private members only through its own proven `self`. Those accesses compile to a
    // constant offset with no runtime check (see inlineProvenSelfClass). The visitor refuses:
    //  - a name private to accessClass, unless it is a read or a non-`const` write of an instance field of the
    //    proven `self`. So private methods and statics are refused even on `self`, and so is a write to a
    //    private `const` field, which stays runtime-checked.
    //  - constructing accessClass through a private constructor, because NEWOBJECT's check would see the caller.
    //  - a possible POD construction of a possible object (PodConstructionCheck).
    //  - indexing with a runtime key (`x[k]`), unless `x` is known not to be an object, because `k` could name a
    //    private member. When checking `accessClass` = cls, "known" trusts declared table types
    //    (`inner: { T }`). A declaration that lies can then make the inlined body raise where the call wouldn't.
    //    It can never make the body succeed where the call would raise. That is why declarations are not trusted
    //    when checking the caller's class.
    //  - nested functions. tryCompileInlinedCall already refuses those across classes.
    //
    // Luwu Traits (rfcs/classes/traits.md): `accessClass` may also be a trait. Then either the method or the caller is that
    // trait's code, but not both. A trait's code may use the trait's private members on any value implementing it, and call the private
    // constructors of the classes implementing it. If both functions run as `cls`, it may use every member of `self` either way.
    struct InlinedPrivateAccessCheck : PodConstructionCheck
    {
        AstStatClass* cls;
        AstStatClass* accessClass;
        AstLocal* selfLocal;
        bool sameClass;
        bool keeps = true;

        InlinedPrivateAccessCheck(Compiler* self, AstStatClass* cls, AstStatClass* accessClass, AstExprFunction* method, bool sameClass)
            : PodConstructionCheck(self)
            , cls(cls)
            , accessClass(accessClass)
            , selfLocal(method->args.size > 0 && self->classMethodSelfChecks.contains(method) ? method->args.data[0] : nullptr)
            , sameClass(sameClass)
        {
        }

        bool isProvenSelf(AstExpr* expr)
        {
            expr = unwrapGroup(expr);

            AstExprLocal* le = expr->as<AstExprLocal>();
            return selfLocal && le && !le->upvalue && le->local == selfLocal;
        }

        void checkNamedAccess(AstExpr* object, AstName name, bool isWrite)
        {
            // Luwu Tags (rfcs/tags.md): reading a tag's private field always checks the running function
            const AstStatClass* bodyOf = accessClass->tagStatement.bodyOf;
            if (bodyOf && bodyOf->hasPrivateTagField() && bodyOf->primaryConstructor->args.data[0]->name == name)
                keeps = false;

            if (!self->classMemberIsPrivate(accessClass, name))
                return;

            // a trait's function is only inlined for a tag, and a tag has no fields at offsets
            if (isProvenSelf(object) && !cls->isTrait && (sameClass || self->classInstanceMemberOffset(cls, name, isWrite) >= 0))
                return;

            keeps = false;
        }

        // A declared table type rules out an object, so a body that indexes it with a runtime key, or hands it to a
        // call, still inlines. Nothing verifies that declaration, so this is annotation trust like any other: off with
        // trust off, and never used when checking the caller's class, where a lie would gain access.
        bool isTableTyped(AstType* ty)
        {
            bool mayTrust = self->trustsTypeAnnotations() && accessClass == cls;
            return mayTrust && ty && ty->is<AstTypeTable>();
        }

        bool isDeclaredNonObject(AstExpr* expr) override
        {
            if (AstExprTypeAssertion* t = expr->as<AstExprTypeAssertion>())
                return isTableTyped(t->annotation);

            if (AstExprIndexName* idx = expr->as<AstExprIndexName>(); idx && !idx->qualifiedTrait)
                return isProvenSelf(idx->expr) && isTableTyped(self->findClassFieldType(cls, idx->index));

            if (AstExprLocal* le = expr->as<AstExprLocal>())
                return isTableTyped(le->local->annotation);

            return false;
        }

        // `self:name()` on the proven `self` reaches the method `name`, if the class has one
        bool callsKnownMethod(AstExprCall* call) override
        {
            AstExprIndexName* idx = call->func->as<AstExprIndexName>();
            return idx && !idx->qualifiedTrait && isProvenSelf(idx->expr) && self->findInstanceMethod(cls, idx->index);
        }

        // Whether converting `expr` to text may read the private `__tostring` of accessClass. Other code gets the default text
        // (luaR_hidesprivatetostring).
        bool mayReadPrivateText(AstExpr* expr)
        {
            return self->classMemberIsPrivate(accessClass, self->names.getOrAdd("__tostring")) && !isKnownNonObject(expr);
        }

        // When a function calls `tostring` or `print`, its access decides which text an argument gives. A callee the
        // compiler can't identify may be a C function that does the same.
        bool callMayReadPrivateText(AstExprCall* call)
        {
            const int* bfid = self->builtins.find(call);
            bool callsBuiltin = bfid && *bfid != LBF_NONE;

            bool runsLuaCode = call->self ? callsKnownMethod(call) : self->classBindingOf(call->func) || self->getFunctionExpr(call->func);
            if (callsBuiltin ? *bfid != LBF_TOSTRING : runsLuaCode)
                return false;

            AstExprIndexName* method = call->self ? call->func->as<AstExprIndexName>() : nullptr;
            if (method && mayReadPrivateText(method->expr))
                return true;

            return std::any_of(
                call->args.begin(),
                call->args.end(),
                [&](AstExpr* arg)
                {
                    return mayReadPrivateText(arg);
                }
            );
        }

        // May `call` construct accessClass through its private constructor? A callee the compiler can't identify may be the class
        bool isPrivatelyConstructed(AstExprCall* call)
        {
            if (!self->classConstructorIsPrivate(accessClass))
                return false;

            AstExpr* callee = unwrapGroup(call->func);

            AstName name;

            if (AstExprGlobal* global = callee->as<AstExprGlobal>())
                name = global->name;
            else if (AstExprLocal* local = callee->as<AstExprLocal>())
                name = local->local->name;

            if (name == accessClass->name->name || self->classBindingOf(callee) == accessClass)
                return true;

            const int* bfid = self->builtins.find(call);
            bool callsBuiltin = bfid && *bfid != LBF_NONE;
            return !callsBuiltin && !self->classBindingOf(callee) && !self->getFunctionExpr(callee);
        }

        // Returns whether to look at the node's children
        bool check(AstNode* node, bool isWriteTarget)
        {
            if (AstExprIndexName* idx = node->as<AstExprIndexName>())
            {
                // Luwu Traits (rfcs/classes/traits.md): a qualified read (`obj:Trait.name`) can reach a trait's private member,
                // which a class member of the same name doesn't tell apart
                if (idx->qualifiedTrait)
                    keeps = false;
                // Luwu Nested Declarations (rfcs/nested-declarations.md): compiled to a read of the class's variable
                else if (self->privateNestedReads.contains(idx))
                    return false;
                else
                    checkNamedAccess(idx->expr, idx->index, isWriteTarget);
            }
            else if (AstExprIndexExpr* idx = node->as<AstExprIndexExpr>())
            {
                AstName key;
                bool constantKey = self->getConstantStringKey(idx->index, key);

                if (constantKey)
                    checkNamedAccess(idx->expr, key, isWriteTarget);
                else if (!isKnownNonObject(idx->expr))
                    keeps = false;
            }
            else if (AstExprCall* call = node->as<AstExprCall>())
            {
                if (!call->self && isPrivatelyConstructed(call))
                    keeps = false;

                if (!call->self && accessClass->isTrait && self->mayCallPrivateConstructor(call->func))
                    keeps = false;

                if (callMayReadPrivateText(call))
                    keeps = false;

                checkCall(call);
            }
            else if (node->is<AstExprGlobal>() || node->is<AstExprLocal>())
            {
                // a class used as a value can be constructed too (`pcall(Vault, 1)`)
                AstStatClass* named = accessClass->isTrait ? self->classBindingOf(node->asExpr()) : nullptr;
                if (named && self->classConstructorIsPrivate(named))
                    keeps = false;

                checkClassName(node->asExpr());
            }
            else if (AstExprInterpString* text = node->as<AstExprInterpString>())
            {
                for (AstExpr* part : text->expressions)
                    if (mayReadPrivateText(part))
                        keeps = false;
            }
            else if (node->is<AstExprFunction>())
            {
                keeps = false;
                return false;
            }

            return true;
        }
    };

    // `sameClass` is whether the caller runs as `cls` too
    bool classInlinedBodyKeepsPrivateAccess(AstStatClass* cls, AstStatClass* accessClass, AstExprFunction* method, bool sameClass)
    {
        // Luwu Tags (rfcs/tags.md): any variable holding the tag can call its private constructor
        const AstStatClass* bodyOf = accessClass->tagStatement.bodyOf;
        if (bodyOf && bodyOf->hasPrivateTagConstructor())
            return false;

        InlineAccessKey key{method, accessClass, sameClass};

        if (bool* cached = classInlineKeepsPrivateAccess.find(key))
            return *cached;

        InlinedPrivateAccessCheck access(this, cls, accessClass, method, sameClass);
        auto check = [&](AstNode* node, bool isWriteTarget)
        {
            return access.check(node, isWriteTarget);
        };

        moduleIndex.forEachNodeIn(method->body, check);

        for (AstExpr* argDefault : method->argsDefaults)
            if (argDefault)
                moduleIndex.forEachNodeIn(argDefault, check);

        // a POD constructor reads fields. A trait's access only matters there when the trait has private members.
        bool podReadChangesAccess = access.mayConstructPod && (!accessClass->isTrait || classesWithPrivateMembers.contains(accessClass));
        bool keeps = access.keeps && !podReadChangesAccess;
        classInlineKeepsPrivateAccess[key] = keeps;
        return keeps;
    }

    // Runtime checking of `self` for methods (see rfcs/classes): the inline site's CHECKSELFCLASS is
    // redundant exactly when the receiver's class is *proven* on this path and it is the callee's class.
    // A receiver the compiler only trusts an annotation for keeps its check: that check is what turns a
    // wrong annotation into an error instead of running one class's body against another class's object.
    // See ReceiverClass for which is which -- this must never re-derive the answer itself, or a new
    // resolution path can acquire elision by accident.
    bool selfIsAlreadyChecked(AstExprFunction* func, AstExpr* selfExpr)
    {
        if (!selfExpr || !currentFunction)
            return false;

        ReceiverClass recv = resolveReceiverClass(selfExpr);

        if (!recv.proven)
            return false;

        // Luwu Tags (rfcs/tags.md): the function was found through the tag's declaration (tryResolveTagCall)
        if (recv.cls->isTag())
            return true;

        AstStatClass** calleeOwner = classMethodOwner.find(func);

        return calleeOwner && *calleeOwner == recv.cls;
    }

    // CHECKSELFCLASS falls through when `self` is an instance of the class in `classReg`, and raises
    // otherwise.
    //
    // `selfCall`: the check is emitted at an inline site for a `:` call. Only affects the error message.
    // Luwu Traits (rfcs/classes/traits.md): `classMethod`: the check is a class method's, whose `Self` is the class itself.
    // Luwu Classes (rfcs/classes): the class operand of the check that starts `func`, a method. Every run of a class
    // statement in a function creates a class whose methods have the same protos, so those read the class from its local.
    uint8_t selfClassOperand(AstExprFunction* func)
    {
        AstStatClass* cls = lexicalClassOf(func);
        // each class that implements a trait has copies of its functions with protos of their own
        if (!cls || !cls->isNewEachRun() || cls->isTrait)
            return LBC_SELFCLASS_OWNER;

        uint8_t reg = allocReg(func, 1u);
        compileClassLocal(cls->name, reg);
        return reg;
    }

    void emitSelfClassCheck(
        AstName methodName,
        uint8_t selfReg,
        uint8_t classReg,
        bool selfCall,
        const Location& location,
        bool classMethod = false
    )
    {
        int32_t methodNameCid = bytecode.addConstantString(sref(methodName));

        if (methodNameCid < 0)
            CompileError::raise(location, "Exceeded constant limit; simplify the code to compile");

        uint8_t form = classMethod ? LBC_SELFCLASS_CLASSMETHOD : selfCall ? 1 : 0;
        bytecode.emitABC(LOP_CHECKSELFCLASS, selfReg, classReg, form);
        bytecode.emitAux(methodNameCid);
    }

    // Whether code in `expr` reads the local held in `reg`
    bool readsRegister(AstExpr* expr, uint8_t reg)
    {
        bool used = false;
        moduleIndex.forEachIn<AstExprLocal>(
            expr,
            [&](AstExprLocal* node)
            {
                used |= getLocalReg(node->local) == reg;
            }
        );
        return used;
    }

    // Luwu: ported from upstream 0.736's LuauCompileMoveElision with 0.742's LuauCompileMoveElisionFix. Whether a local
    // in `reg` is read by argument `startArg` (unless that argument is the local itself) or by any argument after it.
    // Luwu numbers the arguments as compileInlinedCall's argAt does, so an inlined method's receiver is argument 0.
    bool isRegisterUsedInCallArguments(AstExprCall* expr, AstExpr* selfExpr, AstExpr* arg, size_t startArg, uint8_t reg)
    {
        size_t selfCount = selfExpr ? 1 : 0;
        size_t providedArgs = expr->args.size + selfCount;

        auto argAt = [&](size_t i) -> AstExpr*
        {
            if (selfExpr && i == 0)
                return selfExpr;
            return expr->args.data[i - selfCount];
        };

        // Allow direct use of the target register in the current argument
        if (arg && getExprLocalReg(arg) != reg && readsRegister(argAt(startArg), reg))
            return true;

        for (size_t i = startArg + 1; i < providedArgs; ++i)
        {
            if (readsRegister(argAt(i), reg))
                return true;
        }

        return false;
    }

    void compileInlinedCall(
        AstExprCall* expr,
        AstExprFunction* func,
        uint8_t target,
        uint8_t targetCount,
        AstExpr* selfExpr = nullptr,
        bool onlyCallSite = false
    )
    {
        Function* fi = functions.find(func);

        RegScope rs(this);
        InlinedCallDumpScope dumpScope(bytecode, func);

        // Luwu: from upstream's LuauCompileCapturedCallTarget (0.748). Inlined code might write a captured target register
        // before the closure that captured it reads it. The result then goes to fresh registers and is moved to the target afterwards.
        uint8_t originalTarget = target;
        for (size_t i = 0; i < targetCount; i++)
        {
            if (regCaptured[target + i])
            {
                target = allocReg(expr, unsigned(targetCount));
                break;
            }
        }

        // We try to write result directly to the target register when possible, but there are a few blockers
        // - function captures a reference to the local that is being returned and might close it
        // - there might not be a target register (return value is unused)
        // - target register is captured and might be read before inlined function completes
        // Luwu: also when the callee has no function info
        bool noTargetMoveElision = !fi || fi->returnLocalCaptured || targetCount == 0 || regCaptured[target];

        size_t oldLocals = localStack.size();

        // For a `self:method()` inline, the receiver is bound to the method's first parameter (`self`)
        // ahead of the explicit arguments (see tryCompileInlinedCall).
        size_t selfCount = selfExpr ? 1 : 0;
        size_t providedArgs = expr->args.size + selfCount;
        auto argAt = [&](size_t i) -> AstExpr*
        {
            if (selfExpr && i == 0)
                return selfExpr;
            size_t j = i - selfCount;
            return j < expr->args.size ? expr->args.data[j] : nullptr;
        };

        std::vector<InlineArg> args;
        args.reserve(func->args.size);

        bool hasArgDefaults = false;
        if (FFlag::LuwuDefaultArguments)
        {
            for (AstExpr* defaultValue : func->argsDefaults)
            {
                if (defaultValue)
                {
                    hasArgDefaults = true;
                    break;
                }
            }
        }

        // evaluate all arguments; note that we don't emit code for constant arguments (relying on constant folding)
        // note that compiler state (variable registers/values) does not change here - we defer that to a separate loop below to handle nested calls
        for (size_t i = 0; i < func->args.size; ++i)
        {
            AstLocal* var = func->args.data[i];
            AstExpr* arg = argAt(i);

            // Luwu: not with parameter defaults, which assign into the parameter registers
            bool canUseParameterTarget =
                !hasArgDefaults && !noTargetMoveElision && fi->returnKind == ReturnKind::Parameter && fi->returnLocal == var;

            if (fillsRemainingParameters(expr, func, selfExpr, i))
            {
                // if the last argument can return multiple values, we need to compute all of them into the remaining arguments
                unsigned int tail = unsigned(func->args.size - providedArgs) + 1;
                uint8_t reg = allocReg(arg, tail);
                uint32_t allocpc = bytecode.getDebugPC();

                if (AstExprCall* expr = arg->as<AstExprCall>())
                    compileExprCall(expr, reg, tail, /* targetTop= */ true);
                else if (AstExprVarargs* expr = arg->as<AstExprVarargs>())
                    compileExprVarargs(expr, reg, tail);
                else
                    LUAU_ASSERT(!"Unexpected expression type");

                for (size_t j = i; j < func->args.size; ++j)
                    args.push_back({func->args.data[j], uint8_t(reg + (j - i)), {Constant::Type_Unknown}, allocpc});

                // all remaining function arguments have been allocated and assigned to
                break;
            }
            else
            {
                Variable* vv = variables.find(var);

                if (vv && vv->written && canUseParameterTarget && !isRegisterUsedInCallArguments(expr, selfExpr, arg, i, target))
                {
                    if (arg)
                        compileExprTemp(arg, target);
                    else
                        bytecode.emitABC(LOP_LOADNIL, target, 0, 0);

                    args.push_back({var, target, {Constant::Type_Unknown}, kDefaultAllocPc});
                }
                else if (hasArgDefaults || (vv && vv->written))
                {
                    // If the argument is mutated or this function has default values, we need to allocate a fresh register even if it's a constant.
                    // Default values assign into parameter registers, so reusing a caller local's register would let a default overwrite it, and a
                    // parameter folded into locstants would have no register for its default to be assigned to.
                    uint8_t reg = allocReg(arg, 1u);
                    uint32_t allocpc = bytecode.getDebugPC();

                    if (arg)
                        compileExprTemp(arg, reg);
                    else
                        bytecode.emitABC(LOP_LOADNIL, reg, 0, 0);

                    args.push_back({var, reg, {Constant::Type_Unknown}, allocpc});
                }
                else if (arg == nullptr)
                {
                    // since the argument is not mutated, we can simply fold the value into the expressions that need it
                    args.push_back({var, kInvalidReg, {Constant::Type_Nil}});
                }
                else if (const Constant* cv = constants.find(arg); cv && cv->type != Constant::Type_Unknown)
                {
                    // since the argument is not mutated, we can simply fold the value into the expressions that need it
                    args.push_back({var, kInvalidReg, *cv});
                }
                else
                {
                    AstExprLocal* le = getExprLocal(arg);
                    Variable* lv = le ? variables.find(le->local) : nullptr;

                    // if the argument is a local that isn't mutated, we will simply reuse the existing register
                    if (int reg = le ? getExprLocalReg(le) : -1; reg >= 0 && (!lv || !lv->written))
                    {
                        args.push_back({var, uint8_t(reg), {Constant::Type_Unknown}, kDefaultAllocPc, getKnownInit(variables, le)});
                    }
                    else if (canUseParameterTarget && !isRegisterUsedInCallArguments(expr, selfExpr, arg, i, target))
                    {
                        compileExprTemp(arg, target);

                        args.push_back({var, target, {Constant::Type_Unknown}, kDefaultAllocPc});
                    }
                    else
                    {
                        uint8_t temp = allocReg(arg, 1u);
                        uint32_t allocpc = bytecode.getDebugPC();

                        temp = compileExprAutoTemp(arg, temp, target);

                        args.push_back({var, temp, {Constant::Type_Unknown}, allocpc, arg});
                    }
                }
            }
        }

        // evaluate extra expressions for side effects
        for (size_t i = func->args.size; i < providedArgs; ++i)
            compileExprSide(argAt(i));

        // apply all evaluated arguments to the compiler state
        // note: locals use current startpc for debug info, although some of them have been computed earlier; this is similar to compileStatLocal
        for (InlineArg& arg : args)
        {
            if (arg.value.type == Constant::Type_Unknown)
            {
                pushLocal(arg.local, arg.reg, arg.allocpc);

                if (arg.init)
                {
                    if (Variable* lv = variables.find(arg.local))
                        lv->init = arg.init;
                }
            }
            else
            {
                locstants[arg.local] = arg.value;
            }
        }

        AstStatClass** selfProvenClass = nullptr;
        AstStatClass* provenReceiver = nullptr;

        if (FFlag::LuwuClasses && func->args.size > 0)
        {
            // At O2 an inlined method body can receive a `self` of a class other than the method's, which this check rejects.
            // This can be because `self` is annotated incorrectly or in the more common case that the wrong type of `self` was passed to a free function
            // that directly calls methods on `self`:
            //
            // const function push(list: List, first: string, last: string)
            //     list:push(first)
            //     list:push(last)
            // end
            //
            // we'll try to inline `list:push` here but when called with a `self` of the wrong class (like a VecDeque maybe) that also has `:push`
            // we correctly namecall to `VecDeque:push` in O0 and O1 but would incorrectly inline `List`'s implementation of `:push` in O2.
            // I chose to error for this instead of simply jumping over the wrong instructions because it means we'd allow a lot of unused instructions
            // that only get jumped over, and the user's code is wrong in that they called a method with the wrong type...
            //
            // If the user wants --!optimize 2 optimizations, they probably want to know that they have code that isn't getting those optimizations
            // due to an incorrect callsite or annotation. We can't say that the type annotation we used to inline the method was 'wrong' or 'lying'
            // or was an 'attempt to bypass private access' because it could've just as well been a simple mistake at a callsite that wants to use
            // --!optimize 2 inlining (or they're using a runtime that just enabled o2 by default and didn't even know this could happen).
            //
            // Since Luwu is more okay with being stricter than Luau I felt this was a reasonable decision to catch incorrect code.
            if (const SelfClassCheck* selfCheck = classMethodSelfChecks.find(func); selfCheck && !selfIsAlreadyChecked(func, selfExpr))
            {
                RegScope rsCheck(this);
                int boundReg = getLocalReg(func->args.data[0]);
                uint8_t selfReg;

                if (boundReg < 0)
                {
                    // The receiver folded to a compile-time constant, so it can never be an instance.
                    // Materialize it into a temp anyway -- re-evaluating a constant has no side
                    // effects, and it gives the error something to name the receiver's type from.
                    selfReg = allocReg(expr, 1u);

                    if (AstExpr* selfArg = providedArgs > 0 ? argAt(0) : nullptr)
                        compileExprTemp(selfArg, selfReg);
                    else
                        bytecode.emitABC(LOP_LOADNIL, selfReg, 0, 0);
                }
                else
                {
                    selfReg = uint8_t(boundReg);
                }

                uint8_t classReg = compileExprAuto(selfCheck->classExpr, rsCheck);

                // compiling classExpr just moved the debug line to the method's declaration; the
                // check being emitted belongs to this call, and that's the line its error must blame
                setDebugLine(expr);

                emitSelfClassCheck(selfCheck->methodName, selfReg, classReg, expr->self, expr->location);

                if (boundReg >= 0)
                    selfProvenClass = classMethodOwner.find(func);
            }
            else if (selfCheck && getLocalReg(func->args.data[0]) >= 0)
            {
                // selfIsAlreadyChecked: the receiver is already proven to be an instance of this method's class.
                // Luwu Tags (rfcs/tags.md): or a tag of a known declaration, whose own methods can be inlined in the body
                provenReceiver = resolveReceiverClass(selfExpr).cls;
                selfProvenClass = &provenReceiver;
            }
        }

        AstLocal* resultLocal = !noTargetMoveElision && fi->returnKind == ReturnKind::Local ? fi->returnLocal : nullptr;

        // the inline frame will be used to compile return statements as well as to reject recursive inlining attempts
        Location site = siteOf(expr->location);
        inlineFrames.push_back({func, oldLocals, target, targetCount, resultLocal});
        inlineFrames.back().onlyCallSite = onlyCallSite;
        inlineFrames.back().site = site;
        bytecode.pushInlineSite(fi->id, getCallLine(expr));

        if (selfProvenClass)
        {
            inlineFrames.back().provenSelf = func->args.data[0];
            inlineFrames.back().provenSelfClass = *selfProvenClass;
            inlineFrames.back().caller = currentFunction;
        }

        // Luwu Traits (rfcs/classes/traits.md): closures in an inlined copy of a trait's function are made from that copy's
        const FunctionCopies* const* copies = functionCopiesOf.find(func);
        const FunctionCopies* outerFunctionCopies = activeFunctionCopies;
        if (copies)
            activeFunctionCopies = *copies;

        size_t exprChangeSize = exprChanges.size();
        size_t localChangeSize = localChanges.size();

        if (FFlag::LuwuDefaultArguments)
        {
            // Luwu Function Default Arguments (rfcs/function-default-arguments.md): the parameter defaults are
            // compiled in this frame, like the inlined body. A constant local that a default reads has no
            // register here, because it was folded away, and it isn't an upvalue either. So the defaults are
            // constant-folded the same way as the body.
            for (AstExpr* defaultValue : func->argsDefaults)
                if (defaultValue)
                    foldConstants(
                        moduleIndex,
                        constants,
                        variables,
                        locstants,
                        builtinsFold,
                        builtinsFoldLibraryK,
                        options.vectorPrecision == 1,
                        options.libraryMemberConstantCb,
                        defaultValue,
                        names,
                        tableConstants,
                        classConstants,
                        &exprChanges,
                        &localChanges
                    );

            compileFunctionArgDefaults(func);
        }

        // this pass tracks which calls are builtins and can be compiled more efficiently
        analyzeBuiltins(inlineBuiltins, globals, variables, options, moduleIndex, func->body, names);

        // If we found new builtins, apply them, but record which expressions we changed so we can undo later
        if (!inlineBuiltins.empty())
        {
            for (auto [callExpr, bfid] : inlineBuiltins)
            {
                int& builtin = builtins[callExpr]; // If there was no builtin previously, we will get LBF_NONE

                if (bfid != builtin)
                {
                    inlineBuiltinsBackup[callExpr] = builtin;
                    builtin = bfid;
                }
            }

            inlineBuiltins.clear();
        }

        // fold constant values updated above into expressions in the function body, recording changes for undo
        foldConstants(
            moduleIndex,
            constants,
            variables,
            locstants,
            builtinsFold,
            builtinsFoldLibraryK,
            options.vectorPrecision == 1,
            options.libraryMemberConstantCb,
            func->body,
            names,
            tableConstants,
            classConstants,
            &exprChanges,
            &localChanges
        );

        // Luwu Tags (rfcs/tags.md): a function that declares a class isn't inlined, but one that declares a plain tag can be
        preallocateHoistedBindings(func->body);

        bool terminatesEarly = false;
        std::vector<AssertProof> assertProofs;

        for (size_t i = 0; i < func->body->body.size; ++i)
        {
            AstStat* stat = func->body->body.data[i];
            compileStat(stat);

            if (alwaysTerminates(stat))
            {
                terminatesEarly = true;

                // Remove the last jump which jumps directly to the next instruction
                InlineFrame& currFrame = inlineFrames.back();
                if (!currFrame.returnJumps.empty() && currFrame.returnJumps.back() == bytecode.emitLabel() - 1)
                {
                    bytecode.undoEmit(LOP_JUMP);
                    currFrame.returnJumps.pop_back();
                }
                break;
            }

            noteAssertProof(stat, func->body->body, i, assertProofs);
        }

        restoreAssertProofs(assertProofs);
        activeFunctionCopies = outerFunctionCopies;

        // for the fallthrough path we need to ensure we clear out target registers
        if (!terminatesEarly)
        {
            for (size_t i = 0; i < targetCount; ++i)
                bytecode.emitABC(LOP_LOADNIL, uint8_t(target + i), 0, 0);

            closeLocals(oldLocals);
        }

        popLocals(oldLocals);

        size_t returnLabel = bytecode.emitLabel();
        patchJumps(expr, inlineFrames.back().returnJumps, returnLabel);

        inlineFrames.pop_back();
        bytecode.popInlineSite();

        // Luwu: set the debug line that compileExprCall leaves behind after a CALL. Upstream keeps the last line of the inlined body.
        // The ADD in `g(a) + g(b)` sets no line before it is written, and an error there would name a line in `g`.
        if (AstExprIndexName* index = expr->self ? expr->func->as<AstExprIndexName>() : nullptr)
            setDebugLine(index->indexLocation);
        else
            setDebugLineEnd(expr->func);

        for (size_t i = 0; target != originalTarget && i < targetCount; ++i)
            bytecode.emitABC(LOP_MOVE, uint8_t(originalTarget + i), uint8_t(target + i), 0);

        // clean up constant state for future inlining attempts
        for (size_t i = 0; i < func->args.size; ++i)
        {
            AstLocal* local = func->args.data[i];

            if (Constant* var = locstants.find(local))
                var->type = Constant::Type_Unknown;

            if (Variable* lv = variables.find(local))
                lv->init = nullptr;
        }

        if (!inlineBuiltinsBackup.empty())
        {
            for (auto [callExpr, bfid] : inlineBuiltinsBackup)
                builtins[callExpr] = bfid;

            inlineBuiltinsBackup.clear();
        }

        Compile::undoChanges(constants, exprChanges, exprChangeSize);
        Compile::undoChanges(locstants, localChanges, localChangeSize);
    }

    // Resolve a type annotation naming a declared class to its declaration. Only unprefixed names resolve:
    // `Vector2` and `List<number>` do, `M.Vector2` doesn't.
    //
    // A name that is also declared anywhere in the module as a type alias or generic parameter
    // (typeNamesShadowingClasses) doesn't resolve. The compiler has no type scopes, so it can't tell which
    // declaration a name means at a given point. For example, after `type Node = other.Node` inside a
    // function, `Node` there names a different class than the module's `Node`.
    AstStatClass* classFromType(AstType* ty)
    {
        if (!ty)
            return nullptr;

        if (AstTypeReference* ref = ty->as<AstTypeReference>())
        {
            // A generic class's type arguments are erased at runtime (`List<number>` and `List<string>`
            // share one class value and layout), so they don't change which class this names.
            if (!ref->prefix && !typeNamesShadowingClasses.contains(ref->name))
            {
                return classNamedAt(ref->nestedName.value ? ref->nestedName : ref->name, ref->location);
            }
        }

        return nullptr;
    }

    // Luwu Classes (rfcs/classes): a local whose initializer constructs a class declared in this
    // module holds an instance of that class, with no annotation needed -- `local cat = Cat(name)` is
    // enough to inline `cat:meow()`. `Cat(...)` evaluates to a fresh instance of `Cat` and nothing
    // else: a class binding is const and cannot be reassigned (the parser rejects it), and a custom
    // `__init`'s own result is discarded, with the constructor returning the object it built. So the
    // only way the local could hold something other than a `Cat` is an assignment -- and
    // `Variable::written` records those from anywhere in the module, nested closures included, so an
    // unwritten local's class holds for its whole lifetime.
    //
    // This also covers an inlined function's parameter: tryCompileInlinedCall points a parameter's
    // `init` at the argument expression it was given, so `f(Cat())` inlines the `c:meow()` inside
    // `f(c)` too.
    AstStatClass* classFromConstruction(AstExprLocal* local)
    {
        AstExpr* init = getKnownInit(variables, local);

        return init ? constructedClass(init) : nullptr;
    }

    // Luwu Classes (rfcs/classes): the class that `value` constructs, or null when `value` isn't `Cat(...)`. It proves the
    // class of a local that starts as `value` and of a receiver written in place (`Cat():meow()`).
    AstStatClass* constructedClass(AstExpr* value)
    {
        AstExprCall* call = value->as<AstExprCall>();
        return call && !call->self ? classBindingOf(call->func) : nullptr;
    }

    // Luwu Classes (rfcs/classes): the class, trait, enum, or tag statement whose binding `expr` reads: a name, or the path of
    // a nested declaration (`Outer.Inner`). nullptr for any other expression. Declarations of one name in different scopes are
    // told apart by the local each one binds. The binding can still be nil at `expr` (isDeclaredAt).
    AstStatClass* declarationOf(AstExpr* expr)
    {
        expr = unwrapGroup(expr);

        AstLocal* binding = nullptr;
        if (AstExprLocal* local = expr->as<AstExprLocal>())
        {
            binding = local->local;
        }
        else if (AstExprGlobal* global = expr->as<AstExprGlobal>())
        {
            // code reads a top-level declaration by name
            AstLocal* const* local = bindings.topLevel.find(global->name);
            binding = local ? *local : nullptr;
        }
        else if (AstExprIndexName* path = expr->as<AstExprIndexName>())
        {
            return nestedDeclarationAt(path);
        }

        if (!binding)
            return nullptr;

        AstStatClass* const* decl = bindings.declarations.find(binding);
        return decl ? *decl : classHeldBy(binding);
    }

    // Luwu Classes (rfcs/classes): whether the binding of `decl` certainly has its value when code at `use` runs
    // (see isClassBoundAt)
    bool isDeclaredAt(const AstStatClass* decl, const Location& use)
    {
        // The fields of the `with` body can call its functions before the tag is made
        if (decl->tagStatement.isLocal)
        {
            if (use.begin < decl->location.begin)
                return false;

            const AstStatClass* body = decl->hasTagBody() ? declarationOf(decl->implements.data[decl->implements.size - 1].trait) : nullptr;
            return !body || !body->location.encloses(use);
        }

        // a nested declaration is set on the outer class before the outer statement ends
        if (decl->outerClass)
        {
            while (decl->outerClass)
                decl = decl->outerClass;
            return !(use.begin < decl->location.end);
        }

        return !(use.begin < decl->location.begin);
    }

    // Luwu Tags (rfcs/tags.md): the declaration of the tag that `value` always evaluates to, or nullptr: a tag's name
    // (`Continue`), a call of its constructor (`Wins(40)`), or a local that holds one of those and is never assigned.
    AstStatClass* knownTagOf(AstExpr* value)
    {
        value = unwrapGroup(value);

        AstExprCall* call = value->as<AstExprCall>();
        AstStatClass* decl = call && call->self ? nullptr : declarationOf(call ? call->func : value);
        if (decl)
        {
            AstTagKind expected = call ? AstTagKind::OneValue : AstTagKind::Bodyless;
            return decl->tagKind == expected && isDeclarationBoundAt(call ? call->func : value) ? decl : nullptr;
        }

        AstExprLocal* local = value->as<AstExprLocal>();
        AstExpr* init = local ? getKnownInit(variables, local) : nullptr;
        return init ? knownTagOf(init) : nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): the trait an `implements` or `needs` entry of `decl` names, or nullptr when it
    // isn't declared in this module
    AstStatClass* traitNamedBy(const AstClassTraitRef& ref, const AstStatClass* decl)
    {
        const AstStatClass* enclosing = enclosingClassNamed(ref.trait, decl);
        AstStatClass* trait = enclosing ? bindings.declarations[enclosing->name] : declarationOf(ref.trait);
        return trait && trait->isTrait ? trait : nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): adds every trait that `decl` implements or needs to `traits`, along with
    // the traits those need. Returns false when one of these traits isn't declared in this module.
    bool collectAllTraits(const AstStatClass* decl, std::vector<AstStatClass*>& traits)
    {
        const AstArray<AstClassTraitRef>& refs = decl->isTrait ? decl->needs : decl->implements;
        for (const AstClassTraitRef& ref : refs)
        {
            AstStatClass* trait = traitNamedBy(ref, decl);
            if (!trait)
                return false;

            if (std::find(traits.begin(), traits.end(), trait) != traits.end())
                continue;

            traits.push_back(trait);
            if (!collectAllTraits(trait, traits))
                return false;
        }
        return true;
    }

    // Luwu Traits (rfcs/classes/traits.md): whether `trait` needs `other` directly or through another trait
    // allow(similar-code): hasTag searches the tag names of an extern type and can't follow `needs` lists
    bool needsTrait(const AstStatClass* trait, const AstStatClass* other)
    {
        std::vector<AstStatClass*> needed;
        collectAllTraits(trait, needed);
        return std::find(needed.begin(), needed.end(), other) != needed.end();
    }

    // Luwu Tags (rfcs/tags.md): a method that a tag gets from a trait
    struct TagMethod
    {
        AstStatClass* trait = nullptr;
        const AstClassMethod* method = nullptr;
        // every trait the tag implements
        std::vector<AstStatClass*> traits;
    };

    // Luwu Tags (rfcs/tags.md): finds the method that `value.<name>` reads on every value of the tag `decl`, like
    // luaR_tagmember does at runtime. Leaves `trait` as nullptr when something else might be read.
    TagMethod findTagMethod(const AstStatClass* decl, AstName name)
    {
        TagMethod found;
        bool readsField = decl->primaryConstructor && decl->primaryConstructor->args.data[0]->name == name;
        if (readsField || !collectAllTraits(decl, found.traits))
            return {};

        for (AstStatClass* trait : found.traits)
        {
            const AstClassMethod* provided = nullptr;
            for (const AstClassMember& member : trait->members)
            {
                const AstClassMemberModifiers& modifiers = member.modifiers();
                if (modifiers.scopedLocation || modifiers.qualifiedTrait)
                    continue;

                const AstClassProperty* property = member.get_if<AstClassProperty>();
                const AstClassMethod* method = member.get_if<AstClassMethod>();
                if (property && property->name == name)
                    return {};
                if (!method || method->functionName != name || modifiers.expectLocation)
                    continue;

                // which of two functions with one name the tag reads depends on their placements
                bool isMethod = !provided && modifiers.placement.isPlacedOn(PlacementWord::Tags) && classMethodSelfChecks.contains(method->function);
                if (!isMethod)
                    return {};
                provided = method;
            }

            for (const AstClassNestedDeclaration& nested : trait->nestedDeclarations)
            {
                if (nested.classDecl && name == nested.classDecl->memberName())
                    return {};
            }

            if (!provided)
                continue;

            // the version of the trait that needs the others replaces theirs
            if (!found.trait || needsTrait(trait, found.trait))
            {
                found.trait = trait;
                found.method = provided;
            }
            else if (!needsTrait(found.trait, trait))
            {
                return {};
            }
        }

        return found;
    }

    // Luwu Tags (rfcs/tags.md): the function that `call` runs when it calls `name` on a value of the tag `decl`, or nullptr
    // when that function can't be inlined here
    AstExprFunction* tryResolveTagCall(AstExprCall* call, const AstStatClass* decl, AstName name)
    {
        TagMethod found = findTagMethod(decl, name);
        if (!found.trait)
        {
            bytecode.addDebugRemark("inlining failed: '%s' isn't a method that this file's traits give %s", name.value, decl->name->name.value);
            return nullptr;
        }

        AstExprFunction* function = found.method->function;
        return classFunctionInlinesHere(call, found.trait, function, name.value, found.traits) ? function : nullptr;
    }

    // The object field `name` of `cls`, as its body declares it
    const AstClassProperty* findClassProperty(AstStatClass* cls, AstName name)
    {
        for (const AstClassMember& member : cls->members)
        {
            if (const AstClassProperty* p = member.get_if<AstClassProperty>())
            {
                if (p->name == name && isObjectField(*p))
                    return p;
            }
        }
        return nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): `cls`'s copy of the trait method that its objects read as `name`, or null when the
    // compiler can't tell which one that is. The class has no member of that name.
    AstExprFunction* findTraitMethod(AstStatClass* cls, AstName name)
    {
        const ClassTraits* known = traitsOf(cls);
        if (!known->complete)
            return nullptr;

        std::vector<AstStatClass*> providers;
        for (AstStatClass* trait : known->traits)
        {
            if (declaresField(trait, name))
                return nullptr;

            for (const AstClassMember& member : trait->members)
            {
                const AstClassMethod* m = member.get_if<AstClassMethod>();
                if (!m || m->functionName != name || m->expectLocation)
                    continue;

                if (!isReadThroughValues(cls, *m))
                    return nullptr;
                providers.push_back(trait);
            }
        }

        AstStatClass* provider = overridingTrait(providers);
        for (const TraitFunctionCopy& copy : known->copies)
            if (copy.trait == provider && copy.name == name && classMethodOwner.contains(copy.function))
                return copy.function;

        return nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): whether `decl` declares a field or a nested class `name` with any placement
    bool declaresField(AstStatClass* decl, AstName name)
    {
        if (const std::vector<NestedClassMember>* nested = nestedClassMembers.find(decl))
            for (const NestedClassMember& member : *nested)
                if (name == member.decl->memberName())
                    return true;

        for (const AstClassMember& member : decl->members)
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->name == name)
                return true;

        return primaryConstructorParam(decl, name) != nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): whether an object or tag of `cls` reads `method` as `value.name`. It doesn't read
    // static, trait-only, scoped, or qualified ones that way.
    bool isReadThroughValues(AstStatClass* cls, const AstClassMethod& method)
    {
        return !method.scopedLocation && !method.qualifiedTrait &&
               Placement::fromMemberFlags(placementFlags(cls, method.placement)).isOnInstances();
    }

    // Find an inlineable method named `name` in a class or the traits it implements.
    AstExprFunction* findInstanceMethod(AstStatClass* cls, AstName name)
    {
        // We can't inline `__init` because it's the only method allowed to mutate const properties
        // (luaR_closureisinit) and inlining it here would cause const property writes within to be
        // incorrectly rejected.
        if (name == "__init")
            return nullptr;

        bool declared = declaresField(cls, name);
        for (const AstClassMember& member : cls->members)
        {
            const AstClassMethod* m = member.get_if<AstClassMethod>();
            if (!m || m->functionName != name)
                continue;

            declared = true;
            if (classMethodOwner.contains(m->function) && isReadThroughValues(cls, *m))
                return m->function;
        }

        return declared ? nullptr : findTraitMethod(cls, name);
    }

    // The declared type of a class field, which lives in one of two places: on the body's
    // AstClassProperty, or -- for a field introduced by a primary constructor -- on the constructor
    // parameter that declares it. A body restatement of a parameter field is optional and is allowed
    // to omit the annotation (`class Home(owner: Person) private owner end`), so a property that
    // names no class still falls through to the parameter.
    AstType* findClassFieldType(AstStatClass* cls, AstName name)
    {
        if (const AstClassProperty* prop = findClassProperty(cls, name); prop && prop->ty)
            return prop->ty;

        if (cls->primaryConstructor)
        {
            for (AstLocal* param : cls->primaryConstructor->args)
            {
                if (param->name == name)
                    return param->annotation;
            }
        }

        return nullptr;
    }

    // Luwu Classes (rfcs/classes): a receiver's class, and *how* the compiler knows it. The two tiers
    // decide one thing -- whether the inline site may skip CHECKSELFCLASS (see selfIsAlreadyChecked):
    //
    //   proven  -- the runtime guarantees it on this path: a method's checked `self`, an inlined `self`
    //              its site proved, a `class.isinstance` branch, a constructor call, or a local
    //              initialized with one. No check is emitted because it could never fail.
    //   trusted -- an annotation says so: a local's declared type, or a declared class field's type.
    //              The check stays because an annotation can be wrong. Without it, the wrong body would
    //              run at constant field offsets.
    //
    // Never promote a trusted receiver to proven. If a new resolution path is added, it is trusted
    // unless a runtime check on that path establishes the exact class.
    struct ReceiverClass
    {
        AstStatClass* cls = nullptr;
        bool proven = false;

        explicit operator bool() const
        {
            return cls != nullptr;
        }
    };

    ReceiverClass resolveReceiverClass(AstExpr* recv)
    {
        for (;;)
        {
            if (AstExprGroup* g = recv->as<AstExprGroup>())
                recv = g->expr;
            else if (AstExprTypeAssertion* t = recv->as<AstExprTypeAssertion>())
                recv = t->expr;
            else
                break;
        }

        if (AstStatClass* inlined = inlineProvenSelfClass(recv))
            return {inlined, /* proven= */ true};

        if (AstStatClass* tag = knownTagOf(recv))
            return {tag, /* proven= */ true};

        if (AstExprLocal* local = recv->as<AstExprLocal>())
        {
            // the enclosing method's own `self`, which its prologue checked and nothing can reassign
            if (AstStatClass* proven = provenSelfClass(recv))
                return {proven, /* proven= */ true};

            // a `class.isinstance` branch proves the receiver's exact class at runtime, so it outranks
            // whatever the local was annotated or initialized as
            if (AstStatClass* proven = provenIsinstanceClass(recv))
                return {proven, /* proven= */ true};

            // construction before the annotation: when both say the same class the proof is the better
            // evidence (no check to emit), and when they disagree the constructor is the one telling the
            // truth about what this local holds
            if (AstStatClass* constructed = classFromConstruction(local))
                return {constructed, /* proven= */ true};

            if (AstStatClass* annotated = classFromType(local->local->annotation))
                return {annotated, /* proven= */ false};

            return {};
        }
        else if (AstStatClass* constructed = constructedClass(recv))
        {
            return {constructed, /* proven= */ true};
        }
        else if (AstExprIndexName* idx = recv->as<AstExprIndexName>(); idx && !idx->qualifiedTrait)
        {
            // a declared field type is an annotation, however well the base it was read from is known:
            // nothing checks what a field actually holds
            if (ReceiverClass base = resolveReceiverClass(idx->expr))
                return {classFromType(findClassFieldType(base.cls, idx->index)), /* proven= */ false};
        }

        return {};
    }

    // Luwu Classes (rfcs/classes): resolve an `obj:method()` call to a method of the object's class so it
    // can be inlined at O2. The receiver's class must be statically known (see resolveReceiverClass).
    // Inlining into code lexically inside that class is always allowed. From anywhere else, a private
    // method never inlines, and the body may not depend on the running closure's private access: neither
    // on the class's (it would lose it), nor on the caller's class's (it would gain it). See
    // classInlinedBodyKeepsPrivateAccess. A trusted receiver keeps the method's CHECKSELFCLASS at the
    // inline site (selfIsAlreadyChecked), so a lying annotation can't run the wrong body.
    // `trusted` is set when the receiver's class is known only from a trusted annotation, not proven
    AstExprFunction* tryResolveMethodCall(AstExprCall* expr, bool& trusted)
    {
        if (!expr->self)
            return nullptr;

        // Luwu Traits (rfcs/classes/traits.md): `obj:Trait:name()` reaches a member the class's body may not hold
        AstExprIndexName* idx = expr->func->as<AstExprIndexName>();
        if (!idx || idx->qualifiedTrait)
            return nullptr;

        ReceiverClass receiver = resolveReceiverClass(idx->expr);
        if (!receiver)
            return nullptr;

        // A receiver known only from an annotation is acted on only when the compiler is allowed to trust
        // annotations; otherwise this stays a NAMECALL, which dispatches on the object's real class.
        if (!receiver.proven && !trustsTypeAnnotations())
        {
            bytecode.addDebugRemark("inlining failed: %s's class is only known from an annotation", idx->index.value);
            return nullptr;
        }
        trusted = !receiver.proven;

        AstStatClass* recvClass = receiver.cls;

        // Luwu Tags (rfcs/tags.md): a tag runs the functions written in its traits
        if (recvClass->isTag())
            return tryResolveTagCall(expr, recvClass, idx->index);

        // The inline site's CHECKSELFCLASS reads the class binding, which is nil before the declaration runs. A
        // proven receiver is an instance, so the declaration has run; an annotation proves nothing.
        const Location* recvBlock = bindings.blocks.find(recvClass);
        bool bindingInScope = !recvBlock || recvBlock->encloses(siteOf(expr->location));
        if (!receiver.proven && (!bindingInScope || !isClassBoundAt(recvClass, expr->location)))
        {
            bytecode.addDebugRemark("inlining failed: %s may not be declared yet", recvClass->name->name.value);
            return nullptr;
        }

        AstExprFunction* method = findInstanceMethod(recvClass, idx->index);
        if (!method)
            return nullptr;

        return classFunctionInlinesHere(expr, recvClass, method, idx->index.value) ? method : nullptr;
    }

    // Luwu Classes (rfcs/classes): whether private access lets `func` be inlined at `call`. The call names this method or
    // static function of `cls` as `name`. Code lexically inside `cls` already runs with the private access of `cls`, and
    // the body behaves the same when it's inlined there. Anywhere else, only a body whose private access doesn't depend on the running closure can move (see InlinedPrivateAccessCheck).
    // Luwu Tags (rfcs/tags.md): a trait's function called on a tag also uses the private members of `traits`, every trait the
    // tag implements.
    bool classFunctionInlinesHere(
        AstExprCall* call,
        AstStatClass* cls,
        AstExprFunction* func,
        const char* name,
        const std::vector<AstStatClass*>& traits = {}
    )
    {
        AstStatClass* callerClass = lexicalClassOf(currentFunction);
        bool sameClass = callerClass == cls;

        if (!capturesInScopeAt(cls, func, call->location))
        {
            bytecode.addDebugRemark("inlining failed: %s reads a local that's out of scope here", name);
            refuseEncouragedInline(call, func, "it reads a local that's out of scope here");
            return false;
        }

        // Calling a private method or static is itself a private access, checked at runtime against the running
        // closure. Inlining it from outside the class would skip that check entirely and let the call succeed.
        if (!sameClass && isPrivateClassMethod(cls, func))
        {
            bytecode.addDebugRemark("inlining failed: %s is private to %s", name, cls->name->name.value);
            refuseEncouragedInline(call, func, format("it's private to %s, so inlining it would leak private access", cls->name->name.value));
            return false;
        }

        bool bodyLosesAccess = !sameClass && classesWithPrivateMembers.contains(cls) && !classInlinedBodyKeepsPrivateAccess(cls, cls, func, sameClass);
        for (AstStatClass* trait : traits)
            bodyLosesAccess = bodyLosesAccess || (!sameClass && grantsPrivateAccess(trait) && !classInlinedBodyKeepsPrivateAccess(cls, trait, func, sameClass));
        bool bodyListsPrivate = !sameClass && classBodyMayListPrivate(func);

        if (bodyLosesAccess || bodyListsPrivate)
        {
            bytecode.addDebugRemark("inlining failed: body needs %s's private access at runtime", cls->name->name.value);
            refuseEncouragedInline(call, func, "it would leak private access");
            return false;
        }

        // A free function inlined into a method does gain its class's private access; that is accepted (a class
        // answers for the functions its own methods call). Another class's method is not the class's own logic.
        bool callerHasPrivateMembers = callerClass && grantsPrivateAccess(callerClass);
        bool bodyGainsAccess = !sameClass && callerHasPrivateMembers && !classInlinedBodyKeepsPrivateAccess(cls, callerClass, func, sameClass);

        if (bodyGainsAccess)
        {
            bytecode.addDebugRemark("inlining failed: body would gain %s's private access", callerClass->name->name.value);
            refuseEncouragedInline(call, func, "it would leak private access");
            return false;
        }

        // Luwu Traits (rfcs/classes/traits.md): the same for the trait each function was written in
        AstStatClass* bodyTrait = traitWrittenIn(func);
        AstStatClass* callerTrait = traitWrittenIn(currentFunction);
        if (bodyTrait == callerTrait)
            return true;

        for (AstStatClass* trait : {bodyTrait, callerTrait})
        {
            if (!trait || classInlinedBodyKeepsPrivateAccess(cls, trait, func, sameClass))
                continue;

            bytecode.addDebugRemark("inlining failed: body would run with different access to %s's private members", trait->name->name.value);
            refuseEncouragedInline(call, func, "it would leak private access");
            return false;
        }

        return true;
    }

    // Luwu Classes (rfcs/classes): the static function `name` of `cls`: a member function the class doesn't call with
    // `self` (classMethodOwner holds those). Luwu Traits (rfcs/classes/traits.md): it's one the class value reads as
    // `Cls.name`. A function only objects read may share its name, and so may a `function Trait.name`.
    AstExprFunction* findStaticFunction(AstStatClass* cls, AstName name)
    {
        for (const AstClassMember& member : cls->members)
        {
            const AstClassMethod* m = member.get_if<AstClassMethod>();
            bool onValue = m && m->placement.isOnValue() && !m->scopedLocation && !m->qualifiedTrait;
            if (onValue && m->functionName == name && !classMethodOwner.contains(m->function))
                return m->function;
        }
        return nullptr;
    }

    // Luwu Classes (rfcs/classes): resolve a `Cls.f(...)` call to the static function it reads, so it can be inlined at
    // O2. A class binding is const and its members can't be replaced, so `Cls.f` always reads that function, once the
    // class's declaration has run: before then the call raises, and an inlined body wouldn't.
    AstExprFunction* tryResolveStaticCall(AstExprCall* expr)
    {
        AstExprIndexName* idx = expr->self ? nullptr : expr->func->as<AstExprIndexName>();
        // Luwu Traits (rfcs/classes/traits.md): `Cls:Trait.f` reads the class's version of the trait's `f`, not `Cls.f`
        AstStatClass* cls = idx && !idx->qualifiedTrait ? classBindingOf(idx->expr) : nullptr;
        if (!cls)
            return nullptr;

        AstExprFunction* func = findStaticFunction(cls, idx->index);
        if (!func)
            return nullptr;

        if (!isClassBoundAt(idx->expr))
        {
            bytecode.addDebugRemark("inlining failed: %s may not be declared yet", cls->name->name.value);
            return nullptr;
        }

        return classFunctionInlinesHere(expr, cls, func, idx->index.value) ? func : nullptr;
    }

    // Luwu Classes (rfcs/classes): this class's own `__init`, or null when it uses the default
    // (POD) constructor.
    // Luwu Classes (rfcs/classes): the primary constructor (or trait) parameter that gives `decl`'s field `name` its value,
    // if there is one
    static AstLocal* primaryConstructorParam(AstStatClass* decl, const AstName& name)
    {
        if (!decl->primaryConstructor)
            return nullptr;

        return ClassMemberSynthesis::findPrimaryConstructorParam(decl->primaryConstructor, name);
    }

    const AstClassMethod* findClassInit(AstStatClass* decl)
    {
        for (const AstClassMember& member : decl->members)
            if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && method->functionName == "__init")
                return method;

        return nullptr;
    }

    // How many fields a class may have before `ClassName { ... }` goes back to building an argument
    // table: the positional form spends a register (and a LOADNIL, for fields the literal omits) on
    // every declared field, which stops paying for itself on a wide class initialized sparsely.
    static const size_t kMaxNewObjectFields = 16;

    // Luwu Classes (rfcs/classes): try the statically resolved fast path for the POD table
    // constructor syntax.
    //
    // `ClassName { field = value }` compiles to the positional NEWOBJECT ... FIELDS form,
    // instead of allocating a real table, the table syntax's entries are taken apart here and passed
    // as one register per declared field.
    //
    // Returns false without emitting anything when the literal can't be taken apart, and
    // tryCompileNewObject then passes it as an ordinary argument table.
    //
    // Reasons why this may need to fall back:
    //
    //   - an entry isn't a `field = value` record, i.e. an array part or a computed key
    //   - a key names no declared field. `ClassName { bogus = 1 }` is not an error: the table form
    //     silently ignores that key, and the positional form has no register to put it in, so falling
    //     back is the only way to keep those semantics.
    //   - the class declares no fields at all, or more than kMaxNewObjectFields of them
    bool tryCompileNewObjectTableConstructor(AstExprCall* expr, AstStatClass* decl, AstExprTable* fields, uint8_t target)
    {
        std::vector<const AstClassProperty*> properties;

        for (const AstClassMember& member : decl->members)
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && isObjectField(*prop))
                properties.push_back(prop);

        if (properties.empty() || properties.size() > kMaxNewObjectFields)
            return false;

        // resolve every entry to the member offset it initializes before emitting anything
        std::vector<AstExpr*> values(properties.size(), nullptr);

        for (const AstExprTable::Item& item : fields->items)
        {
            if (item.kind != AstExprTable::Item::Kind::Record)
                return false;

            AstExprConstantString* key = item.key->as<AstExprConstantString>();
            if (!key)
                return false;

            size_t offset = properties.size();

            for (size_t i = 0; i < properties.size(); ++i)
                if (properties[i]->name.value && key->value.size == strlen(properties[i]->name.value) &&
                    memcmp(key->value.data, properties[i]->name.value, key->value.size) == 0)
                {
                    offset = i;
                    break;
                }

            if (offset == properties.size())
                return false;

            // a repeated key's earlier value is still evaluated by the table form, and has no register here
            if (values[offset])
                return false;

            values[offset] = item.value;
        }

        RegScope rs(this);

        // the instance lands in base, the field values sit above it in declaration order
        uint8_t base = allocReg(expr, unsigned(1 + properties.size()));

        // fields the literal omits are nil, which tells NEWOBJECT to keep their defaults
        for (size_t i = 0; i < properties.size(); ++i)
            if (!values[i])
                bytecode.emitABC(LOP_LOADNIL, uint8_t(base + 1 + i), 0, 0);

        // ...but the ones it sets are evaluated in the order they were written, not in declaration
        // order, so a value with side effects still runs when the source says it does
        for (const AstExprTable::Item& item : fields->items)
        {
            for (size_t i = 0; i < properties.size(); ++i)
                if (values[i] == item.value)
                {
                    compileExprTemp(item.value, uint8_t(base + 1 + i));
                    break;
                }
        }

        AstExpr* callee = expr->func;

        callee = unwrapGroup(callee);

        uint8_t classReg = compileClassOperand(callee, rs);

        if (decl->implements.size > 0)
        {
            // Luwu Traits (rfcs/classes/traits.md): the trait fields come between allocation and the class's own, which
            // are then stored one by one. A nil value is skipped, which keeps the field's current value, as it does
            // when the generic constructor applies a table.
            bytecode.emitABC(LOP_NEWOBJECT, base, classReg, LBC_NEWOBJECT_ALLOC);
            bytecode.emitAux(0);

            compileTraitInit(decl, base);

            for (size_t i = 0; i < properties.size(); ++i)
            {
                if (!values[i])
                    continue;

                uint8_t reg = uint8_t(base + 1 + i);

                size_t skipLabel = bytecode.emitLabel();
                bytecode.emitAD(LOP_JUMPXEQKNIL, reg, 0);
                bytecode.emitAux(0);

                bytecode.emitABC(LOP_SETOBJECTMEMBER, reg, base, 0);
                bytecode.emitAux(uint32_t(i));

                patchJump(expr, skipLabel, bytecode.emitLabel());
            }
        }
        else
        {
            emitNewObjectFields(base, classReg, uint32_t(properties.size()));
        }

        if (base != target)
            bytecode.emitABC(LOP_MOVE, target, base, 0);

        return true;
    }

    // Luwu Classes (rfcs/classes): can a primary constructor's parameter defaults and field initializers
    // be compiled at the construction site instead of inside the synthesized `__init`? Two things could
    // change their meaning at the site:
    //  - Names. The site can only name the constructor's own parameters, globals and constants. Any other
    //    local would be an upvalue of `__init`, which the site has no way to name. A closure could capture
    //    such a local without naming it, so function expressions are refused too. `...` would refer to the
    //    site's own varargs.
    //  - Private access. It is authorized against the running closure, which is the site's closure instead
    //    of `__init`'s. The two agree when the site is lexically inside the class. Anywhere else, an
    //    initializer may not:
    //      - name a member that is private to the class or to the site's class,
    //      - index with a runtime key, which could name such a member,
    //      - construct either class through a private constructor,
    //      - construct a POD class from something that might be an object (PodConstructionCheck).
    //    Luwu Traits (rfcs/classes/traits.md): a trait's initializers are its code, and the site may be a trait's code too. When
    //    those traits differ, the same holds for both, and an initializer may not call any private constructor.
    struct PrimaryInitInlineCheck : PodConstructionCheck
    {
        const DenseHashSet<AstLocal*>& params;
        AstStatClass* decl;
        AstStatClass* siteClass;
        AstStatClass* siteTrait;
        bool changesTrait;
        bool checksPrivacy;
        bool inlinable = true;
        PrivateListingCheck listing;

        PrimaryInitInlineCheck(Compiler* self, const DenseHashSet<AstLocal*>& params, AstStatClass* decl, AstStatClass* siteClass)
            : PodConstructionCheck(self)
            , params(params)
            , decl(decl)
            , siteClass(siteClass)
            , siteTrait(self->traitWrittenIn(self->currentFunction))
            , changesTrait(siteTrait != (decl->isTrait ? decl : nullptr))
            , checksPrivacy(siteClass != decl || changesTrait)
            , listing{self}
        {
        }

        bool isPrivateToEither(AstName name)
        {
            for (AstStatClass* cls : {decl, siteClass, siteTrait})
                if (cls && self->classMemberIsPrivate(cls, name))
                    return true;

            return false;
        }

        // True when the initializers mean the same at the site as they do in `__init`. A possible POD
        // construction (mayConstructPod) only changes that when this class or the site's class has private
        // members, because a POD constructor can only read private fields of a class that declares some.
        bool movable() const
        {
            bool eitherHasPrivateMembers = false;
            for (AstStatClass* cls : {decl, siteClass, siteTrait})
                eitherHasPrivateMembers |= cls && self->classesWithPrivateMembers.contains(cls);

            bool podReadChangesAccess = checksPrivacy && mayConstructPod && eitherHasPrivateMembers;

            return inlinable && !podReadChangesAccess;
        }

        // The class's constructor is in the class's scope, where `__init` and `__defaults` are too: a local the
        // initializer reads is an upvalue there as well, and a function literal becomes the constructor's child.
        bool inClassConstructor() const
        {
            return self->constructorBeingCompiled == decl;
        }

        // Returns whether to look at the node's children
        bool check(AstNode* node)
        {
            if (checksPrivacy && listing.mayListPrivate(node))
                inlinable = false;

            if (AstExprLocal* local = node->as<AstExprLocal>())
            {
                AstStatClass** named = self->bindings.declarations.find(local->local);
                const Location* block = named ? self->bindings.blocks.find(*named) : nullptr;
                bool classInScope = block && block->encloses(self->constructionSite);

                if (!params.contains(local->local) && !classInScope && !inClassConstructor())
                    inlinable = false;
                checkClassName(local);
            }
            else if (node->is<AstExprFunction>())
            {
                if (!inClassConstructor())
                    inlinable = false;

                return false;
            }
            else if (node->is<AstExprVarargs>())
            {
                inlinable = false;
                return false;
            }
            else if (AstExprIndexName* idx = node->as<AstExprIndexName>())
            {
                // Luwu Traits (rfcs/classes/traits.md): a qualified read (`p:Trait.name`) can reach a trait's private member,
                // which a class member of the same name doesn't tell apart
                if (checksPrivacy && (idx->qualifiedTrait || isPrivateToEither(idx->index)))
                    inlinable = false;
            }
            else if (AstExprIndexExpr* idx = node->as<AstExprIndexExpr>())
            {
                AstName key;
                bool privateKey = checksPrivacy && (!self->getConstantStringKey(idx->index, key) || isPrivateToEither(key));

                if (privateKey)
                    inlinable = false;
            }
            else if (AstExprCall* call = node->as<AstExprCall>())
            {
                AstStatClass* constructed = call->self ? nullptr : self->classBindingOf(call->func);
                bool constructsGuardedClass = constructed && (constructed == decl || constructed == siteClass);
                bool privatelyConstructed = constructsGuardedClass && self->classConstructorIsPrivate(constructed);

                if (checksPrivacy && privatelyConstructed)
                    inlinable = false;

                if (changesTrait && !call->self && self->mayCallPrivateConstructor(call->func))
                    inlinable = false;

                // at the construction site the call would describe the caller of the constructor
                if (self->isCallStackRead(call))
                    inlinable = false;

                checkCall(call);
            }
            else if (node->is<AstExprGlobal>() || node->is<AstExprLocal>())
            {
                AstStatClass* named = changesTrait ? self->classBindingOf(node->asExpr()) : nullptr;
                if (named && self->classConstructorIsPrivate(named))
                    inlinable = false;

                checkClassName(node->asExpr());
            }

            return true;
        }
    };

    // Luwu Classes (rfcs/classes): whether `expr`, an initializer, field default or `implements` argument of `decl`, means
    // the same at a construction site in a function of `siteClass` (PrimaryInitInlineCheck), with `parameters` bound to
    // the construction's arguments
    bool initializerMovable(
        AstStatClass* decl,
        AstStatClass* siteClass,
        AstExpr* expr,
        const DenseHashSet<AstLocal*>& parameters
    )
    {
        PrimaryInitInlineCheck check{this, parameters, decl, siteClass};
        moduleIndex.forEachNodeIn(
            expr,
            [&](AstNode* node, bool isWriteTarget)
            {
                return check.check(node);
            }
        );
        return check.movable();
    }

    // Luwu Classes (rfcs/classes): try the statically resolved fast path for the class field
    // parameter list syntax (primary constructor).
    //
    // `ClassName(a, b)` compiles to the positional NEWOBJECT ... FIELDS form. The arguments are evaluated
    // into registers, then the defaults of the parameters that came out nil, then each field's initializer
    // in declaration order -- the order the synthesized `__init` evaluates them in, since a call evaluates
    // every argument before `__init`'s prologue applies the defaults -- and NEWOBJECT finishes the instance.
    // When this succeeds `__init` doesn't need to be called.
    //
    // Returns false without emitting anything when the initializers can't be moved to the call site.
    // tryCompileNewObject then falls back to calling `__init`.
    //
    // Reasons why this may need to fall back:
    //
    //   - an initializer can't be compiled at the site with the same meaning (PrimaryInitInlineCheck)
    //   - the constructor is private and the site is outside the class, so construction raises; the
    //     INIT form raises it before any default runs, as the call does
    //   - the site is already expanding this class's initializers, directly or through another class's
    //     (`class Node(depth) child = if depth > 0 then Node(depth - 1) else nil end`), or is this class's
    //     own `__init`: the expansion would never end
    //   - the class has more than kMaxNewObjectFields fields, past which a register and a LOADNIL
    //     per field stop paying for themselves
    //   - the call passes more arguments than the constructor has parameters, since the extras would
    //     still have to be evaluated for their side effects
    //   - `__init` costs more than FInt::LuauCompileInlineThreshold, this being an inline of its work
    //     into every construction site
    bool tryCompileNewObjectFieldParameters(AstExprCall* expr, AstStatClass* decl, uint8_t target)
    {
        AstClassPrimaryConstructor* primaryConstructor = decl->primaryConstructor;
        LUAU_ASSERT(primaryConstructor);

        AstExprFunction* const* primaryInitFn = classPrimaryInitFn.find(decl);
        LUAU_ASSERT(primaryInitFn);

        AstStatClass* siteClass = lexicalClassOf(currentFunction);

        if (siteClass != decl && classConstructorIsPrivate(decl))
            return false;

        bool alreadyExpanding = std::find(fieldsExpansionStack.begin(), fieldsExpansionStack.end(), decl) != fieldsExpansionStack.end();

        if (alreadyExpanding || currentFunction == *primaryInitFn)
        {
            bytecode.addDebugRemark("primary constructor inlining failed: %s constructs itself", decl->name->name.value);
            return false;
        }

        // fields in compileClassDeclaration's order: the class body's properties, then
        // the parameters the body doesn't restate
        std::vector<const AstClassProperty*> properties;

        for (const AstClassMember& member : decl->members)
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && isObjectField(*prop))
                properties.push_back(prop);

        std::vector<AstLocal*> parameterFields;

        for (AstLocal* param : primaryConstructor->args)
        {
            bool restated = false;

            for (const AstClassProperty* prop : properties)
                if (prop->name == param->name)
                {
                    restated = true;
                    break;
                }

            if (!restated)
                parameterFields.push_back(param);
        }

        // Luwu Traits (rfcs/classes/traits.md): the class's per-object scoped values have the slots after those
        std::vector<std::pair<const AstClassProperty*, uint32_t>> scopedSlots = classScopedValueSlots(decl);
        size_t fieldCount = properties.size() + parameterFields.size() + scopedSlots.size();

        if (fieldCount > kMaxNewObjectFields)
            return false;

        // extra arguments would still have to be evaluated for their side effects; let the call path
        // deal with a call that doesn't match the constructor anyway
        if (expr->args.size > primaryConstructor->args.size)
            return false;

        // A multret last argument that fills the last parameter can be truncated to its first value,
        // since the synthesized `__init` would drop the rest anyway. One that falls short of the last
        // parameter spreads into the remaining ones, which needs the call path.
        if (expr->args.size > 0 && isExprMultRet(expr->args.data[expr->args.size - 1]) && expr->args.size != primaryConstructor->args.size)
            return false;

        // The initializers have to be worth copying into every construction site, same knob the general
        // inliner uses. The cost of the whole `__init` body stands in for the initializers, since that
        // body is exactly the field assignments. Checking the cached cost first keeps a class that's too
        // expensive from walking its initializers at every construction site.
        int* cachedCost = classPrimaryInitCost.find(decl);
        int cost;

        if (cachedCost)
            cost = *cachedCost;
        else
        {
            uint64_t costModel = modelCost(moduleIndex, (*primaryInitFn)->body, (*primaryInitFn)->args.data, (*primaryInitFn)->args.size, builtins, constants);
            cost = computeCost(costModel, nullptr, 0);
            classPrimaryInitCost[decl] = cost;
        }

        if (cost > FInt::LuauCompileInlineThreshold)
        {
            bytecode.addDebugRemark("primary constructor inlining failed: too expensive (cost %d)", cost);
            return false;
        }

        DenseHashSet<AstLocal*> parameters{nullptr};

        for (AstLocal* param : primaryConstructor->args)
            parameters.insert(param);

        auto isInlinable = [&](AstExpr* initializer)
        {
            return initializerMovable(decl, siteClass, initializer, parameters);
        };

        for (const AstClassProperty* prop : properties)
            if (prop->defaultValue && !isInlinable(prop->defaultValue))
                return false;

        for (const auto& [prop, slot] : scopedSlots)
            if (!isInlinable(prop->defaultValue))
                return false;

        for (AstExpr* paramDefault : primaryConstructor->argsDefaults)
            if (paramDefault && !isInlinable(paramDefault))
                return false;

        if (!implementsArgsMovable(decl, parameters, siteClass))
            return false;

        AstExpr* callee = expr->func;

        callee = unwrapGroup(callee);

        // Which parameters are read by an initializer other than their own field's?
        // A parameter that isn't used in evaluating a different field can be
        // evaluated straight into the register its field occupies with no
        // temporary and no move.
        DenseHashSet<AstLocal*> parametersReadElsewhere{nullptr};

        for (const AstClassProperty* prop : properties)
        {
            if (!prop->defaultValue)
                continue;

            moduleIndex.forEachIn<AstExprLocal>(
                prop->defaultValue,
                [&](AstExprLocal* node)
                {
                    parametersReadElsewhere.insert(node->local);
                }
            );
        }

        // ...and a parameter the class body restates has no field of its own to be evaluated into
        for (const AstClassProperty* prop : properties)
            for (AstLocal* param : primaryConstructor->args)
                if (prop->name == param->name)
                    parametersReadElsewhere.insert(param);

        RegScope rs(this);
        size_t oldLocals = localStack.size();

        // The instance lands in base and its field values sit above it in declaration order. Allocated
        // before the arguments are evaluated, since some of them are evaluated directly into it.
        uint8_t base = allocReg(expr, unsigned(1 + fieldCount));

        // slot of the field a parameter declares, for the parameters that declare one
        std::vector<int> parameterFieldSlot(primaryConstructor->args.size, -1);

        for (size_t i = 0; i < parameterFields.size(); ++i)
            for (size_t j = 0; j < primaryConstructor->args.size; ++j)
                if (parameterFields[i] == primaryConstructor->args.data[j])
                    parameterFieldSlot[j] = int(properties.size() + i);

        std::vector<int> parameterRegs(primaryConstructor->args.size, -1);

        for (size_t i = 0; i < primaryConstructor->args.size; ++i)
        {
            AstLocal* param = primaryConstructor->args.data[i];

            if (parameterFieldSlot[i] >= 0 && !parametersReadElsewhere.contains(param))
                parameterRegs[i] = base + 1 + parameterFieldSlot[i];
            else
                parameterRegs[i] = allocReg(expr, 1u);
        }

        for (size_t i = 0; i < expr->args.size; ++i)
            compileExprTemp(expr->args.data[i], uint8_t(parameterRegs[i]));

        // everything past this point is `__init`'s work, which a call would never start on a nil class
        uint8_t classReg = compileClassOperand(callee, rs);

        FieldsExpansion expansion(this, decl);


        for (size_t i = 0; i < primaryConstructor->args.size; ++i)
        {
            AstExpr* paramDefault = primaryConstructor->argsDefaults.data[i];
            uint8_t reg = uint8_t(parameterRegs[i]);

            if (i < expr->args.size)
            {
                // an argument that turns out to be nil still takes the parameter's default, exactly as
                // the synthesized `__init`'s prologue would (see compileFunctionArgDefaults)
                if (paramDefault)
                    compileDefaultIfNil(paramDefault, reg);
            }
            else if (paramDefault)
            {
                // the argument was left out at this call site, so the default is all there is
                compileExprTemp(paramDefault, reg);
            }
            else
                bytecode.emitABC(LOP_LOADNIL, reg, 0, 0);
        }

        // the initializers name the parameters, so bind them to the registers just filled
        for (size_t i = 0; i < primaryConstructor->args.size; ++i)
            pushLocal(primaryConstructor->args.data[i], uint8_t(parameterRegs[i]), kDefaultAllocPc);

        auto parameterReg = [&](const AstName& name) -> int
        {
            for (size_t i = 0; i < primaryConstructor->args.size; ++i)
                if (primaryConstructor->args.data[i]->name == name)
                    return parameterRegs[i];

            return -1;
        };

        // Luwu Traits (rfcs/classes/traits.md): a class's trait fields are initialized before its own initializers run,
        // so the object has to exist first. The class's own fields are stored into it afterwards.
        bool allocForm = decl->implements.size > 0;

        if (allocForm)
        {
            setDebugLine(expr);
            bytecode.emitABC(LOP_NEWOBJECT, base, classReg, LBC_NEWOBJECT_ALLOC);
            bytecode.emitAux(0);

            compileTraitInit(decl, base);
        }

        // whether each field gets a value here: one with neither a default nor a parameter keeps the nil it starts with
        std::vector<bool> initialized(fieldCount, true);
        // Luwu Traits (rfcs/classes/traits.md): the fields a nil parameter leaves as the trait set them (isTraitArgument)
        std::vector<bool> keepsTraitValue(fieldCount, false);
        size_t slot = 0;

        // the initializers run in declaration order, the scoped values among the fields, as the synthesized `__init` runs them
        for (const AstClassMember& member : decl->members)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            if (prop && isScopedObjectValue(*prop))
            {
                setDebugLine(prop->defaultValue);
                compileExprTemp(prop->defaultValue, uint8_t(base + 1 + classScopedValueSlot(decl, prop)));
                continue;
            }

            if (!prop || !isObjectField(*prop))
                continue;

            uint8_t reg = uint8_t(base + 1 + slot);

            if (prop->defaultValue)
            {
                setDebugLine(prop->defaultValue);
                compileExprTemp(prop->defaultValue, reg);
            }
            else if (int paramReg = parameterReg(prop->name); paramReg >= 0)
            {
                // a bare restatement (`private const hash`) is initialized from the parameter it names
                bytecode.emitABC(LOP_MOVE, reg, uint8_t(paramReg), 0);
                keepsTraitValue[slot] = ClassMemberSynthesis::isTraitArgument(decl, primaryConstructorParam(decl, prop->name));
            }
            else if (allocForm)
            {
                initialized[slot] = false;
            }
            else
            {
                // NEWOBJECT reads a nil slot as "keep the default", which for this field is nil too
                bytecode.emitABC(LOP_LOADNIL, reg, 0, 0);
            }

            slot++;
        }

        for (AstLocal* param : parameterFields)
        {
            keepsTraitValue[slot] = ClassMemberSynthesis::isTraitArgument(decl, param);
            uint8_t reg = uint8_t(base + 1 + slot++);
            int paramReg = parameterReg(param->name);
            LUAU_ASSERT(paramReg >= 0);

            // the argument was evaluated straight into this register unless the parameter is read
            // somewhere else too, in which case it lives in a temporary
            if (paramReg != int(reg))
                bytecode.emitABC(LOP_MOVE, reg, uint8_t(paramReg), 0);
        }

        LUAU_ASSERT(slot + scopedSlots.size() == fieldCount);

        popLocals(oldLocals);

        setDebugLine(expr);

        if (allocForm)
        {
            // the class's own fields come first in its layout, in the order they were evaluated in
            for (size_t i = 0; i < fieldCount; ++i)
            {
                if (!initialized[i])
                    continue;

                size_t skipLabel = bytecode.emitLabel();
                if (keepsTraitValue[i])
                {
                    bytecode.emitAD(LOP_JUMPXEQKNIL, uint8_t(base + 1 + i), 0);
                    bytecode.emitAux(0);
                }

                bytecode.emitABC(LOP_SETOBJECTMEMBER, uint8_t(base + 1 + i), base, 0);
                bytecode.emitAux(uint32_t(i));

                if (keepsTraitValue[i])
                    patchJump(expr, skipLabel, bytecode.emitLabel());
            }
        }
        else
        {
            emitNewObjectFields(base, classReg, uint32_t(fieldCount));
        }

        if (base != target)
            bytecode.emitABC(LOP_MOVE, target, base, 0);

        return true;
    }

    // Luwu Traits (rfcs/classes/traits.md): whether `decl`'s `implements` arguments mean the same at a construction site
    // as in the class's own construction code, so the site can evaluate them itself (compileTraitInit). The rules are a
    // primary constructor's initializers' (PrimaryInitInlineCheck), with `parameters` the names the site binds.
    bool implementsArgsMovable(AstStatClass* decl, const DenseHashSet<AstLocal*>& parameters, AstStatClass* siteClass)
    {
        for (const AstClassTraitRef& ref : decl->implements)
        {
            for (AstExpr* arg : ref.args)
            {
                if (!initializerMovable(decl, siteClass, arg, parameters))
                    return false;
            }
        }

        return true;
    }

    // Luwu Classes (rfcs/classes): replaces the value in `reg` with `paramDefault` when it is nil, the way a function's
    // prologue applies a parameter's default (compileFunctionArgDefaults), for a construction site doing that work inline
    void compileDefaultIfNil(AstExpr* paramDefault, uint8_t reg)
    {
        size_t jumpLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMPXEQKNIL, reg, 0);
        bytecode.emitAux(0 | 0x80000000);

        {
            RegScope rsDefault(this);
            compileExpr(paramDefault, reg, true);
        }

        patchJump(paramDefault, jumpLabel, bytecode.emitLabel());
    }

    // Luwu Classes (rfcs/classes): marks a class's initializers as being expanded at a construction site
    // (tryCompileNewObjectFieldParameters) for as long as it lives.
    struct FieldsExpansion
    {
        Compiler* self;

        FieldsExpansion(Compiler* self, AstStatClass* decl)
            : self(self)
        {
            self->fieldsExpansionStack.push_back(decl);
        }

        ~FieldsExpansion()
        {
            self->fieldsExpansionStack.pop_back();
        }
    };

    // Luwu Classes (rfcs/classes): the register holding the class that a construction's callee names,
    // used as NEWOBJECT's class operand. NEWOBJECT doesn't check that operand. So where the binding may still
    // be nil (isClassBoundAt), this also emits a nil check that does an ordinary CALL of the nil value, which
    // raises the same error calling it would. The callers compile this after the arguments, because a call
    // evaluates its arguments before it raises.
    uint8_t compileClassOperand(AstExpr* callee, RegScope& rs)
    {
        int classLocalReg = getExprLocalReg(callee);

        // the class normally already lives in a register, so NEWOBJECT can read it in place
        uint8_t classReg = classLocalReg >= 0 ? uint8_t(classLocalReg) : compileExprAuto(callee, rs);

        if (!isClassBoundAt(callee))
        {
            size_t jumpLabel = bytecode.emitLabel();
            bytecode.emitAD(LOP_JUMPXEQKNIL, classReg, 0);
            bytecode.emitAux(0 | 0x80000000);

            RegScope rsCall(this);
            uint8_t callReg = allocReg(callee, 1u);
            bytecode.emitABC(LOP_MOVE, callReg, classReg, 0);
            bytecode.emitABC(LOP_CALL, callReg, 1, 1);

            patchJump(callee, jumpLabel, bytecode.emitLabel());
        }

        return classReg;
    }

    // Luwu Classes (rfcs/classes): try to compile `ClassName(...)` into a NEWOBJECT. Only a class
    // declared in this module can be resolved statically at all (isKnownClassExpr), and only those
    // reach here; where its binding may still be nil, compileClassOperand checks it before NEWOBJECT
    // runs. The opcode allocates the instance itself, skipping the call of the class's constructor
    // (Class::constructor) a generic CALL makes.
    //
    // This picks which of NEWOBJECT's forms fits, and emits the last two below itself:
    //
    //   - FIELDS (operand C = 2): the fast path, taken by `Cat(name, age)` on a class field parameter
    //     list (tryCompileNewObjectFieldParameters), and by `Cat { name = name, age = age }` on a POD
    //     class whose keys all name declared fields (tryCompileNewObjectTableConstructor). AUX is the
    //     class's member count, and A + 1 onwards hold one value per member in declaration order, nil
    //     meaning "keep this member's default".
    //   - INIT (C = 1): a custom `__init` has to run, so NEWOBJECT lays out its frame and an ordinary
    //     CALL follows. A primary constructor lands here when FIELDS declined.
    //   - DEFAULT (C = 0): the POD constructor's generic form -- `Cat()`, or a `Cat(t)` whose argument
    //     FIELDS couldn't take apart. AUX is the argument count, and the table in A + 1, when there
    //     is one, is actually allocated and read by name at runtime (luaR_applyobjectfields). A class
    //     with traits or computed defaults takes ALLOC and APPLY instead (tryCompileNewObjectPod).
    //
    // Returns false without emitting anything when no form fits, and compileExprCall compiles an
    // ordinary call instead, which runs the class's constructor.
    //
    // Reasons why this may need to fall back:
    //
    //   - a field default or `implements` argument reads something this site can't, like a local of
    //     the class's scope (PrimaryInitInlineCheck)
    //   - an argument is multret, which needs the call-style argument setup the generic path does
    //   - a default constructor was passed more than one argument
    bool tryCompileNewObject(AstExprCall* expr, uint8_t target)
    {
        if (!isKnownClassExpr(expr->func))
            return false;

        AstExpr* callee = expr->func;

        callee = unwrapGroup(callee);

        AstStatClass* constructed = classBindingOf(callee);
        AstStatClass** decl = &constructed;
        constructionSite = siteOf(expr->location);

        const AstClassMethod* init = findClassInit(*decl);

        // A primary constructor compiles to a synthesized `__init` that isn't a member of the AST
        // (see ClassMemberSynthesis::buildPrimaryConstructorInit), but the class the VM builds
        // does carry it, so construction has to take the same path an explicit `__init` does.
        AstClassPrimaryConstructor* primaryConstructor = (*decl)->primaryConstructor;
        bool hasCustomInit = init != nullptr || primaryConstructor != nullptr;

        // the default constructor takes zero or 1 arguments
        if (!hasCustomInit && expr->args.size > 1)
            return false;

        // A primary constructor's `__init` does nothing but assign fields from its parameters, so the
        // construction site can do that itself and skip the call.
        if (primaryConstructor && tryCompileNewObjectFieldParameters(expr, *decl, target))
            return true;

        // a multret argument would need the call-style argument setup the generic path already does
        for (AstExpr* arg : expr->args)
            if (isExprMultRet(arg))
                return false;

        RegScope rs(this);

        if (!hasCustomInit)
        {
            // `ClassName { field = value }` whose keys all name declared fields doesn't need the table
            // at all: hand the values to NEWOBJECT positionally, in member declaration order. Computed
            // defaults aren't part of the class shape, so FIELDS can't keep them for the fields left out.
            if (expr->args.size == 1 && !classPodDefaultsFn.contains(*decl))
            {
                if (AstExprTable* fields = expr->args.data[0]->as<AstExprTable>();
                    fields && tryCompileNewObjectTableConstructor(expr, *decl, fields, target))
                    return true;
            }

            return tryCompileNewObjectPod(expr, *decl, target);
        }

        compileNewObjectInit(expr, target);
        return true;
    }

    // Luwu Classes (rfcs/classes): NEWOBJECT's FIELDS form. The `count` field values are in the registers above `base`.
    void emitNewObjectFields(uint8_t base, uint8_t classReg, uint32_t count)
    {
        bytecode.emitABC(LOP_NEWOBJECT, base, classReg, LBC_NEWOBJECT_FIELDS);
        bytecode.emitAux(count);
    }

    // Luwu Tags (rfcs/tags.md): `Some(x)` on a `tag Some(value: T)` that the callee certainly names (ValueTags::direct). The
    // field's default is compiled here for a nil or missing argument. It reads the locals in scope at the declaration, whatever
    // this call's scope has. Extra arguments are evaluated, then dropped, as in any call.
    void compileTagCall(AstExprCall* expr, uint8_t target, uint8_t targetCount)
    {
        AstExpr* callee = unwrapGroup(expr->func);
        AstExprLocal* local = callee->as<AstExprLocal>();
        AstStatClass* decl = local ? valueTags.byLocal[local->local] : valueTags.byName[callee->as<AstExprGlobal>()->name];
        AstExpr* fielddefault = ValueTags::defaultOf(decl);

        RegScope rs(this);
        const Constant* argument = expr->args.size > 0 ? constants.find(expr->args.data[0]) : nullptr;
        bool nil = expr->args.size == 0 || (argument && argument->type == Constant::Type_Nil);
        bool neverNil = argument && argument->type != Constant::Type_Unknown && argument->type != Constant::Type_Nil;
        uint8_t payload = 0;

        if (expr->args.size == 1 && (!fielddefault || neverNil))
        {
            // reads a local where it is
            payload = compileExprAuto(expr->args.data[0], rs);
        }
        else
        {
            payload = allocReg(expr, 1u);
            if (expr->args.size > 0 && !(nil && fielddefault))
                compileExprTemp(expr->args.data[0], payload);
            else if (!fielddefault)
                bytecode.emitABC(LOP_LOADNIL, payload, 0, 0);

            for (size_t i = 1; i < expr->args.size; ++i)
                compileExprSide(expr->args.data[i]);

            if (fielddefault && nil)
                compileExprTemp(fielddefault, payload);
            else if (fielddefault && !neverNil)
                compileDefaultIfNil(fielddefault, payload);
        }

        if (targetCount == 0)
            return;

        uint8_t constructor = compileExprAuto(callee, rs);

        setDebugLine(expr);
        bytecode.emitABC(LOP_MAKETAG, target, constructor, payload);
        for (unsigned i = 1; i < targetCount; ++i)
            bytecode.emitABC(LOP_LOADNIL, uint8_t(target + i), 0, 0);
    }

    // Luwu Tags (rfcs/tags.md): `Color(r, g, b)` on a tag whose `with` body has a `__wrap`, inlined here at -O2. Returns
    // false when it can't be inlined, and the call then runs `__wrap` through the tag's constructor.
    bool tryCompileTagWrapCall(AstExprCall* expr, AstStatClass* decl, uint8_t target, uint8_t targetCount)
    {
        AstExprFunction* wrap = decl->tagWrap();
        AstStatClass* body = decl->tagStatement.body;
        Function* wrapInfo = functions.find(wrap);
        // the nested classes of the body may be private to it
        bool mayInline = options.optimizationLevel >= 2 && targetCount > 0 && wrapInfo && wrapInfo->canInline && body->nestedDeclarations.size == 0;
        if (!mayInline || !classFunctionInlinesHere(expr, body, wrap, "__wrap", {body}))
            return false;

        RegScope rs(this);
        uint8_t payload = allocReg(expr, 1u);
        bool inlined = tryCompileInlinedCall(
            expr,
            wrap,
            payload,
            1,
            /* multRet= */ false,
            FInt::LuauCompileInlineThreshold,
            FInt::LuauCompileInlineThresholdMaxBoost,
            FInt::LuauCompileInlineDepth
        );
        if (!inlined)
            return false;

        if (AstExpr* fielddefault = ValueTags::defaultOf(decl))
            compileDefaultIfNil(fielddefault, payload);

        uint8_t constructor = compileExprAuto(unwrapGroup(expr->func), rs);
        setDebugLine(expr);
        bytecode.emitABC(LOP_MAKETAG, target, constructor, payload);
        for (unsigned i = 1; i < targetCount; ++i)
            bytecode.emitABC(LOP_LOADNIL, uint8_t(target + i), 0, 0);
        return true;
    }

    // Luwu Classes (rfcs/classes): `Class(args)` through NEWOBJECT's INIT form. NEWOBJECT lays out `__init`'s frame above
    // the instance, and the CALL after it runs `__init` and drops its results. A multret last argument, which only a
    // constructor's `...` passes here, is evaluated after NEWOBJECT so that nothing comes between it and the CALL.
    void compileNewObjectInit(AstExprCall* expr, uint8_t target)
    {
        RegScope rs(this);

        size_t argCount = expr->args.size;
        bool multRetLast = argCount > 0 && isExprMultRet(expr->args.data[argCount - 1]);
        size_t fixedCount = multRetLast ? argCount - 1 : argCount;

        // base holds the instance and survives the call; `__init` and `self` sit above it, followed by
        // the arguments, which is exactly the frame CALL expects at base + 1
        uint8_t base = allocReg(expr, unsigned(3 + argCount));

        for (size_t i = 0; i < fixedCount; ++i)
            compileExprTemp(expr->args.data[i], uint8_t(base + 3 + i));

        uint8_t classReg = compileClassOperand(unwrapGroup(expr->func), rs);

        setDebugLine(expr);
        bytecode.emitABC(LOP_NEWOBJECT, base, classReg, LBC_NEWOBJECT_INIT);
        bytecode.emitAux(uint32_t(fixedCount));

        bool multCall = multRetLast && compileExprTempMultRet(expr->args.data[argCount - 1], uint8_t(base + 3 + fixedCount));

        // `__init` takes no results; the instance is already in base
        setDebugLine(expr);
        bytecode.emitABC(LOP_CALL, uint8_t(base + 1), multCall ? 0 : uint8_t(argCount + 2), 1);

        if (base != target)
            bytecode.emitABC(LOP_MOVE, target, base, 0);
    }

    // Luwu Classes (rfcs/classes): whether `expr`, an initializer, field default or `implements` argument of `decl`, can
    // be evaluated by construction code in the current function (see PrimaryInitInlineCheck), whose parameters
    // `parameters` are bound to the construction's arguments
    bool constructionCanEvaluate(AstStatClass* decl, AstExpr* expr, const DenseHashSet<AstLocal*>& parameters)
    {
        return initializerMovable(decl, lexicalClassOf(currentFunction), expr, parameters);
    }

    // Luwu Classes (rfcs/classes): `Class()` or `Class(fields)` for a class without `__init`. With no traits and only
    // constant defaults, NEWOBJECT's DEFAULT form does all of it. Otherwise the construction does the POD constructor's
    // steps itself, in its order: allocate (ALLOC), initialize the trait fields, store every field default, then apply
    // the argument's fields (APPLY). Returns false without emitting anything when an `implements` argument or a default
    // can't be evaluated here.
    bool tryCompileNewObjectPod(AstExprCall* expr, AstStatClass* decl, uint8_t target)
    {
        LUAU_ASSERT(expr->args.size <= 1);

        AstExpr* callee = unwrapGroup(expr->func);
        bool computedDefaults = classPodDefaultsFn.contains(decl);
        bool hasTraits = decl->implements.size > 0;

        // the class's own fields with their slots, in declaration order: its named fields come first in its layout, and its
        // per-object scoped values (Luwu Traits, rfcs/classes/traits.md) have the slots after them
        std::vector<std::pair<const AstClassProperty*, uint32_t>> fields;
        uint32_t namedSlot = 0;
        for (const AstClassMember& member : decl->members)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            if (prop && isObjectField(*prop))
                fields.emplace_back(prop, namedSlot++);
            else if (prop && isScopedObjectValue(*prop))
                fields.emplace_back(prop, classScopedValueSlot(decl, prop));
        }

        DenseHashSet<AstLocal*> noParameters{nullptr};

        if (hasTraits && !implementsArgsMovable(decl, noParameters, lexicalClassOf(currentFunction)))
            return false;

        if (computedDefaults)
        {
            for (const auto& [prop, slot] : fields)
                if (prop->defaultValue && !constructionCanEvaluate(decl, prop->defaultValue, noParameters))
                    return false;
        }

        RegScope rs(this);

        bool hasArgument = expr->args.size == 1;
        bool defaultForm = !computedDefaults && !hasTraits;

        // DEFAULT and APPLY read the argument from the register above the instance. DEFAULT without an argument can
        // write straight to `target`; otherwise the instance reaches `target` only once it is complete, since
        // initializing it can raise or yield and `target` may be a variable other code reads.
        uint8_t object = defaultForm && !hasArgument ? target : allocReg(expr, 2u);

        if (hasArgument)
            compileExprTemp(expr->args.data[0], uint8_t(object + 1));

        uint8_t classReg = compileClassOperand(callee, rs);

        setDebugLine(expr);

        if (defaultForm)
        {
            bytecode.emitABC(LOP_NEWOBJECT, object, classReg, LBC_NEWOBJECT_DEFAULT);
            bytecode.emitAux(uint32_t(hasArgument));
        }
        else
        {
            bytecode.emitABC(LOP_NEWOBJECT, object, classReg, LBC_NEWOBJECT_ALLOC);
            bytecode.emitAux(0);

            compileTraitInit(decl, object);

            if (computedDefaults)
            {
                for (const auto& [prop, slot] : fields)
                {
                    AstExpr* value = prop->defaultValue;
                    if (!value)
                        continue;

                    RegScope rsValue(this);
                    setDebugLine(value);
                    uint8_t valueReg = compileExprAuto(value, rsValue);

                    bytecode.emitABC(LOP_SETOBJECTMEMBER, valueReg, object, 0);
                    bytecode.emitAux(slot);
                }
            }

            if (hasArgument)
            {
                setDebugLine(expr);
                bytecode.emitABC(LOP_NEWOBJECT, object, classReg, LBC_NEWOBJECT_APPLY);
                bytecode.emitAux(1);
            }
        }

        if (object != target)
            bytecode.emitABC(LOP_MOVE, target, object, 0);

        return true;
    }

    // Luwu Classes (rfcs/classes): sets the class whose constructor is being compiled, for the rest of the scope
    struct ConstructorScope
    {
        Compiler* self;
        AstStatClass* previous;

        ConstructorScope(Compiler* self, AstStatClass* decl)
            : self(self)
            , previous(self->constructorBeingCompiled)
        {
            self->constructorBeingCompiled = decl;
        }

        ~ConstructorScope()
        {
            self->constructorBeingCompiled = previous;
        }
    };

    // Luwu Classes (rfcs/classes): the body of `decl`'s constructor (see Class::constructor). It constructs the class
    // the way a call site in the class's module does, and never by calling the class, which would run the constructor
    // again. The constructor is in the class's scope, so initializers and defaults that read other locals can be
    // evaluated in it, which a call site elsewhere can't do (constructorBeingCompiled).
    // - A primary constructor stores its fields directly (FIELDS, or ALLOC for a class with traits), or calls the
    //   `__init` synthesized from it when an initializer can't move (a function literal).
    // - An explicit `__init` is called with the constructor's arguments (INIT).
    // - A class without `__init` takes the POD constructor's steps (tryCompileNewObjectPod).
    void compileClassConstructor(AstStatClass* decl)
    {
        const ClassConstructor* constructor = classConstructors.find(decl);
        LUAU_ASSERT(constructor);
        AstExprCall* construction = constructor->construction;

        ConstructorScope scope(this, decl);
        RegScope rs(this);
        uint8_t object = allocReg(construction, 1u);

        bool hasInit = decl->primaryConstructor || findClassInit(decl);
        bool expanded = decl->primaryConstructor && tryCompileNewObjectFieldParameters(construction, decl, object);

        if (!expanded && hasInit)
        {
            compileNewObjectInit(construction, object);
        }
        else if (!expanded)
        {
            [[maybe_unused]] bool compiled = tryCompileNewObjectPod(construction, decl, object);
            LUAU_ASSERT(compiled);
        }

        setDebugLine(construction);
        bytecode.emitABC(LOP_RETURN, object, 2, 0);
    }

    // Luwu String Extensions (rfcs/string-extensions.md): how far isProvenString follows locals to the values that
    // initialized them
    static constexpr int kMaxStringProofDepth = 16;

    template<size_t N>
    static bool isOneOf(AstName name, const char* const (&names)[N])
    {
        for (const char* candidate : names)
        {
            if (name == candidate)
                return true;
        }

        return false;
    }

    // Luwu String Extensions: the functions of the `string` library, which a method call on a string reaches
    static bool isStringLibraryFunction(AstName name)
    {
        static const char* const kFunctions[] = {
            "byte", "char", "find", "format", "gmatch", "gsub", "len", "lower", "match", "rep", "reverse", "sub", "upper", "split", "pack",
            "packsize", "unpack", "trim", "trimstart", "trimend", "cutstart", "cutend", "startswith", "endswith", "contains",
            "replace",
        };

        return isOneOf(name, kFunctions);
    }

    // Luwu String Extensions: the `string` functions whose first result is always a string
    static bool returnsString(AstName name)
    {
        static const char* const kFunctions[] = {
            "char", "format", "gsub", "lower", "rep", "reverse", "sub", "upper", "trim", "trimstart", "trimend", "cutstart", "cutend",
            "replace",
        };

        return isOneOf(name, kFunctions);
    }

    bool isNumberConstant(AstExpr* expr)
    {
        return isConstant(expr) && getConstant(expr).type == Constant::Type_Number;
    }

    bool isStringProvenLocal(AstLocal* local)
    {
        const bool* proven = stringProvenLocals.find(local);
        return proven && *proven;
    }

    // Luwu String Extensions (rfcs/string-extensions.md): does `expr` always evaluate to a string? Literals, the results of
    // `string` functions that return one (as functions or methods), `tostring`, `type`, `typeof` and `table.concat`, a
    // concatenation of proven strings and number constants, and a local holding one of those: initialized with one and never
    // written, or checked by `type(x) == "string"` around the code being compiled. Under `--!trust`, a `string` annotation
    // counts too.
    bool isProvenString(AstExpr* expr, int depth = 0, bool viaInit = false)
    {
        if (depth > kMaxStringProofDepth)
            return false;

        while (AstExprGroup* group = expr->as<AstExprGroup>())
            expr = group->expr;

        if (expr->is<AstExprConstantString>() || expr->is<AstExprInterpString>())
            return true;

        if (AstExprTypeAssertion* assertion = expr->as<AstExprTypeAssertion>())
            return (trustsTypeAnnotations() && isTypeNamed(assertion->annotation, "string")) || isProvenString(assertion->expr, depth + 1, viaInit);

        if (AstExprBinary* binary = expr->as<AstExprBinary>(); binary && binary->op == AstExprBinary::Concat)
        {
            bool leftIsString = isProvenString(binary->left, depth + 1, viaInit) || isNumberConstant(binary->left);
            bool rightIsString = isProvenString(binary->right, depth + 1, viaInit) || isNumberConstant(binary->right);
            return leftIsString && rightIsString;
        }

        if (AstExprCall* call = expr->as<AstExprCall>())
        {
            if (call->self)
            {
                AstExprIndexName* method = call->func->as<AstExprIndexName>();
                return method && returnsString(method->index) && isProvenString(method->expr, depth + 1, viaInit);
            }

            Builtin builtin = getBuiltin(call->func, globals, variables);
            bool stringFunction = builtin.object == "string" && returnsString(builtin.method);
            return stringFunction || builtin.isGlobal("tostring") || builtin.isGlobal("type") || builtin.isGlobal("typeof") ||
                   builtin.isMethod("table", "concat");
        }

        if (AstExprLocal* le = expr->as<AstExprLocal>())
        {
            // a region proof holds where the use is, not where an initializer that mentions the local ran
            if (!viaInit && isFrameLocal(le) && isStringProvenLocal(le->local))
                return true;

            if (trustsTypeAnnotations() && isTypeNamed(le->local->annotation, "string"))
                return true;

            const Variable* v = variables.find(le->local);
            return v && !v->written && v->init && isProvenString(v->init, depth + 1, true);
        }

        return false;
    }

    // Luwu String Extensions (rfcs/string-extensions.md): `s:name(...)` as the call `string.name(s, ...)`, built once per
    // method call, with its builtin recorded in `builtins`. Null when `name` isn't a `string` function (so a typo still
    // raises "missing method") or `string` can't be imported.
    AstExprCall* stringFunctionForm(AstExprCall* expr)
    {
        AstExprIndexName* method = expr->func->as<AstExprIndexName>();
        AstName stringName = names.getOrAdd("string");

        bool importable = stringName.value && getGlobalState(globals, stringName) == Global::Default;
        if (!method || !importable || !isStringLibraryFunction(method->index))
            return nullptr;

        // Luwu Traits (rfcs/classes/traits.md): `s:Trait:sub()` calls the trait's function, never the string library's
        if (method->qualifiedTrait)
            return nullptr;

        if (AstExprCall** cached = stringMethodCalls.find(expr))
            return *cached;

        AstExpr** args = static_cast<AstExpr**>(synthesizedNodes.allocate(sizeof(AstExpr*) * (expr->args.size + 1)));

        // A receiver is one value, but a call as the last argument passes all of its values: `f():trimend()` must not
        // become `string.trimend(f())`
        args[0] = method->expr;
        if (method->expr->is<AstExprCall>())
            args[0] = synthesizedNodes.alloc<AstExprGroup>(method->expr->location, method->expr);

        for (size_t i = 0; i < expr->args.size; ++i)
            args[i + 1] = expr->args.data[i];

        AstExprGlobal* library = synthesizedNodes.alloc<AstExprGlobal>(method->location, stringName);
        AstExprIndexName* function =
            synthesizedNodes.alloc<AstExprIndexName>(method->location, library, method->index, method->indexLocation, method->opPosition, '.');
        AstArray<AstExpr*> callArgs{args, expr->args.size + 1};
        AstArray<AstTypeOrPack> noTypeArguments{};
        AstExprCall* call =
            synthesizedNodes.alloc<AstExprCall>(expr->location, function, callArgs, /* self= */ false, noTypeArguments, expr->argLocation);

        analyzeBuiltins(builtins, globals, variables, options, moduleIndex, call, names);
        stringMethodCalls[expr] = call;
        return call;
    }

    // `s:name(...)` on a proven string as its function form, which compiles to an import and, where `name` is a builtin, a
    // fastcall, with no NAMECALL lookup. Null when it has to stay a method call.
    AstExprCall* stringMethodAsFunctionCall(AstExprCall* expr)
    {
        AstExprIndexName* method = expr->func->as<AstExprIndexName>();
        if (!method || !isProvenString(method->expr))
            return nullptr;

        return stringFunctionForm(expr);
    }

    // Luwu String Extensions: the builtin to try first for a method call on a receiver that may not be a string, or -1.
    // Only builtins whose fast path takes nothing but a string as its first argument qualify, so any other receiver falls
    // back to the method call.
    int stringMethodBuiltin(AstExprCall* expr)
    {
        static const char* const kStringOnlyBuiltins[] = {"byte", "len", "sub", "startswith", "endswith", "contains"};

        AstExprIndexName* method = expr->func->as<AstExprIndexName>();
        if (!method || !isOneOf(method->index, kStringOnlyBuiltins))
            return -1;

        AstExprCall* functionForm = stringFunctionForm(expr);
        const int* bfid = functionForm ? builtins.find(functionForm) : nullptr;
        return bfid ? *bfid : -1;
    }

    // Luwu String Extensions (rfcs/string-extensions.md): `s:name(...)` where `name` is a string builtin, as that builtin's
    // fastcall with the method call as its fallback. The builtin takes only a string receiver, so a table or userdata with
    // its own `name` reaches the NAMECALL and runs that. The fastcall reads its operands from the registers it names, since
    // the receiver isn't in the call's first argument register until NAMECALL has run. A `tailCall` falls back to a TAILCALL.
    void compileStringMethodFastcall(
        AstExprCall* expr,
        uint8_t target,
        uint8_t targetCount,
        bool targetTop,
        bool multRet,
        bool tailCall,
        uint8_t regs,
        int bfid
    )
    {
        AstExprIndexName* method = expr->func->as<AstExprIndexName>();
        LUAU_ASSERT(method && expr->args.size <= 2);

        size_t operandCount = expr->args.size + 1;
        bool secondIsConstant = operandCount == 2 && isConstant(expr->args.data[0]);
        LuauOpcode opc = fastcallOpcode(operandCount, secondIsConstant);

        uint8_t selfreg = regs;
        if (int reg = getExprLocalReg(method->expr); reg >= 0)
            selfreg = uint8_t(reg);
        else
            compileExprTempTop(method->expr, regs);

        uint32_t operands[3] = {selfreg, 0, 0};
        for (size_t i = 0; i < expr->args.size; ++i)
        {
            AstExpr* arg = expr->args.data[i];

            if (opc == LOP_FASTCALL2K)
            {
                int32_t cid = getConstantIndex(arg);
                if (cid < 0)
                    CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");
                operands[i + 1] = cid;
            }
            else if (int reg = getExprLocalReg(arg); reg >= 0)
            {
                operands[i + 1] = uint8_t(reg);
            }
            else
            {
                operands[i + 1] = uint8_t(regs + 2 + i);
                compileExprTempTop(arg, uint8_t(operands[i + 1]));
            }
        }

        if (bytecode.needsDebugRemarks())
            bytecode.addDebugRemark("builtin string.%s/%d", method->index.value, int(operandCount));

        if (tailCall)
            closeLocals(0);

        size_t fastcallLabel = bytecode.emitLabel();
        emitFastcallN(opc, bfid, operands);

        // the fallback: the arguments where CALL expects them after the receiver, then the method lookup
        for (size_t i = 0; i < expr->args.size; ++i)
        {
            uint8_t argReg = uint8_t(regs + 2 + i);

            if (opc == LOP_FASTCALL2K)
                emitLoadK(argReg, operands[i + 1]);
            else if (operands[i + 1] != argReg)
                bytecode.emitABC(LOP_MOVE, argReg, uint8_t(operands[i + 1]), 0);
        }

        emitNamecall(method, regs, selfreg);

        size_t callLabel = bytecode.emitLabel();
        if (!bytecode.patchSkipC(fastcallLabel, callLabel))
            CompileError::raise(expr->func->location, "Exceeded jump distance limit; simplify the code to compile");

        if (tailCall)
        {
            // A fastcall that succeeds skips the TAILCALL and returns its results
            bytecode.emitABC(LOP_TAILCALL, regs, uint8_t(operandCount + 1), 0);
            bytecode.emitABC(LOP_RETURN, regs, 0, 0);
            tailCallEmitted = true;
            return;
        }

        bytecode.emitABC(LOP_CALL, regs, uint8_t(operandCount + 1), multRet ? 0 : uint8_t(targetCount + 1));

        if (!targetTop)
        {
            for (size_t i = 0; i < targetCount; ++i)
                bytecode.emitABC(LOP_MOVE, uint8_t(target + i), uint8_t(regs + i), 0);
        }
    }

    // Luwu collections: the `.(key, value)` bundles an `OrderedMap(...)` call builds for its entries, passed as its
    // arguments or as the items of a list literal. Empty when the call passes anything else.
    std::vector<AstExprCall*> orderedMapEntryBundles(AstExprCall* expr)
    {
        if (!FFlag::DebugLuwuBuiltinClasses || expr->self)
            return {};

        Builtin builtin = getBuiltin(expr->func, globals, variables);
        if (!builtin.isMethod("collections", "OrderedMap"))
            return {};

        std::vector<AstExpr*> entries(expr->args.begin(), expr->args.end());
        AstExprTable* list = expr->args.size == 1 ? expr->args.data[0]->as<AstExprTable>() : nullptr;
        if (list)
        {
            entries.clear();
            for (const AstExprTable::Item& item : list->items)
            {
                if (item.kind != AstExprTable::Item::Kind::List)
                    return {};
                entries.push_back(item.value);
            }
        }

        std::vector<AstExprCall*> bundles;
        for (AstExpr* entry : entries)
        {
            if (bundleConstructionSize(entry) != 2)
                return {};
            bundles.push_back(entry->as<AstExprCall>());
        }
        return bundles;
    }

    // Luwu collections: `OrderedMap(.(k, v), ...)` and `OrderedMap({ .(k, v), ... })` compile to `OrderedMap()` and a
    // `set` call per entry, so neither the bundles nor the list are built
    bool tryCompileOrderedMapFromBundles(AstExprCall* expr, uint8_t target)
    {
        if (options.optimizationLevel < 1)
            return false;

        std::vector<AstExprCall*> bundles = orderedMapEntryBundles(expr);
        if (bundles.empty())
            return false;

        RegScope rs(this);
        uint8_t map = allocReg(expr, 1u);
        compileExprTemp(expr->func, map);
        bytecode.emitABC(LOP_CALL, map, 1, 2);

        BytecodeBuilder::StringRef setName = sref(AstName("set"));
        int32_t setId = bytecode.addConstantString(setName);
        if (setId < 0)
            CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

        for (AstExprCall* bundle : bundles)
        {
            RegScope entryScope(this);
            uint8_t regs = allocReg(bundle, 4u);
            compileExprTempTop(bundle->args.data[0], uint8_t(regs + 2));
            compileExprTempTop(bundle->args.data[1], uint8_t(regs + 3));

            setDebugLine(bundle);
            bytecode.emitABC(LOP_NAMECALL, regs, map, uint8_t(BytecodeBuilder::getStringHash(setName)));
            bytecode.emitAux(setId);
            bytecode.emitABC(LOP_CALL, regs, 4, 1);
        }

        bytecode.emitABC(LOP_MOVE, target, map, 0);
        return true;
    }

    // Luwu collections: the builtin to try first for `x:name(...)` when `name` is a `Vec` or `VecDeque` method taking the
    // call's argument count (Luau/CollectionMethods.h), or -1
    int collectionMethodBuiltin(AstExprCall* expr)
    {
        AstExprIndexName* method = expr->func->as<AstExprIndexName>();
        if (!FFlag::DebugLuwuBuiltinClasses || !method || method->qualifiedTrait || method->selfQualified)
            return -1;

        const CollectionMethod* collectionMethod = findCollectionMethod(method->index.value);
        bool argsFit = collectionMethod && int(expr->args.size) == collectionMethod->params &&
                       (expr->args.size == 0 || !isExprMultRet(expr->args.data[expr->args.size - 1]));
        return argsFit ? collectionMethod->bfid : -1;
    }

    // Luwu Integers (rfcs/integers.md): the builtin to try first for `i:name(...)` when `name` is a bit method of integers
    // taking the call's argument count (Luau/IntegerBuiltins.h), or -1
    int integerMethodBuiltin(AstExprCall* expr)
    {
        AstExprIndexName* method = expr->func->as<AstExprIndexName>();
        if (!FFlag::DebugLuwuIntegers || !method || method->qualifiedTrait || method->selfQualified)
            return -1;

        const IntegerBitBuiltin* bits = findIntegerBitBuiltin(method->index.value);
        bool argsFit = bits && int(expr->args.size) >= bits->minArgs && int(expr->args.size) <= bits->maxArgs &&
                       (expr->args.size == 0 || !isExprMultRet(expr->args.data[expr->args.size - 1]));
        return argsFit ? bits->bfid : -1;
    }

    // `x:name(...)` as the fastcall of the builtin `bfid`, with the method call as its fallback. The builtin runs only for
    // the receivers it was made for, so anything else reaches the NAMECALL and runs its own `name`. The fastcall reads its
    // operands from the registers it names, since the receiver isn't in the call's first argument register until NAMECALL
    // has run. A `tailCall` falls back to a TAILCALL.
    void compileMethodFastcall(
        AstExprCall* expr,
        uint8_t target,
        uint8_t targetCount,
        bool targetTop,
        bool multRet,
        bool tailCall,
        uint8_t regs,
        int bfid
    )
    {
        AstExprIndexName* method = expr->func->as<AstExprIndexName>();
        LUAU_ASSERT(method && expr->args.size <= 2);

        size_t operandCount = expr->args.size + 1;
        bool secondIsConstant = operandCount == 2 && isConstant(expr->args.data[0]);
        LuauOpcode opc = fastcallOpcode(operandCount, secondIsConstant);

        uint8_t selfreg = regs;
        if (int reg = getExprLocalReg(method->expr); reg >= 0)
            selfreg = uint8_t(reg);
        else
            compileExprTempTop(method->expr, regs);

        uint32_t operands[3] = {selfreg, 0, 0};
        for (size_t i = 0; i < expr->args.size; ++i)
        {
            AstExpr* arg = expr->args.data[i];

            if (opc == LOP_FASTCALL2K)
            {
                int32_t cid = getConstantIndex(arg);
                if (cid < 0)
                    CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");
                operands[i + 1] = cid;
            }
            else if (int reg = getExprLocalReg(arg); reg >= 0)
            {
                operands[i + 1] = uint8_t(reg);
            }
            else
            {
                operands[i + 1] = uint8_t(regs + 2 + i);
                compileExprTempTop(arg, uint8_t(operands[i + 1]));
            }
        }

        if (bytecode.needsDebugRemarks())
            bytecode.addDebugRemark("builtin method %s/%d", method->index.value, int(operandCount));

        if (tailCall)
            closeLocals(0);

        size_t fastcallLabel = bytecode.emitLabel();
        emitFastcallN(opc, bfid, operands);

        // the fallback: the arguments where CALL expects them after the receiver, then the method lookup
        for (size_t i = 0; i < expr->args.size; ++i)
        {
            uint8_t argReg = uint8_t(regs + 2 + i);

            if (opc == LOP_FASTCALL2K)
                emitLoadK(argReg, operands[i + 1]);
            else if (operands[i + 1] != argReg)
                bytecode.emitABC(LOP_MOVE, argReg, uint8_t(operands[i + 1]), 0);
        }

        emitNamecall(method, regs, selfreg);

        size_t callLabel = bytecode.emitLabel();
        if (!bytecode.patchSkipC(fastcallLabel, callLabel))
            CompileError::raise(expr->func->location, "Exceeded jump distance limit; simplify the code to compile");

        if (tailCall)
        {
            // A fastcall that succeeds skips the TAILCALL and returns its results
            bytecode.emitABC(LOP_TAILCALL, regs, uint8_t(operandCount + 1), 0);
            bytecode.emitABC(LOP_RETURN, regs, 0, 0);
            tailCallEmitted = true;
            return;
        }

        bytecode.emitABC(LOP_CALL, regs, uint8_t(operandCount + 1), multRet ? 0 : uint8_t(targetCount + 1));

        if (!targetTop)
        {
            for (size_t i = 0; i < targetCount; ++i)
                bytecode.emitABC(LOP_MOVE, uint8_t(target + i), uint8_t(regs + i), 0);
        }
    }

    // Luwu: with `tailCall`, a call that isn't inlined or answered by a builtin compiles to a TAILCALL and its RETURN, and
    // sets `tailCallEmitted`. After any other call the caller has to return the results at `target`.
    void compileExprCall(AstExprCall* expr, uint8_t target, uint8_t targetCount, bool targetTop = false, bool multRet = false, bool tailCall = false)
    {
        LUAU_ASSERT(targetCount < 255);
        LUAU_ASSERT(!targetTop || unsigned(target + targetCount) == regTop);

        setDebugLine(expr); // normally compileExpr sets up line info, but compileExprCall can be called directly

        if (!expr->self)
        {
            if (AstExprGlobal* g = expr->func->as<AstExprGlobal>(); g && g->name == "require")
                hasRequire = true;
        }

        if (isCallStackRead(expr))
            readsCallStack = true;

        // Luwu String Extensions (rfcs/string-extensions.md): a method call on a proven string compiles exactly as its
        // function form
        if (FFlag::LuwuStringExtensions && expr->self && options.optimizationLevel >= 1)
        {
            if (AstExprCall* functionForm = stringMethodAsFunctionCall(expr))
                return compileExprCall(functionForm, target, targetCount, targetTop, multRet);
        }

        // Luwu try expressions: a result kept in registers answers its own `ok`, `err` and `expect`, always with one value
        AstExprLocal* resultLocal = nullptr;
        AstExprIndexName* resultMethod = tryResultMethodCall(expr, resultLocal);
        if (resultMethod && tryResultLocals.contains(resultLocal->local))
        {
            LUAU_ASSERT(!multRet);
            RegScope rs(this);

            uint8_t value = targetCount > 0 ? target : allocReg(expr, 1u);
            compileTryResultMethod(expr, resultMethod, getLocalReg(resultLocal->local), value);
            for (unsigned i = 1; i < targetCount; ++i)
                bytecode.emitABC(LOP_LOADNIL, uint8_t(target + i), 0, 0);
            return;
        }

        if (std::optional<bool> testsOk = tryResultVariantTest(expr, resultLocal); testsOk && tryResultLocals.contains(resultLocal->local))
        {
            LUAU_ASSERT(!multRet);
            if (targetCount == 0)
                return;

            compileTryResultVariantTest(*testsOk, getLocalReg(resultLocal->local), target);
            for (unsigned i = 1; i < targetCount; ++i)
                bytecode.emitABC(LOP_LOADNIL, uint8_t(target + i), 0, 0);
            return;
        }

        if (AstStatClass* const* wrapped = valueTags.wrapped.find(expr); wrapped && !multRet && tryCompileTagWrapCall(expr, *wrapped, target, targetCount))
            return;

        if (valueTags.direct.contains(expr))
        {
            LUAU_ASSERT(!multRet);
            compileTagCall(expr, target, targetCount);
            return;
        }

        // try inlining the function
        if (options.optimizationLevel >= 2 && !expr->self)
        {
            AstExprFunction* func = getFunctionExpr(expr->func);
            Function* fi = func ? functions.find(func) : nullptr;

            if (fi && fi->canInline &&
                tryCompileInlinedCall(
                    expr,
                    func,
                    target,
                    targetCount,
                    multRet,
                    FInt::LuauCompileInlineThreshold,
                    FInt::LuauCompileInlineThresholdMaxBoost,
                    FInt::LuauCompileInlineDepth
                ))
                return;

            // add a debug remark for cases when we didn't even call tryCompileInlinedCall
            if (func && !(fi && fi->canInline) && !remarkNoinline(func))
            {
                refuseEncouragedInline(expr, func, whyNeverInlined(func, fi != nullptr));

                if (func->vararg)
                    bytecode.addDebugRemark("inlining failed: function is variadic");
                else if (!fi)
                    bytecode.addDebugRemark("inlining failed: can't inline recursive calls");
                else if (getfenvUsed || setfenvUsed)
                    bytecode.addDebugRemark("inlining failed: module uses getfenv/setfenv");
                else
                    remarkCallStackRead(func);
            }
        }

        // Luwu Classes (rfcs/classes): construct instances of a statically known class inline
        if (FFlag::LuwuClasses && !expr->self && !multRet && targetCount == 1)
        {
            if (tryCompileNewObject(expr, target))
                return;
        }

        if (!expr->self && !multRet && targetCount == 1 && tryCompileOrderedMapFromBundles(expr, target))
            return;

        // Luwu Classes (rfcs/classes): inline `Cls.f(...)` calls of a class's static functions (see tryResolveStaticCall)
        if (options.optimizationLevel >= 2 && !expr->self && FFlag::LuwuClasses)
        {
            if (AstExprFunction* sfunc = tryResolveStaticCall(expr))
            {
                Function* fi = functions.find(sfunc);

                if (!(fi && fi->canInline))
                {
                    remarkNoinline(sfunc);
                    refuseEncouragedInline(expr, sfunc, whyNeverInlined(sfunc, fi != nullptr));
                    remarkCallStackRead(sfunc);
                }

                if (fi && fi->canInline &&
                    tryCompileInlinedCall(
                        expr,
                        sfunc,
                        target,
                        targetCount,
                        multRet,
                        FInt::LuauCompileInlineThreshold,
                        FInt::LuauCompileInlineThresholdMaxBoost,
                        FInt::LuauCompileInlineDepth
                    ))
                    return;
            }
        }

        // Luwu Classes (rfcs/classes): inline `obj:method()` calls whose receiver class is
        // statically known and whose body can be inlined here (see tryResolveMethodCall).
        if (options.optimizationLevel >= 2 && expr->self && FFlag::LuwuClasses)
        {
            bool trusted = false;
            if (AstExprFunction* mfunc = tryResolveMethodCall(expr, trusted))
            {
                Function* fi = functions.find(mfunc);
                AstExprIndexName* idx = expr->func->as<AstExprIndexName>();

                if (!(fi && fi->canInline))
                {
                    refuseEncouragedInline(expr, mfunc, whyNeverInlined(mfunc, fi != nullptr));
                    remarkCallStackRead(mfunc);
                }

                if (fi && fi->canInline && idx &&
                    tryCompileInlinedCall(
                        expr,
                        mfunc,
                        target,
                        targetCount,
                        multRet,
                        FInt::LuauCompileInlineThreshold,
                        FInt::LuauCompileInlineThresholdMaxBoost,
                        FInt::LuauCompileInlineDepth,
                        /* selfExpr= */ idx->expr,
                        /* receiverKnownBy= */ trusted ? "trusted" : "proven"
                    ))
                    return;

                if (fi && !fi->canInline)
                    remarkNoinline(mfunc);
            }
        }

        RegScope rs(this);

        unsigned int regCount = std::max(unsigned(1 + expr->self + expr->args.size), unsigned(targetCount));

        // Optimization: if target points to the top of the stack, we can start the call at oldTop - 1 and won't need MOVE at the end
        uint8_t regs = targetTop ? allocReg(expr, regCount - targetCount) - targetCount : allocReg(expr, regCount);

        uint8_t selfreg = 0;

        int bfid = -1;

        if (options.optimizationLevel >= 1 && !expr->self)
        {
            if (const int* id = builtins.find(expr); id && *id != LBF_NONE)
                bfid = *id;
        }

        // Luwu String Extensions (rfcs/string-extensions.md): a method call that may be on a string tries the string
        // builtin first (see compileStringMethodFastcall)
        if (FFlag::LuwuStringExtensions && options.optimizationLevel >= 1 && expr->self)
        {
            bool argsFit = expr->args.size <= 2 && (expr->args.size == 0 || !isExprMultRet(expr->args.data[expr->args.size - 1]));

            if (int methodBfid = stringMethodBuiltin(expr); methodBfid >= 0 && argsFit)
                return compileStringMethodFastcall(expr, target, targetCount, targetTop, multRet, tailCall, regs, methodBfid);
        }

        // Luwu collections: a method call that may be on a `Vec` or `VecDeque` tries its builtin first
        if (options.optimizationLevel >= 1 && expr->self)
        {
            if (int methodBfid = collectionMethodBuiltin(expr); methodBfid >= 0)
                return compileMethodFastcall(expr, target, targetCount, targetTop, multRet, tailCall, regs, methodBfid);
            if (int methodBfid = integerMethodBuiltin(expr); methodBfid >= 0)
                return compileMethodFastcall(expr, target, targetCount, targetTop, multRet, tailCall && multRet, regs, methodBfid);
        }

        // A tail call to a builtin saves no stack frame. An ordinary call tells native code how many results to expect.
        if (bfid >= 0 && !multRet)
            tailCall = false;

        if (bfid >= 0 && bytecode.needsDebugRemarks())
        {
            Builtin builtin = getBuiltin(expr->func, globals, variables);
            bool lastMult = expr->args.size > 0 && isExprMultRet(expr->args.data[expr->args.size - 1]);

            if (builtin.object.value)
                bytecode.addDebugRemark("builtin %s.%s/%d%s", builtin.object.value, builtin.method.value, int(expr->args.size), lastMult ? "+" : "");
            else if (builtin.method.value)
                bytecode.addDebugRemark("builtin %s/%d%s", builtin.method.value, int(expr->args.size), lastMult ? "+" : "");
        }

        if (bfid == LBF_SELECT_VARARG)
        {
            // Optimization: compile select(_, ...) as FASTCALL1; the builtin will read variadic arguments directly
            // note: for now we restrict this to single-return expressions since our runtime code doesn't deal with general cases
            if (multRet == false && targetCount == 1)
                return compileExprSelectVararg(expr, target, targetCount, targetTop, multRet, regs);
            else
                bfid = -1;
        }

        // Optimization: for bit32.extract with constant in-range f/w we compile using FASTCALL2K and a special builtin
        if (bfid == LBF_BIT32_EXTRACT && expr->args.size == 3 && isConstant(expr->args.data[1]) && isConstant(expr->args.data[2]))
        {
            Constant fc = getConstant(expr->args.data[1]);
            Constant wc = getConstant(expr->args.data[2]);

            // Luwu: converting NaN or a number outside int's range is undefined behavior, and such a field is never in range
            bool fnumber = fc.type == Constant::Type_Number && fc.valueNumber >= -2147483648.0 && fc.valueNumber < 2147483648.0;
            bool wnumber = wc.type == Constant::Type_Number && wc.valueNumber >= -2147483648.0 && wc.valueNumber < 2147483648.0;
            int fi = fnumber ? int(fc.valueNumber) : -1;
            int wi = wnumber ? int(wc.valueNumber) : -1;

            if (fi >= 0 && wi > 0 && wi <= 32 - fi)
            {
                int fwp = fi | ((wi - 1) << 5);
                int32_t cid = bytecode.addConstantNumber(fwp);
                if (cid < 0)
                    CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

                return compileExprFastcallN(expr, target, targetCount, targetTop, multRet, regs, LBF_BIT32_EXTRACTK, cid, tailCall);
            }
        }

        unsigned maxFastcallArgs = 2;

        // Fastcall with 3 arguments is only used if it can help save one or more move instructions
        if (bfid >= 0 && expr->args.size == 3)
        {
            for (size_t i = 0; i < expr->args.size; ++i)
            {
                if (int reg = getExprLocalReg(expr->args.data[i]); reg >= 0)
                {
                    maxFastcallArgs = 3;
                    break;
                }
            }
        }

        // Optimization: for 1/2/3 argument fast calls use specialized opcodes
        if (bfid >= 0 && expr->args.size >= 1 && expr->args.size <= maxFastcallArgs)
        {
            if (!isExprMultRet(expr->args.data[expr->args.size - 1]))
            {
                return compileExprFastcallN(expr, target, targetCount, targetTop, multRet, regs, bfid, -1, tailCall);
            }
            else if (options.optimizationLevel >= 2)
            {
                // when a builtin is none-safe with matching arity, even if the last expression returns 0 or >1 arguments,
                // we can rely on the behavior of the function being the same (none-safe means nil and none are interchangeable)
                BuiltinInfo info = getBuiltinInfo(bfid);
                if (int(expr->args.size) == info.params && (info.flags & BuiltinInfo::Flag_NoneSafe) != 0)
                    return compileExprFastcallN(expr, target, targetCount, targetTop, multRet, regs, bfid, -1, tailCall);
            }
        }

        if (expr->self)
        {
            AstExprIndexName* fi = expr->func->as<AstExprIndexName>();
            LUAU_ASSERT(fi);

            // Optimization: use local register directly in NAMECALL if possible
            if (int reg = getExprLocalReg(fi->expr); reg >= 0)
            {
                selfreg = uint8_t(reg);
            }
            else if (fi->qualifiedTrait)
            {
                // Luwu Traits (rfcs/classes/traits.md): GETQUALIFIED reads the trait from `regs`, so the receiver goes
                // where the call takes it
                selfreg = uint8_t(regs + 1);
                compileExprTempTop(fi->expr, selfreg);
            }
            else
            {
                // Note: to be able to compile very deeply nested self call chains (obj:method1():method2():...), we need to be able to do this in
                // finite stack space NAMECALL will happily move object from regs to regs+1 but we need to compute it into regs so that
                // compileExprTempTop doesn't increase stack usage for every recursive call
                selfreg = regs;

                compileExprTempTop(fi->expr, selfreg);
                nameFoldedReceiver(fi->expr);
            }

            // Luwu Traits (rfcs/classes/traits.md): the trait of `obj:Trait:name(...)` goes in the function's register
            if (fi->selfQualified)
                bytecode.emitABC(LOP_MOVE, regs, selfreg, 0);
            else if (fi->qualifiedTrait)
                compileExprTemp(fi->qualifiedTrait, regs);
        }
        else if (bfid < 0)
        {
            compileExprTempTop(expr->func, regs);
            nameFoldedReceiver(expr->func);
        }

        bool multCall = false;

        for (size_t i = 0; i < expr->args.size; ++i)
            if (i + 1 == expr->args.size)
                multCall = compileExprTempMultRet(expr->args.data[i], uint8_t(regs + 1 + expr->self + i), MultRetUse::Argument);
            else
                compileExprTempTop(expr->args.data[i], uint8_t(regs + 1 + expr->self + i));

        setDebugLineEnd(expr->func);

        if (tailCall)
            closeLocals(0);

        if (expr->self)
        {
            AstExprIndexName* fi = expr->func->as<AstExprIndexName>();
            LUAU_ASSERT(fi);

            if (fi->qualifiedTrait)
            {
                // Luwu Traits (rfcs/classes/traits.md): `obj:Trait:name(...)`; the trait is in `regs`
                setDebugLine(fi->indexLocation);

                int32_t cid = bytecode.addConstantString(sref(fi->index));
                if (cid < 0)
                    CompileError::raise(fi->location, "Exceeded constant limit; simplify the code to compile");

                bytecode.emitABC(LOP_GETQUALIFIED, regs, selfreg, regs);
                bytecode.emitAux(cid);

                if (selfreg != regs + 1)
                    bytecode.emitABC(LOP_MOVE, uint8_t(regs + 1), selfreg, 0);
            }
            else
            {
                emitNamecall(fi, regs, selfreg);

                hintTemporaryExprRegType(fi->expr, selfreg, LBC_TYPE_TABLE, /* instLength */ 2);
            }
        }
        else if (bfid >= 0)
        {
            size_t fastcallLabel = bytecode.emitLabel();
            bytecode.emitABC(LOP_FASTCALL, uint8_t(bfid), 0, 0);

            // note, these instructions are normally not executed and are used as a fallback for FASTCALL
            // we can't use TempTop variant here because we need to make sure the arguments we already computed aren't overwritten
            compileExprTemp(expr->func, regs);

            size_t callLabel = bytecode.emitLabel();

            // FASTCALL will skip over the instructions needed to compute function and jump over CALL which must immediately follow the instruction
            // sequence after FASTCALL
            if (!bytecode.patchSkipC(fastcallLabel, callLabel))
                CompileError::raise(expr->func->location, "Exceeded jump distance limit; simplify the code to compile");
        }

        if (tailCall)
        {
            bytecode.emitABC(LOP_TAILCALL, regs, multCall ? 0 : uint8_t(expr->self + expr->args.size + 1), 0);
            bytecode.emitABC(LOP_RETURN, regs, 0, 0);
            tailCallEmitted = true;
        }
        else
        {
            // Without deoptimization we cannot break VARARG sequences.
            // So VARARG producer or consumer cannot be inlined, because it creates a diamond(with slow path).
            // Luwu: calls are inlined at runtime only in code compiled at -O2. Upstream does it at every level.
            bool canInline = options.optimizationLevel >= 2 && currentFunction->functionDepth != 0 && !multCall && !multRet;
            if (bfid < 0 && canInline)
            {
                uint32_t fbSlot = bytecode.addCallTargetSlot(uint32_t(bytecode.getInstructionCount()));
                bytecode.emitABC(LOP_CALLFB, regs, multCall ? 0 : uint8_t(expr->self + expr->args.size + 1), multRet ? 0 : uint8_t(targetCount + 1));
                bytecode.emitAux(fbSlot);
            }
            else
            {
                bytecode.emitABC(LOP_CALL, regs, multCall ? 0 : uint8_t(expr->self + expr->args.size + 1), multRet ? 0 : uint8_t(targetCount + 1));
            }
        }

        // if we didn't output results directly to target, we need to move them
        if (!targetTop && !tailCall)
        {
            for (size_t i = 0; i < targetCount; ++i)
                bytecode.emitABC(LOP_MOVE, uint8_t(target + i), uint8_t(regs + i), 0);
        }
    }

    // Whether `func` can capture `uv` by value: nothing writes `uv` after the closure is made. A hoisted
    // class local is only safe to treat as immutable once its own class's real write has already been
    // compiled (see classLocalFinalized's declaration) -- otherwise an earlier class's forward reference
    // to it would capture the LOADNIL hoisting placeholder instead of the real class value. The same goes
    // for a final binding read by a function above its declaration (rfcs/final-bindings.md).
    bool isImmutableCapture(AstLocal* uv, AstExprFunction* func)
    {
        const Variable* v = variables.find(uv);
        if (v && v->written)
            return false;

        // A class's copy of a trait function is created in the class but is located in the trait above it
        if (const bool* finalized = classLocalFinalized.find(uv))
            return *finalized;

        return !uv->mayBeNilAt(func->location);
    }

    bool shouldShareClosure(AstExprFunction* func)
    {
        const Function* f = functions.find(func);
        if (!f)
            return false;

        for (AstLocal* uv : f->upvals)
        {
            Variable* ul = variables.find(uv);

            if (!ul)
                return false;

            if (!isImmutableCapture(uv, func))
                return false;

            // it's technically safe to share closures whenever all upvalues are immutable
            // this is because of a runtime equality check in DUPCLOSURE.
            // however, this results in frequent de-optimization and increases the set of reachable objects, making some temporary objects permanent
            // instead we apply a heuristic: we share closures if they refer to top-level upvalues, or closures that refer to top-level upvalues
            // this will only de-optimize (outside of fenv changes) if top level code is executed twice with different results.
            if (uv->functionDepth != 0 || uv->loopDepth != 0)
            {
                AstExprFunction* uf = ul->init ? ul->init->as<AstExprFunction>() : nullptr;
                if (!uf)
                    return false;

                if (uf != func && !shouldShareClosure(uf))
                    return false;
            }
        }

        return true;
    }

    // Luwu: returns the closure's index in closureEdges
    size_t compileExprFunction(AstExprFunction* expr, uint8_t target)
    {
        RegScope rs(this);

        if (activeFunctionCopies)
            if (AstExprFunction* const* copy = activeFunctionCopies->find(expr))
                expr = *copy;

        const Function* f = functions.find(expr);
        LUAU_ASSERT(f);

        // when the closure has upvalues we'll use this to create the closure at runtime
        // when the closure has no upvalues, we use constant closures that technically don't rely on the child function list
        // however, it's still important to add the child function because debugger relies on the function hierarchy when setting breakpoints
        int16_t pid = bytecode.addChildFunction(f->id);
        if (pid < 0)
            CompileError::raise(expr->location, "Exceeded closure limit; simplify the code to compile");

        // we use a scratch vector to reduce allocations; this is safe since compileExprFunction is not reentrant
        captures.clear();
        captures.reserve(f->upvals.size());

        for (AstLocal* uv : f->upvals)
        {
            LUAU_ASSERT(uv->functionDepth < expr->functionDepth);

            if (int reg = getLocalReg(uv); reg >= 0)
            {
                // note: we can't check if uv is an upvalue in the current frame because inlining can migrate from upvalues to locals
                bool immutable = isImmutableCapture(uv, expr);

                // getUpval can't take classLocalFinalized into account, because nested function bodies
                // are compiled before any class is finalized (see getUpval's comment). So this is the only
                // place that recognizes a REF capture of a class local that isn't finalized yet, or of a final
                // binding declared below. Mark the local captured so closeLocals still emits CLOSEUPVALS for it.
                if (!immutable)
                    locals[uv].captured = true;

                captures.push_back({immutable ? LCT_VAL : LCT_REF, uint8_t(reg)});
            }
            else if (const Constant* uc = locstants.find(uv); uc && uc->type != Constant::Type_Unknown && !uv->mayBeNilAt(expr->location))
            {
                // inlining can result in an upvalue capture of a constant, in which case we can't capture without a temporary register
                uint8_t reg = allocReg(expr, 1u);
                compileExprConstant(expr, uc, reg);

                captures.push_back({LCT_VAL, reg});
            }
            else
            {
                LUAU_ASSERT(uv->functionDepth < expr->functionDepth - 1);

                // get upvalue from parent frame
                // note: this will add uv to the current upvalue list if necessary
                uint8_t uid = getUpval(uv);

                captures.push_back({LCT_UPVAL, uid});
            }
        }

        // Optimization: when closure has no upvalues, or upvalues are safe to share, instead of allocating it every time we can share closure
        // objects (this breaks assumptions about function identity which can lead to setfenv not working as expected, so we disable this when it
        // is used)
        int16_t shared = -1;

        if (options.optimizationLevel >= 1 && shouldShareClosure(expr) && !setfenvUsed)
        {
            int32_t cid = bytecode.addConstantClosure(f->id);

            if (cid >= 0 && cid < 32768)
                shared = int16_t(cid);
        }

        if (shared < 0)
            bytecode.addDebugRemark("allocation: closure with %d upvalues", int(captures.size()));

        if (shared >= 0)
            bytecode.emitAD(LOP_DUPCLOSURE, target, shared);
        else
            bytecode.emitAD(LOP_NEWCLOSURE, target, pid);

        for (const Capture& c : captures)
        {
            bytecode.emitABC(LOP_CAPTURE, uint8_t(c.type), c.data, 0);
        }

        closureEdges.push_back({currentFunctionId, expr, true});
        return closureEdges.size() - 1;
    }

    // Luwu Traits (rfcs/classes/traits.md): if `expr` (an `implements` or `needs` entry) names a trait declared earlier
    // in this file, returns that trait's declaration; otherwise nullptr. Trait names parse as globals but compile to
    // reads of the declaration's const binding (DeclarationBindings). A name bound to the trait always evaluates to it.
    AstStatClass* sameFileTrait(AstExpr* expr)
    {
        AstStatClass* trait = declarationOf(expr);
        return trait && traitsDeclaredSoFar.contains(trait) ? trait : nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): the same-file traits `cls` implements, in the order luaR_collecttraits
    // attaches them at runtime: the traits in `cls`'s `implements` list first, then the traits they need, breadth
    // first, without duplicates.
    // - A needed trait with parameters is skipped: only the class's own `implements` entry can pass its arguments.
    // - Traits from other modules are skipped. The compiler can't see which traits those need. `complete` is false then.
    //   It's also false for a trait listed twice. The runtime refuses that.
    std::vector<AstStatClass*> sameFileTraits(AstStatClass* cls, bool& complete)
    {
        std::vector<AstStatClass*> traits;
        DenseHashSet<AstStatClass*> seen{nullptr};
        complete = true;

        for (const AstClassTraitRef& ref : cls->implements)
        {
            AstStatClass* trait = sameFileTrait(ref.trait);
            complete &= trait && !seen.contains(trait);

            if (trait && !seen.contains(trait))
            {
                seen.insert(trait);
                traits.push_back(trait);
            }
        }

        for (size_t i = 0; i < traits.size(); ++i)
        {
            for (const AstClassTraitRef& ref : traits[i]->needs)
            {
                AstStatClass* needed = sameFileTrait(ref.trait);
                complete &= needed != nullptr;

                if (needed && !traitHasParameters(needed) && !seen.contains(needed))
                {
                    seen.insert(needed);
                    traits.push_back(needed);
                }
            }
        }

        return traits;
    }

    // Luwu Traits (rfcs/classes/traits.md): what the compiler knows about how `cls` initializes its trait fields when every
    // trait it gets is declared in this file, so construction can do that work inline instead of running INITTRAITS
    // (compileInlinedTraitInit). It mirrors the runtime, which builds the same layout and order at implement time.
    struct TraitInitPlan
    {
        // The traits in the order INITTRAITS runs their initializers: a trait's needed traits before it
        // (luaR_pushtraitinitorder), so an overriding trait writes a field last
        std::vector<AstStatClass*> initOrder;
        // Where each field a trait provides lives in the class's layout: the class's own slot when the class overrides
        // it, otherwise the slot luaR_implementtraits appends for it after the class's own fields
        DenseHashMap<AstName, uint32_t> fieldSlots{AstName()};
        // The fields declared more than once: by the class and a trait, or by traits that need each other
        DenseHashSet<AstName> overridden{AstName()};
        // Where each per-object scoped field of a trait lives, keyed by the trait's property: the class's own slot when the
        // class gives it a value, otherwise the unnamed slot luaR_implementtraits appends after every named field
        DenseHashMap<const AstClassProperty*, uint32_t> scopedSlots{nullptr};
    };

    // Luwu Traits (rfcs/classes/traits.md): a trait's fields in its shape's order (compileClassDeclaration):
    // the body's provided fields, then the parameters the body doesn't restate. A parameter's entry has no property.
    // An `expect` field restates a parameter too, so the parameter provides no field, as in luaR_implementtraits.
    static std::vector<std::pair<AstName, const AstClassProperty*>> traitProvidedFields(AstStatClass* trait)
    {
        std::vector<std::pair<AstName, const AstClassProperty*>> fields;

        for (const AstClassMember& member : trait->members)
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && !prop->expectLocation && isObjectField(*prop))
                fields.emplace_back(prop->name, prop);

        if (trait->primaryConstructor)
        {
            for (AstLocal* param : trait->primaryConstructor->args)
            {
                if (!classBodyDeclaresProperty(trait, param->name))
                    fields.emplace_back(param->name, nullptr);
            }
        }

        return fields;
    }

    // Luwu Traits (rfcs/classes/traits.md): a trait with parameters is only implemented when the class lists it with its
    // arguments; one that is only needed is skipped (luaR_collecttraits)
    static bool traitHasParameters(AstStatClass* trait)
    {
        return trait->primaryConstructor && trait->primaryConstructor->args.size > 0;
    }

    // Luwu Traits (rfcs/classes/traits.md): whether same-file trait `from` needs `to`, directly or through others
    bool sameFileTraitNeeds(AstStatClass* from, AstStatClass* to)
    {
        std::vector<AstStatClass*> pending{from};
        DenseHashSet<AstStatClass*> seen{nullptr};

        while (!pending.empty())
        {
            AstStatClass* trait = pending.back();
            pending.pop_back();

            if (seen.contains(trait))
                continue;

            seen.insert(trait);

            for (const AstClassTraitRef& ref : trait->needs)
            {
                AstStatClass* needed = sameFileTrait(ref.trait);
                if (needed == to)
                    return true;

                if (needed)
                    pending.push_back(needed);
            }
        }

        return false;
    }

    // Luwu Traits (rfcs/classes/traits.md): what the compiler knows of the traits of `cls`. The first call for a tag fills
    // in its entry. buildTraitFunctionCopies only does that for classes.
    const ClassTraits* traitsOf(AstStatClass* cls)
    {
        if (const ClassTraits* known = classTraits.find(cls))
            return known;

        ClassTraits known;
        known.traits = sameFileTraits(cls, known.complete);
        return &(classTraits[cls] = std::move(known));
    }

    // Luwu Traits (rfcs/classes/traits.md): the trait in `providers` that needs every other one. When they all provide a
    // member, the class gets the one from this trait (luaR_overridingtrait). The class statement raises when this is null.
    AstStatClass* overridingTrait(const std::vector<AstStatClass*>& providers)
    {
        for (AstStatClass* candidate : providers)
        {
            bool needsAll = std::all_of(
                providers.begin(),
                providers.end(),
                [&](AstStatClass* other)
                {
                    return other == candidate || sameFileTraitNeeds(candidate, other);
                }
            );

            if (needsAll)
                return candidate;
        }

        return nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): appends `trait` to `order` after the traits it needs, as luaR_pushtraitinitorder
    // does at runtime
    void appendTraitInitOrder(AstStatClass* trait, DenseHashSet<AstStatClass*>& done, std::vector<AstStatClass*>& order)
    {
        done.insert(trait);

        for (const AstClassTraitRef& ref : trait->needs)
        {
            AstStatClass* needed = sameFileTrait(ref.trait);
            bool pending = needed && !traitHasParameters(needed) && !done.contains(needed);

            if (pending)
                appendTraitInitOrder(needed, done, order);
        }

        order.push_back(trait);
    }

    // Luwu Traits (rfcs/classes/traits.md): `cls`'s TraitInitPlan, or nullptr when the compiler can't know it: a trait comes
    // from another module, or the class statement raises when it implements its traits (a trait listed twice, a field
    // provided by two traits neither of which needs the other, a field the class declares as a function).
    std::unique_ptr<TraitInitPlan> buildTraitInitPlan(AstStatClass* cls)
    {
        // The fields of the first trait here come first in an object. The fields of the next trait follow.
        std::vector<AstStatClass*> attached;
        if (cls->implements.size > 0)
        {
            const ClassTraits* known = traitsOf(cls);
            if (!known->complete)
                return nullptr;

            attached = known->traits;
        }

        auto plan = std::make_unique<TraitInitPlan>();

        // the class's own fields keep the first slots: its body's fields, then the parameters the body doesn't restate
        DenseHashSet<AstName> ownMethods{AstName()};
        uint32_t ownFields = 0;

        for (const AstClassMember& member : cls->members)
        {
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && isObjectField(*prop))
                plan->fieldSlots[prop->name] = ownFields++;
            else if (prop)
                ownMethods.insert(prop->name);
            else if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && !method->qualifiedTrait)
                ownMethods.insert(method->functionName);
        }

        if (cls->primaryConstructor)
        {
            for (AstLocal* param : cls->primaryConstructor->args)
                if (!plan->fieldSlots.contains(param->name))
                    plan->fieldSlots[param->name] = ownFields++;
        }

        // every trait that provides each field the class doesn't declare, in attach order
        std::vector<AstName> providedNames;
        DenseHashMap<AstName, std::vector<AstStatClass*>> providers{AstName()};

        for (AstStatClass* trait : attached)
        {
            for (const auto& [name, prop] : traitProvidedFields(trait))
            {
                if (ownMethods.contains(name))
                    return nullptr;

                if (plan->fieldSlots.contains(name) && !providers.contains(name))
                {
                    // the class's own field overrides it
                    plan->overridden.insert(name);
                    continue;
                }

                std::vector<AstStatClass*>& list = providers[name];
                if (list.empty())
                    providedNames.push_back(name);
                list.push_back(trait);
            }
        }

        // the provider that needs every other one places the field (luaR_overridingtrait)
        DenseHashMap<AstName, AstStatClass*> winners{AstName()};

        for (AstName name : providedNames)
        {
            const std::vector<AstStatClass*>& list = providers[name];
            AstStatClass* winner = overridingTrait(list);
            if (!winner)
                return nullptr;

            winners[name] = winner;
            if (list.size() > 1)
                plan->overridden.insert(name);
        }

        // each winner's fields are appended when the runtime reaches that trait (luaR_implementtraits), after the class's own
        // unnamed slots for its scoped values
        std::vector<std::pair<const AstClassProperty*, uint32_t>> ownScoped = classScopedValueSlots(cls);
        uint32_t nextSlot = ownFields + uint32_t(ownScoped.size());

        for (AstStatClass* trait : attached)
        {
            for (const auto& [name, prop] : traitProvidedFields(trait))
            {
                AstStatClass* const* winner = winners.find(name);
                if (winner && *winner == trait)
                    plan->fieldSlots[name] = nextSlot++;
            }
        }

        // Luwu Traits (rfcs/classes/traits.md): the per-object scoped fields, in the order luaR_implementqualified places them.
        // The class's scoped values name their traits, which have to be ones the plan knows.
        for (const auto& [value, slot] : ownScoped)
        {
            AstStatClass* trait = sameFileTrait(value->qualifiedTrait);
            const AstClassProperty* field = trait ? findScopedField(trait, value->name) : nullptr;
            bool perObject = field && isScopedPerObject(*field);
            bool known = perObject && std::find(attached.begin(), attached.end(), trait) != attached.end();
            if (!known)
                return nullptr;

            plan->scopedSlots[field] = slot;
        }

        for (AstStatClass* trait : attached)
        {
            for (const AstClassMember& member : trait->members)
            {
                const AstClassProperty* prop = member.get_if<AstClassProperty>();
                bool perObject = prop && prop->scopedLocation && isScopedPerObject(*prop);
                if (perObject && !plan->scopedSlots.contains(prop))
                    plan->scopedSlots[prop] = nextSlot++;
            }
        }

        DenseHashSet<AstStatClass*> done{nullptr};
        for (const AstClassTraitRef& ref : cls->implements)
        {
            AstStatClass* trait = sameFileTrait(ref.trait);
            if (!done.contains(trait))
                appendTraitInitOrder(trait, done, plan->initOrder);
        }

        return plan;
    }

    // Luwu Traits (rfcs/classes/traits.md): `cls`'s TraitInitPlan, computed once
    const TraitInitPlan* traitInitPlan(AstStatClass* cls)
    {
        auto it = traitInitPlans.find(cls);
        if (it == traitInitPlans.end())
            it = traitInitPlans.emplace(cls, buildTraitInitPlan(cls)).first;

        return it->second.get();
    }

    // Luwu Traits (rfcs/classes/traits.md): whether the traits' initializers can be compiled where construction runs, with
    // the same meaning they have in the trait: the rules of a primary constructor's initializers (PrimaryInitInlineCheck),
    // with the trait's parameters as the names it binds
    bool traitInitInlinable(const TraitInitPlan& plan)
    {
        AstStatClass* siteClass = lexicalClassOf(currentFunction);

        for (AstStatClass* trait : plan.initOrder)
        {
            DenseHashSet<AstLocal*> parameters{nullptr};
            if (trait->primaryConstructor)
            {
                for (AstLocal* param : trait->primaryConstructor->args)
                    parameters.insert(param);
            }

            auto movable = [&](AstExpr* expr)
            {
                return initializerMovable(trait, siteClass, expr, parameters);
            };

            if (trait->primaryConstructor)
            {
                for (AstExpr* paramDefault : trait->primaryConstructor->argsDefaults)
                    if (paramDefault && !movable(paramDefault))
                        return false;
            }

            for (const auto& [name, prop] : traitProvidedFields(trait))
                if (prop && prop->defaultValue && !movable(prop->defaultValue))
                    return false;

            for (const AstClassMember& member : trait->members)
            {
                const AstClassProperty* prop = member.get_if<AstClassProperty>();
                if (prop && isComputedScopedObjectField(*prop) && !movable(prop->defaultValue))
                    return false;
            }
        }

        return true;
    }

    // Luwu Traits (rfcs/classes/traits.md): what INITTRAITS does, compiled inline. Each trait in
    // dependency order binds its parameters to its `implements` arguments (evaluated from `argBase`, in list order) and its
    // parameter defaults, then stores its computed fields at their slots. Its constant fields are already in place from
    // allocation, except an overridden one, which is stored again so the overriding value lands last. For a class with
    // no `__init`, whose own constant defaults come only from allocation, an overriding constant is stored once more after
    // the traits, which INITTRAITS does with Class::constantoverrides.
    void compileInlinedTraitInit(AstStatClass* cls, const TraitInitPlan& plan, uint8_t objectReg, uint8_t argBase)
    {
        auto storeRegister = [&](AstName name, uint8_t reg)
        {
            const uint32_t* slot = plan.fieldSlots.find(name);
            LUAU_ASSERT(slot);

            bytecode.emitABC(LOP_SETOBJECTMEMBER, reg, objectReg, 0);
            bytecode.emitAux(*slot);
        };

        auto storeSlot = [&](uint32_t slot, AstExpr* value)
        {
            RegScope rsValue(this);
            uint8_t reg = allocReg(value, 1u);
            compileExprTemp(value, reg);

            bytecode.emitABC(LOP_SETOBJECTMEMBER, reg, objectReg, 0);
            bytecode.emitAux(slot);
        };

        auto storeField = [&](AstName name, AstExpr* value)
        {
            const uint32_t* slot = plan.fieldSlots.find(name);
            LUAU_ASSERT(slot);
            storeSlot(*slot, value);
        };

        for (AstStatClass* trait : plan.initOrder)
        {
            // the trait's own `implements` entry's arguments, if the class lists it with any
            size_t argOffset = 0;
            size_t argCount = 0;

            for (const AstClassTraitRef& ref : cls->implements)
            {
                if (sameFileTrait(ref.trait) == trait)
                {
                    argCount = ref.args.size;
                    break;
                }

                argOffset += ref.args.size;
            }

            RegScope rsTrait(this);
            size_t oldLocals = localStack.size();

            if (AstClassPrimaryConstructor* params = trait->primaryConstructor)
            {
                for (size_t i = 0; i < params->args.size; ++i)
                {
                    AstExpr* paramDefault = params->argsDefaults.data[i];
                    uint8_t reg = allocReg(trait, 1u);

                    if (i < argCount)
                    {
                        bytecode.emitABC(LOP_MOVE, reg, uint8_t(argBase + argOffset + i), 0);

                        // a nil argument still takes the parameter's default, as the copy's prologue would
                        if (paramDefault)
                            compileDefaultIfNil(paramDefault, reg);
                    }
                    else if (paramDefault)
                    {
                        compileExprTemp(paramDefault, reg);
                    }
                    else
                    {
                        bytecode.emitABC(LOP_LOADNIL, reg, 0, 0);
                    }

                    pushLocal(params->args.data[i], reg, kDefaultAllocPc);
                }
            }

            auto initField = [&](AstName name, const AstClassProperty* prop)
            {
                bool constant = prop && isTraitConstantField(*prop);
                if (constant && !plan.overridden.contains(name))
                    return;

                if (prop && prop->defaultValue)
                {
                    storeField(name, prop->defaultValue);
                    return;
                }

                // a body field without a default restates the parameter it is named after, as does a parameter's own field
                AstLocal* param = primaryConstructorParam(trait, name);
                LUAU_ASSERT(param);
                storeRegister(name, uint8_t(getLocalReg(param)));
            };

            // in `__traitinit`'s order: the body's fields with the computed per-object scoped fields among them, then the
            // parameters the body doesn't restate
            std::vector<std::pair<AstName, const AstClassProperty*>> fields = traitProvidedFields(trait);
            size_t nextField = 0;

            for (const AstClassMember& member : trait->members)
            {
                const AstClassProperty* prop = member.get_if<AstClassProperty>();
                if (prop && isComputedScopedObjectField(*prop))
                {
                    const uint32_t* slot = plan.scopedSlots.find(prop);
                    LUAU_ASSERT(slot);
                    storeSlot(*slot, prop->defaultValue);
                }
                else if (prop && nextField < fields.size() && fields[nextField].second == prop)
                {
                    initField(fields[nextField].first, prop);
                    nextField++;
                }
            }

            for (; nextField < fields.size(); nextField++)
                initField(fields[nextField].first, fields[nextField].second);

            popLocals(oldLocals);
        }

        // see above: an overriding constant of a class without `__init`
        bool ownDefaultsOnlyAtAllocation = !cls->primaryConstructor && !findClassInit(cls) && !classPodDefaultsFn.contains(cls);
        if (!ownDefaultsOnlyAtAllocation)
            return;

        for (const AstClassMember& member : cls->members)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            if (prop && isObjectField(*prop) && prop->defaultValue && plan.overridden.contains(prop->name))
                storeField(prop->name, prop->defaultValue);
        }

        // ...and so is a constant scoped value whose trait computed its own default above
        for (const auto& [value, slot] : classScopedValueSlots(cls))
        {
            const AstClassProperty* field = findScopedField(sameFileTrait(value->qualifiedTrait), value->name);
            if (isComputedScopedObjectField(*field))
                storeSlot(slot, value->defaultValue);
        }
    }

    // Luwu Traits (rfcs/classes/traits.md): the scoped field `name` of `trait`, if it declares one
    static const AstClassProperty* findScopedField(AstStatClass* trait, AstName name)
    {
        for (const AstClassMember& member : trait->members)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            if (prop && prop->scopedLocation && prop->name == name)
                return prop;
        }

        return nullptr;
    }

    // Luwu Traits (rfcs/classes/traits.md): whether constructing `cls` has no trait fields to initialize, so construction
    // can leave out INITTRAITS. That takes knowing every trait it gets (traitInitPlan): a trait from another module could
    // have anything.
    bool traitsNeedNoInit(AstStatClass* cls)
    {
        const TraitInitPlan* plan = traitInitPlan(cls);
        if (!plan)
            return false;

        return std::none_of(
            plan->initOrder.begin(),
            plan->initOrder.end(),
            [&](AstStatClass* trait)
            {
                return traitInitFn.contains(trait);
            }
        );
    }

    // Luwu Traits (rfcs/classes/traits.md): how many `implements` arguments `cls` passes, over all its entries
    static size_t implementsArgCount(AstStatClass* cls)
    {
        size_t count = 0;
        for (const AstClassTraitRef& ref : cls->implements)
            count += ref.args.size;

        return count;
    }

    // Luwu Traits (rfcs/classes/traits.md): whether compileTraitInit has nothing to emit for `cls`: no `implements`
    // argument to evaluate, and no trait field to initialize
    bool traitInitDoesNothing(AstStatClass* cls)
    {
        return implementsArgCount(cls) == 0 && traitsNeedNoInit(cls);
    }

    // Luwu Traits (rfcs/classes/traits.md): initializes the trait fields of the object in `objectReg`, an instance of
    // `cls` under construction. Evaluates every `implements` argument, one value each and in list order, then runs the
    // traits' initializers with them: inline when the compiler knows them (compileInlinedTraitInit), otherwise in a loop
    // that calls each one (INITTRAITS). Construction code calls this between allocating the object and initializing the
    // class's own fields, which come later so they can override the traits'.
    void compileTraitInit(AstStatClass* cls, uint8_t objectReg)
    {
        if (traitInitDoesNothing(cls))
            return;

        size_t argCount = implementsArgCount(cls);
        const TraitInitPlan* plan = traitInitPlan(cls);
        bool inlined = plan && traitInitInlinable(*plan);

        RegScope rs(this);

        // the loop's state: how many initializers have run, the object, then the arguments (see LOP_INITTRAITS)
        uint8_t state = inlined ? 0 : allocReg(cls, unsigned(2 + argCount));
        uint8_t argBase = inlined ? 0 : uint8_t(state + 2);

        if (inlined && argCount > 0)
            argBase = allocReg(cls, unsigned(argCount));

        size_t next = 0;
        for (const AstClassTraitRef& ref : cls->implements)
            for (AstExpr* arg : ref.args)
                compileExprTemp(arg, uint8_t(argBase + next++));

        if (inlined)
        {
            compileInlinedTraitInit(cls, *plan, objectReg, argBase);
            return;
        }

        // each initializer's call frame: the initializer, the object, then its arguments
        uint8_t frame = allocReg(cls, unsigned(2 + argCount));

        bytecode.emitABC(LOP_MOVE, uint8_t(state + 1), objectReg, 0);
        bytecode.emitAD(LOP_LOADN, state, 0);

        setDebugLine(cls);
        size_t loopLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_INITTRAITS, state, 0);
        bytecode.emitABC(LOP_CALL, frame, uint8_t(argCount + 2), 1);

        size_t backLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMPBACK, 0, 0);

        size_t exitLabel = bytecode.emitLabel();
        patchJump(cls, loopLabel, exitLabel);
        patchJump(cls, backLabel, loopLabel);
    }

    // Luwu Tags (rfcs/tags.md): makes the function computing the default of each tag that stores one. Each goes in
    // `functionsToCompile` ahead of the function that has the tag statement because inner functions are compiled first.
    template<typename Synthesis>
    void buildTagDefaults(Synthesis& synthesis, std::vector<AstExprFunction*>& functionsToCompile)
    {
        for (const ValueTags::Declaration& declaration : valueTags.declarations)
        {
            AstStatClass* decl = declaration.decl;
            if (!valueTags.storesDefault.contains(decl))
                continue;

            AstExpr* value = ValueTags::defaultOf(decl);
            AstExprFunction* fn = synthesis.buildReturningFunction(decl, value->location, {value}, decl->declaredName());
            tagDefaultFn[decl] = fn;
            tagDefaultsIn[declaration.enclosing].push_back(fn);

            // the default has the access to private members that the code around the statement has
            AstStatClass** owner = declaration.enclosing ? classLexicalOwner.find(declaration.enclosing) : nullptr;
            if (owner)
                classLexicalOwner[fn] = *owner;
        }

        if (!tagDefaultsIn.empty())
            addTagDefaultsOf(functionsToCompile);

        auto topLevel = tagDefaultsIn.find(nullptr);
        if (topLevel != tagDefaultsIn.end())
            functionsToCompile.insert(functionsToCompile.end(), topLevel->second.begin(), topLevel->second.end());
    }

    // Adds the default functions of the tags declared in each of `functions`, ahead of it
    void addTagDefaultsOf(std::vector<AstExprFunction*>& functions)
    {
        if (tagDefaultsIn.empty())
            return;

        std::vector<AstExprFunction*> result;
        result.reserve(functions.size());
        for (AstExprFunction* function : functions)
        {
            if (auto defaults = tagDefaultsIn.find(function); defaults != tagDefaultsIn.end())
                result.insert(result.end(), defaults->second.begin(), defaults->second.end());
            result.push_back(function);
        }
        functions = std::move(result);
    }

    // Luwu Traits (rfcs/classes/traits.md): makes `copy` start like `original`, a function of a class that a trait's function
    // declares: with the same `self` check, field defaults, and trait fields
    void copyMethodFacts(AstExprFunction* original, AstExprFunction* copy)
    {
        auto copyFact = [&](auto& facts)
        {
            if (const auto* found = facts.find(original))
            {
                // read before inserting, which may move the entry `found` points to
                auto fact = *found;
                facts[copy] = std::move(fact);
            }
        };

        copyFact(classMethodSelfChecks);
        copyFact(classMethodOwner);
        copyFact(classInitFieldDefaults);
        copyFact(traitInitHosts);
    }

    // Luwu Traits (rfcs/classes/traits.md): `cls`'s copy of the trait function `function`, whose name is at `nameLocation`.
    // - The copy is a second AstExprFunction over the same body. Every analysis of the body applies to it unchanged,
    //   and its line info points into the trait, where the code is written, so errors and breakpoints do too.
    // - It compiles as a method of `cls`, which is what it is at runtime: the VM stamps it with the class
    //   (luaR_addclassmember). Its `self` check is against the class, and the fields the class declares itself are at
    //   offsets the compiler knows.
    // - The functions nested in it are copied as well (see FunctionCopies). The copies go in `functionsToCompile` in
    //   the order gatherFunctionsIn gives, nested functions first.
    // - A class declared in the function isn't copied. The copies of that class's functions are still its methods.
    AstExprFunction* copyTraitFunction(
        AstStatClass* cls,
        AstExprFunction* function,
        const Location& nameLocation,
        Allocator& allocator,
        std::vector<AstExprFunction*>& functionsToCompile
    )
    {
        std::vector<AstExprFunction*> originals;
        gatherFunctionsIn(function, originals);
        addTagDefaultsOf(originals);

        functionCopySets.push_back(std::make_unique<FunctionCopies>(nullptr));
        FunctionCopies& copies = *functionCopySets.back();

        for (AstExprFunction* original : originals)
        {
            AstExprFunction* copy = allocator.alloc<AstExprFunction>(*original);
            // The copy is as deep as the methods of the class. Functions are compiled deepest first.
            copy->functionDepth = original->functionDepth - function->functionDepth + cls->name->functionDepth + 1;

            copies[original] = copy;
            functionCopiesOf[copy] = &copies;
            copiedFunctionOriginal[copy] = original;
            functionsToCompile.push_back(copy);

            AstStatClass* owner = lexicalClassOf(original);
            bool isCodeOfNestedClass = owner != lexicalClassOf(function);
            classLexicalOwner[copy] = isCodeOfNestedClass ? owner : cls;
            if (isCodeOfNestedClass)
                copyMethodFacts(original, copy);
        }

        AstExprFunction* copy = copies[function];

        if (const SelfClassCheck* check = classMethodSelfChecks.find(function))
        {
            // read before inserting, which may move the entry `check` points to
            AstName methodName = check->methodName;
            AstExpr* classExpr = allocator.alloc<AstExprLocal>(nameLocation, cls->name, /* upvalue= */ true);

            classMethodSelfChecks[copy] = SelfClassCheck{classExpr, methodName};
            classMethodOwner[copy] = cls;
        }

        return copy;
    }

    // Luwu Traits (rfcs/classes/traits.md): whether a trait's function has the statement of `decl` in it, at any depth
    bool isDeclaredInTraitFunction(AstStatClass* decl)
    {
        while (AstStatClass* owner = lexicalClassOf(bindings.enclosingFunctions[decl]))
        {
            if (owner->isTrait)
                return true;
            decl = owner;
        }

        return false;
    }

    // Luwu Classes (rfcs/classes): moves the functions that a class statement creates ahead of each function with the
    // statement in it. Those functions are:
    // - the ones the compiler adds to a class, like its constructor. A class's copy of a trait's function (FunctionCopies) can
    //   be deeper than the functions added to a class that the trait's function declares.
    // - the copies of trait functions
    // Each function in `functions` already comes after the functions written in it.
    void moveClassFunctionsUp(AstStatBlock* root, std::vector<AstExprFunction*>& functions)
    {
        DenseHashMap<AstExprFunction*, std::vector<AstStatClass*>> classesIn{nullptr};
        moduleIndex.forEachIn<AstStatClass>(
            root,
            [&](AstStatClass* decl)
            {
                if (AstExprFunction* enclosing = bindings.enclosingFunctions[decl])
                    classesIn[enclosing].push_back(decl);
            }
        );

        DenseHashMap<AstExprFunction*, AstStatClass*> addedTo{nullptr};
        for (const auto* added : {&classPrimaryInitFn, &classPodDefaultsFn, &traitInitFn, &traitNeedsFn, &classImplementsFn})
            for (const auto& [decl, function] : *added)
                addedTo[function] = decl;
        for (const auto& [decl, constructor] : classConstructors)
            addedTo[constructor.function] = decl;

        // each list is in the order of `functions`: a copy comes after the copies of the functions written in it
        std::unordered_map<AstStatClass*, std::vector<AstExprFunction*>> addedFunctions;
        std::unordered_map<const FunctionCopies*, std::vector<AstExprFunction*>> copiedTogether;
        for (AstExprFunction* function : functions)
        {
            if (AstStatClass* const* decl = addedTo.find(function))
                addedFunctions[*decl].push_back(function);
            else if (const FunctionCopies* const* copies = functionCopiesOf.find(function))
                copiedTogether[*copies].push_back(function);
        }

        std::vector<AstExprFunction*> ordered;
        ordered.reserve(functions.size());
        DenseHashSet<AstExprFunction*> visited{nullptr};

        // The recursion is a few calls deep whatever the source nests. The functions written in a class are visited innermost
        // first, and a class in a trait's function has no copies (buildTraitFunctionCopies).
        auto visit = [&](auto& visit, AstExprFunction* function) -> void
        {
            if (visited.contains(function))
                return;
            visited.insert(function);

            if (const std::vector<AstStatClass*>* found = classesIn.find(writtenFunction(function)))
            {
                for (AstStatClass* decl : *found)
                {
                    // `functions` can have the trait after the class that needs the copy
                    if (functionCopiesOf.contains(function))
                    {
                        std::vector<AstExprFunction*> written;
                        gatherFunctionsIn(decl, written);
                        for (AstExprFunction* inner : written)
                            visit(visit, inner);
                    }

                    if (const ClassTraits* known = classTraits.find(decl))
                        for (const TraitFunctionCopy& copy : known->copies)
                            for (AstExprFunction* copied : copiedTogether[functionCopiesOf[copy.function]])
                                visit(visit, copied);

                    for (AstExprFunction* added : addedFunctions[decl])
                        visit(visit, added);
                }
            }

            ordered.push_back(function);
        };

        for (AstExprFunction* function : functions)
            visit(visit, function);

        LUAU_ASSERT(ordered.size() == functions.size());
        functions = std::move(ordered);
    }

    // Luwu Traits (rfcs/classes/traits.md): for each class, creates its copy of every function it gets from a trait declared
    // earlier in this file (ClassTraits::copies). Those copies are compiled ahead of time and can run natively.
    // - Why: each class implementing a trait runs its own copy of the trait's functions, as a method of that class. Without
    //   this, the VM makes those copies at runtime (luaR_copytraitfunction), and a VM-made copy is never natively compiled.
    //   A copy made here is an ordinary proto of this module, compiled as a method of its class: `self` is checked against
    //   that class, and the class's own fields are at offsets the compiler knows.
    // - The VM still decides which member each copy becomes (LBC_NEWCLASSMEMBER_TRAITCOPY), so overriding, `final` and
    //   name clashes behave exactly as they do for a trait from another module.
    // - Copies every function with a body, including defaults the class overrides: an override can still call the trait's
    //   version with `Trait.method(self)`, and that runs the trait's code through this copy. Skips `expect` functions
    //   (no body), and `own` functions (a factory's `__create` and the `__implemented` hook among them), which belong
    //   to the trait, not the class.
    // - Skips the classes declared in a trait's function. A copy of that function would need the copies made for those classes,
    //   and a class can implement the trait it's declared in: the copy would need itself. The VM copies the traits' functions for those classes.
    // - Also copies each trait's `__traitinit`, which construction runs for every object (LOP_INITTRAITS), so the trait's
    //   fields are computed natively too.
    // Luwu Traits (rfcs/classes/traits.md): whether a trait has a member that the traits needing it get a copy of, or have to
    // define as their own (`expect trait to implement own`)
    static bool hasMembersForTraits(AstStatClass* trait)
    {
        for (const AstClassMember& member : trait->members)
        {
            const AstClassMemberModifiers& modifiers = member.modifiers();
            bool ownExpectation = modifiers.expectTarget == AstClassExpectTarget::Trait && modifiers.placement == kOwnPlacement;
            if (modifiers.placement.isPlacedOn(PlacementWord::Traits) || ownExpectation)
                return true;
        }

        return false;
    }

    // Luwu Traits (rfcs/classes/traits.md): where each trait that needs others gets its copies of their `inherit(traits)`
    // members (LBC_NEWCLASSMEMBER_RESOLVETRAITCOPIES): right after the last statement among its own and those of the
    // same-file traits it needs, directly or through others, once they all exist. A trait needing one from another
    // module, through an expression the compiler can't follow, is resolved there too, since that module's traits exist by
    // then. Traits whose needs have nothing to copy are left to resolve when first read.
    void planTraitCopyResolution(AstStatBlock* root)
    {
        DenseHashMap<AstStatClass*, size_t> position{nullptr};
        for (size_t i = 0; i < root->body.size; ++i)
            if (AstStatClass* decl = root->body.data[i]->as<AstStatClass>())
                position[decl] = i;

        for (size_t i = 0; i < root->body.size; ++i)
        {
            AstStatClass* trait = root->body.data[i]->as<AstStatClass>();
            if (!trait || !trait->isTrait || trait->needs.size == 0)
                continue;

            std::vector<AstStatClass*> closure{trait};
            DenseHashSet<AstStatClass*> seen{nullptr};
            seen.insert(trait);
            bool reachesElsewhere = false;
            bool anyCopies = false;
            AstStatClass* last = trait;

            for (size_t c = 0; c < closure.size(); ++c)
            {
                for (const AstClassTraitRef& ref : closure[c]->needs)
                {
                    AstStatClass* needed = sameFileTrait(ref.trait);
                    reachesElsewhere |= !needed;

                    if (!needed || seen.contains(needed))
                        continue;

                    seen.insert(needed);
                    closure.push_back(needed);
                    anyCopies |= hasMembersForTraits(needed);

                    const size_t* at = position.find(needed);
                    if (at && *at > *position.find(last))
                        last = needed;
                }
            }

            if (anyCopies || reachesElsewhere)
                traitCopyResolution[last].push_back(trait);
        }
    }

    // - The first `written` entries of `functionsToCompile` are the functions in the source, sorted by where they end. The
    //   copies of a class go before the first function that ends after the class. A call can only inline a function that is
    //   already compiled. `written` then counts the copies too, for the call that handles the next block.
    void buildTraitFunctionCopies(
        AstStatBlock* root,
        Allocator& allocator,
        std::vector<AstExprFunction*>& functionsToCompile,
        size_t& written
    )
    {
        std::vector<AstExprFunction*> ordered;
        ordered.reserve(functionsToCompile.size());
        size_t next = 0;

        for (AstStat* stat : root->body)
        {
            AstStatClass* decl = stat->as<AstStatClass>();

            if (!decl || decl->tagStatement.isLocal)
                continue;

            if (decl->isTrait)
            {
                traitsDeclaredSoFar.insert(decl);
                continue;
            }

            // Luwu Tags (rfcs/tags.md): a tag runs the functions written in the trait
            if (decl->implements.size == 0 || decl->isTag())
                continue;

            for (; next < written && functionsToCompile[next]->location.end <= decl->location.end; ++next)
                ordered.push_back(functionsToCompile[next]);

            ClassTraits known;
            known.traits = sameFileTraits(decl, known.complete);

            if (isDeclaredInTraitFunction(decl))
            {
                classTraits[decl] = std::move(known);
                continue;
            }

            for (AstStatClass* trait : known.traits)
            {
                for (const AstClassMember& member : trait->members)
                {
                    const AstClassMethod* method = member.get_if<AstClassMethod>();

                    // a version of a needed trait's scoped member (`function Json.detect`) is copied by the VM, which
                    // picks which trait's version a class gets
                    if (!method || method->expectLocation || method->qualifiedTrait)
                        continue;

                    // Luwu Tags (rfcs/tags.md): a class doesn't get a trait's function for tags
                    Placement placement = method->placement.forClassOf(decl->instanceWord());
                    if (placement.isTraitAlone())
                        continue;

                    AstExprFunction* copy = copyTraitFunction(decl, method->function, method->nameLocation, allocator, ordered);
                    known.copies.push_back({trait, method->functionName, copy, method->scopedLocation.has_value(), placement.isInstancesOnly()});
                }

                // the trait's initializer too, which construction runs (LOP_INITTRAITS)
                if (AstExprFunction* const* init = traitInitFn.find(trait))
                {
                    AstExprFunction* copy = copyTraitFunction(decl, *init, trait->name->location, allocator, ordered);
                    known.copies.push_back({trait, names.getOrAdd("__traitinit"), copy});
                }
            }

            classTraits[decl] = std::move(known);
        }

        // Luwu Nested Declarations (rfcs/nested-declarations.md): the variants of an enum come before it in `root`. The enum is
        // one of the traits of each variant.
        for (AstStat* stat : root->body)
            if (AstStatClass* decl = stat->as<AstStatClass>())
                if (ClassTraits* known = classTraits.find(decl))
                    known->traits = sameFileTraits(decl, known->complete);

        // the copies end before the class does, like the functions they are copied from
        written += ordered.size() - next;
        ordered.insert(ordered.end(), functionsToCompile.begin() + next, functionsToCompile.end());
        functionsToCompile = std::move(ordered);
    }

    // The LBC_CLASSMEMBER_* bits of a member's placement in `decl`.
    // Luwu Tags (rfcs/tags.md): a trait's member keeps the words for objects and for tags. A class makes objects, and
    // its member doesn't have the word for tags.
    static uint32_t placementFlags(const AstStatClass* decl, Placement placement)
    {
        if (decl->isTrait)
            return (FFlag::DebugLuwuTags ? placement : placement.without(PlacementWord::Tags)).memberFlags();

        return placement.forClassOf(decl->instanceWord()).memberFlags();
    }

    // Luwu Traits (rfcs/classes/traits.md): the placement bits of a class's or trait's function
    static uint32_t classFunctionPlacementFlags(const AstStatClass* decl, const AstClassMethod& method)
    {
        uint32_t flags = placementFlags(decl, method.placement);

        // a scoped function is placed like any other, in the trait's slot of the class
        if (method.scopedLocation && method.placement != kOwnPlacement)
            flags |= LBC_CLASSMEMBER_SCOPED;

        return flags;
    }

    // Luwu Traits (rfcs/classes/traits.md): who may provide an expected member, a LuauClassExpectTarget or 0 for anyone
    static uint8_t expectTargetOf(AstClassExpectTarget target)
    {
        switch (target)
        {
        case AstClassExpectTarget::Class:
            return LBC_EXPECTTARGET_CLASS;
        case AstClassExpectTarget::Trait:
            return LBC_EXPECTTARGET_TRAIT;
        case AstClassExpectTarget::Any:
            break;
        }

        return 0;
    }

    // Luwu Tags (rfcs/tags.md): the form of LOP_NEWCLASSMEMBER that gives a field on the class value its value. Several
    // members can share a name when different values read each one. The form says which of them this is.
    static uint8_t fieldValueForm(Placement placement)
    {
        if (!placement.isInstancesOnly())
            return LBC_NEWCLASSMEMBER_FIELD;
        return placement.isPlacedOn(PlacementWord::Objects) ? LBC_NEWCLASSMEMBER_OBJECTSFIELD : LBC_NEWCLASSMEMBER_TAGSFIELD;
    }

    // Luwu Traits (rfcs/classes/traits.md): the bits of a field on the class value
    static uint32_t classFieldFlags(AstStatClass* decl, const AstClassProperty& prop)
    {
        uint32_t flags = LBC_CLASSMEMBER_FIELD | placementFlags(decl, prop.placement);
        if (prop.scopedLocation)
            flags |= LBC_CLASSMEMBER_SCOPED;
        if (prop.visibility == AstClassMemberVisibility::Private)
            flags |= LBC_CLASSMEMBER_PRIVATE;
        if (prop.isConst)
            flags |= LBC_CLASSMEMBER_CONST;
        if (prop.defaultValue)
            flags |= LBC_CLASSMEMBER_HASDEFAULT;
        if (prop.expectLocation)
            flags |= LBC_CLASSMEMBER_EXPECTED;
        if (decl->isTrait && prop.finalLocation)
            flags |= LBC_CLASSMEMBER_FINAL | LBC_CLASSMEMBER_CONST;
        return flags;
    }

    // Luwu Traits (rfcs/classes/traits.md): resolves the traits whose last needed trait `decl` is (planTraitCopyResolution)
    void compileTraitCopyResolution(AstStatClass* decl)
    {
        const std::vector<AstStatClass*>* traits = traitCopyResolution.find(decl);
        if (!traits)
            return;

        for (AstStatClass* trait : *traits)
        {
            int reg = getLocalReg(trait->name);
            LUAU_ASSERT(reg >= 0);

            bytecode.emitABC(LOP_NEWCLASSMEMBER, uint8_t(reg), LBC_NEWCLASSMEMBER_RESOLVETRAITCOPIES, uint8_t(reg));
            bytecode.emitAux(0);
        }
    }

    // Luwu Traits (rfcs/classes/traits.md): implements the traits `decl` lists on the class or tag in `target`. The traits go
    // in consecutive registers, followed by how many arguments each entry passes (see LBC_NEWCLASSMEMBER_IMPLEMENTS).
    void emitImplements(AstStatClass* decl, uint8_t target)
    {
        size_t count = decl->implements.size;
        if (count == 0)
            return;

        // each entry takes two registers (the trait and its argument count), and the parser doesn't limit the list
        bool hasDeclaration = decl->hasTagBody() && declaresNewTag(decl);
        if (count * 2 + hasDeclaration > kMaxRegisterCount)
            CompileError::raise(decl->location, "Class '%s' implements more than %d traits", decl->name->name.value, int(kMaxRegisterCount / 2));

        RegScope rs(this);
        uint8_t traitRegs = allocReg(decl, unsigned(count * 2 + hasDeclaration));

        for (size_t i = 0; i < count; ++i)
        {
            AstExpr* trait = decl->implements.data[i].trait;
            if (const AstStatClass* outer = enclosingClassNamed(trait, decl))
            {
                compileClassLocal(outer->name, uint8_t(traitRegs + i));
            }
            else
                compileExprTemp(trait, uint8_t(traitRegs + i));
        }

        for (size_t i = 0; i < count; ++i)
            bytecode.emitAD(LOP_LOADN, uint8_t(traitRegs + count + i), int16_t(decl->implements.data[i].args.size));
        if (hasDeclaration)
            emitLoadK(uint8_t(traitRegs + count * 2), addTagConstant(decl));

        bytecode.emitABC(LOP_NEWCLASSMEMBER, target, LBC_NEWCLASSMEMBER_IMPLEMENTS, traitRegs);
        uint32_t variant = decl->isTag() && decl->variantOf ? LBC_IMPLEMENTS_TAGVARIANT : 0;
        uint32_t body = decl->hasTagBody() ? LBC_IMPLEMENTS_TAGBODY : 0;
        uint32_t declaration = hasDeclaration ? LBC_IMPLEMENTS_TAGDECLARATION : 0;
        bytecode.emitAux(uint32_t(count) | variant | body | declaration);
    }

    // Luwu Traits (rfcs/classes/traits.md): runs the `__implemented` hooks of the traits emitImplements gave `target`
    void emitImplementedHooks(AstStatClass* decl, uint8_t target)
    {
        if (decl->implements.size == 0)
            return;

        bytecode.emitABC(LOP_NEWCLASSMEMBER, target, LBC_NEWCLASSMEMBER_IMPLEMENTED, target);
        bytecode.emitAux(0);
    }

    // Luwu Tags (rfcs/tags.md): declares the tag `decl` in `reg`, the register of its local
    void compileTagDeclaration(AstStatClass* decl, uint8_t reg)
    {
        bool declaresNew = declaresNewTag(decl);
        // The traits of a local tag go on the constant tag that each new tag is copied from. Only the first run has to set the
        // traits. Each run makes another trait from a `with` body, and the new tag implements that one.
        bool traitsOnConstant = decl->tagStatement.isLocal && !decl->hasTagBody();

        if (!declaresNew || (traitsOnConstant && decl->implements.size > 0))
            emitLoadK(reg, addTagConstant(decl));
        if (traitsOnConstant)
            emitImplements(decl, reg);
        emitDeclareTag(decl, reg, declaresNew);
        if (!traitsOnConstant)
            emitImplements(decl, reg);
        classLocalFinalized[decl->name] = true;
        emitImplementedHooks(decl, reg);
    }

    void compileClassDeclaration(AstStatClass* decl)
    {
        LUAU_ASSERT(FFlag::LuwuClasses);

        // CLI-194693: We probably need to add something here to prevent:
        //
        //  class Foobar
        //      public foobar
        //      function foobar() end
        //  end
        //
        // ... properties and methods need to share a namespace.
        //
        // Luwu Classes (rfcs/classes): upstream still has this TODO; Luwu's parser reports a member that
        // reuses another member's name, so it cannot reach the compiler.

        int destReg = getLocalReg(decl->name);
        LUAU_ASSERT(destReg >= 0);
        uint8_t dest = uint8_t(destReg);

        if (FFlag::LuauExportValueSyntax && decl->exported)
        {
            // we want to eagerly insert into the exported classes map, as the class may be referenced by one of its methods
            ensureExportTable(decl);
            exportedClasses.emplace_back(decl->name, dest);
        }

        RegScope _(this);

        // Luwu Tags (rfcs/tags.md): a tag has no class to build. It's a constant the loader registers.
        if (decl->isTag())
        {
            compileTagDeclaration(decl, dest);
            return;
        }

        bytecode.emitAD(LOP_LOADKX, dest, 0);

        // The class's real write has now been emitted (in program order); any closure compiled
        // from here on (this class's methods, or a later class's) can safely capture this
        // local immutably. See classLocalFinalized's declaration.
        classLocalFinalized[decl->name] = true;

        // We want to load the class constant up front, but in order to load
        // the class constant we need to build it first. To avoid a second
        // pass, we start by emitting the LOADKX bytecode and a dummy
        // constant (0xDEADBEEF), which we will patch later once we
        // have added the class constant to the constant table.
        size_t auxOffset = bytecode.emitLabel();
        bytecode.emitAux(0xDEADBEEF);

        if (decl->isNewEachRun())
        {
            declaresClass = true;
            bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, LBC_NEWCLASSMEMBER_NEWCLASS, dest);
            bytecode.emitAux(0);
        }

        BytecodeBuilder::ClassShape shape;
        // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class's name is the one written after `class`,
        // `Node` for `List.Node`. `class.parent` finds the class it's in.
        shape.className = bytecode.addConstantString(sref(names.getOrAdd(decl->declaredName())));
        checkConstant(shape.className, decl->name->location);
        shape.isTrait = decl->isTrait;
        shape.implementsTraits = decl->implements.size > 0;
        // Luwu Enums (rfcs/nested-declarations.md): the parser put a variant's trait first in its list
        shape.isEnum = decl->isEnum;
        shape.isVariant = decl->variantOf != nullptr;
        shape.isInLoop = decl->name->loopDepth > 0;
        shape.isTagBody = decl->tagStatement.isBody;
        shape.line = int(decl->name->location.begin.line) + 1;

        // non-null when this class's field defaults are all compile-time constants (see below)
        const std::vector<AstExpr*>* podConstDefaults = classPodConstDefaults.find(decl);

        // We use this as temporary storage while we make all of the closures
        // associated with this particular class. Another option would be to
        // refactor class construction to be more like a function call and take
        // N registers.
        auto temp = allocReg(decl, 1u);

        // Luwu Traits (rfcs/classes/traits.md): the members read through the class value only (Placement::isValueOnly)
        // take the last static slots, so they are collected here and added to the shape after every other member
        std::vector<int32_t> staticOnlyNames;
        std::vector<uint32_t> staticOnlyFlags;

        // Luwu Traits (rfcs/classes/traits.md): the expected members that name who may provide them (`expect class to
        // override`), each by the list it went in and its index there. Their indices in the shape are only known once
        // every list is complete.
        enum class ShapeList
        {
            Properties,
            Methods,
            StaticOnly,
        };

        struct ExpectTargetAt
        {
            ShapeList list;
            size_t index;
            uint8_t target;
        };

        std::vector<ExpectTargetAt> expectTargets;

        // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the static slots with
        // positions, by the list they went in, like expectTargets
        struct StaticPositionAt
        {
            ShapeList list;
            size_t index;
            unsigned position;
        };

        std::vector<StaticPositionAt> staticPositions;

        // The fields on the class value whose values are computed once the class is complete, in declaration order.
        // A value like `static empty = Box(0)` constructs the class, so it needs `__init`, the constructor and the
        // implemented traits. `trait` is set for a class's value of a trait's scoped field (`static Animal.kind = v`).
        struct StaticFieldValue
        {
            const AstClassProperty* prop;
            int32_t nameCid;
            AstExpr* trait = nullptr;
        };

        std::vector<StaticFieldValue> staticFieldValues;

        auto addStaticSlot = [&](int32_t nameCid, uint32_t flags, uint8_t expectTarget, std::optional<unsigned> position = std::nullopt)
        {
            bool classOnly = Placement::fromMemberFlags(flags).isValueOnly();
            std::vector<int32_t>& names = classOnly ? staticOnlyNames : shape.methodNames;
            std::vector<uint32_t>& flagList = classOnly ? staticOnlyFlags : shape.methodFlags;

            if (expectTarget != 0)
                expectTargets.push_back({classOnly ? ShapeList::StaticOnly : ShapeList::Methods, names.size(), expectTarget});
            if (position)
                staticPositions.push_back({classOnly ? ShapeList::StaticOnly : ShapeList::Methods, names.size(), *position});

            names.push_back(nameCid);
            flagList.push_back(flags);
        };

        for (const auto& member : decl->members)
        {

            Luau::visit(
                overloaded{
                    [&](const AstClassProperty& prop)
                    {
                        // Luwu Traits (rfcs/classes/traits.md): `Animal.species = value` isn't a member of the class; it is
                        // registered with its trait below
                        if (prop.qualifiedTrait)
                            return;

                        int propNameCid = bytecode.addConstantString(sref(prop.name));
                        checkConstant(propNameCid, prop.nameLocation);

                        // Luwu Traits (rfcs/classes/traits.md): a field on the class value has a static slot, which
                        // gets its value now, as the class statement runs. A scoped field's slot holds the value each
                        // object starts with when that's a constant, and `__traitinit` computes the others.
                        if (!isObjectField(prop))
                        {
                            addStaticSlot(
                                propNameCid,
                                classFieldFlags(decl, prop),
                                prop.expectLocation ? expectTargetOf(prop.expectTarget) : 0,
                                classFieldWrittenPosition(prop)
                            );

                            if (prop.defaultValue && !prop.expectLocation && !isComputedScopedObjectField(prop))
                            {
                                if (!prop.scopedLocation)
                                {
                                    staticFieldValues.push_back({&prop, propNameCid});
                                    return;
                                }

                                compileExprTemp(prop.defaultValue, temp);
                                bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, LBC_NEWCLASSMEMBER_SCOPEDFIELD, temp);
                                bytecode.emitAux(propNameCid);
                            }
                            return;
                        }

                        shape.propertyNames.emplace_back(propNameCid);

                        uint32_t flags = LBC_CLASSMEMBER_FIELD | placementFlags(decl, prop.placement);
                        if (prop.visibility == AstClassMemberVisibility::Private)
                            flags |= LBC_CLASSMEMBER_PRIVATE;
                        if (prop.isConst)
                            flags |= LBC_CLASSMEMBER_CONST;
                        if (prop.defaultValue || primaryConstructorParam(decl, prop.name))
                            flags |= LBC_CLASSMEMBER_HASDEFAULT;
                        if (prop.expectLocation)
                        {
                            flags |= LBC_CLASSMEMBER_EXPECTED;

                            if (uint8_t target = expectTargetOf(prop.expectTarget))
                                expectTargets.push_back({ShapeList::Properties, shape.propertyNames.size() - 1, target});
                        }
                        // Luwu Traits (rfcs/classes/traits.md): a final field is const, and only the trait's own initializer writes it
                        if (decl->isTrait && prop.finalLocation)
                            flags |= LBC_CLASSMEMBER_FINAL | LBC_CLASSMEMBER_CONST;

                        // A POD class whose defaults are all constants carries them in its own shape
                        // (see classPodConstDefaults), so the VM copies them into each instance rather
                        // than calling a `__defaults` closure once per construction.
                        int32_t defaultCid = -1;

                        bool constantDefault = decl->isTrait ? isTraitConstantField(prop) : podConstDefaults && prop.defaultValue;

                        // Luwu Traits (rfcs/classes/traits.md): a needing trait's copy of a field of each object is its
                        // default, which only a constant gives without running construction
                        bool copiedForTraits = prop.placement.isPlacedOn(PlacementWord::Traits) && !prop.expectLocation;
                        if (copiedForTraits && !constantDefault)
                            CompileError::raise(
                                prop.nameLocation,
                                "'%s' needs a constant default: the traits that need '%s' get a copy of it",
                                prop.name.value,
                                decl->name->name.value
                            );

                        if (constantDefault)
                        {
                            defaultCid = addClassDefaultConstant(prop.defaultValue);
                            checkConstant(defaultCid, prop.nameLocation);
                            flags |= LBC_CLASSMEMBER_CONSTDEFAULT;
                        }

                        shape.propertyFlags.emplace_back(flags);
                        shape.propertyDefaults.emplace_back(defaultCid);
                    },
                    [&](const AstClassMethod& method)
                    {
                        // Luwu Traits (rfcs/classes/traits.md): a qualified implementation isn't a member of the class; it
                        // is registered with its trait below
                        if (method.qualifiedTrait)
                            return;

                        // Luwu Traits (rfcs/classes/traits.md): an expected function has a slot in the trait's shape, so
                        // the VM knows what implementing classes must define, but no value.
                        if (method.expectLocation)
                        {
                            int methodNameCid = bytecode.addConstantString(sref(method.functionName));
                            checkConstant(methodNameCid, method.nameLocation);

                            uint32_t flags = LBC_CLASSMEMBER_EXPECTED | classFunctionPlacementFlags(decl, method);
                            if (method.visibility == AstClassMemberVisibility::Private)
                                flags |= LBC_CLASSMEMBER_PRIVATE;
                            if (method.isOptional)
                                flags |= LBC_CLASSMEMBER_OPTIONAL;
                            addStaticSlot(methodNameCid, flags, expectTargetOf(method.expectTarget));
                            return;
                        }

                        // Luwu Traits (rfcs/classes/traits.md): the class or trait value's own metamethod has no member slot; it
                        // goes in the value's metatable
                        if (isValueMetamethod(method, decl->isTrait))
                        {
                            compileExprFunction(method.function, temp);
                            int nameCid = bytecode.addConstantString(sref(method.functionName));
                            checkConstant(nameCid, method.nameLocation);

                            bool isPrivate = method.visibility == AstClassMemberVisibility::Private;
                            uint8_t form = isPrivate ? LBC_NEWCLASSMEMBER_PRIVATEVALUEMETAMETHOD : LBC_NEWCLASSMEMBER_VALUEMETAMETHOD;
                            bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, form, temp);
                            bytecode.emitAux(nameCid);
                            return;
                        }

                        // For a method:
                        //
                        //  function foobar(a, b, c)
                        //  end
                        //
                        // ... in a class declaration, we compile it as if it were
                        // a free floating function, but instead of assigning it to
                        // a local or a global, we use `NEWCLASSMEMBER` to add it to
                        // our class definition.
                        compileExprFunction(method.function, temp);
                        int methodNameCid = bytecode.addConstantString(sref(method.functionName));
                        checkConstant(methodNameCid, method.function->location);

                        uint32_t flags = classFunctionPlacementFlags(decl, method);
                        if (method.visibility == AstClassMemberVisibility::Private)
                            flags |= LBC_CLASSMEMBER_PRIVATE;
                        if (method.finalLocation)
                            flags |= LBC_CLASSMEMBER_FINAL;
                        if (!valueMetamethodPlacement(method).empty())
                            flags |= LBC_CLASSMEMBER_VALUEMETAMETHOD;

                        bool takesSelf = method.function->args.size > 0 && method.function->args.data[0]->name == "self";
                        if (decl->isTrait && takesSelf)
                            flags |= LBC_CLASSMEMBER_TAKESSELF;
                        if (decl->isTrait && classMethodOf(method.function))
                            flags |= LBC_CLASSMEMBER_TAKESCLASS;
                        addStaticSlot(methodNameCid, flags, 0);

                        uint8_t form = 0;
                        if (method.scopedLocation)
                            form = LBC_NEWCLASSMEMBER_SCOPED;
                        else if (method.placement.isInstancesOnly())
                            form = method.placement.isPlacedOn(PlacementWord::Objects) ? LBC_NEWCLASSMEMBER_OBJECTS : LBC_NEWCLASSMEMBER_TAGS;
                        bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, form, temp);
                        bytecode.emitAux(methodNameCid);
                    }
                },
                member
            );
        }

        // Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class or trait is a field placed as written, `own
        // const` by default. It gets its value with the class value's other fields.
        const std::vector<NestedClassMember>* nestedClasses = nestedClassMembers.find(decl);
        std::vector<int32_t> nestedClassNames;

        for (size_t i = 0; nestedClasses && i < nestedClasses->size(); ++i)
        {
            const NestedClassMember& nested = (*nestedClasses)[i];
            // Luwu Tags (rfcs/tags.md): no member holds the trait of a `with` body
            if (nested.decl->tagStatement.isBody)
            {
                nestedClassNames.push_back(-1);
                continue;
            }

            int32_t nameCid = bytecode.addConstantString(sref(AstName(nested.decl->memberName())));
            checkConstant(nameCid, nested.decl->name->location);
            nestedClassNames.push_back(nameCid);

            uint32_t flags = LBC_CLASSMEMBER_FIELD | LBC_CLASSMEMBER_HASDEFAULT | LBC_CLASSMEMBER_NESTED;
            if (nested.declaration->isConst)
                flags |= LBC_CLASSMEMBER_CONST;
            flags |= placementFlags(decl, nested.declaration->placement);
            if (nested.declaration->visibility == AstClassMemberVisibility::Private)
                flags |= LBC_CLASSMEMBER_PRIVATE;
            addStaticSlot(nameCid, flags, 0);
        }

        // Luwu Classes (rfcs/classes): every primary constructor parameter the class body does not
        // restate declares a field of its own, public unless the parameter says otherwise. They are
        // emitted after the body's properties, so a parameter restated in the body keeps the position
        // its restatement gives it.
        if (decl->primaryConstructor)
        {
            for (size_t i = 0; i < decl->primaryConstructor->args.size; ++i)
            {
                AstLocal* arg = decl->primaryConstructor->args.data[i];
                bool restated = false;

                for (const AstClassMember& member : decl->members)
                    if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->name == arg->name && isObjectField(*prop))
                    {
                        restated = true;
                        break;
                    }

                if (restated)
                    continue;

                LUAU_ASSERT(decl->primaryConstructor->argsQualifiers.size == decl->primaryConstructor->args.size);
                const AstClassPrimaryConstructorParamQualifiers& qualifiers = decl->primaryConstructor->argsQualifiers.data[i];

                int propNameCid = bytecode.addConstantString(sref(arg->name));
                checkConstant(propNameCid, arg->location);
                shape.propertyNames.emplace_back(propNameCid);

                shape.propertyFlags.emplace_back(parameterFieldFlags(decl, qualifiers));
                shape.propertyDefaults.emplace_back(-1);
            }
        }

        // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a positional pattern
        // reads the object fields with positions: a primary constructor's parameters in order unless the class says
        // otherwise. A trait's object positions are what it expects of the classes implementing it, so they may skip.
        // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the field each
        // parameter fills, for embedders that construct a class from its parameters (lua_getconstructorname)
        // Luwu Tags (rfcs/tags.md): a tag's field isn't at an offset
        if (decl->primaryConstructor && !decl->isTrait && decl->tagKind == AstTagKind::None)
        {
            shape.parameterFields.emplace();

            for (AstLocal* param : decl->primaryConstructor->args)
            {
                int offset = classInstanceMemberOffset(decl, param->name, /* forWrite= */ false);
                LUAU_ASSERT(offset >= 0 && size_t(offset) < shape.propertyNames.size());
                shape.parameterFields->push_back(uint32_t(offset));
            }
        }

        // Luwu Tags (rfcs/tags.md): a tag's field isn't at an offset, and the VM reads its first position
        if (AstClassPositions positions(*decl); !positions.objects.empty() && decl->tagKind == AstTagKind::None)
        {
            shape.propertyPositions.assign(shape.propertyNames.size(), -1);

            for (size_t i = 0; i < positions.objects.size(); ++i)
            {
                AstName name = positions.objects[i].name;
                if (!name.value)
                    continue;

                // a `shared` field is in a static slot, which staticPositions gives its position
                int offset = classInstanceMemberOffset(decl, name, /* forWrite= */ false);
                if (offset < 0)
                    continue;
                LUAU_ASSERT(size_t(offset) < shape.propertyNames.size());
                shape.propertyFlags[offset] |= LBC_CLASSMEMBER_POSITIONAL;
                shape.propertyPositions[offset] = int32_t(i);
            }
        }

        // Luwu Traits (rfcs/classes/traits.md): an unnamed slot for each of the class's per-object scoped values, after its
        // named fields. The name is only for reading the shape; the trait's field gives the slot its access and constness
        // once the class implements its traits.
        for (const auto& [prop, slot] : classScopedValueSlots(decl))
        {
            LUAU_ASSERT(slot == shape.propertyNames.size());

            int propNameCid = bytecode.addConstantString(sref(prop->name));
            checkConstant(propNameCid, prop->nameLocation);
            shape.propertyNames.emplace_back(propNameCid);

            uint32_t flags = LBC_CLASSMEMBER_SCOPED | LBC_CLASSMEMBER_FIELD | uint32_t(decl->instanceWord()) | LBC_CLASSMEMBER_HASDEFAULT;
            int32_t defaultCid = -1;

            if (podConstDefaults)
            {
                defaultCid = addClassDefaultConstant(prop->defaultValue);
                checkConstant(defaultCid, prop->nameLocation);
                flags |= LBC_CLASSMEMBER_CONSTDEFAULT;
            }

            shape.propertyFlags.emplace_back(flags);
            shape.propertyDefaults.emplace_back(defaultCid);

            // Luwu Destructuring (rfcs/destructuring.md): a scoped value is no constructor parameter's field
            if (!shape.propertyPositions.empty())
                shape.propertyPositions.emplace_back(-1);
        }

        if (AstExprFunction* const* primaryInitFn = classPrimaryInitFn.find(decl))
        {
            LUAU_ASSERT(decl->primaryConstructor);

            compileExprFunction(*primaryInitFn, temp);

            AstName initName = names.getOrAdd("__init");
            int initNameCid = bytecode.addConstantString(sref(initName));
            checkConstant(initNameCid, decl->location);
            shape.methodNames.emplace_back(initNameCid);
            uint32_t initFlags = LBC_CLASSMEMBER_PRIMARYINIT;
            if (decl->primaryConstructor->visibility == AstClassMemberVisibility::Private)
                initFlags |= LBC_CLASSMEMBER_PRIVATE;
            shape.methodFlags.emplace_back(initFlags);

            bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, 0, temp);
            bytecode.emitAux(initNameCid);
        }

        if (AstExprFunction* const* podDefaultsFn = classPodDefaultsFn.find(decl))
        {
            compileExprFunction(*podDefaultsFn, temp);

            AstName defaultsName = names.getOrAdd("__defaults");
            int defaultsNameCid = bytecode.addConstantString(sref(defaultsName));
            checkConstant(defaultsNameCid, decl->location);
            shape.methodNames.emplace_back(defaultsNameCid);
            shape.methodFlags.emplace_back(LBC_CLASSMEMBER_PRIVATE);

            bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, 0, temp);
            bytecode.emitAux(defaultsNameCid);
        }

        // Luwu Classes (rfcs/classes): the function a call on the class runs, which isn't a member
        if (const ClassConstructor* constructor = classConstructors.find(decl))
        {
            compileExprFunction(constructor->function, temp);

            bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, LBC_NEWCLASSMEMBER_CONSTRUCTOR, temp);
            bytecode.emitAux(0);
        }

        // Luwu Traits (rfcs/classes/traits.md): the synthesized functions the VM calls by name, private like `__defaults`
        auto registerSynthesizedMember = [&](DenseHashMap<AstStatClass*, AstExprFunction*>& fns, const char* memberName)
        {
            AstExprFunction* const* fn = fns.find(decl);
            if (!fn)
                return;

            compileExprFunction(*fn, temp);

            int nameCid = bytecode.addConstantString(sref(names.getOrAdd(memberName)));
            checkConstant(nameCid, decl->location);
            shape.methodNames.emplace_back(nameCid);
            shape.methodFlags.emplace_back(LBC_CLASSMEMBER_PRIVATE);

            bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, 0, temp);
            bytecode.emitAux(nameCid);
        };

        registerSynthesizedMember(traitInitFn, "__traitinit");
        registerSynthesizedMember(traitNeedsFn, "__needs");
        // a class without an `__init` whose traits initialize nothing has no `__implements` for the constructor to call
        if (!traitInitDoesNothing(decl))
            registerSynthesizedMember(classImplementsFn, "__implements");

        // Luwu Traits (rfcs/classes/traits.md): the class's copies of the functions of its same-file traits, which
        // implementing uses instead of copying those functions at runtime
        if (const ClassTraits* known = classTraits.find(decl); known && !known->copies.empty())
        {
            RegScope rsCopies(this);
            uint8_t copyRegs = allocReg(decl, 2u);

            for (const TraitFunctionCopy& copy : known->copies)
            {
                compileExprFunction(copy.function, copyRegs);
                compileClassLocal(copy.trait->name, uint8_t(copyRegs + 1));

                int nameCid = bytecode.addConstantString(sref(copy.name));
                checkConstant(nameCid, copy.function->location);

                uint8_t form = LBC_NEWCLASSMEMBER_TRAITCOPY;
                if (copy.scoped)
                    form = LBC_NEWCLASSMEMBER_SCOPEDTRAITCOPY;
                else if (copy.instancesOnly)
                    form = LBC_NEWCLASSMEMBER_OBJECTSTRAITCOPY;
                bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, form, copyRegs);
                bytecode.emitAux(nameCid);
            }
        }

        // Luwu Traits (rfcs/classes/traits.md): the class's qualified implementations, `function Json.name`, and its values of
        // scoped fields, each with its trait. A per-object value is computed by the class's constructors, so the class
        // statement only says which slot holds it. A trait's value on the class (`shared Animal.kind = v`) is computed here,
        // once, and a class's with its other fields on the class value.
        {
            RegScope rsQualified(this);
            uint8_t qualifiedRegs = allocReg(decl, 2u);
            for (const AstClassMember& member : decl->members)
            {
                const AstClassMethod* method = member.get_if<AstClassMethod>();
                const AstClassProperty* prop = member.get_if<AstClassProperty>();
                AstExpr* trait = member.modifiers().qualifiedTrait;
                if (!trait)
                    continue;

                // the parser refuses a qualified field without a value
                LUAU_ASSERT(method || prop->defaultValue);
                uint8_t form = LBC_NEWCLASSMEMBER_QUALIFIEDFIELD;

                if (method)
                {
                    compileExprFunction(method->function, qualifiedRegs);
                    form = LBC_NEWCLASSMEMBER_QUALIFIED;
                }
                else if (isScopedObjectValue(*prop))
                {
                    uint32_t slot = classScopedValueSlot(decl, prop);
                    if (slot <= uint32_t(std::numeric_limits<int16_t>::max()))
                    {
                        bytecode.emitAD(LOP_LOADN, qualifiedRegs, int16_t(slot));
                    }
                    else
                    {
                        int32_t cid = bytecode.addConstantNumber(double(slot));
                        checkConstant(cid, prop->nameLocation);
                        emitLoadK(qualifiedRegs, cid);
                    }
                }
                else
                {
                    // A class's value is computed with its other fields on the class value, once it implements its traits.
                    // Until then a placeholder says the class gives the field a value.
                    if (decl->isTrait)
                        compileExprTemp(prop->defaultValue, qualifiedRegs);
                    else
                        bytecode.emitABC(LOP_LOADB, qualifiedRegs, 1, 0);

                    bool isStatic = prop->placement.ofScopedField() == kStaticPlacement;
                    form = isStatic ? LBC_NEWCLASSMEMBER_QUALIFIEDSTATIC : LBC_NEWCLASSMEMBER_QUALIFIEDSHARED;
                }

                compileExprTemp(trait, uint8_t(qualifiedRegs + 1));

                int nameCid = bytecode.addConstantString(sref(member.name()));
                checkConstant(nameCid, member.nameLocation());

                if (form != LBC_NEWCLASSMEMBER_QUALIFIEDFIELD && form != LBC_NEWCLASSMEMBER_QUALIFIED && !decl->isTrait)
                    staticFieldValues.push_back({prop, nameCid, trait});

                bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, form, qualifiedRegs);
                bytecode.emitAux(nameCid);
            }
        }

        // Luwu Traits (rfcs/classes/traits.md): implementing the listed traits is the last step of creating the class, since
        // it checks what the class defines
        emitImplements(decl, dest);

        std::stable_sort(
            staticFieldValues.begin(),
            staticFieldValues.end(),
            [](const StaticFieldValue& a, const StaticFieldValue& b)
            {
                return a.prop->nameLocation.begin < b.prop->nameLocation.begin;
            }
        );

        // Luwu Nested Declarations (rfcs/nested-declarations.md): nested classes and the values of the fields on the class
        // value are set in declaration order, once this class's local holds it. A nested class can implement or capture
        // the outer class and sees the values declared above it, and a value can use the nested classes above it.
        size_t nextNested = 0;
        for (size_t nextField = 0; nextField <= staticFieldValues.size(); ++nextField)
        {
            for (; nestedClasses && nextNested < nestedClasses->size(); ++nextNested)
            {
                AstStatClass* nested = (*nestedClasses)[nextNested].decl;
                if (nextField < staticFieldValues.size() && staticFieldValues[nextField].prop->nameLocation.begin < nested->location.begin)
                    break;

                compileClassDeclaration(nested);
                compileTraitCopyResolution(nested);
                if (nested->tagStatement.isBody)
                    continue;

                int reg = getLocalReg(nested->name);
                LUAU_ASSERT(reg >= 0);
                bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, fieldValueForm((*nestedClasses)[nextNested].declaration->placement), uint8_t(reg));
                bytecode.emitAux(nestedClassNames[nextNested]);
            }

            if (nextField == staticFieldValues.size())
                break;

            const StaticFieldValue& field = staticFieldValues[nextField];
            if (field.trait)
            {
                RegScope rsValue(this);
                uint8_t valueRegs = allocReg(decl, 2u);
                compileExprTemp(field.prop->defaultValue, valueRegs);
                compileExprTemp(field.trait, uint8_t(valueRegs + 1));
                bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, LBC_NEWCLASSMEMBER_QUALIFIEDVALUE, valueRegs);
                bytecode.emitAux(field.nameCid);
                continue;
            }

            compileExprTemp(field.prop->defaultValue, temp);
            bytecode.emitABC(LOP_NEWCLASSMEMBER, dest, fieldValueForm(field.prop->placement), temp);
            bytecode.emitAux(field.nameCid);
        }

        // Luwu Traits (rfcs/classes/traits.md): the traits' `__implemented` hooks run last, once the fields on the class
        // value have their values
        emitImplementedHooks(decl, dest);

        for (const ExpectTargetAt& at : expectTargets)
        {
            size_t index = at.index;
            if (at.list != ShapeList::Properties)
                index += shape.propertyNames.size();
            if (at.list == ShapeList::StaticOnly)
                index += shape.methodNames.size();

            shape.expectTargets.emplace_back(uint32_t(index), at.target);
        }

        for (const StaticPositionAt& at : staticPositions)
        {
            size_t index = at.index + shape.propertyNames.size();
            if (at.list == ShapeList::StaticOnly)
                index += shape.methodNames.size();

            shape.staticPositions.emplace_back(uint32_t(index), at.position - 1);
        }

        shape.methodNames.insert(shape.methodNames.end(), staticOnlyNames.begin(), staticOnlyNames.end());
        shape.methodFlags.insert(shape.methodFlags.end(), staticOnlyFlags.begin(), staticOnlyFlags.end());

        // the loader adds a slot for `__init` to a class without one
        if (shape.propertyNames.size() + shape.methodNames.size() >= LBC_CLASS_MEMBER_LIMIT)
            CompileError::raise(
                decl->location,
                "%s '%s' has too many members: the limit is %d",
                decl->isTrait ? "Trait" : "Class",
                decl->name->name.value,
                LBC_CLASS_MEMBER_LIMIT - 1
            );

        // Finally, we create the class constant and patch the AUX slot
        // from before.
        int32_t classConst = bytecode.addClassShape(std::move(shape));
        checkConstant(classConst, decl->location);
        bytecode.patchAux(auxOffset, classConst);

        if (FFlag::LuwuExportedClassIsNilWorkaround && decl->exported)
        {
            // ERIN: Temporary workaround for bug where exported class is `nil` within the class scope (methods etc)
            // We assign it to the export table immediately after the declaration, whereas normally that would only
            // happen at the end of the module before the implicit `return` statement.
            LUAU_ASSERT(currentFunction);

            LUAU_ASSERT(locals.contains(&exportTableLocal));
            int exportReg = getLocalReg(&exportTableLocal);
            LUAU_ASSERT(exportReg >= 0);
            uint8_t tableReg = uint8_t(exportReg);

            emitLoadK(dest, classConst);
            bytecode.emitABC(LOP_SETTABLEKS, dest, tableReg, uint8_t(BytecodeBuilder::getStringHash(sref(decl->name->name))));
            bytecode.emitAux(shape.className);
        }
    }

    LuauOpcode getUnaryOp(AstExprUnary::Op op)
    {
        switch (op)
        {
        case AstExprUnary::Op::Not:
            return LOP_NOT;

        case AstExprUnary::Op::Minus:
            return LOP_MINUS;

        case AstExprUnary::Op::Len:
            return LOP_LENGTH;

        default:
            LUAU_ASSERT(!"Unexpected unary operation");
            return LOP_NOP;
        }
    }

    LuauOpcode getBinaryOpArith(AstExprBinary::Op op, bool k = false)
    {
        switch (op)
        {
        case AstExprBinary::Add:
            return k ? LOP_ADDK : LOP_ADD;

        case AstExprBinary::Sub:
            return k ? LOP_SUBK : LOP_SUB;

        case AstExprBinary::Mul:
            return k ? LOP_MULK : LOP_MUL;

        case AstExprBinary::Div:
            return k ? LOP_DIVK : LOP_DIV;

        case AstExprBinary::FloorDiv:
            return k ? LOP_IDIVK : LOP_IDIV;

        case AstExprBinary::Mod:
            return k ? LOP_MODK : LOP_MOD;

        case AstExprBinary::Pow:
            return k ? LOP_POWK : LOP_POW;

        default:
            LUAU_ASSERT(!"Unexpected binary operation");
            return LOP_NOP;
        }
    }

    LuauOpcode getJumpOpCompare(AstExprBinary::Op op, bool not_ = false)
    {
        switch (op)
        {
        case AstExprBinary::CompareNe:
            return not_ ? LOP_JUMPIFEQ : LOP_JUMPIFNOTEQ;

        case AstExprBinary::CompareEq:
            return not_ ? LOP_JUMPIFNOTEQ : LOP_JUMPIFEQ;

        case AstExprBinary::CompareLt:
        case AstExprBinary::CompareGt:
            return not_ ? LOP_JUMPIFNOTLT : LOP_JUMPIFLT;

        case AstExprBinary::CompareLe:
        case AstExprBinary::CompareGe:
            return not_ ? LOP_JUMPIFNOTLE : LOP_JUMPIFLE;

        default:
            LUAU_ASSERT(!"Unexpected binary operation");
            return LOP_NOP;
        }
    }

    bool isConstant(AstExpr* node)
    {
        const Constant* cv = constants.find(node);

        return (cv != nullptr) && cv->type != Constant::Type_Unknown;
    }

    bool isConstantTrue(AstExpr* node)
    {
        return Compile::isConstantTrue(constants, node);
    }

    bool isConstantFalse(AstExpr* node)
    {
        return Compile::isConstantFalse(constants, node);
    }

    bool isConstantVector(AstExpr* node)
    {
        const Constant* cv = constants.find(node);

        return (cv != nullptr) && (cv->type == Constant::Type_Vectorf || cv->type == Constant::Type_Vectord);
    }

    bool isConstantInteger(AstExpr* node)
    {
        const Constant* cv = constants.find(node);

        return cv && cv->type == Constant::Type_Integer;
    }

    Constant getConstant(AstExpr* node)
    {
        const Constant* cv = constants.find(node);

        return cv ? *cv : Constant{Constant::Type_Unknown};
    }

    // Luwu Classes (rfcs/classes): true when `node` reads the binding of a class declared in this module.
    //
    // A class name is never lexically scoped -- the parser leaves references to it as globals, and
    // compileExprGlobal redirects each one to the class's own register or upvalue rather than reading
    // the global table. Together with the parser rejecting both assignment to a class name and a
    // second class of the same name, a global naming a declared class always reads that class's binding.
    // The binding is nil until the declaration runs; isClassBoundAt says whether it can still be nil.
    bool isKnownClassExpr(AstExpr* node)
    {
        return classBindingOf(node) != nullptr;
    }

    // The class a known class expression names (see isKnownClassExpr), or null.
    AstStatClass* classBindingOf(AstExpr* node)
    {
        node = unwrapGroup(node);

        AstStatClass* decl = declarationOf(node);
        return decl && !decl->isTrait && !decl->isTag() ? decl : nullptr;
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the declaration that `Outer.Inner` names, or
    // null when there's none or the code there can't access it. Only a const one counts because a field can be assigned another class.
    AstStatClass* nestedDeclarationAt(AstExprIndexName* path)
    {
        if (nestedClassMembers.empty() || path->qualifiedTrait)
            return nullptr;

        AstStatClass* outer = declarationOf(path->expr);
        const std::vector<NestedClassMember>* members = outer ? nestedClassMembers.find(outer) : nullptr;
        for (size_t i = 0; members && i < members->size(); ++i)
        {
            const NestedClassMember& member = (*members)[i];
            const AstClassNestedDeclaration& written = *member.declaration;
            bool accessible = written.visibility == AstClassMemberVisibility::Public || outer->location.encloses(path->location);
            bool readable = written.isConst && accessible && !written.scopedLocation &&
                            written.placement.isPlacedOn(PlacementWord::Own);

            if (readable && path->index == member.decl->memberName())
                return member.decl;
        }
        return nullptr;
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the local to read for `Outer.Inner` when the class is certain
    // to be in it and the code being compiled can reach it, or null
    AstLocal* nestedClassLocal(AstExprIndexName* path)
    {
        AstStatClass* decl = nestedDeclarationAt(path);
        if (!decl)
            return nullptr;

        // the private check at runtime would refuse the code of a class nested beside it
        std::vector<AstName>* privateNames = privateNestedClassNames.find(decl->outerClass->name);
        bool isPrivate = privateNames && std::find(privateNames->begin(), privateNames->end(), path->index) != privateNames->end();
        if (!isPrivate && !isClassCompleteAt(path->expr))
            return nullptr;

        const Location* block = bindings.blocks.find(decl);
        return !block || block->encloses(siteOf(path->location)) ? decl->name : nullptr;
    }

    // Luwu Classes (rfcs/classes): whether the statement of the class `node` names has finished wherever `node` is evaluated.
    // Every static field has its value then.
    bool isClassCompleteAt(AstExpr* node)
    {
        AstStatClass* decl = declarationOf(node);
        if (!decl || node->location.begin < decl->location.end)
            return false;

        AstExprIndexName* path = node->as<AstExprIndexName>();
        return path ? isClassCompleteAt(path->expr) : decl->isTrait || isClassBoundAt(node);
    }

    // Luwu Classes (rfcs/classes): whether no function can run before the statement of `decl` has finished. The default of a
    // static field, a trait's `__implemented` hook, or a nested class can call one.
    bool declaresWithoutCalls(AstStatClass* decl)
    {
        if (decl->isTrait || decl->implements.size > 0 || nestedClassMembers.contains(decl))
            return false;

        for (const AstClassMember& member : decl->members)
        {
            const AstClassProperty* field = member.get_if<AstClassProperty>();
            AstExpr* value = field && field->placement.isOnValue() ? field->defaultValue : nullptr;
            if (value && !isConstantLiteral(value))
                return false;
        }
        return true;
    }

    // Luwu Classes (rfcs/classes): finds each `Cls.name` that reads a const field that the code there can access. Constant
    // folding gives the read the field's value.
    void findClassConstants(AstStatBlock* root)
    {
        if (bindings.declarations.empty())
            return;

        moduleIndex.forEachIn<AstExprIndexName>(
            root,
            [&](AstExprIndexName* read)
            {
                AstStatClass* cls = read->qualifiedTrait ? nullptr : declarationOf(read->expr);
                bool inBody = cls && cls->location.encloses(read->location) && declaresWithoutCalls(cls);
                if (!cls || (!inBody && !isClassCompleteAt(read->expr)))
                    return;

                for (const AstClassMember& member : cls->members)
                {
                    const AstClassProperty* field = member.get_if<AstClassProperty>();
                    bool constant = field && field->name == read->index && field->isConst && field->defaultValue &&
                                    (inBody || field->visibility == AstClassMemberVisibility::Public) && !field->scopedLocation && !field->qualifiedTrait &&
                                    !field->expectLocation && field->placement.isPlacedOn(PlacementWord::Own);
                    if (constant)
                        classConstants[read] = field->defaultValue;
                }
            }
        );
    }

    // Luwu Classes (rfcs/classes): the class an ordinary local holds whenever it isn't nil, or null when that's not known:
    //   - `const Alias = Cat`, never written after
    //   - `local Alias`, assigned once in the whole module, in `Alias = Cat`. A bundler hands a class out of a module's
    //     `do` block this way.
    // Like a class's own binding it can still be nil, which isClassBoundAt answers.
    AstStatClass* classHeldBy(AstLocal* local)
    {
        Variable* v = variables.find(local);
        if (!v)
            return nullptr;

        if (const DeclarationBindings::ClassAssignment* assignment = bindings.assignments.find(local))
            return assignment->decl;

        if (v->written || !v->init)
            return nullptr;

        AstStatClass* decl = declarationOf(v->init);
        return decl && !decl->isTrait && isDeclarationBoundAt(v->init) ? decl : nullptr;
    }

    // Finds the locals classHeldBy knows by their one assignment
    void findClassAssignments(AstStatBlock* root)
    {
        DenseHashMap<AstLocal*, uint32_t> startsEmpty{nullptr};
        moduleIndex.forEachIn<AstStatLocal>(
            root,
            [&](AstStatLocal* stat)
            {
                uint32_t number = moduleIndex.numberOf(stat);
                if (stat->values.size == 0 && number != kNoNode)
                    for (AstLocal* local : stat->vars)
                        startsEmpty[local] = moduleIndex.nodes()[number].parent;
            }
        );

        if (startsEmpty.empty())
            return;

        moduleIndex.forEachIn<AstStatAssign>(
            root,
            [&](AstStatAssign* stat)
            {
                uint32_t number = moduleIndex.numberOf(stat);
                if (number == kNoNode)
                    return;

                for (size_t i = 0; i < stat->vars.size && i < stat->values.size; ++i)
                {
                    AstExprLocal* target = stat->vars.data[i]->as<AstExprLocal>();
                    const uint32_t* home = target ? startsEmpty.find(target->local) : nullptr;
                    if (!home || localWrites.countOf(target->local) != 1)
                        continue;

                    AstStatClass* decl = declarationOf(stat->values.data[i]);
                    if (!decl || decl->isTrait)
                        continue;

                    // Code after the assignment runs after it when only `do` blocks are between it and the local
                    uint32_t block = moduleIndex.nodes()[number].parent;
                    while (block != *home && block != kNoNode && moduleIndex.nodes()[block].node->is<AstStatBlock>())
                        block = moduleIndex.nodes()[block].parent;

                    bindings.assignments[target->local] = DeclarationBindings::ClassAssignment{decl, stat->values.data[i], stat->location, block == *home};
                }
            }
        );
    }

    // Luwu Classes (rfcs/classes): the class `name` means in a type annotation at `location`: the innermost block's that
    // declares one, since a class's name is in scope in its whole block
    AstStatClass* classNamedAt(AstName name, const Location& location)
    {
        const std::vector<AstStatClass*>* named = bindings.byName.find(name);
        AstStatClass* innermost = nullptr;
        for (size_t i = 0; named && i < named->size(); ++i)
        {
            AstStatClass* decl = (*named)[i];
            const Location* scope = bindings.blocks.find(decl);
            if (scope && !scope->encloses(location))
                continue;

            const Location* current = innermost ? bindings.blocks.find(innermost) : nullptr;
            if (!innermost || !current || (scope && current->encloses(*scope)))
                innermost = decl;
        }
        return innermost;
    }

    // Records the block a block-scoped class is in
    void addClassBlock(AstStatClass* decl)
    {
        uint32_t number = moduleIndex.numberOf(decl);
        uint32_t parent = number == kNoNode ? kNoNode : moduleIndex.nodes()[number].parent;
        if (decl->isBlockScoped() && parent != kNoNode)
            bindings.blocks[decl] = moduleIndex.nodes()[parent].node->location;
    }

    // Where the code being compiled for `use` really runs. The body of an inlined call runs at the call, and a class's copy
    // of a trait's function is created by the class's statement.
    Location siteOf(const Location& use)
    {
        if (!inlineFrames.empty())
            return inlineFrames.front().site;

        AstStatClass* owner = lexicalClassOf(currentFunction);
        return owner && !owner->location.encloses(currentFunction->location) ? owner->location : use;
    }

    // Luwu Classes (rfcs/classes): whether every local that `func`, a function of `cls`, captures is still in scope at `use`.
    // An object outlives the block its class is declared in, so a call that inlines the method can be outside that block.
    bool capturesInScopeAt(AstStatClass* cls, AstExprFunction* func, const Location& use)
    {
        const Location* block = bindings.blocks.find(cls);
        Location site = siteOf(use);
        if (!block || block->encloses(site))
            return true;

        // the outermost statement or function around the class that the site isn't in
        Location outside = *block;
        for (uint32_t at = moduleIndex.numberOf(cls); at != kNoNode; at = moduleIndex.nodes()[at].parent)
        {
            const Location& around = moduleIndex.nodes()[at].node->location;
            if (!around.encloses(site))
                outside = around;
        }

        const Function* f = functions.find(func);
        if (!f)
            return false;

        for (AstLocal* captured : f->upvals)
            if (outside.encloses(captured->location))
                return false;

        return true;
    }

    // Luwu Classes (rfcs/classes): does the class expression `node` certainly hold its class when it is
    // evaluated? A class binding holds nil until its declaration statement runs (classes hoist, see
    // preallocateHoistedBindings). Only the block of the declaration sees the binding. Each run of the block runs the
    // declaration before the code below it: a later statement of the block, a function created by one, or a member of
    // the class. The declaration assigns the binding before it creates the members.
    // Code before it -- an earlier function, an earlier class's methods -- may run first and see nil.
    //
    // Inlining doesn't break this. A function can only be inlined through a local binding, and that binding
    // is only visible after its declaration. So a function body written after the class is only ever inlined
    // into code that also comes after the class. A method is only inlined into code that holds an instance of
    // its class, and an instance means the declaration has already run. The exception is a receiver known
    // only from an annotation, and tryResolveMethodCall checks isClassBoundAt for that case.
    bool isClassBoundAt(AstExpr* node)
    {
        return classBindingOf(node) && isDeclarationBoundAt(node);
    }

    // isClassBoundAt for any declaration, tags and traits included
    bool isDeclarationBoundAt(AstExpr* node)
    {
        while (AstExprGroup* group = node->as<AstExprGroup>())
            node = group->expr;

        if (AstExprIndexName* path = node->as<AstExprIndexName>())
            return declarationOf(path) && isClassCompleteAt(path->expr);

        AstStatClass* decl = declarationOf(node);
        AstExprLocal* local = node->as<AstExprLocal>();
        if (!decl || !local || local->local == decl->name)
            return decl && (decl->isTag() ? isDeclaredAt(decl, node->location) : isClassBoundAt(decl, node->location));

        // a local initialized with the class holds it for its whole scope, and a final binding once its declaration has run
        if (local->local->mayBeNilAt(node->location))
            return false;

        const DeclarationBindings::ClassAssignment* assignment = bindings.assignments.find(local->local);
        if (!assignment)
            return true;

        bool afterAssignment = assignment->alwaysRuns && !(node->location.begin < assignment->location.end);
        return afterAssignment && isDeclarationBoundAt(assignment->value);
    }

    bool isClassBoundAt(AstStatClass* decl, const Location& use)
    {
        if (use.begin < decl->location.begin)
            return false;

        if (!decl->outerClass)
            return true;

        // Luwu Nested Declarations (rfcs/nested-declarations.md): the outer class's functions exist before its nested
        // classes do, and a value in its body can call those functions. Position isn't enough here. In the function that
        // creates the nested class, the code creating it must already be emitted. In any other function, only the nested
        // class's body is sure to run after that.
        if (getLocalReg(decl->name) >= 0)
        {
            const bool* finalized = classLocalFinalized.find(decl->name);
            return finalized && *finalized;
        }

        return decl->location.encloses(use);
    }

    // Luwu Classes (rfcs/classes): `assert(class.isinstance(x, C))` as a statement says the same thing
    // `if class.isinstance(x, C) then` does, and since it is how code opts into the proven receiver tier
    // (matchAssertIsinstanceProof), it sits in hot paths. It compiles to the `if` form's single JUMPXISA,
    // which jumps over the assert when the value *is* an instance and otherwise falls into the ordinary
    // call the caller emits next. That call runs exactly as written, so a failure keeps `assert`'s own
    // message, a custom second argument, and the line it blames.
    //
    // The proof must not depend on `assert` raising: an unsafe environment can replace it with a function
    // that returns. compileAssertIsinstanceRecheck therefore follows the call with a check that raises.
    //
    // On the failing path, the `class.isinstance` operands are evaluated a second time. So this only fuses
    // operands that can be read again with no side effects: a local, a constant, or a class binding (see
    // fusableAssertIsinstance). The idiom already has that shape, since the proof needs a local and a class
    // binding is a local or an upvalue. The assert's remaining arguments, such as a custom message, are
    // skipped on the passing path, so they must have no side effects either.
    //
    // Returns the fused `class.isinstance` call, leaving the jump's label in `skipJump` for the caller to
    // patch to the instruction after the call, or null when nothing was emitted.
    AstExprCall* tryCompileStatAssertIsinstance(AstExprCall* call, std::vector<size_t>& skipJump)
    {
        AstExprCall* isinstance = fusableAssertIsinstance(call);

        if (!isinstance || !tryCompileConditionIsinstance(isinstance, /* target= */ nullptr, skipJump, /* onlyTruth= */ true))
            return nullptr;

        return isinstance;
    }

    // The `class.isinstance` call of an `assert(class.isinstance(...))` statement that tryCompileStatAssertIsinstance
    // may fuse, or null. Only a fused assert is followed by the recheck that makes it a proof.
    AstExprCall* fusableAssertIsinstance(AstExprCall* call)
    {
        if (!FFlag::LuwuClasses)
            return nullptr;

        const int* bfid = builtins.find(call);
        if (!bfid || *bfid != LBF_ASSERT || call->args.size == 0)
            return nullptr;

        AstExpr* condition = call->args.data[0];
        condition = unwrapGroup(condition);

        AstExprCall* isinstance = condition->as<AstExprCall>();
        if (!isinstance || isinstance->args.size != 2 || isTryResultCall(isinstance))
            return nullptr;

        auto isRereadable = [&](AstExpr* arg)
        {
            arg = unwrapGroup(arg);

            return arg->is<AstExprLocal>() || isConstant(arg) || isKnownClassExpr(arg);
        };

        if (!isRereadable(isinstance->args.data[0]) || !isRereadable(isinstance->args.data[1]))
            return nullptr;

        for (size_t i = 1; i < call->args.size; ++i)
            if (!isRereadable(call->args.data[i]))
                return nullptr;

        return isinstance;
    }

    // Luwu Classes (rfcs/classes): the failing path of a fused assert (tryCompileStatAssertIsinstance),
    // emitted after the assert call. It is only reached when that call returned, and raises unless the
    // value is an instance after all, so nothing after the assert runs on a failed check.
    void compileAssertIsinstanceRecheck(AstExprCall* isinstance, std::vector<size_t>& skipJump)
    {
        RegScope rs(this);
        uint8_t valueReg = compileExprAuto(isinstance->args.data[0], rs);
        uint8_t classReg = compileExprAuto(isinstance->args.data[1], rs);

        // the class operand is a class past this jump: known, or checked by it
        size_t jumpLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMPXISA, valueReg, 0);
        bytecode.emitAux(uint32_t(classReg) | LBC_JUMPXISA_JUMPIFINSTANCE | (isClassBoundAt(isinstance->args.data[1]) ? 0u : LBC_JUMPXISA_CHECKCLASS));
        skipJump.push_back(jumpLabel);

        // the value is not an instance, so this always raises
        emitSelfClassCheck(names.getOrAdd("assert"), valueReg, classReg, /* selfCall= */ false, isinstance->location);
    }

    // Luwu Classes (rfcs/classes): compile `class.isinstance(x, C)` used as a condition into a
    // single fused JUMPXISA test-and-branch. When C is a class declared in this module and certainly bound
    // here (isClassBoundAt) the class operand is guaranteed; otherwise (an imported class, a class stored in
    // a table, a class used before its declaration ran) the instruction carries LBC_JUMPXISA_CHECKCLASS and
    // checks it at runtime, raising the builtin's own error for a non-class.
    // Returns false (so the caller falls back to the ordinary builtin path) when the call isn't the
    // builtin. `onlyTruth` selects the branch polarity, matching the generic JUMPIF/JUMPIFNOT emitted by
    // compileConditionValue below.
    bool tryCompileConditionIsinstance(AstExprCall* call, const uint8_t* target, std::vector<size_t>& skipJump, bool onlyTruth)
    {
        if (!FFlag::LuwuClasses)
            return false;

        const int* bfid = builtins.find(call);
        if (!bfid || *bfid != LBF_CLASS_ISINSTANCE || call->args.size != 2)
            return false;

        // Luwu try expressions: a result kept in registers is tested by its flag
        AstExprLocal* resultLocal = nullptr;
        if (std::optional<bool> testsOk = tryResultVariantTest(call, resultLocal); testsOk && tryResultLocals.contains(resultLocal->local))
        {
            uint8_t reg = getLocalReg(resultLocal->local);
            uint8_t tested = uint8_t(reg + kTryResultOkFlag);
            bool jumpIfTruthy = *testsOk == onlyTruth;
            if (target)
            {
                compileTryResultVariantTest(*testsOk, reg, *target);
                tested = *target;
                jumpIfTruthy = onlyTruth;
            }

            skipJump.push_back(bytecode.emitLabel());
            bytecode.emitAD(jumpIfTruthy ? LOP_JUMPIF : LOP_JUMPIFNOT, tested, 0);
            return true;
        }

        bool classIsKnown = isClassBoundAt(call->args.data[1]);

        // when the boolean value is also needed, initialize target to the fallthrough result (same as
        // the comparison path); the jump below fires when the result is the opposite of the fallthrough
        if (target)
            bytecode.emitABC(LOP_LOADB, *target, onlyTruth ? 1 : 0, 0);

        RegScope rs(this);
        uint8_t valueReg = compileExprAuto(call->args.data[0], rs);
        uint8_t classReg = compileExprAuto(call->args.data[1], rs);

        size_t jumpLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMPXISA, valueReg, 0);
        // aux: class register in the low byte, then the flags
        bytecode.emitAux(uint32_t(classReg) | (onlyTruth ? LBC_JUMPXISA_JUMPIFINSTANCE : 0u) | (classIsKnown ? 0u : LBC_JUMPXISA_CHECKCLASS));

        skipJump.push_back(jumpLabel);
        return true;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the LBC_TYPE_* JUMPXTYPE tests for `is <tag>`, or
    // nothing when only `type()` can tell (`class` and `trait`, which share a VM tag)
    static std::optional<uint8_t> jumpxTypeFor(AstName tag)
    {
        for (uint8_t type = LBC_TYPE_NIL; type < LBC_TYPE_ANY; ++type)
        {
            if (const char* name = getJumpxTypeName(type); name && tag == name)
                return type;
        }
        return std::nullopt;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): jumps added to `jumps` that are taken when `pattern`
    // matches (or with `whenMatched` false, when it doesn't), falling through otherwise. The value is read into a
    // register once, and each alternative is one test-and-jump on it.
    void compilePatternJumps(AstExprMatchPattern* pattern, std::vector<size_t>& jumps, bool whenMatched)
    {
        RegScope rs(this);
        uint8_t value = compilePatternValue(pattern, rs);
        compilePatternJumpsOn(pattern, value, jumps, whenMatched);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): compilePatternJumps on the value in register `value`
    void compilePatternJumpsOn(AstExprMatchPattern* pattern, uint8_t value, std::vector<size_t>& jumps, bool whenMatched)
    {
        const AstArray<AstPatternAlternative>& alternatives = pattern->alternatives;
        LUAU_ASSERT(alternatives.size > 0);

        // `is not` matches when no alternative does
        if (whenMatched != pattern->negated)
        {
            for (const AstPatternAlternative& alternative : alternatives)
                compileAlternativeJump(pattern, value, alternative, /* whenMatched= */ true, jumps);
            return;
        }

        // Jumping when no alternative matches: one that matches skips the jump
        std::vector<size_t> matched;
        for (size_t i = 0; i + 1 < alternatives.size; ++i)
            compileAlternativeJump(pattern, value, alternatives.data[i], /* whenMatched= */ true, matched);
        compileAlternativeJump(pattern, value, alternatives.data[alternatives.size - 1], /* whenMatched= */ false, jumps);
        patchJumps(pattern, matched, bytecode.emitLabel());
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the register holding the value `pattern` matches:
    // its subject's when it has one (a `case` arm's `match` subject, or the hidden local a pattern that binds read the
    // value into), which is in this frame's registers unless it's an upvalue or an inlined constant, and otherwise its
    // value's
    uint8_t compilePatternValue(AstExprMatchPattern* pattern, RegScope& rs)
    {
        if (!pattern->subject)
            return compileExprAuto(pattern->value, rs);

        return compilePatternLocal(pattern, pattern->subject, rs);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the value of a local the pattern's code declared
    // (its subject, or the hidden local holding a field's key)
    uint8_t compilePatternLocal(AstExprMatchPattern* pattern, AstLocal* local, RegScope& rs)
    {
        if (int reg = getLocalReg(local); reg >= 0)
            return uint8_t(reg);

        // a parameter of an inlined function given a constant argument has no register
        if (const Constant* cv = locstants.find(local); cv && cv->type != Constant::Type_Unknown)
        {
            uint8_t reg = allocReg(pattern, 1u);
            compileExprConstant(pattern, cv, reg);
            return reg;
        }

        AstExprLocal read(pattern->location, local, /* upvalue= */ true);
        return compileExprAuto(&read, rs);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a jump added to `jumps` that's taken when `value`
    // matches `alternative` (or with `whenMatched` false, when it doesn't)
    void compileAlternativeJump(
        AstExprMatchPattern* pattern,
        uint8_t value,
        const AstPatternAlternative& alternative,
        bool whenMatched,
        std::vector<size_t>& jumps
    )
    {
        // Luwu Destructuring (rfcs/destructuring.md): an alternative whose fields have patterns of their own matches when
        // it does and they all do, unless those are clauses of their own after the pattern
        bool matchesFields = alternative.fields && !pattern->nestedPatternsAreClauses && hasNestedPatterns(*alternative.fields);
        if (matchesFields)
        {
            std::vector<size_t> failed;
            compileAlternativeItselfJump(pattern, value, alternative, /* whenMatched= */ false, failed);
            compileNestedPatternJumps(pattern, value, *alternative.fields, failed);

            if (!whenMatched)
            {
                jumps.insert(jumps.end(), failed.begin(), failed.end());
                return;
            }
            jumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMP, 0, 0);
            patchJumps(pattern, failed, bytecode.emitLabel());
            return;
        }

        compileAlternativeItselfJump(pattern, value, alternative, whenMatched, jumps);
    }

    // Luwu Destructuring (rfcs/destructuring.md): does a pattern in `fields`, at any depth, test its field?
    static bool hasNestedPatterns(const AstDestructurePattern& fields)
    {
        if (fields.test)
            return true;
        for (const AstDestructureField& field : fields.fields)
        {
            if (hasNestedPatterns(field.target))
                return true;
        }
        return false;
    }

    // Luwu Destructuring (rfcs/destructuring.md): jumps added to `failed` that are taken when a pattern nested in `fields`
    // doesn't match the field it's in. Each field is read from `value` into a register first.
    void compileNestedPatternJumps(AstExprMatchPattern* pattern, uint8_t value, const AstDestructurePattern& fields, std::vector<size_t>& failed)
    {
        for (size_t i = 0; i < fields.fields.size; ++i)
        {
            const AstDestructureField& field = fields.fields.data[i];
            if (!hasNestedPatterns(field.target))
                continue;

            RegScope rs(this);
            uint8_t fieldValue = allocReg(pattern, 1u);
            compilePatternFieldRead(pattern, value, fields, i, fieldValue);

            if (field.target.test)
                compilePatternJumpsOn(field.target.test, fieldValue, failed, /* whenMatched= */ false);
            compileNestedPatternJumps(pattern, fieldValue, field.target, failed);
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the registers of the names bound by a pattern with
    // several alternatives (AstExprMatchPattern::bound). Name `i` is in register `firstReg + i`.
    struct BoundNames
    {
        const AstArray<AstLocal*>& locals;
        uint8_t firstReg;

        std::optional<uint8_t> regOf(AstLocal* local) const
        {
            for (size_t i = 0; i < locals.size; ++i)
            {
                if (locals.data[i] == local)
                    return uint8_t(firstReg + i);
            }
            return std::nullopt;
        }
    };

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): sets `binds[i]` for each of `names` that `alternative`
    // binds, at any depth
    static void markBoundNames(const AstPatternAlternative& alternative, const BoundNames& names, std::vector<bool>& binds)
    {
        if (alternative.rest)
        {
            if (std::optional<uint8_t> reg = names.regOf(alternative.rest))
                binds[*reg - names.firstReg] = true;
        }
        if (alternative.fields)
            markBoundNames(*alternative.fields, names, binds);
    }

    static void markBoundNames(const AstDestructurePattern& fields, const BoundNames& names, std::vector<bool>& binds)
    {
        for (const AstDestructureField& field : fields.fields)
        {
            const AstDestructurePattern& target = field.target;
            if (std::optional<uint8_t> reg = names.regOf(target.local))
                binds[*reg - names.firstReg] = true;
            markBoundNames(target, names, binds);
            if (!target.test)
                continue;
            for (const AstPatternAlternative& alternative : target.test->alternatives)
                markBoundNames(alternative, names, binds);
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern whose alternatives bind (`Cat {name} |
    // Dog {name}`). The jumps taken when it doesn't match are added to `failed`. Each alternative reads a field into
    // the register of its name before testing it. A match then reads every field once. The caller has a register scope
    // open for the names, and pops the locals.
    void compileBoundAlternatives(AstExprMatchPattern* pattern, std::vector<size_t>& failed)
    {
        uint32_t allocpc = bytecode.getDebugPC();
        BoundNames names{pattern->bound, allocReg(pattern, unsigned(pattern->bound.size))};
        {
            RegScope rs(this);
            uint8_t value = compilePatternValue(pattern, rs);
            compileBoundPattern(pattern, value, names, failed);
        }

        for (AstLocal* local : pattern->bound)
            pushLocal(local, *names.regOf(local), allocpc);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): compileBoundAlternatives for `pattern` itself or a
    // pattern nested in its fields, on the value in register `value`
    void compileBoundPattern(AstExprMatchPattern* pattern, uint8_t value, const BoundNames& names, std::vector<size_t>& failed)
    {
        std::vector<bool> boundByAny(names.locals.size);
        for (const AstPatternAlternative& alternative : pattern->alternatives)
            markBoundNames(alternative, names, boundByAny);

        bool bindsNames = std::find(boundByAny.begin(), boundByAny.end(), true) != boundByAny.end();
        if (!bindsNames)
        {
            compilePatternJumpsOn(pattern, value, failed, /* whenMatched= */ false);
            return;
        }

        std::vector<size_t> matched;
        for (size_t i = 0; i < pattern->alternatives.size; ++i)
        {
            const AstPatternAlternative& alternative = pattern->alternatives.data[i];
            bool last = i + 1 == pattern->alternatives.size;
            std::vector<size_t> next;
            compileAlternativeItselfJump(pattern, value, alternative, /* whenMatched= */ false, next);
            if (alternative.fields)
                compileBoundFields(pattern, value, *alternative.fields, names, next);
            if (alternative.rest)
                compileBoundRest(pattern, value, alternative, names);

            // the names that only other alternatives bind
            std::vector<bool> binds(names.locals.size);
            markBoundNames(alternative, names, binds);
            for (size_t name = 0; name < binds.size(); ++name)
            {
                if (boundByAny[name] && !binds[name])
                    bytecode.emitABC(LOP_LOADNIL, uint8_t(names.firstReg + name), 0, 0);
            }

            if (last)
            {
                failed.insert(failed.end(), next.begin(), next.end());
                break;
            }
            matched.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMP, 0, 0);
            patchJumps(pattern, next, bytecode.emitLabel());
        }
        patchJumps(pattern, matched, bytecode.emitLabel());
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): reads each of `fields` from `value` once, into the
    // register of the name it binds, then tests it
    void compileBoundFields(
        AstExprMatchPattern* pattern,
        uint8_t value,
        const AstDestructurePattern& fields,
        const BoundNames& names,
        std::vector<size_t>& failed
    )
    {
        for (size_t i = 0; i < fields.fields.size; ++i)
        {
            RegScope rs(this);
            const AstDestructurePattern& target = fields.fields.data[i].target;
            std::optional<uint8_t> name = names.regOf(target.local);
            uint8_t fieldValue = name ? *name : allocReg(pattern, 1u);
            compilePatternFieldRead(pattern, value, fields, i, fieldValue);

            if (target.test)
                compileBoundPattern(target.test, fieldValue, names, failed);
            compileBoundFields(pattern, fieldValue, target, names, failed);
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `.. as rest` in a bundle pattern means
    // `bundle.sub(value, count + 1)`
    void compileBoundRest(AstExprMatchPattern* pattern, uint8_t value, const AstPatternAlternative& alternative, const BoundNames& names)
    {
        RegScope rs(this);
        AstExprConstantNumber after(alternative.location, double(alternative.fields->fields.size + 1));
        uint8_t values = compileLibraryCall(this->names.getOrAdd("bundle"), this->names.getOrAdd("sub"), value, &after, pattern, rs);
        bytecode.emitABC(LOP_MOVE, *names.regOf(alternative.rest), values, 0);
    }

    // Luwu Destructuring (rfcs/destructuring.md): field `i` of `fields`, read from `value` into `target` the way the
    // pattern binds it: by name, by position, by index or by a written key
    // Luwu Destructuring (rfcs/destructuring.md): the most elements a pattern can test. LOP_GETPOSITIONAL
    // and LOP_GETTABLEN name the position in a one-byte operand. Luwu Tags (rfcs/tags.md): the last
    // operand value of LOP_GETPOSITIONAL is `.0` (LBC_POSITION_ZERO).
    static constexpr int kMaxPatternElements = 255;

    void compilePatternFieldRead(AstExprMatchPattern* pattern, uint8_t value, const AstDestructurePattern& fields, size_t i, uint8_t target)
    {
        const AstDestructureField& field = fields.fields.data[i];

        double position = double(i + 1);
        AstExprConstantNumber* written = field.keyExpr ? field.keyExpr->as<AstExprConstantNumber>() : nullptr;
        // `["max hp"] as hp` reads the key the way a name does
        AstExprConstantString* writtenName = field.keyExpr ? field.keyExpr->as<AstExprConstantString>() : nullptr;
        if (written && field.keyIsPosition)
            position = written->value;

        if ((fields.positional || field.keyIsPosition || fields.array) && position > kMaxPatternElements)
            CompileError::raise(
                field.keyLocation,
                "A pattern can test at most %d elements; read element %d with '[%d]' instead",
                kMaxPatternElements,
                int(position),
                int(position)
            );

        if (fields.positional || field.keyIsPosition)
        {
            bytecode.emitABC(LOP_GETPOSITIONAL, target, value, uint8_t(position - 1));
        }
        else if (fields.array)
        {
            bytecode.emitABC(LOP_GETTABLEN, target, value, uint8_t(position - 1));
        }
        else if (field.keyLocal)
        {
            RegScope rs(this);
            uint8_t key = compilePatternLocal(pattern, field.keyLocal, rs);
            bytecode.emitABC(LOP_GETTABLE, target, value, key);
        }
        else if (field.keyExpr && !writtenName)
        {
            RegScope rs(this);
            uint8_t key = compileExprAuto(field.keyExpr, rs);
            bytecode.emitABC(LOP_GETTABLE, target, value, key);
        }
        else
        {
            BytecodeBuilder::StringRef name = writtenName ? sref(writtenName->value) : sref(field.key);
            int32_t cid = bytecode.addConstantString(name);
            if (cid < 0)
                CompileError::raise(pattern->location, "Exceeded constant limit; simplify the code to compile");
            bytecode.emitABC(LOP_GETTABLEKS, target, value, uint8_t(BytecodeBuilder::getStringHash(name)));
            bytecode.emitAux(cid);
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a jump added to `jumps` that's taken when `value`
    // matches `alternative` itself (or with `whenMatched` false, when it doesn't), leaving any patterns in its fields out
    void compileAlternativeItselfJump(
        AstExprMatchPattern* pattern,
        uint8_t value,
        const AstPatternAlternative& alternative,
        bool whenMatched,
        std::vector<size_t>& jumps
    )
    {
        RegScope rs(this);
        setDebugLine(alternative.location);
        uint32_t notFlag = whenMatched ? 0 : 0x80000000;

        // Luwu try expressions: a result kept in registers is `Ok` or `Err` by its flag
        if (std::optional<bool> testsOk = tryResultVariantPattern(pattern, alternative))
        {
            AstLocal* result = pattern->subject ? pattern->subject : pattern->value->as<AstExprLocal>()->local;
            jumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(*testsOk == whenMatched ? LOP_JUMPIF : LOP_JUMPIFNOT, uint8_t(getLocalReg(result) + kTryResultOkFlag), 0);
            return;
        }

        switch (alternative.kind)
        {
        case AstPatternAlternative::Bundle:
        {
            compileBundleJump(pattern, value, alternative, whenMatched, jumps);
            return;
        }

        // The value is a plain table because objects have a separate type. Reading any key of a table works.
        case AstPatternAlternative::Table:
        {
            jumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMPXTYPE, value, 0);
            bytecode.emitAux(LBC_TYPE_TABLE | notFlag);
            return;
        }

        case AstPatternAlternative::Class:
        {
            // A name holding a constant (`const LIMIT = 10`) compares like the literal
            if (const Constant* cv = constants.find(alternative.operand); cv && cv->type != Constant::Type_Unknown)
            {
                compileEqualityJump(value, alternative.operand, whenMatched, rs, jumps);
                return;
            }

            // Luwu Integers (rfcs/integers.md): a mode of the `integer` library matches its integers, which `typeof` names
            if (std::optional<IntegerMode> mode = integerModeNamedBy(alternative.operand))
            {
                compileTypeofJump(pattern, value, integerModeSuffix(*mode), alternative.location, notFlag, rs, jumps);
                return;
            }

            uint8_t operand = compileExprAuto(alternative.operand, rs);

            // A name the compiler can't resolve may hold a class or any other value
            AstStatClass* decl = classBindingOf(alternative.operand);
            if (!decl)
            {
                jumps.push_back(bytecode.emitLabel());
                bytecode.emitAD(LOP_JUMPXMATCH, value, 0);
                bytecode.emitAux(uint32_t(operand) | notFlag);
                return;
            }

            bool classIsKnown = isClassBoundAt(decl, alternative.operand->location);
            jumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMPXISA, value, 0);
            bytecode.emitAux(uint32_t(operand) | (whenMatched ? LBC_JUMPXISA_JUMPIFINSTANCE : 0u) | (classIsKnown ? 0u : LBC_JUMPXISA_CHECKCLASS));
            return;
        }

        case AstPatternAlternative::Trait:
        {
            uint8_t result = compileLibraryCall(nameClass(), names.getOrAdd("implements"), value, alternative.operand, pattern, rs);
            jumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(whenMatched ? LOP_JUMPIF : LOP_JUMPIFNOT, result, 0);
            return;
        }

        case AstPatternAlternative::Tag:
        {
            std::optional<uint8_t> type = alternative.tagIsTypeof ? std::nullopt : jumpxTypeFor(alternative.tag);
            if (type)
            {
                jumps.push_back(bytecode.emitLabel());
                bytecode.emitAD(LOP_JUMPXTYPE, value, 0);
                bytecode.emitAux(*type | notFlag);
                return;
            }

            // `class` and `trait`: the name `type()` gives (or `typeof()`, for a builtin class)
            if (alternative.tagIsTypeof)
            {
                compileTypeofJump(pattern, value, alternative.tag.value, alternative.location, notFlag, rs, jumps);
                return;
            }

            uint8_t name = compileLibraryCall(names.getOrAdd("type"), std::nullopt, value, nullptr, pattern, rs);
            int32_t cid = bytecode.addConstantString(sref(alternative.tag));
            if (cid < 0)
                CompileError::raise(alternative.location, "Exceeded constant limit; simplify the code to compile");

            jumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMPXEQKS, name, 0);
            bytecode.emitAux(uint32_t(cid) | notFlag);
            return;
        }

        case AstPatternAlternative::Value:
        {
            // `None` (or `none`) is a primitive value, so its pattern checks the type and never reads the global
            AstExprGlobal* global = alternative.operand->as<AstExprGlobal>();
            if (global && (global->name == "None" || global->name == "none"))
            {
                jumps.push_back(bytecode.emitLabel());
                bytecode.emitAD(LOP_JUMPXTYPE, value, 0);
                bytecode.emitAux(LBC_TYPE_SYMNONE | notFlag);
                return;
            }

            // A literal or a name holding a constant
            compileEqualityJump(value, alternative.operand, whenMatched, rs, jumps);
            return;
        }
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a jump taken when `typeof(value)` is `name` (or isn't,
    // with `notFlag`)
    void compileTypeofJump(
        AstExprMatchPattern* pattern,
        uint8_t value,
        const char* name,
        const Location& location,
        uint32_t notFlag,
        RegScope& rs,
        std::vector<size_t>& jumps
    )
    {
        uint8_t result = compileLibraryCall(names.getOrAdd("typeof"), std::nullopt, value, nullptr, pattern, rs);
        int32_t cid = bytecode.addConstantString(sref(names.getOrAdd(name)));
        if (cid < 0)
            CompileError::raise(location, "Exceeded constant limit; simplify the code to compile");

        jumps.push_back(bytecode.emitLabel());
        bytecode.emitAD(LOP_JUMPXEQKS, result, 0);
        bytecode.emitAux(uint32_t(cid) | notFlag);
    }

    // Luwu: the JUMPXEQK* that compares a register with the constant `operand` folds to, and its aux constant
    std::pair<LuauOpcode, int32_t> getConstantEqualityJump(AstExpr* operand, const Constant& cv)
    {
        LuauOpcode opc = LOP_NOP;
        int32_t cid = -1;
        switch (cv.type)
        {
        case Constant::Type_Nil:
            opc = LOP_JUMPXEQKNIL;
            cid = 0;
            break;
        case Constant::Type_Boolean:
            opc = LOP_JUMPXEQKB;
            cid = cv.valueBoolean;
            break;
        case Constant::Type_Number:
            opc = LOP_JUMPXEQKN;
            cid = getConstantIndex(operand);
            break;
        case Constant::Type_String:
            opc = LOP_JUMPXEQKS;
            cid = getConstantIndex(operand);
            break;
        default:
            LUAU_ASSERT(!"Unexpected constant type");
        }

        if (cid < 0)
            CompileError::raise(operand->location, "Exceeded constant limit; simplify the code to compile");
        return {opc, cid};
    }

    // Luwu bundles: `.(a, b)` is `typeof(value) == "bundle" and #value == 2` (`>= 2` with `..`)
    void compileBundleJump(
        AstExprMatchPattern* pattern,
        uint8_t value,
        const AstPatternAlternative& alternative,
        bool whenMatched,
        std::vector<size_t>& jumps
    )
    {
        RegScope rs(this);
        std::vector<size_t> failed;

        uint8_t name = compileLibraryCall(names.getOrAdd("typeof"), std::nullopt, value, nullptr, pattern, rs);
        int32_t bundleName = bytecode.addConstantString(sref(names.getOrAdd("bundle")));
        size_t count = alternative.fields ? alternative.fields->fields.size : 0;
        int32_t countConstant = bytecode.addConstantNumber(double(count));
        if (bundleName < 0 || countConstant < 0)
            CompileError::raise(pattern->location, "Exceeded constant limit; simplify the code to compile");

        failed.push_back(bytecode.emitLabel());
        bytecode.emitAD(LOP_JUMPXEQKS, name, 0);
        bytecode.emitAux(uint32_t(bundleName) | 0x80000000);

        uint8_t size = allocReg(pattern, 1u);
        bytecode.emitABC(LOP_LENGTH, size, value, 0);
        if (alternative.openEnded)
        {
            // fewer values than the elements written
            uint8_t least = allocReg(pattern, 1u);
            emitLoadK(least, countConstant);
            failed.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMPIFLT, size, 0);
            bytecode.emitAux(least);
        }
        else
        {
            failed.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMPXEQKN, size, 0);
            bytecode.emitAux(uint32_t(countConstant) | 0x80000000);
        }

        if (!whenMatched)
        {
            jumps.insert(jumps.end(), failed.begin(), failed.end());
            return;
        }
        jumps.push_back(bytecode.emitLabel());
        bytecode.emitAD(LOP_JUMP, 0, 0);
        patchJumps(pattern, failed, bytecode.emitLabel());
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether a JUMPXEQK* can compare a register with
    // `cv`. Any other constant, such as a vector, is compared in a register.
    static bool hasConstantEqualityJump(const Constant& cv)
    {
        switch (cv.type)
        {
        case Constant::Type_Nil:
        case Constant::Type_Boolean:
        case Constant::Type_Number:
        case Constant::Type_String:
            return true;
        default:
            return false;
        }
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a jump added to `jumps` that's taken when `value`
    // equals `operand` (or with `whenMatched` false, when it doesn't). A constant `operand` is compared by JUMPXEQK*
    // when one fits.
    void compileEqualityJump(
        uint8_t value,
        AstExpr* operand,
        bool whenMatched,
        RegScope& rs,
        std::vector<size_t>& jumps
    )
    {
        if (const Constant* cv = constants.find(operand); cv && hasConstantEqualityJump(*cv))
        {
            auto [opc, cid] = getConstantEqualityJump(operand, *cv);
            jumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(opc, value, 0);
            bytecode.emitAux(uint32_t(cid) | (whenMatched ? 0 : 0x80000000));
            return;
        }

        uint8_t reg = compileExprAuto(operand, rs);
        jumps.push_back(bytecode.emitLabel());
        bytecode.emitAD(whenMatched ? LOP_JUMPIFEQ : LOP_JUMPIFNOTEQ, value, 0);
        bytecode.emitAux(reg);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `library.function(value, argument)`, or
    // `library(value)` with no function, on the global `library` even where a local shadows it, for the code at `site`.
    // Gives the register holding its first result. A builtin (`typeof`, `type`) gets the fastcall a written call would.
    uint8_t compileLibraryCall(
        AstName library,
        std::optional<AstName> function,
        uint8_t value,
        AstExpr* argument,
        AstNode* site,
        RegScope& rs
    )
    {
        unsigned argumentCount = argument ? 2 : 1;
        uint8_t base = allocReg(site, 1 + argumentCount);
        uint8_t argumentReg = uint8_t(base + 2);
        const Location& location = site->location;

        AstExprGlobal global(location, library);
        AstExprIndexName member(location, &global, function.value_or(AstName()), location, location.begin, '.');
        AstExpr* callee = function ? static_cast<AstExpr*>(&member) : &global;

        int bfid = -1;
        if (options.optimizationLevel >= 1)
            bfid = getBuiltinFunctionId(getBuiltin(callee, globals, variables), options);

        // the fastcall reads the argument, so it's computed first
        if (argument)
            compileExprTemp(argument, argumentReg);

        size_t fastcallLabel = 0;
        if (bfid >= 0)
        {
            fastcallLabel = bytecode.emitLabel();
            bytecode.emitABC(argument ? LOP_FASTCALL2 : LOP_FASTCALL1, uint8_t(bfid), value, 0);
            if (argument)
                bytecode.emitAux(argumentReg);
        }

        // the call the fastcall falls back to, which it skips when it succeeds
        bytecode.emitABC(LOP_MOVE, uint8_t(base + 1), value, 0);
        compileExprTemp(callee, base);

        if (bfid >= 0)
        {
            size_t callLabel = bytecode.emitLabel();
            if (!bytecode.patchSkipC(fastcallLabel, callLabel))
                CompileError::raise(location, "Exceeded jump distance limit; simplify the code to compile");
        }

        bytecode.emitABC(LOP_CALL, base, uint8_t(argumentCount + 1), 2);
        return base;
    }

    AstName nameClass()
    {
        return names.getOrAdd("class");
    }

    // Luwu Classes (rfcs/classes): does `region` write `local`, as LocalWrites defines a write?
    // Used to bound a `class.isinstance` proof to a region no same-frame write can cross (see
    // matchIsinstanceProvenLocal). Writes from a nested function can run whenever that function is called,
    // so they are ruled out separately by Variable::writtenByNestedFunction.
    bool regionWritesLocal(AstNode* region, AstLocal* local)
    {
        return localWrites.writesIn(moduleIndex, region, local);
    }

    // A proof established by an `assert` statement, and the entry it displaced. Statement lists collect
    // these as they go and put the previous entries back when the list ends, so the proof reaches exactly
    // the statements that follow the assert within that block (nested blocks included).
    struct AssertProof
    {
        AstLocal* local = nullptr;
        AstStatClass* previous = nullptr;
        // Luwu String Extensions (rfcs/string-extensions.md): an `assert(type(x) == "string")` proof instead of a class
        // one, and whether the local was proven a string before it
        bool stringProof = false;
        bool previousString = false;
        // Luwu Integers (rfcs/integers.md): an `assert(type(x) == "integer")` proof, which displaced `previousInteger`
        bool integer = false;
        bool previousInteger = false;
    };

    void noteAssertProof(AstStat* stat, const AstArray<AstStat*>& body, size_t index, std::vector<AssertProof>& proofs)
    {
        AstLocal* local = nullptr;

        if (AstStatClass* decl = matchAssertIsinstanceProof(stat, body, index, local))
        {
            AstStatClass** existing = isinstanceProvenLocals.find(local);
            proofs.push_back({local, existing ? *existing : nullptr});
            isinstanceProvenLocals[local] = decl;
        }
        else if (AstLocal* stringLocal = matchAssertStringProof(stat, body, index))
        {
            proofs.push_back({stringLocal, nullptr, /* stringProof= */ true, isStringProvenLocal(stringLocal)});
            stringProvenLocals[stringLocal] = true;
        }
        else if (AstLocal* integerLocal = usesIntegerProofs() ? integerProofs.provenByAssert(stat, body, index) : nullptr;
                 integerLocal && getLocalReg(integerLocal) >= 0)
        {
            AssertProof proof;
            proof.local = integerLocal;
            proof.integer = true;
            proof.previousInteger = integerProofs.setProven(integerLocal, true);
            proofs.push_back(proof);
        }
    }

    void restoreAssertProofs(std::vector<AssertProof>& proofs)
    {
        // DenseHashMap has no erase; a null entry means "not proven"
        for (size_t i = proofs.size(); i > 0; --i)
        {
            const AssertProof& proof = proofs[i - 1];

            if (proof.stringProof)
                stringProvenLocals[proof.local] = proof.previousString;
            else if (proof.integer)
                integerProofs.setProven(proof.local, proof.previousInteger);
            else
                isinstanceProvenLocals[proof.local] = proof.previous;
        }

        proofs.clear();
    }

    // Luwu String Extensions (rfcs/string-extensions.md): the local `expr` checks, when it is `type(x) == "string"` or
    // `typeof(x) == "string"` (either way round) for a local of this frame that no nested function writes. The caller
    // must also check that nothing in the proven region writes the local.
    AstLocal* matchTypeStringCheck(AstExpr* expr)
    {
        if (!FFlag::LuwuStringExtensions || !currentFunction)
            return nullptr;

        while (AstExprGroup* group = expr->as<AstExprGroup>())
            expr = group->expr;

        AstExprBinary* comparison = expr->as<AstExprBinary>();
        if (!comparison || comparison->op != AstExprBinary::CompareEq)
            return nullptr;

        AstExpr* typeCall = comparison->left;
        AstExpr* typeName = comparison->right;
        if (typeCall->is<AstExprConstantString>())
            std::swap(typeCall, typeName);

        AstExprConstantString* name = typeName->as<AstExprConstantString>();
        AstExprCall* call = typeCall->as<AstExprCall>();
        const int* bfid = call ? builtins.find(call) : nullptr;

        bool checksType = bfid && (*bfid == LBF_TYPE || *bfid == LBF_TYPEOF) && call->args.size == 1;
        bool checksString = name && std::string_view(name->value.data, name->value.size) == "string";
        if (!checksType || !checksString)
            return nullptr;

        AstExprLocal* le = call->args.data[0]->as<AstExprLocal>();
        if (!isFrameLocal(le))
            return nullptr;

        if (const Variable* v = variables.find(le->local); v && v->writtenByNestedFunction)
            return nullptr;

        return le->local;
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the check in `type(x) == "string" or return` (or `break`, `continue`)
    // written as a statement, a declaration's value or an assignment's value, which only completes when the check passes
    static AstExpr* orLeaveCheck(AstStat* stat)
    {
        if (AstStatExpr* statExpr = stat->as<AstStatExpr>())
        {
            AstExprBinary* orLeave = asOrLeave(statExpr->expr);
            return orLeave ? orLeave->left : nullptr;
        }

        const AstArray<AstExpr*>* values = nullptr;
        if (AstStatLocal* local = stat->as<AstStatLocal>())
            values = &local->values;
        else if (AstStatAssign* assign = stat->as<AstStatAssign>())
            values = &assign->values;

        for (size_t i = 0; values && i < values->size; ++i)
        {
            if (AstExprBinary* orLeave = asOrLeave(values->data[i]))
                return orLeave->left;
        }

        return nullptr;
    }

    // `assert(type(x) == "string")` as a statement proves `x` for the rest of the block. Only the builtin `assert`
    // counts: a module that reassigns the global gets no builtin id for it. `type(x) == "string" or return` proves the
    // same (see orLeaveCheck).
    AstLocal* matchAssertStringProof(AstStat* stat, const AstArray<AstStat*>& body, size_t index)
    {
        if (AstExpr* check = orLeaveCheck(stat))
        {
            AstLocal* local = matchTypeStringCheck(check);
            if (!local || bodyWritesLocal(body, index, local))
                return nullptr;

            return local;
        }

        AstStatExpr* statExpr = stat->as<AstStatExpr>();
        AstExprCall* call = statExpr ? statExpr->expr->as<AstExprCall>() : nullptr;
        const int* bfid = call ? builtins.find(call) : nullptr;
        if (!bfid || *bfid != LBF_ASSERT || call->args.size == 0)
            return nullptr;

        // a write in the assert's later arguments ends the proof too
        AstLocal* local = matchTypeStringCheck(call->args.data[0]);
        if (!local || bodyWritesLocal(body, index, local))
            return nullptr;

        return local;
    }

    // the same question for the tail of a statement list, which is the region an `assert` proves
    bool bodyWritesLocal(const AstArray<AstStat*>& body, size_t start, AstLocal* local)
    {
        return localWrites.writesInTail(moduleIndex, body, start, local);
    }

    // Luwu Classes (rfcs/classes): the class `expr` tests a local against, when it is exactly
    // `class.isinstance(<local of this frame>, <class declared in this module>)`. Establishing a proof
    // from it additionally requires a region no write can cross -- see the two callers.
    AstStatClass* matchIsinstanceCall(AstExpr* expr, AstLocal*& local)
    {
        if (!FFlag::LuwuClasses || !currentFunction)
            return nullptr;

        expr = unwrapGroup(expr);

        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `c is C` proves what `class.isinstance(c, C)` does
        if (AstExprMatchPattern* pattern = expr->as<AstExprMatchPattern>())
            return matchClassPattern(pattern, local);

        AstExprCall* call = expr->as<AstExprCall>();
        if (!call || call->args.size != 2)
            return nullptr;

        const int* bfid = builtins.find(call);
        if (!bfid || *bfid != LBF_CLASS_ISINSTANCE || !isKnownClassExpr(call->args.data[1]))
            return nullptr;

        AstExpr* value = call->args.data[0];
        value = unwrapGroup(value);

        AstExprLocal* le = value->as<AstExprLocal>();
        if (!isFrameLocal(le))
            return nullptr;

        return provableClass(le->local, call->args.data[1], local);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the class `pattern` tests a local against, when it's
    // exactly `c is C` for a local of this frame and a class declared in this module. In a `case` arm the local is the
    // `match`'s subject.
    AstStatClass* matchClassPattern(AstExprMatchPattern* pattern, AstLocal*& local)
    {
        if (pattern->negated || pattern->alternatives.size != 1)
            return nullptr;

        const AstPatternAlternative& alternative = pattern->alternatives.data[0];
        if (alternative.kind != AstPatternAlternative::Class || !isKnownClassExpr(alternative.operand))
            return nullptr;

        AstLocal* tested = pattern->subject;
        if (pattern->value)
        {
            AstExpr* value = pattern->value;
            while (AstExprGroup* group = value->as<AstExprGroup>())
                value = group->expr;

            AstExprLocal* le = value->as<AstExprLocal>();
            if (!isFrameLocal(le))
                return nullptr;
            tested = le->local;
        }
        else if (getLocalReg(tested) < 0)
        {
            return nullptr;
        }

        return provableClass(tested, alternative.operand, local);
    }

    // Luwu Classes (rfcs/classes): the class `classExpr` names, as what a check proves `tested` to be, unless a function
    // nested in this one can write `tested`
    AstStatClass* provableClass(AstLocal* tested, AstExpr* classExpr, AstLocal*& local)
    {
        // A write from a function nested inside this one runs whenever that closure is called. No region
        // of this function excludes it, so no proof about this local can stand.
        //
        // Writes in this frame are left to the callers. Each one has a location in the source, so a
        // caller only has to check that its region contains none of them.
        //
        // Getting this wrong is not a missed optimization: the inline site skips CHECKSELFCLASS for a
        // proven receiver, so a stale proof would read constant field offsets off whatever the local now
        // holds.
        if (Variable* v = variables.find(tested); v && v->writtenByNestedFunction)
            return nullptr;

        AstStatClass* decl = classBindingOf(classExpr);
        if (!decl)
            return nullptr;

        local = tested;
        return decl;
    }

    // The class an `if class.isinstance(c, C) then` condition proves its local to be for the branch it
    // guards. The proof is JUMPXISA's runtime check and lives exactly as long as the then-body
    // (compileStatIf restores the previous entry after compiling it), so writes outside that body cannot
    // invalidate it: one before the branch happened before the check tested the current value, and one
    // after cannot reach a use inside. A write *in* the body can, including one that only a later loop
    // iteration would see.
    AstStatClass* matchIsinstanceProvenLocal(AstExpr* condition, AstStat* thenBody, AstLocal*& local)
    {
        AstStatClass* decl = matchIsinstanceCall(condition, local);

        if (!decl || regionWritesLocal(thenBody, local))
            return nullptr;

        return decl;
    }

    // Luwu Classes (rfcs/classes): `assert(class.isinstance(c, C))` as a statement proves `c` for the
    // rest of the block, exactly as an `if class.isinstance(c, C) then` branch proves it for its body. Only a
    // fused assert proves anything: its JUMPXISA passes the check, and its failing path raises after the
    // assert call even when the environment's `assert` returns (compileAssertIsinstanceRecheck). The region is
    // the statements after this one, and a write in any of them (`bodyWritesLocal`) refuses the proof the same
    // way a write inside a then-body does.
    AstStatClass* matchAssertIsinstanceProof(AstStat* stat, const AstArray<AstStat*>& body, size_t index, AstLocal*& local)
    {
        if (!FFlag::LuwuClasses)
            return nullptr;

        // Luwu Guards (rfcs/control-flow/guards.md): `return if not class.isinstance(c, C)` leaves when the check fails,
        // so it proves `c` for the rest of the block just as the assert does. So does the `if` statement it means.
        if (AstStatIf* guard = stat->as<AstStatIf>())
        {
            bool leavesOnFailure = !guard->elsebody && guard->clauses.size == 0 && guard->thenbody->body.size == 1 &&
                                   alwaysTerminates(guard->thenbody->body.data[0]);
            AstExprUnary* negated = withoutGroups(guard->condition)->as<AstExprUnary>();
            bool checksFailure = negated && negated->op == AstExprUnary::Op::Not;

            AstStatClass* decl = leavesOnFailure && checksFailure ? matchIsinstanceCall(negated->expr, local) : nullptr;
            if (!decl || bodyWritesLocal(body, index + 1, local))
                return nullptr;

            return decl;
        }

        AstStatExpr* statExpr = stat->as<AstStatExpr>();
        if (!statExpr)
            return nullptr;

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `class.isinstance(c, C) or return` leaves when the check fails,
        // so it proves `c` for the rest of the block just as the assert does
        if (AstExprBinary* orLeave = asOrLeave(statExpr->expr))
        {
            AstStatClass* decl = matchIsinstanceCall(orLeave->left, local);

            if (!decl || bodyWritesLocal(body, index + 1, local))
                return nullptr;

            return decl;
        }

        AstExprCall* call = statExpr->expr->as<AstExprCall>();
        if (!call || call->args.size == 0)
            return nullptr;

        // an assert that isn't fused has no recheck after its call, so an `assert` that returns would enter the region
        if (!fusableAssertIsinstance(call))
            return nullptr;

        AstStatClass* decl = matchIsinstanceCall(call->args.data[0], local);

        if (!decl || bodyWritesLocal(body, index + 1, local))
            return nullptr;

        return decl;
    }

    // Luwu Integers (rfcs/integers.md): whether `type(x) == "integer"` proves anything in the code being compiled
    bool usesIntegerProofs() const
    {
        return FFlag::DebugLuwuIntegers && options.optimizationLevel >= 2 && currentFunction;
    }

    size_t compileCompareJump(AstExprBinary* expr, bool not_ = false)
    {
        RegScope rs(this);

        bool isEq = (expr->op == AstExprBinary::CompareEq || expr->op == AstExprBinary::CompareNe);
        AstExpr* left = expr->left;
        AstExpr* right = expr->right;

        bool operandIsConstant = isConstant(right);
        if (isEq && !operandIsConstant)
        {
            operandIsConstant = isConstant(left);
            if (operandIsConstant)
                std::swap(left, right);
        }

        // disable fast path for vectors and integers because supporting it would require a new opcode
        if (operandIsConstant && (isConstantVector(right) || (FFlag::DebugLuwuIntegers && isConstantInteger(right))))
            operandIsConstant = false;

        uint8_t rl = compileExprAuto(left, rs);

        if (isEq && operandIsConstant)
        {
            const Constant* cv = constants.find(right);
            LUAU_ASSERT(cv && cv->type != Constant::Type_Unknown);

            uint32_t flip = (expr->op == AstExprBinary::CompareEq) == not_ ? 0x80000000 : 0;
            auto [opc, cid] = getConstantEqualityJump(right, *cv);

            size_t jumpLabel = bytecode.emitLabel();

            bytecode.emitAD(opc, rl, 0);
            bytecode.emitAux(cid | flip);

            return jumpLabel;
        }
        else
        {
            LuauOpcode opc = getJumpOpCompare(expr->op, not_);

            uint8_t rr = compileExprAuto(right, rs);

            size_t jumpLabel = bytecode.emitLabel();

            if (expr->op == AstExprBinary::CompareGt || expr->op == AstExprBinary::CompareGe)
            {
                bytecode.emitAD(opc, rr, 0);
                bytecode.emitAux(rl);
            }
            else
            {
                bytecode.emitAD(opc, rl, 0);
                bytecode.emitAux(rr);
            }

            return jumpLabel;
        }
    }

    // Luwu Comparison Chaining: emits a jump for `rl op rr`, a relational comparison of two registers, taken when the
    // comparison is true (or when it's false, with `not_`)
    size_t emitRelationalJump(AstExprBinary::Op op, uint8_t rl, uint8_t rr, bool not_)
    {
        LuauOpcode opc = getJumpOpCompare(op, not_);

        size_t jumpLabel = bytecode.emitLabel();

        // `a > b` is `b < a`, and `a >= b` is `b <= a`
        if (op == AstExprBinary::CompareGt || op == AstExprBinary::CompareGe)
        {
            bytecode.emitAD(opc, rr, 0);
            bytecode.emitAux(rl);
        }
        else
        {
            bytecode.emitAD(opc, rl, 0);
            bytecode.emitAux(rr);
        }

        return jumpLabel;
    }

    // Luwu Comparison Chaining: whether evaluating `node` can't run any code, so it can't change a local
    bool isEvaluationSideEffectFree(AstExpr* node)
    {
        if (isConstant(node))
            return true;

        if (AstExprGroup* group = node->as<AstExprGroup>())
            return isEvaluationSideEffectFree(group->expr);

        return node->is<AstExprLocal>();
    }

    // Luwu Comparison Chaining: evaluates the operands of `chain` once each, left to right, and compares each pair as soon
    // as both of its operands are evaluated. Every comparison but the last jumps via `failJumps` when it's false. The
    // returned jump is the last comparison's: taken when it's true, or when it's false with `lastNot`.
    size_t compileCompareChainJumps(AstExprCompareChain* chain, std::vector<size_t>& failJumps, bool lastNot)
    {
        RegScope rs(this);

        uint8_t rl = compileExprAuto(chain->operands.data[0], rs);

        for (size_t i = 0;; ++i)
        {
            AstExprBinary::Op op = chain->ops.data[i];
            AstExpr* operand = chain->operands.data[i + 1];
            bool last = i + 1 == chain->ops.size;

            uint8_t rr;

            // A local in the middle of the chain is compared with the operand after it as well, and must keep the value
            // it was compared with first. Evaluating the next operand could assign the local through an upvalue.
            if (!last && getExprLocalReg(operand) >= 0 && !isEvaluationSideEffectFree(chain->operands.data[i + 2]))
            {
                rr = allocReg(operand, 1u);
                compileExprTemp(operand, rr);
            }
            else
            {
                rr = compileExprAuto(operand, rs);
            }

            if (last)
                return emitRelationalJump(op, rl, rr, lastNot);

            failJumps.push_back(emitRelationalJump(op, rl, rr, /* not_= */ true));

            rl = rr;
        }
    }

    void compileExprCompareChain(AstExprCompareChain* chain, uint8_t target)
    {
        std::vector<size_t> falseJumps;
        size_t lastJump = compileCompareChainJumps(chain, falseJumps, /* lastNot= */ true);
        falseJumps.push_back(lastJump);

        // every comparison is true; this skips over the next LOADB instruction because of "1" in the C slot
        bytecode.emitABC(LOP_LOADB, target, 1, 1);

        size_t falseLabel = bytecode.emitLabel();

        bytecode.emitABC(LOP_LOADB, target, 0, 0);

        patchJumps(chain, falseJumps, falseLabel);
    }

    int32_t getConstantNumber(AstExpr* node)
    {
        const Constant* c = constants.find(node);

        if (c && c->type == Constant::Type_Number)
        {
            int cid = bytecode.addConstantNumber(c->valueNumber);
            if (cid < 0)
                CompileError::raise(node->location, "Exceeded constant limit; simplify the code to compile");

            return cid;
        }

        return -1;
    }

    // Adds a class field default's value to the constant table. Only ever called for expressions
    // isConstantClassDefault accepted, and deliberately independent of the constant folder, which
    // doesn't run at -O0 -- a class must get the same defaults at every optimization level.
    int32_t addClassDefaultConstant(AstExpr* expr, bool negate = false)
    {
        expr = unwrapGroup(expr);

        if (AstExprUnary* unary = expr->as<AstExprUnary>(); unary && unary->op == AstExprUnary::Op::Minus)
            return addClassDefaultConstant(unary->expr, !negate);

        if (expr->is<AstExprConstantNil>())
            return bytecode.addConstantNil();

        if (AstExprConstantBool* b = expr->as<AstExprConstantBool>())
            return bytecode.addConstantBoolean(b->value);

        if (AstExprConstantNumber* n = expr->as<AstExprConstantNumber>())
            return bytecode.addConstantNumber(negate ? -n->value : n->value);

        if (AstExprConstantInteger* i = expr->as<AstExprConstantInteger>())
        {
            IntegerMode mode = IntegerMode(i->mode);
            return bytecode.addConstantInteger(negate ? wrapIntegerToMode(int64_t(0 - uint64_t(i->value)), mode) : i->value, mode);
        }

        if (AstExprConstantString* str = expr->as<AstExprConstantString>())
            return bytecode.addConstantString(sref(str->value));

        LUAU_ASSERT(!"Unexpected class field default constant");
        return -1;
    }

    int32_t getConstantIndex(AstExpr* node)
    {
        const Constant* c = constants.find(node);

        if (!c || c->type == Constant::Type_Unknown)
            return -1;

        int cid = -1;

        switch (c->type)
        {
        case Constant::Type_Nil:
            cid = bytecode.addConstantNil();
            break;

        case Constant::Type_Boolean:
            cid = bytecode.addConstantBoolean(c->valueBoolean);
            break;

        case Constant::Type_Number:
            cid = bytecode.addConstantNumber(c->valueNumber);
            break;

        case Constant::Type_Integer:
            cid = bytecode.addConstantInteger(c->valueInteger64, c->mode);
            break;

        case Constant::Type_Vectorf:
            cid = bytecode.addConstantVectorf(c->valueVectorf[0], c->valueVectorf[1], c->valueVectorf[2], c->valueVectorf[3]);
            break;

        case Constant::Type_Vectord:
            cid = bytecode.addConstantVectord(c->valueVectord[0], c->valueVectord[1], c->valueVectord[2], c->valueVectord[3]);
            break;

        case Constant::Type_String:
            cid = bytecode.addConstantString(sref(c->getString()));
            break;

        default:
            LUAU_ASSERT(!"Unexpected constant type");
            return -1;
        }

        if (cid < 0)
            CompileError::raise(node->location, "Exceeded constant limit; simplify the code to compile");

        return cid;
    }

    // compile expr to target temp register
    // if the expr (or not expr if onlyTruth is false) is truthy, jump via skipJump
    // if the expr (or not expr if onlyTruth is false) is falsy, fall through (target isn't guaranteed to be updated in this case)
    // if target is omitted, then the jump behavior is the same - skipJump or fallthrough depending on the truthiness of the expression
    void compileConditionValue(AstExpr* node, const uint8_t* target, std::vector<size_t>& skipJump, bool onlyTruth)
    {
        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the test of a `case name` arm is a literal `true`
        // that constant folding doesn't visit. Testing it would leave a path past the last arm where the result is never set.
        Constant literal;
        const Constant* cv = constants.find(node);
        if (AstExprConstantBool* expr = node->as<AstExprConstantBool>(); expr && !cv)
        {
            literal.type = Constant::Type_Boolean;
            literal.valueBoolean = expr->value;
            cv = &literal;
        }

        // Optimization: we don't need to compute constant values
        if (cv && cv->type != Constant::Type_Unknown)
        {
            // note that we only need to compute the value if it's truthy; otherwise we cal fall through
            if (cv->isTruthful() == onlyTruth)
            {
                if (target)
                    compileExprTemp(node, *target);

                skipJump.push_back(bytecode.emitLabel());
                bytecode.emitAD(LOP_JUMP, 0, 0);
            }
            return;
        }

        if (AstExprBinary* expr = node->as<AstExprBinary>())
        {
            switch (expr->op)
            {
            case AstExprBinary::And:
            case AstExprBinary::Or:
            {
                // disambiguation: there's 4 cases (we only need truthy or falsy results based on onlyTruth)
                // onlyTruth = 1: a and b transforms to a ? b : dontcare
                // onlyTruth = 1: a or b transforms to a ? a : b
                // onlyTruth = 0: a and b transforms to !a ? a : b
                // onlyTruth = 0: a or b transforms to !a ? b : dontcare
                if (onlyTruth == (expr->op == AstExprBinary::And))
                {
                    // we need to compile the left hand side, and skip to "dontcare" (aka fallthrough of the entire statement) if it's not the same as
                    // onlyTruth if it's the same then the result of the expression is the right hand side because of this, we *never* care about the
                    // result of the left hand side
                    std::vector<size_t> elseJump;
                    compileConditionValue(expr->left, nullptr, elseJump, !onlyTruth);

                    // fallthrough indicates that we need to compute & return the right hand side
                    // we use compileConditionValue again to process any extra and/or statements directly
                    compileConditionValue(expr->right, target, skipJump, onlyTruth);

                    size_t elseLabel = bytecode.emitLabel();

                    patchJumps(expr, elseJump, elseLabel);
                }
                else
                {
                    // we need to compute the left hand side first; note that we will jump to skipJump if we know the answer
                    compileConditionValue(expr->left, target, skipJump, onlyTruth);

                    // we will fall through if computing the left hand didn't give us an "interesting" result
                    // we still use compileConditionValue to recursively optimize any and/or/compare statements
                    compileConditionValue(expr->right, target, skipJump, onlyTruth);
                }
                return;
            }
            break;

            case AstExprBinary::CompareNe:
            case AstExprBinary::CompareEq:
            case AstExprBinary::CompareLt:
            case AstExprBinary::CompareLe:
            case AstExprBinary::CompareGt:
            case AstExprBinary::CompareGe:
            {
                if (target)
                {
                    // since target is a temp register, we'll initialize it to 1, and then jump if the comparison is true
                    // if the comparison is false, we'll fallthrough and target will still be 1 but target has unspecified value for falsy results
                    // when we only care about falsy values instead of truthy values, the process is the same but with flipped conditionals
                    bytecode.emitABC(LOP_LOADB, *target, onlyTruth ? 1 : 0, 0);
                }

                size_t jumpLabel = compileCompareJump(expr, /* not= */ !onlyTruth);

                skipJump.push_back(jumpLabel);
                return;
            }
            break;

            // fall-through to default path below
            default:;
            }
        }

        if (AstExprCompareChain* expr = node->as<AstExprCompareChain>())
        {
            // as with a single comparison, target only needs a value on the jump path: true when onlyTruth, false otherwise
            if (target)
                bytecode.emitABC(LOP_LOADB, *target, onlyTruth ? 1 : 0, 0);

            if (onlyTruth)
            {
                // jump when every comparison is true; fall through as soon as one is false
                std::vector<size_t> failJumps;
                skipJump.push_back(compileCompareChainJumps(expr, failJumps, /* lastNot= */ false));

                size_t failLabel = bytecode.emitLabel();
                patchJumps(expr, failJumps, failLabel);
            }
            else
            {
                // jump as soon as one comparison is false; fall through when every one is true
                size_t lastJump = compileCompareChainJumps(expr, skipJump, /* lastNot= */ true);
                skipJump.push_back(lastJump);
            }

            return;
        }

        if (AstExprUnary* expr = node->as<AstExprUnary>())
        {
            // if we *do* need to compute the target, we'd have to inject "not" ops on every return path
            // this is possible but cumbersome; so for now we only optimize not expression when we *don't* need the value
            if (!target && expr->op == AstExprUnary::Op::Not)
            {
                compileConditionValue(expr->expr, target, skipJump, !onlyTruth);
                return;
            }
        }

        // Luwu Classes (rfcs/classes): fuse `class.isinstance(x, C)` conditions into JUMPXISA
        if (AstExprCall* call = node->as<AstExprCall>())
        {
            if (tryCompileConditionIsinstance(call, target, skipJump, onlyTruth))
                return;
        }

        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern is a test-and-jump per alternative
        if (AstExprMatchPattern* pattern = node->as<AstExprMatchPattern>())
        {
            if (target)
                bytecode.emitABC(LOP_LOADB, *target, onlyTruth ? 1 : 0, 0);
            compilePatternJumps(pattern, skipJump, onlyTruth);
            return;
        }

        if (AstExprGroup* expr = node->as<AstExprGroup>())
        {
            compileConditionValue(expr->expr, target, skipJump, onlyTruth);
            return;
        }

        RegScope rs(this);
        uint8_t reg;

        if (target)
        {
            reg = *target;
            compileExprTemp(node, reg);
        }
        else
        {
            reg = compileExprAuto(node, rs);
        }

        skipJump.push_back(bytecode.emitLabel());
        bytecode.emitAD(onlyTruth ? LOP_JUMPIF : LOP_JUMPIFNOT, reg, 0);
    }

    // checks if compiling the expression as a condition value generates code that's faster than using compileExpr
    bool isConditionFast(AstExpr* node)
    {
        const Constant* cv = constants.find(node);

        if (cv && cv->type != Constant::Type_Unknown)
            return true;

        if (node->is<AstExprMatchPattern>())
            return true;

        if (AstExprBinary* expr = node->as<AstExprBinary>())
        {
            switch (expr->op)
            {
            case AstExprBinary::And:
            case AstExprBinary::Or:
                return true;

            case AstExprBinary::CompareNe:
            case AstExprBinary::CompareEq:
            case AstExprBinary::CompareLt:
            case AstExprBinary::CompareLe:
            case AstExprBinary::CompareGt:
            case AstExprBinary::CompareGe:
                return true;

            default:
                return false;
            }
        }

        if (node->is<AstExprCompareChain>())
            return true;

        if (AstExprGroup* expr = node->as<AstExprGroup>())
            return isConditionFast(expr->expr);

        return false;
    }

    void compileExprAndOr(AstExprBinary* expr, uint8_t target, bool targetTemp)
    {
        bool and_ = (expr->op == AstExprBinary::And);

        RegScope rs(this);

        // Optimization: when left hand side is a constant, we can emit left hand side or right hand side
        if (const Constant* cl = constants.find(expr->left); cl && cl->type != Constant::Type_Unknown)
        {
            compileExpr(and_ == cl->isTruthful() ? expr->right : expr->left, target, targetTemp);
            return;
        }

        // Note: two optimizations below can lead to inefficient codegen when the left hand side is a condition
        if (!isConditionFast(expr->left))
        {
            // Optimization: when right hand side is a local variable, we can use AND/OR
            if (int reg = getExprLocalReg(expr->right); reg >= 0)
            {
                uint8_t lr = compileExprAuto(expr->left, rs);
                uint8_t rr = uint8_t(reg);

                bytecode.emitABC(and_ ? LOP_AND : LOP_OR, target, lr, rr);
                return;
            }

            // Optimization: when right hand side is a constant, we can use ANDK/ORK
            int32_t cid = getConstantIndex(expr->right);

            if (cid >= 0 && cid <= 255)
            {
                uint8_t lr = compileExprAuto(expr->left, rs);

                bytecode.emitABC(and_ ? LOP_ANDK : LOP_ORK, target, lr, uint8_t(cid));
                return;
            }
        }

        // Optimization: if target is a temp register, we can clobber it which allows us to compute the result directly into it
        // If it's not a temp register, then something like `a = a > 1 or a + 2` may clobber `a` while evaluating left hand side, and `a+2` will break
        uint8_t reg = targetTemp ? target : allocReg(expr, 1u);

        std::vector<size_t> skipJump;
        compileConditionValue(expr->left, &reg, skipJump, /* onlyTruth= */ !and_);

        compileExprTemp(expr->right, reg);

        size_t moveLabel = bytecode.emitLabel();

        patchJumps(expr, skipJump, moveLabel);

        if (target != reg)
            bytecode.emitABC(LOP_MOVE, target, reg, 0);
    }

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md)
    void compileExprPop(AstExprPop* expr, uint8_t target)
    {
        RegScope rs(this);

        uint8_t container = compileExprAuto(expr->expr, rs);

        bytecode.emitABC(LOP_POP, target, container, 0);
    }

    // Luwu ok operators: tests whether the value in reg is ok, and returns the label of a jump taken when it is
    // (`jumpWhenOk`) or when it isn't
    size_t compileOkTestJump(AstNode* node, uint8_t reg, bool jumpWhenOk)
    {
        RegScope rs(this);
        uint8_t flag = allocReg(node, 1u);

        bytecode.emitABC(LOP_OKTEST, flag, reg, 0);

        size_t jumpLabel = bytecode.emitLabel();
        bytecode.emitAD(jumpWhenOk ? LOP_JUMPIF : LOP_JUMPIFNOT, flag, 0);
        return jumpLabel;
    }

    // Luwu ok operators: `x?` as a boolean, true when x is ok
    void compileExprOkTest(AstExprOkTest* expr, uint8_t target)
    {
        RegScope rs(this);
        uint8_t reg = allocReg(expr, 1u);
        compileExprTemp(expr->expr, reg);
        bytecode.emitABC(LOP_OKTEST, target, reg, 0);
    }

    // Luwu ok operators: `x?` in a chain. compileExprOkChain moves a failed step's value into the chain's target at the
    // chain's end.
    void compileExprOkStep(AstExprOkStep* expr, uint8_t target)
    {
        LUAU_ASSERT(!okChains.empty());

        compileExpr(expr->expr, target);

        size_t failLabel = compileOkTestJump(expr, target, /* jumpWhenOk= */ false);
        okChains.back()->failures.push_back({failLabel, target});
    }

    void compileExprOkChain(AstExprOkChain* expr, uint8_t target, bool targetTemp)
    {
        OkChain chain;
        okChains.push_back(&chain);
        compileExpr(expr->expr, target, targetTemp);
        okChains.pop_back();

        // A step that tested the target itself has nothing to move
        std::vector<size_t> doneJumps;
        std::vector<OkChainFailure> moves;
        for (const OkChainFailure& failure : chain.failures)
        {
            if (failure.reg == target)
                doneJumps.push_back(failure.jumpLabel);
            else
                moves.push_back(failure);
        }

        if (!moves.empty())
        {
            doneJumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMP, 0, 0);
        }

        for (size_t i = 0; i < moves.size(); ++i)
        {
            patchJump(expr, moves[i].jumpLabel, bytecode.emitLabel());
            bytecode.emitABC(LOP_MOVE, target, moves[i].reg, 0);

            // the last move falls through to the end
            if (i + 1 < moves.size())
            {
                doneJumps.push_back(bytecode.emitLabel());
                bytecode.emitAD(LOP_JUMP, 0, 0);
            }
        }

        patchJumps(expr, doneJumps, bytecode.emitLabel());
    }

    // Luwu ok operators: `left ? right`
    void compileExprOkCoalesce(AstExprOkCoalesce* expr, uint8_t target, bool targetTemp)
    {
        RegScope rs(this);

        // As for `or`: computing into a target that isn't a temporary could clobber a local the right side reads
        uint8_t reg = targetTemp ? target : allocReg(expr, 1u);

        compileExprTemp(expr->left, reg);
        size_t okLabel = compileOkTestJump(expr, reg, /* jumpWhenOk= */ true);
        compileExprTemp(expr->right, reg);
        patchJump(expr, okLabel, bytecode.emitLabel());

        if (target != reg)
            bytecode.emitABC(LOP_MOVE, target, reg, 0);
    }

    // Luwu ok operators: `var ?= value`, which evaluates var's table and key once, like a compound assignment
    void compileStatOkAssign(AstStatOkAssign* stat)
    {
        RegScope rs(this);

        LValue var = compileLValue(stat->var, rs);

        // Optimization: assign to locals directly
        uint8_t target = (var.kind == LValue::Kind_Local) ? var.reg : allocReg(stat, 1u);

        if (var.kind != LValue::Kind_Local)
            compileLValueUse(var, target, /* set= */ false, stat->var);

        size_t okLabel = compileOkTestJump(stat, target, /* jumpWhenOk= */ true);
        compileExpr(stat->value, target);

        if (var.kind != LValue::Kind_Local)
            compileAssign(var, target, stat->var);

        patchJump(stat, okLabel, bytecode.emitLabel());
    }

    void compileExprUnary(AstExprUnary* expr, uint8_t target)
    {
        RegScope rs(this);

        // Special case for integer constants, like -1000000000int. Luwu Integers (rfcs/integers.md): a bigint literal and
        // an unsigned one are negated at runtime, which grows or raises.
        AstExprConstantInteger* cint = expr->expr->as<AstExprConstantInteger>();
        bool negatedInteger = expr->op == AstExprUnary::Op::Minus && cint && isInlineIntegerConstant(cint, /* negated= */ true);
        if (negatedInteger)
        {
            IntegerMode mode = IntegerMode(cint->mode);
            int32_t cid = bytecode.addConstantInteger(wrapIntegerToMode(int64_t(0 - uint64_t(cint->value)), mode), mode);
            if (cid < 0)
                CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

            emitLoadK(target, cid);
            return;
        }

        // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): nothing can observe the table in `#{ for ... }`, so only
        // its length is computed and the table is never built
        AstExprTableComprehension* counted = expr->op == AstExprUnary::Op::Len ? expr->expr->as<AstExprTableComprehension>() : nullptr;
        if (counted && !counted->item->isMap() && !comprehensionReadsTable(counted))
            return compileComprehensionCount(counted, target);

        uint8_t re = compileExprAuto(expr->expr, rs);

        bytecode.emitABC(getUnaryOp(expr->op), target, re, 0);
    }

    static void unrollConcats(std::vector<AstExpr*>& args)
    {
        for (;;)
        {
            AstExprBinary* be = args.back()->as<AstExprBinary>();

            if (!be || be->op != AstExprBinary::Concat)
                break;

            args.back() = be->left;
            args.push_back(be->right);
        }
    }

    void compileExprBinary(AstExprBinary* expr, uint8_t target, bool targetTemp)
    {
        RegScope rs(this);

        switch (expr->op)
        {
        case AstExprBinary::Add:
        case AstExprBinary::Sub:
        case AstExprBinary::Mul:
        case AstExprBinary::Div:
        case AstExprBinary::FloorDiv:
        case AstExprBinary::Mod:
        case AstExprBinary::Pow:
        {
            int32_t rc = getConstantNumber(expr->right);

            if (rc >= 0 && rc <= 255)
            {
                uint8_t rl = compileExprAuto(expr->left, rs);

                bytecode.emitABC(getBinaryOpArith(expr->op, /* k= */ true), target, rl, uint8_t(rc));

                hintTemporaryExprRegType(expr->left, rl, LBC_TYPE_NUMBER, /* instLength */ 1);
            }
            else
            {
                if (expr->op == AstExprBinary::Sub || expr->op == AstExprBinary::Div)
                {
                    int32_t lc = getConstantNumber(expr->left);

                    if (lc >= 0 && lc <= 255)
                    {
                        uint8_t rr = compileExprAuto(expr->right, rs);
                        LuauOpcode op = (expr->op == AstExprBinary::Sub) ? LOP_SUBRK : LOP_DIVRK;

                        bytecode.emitABC(op, target, uint8_t(lc), uint8_t(rr));

                        hintTemporaryExprRegType(expr->right, rr, LBC_TYPE_NUMBER, /* instLength */ 1);
                        return;
                    }
                }
                else if (options.optimizationLevel >= 2 && (expr->op == AstExprBinary::Add || expr->op == AstExprBinary::Mul))
                {
                    // Optimization: replace k*r with r*k when r is known to be a number (otherwise metamethods may be called)
                    if (LuauBytecodeType* ty = exprTypes.find(expr))
                    {
                        // Note: for vectors, it only makes sense to do for a multiplication as number+vector is an error
                        if (*ty == LBC_TYPE_NUMBER || (*ty == LBC_TYPE_VECTOR && expr->op == AstExprBinary::Mul))
                        {
                            int32_t lc = getConstantNumber(expr->left);

                            if (lc >= 0 && lc <= 255)
                            {
                                uint8_t rr = compileExprAuto(expr->right, rs);

                                bytecode.emitABC(getBinaryOpArith(expr->op, /* k= */ true), target, rr, uint8_t(lc));

                                hintTemporaryExprRegType(expr->right, rr, LBC_TYPE_NUMBER, /* instLength */ 1);
                                return;
                            }
                        }
                    }
                }

                uint8_t rl = compileExprAuto(expr->left, rs);
                uint8_t rr = compileExprAuto(expr->right, rs);

                bytecode.emitABC(getBinaryOpArith(expr->op), target, rl, rr);

                hintTemporaryExprRegType(expr->left, rl, LBC_TYPE_NUMBER, /* instLength */ 1);
                hintTemporaryExprRegType(expr->right, rr, LBC_TYPE_NUMBER, /* instLength */ 1);
            }
        }
        break;

        case AstExprBinary::Concat:
        {
            std::vector<AstExpr*> args = {expr->left, expr->right};

            // unroll the tree of concats down the right hand side to be able to do multiple ops
            unrollConcats(args);

            uint8_t regs = allocReg(expr, unsigned(args.size()));

            for (size_t i = 0; i < args.size(); ++i)
                compileExprTempTop(args[i], uint8_t(regs + i));

            bytecode.emitABC(LOP_CONCAT, target, regs, uint8_t(regs + args.size() - 1));
        }
        break;

        case AstExprBinary::CompareNe:
        case AstExprBinary::CompareEq:
        case AstExprBinary::CompareLt:
        case AstExprBinary::CompareLe:
        case AstExprBinary::CompareGt:
        case AstExprBinary::CompareGe:
        {
            size_t jumpLabel = compileCompareJump(expr);

            // note: this skips over the next LOADB instruction because of "1" in the C slot
            bytecode.emitABC(LOP_LOADB, target, 0, 1);

            size_t thenLabel = bytecode.emitLabel();

            bytecode.emitABC(LOP_LOADB, target, 1, 0);

            patchJump(expr, jumpLabel, thenLabel);
        }
        break;

        case AstExprBinary::And:
        case AstExprBinary::Or:
        {
            compileExprAndOr(expr, target, targetTemp);
        }
        break;

        default:
            LUAU_ASSERT(!"Unexpected binary operation");
        }
    }

    // Luwu try expressions: an arm after a `try`, and the subject that holds the result it matches
    struct TriedArm
    {
        const AstMatchSubject& subject;
        const AstMatchArm& arm;
    };

    void compileExprIfElseAndOr(bool and_, uint8_t creg, AstExpr* other, uint8_t target)
    {
        int32_t cid = getConstantIndex(other);

        if (cid >= 0 && cid <= 255)
        {
            bytecode.emitABC(and_ ? LOP_ANDK : LOP_ORK, target, creg, uint8_t(cid));
        }
        else
        {
            RegScope rs(this);
            uint8_t oreg = compileExprAuto(other, rs);

            bytecode.emitABC(and_ ? LOP_AND : LOP_OR, target, creg, oreg);
        }
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): emits a `when` chain's clauses in order, adding a jump to `elseJumps` after
    // each one, taken when it fails. A binding gets a register of its own and stays pushed as a local; the caller
    // closes and pops the chain's locals (from `oldLocals`) after the branch.
    //
    // A plain `class.isinstance(c, C)` clause proves `c` for the clauses after it and for `branch`, as the condition
    // of an ordinary `if` proves it for its body (matchIsinstanceProvenLocal), unless one of them writes `c`. The
    // proofs go to `proofs`, and the caller puts the previous entries back after compiling the branch.
    //
    // Luwu try expressions: `triedArm` is set for the clauses of an arm after a `try`
    void compileIfClauses(
        const AstArray<AstIfClause>& clauses,
        std::vector<size_t>& elseJumps,
        AstNode* branch = nullptr,
        std::vector<AssertProof>* proofs = nullptr,
        const TriedArm* triedArm = nullptr
    )
    {
        for (size_t i = 0; i < clauses.size; ++i)
        {
            const AstIfClause& clause = clauses.data[i];
            if (triedArm && i == triedArm->arm.headClauses)
                compileTakesError(*triedArm, elseJumps);

            // Luwu try expressions: a result kept in registers (tryResultLocals) is an `Ok` or an `Err`, which are truthy,
            // so its binding always passes
            AstExprTry* tryResult = clause.declaration && tryResultLocals.contains(clause.local) ? withoutGroups(clause.expr)->as<AstExprTry>() : nullptr;
            if (tryResult)
            {
                compileStatLocalTryInRegisters(clause.declaration, tryResult);
                continue;
            }

            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the clauses after a pattern whose
            // alternatives bind declare the names that the pattern has read. A result kept in registers has no fields
            // to read again: its names are read by their clauses.
            AstExprMatchPattern* pattern = clause.local ? nullptr : clause.expr->as<AstExprMatchPattern>();
            bool readsNames = pattern && pattern->bound.size > 0 && !tryResultLocals.contains(pattern->subject);
            if (readsNames)
            {
                LUAU_ASSERT(i + pattern->bound.size < clauses.size);
                compileBoundAlternatives(pattern, elseJumps);
                i += pattern->bound.size;
                continue;
            }

            if (clause.local)
            {
                uint8_t reg = allocReg(clause.expr, 1u);
                uint32_t allocpc = bytecode.getDebugPC();

                compileExprTemp(clause.expr, reg);
                pushLocal(clause.local, reg, allocpc);

                if (clause.tested)
                {
                    elseJumps.push_back(bytecode.emitLabel());
                    bytecode.emitAD(LOP_JUMPIFNOT, reg, 0);
                }
            }
            else
            {
                compileConditionValue(clause.expr, nullptr, elseJumps, false);

                if (proofs)
                    noteChainIsinstanceProof(clauses, i, branch, *proofs);
            }
        }

        if (triedArm && clauses.size == triedArm->arm.headClauses)
            compileTakesError(*triedArm, elseJumps);
    }


    // Luwu try expressions: copies the `Err` of a failed result into `target`. In registers, the caller has checked that the
    // result is an error.
    void compileResultErr(AstLocal* result, uint8_t target)
    {
        int reg = getLocalReg(result);
        LUAU_ASSERT(reg >= 0);
        bytecode.emitABC(LOP_MOVE, target, uint8_t(tryResultLocals.contains(result) ? reg + 1 : reg), 0);
    }

    // Luwu try expressions: what an arm tests for as one line of source, such as `catch err is string`
    std::string armText(const AstMatchArm& arm)
    {
        if (!arm.pattern())
        {
            std::string keyword = arm.kind == AstMatchArm::Catch ? "catch" : "case";
            return arm.binding ? keyword + " " + arm.binding->name.value : keyword;
        }

        std::string text;
        for (char c : toStringCaseHead(arm))
        {
            bool space = c == ' ' || c == '\n' || c == '\r' || c == '\t';
            if (!space)
                text += c;
            else if (!text.empty() && text.back() != ' ')
                text += ' ';
        }
        return text;
    }

    // Luwu try expressions: once the pattern of an arm has matched, jumps to `elseJumps` when the result is an error that the
    // arm leaves alone (AstMatchArm::errors), before any `when` of the arm runs
    void compileTakesError(const TriedArm& tried, std::vector<size_t>& elseJumps)
    {
        if (tried.arm.errors == AstMatchArm::NoErrors)
            return;

        RegScope rs(this);
        AstLocal* result = tried.subject.local;
        setDebugLine(tried.arm.keywordLocation);

        // a `catch` has tested for an `Err` already
        std::optional<size_t> okJump;
        if (tryResultLocals.contains(result) && tried.arm.kind != AstMatchArm::Catch)
        {
            okJump = bytecode.emitLabel();
            bytecode.emitAD(LOP_JUMPIF, uint8_t(getLocalReg(result) + kTryResultOkFlag), 0);
        }

        // the result, then the arm's text for the traceback of a skipped error
        uint8_t takes = allocReg(tried.subject.tried, 2u);
        compileResultErr(result, takes);
        AstName text = names.getOrAdd(armText(tried.arm).c_str());
        int32_t cid = bytecode.addConstantString(sref(text));
        if (cid < 0)
            CompileError::raise(tried.arm.keywordLocation, "Exceeded constant limit; simplify the code to compile");
        emitLoadK(uint8_t(takes + 1), cid);
        uint8_t form = LBC_WRAPRESULT_TAKEFAILURE;
        if (tried.arm.errors == AstMatchArm::NamedErrors)
            form = LBC_WRAPRESULT_TAKENAMED;
        else if (tried.arm.errors == AstMatchArm::TestedFailures)
            form = LBC_WRAPRESULT_TAKETESTED;
        bytecode.emitABC(LOP_WRAPRESULT, takes, form, 0);
        elseJumps.push_back(bytecode.emitLabel());
        bytecode.emitAD(LOP_JUMPIFNOT, takes, 0);

        if (okJump)
            patchJump(tried.subject.tried, *okJump, bytecode.emitLabel());
    }

    // Luwu try expressions: raises the error again after the arms of a `try`. With `okTaken`, some arm takes every `Ok` and
    // only an error gets here. Otherwise an `Ok` jumps to `endJumps`.
    void compileRaiseUntaken(const AstMatchSubject& subject, bool okTaken, std::vector<size_t>& endJumps)
    {
        RegScope rs(this);
        setDebugLine(subject.tried);

        bool inRegisters = tryResultLocals.contains(subject.local);
        if (inRegisters && !okTaken)
        {
            endJumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMPIF, uint8_t(getLocalReg(subject.local) + kTryResultOkFlag), 0);
        }

        // `Err.raise` and the `Err`
        uint8_t raise = allocReg(subject.tried, 2u);
        compileResultErr(subject.local, raise);
        bytecode.emitABC(LOP_WRAPRESULT, raise, LBC_WRAPRESULT_RERAISE, 0);
        if (!inRegisters && !okTaken)
        {
            endJumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMPIFNOT, raise, 0);
        }
        bytecode.emitABC(LOP_CALL, raise, 2, 1);

        // the call never returns, but a function's code has to end in a RETURN
        if (okTaken)
        {
            closeLocals(0);
            bytecode.emitABC(LOP_RETURN, raise, 1, 0);
        }
    }

    void noteChainIsinstanceProof(const AstArray<AstIfClause>& clauses, size_t index, AstNode* branch, std::vector<AssertProof>& proofs)
    {
        AstLocal* local = nullptr;
        AstStatClass* decl = matchIsinstanceCall(clauses.data[index].expr, local);
        if (!decl || (branch && regionWritesLocal(branch, local)))
            return;

        for (size_t j = index + 1; j < clauses.size; ++j)
        {
            AstNode* later = clauses.data[j].declaration ? static_cast<AstNode*>(clauses.data[j].declaration) : clauses.data[j].expr;
            if (regionWritesLocal(later, local))
                return;
        }

        AstStatClass** existing = isinstanceProvenLocals.find(local);
        proofs.push_back({local, existing ? *existing : nullptr});
        isinstanceProvenLocals[local] = decl;
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): the lowest register among the captured locals from `start` up, or -1. A
    // clause can capture an earlier binding (`when run(function() x = nil end)`), and when a later clause fails the
    // else path has to close that upvalue too, because the binding's register is reused after the chain.
    int capturedLocalsReg(size_t start)
    {
        int reg = -1;

        for (size_t i = start; i < localStack.size(); ++i)
        {
            Local* l = locals.find(localStack[i]);
            LUAU_ASSERT(l);

            if (l->captured && (reg < 0 || l->reg < reg))
                reg = l->reg;
        }

        return reg;
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): compiles `clauses`, then the code they guard with `compileBranch`, which sees the
    // clauses' bindings and `class.isinstance` proofs. A `while` chain is its loop's header (Loop::compilingHeader). Closes
    // the bindings' upvalues when `closeAfter`, and pops them. Returns the register a failing clause's path closes
    // upvalues from, or -1 (capturedLocalsReg; see emitClauseFailureClose).
    template<typename CompileBranch>
    int compileGuardedBranch(
        const AstArray<AstIfClause>& clauses,
        std::vector<size_t>& elseJumps,
        AstNode* branch,
        bool loopHeader,
        bool closeAfter,
        CompileBranch&& compileBranch,
        const TriedArm* triedArm = nullptr
    )
    {
        size_t oldLocals = localStack.size();
        RegScope rs(this);

        std::vector<AssertProof> proofs;
        if (loopHeader)
            loops.back().compilingHeader = true;
        compileIfClauses(clauses, elseJumps, branch, &proofs, triedArm);
        if (loopHeader)
            loops.back().compilingHeader = false;

        compileBranch();
        restoreAssertProofs(proofs);

        int closeReg = capturedLocalsReg(oldLocals);
        if (closeAfter)
            closeLocals(oldLocals);
        popLocals(oldLocals);

        return closeReg;
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): the start of the path a failing clause jumps to
    void emitClauseFailureClose(int closeReg)
    {
        if (closeReg >= 0)
            bytecode.emitABC(LOP_CLOSEUPVALS, uint8_t(closeReg), 0, 0);
    }

    // Luwu Classes (rfcs/classes): compiles `thenBody` with `compileBranch`. The branch of `if class.isinstance(x, C)` knows
    // `x` is exactly a `C`, so `x.field` can use GETOBJECTMEMBER (see provenIsinstanceClass).
    template<typename CompileBranch>
    void compileProvenBranch(AstExpr* condition, AstStat* thenBody, CompileBranch&& compileBranch)
    {
        AstLocal* provenLocal = nullptr;
        AstStatClass* previousProvenClass = nullptr;

        if (AstStatClass* decl = matchIsinstanceProvenLocal(condition, thenBody, provenLocal))
        {
            AstStatClass** existing = isinstanceProvenLocals.find(provenLocal);
            previousProvenClass = existing ? *existing : nullptr;
            isinstanceProvenLocals[provenLocal] = decl;
        }

        compileBranch();

        // DenseHashMap has no erase; a null entry means "not proven"
        if (provenLocal)
            isinstanceProvenLocals[provenLocal] = previousProvenClass;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the header's declaration of the subject, if it has one.
    // The caller pops the subject's local.
    void compileMatchSubject(const AstMatchSubject& subject)
    {
        if (subject.declaration)
            compileStat(subject.declaration);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one arm with a condition. A failing test jumps past the
    // arm; a passing one runs `compileBranch` and jumps to the end of the `match` (into `endJumps`) unless the arm's block
    // always leaves. A statement arm with a plain `class.isinstance` test proves the class in its block, as an `if` does.
    template<typename CompileBranch>
    void compileMatchArm(
        AstNode* match,
        const AstMatchSubject& subject,
        const AstMatchArm& arm,
        std::vector<size_t>& endJumps,
        CompileBranch&& compileBranch
    )
    {
        LUAU_ASSERT(arm.condition);
        AstNode* branch = arm.value ? static_cast<AstNode*>(arm.value) : arm.body;
        bool terminates = arm.body && alwaysTerminates(arm.body);

        std::vector<size_t> elseJump;
        int closeReg = -1;
        if (arm.clauses.size != 0)
        {
            TriedArm tried{subject, arm};
            closeReg = compileGuardedBranch(
                arm.clauses, elseJump, branch, /* loopHeader */ false, /* closeAfter */ !terminates, compileBranch, subject.tried ? &tried : nullptr
            );
        }
        else
        {
            compileConditionValue(arm.condition, nullptr, elseJump, false);
            if (arm.body)
                compileProvenBranch(arm.condition, arm.body, compileBranch);
            else
                compileBranch();
        }

        if (!terminates)
        {
            endJumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMP, 0, 0);
        }

        size_t elseLabel = bytecode.emitLabel();
        emitClauseFailureClose(closeReg);
        patchJumps(match, elseJump, elseLabel);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a pattern's result as a boolean in `target`. One
    // alternative ends like a comparison (`LOADB 0 +1`, then `LOADB 1`), which native code turns into a single compare.
    // That shortcut assumes only the jump right before the two loads reaches them, so with several alternatives the
    // false result jumps over the true one instead.
    void compileExprMatchPattern(AstExprMatchPattern* expr, uint8_t target)
    {
        std::vector<size_t> matched;
        compilePatternJumps(expr, matched, /* whenMatched= */ true);

        std::vector<size_t> done;
        if (expr->alternatives.size == 1)
        {
            bytecode.emitABC(LOP_LOADB, target, 0, 1);
        }
        else
        {
            bytecode.emitABC(LOP_LOADB, target, 0, 0);
            done.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMP, 0, 0);
        }

        size_t matchedLabel = bytecode.emitLabel();
        bytecode.emitABC(LOP_LOADB, target, 1, 0);
        patchJumps(expr, matched, matchedLabel);
        patchJumps(expr, done, bytecode.emitLabel());
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the subject, then the arms as an if-else chain whose
    // branches compile into `target`. Only a `match` already reported for its missing `else` can match no arm; it gives
    // nil.
    void compileExprMatch(AstExprMatch* expr, uint8_t target, bool targetTemp)
    {
        RegScope rs(this);
        size_t oldLocals = localStack.size();
        compileMatchSubject(expr->subject);

        std::vector<size_t> endJumps;

        // Luwu ok operators: an ok subject of `x ? case ...` is the match's value, and only the other values reach the arms
        if (expr->okPosition)
        {
            // a subject the compiler folded to a constant has no register
            int subjectReg = getLocalReg(expr->subject.local);
            uint8_t subject = subjectReg >= 0 ? uint8_t(subjectReg) : allocReg(expr, 1u);
            if (subjectReg < 0)
            {
                const Constant* cv = locstants.find(expr->subject.local);
                if (cv && cv->type != Constant::Type_Unknown)
                {
                    compileExprConstant(expr, cv, subject);
                }
                else
                {
                    AstExprLocal read(expr->subject.value->location, expr->subject.local, /* upvalue= */ true);
                    compileExprTemp(&read, subject);
                }
            }

            size_t notOkLabel = compileOkTestJump(expr, subject, /* jumpWhenOk= */ false);
            bytecode.emitABC(LOP_MOVE, target, subject, 0);
            endJumps.push_back(bytecode.emitLabel());
            bytecode.emitAD(LOP_JUMP, 0, 0);
            patchJump(expr, notOkLabel, bytecode.emitLabel());
        }

        for (const AstMatchArm& arm : expr->arms)
        {
            auto compileValue = [&]()
            {
                compileExpr(arm.value, target, targetTemp);
            };

            if (arm.condition)
                compileMatchArm(expr, expr->subject, arm, endJumps, compileValue);
            else
                compileValue();
        }

        if (expr->subject.tried)
            compileRaiseUntaken(expr->subject, matchesEveryValue(expr->subject, expr->arms), endJumps);
        else if (!matchesEveryValue(expr->subject, expr->arms))
            bytecode.emitABC(LOP_LOADNIL, target, 0, 0);

        patchJumps(expr, endJumps, bytecode.emitLabel());
        closeLocals(oldLocals);
        popLocals(oldLocals);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the subject, then the arms as an `if` chain
    void compileStatMatch(AstStatMatch* stat)
    {
        RegScope rs(this);
        size_t oldLocals = localStack.size();
        compileMatchSubject(stat->subject);

        std::vector<size_t> endJumps;
        for (const AstMatchArm& arm : stat->arms)
        {
            auto compileBody = [&]()
            {
                compileStat(arm.body);
            };

            if (arm.condition)
                compileMatchArm(stat, stat->subject, arm, endJumps, compileBody);
            else
                compileBody();
        }

        if (stat->subject.tried)
            compileRaiseUntaken(stat->subject, matchesEveryValue(stat->subject, stat->arms), endJumps);

        patchJumps(stat, endJumps, bytecode.emitLabel());
        closeLocals(oldLocals);
        popLocals(oldLocals);
    }

    // Luwu If Local (rfcs/control-flow/if-local.md)
    void compileExprIfElseClauses(AstExprIfElse* expr, uint8_t target, bool targetTemp)
    {
        std::vector<size_t> elseJump;
        int closeReg = compileGuardedBranch(
            expr->clauses,
            elseJump,
            expr->trueExpr,
            /* loopHeader */ false,
            /* closeAfter */ true,
            [&]()
            {
                compileExpr(expr->trueExpr, target, targetTemp);
            }
        );

        size_t thenLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMP, 0, 0);

        size_t elseLabel = bytecode.emitLabel();
        emitClauseFailureClose(closeReg);

        compileExpr(expr->falseExpr, target, targetTemp);
        size_t endLabel = bytecode.emitLabel();

        patchJumps(expr, elseJump, elseLabel);
        patchJump(expr, thenLabel, endLabel);
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the block runs in place, and each `give` compiles its value into
    // `target`, closes the block's captured locals and jumps to the end, the way an inlined function's `return` does
    // (compileInlineReturn). `return`, `break` and `continue` leave through their usual paths: they close upvalues
    // from the local stack, which already holds the block's locals.
    void compileExprDo(AstExprDo* expr, uint8_t target, bool targetTemp, unsigned bundleSize = 0)
    {
        RegScope rs(this);

        // `x or give v` gives from the enclosing `do` expression's frame
        if (expr->shorthand)
        {
            compileStat(expr->body);
            return;
        }

        giveFrames.push_back({target, targetTemp, localStack.size(), {}, bundleSize});

        // The block always ends in a `give`, `return`, `break` or `continue`, so nothing falls through it
        LUAU_ASSERT(alwaysTerminates(expr->body));
        size_t oldLocals = localStack.size();
        if (AstStat* declaration = expr->repeatedDeclaration())
            compileStat(declaration);
        compileStat(expr->body);
        popLocals(oldLocals);

        // The last `give`'s jump goes to the very next instruction (see the same in compileInlinedCall)
        std::vector<size_t>& jumps = giveFrames.back().jumps;
        if (!jumps.empty() && jumps.back() == bytecode.emitLabel() - 1)
        {
            bytecode.undoEmit(LOP_JUMP);
            jumps.pop_back();
        }

        size_t endLabel = bytecode.emitLabel();
        patchJumps(expr, giveFrames.back().jumps, endLabel);

        giveFrames.pop_back();
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the comprehension's loop compiles like any loop, with its
    // item appending to the table (compileStatComprehensionItem). What makes it faster than the loop one would write by
    // hand is the sizing: the table is allocated for every element the source can produce, by NEWTABLE for a constant
    // range or by PRESIZETABLE at the loop's start (compileComprehensionPresize), so filling it never rehashes. An array
    // comprehension that skipped elements is trimmed afterwards, so it never holds more than twice what it uses, like a
    // table grown one element at a time.
    void compileExprTableComprehension(AstExprTableComprehension* expr, uint8_t target, bool targetTemp)
    {
        bool readsTable = comprehensionReadsTable(expr);
        if (options.optimizationLevel >= 2 && !readsTable && tryCompileConstantComprehension(expr, target))
            return;

        RegScope rs(this);

        bool isMap = expr->item->isMap();

        // The target can be a local the loop reads (`t = { for _, v in t do v }`), so the table is only written to it at the end
        uint8_t table = targetTemp ? target : allocReg(expr, 1u);
        uint8_t counter = isMap ? kInvalidReg : allocReg(expr, 1u);

        // Only a single clause's source says how many elements there are: a flattening comprehension grows as it goes
        AstStat* presizeLoop = expr->clauseCount == 1 ? expr->loop : nullptr;
        unsigned staticSize = 0;

        if (AstStatFor* range = presizeLoop ? presizeLoop->as<AstStatFor>() : nullptr)
        {
            double from = 0;
            double step = 0;
            int tripCount = getConstantTripCount(range, from, step);

            if (tripCount >= 0)
            {
                staticSize = std::min(unsigned(tripCount), unsigned(LBC_PRESIZE_RANGE_LIMIT));
                presizeLoop = nullptr;
            }
        }

        bool sized = presizeLoop || staticSize > 0;

        bytecode.addDebugRemark("allocation: table comprehension");

        if (isMap)
        {
            bytecode.emitABC(LOP_NEWTABLE, table, encodeHashSize(staticSize), 0);
            bytecode.emitAux(0);
        }
        else
        {
            bytecode.emitABC(LOP_NEWTABLE, table, 0, 0);
            bytecode.emitAux(staticSize);
            bytecode.emitABC(LOP_LOADN, counter, 0, 0);
        }

        size_t localsBefore = localStack.size();
        if (readsTable)
            pushLocal(expr->it, table, kDefaultAllocPc);

        comprehensionFrames.push_back({table, counter, presizeLoop, /* appendsByLength= */ readsTable && !isMap});
        compileStat(expr->loop);
        comprehensionFrames.pop_back();

        closeLocals(localsBefore);
        popLocals(localsBefore);

        // the counter only knows the length while APPENDTABLE is the only writer
        if (!isMap && sized && !readsTable)
            bytecode.emitABC(LOP_PRESIZETABLE, table, counter, LBC_PRESIZE_TRIM);

        if (table != target)
            bytecode.emitABC(LOP_MOVE, target, table, 0);
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): whether the comprehension reads `it`, the table it builds
    bool comprehensionReadsTable(AstExprTableComprehension* expr)
    {
        if (!expr->it)
            return false;

        bool found = false;
        moduleIndex.forEachIn<AstExprLocal>(
            expr->loop,
            [&](AstExprLocal* local)
            {
                found = found || local->local == expr->it;
            }
        );
        return found;
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the trip count of a numeric for whose bounds and step are
    // constants, with the first value and the step; -1 when they aren't constant (see getTripCount for the other -1 cases)
    int getConstantTripCount(AstStatFor* range, double& from, double& step)
    {
        Constant one = {Constant::Type_Number};
        one.valueNumber = 1.0;

        Constant fromc = getConstant(range->from);
        Constant toc = getConstant(range->to);
        Constant stepc = range->step ? getConstant(range->step) : one;

        bool constantRange = fromc.type == Constant::Type_Number && toc.type == Constant::Type_Number && stepc.type == Constant::Type_Number;
        if (!constantRange)
            return -1;

        from = fromc.valueNumber;
        step = stepc.valueNumber;
        return getTripCount(fromc.valueNumber, toc.valueNumber, stepc.valueNumber);
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): an array comprehension over a constant range whose item and
    // `when` conditions fold to constants on every iteration has nothing left to run at runtime. It compiles to what the
    // literal it builds compiles to: `{ for i = 1, 4 do i * 2 }` is `{ 2, 4, 6, 8 }`, a NEWTABLE and SETLISTs.
    bool tryCompileConstantComprehension(AstExprTableComprehension* expr, uint8_t target)
    {
        AstStatFor* range = expr->clauseCount == 1 ? expr->loop->as<AstStatFor>() : nullptr;
        if (!range || expr->item->isMap())
            return false;

        AstStatIf* guard = range->whenGuard;
        if (guard)
        {
            // a binding needs a register, so it can't fold away
            for (const AstIfClause& clause : guard->clauses)
                if (clause.declaration)
                    return false;
        }

        double from = 0;
        double step = 0;
        int tripCount = getConstantTripCount(range, from, step);

        if (tripCount < 0 || tripCount > kConstantComprehensionLimit)
            return false;

        if (Variable* lv = variables.find(range->var); lv && lv->written)
            return false;

        AstLocal* var = range->var;
        std::vector<Constant> values;
        bool foldable = true;

        // Local logs: the shared ones may hold an enclosing unrolled loop's or inlined call's changes
        Compile::ExprConstantChangeLog foldExprChanges;
        Compile::LocalConstantChangeLog foldLocalChanges;

        for (int iv = 0; iv < tripCount && foldable; ++iv)
        {
            spendBudget(range->location);

            locstants[var].type = Constant::Type_Number;
            // the first item keeps `from` exactly: `-0 + 0 * step` would be +0
            locstants[var].valueNumber = iv == 0 ? from : from + iv * step;

            // every fold records what it changes, so the state before the comprehension can be restored: a later item can
            // give a constant to a node the first one left unknown
            foldConstants(
                moduleIndex,
                constants,
                variables,
                locstants,
                builtinsFold,
                builtinsFoldLibraryK,
                options.vectorPrecision == 1,
                options.libraryMemberConstantCb,
                range,
                names,
                tableConstants,
                classConstants,
                &foldExprChanges,
                &foldLocalChanges
            );

            bool skipped = false;

            if (guard)
            {
                // a single plain `when` is the if's own condition, a chain is its clauses
                std::vector<AstExpr*> conditions;
                if (guard->clauses.size == 0)
                    conditions.push_back(guard->condition);
                for (const AstIfClause& clause : guard->clauses)
                    conditions.push_back(clause.expr);

                for (AstExpr* conditionExpr : conditions)
                {
                    Constant condition = getConstant(conditionExpr);
                    if (condition.type == Constant::Type_Unknown)
                    {
                        foldable = false;
                        break;
                    }

                    if (!condition.isTruthful())
                    {
                        skipped = true;
                        break;
                    }
                }
            }

            if (!foldable || skipped)
                continue;

            Constant value = getConstant(expr->item->value);
            if (value.type == Constant::Type_Unknown)
                foldable = false;
            else if (value.type != Constant::Type_Nil)
                values.push_back(value);
        }

        locstants[var].type = Constant::Type_Unknown;
        Compile::undoChanges(constants, foldExprChanges);
        Compile::undoChanges(locstants, foldLocalChanges);

        if (!foldable)
            return false;

        bytecode.addDebugRemark("allocation: table comprehension folded to %d constants", int(values.size()));

        // the items are constants, so nothing reads the target and the table can be built in it directly
        bytecode.emitABC(LOP_NEWTABLE, target, 0, 0);
        bytecode.emitAux(uint32_t(values.size()));

        RegScope rs(this);
        unsigned chunkSize = std::min(16u, unsigned(values.size()));
        uint8_t chunk = chunkSize ? allocReg(expr, chunkSize) : 0;

        for (size_t start = 0; start < values.size(); start += chunkSize)
        {
            size_t count = std::min(size_t(chunkSize), values.size() - start);

            for (size_t i = 0; i < count; ++i)
                compileExprConstant(expr->item->value, &values[start + i], uint8_t(chunk + i));

            bytecode.emitABC(LOP_SETLIST, target, chunk, uint8_t(count + 1));
            bytecode.emitAux(uint32_t(start + 1));
        }

        return true;
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `#{ for ... }`, which counts the items that aren't nil
    // without building the table (see ComprehensionFrame)
    void compileComprehensionCount(AstExprTableComprehension* expr, uint8_t target)
    {
        RegScope rs(this);

        // the target can be a local the loop reads, so the count is only written to it at the end
        uint8_t counter = allocReg(expr, 1u);
        bytecode.emitABC(LOP_LOADN, counter, 0, 0);

        comprehensionFrames.push_back({kInvalidReg, counter, nullptr});
        compileStat(expr->loop);
        comprehensionFrames.pop_back();

        bytecode.emitABC(LOP_MOVE, target, counter, 0);
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): sizes the comprehension's table from the loop whose
    // registers start at `regs`, when that loop is the one its frame sizes from
    void compileComprehensionPresize(AstStat* loop, uint8_t regs, bool range)
    {
        if (comprehensionFrames.empty() || comprehensionFrames.back().presizeLoop != loop)
            return;

        const ComprehensionFrame& frame = comprehensionFrames.back();
        bool isMap = frame.counter == kInvalidReg;

        uint8_t form = 0;
        if (range)
            form = isMap ? LBC_PRESIZE_RANGE_HASH : LBC_PRESIZE_RANGE_ARRAY;
        else
            form = isMap ? LBC_PRESIZE_ITER_HASH : LBC_PRESIZE_ITER_ARRAY;

        bytecode.emitABC(LOP_PRESIZETABLE, frame.table, regs, form);
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): one element. A nil value adds nothing, which is also how an
    // `if c then v else nil` item filters.
    void compileStatComprehensionItem(AstStatComprehensionItem* stat)
    {
        LUAU_ASSERT(!comprehensionFrames.empty());
        // A copy: compiling the item can push a nested comprehension's frame, which may reallocate the vector
        ComprehensionFrame frame = comprehensionFrames.back();

        RegScope rs(this);

        if (frame.table == kInvalidReg)
        {
            LUAU_ASSERT(!stat->isMap());
            compileComprehensionCountItem(stat, frame.counter, rs);
            return;
        }

        // A `do` item whose `give`s write keys gives nothing itself: each `give` stores its key (compileStatGive)
        if (stat->givenItems.size != 0)
        {
            compileExprAuto(stat->value, rs);
            return;
        }

        // the key is evaluated before the value, as in a table constructor
        uint8_t key = stat->key ? compileExprAuto(stat->key, rs) : kInvalidReg;
        uint8_t value = compileExprAuto(stat->value, rs);

        if (!stat->key && !frame.appendsByLength)
        {
            bytecode.emitABC(LOP_APPENDTABLE, frame.table, value, frame.counter);
            return;
        }

        size_t skipLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMPXEQKNIL, value, 0);
        bytecode.emitAux(0);

        if (!stat->key)
        {
            // `it` can change the table's length, so the next element goes after whatever is there (table.insert's rule)
            uint8_t index = allocReg(stat, 1u);
            bytecode.emitABC(LOP_LENGTH, index, frame.table, 0);
            emitAddOne(stat, index, index);
            bytecode.emitABC(LOP_SETTABLE, value, frame.table, index);
        }
        else if (stat->accumulate)
            compileComprehensionAccumulate(stat, frame.table, key, value);
        else
            bytecode.emitABC(LOP_SETTABLE, value, frame.table, key);

        size_t endLabel = bytecode.emitLabel();
        patchJump(stat, skipLabel, endLabel);
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): an item of `#{ for ... }`: counted unless it is nil
    void compileComprehensionCountItem(AstStatComprehensionItem* stat, uint8_t counter, RegScope& rs)
    {
        // a constant has no side effects to keep, so a non-nil one just counts and a nil one does nothing
        const Constant* constant = constants.find(stat->value);
        bool knownNil = constant && constant->type == Constant::Type_Nil;
        bool knownValue = constant && constant->type != Constant::Type_Unknown && !knownNil;

        if (knownNil)
            return;

        size_t skipLabel = 0;
        if (!knownValue)
        {
            uint8_t value = compileExprAuto(stat->value, rs);
            skipLabel = bytecode.emitLabel();
            bytecode.emitAD(LOP_JUMPXEQKNIL, value, 0);
            bytecode.emitAux(0);
        }

        emitAddOne(stat, counter, counter);

        if (!knownValue)
            patchJump(stat, skipLabel, bytecode.emitLabel());
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `target = source + 1`
    void emitAddOne(AstNode* node, uint8_t target, uint8_t source)
    {
        int32_t one = bytecode.addConstantNumber(1.0);
        if (one < 0)
            CompileError::raise(node->location, "Exceeded constant limit; simplify the code to compile");

        if (one <= 255)
        {
            bytecode.emitABC(LOP_ADDK, target, source, uint8_t(one));
        }
        else
        {
            RegScope rs(this);
            uint8_t step = allocReg(node, 1u);
            bytecode.emitABC(LOP_LOADN, step, 1, 0);
            bytecode.emitABC(LOP_ADD, target, source, step);
        }
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `[key] op= value`. The key's current value is combined
    // with the new one; an absent key stores the value itself (negated for -=)
    void compileComprehensionAccumulate(AstStatComprehensionItem* stat, uint8_t table, uint8_t key, uint8_t value)
    {
        RegScope rs(this);
        AstExprBinary::Op op = *stat->accumulate;

        uint8_t current = allocReg(stat, 1u);
        bytecode.emitABC(LOP_GETTABLE, current, table, key);

        size_t absentLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMPXEQKNIL, current, 0);
        bytecode.emitAux(0);

        if (op == AstExprBinary::Concat)
        {
            // CONCAT reads a run of consecutive registers
            uint8_t pair = allocReg(stat, 2u);
            bytecode.emitABC(LOP_MOVE, pair, current, 0);
            bytecode.emitABC(LOP_MOVE, uint8_t(pair + 1), value, 0);
            bytecode.emitABC(LOP_CONCAT, current, pair, uint8_t(pair + 1));
        }
        else
        {
            bytecode.emitABC(getBinaryOpArith(op), current, current, value);
        }

        bytecode.emitABC(LOP_SETTABLE, current, table, key);

        size_t doneLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMP, 0, 0);

        patchJump(stat, absentLabel, bytecode.emitLabel());

        if (op == AstExprBinary::Sub)
        {
            bytecode.emitABC(LOP_MINUS, current, value, 0);
            bytecode.emitABC(LOP_SETTABLE, current, table, key);
        }
        else
        {
            bytecode.emitABC(LOP_SETTABLE, value, table, key);
        }

        patchJump(stat, doneLabel, bytecode.emitLabel());
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md)
    void compileStatGive(AstStatGive* stat)
    {
        LUAU_ASSERT(!giveFrames.empty());

        // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `give [k] = v` stores into the comprehension's table
        // instead of writing the target
        if (stat->item)
        {
            compileStatComprehensionItem(stat->item);
        }
        else
        {
            // Each `give` writes the target only once, right before it jumps out: the target can be a live local that the
            // block still reads (`x = do ... give x + 1`), so it's never used as scratch before that
            RegScope rs(this);
            GiveFrame& frame = giveFrames.back();
            if (frame.bundleSize > 0)
                compileBundleElements(stat->value->as<AstExprCall>(), frame.target);
            else
                compileExpr(stat->value, frame.target, frame.targetTemp);
        }

        closeLocals(giveFrames.back().localOffset);

        giveFrames.back().jumps.push_back(bytecode.emitLabel());
        bytecode.emitAD(LOP_JUMP, 0, 0);
    }

    void compileExprIfElse(AstExprIfElse* expr, uint8_t target, bool targetTemp)
    {
        if (expr->clauses.size != 0)
            return compileExprIfElseClauses(expr, target, targetTemp);

        if (isConstant(expr->condition))
        {
            if (isConstantTrue(expr->condition))
            {
                compileExpr(expr->trueExpr, target, targetTemp);
            }
            else
            {
                compileExpr(expr->falseExpr, target, targetTemp);
            }
        }
        else
        {
            // Optimization: convert some if..then..else expressions into and/or when the other side has no side effects and is very cheap to compute
            // if v then v else e => v or e
            // if v then e else v => v and e
            if (int creg = getExprLocalReg(expr->condition); creg >= 0)
            {
                if (creg == getExprLocalReg(expr->trueExpr) && (getExprLocalReg(expr->falseExpr) >= 0 || isConstant(expr->falseExpr)))
                    return compileExprIfElseAndOr(/* and_= */ false, uint8_t(creg), expr->falseExpr, target);
                else if (creg == getExprLocalReg(expr->falseExpr) && (getExprLocalReg(expr->trueExpr) >= 0 || isConstant(expr->trueExpr)))
                    return compileExprIfElseAndOr(/* and_= */ true, uint8_t(creg), expr->trueExpr, target);
            }

            std::vector<size_t> elseJump;
            compileConditionValue(expr->condition, nullptr, elseJump, false);
            compileExpr(expr->trueExpr, target, targetTemp);

            // Jump over else expression evaluation
            size_t thenLabel = bytecode.emitLabel();
            bytecode.emitAD(LOP_JUMP, 0, 0);

            size_t elseLabel = bytecode.emitLabel();
            compileExpr(expr->falseExpr, target, targetTemp);
            size_t endLabel = bytecode.emitLabel();

            patchJumps(expr, elseJump, elseLabel);
            patchJump(expr, thenLabel, endLabel);
        }
    }

    // Luwu try expressions: a result kept in registers (see tryResultLocals) holds its value or error at the first, the
    // `Err` of an error at the second, and in the last whether it's an `ok`. The `Err` is nil when nothing reads it.
    static constexpr unsigned kTryResultRegisters = LBC_TRYRESULT_OKFLAG + 1;
    static constexpr uint8_t kTryResultOkFlag = LBC_TRYRESULT_OKFLAG;

    // Luwu try expressions: evaluates expr into reg in a protected range. When that raises an error, the VM puts the error
    // in reg and the `Err` for it in the next register, then resumes at the handler. The result is an `Ok` or `Err` object
    // (see LOP_WRAPRESULT), or with `inRegisters` the flag in reg + kTryResultOkFlag.
    void compileTryRange(AstExprTry* expr, uint8_t reg, bool inRegisters)
    {

        // The registers after reg are free while expr runs: the VM writes them only once expr has raised, and the flag
        // is written once it hasn't. So expr computes at reg as if it were the top, which spares a call's result a move.
        size_t startLabel = bytecode.emitLabel();
        tryRangeDepth++;
        compileExprTempTop(expr->expr, reg);
        tryRangeDepth--;
        size_t endLabel = bytecode.emitLabel();

        if (inRegisters)
        {
            // LOADB's jump skips the handler, which is the next instruction
            bytecode.emitABC(LOP_LOADB, uint8_t(reg + kTryResultOkFlag), 1, 1);
            size_t handlerLabel = bytecode.emitLabel();
            // the traceback of an error that passes this `try` has the handler's line
            setDebugLine(expr);
            bytecode.emitABC(LOP_LOADB, uint8_t(reg + kTryResultOkFlag), 0, 0);
            // arms choose which errors they take, and read the `Err` for it
            uint8_t flags = expr->hasArms ? LBC_TRYRANGE_NEEDSERR : LBC_TRYRANGE_FAILURESONLY;
            bytecode.pushTryRange(uint32_t(startLabel), uint32_t(endLabel), uint32_t(handlerLabel), reg, flags);
            return;
        }

        bytecode.emitABC(LOP_WRAPRESULT, reg, LBC_WRAPRESULT_OK, 0);
        size_t jumpLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMP, 0, 0);

        size_t handlerLabel = bytecode.emitLabel();
        setDebugLine(expr);
        bytecode.emitABC(LOP_WRAPRESULT, reg, LBC_WRAPRESULT_ERR, 0);

        size_t doneLabel = bytecode.emitLabel();
        patchJump(expr, jumpLabel, doneLabel);
        uint8_t flags = expr->hasArms ? LBC_TRYRANGE_NEEDSERR : LBC_TRYRANGE_NEEDSERR | LBC_TRYRANGE_FAILURESONLY;
        bytecode.pushTryRange(uint32_t(startLabel), uint32_t(endLabel), uint32_t(handlerLabel), reg, flags);
    }

    // Luwu try expressions: `try expr` evaluates expr in fresh registers, so that nothing the range writes is live outside
    // it
    void compileExprTry(AstExprTry* expr, uint8_t target)
    {
        RegScope rs(this);

        // the value or the caught error, then the error's `Err`
        uint8_t reg = allocReg(expr, 2u);
        compileTryRange(expr, reg, /* inRegisters= */ false);

        if (target != reg)
            bytecode.emitABC(LOP_MOVE, target, reg, 0);
    }

    // Luwu try expressions: `local r = try expr` for a result only ever read through its fields (see tryResultLocals)
    void compileStatLocalTryInRegisters(AstStatLocal* stat, AstExprTry* expr)
    {
        // note: allocReg in this case allocates into parent block register, as compileStatLocal does
        uint8_t reg = allocReg(stat, kTryResultRegisters);
        uint32_t allocpc = bytecode.getDebugPC();

        compileTryRange(expr, reg, /* inRegisters= */ true);
        pushLocal(stat->vars.data[0], reg, allocpc);
    }

    // The index of a result's field in this order: the value or error, then the module, line, and traceback of an `Err`.
    // -1 for a name that isn't a field.
    static int tryResultField(AstName name)
    {
        if (name == "value" || name == "error")
            return 0;
        if (name == "module")
            return 1;
        if (name == "line")
            return 2;
        if (name == "traceback")
            return 3;
        return -1;
    }

    // Luwu try expressions: `r:ok()`, `r:err()`, and `r:expect()` with no message or a constant one: the methods a result
    // kept in registers answers itself. Gives the method and sets `local` to r.
    static AstExprIndexName* tryResultMethodCall(AstExprCall* call, AstExprLocal*& local)
    {
        AstExprIndexName* method = call->self ? call->func->as<AstExprIndexName>() : nullptr;
        local = method ? method->expr->as<AstExprLocal>() : nullptr;
        if (!local || local->upvalue)
            return nullptr;

        if (method->index == "ok" || method->index == "err")
            return call->args.size == 0 ? method : nullptr;

        // skipping the message on an ok can't skip anything it does
        bool constantMessage = call->args.size == 1 && call->args.data[0]->is<AstExprConstantString>();
        if (method->index == "expect" && (call->args.size == 0 || constantMessage))
            return method;

        return nullptr;
    }

    // Luwu try expressions: which result class `cls` names, when it certainly names one: true for `Ok`, false for `Err`.
    // A result kept in registers has no object to test against a class, so this is where the compiler assumes `cls` is
    // the builtin class. It only does where it folds builtins (optimization level 2), which assumes the same of `math`.
    // `cls` resolves through aliases (getBuiltin), so `local Success = Ok` works. Renaming or moving `Ok` and `Err`
    // changes the names here and in getBuiltinFunctionId (Builtins.cpp), and nothing else.
    std::optional<bool> builtinResultVariant(AstExpr* cls)
    {
        if (!builtinsFold)
            return std::nullopt;

        Builtin builtin = getBuiltin(cls, globals, variables);
        if (builtin.isGlobal("Ok"))
            return true;
        if (builtin.isGlobal("Err"))
            return false;
        return std::nullopt;
    }

    // Luwu try expressions: `class.isinstance(r, Ok)` or `class.isinstance(r, Err)`, which a result kept in registers
    // answers from its flag. `is Ok(value)` desugars to it. Gives whether it tests for Ok and sets `local` to r.
    std::optional<bool> tryResultVariantTest(AstExprCall* call, AstExprLocal*& local)
    {
        const int* bfid = builtins.find(call);
        if (!bfid || *bfid != LBF_CLASS_ISINSTANCE || call->args.size != 2)
            return std::nullopt;

        local = call->args.data[0]->as<AstExprLocal>();
        if (!local || local->upvalue)
            return std::nullopt;

        return builtinResultVariant(call->args.data[1]);
    }

    // Luwu try expressions: whether `alternative` of `pattern` is `Ok` or `Err` matched against a result kept in registers,
    // and if so, whether it's `Ok`
    std::optional<bool> tryResultVariantPattern(AstExprMatchPattern* pattern, const AstPatternAlternative& alternative)
    {
        AstExprLocal* local = pattern->value ? pattern->value->as<AstExprLocal>() : nullptr;
        AstLocal* result = pattern->subject ? pattern->subject : (local && !local->upvalue ? local->local : nullptr);
        if (!result || !tryResultLocals.contains(result) || alternative.kind != AstPatternAlternative::Class)
            return std::nullopt;
        return builtinResultVariant(alternative.operand);
    }

    // Luwu try expressions: a method call or a variant test that a result kept in registers answers itself
    bool isTryResultCall(AstExprCall* call)
    {
        AstExprLocal* local = nullptr;
        if (tryResultMethodCall(call, local) && tryResultLocals.contains(local->local))
            return true;

        return tryResultVariantTest(call, local) && tryResultLocals.contains(local->local);
    }

    // Luwu try expressions: the result of a variant test (tryResultVariantTest) into `target`. The flag is true for an
    // ok, so testing for err negates it.
    void compileTryResultVariantTest(bool testsOk, uint8_t reg, uint8_t target)
    {
        bytecode.emitABC(testsOk ? LOP_MOVE : LOP_NOT, target, uint8_t(reg + kTryResultOkFlag), 0);
    }

    // Luwu try expressions: a method of a try result kept in registers. `ok` and `err` are a RESULTGET. `expect` gives an
    // ok's value, and on an err builds the object and calls its `expect`, which raises.
    void compileTryResultMethod(AstExprCall* call, AstExprIndexName* method, uint8_t reg, uint8_t target)
    {
        // The error that `err` returns and `expect` raises needs the `Err` to keep the traceback of the first raise
        if (method->index != "ok")
            bytecode.requireTryErr(reg);

        if (method->index != "expect")
        {
            bytecode.emitABC(LOP_RESULTGET, target, reg, method->index == "ok" ? LBC_RESULTGET_OK : LBC_RESULTGET_ERR);
            return;
        }

        size_t errJump = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMPIFNOT, uint8_t(reg + kTryResultOkFlag), 0);
        bytecode.emitABC(LOP_MOVE, target, reg, 0);
        size_t doneJump = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMP, 0, 0);

        size_t errLabel = bytecode.emitLabel();
        {
            RegScope rs(this);

            uint8_t object = allocReg(call, 2u);
            for (uint8_t i = 0; i < 2; ++i)
                bytecode.emitABC(LOP_MOVE, uint8_t(object + i), uint8_t(reg + i), 0);
            bytecode.emitABC(LOP_WRAPRESULT, object, LBC_WRAPRESULT_ERR, 0);

            uint8_t func = allocReg(call, unsigned(2 + call->args.size));
            BytecodeBuilder::StringRef name = sref(method->index);
            int32_t cid = bytecode.addConstantString(name);
            if (cid < 0)
                CompileError::raise(call->location, "Exceeded constant limit; simplify the code to compile");

            // the CALL has to follow NAMECALL directly, so the message goes first
            if (call->args.size == 1)
                compileExprTemp(call->args.data[0], uint8_t(func + 2));
            bytecode.emitABC(LOP_NAMECALL, func, object, uint8_t(BytecodeBuilder::getStringHash(name)));
            bytecode.emitAux(cid);
            bytecode.emitABC(LOP_CALL, func, uint8_t(call->args.size + 2), 2);
            bytecode.emitABC(LOP_MOVE, target, func, 0);
        }

        size_t doneLabel = bytecode.emitLabel();
        patchJump(call, errJump, errLabel);
        patchJump(call, doneJump, doneLabel);
    }

    // Luwu try expressions: a field of a try result kept in registers
    void compileTryResultField(AstExprIndexName* expr, uint8_t reg, uint8_t target, bool targetTemp)
    {
        int field = tryResultField(expr->index);
        LUAU_ASSERT(field >= 0);

        auto readObject = [&](uint8_t object)
        {
            BytecodeBuilder::StringRef name = sref(expr->index);
            int32_t cid = bytecode.addConstantString(name);
            if (cid < 0)
                CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");
            bytecode.emitABC(LOP_GETTABLEKS, target, object, uint8_t(BytecodeBuilder::getStringHash(name)));
            bytecode.emitAux(cid);
        };
        compileTryResultRead(expr, field, /* okField= */ expr->index == "value", reg, target, targetTemp, readObject);
    }

    // Luwu try expressions: how many fields a positional pattern can read from a try result kept in registers: an err's
    // error, module, line and traceback. An ok has only its value.
    static constexpr unsigned kTryResultFields = 4;

    // Luwu try expressions: element `position` of a try result kept in registers, read by a positional pattern
    // (`r is Ok(value)`). The first is an ok's value or an err's error, which share a register, so it needs no check. The
    // rest are the module, line and traceback of the `Err` object.
    void compileTryResultPositional(AstExpr* expr, size_t position, uint8_t reg, uint8_t target)
    {
        LUAU_ASSERT(position < kTryResultFields);
        if (position == 0)
        {
            bytecode.emitABC(LOP_MOVE, target, reg, 0);
            return;
        }

        auto readObject = [&](uint8_t object)
        {
            bytecode.emitABC(LOP_GETPOSITIONAL, target, object, uint8_t(position));
        };
        compileTryResultRead(expr, int(position), /* okField= */ false, reg, target, /* targetTemp= */ false, readObject);
    }

    // Luwu try expressions: reads field `field` (tryResultField) of a try result kept in registers, a field of the ok
    // variant with `okField` and of the err one without it. The value or error is in a register, and the other fields are
    // read from the `Err` with `readObject`. Reading a field the variant doesn't have builds the real object and reads
    // from that to raise the same error.
    template<typename ReadObject>
    void compileTryResultRead(AstExpr* expr, int field, bool okField, uint8_t reg, uint8_t target, bool targetTemp, ReadObject readObject)
    {
        uint8_t okFlag = uint8_t(reg + kTryResultOkFlag);
        bool inRegister = field == 0;

        // Every field needs the `Err` of a caught error. The origin fields are stored there. An error read from `error` only
        // keeps the traceback of its first raise when the catch made an `Err`. Reading `value` raises an error that holds it.
        bytecode.requireTryErr(reg);

        // The field is read before the check when target is a temporary, so the right variant takes one jump. A local's
        // register must still hold its value when the read raises.
        size_t otherVariantJump = 0;
        size_t doneJump = 0;
        bool readFirst = targetTemp && inRegister;
        if (readFirst)
        {
            bytecode.emitABC(LOP_MOVE, target, reg, 0);
            doneJump = bytecode.emitLabel();
            bytecode.emitAD(okField ? LOP_JUMPIF : LOP_JUMPIFNOT, okFlag, 0);
        }
        else
        {
            otherVariantJump = bytecode.emitLabel();
            bytecode.emitAD(okField ? LOP_JUMPIFNOT : LOP_JUMPIF, okFlag, 0);
            if (inRegister)
                bytecode.emitABC(LOP_MOVE, target, reg, 0);
            else
                readObject(uint8_t(reg + 1));
            doneJump = bytecode.emitLabel();
            bytecode.emitAD(LOP_JUMP, 0, 0);
        }

        size_t otherVariantLabel = bytecode.emitLabel();
        {
            RegScope rs(this);

            // `value` is missing from an err, the other fields from an ok
            unsigned count = okField ? 2u : 1u;
            uint8_t object = allocReg(expr, count);
            for (unsigned i = 0; i < count; ++i)
                bytecode.emitABC(LOP_MOVE, uint8_t(object + i), uint8_t(reg + i), 0);
            bytecode.emitABC(LOP_WRAPRESULT, object, okField ? LBC_WRAPRESULT_ERR : LBC_WRAPRESULT_OK, 0);
            readObject(object);
        }

        size_t doneLabel = bytecode.emitLabel();
        if (!readFirst)
            patchJump(expr, otherVariantJump, otherVariantLabel);
        patchJump(expr, doneJump, doneLabel);
    }

    void compileExprInterpString(AstExprInterpString* expr, uint8_t target, bool targetTemp)
    {
        size_t formatCapacity = 0;
        for (AstArray<char> string : expr->strings)
        {
            formatCapacity += string.size + std::count(string.data, string.data + string.size, '%');
        }

        size_t skippedSubExpr = 0;
        for (size_t index = 0; index < expr->expressions.size; ++index)
        {
            const Constant* c = constants.find(expr->expressions.data[index]);
            if (c && c->type == Constant::Type::Type_String)
            {
                formatCapacity += c->stringLength + std::count(c->valueString, c->valueString + c->stringLength, '%');
                skippedSubExpr++;
            }
            else
                formatCapacity += 2; // "%*"
        }

        std::string formatString;
        formatString.reserve(formatCapacity);

        LUAU_ASSERT(expr->strings.size == expr->expressions.size + 1);
        for (size_t idx = 0; idx < expr->strings.size; idx++)
        {
            AstArray<char> string = expr->strings.data[idx];
            escapeAndAppend(formatString, string.data, string.size);

            if (idx < expr->expressions.size)
            {
                const Constant* c = constants.find(expr->expressions.data[idx]);
                if (c && c->type == Constant::Type::Type_String)
                    escapeAndAppend(formatString, c->valueString, c->stringLength);
                else
                    formatString += "%*";
            }
        }

        int32_t formatStringIndex = -1;

        if (formatString.empty())
        {
            formatStringIndex = bytecode.addConstantString({"", 0});
        }
        else
        {
            AstName interned = names.getOrAdd(formatString.c_str(), formatString.size());
            AstArray<const char> formatStringArray{interned.value, formatString.size()};
            formatStringIndex = bytecode.addConstantString(sref(formatStringArray));
        }

        if (formatStringIndex < 0)
            CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

        RegScope rs(this);

        unsigned int regCount = unsigned(2 + expr->expressions.size - skippedSubExpr);

        // Optimization: have the format call place the result directly into the target to avoid an extra MOVE
        bool targetTop = FFlag::LuauCompileStringInterpTargetTop && targetTemp && target == regTop - 1;
        uint8_t baseReg = targetTop ? allocReg(expr, regCount - 1) - 1 : allocReg(expr, regCount);

        // Luwu: with the string.format fastcall, the format string goes straight into the call's first argument, where
        // FASTCALL reads it. Upstream loads it into the call's function register for NAMECALL to read `format` from.
        uint8_t formatReg = FFlag::LuwuStringFormatFastcall ? uint8_t(baseReg + 1) : baseReg;
        emitLoadK(formatReg, formatStringIndex);

        size_t skipped = 0;
        for (size_t index = 0; index < expr->expressions.size; ++index)
        {
            AstExpr* subExpr = expr->expressions.data[index];
            const Constant* c = constants.find(subExpr);
            if (!c || c->type != Constant::Type::Type_String)
                compileExprTempTop(subExpr, uint8_t(baseReg + 2 + index - skipped));
            else
                skipped++;
        }

        BytecodeBuilder::StringRef formatMethod = sref(AstName("format"));

        int32_t formatMethodIndex = bytecode.addConstantString(formatMethod);
        if (formatMethodIndex < 0)
            CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

        // Luwu: the fastcall skips the NAMECALL and its aux word along with the CALL. When it falls back (a value with
        // __tostring, a format that could raise, or an unsafe environment), the NAMECALL finds `format` through the string
        // metatable as before, so the call and the frame it gets are unchanged.
        if (FFlag::LuwuStringFormatFastcall)
            bytecode.emitABC(LOP_FASTCALL, LBF_STRING_FORMAT, 0, 2);

        bytecode.emitABC(LOP_NAMECALL, baseReg, formatReg, uint8_t(BytecodeBuilder::getStringHash(formatMethod)));
        bytecode.emitAux(formatMethodIndex);
        bytecode.emitABC(LOP_CALL, baseReg, uint8_t(expr->expressions.size + 2 - skippedSubExpr), 2);
        if (target != baseReg)
            bytecode.emitABC(LOP_MOVE, target, baseReg, 0);
    }

    static uint8_t encodeHashSize(unsigned int hashSize)
    {
        size_t hashSizeLog2 = 0;
        while ((1u << hashSizeLog2) < hashSize)
            hashSizeLog2++;

        return hashSize == 0 ? 0 : uint8_t(hashSizeLog2 + 1);
    }

    void compileExprTable(AstExprTable* expr, uint8_t target, bool targetTemp)
    {
        // Optimization: if the table is empty, we can compute it directly into the target
        if (expr->items.size == 0)
        {
            TableShape shape = tableShapes[expr];

            bytecode.addDebugRemark("allocation: table hash %d", shape.hashSize);

            bytecode.emitABC(LOP_NEWTABLE, target, encodeHashSize(shape.hashSize), 0);
            bytecode.emitAux(shape.arraySize);
            return;
        }

        unsigned int arraySize = 0;
        unsigned int hashSize = 0;
        unsigned int recordSize = 0;
        unsigned int indexSize = 0;

        for (size_t i = 0; i < expr->items.size; ++i)
        {
            const AstExprTable::Item& item = expr->items.data[i];

            arraySize += (item.kind == AstExprTable::Item::Kind::List);
            hashSize += (item.kind != AstExprTable::Item::Kind::List);
            recordSize += (item.kind == AstExprTable::Item::Kind::Record);
        }

        // Optimization: allocate sequential explicitly specified numeric indices ([1]) as arrays
        if (arraySize == 0 && hashSize > 0)
        {
            for (size_t i = 0; i < expr->items.size; ++i)
            {
                const AstExprTable::Item& item = expr->items.data[i];
                LUAU_ASSERT(item.key); // no list portion => all items have keys

                const Constant* ckey = constants.find(item.key);

                indexSize += (ckey && ckey->type == Constant::Type_Number && ckey->valueNumber == double(indexSize + 1));
            }

            // we only perform the optimization if we don't have any other []-keys
            // technically it's "safe" to do this even if we have other keys, but doing so changes iteration order and may break existing code
            if (hashSize == recordSize + indexSize)
                hashSize = recordSize;
            else
                indexSize = 0;
        }

        int encodedHashSize = encodeHashSize(hashSize);

        RegScope rs(this);

        // Optimization: if target is a temp register, we can clobber it which allows us to compute the result directly into it
        uint8_t reg = targetTemp ? target : allocReg(expr, 1u);

        // flattening operation where we only load the last element
        // this optimizes for tables like: { data = 43, data = "true", data = 9 }
        // this does not optimize for tables such as: { data = 43, data = function() end, data = 9}
        // in this case, we know that data = 9 should be the element, so we can just skip the rest
        InsertionOrderedMap<int32_t, int32_t> lastKeyVal;
        // Optimization: when all items are record fields, use template tables to compile expression
        if (arraySize == 0 && indexSize == 0 && hashSize == recordSize && recordSize >= 1 && recordSize <= BytecodeBuilder::TableShape::kMaxLength)
        {
            BytecodeBuilder::TableShape shape;

            for (size_t i = 0; i < expr->items.size; ++i)
            {
                const AstExprTable::Item& item = expr->items.data[i];
                LUAU_ASSERT(item.kind == AstExprTable::Item::Kind::Record);

                AstExprConstantString* ckey = item.key->as<AstExprConstantString>();
                LUAU_ASSERT(ckey);

                int keyCid = bytecode.addConstantString(sref(ckey->value));
                if (keyCid < 0)
                    CompileError::raise(ckey->location, "Exceeded constant limit; simplify the code to compile");

                int32_t valueCid = getConstantIndex(item.value);
                if (lastKeyVal.contains(keyCid) && lastKeyVal[keyCid] == -1)
                    continue;

                lastKeyVal[keyCid] = valueCid;
            }

            for (auto& [keyCid, valueCid] : lastKeyVal)
            {
                LUAU_ASSERT(shape.length < BytecodeBuilder::TableShape::kMaxLength);

                size_t idx = shape.length;
                shape.keys[idx] = keyCid;

                shape.constants[idx] = valueCid;
                if (valueCid >= 0)
                {
                    shape.hasConstants = true;
                }

                shape.length++;
            }

            int32_t tid = bytecode.addConstantTable(shape);
            if (tid < 0)
                CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

            bytecode.addDebugRemark("allocation: table template %d", hashSize);

            if (tid < 32768)
            {
                bytecode.emitAD(LOP_DUPTABLE, reg, int16_t(tid));
            }
            else
            {
                // must disable duptable constant optimization here, as we're defaulting back to new table
                shape.hasConstants = false;
                lastKeyVal.clear();

                bytecode.emitABC(LOP_NEWTABLE, reg, uint8_t(encodedHashSize), 0);
                bytecode.emitAux(0);
            }
        }
        else
        {
            // Optimization: instead of allocating one extra element when the last element of the table literal is ..., let SETLIST allocate the
            // correct amount of storage
            const AstExprTable::Item* last = expr->items.size > 0 ? &expr->items.data[expr->items.size - 1] : nullptr;

            bool trailingVarargs = last && last->kind == AstExprTable::Item::Kind::List && last->value->is<AstExprVarargs>();
            LUAU_ASSERT(!trailingVarargs || arraySize > 0);

            unsigned int arrayAllocation = arraySize - trailingVarargs + indexSize;

            if (hashSize == 0)
                bytecode.addDebugRemark("allocation: table array %d", arrayAllocation);
            else if (arrayAllocation == 0)
                bytecode.addDebugRemark("allocation: table hash %d", hashSize);
            else
                bytecode.addDebugRemark("allocation: table hash %d array %d", hashSize, arrayAllocation);

            bytecode.emitABC(LOP_NEWTABLE, reg, uint8_t(encodedHashSize), 0);
            bytecode.emitAux(arrayAllocation);
        }

        unsigned int arrayChunkSize = std::min(16u, arraySize);
        uint8_t arrayChunkReg = allocReg(expr, arrayChunkSize);
        unsigned int arrayChunkCurrent = 0;

        unsigned int arrayIndex = 1;
        bool multRet = false;

        for (size_t i = 0; i < expr->items.size; ++i)
        {
            const AstExprTable::Item& item = expr->items.data[i];

            AstExpr* key = item.key;
            AstExpr* value = item.value;

            if (lastKeyVal.size() > 0 && key && key->is<AstExprConstantString>())
            {
                AstExprConstantString* ckey = item.key->as<AstExprConstantString>();
                LUAU_ASSERT(ckey);

                int keyCid = bytecode.addConstantString(sref(ckey->value));
                if (const int32_t* valueCid = lastKeyVal.get(keyCid))
                {
                    // do not generate assignments for constants
                    if (*valueCid >= 0)
                    {
                        continue;
                    }
                }
            }


            // some key/value pairs don't require us to compile the expressions, so we need to setup the line info here
            setDebugLine(value);

            if (options.coverageLevel >= 2)
            {
                bytecode.emitABC(LOP_COVERAGE, 0, 0, 0);
            }

            // flush array chunk on overflow or before hash keys to maintain insertion order
            if (arrayChunkCurrent > 0 && (key || arrayChunkCurrent == arrayChunkSize))
            {
                bytecode.emitABC(LOP_SETLIST, reg, arrayChunkReg, uint8_t(arrayChunkCurrent + 1));
                bytecode.emitAux(arrayIndex);
                arrayIndex += arrayChunkCurrent;
                arrayChunkCurrent = 0;
            }

            // items with a key are set one by one via SETTABLE/SETTABLEKS/SETTABLEN
            if (key)
            {
                RegScope rsi(this);

                LValue lv = compileLValueIndex(reg, key, rsi);
                uint8_t rv = compileExprAuto(value, rsi);

                compileAssign(lv, rv, nullptr);
            }
            // items without a key are set using SETLIST so that we can initialize large arrays quickly
            else
            {
                uint8_t temp = uint8_t(arrayChunkReg + arrayChunkCurrent);

                if (i + 1 == expr->items.size)
                    multRet = compileExprTempMultRet(value, temp, MultRetUse::ListItem);
                else
                    compileExprTempTop(value, temp);

                arrayChunkCurrent++;
            }
        }

        // flush last array chunk; note that this needs multret handling if the last expression was multret
        if (arrayChunkCurrent)
        {
            bytecode.emitABC(LOP_SETLIST, reg, arrayChunkReg, multRet ? 0 : uint8_t(arrayChunkCurrent + 1));
            bytecode.emitAux(arrayIndex);
        }

        if (target != reg)
            bytecode.emitABC(LOP_MOVE, target, reg, 0);
    }

    bool canImport(AstExprGlobal* expr)
    {
        return options.optimizationLevel >= 1 && getGlobalState(globals, expr->name) != Global::Written;
    }

    // Luwu Integers (rfcs/integers.md): the mode `expr` names when it's one of the `integer` library's modes: `integer.u8`,
    // or an unwritten local holding it (`const .{u8} = integer`)
    std::optional<IntegerMode> integerModeNamedBy(AstExpr* expr)
    {
        if (!FFlag::DebugLuwuIntegers || options.optimizationLevel < 1)
            return std::nullopt;

        return integerProofs.modeNamedBy(expr);
    }

    // Luwu Integers (rfcs/integers.md): compiles the mode `expr` names as `integer.<mode>` into `target` and returns true,
    // when it names one. Native code reads the mode from that import (translateBuiltinIntegerCast).
    bool compileIntegerModeImport(AstExpr* expr, uint8_t target)
    {
        std::optional<IntegerMode> mode = integerModeNamedBy(expr);
        if (!mode)
            return false;

        const char* field = *mode == IntegerMode_Dynamic ? "dynamic" : integerModeSuffix(*mode);
        AstExprGlobal library(expr->location, names.getOrAdd("integer"));
        AstExprIndexName import(expr->location, &library, names.getOrAdd(field), expr->location, expr->location.begin, '.');
        compileExprTempTop(&import, target);
        return true;
    }

    bool canImportChain(AstExprGlobal* expr)
    {
        return options.optimizationLevel >= 1 && getGlobalState(globals, expr->name) == Global::Default;
    }

    // Luwu Traits (rfcs/classes/traits.md): `Class:Trait.name`
    void compileExprQualifiedIndex(AstExprIndexName* expr, uint8_t target)
    {
        RegScope rs(this);
        uint8_t receiver = compileExprAuto(expr->expr, rs);
        // `Trait:Self.name` reads the receiver's own version
        uint8_t trait = expr->selfQualified ? receiver : compileExprAuto(expr->qualifiedTrait, rs);

        int32_t cid = bytecode.addConstantString(sref(expr->index));
        if (cid < 0)
            CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

        setDebugLine(expr->indexLocation);
        bytecode.emitABC(LOP_GETQUALIFIED, target, receiver, trait);
        bytecode.emitAux(cid);
    }

    void compileExprIndexName(AstExprIndexName* expr, uint8_t target, bool targetTemp = false)
    {
        setDebugLine(expr); // normally compileExpr sets up line info, but compileExprIndexName can be called directly

        // Luwu try expressions: a field of a result kept in registers
        if (AstExprLocal* local = expr->expr->as<AstExprLocal>(); local && tryResultLocals.contains(local->local))
            return compileTryResultField(expr, getLocalReg(local->local), target, targetTemp);

        if (expr->qualifiedTrait)
            return compileExprQualifiedIndex(expr, target);

        // Luwu Nested Declarations (rfcs/nested-declarations.md)
        if (AstLocal** nested = privateNestedReads.find(expr))
            return compileClassLocal(*nested, target);

        if (AstLocal* nested = FFlag::LuwuClasses ? nestedClassLocal(expr) : nullptr)
            return compileClassLocal(nested, target);

        // Optimization: index chains that start from global variables can be compiled into GETIMPORT statement
        AstExprGlobal* importRoot = 0;
        AstExprIndexName* import1 = 0;
        AstExprIndexName* import2 = 0;

        if (AstExprIndexName* index = expr->expr->as<AstExprIndexName>())
        {
            // Luwu Traits (rfcs/classes/traits.md): `(Class:Trait.name).x` is no import chain
            importRoot = index->qualifiedTrait ? nullptr : index->expr->as<AstExprGlobal>();
            import1 = index;
            import2 = expr;
        }
        else
        {
            importRoot = expr->expr->as<AstExprGlobal>();
            import1 = expr;
        }

        if (importRoot && canImportChain(importRoot) && !(FFlag::LuwuClasses && bindings.topLevel.contains(importRoot->name)))
        {
            int32_t id0 = bytecode.addConstantString(sref(importRoot->name));
            int32_t id1 = bytecode.addConstantString(sref(import1->index));
            int32_t id2 = import2 ? bytecode.addConstantString(sref(import2->index)) : -1;

            if (id0 < 0 || id1 < 0 || (import2 && id2 < 0))
                CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

            // Note: GETIMPORT encoding is limited to 10 bits per object id component
            if (id0 < 1024 && id1 < 1024 && id2 < 1024)
            {
                uint32_t iid = import2 ? BytecodeBuilder::getImportId(id0, id1, id2) : BytecodeBuilder::getImportId(id0, id1);
                int32_t cid = bytecode.addImport(iid);

                if (cid >= 0 && cid < 32768)
                {
                    bytecode.emitAD(LOP_GETIMPORT, target, int16_t(cid));
                    bytecode.emitAux(iid);
                    return;
                }
            }
        }

        RegScope rs(this);
        compileFieldRead(expr->expr, expr->index, expr->indexLocation, target, targetTemp, rs);
    }

    // `object.name`: everything compileExprIndexName does after trying an import chain
    void compileFieldRead(AstExpr* object, AstName name, const Location& nameLocation, uint8_t target, bool targetTemp, RegScope& rs)
    {
        uint8_t reg = target;

        if (int localReg = getExprLocalReg(object); localReg >= 0) // Locals can be indexed directly
            reg = uint8_t(localReg);
        else if (targetTemp) // If target is a temp register, we can compute the result directly into it
        {
            reg = compileExprAutoTemp(object, target);
            nameFoldedReceiver(object);
        }
        else
            reg = compileReceiver(object, rs);

        setDebugLine(nameLocation);

        BytecodeBuilder::StringRef iname = sref(name);
        int32_t cid = bytecode.addConstantString(iname);
        if (cid < 0)
            CompileError::raise(nameLocation, "Exceeded constant limit; simplify the code to compile");

        // Luwu Classes (rfcs/classes): a field of a proven receiver (see provenSelfMemberOffset) needs
        // none of GETTABLEKS's per-access work -- the class is proven, so the member's offset is a constant.
        if (int offset = provenSelfMemberOffset(object, name, /* forWrite= */ false); offset >= 0)
        {
            bytecode.emitABC(LOP_GETOBJECTMEMBER, target, reg, 0);
            bytecode.emitAux(uint32_t(offset));
            return;
        }

        bytecode.emitABC(LOP_GETTABLEKS, target, reg, uint8_t(BytecodeBuilder::getStringHash(iname)));
        bytecode.emitAux(cid);

        hintTemporaryExprRegType(object, reg, LBC_TYPE_TABLE, /* instLength */ 2);
    }

    struct ProvenPositionalField
    {
        // The expression whose class is proven, which holds the same value as the pattern's
        AstExpr* object = nullptr;
        AstName field;
    };

    // Luwu Destructuring (rfcs/destructuring.md): the field a positional pattern reads from `object`, when this code
    // proves its class (a method's `self`, a `class.isinstance` check, its construction) and that class has the position.
    // Reading the field by name then does exactly what LOP_GETPOSITIONAL would.
    std::optional<ProvenPositionalField> provenPositionalField(AstExpr* object, size_t position)
    {
        if (!FFlag::LuwuClasses || options.optimizationLevel < 1)
            return std::nullopt;

        ReceiverClass receiver = resolveReceiverClass(object);

        // An unnamed pattern reads from a hidden local that holds the value, so a proof about the value's own local
        // (`if class.isinstance(x, Cat) then const .(name) = x`) is a proof about it
        AstExprLocal* hidden = object->as<AstExprLocal>();
        if (!receiver.proven && hidden && hidden->local->name == kDestructuredLocalName)
        {
            const Variable* variable = variables.find(hidden->local);
            if (variable && !variable->written && variable->init && variable->init->is<AstExprLocal>())
            {
                object = variable->init;
                receiver = resolveReceiverClass(object);
            }
        }

        if (!receiver.proven)
            return std::nullopt;

        // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the class's positions
        AstClassPositions positions(*receiver.cls);
        if (position >= positions.objects.size() || !positions.objects[position].name.value)
            return std::nullopt;

        return ProvenPositionalField{object, positions.objects[position].name};
    }

    // Luwu Destructuring (rfcs/destructuring.md): `.{ * }`. It raises before anything reads the target register.
    void compileExprGlobDestructure(AstExprGlobDestructure* expr)
    {
        RegScope rs(this);
        uint8_t value = compileExprAuto(expr->value, rs);

        int32_t source = bytecode.addConstantString(sref(expr->source));
        if (source < 0)
            CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

        setDebugLine(expr);

        bytecode.emitABC(LOP_GLOBDESTRUCTURE, value, 0, 0);
        bytecode.emitAux(source);

        // The error lists the private members the running function may read. Inlined, that would be the caller.
        readsCallStack = true;
    }

    void compileExprIndexExpr(AstExprIndexExpr* expr, uint8_t target)
    {
        RegScope rs(this);

        Constant cv = getConstant(expr->index);

        // Luwu Destructuring (rfcs/destructuring.md): -O0 leaves the number the parser wrote unfolded: read the position from it
        if (AstExprConstantNumber* number = expr->index->as<AstExprConstantNumber>(); number && expr->positional)
        {
            cv.type = Constant::Type_Number;
            cv.valueNumber = number->value;
        }

        // Luwu Tags (rfcs/tags.md): `x.0` reads a tag's field, which the VM finds
        if (expr->positional && cv.type == Constant::Type_Number && cv.valueNumber == 0)
        {
            uint8_t rt = compileReceiver(expr->expr, rs);
            setDebugLine(expr);
            bytecode.emitABC(LOP_GETPOSITIONAL, target, rt, LBC_POSITION_ZERO);
            return;
        }

        if (expr->positional)
        {
            // Luwu collections: an element of a bundle this code built and destructured is already in a register
            if (tryCompileUnfoldedBundleRead(expr, target))
                return;

            // Luwu Destructuring (rfcs/destructuring.md): the parser writes the position as a constant, and a pattern has
            // fewer elements than a function has registers
            LUAU_ASSERT(cv.type == Constant::Type_Number && cv.valueNumber >= 1 && cv.valueNumber <= 255);
            size_t position = size_t(cv.valueNumber) - 1;

            // Luwu try expressions: an element of a try result kept in registers
            if (AstExprLocal* local = expr->expr->as<AstExprLocal>(); local && tryResultLocals.contains(local->local))
                return compileTryResultPositional(expr, position, getLocalReg(local->local), target);

            if (std::optional<ProvenPositionalField> proven = provenPositionalField(expr->expr, position))
            {
                compileFieldRead(proven->object, proven->field, expr->location, target, /* targetTemp= */ false, rs);
                return;
            }

            uint8_t rt = compileReceiver(expr->expr, rs);

            setDebugLine(expr);

            bytecode.emitABC(LOP_GETPOSITIONAL, target, rt, uint8_t(position));
            return;
        }

        if (cv.type == Constant::Type_Number && cv.valueNumber >= 1 && cv.valueNumber <= 256 && double(int(cv.valueNumber)) == cv.valueNumber)
        {
            uint8_t i = uint8_t(int(cv.valueNumber) - 1);

            uint8_t rt = compileReceiver(expr->expr, rs);

            setDebugLine(expr->index);

            bytecode.emitABC(LOP_GETTABLEN, target, rt, i);

            hintTemporaryExprRegType(expr->expr, rt, LBC_TYPE_TABLE, /* instLength */ 1);
        }
        else if (cv.type == Constant::Type_String)
        {
            BytecodeBuilder::StringRef iname = sref(cv.getString());
            int32_t cid = bytecode.addConstantString(iname);
            if (cid < 0)
                CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

            uint8_t rt = compileReceiver(expr->expr, rs);

            setDebugLine(expr->index);

            bytecode.emitABC(LOP_GETTABLEKS, target, rt, uint8_t(BytecodeBuilder::getStringHash(iname)));
            bytecode.emitAux(cid);

            hintTemporaryExprRegType(expr->expr, rt, LBC_TYPE_TABLE, /* instLength */ 2);
        }
        else if (AstExprCall* key = bundleKeyLiteral(expr->index))
        {
            uint8_t rt = compileReceiver(expr->expr, rs);
            uint8_t values = compileBundleKeyValues(key);

            setDebugLine(expr->index);
            bytecode.emitABC(LOP_GETTABLEBUNDLE, target, rt, values);
            bytecode.emitAux(uint32_t(key->args.size));

            hintTemporaryExprRegType(expr->expr, rt, LBC_TYPE_TABLE, /* instLength */ 2);
        }
        else
        {
            uint8_t rt = compileReceiver(expr->expr, rs);
            uint8_t ri = compileExprAuto(expr->index, rs);

            bytecode.emitABC(LOP_GETTABLE, target, rt, ri);

            hintTemporaryExprRegType(expr->expr, rt, LBC_TYPE_TABLE, /* instLength */ 1);
            hintTemporaryExprRegType(expr->index, ri, LBC_TYPE_NUMBER, /* instLength */ 1);
        }
    }

    // Luwu Classes (rfcs/classes): reads the variable holding a class declared in this module
    void compileClassLocal(AstLocal* local, uint8_t target)
    {
        int reg = getLocalReg(local);
        if (reg >= 0)
        {
            if (target != uint8_t(reg))
                bytecode.emitABC(LOP_MOVE, target, uint8_t(reg), 0);
        }
        else
        {
            uint8_t uid = getUpval(local);
            bytecode.emitABC(LOP_GETUPVAL, target, uid, 0);
        }
    }

    void compileExprGlobal(AstExprGlobal* expr, uint8_t target)
    {
        if (FFlag::LuwuClasses)
        {
            if (AstLocal** local = bindings.topLevel.find(expr->name))
                return compileClassLocal(*local, target);
        }

        // Optimization: builtin globals can be retrieved using GETIMPORT
        if (canImport(expr))
        {
            int32_t id0 = bytecode.addConstantString(sref(expr->name));
            if (id0 < 0)
                CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

            // Note: GETIMPORT encoding is limited to 10 bits per object id component
            if (id0 < 1024)
            {
                uint32_t iid = BytecodeBuilder::getImportId(id0);
                int32_t cid = bytecode.addImport(iid);

                if (cid >= 0 && cid < 32768)
                {
                    bytecode.emitAD(LOP_GETIMPORT, target, int16_t(cid));
                    bytecode.emitAux(iid);
                    return;
                }
            }
        }

        BytecodeBuilder::StringRef gname = sref(expr->name);
        int32_t cid = bytecode.addConstantString(gname);
        if (cid < 0)
            CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

        bytecode.emitABC(LOP_GETGLOBAL, target, 0, uint8_t(BytecodeBuilder::getStringHash(gname)));
        bytecode.emitAux(cid);
    }

    void compileExprConstant(AstExpr* node, const Constant* cv, uint8_t target)
    {
        switch (cv->type)
        {
        case Constant::Type_Nil:
            bytecode.emitABC(LOP_LOADNIL, target, 0, 0);
            break;

        case Constant::Type_Boolean:
            bytecode.emitABC(LOP_LOADB, target, cv->valueBoolean, 0);
            break;

        case Constant::Type_Number:
        {
            double d = cv->valueNumber;

            if (d >= std::numeric_limits<int16_t>::min() && d <= std::numeric_limits<int16_t>::max() && double(int16_t(d)) == d &&
                !(d == 0.0 && signbit(d)))
            {
                // short number encoding: doesn't require a table entry lookup
                bytecode.emitAD(LOP_LOADN, target, int16_t(d));
            }
            else
            {
                // long number encoding: use generic constant path
                int32_t cid = bytecode.addConstantNumber(d);
                if (cid < 0)
                    CompileError::raise(node->location, "Exceeded constant limit; simplify the code to compile");

                emitLoadK(target, cid);
            }
        }
        break;

        case Constant::Type_Integer:
        {
            int64_t l = cv->valueInteger64;

            int32_t cid = bytecode.addConstantInteger(l, cv->mode);
            if (cid < 0)
                CompileError::raise(node->location, "Exceeded constant limit; simplify the code to compile");

            emitLoadK(target, cid);
        }
        break;

        case Constant::Type_Vectorf:
        {
            int32_t cid = bytecode.addConstantVectorf(cv->valueVectorf[0], cv->valueVectorf[1], cv->valueVectorf[2], cv->valueVectorf[3]);
            if (cid < 0)
                CompileError::raise(node->location, "Exceeded constant limit; simplify the code to compile");

            emitLoadK(target, cid);
        }
        break;

        case Constant::Type_Vectord:
        {
            int32_t cid = bytecode.addConstantVectord(cv->valueVectord[0], cv->valueVectord[1], cv->valueVectord[2], cv->valueVectord[3]);
            if (cid < 0)
                CompileError::raise(node->location, "Exceeded constant limit; simplify the code to compile");

            emitLoadK(target, cid);
        }
        break;

        case Constant::Type_String:
        {
            int32_t cid = bytecode.addConstantString(sref(cv->getString()));
            if (cid < 0)
                CompileError::raise(node->location, "Exceeded constant limit; simplify the code to compile");

            emitLoadK(target, cid);
        }
        break;

        default:
            LUAU_ASSERT(!"Unexpected constant type");
        }
    }

    void compileExpr(AstExpr* node, uint8_t target, bool targetTemp = false)
    {
        setDebugLine(node);

        if (options.coverageLevel >= 2 && needsCoverage(node))
        {
            bytecode.emitABC(LOP_COVERAGE, 0, 0, 0);
        }

        // Optimization: if expression has a constant value, we can emit it directly
        if (const Constant* cv = constants.find(node); cv && cv->type != Constant::Type_Unknown)
        {
            compileExprConstant(node, cv, target);
            return;
        }

        if (AstExprGroup* expr = node->as<AstExprGroup>())
        {
            compileExpr(expr->expr, target, targetTemp);
        }
        else if (node->is<AstExprConstantNil>())
        {
            bytecode.emitABC(LOP_LOADNIL, target, 0, 0);
        }
        else if (AstExprConstantBool* expr = node->as<AstExprConstantBool>())
        {
            bytecode.emitABC(LOP_LOADB, target, expr->value, 0);
        }
        else if (AstExprConstantNumber* expr = node->as<AstExprConstantNumber>())
        {
            int32_t cid = bytecode.addConstantNumber(expr->value);
            if (cid < 0)
                CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

            emitLoadK(target, cid);
        }
        else if (AstExprConstantInteger* expr = node->as<AstExprConstantInteger>())
        {
            if (expr->parseResult == ConstantNumberParseResult::HeapInteger)
            {
                int32_t cid = bytecode.addConstantIntegerHeap({expr->stringValue, strlen(expr->stringValue)}, expr->mode);
                if (cid < 0)
                    CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");
                emitLoadK(target, cid);
            }
            else
            {
                int32_t cid = bytecode.addConstantInteger(expr->value, expr->mode);
                if (cid < 0)
                    CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

                emitLoadK(target, cid);
            }
        }
        else if (AstExprConstantString* expr = node->as<AstExprConstantString>())
        {
            int32_t cid = bytecode.addConstantString(sref(expr->value));
            if (cid < 0)
                CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

            emitLoadK(target, cid);
        }
        else if (AstExprLocal* expr = node->as<AstExprLocal>())
        {
            if (FFlag::LuauExportValueSyntax && expr->local->isExported && !isExportedClass(expr->local))
            {
                BytecodeBuilder::StringRef name = sref(expr->local->name);
                int32_t cid = bytecode.addConstantString(name);
                if (cid < 0)
                    CompileError::raise(expr->location, "Exceeded constant limit; simplify the code to compile");

                if (int tableReg = getLocalReg(&exportTableLocal); tableReg >= 0)
                {
                    bytecode.emitABC(LOP_GETTABLEKS, target, tableReg, uint8_t(BytecodeBuilder::getStringHash(name)));
                    bytecode.emitAux(cid);
                }
                else
                {
                    // we must reuse the target register for the export table lookup
                    uint8_t upval = getUpval(&exportTableLocal);
                    bytecode.emitABC(LOP_GETUPVAL, target, upval, 0);
                    bytecode.emitABC(LOP_GETTABLEKS, target, target, uint8_t(BytecodeBuilder::getStringHash(name)));
                    bytecode.emitAux(cid);
                }
            }
            else
            {
                // note: this can't check expr->upvalue because upvalues may be upgraded to locals during inlining
                if (int reg = getExprLocalReg(expr); reg >= 0)
                {
                    // Optimization: we don't need to move if target happens to be in the same register
                    if (options.optimizationLevel == 0 || target != reg)
                        bytecode.emitABC(LOP_MOVE, target, uint8_t(reg), 0);
                }
                else
                {
                    // a trait's `needs` list is written outside a function and compiled in one, `__needs`
                    LUAU_ASSERT(expr->upvalue || bindings.declarations.contains(expr->local));
                    uint8_t uid = getUpval(expr->local);

                    bytecode.emitABC(LOP_GETUPVAL, target, uid, 0);
                }
            }
        }
        else if (AstExprGlobal* expr = node->as<AstExprGlobal>())
        {
            compileExprGlobal(expr, target);
        }
        else if (AstExprVarargs* expr = node->as<AstExprVarargs>())
        {
            compileExprVarargs(expr, target, /* targetCount= */ 1);
        }
        else if (AstExprCall* expr = node->as<AstExprCall>())
        {
            // Optimization: when targeting temporary registers, we can compile call in a special mode that doesn't require extra register moves
            if (targetTemp && target == regTop - 1)
                compileExprCall(expr, target, 1, /* targetTop= */ true);
            else
                compileExprCall(expr, target, /* targetCount= */ 1);
        }
        else if (AstExprIndexName* expr = node->as<AstExprIndexName>())
        {
            compileExprIndexName(expr, target, targetTemp);
        }
        else if (AstExprIndexExpr* expr = node->as<AstExprIndexExpr>())
        {
            compileExprIndexExpr(expr, target);
        }
        else if (AstExprFunction* expr = node->as<AstExprFunction>())
        {
            compileExprFunction(expr, target);
        }
        else if (AstExprTable* expr = node->as<AstExprTable>())
        {
            compileExprTable(expr, target, targetTemp);
        }
        else if (AstExprUnary* expr = node->as<AstExprUnary>())
        {
            compileExprUnary(expr, target);
        }
        else if (AstExprBinary* expr = node->as<AstExprBinary>())
        {
            compileExprBinary(expr, target, targetTemp);
        }
        else if (AstExprCompareChain* expr = node->as<AstExprCompareChain>())
        {
            compileExprCompareChain(expr, target);
        }
        else if (AstExprTypeAssertion* expr = node->as<AstExprTypeAssertion>())
        {
            compileExpr(expr->expr, target, targetTemp);
        }
        else if (AstExprIfElse* expr = node->as<AstExprIfElse>())
        {
            compileExprIfElse(expr, target, targetTemp);
        }
        else if (AstExprDo* expr = node->as<AstExprDo>())
        {
            compileExprDo(expr, target, targetTemp);
        }
        else if (AstExprMatch* expr = node->as<AstExprMatch>())
        {
            compileExprMatch(expr, target, targetTemp);
        }
        else if (AstExprMatchPattern* expr = node->as<AstExprMatchPattern>())
        {
            compileExprMatchPattern(expr, target);
        }
        else if (AstExprTableComprehension* expr = node->as<AstExprTableComprehension>())
        {
            compileExprTableComprehension(expr, target, targetTemp);
        }
        else if (AstExprPop* expr = node->as<AstExprPop>())
        {
            compileExprPop(expr, target);
        }
        else if (AstExprInterpString* interpString = node->as<AstExprInterpString>())
        {
            compileExprInterpString(interpString, target, targetTemp);
        }
        else if (AstExprInstantiate* expr = node->as<AstExprInstantiate>())
        {
            compileExpr(expr->expr, target, targetTemp);
        }
        // Luwu Traits (rfcs/classes/traits.md): `Self` in a trait method is its `class.of(self)` call
        else if (AstExprSelfClass* expr = node->as<AstExprSelfClass>())
        {
            compileExpr(expr->classOf, target, targetTemp);
        }
        else if (AstExprTry* expr = node->as<AstExprTry>())
        {
            compileExprTry(expr, target);
        }
        else if (AstExprOkStep* expr = node->as<AstExprOkStep>())
        {
            compileExprOkStep(expr, target);
        }
        else if (AstExprOkTest* expr = node->as<AstExprOkTest>())
        {
            compileExprOkTest(expr, target);
        }
        else if (AstExprOkChain* expr = node->as<AstExprOkChain>())
        {
            compileExprOkChain(expr, target, targetTemp);
        }
        else if (AstExprOkCoalesce* expr = node->as<AstExprOkCoalesce>())
        {
            compileExprOkCoalesce(expr, target, targetTemp);
        }
        else if (AstExprGlobDestructure* expr = node->as<AstExprGlobDestructure>())
        {
            compileExprGlobDestructure(expr);
        }
        else
        {
            LUAU_ASSERT(!"Unknown expression type");
        }
    }

    void compileExprTemp(AstExpr* node, uint8_t target)
    {
        return compileExpr(node, target, /* targetTemp= */ true);
    }

    // Luwu: ported from upstream 0.736's LuauCompileMoveElision, without the flag. Compiles `node` into `target`, unless all
    // that takes is a MOVE from another register, in which case the MOVE is undone and that register is returned.
    uint8_t compileExprAutoTemp(AstExpr* node, uint8_t target, uint8_t forbiddenSourceReg = kInvalidReg)
    {
        if (options.optimizationLevel == 0)
        {
            compileExprTemp(node, target);
            return target;
        }

        size_t marker = bytecode.emitLabel();
        compileExprTemp(node, target);

        // If only a single instruction was generated, check if it's a move of a register that we can elide
        if (bytecode.emitLabel() == marker + 1)
        {
            unsigned insn = bytecode.lastInstruction();

            if (LUAU_INSN_OP(insn) == LOP_MOVE && LUAU_INSN_A(insn) == target)
            {
                uint8_t src = LUAU_INSN_B(insn);

                // Captured registers might get modified while the operation is lowered and rely on the move copy to prevent that
                if (!regCaptured[src] && src != forbiddenSourceReg)
                {
                    bytecode.undoEmit(LOP_MOVE);
                    target = src;
                }
            }
        }

        return target;
    }

    uint8_t compileExprAuto(AstExpr* node, RegScope&)
    {
        // Optimization: directly return locals instead of copying them to a temporary
        // This can affect side-effect ordering on the register if it is captured
        if (int reg = getExprLocalReg(node); reg >= 0)
            return uint8_t(reg);

        // note: the register is owned by the parent scope
        uint8_t reg = allocReg(node, 1u);

        return compileExprAutoTemp(node, reg);
    }

    // Luwu structured runtime errors: `object` was just compiled to be indexed or called. When it's a variable folded into
    // nil, its LOADNIL gets the variable's name for the error.
    void nameFoldedReceiver(AstExpr* object)
    {
        AstExprLocal* local = getExprLocal(object);
        // the parser puts the names of hidden locals in parentheses
        if (!local || local->local->name.value[0] == '(' || options.debugLevel < 1)
            return;

        const Constant* constant = constants.find(object);
        if (!constant || constant->type != Constant::Type_Nil)
            return;

        unsigned insn = bytecode.lastInstruction();
        LUAU_ASSERT(LUAU_INSN_OP(insn) == LOP_LOADNIL);

        int32_t name = bytecode.addConstantString(sref(local->local->name));
        if (name < 0)
            return;

        bytecode.undoEmit(LOP_LOADNIL);
        bytecode.emitAD(LOP_LOADNIL, LUAU_INSN_A(insn), encodeFoldedName(name, local->upvalue));
    }

    // The register of a value that the next instructions index
    uint8_t compileReceiver(AstExpr* object, RegScope& rs)
    {
        if (int reg = getExprLocalReg(object); reg >= 0)
            return uint8_t(reg);

        uint8_t reg = compileExprAuto(object, rs);
        nameFoldedReceiver(object);
        return reg;
    }

    void compileExprSide(AstExpr* node)
    {
        // Optimization: some expressions never carry side effects so we don't need to emit any code
        if (node->is<AstExprLocal>() || node->is<AstExprGlobal>() || node->is<AstExprVarargs>() || node->is<AstExprFunction>() || isConstant(node))
            return;

        // note: the remark is omitted for calls as it's fairly noisy due to inlining
        if (!node->is<AstExprCall>())
            bytecode.addDebugRemark("expression only compiled for side effects");

        RegScope rsi(this);
        compileExprAuto(node, rsi);
    }

    // initializes target..target+targetCount-1 range using expression
    // if expression is a call/vararg, we assume it returns all values, otherwise we fill the rest with nil
    // assumes target register range can be clobbered and is at the top of the register space if targetTop = true
    void compileExprTempN(AstExpr* node, uint8_t target, uint8_t targetCount, bool targetTop)
    {
        // we assume that target range is at the top of the register space and can be clobbered
        // this is what allows us to compile the last call expression - if it's a call - using targetTop=true
        LUAU_ASSERT(!targetTop || unsigned(target + targetCount) == regTop);

        // LOP_CALL/LOP_GETVARARGS encoding uses 255 to signal a multret
        if (targetCount == 255)
            CompileError::raise(node->location, "Exceeded result count limit; simplify the code to compile");

        if (AstExprCall* expr = node->as<AstExprCall>())
        {
            compileExprCall(expr, target, targetCount, targetTop);
        }
        else if (AstExprVarargs* expr = node->as<AstExprVarargs>())
        {
            compileExprVarargs(expr, target, targetCount);
        }
        else
        {
            compileExprTemp(node, target);

            for (size_t i = 1; i < targetCount; ++i)
                bytecode.emitABC(LOP_LOADNIL, uint8_t(target + i), 0, 0);
        }
    }

    // initializes target..target+targetCount-1 range using expressions from the list
    // if list has fewer expressions, and last expression is multret, we assume it returns the rest of the values
    // if list has fewer expressions, and last expression isn't multret, we fill the rest with nil
    // assumes target register range can be clobbered and is at the top of the register space if targetTop = true
    void compileExprListTemp(const AstArray<AstExpr*>& list, uint8_t target, uint8_t targetCount, bool targetTop)
    {
        // we assume that target range is at the top of the register space and can be clobbered
        // this is what allows us to compile the last call expression - if it's a call - using targetTop=true
        LUAU_ASSERT(!targetTop || unsigned(target + targetCount) == regTop);

        if (list.size == targetCount)
        {
            for (size_t i = 0; i < list.size; ++i)
                compileExprTemp(list.data[i], uint8_t(target + i));
        }
        else if (list.size > targetCount)
        {
            for (size_t i = 0; i < targetCount; ++i)
                compileExprTemp(list.data[i], uint8_t(target + i));

            // evaluate extra expressions for side effects
            for (size_t i = targetCount; i < list.size; ++i)
                compileExprSide(list.data[i]);
        }
        else if (list.size > 0)
        {
            for (size_t i = 0; i < list.size - 1; ++i)
                compileExprTemp(list.data[i], uint8_t(target + i));

            compileExprTempN(list.data[list.size - 1], uint8_t(target + list.size - 1), uint8_t(targetCount - (list.size - 1)), targetTop);
        }
        else
        {
            for (size_t i = 0; i < targetCount; ++i)
                bytecode.emitABC(LOP_LOADNIL, uint8_t(target + i), 0, 0);
        }
    }

    struct LValue
    {
        enum Kind
        {
            Kind_Local,
            Kind_Upvalue,
            Kind_Global,
            Kind_IndexName,
            Kind_IndexNumber,
            Kind_IndexExpr,
            // Luwu bundles: a table indexed by a bundle literal, whose values are in `index` onwards, `number` of them
            Kind_IndexBundle,
            // Luwu Traits (rfcs/classes/traits.md): `obj:Trait.name`, a trait's scoped field
            Kind_Qualified,
            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `obj.1`, with
            // position - 1 in `number`
            Kind_Positional,
        };

        Kind kind;
        uint8_t reg; // register for local (Local), table (Index*) or object or class (Qualified)
        uint8_t upval;
        uint8_t index;  // register for index in IndexExpr, or the trait in Qualified
        uint8_t number; // index-1 (0-255) in IndexNumber
        BytecodeBuilder::StringRef name;
        Location location;
        // Luwu Classes (rfcs/classes): for an IndexName whose receiver's class is proven and whose
        // member is a writable instance field, the member's constant offset; -1 otherwise. See
        // provenSelfMemberOffset.
        int objectMember = -1;
    };

    LValue compileLValueIndex(uint8_t reg, AstExpr* index, RegScope& rs)
    {
        Constant cv = getConstant(index);

        if (cv.type == Constant::Type_Number && cv.valueNumber >= 1 && cv.valueNumber <= 256 && double(int(cv.valueNumber)) == cv.valueNumber)
        {
            LValue result = {LValue::Kind_IndexNumber};
            result.reg = reg;
            result.number = uint8_t(int(cv.valueNumber) - 1);
            result.location = index->location;

            return result;
        }
        else if (cv.type == Constant::Type_String)
        {
            LValue result = {LValue::Kind_IndexName};
            result.reg = reg;
            result.name = sref(cv.getString());
            result.location = index->location;

            return result;
        }
        else if (AstExprCall* key = bundleKeyLiteral(index))
        {
            LValue result = {LValue::Kind_IndexBundle};
            result.reg = reg;
            result.index = compileBundleKeyValues(key);
            result.number = uint8_t(key->args.size);
            result.location = index->location;

            return result;
        }
        else
        {
            LValue result = {LValue::Kind_IndexExpr};
            result.reg = reg;
            result.index = compileExprAuto(index, rs);
            result.location = index->location;

            return result;
        }
    }

    // Luwu bundles: a bundle literal used as a table key, `t[.(a, b)]`, which the lookup reads from its values in
    // registers (GETTABLEBUNDLE, SETTABLEBUNDLE) instead of building it. Like a fastcall, this assumes `bundle` is the
    // builtin library when the module never assigns it. Null for any other key.
    AstExprCall* bundleKeyLiteral(AstExpr* index)
    {
        if (options.optimizationLevel < 1)
            return nullptr;

        unsigned size = bundleConstructionSize(index);
        if (size == 0 || size > kMaxBundleKeyValues)
            return nullptr;

        return index->as<AstExprCall>();
    }

    // Luwu bundles: the values of the bundle literal `key`, in order, in new consecutive registers. Returns the first.
    uint8_t compileBundleKeyValues(AstExprCall* key)
    {
        uint8_t values = allocReg(key, unsigned(key->args.size));

        for (size_t i = 0; i < key->args.size; ++i)
            compileExprTemp(key->args.data[i], uint8_t(values + i));

        return values;
    }

    // Luwu bundles: the most values a bundle key read from registers has, which is the largest fixed-size bundle
    static constexpr size_t kMaxBundleKeyValues = 6;

    LValue compileLValue(AstExpr* node, RegScope& rs)
    {
        setDebugLine(node);

        if (AstExprLocal* expr = node->as<AstExprLocal>())
        {
            if (FFlag::LuauExportValueSyntax && expr->local->isExported)
            {
                uint8_t tableReg = getExportTableReg(node);

                LValue result = {LValue::Kind_IndexName};
                result.reg = tableReg;
                result.name = sref(expr->local->name);
                result.location = node->location;

                return result;
            }

            // the parser reports an assignment to a class
            LUAU_ASSERT(!bindings.declarations.contains(expr->local));

            // note: this can't check expr->upvalue because upvalues may be upgraded to locals during inlining
            if (int reg = getExprLocalReg(expr); reg >= 0)
            {
                LValue result = {LValue::Kind_Local};
                result.reg = uint8_t(reg);
                result.location = node->location;

                return result;
            }
            else
            {
                LUAU_ASSERT(expr->upvalue);

                LValue result = {LValue::Kind_Upvalue};
                result.upval = getUpval(expr->local);
                result.location = node->location;

                return result;
            }
        }
        else if (AstExprGlobal* expr = node->as<AstExprGlobal>())
        {
            if (FFlag::LuwuClasses)
            {
                if (AstLocal** classLocal = bindings.topLevel.find(expr->name))
                    CompileError::raise(
                        expr->location,
                        "'%s' is final and can't be reassigned (declared on line %d)",
                        expr->name.value,
                        (*classLocal)->location.begin.line + 1
                    );
            }

            LValue result = {LValue::Kind_Global};
            result.name = sref(expr->name);
            result.location = node->location;

            return result;
        }
        else if (AstExprIndexName* expr = node->as<AstExprIndexName>(); expr && scopedValueTargets.contains(expr))
        {
            // Luwu Traits (rfcs/classes/traits.md): a primary constructor storing a per-object scoped value. Its prologue's
            // CHECKSELFCLASS proved `self` is an object of the class, whose own slots are where the compiler put them.
            LValue result = {LValue::Kind_IndexName};
            result.reg = compileReceiver(expr->expr, rs);
            result.name = sref(expr->index);
            result.location = node->location;
            result.objectMember = int(scopedValueTargets[expr]);

            return result;
        }
        else if (AstExprIndexName* expr = node->as<AstExprIndexName>(); expr && expr->qualifiedTrait)
        {
            LValue result = {LValue::Kind_Qualified};
            result.reg = compileReceiver(expr->expr, rs);
            result.index = expr->selfQualified ? result.reg : compileExprAuto(expr->qualifiedTrait, rs);
            result.name = sref(expr->index);
            result.location = node->location;

            return result;
        }
        else if (AstExprIndexName* expr = node->as<AstExprIndexName>())
        {
            LValue result = {LValue::Kind_IndexName};
            result.reg = compileReceiver(expr->expr, rs);
            result.name = sref(expr->index);
            result.location = node->location;
            result.objectMember = provenSelfMemberOffset(expr->expr, expr->index, /* forWrite= */ true);

            return result;
        }
        else if (AstExprIndexExpr* expr = node->as<AstExprIndexExpr>(); expr && expr->positional)
        {
            // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `obj.1 = value`. The
            // parser writes the position as a constant number from 1 to 255.
            AstExprConstantNumber* number = expr->index->as<AstExprConstantNumber>();
            LUAU_ASSERT(number && number->value >= 1 && number->value <= 255);
            size_t position = size_t(number->value) - 1;

            // a proven receiver writes the field by name, so the write can reach it at its constant offset
            if (std::optional<ProvenPositionalField> proven = provenPositionalField(expr->expr, position))
            {
                LValue result = {LValue::Kind_IndexName};
                result.reg = compileExprAuto(proven->object, rs);
                result.name = sref(proven->field);
                result.location = node->location;
                result.objectMember = provenSelfMemberOffset(proven->object, proven->field, /* forWrite= */ true);

                return result;
            }

            LValue result = {LValue::Kind_Positional};
            result.reg = compileReceiver(expr->expr, rs);
            result.number = uint8_t(position);
            result.location = node->location;

            return result;
        }
        else if (AstExprIndexExpr* expr = node->as<AstExprIndexExpr>())
        {
            uint8_t reg = compileReceiver(expr->expr, rs);

            return compileLValueIndex(reg, expr->index, rs);
        }
        else
        {
            LUAU_ASSERT(!"Unknown assignment expression");

            return LValue();
        }
    }

    void compileLValueUse(const LValue& lv, uint8_t reg, bool set, AstExpr* targetExpr)
    {
        setDebugLine(lv.location);

        switch (lv.kind)
        {
        case LValue::Kind_Local:
            if (set)
                bytecode.emitABC(LOP_MOVE, lv.reg, reg, 0);
            else
                bytecode.emitABC(LOP_MOVE, reg, lv.reg, 0);
            break;

        case LValue::Kind_Upvalue:
            bytecode.emitABC(set ? LOP_SETUPVAL : LOP_GETUPVAL, reg, lv.upval, 0);
            break;

        case LValue::Kind_Global:
        {
            int32_t cid = bytecode.addConstantString(lv.name);
            if (cid < 0)
                CompileError::raise(lv.location, "Exceeded constant limit; simplify the code to compile");

            bytecode.emitABC(set ? LOP_SETGLOBAL : LOP_GETGLOBAL, reg, 0, uint8_t(BytecodeBuilder::getStringHash(lv.name)));
            bytecode.emitAux(cid);
        }
        break;

        case LValue::Kind_IndexName:
        {
            // see provenSelfMemberOffset: a proven receiver accesses its member by constant offset
            if (lv.objectMember >= 0)
            {
                bytecode.emitABC(set ? LOP_SETOBJECTMEMBER : LOP_GETOBJECTMEMBER, reg, lv.reg, 0);
                bytecode.emitAux(uint32_t(lv.objectMember));
                break;
            }

            int32_t cid = bytecode.addConstantString(lv.name);
            if (cid < 0)
                CompileError::raise(lv.location, "Exceeded constant limit; simplify the code to compile");

            bytecode.emitABC(set ? LOP_SETTABLEKS : LOP_GETTABLEKS, reg, lv.reg, uint8_t(BytecodeBuilder::getStringHash(lv.name)));
            bytecode.emitAux(cid);

            if (targetExpr)
            {
                if (AstExprIndexName* targetExprIndexName = targetExpr->as<AstExprIndexName>())
                    hintTemporaryExprRegType(targetExprIndexName->expr, lv.reg, LBC_TYPE_TABLE, /* instLength */ 2);
            }
        }
        break;

        case LValue::Kind_Qualified:
        {
            int32_t cid = bytecode.addConstantString(lv.name);
            if (cid < 0)
                CompileError::raise(lv.location, "Exceeded constant limit; simplify the code to compile");

            bytecode.emitABC(set ? LOP_SETQUALIFIED : LOP_GETQUALIFIED, reg, lv.reg, lv.index);
            bytecode.emitAux(cid);
        }
        break;

        case LValue::Kind_IndexNumber:
            bytecode.emitABC(set ? LOP_SETTABLEN : LOP_GETTABLEN, reg, lv.reg, lv.number);

            if (targetExpr)
            {
                if (AstExprIndexExpr* targetExprIndexExpr = targetExpr->as<AstExprIndexExpr>())
                    hintTemporaryExprRegType(targetExprIndexExpr->expr, lv.reg, LBC_TYPE_TABLE, /* instLength */ 1);
            }
            break;

        case LValue::Kind_IndexBundle:
            bytecode.emitABC(set ? LOP_SETTABLEBUNDLE : LOP_GETTABLEBUNDLE, reg, lv.reg, lv.index);
            bytecode.emitAux(lv.number);
            break;

        case LValue::Kind_Positional:
            bytecode.emitABC(set ? LOP_SETPOSITIONAL : LOP_GETPOSITIONAL, reg, lv.reg, lv.number);
            break;

        case LValue::Kind_IndexExpr:
            bytecode.emitABC(set ? LOP_SETTABLE : LOP_GETTABLE, reg, lv.reg, lv.index);

            if (targetExpr)
            {
                if (AstExprIndexExpr* targetExprIndexExpr = targetExpr->as<AstExprIndexExpr>())
                {
                    hintTemporaryExprRegType(targetExprIndexExpr->expr, lv.reg, LBC_TYPE_TABLE, /* instLength */ 1);
                    hintTemporaryExprRegType(targetExprIndexExpr->index, lv.index, LBC_TYPE_NUMBER, /* instLength */ 1);
                }
            }
            break;

        default:
            LUAU_ASSERT(!"Unknown lvalue kind");
        }
    }

    void compileAssign(const LValue& lv, uint8_t source, AstExpr* targetExpr)
    {
        compileLValueUse(lv, source, /* set= */ true, targetExpr);
    }

    AstExprLocal* getExprLocal(AstExpr* node)
    {
        return unwrapExprOfType<AstExprLocal>(node);
    }

    int getExprLocalReg(AstExpr* node)
    {
        if (AstExprLocal* expr = getExprLocal(node))
        {
            // note: this can't check expr->upvalue because upvalues may be upgraded to locals during inlining
            return getLocalReg(expr->local);
        }
        else if (FFlag::LuwuClasses)
        {
            if (AstExprGlobal* g = node->as<AstExprGlobal>())
            {
                if (AstLocal** local = bindings.topLevel.find(g->name))
                    return getLocalReg(*local);
            }
            else if (AstExprIndexName* path = node->as<AstExprIndexName>())
            {
                if (AstLocal* nested = nestedClassLocal(path))
                    return getLocalReg(nested);
            }
        }
        return -1;
    }

    bool isStatBreak(AstStat* node)
    {
        if (AstStatBlock* stat = node->as<AstStatBlock>())
            return stat->body.size == 1 && stat->body.data[0]->is<AstStatBreak>();

        return node->is<AstStatBreak>();
    }

    AstStatContinue* extractStatContinue(AstStatBlock* block)
    {
        if (block->body.size == 1)
            return block->body.data[0]->as<AstStatContinue>();
        else
            return nullptr;
    }

    // Luwu If Local (rfcs/control-flow/if-local.md)
    void compileStatIfClauses(AstStatIf* stat)
    {
        std::vector<size_t> elseJump;
        bool thenTerminates = alwaysTerminates(stat->thenbody);

        // With no else branch, the branch falls through to the else path's CLOSEUPVALS, which closes for both
        bool thenFallsIntoElsePath = !stat->elsebody && !thenTerminates;

        int closeReg = compileGuardedBranch(
            stat->clauses,
            elseJump,
            stat->thenbody,
            /* loopHeader */ false,
            /* closeAfter */ !thenTerminates && !thenFallsIntoElsePath,
            [&]()
            {
                compileStat(stat->thenbody);
            }
        );

        size_t thenLabel = 0;
        bool jumpOverElse = stat->elsebody && !thenTerminates;

        if (jumpOverElse)
        {
            thenLabel = bytecode.emitLabel();
            bytecode.emitAD(LOP_JUMP, 0, 0);
        }

        size_t elseLabel = bytecode.emitLabel();
        emitClauseFailureClose(closeReg);

        if (stat->elsebody)
            compileStat(stat->elsebody);

        patchJumps(stat, elseJump, elseLabel);

        if (jumpOverElse)
            patchJump(stat, thenLabel, bytecode.emitLabel());
    }

    void compileStatIf(AstStatIf* stat)
    {
        if (stat->clauses.size != 0)
            return compileStatIfClauses(stat);

        // Optimization: condition is always false => we only need the else body
        if (isConstantFalse(stat->condition))
        {
            if (stat->elsebody)
                compileStat(stat->elsebody);
            return;
        }

        // Optimization: condition is always false but isn't a constant => we only need the else body and condition's side effects
        if (AstExprBinary* cand = stat->condition->as<AstExprBinary>(); cand && cand->op == AstExprBinary::And && isConstantFalse(cand->right))
        {
            compileExprSide(cand->left);
            if (stat->elsebody)
                compileStat(stat->elsebody);
            return;
        }

        // Optimization: body is a "break" statement with no "else" => we can directly break out of the loop in "then" case
        if (!stat->elsebody && isStatBreak(stat->thenbody) && !areLocalsCaptured(loops[targetLoop()].localOffset))
        {
            // fallthrough = continue with the loop as usual
            std::vector<size_t> elseJump;
            compileConditionValue(stat->condition, nullptr, elseJump, true);

            for (size_t jump : elseJump)
                loopJumps.push_back({LoopJump::Break, jump, targetLoop()});
            return;
        }

        AstStatContinue* continueStatement = extractStatContinue(stat->thenbody);

        // Optimization: body is a "continue" statement with no "else" => we can directly continue in "then" case
        if (!stat->elsebody && continueStatement != nullptr && !areLocalsCaptured(loops[targetLoop()].localOffsetContinue))
        {
            // track continue statement for repeat..until validation (validateContinueUntil)
            if (!loops[targetLoop()].continueUsed)
                loops[targetLoop()].continueUsed = continueStatement;

            // fallthrough = proceed with the loop body as usual
            std::vector<size_t> elseJump;
            compileConditionValue(stat->condition, nullptr, elseJump, true);

            for (size_t jump : elseJump)
                loopJumps.push_back({LoopJump::Continue, jump, targetLoop()});
            return;
        }

        std::vector<size_t> elseJump;
        compileConditionValue(stat->condition, nullptr, elseJump, false);

        // Luwu String Extensions (rfcs/string-extensions.md): the then-branch of `if type(x) == "string"` knows `x` is a
        // string, so its method calls compile as function calls (see stringMethodAsFunctionCall)
        AstLocal* stringLocal = matchTypeStringCheck(stat->condition);
        if (stringLocal && regionWritesLocal(stat->thenbody, stringLocal))
            stringLocal = nullptr;

        bool previousString = false;
        if (stringLocal)
        {
            previousString = isStringProvenLocal(stringLocal);
            stringProvenLocals[stringLocal] = true;
        }

        // Luwu Integers (rfcs/integers.md): the then-branch of `if type(x) == "integer"` knows `x` holds an integer, so
        // bit methods called on it return one value (isExprMultRet)
        AstLocal* integerLocal = usesIntegerProofs() ? integerProofs.provenByCondition(stat->condition, stat->thenbody) : nullptr;
        if (integerLocal && getLocalReg(integerLocal) < 0)
            integerLocal = nullptr;

        bool previousInteger = integerLocal && integerProofs.setProven(integerLocal, true);

        compileProvenBranch(
            stat->condition,
            stat->thenbody,
            [&]()
            {
                compileStat(stat->thenbody);
            }
        );

        if (stringLocal)
            stringProvenLocals[stringLocal] = previousString;

        if (integerLocal)
            integerProofs.setProven(integerLocal, previousInteger);

        if (stat->elsebody && elseJump.size() > 0)
        {
            // we don't need to skip past "else" body if "then" ends with return/break/continue
            // this is important because, if "else" also ends with return, we may *not* have any statement to skip to!
            if (alwaysTerminates(stat->thenbody))
            {
                size_t elseLabel = bytecode.emitLabel();

                compileStat(stat->elsebody);

                patchJumps(stat, elseJump, elseLabel);
            }
            else
            {
                size_t thenLabel = bytecode.emitLabel();

                bytecode.emitAD(LOP_JUMP, 0, 0);

                size_t elseLabel = bytecode.emitLabel();

                compileStat(stat->elsebody);

                size_t endLabel = bytecode.emitLabel();

                patchJumps(stat, elseJump, elseLabel);
                patchJump(stat, thenLabel, endLabel);
            }
        }
        else
        {
            size_t endLabel = bytecode.emitLabel();

            patchJumps(stat, elseJump, endLabel);
        }
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): `while local x = f() when c do`. The chain runs before every iteration, and its
    // bindings are locals of the iteration: closed (if captured) and popped before jumping back, so a closure in the
    // body captures that iteration's value, as with a `for` variable. A failing clause leaves the loop through a
    // CLOSEUPVALS when a later clause captured an earlier binding (see capturedLocalsReg).
    void compileStatWhileClauses(AstStatWhile* stat)
    {
        size_t oldJumps = loopJumps.size();
        size_t oldLocals = localStack.size();

        loops.push_back({oldLocals, oldLocals, nullptr});
        hasLoops = true;

        size_t loopLabel = bytecode.emitLabel();

        std::vector<size_t> elseJump;
        size_t contLabel = 0;

        int closeReg = compileGuardedBranch(
            stat->clauses,
            elseJump,
            stat->body,
            /* loopHeader */ true,
            /* closeAfter */ true,
            [&]()
            {
                compileStat(stat->body);
                contLabel = bytecode.emitLabel();
            }
        );

        size_t backLabel = bytecode.emitLabel();

        setDebugLine(stat->condition);

        bytecode.emitAD(LOP_JUMPBACK, 0, 0);

        size_t endLabel = bytecode.emitLabel();
        emitClauseFailureClose(closeReg);

        patchJump(stat, backLabel, loopLabel);
        patchJumps(stat, elseJump, endLabel);

        patchLoopJumps(stat, oldJumps, endLabel, contLabel);

        loops.pop_back();
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x or return v` as a statement compiles as the
    // `if not x then return v end` it replaces, and `x and break` as `if x then break end`, with every shortcut an `if`
    // gets (a `break` or `continue` body is a single jump to the loop's exit or continue label). In `x or y and continue`
    // the `if` body is the statement `y and continue`.
    void compileStatLeave(AstStatExpr* stat, AstExprBinary* binary)
    {
        AstExpr* right = withoutGroups(binary->right);

        AstStatExpr rightStat(right->location, right);
        AstStat* rightStats[] = {&rightStat};
        AstStatBlock rightBlock(right->location, AstArray<AstStat*>{rightStats, 1});

        AstExprDo* leave = asLeave(right);
        AstStatBlock* body = leave ? leave->body : &rightBlock;

        AstExprUnary notLeft(binary->left->location, AstExprUnary::Op::Not, binary->left);
        AstExpr* condition = binary->op == AstExprBinary::Or ? static_cast<AstExpr*>(&notLeft) : binary->left;

        AstStatIf guard(stat->location, condition, body, nullptr, std::nullopt, std::nullopt, stat->location);
        compileStatIf(&guard);
    }

    // Luwu ok operators: `x ? return v` as a statement runs the leave when x isn't ok
    void compileStatOkLeave(AstExprOkCoalesce* expr)
    {
        AstExprDo* leave = asLeave(expr->right);
        LUAU_ASSERT(leave);

        size_t okLabel = 0;
        {
            RegScope rs(this);
            uint8_t reg = allocReg(expr, 1u);
            compileExprTemp(expr->left, reg);
            okLabel = compileOkTestJump(expr, reg, /* jumpWhenOk= */ true);
        }

        compileStat(leave->body);
        patchJump(expr, okLabel, bytecode.emitLabel());
    }

    void compileStatWhile(AstStatWhile* stat)
    {
        if (stat->clauses.size != 0)
            return compileStatWhileClauses(stat);

        // Optimization: condition is always false => there's no loop!
        if (isConstantFalse(stat->condition))
            return;

        size_t oldJumps = loopJumps.size();
        size_t oldLocals = localStack.size();

        loops.push_back({oldLocals, oldLocals, nullptr});
        hasLoops = true;

        size_t loopLabel = bytecode.emitLabel();

        std::vector<size_t> elseJump;
        loops.back().compilingHeader = true;
        compileConditionValue(stat->condition, nullptr, elseJump, false);
        loops.back().compilingHeader = false;

        compileStat(stat->body);

        size_t contLabel = bytecode.emitLabel();

        size_t backLabel = bytecode.emitLabel();

        setDebugLine(stat->condition);

        // Note: this is using JUMPBACK, not JUMP, since JUMPBACK is interruptable and we want all loops to have at least one interruptable
        // instruction
        bytecode.emitAD(LOP_JUMPBACK, 0, 0);

        size_t endLabel = bytecode.emitLabel();

        patchJump(stat, backLabel, loopLabel);
        patchJumps(stat, elseJump, endLabel);

        patchLoopJumps(stat, oldJumps, endLabel, contLabel);

        loops.pop_back();
    }

    void compileStatRepeat(AstStatRepeat* stat)
    {
        size_t oldJumps = loopJumps.size();
        size_t oldLocals = localStack.size();

        loops.push_back({oldLocals, oldLocals, nullptr});
        hasLoops = true;

        size_t loopLabel = bytecode.emitLabel();

        // note: we "inline" compileStatBlock here so that we can close/pop locals after evaluating condition
        // this is necessary because condition can access locals declared inside the repeat..until body
        AstStatBlock* body = stat->body;

        RegScope rs(this);

        preallocateHoistedBindings(body);
        loops.back().localOffsetContinue = localStack.size();

        bool continueValidated = false;
        size_t conditionLocals = 0;
        std::vector<AssertProof> assertProofs;

        for (size_t i = 0; i < body->body.size; ++i)
        {
            compileStat(body->body.data[i]);
            noteAssertProof(body->body.data[i], body->body, i, assertProofs);

            // continue statement inside the repeat..until loop should not close upvalues defined directly in the loop body before it
            // this is because the upvalues defined inside the loop body may be captured by a closure defined in the until
            // expression that continue will jump to.
            // but any locals defined in nested blocks or after first continue (which performs validateContinueUntil) do have to be closed
            // Luwu: from upstream's LuauCompileContinueEagerClose (0.737)
            if (!loops.back().continueUsed)
                loops.back().localOffsetContinue = localStack.size();

            // if continue was called from this statement, any local defined after this in the loop body should not be accessed by until condition
            // it is sufficient to check this condition once, as if this holds for the first continue, it must hold for all subsequent continues.
            if (loops.back().continueUsed && !continueValidated)
            {
                // Luwu: a `continue` can be inside this statement's own initializer (`local x = do ... continue ...`), which
                // leaves this statement's locals unwritten too. Upstream's `continue` is a statement, so it starts at i + 1.
                validateContinueUntil(loops.back().continueUsed, stat->condition, body, i);
                continueValidated = true;
                conditionLocals = localStack.size();
            }
        }

        // a `continue` before an assert reaches the condition without passing it
        restoreAssertProofs(assertProofs);

        // if continue was used, some locals might not have had their initialization completed
        // the lifetime of these locals has to end before the condition is executed
        // because referencing skipped locals is not possible from the condition, this earlier closure doesn't affect upvalues
        if (continueValidated)
        {
            // if continueValidated is set, it means we have visited at least one body node and size > 0
            setDebugLineEnd(body->body.data[body->body.size - 1]);

            closeLocals(conditionLocals);

            popLocals(conditionLocals);
        }

        size_t contLabel = bytecode.emitLabel();

        size_t endLabel;

        setDebugLine(stat->condition);

        if (isConstantTrue(stat->condition))
        {
            closeLocals(oldLocals);

            endLabel = bytecode.emitLabel();
        }
        else
        {
            std::vector<size_t> skipJump;
            loops.back().compilingHeader = true;
            compileConditionValue(stat->condition, nullptr, skipJump, true);
            loops.back().compilingHeader = false;

            // we close locals *after* we compute loop conditionals because during computation of condition it's (in theory) possible that user code
            // mutates them
            closeLocals(oldLocals);

            size_t backLabel = bytecode.emitLabel();

            // Note: this is using JUMPBACK, not JUMP, since JUMPBACK is interruptable and we want all loops to have at least one interruptable
            // instruction
            bytecode.emitAD(LOP_JUMPBACK, 0, 0);

            size_t skipLabel = bytecode.emitLabel();

            // we need to close locals *again* after the loop ends because the first closeLocals would be jumped over on the last iteration
            closeLocals(oldLocals);

            endLabel = bytecode.emitLabel();

            patchJump(stat, backLabel, loopLabel);
            patchJumps(stat, skipJump, skipLabel);
        }

        popLocals(oldLocals);

        patchLoopJumps(stat, oldJumps, endLabel, contLabel);

        loops.pop_back();
    }

    void compileInlineReturn(AstStatReturn* stat, bool fallthrough)
    {
        setDebugLine(stat); // normally compileStat sets up line info, but compileInlineReturn can be called directly

        InlineFrame frame = inlineFrames.back();

        compileExprListTemp(stat->list, frame.target, frame.targetCount, /* targetTop= */ false);

        closeLocals(frame.localOffset);

        size_t jumpLabel = bytecode.emitLabel();
        bytecode.emitAD(LOP_JUMP, 0, 0);

        inlineFrames.back().returnJumps.push_back(jumpLabel);
    }

    void compileStatReturn(AstStatReturn* stat)
    {
        // LOP_RETURN encoding uses 255 to signal a multret
        if (stat->list.size >= 255)
            CompileError::raise(stat->location, "Exceeded return count limit; simplify the code to compile");

        AstExprCall* tailCallExpr = stat->list.size == 1 ? stat->list.data[0]->as<AstExprCall>() : nullptr;
        if (FFlag::LuwuNoFenv && FFlag::DebugLuwuProperTailCalls && tailCallExpr && !isConstant(tailCallExpr) && !isTryResultCall(tailCallExpr) &&
            !valueTags.direct.contains(tailCallExpr) && inlineFrames.empty() && tryRangeDepth == 0)
        {
            RegScope rs(this);

            // Asking for exactly one result lets the call be inlined. That never makes a recursive tail call grow the stack:
            // a function known to return one value only tail calls functions compiled before it.
            bool multRet = isExprMultRet(tailCallExpr);
            uint8_t targetCount = multRet ? 0 : 1;
            uint8_t target = multRet ? regTop : allocReg(stat, 1u);

            // A return inside the call's arguments (in a do expression or a match arm) compiles a tail call of its own and
            // sets the flag. Restoring it on the way out keeps that return from answering for this one.
            bool outerTailCallEmitted = tailCallEmitted;
            tailCallEmitted = false;
            compileExprCall(tailCallExpr, target, targetCount, /* targetTop= */ true, multRet, /* tailCall= */ true);
            bool emitted = tailCallEmitted;
            tailCallEmitted = outerTailCallEmitted;

            if (multRet || emitted)
                hasMultiRet = true;

            if (!emitted)
            {
                closeLocals(0);
                bytecode.emitABC(LOP_RETURN, target, multRet ? 0 : 2, 0);
            }
            return;
        }

        RegScope rs(this);

        uint8_t temp = 0;
        bool consecutive = false;
        bool multRet = false;

        // Optimization: return locals directly instead of copying them into a temporary
        // this is very important for a single return value and occasionally effective for multiple values
        if (int reg = stat->list.size > 0 ? getExprLocalReg(stat->list.data[0]) : -1; reg >= 0)
        {
            temp = uint8_t(reg);
            consecutive = true;

            for (size_t i = 1; i < stat->list.size; ++i)
                if (getExprLocalReg(stat->list.data[i]) != int(temp + i))
                {
                    consecutive = false;
                    break;
                }
        }

        if (!consecutive && stat->list.size == 1 && !isExprMultRet(stat->list.data[0]))
        {
            // Single expression return might be able to elide the extra move into the fresh register
            temp = allocReg(stat, 1u);
            temp = compileExprAutoTemp(stat->list.data[0], temp);
        }
        else if (!consecutive && stat->list.size > 0)
        {
            temp = allocReg(stat, unsigned(stat->list.size));

            // Note: if the last element is a function call or a vararg specifier, then we need to somehow return all values that that call returned
            for (size_t i = 0; i < stat->list.size; ++i)
                if (i + 1 == stat->list.size)
                    multRet = compileExprTempMultRet(stat->list.data[i], uint8_t(temp + i));
                else
                    compileExprTempTop(stat->list.data[i], uint8_t(temp + i));
        }

        closeLocals(0);

        if (multRet)
            hasMultiRet = true;

        bytecode.emitABC(LOP_RETURN, uint8_t(temp), multRet ? 0 : uint8_t(stat->list.size + 1), 0);
    }

    bool areLocalsRedundant(AstStatLocal* stat)
    {
        // Extra expressions may have side effects
        if (stat->values.size > stat->vars.size)
            return false;

        for (AstLocal* local : stat->vars)
        {
            if (FFlag::LuauExportValueSyntax && local->isExported)
            {
                // exported locals must be written to the export table
                return false;
            }

            // functions above the declaration read the binding's register
            if (local->hoistedUntil)
                return false;

            Variable* v = variables.find(local);

            if (!v || !v->constant)
                return false;
        }

        return true;
    }

    // Luwu bundles: the most values an unfolded bundle keeps in registers
    static constexpr unsigned kMaxUnfoldedBundleValues = 12;

    // Luwu bundles: whether the field `field` of a pattern reads a position of a bundle of `size`, as `.{ 2 as b }` does
    static bool readsBundlePosition(const AstDestructureField& field, unsigned size)
    {
        AstExprConstantNumber* position = field.keyExpr ? field.keyExpr->as<AstExprConstantNumber>() : nullptr;
        return field.keyIsPosition && position && position->value >= 1 && position->value <= double(size);
    }

    // Luwu collections: the size of the bundle every `give` of `expr` constructs, or 0 when one gives anything else or
    // the sizes differ. Gives of nested `do` expressions belong to those, except the shorthand's (`x or give v`).
    unsigned bundleSizeOfGives(AstExprDo* expr)
    {
        unsigned size = 0;
        for (AstStatGive* give : expr->gives())
        {
            unsigned giveSize = bundleConstructionSize(give->value);
            if (giveSize == 0 || (size != 0 && giveSize != size))
                return 0;
            size = giveSize;
        }
        return size;
    }

    // Luwu collections: the arguments of a bundle construction into consecutive registers from `target`, in order
    void compileBundleElements(AstExprCall* call, uint8_t target)
    {
        LUAU_ASSERT(call);
        for (size_t i = 0; i < call->args.size; i++)
        {
            RegScope rs(this);
            compileExpr(call->args.data[i], uint8_t(target + i), /* targetTemp= */ true);
        }
    }

    // Luwu bundles: `const .(a, b) = .(x, y)` creates no object. The hidden local a destructuring desugars to gets one
    // register per value, and its position reads become those registers (see compileExprIndexExpr). A `do` expression
    // unfolds the same way when every `give` builds a bundle of the same size. Like a fastcall, this assumes `bundle` is
    // the builtin library when the module never assigns it; anything the pattern reads that isn't a position of the
    // bundle keeps the object.
    bool tryCompileUnfoldedBundle(AstStatLocal* stat)
    {
        AstDestructurePattern* pattern = stat->destructure;
        if (!pattern || stat->vars.size != 1 || stat->values.size != 1 || stat->vars.data[0] != pattern->local)
            return false;

        AstLocal* local = pattern->local;
        if (strcmp(local->name.value, kDestructuredLocalName) != 0)
            return false;

        AstExpr* value = stat->values.data[0];
        while (AstExprGroup* group = value->as<AstExprGroup>())
            value = group->expr;

        AstExprDo* doExpr = value->as<AstExprDo>();
        unsigned size = doExpr ? bundleSizeOfGives(doExpr) : bundleConstructionSize(value);
        if (size == 0 || size > kMaxUnfoldedBundleValues)
            return false;

        // the error for a `*` lists the bundle's values, and reads them from the object
        if (pattern->glob)
            return false;

        // a position past the bundle's end raises, so the object stays
        if (pattern->positional && pattern->fields.size > size)
            return false;

        for (const AstDestructureField& field : pattern->fields)
        {
            if (!pattern->positional && !readsBundlePosition(field, size))
                return false;
        }

        uint8_t reg = allocReg(stat, size);
        uint32_t allocpc = bytecode.getDebugPC();

        if (doExpr)
            compileExprDo(doExpr, reg, /* targetTemp= */ true, size);
        else
            compileBundleElements(value->as<AstExprCall>(), reg);

        pushLocal(local, reg, allocpc);
        unfoldedBundles[local] = {reg, size};
        return true;
    }

    // Luwu collections: a local bound to an unfolded bundle's element (`local first = (destructured).1`) uses the
    // element's register, the way `local a = b` reuses `b`'s. Only when nothing writes it, since two bindings can
    // share an element.
    bool tryBindBundleElement(AstStatLocal* stat)
    {
        if (stat->vars.size != 1 || stat->values.size != 1 || stat->vars.data[0]->isExported)
            return false;

        std::optional<uint8_t> source = unfoldedBundleElement(stat->values.data[0]);
        if (!source)
            return false;

        Variable* lv = variables.find(stat->vars.data[0]);
        if (lv && lv->written)
            return false;

        pushLocal(stat->vars.data[0], *source, kDefaultAllocPc);
        return true;
    }

    // Luwu collections: the register holding the value `read` takes from an unfolded bundle by position (`.(a, b)`,
    // `.{ 2 as b }`)
    std::optional<uint8_t> unfoldedBundleElement(AstExpr* read)
    {
        AstExprIndexExpr* element = read->as<AstExprIndexExpr>();
        if (!element || !element->positional)
            return std::nullopt;

        AstExprLocal* local = element->expr->as<AstExprLocal>();
        const UnfoldedBundle* bundle = local ? unfoldedBundles.find(local->local) : nullptr;
        if (!bundle)
            return std::nullopt;

        // tryCompileUnfoldedBundle only unfolds a bundle whose every read is one of its positions
        AstExprConstantNumber* position = element->index->as<AstExprConstantNumber>();
        LUAU_ASSERT(position && position->value >= 1 && unsigned(position->value) <= bundle->size);
        return uint8_t(bundle->reg + unsigned(position->value) - 1);
    }

    // Luwu collections: an element of an unfolded bundle into `target`, a move from the register holding it
    bool tryCompileUnfoldedBundleRead(AstExpr* read, uint8_t target)
    {
        std::optional<uint8_t> source = unfoldedBundleElement(read);
        if (!source)
            return false;

        if (target != *source)
            bytecode.emitABC(LOP_MOVE, target, *source, 0);
        return true;
    }

    void compileStatLocal(AstStatLocal* stat)
    {
        // Luwu try expressions: a result only ever read through its fields stays in registers
        if (stat->vars.size == 1 && stat->values.size == 1 && tryResultLocals.contains(stat->vars.data[0]))
        {
            if (AstExprTry* expr = withoutGroups(stat->values.data[0])->as<AstExprTry>())
                return compileStatLocalTryInRegisters(stat, expr);
        }

        // Optimization: we don't need to allocate and assign const locals, since their uses will be constant-folded
        if (options.optimizationLevel >= 1 && options.debugLevel <= 1 && areLocalsRedundant(stat))
            return;

        if (isHoisted(stat))
        {
            compileHoistedLocals(stat);
            return;
        }

        if (options.optimizationLevel >= 1 && (tryCompileUnfoldedBundle(stat) || tryBindBundleElement(stat)))
            return;

        // Optimization: for 1-1 local assignments, we can reuse the register *if* neither local is mutated
        if (options.optimizationLevel >= 1 && stat->vars.size == 1 && stat->values.size == 1)
        {
            if (AstExprLocal* re = getExprLocal(stat->values.data[0]))
            {
                Variable* lv = variables.find(stat->vars.data[0]);
                Variable* rv = variables.find(re->local);

                // Luwu Classes (rfcs/classes): the register of a class or tag still changes when its declaration runs
                const bool* finalized = classLocalFinalized.find(re->local);
                bool neverMutated = (!lv || !lv->written) && (!rv || !rv->written) && (!finalized || *finalized);

                if (int reg = getExprLocalReg(re); reg >= 0 && neverMutated && !stat->vars.data[0]->isExported && !re->local->isExported)
                {
                    pushLocal(stat->vars.data[0], uint8_t(reg), kDefaultAllocPc);
                    return;
                }
            }

            // Declaration of a local that becomes the inlined function result can use the return target register
            if (!inlineFrames.empty() && inlineFrames.back().resultLocal == stat->vars.data[0])
            {
                compileExprTemp(stat->values.data[0], inlineFrames.back().target);
                pushLocal(stat->vars.data[0], inlineFrames.back().target, kDefaultAllocPc);
                return;
            }
        }

        // Luwu Export Values (rfcs/export-values.md): exported locals are read from the export table. The registers of a statement
        // that only declares exports are freed when the statement ends. Upstream keeps them until the module ends and can't
        // compile more than about 250 exported values.
        std::optional<RegScope> exportRegisters;
        bool onlyExports = FFlag::LuauExportValueSyntax &&
                           std::all_of(stat->vars.begin(), stat->vars.end(), [](AstLocal* local) { return local->isExported; });
        if (onlyExports)
        {
            // the table's register has to outlive the scope
            ensureExportTable(stat);
            exportRegisters.emplace(this);
        }

        // note: allocReg in this case allocates into parent block register - note that we don't have RegScope here
        uint8_t vars = allocReg(stat, unsigned(stat->vars.size));
        uint32_t allocpc = bytecode.getDebugPC();

        compileExprListTemp(stat->values, vars, uint8_t(stat->vars.size), /* targetTop= */ true);

        for (size_t i = 0; i < stat->vars.size; ++i)
        {
            AstLocal* local = stat->vars.data[i];
            if (FFlag::LuauExportValueSyntax && local->isExported)
            {
                ensureExportTable(stat);

                int32_t cid = bytecode.addConstantString(sref(local->name));
                if (cid < 0)
                    CompileError::raise(local->location, "Exceeded constant limit; simplify the code to compile");

                uint8_t tableReg = getExportTableReg(stat);
                bytecode.emitABC(LOP_SETTABLEKS, uint8_t(vars + i), tableReg, uint8_t(BytecodeBuilder::getStringHash(sref(local->name))));
                bytecode.emitAux(cid);
            }
            else
            {
                pushLocal(local, uint8_t(vars + i), allocpc);
            }
        }
    }

    // Luwu Final Bindings (rfcs/final-bindings.md): the bindings already have registers (see preallocateHoistedBindings). The
    // values can call functions that read those registers. Only the final values are written there.
    void compileHoistedLocals(AstStatLocal* stat)
    {
        if (stat->vars.size == 1 && stat->values.size == 1)
        {
            compileExpr(stat->values.data[0], getHoistedReg(stat->vars.data[0]));
        }
        else
        {
            RegScope rs(this);
            uint8_t values = allocReg(stat, unsigned(stat->vars.size));
            compileExprListTemp(stat->values, values, uint8_t(stat->vars.size), /* targetTop= */ true);

            for (size_t i = 0; i < stat->vars.size; ++i)
                bytecode.emitABC(LOP_MOVE, getHoistedReg(stat->vars.data[i]), uint8_t(values + i), 0);
        }

        for (AstLocal* local : stat->vars)
            finishHoistedLocal(local);
    }

    uint8_t getHoistedReg(AstLocal* local)
    {
        int reg = getLocalReg(local);
        LUAU_ASSERT(reg >= 0);
        return uint8_t(reg);
    }

    // From here on the register always holds the binding's value for debuggers, native code, and closures made below
    void finishHoistedLocal(AstLocal* local)
    {
        Local& l = locals[local];
        l.debugpc = bytecode.getDebugPC();
        l.allocpc = l.debugpc;
        regCaptured[l.reg] = false;
    }

    bool tryCompileUnrolledFor(AstStatFor* stat, int thresholdBase, int thresholdMaxBoost)
    {
        Constant one = {Constant::Type_Number};
        one.valueNumber = 1.0;

        Constant fromc = getConstant(stat->from);
        Constant toc = getConstant(stat->to);
        Constant stepc = stat->step ? getConstant(stat->step) : one;

        int tripCount = (fromc.type == Constant::Type_Number && toc.type == Constant::Type_Number && stepc.type == Constant::Type_Number)
                            ? getTripCount(fromc.valueNumber, toc.valueNumber, stepc.valueNumber)
                            : -1;

        bool bodyDeclaresClass = false;
        moduleIndex.forEachIn<AstStatClass>(
            stat->body,
            [&](AstStatClass* decl)
            {
                bodyDeclaresClass |= decl->isBlockScoped();
            }
        );
        if (bodyDeclaresClass)
        {
            bytecode.addDebugRemark("loop unroll failed: the loop declares a class");
            return false;
        }

        if (tripCount < 0)
        {
            bytecode.addDebugRemark("loop unroll failed: invalid iteration count");
            return false;
        }

        // the cost model counts a loop that never runs as free: it has to compile to nothing whatever its body holds
        if (tripCount == 0)
        {
            bytecode.addDebugRemark("loop unroll succeeded: empty loop");
            return true;
        }

        if (tripCount > thresholdBase)
        {
            bytecode.addDebugRemark("loop unroll failed: too many iterations (%d)", tripCount);
            return false;
        }

        if (Variable* lv = variables.find(stat->var); lv && lv->written)
        {
            bytecode.addDebugRemark("loop unroll failed: mutable loop variable");
            return false;
        }

        AstLocal* var = stat->var;
        uint64_t costModel = modelCost(moduleIndex, stat->body, &var, 1, builtins, constants);

        // we use a dynamic cost threshold that's based on the fixed limit boosted by the cost advantage we gain due to unrolling
        bool varc = true;
        int unrolledCost = computeCost(costModel, &varc, 1) * tripCount;
        int baselineCost = (computeCost(costModel, nullptr, 0) + 1) * tripCount;
        int unrollProfit = (unrolledCost == 0) ? thresholdMaxBoost : std::min(thresholdMaxBoost, 100 * baselineCost / unrolledCost);

        int threshold = thresholdBase * unrollProfit / 100;

        if (unrolledCost > threshold)
        {
            bytecode.addDebugRemark(
                "loop unroll failed: too expensive (iterations %d, cost %d, profit %.2fx)", tripCount, unrolledCost, double(unrollProfit) / 100
            );
            return false;
        }

        bytecode.addDebugRemark("loop unroll succeeded (iterations %d, cost %d, profit %.2fx)", tripCount, unrolledCost, double(unrollProfit) / 100);

        compileUnrolledFor(stat, tripCount, fromc.valueNumber, stepc.valueNumber);
        return true;
    }

    void compileUnrolledFor(AstStatFor* stat, int tripCount, double from, double step)
    {
        AstLocal* var = stat->var;

        size_t oldLocals = localStack.size();
        size_t oldJumps = loopJumps.size();

        loops.push_back({oldLocals, oldLocals, nullptr});

        // record every iteration's changes after the enclosing fold's, so undoing restores the pre-loop state
        size_t exprChangeSize = exprChanges.size();
        size_t localChangeSize = localChanges.size();

        // Luwu: the body is compiled once per iteration
        RepeatedCompile repeated(this);

        for (int iv = 0; iv < tripCount; ++iv)
        {
            spendBudget(stat->location);

            // we need to re-fold constants in the loop body with the new value; this reuses computed constant values elsewhere in the tree
            locstants[var].type = Constant::Type_Number;
            // Luwu: from upstream's LuauCompileLoopUnrollNegativeZero (0.747). The first iteration keeps `from` exactly: `-0 + 0 * step`
            // would be +0.
            locstants[var].valueNumber = iv == 0 ? from : from + iv * step;

            foldConstants(
                moduleIndex,
                constants,
                variables,
                locstants,
                builtinsFold,
                builtinsFoldLibraryK,
                options.vectorPrecision == 1,
                options.libraryMemberConstantCb,
                stat,
                names,
                tableConstants,
                classConstants,
                &exprChanges,
                &localChanges
            );

            size_t iterJumps = loopJumps.size();

            compileStat(stat->body);

            // all continue jumps need to go to the next iteration
            size_t contLabel = bytecode.emitLabel();

            for (size_t i = iterJumps; i < loopJumps.size(); ++i)
                if (loopJumps[i].type == LoopJump::Continue)
                    patchJump(stat, loopJumps[i].label, contLabel);
        }

        // all break jumps need to go past the loop
        size_t endLabel = bytecode.emitLabel();

        for (size_t i = oldJumps; i < loopJumps.size(); ++i)
            if (loopJumps[i].type == LoopJump::Break)
                patchJump(stat, loopJumps[i].label, endLabel);

        loopJumps.resize(oldJumps);

        loops.pop_back();

        // clean up fold state in case we need to recompile - normally we compile the loop body once, but due to inlining we may need to do it again
        locstants[var].type = Constant::Type_Unknown;

        Compile::undoChanges(constants, exprChanges, exprChangeSize);
        Compile::undoChanges(locstants, localChanges, localChangeSize);
    }

    void compileStatFor(AstStatFor* stat)
    {
        RegScope rs(this);

        // Optimization: small loops can be unrolled when it is profitable
        if (options.optimizationLevel >= 2 && isConstant(stat->to) && isConstant(stat->from) && (!stat->step || isConstant(stat->step)))
            if (tryCompileUnrolledFor(stat, FInt::LuauCompileLoopUnrollThreshold, FInt::LuauCompileLoopUnrollThresholdMaxBoost))
                return;

        size_t oldLocals = localStack.size();
        size_t oldJumps = loopJumps.size();

        loops.push_back({oldLocals, oldLocals, nullptr});
        hasLoops = true;

        // register layout: limit, step, index
        uint8_t regs = allocReg(stat, 3u);

        // if the iteration index is assigned from within the loop, we need to protect the internal index from the assignment
        // to do that, we will copy the index into an actual local variable on each iteration
        // this makes sure the code inside the loop can't interfere with the iteration process (other than modifying the table we're iterating
        // through)
        uint8_t varreg = regs + 2;
        uint32_t varregallocpc = bytecode.getDebugPC();

        if (Variable* il = variables.find(stat->var); il && il->written)
            varreg = allocReg(stat, 1u);

        loops.back().compilingHeader = true;
        compileExprTemp(stat->from, uint8_t(regs + 2));
        compileExprTemp(stat->to, uint8_t(regs + 0));

        if (stat->step)
            compileExprTemp(stat->step, uint8_t(regs + 1));
        else
            bytecode.emitABC(LOP_LOADN, uint8_t(regs + 1), 1, 0);
        loops.back().compilingHeader = false;

        compileComprehensionPresize(stat, regs, /* range= */ true);

        size_t forLabel = bytecode.emitLabel();

        bytecode.emitAD(LOP_FORNPREP, regs, 0);

        size_t loopLabel = bytecode.emitLabel();

        if (varreg != regs + 2)
            bytecode.emitABC(LOP_MOVE, varreg, regs + 2, 0);

        pushLocal(stat->var, varreg, varregallocpc);

        compileStat(stat->body);

        closeLocals(oldLocals);
        popLocals(oldLocals);

        setDebugLine(stat);

        size_t contLabel = bytecode.emitLabel();

        size_t backLabel = bytecode.emitLabel();

        bytecode.emitAD(LOP_FORNLOOP, regs, 0);

        size_t endLabel = bytecode.emitLabel();

        patchJump(stat, forLabel, endLabel);
        patchJump(stat, backLabel, loopLabel);

        patchLoopJumps(stat, oldJumps, endLabel, contLabel);

        loops.pop_back();
    }

    // Luwu bundles: the most values a bundle holds (LUWU_BUNDLE_LIMIT in the VM). A larger construction raises.
    static constexpr unsigned kMaxBundleValues = 1024;

    // Luwu bundles: whether `expr` calls a builtin that returns one value, such as `tonumber(x)`. isExprMultRet only says so
    // at O2. A bundle's construction can rely on this at O1 too because it already assumes that `bundle` is the builtin
    // library. A module that uses getfenv or setfenv can replace a builtin without the compiler seeing an assignment.
    bool isOneResultBuiltinCall(AstExpr* expr)
    {
        AstExprCall* call = expr->as<AstExprCall>();
        if (!call || getfenvUsed || setfenvUsed)
            return false;

        const int* bfid = builtins.find(call);
        return bfid && *bfid != LBF_NONE && getBuiltinInfo(*bfid).results == 1;
    }

    // Luwu bundles: the size of the bundle `expr` constructs, a `bundle.pack` call (which `.(a, b)` is) whose last argument
    // isn't a multiret. 0 for anything else.
    unsigned bundleConstructionSize(AstExpr* expr)
    {
        AstExprCall* call = expr->as<AstExprCall>();
        if (!FFlag::DebugLuwuBundles || !call || call->self || call->args.size > kMaxBundleValues)
            return 0;

        Builtin builtin = getBuiltin(call->func, globals, variables);
        if (!builtin.isMethod("bundle", "pack"))
            return 0;

        if (call->args.size == 0)
            return 0;

        AstExpr* last = call->args.data[call->args.size - 1];
        bool spreads = isExprMultRet(last) && !isOneResultBuiltinCall(last);
        return spreads ? 0 : unsigned(call->args.size);
    }

    // Luwu collections: the most elements a loop header unfolds, from a table literal (`for _, v in { a, b }`) or a
    // bundle's construction
    static constexpr size_t kMaxUnfoldedLoopItems = 4;

    // Luwu collections: the elements of the value a `for ... in` loop unfolds instead of building it (see
    // tryCompileUnfoldedForIn). Empty when it can't be unfolded.
    struct UnfoldedLoopValue
    {
        std::vector<AstExpr*> elements;
        // A table skips its `nil` items when iterated; a bundle yields every slot
        bool skipsNil = false;
    };

    UnfoldedLoopValue unfoldedLoopValue(AstExpr* value)
    {
        UnfoldedLoopValue unfolded;
        unsigned bundleSize = bundleConstructionSize(value);
        if (bundleSize > 0 && bundleSize <= kMaxUnfoldedLoopItems)
        {
            AstExprCall* call = value->as<AstExprCall>();
            unfolded.elements.assign(call->args.begin(), call->args.end());
            return unfolded;
        }

        AstExprTable* table = value->as<AstExprTable>();
        if (!table || table->items.size == 0 || table->items.size > kMaxUnfoldedLoopItems)
            return unfolded;

        for (const AstExprTable::Item& item : table->items)
        {
            if (item.kind != AstExprTable::Item::Kind::List)
                return {};
        }

        // a call or `...` as the last item adds as many items as it returns; a bundle's construction returns one
        AstExpr* last = table->items.data[table->items.size - 1].value;
        if (isExprMultRet(last) && bundleConstructionSize(last) == 0)
            return unfolded;

        for (const AstExprTable::Item& item : table->items)
            unfolded.elements.push_back(item.value);
        unfolded.skipsNil = true;
        return unfolded;
    }

    // Luwu collections: whether `body` reads or writes `local`
    bool mentionsLocal(AstStat* body, AstLocal* local)
    {
        bool found = false;
        moduleIndex.forEachIn<AstExprLocal>(
            body,
            [&](AstExprLocal* node)
            {
                found = found || node->local == local;
            }
        );
        return found;
    }

    // Luwu collections: `for i, v in bundle.Pair(a, b)`, and `for i, v in { a, b }` with up to four plain items,
    // build no bundle or table. Each element goes into a register and the body is compiled once per element. Each copy
    // binds `v` to its element's register and `i` to its position, and a closure in one copy captures that copy's `v`.
    // A table literal's `nil` items are skipped the way iterating the table skips them. Like a fastcall, this assumes
    // `collections` is the builtin library when the module never assigns it.
    bool tryCompileUnfoldedForIn(AstStatForIn* stat)
    {
        if (stat->values.size != 1 || stat->vars.size == 0)
            return false;

        UnfoldedLoopValue unfolded = unfoldedLoopValue(stat->values.data[0]);
        if (unfolded.elements.empty())
            return false;

        RegScope rs(this);
        uint8_t elements = allocReg(stat, unsigned(unfolded.elements.size()));
        for (size_t i = 0; i < unfolded.elements.size(); i++)
        {
            RegScope rsElement(this);
            compileExpr(unfolded.elements[i], uint8_t(elements + i), /* targetTemp= */ true);
        }

        // the position and any extra variables only get a register when the body uses them
        std::vector<uint8_t> extraRegs(stat->vars.size, kInvalidReg);
        for (size_t v = 0; v < stat->vars.size; v++)
        {
            if (v != 1 && mentionsLocal(stat->body, stat->vars.data[v]))
                extraRegs[v] = allocReg(stat, 1u);
        }

        size_t oldLocals = localStack.size();
        size_t oldJumps = loopJumps.size();
        loops.push_back({oldLocals, oldLocals, nullptr});
        // Luwu: the body is compiled once per element
        RepeatedCompile repeated(this);

        for (size_t i = 0; i < unfolded.elements.size(); i++)
        {
            uint8_t element = uint8_t(elements + i);

            Constant constant = getConstant(unfolded.elements[i]);
            if (unfolded.skipsNil && constant.type == Constant::Type_Nil)
                continue;

            std::optional<size_t> skipLabel;
            if (unfolded.skipsNil && constant.type == Constant::Type_Unknown)
            {
                skipLabel = bytecode.emitLabel();
                bytecode.emitAD(LOP_JUMPXEQKNIL, element, 0);
                bytecode.emitAux(0);
            }

            for (size_t v = 0; v < stat->vars.size; v++)
            {
                if (v == 1)
                {
                    pushLocal(stat->vars.data[v], element, kDefaultAllocPc);
                    continue;
                }

                if (extraRegs[v] == kInvalidReg)
                    continue;

                if (v == 0)
                    bytecode.emitAD(LOP_LOADN, extraRegs[v], int16_t(i + 1));
                else
                    bytecode.emitABC(LOP_LOADNIL, extraRegs[v], 0, 0);
                pushLocal(stat->vars.data[v], extraRegs[v], kDefaultAllocPc);
            }

            size_t iterJumps = loopJumps.size();

            compileStat(stat->body);

            closeLocals(oldLocals);
            popLocals(oldLocals);

            // a `continue` and a skipped `nil` item go to the next element
            size_t contLabel = bytecode.emitLabel();
            for (size_t j = iterJumps; j < loopJumps.size(); ++j)
            {
                if (loopJumps[j].type == LoopJump::Continue)
                    patchJump(stat, loopJumps[j].label, contLabel);
            }
            if (skipLabel)
                patchJump(stat, *skipLabel, contLabel);
        }

        // a `break` goes past the last element
        size_t endLabel = bytecode.emitLabel();
        for (size_t j = oldJumps; j < loopJumps.size(); ++j)
        {
            if (loopJumps[j].type == LoopJump::Break)
                patchJump(stat, loopJumps[j].label, endLabel);
        }

        loopJumps.resize(oldJumps);
        loops.pop_back();
        return true;
    }

    void compileStatForIn(AstStatForIn* stat)
    {
        // Luwu collections: a bundle or small table literal in the loop header is never built (tryCompileUnfoldedForIn)
        if (options.optimizationLevel >= 1 && tryCompileUnfoldedForIn(stat))
            return;

        RegScope rs(this);

        size_t oldLocals = localStack.size();
        size_t oldJumps = loopJumps.size();

        loops.push_back({oldLocals, oldLocals, nullptr});
        hasLoops = true;

        // register layout: generator, state, index, variables...
        uint8_t regs = allocReg(stat, 3u);

        // this puts initial values of (generator, state, index) into the loop registers
        loops.back().compilingHeader = true;
        compileExprListTemp(stat->values, regs, 3, /* targetTop= */ true);
        loops.back().compilingHeader = false;

        compileComprehensionPresize(stat, regs, /* range= */ false);

        // note that we reserve at least 2 variables; this allows our fast path to assume that we need 2 variables instead of 1 or 2
        uint8_t vars = allocReg(stat, std::max(unsigned(stat->vars.size), 2u));
        LUAU_ASSERT(vars == regs + 3);
        uint32_t varsallocpc = bytecode.getDebugPC();

        LuauOpcode skipOp = LOP_FORGPREP;

        // Optimization: when we iterate via pairs/ipairs, we generate special bytecode that optimizes the traversal using internal iteration index
        // These instructions dynamically check if generator is equal to next/inext and bail out
        // They assume that the generator produces 2 variables, which is why we allocate at least 2 above (see vars assignment)
        if (options.optimizationLevel >= 1 && stat->vars.size <= 2)
        {
            if (stat->values.size == 1 && stat->values.data[0]->is<AstExprCall>())
            {
                Builtin builtin = getBuiltin(stat->values.data[0]->as<AstExprCall>()->func, globals, variables);

                if (builtin.isGlobal("ipairs")) // for .. in ipairs(t)
                    skipOp = LOP_FORGPREP_INEXT;
                else if (builtin.isGlobal("pairs")) // for .. in pairs(t)
                    skipOp = LOP_FORGPREP_NEXT;
            }
            else if (stat->values.size == 2 && (!getfenvUsed && !setfenvUsed))
            {
                Builtin builtin = getBuiltin(stat->values.data[0], globals, variables);

                if (builtin.isGlobal("next")) // for .. in next,t
                    skipOp = LOP_FORGPREP_NEXT;
            }
        }

        // first iteration jumps into FORGLOOP instruction, but for ipairs/pairs it does extra preparation that makes the cost of an extra instruction
        // worthwhile
        size_t skipLabel = bytecode.emitLabel();

        bytecode.emitAD(skipOp, regs, 0);

        size_t loopLabel = bytecode.emitLabel();

        for (size_t i = 0; i < stat->vars.size; ++i)
            pushLocal(stat->vars.data[i], uint8_t(vars + i), varsallocpc);

        compileStat(stat->body);

        closeLocals(oldLocals);
        popLocals(oldLocals);

        setDebugLine(stat);

        size_t contLabel = bytecode.emitLabel();

        size_t backLabel = bytecode.emitLabel();

        // FORGLOOP uses aux to encode variable count and fast path flag for ipairs traversal in the high bit
        bytecode.emitAD(LOP_FORGLOOP, regs, 0);
        bytecode.emitAux((skipOp == LOP_FORGPREP_INEXT ? 0x80000000 : 0) | uint32_t(stat->vars.size));

        size_t endLabel = bytecode.emitLabel();

        patchJump(stat, skipLabel, backLabel);
        patchJump(stat, backLabel, loopLabel);

        patchLoopJumps(stat, oldJumps, endLabel, contLabel);

        loops.pop_back();
    }

    struct Assignment
    {
        LValue lvalue;

        uint8_t conflictReg = kInvalidReg;
        uint8_t valueReg = kInvalidReg;
    };

    // This function analyzes assignments and marks assignment conflicts: cases when a variable is assigned on lhs
    // but subsequently used on the rhs, assuming assignments are performed in order. Note that it's also possible
    // for a variable to conflict on the lhs, if it's used in an lvalue expression after it's assigned.
    // When conflicts are found, Assignment::conflictReg is allocated and that's where assignment is performed instead,
    // until the final fixup in compileStatAssign. Assignment::valueReg is allocated by compileStatAssign as well.
    //
    // Per Lua manual, section 3.3.3 (Assignments), the proper assignment order is only guaranteed to hold for syntactic access:
    //
    //     Note that this guarantee covers only accesses syntactically inside the assignment statement. If a function or a metamethod called
    //     during the assignment changes the value of a variable, Lua gives no guarantees about the order of that access.
    //
    // As such, we currently don't check if an assigned local is captured, which may mean it gets reassigned during a function call.
    void resolveAssignConflicts(AstStat* stat, std::vector<Assignment>& vars, const AstArray<AstExpr*>& values)
    {
        std::bitset<256> conflict;
        std::bitset<256> assigned;

        auto markReads = [&](AstExpr* value)
        {
            moduleIndex.forEachIn<AstExprLocal>(
                value,
                [&](AstExprLocal* node)
                {
                    int reg = getLocalReg(node->local);

                    if (reg >= 0 && assigned[reg])
                        conflict[reg] = true;
                }
            );
        };

        // mark any registers that are used *after* assignment as conflicting

        // first we go through assignments to locals, since they are performed before assignments to other l-values
        for (size_t i = 0; i < vars.size(); ++i)
        {
            const LValue& li = vars[i].lvalue;

            if (li.kind == LValue::Kind_Local)
            {
                if (i < values.size)
                    markReads(values.data[i]);

                assigned[li.reg] = true;
            }
        }

        // and now we handle all other l-values
        for (size_t i = 0; i < vars.size(); ++i)
        {
            const LValue& li = vars[i].lvalue;

            if (li.kind != LValue::Kind_Local && i < values.size)
                markReads(values.data[i]);
        }

        // mark any registers used in trailing expressions as conflicting as well
        for (size_t i = vars.size(); i < values.size; ++i)
            markReads(values.data[i]);

        // mark any registers used on left hand side that are also assigned anywhere as conflicting
        // this is order-independent because we evaluate all right hand side arguments into registers before doing table assignments
        for (const Assignment& var : vars)
        {
            const LValue& li = var.lvalue;

            bool indexed = li.kind == LValue::Kind_IndexName || li.kind == LValue::Kind_IndexNumber || li.kind == LValue::Kind_IndexExpr ||
                           li.kind == LValue::Kind_IndexBundle || li.kind == LValue::Kind_Qualified || li.kind == LValue::Kind_Positional;
            if (indexed && assigned[li.reg])
                conflict[li.reg] = true;

            bool usesIndexReg = li.kind == LValue::Kind_IndexExpr || li.kind == LValue::Kind_Qualified;
            if (usesIndexReg && assigned[li.index])
                conflict[li.index] = true;
        }

        // for any conflicting var, we need to allocate a temporary register where the assignment is performed, so that we can move the value later
        for (Assignment& var : vars)
        {
            const LValue& li = var.lvalue;

            if (li.kind == LValue::Kind_Local && conflict[li.reg])
                var.conflictReg = allocReg(stat, 1u);
        }
    }

    void compileStatAssign(AstStatAssign* stat)
    {
        RegScope rs(this);

        // Optimization: one to one assignments don't require complex conflict resolution machinery
        if (stat->vars.size == 1 && stat->values.size == 1)
        {
            LValue var = compileLValue(stat->vars.data[0], rs);

            // Optimization: assign to locals directly
            if (var.kind == LValue::Kind_Local)
            {
                compileExpr(stat->values.data[0], var.reg);
            }
            else
            {
                uint8_t reg = compileExprAuto(stat->values.data[0], rs);

                setDebugLine(stat->vars.data[0]);
                compileAssign(var, reg, stat->vars.data[0]);
            }
            return;
        }

        // compute all l-values: note that this doesn't assign anything yet but it allocates registers and computes complex expressions on the
        // left hand side - for example, in "a[expr] = foo" expr will get evaluated here
        std::vector<Assignment> vars(stat->vars.size);

        for (size_t i = 0; i < stat->vars.size; ++i)
            vars[i].lvalue = compileLValue(stat->vars.data[i], rs);

        // perform conflict resolution: if any expression refers to a local that is assigned before evaluating it, we assign to a temporary
        // register after this, vars[i].conflictReg is set for locals that need to be assigned in the second pass
        resolveAssignConflicts(stat, vars, stat->values);

        // compute rhs into (mostly) fresh registers
        // note that when the lhs assignment is a local, we evaluate directly into that register
        // this is possible because resolveAssignConflicts renamed conflicting locals into temporaries
        // after this, vars[i].valueReg is set to a register with the value for *all* vars, but some have already been assigned
        for (size_t i = 0; i < stat->vars.size && i < stat->values.size; ++i)
        {
            AstExpr* value = stat->values.data[i];

            if (i + 1 == stat->values.size && stat->vars.size > stat->values.size)
            {
                // allocate a consecutive range of regs for all remaining vars and compute everything into temps
                // note, this also handles trailing nils
                unsigned rest = unsigned(stat->vars.size - stat->values.size + 1);
                uint8_t temp = allocReg(stat, rest);

                compileExprTempN(value, temp, uint8_t(rest), /* targetTop= */ true);

                for (size_t j = i; j < stat->vars.size; ++j)
                    vars[j].valueReg = uint8_t(temp + (j - i));
            }
            else
            {
                Assignment& var = vars[i];

                // if target is a local, use compileExpr directly to target
                if (var.lvalue.kind == LValue::Kind_Local)
                {
                    var.valueReg = (var.conflictReg == kInvalidReg) ? var.lvalue.reg : var.conflictReg;

                    compileExpr(stat->values.data[i], var.valueReg);
                }
                else
                {
                    var.valueReg = compileExprAuto(stat->values.data[i], rs);
                }
            }
        }

        // compute expressions with side effects
        for (size_t i = stat->vars.size; i < stat->values.size; ++i)
            compileExprSide(stat->values.data[i]);

        // almost done... let's assign everything left to right, noting that locals were either written-to directly, or will be written-to in a
        // separate pass to avoid conflicts
        size_t varPos = 0;
        for (const Assignment& var : vars)
        {
            LUAU_ASSERT(var.valueReg != kInvalidReg);

            if (var.lvalue.kind != LValue::Kind_Local)
            {
                setDebugLine(var.lvalue.location);

                if (varPos < stat->vars.size)
                    compileAssign(var.lvalue, var.valueReg, stat->vars.data[varPos]);
                else
                    compileAssign(var.lvalue, var.valueReg, nullptr);
            }

            varPos++;
        }

        // all regular local writes are done by the prior loops by computing result directly into target, so this just handles conflicts OR
        // local copies from temporary registers in multret context, since in that case we have to allocate consecutive temporaries
        for (const Assignment& var : vars)
        {
            if (var.lvalue.kind == LValue::Kind_Local && var.valueReg != var.lvalue.reg)
                bytecode.emitABC(LOP_MOVE, var.lvalue.reg, var.valueReg, 0);
        }
    }

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): the container, then the values left to right into
    // consecutive registers. A call or `...` last pushes all of its values.
    void compileStatPush(AstStatPush* stat)
    {
        // LOP_PUSH encodes the value count + 1 in a byte, with 0 meaning multret
        if (stat->values.size >= 255)
            CompileError::raise(stat->location, "A push can take at most 254 values; push the rest in another statement");

        RegScope rs(this);

        uint8_t container = compileExprAuto(stat->target, rs);

        // Optimization: push one value from wherever it already is, such as a local's register, instead of copying it
        bool single = stat->values.size == 1 && !isExprMultRet(stat->values.data[0]);
        if (single)
        {
            uint8_t value = compileExprAuto(stat->values.data[0], rs);
            bytecode.emitABC(LOP_PUSH, container, value, 2);
            return;
        }

        uint8_t values = allocReg(stat, unsigned(stat->values.size));

        bool multRet = false;
        for (size_t i = 0; i < stat->values.size; ++i)
        {
            if (i + 1 == stat->values.size)
                multRet = compileExprTempMultRet(stat->values.data[i], uint8_t(values + i));
            else
                compileExprTempTop(stat->values.data[i], uint8_t(values + i));
        }

        bytecode.emitABC(LOP_PUSH, container, values, multRet ? 0 : uint8_t(stat->values.size + 1));
    }

    void compileStatCompoundAssign(AstStatCompoundAssign* stat)
    {
        RegScope rs(this);

        LValue var = compileLValue(stat->var, rs);

        // Optimization: assign to locals directly
        uint8_t target = (var.kind == LValue::Kind_Local) ? var.reg : allocReg(stat, 1u);

        switch (stat->op)
        {
        case AstExprBinary::Add:
        case AstExprBinary::Sub:
        case AstExprBinary::Mul:
        case AstExprBinary::Div:
        case AstExprBinary::FloorDiv:
        case AstExprBinary::Mod:
        case AstExprBinary::Pow:
        {
            if (var.kind != LValue::Kind_Local)
                compileLValueUse(var, target, /* set= */ false, stat->var);

            int32_t rc = getConstantNumber(stat->value);

            if (rc >= 0 && rc <= 255)
            {
                bytecode.emitABC(getBinaryOpArith(stat->op, /* k= */ true), target, target, uint8_t(rc));
            }
            else
            {
                uint8_t rr = compileExprAuto(stat->value, rs);

                bytecode.emitABC(getBinaryOpArith(stat->op), target, target, rr);

                if (var.kind != LValue::Kind_Local)
                    hintTemporaryRegType(stat->var, target, LBC_TYPE_NUMBER, /* instLength */ 1);

                hintTemporaryExprRegType(stat->value, rr, LBC_TYPE_NUMBER, /* instLength */ 1);
            }
        }
        break;

        case AstExprBinary::Concat:
        {
            std::vector<AstExpr*> args = {stat->value};

            // unroll the tree of concats down the right hand side to be able to do multiple ops
            unrollConcats(args);

            uint8_t regs = allocReg(stat, unsigned(1 + args.size()));

            compileLValueUse(var, regs, /* set= */ false, stat->var);

            for (size_t i = 0; i < args.size(); ++i)
                compileExprTempTop(args[i], uint8_t(regs + 1 + i));

            bytecode.emitABC(LOP_CONCAT, target, regs, uint8_t(regs + args.size()));
        }
        break;

        default:
            LUAU_ASSERT(!"Unexpected compound assignment operation");
        }

        if (var.kind != LValue::Kind_Local)
            compileAssign(var, target, stat->var);
    }

    void compileStatFunction(AstStatFunction* stat)
    {
        // Optimization: compile value expresion directly into target local register
        // Luwu Classes (rfcs/classes): compileLValue refuses to assign the name of a class or tag
        AstExprLocal* local = getExprLocal(stat->name);
        bool namesVariable = local && !bindings.declarations.contains(local->local);
        if (int reg = namesVariable ? getLocalReg(local->local) : -1; reg >= 0)
        {
            compileExpr(stat->func, uint8_t(reg));
            return;
        }

        RegScope rs(this);
        uint8_t reg = allocReg(stat, 1u);

        compileExprTemp(stat->func, reg);

        LValue var = compileLValue(stat->name, rs);
        compileAssign(var, reg, stat->name);
    }

    // Luwu: spends a unit of the embedder's budget (CompileBudget) and raises a CompileError when it asks to stop
    void spendBudget(const Location& location)
    {
        spendCompileBudget(options.budget, location);
    }

    void compileStat(AstStat* node)
    {
        spendBudget(node->location);
        setDebugLine(node);

        if (options.coverageLevel >= 1 && needsCoverage(node))
        {
            bytecode.emitABC(LOP_COVERAGE, 0, 0, 0);
        }

        if (AstStatBlock* stat = node->as<AstStatBlock>())
        {
            RegScope rs(this);

            size_t oldLocals = localStack.size();
            if (FFlag::LuauExportValueSyntax)
                blockDepth++;

            preallocateHoistedBindings(stat);

            bool terminatesEarly = false;
            std::vector<AssertProof> assertProofs;

            for (size_t i = 0; i < stat->body.size; ++i)
            {
                AstStat* bodyStat = stat->body.data[i];
                compileStat(bodyStat);

                if (alwaysTerminates(bodyStat))
                {
                    terminatesEarly = true;
                    break;
                }

                noteAssertProof(bodyStat, stat->body, i, assertProofs);
            }

            restoreAssertProofs(assertProofs);

            if (FFlag::LuauExportValueSyntax)
                blockDepth--;
            // the statement that left the block has closed them already
            if (!terminatesEarly)
                closeLocals(oldLocals);

            popLocals(oldLocals);
        }
        else if (AstStatIf* stat = node->as<AstStatIf>())
        {
            compileStatIf(stat);
        }
        else if (AstStatMatch* stat = node->as<AstStatMatch>())
        {
            compileStatMatch(stat);
        }
        else if (AstStatWhile* stat = node->as<AstStatWhile>())
        {
            compileStatWhile(stat);
        }
        else if (AstStatRepeat* stat = node->as<AstStatRepeat>())
        {
            compileStatRepeat(stat);
        }
        else if (node->is<AstStatBreak>())
        {
            LUAU_ASSERT(!loops.empty());
            size_t loop = targetLoop();

            // before exiting out of the loop, we need to close all local variables that were captured in closures since loop start
            // normally they are closed by the enclosing blocks, including the loop block, but we're skipping that here
            closeLocals(loops[loop].localOffset);

            size_t label = bytecode.emitLabel();

            bytecode.emitAD(LOP_JUMP, 0, 0);

            loopJumps.push_back({LoopJump::Break, label, loop});
        }
        else if (AstStatContinue* stat = node->as<AstStatContinue>())
        {
            LUAU_ASSERT(!loops.empty());
            size_t loop = targetLoop();

            // track continue statement for repeat..until validation (validateContinueUntil)
            if (!loops[loop].continueUsed)
                loops[loop].continueUsed = stat;

            // before continuing, we need to close all local variables that were captured in closures since loop start
            // normally they are closed by the enclosing blocks, including the loop block, but we're skipping that here
            closeLocals(loops[loop].localOffsetContinue);

            size_t label = bytecode.emitLabel();

            bytecode.emitAD(LOP_JUMP, 0, 0);

            loopJumps.push_back({LoopJump::Continue, label, loop});
        }
        else if (AstStatGive* stat = node->as<AstStatGive>())
        {
            compileStatGive(stat);
        }
        else if (AstStatComprehensionItem* stat = node->as<AstStatComprehensionItem>())
        {
            compileStatComprehensionItem(stat);
        }
        else if (AstStatReturn* stat = node->as<AstStatReturn>())
        {
            if (options.optimizationLevel >= 2 && !inlineFrames.empty())
                compileInlineReturn(stat, /* fallthrough= */ false);
            else
                compileStatReturn(stat);
        }
        else if (AstStatExpr* stat = node->as<AstStatExpr>())
        {
            // Optimization: since we don't need to read anything from the stack, we can compile the call to not return anything which saves register
            // moves
            if (AstExprCall* expr = stat->expr->as<AstExprCall>())
            {
                uint8_t target = uint8_t(regTop);

                // Luwu Classes (rfcs/classes): `assert(class.isinstance(x, C))` is a class check, and
                // compiles to one, rather than to two builtin calls -- see tryCompileStatAssertIsinstance.
                std::vector<size_t> assertSkip;
                AstExprCall* fusedIsinstance = tryCompileStatAssertIsinstance(expr, assertSkip);

                compileExprCall(expr, target, /* targetCount= */ 0);

                if (fusedIsinstance)
                {
                    compileAssertIsinstanceRecheck(fusedIsinstance, assertSkip);
                    patchJumps(stat, assertSkip, bytecode.emitLabel());
                }
            }
            else if (AstExprOkCoalesce* okLeave = asOkLeave(stat->expr))
            {
                compileStatOkLeave(okLeave);
            }
            else if (isLeaveStatement(stat->expr))
            {
                compileStatLeave(stat, stat->expr->as<AstExprBinary>());
            }
            else
            {
                compileExprSide(stat->expr);
            }
        }
        else if (AstStatLocal* stat = node->as<AstStatLocal>())
        {
            if (FFlag::LuauExportValueSyntax)
            {
                for (auto& local : stat->vars)
                {
                    checkExportedLocal(local, stat->location);
                }
            }
            compileStatLocal(stat);
        }
        else if (AstStatFor* stat = node->as<AstStatFor>())
        {
            compileStatFor(stat);
        }
        else if (AstStatForIn* stat = node->as<AstStatForIn>())
        {
            compileStatForIn(stat);
        }
        else if (AstStatAssign* stat = node->as<AstStatAssign>())
        {
            compileStatAssign(stat);
        }
        else if (AstStatCompoundAssign* stat = node->as<AstStatCompoundAssign>())
        {
            compileStatCompoundAssign(stat);
        }
        else if (AstStatPush* stat = node->as<AstStatPush>())
        {
            compileStatPush(stat);
        }
        else if (AstStatOkAssign* stat = node->as<AstStatOkAssign>())
        {
            compileStatOkAssign(stat);
        }
        else if (AstStatFunction* stat = node->as<AstStatFunction>())
        {
            compileStatFunction(stat);
        }
        else if (AstStatLocalFunction* stat = node->as<AstStatLocalFunction>())
        {
            if (FFlag::LuauExportValueSyntax && stat->name->isExported)
            {
                checkExportedLocal(stat->name, stat->location);

                ensureExportTable(stat);

                RegScope rs(this);
                uint8_t var = allocReg(stat, 1u);
                compileExprFunction(stat->func, var);

                int32_t cid = bytecode.addConstantString(sref(stat->name->name));
                if (cid < 0)
                    CompileError::raise(stat->name->location, "Exceeded constant limit; simplify the code to compile");

                uint8_t tableReg = getExportTableReg(stat);
                bytecode.emitABC(LOP_SETTABLEKS, var, tableReg, uint8_t(BytecodeBuilder::getStringHash(sref(stat->name->name))));
                bytecode.emitAux(cid);
            }
            else if (stat->name->hoistedUntil)
            {
                compileExprFunction(stat->func, getHoistedReg(stat->name));
                finishHoistedLocal(stat->name);
            }
            else
            {
                uint8_t var = allocReg(stat, 1u);

                pushLocal(stat->name, var, kDefaultAllocPc);
                if (FFlag::LuauExportValueSyntax)
                    checkExportedLocal(stat->name, stat->location);
                size_t closure = compileExprFunction(stat->func, var);

                Local& l = locals[stat->name];

                // Luwu: when inlining compiled every call, nothing reads the local (markUnreadClosures)
                if (options.optimizationLevel >= 2)
                    l.closureEdge = closure;

                // we *have* to pushLocal before we compile the function, since the function may refer to the local as an upvalue
                // however, this means the debugpc for the local is at an instruction where the local value hasn't been computed yet
                // to fix this we just move the debugpc after the local value is established
                l.debugpc = bytecode.getDebugPC();
            }
        }
        else if (node->is<AstStatTypeAlias>())
        {
            // do nothing
        }
        else if (node->is<AstStatTypeFunction>())
        {
            // do nothing
        }
        else if (isDeclaration(node))
        {
            // Luwu Declare Statements (rfcs/declare-statements.md): a declaration only tells the type checker what
            // exists at runtime.
        }
        else if (FFlag::LuwuClasses && node->is<AstStatClass>() && isUnhoistedTag(node->as<AstStatClass>()))
        {
            // Luwu Tags (rfcs/tags.md): in a function or block, the tag is a local, and each run of the statement declares
            // a new one, as each run of a function statement makes a new function
            AstStatClass* decl = node->as<AstStatClass>();
            uint8_t reg = allocReg(decl, 1u);
            uint32_t allocpc = bytecode.getDebugPC();
            // the default's function can read the tag. It captures the local by reference like a class's functions do.
            classLocalFinalized[decl->name] = false;
            pushLocal(decl->name, reg, allocpc);
            compileTagDeclaration(decl, reg);
        }
        else if (FFlag::LuwuClasses && node->is<AstStatClass>())
        {
            if (!nestedClassDecls.contains(node->as<AstStatClass>()))
            {
                compileClassDeclaration(node->as<AstStatClass>());
                compileTraitCopyResolution(node->as<AstStatClass>());
            }
        }
        else
        {
            LUAU_ASSERT(!"Unknown statement type");
        }
    }

    void validateContinueUntil(AstStat* cont, AstExpr* condition, AstStatBlock* body, size_t start)
    {
        DenseHashSet<AstLocal*> skipped{nullptr};

        for (size_t i = start; i < body->body.size; ++i)
        {
            if (AstStatLocal* stat = body->body.data[i]->as<AstStatLocal>())
            {
                for (AstLocal* local : stat->vars)
                    skipped.insert(local);
            }
            else if (AstStatLocalFunction* stat = body->body.data[i]->as<AstStatLocalFunction>())
            {
                skipped.insert(stat->name);
            }
            else if (AstStatClass* stat = body->body.data[i]->as<AstStatClass>(); stat && stat->tagStatement.isLocal)
            {
                skipped.insert(stat->name);
            }
        }

        std::vector<DirectLocalUse> uses;
        findDirectLocalUses(condition, uses);

        AstLocal* undef = nullptr;
        for (const DirectLocalUse& use : uses)
        {
            undef = use.read ? firstSkipped(skipped, use.read->local) : firstSkippedUpvalue(skipped, use.function);
            if (undef)
                break;
        }

        if (undef)
            CompileError::raise(
                condition->location,
                "Local %s used in the repeat..until condition is undefined because continue statement on line %d jumps over it",
                undef->name.value,
                cont->location.begin.line + 1
            );
    }

    static AstLocal* firstSkipped(const DenseHashSet<AstLocal*>& skipped, AstLocal* local)
    {
        return skipped.contains(local) ? local : nullptr;
    }

    // The first local `func` captures from the function around it that the `continue` skipped
    AstLocal* firstSkippedUpvalue(const DenseHashSet<AstLocal*>& skipped, AstExprFunction* func)
    {
        const Function* f = functions.find(func);
        LUAU_ASSERT(f);

        for (AstLocal* uv : f->upvals)
        {
            LUAU_ASSERT(uv->functionDepth < func->functionDepth);

            if (uv->functionDepth == func->functionDepth - 1 && skipped.contains(uv))
                return uv;
        }

        return nullptr;
    }

    // Luwu Tags (rfcs/tags.md): whether `decl` is a tag in a function or block whose local starts at its statement, like any
    // local. A tag that code above it reads is hoisted like a class. A tag with a `with` body is hoisted because the functions
    // of the body capture it and are made first.
    static bool isUnhoistedTag(const AstStatClass* decl)
    {
        return decl->tagStatement.isLocal && !decl->hasTagBody() && !decl->name->hoistedUntil;
    }

    // Luwu Final Bindings (rfcs/final-bindings.md): whether a function above the statement reads one of the names it declares
    static bool isHoisted(const AstStatLocal* stat)
    {
        for (const AstLocal* local : stat->vars)
        {
            if (local->hoistedUntil && !local->isExported)
                return true;
        }

        return false;
    }

    // Code reads an exported binding from the export table. The table has to exist before a function above the declaration
    // reads the binding.
    static bool isHoistedExport(const AstStat* stat)
    {
        auto readAbove = [](const AstLocal* local)
        {
            return local->hoistedUntil && local->isExported;
        };

        if (const AstStatLocal* declaration = stat->as<AstStatLocal>())
            return std::any_of(declaration->vars.begin(), declaration->vars.end(), readAbove);

        const AstStatLocalFunction* function = stat->as<AstStatLocalFunction>();
        return function && readAbove(function->name);
    }

    // Gives a register that holds nil to every class, trait, and enum the block declares, and to every tag and final binding
    // that code above the declaration reads
    void preallocateHoistedBindings(AstStatBlock* body)
    {
        for (AstStat* stat : body->body)
        {
            if (AstStatClass* decl = stat->as<AstStatClass>(); decl && !isUnhoistedTag(decl))
            {
                preallocateHoistedLocal(decl->name);
                classLocalFinalized[decl->name] = false;
            }
            else if (isHoistedExport(stat))
            {
                // checkExportedLocal reports an export below the top level
                if (atTopLevel())
                    ensureExportTable(stat);
            }
            else if (AstStatLocal* decl = stat->as<AstStatLocal>(); decl && isHoisted(decl))
            {
                for (AstLocal* local : decl->vars)
                    preallocateHoistedFinal(local);
            }
            else if (AstStatLocalFunction* decl = stat->as<AstStatLocalFunction>(); decl && decl->name->hoistedUntil)
            {
                preallocateHoistedFinal(decl->name);
            }
        }
    }

    uint8_t preallocateHoistedLocal(AstLocal* local)
    {
        uint8_t reg = allocReg(currentFunction, 1u);
        pushLocal(local, reg, kDefaultAllocPc);
        bytecode.emitABC(LOP_LOADNIL, reg, 0, 0);
        return reg;
    }

    // Until the declaration finishes, functions called by its value can read the register, inlined ones included
    void preallocateHoistedFinal(AstLocal* local)
    {
        regCaptured[preallocateHoistedLocal(local)] = true;
    }

    void gatherConstUpvals(AstExprFunction* func)
    {
        for (AstExprLocal* read : functionContents.upvalueReadsOf(func))
        {
            if (isConstant(read))
                getUpval(read->local);
        }
    }

    void pushLocal(AstLocal* local, uint8_t reg, uint32_t allocpc)
    {
        if (localStack.size() >= kMaxLocalCount)
            CompileError::raise(
                local->location, "Out of local registers when trying to allocate %s: exceeded limit %d", local->name.value, kMaxLocalCount
            );

        localStack.push_back(local);

        Local& l = locals[local];

        LUAU_ASSERT(!l.allocated);

        l.reg = reg;
        l.allocated = true;
        l.read = false;
        l.closureEdge = kNoClosureEdge;
        l.debugpc = bytecode.getDebugPC();
        l.allocpc = allocpc == kDefaultAllocPc ? l.debugpc : allocpc;

        regCaptured[reg] = l.captured;

        // A local's register is allocated before its initializer runs, and the initializer may use that
        // register as a temporary. For example, `local l: List<number> = List.new()` first loads the *class*
        // into l's register. Codegen prefers a declared type over the type it computed (getRegTag) and guards
        // it with a VM exit. If the declared range covers the initializer, that guard fails on every run, and
        // the rest of that function call runs interpreted. A declared type only describes the value the
        // initializer leaves behind, so the range starts after the initializer.
        //
        // This applies only to class-typed locals. Upstream's ranges (numbers, vectors, host userdata) keep
        // the early start at allocation. Codegen also uses that early start to refine `any` ranges at the
        // writing instruction, so changing it would change upstream's IR. Class-typed locals are the case
        // that hits this in practice, because they are usually initialized through the class value
        // (`Class.new()`, `List.with_capacity(n)`).
        if (LuauBytecodeType* ty = localTypes.find(local); ty && *ty == LBC_TYPE_OBJECT)
            l.allocpc = l.debugpc;
    }

    bool areLocalsCaptured(size_t start)
    {
        LUAU_ASSERT(start <= localStack.size());

        for (size_t i = start; i < localStack.size(); ++i)
        {
            Local* l = locals.find(localStack[i]);
            LUAU_ASSERT(l);

            if (l->captured)
                return true;
        }

        return false;
    }

    void closeLocals(size_t start)
    {
        LUAU_ASSERT(start <= localStack.size());

        bool captured = false;
        uint8_t captureReg = 255;

        for (size_t i = start; i < localStack.size(); ++i)
        {
            Local* l = locals.find(localStack[i]);
            LUAU_ASSERT(l);

            if (l->captured)
            {
                captured = true;
                captureReg = std::min(captureReg, l->reg);
            }
        }

        if (captured)
        {
            bytecode.emitABC(LOP_CLOSEUPVALS, captureReg, 0, 0);
        }
    }

    // Luwu: a local function's closure is never called when nothing read the local in its scope: inlining compiled
    // every call to it, or it has none. The closure is still made, but stubUncalledFunctions can drop its body.
    void markUnreadClosures(size_t start)
    {
        LUAU_ASSERT(start <= localStack.size());

        for (size_t i = start; i < localStack.size(); ++i)
        {
            Local* l = locals.find(localStack[i]);
            LUAU_ASSERT(l);

            if (l->closureEdge != kNoClosureEdge && !l->read)
                closureEdges[l->closureEdge].called = false;
        }
    }

    // Luwu: replaces the body of every inlined function none of whose closures can be called, since inlining copied it
    // wherever it's called. A local function that's never called keeps its body: that's dead code the user wrote. Only
    // a local function's closures can be marked unread, so every other function counts as one that can run, whatever
    // made it (a class method, the main chunk).
    void stubUncalledFunctions()
    {
        DenseHashSet<uint32_t> candidates{~0u};
        for (const ClosureEdge& edge : closureEdges)
        {
            const Function* f = functions.find(edge.function);
            LUAU_ASSERT(f);

            if (!edge.called && f->inlined)
                candidates.insert(f->id);
        }

        if (candidates.empty())
            return;

        DenseHashSet<uint32_t> live{~0u};
        for (const auto& entry : functions)
        {
            if (!candidates.contains(entry.second.id))
                live.insert(entry.second.id);
        }

        // a closure that can be called, made by a live function, makes its child live; repeat until nothing changes,
        // for nested closures
        bool changed = true;
        while (changed)
        {
            changed = false;

            for (const ClosureEdge& edge : closureEdges)
            {
                uint32_t child = functions.find(edge.function)->id;

                bool makesLive = edge.called && live.contains(edge.parent) && !live.contains(child);
                if (makesLive)
                {
                    live.insert(child);
                    changed = true;
                }
            }
        }

        for (uint32_t fid : candidates)
        {
            if (!live.contains(fid))
                bytecode.stubFunction(fid);
        }
    }

    void popLocals(size_t start)
    {
        LUAU_ASSERT(start <= localStack.size());

        markUnreadClosures(start);

        for (size_t i = start; i < localStack.size(); ++i)
        {
            Local* l = locals.find(localStack[i]);
            LUAU_ASSERT(l);
            LUAU_ASSERT(l->allocated);

            l->allocated = false;
            regCaptured[l->reg] = false;

            // Luwu: a debugger mustn't call a closure whose body may have been stubbed
            bool closureUnread = l->closureEdge != kNoClosureEdge && !closureEdges[l->closureEdge].called;

            // Luwu structured runtime errors: kept from debug level 1, like upvalue names (see compileFunction)
            if (options.debugLevel >= 1 && !closureUnread)
            {
                uint32_t debugpc = bytecode.getDebugPC();

                // Luwu Destructuring: errors and debuggers only show names the source has. The hidden local that holds a
                // pattern's value gets no debug name.
                if (localStack[i]->name != kDestructuredLocalName)
                    bytecode.pushDebugLocal(sref(localStack[i]->name), l->reg, l->debugpc, debugpc);
            }

            if (options.typeInfoLevel >= 1 && i >= argCount)
            {
                uint32_t debugpc = bytecode.getDebugPC();
                LuauBytecodeType ty = LBC_TYPE_ANY;

                if (LuauBytecodeType* recordedTy = localTypes.find(localStack[i]))
                    ty = *recordedTy;

                bytecode.pushLocalTypeInfo(ty, l->reg, l->allocpc, debugpc);
            }
        }

        localStack.resize(start);
    }

    void patchJump(AstNode* node, size_t label, size_t target)
    {
        if (!bytecode.patchJumpD(label, target))
            CompileError::raise(node->location, "Exceeded jump distance limit; simplify the code to compile");
    }

    void patchJumps(AstNode* node, std::vector<size_t>& labels, size_t target)
    {
        for (size_t l : labels)
            patchJump(node, l, target);
    }

    // Patches the jumps the innermost loop owns, and truncates loopJumps back to `oldJumps`, keeping the jumps that
    // belong to an enclosing loop.
    void patchLoopJumps(AstNode* node, size_t oldJumps, size_t endLabel, size_t contLabel)
    {
        LUAU_ASSERT(oldJumps <= loopJumps.size());
        LUAU_ASSERT(!loops.empty());

        size_t loop = loops.size() - 1;
        size_t kept = oldJumps;

        for (size_t i = oldJumps; i < loopJumps.size(); ++i)
        {
            const LoopJump& lj = loopJumps[i];

            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a `do` expression in this loop's header jumps for an
            // enclosing loop, which patches it later
            if (lj.loop != loop)
            {
                LUAU_ASSERT(lj.loop < loop);
                loopJumps[kept++] = lj;
                continue;
            }

            switch (lj.type)
            {
            case LoopJump::Break:
                patchJump(node, lj.label, endLabel);
                break;

            case LoopJump::Continue:
                patchJump(node, lj.label, contLabel);
                break;

            default:
                LUAU_ASSERT(!"Unknown loop jump type");
            }
        }

        loopJumps.resize(kept);
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the loop a `break` or `continue` belongs to: the innermost loop that
    // isn't compiling its own header (a `while` or `until` condition, `for` bounds, `for ... in` values). A header runs
    // outside its loop's body, so the parser resolves a `break`/`continue` in a `do` expression there to the enclosing
    // loop.
    size_t targetLoop() const
    {
        LUAU_ASSERT(!loops.empty());
        size_t loop = loops.size() - 1;

        while (loops[loop].compilingHeader)
        {
            LUAU_ASSERT(loop > 0);
            --loop;
        }

        return loop;
    }

    uint8_t allocReg(AstNode* node, unsigned int count)
    {
        unsigned int top = regTop;
        if (top + count > kMaxRegisterCount)
            CompileError::raise(node->location, "Out of registers when trying to allocate %d registers: exceeded limit %d", count, kMaxRegisterCount);

        regTop += count;
        stackSize = std::max(stackSize, regTop);

        return uint8_t(top);
    }

    template<typename T>
    uint8_t allocReg(AstNode* node, T count) = delete;

    void setDebugLine(AstNode* node)
    {
        if (options.debugLevel >= 1)
            bytecode.setDebugLine(node->location.begin.line + 1);
    }

    void setDebugLine(const Location& location)
    {
        if (options.debugLevel >= 1)
            bytecode.setDebugLine(location.begin.line + 1);
    }

    void setDebugLineEnd(AstNode* node)
    {
        if (options.debugLevel >= 1)
            bytecode.setDebugLine(node->location.end.line + 1);
    }

    static bool isDeclaration(AstNode* node)
    {
        return node->is<AstStatDeclareGlobal>() || node->is<AstStatDeclareFunction>() || node->is<AstStatDeclareExternType>() ||
               node->is<AstStatDeclareClass>();
    }

    // The line a call instruction for expr gets, or 0 without line info
    int getCallLine(AstExprCall* expr)
    {
        if (options.debugLevel < 1)
            return 0;

        AstExprIndexName* method = expr->self ? expr->func->as<AstExprIndexName>() : nullptr;
        return (method ? method->indexLocation.begin.line : expr->func->location.end.line) + 1;
    }

    bool needsCoverage(AstNode* node)
    {
        // Luwu Declare Statements (rfcs/declare-statements.md): a declaration compiles to nothing, so there is nothing
        // to cover.
        return !node->is<AstStatBlock>() && !node->is<AstStatTypeAlias>() && !isDeclaration(node);
    }

    void hintTemporaryRegType(AstExpr* expr, int reg, LuauBytecodeType expectedType, int instLength)
    {
        // If we know the type of a temporary and it's not the type that would be expected by codegen, provide a hint
        if (LuauBytecodeType* ty = exprTypes.find(expr))
        {
            if (*ty != expectedType)
                bytecode.pushLocalTypeInfo(*ty, reg, bytecode.getDebugPC() - instLength, bytecode.getDebugPC());
        }
    }

    void hintTemporaryExprRegType(AstExpr* expr, int reg, LuauBytecodeType expectedType, int instLength)
    {
        // If we allocated a temporary register for the operation argument, try hinting its type
        if (!getExprLocal(expr))
            hintTemporaryRegType(expr, reg, expectedType, instLength);
    }

    // Luwu try expressions: finds the locals holding a `try` result that are only ever read as `r.value`, `r.error`,
    // `r.module`, `r.line` or `r.traceback`, used as `r:ok()`, `r:err()` or `r:expect()` (tryResultMethodCall), or tested
    // with `class.isinstance(r, Ok)` (tryResultVariantTest). Such a result needs no object: its registers hold all of it.
    // Any other use of the local (passing it, a method call, writing through it, a closure capturing it) needs the object.
    // It replays the module index, and a read that doesn't escape is a subtree it skips.
    struct TryResultLocals
    {
        Compiler& compiler;
        DenseHashSet<AstLocal*> candidates{nullptr};
        DenseHashSet<AstLocal*> escaped{nullptr};

        explicit TryResultLocals(Compiler& compiler)
            : compiler(compiler)
        {
        }

        ReplayStep enter(const NodeIndex& index, uint32_t number, AstNode* parent)
        {
            AstNode* node = index.nodeAt(number);
            if (parent && (skipsChild(parent, node) || skipsMatchSubject(parent, node)))
                return ReplayStep::Skip;

            if (AstExprMatchPattern* pattern = node->as<AstExprMatchPattern>())
                return enterPattern(pattern);

            if (AstStatLocal* local = node->as<AstStatLocal>())
            {
                bool plain = local->vars.size == 1 && local->values.size == 1 && !local->vars.data[0]->annotation;
                if (plain && withoutGroups(local->values.data[0])->is<AstExprTry>())
                    candidates.insert(local->vars.data[0]);
            }
            else if (AstExprIndexName* read = node->as<AstExprIndexName>())
            {
                // the local itself isn't entered, so it doesn't count as escaping
                AstExprLocal* local = read->expr->as<AstExprLocal>();
                bool fieldRead = local && !local->upvalue && read->op == '.' && tryResultField(read->index) >= 0;
                if (fieldRead)
                    return ReplayStep::Skip;
            }
            // Luwu try expressions: an element of a positional pattern, at most the four a result has (compileTryResultPositional)
            else if (AstExprIndexExpr* read = node->as<AstExprIndexExpr>())
            {
                // the local itself isn't entered, so it doesn't count as escaping
                AstExprLocal* local = read->expr->as<AstExprLocal>();
                AstExprConstantNumber* position = read->index->as<AstExprConstantNumber>();
                bool element = read->positional && local && !local->upvalue && position && position->value <= kTryResultFields;
                if (element)
                    return ReplayStep::Skip;
            }
            else if (AstExprCall* call = node->as<AstExprCall>())
            {
                // the class names a builtin, so it reads no local, and the tested local doesn't escape
                AstExprLocal* local = nullptr;
                if (compiler.tryResultVariantTest(call, local))
                    return ReplayStep::Skip;
            }
            else if (AstExprLocal* local = node->as<AstExprLocal>())
            {
                escaped.insert(local->local);
            }
            else if (AstStatAssign* assign = node->as<AstStatAssign>())
            {
                for (AstExpr* var : assign->vars)
                    escapeWrittenThrough(var);
            }
            else if (AstStatCompoundAssign* assign = node->as<AstStatCompoundAssign>())
            {
                escapeWrittenThrough(assign->var);
            }
            // `function r.value() end` writes through `r` like an assignment
            else if (AstStatFunction* function = node->as<AstStatFunction>())
            {
                escapeWrittenThrough(function->name);
            }
            // Luwu ok operators: `r.value ?= v` writes through `r` like an assignment
            else if (AstStatOkAssign* assign = node->as<AstStatOkAssign>())
            {
                escapeWrittenThrough(assign->var);
            }

            return ReplayStep::Descend;
        }

        void exit(const NodeIndex&, uint32_t, AstNode*) {}

        // A method call on a result reads its arguments but not the local it's called on
        bool skipsChild(AstNode* parent, AstNode* node)
        {
            AstExprCall* call = parent->as<AstExprCall>();
            AstExprLocal* local = nullptr;
            return call && node == call->func && tryResultMethodCall(call, local);
        }

        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `r is Ok(value)` reads its flag, so the result
        // doesn't escape when every alternative is `Ok` or `Err`. Any other pattern needs the result's object, and a
        // `case` arm's subject isn't read anywhere the replay goes, so it's marked here.
        ReplayStep enterPattern(AstExprMatchPattern* pattern)
        {
            for (const AstPatternAlternative& alternative : pattern->alternatives)
            {
                bool variant = alternative.kind == AstPatternAlternative::Class && compiler.builtinResultVariant(alternative.operand);
                // a pattern nested in the variant's fields (`Ok(_ is string)`) reads the field from the result's object
                bool nested = alternative.fields && hasNestedPatterns(*alternative.fields);
                if (variant && !nested)
                    continue;

                if (pattern->subject)
                    escaped.insert(pattern->subject);
                return ReplayStep::Descend;
            }

            AstExprLocal* local = pattern->value ? pattern->value->as<AstExprLocal>() : nullptr;
            return local && !local->upvalue ? ReplayStep::Skip : ReplayStep::Descend;
        }

        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match r` with no declaration tests `r` itself in
        // every arm, so only the arms' patterns and bindings decide whether it escapes
        static bool skipsMatchSubject(AstNode* parent, AstNode* node)
        {
            const AstMatchSubject* subject = nullptr;
            if (AstExprMatch* match = parent->as<AstExprMatch>())
                subject = &match->subject;
            else if (AstStatMatch* match = parent->as<AstStatMatch>())
                subject = &match->subject;

            if (!subject || subject->declaration || node != subject->value)
                return false;

            AstExprLocal* local = subject->value->as<AstExprLocal>();
            return local && !local->upvalue;
        }


        void escapeWrittenThrough(AstExpr* var)
        {
            if (AstExprIndexName* index = var->as<AstExprIndexName>())
            {
                if (AstExprLocal* local = index->expr->as<AstExprLocal>())
                    escaped.insert(local->local);
            }
            // an index write: `r[k] = v`, or a positional `r.1 = v`
            else if (AstExprIndexExpr* index = var->as<AstExprIndexExpr>())
            {
                if (AstExprLocal* local = index->expr->as<AstExprLocal>())
                    escaped.insert(local->local);
            }
        }
    };

    // Luwu Classes (rfcs/classes): a class's constructor, the function a call on the class runs, and the call to the
    // class its body compiles: `Class(params...)` for a primary constructor, `Class(...)` for an explicit `__init`, and
    // `Class(fields)` for a class without one
    struct ClassConstructor
    {
        AstExprFunction* function = nullptr;
        AstExprCall* construction = nullptr;
    };

    // A single `field = defaultExpr` to inline into a class's `__init` prologue.
    struct ClassFieldDefault
    {
        AstName name;
        AstExpr* value;
        // Luwu Traits (rfcs/classes/traits.md): the object slot of a per-object scoped value, which has no name to write it
        // by; -1 for a named field
        int slot = -1;
    };

    // Finds each class's user-defined `__init`, if any, together with the default value expressions
    // of its fields. compileFunction then compiles `self.field = defaultExpr` assignments at the top
    // of `__init`'s body, before the user's own statements, with no extra runtime call.
    //
    // A class with no custom `__init` but at least one field default gets a synthesized niladic
    // `__defaults` function instead, unless every default is a constant (see classPodConstDefaults).
    // `__defaults` returns each field's default in declaration order, with nil where a field has none.
    // It is appended to `functionsToCompile`, so it gets a Proto like any other function, and
    // compileClassDeclaration registers it as a private static member for the POD constructor to call.
    //
    // This must run before functions are compiled (see the `functions` loop in compileOrThrow),
    // because compileFunction needs these defaults when it compiles `__init`. compileOrThrow adds the
    // module's classes in walk order, which is the order the synthesized functions get their Protos in.
    struct ClassMemberSynthesis
    {
        Allocator& allocator;
        AstNameTable& names;
        DenseHashMap<AstExprFunction*, std::vector<ClassFieldDefault>>& initDefaults;
        DenseHashMap<AstStatClass*, AstExprFunction*>& podDefaultsFn;
        DenseHashMap<AstStatClass*, AstExprFunction*>& primaryInitFn;
        DenseHashMap<AstStatClass*, AstExprFunction*>& traitInitFn;
        DenseHashMap<AstStatClass*, AstExprFunction*>& traitNeedsFn;
        DenseHashMap<AstStatClass*, AstExprFunction*>& classImplementsFn;
        DenseHashMap<AstStatClass*, ClassConstructor>& classConstructors;
        DenseHashMap<AstStatClass*, std::vector<AstExpr*>>& podConstDefaults;
        DenseHashMap<AstExprFunction*, SelfClassCheck>& methodSelfChecks;
        DenseHashMap<AstExprFunction*, AstStatClass*>& methodOwner;
        DenseHashSet<AstStatClass*>& classesWithPrivateMembers;
        DenseHashMap<AstExprIndexName*, uint32_t>& scopedValueTargets;
        std::vector<AstExprFunction*>& functionsToCompile;

        ClassMemberSynthesis(
            Allocator& allocator,
            AstNameTable& names,
            DenseHashMap<AstExprFunction*, std::vector<ClassFieldDefault>>& initDefaults,
            DenseHashMap<AstStatClass*, AstExprFunction*>& podDefaultsFn,
            DenseHashMap<AstStatClass*, AstExprFunction*>& primaryInitFn,
            DenseHashMap<AstStatClass*, AstExprFunction*>& traitInitFn,
            DenseHashMap<AstStatClass*, AstExprFunction*>& traitNeedsFn,
            DenseHashMap<AstStatClass*, AstExprFunction*>& classImplementsFn,
            DenseHashMap<AstStatClass*, ClassConstructor>& classConstructors,
            DenseHashMap<AstStatClass*, std::vector<AstExpr*>>& podConstDefaults,
            DenseHashMap<AstExprFunction*, SelfClassCheck>& methodSelfChecks,
            DenseHashMap<AstExprFunction*, AstStatClass*>& methodOwner,
            DenseHashSet<AstStatClass*>& classesWithPrivateMembers,
            DenseHashMap<AstExprIndexName*, uint32_t>& scopedValueTargets,
            std::vector<AstExprFunction*>& functionsToCompile
        )
            : allocator(allocator)
            , names(names)
            , initDefaults(initDefaults)
            , podDefaultsFn(podDefaultsFn)
            , primaryInitFn(primaryInitFn)
            , traitInitFn(traitInitFn)
            , traitNeedsFn(traitNeedsFn)
            , classImplementsFn(classImplementsFn)
            , classConstructors(classConstructors)
            , podConstDefaults(podConstDefaults)
            , methodSelfChecks(methodSelfChecks)
            , methodOwner(methodOwner)
            , classesWithPrivateMembers(classesWithPrivateMembers)
            , scopedValueTargets(scopedValueTargets)
            , functionsToCompile(functionsToCompile)
        {
        }

        AstArray<char> copyString(const std::string& s)
        {
            char* data = static_cast<char*>(allocator.allocate(s.size()));
            memcpy(data, s.data(), s.size());
            return AstArray<char>{data, s.size()};
        }

        template<typename... Args>
        AstArray<AstExpr*> exprArray(Args... args)
        {
            AstExpr** data = static_cast<AstExpr**>(allocator.allocate(sizeof(AstExpr*) * sizeof...(Args)));
            AstExpr* init[] = {args...};
            for (size_t i = 0; i < sizeof...(Args); ++i)
                data[i] = init[i];
            return AstArray<AstExpr*>{data, sizeof...(Args)};
        }

        // Builds the data for a method's CHECKSELFCLASS (runtime checking of `self` for methods, see
        // rfcs/classes). compileFunction emits the check as the first instruction of the method's
        // body, and compileInlinedCall emits the same check at each inline site of the method.
        //
        // The check belongs to the method rather than to its call sites. A check at the call boundary
        // would be skipped whenever the compiler inlines the call, and dot-call sites like
        // `SomeClass.method(notAnInstance)` are exactly the ones eligible for inlining.
        SelfClassCheck buildSelfCheckStat(AstStatClass* node, const AstClassMethod& method)
        {
            // the check belongs to this method, so point its debug info at the method's own name
            // rather than at the class declaration -- `node->location` spans the entire class, which
            // would blame the class's `end` line for every failed check in it
            Location loc = method.nameLocation;

            AstExpr* classExpr = allocator.alloc<AstExprLocal>(loc, node->name, /* upvalue= */ true);

            return SelfClassCheck{classExpr, method.functionName};
        }

        // An expression in one of `node`'s functions that reads the class
        AstExpr* classNameExpr(const AstStatClass* node, const Location& location)
        {
            if (node->bindsLocal())
                return allocator.alloc<AstExprLocal>(location, node->name, /* upvalue= */ true);
            return allocator.alloc<AstExprGlobal>(location, node->name->name);
        }

        // Finds the primary constructor parameter a class member restates, if any. `class Card(hash:
        // string) private const hash end` names the same field twice on purpose: the parameter
        // declares it, the body says how it is accessed.
        static AstLocal* findPrimaryConstructorParam(AstClassPrimaryConstructor* primaryConstructor, const AstName& name)
        {
            for (AstLocal* arg : primaryConstructor->args)
                if (arg->name == name)
                    return arg;

            return nullptr;
        }

        // Luwu Traits (rfcs/classes/traits.md): whether `param` is itself a trait argument of `cls`, as `status` is in
        // `class Task(status: Status?) implements Approval(status)`. The trait replaces a nil one with
        // its default. The class must not store the nil over that value.
        static bool isTraitArgument(AstStatClass* cls, AstLocal* param)
        {
            for (const AstClassTraitRef& ref : cls->implements)
            {
                for (AstExpr* arg : ref.args)
                {
                    while (AstExprGroup* group = arg->as<AstExprGroup>())
                        arg = group->expr;

                    if (AstExprLocal* local = arg->as<AstExprLocal>(); local && local->local == param)
                        return true;
                }
            }

            return false;
        }

        // Luwu Classes (rfcs/classes): synthesize the `__init` a primary constructor implies. It is
        // an ordinary function taking `self` followed by the constructor's own parameters, so
        //
        //   class Percentage(current: number, total = 100)
        //       value = ((current / total) * 100) // 1
        //   end
        //
        // compiles as `function __init(self, current, total = 100) self.value = ...; self.current =
        // current; self.total = total end`. The assignments are real statements in the function body
        // rather than the prologue injection an explicit `__init` uses (classInitFieldDefaults), which
        // is what places them after the parameter defaults compileFunction applies: the RFC's order is
        // argument expressions, then defaults for the arguments left out, then field initializers in
        // declaration order.
        //
        // Fields are laid out class-body-first and then the parameters the body doesn't restate, which
        // is the order compileClassDeclaration emits members in.
        AstExprFunction* buildPrimaryConstructorInit(AstStatClass* node)
        {
            AstClassPrimaryConstructor* primaryConstructor = node->primaryConstructor;
            Location loc = primaryConstructor->argLocation;
            size_t functionDepth = node->name->functionDepth + 1;

            AstLocal* self = buildSynthesizedLocal("self", loc, functionDepth);

            std::vector<AstStat*> body;

            auto pushAssign = [&](const AstName& name, const Location& nameLocation, AstExpr* value)
            {
                body.push_back(buildFieldAssign(self, name, nameLocation, value));
            };

            // `self.name = param`, under `if param ~= nil then` for a trait argument (isTraitArgument)
            auto pushParameterAssign = [&](const AstName& name, const Location& nameLocation, AstLocal* param)
            {
                AstStat* assign = buildFieldAssign(self, name, nameLocation, allocator.alloc<AstExprLocal>(nameLocation, param, /* upvalue= */ false));
                if (!isTraitArgument(node, param))
                {
                    body.push_back(assign);
                    return;
                }

                AstExpr* condition = allocator.alloc<AstExprBinary>(
                    nameLocation,
                    AstExprBinary::CompareNe,
                    allocator.alloc<AstExprLocal>(nameLocation, param, /* upvalue= */ false),
                    allocator.alloc<AstExprConstantNil>(nameLocation)
                );
                AstStatBlock* block = allocator.alloc<AstStatBlock>(nameLocation, copyToAst(std::vector<AstStat*>{assign}), /* hasEnd= */ true);
                body.push_back(allocator.alloc<AstStatIf>(nameLocation, condition, block, nullptr, std::nullopt, std::nullopt, nameLocation));
            };

            DenseHashSet<AstName> restated{AstName()};

            for (const auto& member : node->members)
            {
                const AstClassProperty* prop = member.get_if<AstClassProperty>();

                // Luwu Traits (rfcs/classes/traits.md): a per-object scoped value, stored at its slot. The target names no
                // trait: the slot says which field it is, and the trait isn't evaluated per construction.
                if (prop && isScopedObjectValue(*prop))
                {
                    AstStat* assign = buildFieldAssign(self, prop->name, prop->nameLocation, prop->defaultValue);
                    AstExprIndexName* target = assign->as<AstStatAssign>()->vars.data[0]->as<AstExprIndexName>();
                    scopedValueTargets[target] = classScopedValueSlot(node, prop);
                    body.push_back(assign);
                    continue;
                }

                if (!prop || !isObjectField(*prop))
                    continue;

                AstLocal* param = findPrimaryConstructorParam(primaryConstructor, prop->name);
                AstExpr* value = prop->defaultValue;

                if (param)
                    restated.insert(prop->name);

                if (!value)
                {
                    // a bare restatement (`private const hash`) initializes the field from the
                    // parameter it names; a property naming no parameter and carrying no default is
                    // simply left nil, which static analysis flags separately
                    if (param)
                        pushParameterAssign(prop->name, prop->nameLocation, param);
                    continue;
                }

                pushAssign(prop->name, prop->nameLocation, value);
            }

            for (AstLocal* arg : primaryConstructor->args)
            {
                if (restated.contains(arg->name))
                    continue;

                pushParameterAssign(arg->name, arg->location, arg);
            }

            size_t argCount = 1 + primaryConstructor->args.size;

            AstLocal** args = static_cast<AstLocal**>(allocator.allocate(sizeof(AstLocal*) * argCount));
            AstExpr** argsDefaults = static_cast<AstExpr**>(allocator.allocate(sizeof(AstExpr*) * argCount));

            args[0] = self;
            argsDefaults[0] = nullptr;

            for (size_t i = 0; i < primaryConstructor->args.size; ++i)
            {
                args[i + 1] = primaryConstructor->args.data[i];
                argsDefaults[i + 1] = primaryConstructor->argsDefaults.data[i];
            }

            AstStat** bodyStats = nullptr;

            if (!body.empty())
            {
                bodyStats = static_cast<AstStat**>(allocator.allocate(sizeof(AstStat*) * body.size()));
                for (size_t i = 0; i < body.size(); ++i)
                    bodyStats[i] = body[i];
            }

            AstStatBlock* block = allocator.alloc<AstStatBlock>(loc, AstArray<AstStat*>{bodyStats, body.size()}, /* hasEnd= */ true);

            return allocator.alloc<AstExprFunction>(
                loc,
                AstArray<AstAttr*>(),
                AstArray<AstGenericType*>(),
                AstArray<AstGenericTypePack*>(),
                /* self= */ nullptr,
                AstArray<AstLocal*>{args, argCount},
                AstArray<AstExpr*>{argsDefaults, argCount},
                /* vararg= */ false,
                Location(),
                block,
                functionDepth,
                names.getOrAdd("__init"),
                /* returnAnnotation= */ nullptr
            );
        }

        // A parameter or local of a synthesized function, `functionDepth` deep
        AstLocal* buildSynthesizedLocal(const char* name, const Location& loc, size_t functionDepth)
        {
            return allocator.alloc<AstLocal>(
                names.getOrAdd(name), loc, /* shadow= */ nullptr, functionDepth, /* loopDepth= */ 0, /* annotation= */ nullptr, /* isConst= */ true
            );
        }

        // `self.name = value`
        AstStat* buildFieldAssign(AstLocal* self, const AstName& name, const Location& nameLocation, AstExpr* value)
        {
            AstExpr* selfExpr = allocator.alloc<AstExprLocal>(nameLocation, self, /* upvalue= */ false);
            AstExpr* target = allocator.alloc<AstExprIndexName>(nameLocation, selfExpr, name, nameLocation, nameLocation.begin, '.');

            AstExpr** vars = static_cast<AstExpr**>(allocator.allocate(sizeof(AstExpr*)));
            vars[0] = target;

            AstExpr** values = static_cast<AstExpr**>(allocator.allocate(sizeof(AstExpr*)));
            values[0] = value;

            return allocator.alloc<AstStatAssign>(Location(nameLocation, value->location), AstArray<AstExpr*>{vars, 1}, AstArray<AstExpr*>{values, 1});
        }

        // Luwu Traits (rfcs/classes/traits.md): `self:Trait.name = value` in a function of the trait `trait`
        AstStat* buildScopedFieldAssign(AstLocal* self, AstStatClass* trait, const AstClassProperty& prop)
        {
            AstStat* assign = buildFieldAssign(self, prop.name, prop.nameLocation, prop.defaultValue);
            AstExprIndexName* target = assign->as<AstStatAssign>()->vars.data[0]->as<AstExprIndexName>();
            target->qualifiedTrait = allocator.alloc<AstExprLocal>(prop.nameLocation, trait->name, /* upvalue= */ true);
            return assign;
        }

        template<typename T>
        AstArray<T> copyToAst(const std::vector<T>& items)
        {
            if (items.empty())
                return {nullptr, 0};

            T* data = static_cast<T*>(allocator.allocate(sizeof(T) * items.size()));
            for (size_t i = 0; i < items.size(); ++i)
                data[i] = items[i];

            return {data, items.size()};
        }

        // Luwu Traits (rfcs/classes/traits.md): a function synthesized one function scope below the class or trait `node`,
        // which is the depth its parameters and expressions were parsed at
        AstExprFunction* buildSynthesizedFunction(
            AstStatClass* node,
            const Location& loc,
            const AstArray<AstLocal*>& args,
            const AstArray<AstExpr*>& argsDefaults,
            const std::vector<AstStat*>& body,
            const char* debugName
        )
        {
            AstStatBlock* block = allocator.alloc<AstStatBlock>(loc, copyToAst(body), /* hasEnd= */ true);

            return allocator.alloc<AstExprFunction>(
                loc,
                AstArray<AstAttr*>(),
                AstArray<AstGenericType*>(),
                AstArray<AstGenericTypePack*>(),
                /* self= */ nullptr,
                args,
                argsDefaults,
                /* vararg= */ false,
                Location(),
                block,
                node->name->functionDepth + 1,
                names.getOrAdd(debugName),
                /* returnAnnotation= */ nullptr
            );
        }

        // Luwu Traits (rfcs/classes/traits.md): `function() return values end`
        AstExprFunction* buildReturningFunction(AstStatClass* node, const Location& loc, const std::vector<AstExpr*>& values, const char* debugName)
        {
            AstStat* ret = allocator.alloc<AstStatReturn>(loc, copyToAst(values), loc);
            return buildSynthesizedFunction(node, loc, {nullptr, 0}, {nullptr, 0}, {ret}, debugName);
        }

        // Luwu Traits (rfcs/classes/traits.md): a trait's `__traitinit(self, params...)` assigns every field of `self` the
        // trait provides that isn't a constant (those are in the trait's shape, see isTraitConstantField): a default, or
        // the parameter a field restates, then the parameters the body doesn't restate. A per-object scoped field whose
        // default isn't a constant is written qualified, in its place among the fields. It writes by name, and the VM
        // only ever runs an implementing class's copy of it, so its slot caches learn that class's layout. The VM calls a
        // class's copy on every construction, with the arguments of the class's `implements` entry.
        void visitTrait(AstStatClass* node)
        {
            AstClassPrimaryConstructor* params = node->primaryConstructor;
            size_t functionDepth = node->name->functionDepth + 1;
            // `Self` in a default reads the parser's initSelf
            AstLocal* self = node->initSelf ? node->initSelf : buildSynthesizedLocal("self", node->location, functionDepth);
            std::vector<AstStat*> body;
            DenseHashSet<AstName> restated{AstName()};

            for (const AstClassMember& member : node->members)
            {
                if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && isObjectField(*prop))
                {
                    AstLocal* param = params ? findPrimaryConstructorParam(params, prop->name) : nullptr;

                    if (param)
                        restated.insert(prop->name);

                    if (prop->expectLocation || isTraitConstantField(*prop))
                        continue;

                    AstExpr* value = prop->defaultValue;
                    if (!value && param)
                        value = allocator.alloc<AstExprLocal>(prop->nameLocation, param, /* upvalue= */ false);

                    // a field with neither starts out nil, as every member does
                    if (value)
                        body.push_back(buildFieldAssign(self, prop->name, prop->nameLocation, value));
                }
                else if (prop && isComputedScopedObjectField(*prop))
                {
                    body.push_back(buildScopedFieldAssign(self, node, *prop));
                }
                else if (const AstClassMethod* method = member.get_if<AstClassMethod>())
                {
                    // A default is checked against the class it is copied into (see luaR_implementtraits), which is
                    // why it gets a prologue check but no owner: its `self` has a different layout in every class.
                    bool isInstanceMethod = method->function->args.size > 0 && method->function->args.data[0]->name == "self";

                    if (!method->expectLocation && isInstanceMethod)
                        methodSelfChecks[method->function] = buildSelfCheckStat(node, *method);
                }
            }

            if (params)
            {
                for (AstLocal* arg : params->args)
                    if (!restated.contains(arg->name))
                        body.push_back(buildFieldAssign(self, arg->name, arg->location, allocator.alloc<AstExprLocal>(arg->location, arg, false)));
            }

            if (!body.empty())
            {
                std::vector<AstLocal*> args{self};
                std::vector<AstExpr*> argsDefaults{nullptr};

                if (params)
                {
                    for (size_t i = 0; i < params->args.size; ++i)
                    {
                        args.push_back(params->args.data[i]);
                        argsDefaults.push_back(params->argsDefaults.data[i]);
                    }
                }

                AstExprFunction* fn = buildSynthesizedFunction(node, node->location, copyToAst(args), copyToAst(argsDefaults), body, "__traitinit");

                traitInitFn[node] = fn;
                functionsToCompile.push_back(fn);
            }

            // `needs` is resolved when a class implementing the trait is created, not when the trait is, so a trait
            // can need one declared after it.
            if (node->needs.size > 0)
            {
                std::vector<AstExpr*> needed;
                for (const AstClassTraitRef& ref : node->needs)
                {
                    const AstStatClass* outer = enclosingClassNamed(ref.trait, node);
                    AstExpr* trait = outer ? classNameExpr(outer, ref.trait->location) : ref.trait;
                    needed.push_back(allocator.alloc<AstExprGroup>(ref.location, trait));
                }

                AstExprFunction* fn = buildReturningFunction(node, node->location, needed, "__needs");

                traitNeedsFn[node] = fn;
                functionsToCompile.push_back(fn);
            }
        }

        // Luwu Traits (rfcs/classes/traits.md): construction initializes a class's trait fields inside the class's own
        // code (compileTraitInit), and a class with no `__init` has none to do it in. So it gets `__implements(self)`, which
        // the constructor calls before the class's own field defaults. Its body is empty here; compileFunction emits the
        // work.
        void visitPodImplements(AstStatClass* node)
        {
            size_t functionDepth = node->name->functionDepth + 1;
            AstLocal* self = buildSynthesizedLocal("self", node->location, functionDepth);

            std::vector<AstLocal*> args{self};
            std::vector<AstExpr*> argsDefaults{nullptr};
            AstExprFunction* fn = buildSynthesizedFunction(node, node->location, copyToAst(args), copyToAst(argsDefaults), {}, "__implements");

            classImplementsFn[node] = fn;
            functionsToCompile.push_back(fn);
        }

        // Luwu Classes (rfcs/classes): the constructor of the class `node`, the function a call on the class runs. Its
        // parameters are the primary constructor's, an explicit `__init`'s (`...` when `__init` takes `...`), or the POD constructor's argument table. Its body is empty here: compileClassConstructor compiles `construction`, a call
        // of the class with those parameters, the way a call site in the class's module would.
        void buildConstructor(AstStatClass* node, AstExprFunction* init)
        {
            size_t functionDepth = node->name->functionDepth + 1;
            const Location& loc = node->location;

            std::vector<AstLocal*> params;
            bool vararg = false;

            // The construction binds the primary constructor's parameters to the arguments, so the constructor's are
            // separate locals with the same names. A fixed `__init` gets its parameters (after `self`) the same way:
            // `__init` drops extra arguments and reads missing ones as nil either way.
            auto addParams = [&](const AstArray<AstLocal*>& source, size_t skip)
            {
                for (size_t i = skip; i < source.size; ++i)
                    params.push_back(buildSynthesizedLocal(source.data[i]->name.value, source.data[i]->location, functionDepth));
            };

            if (node->primaryConstructor)
                addParams(node->primaryConstructor->args, 0);
            else if (init && init->vararg)
                vararg = true;
            else if (init)
                addParams(init->args, init->self ? 0 : 1);
            else
                params.push_back(buildSynthesizedLocal("fields", loc, functionDepth));

            std::vector<AstExpr*> args;
            for (AstLocal* param : params)
                args.push_back(allocator.alloc<AstExprLocal>(loc, param, /* upvalue= */ false));

            if (vararg)
                args.push_back(allocator.alloc<AstExprVarargs>(loc));

            // parameter defaults are the construction's to apply (tryCompileNewObjectFieldParameters), not a prologue's
            std::vector<AstExpr*> argsDefaults(params.size(), nullptr);

            AstExprFunction* fn = buildSynthesizedFunction(node, loc, copyToAst(params), copyToAst(argsDefaults), {}, node->name->name.value);
            fn->vararg = vararg;

            AstExpr* callee = classNameExpr(node, loc);
            AstExprCall* construction = allocator.alloc<AstExprCall>(loc, callee, copyToAst(args), /* self= */ false, AstArray<AstTypeOrPack>{}, loc);

            classConstructors[node] = ClassConstructor{fn, construction};
            functionsToCompile.push_back(fn);
        }

        void add(AstStatClass* node)
        {
            // Luwu Tags (rfcs/tags.md): a tag isn't a class and needs none of the functions below. Its default becomes a function when calls can't all compile it in place.
            if (node->isTag())
                return;

            // Luwu Traits (rfcs/classes/traits.md): a trait is never constructed and its members are copied into classes at
            // runtime, so none of the class paths below apply, and it is not a class for construction or isinstance.
            if (node->isTrait)
            {
                visitTrait(node);
                return;
            }

            // Luwu Traits (rfcs/classes/traits.md): the traits may bring private members (see classMemberIsPrivate)
            if (node->implements.size > 0)
                classesWithPrivateMembers.insert(node);

            std::vector<ClassFieldDefault> defaults;
            std::vector<AstExpr*> propertyDefaultsInOrder; // parallel to property declaration order
            AstExprFunction* init = nullptr;
            bool anyPropertyDefault = false;
            bool allPropertyDefaultsConstant = true;


            // Luwu Classes (rfcs/classes): a class goes in classesWithPrivateMembers when any part
            // of it is `private`; tryResolveMethodCall then inlines its methods into outside code only
            // when classInlinedBodyKeepsPrivateAccess accepts the body. Every private access -- a field,
            // a method, a static, the constructor -- is authorized at runtime against the executing
            // closure's `Proto::ownerclass` (luaR_closureownsprivateaccess), so the constructor counts
            // too: a `Foo(...)` inside one of Foo's own methods is a private-`__init` access.
            if (node->primaryConstructor && node->primaryConstructor->visibility == AstClassMemberVisibility::Private)
                classesWithPrivateMembers.insert(node);

            // ... and a parameter that declares its field `private` counts the same as a `private`
            // field in the class body (rfcs/classes), whether or not the body restates it.
            if (node->primaryConstructor)
            {
                for (const AstClassPrimaryConstructorParamQualifiers& qualifiers : node->primaryConstructor->argsQualifiers)
                    if (qualifiers.visibility == AstClassMemberVisibility::Private)
                        classesWithPrivateMembers.insert(node);
            }

            for (const auto& member : node->members)
            {
                Luau::visit(
                    overloaded{
                        [&](const AstClassProperty& prop)
                        {
                            if (prop.visibility == AstClassMemberVisibility::Private)
                                classesWithPrivateMembers.insert(node);

                            // Luwu Traits (rfcs/classes/traits.md): a per-object scoped value is a default of one of the class's
                            // unnamed slots
                            if (isScopedObjectValue(prop))
                            {
                                defaults.push_back({prop.name, prop.defaultValue, int(classScopedValueSlot(node, &prop))});
                                anyPropertyDefault = true;
                                allPropertyDefaultsConstant &= isConstantClassDefault(prop.defaultValue);
                                return;
                            }

                            // Luwu Traits (rfcs/classes/traits.md): a field on the class value isn't part of an object
                            if (!isObjectField(prop))
                                return;

                            if (prop.defaultValue)
                            {
                                defaults.push_back({prop.name, prop.defaultValue});
                                propertyDefaultsInOrder.push_back(prop.defaultValue);
                                anyPropertyDefault = true;
                                allPropertyDefaultsConstant &= isConstantClassDefault(prop.defaultValue);
                            }
                            else
                            {
                                propertyDefaultsInOrder.push_back(allocator.alloc<AstExprConstantNil>(node->location));
                            }
                        },
                        [&](const AstClassMethod& method)
                        {
                            // Covers a private instance method, a private static, and an explicit
                            // `private function __init` alike -- all three are ownerclass-authorized.
                            if (method.visibility == AstClassMemberVisibility::Private)
                                classesWithPrivateMembers.insert(node);

                            if (method.functionName == "__init")
                                init = method.function;

                            if (method.function->args.size > 0 && method.function->args.data[0]->name == "self")
                            {
                                methodSelfChecks[method.function] = buildSelfCheckStat(node, method);
                                // only self-taking (instance) methods are valid self:method() inline targets
                                methodOwner[method.function] = node;
                            }
                        }
                    },
                    member
                );
            }

            if (node->implements.size > 0 && !node->primaryConstructor && !init)
                visitPodImplements(node);

            // a class without a constructor returns the scoped values from `__defaults` or keeps them in its shape, after
            // the named fields
            for (const auto& [prop, slot] : classScopedValueSlots(node))
                propertyDefaultsInOrder.push_back(prop->defaultValue);

            if (node->primaryConstructor)
            {
                // The synthesized `__init` assigns every field itself, so none of the other paths
                // apply: no prologue-injected defaults, no `__defaults` closure, no constant defaults
                // in the class shape. (`init` can still be set here when the parse already reported
                // an explicit `__init` alongside the primary constructor.)
                AstExprFunction* fn = buildPrimaryConstructorInit(node);

                primaryInitFn[node] = fn;
                functionsToCompile.push_back(fn);

                // `obj:__init()` is callable like any other method, so it checks `self` like one
                methodSelfChecks[fn] = SelfClassCheck{
                    allocator.alloc<AstExprLocal>(node->primaryConstructor->argLocation, node->name, /* upvalue= */ true),
                    names.getOrAdd("__init")
                };
            }
            else if (init)
            {
                if (!defaults.empty())
                    initDefaults[init] = std::move(defaults);
            }
            else if (anyPropertyDefault && allPropertyDefaultsConstant)
            {
                // every default is a constant: compileClassDeclaration serializes them into the class
                // shape and the VM copies them into each instance, so no closure is needed
                podConstDefaults[node] = std::move(propertyDefaultsInOrder);
            }
            else if (anyPropertyDefault)
            {
                AstExpr** returnValues = static_cast<AstExpr**>(allocator.allocate(sizeof(AstExpr*) * propertyDefaultsInOrder.size()));
                for (size_t i = 0; i < propertyDefaultsInOrder.size(); ++i)
                    returnValues[i] = propertyDefaultsInOrder[i];

                AstStat** bodyStats = static_cast<AstStat**>(allocator.allocate(sizeof(AstStat*)));
                bodyStats[0] = allocator.alloc<AstStatReturn>(
                    node->location, AstArray<AstExpr*>{returnValues, propertyDefaultsInOrder.size()}, node->location
                );

                AstStatBlock* body = allocator.alloc<AstStatBlock>(node->location, AstArray<AstStat*>{bodyStats, 1}, /* hasEnd= */ true);

                AstExprFunction* fn = allocator.alloc<AstExprFunction>(
                    node->location,
                    AstArray<AstAttr*>(),
                    AstArray<AstGenericType*>(),
                    AstArray<AstGenericTypePack*>(),
                    /* self= */ nullptr,
                    AstArray<AstLocal*>(),
                    AstArray<AstExpr*>(),
                    /* vararg= */ false,
                    Location(),
                    body,
                    node->name->functionDepth + 1,
                    AstName(),
                    /* returnAnnotation= */ nullptr
                );

                podDefaultsFn[node] = fn;
                functionsToCompile.push_back(fn);
            }

            buildConstructor(node, init);
        }
    };


    enum class ReturnKind
    {
        None,       // No returns in the function
        Expression, // Function returns some expression (could be a constant)
        Parameter,  // Function returns one of its parameters
        Local,      // Function returns one of its locals

        Unknown // Function has multiple conflicting return kinds or return targets (for Parameter/Local)
    };

    // What a function's returns return, from FunctionContents::returnsOf
    struct ReturnAnalysis
    {
        Compiler* self = nullptr;
        AstExprFunction* func = nullptr;

        bool returnsOne = true;
        ReturnKind returnKind = ReturnKind::None;
        AstLocal* returnLocal = nullptr; // For Parameter/Local ReturnKind

        ReturnAnalysis(Compiler* self, AstExprFunction* func)
            : self(self)
            , func(func)
        {
        }

        // Luwu: ported from upstream 0.736's LuauCompileMoveElision (see compileExprAutoTemp)
        void merge(ReturnKind kind, AstLocal* local)
        {
            if (returnKind == ReturnKind::None)
            {
                returnKind = kind;
                returnLocal = local;
            }
            else if (returnKind != kind || returnLocal != local)
            {
                returnKind = ReturnKind::Unknown;
                returnLocal = nullptr;
            }
        }

        void add(AstStatReturn* stat)
        {
            if (stat->list.size != 1 || self->isExprMultRet(stat->list.data[0]))
            {
                returnsOne = false;
                returnKind = ReturnKind::Unknown;
                returnLocal = nullptr;
                return;
            }

            AstExprLocal* exprLocal = unwrapExprOfType<AstExprLocal>(stat->list.data[0]);

            if (!exprLocal || exprLocal->upvalue)
            {
                merge(ReturnKind::Expression, nullptr);
                return;
            }

            ReturnKind kind = ReturnKind::Local;

            for (AstLocal* arg : func->args)
            {
                if (arg == exprLocal->local)
                {
                    kind = ReturnKind::Parameter;
                    break;
                }
            }

            merge(kind, exprLocal->local);
        }
    };

    struct RegScope
    {
        RegScope(Compiler* self)
            : self(self)
            , oldTop(self->regTop)
        {
        }

        // This ctor is useful to forcefully adjust the stack frame in case we know that registers after a certain point are scratch and can be
        // discarded
        RegScope(Compiler* self, unsigned int top)
            : self(self)
            , oldTop(self->regTop)
        {
            LUAU_ASSERT(top <= self->regTop);
            self->regTop = top;
        }

        ~RegScope()
        {
            self->regTop = oldTop;
        }

        Compiler* self;
        unsigned int oldTop;
    };

    struct Function
    {
        uint32_t id;
        std::vector<AstLocal*> upvals;

        uint64_t costModel = 0;
        unsigned int stackSize = 0;
        bool canInline = false;
        // Luwu: the size of the function's own body, what inlining it adds to a caller (LuwuCompileInlineBudget)
        uint32_t instructionCount = 0;
        // Luwu: the body has a loop that wasn't unrolled (LuwuCompileInlineFewCallSites)
        bool hasLoops = false;
        // Luwu: the body was inlined into a caller somewhere (stubUncalledFunctions)
        bool inlined = false;
        bool returnsOne = false;

        ReturnKind returnKind = ReturnKind::None;
        AstLocal* returnLocal = nullptr; // For Parameter/Local ReturnKind
        bool returnLocalCaptured = false;
        // Luwu: the body calls debug.info or debug.traceback (isCallStackRead), or has a `.{ * }`
        bool readsCallStack = false;
    };

    struct Local
    {
        uint8_t reg = 0;
        bool allocated = false;
        bool captured = false;
        // Luwu: getLocalReg handed out the register, and the closure in closureEdges a local function statement made
        bool read = false;
        size_t closureEdge = kNoClosureEdge;
        uint32_t debugpc = 0;
        uint32_t allocpc = 0;
    };

    struct LoopJump
    {
        enum Type
        {
            Break,
            Continue
        };

        Type type;
        size_t label;

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the index in `loops` of the loop this jump leaves or continues.
        // It isn't always the innermost one: see targetLoop.
        size_t loop;
    };

    struct Loop
    {
        size_t localOffset;
        size_t localOffsetContinue;

        AstStatContinue* continueUsed;

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): set while the loop compiles its own header (see targetLoop)
        bool compilingHeader = false;
    };

    struct InlineArg
    {
        AstLocal* local;

        uint8_t reg;
        Constant value;
        uint32_t allocpc;

        AstExpr* init;
    };

    struct InlineFrame
    {
        AstExprFunction* func;

        size_t localOffset;

        uint8_t target;
        uint8_t targetCount;

        // The callee's local that every return returns, declared straight into `target` (compileStatLocal)
        AstLocal* resultLocal = nullptr;

        std::vector<size_t> returnJumps;

        // Luwu Classes (rfcs/classes): an inlined method's `self`, when the inline site proved its class
        // (CHECKSELFCLASS, or the caller's own proven `self` of the same class). See inlineProvenSelfClass.
        AstLocal* provenSelf = nullptr;
        AstStatClass* provenSelfClass = nullptr;
        AstExprFunction* caller = nullptr;

        // the call in the function being compiled that this body is inlined at (siteOf)
        Location site;

        // Luwu: this body is compiled at its function's only call site (isOnlyCallSite)
        bool onlyCallSite = false;
    };

    struct Capture
    {
        LuauCaptureType type;
        uint8_t data;
    };

    BytecodeBuilder& bytecode;

    CompileOptions options;

    DenseHashMap<AstExprFunction*, Function> functions;
    // Populated by ClassMemberSynthesis before functions are compiled. See its comment.
    DenseHashMap<AstExprFunction*, std::vector<ClassFieldDefault>> classInitFieldDefaults;
    // Populated by ClassMemberSynthesis; maps a POD class (no custom `__init`) with field
    // defaults to its synthesized `__defaults` function. See ClassMemberSynthesis's comment.
    DenseHashMap<AstStatClass*, AstExprFunction*> classPodDefaultsFn;
    // Populated by ClassMemberSynthesis; maps a class with a primary constructor to the `__init`
    // synthesized from it. See ClassMemberSynthesis::buildPrimaryConstructorInit.
    DenseHashMap<AstStatClass*, AstExprFunction*> classPrimaryInitFn;
    // Luwu Traits (rfcs/classes/traits.md): populated by ClassMemberSynthesis. A trait with a field or parameter to
    // compute per construction maps to its synthesized `__traitinit`, a trait with a `needs` list to its `__needs`, and
    // a class with an `implements` list but no `__init` to its `__implements`. See ClassMemberSynthesis::visitTrait
    // and visitPodImplements.
    DenseHashMap<AstStatClass*, AstExprFunction*> traitInitFn;
    DenseHashMap<AstStatClass*, AstExprFunction*> traitNeedsFn;
    DenseHashMap<AstStatClass*, AstExprFunction*> classImplementsFn;
    // Luwu Classes (rfcs/classes): populated by ClassMemberSynthesis. Each class's constructor, the function a call
    // on the class runs (Class::constructor), and the construction its body compiles (compileClassConstructor).
    // constructorClass maps the function back to its class.
    DenseHashMap<AstStatClass*, ClassConstructor> classConstructors;
    DenseHashMap<AstExprFunction*, AstStatClass*> constructorClass;
    // The class whose constructor is being compiled, whose initializers can read any local (see PrimaryInitInlineCheck)
    AstStatClass* constructorBeingCompiled = nullptr;
    // Luwu Traits (rfcs/classes/traits.md): the function that initializes each implementing class's trait fields
    // (compileTraitInit): its `__init`, explicit or synthesized from a primary constructor, or its `__implements`.
    // Maps the function to its class.
    DenseHashMap<AstExprFunction*, AstStatClass*> traitInitHosts;
    // Luwu Traits (rfcs/classes/traits.md): each implementing class's TraitInitPlan, computed on first use; nullptr when
    // the compiler can't know it (see buildTraitInitPlan)
    std::unordered_map<AstStatClass*, std::unique_ptr<TraitInitPlan>> traitInitPlans;
    // Cost of each primary constructor's `__init` body, computed on first use by
    // tryCompileNewObjectFieldParameters and reused by every other construction site of that class.
    DenseHashMap<AstStatClass*, int> classPrimaryInitCost;
    // Populated by ClassMemberSynthesis for a POD class whose field defaults are *all* compile-time
    // constants: the default expression per instance member in declaration order (an AstExprConstantNil
    // for members with no default). Such a class needs no `__defaults` closure -- compileClassDeclaration
    // serializes these into the class shape instead. See isConstantClassDefault.
    DenseHashMap<AstStatClass*, std::vector<AstExpr*>> classPodConstDefaults;
    // Populated by ClassMemberSynthesis with the data for a CHECKSELFCLASS check (see
    // SelfClassCheck) for every class method that takes `self` as its first parameter
    // (i.e. not a static function). compileFunction emits this as the very first thing in the
    // method's body (see rfcs/classes/classes.md "Runtime checking of `self` for methods"). Must be
    // known before compileFunction runs for that function, same as classInitFieldDefaults above.
    DenseHashMap<AstExprFunction*, SelfClassCheck> classMethodSelfChecks;
    // Populated by ClassMemberSynthesis; maps each instance method's AstExprFunction to its
    // owning class, for method-call inlining at O2 and proven-receiver checks (see tryResolveMethodCall,
    // provenSelfClass).
    DenseHashMap<AstExprFunction*, AstStatClass*> classMethodOwner{nullptr};
    // The class whose `Proto::ownerclass` stamp each function gets at runtime: every function lexically inside a
    // class (methods, statics, synthesized `__init`/`__defaults`, and anything nested in them; innermost class wins).
    DenseHashMap<AstExprFunction*, AstStatClass*> classLexicalOwner{nullptr};


    // Luwu Traits (rfcs/classes/traits.md): every trait declared so far while buildTraitFunctionCopies runs
    DenseHashSet<AstStatClass*> traitsDeclaredSoFar{nullptr};
    // Luwu Traits (rfcs/classes/traits.md): the traits to resolve right after each class or trait statement
    // (planTraitCopyResolution)
    DenseHashMap<AstStatClass*, std::vector<AstStatClass*>> traitCopyResolution{nullptr};
    // Luwu Traits (rfcs/classes/traits.md): filled by buildTraitFunctionCopies for each class that lists traits
    DenseHashMap<AstStatClass*, ClassTraits> classTraits{nullptr};
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the classes and traits declared in each class's body, in
    // declaration order (hoistNestedClasses)
    DenseHashMap<AstStatClass*, std::vector<NestedClassMember>> nestedClassMembers{nullptr};
    // Luwu Nested Declarations (rfcs/nested-declarations.md): every nested class or trait. The outer class compiles
    // them, so the statement walk skips them.
    DenseHashSet<AstStatClass*> nestedClassDecls{nullptr};
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the reads of a private nested class by code in the body it's
    // declared in, with the class's variable. Reading the member instead would check which class the running function
    // belongs to. Code run by the class statement belongs to none, and a trait's functions belong to the implementing class.
    DenseHashMap<AstExprIndexName*, AstLocal*> privateNestedReads{nullptr};
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the private nested classes of each class, by its variable.
    // The class is compiled without its nested declarations, so its body doesn't list them.
    DenseHashMap<AstLocal*, std::vector<AstName>> privateNestedClassNames{nullptr};

    // Luwu Traits (rfcs/classes/traits.md): a copy shares the trait function's body, so every function nested in it is copied too: otherwise the class's copy
    // would create closures from the trait's own protos, and luaR_stampownerclass would stamp those with the class. Each
    // function of a copy maps to the full set of copies made for it, by original, and compileExprFunction compiles the
    // copy in place of the original while one of them is being compiled (activeFunctionCopies).
    typedef DenseHashMap<AstExprFunction*, AstExprFunction*> FunctionCopies;
    std::vector<std::unique_ptr<FunctionCopies>> functionCopySets;
    DenseHashMap<AstExprFunction*, const FunctionCopies*> functionCopiesOf{nullptr};
    const FunctionCopies* activeFunctionCopies = nullptr;
    // Each copy's original, for the analyses keyed by function that only see the parsed tree (buildTypeMap)
    DenseHashMap<AstExprFunction*, AstExprFunction*> copiedFunctionOriginal{nullptr};
    // Luwu Tags (rfcs/tags.md): a number for each tag statement without a class compiled so far (addTagConstant)
    DenseHashMap<AstStatClass*, uint32_t> tagDeclarationIds{nullptr};
    // Luwu Tags (rfcs/tags.md): the module's `tag Name(value: T)` declarations and which calls make a tag in place
    ValueTags valueTags;
    // Luwu Tags (rfcs/tags.md): the function computing the default of each tag in ValueTags::storesDefault
    DenseHashMap<AstStatClass*, AstExprFunction*> tagDefaultFn{nullptr};
    // The same functions by the function that has the tag statement, or by nullptr outside functions
    std::unordered_map<AstExprFunction*, std::vector<AstExprFunction*>> tagDefaultsIn;

    // What each function's body has, for gatherConstUpvals and the return analysis; compileOrThrow points it at the module
    FunctionContents functionContents{nullptr};

    // The module's nodes in walk order, from compileOrThrow's walk of the module
    NodeIndex moduleIndex{/* stampsNodes= */ true};
    // Where each local is written, for the proofs that a region doesn't write one
    LocalWrites localWrites;
    // The member writes, for whether an inlined body may write a const field
    MemberWrites memberWrites;
    // tryResolveMethodCall's cache of classInlinedBodyKeepsPrivateAccess, per method and class whose private
    // members it was checked against
    struct InlineAccessKey
    {
        AstExprFunction* method;
        AstStatClass* accessClass;
        bool sameClass;

        bool operator==(const InlineAccessKey& other) const
        {
            return method == other.method && accessClass == other.accessClass && sameClass == other.sameClass;
        }
    };

    struct InlineAccessKeyHash
    {
        size_t operator()(const InlineAccessKey& key) const
        {
            return std::hash<AstExprFunction*>()(key.method) ^ (std::hash<AstStatClass*>()(key.accessClass) * 31) ^ size_t(key.sameClass);
        }
    };

    DenseHashMap<InlineAccessKey, bool, InlineAccessKeyHash> classInlineKeepsPrivateAccess{InlineAccessKey{nullptr, nullptr, false}};

    // allow(crowded-struct): the site (siteOf) of the construction being compiled
    Location constructionSite;
    // Populated by findShadowingTypeNames when annotations are trusted; see classFromType.
    DenseHashSet<AstName> typeNamesShadowingClasses{AstName{}};
    // Luwu Classes (rfcs/classes): locals proven to be exact instances of a class by the enclosing
    // `class.isinstance` branch being compiled (see compileStatIf / provenIsinstanceClass)
    DenseHashMap<AstLocal*, AstStatClass*> isinstanceProvenLocals{nullptr};
    // Luwu String Extensions (rfcs/string-extensions.md): locals proven to hold strings by the enclosing
    // `type(x) == "string"` branch or a preceding assert of it (see compileStatIf / noteAssertProof)
    DenseHashMap<AstLocal*, bool> stringProvenLocals{nullptr};
    // Luwu String Extensions: the function-form call compiled in place of each method call on a proven string
    // (see stringMethodAsFunctionCall), and the arena those calls are built in
    DenseHashMap<AstExprCall*, AstExprCall*> stringMethodCalls{nullptr};
    Allocator synthesizedNodes;
    // Luwu Integers (rfcs/integers.md): which expressions give integers, in the code being compiled
    IntegerProofs integerProofs{moduleIndex, globals, variables, builtins, constants};
    // Classes that declare at least one private member. Their methods inline into outside code only when
    // classInlinedBodyKeepsPrivateAccess holds (see tryResolveMethodCall).
    DenseHashSet<AstStatClass*> classesWithPrivateMembers{nullptr};
    // Luwu Traits (rfcs/classes/traits.md): populated by ClassMemberSynthesis. The targets of the stores a primary
    // constructor's `__init` makes of the class's per-object scoped values, each with its object slot (classScopedValueSlots).
    DenseHashMap<AstExprIndexName*, uint32_t> scopedValueTargets{nullptr};
    // allow(crowded-struct): compiling a class changes this for one class at a time, and no other field changes with it.
    // Seeded false for every hoisted class by preallocateHoistedBindings, flipped to
    // true by compileClassDeclaration right after that class's real LOADKX write is emitted, ahead
    // of compiling its methods. A class local is only safe to capture immutably once this is true:
    // methods compiled before it (an earlier class forward-referencing this one) would otherwise
    // capture the LOADNIL hoisting placeholder instead of the real class value.
    DenseHashMap<AstLocal*, bool> classLocalFinalized;
    DenseHashMap<AstLocal*, Local> locals;
    DenseHashMap<AstName, Global> globals;
    DenseHashMap<AstLocal*, Variable> variables;
    NodeMap<AstExpr, Constant> constants;
    DenseHashMap<AstLocal*, Constant> locstants;
    DenseHashMap<AstLocal*, TableConstantKind> tableConstants{nullptr};
    // allow(crowded-struct): the constant folder's input: the declared value of the const class field that each expression reads (findClassConstants)
    DenseHashMap<AstExprIndexName*, AstExpr*> classConstants{nullptr};
    DenseHashMap<AstExprTable*, TableShape> tableShapes;
    DenseHashMap<AstExprCall*, int> builtins;
    DenseHashMap<AstName, uint8_t> userdataTypes;
    DenseHashMap<AstExprFunction*, std::string> functionTypes;
    DenseHashMap<AstLocal*, LuauBytecodeType> localTypes;
    NodeMap<AstExpr, LuauBytecodeType> exprTypes;
    DeclarationBindings bindings;

    DenseHashMap<AstExprCall*, int> inlineBuiltins{nullptr};
    DenseHashMap<AstExprCall*, int> inlineBuiltinsBackup{nullptr};

    Compile::ExprConstantChangeLog exprChanges;
    Compile::LocalConstantChangeLog localChanges;

    BuiltinAstTypes builtinTypes;
    AstNameTable& names;
    AstLocal exportTableLocal;

    const DenseHashMap<AstExprCall*, int>* builtinsFold = nullptr;
    bool builtinsFoldLibraryK = false;

    // compileFunction state, gets reset for every function
    unsigned int regTop = 0;
    unsigned int stackSize = 0;
    size_t argCount = 0;
    bool hasLoops = false;
    // allow(crowded-struct): the function being compiled declares a class. The functions of that class can only be compiled once.
    bool declaresClass = false;
    bool hasMultiRet = false;
    // Luwu: whether the last call compiled with `tailCall` became a TAILCALL (DebugLuwuProperTailCalls)
    bool tailCallEmitted = false;
    bool hasRequire = false;
    // Luwu: the function being compiled calls debug.info or debug.traceback, or has a `.{ * }`
    bool readsCallStack = false;
    // Luwu proper tail calls: how many try ranges enclose the code being compiled. A tail call there would replace the
    // frame whose range catches the callee's errors.
    unsigned int tryRangeDepth = 0;
    AstExprFunction* currentFunction = nullptr;

    // functions declared as `function name()`
    DenseHashSet<AstExprFunction*> globalFunctions{nullptr};

    size_t blockDepth = 0;

    bool getfenvUsed = false;
    bool setfenvUsed = false;

    // Luwu try expressions: locals whose `try` result is kept in registers (TryResultLocals)
    DenseHashSet<AstLocal*> tryResultLocals{nullptr};

    std::vector<AstLocal*> localStack;
    // Registers holding a local that a closure captures by reference (compileExprAutoTemp doesn't drop their MOVEs)
    std::array<bool, kMaxRegisterCount> regCaptured{};
    std::vector<AstLocal*> upvals;
    std::vector<LoopJump> loopJumps;
    std::vector<Loop> loops;
    std::vector<InlineFrame> inlineFrames;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the `do` expressions being compiled, innermost last
    struct GiveFrame
    {
        uint8_t target;
        bool targetTemp;
        size_t localOffset;
        std::vector<size_t> jumps;
        // Luwu collections: when nonzero, every `give` constructs a bundle this size, and its elements go to
        // `target` onward instead (see tryCompileUnfoldedBundle)
        unsigned bundleSize = 0;
    };
    std::vector<GiveFrame> giveFrames;

    // Luwu collections: a destructured bundle's elements, held in consecutive registers instead of an object
    struct UnfoldedBundle
    {
        uint8_t reg;
        unsigned size;
    };
    DenseHashMap<AstLocal*, UnfoldedBundle> unfoldedBundles{nullptr};

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the comprehensions being compiled, innermost last
    struct ComprehensionFrame
    {
        // The table being built, or kInvalidReg for `#{ for ... }`, which only counts (compileComprehensionCount).
        uint8_t table;
        // An array comprehension's element count; kInvalidReg for a map comprehension.
        uint8_t counter;
        // The loop whose header sizes the table with PRESIZETABLE, or null when the table isn't sized at runtime.
        AstStat* presizeLoop;
        // An array comprehension that reads `it` appends at `#it + 1` instead of through `counter`, which only
        // APPENDTABLE would keep up to date.
        bool appendsByLength = false;
    };
    std::vector<ComprehensionFrame> comprehensionFrames;

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the longest constant range a comprehension is folded to
    // a literal for (tryCompileConstantComprehension). Past it, the loop is less bytecode than the constants.
    static const int kConstantComprehensionLimit = 64;

    // Luwu: how many direct calls each function has in the module (CallSiteVisitor), and how deep the compiler is in
    // code it compiles more than once (RepeatedCompile)
    DenseHashMap<AstExprFunction*, unsigned> directCallSites{nullptr};
    // Luwu: how many method calls (`x:name()`) each name has in the module, for encouragedCallSites
    DenseHashMap<AstName, unsigned> methodCallSites{AstName()};
    unsigned repeatedCompileDepth = 0;

    // Luwu: the local each function's direct call names (null when the callee isn't a plain local), and how many times
    // each local is read, for isOnlyCallSite
    DenseHashMap<AstExprFunction*, AstLocal*> onlyCallSiteCallees{nullptr};
    DenseHashMap<AstLocal*, unsigned> localReads{nullptr};

    // Luwu: the instructions inlining has added to the function being compiled (LuwuCompileInlineBudget), and where the
    // outermost inline being compiled began
    uint32_t inlinedInstructions = 0;
    uint32_t outermostInlineStartPc = 0;

    // Luwu: the module says `--!native` (LuwuCompileInlineNativeCallCost)
    bool nativeModule = false;

    // Luwu: a closure compileExprFunction made in the code of the function with id `parent`. `called` is cleared when
    // nothing reads the local function it was made for (markUnreadClosures).
    struct ClosureEdge
    {
        uint32_t parent;
        AstExprFunction* function;
        bool called;
    };

    std::vector<ClosureEdge> closureEdges;
    uint32_t currentFunctionId = ~0u;
    // Luwu Classes (rfcs/classes): classes whose initializers are being compiled at a construction site
    // (tryCompileNewObjectFieldParameters), innermost last
    std::vector<AstStatClass*> fieldsExpansionStack;
    std::vector<Capture> captures;

    // Luwu ok operators: a step of a chain that jumps to the chain's end when its value in `reg` isn't ok
    struct OkChainFailure
    {
        size_t jumpLabel;
        uint8_t reg;
    };

    // Luwu ok operators: a chain being compiled
    struct OkChain
    {
        std::vector<OkChainFailure> failures;
    };

    // Luwu ok operators: the chains being compiled, innermost last
    std::vector<OkChain*> okChains;
    std::vector<AstLocal*> exportedLocals;
    // Luwu Classes (rfcs/classes): each exported class and its register, kept in declaration order for deterministic bytecode
    std::vector<std::pair<AstLocal*, uint8_t>> exportedClasses;
};

static void setCompileOptionsForNativeCompilation(CompileOptions& options)
{
    options.optimizationLevel = 2; // note: this might be removed in the future in favor of --!optimize
    options.typeInfoLevel = 1;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): adds `decl` to `body` as the statement it's compiled as, after
// the classes and traits declared in its body. A class with nested classes is compiled as a copy without them, and
// `nestedMembers` lists them for it, so the AST walks of compilation see each class once, at the top level.
static AstStatClass* hoistNestedClasses(
    AstStatClass* decl,
    Allocator& allocator,
    std::vector<AstStat*>& body,
    DenseHashMap<AstStatClass*, std::vector<Compiler::NestedClassMember>>& nestedMembers
)
{
    std::vector<Compiler::NestedClassMember> members;
    std::vector<AstClassNestedDeclaration> memberTypes;

    for (const AstClassNestedDeclaration& nested : decl->nestedDeclarations)
    {
        if (nested.classDecl)
            members.push_back({&nested, hoistNestedClasses(nested.classDecl, allocator, body, nestedMembers)});
        else
            memberTypes.push_back(nested);
    }

    if (members.empty())
    {
        body.push_back(decl);
        return decl;
    }

    AstStatClass* compiled = allocator.alloc<AstStatClass>(*decl);
    AstClassNestedDeclaration* types = static_cast<AstClassNestedDeclaration*>(allocator.allocate(sizeof(AstClassNestedDeclaration) * memberTypes.size()));
    std::uninitialized_copy(memberTypes.begin(), memberTypes.end(), types);
    compiled->nestedDeclarations = AstArray<AstClassNestedDeclaration>{types, memberTypes.size()};

    body.push_back(compiled);
    nestedMembers[compiled] = std::move(members);
    return compiled;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `root` with every nested class hoisted (hoistNestedClasses), or
// `root` itself when it has none
static AstStatBlock* hoistNestedClasses(
    AstStatBlock* root,
    Allocator& allocator,
    DenseHashMap<AstStatClass*, std::vector<Compiler::NestedClassMember>>& nestedMembers
)
{
    bool anyNested = false;
    for (AstStat* stat : root->body)
    {
        AstStatClass* decl = stat->as<AstStatClass>();
        if (decl && decl->nestedDeclarations.size > 0)
            anyNested = true;
    }

    if (!anyNested)
        return root;

    std::vector<AstStat*> body;
    for (AstStat* stat : root->body)
    {
        if (AstStatClass* decl = stat->as<AstStatClass>())
            hoistNestedClasses(decl, allocator, body, nestedMembers);
        else
            body.push_back(stat);
    }

    AstStat** statements = static_cast<AstStat**>(allocator.allocate(sizeof(AstStat*) * body.size()));
    std::copy(body.begin(), body.end(), statements);

    AstStatBlock* hoisted = allocator.alloc<AstStatBlock>(*root);
    hoisted->body = AstArray<AstStat*>{statements, body.size()};
    return hoisted;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): gives each block that declares classes its hoisted statements
// (hoistNestedClasses) for as long as it lives
struct HoistedBlocks
{
    std::vector<std::pair<AstStatBlock*, AstArray<AstStat*>>> written;

    HoistedBlocks(
        const std::vector<AstStatBlock*>& blocks,
        Allocator& allocator,
        DenseHashMap<AstStatClass*, std::vector<Compiler::NestedClassMember>>& nestedMembers
    )
    {
        for (AstStatBlock* block : blocks)
        {
            written.push_back({block, block->body});
            block->body = hoistNestedClasses(block, allocator, nestedMembers)->body;
        }
    }

    HoistedBlocks(const HoistedBlocks&) = delete;

    ~HoistedBlocks()
    {
        for (auto& [block, body] : written)
            block->body = body;
    }
};

void compileOrThrow(BytecodeBuilder& bytecode, const ParseResult& parseResult, AstNameTable& names, const CompileOptions& inputOptions)
{
    LUAU_TIMETRACE_SCOPE("compileOrThrow", "Compiler");

    LUAU_ASSERT(parseResult.root);
    LUAU_ASSERT(parseResult.errors.empty());

    CompileOptions options = inputOptions;
    uint8_t mainFlags = 0;
    bool trustTypeAnnotations = false;

    for (const HotComment& hc : parseResult.hotcomments)
    {
        if (hc.header && hc.content.compare(0, 9, "optimize ") == 0)
            options.optimizationLevel = std::max(0, std::min(2, atoi(hc.content.c_str() + 9)));

        if (hc.header && hc.content == "native")
        {
            mainFlags |= LPF_NATIVE_MODULE;
            setCompileOptionsForNativeCompilation(options);
        }

        // `--!trust`: this file's author vouches for its type annotations, so the compiler may act on
        // them if the embedder allows the directive. See Compiler::trustsTypeAnnotations.
        if (hc.header && hc.content == "trust")
            trustTypeAnnotations = true;
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): backs the hoisted statements, which compilation uses until
    // the end
    Allocator nestedClassAllocator;
    DenseHashMap<AstStatClass*, std::vector<Compiler::NestedClassMember>> nestedClassMembers{nullptr};
    AstStatBlock* root = parseResult.root;
    if (FFlag::LuwuClasses)
        root = hoistNestedClasses(root, nestedClassAllocator, nestedClassMembers);
    HoistedBlocks hoistedBlocks{parseResult.classBlocks, nestedClassAllocator, nestedClassMembers};

    // gathers all functions with the invariant that all function references are to functions earlier in the list
    // for example, function foo() return function() end end will result in two vector entries, [0] = anonymous and [1] = foo
    std::vector<AstExprFunction*> functions;
    bool hasNativeFunction = false;

    // Luwu shadow frames: the debug API reads the calls inlined at -O2
    if (options.optimizationLevel >= 2)
        bytecode.setListsInlineSites();

    Compiler compiler(bytecode, options, names);
    compiler.trustTypeAnnotations = trustTypeAnnotations;
    compiler.nestedClassMembers = std::move(nestedClassMembers);
    std::unordered_map<std::string, PrivateNestedClass> privateNestedClasses;
    for (const auto& [outer, members] : compiler.nestedClassMembers)
    {
        for (const Compiler::NestedClassMember& member : members)
        {
            compiler.nestedClassDecls.insert(member.decl);
            // Luwu Classes (rfcs/classes): these are found by path, which a block-scoped class shares with other classes
            if (member.declaration->visibility == AstClassMemberVisibility::Private)
            {
                if (!member.decl->isBlockScoped())
                    privateNestedClasses[member.decl->name->name.value] = {member.decl->name, outer};
                compiler.privateNestedClassNames[outer->name].push_back(names.getOrAdd(member.decl->memberName()));
            }
        }
    }
    // the code of these classes depends on private access, like the code of a class with private fields
    auto notePrivateNested = [&](AstStatBlock* block)
    {
        for (AstStat* stat : block->body)
        {
            AstStatClass* decl = stat->as<AstStatClass>();
            for (const AstStatClass* outer = decl; outer; outer = outer->outerClass)
            {
                if (compiler.privateNestedClassNames.contains(outer->name))
                    compiler.classesWithPrivateMembers.insert(decl);
            }
        }
    };
    notePrivateNested(root);
    for (AstStatBlock* block : parseResult.classBlocks)
        notePrivateNested(block);
    compiler.nativeModule = (mainFlags & LPF_NATIVE_MODULE) != 0;
    compiler.moduleIndex.budget = options.budget;

    // since access to some global objects may result in values that change over time, we block imports from non-readonly tables
    assignMutable(compiler.globals, names, options.mutableGlobals);

    // Luwu unified AST walk: one walk of the module fills every fact that doesn't depend on another fact's results.
    // Facts whose results only some options use fill local maps, which are kept below when the options use them.
    DenseHashSet<AstName> shadowingTypeNames{AstName{}};
    DenseHashMap<AstExprTable*, TableShape> tableShapes{nullptr};
    bool getfenvUsed = false;
    bool setfenvUsed = false;
    compiler.functionContents = FunctionContents(root);

    ErasedFacts moduleFacts;
    moduleFacts.facts.push_back(makeFunctionOrderFact(functions, hasNativeFunction));
    moduleFacts.facts.push_back(makeGlobalFunctionsFact(compiler.globalFunctions));
    moduleFacts.facts.push_back(makeClassLexicalOwnersFact(compiler.classLexicalOwner, compiler.bindings.enclosingFunctions));
    if (!privateNestedClasses.empty())
        moduleFacts.facts.push_back(makePrivateNestedReadsFact(privateNestedClasses, compiler.privateNestedReads));
    moduleFacts.facts.push_back(makeDeclarationsFact(compiler.bindings.declarations));
    moduleFacts.facts.push_back(makeShadowingTypeNamesFact(shadowingTypeNames));
    moduleFacts.facts.push_back(makeValueFact(compiler.globals, compiler.variables, compiler.bindings.topLevel));
    moduleFacts.facts.push_back(makeFenvUsesFact(getfenvUsed, setfenvUsed));
    moduleFacts.facts.push_back(makeTableShapeFact(tableShapes));
    moduleFacts.facts.push_back(compiler.functionContents.moduleFact());
    moduleFacts.facts.push_back(compiler.localWrites.moduleFact());
    moduleFacts.facts.push_back(compiler.memberWrites.moduleFact());
    if (FFlag::DebugLuwuTags)
        moduleFacts.facts.push_back(makeValueTagsFact(compiler.valueTags));

    TableEscapes tableEscapes;
    if (options.optimizationLevel >= 1)
        moduleFacts.facts.push_back(makeTableEscapeFact(tableEscapes));

    FactsWalk<ErasedFacts> moduleWalk{compiler.moduleIndex, moduleFacts};
    moduleWalk.run(root);

    // Luwu Traits (rfcs/classes/traits.md): the function around a class statement computes the values of the fields on the
    // class value. The functions in those values belong to the class which that function belongs to. A class declared in
    // a value still has its functions. This visits outer classes first because the inner ones read their result.
    compiler.moduleIndex.forEachIn<AstStatClass>(
        root,
        [&](AstStatClass* decl)
        {
            AstStatClass* enclosingOwner = compiler.lexicalClassOf(compiler.bindings.enclosingFunctions[decl]);
            for (const AstClassMember& member : decl->members)
            {
                const AstClassProperty* prop = member.get_if<AstClassProperty>();
                bool classValueDefault = prop && prop->defaultValue && !isObjectField(*prop) && !isScopedObjectValue(*prop);
                if (!classValueDefault)
                    continue;

                compiler.moduleIndex.forEachIn<AstExprFunction>(
                    prop->defaultValue,
                    [&](AstExprFunction* func)
                    {
                        if (AstStatClass*& owner = compiler.classLexicalOwner[func]; owner == decl)
                            owner = enclosingOwner;
                    }
                );
            }
        }
    );

    if (hasNativeFunction)
    {
        setCompileOptionsForNativeCompilation(options);
        compiler.options = options;
    }

    // Backing storage for AstExprFunction/AstStatBlock/AstStatReturn/AstStatAssign nodes synthesized
    // by ClassMemberSynthesis (POD classes' `__defaults` functions, and the `__init` a primary
    // constructor implies); must outlive the `functions` compile loop below.
    Allocator classSynthesisAllocator;

    if (FFlag::LuwuClasses)
    {
        // the synthesized functions go after these
        size_t writtenFunctions = functions.size();
        Compiler::ClassMemberSynthesis classMemberSynthesis(
            classSynthesisAllocator,
            names,
            compiler.classInitFieldDefaults,
            compiler.classPodDefaultsFn,
            compiler.classPrimaryInitFn,
            compiler.traitInitFn,
            compiler.traitNeedsFn,
            compiler.classImplementsFn,
            compiler.classConstructors,
            compiler.classPodConstDefaults,
            compiler.classMethodSelfChecks,
            compiler.classMethodOwner,
            compiler.classesWithPrivateMembers,
            compiler.scopedValueTargets,
            functions
        );
        bool declaresLocalTag = false;
        compiler.moduleIndex.forEachIn<AstStatClass>(
            root,
            [&](AstStatClass* node)
            {
                declaresLocalTag = declaresLocalTag || node->tagStatement.isLocal;
                compiler.bindings.anyIsNewEachRun |= node->isNewEachRun();
                classMemberSynthesis.add(node);
                compiler.addClassBlock(node);
                if (!node->isTrait && !node->isTag())
                    compiler.bindings.byName[node->name->name].push_back(node);
            }
        );

        // the synthesized `__init` and `__defaults` aren't in the tree, but become class members all the same
        for (auto [decl, fn] : compiler.classPrimaryInitFn)
            compiler.classLexicalOwner[fn] = decl;

        for (auto [decl, fn] : compiler.classPodDefaultsFn)
            compiler.classLexicalOwner[fn] = decl;

        for (auto [decl, fn] : compiler.traitInitFn)
            compiler.classLexicalOwner[fn] = decl;

        for (auto [decl, fn] : compiler.traitNeedsFn)
            compiler.classLexicalOwner[fn] = decl;

        for (auto [decl, fn] : compiler.classImplementsFn)
            compiler.classLexicalOwner[fn] = decl;

        for (auto [decl, constructor] : compiler.classConstructors)
        {
            compiler.classLexicalOwner[constructor.function] = decl;
            compiler.constructorClass[constructor.function] = decl;
        }

        for (auto [local, decl] : compiler.bindings.declarations)
        {
            if (decl->isTrait || decl->isTag() || decl->implements.size == 0)
                continue;

            if (AstExprFunction** primaryInit = compiler.classPrimaryInitFn.find(decl))
                compiler.traitInitHosts[*primaryInit] = decl;
            else if (const AstClassMethod* init = compiler.findClassInit(decl))
                compiler.traitInitHosts[init->function] = decl;
            else if (AstExprFunction** implementsFn = compiler.classImplementsFn.find(decl))
                compiler.traitInitHosts[*implementsFn] = decl;
        }

        // a class named by an annotation matters only when annotations are acted on
        if (compiler.trustsTypeAnnotations())
            compiler.typeNamesShadowingClasses = std::move(shadowingTypeNames);

        // Luwu Tags (rfcs/tags.md): a tag is new each time its statement runs. A recursive function can compare tags that are
        // never equal.
        if (declaresLocalTag)
        {
            for (const TagIdentityProblem& problem : findTagIdentityProblems(root))
                if (problem.isCertain())
                    CompileError::raise(problem.location, "%s", toString(problem).c_str());
        }

        // Luwu Tags (rfcs/tags.md): this runs before the traits' functions are copied because each copy needs these functions too
        compiler.valueTags.resolve();
        compiler.buildTagDefaults(classMemberSynthesis, functions);

        // Luwu Traits (rfcs/classes/traits.md): needs DeclarationBindings, from the module walk
        compiler.buildTraitFunctionCopies(root, classSynthesisAllocator, functions, writtenFunctions);
        compiler.planTraitCopyResolution(root);
        for (AstStatBlock* block : parseResult.classBlocks)
        {
            compiler.buildTraitFunctionCopies(block, classSynthesisAllocator, functions, writtenFunctions);
            compiler.planTraitCopyResolution(block);
        }
        compiler.findClassAssignments(root);
    }

    // calls to getfenv/setfenv disable some optimizations
    if (!FFlag::LuwuNoFenv && options.optimizationLevel >= 1 && (names.get("getfenv").value || names.get("setfenv").value))
    {
        compiler.getfenvUsed = getfenvUsed;
        compiler.setfenvUsed = setfenvUsed;
    }

    // builtin folding is enabled on optimization level 2 since we can't de-optimize folding at runtime
    if (options.optimizationLevel >= 2 && (!compiler.getfenvUsed && !compiler.setfenvUsed))
    {
        compiler.builtinsFold = &compiler.builtins;

        if (AstName math = names.get("math"); math.value && getGlobalState(compiler.globals, math) == Global::Default)
        {
            compiler.builtinsFoldLibraryK = true;
        }
        else if (const char* const* ptr = options.librariesWithKnownMembers)
        {
            for (; *ptr; ++ptr)
            {
                if (AstName name = names.get(*ptr); name.value && getGlobalState(compiler.globals, name) == Global::Default)
                {
                    compiler.builtinsFoldLibraryK = true;
                    break;
                }
            }
        }
    }

    if (options.optimizationLevel >= 1)
    {
        // this pass tracks which calls are builtins and can be compiled more efficiently
        analyzeBuiltins(compiler.builtins, compiler.globals, compiler.variables, options, compiler.moduleIndex, root, names);

        // Luwu try expressions: needs `variables` and `builtins`
        if (FFlag::DebugLuwuTryExpressions)
        {
            Compiler::TryResultLocals finder(compiler);
            compiler.moduleIndex.replay(root, finder);
            for (AstLocal* local : finder.candidates)
            {
                const Variable* variable = compiler.variables.find(local);
                bool written = variable && variable->written;
                if (!written && !local->isExported && !local->hoistedUntil && !finder.escaped.contains(local))
                    compiler.tryResultLocals.insert(local);
            }
        }

        // this pass determines which locals hold constant tables that are never mutated
        buildTableConstantMap(compiler.tableConstants, compiler.variables, tableEscapes, compiler.moduleIndex);

        if (FFlag::LuwuClasses)
            compiler.findClassConstants(root);

        // this pass analyzes constantness of expressions
        foldConstants(
            compiler.moduleIndex,
            compiler.constants,
            compiler.variables,
            compiler.locstants,
            compiler.builtinsFold,
            compiler.builtinsFoldLibraryK,
            options.vectorPrecision == 1,
            options.libraryMemberConstantCb,
            root,
            names,
            compiler.tableConstants,
            compiler.classConstants
        );

        // table assignments estimate table shapes for initially empty tables
        compiler.tableShapes = std::move(tableShapes);
    }

    // Luwu: counts each function's direct calls for inlining (Compiler::isOnlyCallSite)
    if (options.optimizationLevel >= 2)
    {
        compiler.countCallSites(root);

        // Luwu Integers (rfcs/integers.md): needs `variables`, `builtins` and `constants`
        if (FFlag::DebugLuwuIntegers)
            compiler.integerProofs.findLocals(root);
    }

    if (const char* const* ptr = options.userdataTypes)
    {
        for (; *ptr; ++ptr)
        {
            // Type will only resolve to an AstName if it is actually mentioned in the source
            if (AstName name = names.get(*ptr); name.value)
                compiler.userdataTypes[name] = bytecode.addUserdataType(name.value);
        }

        if (uintptr_t(ptr - options.userdataTypes) > (LBC_TYPE_TAGGED_USERDATA_END - LBC_TYPE_TAGGED_USERDATA_BASE))
            CompileError::raise(root->location, "Exceeded userdata type limit in the compilation options");
    }

    // computes type information for all functions based on type annotations
    DenseHashMap<AstLocal*, AstStatClass*> localClasses{nullptr};
    for (AstStatBlock* block : parseResult.classBlocks)
    {
        for (AstStat* stat : block->body)
            if (AstStatClass* decl = stat->as<AstStatClass>(); decl && !decl->isTrait && !decl->isTag())
                localClasses[decl->name] = decl;
    }
    for (const auto& [local, assignment] : compiler.bindings.assignments)
    {
        if (assignment.decl->tagKind == AstTagKind::None)
            localClasses[local] = assignment.decl;
    }

    if (options.typeInfoLevel >= 1 || options.optimizationLevel >= 2)
        buildTypeMap(
            compiler.moduleIndex,
            compiler.functionTypes,
            compiler.localTypes,
            compiler.exprTypes,
            root,
            options.vectorType,
            compiler.userdataTypes,
            compiler.builtinTypes,
            compiler.builtins,
            compiler.globals,
            options.libraryMemberTypeCb,
            bytecode,
            &compiler.variables,
            compiler.trustsTypeAnnotations(),
            parseResult.classBlocks,
            &localClasses
        );

    // Luwu Traits (rfcs/classes/traits.md): a trait function's copy has its original's signature (see copyTraitFunction)
    for (auto [copy, original] : compiler.copiedFunctionOriginal)
    {
        if (const std::string* type = compiler.functionTypes.find(original))
        {
            // copied first: inserting may move the entry `type` points to
            std::string copied = *type;
            compiler.functionTypes[copy] = std::move(copied);
        }
    }

    // Luwu Classes (rfcs/classes): the functions the compiler adds to a class are last in the list, but a class in a function
    // needs them compiled before that function is
    if (compiler.bindings.anyIsNewEachRun)
    {
        auto isDeeper = [](const AstExprFunction* a, const AstExprFunction* b)
        {
            return a->functionDepth > b->functionDepth;
        };
        std::stable_sort(functions.begin(), functions.end(), isDeeper);
        compiler.moveClassFunctionsUp(root, functions);
    }

    for (AstExprFunction* expr : functions)
    {
        uint8_t protoflags = 0;
        compiler.compileFunction(expr, protoflags);

        // If a function has native attribute and the whole module is not native, we set  LPF_NATIVE_FUNCTION flag
        // This ensures that LPF_NATIVE_MODULE and LPF_NATIVE_FUNCTION are exclusive.
        if ((protoflags & LPF_NATIVE_FUNCTION) && !(mainFlags & LPF_NATIVE_MODULE))
            mainFlags |= LPF_NATIVE_FUNCTION;
    }

    AstExprFunction main(
        root->location,
        /* attributes= */ AstArray<AstAttr*>({nullptr, 0}),
        /* generics= */ AstArray<AstGenericType*>(),
        /* genericPacks= */ AstArray<AstGenericTypePack*>(),
        /* self= */ nullptr,
        AstArray<AstLocal*>(),
        AstArray<AstExpr*>(),
        /* vararg= */ true,
        /* varargLocation= */ Luau::Location(),
        root,
        /* functionDepth= */ 0,
        /* debugname= */ AstName(),
        /* returnAnnotation= */ nullptr
    );
    uint32_t mainid = compiler.compileFunction(&main, mainFlags);

    const Compiler::Function* mainf = compiler.functions.find(&main);
    LUAU_ASSERT(mainf && mainf->upvals.empty());

    bytecode.setMainFunction(mainid);
    compiler.stubUncalledFunctions();
    bytecode.finalize();
}

// Luwu: the parse options for compiling source, in the language the compile options say.
static ParseOptions compileParseOptions(const CompileOptions& options, const ParseOptions& parseOptions)
{
    ParseOptions result = parseOptions;
    if (options.language != int(Language::Luwu))
        result.language = Language(options.language);
    if (options.budget)
        result.budget = options.budget;
    return result;
}

void compileOrThrow(BytecodeBuilder& bytecode, const std::string& source, const CompileOptions& options, const ParseOptions& parseOptions)
{
    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = Parser::parse(source.c_str(), source.size(), names, allocator, compileParseOptions(options, parseOptions));

    if (!result.errors.empty())
        throw ParseErrors(result.errors);

    compileOrThrow(bytecode, result, names, options);
}

std::string compile(const std::string& source, const CompileOptions& options, const ParseOptions& parseOptions, BytecodeEncoder* encoder)
{
    LUAU_TIMETRACE_SCOPE("compile", "Compiler");

    Allocator allocator;
    AstNameTable names(allocator);
    ParseResult result = Parser::parse(source.c_str(), source.size(), names, allocator, compileParseOptions(options, parseOptions));

    if (!result.errors.empty())
    {
        // Users of this function expect only a single error message
        const Luau::ParseError& parseError = result.errors.front();
        std::string error = format(":%d: %s", parseError.getLocation().begin.line + 1, parseError.what());

        return BytecodeBuilder::getError(error);
    }

    try
    {
        BytecodeBuilder bcb(encoder);
        compileOrThrow(bcb, result, names, options);

        return bcb.getBytecode();
    }
    catch (CompileError& e)
    {
        std::string error = format(":%d: %s", e.getLocation().begin.line + 1, e.what());
        return BytecodeBuilder::getError(error);
    }
}

void setCompileConstantNil(CompileConstant* constant)
{
    Compile::Constant* target = reinterpret_cast<Compile::Constant*>(constant);

    target->type = Compile::Constant::Type_Nil;
}

void setCompileConstantBoolean(CompileConstant* constant, bool b)
{
    Compile::Constant* target = reinterpret_cast<Compile::Constant*>(constant);

    target->type = Compile::Constant::Type_Boolean;
    target->valueBoolean = b;
}

void setCompileConstantNumber(CompileConstant* constant, double n)
{
    Compile::Constant* target = reinterpret_cast<Compile::Constant*>(constant);

    target->type = Compile::Constant::Type_Number;
    target->valueNumber = n;
}

void setCompileConstantInteger64(CompileConstant* constant, int64_t l)
{
    Compile::Constant* target = reinterpret_cast<Compile::Constant*>(constant);

    target->type = Compile::Constant::Type_Integer;
    target->valueInteger64 = l;
}

void setCompileConstantVector(CompileConstant* constant, float x, float y, float z, float w)
{
    Compile::Constant* target = reinterpret_cast<Compile::Constant*>(constant);

    target->type = Compile::Constant::Type_Vectorf;
    target->valueVectorf[0] = x;
    target->valueVectorf[1] = y;
    target->valueVectorf[2] = z;
    target->valueVectorf[3] = w;
}

void setCompileConstantVectord(CompileConstant* constant, double x, double y, double z, double w)
{
    Compile::Constant* target = reinterpret_cast<Compile::Constant*>(constant);

    target->type = Compile::Constant::Type_Vectord;
    target->valueVectord[0] = x;
    target->valueVectord[1] = y;
    target->valueVectord[2] = z;
    target->valueVectord[3] = w;
}

void setCompileConstantString(CompileConstant* constant, const char* s, size_t l)
{
    Compile::Constant* target = reinterpret_cast<Compile::Constant*>(constant);

    if (l > std::numeric_limits<unsigned int>::max())
        CompileError::raise({}, "Exceeded custom string constant length limit");

    target->type = Compile::Constant::Type_String;
    target->stringLength = unsigned(l);
    target->valueString = s;
}

} // namespace Luau
