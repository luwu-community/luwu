// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Linter.h"

#include "Luau/ArmChain.h"
#include "Luau/AstQuery.h"
#include "Luau/AstUtils.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/Helpifier.h"
#include "Luau/IntegerBuiltins.h"
#include "Luau/IntegerCalls.h"
#include "Luau/IntegerModes.h"
#include "Luau/Lexer.h"
#include "Luau/LinterConfig.h"
#include "Luau/LuwuOnlyApi.h"
#include "Luau/MismatchWording.h"
#include "Luau/LuaIntegers.h"
#include "Luau/Module.h"
#include "Luau/NeverReturns.h"
#include "Luau/ParseResult.h"
#include "Luau/PrettyPrinter.h"
#include "Luau/Scope.h"
#include "Luau/TagIdentity.h"
#include "Luau/ToString.h"
#include "Luau/TypeInfer.h"
#include "Luau/TypePack.h"
#include "Luau/TypeUtils.h"
#include "Luau/UnknownVariable.h"
#include "Luau/StringUtils.h"
#include "Luau/Common.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <climits>
#include <unordered_set>

LUAU_FASTINTVARIABLE(LuauSuggestionDistance, 4)
LUAU_FASTFLAGVARIABLE(LuauFunctionUnusedRecursiveLinting)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuIfLocal)
LUAU_FASTFLAG(DebugLuwuCompilerTrustsTypeAnnotations)
LUAU_FASTFLAG(DebugLuwuFinalBindings)
LUAU_FASTFLAGVARIABLE(LuwuTableRemoveFootgunLint)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuStringExtensions)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(DebugLuwuOkOperators)
// Defined by the VM, which introduces `none`; without it there is nothing to mix up with `nil`.
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuUnicodeText)

namespace Luau
{

static bool lintEnabledIn(const LintMask& mask, LintWarning::Code code);

struct LintContext
{
    struct Global
    {
        TypeId type = nullptr;
        std::optional<const char*> deprecated;
    };

    std::vector<LintWarning> result;
    LintOptions options;

    AstStat* root;

    AstName placeholder;
    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): `@deprecated` and `@[deprecated]`
    // both intern this name, so when it's absent the module has no deprecation attributes to collect.
    AstName deprecatedAttribute;
    DenseHashMap<AstName, Global> builtinGlobals;
    ScopePtr scope;
    const Module* module;

    // Luwu: the lints `@[nolint(...)]` turns off for each binding a `local` or `const` declares, for lints about a
    // binding that report where it's used rather than where it's declared (LoopConcat on `s ..= x`)
    DenseHashMap<AstLocal*, LintMask> bindingNolints;

    // Luwu: the module asks for speed with `--!optimize 2` or `--!native`
    bool asksForSpeed = false;

    LintContext()
        : root(nullptr)
        , builtinGlobals(AstName())
        , module(nullptr)
        , bindingNolints(nullptr)
    {
    }

    // Luwu: a part of a lint group is on only where its group is on too (see lintGroupOf)
    bool warningEnabled(LintWarning::Code code)
    {
        return lintEnabledIn(options.warningMask, code);
    }

    // Luwu: whether a pass that reports several codes has any of them to report
    bool anyWarningEnabled(std::initializer_list<LintWarning::Code> codes)
    {
        for (LintWarning::Code code : codes)
        {
            if (warningEnabled(code))
                return true;
        }
        return false;
    }

    // The type of the function that `call` calls. Null when it isn't known.
    const FunctionType* getCalledFunction(AstExprCall* call)
    {
        if (std::optional<TypeId> ty = getType(call->func))
        {
            if (const FunctionType* function = get<FunctionType>(follow(*ty)))
                return function;
        }

        // For an overloaded function or a value with `__call`, the solver records the function it chose.
        const TypeId* chosen = module ? module->astOverloadResolvedTypes.find(call) : nullptr;
        return chosen ? get<FunctionType>(follow(*chosen)) : nullptr;
    }

    std::optional<TypeId> getType(AstExpr* expr)
    {
        if (!module)
            return std::nullopt;

        auto it = module->astTypes.find(expr);
        if (!it)
            return std::nullopt;

        return *it;
    }

    // Luwu never-returning calls: the calls the module's checker found declared to return `never`, if there is a module
    const NeverReturningCalls* neverReturningCalls() const
    {
        return module ? &module->neverReturningCalls : nullptr;
    }

    // Luwu exhaustive fallthrough: the `if` statements whose conditions cover every value, if there is a module
    const DenseHashSet<const AstStat*>* exhaustiveStatements() const
    {
        return module ? &module->exhaustiveStatements : nullptr;
    }
};

struct WarningComparator
{
    int compare(const Position& lhs, const Position& rhs) const
    {
        if (lhs.line != rhs.line)
            return lhs.line < rhs.line ? -1 : 1;
        if (lhs.column != rhs.column)
            return lhs.column < rhs.column ? -1 : 1;
        return 0;
    }

    int compare(const Location& lhs, const Location& rhs) const
    {
        if (int c = compare(lhs.begin, rhs.begin))
            return c;
        if (int c = compare(lhs.end, rhs.end))
            return c;
        return 0;
    }

    bool operator()(const LintWarning& lhs, const LintWarning& rhs) const
    {
        if (int c = compare(lhs.location, rhs.location))
            return c < 0;

        return lhs.code < rhs.code;
    }
};

// Luwu: returns the warning so a fix can be added to it, or null when the lint is off
LUAU_PRINTF_ATTR(4, 5)
static LintWarning* emitWarning(LintContext& context, LintWarning::Code code, const Location& location, const char* format, ...)
{
    if (!context.warningEnabled(code))
        return nullptr;

    va_list args;
    va_start(args, format);
    std::string message = vformat(format, args);
    va_end(args);

    LintWarning warning = {code, location, std::move(message)};
    context.result.push_back(warning);
    return &context.result.back();
}

// Luwu try expressions: a help bullet with the address of a section on the website's Error Handling page
static std::string errorHandlingLink(const char* section)
{
    return std::string("Read more: https://luwu.org/guide/error-handling.html#") + section;
}

// Luwu: offers `replacement` for the code at `range`, which reads `written`, as a quick fix for `warning`
static void suggestReplacing(LintWarning* warning, const Location& range, const std::string& written, const std::string& replacement)
{
    if (warning)
        warning->fixes.push_back({"Replace '" + written + "' with '" + replacement + "'", {{range, replacement}}});
}

// Luwu: whether `text` is a name or names joined by dots (`task.wait`), which can stand in for a name in code
static bool isNamePath(const std::string& text)
{
    bool startsName = true;
    for (char c : text)
    {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        const bool digit = c >= '0' && c <= '9';
        const bool allowed = letter || (!startsName && (digit || c == '.'));
        if (!allowed)
            return false;
        startsName = c == '.';
    }
    return !startsName;
}

// Luwu: the location of `text` in a name's or expression's location that starts with it
static Location startOf(const Location& location, size_t length)
{
    return Location{location.begin, Position{location.begin.line, location.begin.column + unsigned(length)}};
}

// Luwu: a warning that also points at `noteLocation`, with `noteText` there
static void emitWarningWithNote(
    LintContext& context,
    LintWarning::Code code,
    const Location& location,
    std::string message,
    const Location& noteLocation,
    std::string noteText
)
{
    if (!context.warningEnabled(code))
        return;

    LintWarning warning = {code, location, std::move(message)};
    warning.noteLocation = noteLocation;
    warning.noteText = std::move(noteText);
    context.result.push_back(std::move(warning));
}

bool similar(AstExpr* lhs, AstExpr* rhs)
{
    if (lhs->classIndex != rhs->classIndex)
        return false;

#define CASE(T) else if (T* le = lhs->as<T>(), *re = rhs->as<T>(); le && re)

    if (false)
        return false;
    CASE(AstExprGroup) return similar(le->expr, re->expr);
    CASE(AstExprConstantNil) return true;
    CASE(AstExprConstantBool) return le->value == re->value;
    CASE(AstExprConstantNumber) return le->value == re->value;
    CASE(AstExprConstantInteger) return le->value == re->value;
    CASE(AstExprConstantString) return le->value.size == re->value.size && memcmp(le->value.data, re->value.data, le->value.size) == 0;
    CASE(AstExprLocal) return le->local == re->local;
    CASE(AstExprGlobal) return le->name == re->name;
    CASE(AstExprVarargs) return true;
    CASE(AstExprIndexName) return le->index == re->index && similar(le->expr, re->expr);
    CASE(AstExprIndexExpr) return similar(le->expr, re->expr) && similar(le->index, re->index);
    CASE(AstExprFunction) return false; // rarely meaningful in context of this pass, avoids having to process statement nodes
    CASE(AstExprUnary) return le->op == re->op && similar(le->expr, re->expr);
    CASE(AstExprBinary) return le->op == re->op && similar(le->left, re->left) && similar(le->right, re->right);
    CASE(AstExprCompareChain)
    {
        if (le->ops.size != re->ops.size)
            return false;

        for (size_t i = 0; i < le->ops.size; ++i)
            if (le->ops.data[i] != re->ops.data[i])
                return false;

        for (size_t i = 0; i < le->operands.size; ++i)
            if (!similar(le->operands.data[i], re->operands.data[i]))
                return false;

        return true;
    }
    CASE(AstExprTypeAssertion) return le->expr == re->expr; // the type doesn't affect execution semantics, avoids having to process type nodes
    CASE(AstExprError) return false;
    CASE(AstExprCall)
    {
        if (le->args.size != re->args.size || le->self != re->self)
            return false;

        if (!similar(le->func, re->func))
            return false;

        for (size_t i = 0; i < le->args.size; ++i)
            if (!similar(le->args.data[i], re->args.data[i]))
                return false;

        return true;
    }
    CASE(AstExprTable)
    {
        if (le->items.size != re->items.size)
            return false;

        for (size_t i = 0; i < le->items.size; ++i)
        {
            const AstExprTable::Item& li = le->items.data[i];
            const AstExprTable::Item& ri = re->items.data[i];

            if (li.kind != ri.kind)
                return false;

            if (bool(li.key) != bool(ri.key))
                return false;
            else if (li.key && !similar(li.key, ri.key))
                return false;

            if (!similar(li.value, ri.value))
                return false;
        }

        return true;
    }
    // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain is never similar to anything, since its bindings are new locals
    CASE(AstExprIfElse) return le->clauses.size == 0 && re->clauses.size == 0 && similar(le->condition, re->condition) &&
                               similar(le->trueExpr, re->trueExpr) && similar(le->falseExpr, re->falseExpr);
    CASE(AstExprInterpString)
    {
        if (le->strings.size != re->strings.size)
            return false;

        if (le->expressions.size != re->expressions.size)
            return false;

        for (size_t i = 0; i < le->strings.size; ++i)
            if (le->strings.data[i].size != re->strings.data[i].size ||
                memcmp(le->strings.data[i].data, re->strings.data[i].data, le->strings.data[i].size) != 0)
                return false;

        for (size_t i = 0; i < le->expressions.size; ++i)
            if (!similar(le->expressions.data[i], re->expressions.data[i]))
                return false;

        return true;
    }
    CASE(AstExprInstantiate)
    {
        return similar(le->expr, re->expr);
    }
    CASE(AstExprSelfClass)
    {
        return similar(le->classOf, re->classOf);
    }
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a block runs statements, so two are never the same check
    CASE(AstExprDo) return false;
    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): each evaluation builds a new table
    CASE(AstExprTableComprehension) return false;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): patterns can bind names and arms run code
    CASE(AstExprMatchPattern) return false;
    CASE(AstExprMatch) return false;
    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md): each pop takes a different element
    CASE(AstExprPop) return false;
    // Luwu try expressions: `try` runs its expression to catch what it raises, so two are never the same check
    CASE(AstExprTry) return false;
    CASE(AstExprOkStep) return similar(le->expr, re->expr);
    CASE(AstExprOkTest) return similar(le->expr, re->expr);
    CASE(AstExprOkChain) return similar(le->expr, re->expr);
    CASE(AstExprOkCoalesce) return similar(le->left, re->left) && similar(le->right, re->right);
    CASE(AstExprGlobDestructure)
    {
        return similar(le->value, re->value);
    }
    else
    {
        LUAU_ASSERT(!"Unknown expression type");
        return false;
    }

#undef CASE
}

class LintGlobalLocal : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintGlobalLocal pass;
        pass.context = &context;

        for (auto& global : context.builtinGlobals)
        {
            Global& g = pass.globals[global.first];

            g.builtin = true;
            g.deprecated = global.second.deprecated;
        }

        context.root->visit(&pass);

        pass.report();
    }

private:
    struct FunctionInfo
    {
        explicit FunctionInfo(AstExprFunction* ast)
            : ast(ast)
            , dominatedGlobals({})
            , conditionalExecution(false)
        {
        }

        AstExprFunction* ast;
        DenseHashSet<AstName> dominatedGlobals;
        bool conditionalExecution;
    };

    struct Global
    {
        AstExprGlobal* firstRef = nullptr;

        std::vector<AstExprFunction*> functionRef;

        bool assigned = false;
        bool builtin = false;
        bool declared = false;
        bool definedInModuleScope = false;
        bool definedAsFunction = false;
        bool readBeforeWritten = false;
        std::optional<const char*> deprecated;
    };

    LintContext* context;

    DenseHashMap<AstName, Global> globals;
    std::vector<AstExprGlobal*> globalRefs;
    std::vector<FunctionInfo> functionStack;
    DenseHashSet<AstLocal*> reportedExports{nullptr};

    LintGlobalLocal()
        : globals(AstName())
    {
    }

    void report()
    {
        // Luwu: an unknown global gets the type checkers' message
        std::unique_ptr<UnknownVariableExplainer> unknownVariables;
        std::vector<std::string> knownGlobals;
        std::vector<DiagnosticNote> unusedNotes;

        for (size_t i = 0; i < globalRefs.size(); ++i)
        {
            AstExprGlobal* gv = globalRefs[i];
            Global* g = globals.find(gv->name);

            if (!g || (!g->assigned && !g->builtin && !g->declared))
            {
                if (!context->warningEnabled(LintWarning::Code_UnknownGlobal))
                    continue;
                if (!unknownVariables)
                {
                    unknownVariables = std::make_unique<UnknownVariableExplainer>(
                        context->root->as<AstStatBlock>(), context->module ? context->module->language : Language::Luwu
                    );
                    for (const auto& [name, global] : globals)
                    {
                        if (global.assigned || global.builtin)
                            knownGlobals.emplace_back(name.value);
                    }
                }
                if (unknownVariables->isBelowGlobDestructure(gv))
                    continue;
                UnknownSymbol error = unknownVariableError(*unknownVariables, gv, knownGlobals, unusedNotes);
                emitWarning(*context, LintWarning::Code_UnknownGlobal, gv->location, "%s", unknownVariableMessage(error).c_str());
            }
            else if (g->deprecated)
            {
                if (const char* replacement = *g->deprecated; replacement && strlen(replacement))
                {
                    LintWarning* warning = emitWarning(
                        *context,
                        LintWarning::Code_DeprecatedGlobal,
                        gv->location,
                        "Global '%s' is deprecated, use '%s' instead",
                        gv->name.value,
                        replacement
                    );
                    if (isNamePath(replacement))
                        suggestReplacing(warning, gv->location, gv->name.value, replacement);
                }
                else
                    emitWarning(*context, LintWarning::Code_DeprecatedGlobal, gv->location, "Global '%s' is deprecated", gv->name.value);
            }
        }

        for (auto& global : globals)
        {
            const Global& g = global.second;

            // Luwu Declare Statements (rfcs/declare-statements.md): a declared global this file writes is checked like any
            // other, and the suggestion says to remove the declaration too. One it only reads comes from the environment.
            const char* declaration = g.declared ? " and removing its 'declare'" : "";

            if (g.functionRef.size() && g.assigned && g.firstRef->name != context->placeholder)
            {
                AstExprFunction* top = g.functionRef.back();

                if (top->debugname.value)
                    emitWarning(
                        *context,
                        LintWarning::Code_GlobalUsedAsLocal,
                        g.firstRef->location,
                        "Global '%s' is only used in the enclosing function '%s'; consider changing it to local%s",
                        g.firstRef->name.value,
                        top->debugname.value,
                        declaration
                    );
                else
                    emitWarning(
                        *context,
                        LintWarning::Code_GlobalUsedAsLocal,
                        g.firstRef->location,
                        "Global '%s' is only used in the enclosing function defined at line %d; consider changing it to local%s",
                        g.firstRef->name.value,
                        top->location.begin.line + 1,
                        declaration
                    );
            }
            else if (g.assigned && !g.readBeforeWritten && !g.definedInModuleScope && g.firstRef->name != context->placeholder)
            {
                emitWarning(
                    *context,
                    LintWarning::Code_GlobalUsedAsLocal,
                    g.firstRef->location,
                    "Global '%s' is never read before being written. Consider changing it to local%s",
                    g.firstRef->name.value,
                    declaration
                );
            }
        }
    }

    bool visit(AstExprFunction* node) override
    {
        functionStack.emplace_back(node);

        node->body->visit(this);

        functionStack.pop_back();

        return false;
    }

    bool visit(AstExprGlobal* node) override
    {
        if (!functionStack.empty() && !functionStack.back().dominatedGlobals.contains(node->name))
        {
            Global& g = globals[node->name];
            g.readBeforeWritten = true;
        }
        trackGlobalRef(node);

        if (node->name == context->placeholder)
            emitWarning(
                *context, LintWarning::Code_PlaceholderRead, node->location, "Placeholder value '_' is read here; consider using a named variable"
            );

        return true;
    }

    bool visit(AstExprLocal* node) override
    {
        if (node->local->name == context->placeholder)
            emitWarning(
                *context, LintWarning::Code_PlaceholderRead, node->location, "Placeholder value '_' is read here; consider using a named variable"
            );

        reportHoistedBuiltin(node);
        return true;
    }

    // Luwu Declare Statements (rfcs/declare-statements.md): a declaration says the global exists for the whole file.
    bool visit(AstStatDeclareGlobal* node) override
    {
        globals[node->name].declared = true;
        return false;
    }

    bool visit(AstStatDeclareFunction* node) override
    {
        globals[node->name].declared = true;
        return false;
    }

    // Luwu Destructuring (rfcs/destructuring.md): `local x = _.x`, desugared from `_.{x}`, reads a field of the
    // pattern's name, which the source doesn't read
    bool visit(AstStatLocal* node) override
    {
        return !node->isDesugaredField();
    }

    // Luwu Final Bindings (rfcs/final-bindings.md): exporting a built-in's name changes what the functions above the export call
    void reportHoistedBuiltin(const AstExprLocal* read)
    {
        AstLocal* local = read->local;
        const Global* global = globals.find(local->name);
        bool replacesBuiltin = global && global->builtin && local->isFinal && local->isExported;
        bool isReadAbove = read->location.begin < local->location.begin;
        if (!replacesBuiltin || !isReadAbove || reportedExports.contains(local))
            return;

        reportedExports.insert(local);
        emitWarning(
            *context,
            LintWarning::Code_BuiltinGlobalWrite,
            local->location,
            "Line %d uses this export instead of the built-in '%s'. Rename the export if that line needs the built-in",
            read->location.begin.line + 1,
            local->name.value
        );
    }

    bool visit(AstStatAssign* node) override
    {
        for (size_t i = 0; i < node->vars.size; ++i)
        {
            AstExpr* var = node->vars.data[i];

            if (AstExprGlobal* gv = var->as<AstExprGlobal>())
            {
                Global& g = globals[gv->name];

                if (functionStack.empty())
                {
                    g.definedInModuleScope = true;
                }
                else
                {
                    if (!functionStack.back().conditionalExecution)
                    {
                        functionStack.back().dominatedGlobals.insert(gv->name);
                    }
                }

                if (g.builtin)
                    emitWarning(
                        *context,
                        LintWarning::Code_BuiltinGlobalWrite,
                        gv->location,
                        "Built-in global '%s' is overwritten here; consider using a local or changing the name",
                        gv->name.value
                    );
                else
                    g.assigned = true;

                trackGlobalRef(gv);
            }
            else if (var->is<AstExprLocal>())
            {
                // We don't visit locals here because it's a local *write*, and visit(AstExprLocal*) assumes it's a local *read*
            }
            else
            {
                var->visit(this);
            }
        }

        for (size_t i = 0; i < node->values.size; ++i)
            node->values.data[i]->visit(this);

        return false;
    }

    bool visit(AstStatFunction* node) override
    {
        if (AstExprGlobal* gv = node->name->as<AstExprGlobal>())
        {
            Global& g = globals[gv->name];

            if (g.builtin)
                emitWarning(
                    *context,
                    LintWarning::Code_BuiltinGlobalWrite,
                    gv->location,
                    "Built-in global '%s' is overwritten here; consider using a local or changing the name",
                    gv->name.value
                );
            else
            {
                g.assigned = true;
                g.definedAsFunction = true;
                g.definedInModuleScope = functionStack.empty();
            }

            trackGlobalRef(gv);
        }

        return true;
    }

    class HoldConditionalExecution
    {
    public:
        HoldConditionalExecution(LintGlobalLocal& p)
            : p(p)
        {
            if (!p.functionStack.empty() && !p.functionStack.back().conditionalExecution)
            {
                resetToFalse = true;
                p.functionStack.back().conditionalExecution = true;
            }
        }
        ~HoldConditionalExecution()
        {
            if (resetToFalse)
                p.functionStack.back().conditionalExecution = false;
        }

    private:
        bool resetToFalse = false;
        LintGlobalLocal& p;
    };

    bool visit(AstStatIf* node) override
    {
        HoldConditionalExecution ce(*this);
        node->visitCondition(this);
        node->thenbody->visit(this);
        if (node->elsebody)
            node->elsebody->visit(this);

        return false;
    }

    bool visit(AstStatWhile* node) override
    {
        HoldConditionalExecution ce(*this);
        node->visitCondition(this);
        node->body->visit(this);

        return false;
    }

    bool visit(AstStatRepeat* node) override
    {
        HoldConditionalExecution ce(*this);
        node->condition->visit(this);
        node->body->visit(this);

        return false;
    }

    bool visit(AstStatFor* node) override
    {
        HoldConditionalExecution ce(*this);
        node->from->visit(this);
        node->to->visit(this);

        if (node->step)
            node->step->visit(this);

        node->body->visit(this);

        return false;
    }

    bool visit(AstStatForIn* node) override
    {
        HoldConditionalExecution ce(*this);
        for (AstExpr* expr : node->values)
            expr->visit(this);

        node->body->visit(this);

        return false;
    }

    void trackGlobalRef(AstExprGlobal* node)
    {
        Global& g = globals[node->name];

        globalRefs.push_back(node);

        if (!g.firstRef)
        {
            g.firstRef = node;

            // to reduce the cost of tracking we only track this for user globals
            if (!g.builtin)
            {
                g.functionRef.clear();
                g.functionRef.reserve(functionStack.size());
                for (const FunctionInfo& entry : functionStack)
                {
                    g.functionRef.push_back(entry.ast);
                }
            }
        }
        else
        {
            // to reduce the cost of tracking we only track this for user globals
            if (!g.builtin)
            {
                // we need to find a common prefix between all uses of a global
                size_t prefix = 0;

                while (prefix < g.functionRef.size() && prefix < functionStack.size() && g.functionRef[prefix] == functionStack[prefix].ast)
                    prefix++;

                g.functionRef.resize(prefix);
            }
        }
    }
};

// `None` or `none`, the name of its primitive type
static bool isNoneName(AstName name)
{
    return name == "None" || name == "none";
}

static bool isNoneGlobal(AstExpr* expr)
{
    AstExprGlobal* global = expr->as<AstExprGlobal>();
    return global && isNoneName(global->name);
}

// Luwu: whether `node` holds a node the parser made while recovering from a syntax error. Such a statement ends where
// the parser gave up, often on the next line, not where the user stopped typing it.
static bool containsParseError(AstNode* node)
{
    struct Finder : AstVisitor
    {
        bool found = false;

        bool visit(AstNode*) override
        {
            return !found;
        }

        bool visit(AstExprError*) override
        {
            found = true;
            return false;
        }

        bool visit(AstStatError*) override
        {
            found = true;
            return false;
        }

        // Types and type packs aren't visited by default
        bool visit(AstType*) override
        {
            return !found;
        }

        bool visit(AstTypePack*) override
        {
            return !found;
        }

        // `type T =` or `x ::` with no type yet
        bool visit(AstTypeError*) override
        {
            found = true;
            return false;
        }

        // `t.` with no name yet: the parser gave the index the error name instead of an error node
        bool visit(AstExprIndexName* node) override
        {
            if (node->index == kParseNameError)
                found = true;
            return !found;
        }
    };

    Finder finder;
    node->visit(&finder);
    return finder.found;
}

class LintSameLineStatement : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintSameLineStatement pass;

        pass.context = &context;
        pass.lastLine = ~0u;

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    unsigned int lastLine;
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the line each `do` expression's block starts on
    DenseHashMap<const AstStatBlock*, unsigned int> doExprLines{nullptr};
    bool visit(AstExprDo* node) override
    {
        doExprLines[node->body] = node->location.begin.line;
        return true;
    }

    bool visit(AstStatBlock* node) override
    {
        const unsigned int* doLine = doExprLines.find(node);

        for (size_t i = 1; i < node->body.size; ++i)
        {
            const Location& last = node->body.data[i - 1]->location;
            const Location& location = node->body.data[i]->location;

            if (location.begin.line != last.end.line)
                continue;

            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a one-line `do` expression (`do s = tostring(s) give true`)
            // holds several statements on the `do`'s line by design
            if (doLine && location.begin.line == *doLine)
                continue;

            // We warn once per line with multiple statements
            if (location.begin.line == lastLine)
                continue;

            // There's a common pattern where local variables are computed inside a do block that starts on the same line; we white-list this pattern
            if (node->body.data[i - 1]->is<AstStatLocal>() && node->body.data[i]->is<AstStatBlock>())
                continue;

            // Another common pattern is using multiple statements on the same line with semi-colons on each of them. White-list this pattern too.
            if (node->body.data[i - 1]->hasSemicolon)
                continue;

            // Luwu Destructuring (rfcs/destructuring.md): the statements a destructuring declaration desugars to
            // are one statement in the source.
            if (AstStatLocal* local = node->body.data[i]->as<AstStatLocal>(); local && local->isDesugaredField())
                continue;

            if (AstStatTypeAlias* alias = node->body.data[i]->as<AstStatTypeAlias>(); alias && alias->destructuredFrom)
                continue;

            // A loop's destructured fields and its `when` chain are written in the loop's header, before its body
            if (AstStatLocal* local = node->body.data[i - 1]->as<AstStatLocal>(); local && local->destructuredFromLoop)
                continue;
            if (AstStatIf* guard = node->body.data[i]->as<AstStatIf>(); guard && guard->isWhenGuard)
                continue;

            // Luwu Tags (rfcs/tags.md): `tag Cats, Dogs` is one statement in the source, parsed as one declaration per name
            if (const AstStatClass* cls = node->body.data[i]->as<AstStatClass>(); cls && cls->tagStatement.continuesList)
                continue;
            // the parser puts a tag's `with` body before the tag
            if (const AstStatClass* cls = node->body.data[i - 1]->as<AstStatClass>(); cls && cls->tagStatement.isBody)
                continue;

            // Luwu: a half-typed statement (`local t =`) ends on the next statement's line because the parser gave up
            // there. Upstream reports the untouched next line.
            if (containsParseError(node->body.data[i - 1]))
                continue;

            emitWarning(
                *context,
                LintWarning::Code_SameLineStatement,
                location,
                "A new statement is on the same line; add semi-colon on previous statement to silence"
            );

            lastLine = location.begin.line;
        }

        return true;
    }

    bool visit(AstStatClass* node) override
    {
        for (size_t i = 1; i < node->members.size; ++i)
        {
            Location last = Luau::visit([](auto&& member) -> Location
                { return member.nameLocation; }, node->members.data[i - 1]);
            Location location = Luau::visit([](auto&& member) -> Location
                { return member.nameLocation; }, node->members.data[i]);

            if (location.begin.line != last.end.line)
                continue;

            if (location.begin.line == lastLine)
                continue;

            bool lastHasSemicolon =
                Luau::visit([](auto&& member) -> bool
                    { return member.hasSemicolon; }, node->members.data[i - 1]);

            if (lastHasSemicolon)
                continue;

            emitWarning(
                *context,
                LintWarning::Code_SameLineStatement,
                location,
                "Each class field should be on its own line; separate fields with a semicolon to silence"
            );

            lastLine = location.begin.line;
        }

        return true;
    }
};

class LintMultiLineStatement : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintMultiLineStatement pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    struct Statement
    {
        Location start;
        unsigned int lastLine;
        bool flagged;
    };

    std::vector<Statement> stack;

    // Something in the statement that starts at `location`: flagged when it starts a later line no further right than the
    // statement does
    void checkStart(const Location& location)
    {
        Statement& top = stack.back();

        if (top.flagged || location.begin.line <= top.lastLine)
            return;

        top.lastLine = location.begin.line;

        if (location.begin.column <= top.start.begin.column)
        {
            emitWarning(*context, LintWarning::Code_MultiLineStatement, location, "Statement spans multiple lines; use indentation to silence");

            top.flagged = true;
        }
    }

    bool visit(AstExpr* node) override
    {
        // Luwu: an error expression sits where the parser gave up, often on the next line (`local t =` with nothing
        // after it), so it says nothing about how the statement was laid out. Upstream reports the untouched next line.
        if (!node->is<AstExprError>())
            checkStart(node->location);

        return true;
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain's clauses start with their `when` or their binding's keyword, not
    // with an expression, so those are checked too. A plain condition that isn't a chain is visited as usual.
    void visitCondition(AstExpr* condition, const AstArray<AstIfClause>& clauses)
    {
        if (clauses.size == 0)
        {
            condition->visit(this);
            return;
        }

        for (const AstIfClause& clause : clauses)
        {
            if (clause.whenLocation)
                checkStart(*clause.whenLocation);
            else if (clause.declaration && clause.declaration->keywordLocation)
                checkStart(*clause.declaration->keywordLocation);

            if (clause.declaration)
                clause.declaration->visit(this);
            else
                clause.expr->visit(this);
        }
    }

    bool visit(AstStatIf* node) override
    {
        visitCondition(node->condition, node->clauses);
        node->thenbody->visit(this);

        if (node->elsebody)
            node->elsebody->visit(this);

        return false;
    }

    bool visit(AstExprIfElse* node) override
    {
        checkStart(node->location);
        visitCondition(node->condition, node->clauses);
        node->trueExpr->visit(this);
        node->falseExpr->visit(this);

        return false;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match` expression's arms are part of the statement
    // around it, each starting with its keyword
    bool visit(AstExprMatch* node) override
    {
        checkStart(node->location);
        node->subject.value->visit(this);

        for (const AstMatchArm& arm : node->writtenArms())
        {
            // Luwu try expressions: the arms of a `try` can line up with the statement around it, as a `catch` block does
            bool alignedWithTry = node->subject.tried && arm.keywordLocation.begin.column == stack.back().start.begin.column;
            if (!alignedWithTry)
                checkStart(arm.keywordLocation);
            visitArmCondition(arm);
            arm.value->visit(this);
        }

        return false;
    }

    void visitArmCondition(const AstMatchArm& arm)
    {
        // Luwu try expressions: the clauses that a `catch` or an `else` stands for are where the keyword is
        AstArray<AstIfClause> written = arm.clauses;
        while (written.size > 0 && written.data->expr->location.begin == arm.keywordLocation.begin)
            written = {written.data + 1, written.size - 1};

        if (written.size > 0 || (arm.condition && arm.clauses.size == 0))
            visitCondition(arm.condition, written);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `match` statement's arms hold blocks, like an `if`'s
    bool visit(AstStatMatch* node) override
    {
        node->subject.value->visit(this);

        for (const AstMatchArm& arm : node->arms)
        {
            visitArmCondition(arm);
            arm.body->visit(this);
        }

        return false;
    }

    bool visit(AstStatWhile* node) override
    {
        visitCondition(node->condition, node->clauses);
        node->body->visit(this);

        return false;
    }

    // A loop's destructured fields and `when` chain are part of its header (AstStatForIn::destructure,
    // AstStatFor::whenGuard): the chain is checked as part of the loop's statement, and the block as written as its body.
    void visitLoopBody(AstStatBlock* body, AstStatIf* guard)
    {
        if (!guard)
        {
            body->visit(this);
            return;
        }

        // a single plain `when` is the guard's own condition, and the guard's keyword is that `when`
        if (guard->clauses.size == 0)
            checkStart(guard->ifLocation);

        visitCondition(guard->condition, guard->clauses);
        guard->thenbody->visit(this);
    }

    bool visit(AstStatFor* node) override
    {
        node->from->visit(this);
        node->to->visit(this);
        if (node->step)
            node->step->visit(this);

        visitLoopBody(node->body, node->whenGuard);

        return false;
    }

    bool visit(AstStatForIn* node) override
    {
        for (AstExpr* value : node->values)
            value->visit(this);

        visitLoopBody(node->body, node->whenGuard);

        return false;
    }

    bool visit(AstExprTable* node) override
    {
        (void)node;

        return false;
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): a comprehension is stored as nested loops, but its clauses are
    // parts of the statement around it, so a nested `for` and the `when` under it are measured against that statement, as the first `for` is
    bool visit(AstExprTableComprehension* node) override
    {
        visit(static_cast<AstExpr*>(node));
        visitComprehensionClause(node->loop);

        return false;
    }

    void visitComprehensionClause(AstStat* clause)
    {
        AstStatBlock* body = nullptr;
        AstStatIf* guard = nullptr;
        if (AstStatForIn* forIn = clause->as<AstStatForIn>())
        {
            checkStart(forIn->location);
            for (AstExpr* value : forIn->values)
                value->visit(this);
            body = forIn->body;
            guard = forIn->whenGuard;
        }
        else if (AstStatFor* forRange = clause->as<AstStatFor>())
        {
            checkStart(forRange->location);
            forRange->from->visit(this);
            forRange->to->visit(this);
            if (forRange->step)
                forRange->step->visit(this);
            body = forRange->body;
            guard = forRange->whenGuard;
        }
        else
        {
            // the item (`give ...`)
            clause->visit(this);
            return;
        }

        if (guard)
        {
            if (guard->clauses.size == 0)
                checkStart(guard->ifLocation);
            visitCondition(guard->condition, guard->clauses);
            body = guard->thenbody;
        }

        for (AstStat* stat : body->body)
            visitComprehensionClause(stat);
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a statement on the line its `do` expression starts on starts
    // mid-line, so it's measured against the indentation of the statement around the expression. One on its own line
    // is measured against itself, as usual.
    bool visit(AstExprDo* node) override
    {
        visit(static_cast<AstExpr*>(node));

        Location outer = stack.back().start;

        for (AstStat* stmt : node->body->body)
        {
            Location start = stmt->location;
            if (start.begin.line == node->location.begin.line)
                start.begin.column = outer.begin.column;

            stack.push_back({start, stmt->location.begin.line, false});
            stmt->visit(this);
            stack.pop_back();
        }

        // The statement around the expression has been checked down to the expression's end
        stack.back().lastLine = std::max(stack.back().lastLine, node->location.end.line);

        return false;
    }

    bool visit(AstStatRepeat* node) override
    {
        node->body->visit(this);

        return false;
    }

    bool visit(AstStatBlock* node) override
    {
        for (size_t i = 0; i < node->body.size; ++i)
        {
            AstStat* stmt = node->body.data[i];

            // Attributes on the line above an assignment aren't part of its layout.
            Location start = stmt->location;
            if (AstStatAssign* assign = stmt->as<AstStatAssign>(); assign && assign->attributes.size > 0)
                start = assign->vars.data[0]->location;

            Statement s = {start, start.begin.line, false};
            stack.push_back(s);

            stmt->visit(this);

            stack.pop_back();
        }

        return false;
    }
};

// Luwu: a call to the global `name`, not to a local that shadows it
static bool isGlobalCall(AstExprCall* call, const char* name)
{
    AstExprGlobal* global = call->func->as<AstExprGlobal>();
    return global && strcmp(global->name.value, name) == 0;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a declaration nested in a class or trait is named by scope in the
// body, where it hides a declaration of the module or of an enclosing body with the same name.
class LintNestedShadow
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        AstStatBlock* root = context.root->as<AstStatBlock>();
        if (!root)
            return;

        LintNestedShadow pass{context};
        for (AstStat* stat : root->body)
            pass.declare(stat);

        for (AstStat* stat : root->body)
        {
            if (AstStatClass* cls = stat->as<AstStatClass>())
                pass.checkBody(cls);
        }
    }

private:
    struct Declaration
    {
        const char* kind;
        Location location;
        // a member type hides types only
        bool isType;
        // The path a local's value is read from: `List.Node` for `const Node = List.Node`. The local and that class are
        // the same thing.
        std::string valuePath;
    };
    using Declarations = std::unordered_map<std::string, Declaration>;

    explicit LintNestedShadow(LintContext& context)
        : context(context)
    {
    }

    LintContext& context;
    // the module's declarations and those of the bodies around the declaration being checked, innermost last
    std::vector<Declarations> visible{Declarations{}};
    // the valuePath of each local declared by the module
    std::unordered_map<const AstLocal*, std::string> localPaths;

    // The path `expr` reads from a global: `List.Node`. Empty for any other expression.
    std::string valuePath(const AstExpr* expr) const
    {
        if (const AstExprGlobal* global = expr->as<AstExprGlobal>())
            return global->name.value;

        if (const AstExprLocal* local = expr->as<AstExprLocal>())
        {
            auto path = localPaths.find(local->local);
            return path == localPaths.end() ? std::string{} : path->second;
        }

        const AstExprIndexName* index = expr->as<AstExprIndexName>();
        const std::string outer = index ? valuePath(index->expr) : std::string{};
        return outer.empty() ? outer : outer + "." + index->index.value;
    }

    void declare(AstStat* stat)
    {
        Declarations& module = visible.front();
        if (AstStatClass* cls = stat->as<AstStatClass>())
            module[cls->name->name.value] = {cls->kindName(), cls->name->location, /* isType= */ true};
        else if (AstStatTypeAlias* alias = stat->as<AstStatTypeAlias>(); alias && alias->qualifiers.size == 0)
            module.emplace(alias->name.value, Declaration{"type", alias->nameLocation, /* isType= */ true});
        else if (AstStatLocalFunction* function = stat->as<AstStatLocalFunction>())
            module.emplace(function->name->name.value, Declaration{"variable", function->name->location, /* isType= */ false});
        else if (AstStatLocal* locals = stat->as<AstStatLocal>())
        {
            for (size_t i = 0; i < locals->vars.size; ++i)
            {
                AstLocal* local = locals->vars.data[i];
                std::string path = i < locals->values.size ? valuePath(locals->values.data[i]) : std::string{};
                localPaths[local] = path;
                module.emplace(local->name.value, Declaration{"variable", local->location, /* isType= */ false, std::move(path)});
            }
        }
    }

    void checkBody(AstStatClass* cls)
    {
        Declarations body;
        for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
        {
            if (AstStatClass* inner = nested.classDecl)
                body[inner->memberName()] = {inner->kindName(), inner->memberNameLocation.value_or(inner->name->location), /* isType= */ true};
            else if (AstStatTypeAlias* alias = nested.typeAlias)
                body.emplace(alias->name.value, Declaration{"type", alias->nameLocation, /* isType= */ true});
        }

        for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
        {
            const char* name = nested.classDecl ? nested.classDecl->memberName() : nested.typeAlias ? nested.typeAlias->name.value : nullptr;
            if (!name)
                continue;

            const Declaration& declaration = body.at(name);
            for (auto outer = visible.rbegin(); outer != visible.rend(); ++outer)
            {
                auto hidden = outer->find(name);
                if (hidden == outer->end() || (!nested.classDecl && !hidden->second.isType))
                    continue;

                bool holdsNested = nested.classDecl && hidden->second.valuePath == nested.classDecl->name->name.value;
                if (holdsNested)
                    continue;

                emitWarning(
                    context,
                    LintWarning::Code_NestedShadow,
                    declaration.location,
                    "In '%s', the nested %s '%s' shadows the %s declared at line %d",
                    cls->declaredName(),
                    declaration.kind,
                    name,
                    hidden->second.kind,
                    hidden->second.location.begin.line + 1
                );
                break;
            }
        }

        visible.push_back(std::move(body));
        for (const AstClassNestedDeclaration& nested : cls->nestedDeclarations)
        {
            if (nested.classDecl)
                checkBody(nested.classDecl);
        }
        visible.pop_back();
    }
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether `node` declares a name that a pattern can't bind, like
// the one in `case string`. The parser reported it and declares it with no value.
static bool declaresReportedCaseName(AstNode* node)
{
    AstStatLocal* declaration = node->as<AstStatLocal>();
    return declaration && declaration->vars.size == 1 && declaration->vars.data[0]->isCaseBinding && declaration->values.size == 1 &&
           declaration->values.data[0]->is<AstExprError>();
}

class LintLocalHygiene : AstVisitor
{
public:
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case` arm's name is declared by a clause the arm
    // makes, which this lint checks like any other local
    bool visitsPatternClauses() const override
    {
        return true;
    }

    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintLocalHygiene pass;
        pass.context = &context;
        pass.functions.push_back(context.root->location);

        for (auto& global : context.builtinGlobals)
            pass.globals[global.first].builtin = true;

        context.root->visit(&pass);

        pass.report();
    }

private:
    LintContext* context;

    struct Local
    {
        AstNode* defined = nullptr;
        std::optional<Location> function;
        bool import;
        bool used;
        bool softUsed;
        bool arg;
        // Luwu: "Parameter" for a named local function's parameter, reported when it's never read (a callback often has
        // to take ones it ignores, so only these)
        const char* unusedKind = nullptr;
        // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): a comprehension's `it`, where it's first read
        std::optional<Location> firstUse;
    };

    struct Global
    {
        bool used;
        bool builtin;
        // Luwu: written somewhere in this module; one that is only read and isn't builtin is an unknown global
        bool assigned = false;
        AstExprGlobal* firstRef;
    };

    DenseHashMap<AstLocal*, Local> locals;
    std::vector<AstStatForIn*> forInLoops;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): see collectTestedNames
    DenseHashSet<AstLocal*> testedNames{nullptr};
    DenseHashSet<AstLocal*> bareKeys{nullptr};
    DenseHashMap<AstName, AstLocal*> imports;
    // Luwu Destructuring (rfcs/destructuring.md): locals read from a field, `local Cat = animals.Cat`, which bring a
    // class's type along when the field is one
    DenseHashMap<AstName, AstLocal*> fieldLocals;
    DenseHashMap<AstName, Global> globals;
    DenseHashMap<AstName, AstStatClass*> classes;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `none` in a pattern, which is the primitive whatever a
    // local named `none` holds
    std::vector<AstExprGlobal*> nonePatterns;
    // Luwu ok operators: the name in `x ? case bad then v`, a match whose one arm takes every value
    DenseHashMap<AstLocal*, AstExprMatch*> okArmBindings{nullptr};

    // Luwu structured runtime errors: a `todo()` call stands for code still to write, which may read the bindings in
    // scope there. A binding the call can see isn't reported as unused.
    struct TodoCall
    {
        Position position;
        // the body of the function the call is in, or the module's root
        Location function;
    };

    // Luwu structured runtime errors: where a binding can be read, for the `todo()` calls that can see it
    struct BindingScope
    {
        Location scope;
        // the body of the function the binding is declared in, or the module's root
        Location function;
    };

    std::vector<TodoCall> todoCalls;
    DenseHashMap<AstLocal*, BindingScope> bindingScopes{nullptr};

    // The blocks and function bodies around the node being visited, innermost last. The visitor has no exit hook, so
    // each visit pops the ones that ended before its node.
    std::vector<Location> blocks;
    std::vector<Location> functions;

    LintLocalHygiene()
        : locals(NULL)
        , imports(AstName())
        , fieldLocals(AstName())
        , globals(AstName())
        , classes(AstName())
    {
    }

    void report()
    {
        reportUnusedLoopVariables();
        reportNonePatterns();

        for (auto& l : locals)
        {
            // Luwu: a local the parser declared in place of a missing name (`local` with nothing after it). Upstream
            // reports it as "Variable '%error-id%' is never used", on the untouched next line.
            if (l.first->name == kParseNameError)
                continue;

            if (l.second.defined && declaresReportedCaseName(l.second.defined))
                continue;

            // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case` name over another binding was meant as a
            // test, which says more than the binding being unused or shadowing
            if (l.first->isCaseBinding && !l.first->hasPatternKeyword && reportCaseBindingShadow(l.first))
                continue;

            if (l.first->isComprehensionTable)
            {
                reportComprehensionTableShadow(l.first, l.second);
                continue;
            }

            // Luwu Destructuring (rfcs/destructuring.md): a `.{ * }` declares a hidden local that nothing can read
            if (l.first->name == kDestructuredLocalName)
                continue;

            bool shadowsClass = l.second.defined && (reportClassShadow(l.first) || reportLuwuClassShadow(l.first));

            // Luwu: a parameter's name is checked even when the body never reads it
            bool checksShadow = l.second.used || l.second.arg;
            if (checksShadow && !shadowsClass)
                reportUsedLocal(l.first, l.second);

            if (l.second.used)
                continue;

            if (l.second.defined)
                reportUnusedLocal(l.first, l.second);
            else if (reportsUnusedParameter(l.first, l.second))
                // Luwu: `recurse(tab)` iterating an upvalue instead of `tab`: a name written and then not the one used
                emitWarning(
                    *context,
                    LintWarning::Code_LocalUnused,
                    l.first->location,
                    "%s '%s' is never used; prefix with '_' to silence",
                    l.second.unusedKind,
                    l.first->name.value
                );
        }
    }

    bool reportsUnusedParameter(AstLocal* local, const Local& info) const
    {
        bool silenced = local->name.value[0] == '_' || seenByTodo(local);
        return info.unusedKind && !silenced;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x is none` in a module that declares a local named
    // `none`. The pattern checks for the primitive like `x is string` does, which a reader could take for the local.
    void reportNonePatterns()
    {
        AstLocal* declared = nullptr;
        for (auto& l : locals)
        {
            bool earlier = !declared || l.first->location.begin < declared->location.begin;
            bool reported = l.second.defined && declaresReportedCaseName(l.second.defined);
            if (l.first->name == "none" && earlier && !reported)
                declared = l.first;
        }

        if (!declared)
            return;

        for (AstExprGlobal* none : nonePatterns)
            emitWarning(
                *context,
                LintWarning::Code_LocalShadow,
                none->location,
                "'none' in a pattern always checks against the 'none' primitive, not the local declared at line %d",
                declared->location.begin.line + 1
            );
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `case limit` where `limit` is a global this module
    // assigns. BuiltinShadow reports a builtin. The parser reports a local, a class, a trait, and a builtin tag.
    bool reportCaseBindingShadow(AstLocal* local)
    {
        const char* name = local->name.value;
        Global* global = globals.find(local->name);
        if (!global || global->builtin || !global->assigned)
            return global && global->builtin;

        emitWarning(
            *context,
            LintWarning::Code_LocalShadow,
            local->location,
            "Did you mean 'case is %s'? A name after 'case' binds the value, and '%s' is already a global",
            name,
            name
        );
        return true;
    }

    // Luwu Classes (rfcs/classes): a class at the top level is a global that hoists, and its binding is
    // const, so a `local` or `local function` with a class's name anywhere in its module (before or
    // after the class, at any depth) hides the class from the code that follows it.
    bool reportClassShadow(AstLocal* local)
    {
        AstStatClass** cls = classes.find(local->name);
        if (!cls)
            return false;

        emitWarning(
            *context,
            LintWarning::Code_LocalShadow,
            local->location,
            "Variable '%s' shadows %s '%s' declared at line %d",
            local->name.value,
            (*cls)->isTrait ? "trait" : "class",
            (*cls)->name->name.value,
            (*cls)->name->location.begin.line + 1
        );
        return true;
    }

    // Luwu: a `for ... in` loop that reads none of its variables, though it named one (`for _, m in {msg, ...}` with the
    // body using `msg`). An unused key or index alone is routine (`for i, v in ipairs(t)`), so only the last named one
    // is reported, and only when nothing the loop gives is used.
    void reportUnusedLoopVariables()
    {
        for (AstStatForIn* loop : forInLoops)
        {
            AstLocal* named = nullptr;
            bool anyUsed = false;
            for (AstLocal* var : loop->vars)
            {
                const Local* info = locals.find(var);
                anyUsed = anyUsed || (info && info->used);
                if (var->name.value[0] != '_')
                    named = var;
            }
            bool unfinished = named && seenByTodo(named);
            if (named && !anyUsed && !unfinished)
                emitWarning(
                    *context,
                    LintWarning::Code_LocalUnused,
                    named->location,
                    "Loop variable '%s' is never used; prefix with '_' to silence",
                    named->name.value
                );
        }
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the binding `local` hides, past the `it`s of
    // comprehensions around it, which nothing declares
    static AstLocal* declaredShadow(AstLocal* local)
    {
        AstLocal* shadow = local->shadow;
        while (shadow && shadow->isComprehensionTable)
            shadow = shadow->shadow;
        return shadow;
    }

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): reading a comprehension's `it` where a
    // binding named `it` is in scope around the comprehension. Reported at the first read, since an `it` that is never
    // read hides nothing.
    void reportComprehensionTableShadow(AstLocal* table, const Local& info)
    {
        AstLocal* shadow = declaredShadow(table);
        if (!shadow || !info.firstUse)
            return;

        std::string message = format(
            "This table comprehension implicitly defines a const 'it' binding that shadows %s 'it' on line %d",
            shadow->isConst ? "const" : "local",
            shadow->location.begin.line + 1
        );
        emitWarningWithNote(
            *context,
            LintWarning::Code_LocalShadow,
            *info.firstUse,
            std::move(message),
            table->location,
            "'it' is the table this comprehension builds"
        );
    }

    // Luwu try expressions: the builtin classes and `None` read like a program's own classes, so a local hiding one is
    // reported like a local hiding a class. A `.luau` file doesn't have them.
    bool reportLuwuClassShadow(AstLocal* local)
    {
        const AstName name = local->name;
        bool isLuwuClass = name == "Some" || name == "Ok" || name == "Err" || name == "Error" || name == "None" || name == "Option" ||
                           name == "Result";
        bool inLuwu = !context->module || context->module->language == Language::Luwu;
        const Global* global = globals.find(name);
        if (!isLuwuClass || !inLuwu || !global || !global->builtin)
            return false;

        emitWarning(*context, LintWarning::Code_LocalShadow, local->location, "Variable '%s' shadows the builtin '%s'", name.value, name.value);
        return true;
    }

    void reportUsedLocal(AstLocal* local, const Local& info)
    {
        // Luwu Destructuring (rfcs/destructuring.md): a `_` is only used through its pattern (`for _, _.{x} in t`), and
        // PlaceholderRead reports any other read
        if (local->name == context->placeholder)
            return;

        // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): a comprehension's `it` that a loop variable
        // hides can't be read, so the shadow that matters is the binding around the comprehension
        AstLocal* shadow = declaredShadow(local);

        if (shadow)
        {
            // LintDuplicateFunctions will catch this.
            Local* shadowLocal = locals.find(shadow);
            if (context->options.isEnabled(LintWarning::Code_DuplicateFunction) && info.function && shadowLocal && shadowLocal->function)
                return;

            // LintDuplicateLocal will catch this.
            if (context->options.isEnabled(LintWarning::Code_DuplicateLocal) && shadowLocal && shadowLocal->defined == info.defined)
                return;

            // don't warn on inter-function shadowing since it is much more fragile wrt refactoring
            bool sameFunction = shadow->functionDepth == local->functionDepth;
            // Luwu: a parameter is reported across functions too, unlike upstream. Inside the function the outer name
            // can't be reached, and a constructor parameter named after the root of its class's `implements a.T` entry
            // means two things in one header. `self` and names starting with `_` aren't reported.
            bool parameterHides = info.arg && local->name != "self" && local->name.value[0] != '_';
            if (sameFunction || parameterHides)
                emitWarning(
                    *context,
                    LintWarning::Code_LocalShadow,
                    local->location,
                    "%s '%s' shadows previous declaration at line %d",
                    info.arg ? "Parameter" : "Variable",
                    local->name.value,
                    shadow->location.begin.line + 1
                );
        }
        else if (Global* global = globals.find(local->name))
        {
            if (global->builtin)
                ; // there are many builtins with common names like 'table'; some of them are deprecated as well
            else if (!global->assigned)
                ; // Luwu: using it is an unknown global, already a type error; repeating it at every same-named local is noise
            else if (global->firstRef)
            {
                emitWarning(
                    *context,
                    LintWarning::Code_LocalShadow,
                    local->location,
                    "Variable '%s' shadows a global variable used at line %d",
                    local->name.value,
                    global->firstRef->location.begin.line + 1
                );
            }
            else
            {
                emitWarning(*context, LintWarning::Code_LocalShadow, local->location, "Variable '%s' shadows a global variable", local->name.value);
            }
        }
    }

    // Pops the scopes that don't enclose `node`, keeping the module's root
    static void leaveScopesBefore(std::vector<Location>& scopes, const Location& node)
    {
        while (scopes.size() > 1 && !scopes.back().encloses(node))
            scopes.pop_back();
    }

    // The innermost block around `node` and the function it's in
    BindingScope scopeAround(const Location& node)
    {
        leaveScopesBefore(blocks, node);
        leaveScopesBefore(functions, node);
        LUAU_ASSERT(!blocks.empty() && !functions.empty());

        return BindingScope{blocks.back(), functions.back()};
    }

    // A `todo()` call after `local`, in its scope and in the same function. A call inside a nested function doesn't
    // count: that function is the unfinished one.
    bool seenByTodo(AstLocal* local) const
    {
        const BindingScope* binding = bindingScopes.find(local);
        if (!binding)
            return false;

        for (const TodoCall& call : todoCalls)
        {
            bool sameFunction = call.function == binding->function;
            bool inScope = binding->scope.contains(call.position) && local->location.end <= call.position;
            if (sameFunction && inScope)
                return true;
        }

        return false;
    }

    void reportUnusedLocal(AstLocal* local, const Local& info)
    {
        // Luwu: a name in parentheses is one the parser made, like an unnamed `match` subject's, which code can't use
        if (local->name.value[0] == '_' || local->name.value[0] == '(')
            return;

        if (seenByTodo(local))
            return;

        // Luwu: an exported local is used by the modules that require it. Upstream reports it as unused.
        if (local->isExported)
            return;

        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `{ kind is "Join" }` has to name the key it tests
        if (testedNames.contains(local))
            return;

        if (info.function)
            if (info.softUsed)
                emitWarning(
                    *context,
                    LintWarning::Code_FunctionUnused,
                    local->location,
                    "Function '%s' is never used outside its own body; prefix with '_' to silence",
                    local->name.value
                );
            else
                emitWarning(
                    *context,
                    LintWarning::Code_FunctionUnused,
                    local->location,
                    "Function '%s' is never used; prefix with '_' to silence",
                    local->name.value
                );
        else if (info.import)
        {
            emitWarning(*context, LintWarning::Code_ImportUnused, local->location, "Import '%s' is never used; prefix with '_' to silence", local->name.value);
        }
        else if (AstExprMatch** okMatch = okArmBindings.find(local))
        {
            reportUnusedOkArmBinding(local, *okMatch);
        }
        else if (bareKeys.contains(local))
        {
            emitWarning(
                *context,
                LintWarning::Code_LocalUnused,
                local->location,
                "Variable '%s' is never used; write '%s as _' to test the key without binding it",
                local->name.value,
                local->name.value
            );
        }
        else
        {
            emitWarning(*context, LintWarning::Code_LocalUnused, local->location, "Variable '%s' is never used; prefix with '_' to silence", local->name.value);
        }

    }

    // Luwu ok operators: `x ? case bad then v` that never reads `bad` is `x ? v`. A Result's Ok passes through `?` as it
    // is, which `x:ok() ? v` doesn't.
    void reportUnusedOkArmBinding(AstLocal* local, AstExprMatch* match)
    {
        // A suggestion longer than this names the parts instead of quoting them
        constexpr size_t kMaxSuggestionLength = 80;

        const AstMatchArm& arm = match->arms.data[0];
        std::string subject = toString(match->subject.value);
        std::string value = toString(arm.value);
        bool quote = subject.size() + value.size() + 3 <= kMaxSuggestionLength;
        std::string rewrite = quote ? subject + " ? " + value : "x ? <value>";
        std::string unwrap = quote ? subject + ":ok() ? " + value : "x:ok() ? <value>";

        if (isResult(match->subject.value))
            emitWarning(
                *context,
                LintWarning::Code_LocalUnused,
                local->location,
                "Write '%s': the arm never uses '%s'. '?' gives an Ok unchanged; use '%s' to get its value",
                rewrite.c_str(),
                local->name.value,
                unwrap.c_str()
            );
        else
            emitWarning(
                *context,
                LintWarning::Code_LocalUnused,
                local->location,
                "Write '%s': the arm never uses '%s'",
                rewrite.c_str(),
                local->name.value
            );
    }

    // Luwu ok operators: whether `expr` is typed as a Result or Ok, whose ok values are wrapped
    bool isResult(AstExpr* expr)
    {
        std::optional<TypeId> ty = context->getType(expr);
        if (!ty)
            return false;

        auto holdsOk = [](TypeId option)
        {
            const ExternType* extern_ = get<ExternType>(follow(option));
            return extern_ && (extern_->name == "Ok" || extern_->name == "Result");
        };

        if (const UnionType* options = get<UnionType>(follow(*ty)))
            return std::any_of(options->options.begin(), options->options.end(), holdsOk);
        return holdsOk(*ty);
    }

    bool isRequireCall(AstExpr* expr)
    {
        AstExprCall* call = expr->as<AstExprCall>();
        if (!call)
            return false;

        AstExprGlobal* glob = call->func->as<AstExprGlobal>();
        if (!glob)
            return false;

        return glob->name == "require";
    }

    bool visit(AstStatAssign* node) override
    {
        for (AstExpr* var : node->vars)
        {
            if (AstExprGlobal* global = var->as<AstExprGlobal>())
                globals[global->name].assigned = true;

            // We don't visit locals here because it's a local *write*, and visit(AstExprLocal*) assumes it's a local *read*
            if (!var->is<AstExprLocal>())
                var->visit(this);
        }

        for (AstExpr* value : node->values)
            value->visit(this);

        return false;
    }

    // Luwu: `function name() end` writes the global `name`
    bool visit(AstStatFunction* node) override
    {
        if (AstExprGlobal* global = node->name->as<AstExprGlobal>())
            globals[global->name].assigned = true;

        return true;
    }

    bool visit(AstStatBlock* node) override
    {
        leaveScopesBefore(blocks, node->location);
        blocks.push_back(node->location);

        return true;
    }

    bool visit(AstExprCall* node) override
    {
        if (isGlobalCall(node, "todo"))
        {
            leaveScopesBefore(functions, node->location);
            todoCalls.push_back(TodoCall{node->location.begin, functions.back()});
        }

        return true;
    }

    bool visit(AstStatLocal* node) override
    {
        BindingScope scope = scopeAround(node->location);
        for (AstLocal* var : node->vars)
            bindingScopes[var] = scope;

        if (node->vars.size == 1 && node->values.size == 1)
        {
            Local& l = locals[node->vars.data[0]];

            l.defined = node;
            l.import = isRequireCall(node->values.data[0]);

            if (l.import)
                imports[node->vars.data[0]->name] = node->vars.data[0];
            else if (node->values.data[0]->is<AstExprIndexName>())
                fieldLocals[node->vars.data[0]->name] = node->vars.data[0];
        }
        else
        {
            for (size_t i = 0; i < node->vars.size; ++i)
            {
                Local& l = locals[node->vars.data[i]];

                l.defined = node;
            }
        }

        return true;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        bindingScopes[node->name] = scopeAround(node->location);

        Local& l = locals[node->name];

        l.defined = node;
        l.function.emplace(node->location);

        // Luwu structured runtime errors: a parameter is seen by the `todo()` calls in the function's body
        Location body = node->func->body->location;
        for (AstLocal* arg : node->func->args)
        {
            locals[arg].unusedKind = "Parameter";
            bindingScopes[arg] = BindingScope{body, body};
        }

        return true;
    }

    // Luwu: `for ... in` loops whose named variables might all go unread (reported in report())
    bool visit(AstStatForIn* node) override
    {
        forInLoops.push_back(node);

        // Luwu structured runtime errors: a loop variable is seen by the `todo()` calls in the loop's body
        BindingScope scope = scopeAround(node->location);
        scope.scope = node->body->location;
        for (AstLocal* var : node->vars)
            bindingScopes[var] = scope;

        return true;
    }

    bool visit(AstStatClass* node) override
    {
        // AstLocal::shadow covers hiding the local that a class in a block binds
        if (!node->bindsLocal())
            classes[node->name->name] = node;

        // Luwu Classes (rfcs/classes): a primary constructor's parameters are parameters of every function it builds
        if (node->primaryConstructor)
        {
            for (AstLocal* param : node->primaryConstructor->args)
                locals[param].arg = true;
        }

        return true;
    }

    bool visit(AstExprLocal* node) override
    {
        Local& l = locals[node->local];

        if (l.function && l.function.value().contains(node->location.begin))
            l.softUsed = true;
        else
            l.used = true;

        bool firstRead = !l.firstUse || node->location.begin < l.firstUse->begin;
        if (node->local->isComprehensionTable && firstRead)
            l.firstUse = node->location;

        return true;
    }

    bool visit(AstExprMatch* node) override
    {
        bool oneCatchAll = node->okPosition && node->arms.size == 1 && node->arms.data[0].catchAll && node->arms.data[0].binding;
        if (oneCatchAll)
            okArmBindings[node->arms.data[0].binding] = node;
        return true;
    }

    bool visit(AstExprMatchPattern* node) override
    {
        for (const AstPatternAlternative& alternative : node->alternatives)
        {
            bool isValue = alternative.kind == AstPatternAlternative::Value && alternative.operand;
            AstExprGlobal* global = isValue ? alternative.operand->as<AstExprGlobal>() : nullptr;
            if (global && global->name == "none")
                nonePatterns.push_back(global);
        }

        std::vector<AstLocal*> tested;
        for (const AstPatternAlternative& alternative : node->alternatives)
        {
            if (alternative.fields)
                collectTestedNames(*alternative.fields, alternative.kind == AstPatternAlternative::Table, tested);
        }
        for (AstLocal* local : tested)
            testedNames.insert(local);

        // the clauses declare the names of several alternatives, each once for the whole pattern
        for (AstLocal* bound : node->bound)
        {
            bool isTested = std::any_of(
                tested.begin(),
                tested.end(),
                [&](AstLocal* local)
                {
                    return local->name == bound->name;
                }
            );
            if (isTested)
                testedNames.insert(bound);
        }
        return true;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the names in `pattern` that have a test
    // (`kind is "Join"`), at any depth. A table pattern's bare key (`{ player }`) goes to bareKeys instead.
    void collectTestedNames(const AstDestructurePattern& pattern, bool isTable, std::vector<AstLocal*>& tested)
    {
        for (const AstDestructureField& field : pattern.fields)
        {
            const AstDestructurePattern& target = field.target;
            bool isBareKey = isTable && target.test && target.test->implicit;
            if (isBareKey && target.local && !field.asLocation)
                bareKeys.insert(target.local);
            else if (target.test && !isBareKey && target.local)
                tested.push_back(target.local);

            collectTestedNames(target, /* isTable= */ false, tested);
            if (!target.test)
                continue;

            for (const AstPatternAlternative& alternative : target.test->alternatives)
            {
                if (alternative.fields)
                    collectTestedNames(*alternative.fields, alternative.kind == AstPatternAlternative::Table, tested);
            }
        }
    }

    bool visit(AstExprGlobal* node) override
    {
        Global& global = globals[node->name];

        global.used = true;
        if (!global.firstRef)
            global.firstRef = node;

        return true;
    }

    bool visit(AstType*) override
    {
        return true;
    }

    bool visit(AstTypePack* node) override
    {
        return true;
    }

    bool visit(AstTypeReference* node) override
    {
        // Luwu Destructuring (rfcs/destructuring.md): `c: Cat` uses a `Cat` holding a class, which is also its type
        if (!node->prefix)
        {
            if (AstLocal** fieldLocal = fieldLocals.find(node->name))
                locals[*fieldLocal].used = true;

            return true;
        }

        if (AstLocal* import = findModuleLocal(imports, *node->prefix))
        {
            Local& local = locals[import];
            LUAU_ASSERT(local.import);
            local.used = true;
        }
        // Luwu Destructuring (rfcs/destructuring.md): `m.Age` uses a `const m = hub.t` holding a module
        else if (AstLocal* fieldLocal = findModuleLocal(fieldLocals, *node->prefix))
            locals[fieldLocal].used = true;

        return true;
    }

    // Luwu Destructuring (rfcs/destructuring.md): the local a type's prefix reads from. A path to a module another one
    // exports (`type .{Age} = hub.t`) reads from the local it starts with.
    static AstLocal* findModuleLocal(const DenseHashMap<AstName, AstLocal*>& byName, AstName prefix)
    {
        const char* dot = strchr(prefix.value, '.');
        if (!dot)
        {
            AstLocal* const* found = byName.find(prefix);
            return found ? *found : nullptr;
        }

        size_t length = size_t(dot - prefix.value);
        for (const auto& [name, local] : byName)
        {
            if (strncmp(name.value, prefix.value, length) == 0 && name.value[length] == '\0')
                return local;
        }

        return nullptr;
    }

    bool visit(AstExprFunction* node) override
    {
        leaveScopesBefore(functions, node->location);
        functions.push_back(node->body->location);

        if (node->self)
            locals[node->self].arg = true;

        for (size_t i = 0; i < node->args.size; ++i)
            locals[node->args.data[i]].arg = true;

        return true;
    }
};

class LintUnusedFunction : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintUnusedFunction pass;
        pass.context = &context;

        context.root->visit(&pass);

        pass.report();
    }

private:
    LintContext* context;

    struct Global
    {
        Location location;
        std::optional<Location> function;
        bool softUsed;
        bool used;
    };

    DenseHashMap<AstName, Global> globals;

    LintUnusedFunction()
        : globals(AstName())
    {
    }

    void report()
    {
        for (auto& g : globals)
        {
            if (!g.second.function || g.second.used || g.first.value[0] == '_')
                continue;
            if (g.second.softUsed)
                emitWarning(
                    *context,
                    LintWarning::Code_FunctionUnused,
                    g.second.location,
                    "Function '%s' is never used outside its own body; prefix with '_' to silence",
                    g.first.value
                );
            else
                emitWarning(
                    *context,
                    LintWarning::Code_FunctionUnused,
                    g.second.location,
                    "Function '%s' is never used; prefix with '_' to silence",
                    g.first.value
                );
        }
    }

    bool visit(AstStatFunction* node) override
    {
        AstExprGlobal* expr = node->name->as<AstExprGlobal>();
        if (expr) {
            Global& g = globals[expr->name];

            g.function.emplace(node->location);
            g.location = expr->location;

            node->func->visit(this);

            return false;
        }

        return true;
    }

    bool visit(AstExprGlobal* node) override
    {
        Global& g = globals[node->name];

        if (g.function && g.function.value().contains(node->location.begin))
            g.softUsed = true;
        else
            g.used = true;

        return true;
    }
};

class LintUnreachableCode : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintUnreachableCode pass;
        pass.context = &context;

        pass.analyze(context.root);
        context.root->visit(&pass);
    }

private:
    LintContext* context;
    // Luwu: analyzing only for the status, without warnings (see leaveStatus)
    bool silent = false;
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the block of the `do` expression being analyzed
    const AstStatBlock* doExprBody = nullptr;

    // Note: this enum is order-sensitive!
    // The order is in the "severity" of the termination and affects merging of status codes from different branches
    // For example, if one branch breaks and one returns, the merged result is "break"
    enum Status
    {
        Unknown,
        Continue,
        Break,
        Give,
        Return,
        // Luwu never-returning calls: a call to a function declared to return `never`, other than `error` and `assert`
        NeverReturns,
        Error,
    };

    const char* getReason(Status status)
    {
        switch (status)
        {
        case Continue:
            return "always continues";

        case Break:
            return "always breaks";

        case Give:
            return "always gives";

        case Return:
            return "always returns";

        case NeverReturns:
            return "never returns";

        case Error:
            return "always errors";

        default:
            return "unknown";
        }
    }

    Status analyze(AstStat* node)
    {
        if (AstStatBlock* stat = node->as<AstStatBlock>())
        {
            for (size_t i = 0; i < stat->body.size; ++i)
            {
                AstStat* si = stat->body.data[i];
                Status step = analyze(si);

                if (step != Unknown)
                {
                    if (i + 1 == stat->body.size)
                        return step;

                    AstStat* next = stat->body.data[i + 1];

                    // silence the warning for common pattern of Error (coming from error()) + Return
                    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): or + Give, which a `do` expression's block needs last
                    // Luwu never-returning calls: a call that never returns followed by `return` is silenced the same way.
                    bool leavesAfterError = next->is<AstStatReturn>() || next->is<AstStatGive>();
                    bool neverReturningCall = step == Error || step == NeverReturns;
                    if (neverReturningCall && si->is<AstStatExpr>() && leavesAfterError && i + 2 == stat->body.size)
                        return step;

                    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a `do` expression's block must end in a statement like
                    // `give`, so one written only for that after a statement that always leaves gets a way to drop it
                    bool leaves = next->is<AstStatGive>() || next->is<AstStatReturn>() || next->is<AstStatBreak>() || next->is<AstStatContinue>();
                    bool endsDoExpr = stat == doExprBody && leaves && i + 2 == stat->body.size;
                    const char* advice = endsDoExpr ? doExprEndingAdvice(si) : nullptr;

                    if (silent)
                        return step;

                    if (advice)
                        emitWarning(
                            *context,
                            LintWarning::Code_UnreachableCode,
                            next->location,
                            "Unreachable code (previous statement %s). %s",
                            getReason(step),
                            advice
                        );
                    else
                        emitWarning(
                            *context,
                            LintWarning::Code_UnreachableCode,
                            next->location,
                            "Unreachable code (previous statement %s)",
                            getReason(step)
                        );
                    return step;
                }
            }

            return Unknown;
        }
        else if (const AstExprDo* leaving = findDoEndingStatement(node))
        {
            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `print(do return "x")` returns before the call; the `do`'s block
            // says how it leaves (a return or an error)
            return leaveStatus(leaving);
        }
        else if (AstStatIf* stat = node->as<AstStatIf>())
        {
            Status ifs = Unknown;

            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `if a and (do return x) then` can't enter the branch
            if (const AstExprDo* blocking = findDoBlockingThenBranch(stat))
            {
                ifs = leaveStatus(blocking);
                if (!silent && stat->thenbody->body.size != 0)
                    emitWarning(
                        *context,
                        LintWarning::Code_UnreachableCode,
                        stat->thenbody->body.data[0]->location,
                        "Unreachable code (the 'do' in this condition %s)",
                        getReason(ifs)
                    );
            }
            else
                ifs = analyze(stat->thenbody);

            Status elses = stat->elsebody ? analyze(stat->elsebody) : Unknown;

            return std::min(ifs, elses);
        }
        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): merged like an `if` chain's branches. With no arm
        // that matches every value, a value can skip them all.
        else if (AstStatMatch* stat = node->as<AstStatMatch>())
        {
            Status arms = Error;
            for (const AstMatchArm& arm : stat->arms)
                arms = std::min(arms, analyze(arm.body));

            return matchesEveryValue(stat->subject, stat->arms) ? arms : Unknown;
        }
        else if (AstStatWhile* stat = node->as<AstStatWhile>())
        {
            analyze(stat->body);

            return Unknown;
        }
        else if (AstStatRepeat* stat = node->as<AstStatRepeat>())
        {
            analyze(stat->body);

            return Unknown;
        }
        else if (node->is<AstStatBreak>())
        {
            return Break;
        }
        else if (node->is<AstStatContinue>())
        {
            return Continue;
        }
        else if (AstStatReturn* stat = node->as<AstStatReturn>())
        {
            if (!silent)
                checkReturnOfReturns(stat);

            return Return;
        }
        else if (node->is<AstStatGive>())
        {
            return Give;
        }
        else if (AstStatExpr* stat = node->as<AstStatExpr>())
        {
            if (AstExprCall* call = stat->expr->as<AstExprCall>())
            {
                if (doesCallError(call))
                    return Error;
                if (callNeverReturns(call, context->neverReturningCalls()))
                    return NeverReturns;
            }

            return guardLeaveStatus(stat->expr);
        }
        else if (AstStatFor* stat = node->as<AstStatFor>())
        {
            analyze(stat->body);

            return Unknown;
        }
        else if (AstStatForIn* stat = node->as<AstStatForIn>())
        {
            analyze(stat->body);

            return Unknown;
        }
        else
        {
            return Unknown;
        }
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): how to end a `do` expression's block with `stat`, which always leaves,
    // instead of with an unreachable statement after it. Null when there's no rewrite to suggest.
    static const char* doExprEndingAdvice(AstStat* stat)
    {
        if (stat->is<AstStatBlock>())
            return "Remove the 'do' and 'end' around the block above and delete this line";

        // the chain's final `else`, after any `elseif`s
        AstStatIf* branch = stat->as<AstStatIf>();
        while (branch && branch->elsebody && branch->elsebody->is<AstStatIf>())
            branch = branch->elsebody->as<AstStatIf>();

        if (branch && branch->elsebody)
            return "Move the 'else' branch's statements after its 'end' in place of this line";

        return nullptr;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): adds to `returns` the `return` of each branch of `expr`
    // (`then return v`, `else return v`), through the arms of a `match` and the branches of an if-else expression. False
    // when a branch doesn't return.
    static bool collectBranchReturns(AstExpr* expr, std::vector<AstStatReturn*>& returns)
    {
        expr = withoutGroups(expr);
        if (AstExprIfElse* ifElse = expr->as<AstExprIfElse>())
            return collectBranchReturns(ifElse->trueExpr, returns) && collectBranchReturns(ifElse->falseExpr, returns);

        if (AstExprMatch* match = expr->as<AstExprMatch>())
        {
            // Luwu ok operators: an ok value skips the arms of `x ? case ...`
            if (match->okPosition)
                return false;

            for (const AstMatchArm& arm : match->arms)
            {
                if (!collectBranchReturns(arm.value, returns))
                    return false;
            }
            return true;
        }

        AstExprDo* leave = asLeave(expr);
        AstStatReturn* ret = leave && leave->body->body.size == 1 ? leave->body->body.data[0]->as<AstStatReturn>() : nullptr;
        if (!ret)
            return false;
        returns.push_back(ret);
        return true;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `return match x case 1 then return a ...`, where every
    // branch returns, so the `return`s in the branches can go
    void checkReturnOfReturns(AstStatReturn* stat)
    {
        if (stat->list.size != 1)
            return;

        AstExpr* value = withoutGroups(stat->list.data[0]);
        if (!value->is<AstExprMatch>() && !value->is<AstExprIfElse>())
            return;

        std::vector<AstStatReturn*> returns;
        if (!collectBranchReturns(value, returns))
            return;

        for (AstStatReturn* ret : returns)
        {
            const char* keyword = "return";
            Location location(ret->location.begin, Position{ret->location.begin.line, ret->location.begin.column + unsigned(strlen(keyword))});
            emitWarning(
                *context,
                LintWarning::Code_UnreachableCode,
                location,
                "These returns are unnecessary because of the 'return' on line %d",
                stat->location.begin.line + 1
            );
        }
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): how a `do` expression that never ends normally leaves: a break, a
    // continue, a return or an error. Its block is checked for unreachable code when it is visited, so this only reads
    // the status.
    Status leaveStatus(const AstExprDo* node)
    {
        bool outerSilent = silent;
        silent = true;
        Status status = analyze(node->body);
        silent = outerSilent;

        return status == Continue || status == Break ? status : std::max(status, Return);
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): how `x and continue or break` leaves whether `x` holds or not, merged
    // like an `if`'s branches (see Status). Unknown for a guard that can complete.
    Status guardLeaveStatus(AstExpr* expr)
    {
        AstExprBinary* left = asLeaveEitherWay(expr);
        if (!left)
            return Unknown;

        AstExprBinary* guard = expr->as<AstExprBinary>();
        return std::min(leaveStatus(asLeave(left->right)), leaveStatus(asLeave(guard->right)));
    }

    bool visit(AstExprFunction* node) override
    {
        analyze(node->body);

        return true;
    }

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): a `do` expression's block is checked like a function body
    bool visit(AstExprDo* node) override
    {
        const AstStatBlock* outerDoExprBody = doExprBody;
        doExprBody = node->body;
        analyze(node->body);
        doExprBody = outerDoExprBody;

        return true;
    }
};

class LintUnknownType : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintUnknownType pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    enum TypeKind
    {
        Kind_Unknown,
        Kind_Primitive, // primitive type supported by VM - boolean/userdata/etc. No differentiation between types of userdata.
        Kind_Vector,    // TODO: deprecated and not set, but read in 'visit'
        Kind_Userdata,  // custom userdata type
    };

    TypeKind getTypeKind(const std::string& name)
    {
        if (name == "nil" || name == "boolean" || name == "userdata" || name == "number" || name == "string" || name == "table" ||
            name == "function" || name == "thread" || name == "buffer" || name == "none")
            return Kind_Primitive;

        if (name == "vector")
            return Kind_Primitive;

        // Luwu: `type` answers "integer" for an integer, which `is integer` tests
        if (name == "integer")
            return Kind_Primitive;

        // Luwu Classes (rfcs/classes): `type` and `typeof` answer "class" and "object", and "trait" for a trait's value
        if (FFlag::LuwuClasses && (name == "class" || name == "object"))
            return Kind_Primitive;
        if (FFlag::LuwuClasses && FFlag::LuwuTraits && name == "trait")
            return Kind_Primitive;
        // Luwu Tags (rfcs/tags.md): `type` and `typeof` answer "tag" for a tag
        if (FFlag::LuwuClasses && FFlag::DebugLuwuTags && name == "tag")
            return Kind_Primitive;

        // Luwu builtin classes: `typeof` names an object of one after what it is ("bundle", "vec"), as it does userdata
        if (isBuiltinClassTypeofName(name))
            return Kind_Userdata;

        // Luwu Integers (rfcs/integers.md): `typeof` names an integer's mode ("u8"), as it does userdata
        if (integerLibraryEnabled() && integerModeNamed(name))
            return Kind_Userdata;

        if (std::optional<TypeFun> maybeTy = context->scope->lookupType(name))
            return Kind_Userdata;

        return Kind_Unknown;
    }

    void validateType(AstExprConstantString* expr, std::initializer_list<TypeKind> expected, const char* expectedString)
    {
        std::string name(expr->value.data, expr->value.size);
        TypeKind kind = getTypeKind(name);

        if (kind == Kind_Unknown)
        {
            emitWarning(*context, LintWarning::Code_UnknownType, expr->location, "Unknown type '%s'", name.c_str());
            return;
        }

        for (TypeKind ek : expected)
        {
            if (kind == ek)
                return;
        }

        emitWarning(*context, LintWarning::Code_UnknownType, expr->location, "Unknown type '%s' (expected %s)", name.c_str(), expectedString);
    }

    bool visit(AstExprBinary* node) override
    {
        if (node->op == AstExprBinary::CompareNe || node->op == AstExprBinary::CompareEq)
        {
            AstExpr* lhs = node->left;
            AstExpr* rhs = node->right;

            if (!rhs->is<AstExprConstantString>())
                std::swap(lhs, rhs);

            AstExprCall* call = lhs->as<AstExprCall>();
            AstExprConstantString* arg = rhs->as<AstExprConstantString>();

            if (call && arg)
            {
                AstExprGlobal* g = call->func->as<AstExprGlobal>();

                if (g && g->name == "type")
                {
                    validateType(arg, {Kind_Primitive, Kind_Vector}, "primitive type");
                }
                else if (g && g->name == "typeof")
                {
                    validateType(arg, {Kind_Primitive, Kind_Userdata}, "primitive or userdata type");
                }
            }
        }

        return true;
    }
};

class LintForRange : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintForRange pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    double getLoopEnd(double from, double to)
    {
        return from + floor(to - from);
    }

    static std::optional<double> constantNumber(AstExpr* expr)
    {
        if (AstExprConstantNumber* number = expr->as<AstExprConstantNumber>())
            return number->value;
        if (AstExprUnary* unary = expr->as<AstExprUnary>(); unary && unary->op == AstExprUnary::Op::Minus)
            if (AstExprConstantNumber* number = unary->expr->as<AstExprConstantNumber>())
                return -number->value;
        return std::nullopt;
    }

    static bool isLength(AstExpr* expr)
    {
        AstExprUnary* unary = expr->as<AstExprUnary>();
        return unary && unary->op == AstExprUnary::Op::Len;
    }

    // Luwu: a step whose sign points away from the end, so the loop never runs (`for i = 1, n, -1`). `#t` counts as at
    // least 1, which is when the loop would have anything to do.
    void checkStepDirection(AstStatFor* node)
    {
        std::optional<double> step = constantNumber(node->step);
        if (!step || *step == 0)
            return;

        std::optional<double> from = constantNumber(node->from);
        std::optional<double> to = constantNumber(node->to);

        bool upwards = (from && to && *from < *to) || (from && *from <= 1 && isLength(node->to));
        bool downwards = (from && to && *from > *to) || (to && *to <= 1 && isLength(node->from));

        Location rangeLocation(node->from->location, node->step->location);
        if (*step < 0 && upwards)
            emitWarning(
                *context,
                LintWarning::Code_ForRange,
                rangeLocation,
                "For loop counts down but ends above where it starts, so it never runs; did you mean to swap the bounds?"
            );
        else if (*step > 0 && downwards)
            emitWarning(
                *context,
                LintWarning::Code_ForRange,
                rangeLocation,
                "For loop counts up but ends below where it starts, so it never runs; did you mean to swap the bounds, or step by -1?"
            );
    }

    bool visit(AstStatFor* node) override
    {
        if (node->step)
            checkStepDirection(node);

        // note: we silence all warnings below if *any* step is specified, assuming that the user knows best
        if (!node->step)
        {
            AstExprConstantNumber* fc = node->from->as<AstExprConstantNumber>();
            AstExprUnary* fu = node->from->as<AstExprUnary>();
            AstExprConstantNumber* tc = node->to->as<AstExprConstantNumber>();
            AstExprUnary* tu = node->to->as<AstExprUnary>();

            Location rangeLocation(node->from->location, node->to->location);

            // for i=#t,1 do
            if (fu && fu->op == AstExprUnary::Op::Len && tc && tc->value == 1.0)
                emitWarning(
                    *context, LintWarning::Code_ForRange, rangeLocation, "For loop should iterate backwards; did you forget to specify -1 as step?"
                );
            // for i=8,1 do
            else if (fc && tc && fc->value > tc->value)
                emitWarning(
                    *context, LintWarning::Code_ForRange, rangeLocation, "For loop should iterate backwards; did you forget to specify -1 as step?"
                );
            // for i=1,8.75 do
            else if (fc && tc && getLoopEnd(fc->value, tc->value) != tc->value)
                emitWarning(
                    *context,
                    LintWarning::Code_ForRange,
                    rangeLocation,
                    "For loop ends at %g instead of %g; did you forget to specify step?",
                    getLoopEnd(fc->value, tc->value),
                    tc->value
                );
            // for i=0,#t do
            else if (fc && tu && fc->value == 0.0 && tu->op == AstExprUnary::Op::Len)
                emitWarning(*context, LintWarning::Code_ForRange, rangeLocation, "For loop starts at 0, but arrays start at 1");
            // for i=#t,0 do
            else if (fu && fu->op == AstExprUnary::Op::Len && tc && tc->value == 0.0)
                emitWarning(
                    *context,
                    LintWarning::Code_ForRange,
                    rangeLocation,
                    "For loop should iterate backwards; did you forget to specify -1 as step? Also consider changing 0 to 1 since arrays start at 1"
                );
        }

        return true;
    }
};

class LintUnbalancedAssignment : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintUnbalancedAssignment pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    void assign(size_t vars, const AstArray<AstExpr*>& values, const Location& location)
    {
        if (vars != values.size && values.size > 0)
        {
            AstExpr* last = values.data[values.size - 1];

            if (vars < values.size)
                emitWarning(
                    *context,
                    LintWarning::Code_UnbalancedAssignment,
                    location,
                    "Assigning %d values to %d variables leaves some values unused",
                    int(values.size),
                    int(vars)
                );
            else if (last->is<AstExprCall>() || last->is<AstExprVarargs>())
                ; // we don't know how many values the last expression returns
            else if (last->is<AstExprConstantNil>())
                ; // last expression is nil which explicitly silences the nil-init warning
            else
                emitWarning(
                    *context,
                    LintWarning::Code_UnbalancedAssignment,
                    location,
                    "Assigning %d values to %d variables initializes extra variables with nil; add 'nil' to value list to silence",
                    int(values.size),
                    int(vars)
                );
        }
    }

    bool visit(AstStatLocal* node) override
    {
        assign(node->vars.size, node->values, node->location);

        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        assign(node->vars.size, node->values, node->location);

        return true;
    }
};

class LintImplicitReturn : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintImplicitReturn pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    Location getEndLocation(const AstStat* node)
    {
        Location loc = node->location;

        if (node->is<AstStatExpr>() || node->is<AstStatAssign>() || node->is<AstStatLocal>())
            return loc;

        if (loc.begin.line == loc.end.line)
            return loc;

        // assume that we're in context of a statement that has an "end" block
        return Location(Position(loc.end.line, std::max(0, int(loc.end.column) - 3)), loc.end);
    }

    AstStatReturn* getValueReturn(AstStat* node)
    {
        struct Visitor : AstVisitor
        {
            AstStatReturn* result = nullptr;

            bool visit(AstExpr* node) override
            {
                (void)node;
                return false;
            }

            bool visit(AstStatReturn* node) override
            {
                if (!result && node->list.size > 0)
                    result = node;

                return false;
            }
        };

        Visitor visitor;
        node->visit(&visitor);
        return visitor.result;
    }

    bool visit(AstExprFunction* node) override
    {
        const AstStat* bodyf = getFallthrough(node->body, context->neverReturningCalls(), context->exhaustiveStatements());
        AstStat* vret = getValueReturn(node->body);

        if (bodyf && vret)
        {
            Location location = getEndLocation(bodyf);

            if (node->debugname.value)
                emitWarning(
                    *context,
                    LintWarning::Code_ImplicitReturn,
                    location,
                    "Function '%s' can implicitly return no values even though there's an explicit return at line %d; add explicit return to silence",
                    node->debugname.value,
                    vret->location.begin.line + 1
                );
            else
                emitWarning(
                    *context,
                    LintWarning::Code_ImplicitReturn,
                    location,
                    "Function can implicitly return no values even though there's an explicit return at line %d; add explicit return to silence",
                    vret->location.begin.line + 1
                );
        }

        return true;
    }
};

class LintFormatString : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintFormatString pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

    static void fuzz(const char* data, size_t size)
    {
        LintContext context;

        LintFormatString pass;
        pass.context = &context;

        pass.checkStringFormat(data, size);
        pass.checkStringPack(data, size, false);
        pass.checkStringMatch(data, size);
        pass.checkStringReplace(data, size, -1);
        pass.checkDateFormat(data, size);
    }

private:
    LintContext* context;

    static inline bool isAlpha(char ch)
    {
        // use or trick to convert to lower case and unsigned comparison to do range check
        return unsigned((ch | ' ') - 'a') < 26;
    }

    static inline bool isDigit(char ch)
    {
        // use unsigned comparison to do range check for performance
        return unsigned(ch - '0') < 10;
    }

    const char* checkStringFormat(const char* data, size_t size)
    {
        const char* flags = "-+ #0";
        const char* options = "cdiouxXeEfgGqs*";

        for (size_t i = 0; i < size; ++i)
        {
            if (data[i] == '%')
            {
                i++;

                // escaped % doesn't allow for flags/etc.
                if (i < size && data[i] == '%')
                    continue;

                // skip flags
                while (i < size && strchr(flags, data[i]))
                    i++;

                // skip width (up to two digits)
                if (i < size && isDigit(data[i]))
                    i++;
                if (i < size && isDigit(data[i]))
                    i++;

                // skip precision
                if (i < size && data[i] == '.')
                {
                    i++;

                    // up to two digits
                    if (i < size && isDigit(data[i]))
                        i++;
                    if (i < size && isDigit(data[i]))
                        i++;
                }

                if (i == size)
                    return "unfinished format specifier";

                if (!strchr(options, data[i]))
                    return "invalid format specifier: must be a string format specifier or %";
            }
        }

        return nullptr;
    }

    const char* checkStringPack(const char* data, size_t size, bool fixed)
    {
        const char* options = "<>=!bBhHlLjJTiIfdnczsxX ";
        const char* unsized = "<>=!zX ";

        for (size_t i = 0; i < size; ++i)
        {
            if (!strchr(options, data[i]))
                return "unexpected character; must be a pack specifier or space";

            if (data[i] == 'c' && (i + 1 == size || !isDigit(data[i + 1])))
                return "fixed-sized string format must specify the size";

            if (data[i] == 'X' && (i + 1 == size || strchr(unsized, data[i + 1])))
                return "X must be followed by a size specifier";

            if (fixed && (data[i] == 'z' || data[i] == 's'))
                return "pack specifier must be fixed-size";

            if ((data[i] == '!' || data[i] == 'i' || data[i] == 'I' || data[i] == 'c' || data[i] == 's') && i + 1 < size && isDigit(data[i + 1]))
            {
                bool isc = data[i] == 'c';

                unsigned int v = 0;
                while (i + 1 < size && isDigit(data[i + 1]) && v <= (INT_MAX - 9) / 10)
                {
                    v = v * 10 + (data[i + 1] - '0');
                    i++;
                }

                if (i + 1 < size && isDigit(data[i + 1]))
                    return "size specifier is too large";

                if (!isc && (v == 0 || v > 16))
                    return "integer size must be in range [1,16]";
            }
        }

        return nullptr;
    }

    const char* checkStringMatchSet(const char* data, size_t size, const char* magic, const char* classes)
    {
        for (size_t i = 0; i < size; ++i)
        {
            if (data[i] == '%')
            {
                i++;

                if (i == size)
                    return "unfinished character class";

                if (isDigit(data[i]))
                {
                    return "sets can not contain capture references";
                }
                else if (isAlpha(data[i]))
                {
                    // lower case lookup - upper case for every character class is defined as its inverse
                    if (!strchr(classes, data[i] | ' '))
                        return "invalid character class, must refer to a defined class or its inverse";
                }
                else
                {
                    // technically % can escape any non-alphanumeric character but this is error-prone
                    if (!strchr(magic, data[i]))
                        return "expected a magic character after %";
                }

                if (i + 1 < size && data[i + 1] == '-')
                    return "character range can't include character sets";
            }
            else if (data[i] == '-')
            {
                if (i + 1 < size && data[i + 1] == '%')
                    return "character range can't include character sets";
            }
        }

        return nullptr;
    }

    const char* checkStringMatch(const char* data, size_t size, int* outCaptures = nullptr)
    {
        const char* magic = "^$()%.[]*+-?)";
        const char* classes = "acdglpsuwxz";

        std::vector<int> openCaptures;
        int totalCaptures = 0;

        for (size_t i = 0; i < size; ++i)
        {
            if (data[i] == '%')
            {
                i++;

                if (i == size)
                    return "unfinished character class";

                if (isDigit(data[i]))
                {
                    if (data[i] == '0')
                        return "invalid capture reference, must be 1-9";

                    int captureIndex = data[i] - '0';

                    if (captureIndex > totalCaptures)
                        return "invalid capture reference, must refer to a valid capture";

                    for (int open : openCaptures)
                        if (open == captureIndex)
                            return "invalid capture reference, must refer to a closed capture";
                }
                else if (isAlpha(data[i]))
                {
                    if (data[i] == 'b')
                    {
                        if (i + 2 >= size)
                            return "missing brace characters for balanced match";

                        i += 2;
                    }
                    else if (data[i] == 'f')
                    {
                        if (i + 1 >= size || data[i + 1] != '[')
                            return "missing set after a frontier pattern";

                        // we can parse the set with the regular logic
                    }
                    else
                    {
                        // lower case lookup - upper case for every character class is defined as its inverse
                        if (!strchr(classes, data[i] | ' '))
                            return "invalid character class, must refer to a defined class or its inverse";
                    }
                }
                else
                {
                    // technically % can escape any non-alphanumeric character but this is error-prone
                    if (!strchr(magic, data[i]))
                        return "expected a magic character after %";
                }
            }
            else if (data[i] == '[')
            {
                size_t j = i + 1;

                // empty patterns don't exist as per grammar rules, so we skip leading ^ and ]
                if (j < size && data[j] == '^')
                    j++;

                if (j < size && data[j] == ']')
                    j++;

                // scan for the end of the pattern
                while (j < size && data[j] != ']')
                {
                    // % escapes the next character
                    if (j + 1 < size && data[j] == '%')
                        j++;

                    j++;
                }

                if (j == size)
                    return "expected ] at the end of the string to close a set";

                if (const char* error = checkStringMatchSet(data + i + 1, j - i - 1, magic, classes))
                    return error;

                LUAU_ASSERT(data[j] == ']');
                i = j;
            }
            else if (data[i] == '(')
            {
                totalCaptures++;
                openCaptures.push_back(totalCaptures);
            }
            else if (data[i] == ')')
            {
                if (openCaptures.empty())
                    return "unexpected ) without a matching (";
                openCaptures.pop_back();
            }
        }

        if (!openCaptures.empty())
            return "expected ) at the end of the string to close a capture";

        if (outCaptures)
            *outCaptures = totalCaptures;

        return nullptr;
    }

    const char* checkStringReplace(const char* data, size_t size, int captures)
    {
        for (size_t i = 0; i < size; ++i)
        {
            if (data[i] == '%')
            {
                i++;

                if (i == size)
                    return "unfinished replacement";

                if (data[i] != '%' && !isDigit(data[i]))
                    return "unexpected replacement character; must be a digit or %";

                if (isDigit(data[i]) && captures >= 0 && data[i] - '0' > captures)
                    return "invalid capture index, must refer to pattern capture";
            }
        }

        return nullptr;
    }

    const char* checkDateFormat(const char* data, size_t size)
    {
        const char* options = "aAbBcdHIjmMpSUwWxXyYzZ";

        for (size_t i = 0; i < size; ++i)
        {
            if (data[i] == '%')
            {
                i++;

                if (i == size)
                    return "unfinished replacement";

                if (data[i] != '%' && !strchr(options, data[i]))
                    return "unexpected replacement character; must be a date format specifier or %";
            }

            if (data[i] == 0)
                return "date format can not contain null characters";
        }

        return nullptr;
    }

    void matchStringCall(AstName name, AstExpr* self, AstArray<AstExpr*> args)
    {
        if (name == "format")
        {
            if (AstExprConstantString* fmt = self->as<AstExprConstantString>())
                if (const char* error = checkStringFormat(fmt->value.data, fmt->value.size))
                    emitWarning(*context, LintWarning::Code_FormatString, fmt->location, "Invalid format string: %s", error);
        }
        else if (name == "pack" || name == "packsize" || name == "unpack")
        {
            if (AstExprConstantString* fmt = self->as<AstExprConstantString>())
                if (const char* error = checkStringPack(fmt->value.data, fmt->value.size, name == "packsize"))
                    emitWarning(*context, LintWarning::Code_FormatString, fmt->location, "Invalid pack format: %s", error);
        }
        else if ((name == "match" || name == "gmatch") && args.size > 0)
        {
            if (AstExprConstantString* pat = args.data[0]->as<AstExprConstantString>())
                if (const char* error = checkStringMatch(pat->value.data, pat->value.size))
                    emitWarning(*context, LintWarning::Code_FormatString, pat->location, "Invalid match pattern: %s", error);
        }
        else if (name == "find" && args.size > 0 && args.size <= 2)
        {
            if (AstExprConstantString* pat = args.data[0]->as<AstExprConstantString>())
                if (const char* error = checkStringMatch(pat->value.data, pat->value.size))
                    emitWarning(*context, LintWarning::Code_FormatString, pat->location, "Invalid match pattern: %s", error);
        }
        else if (name == "find" && args.size >= 3)
        {
            AstExprConstantBool* mode = args.data[2]->as<AstExprConstantBool>();

            // find(_, _, _, true) is a raw string find, not a pattern match
            if (mode && !mode->value)
                if (AstExprConstantString* pat = args.data[0]->as<AstExprConstantString>())
                    if (const char* error = checkStringMatch(pat->value.data, pat->value.size))
                        emitWarning(*context, LintWarning::Code_FormatString, pat->location, "Invalid match pattern: %s", error);
        }
        else if (name == "gsub" && args.size > 1)
        {
            int captures = -1;

            if (AstExprConstantString* pat = args.data[0]->as<AstExprConstantString>())
                if (const char* error = checkStringMatch(pat->value.data, pat->value.size, &captures))
                    emitWarning(*context, LintWarning::Code_FormatString, pat->location, "Invalid match pattern: %s", error);

            if (AstExprConstantString* rep = args.data[1]->as<AstExprConstantString>())
                if (const char* error = checkStringReplace(rep->value.data, rep->value.size, captures))
                    emitWarning(*context, LintWarning::Code_FormatString, rep->location, "Invalid match replacement: %s", error);
        }
    }

    void matchCall(AstExprCall* node)
    {
        AstExprIndexName* func = node->func->as<AstExprIndexName>();
        if (!func)
            return;

        if (node->self)
        {
            AstExprGroup* group = func->expr->as<AstExprGroup>();
            AstExpr* self = group ? group->expr : func->expr;

            if (self->is<AstExprConstantString>())
                matchStringCall(func->index, self, node->args);
            else if (std::optional<TypeId> type = context->getType(self))
                if (isString(*type))
                    matchStringCall(func->index, self, node->args);
            return;
        }

        AstExprGlobal* lib = func->expr->as<AstExprGlobal>();
        if (!lib)
            return;

        if (lib->name == "string")
        {
            if (node->args.size > 0)
            {
                AstArray<AstExpr*> rest = {node->args.data + 1, node->args.size - 1};

                matchStringCall(func->index, node->args.data[0], rest);
            }
        }
        else if (lib->name == "os")
        {
            if (func->index == "date" && node->args.size > 0)
            {
                if (AstExprConstantString* fmt = node->args.data[0]->as<AstExprConstantString>())
                    if (const char* error = checkDateFormat(fmt->value.data, fmt->value.size))
                        emitWarning(*context, LintWarning::Code_FormatString, fmt->location, "Invalid date format: %s", error);
            }
        }
    }

    bool visit(AstExprCall* node) override
    {
        matchCall(node);
        return true;
    }
};

// Luwu: reports DuplicateKey, DuplicateProperty and DuplicateReadWrite, the parts of the TableLiteral group. Upstream
// reports all of them as TableLiteral.
class LintTableLiteral : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintTableLiteral pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    bool visit(AstExprTable* node) override
    {
        int count = 0;

        for (const AstExprTable::Item& item : node->items)
            if (item.kind == AstExprTable::Item::Kind::List)
                count++;

        DenseHashMap<AstArray<char>*, int, AstArrayPredicate, AstArrayPredicate> names(nullptr);
        DenseHashMap<int, int> indices(-1);

        for (const AstExprTable::Item& item : node->items)
        {
            if (!item.key)
                continue;

            if (AstExprConstantString* expr = item.key->as<AstExprConstantString>())
            {
                int& line = names[&expr->value];

                // Luwu: a table has properties, not fields (a class's members are its fields). Upstream's
                // TableLiteral warnings say "Table field" and "Table type field".
                if (line)
                    emitWarning(
                        *context,
                        LintWarning::Code_DuplicateKey,
                        expr->location,
                        "Table property '%.*s' is a duplicate; previously defined at line %d",
                        int(expr->value.size),
                        expr->value.data,
                        line
                    );
                else
                    line = expr->location.begin.line + 1;
            }
            else if (AstExprConstantNumber* expr = item.key->as<AstExprConstantNumber>())
            {
                if (expr->value >= 1 && expr->value <= double(count) && double(int(expr->value)) == expr->value)
                    emitWarning(
                        *context,
                        LintWarning::Code_DuplicateKey,
                        expr->location,
                        "Table index %d is a duplicate; previously defined as a list entry",
                        int(expr->value)
                    );
                else if (expr->value >= 0 && expr->value <= double(INT_MAX) && double(int(expr->value)) == expr->value)
                {
                    int& line = indices[int(expr->value)];

                    if (line)
                        emitWarning(
                            *context,
                            LintWarning::Code_DuplicateKey,
                            expr->location,
                            "Table index %d is a duplicate; previously defined at line %d",
                            int(expr->value),
                            line
                        );
                    else
                        line = expr->location.begin.line + 1;
                }
            }
        }

        return true;
    }

    bool visit(AstType*) override
    {
        return true;
    }

    bool visit(AstTypePack* node) override
    {
        return true;
    }

    bool visit(AstTypeTable* node) override
    {
        struct Rec
        {
            AstTableAccess access;
            Location location;
        };

        if (context->module->checkedInNewSolver)
        {
            DenseHashMap<AstName, Rec> names(AstName{});

            for (const AstTableProp& item : node->props)
            {
                Rec* rec = names.find(item.name);
                if (!rec)
                {
                    names[item.name] = Rec{item.access, item.location};
                    continue;
                }

                if (int(rec->access) & int(item.access))
                {
                    if (rec->access == item.access)
                        emitWarning(
                            *context,
                            LintWarning::Code_DuplicateProperty,
                            item.location,
                            "Table type property '%s' is a duplicate; previously defined at line %d",
                            item.name.value,
                            rec->location.begin.line + 1
                        );
                    else if (rec->access == AstTableAccess::ReadWrite)
                        emitWarning(
                            *context,
                            LintWarning::Code_DuplicateReadWrite,
                            item.location,
                            "Table type property '%s' is already read-write; previously defined at line %d",
                            item.name.value,
                            rec->location.begin.line + 1
                        );
                    else if (rec->access == AstTableAccess::Read)
                        emitWarning(
                            *context,
                            LintWarning::Code_DuplicateReadWrite,
                            rec->location,
                            "Table type property '%s' already has a read type defined at line %d",
                            item.name.value,
                            rec->location.begin.line + 1
                        );
                    else if (rec->access == AstTableAccess::Write)
                        emitWarning(
                            *context,
                            LintWarning::Code_DuplicateReadWrite,
                            rec->location,
                            "Table type property '%s' already has a write type defined at line %d",
                            item.name.value,
                            rec->location.begin.line + 1
                        );
                    else
                        LUAU_ASSERT(!"Unreachable");
                }
                else
                    rec->access = AstTableAccess(int(rec->access) | int(item.access));
            }

            return true;
        }

        DenseHashMap<AstName, int> names(AstName{});

        for (const AstTableProp& item : node->props)
        {
            int& line = names[item.name];

            if (line)
                emitWarning(
                    *context,
                    LintWarning::Code_DuplicateProperty,
                    item.location,
                    "Table type property '%s' is a duplicate; previously defined at line %d",
                    item.name.value,
                    line
                );
            else
                line = item.location.begin.line + 1;
        }

        return true;
    }

    struct AstArrayPredicate
    {
        size_t operator()(const AstArray<char>* value) const
        {
            return hashRange(value->data, value->size);
        }

        bool operator()(const AstArray<char>* lhs, const AstArray<char>* rhs) const
        {
            return (lhs && rhs) ? lhs->size == rhs->size && memcmp(lhs->data, rhs->data, lhs->size) == 0 : lhs == rhs;
        }
    };
};

class LintUninitializedLocal : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintUninitializedLocal pass;
        pass.context = &context;

        context.root->visit(&pass);

        pass.report();
    }

private:
    struct Local
    {
        bool defined;
        bool initialized;
        bool assigned;
        AstExprLocal* firstUse;
    };

    LintContext* context;
    DenseHashMap<AstLocal*, Local> locals;

    LintUninitializedLocal()
        : locals(NULL)
    {
    }

    void report()
    {
        for (auto& lp : locals)
        {
            AstLocal* local = lp.first;
            const Local& l = lp.second;

            if (l.defined && !l.initialized && !l.assigned && l.firstUse)
            {
                emitWarning(
                    *context,
                    LintWarning::Code_UninitializedLocal,
                    l.firstUse->location,
                    "Variable '%s' defined at line %d is never initialized or assigned; initialize with 'nil' to silence",
                    local->name.value,
                    local->location.begin.line + 1
                );
            }
        }
    }

    bool visit(AstStatLocal* node) override
    {
        AstExpr* last = node->values.size ? node->values.data[node->values.size - 1] : nullptr;
        bool vararg = last && (last->is<AstExprVarargs>() || last->is<AstExprCall>());

        for (size_t i = 0; i < node->vars.size; ++i)
        {
            Local& l = locals[node->vars.data[i]];

            l.defined = true;
            l.initialized = vararg || i < node->values.size;
        }

        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        for (size_t i = 0; i < node->vars.size; ++i)
            visitAssign(node->vars.data[i]);

        for (size_t i = 0; i < node->values.size; ++i)
            node->values.data[i]->visit(this);

        return false;
    }

    bool visit(AstStatFunction* node) override
    {
        visitAssign(node->name);
        node->func->visit(this);

        return false;
    }

    // Luwu ok operators: `local cache; cache ?= {}` reads the nil on purpose
    bool visit(AstStatOkAssign* node) override
    {
        visitAssign(node->var);
        node->value->visit(this);

        return false;
    }

    bool visit(AstExprLocal* node) override
    {
        Local& l = locals[node->local];

        if (!l.firstUse)
            l.firstUse = node;

        return false;
    }

    void visitAssign(AstExpr* var)
    {
        if (AstExprLocal* lv = var->as<AstExprLocal>())
        {
            Local& l = locals[lv->local];

            l.assigned = true;
        }
        else
        {
            var->visit(this);
        }
    }
};

class LintDuplicateFunction : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintDuplicateFunction pass{&context};
        context.root->visit(&pass);
    }

private:
    LintContext* context;
    DenseHashMap<std::string, Location> defns;

    LintDuplicateFunction(LintContext* context)
        : context(context)
        , defns("")
    {
    }

    bool visit(AstStatBlock* block) override
    {
        defns.clear();

        for (AstStat* stat : block->body)
        {
            if (AstStatFunction* func = stat->as<AstStatFunction>())
                trackFunction(func->name->location, buildName(func->name));
            else if (AstStatLocalFunction* func = stat->as<AstStatLocalFunction>())
                trackFunction(func->name->location, func->name->name.value);
        }

        return true;
    }

    void trackFunction(Location location, const std::string& name)
    {
        if (name.empty())
            return;

        Location& defn = defns[name];

        if (defn.end.line == 0 && defn.end.column == 0)
            defn = location;
        else
            report(name, location, defn);
    }

    std::string buildName(AstExpr* expr)
    {
        if (AstExprLocal* local = expr->as<AstExprLocal>())
            return local->local->name.value;
        else if (AstExprGlobal* global = expr->as<AstExprGlobal>())
            return global->name.value;
        else if (AstExprIndexName* indexName = expr->as<AstExprIndexName>())
        {
            std::string lhs = buildName(indexName->expr);
            if (lhs.empty())
                return lhs;

            lhs += '.';
            lhs += indexName->index.value;
            return lhs;
        }
        else
            return std::string();
    }

    void report(const std::string& name, Location location, Location otherLocation)
    {
        emitWarning(
            *context,
            LintWarning::Code_DuplicateFunction,
            location,
            "Duplicate function definition: '%s' also defined on line %d",
            name.c_str(),
            otherLocation.begin.line + 1
        );
    }
};

class LintDeprecatedApi : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintDeprecatedApi pass{&context};

        // Variables and classes are collected first because a class can be used above the line that
        // declares it. Type names are scoped per block instead; see visit(AstStatBlock*).
        if (context.deprecatedAttribute.value)
        {
            AttributeCollector collector{&pass};
            context.root->visit(&collector);
        }

        pass.anyDeprecatedImport = importsDeprecatedType(context.module);

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    LintDeprecatedApi(LintContext* context)
        : context(context)
    {
    }

    // A deprecation declared by an attribute rather than inferred from a type. `noun` is what the
    // warning calls the thing, so one report path serves variables, classes and types.
    struct AttributeDeprecation
    {
        AstAttr::DeprecatedInfo info;
        const char* noun = "Variable";
    };

    // Keyed by the binding itself, so shadowing is handled for free.
    DenseHashMap<AstLocal*, AttributeDeprecation> deprecatedLocals{nullptr};
    // A class's name is deliberately not pushed as a local (that is what makes classes hoist), so a
    // use of it resolves as a global and has to be matched by name.
    DenseHashMap<const char*, AttributeDeprecation> deprecatedGlobals{nullptr};

    // A type name in scope. A type reference names an alias rather than pointing at it, so type names
    // are resolved against this stack, innermost last: an alias is visible throughout its block, and
    // a generic parameter or a nearer alias with the same name shadows it.
    struct TypeName
    {
        AstName name;
        // Empty for a name that is not deprecated.
        std::optional<AttributeDeprecation> deprecation;
    };
    std::vector<TypeName> typeNames;
    // No type name is tracked at all unless the file deprecates one.
    bool anyDeprecatedTypeName = false;
    // Whether a module this one requires exports a deprecated type. References to imported types are only looked up then.
    bool anyDeprecatedImport = false;
    // Locals holding a deprecated export, as in `local bark = sounds.bark`. The declaration gets the warning in an importing
    // module, and later uses of the local get none.
    DenseHashSet<AstLocal*> localsHoldingExports{nullptr};

    // A property that an assignment such as `@deprecated module.dog = "woof"` deprecates. Uses above `start` don't warn.
    struct DeprecatedAssignment
    {
        const TableType* table;
        AstName property;
        Position start;
    };
    std::vector<DeprecatedAssignment> deprecatedAssignments;
    // The node whose children visitWithTypeNames is currently visiting; see there.
    AstNode* expandingNode = nullptr;

    // A deprecated class still refers to itself inside its own body, the same way a deprecated
    // function recurses; those uses are not what the warning is for.
    std::vector<AstStatClass*> classScopeStack;

    struct AttributeCollector : AstVisitor
    {
        LintDeprecatedApi* outer;

        explicit AttributeCollector(LintDeprecatedApi* outer)
            : outer(outer)
        {
        }

        bool visit(AstStatLocal* node) override
        {
            if (std::optional<AstAttr::DeprecatedInfo> info = findDeprecatedInfo(node->attributes))
            {
                for (AstLocal* var : node->vars)
                    outer->deprecatedLocals[var] = AttributeDeprecation{*info, "Variable"};
            }

            return true;
        }

        bool visit(AstStatAssign* node) override
        {
            if (!findDeprecatedInfo(node->attributes))
                return true;

            for (AstExpr* var : node->vars)
            {
                AstExprIndexName* index = var->as<AstExprIndexName>();
                const TableType* table = index ? outer->tableTypeOf(index->expr) : nullptr;
                if (table)
                    outer->deprecatedAssignments.push_back(DeprecatedAssignment{table, index->index, node->location.begin});
            }

            return true;
        }

        bool visit(AstStatTypeAlias* node) override
        {
            if (!node->exported && findDeprecatedInfo(node->attributes))
                outer->anyDeprecatedTypeName = true;

            return true;
        }

        bool visit(AstStatTypeFunction* node) override
        {
            if (!node->exported && findDeprecatedInfo(node->attributes))
                outer->anyDeprecatedTypeName = true;

            return true;
        }

        bool visit(AstStatClass* node) override
        {
            if (node->exported)
                return true;

            // A class is a value and a type under the same name, and its value use resolves as a
            // global rather than a local. Its type name is scoped like an alias's.
            if (std::optional<AstAttr::DeprecatedInfo> info = findDeprecatedInfo(node->attributes))
            {
                if (node->bindsLocal())
                    outer->deprecatedLocals[node->name] = AttributeDeprecation{*info, "Class"};
                else
                    outer->deprecatedGlobals[node->name->name.value] = AttributeDeprecation{*info, "Class"};
                outer->anyDeprecatedTypeName = true;
            }

            return true;
        }
    };

    static bool importsDeprecatedType(const Module* module)
    {
        if (!module)
            return false;

        for (const auto& [_, scope] : module->scopes)
        {
            for (const auto& [_, types] : scope->importedTypeBindings)
            {
                for (const auto& [_, type] : types)
                {
                    if (type.deprecatedInfo)
                        return true;
                }
            }
        }

        return false;
    }

    // Reports `module.Type` when the module that declares the type deprecates it.
    void checkImportedType(AstTypeReference* node)
    {
        if (!anyDeprecatedImport)
            return;

        NotNull<Scope> scope = context->module->getModuleScope()->findNarrowestScopeContaining(node->location);
        std::optional<TypeFun> type = scope->lookupImportedType(node->prefix->value, node->name.value);
        if (!type || !type->deprecatedInfo)
            return;

        // An alias of a class has the class's type and the location of the alias
        const ExternType* cls = get<ExternType>(follow(type->type));
        const bool namesClass = cls && cls->definitionLocation == type->definitionLocation;

        // The replacement goes after the same prefix. It's only offered when that module exports it.
        const std::optional<std::string>& use = type->deprecatedInfo->use;
        const bool offersReplacement = use && scope->lookupImportedType(node->prefix->value, *use);

        const char* noun = namesClass ? "Class" : "Type";
        reportAttributeDeprecation(node->nameLocation, noun, node->name.value, *type->deprecatedInfo, offersReplacement);
    }

    // An exported type or class only warns in the modules that import it.
    static std::optional<AttributeDeprecation> declaredDeprecation(const AstArray<AstAttr*>& attributes, const char* noun, bool exported)
    {
        if (exported)
            return std::nullopt;

        if (std::optional<AstAttr::DeprecatedInfo> info = findDeprecatedInfo(attributes))
            return AttributeDeprecation{*info, noun};

        return std::nullopt;
    }

    const AttributeDeprecation* lookupTypeName(AstName name) const
    {
        for (auto it = typeNames.rbegin(); it != typeNames.rend(); ++it)
        {
            if (it->name == name)
                return it->deprecation ? &*it->deprecation : nullptr;
        }

        return nullptr;
    }

    // Visits `node`'s children with `generics` (and `self`, a name that must not report inside its
    // own definition) in scope as type names. The AST has no post-visit hook to pop them at, so this
    // visits `node` again itself: that re-entrant visit sees `expandingNode` and lets the default
    // traversal walk the children.
    template<typename Node>
    bool visitWithTypeNames(Node* node, const AstArray<AstGenericType*>& generics, std::optional<AstName> self = std::nullopt)
    {
        const bool nothingToScope = !anyDeprecatedTypeName || (generics.size == 0 && !self);
        if (nothingToScope || node == expandingNode)
            return true;

        size_t mark = typeNames.size();
        if (self)
            typeNames.push_back(TypeName{*self, std::nullopt});
        for (AstGenericType* generic : generics)
            typeNames.push_back(TypeName{generic->name, std::nullopt});

        AstNode* outer = expandingNode;
        expandingNode = node;
        node->visit(this);
        expandingNode = outer;

        typeNames.resize(mark);
        return false;
    }

    // Type aliases and classes are visible throughout the block that declares them, above the
    // declaration included.
    bool visit(AstStatBlock* node) override
    {
        if (!anyDeprecatedTypeName)
            return true;

        size_t mark = typeNames.size();
        for (AstStat* stat : node->body)
        {
            if (AstStatTypeAlias* alias = stat->as<AstStatTypeAlias>())
                typeNames.push_back(TypeName{alias->name, declaredDeprecation(alias->attributes, "Type", alias->exported)});
            else if (AstStatTypeFunction* function = stat->as<AstStatTypeFunction>())
                typeNames.push_back(TypeName{function->name, declaredDeprecation(function->attributes, "Type function", function->exported)});
            else if (AstStatClass* cls = stat->as<AstStatClass>())
                typeNames.push_back(TypeName{cls->name->name, declaredDeprecation(cls->attributes, "Class", cls->exported)});
        }

        if (typeNames.size() == mark)
            return true;

        for (AstStat* stat : node->body)
            stat->visit(this);

        typeNames.resize(mark);
        return false;
    }

    bool visit(AstStatTypeAlias* node) override
    {
        return visitWithTypeNames(node, node->generics, node->name);
    }

    bool visit(AstExprFunction* node) override
    {
        return visitWithTypeNames(node, node->generics);
    }

    bool visit(AstTypeFunction* node) override
    {
        return visitWithTypeNames(node, node->generics);
    }

    bool visit(AstStatDeclareFunction* node) override
    {
        return visitWithTypeNames(node, node->generics);
    }

    // Types are not walked by default; a deprecated type can be nested anywhere inside one.
    bool visit(AstType*) override
    {
        return true;
    }

    bool visit(AstTypePack*) override
    {
        return true;
    }

    // A field that is itself `@deprecated` already says it is only kept for compatibility, so the
    // deprecated type it is declared with is not reported again.
    bool visit(AstTypeTable* node) override
    {
        for (const AstTableProp& prop : node->props)
        {
            if (!findDeprecatedInfo(prop.attributes))
                prop.type->visit(this);
        }

        if (node->indexer)
        {
            node->indexer->indexType->visit(this);
            if (!findDeprecatedInfo(node->indexer->attributes))
                node->indexer->resultType->visit(this);
        }

        return false;
    }

    // Luwu Unicode text handling: string functions deprecated in .luwu files only, where Unicode-aware functions replace
    // them. Luau files keep using them without a warning.
    struct LuwuStringDeprecation
    {
        const char* name;
        const char* message;
    };

    static const LuwuStringDeprecation* findLuwuStringDeprecation(const char* name)
    {
        static const LuwuStringDeprecation deprecations[] = {
            {"lower", "Consider using 'lowercase' or 'casefold' to handle all Unicode text: 'lower' only handles ASCII letters A to Z"},
            {"upper", "Consider using 'uppercase' or 'casefold' to handle all Unicode text: 'upper' only handles ASCII letters a to z"},
            {"reverse", "Consider 'utf8.reverse': 'string.reverse' only reverses the bytes in a string and mangles non-ASCII text"},
        };
        for (const LuwuStringDeprecation& deprecation : deprecations)
        {
            if (strcmp(deprecation.name, name) == 0)
                return &deprecation;
        }
        return nullptr;
    }

    // Calls of the case functions found inside `x:lower() == y:lower()`, which get the casefold suggestion instead.
    DenseHashSet<AstExprIndexName*> comparedCaseCalls{nullptr};

    bool reportsLuwuStringDeprecations() const
    {
        bool luwuFile = !context->module || context->module->language == Language::Luwu;
        return FFlag::DebugLuwuUnicodeText && luwuFile;
    }

    // Whether the expression reads a function from the string library, as `string.name` or as a method on a string.
    bool readsStringFunction(AstExprIndexName* node)
    {
        AstExprGlobal* global = node->expr->as<AstExprGlobal>();
        if (global && global->name == "string")
            return true;

        std::optional<TypeId> receiver = context->getType(node->expr);
        return node->op == ':' && receiver && isString(*receiver);
    }

    // The `s:lower()`, `s:upper()`, `string.lower(s)` or `string.upper(s)` call the expression is, or null.
    AstExprIndexName* asCaseMappingCall(AstExpr* expr)
    {
        AstExprCall* call = expr->as<AstExprCall>();
        AstExprIndexName* function = call ? call->func->as<AstExprIndexName>() : nullptr;
        if (!function || !readsStringFunction(function))
            return nullptr;

        bool caseMapping = function->index == "lower" || function->index == "upper";
        return caseMapping ? function : nullptr;
    }

    bool visit(AstExprBinary* node) override
    {
        bool comparison = node->op == AstExprBinary::CompareEq || node->op == AstExprBinary::CompareNe;
        if (!comparison || !reportsLuwuStringDeprecations())
            return true;

        AstExprIndexName* left = asCaseMappingCall(node->left);
        AstExprIndexName* right = asCaseMappingCall(node->right);
        if (!left || !right)
            return true;

        LintWarning* warning = emitWarning(
            *context,
            LintWarning::Code_DeprecatedApi,
            node->location,
            "Consider 'casefold' on both sides to compare text without case; '%s' only handles ASCII letters %s",
            left->index.value,
            left->index == "lower" ? "A to Z" : "a to z"
        );
        if (warning)
            warning->fixes.push_back({"Compare with 'casefold'", {{left->indexLocation, "casefold"}, {right->indexLocation, "casefold"}}});
        comparedCaseCalls.insert(left);
        comparedCaseCalls.insert(right);
        return true;
    }

    // Reports `string.lower` and the other functions .luwu files shouldn't use. Returns whether it reported one.
    bool checkLuwuStringDeprecation(AstExprIndexName* node)
    {
        if (!reportsLuwuStringDeprecations() || !readsStringFunction(node))
            return false;

        const LuwuStringDeprecation* deprecation = findLuwuStringDeprecation(node->index.value);
        if (!deprecation)
            return false;

        if (comparedCaseCalls.contains(node))
            return true;

        LintWarning* warning = emitWarning(*context, LintWarning::Code_DeprecatedApi, node->indexLocation, "%s", deprecation->message);
        if (node->index == "reverse")
            suggestUtf8Reverse(warning, node);
        else
        {
            suggestReplacing(warning, node->indexLocation, node->index.value, node->index == "lower" ? "lowercase" : "uppercase");
            suggestReplacing(warning, node->indexLocation, node->index.value, "casefold");
        }
        return true;
    }

    // `string.reverse` and `s:reverse()` both become `utf8.reverse(s)`, which isn't a method on strings
    void suggestUtf8Reverse(LintWarning* warning, AstExprIndexName* node)
    {
        if (node->op == '.')
            return suggestReplacing(warning, node->location, "string.reverse", "utf8.reverse");

        const bool isCallee = warning && visitedCall && visitedCall->func == node && visitedCall->args.size == 0;
        if (!isCallee)
            return;

        const Location beforeText{node->location.begin, node->location.begin};
        const Location method{node->expr->location.end, visitedCall->location.end};
        warning->fixes.push_back({"Call 'utf8.reverse' instead", {{beforeText, "utf8.reverse("}, {method, ")"}}});
    }

    // The call whose function is visited next
    AstExprCall* visitedCall = nullptr;

    const TableType* tableTypeOf(AstExpr* value)
    {
        std::optional<TypeId> type = context->getType(value);
        return type ? getTableType(*type) : nullptr;
    }

    // Whether the property is only deprecated by an assignment below `use`.
    bool isDeprecatedLater(const TableType* table, AstName property, Position use) const
    {
        for (const DeprecatedAssignment& assignment : deprecatedAssignments)
        {
            if (assignment.table == table && assignment.property == property)
                return use < assignment.start;
        }

        return false;
    }

    // The assignment with the attribute doesn't warn about the property it deprecates.
    bool visit(AstStatAssign* node) override
    {
        if (!findDeprecatedInfo(node->attributes))
            return true;

        for (AstExpr* var : node->vars)
        {
            AstExprIndexName* index = var->as<AstExprIndexName>();
            AstExpr* visited = index ? index->expr : var;
            visited->visit(this);
        }
        for (AstExpr* value : node->values)
            value->visit(this);

        return false;
    }

    bool holdsDeprecatedExport(AstExpr* value)
    {
        if (AstExprLocal* local = value->as<AstExprLocal>())
            return local->local->isExported || localsHoldingExports.contains(local->local);

        AstExprIndexName* index = value->as<AstExprIndexName>();
        const TableType* table = index ? tableTypeOf(index->expr) : nullptr;
        if (!table)
            return false;

        auto prop = table->props.find(index->index.value);
        return prop != table->props.end() && prop->second.deprecated;
    }

    bool visit(AstStatLocal* node) override
    {
        for (size_t i = 0; i < std::min(node->vars.size, node->values.size); ++i)
        {
            if (holdsDeprecatedExport(node->values.data[i]))
                localsHoldingExports.insert(node->vars.data[i]);
        }

        return true;
    }

    bool visit(AstExprLocal* node) override
    {
        if (node->local->isExported || localsHoldingExports.contains(node->local))
            return true;

        if (const AttributeDeprecation* deprecation = deprecatedLocals.find(node->local))
            reportAttributeDeprecation(node->location, deprecation->noun, node->local->name.value, deprecation->info);

        const FunctionType* fty = getFunctionType(node);
        bool shouldReport = fty && fty->isDeprecatedFunction && !inScope(fty);

        if (shouldReport)
        {
            if (fty->deprecatedInfo != nullptr)
            {
                report(node->location, node->local->name.value, *fty->deprecatedInfo);
            }
            else
            {
                report(node->location, node->local->name.value);
            }
        }

        return true;
    }

    bool visit(AstExprGlobal* node) override
    {
        if (const AttributeDeprecation* deprecation = deprecatedGlobals.find(node->name.value);
            deprecation && !inClassScopeNamed(node->name.value))
            reportAttributeDeprecation(node->location, deprecation->noun, node->name.value, deprecation->info);

        const FunctionType* fty = getFunctionType(node);
        bool shouldReport = fty && fty->isDeprecatedFunction && !inScope(fty);

        if (shouldReport)
        {
            if (fty->deprecatedInfo != nullptr)
            {
                report(node->location, node->name.value, *fty->deprecatedInfo);
            }
            else
            {
                report(node->location, node->name.value);
            }
        }

        return true;
    }

    bool visit(AstTypeReference* node) override
    {
        if (node->prefix)
            checkImportedType(node);
        else if (const AttributeDeprecation* deprecation = lookupTypeName(node->name); deprecation && !inClassScopeNamed(node->name.value))
            reportAttributeDeprecation(node->location, deprecation->noun, node->name.value, deprecation->info);

        return true;
    }

    bool visit(AstExprTable* node) override
    {
        for (const AstExprTable::Item& item : node->items)
        {
            if (item.key)
                item.key->visit(this);

            // An attribute on the entry replaces whatever the value carries, so binding an
            // already-deprecated value into a deprecated entry is not reported. Only a bare
            // reference is skipped; anything larger is still walked.
            const bool valueIsBareReference = item.value->is<AstExprLocal>() || item.value->is<AstExprGlobal>();
            if (valueIsBareReference && findDeprecatedInfo(item.attributes))
                continue;

            item.value->visit(this);
        }

        return false;
    }

    bool visit(AstStatClass* node) override
    {
        classScopeStack.push_back(node);

        size_t mark = typeNames.size();
        if (anyDeprecatedTypeName)
        {
            for (AstGenericType* generic : node->generics)
                typeNames.push_back(TypeName{generic->name, std::nullopt});
        }

        // A deprecated field's own type is not reported, as in a table type.
        auto visitField = [&](const AstArray<AstAttr*>& attributes, AstType* type, AstExpr* defaultValue)
        {
            if (type && !findDeprecatedInfo(attributes))
                type->visit(this);
            if (defaultValue)
                defaultValue->visit(this);
        };

        if (const AstClassPrimaryConstructor* primaryConstructor = node->primaryConstructor)
        {
            for (size_t i = 0; i < primaryConstructor->args.size; ++i)
            {
                AstLocal* arg = primaryConstructor->args.data[i];
                AstExpr* defaultValue = i < primaryConstructor->argsDefaults.size ? primaryConstructor->argsDefaults.data[i] : nullptr;
                visitField(arg->attributes, arg->annotation, defaultValue);
            }
        }

        for (const AstClassMember& member : node->members)
        {
            if (const AstClassMethod* method = member.get_if<AstClassMethod>())
                check(method->function);
            else if (const AstClassProperty* prop = member.get_if<AstClassProperty>())
                visitField(prop->attributes, prop->ty, prop->defaultValue);
        }

        typeNames.resize(mark);
        classScopeStack.pop_back();
        return false;
    }

    // A class that still uses its own deprecated member internally is the normal state of affairs
    // during a deprecation, the same way a deprecated function's recursive calls are.
    bool inClassScopeNamed(const char* name) const
    {
        if (!name)
            return false;

        for (AstStatClass* cls : classScopeStack)
        {
            if (strcmp(cls->name->name.value, name) == 0)
                return true;
        }

        return false;
    }

    // Whether `object` is the instance type of a class whose body is being visited. Matched by where
    // the type was declared, so another type that happens to share the class's name is still reported.
    bool inOwnClass(const ExternType* object) const
    {
        const bool declaredHere = !context->module || object->definitionModuleName == context->module->name;
        if (!declaredHere || !object->definitionLocation)
            return false;

        for (AstStatClass* cls : classScopeStack)
        {
            if (cls->location == *object->definitionLocation)
                return true;
        }

        return false;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        check(node->func);
        return false;
    }

    bool visit(AstStatFunction* node) override
    {
        check(node->func);
        return false;
    }

    // Reports a read or assignment that goes through a deprecated indexer.
    void checkIndexer(AstExpr* node, AstExpr* receiver, std::string_view property)
    {
        const TableType* table = tableTypeOf(receiver);
        if (!table || !table->indexer || !table->indexer->deprecatedInfo || table->props.count(std::string(property)))
            return;

        const std::string name = "[" + toString(table->indexer->indexType) + "]";
        reportAttributeDeprecation(node->location, "Indexer", name.c_str(), *table->indexer->deprecatedInfo, /* offersReplacement */ false);
    }

    // Reports the arguments passed for deprecated parameters. A `nil` argument only skips the parameter.
    void checkArguments(AstExprCall* node)
    {
        const FunctionType* function = context->getCalledFunction(node);
        if (!function)
            return;

        // The value before `:` is the first argument, and so is a called value with `__call`, such as a class.
        std::optional<TypeId> called = context->getType(node->func);
        const bool callsValue = called && !get<FunctionType>(follow(*called)) && !get<IntersectionType>(follow(*called));
        const size_t firstParameter = size_t(node->self) + size_t(callsValue);

        for (size_t i = 0; i < node->args.size && firstParameter + i < function->argNames.size(); ++i)
        {
            const std::optional<FunctionArgument>& parameter = function->argNames[firstParameter + i];
            AstExpr* argument = node->args.data[i];
            if (parameter && parameter->deprecatedInfo && !argument->is<AstExprConstantNil>())
                reportAttributeDeprecation(
                    argument->location, "Parameter", parameter->name.c_str(), *parameter->deprecatedInfo, /* offersReplacement */ false
                );
        }
    }

    bool visit(AstExprIndexExpr* node) override
    {
        AstExprConstantString* key = node->index->as<AstExprConstantString>();
        checkIndexer(node, node->expr, key ? std::string_view(key->value.data, key->value.size) : std::string_view());

        return true;
    }

    bool visit(AstExprIndexName* node) override
    {
        if (checkLuwuStringDeprecation(node))
            return true;

        checkIndexer(node, node->expr, node->index.value);

        if (std::optional<TypeId> ty = context->getType(node->expr))
            check(node, follow(*ty));
        else if (AstExprGlobal* global = node->expr->as<AstExprGlobal>())
            check(node->location, global->name, node->index);

        return true;
    }

    bool visit(AstExprCall* node) override
    {
        visitedCall = node;

        checkArguments(node);

        // getfenv/setfenv are deprecated, however they are still used in some test frameworks and don't have a great general replacement
        // for now we warn about the deprecation only when they are used with a numeric first argument; this produces fewer warnings and makes use
        // of getfenv/setfenv a little more localized
        if (!node->self && node->args.size >= 1)
        {
            if (AstExprGlobal* fenv = node->func->as<AstExprGlobal>(); fenv && (fenv->name == "getfenv" || fenv->name == "setfenv"))
            {
                AstExpr* level = node->args.data[0];
                std::optional<TypeId> ty = context->getType(level);

                if ((ty && isNumber(*ty)) || level->is<AstExprConstantNumber>())
                {
                    // some common uses of getfenv(n) can be replaced by debug.info if the goal is to get the caller's identity
                    const char* suggestion = (fenv->name == "getfenv") ? "; consider using 'debug.info' instead" : "";

                    emitWarning(
                        *context, LintWarning::Code_DeprecatedApi, node->location, "Function '%s' is deprecated%s", fenv->name.value, suggestion
                    );
                }
            }
        }

        return true;
    }

    // Luwu: offers what a deprecated member's message says to use. A bare name is another member of the same table or
    // class; a path (`task.wait`) replaces the whole read.
    static void suggestMember(LintWarning* warning, AstExprIndexName* node, TypeId receiver, const std::string& use)
    {
        if (!isNamePath(use))
            return;

        if (use.find('.') != std::string::npos)
        {
            if (node->op == '.')
                suggestReplacing(warning, node->location, node->index.value, use);
            return;
        }

        const ExternType* object = get<ExternType>(receiver);
        const TableType* table = get<TableType>(receiver);
        if ((object && lookupExternTypeProp(object, use)) || (table && table->props.count(use)))
            suggestReplacing(warning, node->indexLocation, node->index.value, use);
    }

    void check(AstExprIndexName* node, TypeId receiver)
    {
        const TypeId ty = receiver;
        if (const ExternType* cty = get<ExternType>(ty))
        {
            if (const Property* prop = lookupExternTypeProp(cty, node->index.value))
            {
                if (prop->deprecated)
                {
                    LintWarning* warning = nullptr;
                    if (!inOwnClass(cty))
                        warning = report(node->location, *prop, cty->name.c_str(), node->index.value);
                    suggestMember(warning, node, receiver, prop->deprecatedSuggestion);
                }
                else if (std::optional<TypeId> ty = prop->readTy)
                {
                    const FunctionType* fty = get<FunctionType>(follow(ty));
                    bool shouldReport = fty && fty->isDeprecatedFunction && !inScope(fty);

                    if (shouldReport)
                    {
                        const char* className = nullptr;
                        if (AstExprGlobal* global = node->expr->as<AstExprGlobal>())
                            className = global->name.value;

                        const char* functionName = node->index.value;
                        if (fty->deprecatedInfo != nullptr)
                        {
                            LintWarning* warning = report(node->location, className, functionName, *fty->deprecatedInfo);
                            suggestMember(warning, node, receiver, fty->deprecatedInfo->use.value_or(""));
                        }
                        else
                        {
                            report(node->location, className, functionName);
                        }
                    }
                }
            }
        }
        else if (const TableType* tty = get<TableType>(ty))
        {
            auto prop = tty->props.find(node->index.value);

            if (prop != tty->props.end())
            {
                if (prop->second.deprecated)
                {
                    if (isDeprecatedLater(tty, node->index, node->location.begin))
                        return;

                    // strip synthetic typeof() for builtin tables
                    LintWarning* warning;
                    if (tty->name && tty->name->compare(0, 7, "typeof(") == 0 && tty->name->back() == ')')
                        warning = report(node->location, prop->second, tty->name->substr(7, tty->name->length() - 8).c_str(), node->index.value);
                    else
                        warning = report(node->location, prop->second, tty->name ? tty->name->c_str() : nullptr, node->index.value);
                    suggestMember(warning, node, receiver, prop->second.deprecatedSuggestion);
                }
                else
                {
                    if (std::optional<TypeId> ty = prop->second.readTy)
                    {
                        const FunctionType* fty = get<FunctionType>(follow(ty));
                        bool shouldReport = fty && fty->isDeprecatedFunction && !inScope(fty);

                        if (shouldReport)
                        {
                            const char* className = nullptr;
                            if (AstExprGlobal* global = node->expr->as<AstExprGlobal>())
                                className = global->name.value;

                            const char* functionName = node->index.value;

                            if (fty->deprecatedInfo != nullptr)
                            {
                                LintWarning* warning = report(node->location, className, functionName, *fty->deprecatedInfo);
                                suggestMember(warning, node, receiver, fty->deprecatedInfo->use.value_or(""));
                            }
                            else
                            {
                                report(node->location, className, functionName);
                            }
                        }
                    }
                }
            }
        }
    }

    void check(const Location& location, AstName global, AstName index)
    {
        if (const LintContext::Global* gv = context->builtinGlobals.find(global))
        {
            if (const TableType* tty = get<TableType>(gv->type))
            {
                auto prop = tty->props.find(index.value);

                if (prop != tty->props.end() && prop->second.deprecated)
                    report(location, prop->second, global.value, index.value);
            }
        }
    }

    void check(AstExprFunction* func)
    {
        LUAU_ASSERT(func);

        const FunctionType* fty = getFunctionType(func);
        bool isDeprecated = fty && fty->isDeprecatedFunction;
        // If a function is deprecated, we don't want to flag its recursive uses.
        // So we push it on a stack while its body is being analyzed.
        // When a deprecated function is used, we check the stack to ensure that we are not inside that function.
        if (isDeprecated)
            pushScope(fty);

        func->visit(this);

        if (isDeprecated)
            popScope(fty);
    }

    LintWarning* report(const Location& location, const Property& prop, const char* container, const char* field)
    {
        AstAttr::DeprecatedInfo info;
        info.deprecated = true;
        if (!prop.deprecatedSuggestion.empty())
            info.use = prop.deprecatedSuggestion;
        if (prop.deprecatedReason)
            info.reason = *prop.deprecatedReason;

        return report(location, container, field, info);
    }

    void report(const Location& location, const char* tableName, const char* functionName)
    {
        if (tableName)
            emitWarning(*context, LintWarning::Code_DeprecatedApi, location, "Member '%s.%s' is deprecated", tableName, functionName);
        else
            emitWarning(*context, LintWarning::Code_DeprecatedApi, location, "Member '%s' is deprecated", functionName);
    }

    LintWarning* report(const Location& location, const char* tableName, const char* functionName, const AstAttr::DeprecatedInfo& info)
    {
        std::string usePart = info.use ? format(", use '%s' instead", info.use->c_str()) : "";
        std::string reasonPart = info.reason ? format(". %s", info.reason->c_str()) : "";
        if (tableName)
            return emitWarning(
                *context,
                LintWarning::Code_DeprecatedApi,
                location,
                "Member '%s.%s' is deprecated%s%s",
                tableName,
                functionName,
                usePart.c_str(),
                reasonPart.c_str()
            );
        return emitWarning(
            *context,
            LintWarning::Code_DeprecatedApi,
            location,
            "Member '%s' is deprecated%s%s",
            functionName,
            usePart.c_str(),
            reasonPart.c_str()
        );
    }

    void report(const Location& location, const char* functionName)
    {
        emitWarning(*context, LintWarning::Code_DeprecatedApi, location, "Function '%s' is deprecated", functionName);
    }

    void reportAttributeDeprecation(
        const Location& location,
        const char* noun,
        const char* name,
        const AstAttr::DeprecatedInfo& info,
        bool offersReplacement = true
    )
    {
        std::string usePart = info.use ? format(", use '%s' instead", info.use->c_str()) : "";
        std::string reasonPart = info.reason ? format(". %s", info.reason->c_str()) : "";
        LintWarning* warning = emitWarning(
            *context, LintWarning::Code_DeprecatedApi, location, "%s '%s' is deprecated%s%s", noun, name, usePart.c_str(), reasonPart.c_str()
        );
        // the location of a generic type's reference goes past its name
        if (offersReplacement && info.use && isNamePath(*info.use))
            suggestReplacing(warning, startOf(location, strlen(name)), name, *info.use);
    }

    void report(const Location& location, const char* functionName, const AstAttr::DeprecatedInfo& info)
    {
        reportAttributeDeprecation(location, "Function", functionName, info);
    }

    std::vector<const FunctionType*> functionTypeScopeStack;

    void pushScope(const FunctionType* fty)
    {
        LUAU_ASSERT(fty);

        functionTypeScopeStack.push_back(fty);
    }

    void popScope(const FunctionType* fty)
    {
        LUAU_ASSERT(fty);

        LUAU_ASSERT(fty == functionTypeScopeStack.back());
        functionTypeScopeStack.pop_back();
    }

    bool inScope(const FunctionType* fty) const
    {
        LUAU_ASSERT(fty);

        return std::find(functionTypeScopeStack.begin(), functionTypeScopeStack.end(), fty) != functionTypeScopeStack.end();
    }

    const FunctionType* getFunctionType(AstExpr* node)
    {
        std::optional<TypeId> ty = context->getType(node);
        if (!ty)
            return nullptr;

        const FunctionType* fty = get<FunctionType>(follow(ty));

        return fty;
    }
};

class LintTableOperations : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        if (!context.module)
            return;

        LintTableOperations pass{&context};
        context.root->visit(&pass);
    }

private:
    LintContext* context;
    DenseHashSet<AstLocal*> tableFindResultLocals;

    LintTableOperations(LintContext* context)
        : context(context)
    {
    }

    static bool isTableFindCall(AstExpr* expr)
    {
        if (!expr)
            return false;

        if (AstExprTypeAssertion* typeAssertion = expr->as<AstExprTypeAssertion>())
            return isTableFindCall(typeAssertion->expr);

        if (AstExprGroup* group = expr->as<AstExprGroup>())
            return isTableFindCall(group->expr);

        if (AstExprCall* call = expr->as<AstExprCall>())
        {
            if (AstExprIndexName* indexName = call->func->as<AstExprIndexName>())
            {
                if (indexName->index == "find")
                {
                    if (AstExprGlobal* global = indexName->expr->as<AstExprGlobal>())
                        return global->name == "table";
                }
            }
        }

        return false;
    }

    bool isTableFindResult(AstExpr* expr)
    {
        if (!expr)
            return false;

        if (AstExprTypeAssertion* typeAssertion = expr->as<AstExprTypeAssertion>())
            return isTableFindResult(typeAssertion->expr);

        if (AstExprGroup* group = expr->as<AstExprGroup>())
            return isTableFindResult(group->expr);

        if (isTableFindCall(expr))
            return true;

        if (AstExprLocal* local = expr->as<AstExprLocal>())
            return tableFindResultLocals.contains(local->local);

        return false;
    }

    bool visit(AstStatLocal* node) override
    {
        for (size_t i = 0; i < node->vars.size && i < node->values.size; ++i)
        {
            if (isTableFindCall(node->values.data[i]))
                tableFindResultLocals.insert(node->vars.data[i]);
        }

        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        for (size_t i = 0; i < node->vars.size && i < node->values.size; ++i)
        {
            if (AstExprLocal* local = node->vars.data[i]->as<AstExprLocal>(); local && isTableFindCall(node->values.data[i]))
                tableFindResultLocals.insert(local->local);
        }

        return true;
    }

    bool visit(AstExprUnary* node) override
    {
        if (node->op == AstExprUnary::Op::Len)
            checkIndexer(node, node->expr, "#");

        return true;
    }

    bool visit(AstExprCall* node) override
    {
        if (AstExprGlobal* func = node->func->as<AstExprGlobal>())
        {
            if (func->name == "ipairs" && node->args.size == 1)
                checkIndexer(node, node->args.data[0], "ipairs");
        }
        else if (AstExprIndexName* func = node->func->as<AstExprIndexName>())
        {
            if (AstExprGlobal* tablib = func->expr->as<AstExprGlobal>(); tablib && tablib->name == "table")
                checkTableCall(node, func);
        }

        return true;
    }

    void checkIndexer(AstExpr* node, AstExpr* expr, const char* op)
    {
        std::optional<Luau::TypeId> ty = context->getType(expr);
        if (!ty)
            return;

        const TableType* tty = get<TableType>(follow(*ty));
        if (!tty)
            return;

        if (!tty->indexer && !tty->props.empty() && tty->state != TableState::Generic)
            emitWarning(
                *context, LintWarning::Code_TableOperations, node->location, "Using '%s' on a table without an array part is likely a bug", op
            );
        else if (tty->indexer && isString(tty->indexer->indexType)) // note: to avoid complexity of subtype tests we just check if the key is a string
            emitWarning(*context, LintWarning::Code_TableOperations, node->location, "Using '%s' on a table with string keys is likely a bug", op);
    }

    void checkTableCall(AstExprCall* node, AstExprIndexName* func)
    {
        AstExpr** args = node->args.data;

        if (func->index == "insert" && node->args.size == 2)
        {
            if (AstExprCall* tail = args[1]->as<AstExprCall>())
            {
                if (std::optional<TypeId> funty = context->getType(tail->func))
                {
                    size_t ret = getReturnCount(follow(*funty));

                    if (ret > 1)
                        emitWarning(
                            *context,
                            LintWarning::Code_TableOperations,
                            tail->location,
                            "table.insert may change behavior if the call returns more than one result; consider adding parentheses around second "
                            "argument"
                        );
                }
            }
        }

        if (func->index == "insert" && node->args.size >= 3)
        {
            // table.insert(t, 0, ?)
            if (isConstant(args[1], 0.0))
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    args[1]->location,
                    "table.insert uses index 0 but arrays are 1-based; did you mean 1 instead?"
                );

            // table.insert(t, #t, ?)
            if (isLength(args[1], args[0]))
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    args[1]->location,
                    "table.insert will insert the value before the last element, which is likely a bug; consider removing the second argument or "
                    "wrap it in parentheses to silence"
                );

            // table.insert(t, #t+1, ?)
            if (AstExprBinary* add = args[1]->as<AstExprBinary>();
                add && add->op == AstExprBinary::Add && isLength(add->left, args[0]) && isConstant(add->right, 1.0))
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    args[1]->location,
                    "table.insert will append the value to the table; consider removing the second argument for efficiency"
                );
        }

        if (func->index == "remove" && node->args.size >= 2)
        {
            // table.remove(t, 0)
            if (isConstant(args[1], 0.0))
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    args[1]->location,
                    "table.remove uses index 0 but arrays are 1-based; did you mean 1 instead?"
                );

            // note: it's tempting to check for table.remove(t, #t), which is equivalent to table.remove(t), but it's correct, occurs frequently,
            // and also reads better.

            // table.remove(t, #t-1)
            if (AstExprBinary* sub = args[1]->as<AstExprBinary>();
                sub && sub->op == AstExprBinary::Sub && isLength(sub->left, args[0]) && isConstant(sub->right, 1.0))
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    args[1]->location,
                    "table.remove will remove the value before the last element, which is likely a bug; consider removing the second argument or "
                    "wrap it in parentheses to silence"
                );

            // table.remove(t, <optional number expression>) -- common footgun when passing table.find
            if (FFlag::LuwuTableRemoveFootgunLint && !args[1]->is<AstExprConstantNil>())
            {
                bool warnForOptionalNumber = isTableFindResult(args[1]);

                if (!warnForOptionalNumber)
                {
                    if (std::optional<TypeId> ty = context->getType(args[1]))
                    {
                        TypeId t = follow(*ty);

                        bool hasNumber = false;
                        if (isNumber(t))
                            hasNumber = true;
                        else if (const UnionType* ut = get<UnionType>(t))
                        {
                            for (TypeId part : ut->options)
                            {
                                if (isNumber(part))
                                {
                                    hasNumber = true;
                                    break;
                                }
                            }
                        }

                        warnForOptionalNumber = isOptional(t) && hasNumber;
                    }
                }

                if (warnForOptionalNumber)
                {
                    emitWarning(
                        *context,
                        LintWarning::Code_TableOperations,
                        args[1]->location,
                        "If this is `nil`, `table.remove` will remove the last element of the array.\nConsider using `table.discard` instead. If order is not important, use a key/value table for better performance."
                    );
                }
            }
        }

        if (func->index == "move" && node->args.size >= 4)
        {
            // table.move(t, 0, _, _)
            if (isConstant(args[1], 0.0))
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    args[1]->location,
                    "table.move uses index 0 but arrays are 1-based; did you mean 1 instead?"
                );

            // table.move(t, _, _, 0)
            else if (isConstant(args[3], 0.0))
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    args[3]->location,
                    "table.move uses index 0 but arrays are 1-based; did you mean 1 instead?"
                );
        }

        if (func->index == "create" && node->args.size == 2)
        {
            // table.create(n, {...})
            if (args[1]->is<AstExprTable>())
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    args[1]->location,
                    "table.create with a table literal will reuse the same object for all elements; consider using a for loop instead"
                );

            // table.create(n, {...} :: ?)
            if (AstExprTypeAssertion* as = args[1]->as<AstExprTypeAssertion>(); as && as->expr->is<AstExprTable>())
                emitWarning(
                    *context,
                    LintWarning::Code_TableOperations,
                    as->expr->location,
                    "table.create with a table literal will reuse the same object for all elements; consider using a for loop instead"
                );
        }
    }

    bool isConstant(AstExpr* expr, double value)
    {
        AstExprConstantNumber* n = expr->as<AstExprConstantNumber>();
        return n && n->value == value;
    }

    bool isLength(AstExpr* expr, AstExpr* table)
    {
        AstExprUnary* n = expr->as<AstExprUnary>();
        return n && n->op == AstExprUnary::Op::Len && similar(n->expr, table);
    }

    size_t getReturnCount(TypeId ty)
    {
        if (auto ftv = get<FunctionType>(ty))
            return size(ftv->retTypes);

        if (auto itv = get<IntersectionType>(ty))
        {
            // We don't process the type recursively to avoid having to deal with self-recursive intersection types
            size_t result = 0;

            for (TypeId part : itv->parts)
                if (auto ftv = get<FunctionType>(follow(part)))
                    result = std::max(result, size(ftv->retTypes));

            return result;
        }

        return 0;
    }
};

class LintDuplicateCondition : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintDuplicateCondition pass{&context};
        context.root->visit(&pass);
    }

private:
    LintContext* context;

    LintDuplicateCondition(LintContext* context)
        : context(context)
    {
    }

    bool visit(AstStatIf* stat) override
    {
        if (!stat->elsebody)
            return true;

        if (!stat->elsebody->is<AstStatIf>())
            return true;

        // if..elseif chain detected, we need to unroll it
        std::vector<AstExpr*> conditions;
        conditions.reserve(2);

        AstStatIf* head = stat;
        while (head)
        {
            head->visitCondition(this);
            head->thenbody->visit(this);

            // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain binds new locals, so it never repeats another condition
            if (head->clauses.size == 0)
                conditions.push_back(head->condition);

            if (head->elsebody && head->elsebody->is<AstStatIf>())
            {
                head = head->elsebody->as<AstStatIf>();
                continue;
            }

            if (head->elsebody)
                head->elsebody->visit(this);

            break;
        }

        detectDuplicates(conditions);

        // block recursive visits so that we only analyze each chain once
        return false;
    }

    bool visit(AstExprIfElse* expr) override
    {
        if (!expr->falseExpr->is<AstExprIfElse>())
            return true;

        // if..elseif chain detected, we need to unroll it
        std::vector<AstExpr*> conditions;
        conditions.reserve(2);

        AstExprIfElse* head = expr;
        while (head)
        {
            head->visitCondition(this);
            head->trueExpr->visit(this);

            // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain binds new locals, so it never repeats another condition
            if (head->clauses.size == 0)
                conditions.push_back(head->condition);

            if (head->falseExpr->is<AstExprIfElse>())
            {
                head = head->falseExpr->as<AstExprIfElse>();
                continue;
            }

            head->falseExpr->visit(this);
            break;
        }

        detectDuplicates(conditions);

        // block recursive visits so that we only analyze each chain once
        return false;
    }

    bool visit(AstExprBinary* expr) override
    {
        if (expr->op != AstExprBinary::And && expr->op != AstExprBinary::Or)
            return true;

        // for And expressions, it's idiomatic to use "a and a or b" as a ternary replacement, so we detect this pattern
        if (expr->op == AstExprBinary::Or)
        {
            AstExprBinary* la = expr->left->as<AstExprBinary>();

            if (la && la->op == AstExprBinary::And)
            {
                AstExprBinary* lb = la->left->as<AstExprBinary>();
                AstExprBinary* rb = la->right->as<AstExprBinary>();

                // check that the length of and-chain is exactly 2
                if (!(lb && lb->op == AstExprBinary::And) && !(rb && rb->op == AstExprBinary::And))
                {
                    la->left->visit(this);
                    la->right->visit(this);
                    expr->right->visit(this);
                    return false;
                }
            }
        }

        // unroll condition chain
        std::vector<AstExpr*> conditions;
        conditions.reserve(2);

        extractOpChain(conditions, expr, expr->op);

        detectDuplicates(conditions);

        // block recursive visits so that we only analyze each chain once
        return false;
    }

    void extractOpChain(std::vector<AstExpr*>& conditions, AstExpr* expr, AstExprBinary::Op op)
    {
        if (AstExprBinary* bin = expr->as<AstExprBinary>(); bin && bin->op == op)
        {
            extractOpChain(conditions, bin->left, op);
            extractOpChain(conditions, bin->right, op);
        }
        else if (AstExprGroup* group = expr->as<AstExprGroup>())
        {
            extractOpChain(conditions, group->expr, op);
        }
        else
        {
            conditions.push_back(expr);
        }
    }

    void detectDuplicates(const std::vector<AstExpr*>& conditions)
    {
        // Limit the distance at which we consider duplicates to reduce N^2 complexity to KN
        const size_t kMaxDistance = 5;

        for (size_t i = 0; i < conditions.size(); ++i)
        {
            for (size_t j = std::max(i, kMaxDistance) - kMaxDistance; j < i; ++j)
            {
                if (similar(conditions[j], conditions[i]))
                {
                    if (conditions[i]->location.begin.line == conditions[j]->location.begin.line)
                        emitWarning(
                            *context,
                            LintWarning::Code_DuplicateCondition,
                            conditions[i]->location,
                            "Condition has already been checked on column %d",
                            conditions[j]->location.begin.column + 1
                        );
                    else
                        emitWarning(
                            *context,
                            LintWarning::Code_DuplicateCondition,
                            conditions[i]->location,
                            "Condition has already been checked on line %d",
                            conditions[j]->location.begin.line + 1
                        );
                    break;
                }
            }
        }
    }
};

class LintDuplicateLocal : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintDuplicateLocal pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    DenseHashMap<AstLocal*, AstNode*> locals;

    LintDuplicateLocal()
        : locals(nullptr)
    {
    }

    bool visit(AstStatLocal* node) override
    {
        // early out for performance
        if (node->vars.size == 1)
            return true;

        for (size_t i = 0; i < node->vars.size; ++i)
            locals[node->vars.data[i]] = node;

        for (size_t i = 0; i < node->vars.size; ++i)
        {
            AstLocal* local = node->vars.data[i];

            if (local->shadow && locals[local->shadow] == node && !ignoreDuplicate(local))
            {
                if (local->shadow->location.begin.line == local->location.begin.line)
                    emitWarning(
                        *context,
                        LintWarning::Code_DuplicateLocal,
                        local->location,
                        "Variable '%s' already defined on column %d",
                        local->name.value,
                        local->shadow->location.begin.column + 1
                    );
                else
                    emitWarning(
                        *context,
                        LintWarning::Code_DuplicateLocal,
                        local->location,
                        "Variable '%s' already defined on line %d",
                        local->name.value,
                        local->shadow->location.begin.line + 1
                    );
            }
        }

        return true;
    }

    bool visit(AstExprFunction* node) override
    {
        if (node->self)
            locals[node->self] = node;

        for (size_t i = 0; i < node->args.size; ++i)
            locals[node->args.data[i]] = node;

        for (size_t i = 0; i < node->args.size; ++i)
        {
            AstLocal* local = node->args.data[i];

            if (local->shadow && locals[local->shadow] == node && !ignoreDuplicate(local))
            {
                if (local->shadow == node->self)
                    emitWarning(*context, LintWarning::Code_DuplicateLocal, local->location, "Function parameter 'self' already defined implicitly");
                else if (local->shadow->location.begin.line == local->location.begin.line)
                    emitWarning(
                        *context,
                        LintWarning::Code_DuplicateLocal,
                        local->location,
                        "Function parameter '%s' already defined on column %d",
                        local->name.value,
                        local->shadow->location.begin.column + 1
                    );
                else
                    emitWarning(
                        *context,
                        LintWarning::Code_DuplicateLocal,
                        local->location,
                        "Function parameter '%s' already defined on line %d",
                        local->name.value,
                        local->shadow->location.begin.line + 1
                    );
            }
        }

        return true;
    }

    bool ignoreDuplicate(AstLocal* local)
    {
        return local->name == "_";
    }
};

class LintMisleadingAndOr : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintMisleadingAndOr pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    // Luwu: expressions used as conditions, where `a and b or c` is boolean logic rather than a ternary
    DenseHashSet<AstExpr*> conditions{nullptr};

    void markCondition(AstExpr* expr)
    {
        expr = unwrapGroup(expr);
        conditions.insert(expr);

        if (AstExprBinary* binary = expr->as<AstExprBinary>(); binary && (binary->op == AstExprBinary::And || binary->op == AstExprBinary::Or))
        {
            markCondition(binary->left);
            markCondition(binary->right);
        }
        else if (AstExprUnary* unary = expr->as<AstExprUnary>(); unary && unary->op == AstExprUnary::Op::Not)
            markCondition(unary->expr);
    }

    bool visit(AstStatIf* node) override
    {
        markCondition(node->condition);
        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): a binding's value isn't a condition
        if (node->clauses.size == 0)
            markCondition(node->condition);

        for (const AstIfClause& clause : node->clauses)
            if (!clause.declaration)
                markCondition(clause.expr);

        return true;
    }

    bool visit(AstStatRepeat* node) override
    {
        markCondition(node->condition);
        return true;
    }

    bool visit(AstExprIfElse* node) override
    {
        markCondition(node->condition);
        return true;
    }

    bool visit(AstExprUnary* node) override
    {
        if (node->op == AstExprUnary::Op::Not)
            markCondition(node->expr);
        return true;
    }

    // Luwu: `a and b or c` meant as logic: a condition, or an `or` operand that only makes sense as a boolean. Falling
    // through to `c` when `b` is false is then exactly right, and `if a then b else c` would change what it does.
    bool isBooleanLogic(AstExprBinary* node)
    {
        if (conditions.contains(node))
            return true;

        AstExpr* last = unwrapGroup(node->right);
        if (last->is<AstExprConstantBool>())
            return true;
        if (AstExprUnary* unary = last->as<AstExprUnary>())
            return unary->op == AstExprUnary::Op::Not;
        if (AstExprBinary* binary = last->as<AstExprBinary>())
            return binary->op == AstExprBinary::CompareEq || binary->op == AstExprBinary::CompareNe ||
                   binary->op == AstExprBinary::CompareLt || binary->op == AstExprBinary::CompareLe ||
                   binary->op == AstExprBinary::CompareGt || binary->op == AstExprBinary::CompareGe;
        return false;
    }

    bool visit(AstExprBinary* node) override
    {
        if (node->op != AstExprBinary::Or)
            return true;

        AstExprBinary* and_ = node->left->as<AstExprBinary>();
        if (!and_ || and_->op != AstExprBinary::And)
            return true;

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `a and b or continue` leaves unless both are truthy, which is
        // what it means. It has no value to pick, so it isn't a ternary.
        if (asOrLeave(node))
            return true;

        const char* alt = nullptr;

        if (and_->right->is<AstExprConstantNil>())
            alt = "nil";
        // Luwu: `None` is falsy too
        else if (isNoneGlobal(and_->right))
            alt = "None";
        else if (AstExprConstantBool* c = and_->right->as<AstExprConstantBool>(); c && c->value == false)
            alt = "false";

        // Luwu: the same mistake when the first alternative only might be falsy (`c and v or d` with `v: boolean?`)
        // A literal's value is right there, and the checker can widen a `true` to `boolean`
        const char* maybe = nullptr;
        AstExpr* middle = and_->right;
        bool literal = middle->is<AstExprConstantBool>() || middle->is<AstExprConstantNumber>() || middle->is<AstExprConstantString>() ||
                       middle->is<AstExprTable>() || middle->is<AstExprFunction>() || middle->is<AstExprInterpString>();
        bool logic = isBooleanLogic(node);
        if (!alt && !literal && !logic)
        {
            if (std::optional<TypeId> type = context->getType(and_->right))
                maybe = canBeFalsy(*type);
        }

        if (alt)
            emitWarning(
                *context,
                LintWarning::Code_MisleadingAndOr,
                node->location,
                "this 'a and b or c' always evaluates to 'c' because 'b' is %s, use 'if a then b else c' instead",
                alt
            );
        else if (maybe)
            emitWarning(
                *context,
                LintWarning::Code_MisleadingAndOr,
                node->location,
                "an 'a and b or c' expression is misleading when 'b' is falsy, use 'if a then b else c' instead"
            );

        // Luwu: `a and b or c` as a whole, which only means `if a then b else c` while `b` can't be falsy
        if (!logic)
            emitWarning(
                *context,
                LintWarning::Code_LuaAndOr,
                node->location,
                "'a and b or c' gives 'c' whenever 'b' is falsy, not only when 'a' is; use 'if a then b else c'"
            );

        return true;
    }

    // "nil" or "false" when a value of type `ty` can be that, otherwise nullptr. `any` and `unknown` say nothing.
    static const char* canBeFalsy(TypeId ty)
    {
        ty = follow(ty);

        if (const UnionType* options = get<UnionType>(ty))
        {
            for (TypeId option : options)
                if (const char* falsy = canBeFalsy(option))
                    return falsy;
            return nullptr;
        }

        if (const PrimitiveType* primitive = get<PrimitiveType>(ty))
        {
            if (primitive->type == PrimitiveType::NilType)
                return "nil";
            if (primitive->type == PrimitiveType::NoneType)
                return "None";
            if (primitive->type == PrimitiveType::Boolean)
                return "false";
            return nullptr;
        }

        const SingletonType* singleton = get<SingletonType>(ty);
        const BooleanSingleton* boolean = singleton ? get<BooleanSingleton>(singleton) : nullptr;
        if (boolean && !boolean->value)
            return "false";

        return nullptr;
    }
};

class LintIntegerParsing : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintIntegerParsing pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    bool visit(AstExprConstantNumber* node) override
    {
        switch (node->parseResult)
        {
        case ConstantNumberParseResult::Ok:
        case ConstantNumberParseResult::Malformed:
        case ConstantNumberParseResult::HeapInteger:
            break;
        case ConstantNumberParseResult::Imprecise:
            emitWarning(
                *context,
                LintWarning::Code_IntegerParsing,
                node->location,
                "Number literal exceeded available precision and was truncated to closest representable number"
            );
            break;
        case ConstantNumberParseResult::BinOverflow:
            emitWarning(
                *context,
                LintWarning::Code_IntegerParsing,
                node->location,
                "Binary number literal exceeded available precision and was truncated to 2^64"
            );
            break;
        case ConstantNumberParseResult::HexOverflow:
            emitWarning(
                *context,
                LintWarning::Code_IntegerParsing,
                node->location,
                "Hexadecimal number literal exceeded available precision and was truncated to 2^64"
            );
            break;
        case ConstantNumberParseResult::OctOverflow:
            emitWarning(
                *context,
                LintWarning::Code_IntegerParsing,
                node->location,
                "Octal number literal exceeded available precision and was truncated to 2^64"
            );
            break;
        case ConstantNumberParseResult::IntOverflow:
            emitWarning(*context, LintWarning::Code_IntegerParsing, node->location, "Integer number literal was clamped because it was out of range");
            break;
        }

        return true;
    }
};

// Luwu: KeywordShadow and BuiltinShadow. A binding named after a contextual keyword or a builtin global still works, but
// it turns something off or hides it. Fields, table keys, members and type names aren't bindings and are left alone.
class LintNameShadow : AstVisitor
{
public:
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case` arm's name is declared by a clause the arm
    // makes, which this lint checks like any other local
    bool visitsPatternClauses() const override
    {
        return true;
    }

    struct Enabled
    {
        bool keyword = false;
        bool builtin = false;
    };

    LUAU_NOINLINE static void process(LintContext& context, Enabled enabled)
    {
        LintNameShadow pass;
        pass.context = &context;
        pass.enabled = enabled;

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    Enabled enabled;

    // What the keyword `name` is for, or null when `name` isn't one of the linted keywords. `type` is a keyword too, but
    // it is reported as the builtin function it also names.
    static const char* keywordPurpose(AstName name)
    {
        if (name == "continue")
            return "used for skipping an iteration of a loop";
        if (name == "class")
            return "used for declaring classes";
        if (name == "implements")
            return "used for listing the traits a class implements";
        if (name == "declare")
            return "used for declarations";
        if (name == "export")
            return "used for exporting values and types from a module";
        if (name == "const")
            return "used for declaring bindings that can't be reassigned";
        return nullptr;
    }

    void reportKeyword(AstName name, const Location& location, const char* purpose)
    {
        emitWarning(
            *context,
            LintWarning::Code_KeywordShadow,
            location,
            "'%s' is a keyword %s and should not be used as an identifier; naming bindings '%s' will become a hard error in the future",
            name.value,
            purpose,
            name.value
        );
    }

    // The standard globals every Luau and Luwu program has. Globals an embedder declares (seal's `p`, Roblox's `game`)
    // aren't in it: a local named `p` is ordinary code. `none` is only a global in Luwu modules.
    bool isStandardGlobal(AstName name) const
    {
        if (name == "none")
            return !context->module || context->module->language == Language::Luwu;

        static const std::unordered_set<std::string_view> kStandardGlobals = {
            "assert", "error", "getfenv", "setfenv", "getmetatable", "setmetatable", "ipairs", "pairs", "next", "pcall",
            "xpcall", "print", "rawequal", "rawget", "rawset", "rawlen", "select", "tonumber", "tostring", "type", "typeof",
            "unpack", "gcinfo", "collectgarbage", "newproxy", "require", "bit32", "buffer", "coroutine", "debug", "math",
            "os", "string", "table", "utf8", "vector", "_G", "_VERSION",
        };
        return kStandardGlobals.count(name.value) != 0;
    }

    void check(AstName name, const Location& location)
    {
        if (const char* purpose = keywordPurpose(name))
        {
            if (enabled.keyword)
                reportKeyword(name, location, purpose);
            return;
        }

        if (!enabled.builtin || !isStandardGlobal(name))
            return;

        emitWarning(*context, LintWarning::Code_BuiltinShadow, location, "'%s' hides the builtin '%s' here", name.value, name.value);
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `case print` was meant as a test. The parser reports
    // the builtins it knows (`case string`); this covers every other builtin global.
    void checkCaseBinding(AstLocal* local)
    {
        if (!enabled.builtin || !context->builtinGlobals.find(local->name))
            return;

        const char* name = local->name.value;
        emitWarning(
            *context,
            LintWarning::Code_BuiltinShadow,
            local->location,
            "Did you mean 'case is %s'? A name after 'case' binds the value, and '%s' is a builtin",
            name,
            name
        );
    }

    // Writing a builtin global is BuiltinGlobalWrite's to report; only the keyword check applies to a global
    void checkGlobalTarget(AstExpr* target)
    {
        AstExprGlobal* global = target->as<AstExprGlobal>();
        if (global && enabled.keyword)
        {
            if (const char* purpose = keywordPurpose(global->name))
                reportKeyword(global->name, global->location, purpose);
        }
    }

    // Luwu Classes (rfcs/classes): a class or trait declaration binds its name too. Unlike a local's, any builtin's name
    // is reported, the embedder's included.
    bool visit(AstStatClass* node) override
    {
        const AstLocal* name = node->name;
        if (enabled.builtin && context->builtinGlobals.find(name->name))
            emitWarning(
                *context, LintWarning::Code_BuiltinShadow, name->location, "'%s' hides the builtin '%s' here", name->name.value, name->name.value
            );

        return true;
    }

    bool visit(AstStatLocal* node) override
    {
        if (declaresReportedCaseName(node))
            return true;

        for (AstLocal* local : node->vars)
        {
            if (local->isCaseBinding && !local->hasPatternKeyword)
                checkCaseBinding(local);
            else
                check(local->name, local->location);
        }
        return true;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        check(node->name->name, node->name->location);
        return true;
    }

    bool visit(AstStatFunction* node) override
    {
        checkGlobalTarget(node->name);
        return true;
    }

    bool visit(AstExprFunction* node) override
    {
        for (AstLocal* arg : node->args)
            check(arg->name, arg->location);
        return true;
    }

    bool visit(AstStatFor* node) override
    {
        check(node->var->name, node->var->location);
        return true;
    }

    bool visit(AstStatForIn* node) override
    {
        for (AstLocal* var : node->vars)
            check(var->name, var->location);
        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        for (AstExpr* target : node->vars)
            checkGlobalTarget(target);
        return true;
    }

    bool visit(AstStatCompoundAssign* node) override
    {
        checkGlobalTarget(node->var);
        return true;
    }
};

// Luwu If Local (rfcs/control-flow/if-local.md): BindingSwallowsCondition. In `if local x = f() and x > 1 then`, the `and` is part of
// the value bound to `x`, not a second condition of the chain. Two shapes are almost always meant as `when`:
// - the right side of an `and`/`or` names the binding, which can't see itself in its own value, so that name reads
//   whatever it means outside (`when const perms = perms(id) and perms == Admin`);
// - the right side of an `and` is a comparison or a `not`, so the value is a boolean and the binding is always `true`
//   inside the branch.
// A parenthesized value is left alone: the parentheses say the `and` was meant.
class LintBindingSwallowsCondition : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintBindingSwallowsCondition pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    struct NameFinder : AstVisitor
    {
        AstName name;
        bool found = false;

        bool visit(AstExprLocal* node) override
        {
            found |= node->local->name == name;
            return false;
        }

        bool visit(AstExprGlobal* node) override
        {
            found |= node->name == name;
            return false;
        }

        // a function's body is another scope, where the name may well be meant
        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    static bool isBooleanSyntax(AstExpr* expr)
    {
        if (AstExprBinary* binary = expr->as<AstExprBinary>())
        {
            switch (binary->op)
            {
            case AstExprBinary::CompareEq:
            case AstExprBinary::CompareNe:
            case AstExprBinary::CompareLt:
            case AstExprBinary::CompareLe:
            case AstExprBinary::CompareGt:
            case AstExprBinary::CompareGe:
                return true;
            default:
                return false;
            }
        }

        AstExprUnary* unary = expr->as<AstExprUnary>();
        return unary && unary->op == AstExprUnary::Op::Not;
    }

    void checkClauses(const AstArray<AstIfClause>& clauses)
    {
        for (const AstIfClause& clause : clauses)
        {
            // a destructuring clause's value is the destructured source, never a condition
            bool plainBinding = clause.declaration && !clause.declaration->destructure && !clause.declaration->isDesugaredField();
            if (plainBinding)
                checkBinding(clause.local, clause.expr);
        }
    }

    void checkBinding(AstLocal* local, AstExpr* value)
    {
        AstExprBinary* binary = value->as<AstExprBinary>();
        bool logical = binary && (binary->op == AstExprBinary::And || binary->op == AstExprBinary::Or);
        if (!logical)
            return;

        NameFinder finder;
        finder.name = local->name;
        binary->right->visit(&finder);

        const char* op = binary->op == AstExprBinary::And ? "and" : "or";

        if (finder.found)
        {
            emitWarning(
                *context,
                LintWarning::Code_BindingSwallowsCondition,
                binary->right->location,
                "Use 'when' instead of '%s' to test '%s': this '%s' is part of the value, so it reads the outer '%s'",
                op,
                local->name.value,
                op,
                local->name.value
            );
            return;
        }

        if (binary->op == AstExprBinary::And && isBooleanSyntax(binary->right))
        {
            emitWarning(
                *context,
                LintWarning::Code_BindingSwallowsCondition,
                binary->right->location,
                "This 'and' makes '%s' a boolean that is always true in the branch; use 'when' to add a condition",
                local->name.value
            );
        }
    }

    bool visit(AstStatIf* node) override
    {
        checkClauses(node->clauses);
        return true;
    }

    bool visit(AstExprIfElse* node) override
    {
        checkClauses(node->clauses);
        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        checkClauses(node->clauses);
        return true;
    }
};

// Luwu Guards (rfcs/control-flow/guards.md): a guard returning several values, in any form
const char* const kSeveralValuesOnOwnLine =
    "Write this as an 'if' statement with the 'return' on the next line; 'return a, b if c' reads like 'return a, if c then b else nil'";

// Luwu: the Style lints about where lines break.
// - OneLineStatement: a statement with a body (`if`, a loop, `do`, a function statement) written on one line. A function
//   expression is left alone: a one-line callback is ordinary.
// - OneLineGuard and LuaGuard: the one-line `if not x then return end`. A Luau file gets OneLineGuard, which asks for
//   three lines; a Luwu file gets LuaGuard, which asks for `return if not x`. Only one of them reports a guard.
// - ConfusingGuard: a guard statement that reads badly. `x and return` reads better leave-first (`return if x`), and a long or
//   chained one (`x or y and continue`, one that leaves either way) as an `if` statement. One that returns several
//   values is an `if` statement whatever its form: `return a, b if c` could read as `return a, (if c then b else nil)`.
// - InlineOrLeave: `x or return` after a long `x`, at the end of a line much longer than the lines around it, where the
//   exit is easy to miss. A long line with a short `x` (`ok or return error("a long message")`) is fine.
class LintStyle : AstVisitor
{
public:
    struct Enabled
    {
        bool oneLineStatement = false;
        bool oneLineGuard = false;
        bool luaGuard = false;
        bool inlineOrLeave = false;
        bool confusingGuard = false;
    };

    LUAU_NOINLINE static void process(LintContext& context, Enabled enabled)
    {
        LintStyle pass;
        pass.context = &context;
        pass.enabled = enabled;

        if (enabled.inlineOrLeave)
        {
            LineWidths widths;
            context.root->visit(&widths);
            pass.lineWidths = std::move(widths.widths);
        }

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    Enabled enabled;

    // How far each line reaches: the furthest end of any node ending on it. Comments and blank lines aren't nodes, so
    // a line with only those has no entry.
    std::map<unsigned, unsigned> lineWidths;

    struct LineWidths : AstVisitor
    {
        std::map<unsigned, unsigned> widths;

        bool visit(AstNode* node) override
        {
            unsigned& width = widths[node->location.end.line];
            width = std::max(width, node->location.end.column);
            return true;
        }
    };

    // Comprehension loops are written inside an expression, where one line is the point
    int comprehensionDepth = 0;

    // The `elseif`s seen so far: each is the `else` of the `if` before it, and is checked as part of that statement
    std::unordered_set<AstStatIf*> elseifs;

    static bool isOneLine(AstNode* node)
    {
        return node->location.begin.line == node->location.end.line;
    }

    void reportOneLineStatement(AstNode* node, const char* what)
    {
        emitWarning(
            *context,
            LintWarning::Code_OneLineStatement,
            node->location,
            "Split this %s over several lines, with its body and 'end' on their own lines",
            what
        );
    }

    void checkBlock(AstNode* node, AstStatBlock* body, const char* what)
    {
        if (enabled.oneLineStatement && comprehensionDepth == 0 && body->body.size != 0 && isOneLine(node))
            reportOneLineStatement(node, what);
    }

    static const char* leaveKeyword(AstStat* stat)
    {
        if (stat->is<AstStatReturn>())
            return "return";
        if (stat->is<AstStatBreak>())
            return "break";
        if (stat->is<AstStatContinue>())
            return "continue";
        return nullptr;
    }

    static bool returnsSeveral(AstStat* leave)
    {
        AstStatReturn* ret = leave->as<AstStatReturn>();
        return ret && ret->list.size > 1;
    }

    // Luwu Guards (rfcs/control-flow/guards.md): ConfusingGuard, for `x and <leave>` and `x or <leave>` statements and leave-first
    // guards (see the list above)
    void checkConfusingGuard(AstStat* stat)
    {
        // A guard statement wider than this reads better as an `if` statement
        constexpr unsigned kMaxGuardWidth = 80;

        if (AstStatIf* guard = stat->as<AstStatIf>(); guard && guard->isLeaveGuard)
        {
            if (returnsSeveral(guard->thenbody->body.data[0]))
                emitWarning(*context, LintWarning::Code_ConfusingGuard, stat->location, kSeveralValuesOnOwnLine);
            return;
        }

        AstStatExpr* statExpr = stat->as<AstStatExpr>();
        if (!statExpr || !isLeaveStatement(statExpr->expr))
            return;

        // Luwu ok operators: `x ? return v` is the guard `?` exists for, and its several values are parenthesized
        if (asOkLeave(statExpr->expr))
            return;

        // `x or y and continue` and `x and continue or break` have no single leave on the right
        AstExprBinary* binary = asLeaveGuard(statExpr->expr);
        AstExprDo* leave = binary ? asLeave(binary->right) : nullptr;
        bool chained = !leave || !leave->shorthand || leave->body->body.size != 1 || asLeaveEitherWay(statExpr->expr);
        if (chained)
        {
            emitWarning(*context, LintWarning::Code_ConfusingGuard, stat->location, "Write this as an 'if' statement; it's hard to tell when it leaves");
            return;
        }

        AstStat* leaveStat = leave->body->body.data[0];
        const char* keyword = leaveKeyword(leaveStat);
        if (!keyword)
            keyword = "give";

        if (returnsSeveral(leaveStat))
        {
            emitWarning(*context, LintWarning::Code_ConfusingGuard, stat->location, kSeveralValuesOnOwnLine);
            return;
        }

        bool isAnd = binary->op == AstExprBinary::And;
        const Location& written = stat->location;
        bool long_ = written.begin.line != written.end.line || written.end.column - written.begin.column > kMaxGuardWidth;
        if (long_)
        {
            emitWarning(
                *context,
                LintWarning::Code_ConfusingGuard,
                stat->location,
                isAnd ? "Write this guard as an 'if <condition> then' statement with the '%s' on the next line"
                      : "Write this guard as an 'if not <condition> then' statement with the '%s' on the next line",
                keyword
            );
            return;
        }

        if (isAnd)
            emitWarning(*context, LintWarning::Code_ConfusingGuard, stat->location, "Write this guard leave-first: '%s'", guardFor(binary->left, leaveStat).c_str());
    }

    // Luwu Guards (rfcs/control-flow/guards.md): the guard that replaces `if <condition> then <leave> end`
    static std::string guardFor(AstExpr* condition, AstStat* leave)
    {
        return toString(leave) + " if " + toString(condition);
    }

    // Reports a one-line guard (OneLineGuard or LuaGuard, by the file's language). Returns whether `node` is one, so
    // OneLineStatement leaves it to these.
    bool checkGuard(AstStatIf* node)
    {
        // A suggestion longer than this is described instead of quoted
        constexpr size_t kMaxSuggestionLength = 80;

        // a `when` chain's bindings can't go in a guard's condition
        bool guardShape = !node->elsebody && node->clauses.size == 0 && node->thenbody->body.size == 1 && leaveKeyword(node->thenbody->body.data[0]);
        if (!guardShape || !isOneLine(node))
            return false;

        AstStat* leave = node->thenbody->body.data[0];
        const char* keyword = leaveKeyword(leave);
        bool luwuFile = !context->module || context->module->language == Language::Luwu;

        // guards need the do expression flag
        if (luwuFile && FFlag::LuwuDoExpr)
        {
            if (!enabled.luaGuard)
                return true;

            // `return a, b if c` could read as `return a, (if c then b else nil)`
            if (returnsSeveral(leave))
            {
                emitWarning(*context, LintWarning::Code_LuaGuard, node->location, kSeveralValuesOnOwnLine);
                return true;
            }

            std::string guard = guardFor(node->condition, leave);
            if (guard.size() <= kMaxSuggestionLength && guard.find('\n') == std::string::npos)
                emitWarning(*context, LintWarning::Code_LuaGuard, node->location, "Replace this with '%s'", guard.c_str());
            else
                emitWarning(*context, LintWarning::Code_LuaGuard, node->location, "Replace this with '%s if <condition>'", keyword);

            return true;
        }

        if (enabled.oneLineGuard)
            emitWarning(
                *context,
                LintWarning::Code_OneLineGuard,
                node->location,
                "Move this '%s' to a separate line: at the end of this one it's easy to miss",
                keyword
            );

        return true;
    }

    // The `or return` of a statement's whole value (asOrLeave), after a long expression on a line much longer than the
    // lines around the statement. The expression before the `or` is what a reader works through before reaching the exit,
    // so it decides; what follows the exit (a long error message) doesn't hide it.
    void checkInlineOrLeave(AstStat* stat, AstExpr* value)
    {
        // An expression before the `or` shorter than this leaves the exit in plain sight
        constexpr unsigned kMinOperandWidth = 50;
        // A line shorter than this reads fine whatever its neighbors look like
        constexpr unsigned kMinWidth = 60;
        // How much longer than the longest nearby line it has to be, in columns and as a ratio (3/2)
        constexpr unsigned kMinExtraColumns = 30;
        constexpr unsigned kRatioNumerator = 3;
        constexpr unsigned kRatioDenominator = 2;
        // The nearby lines: this many on each side, among the lines with code, outside the statement
        constexpr int kNeighbors = 2;

        AstExprBinary* orLeave = asOrLeave(value);
        if (!orLeave)
            return;

        AstExpr* right = orLeave->right;
        while (AstExprGroup* group = right->as<AstExprGroup>())
            right = group->expr;

        // broken before the `or` already
        unsigned line = right->location.begin.line;
        if (line != orLeave->left->location.end.line)
            return;

        // the operand starts and ends on the exit's line, checked above
        const Location& operand = orLeave->left->location;
        bool longOperand = operand.begin.line == line && operand.end.column - operand.begin.column >= kMinOperandWidth;
        if (!longOperand)
            return;

        auto it = lineWidths.find(line);
        if (it == lineWidths.end() || it->second < kMinWidth)
            return;

        unsigned width = it->second;
        unsigned nearby = 0;

        auto above = lineWidths.lower_bound(stat->location.begin.line);
        for (int i = 0; i < kNeighbors && above != lineWidths.begin(); ++i)
        {
            --above;
            nearby = std::max(nearby, above->second);
        }

        auto below = lineWidths.upper_bound(stat->location.end.line);
        for (int i = 0; i < kNeighbors && below != lineWidths.end(); ++i, ++below)
            nearby = std::max(nearby, below->second);

        bool muchLonger = nearby != 0 && width >= nearby + kMinExtraColumns && width * kRatioDenominator >= nearby * kRatioNumerator;
        if (!muchLonger)
            return;

        const char* keyword = "return";
        if (AstExprDo* leave = right->as<AstExprDo>(); leave && leave->body->body.size != 0)
        {
            AstStat* last = leave->body->body.data[leave->body->body.size - 1];
            if (const char* k = leaveKeyword(last))
                keyword = k;
        }

        emitWarning(
            *context,
            LintWarning::Code_InlineOrLeave,
            right->location,
            "Move 'or %s' to the next line, indented: it's easy to miss at the end of a line this long",
            keyword
        );
    }

    bool visit(AstStatIf* node) override
    {
        if (AstStatIf* elseif = node->elsebody ? node->elsebody->as<AstStatIf>() : nullptr)
            elseifs.insert(elseif);

        bool checked = node->isWhenGuard || node->isLeaveGuard || elseifs.count(node) != 0;
        if (!checked && !checkGuard(node))
            checkBlock(node, node->thenbody, "'if' statement");

        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        checkBlock(node, node->body, "'while' loop");
        return true;
    }

    bool visit(AstStatRepeat* node) override
    {
        checkBlock(node, node->body, "'repeat' loop");
        return true;
    }

    bool visit(AstStatFor* node) override
    {
        checkBlock(node, node->body, "'for' loop");
        return true;
    }

    bool visit(AstStatForIn* node) override
    {
        checkBlock(node, node->body, "'for' loop");
        return true;
    }

    bool visit(AstStatFunction* node) override
    {
        checkBlock(node, node->func->body, "function");
        return true;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        checkBlock(node, node->func->body, "function");
        return true;
    }

    bool visit(AstStatBlock* node) override
    {
        for (AstStat* stat : node->body)
        {
            // a `do ... end` block is a statement of the block around it
            if (AstStatBlock* block = stat->as<AstStatBlock>())
                checkBlock(block, block, "'do' block");

            if (enabled.confusingGuard)
                checkConfusingGuard(stat);

            if (!enabled.inlineOrLeave)
                continue;

            // ConfusingGuard covers a guard statement's length
            if (AstStatExpr* expr = stat->as<AstStatExpr>(); expr && !enabled.confusingGuard)
                checkInlineOrLeave(stat, expr->expr);
            else if (AstStatLocal* local = stat->as<AstStatLocal>())
                for (AstExpr* value : local->values)
                    checkInlineOrLeave(stat, value);
            else if (AstStatAssign* assign = stat->as<AstStatAssign>())
                for (AstExpr* value : assign->values)
                    checkInlineOrLeave(stat, value);
        }

        return true;
    }

    bool visit(AstExprTableComprehension* node) override
    {
        comprehensionDepth++;
        node->loop->visit(this);
        comprehensionDepth--;
        return false;
    }

    // a function expression's body is a new place where blocks are written as statements again
    bool visit(AstExprFunction* node) override
    {
        int outer = comprehensionDepth;
        comprehensionDepth = 0;
        node->body->visit(this);
        comprehensionDepth = outer;
        return false;
    }
};

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): OrReturnComma. An unparenthesized `or return a` takes one value, so in
// `local p, q = x or return a, b` or `f(x or return a, b)` the `b` is the list's next value, not a second value to
// return. Parenthesizing either reading silences it: `(x or return a), b` or `x or (return a, b)`.
class LintOrReturnComma : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintOrReturnComma pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    struct BareReturn
    {
        // `or`, `and` or `else`
        const char* introducer = nullptr;
        AstStatReturn* ret = nullptr;
    };

    // The unparenthesized `return` with a value that `expr` ends in, after `or`, `and` or `else`. In `x or y and return v`
    // it is the `and`'s.
    static std::optional<BareReturn> bareReturnOf(AstExpr* expr)
    {
        AstExpr* leave = nullptr;
        BareReturn result;
        if (AstExprBinary* binary = expr->as<AstExprBinary>(); binary && (binary->op == AstExprBinary::Or || binary->op == AstExprBinary::And))
        {
            // A parenthesized operand ends at its `)`, so only an unparenthesized one can end in a bare `return`
            AstExprBinary* inner = binary->right->as<AstExprBinary>();
            while (inner && (inner->op == AstExprBinary::Or || inner->op == AstExprBinary::And))
            {
                binary = inner;
                inner = binary->right->as<AstExprBinary>();
            }

            leave = binary->right;
            result.introducer = binary->op == AstExprBinary::And ? "and" : "or";
        }
        else if (AstExprIfElse* ifElse = expr->as<AstExprIfElse>())
        {
            leave = ifElse->falseExpr;
            result.introducer = "else";
        }

        AstExprDo* shorthand = leave ? leave->as<AstExprDo>() : nullptr;
        if (!shorthand || !shorthand->shorthand || shorthand->body->body.size != 1)
            return std::nullopt;

        result.ret = shorthand->body->body.data[0]->as<AstStatReturn>();
        if (!result.ret || result.ret->list.size == 0)
            return std::nullopt;

        return result;
    }

    // `expr` as written, or `fallback` when that's too long to quote in a message
    static std::string quote(AstNode* expr, const char* fallback)
    {
        constexpr size_t kMaxQuoteLength = 30;

        std::string text = toString(expr);
        return text.size() <= kMaxQuoteLength ? text : fallback;
    }

    // `describe(i)` says where the value after `list[i]` goes instead: "assigned to 'r'", "the next argument"
    template<typename Describe>
    void checkList(const AstArray<AstExpr*>& list, Describe describe)
    {
        // the last value has no comma after it
        for (size_t i = 0; i + 1 < list.size; ++i)
        {
            std::optional<BareReturn> bare = bareReturnOf(list.data[i]);
            if (!bare)
                continue;

            AstExpr* next = list.data[i + 1];
            std::string returned = bare->ret->list.size == 1 ? quote(bare->ret->list.data[0], "...") : "...";

            emitWarning(
                *context,
                LintWarning::Code_OrReturnComma,
                next->location,
                "'%s' is %s, not part of '%s return'; to return both, write '%s (return %s, %s)'",
                quote(next, "this").c_str(),
                describe(i + 1).c_str(),
                bare->introducer,
                bare->introducer,
                returned.c_str(),
                quote(next, "...").c_str()
            );
        }
    }

    bool visit(AstStatLocal* node) override
    {
        checkList(
            node->values,
            [&](size_t index)
            {
                if (index < node->vars.size)
                    return format("assigned to '%s'", node->vars.data[index]->name.value);
                return std::string("dropped");
            }
        );
        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        checkList(
            node->values,
            [&](size_t index)
            {
                if (index < node->vars.size)
                    return "assigned to '" + quote(node->vars.data[index], "the next variable") + "'";
                return std::string("dropped");
            }
        );
        return true;
    }

    bool visit(AstStatReturn* node) override
    {
        checkList(
            node->list,
            [](size_t)
            {
                return std::string("the next value of the outer 'return'");
            }
        );
        return true;
    }

    bool visit(AstExprCall* node) override
    {
        checkList(
            node->args,
            [](size_t)
            {
                return std::string("the next argument");
            }
        );
        return true;
    }
};

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): ReturnOnNextLine, OrContinue, MisleadingIndentation,
// AmbiguousContinuation and UnflippedGuard
class LintDoExpressions : AstVisitor
{
public:
    struct Enabled
    {
        bool returnOnNextLine = false;
        bool orContinue = false;
        bool misleadingIndentation = false;
        bool ambiguousContinuation = false;
        bool unflippedGuard = false;
    };

    LUAU_NOINLINE static void process(LintContext& context, Enabled enabled)
    {
        LintDoExpressions pass;
        pass.context = &context;
        pass.enabled = enabled;

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    Enabled enabled;

    // The `do` expressions around the current position in this function, innermost last; true for one written as
    // `x or return v`
    std::vector<bool> doExprs;
    // Loops around the current position in this function: `or do continue` is only a fix inside one
    int loopDepth = 0;
    // Where the statements around the current position start, innermost last
    std::vector<Position> statementStarts;

    bool visit(AstStatBlock* node) override
    {
        for (size_t i = 0; i < node->body.size; ++i)
        {
            AstStat* stat = node->body.data[i];
            if (enabled.unflippedGuard)
                checkUnflippedGuard(stat, node->body, i + 1);

            statementStarts.push_back(stat->location.begin);
            stat->visit(this);
            statementStarts.pop_back();
        }

        return false;
    }

    // What a guard leaves a local as, when that is a single value: after `x == nil or return`, `x` is nil
    struct PinnedLocal
    {
        AstLocal* local = nullptr;
        // The value as a message names it: `nil`, `false`, `nil or false` or `""`
        const char* value = nullptr;
        // Pinned to a falsy value by a truthiness test (`not x`), rather than to one value by a comparison
        bool falsy = false;
    };

    // `nil`, `false` or `""`: the values a guard usually leaves on, so leaving on anything else is likely a mistake
    static const char* emptyValueName(AstExpr* expr)
    {
        if (expr->is<AstExprConstantNil>())
            return "nil";
        if (AstExprConstantBool* boolean = expr->as<AstExprConstantBool>(); boolean && !boolean->value)
            return "false";
        if (AstExprConstantString* string = expr->as<AstExprConstantString>(); string && string->value.size == 0)
            return "\"\"";
        return nullptr;
    }

    // `x == nil`, `nil == x` and the like: the local compared and the empty value it is compared with
    static std::optional<std::pair<AstExprLocal*, AstExpr*>> comparedWithEmpty(AstExprBinary* comparison)
    {
        AstExprLocal* left = withoutGroups(comparison->left)->as<AstExprLocal>();
        AstExprLocal* right = withoutGroups(comparison->right)->as<AstExprLocal>();

        if (left && emptyValueName(comparison->right))
            return std::make_pair(left, comparison->right);
        if (right && emptyValueName(comparison->left))
            return std::make_pair(right, comparison->left);
        return std::nullopt;
    }

    // The local a guard leaves as a single empty value, if any. `continuesWhenTruthy` is how the guard reads `condition`:
    // `condition or return` continues when it's truthy; `condition and return` and `if condition then return end` when it's
    // falsy. So `x or return` pins nothing, `not x or return` and `if x then return end` pin `x` to a falsy value, and
    // `x == nil or return` and `if x ~= nil then return end` pin it to nil.
    static std::optional<PinnedLocal> pinnedByGuard(AstExpr* condition, bool continuesWhenTruthy)
    {
        condition = withoutGroups(condition);
        PinnedLocal result;

        AstExprLocal* tested = nullptr;
        if (continuesWhenTruthy)
        {
            AstExprUnary* negation = condition->as<AstExprUnary>();
            if (negation && negation->op == AstExprUnary::Op::Not)
                tested = withoutGroups(negation->expr)->as<AstExprLocal>();
        }
        else
        {
            tested = condition->as<AstExprLocal>();
        }

        if (tested)
        {
            result.local = tested->local;
            result.value = "nil or false";
            result.falsy = true;
            return result;
        }

        AstExprBinary* comparison = condition->as<AstExprBinary>();
        AstExprBinary::Op pinningOp = continuesWhenTruthy ? AstExprBinary::CompareEq : AstExprBinary::CompareNe;
        if (!comparison || comparison->op != pinningOp)
            return std::nullopt;

        std::optional<std::pair<AstExprLocal*, AstExpr*>> compared = comparedWithEmpty(comparison);
        if (!compared)
            return std::nullopt;

        result.local = compared->first->local;
        result.value = emptyValueName(compared->second);
        return result;
    }

    struct FindRead : AstVisitor
    {
        AstLocal* local = nullptr;
        bool found = false;

        bool visit(AstExprLocal* node) override
        {
            found = found || node->local == local;
            return !found;
        }
    };

    // Does a statement from `body[next]` on read `local`? An assignment to it ends the search: what follows reads the new value.
    static bool readLater(AstLocal* local, const AstArray<AstStat*>& body, size_t next)
    {
        for (size_t i = next; i < body.size; ++i)
        {
            FindRead read;
            read.local = local;

            AstStatAssign* assign = body.data[i]->as<AstStatAssign>();
            if (!assign)
            {
                body.data[i]->visit(&read);
                if (read.found)
                    return true;
                continue;
            }

            bool reassigned = false;
            for (AstExpr* value : assign->values)
                value->visit(&read);
            for (AstExpr* var : assign->vars)
            {
                AstExprLocal* target = var->as<AstExprLocal>();
                if (target && target->local == local)
                    reassigned = true;
                else
                    var->visit(&read);
            }

            if (read.found)
                return true;
            if (reassigned)
                return false;
        }

        return false;
    }

    // `name == "" or continue` where `name ~= "" or continue` was meant, and `if name ~= "" then continue end` where `==`
    // was: the guard leaves on every useful value, so the local can only be empty after it, yet the code after it uses it
    void checkUnflippedGuard(AstStat* stat, const AstArray<AstStat*>& body, size_t next)
    {
        // A suggestion longer than this is described instead of quoted
        constexpr size_t kMaxSuggestionLength = 80;

        AstExpr* condition = nullptr;
        AstNode* leave = nullptr;
        std::optional<PinnedLocal> pinned;
        bool ifGuard = false;
        bool leaveGuard = false;

        if (AstStatIf* ifStat = stat->as<AstStatIf>())
        {
            bool guardShape = !ifStat->elsebody && ifStat->clauses.size == 0 && ifStat->thenbody->body.size == 1;
            AstStat* only = guardShape ? ifStat->thenbody->body.data[0] : nullptr;
            bool leaves = only && (only->is<AstStatReturn>() || only->is<AstStatBreak>() || only->is<AstStatContinue>());
            if (!leaves)
                return;

            condition = ifStat->condition;
            leave = only;
            ifGuard = true;
            leaveGuard = ifStat->isLeaveGuard;
            pinned = pinnedByGuard(condition, /* continuesWhenTruthy= */ false);
        }
        else if (AstStatExpr* statExpr = stat->as<AstStatExpr>())
        {
            AstExprBinary* guard = asLeaveGuard(statExpr->expr);
            if (!guard)
                return;

            condition = guard->left;
            leave = guard->right;
            pinned = pinnedByGuard(condition, guard->op == AstExprBinary::Or);
        }

        if (!pinned || !readLater(pinned->local, body, next))
            return;

        // `not cached or return cached` returns the local when it's set, on purpose
        FindRead leaveRead;
        leaveRead.local = pinned->local;
        leave->visit(&leaveRead);
        if (leaveRead.found)
            return;

        // The fix leaves when the local is empty: an `if` or a leave-first guard tests for that, `or` for the opposite
        std::string name = pinned->local->name.value;
        std::string emptyTest = pinned->falsy ? "not " + name : name + " == " + pinned->value;
        std::string flipped;
        if (leaveGuard)
            flipped = toString(leave) + " if " + emptyTest;
        else if (ifGuard)
            flipped = "if " + emptyTest + " then";
        else
            flipped = (pinned->falsy ? name : name + " ~= " + pinned->value) + " or " + toString(leave);

        std::string question = flipped.size() <= kMaxSuggestionLength ? "Did you mean '" + flipped + "'?" : "Did you mean to flip this condition?";
        emitWarning(
            *context,
            LintWarning::Code_UnflippedGuard,
            condition->location,
            "%s '%s' is always %s after this guard, but the code below uses it",
            question.c_str(),
            name.c_str(),
            pinned->value
        );
    }

    // A statement can start with `-` or a string in a Luwu file (`-n < 0 or break`), but a line starting with one still
    // continues the expression above it, as everywhere in Lua. Indented no deeper than the statement it continues, the
    // line reads as a new statement. `operand` is the code that starts the line, after the `-` if there is one.
    void checkContinuation(AstExpr* continued, AstExpr* operand, unsigned int extraColumns, const std::string& reading)
    {
        checkContinuation(continued->location, operand, extraColumns, reading);
    }

    // `continued` is the code the line continues, such as a `try` keyword
    void checkContinuation(const Location& continued, AstExpr* operand, unsigned int extraColumns, const std::string& reading)
    {
        if (statementStarts.empty() || continued.end.line >= operand->location.begin.line)
            return;

        // A line that doesn't parse as an operand (`x -` with `local` below it) is code being typed, which the parser
        // already reports
        bool operandParsed = !operand->is<AstExprError>();
        if (!operandParsed)
            return;

        if (operand->location.begin.column > statementStarts.back().column + extraColumns)
            return;

        Location line = operand->location;
        if (line.end.line != line.begin.line)
            line.end = line.begin;

        emitWarning(
            *context,
            LintWarning::Code_AmbiguousContinuation,
            line,
            "This line continues the expression above it as %s; to start a new statement here, end line %d with ';'",
            reading.c_str(),
            continued.end.line + 1
        );
    }

    bool luwuFile() const
    {
        return !context->module || context->module->language == Language::Luwu;
    }

    bool visit(AstExprCall* node) override
    {
        AstExpr* argument = node->args.size == 1 ? node->args.data[0] : nullptr;
        bool stringArgument = argument && (argument->is<AstExprConstantString>() || argument->is<AstExprInterpString>());
        if (enabled.ambiguousContinuation && stringArgument && luwuFile())
        {
            std::string callee = toString(node->func);
            std::string reading = callee.size() <= kMaxContinuationQuote ? "a call to '" + callee + "'" : "a call";
            checkContinuation(node->func, node->args.data[0], 0, reading);
        }

        return true;
    }

    // The longest code a continuation warning quotes
    static constexpr size_t kMaxContinuationQuote = 40;

    // Luwu try expressions: `try` at the end of a line takes the expression on the next one
    bool visit(AstExprTry* node) override
    {
        if (enabled.ambiguousContinuation && luwuFile())
            checkContinuation(node->tryLocation, node->expr, 0, "a 'try' expression");

        return true;
    }

    bool visitLoopBody(AstStatBlock* body)
    {
        loopDepth++;
        body->visit(this);
        loopDepth--;
        return false;
    }

    bool visit(AstStatWhile* node) override
    {
        node->visitCondition(this);
        return visitLoopBody(node->body);
    }

    bool visit(AstStatRepeat* node) override
    {
        visitLoopBody(node->body);
        node->condition->visit(this);
        return false;
    }

    bool visit(AstStatFor* node) override
    {
        node->from->visit(this);
        node->to->visit(this);
        if (node->step)
            node->step->visit(this);
        return visitLoopBody(node->body);
    }

    bool visit(AstStatForIn* node) override
    {
        for (AstExpr* value : node->values)
            value->visit(this);
        return visitLoopBody(node->body);
    }

    // A comprehension's outermost `for` clause isn't in a block, so it's recorded here like a statement. It's what the
    // `do` of `for ... do` is indented against.
    bool visit(AstExprTableComprehension* node) override
    {
        statementStarts.push_back(node->loop->location.begin);
        node->loop->visit(this);
        statementStarts.pop_back();
        return false;
    }
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a match expression's arm starts its line like a
    // statement, so a `do` in `else do` is indented against the arm's keyword
    bool visit(AstExprMatch* node) override
    {
        if (node->subject.declaration)
            node->subject.declaration->visit(this);
        else
            node->subject.value->visit(this);

        for (const AstMatchArm& arm : node->writtenArms())
        {
            statementStarts.push_back(arm.keywordLocation.begin);
            arm.visitCondition(this);
            if (arm.value)
                arm.value->visit(this);
            statementStarts.pop_back();
        }
        return false;
    }

    bool visit(AstExprDo* node) override
    {
        if (enabled.misleadingIndentation && !node->shorthand)
            checkIndentation(node, startLineColumn(node->location.begin));

        doExprs.push_back(node->shorthand);
        node->body->visit(this);
        doExprs.pop_back();

        return false;
    }

    bool visit(AstExprFunction* node) override
    {
        std::vector<bool> outer;
        std::swap(outer, doExprs);
        int outerLoopDepth = loopDepth;
        loopDepth = 0;

        node->body->visit(this);

        std::swap(outer, doExprs);
        loopDepth = outerLoopDepth;

        return false;
    }

    static const char* terminatorKeyword(AstStat* stat)
    {
        if (stat->is<AstStatReturn>())
            return "return";
        if (stat->is<AstStatGive>())
            return "give";
        if (stat->is<AstStatBreak>())
            return "break";
        if (stat->is<AstStatContinue>())
            return "continue";
        return nullptr;
    }

    // Where the line holding `position` is indented, as far as the statements around it tell: the first of them that starts
    // on that line (a comprehension's `when` clauses and `for` start on lines of their own), or `position` itself
    unsigned int startLineColumn(Position position) const
    {
        for (const Position& start : statementStarts)
        {
            if (start.line == position.line)
                return std::min(start.column, position.column);
        }
        return position.column;
    }

    // A `do` expression ends at its first `give`, `return`, `break` or `continue`, wherever that is. Typed above existing
    // code, an unfinished `do` takes that code as its block, up to the next `return`. A line in the block indented no
    // deeper than the line the `do` is on reads as code after it, so it is pointed out with the `do` and the
    // keyword that ends it. Only the last statement may be outdented without a warning: some people indent the final
    // `give` or `return` like the code around the expression.
    void checkIndentation(AstExprDo* node, unsigned int startColumn)
    {
        AstArray<AstStat*> body = node->body->body;
        if (body.size == 0)
            return;

        AstStat* last = body.data[body.size - 1];
        const char* keyword = terminatorKeyword(last);
        if (!keyword)
            return;

        unsigned int doLine = node->location.begin.line;
        AstStat* outdented = nullptr;

        for (size_t i = 0; i + 1 < body.size && !outdented; i++)
        {
            Position begin = body.data[i]->location.begin;
            if (begin.line > doLine && begin.column <= startColumn)
                outdented = body.data[i];
        }

        if (!outdented)
            return;

        // Only the statement's first line, so the rest of the block isn't painted with it
        Location line = outdented->location;
        if (line.end.line != line.begin.line)
            line.end = line.begin;

        Position doBegin = node->location.begin;
        Position lastBegin = last->location.begin;
        Location doKeyword(doBegin, Position(doBegin.line, doBegin.column + 2));
        Location endKeyword(lastBegin, Position(lastBegin.line, lastBegin.column + unsigned(strlen(keyword))));

        emitWarning(
            *context,
            LintWarning::Code_MisleadingIndentation,
            line,
            "This line is in the 'do' expression on line %d, but is indented like the code after it",
            doLine + 1
        );

        for (const Location& location : {doKeyword, endKeyword})
            emitWarning(
                *context,
                LintWarning::Code_MisleadingIndentation,
                location,
                "The '%s' on line %d ends the 'do' expression on line %d",
                keyword,
                lastBegin.line + 1,
                doLine + 1
            );
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a match statement laid out so its lines read as
    // belonging to something else. Its arms line up at the `match`'s indent or past it, each arm's block is indented past
    // its arm, and its `end`s line up with what they close. Indented arms close with an `end` at their indent and another
    // at the `match`'s.
    bool visit(AstStatMatch* node) override
    {
        if (enabled.misleadingIndentation)
            checkMatchIndentation(node);
        return true;
    }

    static const char* armKeyword(const AstMatchArm& arm)
    {
        switch (arm.kind)
        {
        case AstMatchArm::Case:
            return "case";
        case AstMatchArm::When:
            return "when";
        case AstMatchArm::Else:
        case AstMatchArm::TryElse:
            return "else";
        case AstMatchArm::Catch:
            return "catch";
        case AstMatchArm::TryThen:
            return "then";
        case AstMatchArm::TryOk:
            break;
        }
        return "case";
    }

    // The keyword that starts the statement around some arms
    static const char* armsOpener(const AstStatMatch* node)
    {
        return node->subject.tried ? "try" : "match";
    }

    // Where an `end` balancing the last arm would go, one line up: the arms' indent on the last arm's last line, as wide as
    // `end`
    static Location balancingEndAbove(const AstMatchArm& arm, unsigned int armsColumn)
    {
        unsigned int line = arm.keywordLocation.end.line;
        if (arm.body && arm.body->body.size > 0)
            line = arm.body->body.data[arm.body->body.size - 1]->location.end.line;
        return Location(Position(line, armsColumn), Position(line, armsColumn + 3));
    }

    void checkMatchIndentation(AstStatMatch* node)
    {
        if (node->arms.size == 0)
            return;

        Position matchBegin = node->location.begin;
        unsigned int matchColumn = startLineColumn(matchBegin);

        // Luwu try expressions: the block after the `then` of `try const x = e then` is indented past the `try`
        bool startsWithThen = node->arms.data[0].kind == AstMatchArm::TryThen;
        if (startsWithThen)
            checkMatchArmBody(node->arms.data[0], node->location);
        if (startsWithThen && node->arms.size == 1)
            return;

        const AstMatchArm& first = node->arms.data[startsWithThen ? 1 : 0];
        // arms written on the `match`'s line have no indent to compare
        if (first.keywordLocation.begin.line == matchBegin.line)
            return;

        unsigned int armsColumn = first.keywordLocation.begin.column;
        bool armsAligned = checkMatchArms(node, matchColumn, armsColumn);
        if (!armsAligned || !node->hasEnd)
            return;

        Position endEnd = node->location.end;
        Location endKeyword(Position(endEnd.line, endEnd.column - 3), endEnd);
        unsigned int endColumn = endKeyword.begin.column;
        bool armsIndented = armsColumn > matchColumn;

        if (node->armsEndLocation)
        {
            if (node->armsEndLocation->begin.column != armsColumn)
                emitWarning(
                    *context,
                    LintWarning::Code_MisleadingIndentation,
                    *node->armsEndLocation,
                    "This 'end' closes the arms of the '%s' on line %d; line it up with the arms",
                    armsOpener(node),
                    matchBegin.line + 1
                );
        }
        else if (armsIndented && endColumn == matchColumn)
        {
            emitWarning(
                *context,
                LintWarning::Code_MisleadingIndentation,
                balancingEndAbove(node->arms.data[node->arms.size - 1], armsColumn),
                "Consider putting an extra 'end' under here to visually balance the last case when indented or unindent all cases to "
                "align with the '%s' keyword on line %d",
                armsOpener(node),
                matchBegin.line + 1
            );
        }
        else if (armsIndented && endColumn == armsColumn)
        {
            emitWarning(
                *context,
                LintWarning::Code_MisleadingIndentation,
                endKeyword,
                "This 'end' closes the '%s' on line %d; add another 'end' below it at the indent of the '%s', or unindent this one",
                armsOpener(node),
                matchBegin.line + 1,
                armsOpener(node)
            );
        }
        else if (endColumn != matchColumn)
        {
            emitWarning(
                *context,
                LintWarning::Code_MisleadingIndentation,
                endKeyword,
                "This 'end' closes the '%s' on line %d; line it up with the '%s'",
                armsOpener(node),
                matchBegin.line + 1,
                armsOpener(node)
            );
        }
    }

    // Reports arms left of the `match` or out of line with the first arm, and the first line of each arm's block that isn't
    // indented past its arm. Returns whether every arm lines up.
    bool checkMatchArms(AstStatMatch* node, unsigned int matchColumn, unsigned int armsColumn)
    {
        unsigned int matchLine = node->location.begin.line;
        bool aligned = true;
        for (const AstMatchArm& arm : node->arms)
        {
            if (arm.kind == AstMatchArm::TryThen)
                continue;

            Position armBegin = arm.keywordLocation.begin;
            if (armBegin.column < matchColumn)
            {
                aligned = false;
                emitWarning(
                    *context,
                    LintWarning::Code_MisleadingIndentation,
                    arm.keywordLocation,
                    "This '%s' is left of the '%s' on line %d; indent it to the column of the '%s' or one level past it",
                    armKeyword(arm),
                    armsOpener(node),
                    matchLine + 1,
                    armsOpener(node)
                );
            }
            else if (armBegin.column != armsColumn)
            {
                aligned = false;
                emitWarning(
                    *context,
                    LintWarning::Code_MisleadingIndentation,
                    arm.keywordLocation,
                    "This '%s' isn't lined up with the first arm of the '%s' on line %d; indent it like that arm",
                    armKeyword(arm),
                    armsOpener(node),
                    matchLine + 1
                );
            }

            checkMatchArmBody(arm, arm.keywordLocation);
        }
        return aligned;
    }

    // `opener` is where the arm starts, or the `try` for the arm after `try const x = e`
    void checkMatchArmBody(const AstMatchArm& arm, const Location& opener)
    {
        if (!arm.body)
            return;

        Position armBegin = opener.begin;
        for (AstStat* stat : arm.body->body)
        {
            Position begin = stat->location.begin;
            if (begin.line == armBegin.line || begin.column > armBegin.column)
                continue;

            Location line = stat->location;
            if (line.end.line != line.begin.line)
                line.end = line.begin;
            emitWarning(
                *context,
                LintWarning::Code_MisleadingIndentation,
                line,
                "This line is in the '%s' on line %d, but is indented like the arms; indent it past that '%s'",
                armKeyword(arm),
                armBegin.line + 1,
                armKeyword(arm)
            );
            return;
        }
    }

    // `return`'s values may start on the next line, as everywhere in Lua. In a `do` expression the `return` is often meant
    // to have no value, and then whatever starts the next line becomes the value to return.
    bool visit(AstStatReturn* node) override
    {
        if (!enabled.returnOnNextLine || doExprs.empty() || node->list.size == 0)
            return true;

        AstExpr* first = node->list.data[0];
        if (first->location.begin.line == node->location.begin.line)
            return true;

        emitWarning(
            *context,
            LintWarning::Code_ReturnOnNextLine,
            first->location,
            "This is the value 'return' returns, since it starts on the line after it; if 'return' should have no value, write %s",
            doExprs.back() ? "'(return)'" : "'(do return)'"
        );

        return true;
    }

    bool visit(AstExprBinary* node) override
    {
        if (enabled.ambiguousContinuation && node->op == AstExprBinary::Sub && luwuFile())
        {
            std::string subtraction = toString(node->left) + " - " + toString(node->right);
            std::string reading = subtraction.size() <= kMaxContinuationQuote ? "'" + subtraction + "'" : "a subtraction";
            // the operand starts after the `-` and maybe a space
            checkContinuation(node->left, node->right, 2, reading);
        }

        if (!enabled.orContinue || node->op != AstExprBinary::Or || loopDepth == 0)
            return true;

        AstExprGlobal* global = node->right->as<AstExprGlobal>();
        if (global && global->name == "continue")
            emitWarning(
                *context,
                LintWarning::Code_OrContinue,
                global->location,
                "'continue' here reads a global variable named 'continue', since this module uses that name; to continue the loop, write 'or do continue'"
            );

        return true;
    }
};

class LintComparisonPrecedence : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintComparisonPrecedence pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    static bool isEquality(AstExprBinary::Op op)
    {
        return op == AstExprBinary::CompareNe || op == AstExprBinary::CompareEq;
    }

    static bool isNot(AstExpr* node)
    {
        AstExprUnary* expr = node->as<AstExprUnary>();

        return expr && expr->op == AstExprUnary::Op::Not;
    }

    bool visit(AstExprBinary* node) override
    {
        if (!isComparison(node->op))
            return true;

        // not X == Y; we silence this for not X == not Y as it's likely an intentional boolean comparison
        if (isNot(node->left) && !isNot(node->right))
        {
            std::string op = toString(node->op);

            if (isEquality(node->op))
                emitWarning(
                    *context,
                    LintWarning::Code_ComparisonPrecedence,
                    node->location,
                    "not X %s Y is equivalent to (not X) %s Y; consider using X %s Y, or add parentheses to silence",
                    op.c_str(),
                    op.c_str(),
                    node->op == AstExprBinary::CompareEq ? "~=" : "=="
                );
            else
                emitWarning(
                    *context,
                    LintWarning::Code_ComparisonPrecedence,
                    node->location,
                    "not X %s Y is equivalent to (not X) %s Y; add parentheses to silence",
                    op.c_str(),
                    op.c_str()
                );
        }
        else if (AstExprBinary* left = node->left->as<AstExprBinary>(); left && isComparison(left->op))
        {
            std::string lop = toString(left->op);
            std::string rop = toString(node->op);

            if (isEquality(left->op) || isEquality(node->op))
                emitWarning(
                    *context,
                    LintWarning::Code_ComparisonPrecedence,
                    node->location,
                    "X %s Y %s Z is equivalent to (X %s Y) %s Z; add parentheses to silence",
                    lop.c_str(),
                    rop.c_str(),
                    lop.c_str(),
                    rop.c_str()
                );
            else
                emitWarning(
                    *context,
                    LintWarning::Code_ComparisonPrecedence,
                    node->location,
                    "X %s Y %s Z is equivalent to (X %s Y) %s Z; did you mean X %s Y and Y %s Z?",
                    lop.c_str(),
                    rop.c_str(),
                    lop.c_str(),
                    rop.c_str(),
                    lop.c_str(),
                    rop.c_str()
                );
        }

        return true;
    }

    // Luwu Comparison Chaining: `not X < Y < Z` compares `not X`, as `not X < Y` does
    bool visit(AstExprCompareChain* node) override
    {
        if (isNot(node->operands.data[0]) && !isNot(node->operands.data[1]))
        {
            std::string op = toString(node->ops.data[0]);

            emitWarning(
                *context,
                LintWarning::Code_ComparisonPrecedence,
                node->comparisonLocation(0),
                "not X %s Y is equivalent to (not X) %s Y; add parentheses to silence",
                op.c_str(),
                op.c_str()
            );
        }

        return true;
    }
};

static void fillBuiltinGlobals(LintContext& context, const AstNameTable& names, const ScopePtr& env)
{
    ScopePtr current = env;
    while (true)
    {
        for (auto& [global, binding] : current->bindings)
        {
            AstName name = names.get(global.c_str());

            if (name.value)
            {
                auto& g = context.builtinGlobals[name];
                g.type = binding.typeId;
                if (binding.deprecated)
                    g.deprecated = binding.deprecatedSuggestion.c_str();
            }
        }

        if (current->parent)
            current = current->parent;
        else
            break;
    }
}

static const char* fuzzyMatch(std::string_view str, const char* const* array, size_t size)
{
    if (FInt::LuauSuggestionDistance == 0)
        return nullptr;

    size_t bestDistance = FInt::LuauSuggestionDistance;
    size_t bestMatch = size;

    for (size_t i = 0; i < size; ++i)
    {
        size_t ed = editDistance(str, array[i]);

        if (ed <= bestDistance)
        {
            bestDistance = ed;
            bestMatch = i;
        }
    }

    return bestMatch < size ? array[bestMatch] : nullptr;
}

// Luwu: where a `--!` comment's content from `offset` to its end is in the file. The content starts after the `--!`.
static Location directiveWord(const HotComment& hc, size_t offset)
{
    const Position content{hc.location.begin.line, hc.location.begin.column + 3};
    const Position word{content.line, content.column + unsigned(offset)};
    return Location{word, Position{content.line, content.column + unsigned(hc.content.size())}};
}

static void lintComments(LintContext& context, const std::vector<HotComment>& hotcomments)
{
    bool seenMode = false;

    for (const HotComment& hc : hotcomments)
    {
        // Luwu: `--@[nolint(...)]` is checked where it's applied, by LintScopeCollector
        if (hc.attribute)
            continue;

        // We reserve --!<space> for various informational (non-directive) comments
        if (hc.content.empty() || hc.content[0] == ' ' || hc.content[0] == '\t')
            continue;

        if (!hc.header)
        {
            emitWarning(
                context,
                LintWarning::Code_CommentDirective,
                hc.location,
                "Comment directive is ignored because it is placed after the first non-comment token"
            );
        }
        else
        {
            size_t space = hc.content.find_first_of(" \t");
            std::string_view first = std::string_view(hc.content).substr(0, space);

            if (first == "nolint")
            {
                size_t notspace = hc.content.find_first_not_of(" \t", space);

                if (space == std::string::npos || notspace == std::string::npos)
                {
                    // disables all lints
                }
                // Luwu: `All` is not a lint, but `--!nolint All` is valid
                else if (!LintWarning::isAllName(hc.content.c_str() + notspace) &&
                         LintWarning::parseName(hc.content.c_str() + notspace) == LintWarning::Code_Unknown)
                {
                    const char* rule = hc.content.c_str() + notspace;

                    // skip Unknown
                    if (const char* suggestion = fuzzyMatch(rule, kWarningNames + 1, LintWarning::Code__Count - 1))
                    {
                        LintWarning* warning = emitWarning(
                            context,
                            LintWarning::Code_CommentDirective,
                            hc.location,
                            "nolint directive refers to unknown lint rule '%s'; did you mean '%s'?",
                            rule,
                            suggestion
                        );
                        suggestReplacing(warning, directiveWord(hc, notspace), rule, suggestion);
                    }
                    else
                        emitWarning(
                            context, LintWarning::Code_CommentDirective, hc.location, "nolint directive refers to unknown lint rule '%s'", rule
                        );
                }
            }
            // Luwu: `--!lint Name` turns on a lint that's off by default
            else if (first == "lint")
            {
                size_t notspace = hc.content.find_first_not_of(" \t", space);
                const char* rule = notspace == std::string::npos ? nullptr : hc.content.c_str() + notspace;

                if (space == std::string::npos || !rule)
                    emitWarning(
                        context,
                        LintWarning::Code_CommentDirective,
                        hc.location,
                        "lint directive needs the lint to turn on, like '--!lint ConstLocal'"
                    );
                else if (LintWarning::isAllName(rule))
                    emitWarning(
                        context,
                        LintWarning::Code_CommentDirective,
                        hc.location,
                        "'All' can only turn lints off; name the lint to turn on, like '--!lint ConstLocal'"
                    );
                else if (LintWarning::parseName(rule) == LintWarning::Code_Unknown)
                {
                    if (const char* suggestion = fuzzyMatch(rule, kWarningNames + 1, LintWarning::Code__Count - 1))
                    {
                        LintWarning* warning = emitWarning(
                            context,
                            LintWarning::Code_CommentDirective,
                            hc.location,
                            "lint directive refers to unknown lint rule '%s'; did you mean '%s'?",
                            rule,
                            suggestion
                        );
                        suggestReplacing(warning, directiveWord(hc, notspace), rule, suggestion);
                    }
                    else
                        emitWarning(
                            context, LintWarning::Code_CommentDirective, hc.location, "lint directive refers to unknown lint rule '%s'", rule
                        );
                }
            }
            else if (first == "nocheck" || first == "nonstrict" || first == "strict")
            {
                if (space != std::string::npos)
                    emitWarning(
                        context,
                        LintWarning::Code_CommentDirective,
                        hc.location,
                        "Comment directive with the type checking mode has extra symbols at the end of the line"
                    );
                else if (seenMode)
                    emitWarning(
                        context,
                        LintWarning::Code_CommentDirective,
                        hc.location,
                        "Comment directive with the type checking mode has already been used"
                    );
                else
                    seenMode = true;
            }
            else if (first == "optimize")
            {
                size_t notspace = hc.content.find_first_not_of(" \t", space);

                if (space == std::string::npos || notspace == std::string::npos)
                    emitWarning(context, LintWarning::Code_CommentDirective, hc.location, "optimize directive requires an optimization level");
                else
                {
                    const char* level = hc.content.c_str() + notspace;

                    if (strcmp(level, "0") != 0 && strcmp(level, "1") != 0 && strcmp(level, "2") != 0)
                        emitWarning(
                            context,
                            LintWarning::Code_CommentDirective,
                            hc.location,
                            "optimize directive uses unknown optimization level '%s', 0..2 expected",
                            level
                        );
                }
            }
            else if (first == "native")
            {
                if (space != std::string::npos)
                    emitWarning(
                        context, LintWarning::Code_CommentDirective, hc.location, "native directive has extra symbols at the end of the line"
                    );
            }
            else if (first == "trust")
            {
                // Luwu Classes (rfcs/classes): the directive only counts when the embedder allows it (see
                // DebugLuwuCompilerTrustsTypeAnnotations in Compiler.cpp).
                if (space != std::string::npos)
                    emitWarning(
                        context, LintWarning::Code_CommentDirective, hc.location, "trust directive has extra symbols at the end of the line"
                    );
                else if (!FFlag::DebugLuwuCompilerTrustsTypeAnnotations)
                    emitWarning(
                        context,
                        LintWarning::Code_CommentDirective,
                        hc.location,
                        "trust directive has no effect because DebugLuwuCompilerTrustsTypeAnnotations is disabled"
                    );
            }
            else
            {
                if (const char* suggestion = fuzzyMatch(first, kCommentDirectives, std::size(kCommentDirectives)))
                {
                    LintWarning* warning = emitWarning(
                        context,
                        LintWarning::Code_CommentDirective,
                        hc.location,
                        "Unknown comment directive '%.*s'; did you mean '%s'?",
                        int(first.size()),
                        first.data(),
                        suggestion
                    );
                    suggestReplacing(warning, startOf(directiveWord(hc, 0), first.size()), std::string(first), suggestion);
                }
                else
                    emitWarning(
                        context, LintWarning::Code_CommentDirective, hc.location, "Unknown comment directive '%.*s'", int(first.size()), first.data()
                    );
            }
        }
    }
}

// Whether the module's header has the `--!<name>` directive
static bool hasHeaderCommentDirective(const std::vector<HotComment>& hotcomments, std::string_view name)
{
    for (const HotComment& hc : hotcomments)
    {
        if (hc.content.empty() || hc.content[0] == ' ' || hc.content[0] == '\t')
            continue;

        if (hc.header)
        {
            size_t space = hc.content.find_first_of(" \t");
            std::string_view first = std::string_view(hc.content).substr(0, space);

            if (first == name)
                return true;
        }
    }

    return false;
}

static bool hasNativeCommentDirective(const std::vector<HotComment>& hotcomments)
{
    return hasHeaderCommentDirective(hotcomments, "native");
}

// Luwu: `--!optimize 2` or `--!native` at the top of the module
static bool asksForSpeed(const std::vector<HotComment>& hotcomments)
{
    if (hasNativeCommentDirective(hotcomments))
        return true;

    for (const HotComment& hc : hotcomments)
    {
        if (hc.header && hc.content.rfind("optimize", 0) == 0)
        {
            std::string_view level = std::string_view(hc.content).substr(strlen("optimize"));
            while (!level.empty() && (level.front() == ' ' || level.front() == '\t'))
                level.remove_prefix(1);
            if (level == "2")
                return true;
        }
    }

    return false;
}

// Luwu: a visitor told about every assignment target: `x` in `x = v` and in `x += v`
struct AssignmentTargetVisitor : AstVisitor
{
    virtual void assigned(AstExpr* target) = 0;

    bool visit(AstStatAssign* node) override
    {
        for (AstExpr* var : node->vars)
            assigned(var);
        return true;
    }

    bool visit(AstStatCompoundAssign* node) override
    {
        assigned(node->var);
        return true;
    }

    bool visit(AstStatOkAssign* node) override
    {
        assigned(node->var);
        return true;
    }
};

// Luwu: `x ~= nil` where `x` can be `none` but never `nil` is always true, and almost certainly meant
// `x ~= none`; likewise `x ~= none` where `x` can be `nil` but never `none`. Both are falsy, so the two
// are easy to mix up, and the comparison silently lets the other one through.
class LintNilNoneComparison : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintNilNoneComparison pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    struct Nullish
    {
        bool nil = false;
        bool none = false;
        // Whether it can also be `false`, which decides whether `if x then` means the same as the fix.
        bool canBeFalse = false;
    };

    // `if`/`while` conditions, and the keyword that introduces each, so the fix can also be offered as
    // a plain truthiness test.
    DenseHashMap<AstExpr*, const char*> conditions{nullptr};

    bool visit(AstStatIf* node) override
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain's first expression may be a binding's value, not a test
        if (node->clauses.size == 0)
            conditions[unwrapGroup(node->condition)] = "if";
        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): as for `if`
        if (node->clauses.size == 0)
            conditions[unwrapGroup(node->condition)] = "while";
        return true;
    }

    // Which of `nil` and `none` a value of `ty` can be. False when the type can't say (`any`,
    // `unknown`, generics, anything unsolved), since then neither comparison is known to be useless.
    static bool collect(TypeId ty, Nullish& out)
    {
        ty = follow(ty);

        // The iterator flattens nested unions and skips cycles, so no option is itself a union.
        if (const UnionType* u = get<UnionType>(ty))
        {
            for (TypeId option : u)
            {
                if (!collect(option, out))
                    return false;
            }
            return true;
        }

        if (const PrimitiveType* primitive = get<PrimitiveType>(ty))
        {
            if (primitive->type == PrimitiveType::NilType)
                out.nil = true;
            else if (primitive->type == PrimitiveType::NoneType)
                out.none = true;
            else if (primitive->type == PrimitiveType::Boolean)
                out.canBeFalse = true;
            return true;
        }

        if (const SingletonType* singleton = get<SingletonType>(ty))
        {
            if (const BooleanSingleton* b = get<BooleanSingleton>(singleton); b && !b->value)
                out.canBeFalse = true;
            return true;
        }

        return get<TableType>(ty) || get<MetatableType>(ty) || get<FunctionType>(ty) || get<ExternType>(ty);
    }

    bool visit(AstExprBinary* node) override
    {
        if (node->op != AstExprBinary::CompareNe && node->op != AstExprBinary::CompareEq)
            return true;

        AstExpr* value = node->left;
        AstExpr* sentinel = node->right;
        if (value->is<AstExprConstantNil>() || isNoneGlobal(value))
            std::swap(value, sentinel);

        bool comparesNil = sentinel->is<AstExprConstantNil>();
        bool comparesNone = isNoneGlobal(sentinel);
        if (!comparesNil && !comparesNone)
            return true;

        std::optional<TypeId> ty = context->getType(value);
        Nullish nullish;
        if (!ty || !collect(*ty, nullish))
            return true;

        // Only the mix-up: a value that can be neither is a different (and less likely) mistake.
        const char* compared = comparesNil ? "nil" : "None";
        const char* instead = comparesNil ? "None" : "nil";
        bool mixedUp = comparesNil ? (!nullish.nil && nullish.none) : (!nullish.none && nullish.nil);
        if (!mixedUp)
            return true;

        bool notEqual = node->op == AstExprBinary::CompareNe;
        const char* op = notEqual ? "~=" : "==";
        const char* always = notEqual ? "true" : "false";
        std::optional<std::string> name = spellMemberChain(value);

        // In a condition, testing the value itself is the other fix, when `false` can't slip through it.
        std::string truthiness;
        const char* const* keyword = conditions.find(node);
        const bool canSuggestTruthiness = keyword && name && !nullish.canBeFalse;
        if (canSuggestTruthiness)
        {
            const char* negation = notEqual ? "" : "not ";
            const char* bodyKeyword = strcmp(*keyword, "if") == 0 ? "then" : "do";
            truthiness = format(" or '%s %s%s %s'", *keyword, negation, name->c_str(), bodyKeyword);
        }

        if (name)
            emitWarning(
                *context,
                LintWarning::Code_NilNoneComparison,
                node->location,
                "'%s' can be '%s' but never '%s', so this is always %s; did you mean '%s %s %s'%s?",
                name->c_str(),
                instead,
                compared,
                always,
                name->c_str(),
                op,
                instead,
                truthiness.c_str()
            );
        else
            emitWarning(
                *context,
                LintWarning::Code_NilNoneComparison,
                node->location,
                "This value can be '%s' but never '%s', so this is always %s; did you mean to compare with '%s'?",
                instead,
                compared,
                always,
                instead
            );

        return true;
    }
};

// Luwu: `OptimizationHint` reports code the compiler could make faster if it were written differently.
//
// Luwu Classes (rfcs/classes): most hints are about proving a value's class. Without `--!trust`, the compiler doesn't
// act on type annotations, so `if cat then cat:meow() end` with `cat: Cat?` proves nothing about `cat`'s class and
// `cat:meow()` stays an ordinary method call. `if class.isinstance(cat, Cat) then` (or `assert(...)` of it) proves it,
// which lets the compiler inline `Cat`'s methods and read its fields at fixed offsets. These hints are only for classes
// declared in this file, the only ones the compiler can inline.
class LintOptimizationHint : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context, const std::vector<HotComment>& hotcomments)
    {
        LintOptimizationHint pass;
        pass.context = &context;

        // Luwu Classes (rfcs/classes): a trusted file (the flag on and `--!trust`) already acts on the annotations
        bool trustsAnnotations = FFlag::DebugLuwuCompilerTrustsTypeAnnotations && hasHeaderCommentDirective(hotcomments, "trust");
        bool classHints = FFlag::LuwuClasses && !trustsAnnotations && context.warningEnabled(LintWarning::Code_MethodsNotInlined);
        if (classHints)
        {
            ClassCollector collector{&pass.classes};
            context.root->visit(&collector);
        }

        DefinitionCollector definitions{&pass};
        context.root->visit(&definitions);

        context.root->visit(&pass);
        pass.reportFieldMethodCalls(context.root);
    }

private:
    // Below this many method calls through the same field in one function, binding it to a local isn't worth a hint.
    static constexpr size_t kFieldMethodCallHintThreshold = 2;

    LintContext* context;
    // The names of the classes declared in this file. Empty when class hints are off.
    std::unordered_set<std::string> classes;
    // The functions a call can be resolved to in this file, for the hint about calls whose values are all passed on:
    // local functions, the classes declared here, and the class each method's `self` belongs to
    DenseHashMap<AstLocal*, AstExprFunction*> localFunctions{nullptr};
    DenseHashMap<Symbol, AstStatClass*> declaredClasses{Symbol{}};
    DenseHashMap<AstLocal*, AstStatClass*> selfClasses{nullptr};

    struct DefinitionCollector : AstVisitor
    {
        LintOptimizationHint* pass;

        explicit DefinitionCollector(LintOptimizationHint* pass)
            : pass(pass)
        {
        }

        bool visit(AstStatLocalFunction* node) override
        {
            pass->localFunctions[node->name] = node->func;
            return true;
        }

        bool visit(AstStatLocal* node) override
        {
            for (size_t i = 0; i < node->vars.size && i < node->values.size; ++i)
            {
                if (AstExprFunction* func = node->values.data[i]->as<AstExprFunction>())
                    pass->localFunctions[node->vars.data[i]] = func;
            }
            return true;
        }

        bool visit(AstStatClass* node) override
        {
            if (!FFlag::LuwuClasses)
                return true;

            pass->declaredClasses[symbolOf(*node)] = node;
            for (const AstClassMember& member : node->members)
            {
                const AstClassMethod* method = member.get_if<AstClassMethod>();
                if (AstLocal* self = method && method->function ? selfOf(method->function) : nullptr)
                    pass->selfClasses[self] = node;
            }
            return true;
        }
    };

    struct ClassCollector : AstVisitor
    {
        std::unordered_set<std::string>* classes;

        explicit ClassCollector(std::unordered_set<std::string>* classes)
            : classes(classes)
        {
        }

        bool visit(AstStatClass* node) override
        {
            if (!node->isTrait)
                classes->insert(node->name->name.value);
            return true;
        }
    };

    // Whether code reads a field of `local` or calls a method on it, outside nested functions: a `class.isinstance`
    // proof doesn't reach into a closure.
    struct LocalIndexFinder : AstVisitor
    {
        AstLocal* local;
        bool found = false;

        explicit LocalIndexFinder(AstLocal* local)
            : local(local)
        {
        }

        bool visit(AstExprIndexName* node) override
        {
            AstExprLocal* indexed = unwrapGroup(node->expr)->as<AstExprLocal>();
            if (indexed && indexed->local == local)
                found = true;
            return !found;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    // `a.field:method(...)` calls in one function, by `a` and `field`, not counting nested functions. A field the
    // function also assigns can't be read into a local once, so those are marked.
    struct FieldMethodCallCounter : AssignmentTargetVisitor
    {
        using AssignmentTargetVisitor::visit;

        struct Calls
        {
            AstExprIndexName* field = nullptr; // the first `a.field` called through
            size_t count = 0;
            bool assigned = false;
        };

        std::vector<std::pair<std::pair<AstLocal*, AstName>, Calls>> calls;

        // `a.field` as a key, or nullopt when it isn't one
        static std::optional<std::pair<AstLocal*, AstName>> keyOf(AstExpr* expr)
        {
            AstExprIndexName* field = unwrapGroup(expr)->as<AstExprIndexName>();
            AstExprLocal* base = field && field->op == '.' ? unwrapGroup(field->expr)->as<AstExprLocal>() : nullptr;
            if (!base)
                return std::nullopt;

            return std::pair<AstLocal*, AstName>{base->local, field->index};
        }

        Calls& entry(const std::pair<AstLocal*, AstName>& key)
        {
            auto it = std::find_if(
                calls.begin(),
                calls.end(),
                [&](const auto& existing)
                {
                    return existing.first == key;
                }
            );
            if (it != calls.end())
                return it->second;

            calls.push_back({key, Calls{}});
            return calls.back().second;
        }

        void assigned(AstExpr* target) override
        {
            if (std::optional<std::pair<AstLocal*, AstName>> key = keyOf(target))
                entry(*key).assigned = true;
        }

        bool visit(AstExprCall* node) override
        {
            AstExprIndexName* method = node->self ? node->func->as<AstExprIndexName>() : nullptr;
            std::optional<std::pair<AstLocal*, AstName>> key = method ? keyOf(method->expr) : std::nullopt;
            if (!key)
                return true;

            Calls& counted = entry(*key);
            if (!counted.field)
                counted.field = unwrapGroup(method->expr)->as<AstExprIndexName>();
            ++counted.count;
            return true;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    struct FunctionCollector : AstVisitor
    {
        std::vector<AstStatBlock*> bodies;

        bool visit(AstExprFunction* node) override
        {
            bodies.push_back(node->body);
            return true;
        }
    };

    static bool isNilOrNone(AstExpr* expr)
    {
        return expr->is<AstExprConstantNil>() || isNoneGlobal(expr);
    }

    // The local `x`, `x ~= nil` or `x ~= none` narrows when it's true
    static AstExprLocal* narrowedLocal(AstExpr* condition)
    {
        condition = unwrapGroup(condition);
        if (AstExprLocal* local = condition->as<AstExprLocal>())
            return local;

        AstExprBinary* binary = condition->as<AstExprBinary>();
        if (!binary || binary->op != AstExprBinary::CompareNe)
            return nullptr;

        AstExpr* value = unwrapGroup(binary->left);
        AstExpr* sentinel = unwrapGroup(binary->right);
        if (isNilOrNone(value))
            std::swap(value, sentinel);

        if (!isNilOrNone(sentinel))
            return nullptr;

        return value->as<AstExprLocal>();
    }

    static bool isNilOrNoneType(AstType* type)
    {
        if (type->is<AstTypeOptional>())
            return true;

        AstTypeReference* reference = type->as<AstTypeReference>();
        return reference && !reference->prefix && (reference->name == "nil" || isNoneName(reference->name));
    }

    // `Cat?`, `Cat | nil` or `Cat | none`, where `Cat` is a class declared in this file
    std::optional<AstName> optionalClassAnnotation(AstType* annotation) const
    {
        if (!annotation)
            return std::nullopt;

        while (AstTypeGroup* group = annotation->as<AstTypeGroup>())
            annotation = group->type;

        AstTypeUnion* typeUnion = annotation->as<AstTypeUnion>();
        if (!typeUnion)
            return std::nullopt;

        std::optional<AstName> className;
        bool optional = false;
        for (AstType* part : typeUnion->types)
        {
            while (AstTypeGroup* group = part->as<AstTypeGroup>())
                part = group->type;

            if (isNilOrNoneType(part))
            {
                optional = true;
                continue;
            }

            AstTypeReference* reference = part->as<AstTypeReference>();
            bool isLocalClass = reference && !reference->prefix && classes.count(reference->name.value) > 0;
            if (!isLocalClass || className)
                return std::nullopt;

            className = reference->name;
        }

        if (!optional)
            return std::nullopt;

        return className;
    }

    // The class a nil check on `condition` should have been a `class.isinstance` check for
    std::optional<AstName> nilCheckedClass(AstExpr* condition, AstExprLocal*& narrowed) const
    {
        narrowed = narrowedLocal(condition);
        if (!narrowed)
            return std::nullopt;

        return optionalClassAnnotation(narrowed->local->annotation);
    }

    bool visit(AstStatIf* node) override
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): only an ordinary condition is a nil check of a local
        if (node->clauses.size != 0)
            return true;

        AstExprLocal* narrowed = nullptr;
        std::optional<AstName> className = nilCheckedClass(node->condition, narrowed);
        if (!className)
            return true;

        LocalIndexFinder finder{narrowed->local};
        node->thenbody->visit(&finder);
        if (!finder.found)
            return true;

        const char* name = narrowed->local->name.value;
        emitWarning(
            *context,
            LintWarning::Code_MethodsNotInlined,
            node->condition->location,
            "Checking '%s' for nil doesn't prove to the compiler that it's a '%s', since type annotations are only trusted under "
            "'--!trust'; use 'if class.isinstance(%s, %s) then' so '%s' methods can be inlined here",
            name,
            className->value,
            name,
            className->value,
            className->value
        );

        return true;
    }

    // `assert(cat)` proves nothing about `cat`'s class; `assert(class.isinstance(cat, Cat))` proves it for the rest of the
    // block
    bool visit(AstStatBlock* node) override
    {
        for (size_t i = 0; i < node->body.size; ++i)
        {
            AstStatExpr* statement = node->body.data[i]->as<AstStatExpr>();
            AstExprCall* call = statement ? statement->expr->as<AstExprCall>() : nullptr;
            AstExprGlobal* callee = call ? call->func->as<AstExprGlobal>() : nullptr;
            if (!callee || callee->name != "assert" || call->args.size == 0)
                continue;

            AstExprLocal* narrowed = nullptr;
            std::optional<AstName> className = nilCheckedClass(call->args.data[0], narrowed);
            if (!className)
                continue;

            LocalIndexFinder finder{narrowed->local};
            for (size_t j = i + 1; j < node->body.size && !finder.found; ++j)
                node->body.data[j]->visit(&finder);

            if (!finder.found)
                continue;

            const char* name = narrowed->local->name.value;
            emitWarning(
                *context,
                LintWarning::Code_MethodsNotInlined,
                call->location,
                "Asserting '%s' isn't nil doesn't prove to the compiler that it's a '%s', since type annotations are only trusted "
                "under '--!trust'; use 'assert(class.isinstance(%s, %s))' so '%s' methods can be inlined after it",
                name,
                className->value,
                name,
                className->value,
                className->value
            );
        }

        return true;
    }

    // `math.floor(a / b)` with numbers is `a // b`, which is a single instruction
    void checkFloorDivision(AstExprCall* node)
    {
        AstExprIndexName* function = node->func->as<AstExprIndexName>();
        AstExprGlobal* library = function ? function->expr->as<AstExprGlobal>() : nullptr;
        if (!library || library->name != "math" || function->index != "floor" || node->args.size != 1)
            return;

        AstExprBinary* division = unwrapGroup(node->args.data[0])->as<AstExprBinary>();
        if (!division || division->op != AstExprBinary::Div)
            return;

        std::optional<TypeId> left = context->getType(division->left);
        std::optional<TypeId> right = context->getType(division->right);
        if (!left || !right || !isNumber(*left) || !isNumber(*right))
            return;

        emitWarning(
            *context,
            LintWarning::Code_FloorDivision,
            node->location,
            "'math.floor(a / b)' divides and then calls a function; 'a // b' gives the same result in one instruction"
        );
    }

    // Calling `getfenv` or `setfenv` turns off the environment's `safeenv`, which every imported global and fast builtin
    // call in the module depends on. This is separate from their deprecation warning, which only fires for a stack
    // level argument.
    void checkFenv(AstExprCall* node)
    {
        AstExprGlobal* callee = node->self ? nullptr : node->func->as<AstExprGlobal>();
        if (!callee || (callee->name != "getfenv" && callee->name != "setfenv"))
            return;

        emitWarning(
            *context,
            LintWarning::Code_FenvDeoptimization,
            node->location,
            "Using '%s' deoptimizes this entire module and makes your code run slower",
            callee->name.value
        );
    }

    bool visit(AstExprCall* node) override
    {
        checkFloorDivision(node);
        checkFenv(node);
        if (node->args.size > 0)
            checkAllValuesPassedOn(node->args.data[node->args.size - 1], AllValuesUse::Argument);
        return true;
    }

    bool visit(AstStatReturn* node) override
    {
        if (node->list.size > 0)
            checkAllValuesPassedOn(node->list.data[node->list.size - 1], AllValuesUse::Return);
        return true;
    }

    bool visit(AstExprTable* node) override
    {
        if (node->items.size > 0 && node->items.data[node->items.size - 1].kind == AstExprTable::Item::Kind::List)
            checkAllValuesPassedOn(node->items.data[node->items.size - 1].value, AllValuesUse::TableItem);
        return true;
    }

    // Where every value of a call is passed on: the compiler only inlines such a call when it knows the call gives one
    enum class AllValuesUse
    {
        Return,
        Argument,
        TableItem,
    };

    // Below this many calls deep, a function returning another call's value is checked through that call too
    static constexpr int kReturnedCallDepth = 4;

    // A class method named `name`: a static function, or one taking `self` when `takesSelf`
    static AstExprFunction* findClassFunction(AstStatClass* cls, AstName name, bool takesSelf)
    {
        for (const AstClassMember& member : cls->members)
        {
            const AstClassMethod* method = member.get_if<AstClassMethod>();
            if (method && method->function && method->functionName == name && (selfOf(method->function) != nullptr) == takesSelf)
                return method->function;
        }
        return nullptr;
    }

    // A method's `self`, written `function m(self)` or `function T:m()`, or null for a static function
    static AstLocal* selfOf(AstExprFunction* func)
    {
        if (func->self)
            return func->self;

        bool selfFirst = func->args.size > 0 && func->args.data[0]->name == "self";
        return selfFirst ? func->args.data[0] : nullptr;
    }

    // The class declared in this file that `name` reads, or nullptr
    AstStatClass* declaredClassOf(const AstExpr* name) const
    {
        Symbol symbol = symbolRead(name);
        AstStatClass* const* cls = symbol ? declaredClasses.find(symbol) : nullptr;
        return cls ? *cls : nullptr;
    }

    // The function a call always runs, when the compiler can know it: a local function, a static function of a class in
    // this file (`Self.f` too) and a method called on a method's `self`
    AstExprFunction* calleeFunction(AstExprCall* call)
    {
        AstExpr* callee = unwrapGroup(call->func);
        if (AstExprLocal* local = callee->as<AstExprLocal>())
        {
            AstExprFunction** func = localFunctions.find(local->local);
            return func && !call->self ? *func : nullptr;
        }

        AstExprIndexName* index = callee->as<AstExprIndexName>();
        if (!index)
            return nullptr;

        AstExpr* object = unwrapGroup(index->expr);
        if (call->self)
        {
            AstExprLocal* receiver = object->as<AstExprLocal>();
            AstStatClass** cls = receiver ? selfClasses.find(receiver->local) : nullptr;
            return cls ? findClassFunction(*cls, index->index, /* takesSelf= */ true) : nullptr;
        }

        AstStatClass* cls = declaredClassOf(object);
        return cls ? findClassFunction(cls, index->index, /* takesSelf= */ false) : nullptr;
    }

    // Does the compiler know this value is one value? It does for anything but a call or `...`, and for a call it can
    // resolve to a function that only returns one value. A global or library call typed to give one value counts as
    // known, since the compiler knows the builtins.
    bool compilerKnowsOneValue(AstExpr* value, int depth)
    {
        AstExprCall* call = value->as<AstExprCall>();
        if (!call)
            return !value->is<AstExprVarargs>();

        AstExpr* callee = unwrapGroup(call->func);
        if (declaredClassOf(callee))
            return true;
        if (callee->is<AstExprGlobal>())
            return typedToGiveOneValue(call);

        AstExprIndexName* index = callee->as<AstExprIndexName>();
        AstExprGlobal* library = index ? unwrapGroup(index->expr)->as<AstExprGlobal>() : nullptr;
        bool libraryCall = !call->self && library && !declaredClassOf(library);
        if (libraryCall)
            return typedToGiveOneValue(call);

        AstExprFunction* func = depth < kReturnedCallDepth ? calleeFunction(call) : nullptr;
        return func && compilerKnowsReturnsOne(func, depth + 1);
    }

    // The compiler's rule for a body that never runs off its end (its `alwaysTerminates`), without its constant folding
    static bool alwaysLeaves(AstStat* node)
    {
        if (AstStatBlock* block = node->as<AstStatBlock>())
        {
            for (AstStat* stat : block->body)
            {
                if (alwaysLeaves(stat))
                    return true;
            }
            return false;
        }

        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `give` leaves its block like `return`
        if (node->is<AstStatReturn>() || node->is<AstStatBreak>() || node->is<AstStatContinue>() || node->is<AstStatGive>())
            return true;

        if (AstStatIf* stat = node->as<AstStatIf>())
            return stat->elsebody && alwaysLeaves(stat->thenbody) && alwaysLeaves(stat->elsebody);

        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): every arm leaves, and some arm always matches
        if (AstStatMatch* stat = node->as<AstStatMatch>())
        {
            if (!matchesEveryValue(stat->subject, stat->arms))
                return false;

            for (const AstMatchArm& arm : stat->arms)
            {
                if (!alwaysLeaves(arm.body))
                    return false;
            }
            return true;
        }

        return false;
    }

    // Roughly the compiler's inlining cost of a body: its statements and expressions, a loop's body three times. Nested
    // functions aren't counted.
    struct InlineCostCounter : AstVisitor
    {
        size_t cost = 0;
        size_t loopDepth = 0;

        size_t weight() const
        {
            size_t result = 1;
            for (size_t i = 0; i < loopDepth; ++i)
                result *= 3;
            return result;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }

        bool visit(AstExpr*) override
        {
            cost += weight();
            return true;
        }

        bool visit(AstStat*) override
        {
            cost += weight();
            return true;
        }

        bool visit(AstStatWhile* node) override
        {
            return visitLoop(node->condition, node->body);
        }

        bool visit(AstStatRepeat* node) override
        {
            return visitLoop(node->condition, node->body);
        }

        bool visit(AstStatFor* node) override
        {
            return visitLoop(nullptr, node->body);
        }

        bool visit(AstStatForIn* node) override
        {
            return visitLoop(nullptr, node->body);
        }

        bool visitLoop(AstExpr* condition, AstStat* body)
        {
            cost += weight();
            ++loopDepth;
            if (condition)
                condition->visit(this);
            body->visit(this);
            --loopDepth;
            return false;
        }
    };

    // Past this rough cost (InlineCostCounter) the compiler won't inline a function however few calls it has, so
    // parentheses wouldn't help
    static constexpr size_t kInlineCostLimit = 75;

    static bool cheapEnoughToInline(AstExprFunction* func)
    {
        InlineCostCounter counter;
        func->body->visit(&counter);
        return counter.cost <= kInlineCostLimit;
    }

    // The compiler's rule: the function never runs off its end, and every `return` in it has one value it knows is one
    // value
    bool compilerKnowsReturnsOne(AstExprFunction* func, int depth)
    {
        if (!alwaysLeaves(func->body))
            return false;

        struct ReturnFinder : AstVisitor
        {
            LintOptimizationHint* pass = nullptr;
            int depth = 0;
            bool returnsOne = true;

            bool visit(AstExpr*) override
            {
                return false;
            }

            bool visit(AstStatReturn* node) override
            {
                returnsOne = returnsOne && node->list.size == 1 && pass->compilerKnowsOneValue(node->list.data[0], depth);
                return false;
            }
        };

        ReturnFinder finder;
        finder.pass = this;
        finder.depth = depth;
        func->body->visit(&finder);
        return finder.returnsOne;
    }

    bool typedToGiveOneValue(AstExprCall* call)
    {
        std::optional<TypeId> calleeType = context->getType(call->func);
        const FunctionType* function = calleeType ? get<FunctionType>(follow(*calleeType)) : nullptr;
        if (!function)
            return false;

        auto [values, tail] = flatten(function->retTypes);
        return values.size() == 1 && !tail;
    }

    // `return f(x)`, `g(f(x))` and `{ f(x) }` pass on every value `f` gives, so the compiler can't inline `f` there
    // unless it knows `f` gives one. When `f` is typed to give one value and the compiler can't tell, parentheses keep
    // one value and let it inline.
    void checkAllValuesPassedOn(AstExpr* value, AllValuesUse use)
    {
        AstExprCall* call = value->as<AstExprCall>();
        bool hintApplies = context->asksForSpeed && call && context->warningEnabled(LintWarning::Code_MethodsNotInlined);
        if (!hintApplies)
            return;

        // A function calling itself is never inlined there, and a big one isn't inlined anywhere
        AstExprFunction* func = calleeFunction(call);
        bool inlinable = func && !func->location.encloses(call->location) && cheapEnoughToInline(func);
        bool needsParentheses = inlinable && typedToGiveOneValue(call) && !compilerKnowsReturnsOne(func, 0);
        if (!needsParentheses)
            return;

        std::string callee = toString(call->func);
        std::string message;
        constexpr std::string_view inlinesOneValue = "The compiler only inlines calls proven to return 1 value";
        constexpr std::string_view truncates = "Parentheses truncate calls to their first value at runtime";
        switch (use)
        {
        case AllValuesUse::Return:
            message = format("Wrap this return in parentheses so the compiler can inline the call: 'return (%s(...))'", callee.c_str());
            Helpifier{}.appendTo(message, "return not inlined", {inlinesOneValue, truncates});
            break;
        case AllValuesUse::Argument:
            message = format("Wrap this argument in parentheses so the compiler can inline the call: '(%s(...))'", callee.c_str());
            Helpifier{}.appendTo(
                message,
                "argument not inlined",
                {inlinesOneValue, truncates, "Passing another argument after the call also truncates it"}
            );
            break;
        case AllValuesUse::TableItem:
            message = format("Wrap this item in parentheses so the compiler can inline the call: '(%s(...))'", callee.c_str());
            Helpifier{}.appendTo(message, "table item not inlined", {inlinesOneValue, truncates});
            break;
        }

        emitWarning(*context, LintWarning::Code_MethodsNotInlined, call->location, "%s", message.c_str());
    }

    // `self.pos:add(...)` several times in one function: a field can't be proven in place, so none of the calls are
    // inlined. A local holding the field, checked once, can be.
    void reportFieldMethodCalls(AstStat* root)
    {
        if (classes.empty() || !context->module)
            return;

        FunctionCollector functions;
        root->visit(&functions);

        std::vector<AstStat*> bodies{root};
        bodies.insert(bodies.end(), functions.bodies.begin(), functions.bodies.end());

        for (AstStat* body : bodies)
        {
            FieldMethodCallCounter counter;
            body->visit(&counter);

            for (const auto& [key, calls] : counter.calls)
            {
                if (!calls.field || calls.assigned || calls.count < kFieldMethodCallHintThreshold)
                    continue;

                std::optional<TypeId> fieldType = context->getType(calls.field);
                const ExternType* object = fieldType ? get<ExternType>(follow(*fieldType)) : nullptr;
                bool isObject = fieldType && isMadeByClass(*fieldType);
                bool isLocalClassObject = object && isObject && classes.count(object->name) > 0;
                if (!isLocalClassObject)
                    continue;

                const char* base = key.first->name.value;
                const char* field = key.second.value;
                emitWarning(
                    *context,
                    LintWarning::Code_MethodsNotInlined,
                    calls.field->location,
                    "'%s.%s' has %zu method calls here, but a field can't be proven to be a '%s' in place, so none of them can be "
                    "inlined; check it once in a local: 'local %s = %s.%s' and 'assert(class.isinstance(%s, %s))'",
                    base,
                    field,
                    calls.count,
                    object->name.c_str(),
                    field,
                    base,
                    field,
                    field,
                    object->name.c_str()
                );
            }
        }
    }
};

// Luwu: whether `a` and `b` name the same variable or field chain (`x`, `t.items`)
static bool sameTarget(AstExpr* a, AstExpr* b)
{
    a = unwrapGroup(a);
    b = unwrapGroup(b);

    if (AstExprLocal* localA = a->as<AstExprLocal>())
    {
        AstExprLocal* localB = b->as<AstExprLocal>();
        return localB && localA->local == localB->local;
    }

    if (AstExprGlobal* globalA = a->as<AstExprGlobal>())
    {
        AstExprGlobal* globalB = b->as<AstExprGlobal>();
        return globalB && globalA->name == globalB->name;
    }

    AstExprIndexName* indexA = a->as<AstExprIndexName>();
    AstExprIndexName* indexB = b->as<AstExprIndexName>();
    return indexA && indexB && indexA->index == indexB->index && sameTarget(indexA->expr, indexB->expr);
}

// Luwu: `expr` quoted for a message, or `fallback` when it has no short name
static std::string describe(AstExpr* expr, const char* fallback)
{
    std::optional<std::string> name = spellMemberChain(unwrapGroup(expr));
    return name ? "'" + *name + "'" : std::string(fallback);
}

// Luwu: the loop parts of OptimizationHint, each with its own code so it can be turned off alone. Each is quadratic in
// the number of iterations: the work it repeats grows with every one. The message gives the cost for the loop nest it's
// in (see `cost`).
class LintLoopHints : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintLoopHints pass;
        pass.context = &context;
        pass.concat = context.warningEnabled(LintWarning::Code_LoopConcat);
        pass.tableInsert = context.warningEnabled(LintWarning::Code_InefficientTableInsert);
        pass.tableRemove = context.warningEnabled(LintWarning::Code_InefficientTableRemove);
        pass.vecDeque = hasVecDeque(context);

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    bool concat = false;
    bool tableInsert = false;
    bool tableRemove = false;
    // Whether the builtin `collections` library has `VecDeque`, which adds and removes at its front without moving
    // anything
    bool vecDeque = false;

    static bool hasVecDeque(LintContext& context)
    {
        // `builtinGlobals` only has the globals the module names, and a module can need a VecDeque without naming
        // `collections` yet
        std::optional<Binding> collections = context.scope ? context.scope->linearSearchForBinding("collections") : std::nullopt;
        const TableType* library = collections ? get<TableType>(follow(collections->typeId)) : nullptr;
        return library && library->props.count("VecDeque") > 0;
    }

    // The loops around the code being visited in the function being visited, outermost first
    std::vector<AstStat*> loops;
    // Whether the code being visited is inside a function, rather than at the top of the module
    bool inFunction = false;
    // How many `@native` functions the code being visited is in
    int nativeDepth = 0;
    // Bindings declared by a `local` or `const`, which `@[nolint]` can be written over (a parameter or a loop variable
    // can't)
    DenseHashSet<AstLocal*> declaredLocals{nullptr};

    bool visit(AstStatLocal* node) override
    {
        for (AstLocal* local : node->vars)
            declaredLocals.insert(local);
        return true;
    }

    struct LoopScope
    {
        LintLoopHints* pass;

        LoopScope(LintLoopHints* pass, AstStat* loop)
            : pass(pass)
        {
            pass->loops.push_back(loop);
        }

        ~LoopScope()
        {
            pass->loops.pop_back();
        }
    };

    bool visit(AstStatWhile* node) override
    {
        node->visitCondition(this);
        LoopScope scope{this, node};
        node->body->visit(this);
        return false;
    }

    bool visit(AstStatRepeat* node) override
    {
        LoopScope scope{this, node};
        node->body->visit(this);
        node->condition->visit(this);
        return false;
    }

    bool visit(AstStatFor* node) override
    {
        node->from->visit(this);
        node->to->visit(this);
        if (node->step)
            node->step->visit(this);

        LoopScope scope{this, node};
        node->body->visit(this);
        return false;
    }

    bool visit(AstStatForIn* node) override
    {
        for (AstExpr* value : node->values)
            value->visit(this);

        LoopScope scope{this, node};
        node->body->visit(this);
        return false;
    }

    // A function's body runs when it's called, not once per iteration of a loop it's written in
    bool visit(AstExprFunction* node) override
    {
        std::vector<AstStat*> outer;
        outer.swap(loops);
        bool outerInFunction = inFunction;
        inFunction = true;
        int native = node->hasNativeAttribute() ? 1 : 0;
        nativeDepth += native;
        node->body->visit(this);
        nativeDepth -= native;
        inFunction = outerInFunction;
        loops.swap(outer);
        return false;
    }

    // The binding a target is reached through: `s` for `s` and `s.parts.text`
    static AstLocal* rootLocal(AstExpr* target)
    {
        target = unwrapGroup(target);
        while (true)
        {
            if (AstExprIndexName* index = target->as<AstExprIndexName>())
                target = unwrapGroup(index->expr);
            else if (AstExprIndexExpr* index = target->as<AstExprIndexExpr>())
                target = unwrapGroup(index->expr);
            else
                break;
        }

        AstExprLocal* local = target->as<AstExprLocal>();
        return local ? local->local : nullptr;
    }

    // `@[nolint(code)]` (or `@[nolint(OptimizationHint)]`, which each of these lints is part of) over the target's
    // `local` turns the warning off for that binding wherever it's used
    bool silencedByBinding(AstExpr* target, LintWarning::Code code) const
    {
        AstLocal* local = rootLocal(target);
        const LintMask* mask = local ? context->bindingNolints.find(local) : nullptr;
        return mask && (mask->test(code) || mask->test(LintWarning::Code_OptimizationHint));
    }

    // The last line of the help: where `@[nolint(name)]` would silence this. A Luau or Lua file can't write the attribute
    // (upstream can't parse it), so it's offered as the comment `--@[nolint(name)]`, which covers the same statement.
    std::string silenceHint(AstExpr* target, const char* name) const
    {
        const bool luwu = context->module && context->module->language == Language::Luwu;
        const char* nolint = luwu ? "@[nolint(%s)]" : "--@[nolint(%s)]";
        const std::string attribute = format(nolint, name);

        AstLocal* local = rootLocal(target);
        if (local && declaredLocals.contains(local))
            return format("  - Add '%s' over '%s' to silence", attribute.c_str(), local->name.value);
        if (inFunction)
            return format("  - Add '%s' over the function to silence", attribute.c_str());
        return format("  - Add '--!nolint %s' to the top of the file to silence", name);
    }

    // Whether `target` lives across `loop`'s iterations: a local declared before the loop, or anything that isn't a
    // local
    static bool outlives(AstExpr* target, AstStat* loop)
    {
        AstExprLocal* local = unwrapGroup(target)->as<AstExprLocal>();
        return !local || local->local->location.begin < loop->location.begin;
    }

    bool outlivesInnermostLoop(AstExpr* target) const
    {
        return !loops.empty() && outlives(target, loops.back());
    }

    // The total cost of repeating the work on `target` throughout the loop nest, as `O(n²)`. A loop that `target`
    // outlives lets it grow across its iterations, so it adds 2 to the exponent: n more repetitions, each on something
    // n times bigger. A loop that declares `target` inside starts it over each iteration, so it only repeats the work
    // and adds 1. `s ..= x` is O(n²) in one loop and O(n⁴) in two, or O(n³) when `s` is declared between them.
    int costExponent(AstExpr* target) const
    {
        int exponent = 0;
        for (AstStat* loop : loops)
            exponent += outlives(target, loop) ? 2 : 1;
        return exponent;
    }

    std::string cost(AstExpr* target) const
    {
        int exponent = costExponent(target);
        static const char* const superscripts[] = {"⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹"};

        std::string power;
        if (exponent != 1)
            for (char digit : std::to_string(exponent))
                power += superscripts[digit - '0'];

        return "O(n" + power + ")";
    }

    // A single loop's O(n²) is often a fair trade on small inputs, so it's reported as a hint, out of the editor's problem
    // list, unless the code asks for speed: `--!optimize 2`, `--!native` or an `@native` function. `warningsBefore` is how
    // many warnings there were before the one to mark, which emitWarning may not have added.
    void quietUnlessCostly(size_t warningsBefore, AstExpr* target)
    {
        bool costly = costExponent(target) > 2 || context->asksForSpeed || nativeDepth > 0;
        if (!costly && context->result.size() > warningsBefore)
            context->result.back().hint = true;
    }

    // Whether `ty` is never a string: its `..` calls a `__concat` metamethod, which can append in place
    // (`collections.Text` does)
    static bool neverString(TypeId ty)
    {
        ty = follow(ty);
        if (const UnionType* options = get<UnionType>(ty))
            return std::all_of(begin(options), end(options), neverString);

        return get<ExternType>(ty) || get<TableType>(ty) || get<MetatableType>(ty);
    }

    // `read` is where the concatenation reads `target`, whose type says whether it's a string
    void reportConcat(AstExpr* target, AstExpr* read, const Location& location)
    {
        if (!concat || !outlivesInnermostLoop(target) || silencedByBinding(target, LintWarning::Code_LoopConcat))
            return;

        std::optional<TypeId> readType = context->getType(read);
        if (readType && neverString(*readType))
            return;

        size_t warningsBefore = context->result.size();
        emitWarning(
            *context,
            LintWarning::Code_LoopConcat,
            location,
            "Appending to %s in a loop is %s because it copies the string every iteration\n\n"
            "Help (expensive loop concat):\n"
            "  - Consider building an array of strings and 'table.concat' when finished\n"
            "  - If size is known up front, use a `buffer` instead\n"
            "%s",
            describe(target, "a string").c_str(),
            cost(target).c_str(),
            silenceHint(target, "LoopConcat").c_str()
        );
        quietUnlessCostly(warningsBefore, target);
    }

    bool visit(AstStatCompoundAssign* node) override
    {
        if (node->op == AstExprBinary::Concat)
            reportConcat(node->var, node->var, node->location);
        return true;
    }

    // `s = s .. x` is the same as `s ..= x`
    bool visit(AstStatAssign* node) override
    {
        if (node->vars.size != 1 || node->values.size != 1)
            return true;

        AstExprBinary* value = unwrapGroup(node->values.data[0])->as<AstExprBinary>();
        if (value && value->op == AstExprBinary::Concat && sameTarget(value->left, node->vars.data[0]))
            reportConcat(node->vars.data[0], value->left, node->location);

        return true;
    }

    static bool isConstantOne(AstExpr* expr)
    {
        AstExprConstantNumber* number = unwrapGroup(expr)->as<AstExprConstantNumber>();
        return number && number->value == 1.0;
    }

    bool visit(AstExprCall* node) override
    {
        if (loops.empty() || node->self)
            return true;

        AstExprIndexName* function = node->func->as<AstExprIndexName>();
        AstExprGlobal* library = function ? function->expr->as<AstExprGlobal>() : nullptr;
        if (!library || library->name != "table" || node->args.size < 2)
            return true;

        AstExpr* target = node->args.data[0];
        if (!outlivesInnermostLoop(target) || !isConstantOne(node->args.data[1]))
            return true;

        // The table's name in the help's code, or a stand-in
        std::string name = spellMemberChain(unwrapGroup(target)).value_or("t");
        size_t warningsBefore = context->result.size();

        if (tableInsert && function->index == "insert" && node->args.size == 3 &&
            !silencedByBinding(target, LintWarning::Code_InefficientTableInsert))
            emitWarning(
                *context,
                LintWarning::Code_InefficientTableInsert,
                node->location,
                "Inserting at the front of %s in a loop is %s because it moves every element every iteration\n\n"
                "Help (expensive loop insert):\n"
                "%s"
                "  - Append to the end instead, then loop backwards (`for i = #%s, 1, -1`) or reverse the table once at the end\n"
                "%s",
                describe(target, "the table").c_str(),
                cost(target).c_str(),
                vecDeque ? "  - Use a `collections.VecDeque` instead: its `pushfront` adds to the front without moving anything\n" : "",
                name.c_str(),
                silenceHint(target, "InefficientTableInsert").c_str()
            );
        else if (tableRemove && function->index == "remove" && node->args.size == 2 &&
                 !silencedByBinding(target, LintWarning::Code_InefficientTableRemove))
            emitWarning(
                *context,
                LintWarning::Code_InefficientTableRemove,
                node->location,
                "Removing the first element of %s in a loop is %s because it moves every other element every iteration\n\n"
                "Help (expensive loop remove):\n"
                "%s"
                "  - Keep the index of the next item instead of removing it: `local item = %s[head]; head += 1`\n"
                "  - Leave taken items in place: nils at the start of a table break `#%s`\n"
                "  - For a queue that keeps filling: push onto `inbox`, pop from the end of `outbox`, refill `outbox` from `inbox` reversed\n"
                "%s",
                describe(target, "the table").c_str(),
                cost(target).c_str(),
                vecDeque ? "  - Use a `collections.VecDeque` instead: its `popfront` removes the first element without moving anything\n" : "",
                name.c_str(),
                name.c_str(),
                silenceHint(target, "InefficientTableRemove").c_str()
            );

        quietUnlessCostly(warningsBefore, target);

        return true;
    }
};

// Luwu Declare Statements (rfcs/declare-statements.md): a file may declare a global that the loaded definitions
// already declare, for code that also runs where those definitions aren't loaded. Declaring it with the same type is
// silent; a different type is reported, since the file then disagrees with its environment about that global.
class LintDeclareMismatch : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        if (!context.module)
            return;

        LintDeclareMismatch pass;
        pass.context = &context;
        pass.moduleScope = context.module->getModuleScope();
        if (!pass.moduleScope)
            return;

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    ScopePtr moduleScope;

    void check(AstName name, const Location& location)
    {
        const LintContext::Global* global = context->builtinGlobals.find(name);
        if (!global || !global->type)
            return;

        auto binding = moduleScope->bindings.find(Symbol(name));
        if (binding == moduleScope->bindings.end())
            return;

        // A declared type that didn't resolve is already reported as an error
        if (get<ErrorType>(follow(binding->second.typeId)))
            return;

        ToStringOptions exact{/* exhaustive= */ true};
        if (toString(binding->second.typeId, exact) == toString(global->type, exact))
            return;

        emitWarning(
            *context,
            LintWarning::Code_DeclareMismatch,
            location,
            "'%s' is declared here as '%s', but the loaded definitions declare it as '%s'; add '--!nolint DeclareMismatch' if "
            "this is intended",
            name.value,
            toString(binding->second.typeId).c_str(),
            toString(global->type).c_str()
        );
    }

    // What a declared type says, in a form two declarations of it can be compared by: an extern type or a class prints
    // only its name, so its members, parent, indexer and metamethods are written out, and a class's class value too.
    static std::string describeType(TypeId ty, bool describeClassValue)
    {
        ToStringOptions exact{/* exhaustive= */ true};

        const ExternType* externType = get<ExternType>(follow(ty));
        if (!externType)
            return toString(ty, exact);

        std::string result = externType->name;
        if (externType->parent)
            result += " extends " + toString(*externType->parent, exact);

        for (const auto& [name, prop] : externType->props())
        {
            result += "; " + name;
            if (prop.isPrivate)
                result += " private";
            if (prop.isConst)
                result += " const";
            if (prop.isFinal)
                result += " final";
            if (prop.readTy)
                result += " read " + toString(*prop.readTy, exact);
            if (prop.writeTy)
                result += " write " + toString(*prop.writeTy, exact);
        }

        if (externType->indexer)
            result += "; [" + toString(externType->indexer->indexType, exact) + "]: " + toString(externType->indexer->indexResultType, exact);

        if (externType->metatable)
            result += "; metatable " + toString(*externType->metatable, exact);

        if (std::optional<TypeId> declaration = describeClassValue ? declaringValueOf(ty) : std::nullopt)
            result += "; class " + describeType(*declaration, /* describeClassValue= */ false);

        return result;
    }

    void checkType(AstName name, const Location& location)
    {
        std::optional<TypeFun> environmentType = context->scope->lookupType(name.value);
        if (!environmentType)
            return;

        std::optional<TypeFun> declaredType = moduleScope->lookupType(name.value);
        if (!declaredType || declaredType->type == environmentType->type)
            return;

        bool sameParams = declaredType->typeParams.size() == environmentType->typeParams.size() &&
                          declaredType->typePackParams.size() == environmentType->typePackParams.size();
        if (sameParams && describeType(declaredType->type, true) == describeType(environmentType->type, true))
            return;

        emitWarning(
            *context,
            LintWarning::Code_DeclareMismatch,
            location,
            "Type '%s' is declared here differently from the loaded definitions; add '--!nolint DeclareMismatch' if this is intended",
            name.value
        );
    }

    bool visit(AstStatDeclareGlobal* node) override
    {
        // `declare name` takes the environment's type, so it can't disagree with it
        if (node->type)
            check(node->name, node->nameLocation);
        return false;
    }

    bool visit(AstStatDeclareFunction* node) override
    {
        check(node->name, node->nameLocation);
        return false;
    }

    bool visit(AstStatDeclareExternType* node) override
    {
        checkType(node->name, node->location);
        return false;
    }

    bool visit(AstStatDeclareClass* node) override
    {
        checkType(node->shape->name->name, node->shape->name->location);
        return false;
    }

    bool visit(AstExprFunction* node) override
    {
        return false;
    }
};

// Luwu: a type assertion is a single expression, so `f(... :: number)` passes only the first of the
// values, exactly like `f((...))`, while looking like it only changes their type. Only reported where the
// values would otherwise all be used (the end of an argument, return, table or assignment list); wrapping
// the cast in parentheses says the truncation is intended.
class LintVarargCast : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintVarargCast pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // Whether the call's type says it can produce more than one value. A call that produces one
    // (`require(x) :: any`, `tostring(x) :: string`) loses nothing to the cast, and without type
    // information nothing is known, so neither is reported.
    bool returnsSeveralValues(AstExprCall* call)
    {
        const FunctionType* function = context->getCalledFunction(call);
        if (!function)
            return false;

        auto [head, tail] = flatten(function->retTypes);
        if (head.size() > 1)
            return true;

        if (!tail)
            return false;

        TypePackId rest = follow(*tail);
        return get<VariadicTypePack>(rest) || get<GenericTypePack>(rest);
    }

    void check(AstExpr* expr)
    {
        AstExprTypeAssertion* cast = expr->as<AstExprTypeAssertion>();
        if (!cast)
            return;

        // `... :: any :: number` is one cast as far as the values are concerned.
        AstExpr* operand = cast->expr;
        while (AstExprTypeAssertion* inner = operand->as<AstExprTypeAssertion>())
            operand = inner->expr;

        std::string what;
        const char* unit = "value";
        if (operand->is<AstExprVarargs>())
            what = "'...'";
        else if (AstExprCall* call = operand->as<AstExprCall>(); call && returnsSeveralValues(call))
        {
            std::optional<std::string> name = spellMemberChain(call->func);
            what = name ? "'" + *name + "()'" : std::string("this call");
            unit = "result";
        }
        else
            return;

        emitWarning(
            *context,
            LintWarning::Code_VarargCast,
            cast->location,
            "This type cast silently truncates %s to its first %s at runtime; use a helper function to convert these %ss to '...%s', or wrap "
            "this in parentheses to silence",
            what.c_str(),
            unit,
            unit,
            toString(cast->annotation).c_str()
        );
    }

    bool visit(AstExprCall* node) override
    {
        if (node->args.size > 0)
            check(node->args.data[node->args.size - 1]);
        return true;
    }

    bool visit(AstStatReturn* node) override
    {
        if (node->list.size > 0)
            check(node->list.data[node->list.size - 1]);
        return true;
    }

    bool visit(AstExprTable* node) override
    {
        if (node->items.size > 0 && node->items.data[node->items.size - 1].kind == AstExprTable::Item::Kind::List)
            check(node->items.data[node->items.size - 1].value);
        return true;
    }

    // With no more names than values, the last value only ever supplies one, cast or not.
    bool visit(AstStatLocal* node) override
    {
        if (node->values.size > 0 && node->vars.size > node->values.size)
            check(node->values.data[node->values.size - 1]);
        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        if (node->values.size > 0 && node->vars.size > node->values.size)
            check(node->values.data[node->values.size - 1]);
        return true;
    }
};

struct LintRedundantNativeAttribute : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintRedundantNativeAttribute pass;
        pass.context = &context;
        context.root->visit(&pass);
    }

private:
    LintContext* context;

    bool visit(AstExprFunction* node) override
    {
        node->body->visit(this);

        for (const auto attribute : node->attributes)
        {
            if (attribute->type == AstAttr::Type::Native)
            {
                emitWarning(
                    *context,
                    LintWarning::Code_RedundantNativeAttribute,
                    attribute->location,
                    "native attribute on a function is redundant in a native module; consider removing it"
                );
            }
        }

        return false;
    }
};

// Luwu: mistakes in loops that make them do something other than what they look like they do. Each has its own code.
class LintLoopMistakes : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintLoopMistakes pass;
        pass.context = &context;
        pass.enabled.removeWhileIterating = context.warningEnabled(LintWarning::Code_RemoveWhileIterating);
        pass.enabled.loopVariableWrite = context.warningEnabled(LintWarning::Code_LoopVariableWrite);
        pass.enabled.iteratedTableWrite = context.warningEnabled(LintWarning::Code_IteratedTableWrite);
        pass.enabled.foreverLoop = context.warningEnabled(LintWarning::Code_ForeverLoop);
        pass.enabled.uselessLoop = context.warningEnabled(LintWarning::Code_UselessLoop);
        pass.enabled.stringIndexZero = context.warningEnabled(LintWarning::Code_StringIndexZero);

        CaptureCollector captures{&pass.captured, &pass.capturedWrites};
        context.root->visit(&captures);

        AstStatBlock* module = context.root->as<AstStatBlock>();
        LUAU_ASSERT(module);

        for (AstStat* stat : module->body)
        {
            if (AstStatClass* decl = stat->as<AstStatClass>())
                pass.declarations.insert(decl->name->name);
        }

        context.root->visit(&pass);
    }

private:
    struct Enabled
    {
        bool removeWhileIterating = false;
        bool loopVariableWrite = false;
        bool iteratedTableWrite = false;
        bool foreverLoop = false;
        bool uselessLoop = false;
        bool stringIndexZero = false;
    };

    LintContext* context;
    Enabled enabled;

    // Locals some nested function reads or writes, and the ones it writes
    DenseHashSet<AstLocal*> captured{nullptr};
    DenseHashSet<AstLocal*> capturedWrites{nullptr};
    // Luwu Classes (rfcs/classes): the names the module's top-level declarations bind
    DenseHashSet<AstName> declarations{AstName()};

    struct CaptureCollector : AssignmentTargetVisitor
    {
        using AssignmentTargetVisitor::visit;

        DenseHashSet<AstLocal*>* captured;
        DenseHashSet<AstLocal*>* capturedWrites;

        CaptureCollector(DenseHashSet<AstLocal*>* captured, DenseHashSet<AstLocal*>* capturedWrites)
            : captured(captured)
            , capturedWrites(capturedWrites)
        {
        }

        void assigned(AstExpr* target) override
        {
            AstExprLocal* local = unwrapGroup(target)->as<AstExprLocal>();
            if (local && local->upvalue)
                capturedWrites->insert(local->local);
        }

        bool visit(AstExprLocal* node) override
        {
            if (node->upvalue)
                captured->insert(node->local);
            return true;
        }
    };

    // `name(...)`, `lib.name(...)` or `obj:name(...)`: the last name in the callee
    static std::optional<std::string_view> calleeName(AstExprCall* call)
    {
        AstExpr* func = unwrapGroup(call->func);
        if (AstExprGlobal* global = func->as<AstExprGlobal>())
            return std::string_view(global->name.value);
        if (AstExprLocal* local = func->as<AstExprLocal>())
            return std::string_view(local->local->name.value);
        if (AstExprIndexName* index = func->as<AstExprIndexName>())
            return std::string_view(index->index.value);
        return std::nullopt;
    }

    // A call that yields or waits: a loop around one is usually a service loop that something else ends
    static bool isYieldingCall(AstExprCall* call)
    {
        std::optional<std::string_view> name = calleeName(call);
        if (!name)
            return false;

        std::string lowered(*name);
        std::transform(lowered.begin(), lowered.end(), lowered.begin(), ::tolower);
        return lowered.find("yield") != std::string::npos || lowered.find("wait") != std::string::npos ||
               lowered.find("sleep") != std::string::npos;
    }

    static bool isErrorCall(AstStat* stat)
    {
        AstStatExpr* expr = stat->as<AstStatExpr>();
        AstExprCall* call = expr ? expr->expr->as<AstExprCall>() : nullptr;
        AstExprGlobal* callee = call ? call->func->as<AstExprGlobal>() : nullptr;
        return callee && callee->name == "error";
    }

    // Whether a loop body can end the loop or hand control elsewhere: `break` (at this loop's level), `return`,
    // `error(...)`, or a yielding call. Nested functions run later, so they don't count.
    struct ExitFinder : AstVisitor
    {
        size_t nestedLoops = 0;
        bool found = false;
        bool foundContinue = false;

        bool visitLoopBody(AstStatBlock* body)
        {
            ++nestedLoops;
            body->visit(this);
            --nestedLoops;
            return false;
        }

        bool visit(AstStatWhile* node) override
        {
            node->visitCondition(this);
            return visitLoopBody(node->body);
        }

        bool visit(AstStatRepeat* node) override
        {
            node->condition->visit(this);
            return visitLoopBody(node->body);
        }

        bool visit(AstStatFor* node) override
        {
            return visitLoopBody(node->body);
        }

        bool visit(AstStatForIn* node) override
        {
            for (AstExpr* value : node->values)
                value->visit(this);
            return visitLoopBody(node->body);
        }

        bool visit(AstStatBreak*) override
        {
            if (nestedLoops == 0)
                found = true;
            return false;
        }

        bool visit(AstStatContinue*) override
        {
            if (nestedLoops == 0)
                foundContinue = true;
            return false;
        }

        bool visit(AstStatReturn*) override
        {
            found = true;
            return false;
        }

        bool visit(AstStatExpr* node) override
        {
            if (isErrorCall(node))
                found = true;
            return true;
        }

        bool visit(AstExprCall* node) override
        {
            if (isYieldingCall(node))
                found = true;
            return true;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    // How every path through a loop body leaves the loop: through `break`, `return` or `error(...)`
    enum class Leaves
    {
        Never,          // some path reaches the end of the body
        Directly,       // an unconditional `break`, `return` or `error(...)`
        ThroughBranches // every branch of an `if`/`else` leaves
    };

    static Leaves howBlockLeaves(AstStatBlock* block)
    {
        for (AstStat* stat : block->body)
        {
            if (stat->is<AstStatBreak>() || stat->is<AstStatReturn>() || isErrorCall(stat))
                return Leaves::Directly;

            if (AstStatBlock* inner = stat->as<AstStatBlock>())
            {
                if (Leaves leaves = howBlockLeaves(inner); leaves != Leaves::Never)
                    return leaves;
            }

            // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): an item evaluates its key and value every time, so a
            // `do` expression there that always leaves (`{ for i = 1, 10 do (do break) }`) leaves the iteration
            if (AstStatComprehensionItem* item = stat->as<AstStatComprehensionItem>())
            {
                for (AstExpr* part : {item->key, item->value})
                {
                    AstExprDo* leaving = part ? unwrapGroup(part)->as<AstExprDo>() : nullptr;
                    if (leaving && howBlockLeaves(leaving->body) != Leaves::Never)
                        return Leaves::Directly;
                }
            }

            AstStatIf* branch = stat->as<AstStatIf>();
            bool everyBranchLeaves = branch && branch->elsebody && howBlockLeaves(branch->thenbody) != Leaves::Never &&
                                     elseLeaves(branch->elsebody);
            if (everyBranchLeaves)
                return Leaves::ThroughBranches;
        }
        return Leaves::Never;
    }

    static bool elseLeaves(AstStat* elsebody)
    {
        if (AstStatBlock* block = elsebody->as<AstStatBlock>())
            return howBlockLeaves(block) != Leaves::Never;
        if (AstStatIf* elseif = elsebody->as<AstStatIf>())
            return elseif->elsebody && howBlockLeaves(elseif->thenbody) != Leaves::Never && elseLeaves(elseif->elsebody);
        return false;
    }

    // `takesFirstItem`: a `for ... in` loop, where leaving unconditionally is the idiom for taking the first item
    // (`for k in pairs(t) do return k end`), so only leaving through every branch of an `if` is reported
    void checkUselessLoop(AstStat* loop, AstStatBlock* body, bool takesFirstItem)
    {
        if (!enabled.uselessLoop)
            return;

        Leaves leaves = howBlockLeaves(body);
        if (leaves == Leaves::Never || (takesFirstItem && leaves == Leaves::Directly))
            return;

        // `continue` on some path reaches the next iteration
        ExitFinder finder;
        body->visit(&finder);
        if (finder.foundContinue)
            return;

        emitWarning(
            *context,
            LintWarning::Code_UselessLoop,
            loop->location,
            "This loop runs at most once: every path through its body leaves it on the first iteration; if a 'return' or 'break' "
            "belongs after the loop, move it out"
        );
    }

    // ForeverLoop: what a condition reads, when it reads only locals, constants and `#` of locals
    struct ConditionReads
    {
        std::vector<AstLocal*> locals;
        std::vector<AstLocal*> lengths; // `#t`
    };

    bool collectConditionReads(AstExpr* expr, ConditionReads& reads) const
    {
        expr = unwrapGroup(expr);

        if (AstExprLocal* local = expr->as<AstExprLocal>())
        {
            reads.locals.push_back(local->local);
            return true;
        }

        if (expr->is<AstExprConstantBool>() || expr->is<AstExprConstantNil>() || expr->is<AstExprConstantNumber>() ||
            expr->is<AstExprConstantString>())
            return true;

        // Luwu Classes (rfcs/classes): a top-level declaration's name is read as a global and can't be written
        if (AstExprGlobal* global = expr->as<AstExprGlobal>())
            return declarations.contains(global->name);

        if (AstExprUnary* unary = expr->as<AstExprUnary>())
        {
            if (unary->op == AstExprUnary::Op::Len)
            {
                AstExprLocal* table = unwrapGroup(unary->expr)->as<AstExprLocal>();
                if (!table)
                    return false;
                reads.lengths.push_back(table->local);
                return true;
            }
            return collectConditionReads(unary->expr, reads);
        }

        if (AstExprBinary* binary = expr->as<AstExprBinary>())
            return collectConditionReads(binary->left, reads) && collectConditionReads(binary->right, reads);

        // Luwu Pattern Matching: `x is Done` reads what `x == Done` reads. A pattern that binds is left alone.
        if (AstExprMatchPattern* pattern = expr->as<AstExprMatchPattern>())
        {
            if (!pattern->value || pattern->subject || !collectConditionReads(pattern->value, reads))
                return false;

            for (const AstPatternAlternative& alternative : pattern->alternatives)
            {
                if (alternative.operand && !collectConditionReads(alternative.operand, reads))
                    return false;
            }

            return true;
        }

        return false;
    }

    // Whether a loop body writes one of `locals`, or uses one of `tables` in any way but reading an element
    struct ConditionChangeFinder : AstVisitor
    {
        const ConditionReads* reads;
        bool found = false;

        explicit ConditionChangeFinder(const ConditionReads* reads)
            : reads(reads)
        {
        }

        bool isConditionLocal(AstExpr* expr) const
        {
            AstExprLocal* local = unwrapGroup(expr)->as<AstExprLocal>();
            return local && std::find(reads->locals.begin(), reads->locals.end(), local->local) != reads->locals.end();
        }

        bool isLengthTable(AstLocal* local) const
        {
            return std::find(reads->lengths.begin(), reads->lengths.end(), local) != reads->lengths.end();
        }

        bool visit(AstStatAssign* node) override
        {
            for (AstExpr* var : node->vars)
                found = found || isConditionLocal(var);
            return true;
        }

        bool visit(AstStatCompoundAssign* node) override
        {
            found = found || isConditionLocal(node->var);
            return true;
        }

        bool visit(AstStatOkAssign* node) override
        {
            found = found || isConditionLocal(node->var);
            return true;
        }

        // Reading an element of a table leaves its length alone; any other use of it might not
        bool visit(AstExprIndexExpr* node) override
        {
            AstExprLocal* table = unwrapGroup(node->expr)->as<AstExprLocal>();
            if (table && isLengthTable(table->local))
            {
                node->index->visit(this);
                return false;
            }
            return true;
        }

        bool visit(AstExprLocal* node) override
        {
            if (isLengthTable(node->local))
                found = true;
            return true;
        }
    };

    void checkForeverLoop(AstStat* loop, AstExpr* condition, AstStatBlock* body)
    {
        if (!enabled.foreverLoop)
            return;

        ConditionReads reads;
        if (!collectConditionReads(condition, reads) || (reads.locals.empty() && reads.lengths.empty()))
            return;

        for (AstLocal* local : reads.locals)
        {
            // something else can change it, or (in `repeat ... until`) the body declares it afresh every iteration
            bool declaredInBody = body->location.encloses(local->location);
            if (capturedWrites.contains(local) || declaredInBody)
                return;
        }

        for (AstLocal* table : reads.lengths)
        {
            if (captured.contains(table))
                return;
        }

        ExitFinder exits;
        body->visit(&exits);
        if (exits.found)
            return;

        ConditionChangeFinder changes{&reads};
        body->visit(&changes);
        if (changes.found)
            return;

        std::string what;
        if (!reads.locals.empty())
            what = "'" + std::string(reads.locals.front()->name.value) + "'";
        else
            what = "the length of '" + std::string(reads.lengths.front()->name.value) + "'";

        emitWarning(
            *context,
            LintWarning::Code_ForeverLoop,
            loop->location,
            "Nothing in this loop changes %s, so once it starts it never stops; did you forget to update it?",
            what.c_str()
        );
    }

    // The table a `for ... in` loop iterates, and whether it's in key order (`pairs`, `next` or the table itself) or
    // index order (`ipairs`)
    struct Iterated
    {
        AstExpr* table = nullptr;
        bool byIndex = false;
    };

    static Iterated iteratedTable(AstStatForIn* loop)
    {
        if (loop->values.size == 0)
            return {};

        AstExpr* first = unwrapGroup(loop->values.data[0]);
        if (AstExprCall* call = first->as<AstExprCall>())
        {
            AstExprGlobal* callee = call->func->as<AstExprGlobal>();
            if (!callee || call->args.size != 1 || loop->values.size != 1)
                return {};
            if (callee->name == "ipairs")
                return {call->args.data[0], true};
            if (callee->name == "pairs")
                return {call->args.data[0], false};
            return {};
        }

        // `for k, v in next, t`
        if (AstExprGlobal* global = first->as<AstExprGlobal>(); global && global->name == "next" && loop->values.size >= 2)
            return {loop->values.data[1], false};

        if (loop->values.size == 1)
            return {first, false};

        return {};
    }

    // RemoveWhileIterating: `table.remove(t, i)` statements in a block, at the block's own level
    struct RemoveFinder : AstVisitor
    {
        AstExpr* table;
        AstLocal* index;
        AstExprCall* found = nullptr;

        RemoveFinder(AstExpr* table, AstLocal* index)
            : table(table)
            , index(index)
        {
        }

        bool visit(AstExprCall* node) override
        {
            AstExprIndexName* function = node->func->as<AstExprIndexName>();
            AstExprGlobal* library = function ? function->expr->as<AstExprGlobal>() : nullptr;
            bool isRemove = library && library->name == "table" && function->index == "remove" && node->args.size == 2;
            AstExprLocal* removed = isRemove ? unwrapGroup(node->args.data[1])->as<AstExprLocal>() : nullptr;
            if (removed && removed->local == index && sameTarget(node->args.data[0], table))
                found = node;
            return !found;
        }

        // the block walk visits nested blocks itself, with their own following statements
        bool visit(AstStatBlock*) override
        {
            return false;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    void checkRemovesIn(AstStatBlock* block, AstExpr* table, AstLocal* index)
    {
        for (size_t i = 0; i < block->body.size; ++i)
        {
            AstStat* stat = block->body.data[i];

            RemoveFinder finder{table, index};
            stat->visit(&finder);

            if (finder.found)
            {
                // `table.remove(t, i)` then `break` or `return` never reaches the next element
                AstStat* next = i + 1 < block->body.size ? block->body.data[i + 1] : nullptr;
                bool leavesRightAfter = next && (next->is<AstStatBreak>() || next->is<AstStatReturn>() || isErrorCall(next));
                if (!leavesRightAfter)
                    emitWarning(
                        *context,
                        LintWarning::Code_RemoveWhileIterating,
                        finder.found->location,
                        "Removing element '%s' from %s while iterating it forwards skips the element after it, which moves into slot "
                        "'%s'; iterate backwards ('for %s = #t, 1, -1 do') or build a new table",
                        index->name.value,
                        describe(table, "the table").c_str(),
                        index->name.value,
                        index->name.value
                    );
            }

            // nested blocks of this statement (if/do/loops), not functions
            NestedBlockCollector nested;
            stat->visit(&nested);
            for (AstStatBlock* inner : nested.blocks)
                checkRemovesIn(inner, table, index);
        }
    }

    // The blocks directly inside a statement: its own bodies, not the blocks nested inside those
    struct NestedBlockCollector : AstVisitor
    {
        std::vector<AstStatBlock*> blocks;

        bool visit(AstStatBlock* node) override
        {
            blocks.push_back(node);
            return false;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    void checkRemoveWhileIterating(AstExpr* table, AstLocal* index, AstStatBlock* body)
    {
        if (enabled.removeWhileIterating)
            checkRemovesIn(body, table, index);
    }

    // LoopVariableWrite
    struct LoopVariableWrites : AstVisitor
    {
        const std::vector<AstLocal*>* vars;
        std::vector<std::pair<AstStat*, AstLocal*>> writes;
        DenseHashSet<AstExprLocal*> writeTargets{nullptr};

        explicit LoopVariableWrites(const std::vector<AstLocal*>* vars)
            : vars(vars)
        {
        }

        AstLocal* loopVariable(AstExpr* target)
        {
            AstExprLocal* local = unwrapGroup(target)->as<AstExprLocal>();
            if (!local || std::find(vars->begin(), vars->end(), local->local) == vars->end())
                return nullptr;
            return local->local;
        }

        bool visit(AstStatAssign* node) override
        {
            for (AstExpr* var : node->vars)
            {
                if (AstLocal* local = loopVariable(var))
                {
                    writes.emplace_back(node, local);
                    writeTargets.insert(unwrapGroup(var)->as<AstExprLocal>());
                }
            }
            return true;
        }

        bool visit(AstStatCompoundAssign* node) override
        {
            if (AstLocal* local = loopVariable(node->var))
                writes.emplace_back(node, local);
            return true;
        }

        bool visit(AstStatOkAssign* node) override
        {
            if (AstLocal* local = loopVariable(node->var))
                writes.emplace_back(node, local);
            return true;
        }
    };

    // Whether `local` is read after `after` ends, within `body`
    struct ReadAfterFinder : AstVisitor
    {
        AstLocal* local;
        Position after;
        const DenseHashSet<AstExprLocal*>* writeTargets;
        bool found = false;

        ReadAfterFinder(AstLocal* local, Position after, const DenseHashSet<AstExprLocal*>* writeTargets)
            : local(local)
            , after(after)
            , writeTargets(writeTargets)
        {
        }

        bool visit(AstExprLocal* node) override
        {
            if (node->local == local && !writeTargets->contains(node) && after < node->location.begin)
                found = true;
            return !found;
        }
    };

    void checkLoopVariableWrites(const std::vector<AstLocal*>& vars, AstStatBlock* body, bool numeric, AstStatForIn* forIn)
    {
        if (!enabled.loopVariableWrite)
            return;

        LoopVariableWrites writes{&vars};
        body->visit(&writes);

        for (const auto& [stat, local] : writes.writes)
        {
            if (numeric)
            {
                emitWarning(
                    *context,
                    LintWarning::Code_LoopVariableWrite,
                    stat->location,
                    "Assigning to the loop variable '%s' doesn't change which iteration runs next; use a 'while' loop to control the "
                    "counter",
                    local->name.value
                );
                continue;
            }

            // In a `for ... in` loop, reusing the variable as a scratch value is fine; a write nothing reads is the mistake
            ReadAfterFinder reads{local, stat->location.end, &writes.writeTargets};
            body->visit(&reads);
            if (reads.found)
                continue;

            std::string fix = "write through the table instead";
            Iterated iterated = iteratedTable(forIn);
            std::optional<std::string> tableName = iterated.table ? spellMemberChain(unwrapGroup(iterated.table)) : std::nullopt;
            bool namedKey = forIn->vars.size >= 2 && std::string_view(forIn->vars.data[0]->name.value) != "_";
            std::string element;
            if (tableName && namedKey && local == forIn->vars.data[1])
            {
                element = *tableName + "[" + forIn->vars.data[0]->name.value + "]";
                fix = "write through the table instead ('" + element + " = ...')";
            }

            LintWarning* warning = emitWarning(
                *context,
                LintWarning::Code_LoopVariableWrite,
                stat->location,
                "Assigning to '%s' only changes the loop's copy, and nothing reads it afterwards; to change the table, %s",
                local->name.value,
                fix.c_str()
            );
            for (AstExprLocal* target : writes.writeTargets)
            {
                if (!element.empty() && target->local == local && stat->location.encloses(target->location))
                    suggestReplacing(warning, target->location, local->name.value, element);
            }
            if (AstStatCompoundAssign* compound = stat->as<AstStatCompoundAssign>(); compound && !element.empty())
                suggestReplacing(warning, compound->var->location, local->name.value, element);
        }
    }

    // IteratedTableWrite
    struct TableWriteFinder : AstVisitor
    {
        AstExpr* table;
        AstLocal* key;
        std::vector<AstStat*> writes;

        TableWriteFinder(AstExpr* table, AstLocal* key)
            : table(table)
            , key(key)
        {
        }

        bool writesOtherKey(AstExpr* target) const
        {
            target = unwrapGroup(target);
            if (AstExprIndexExpr* index = target->as<AstExprIndexExpr>())
            {
                AstExprLocal* indexLocal = unwrapGroup(index->index)->as<AstExprLocal>();
                bool ownKey = key && indexLocal && indexLocal->local == key;
                return sameTarget(index->expr, table) && !ownKey;
            }

            AstExprIndexName* field = target->as<AstExprIndexName>();
            return field && field->op == '.' && sameTarget(field->expr, table);
        }

        bool visit(AstStatAssign* node) override
        {
            for (AstExpr* var : node->vars)
            {
                if (writesOtherKey(var))
                {
                    writes.push_back(node);
                    break;
                }
            }
            return true;
        }

        bool visit(AstStatCompoundAssign* node) override
        {
            if (writesOtherKey(node->var))
                writes.push_back(node);
            return true;
        }

        bool visit(AstStatOkAssign* node) override
        {
            if (writesOtherKey(node->var))
                writes.push_back(node);
            return true;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    // An array (`{T}`) may have its existing elements changed while it's iterated; a map may not get new keys
    bool isArray(AstExpr* table) const
    {
        std::optional<TypeId> ty = context->getType(table);
        const TableType* tt = ty ? get<TableType>(follow(*ty)) : nullptr;
        return tt && tt->indexer && tt->props.empty() && isNumber(tt->indexer->indexType);
    }

    void checkIteratedTableWrites(AstStatForIn* loop)
    {
        if (!enabled.iteratedTableWrite)
            return;

        Iterated iterated = iteratedTable(loop);
        if (!iterated.table || iterated.byIndex || isArray(iterated.table))
            return;

        AstLocal* key = loop->vars.size >= 1 ? loop->vars.data[0] : nullptr;
        TableWriteFinder finder{iterated.table, key};
        loop->body->visit(&finder);

        for (AstStat* write : finder.writes)
        {
            std::string keyName = key ? "'" + std::string(key->name.value) + "'" : std::string("the loop's key");
            emitWarning(
                *context,
                LintWarning::Code_IteratedTableWrite,
                write->location,
                "Writing a key of %s other than %s while iterating it is undefined: the loop may skip or repeat entries; collect "
                "the changes and apply them after the loop",
                describe(iterated.table, "the table").c_str(),
                keyName.c_str()
            );
        }
    }

    // Loops
    bool visit(AstStatFor* node) override
    {
        checkLoopVariableWrites({node->var}, node->body, /* numeric */ true, nullptr);
        checkUselessLoop(node, node->body, /* takesFirstItem */ false);

        // `for i = 1, #t` (counting up) is a forward pass over `t`
        AstExprUnary* length = unwrapGroup(node->to)->as<AstExprUnary>();
        AstExprConstantNumber* step = node->step ? unwrapGroup(node->step)->as<AstExprConstantNumber>() : nullptr;
        bool countsUp = !node->step || (step && step->value > 0);
        if (length && length->op == AstExprUnary::Op::Len && countsUp)
            checkRemoveWhileIterating(length->expr, node->var, node->body);

        return true;
    }

    bool visit(AstStatForIn* node) override
    {
        std::vector<AstLocal*> vars(node->vars.begin(), node->vars.end());
        checkLoopVariableWrites(vars, node->body, /* numeric */ false, node);
        checkUselessLoop(node, node->body, /* takesFirstItem */ true);
        checkIteratedTableWrites(node);

        Iterated iterated = iteratedTable(node);
        if (iterated.table && node->vars.size >= 1)
            checkRemoveWhileIterating(iterated.table, node->vars.data[0], node->body);

        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): a `when` chain can fail even when its first clause is constant
        if (node->clauses.size == 0)
            checkForeverLoop(node, node->condition, node->body);
        checkUselessLoop(node, node->body, /* takesFirstItem */ false);
        return true;
    }

    bool visit(AstStatRepeat* node) override
    {
        checkForeverLoop(node, node->condition, node->body);
        return true;
    }

    // StringIndexZero: strings are indexed from 1
    bool visit(AstExprCall* node) override
    {
        if (!enabled.stringIndexZero)
            return true;

        AstExprIndexName* function = node->func->as<AstExprIndexName>();
        if (!function || (function->index != "byte" && function->index != "sub"))
            return true;

        // `string.byte(s, 0)` or `s:byte(0)` on a string
        AstExpr* start = nullptr;
        AstExprGlobal* library = function->expr->as<AstExprGlobal>();
        if (!node->self && library && library->name == "string" && node->args.size >= 2)
            start = node->args.data[1];
        else if (node->self && node->args.size >= 1)
        {
            std::optional<TypeId> receiver = context->getType(function->expr);
            if (receiver && isString(*receiver))
                start = node->args.data[0];
        }

        AstExprConstantNumber* zero = start ? unwrapGroup(start)->as<AstExprConstantNumber>() : nullptr;
        if (!zero || zero->value != 0.0)
            return true;

        if (function->index == "byte")
            emitWarning(
                *context,
                LintWarning::Code_StringIndexZero,
                start->location,
                "Strings are indexed from 1: 'byte' at 0 is before the first character and returns nothing"
            );
        else
            emitWarning(
                *context,
                LintWarning::Code_StringIndexZero,
                start->location,
                "Strings are indexed from 1: 'sub' treats a start of 0 as 1, so an end index written for 0-based indexing is one "
                "character short"
            );

        return true;
    }
};

// Luwu: values used in ways that can't do what they look like they do. Each has its own code.
class LintValueMistakes : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintValueMistakes pass;
        pass.context = &context;
        pass.enabled.newValueComparison = context.warningEnabled(LintWarning::Code_NewValueComparison);
        pass.enabled.tableTruthiness = context.warningEnabled(LintWarning::Code_TableTruthiness);
        pass.enabled.discardedResult = context.warningEnabled(LintWarning::Code_DiscardedResult);

        if (pass.enabled.tableTruthiness)
        {
            ContainerLocalCollector collector{&pass.containerLocals, &pass.assignedLocals};
            context.root->visit(&collector);
        }

        context.root->visit(&pass);
    }

private:
    struct Enabled
    {
        bool newValueComparison = false;
        bool tableTruthiness = false;
        bool discardedResult = false;
    };

    LintContext* context;
    Enabled enabled;

    // TableTruthiness candidates: annotated parameters and locals a table literal initializes. A map read or a call
    // result typed as a table can still be nil (a map read is typed without the nil it can give), so those aren't.
    DenseHashSet<AstLocal*> containerLocals{nullptr};
    DenseHashSet<AstLocal*> assignedLocals{nullptr};

    struct ContainerLocalCollector : AssignmentTargetVisitor
    {
        using AssignmentTargetVisitor::visit;

        DenseHashSet<AstLocal*>* containerLocals;
        DenseHashSet<AstLocal*>* assignedLocals;

        ContainerLocalCollector(DenseHashSet<AstLocal*>* containerLocals, DenseHashSet<AstLocal*>* assignedLocals)
            : containerLocals(containerLocals)
            , assignedLocals(assignedLocals)
        {
        }

        bool visit(AstExprFunction* node) override
        {
            for (AstLocal* arg : node->args)
            {
                if (arg->annotation)
                    containerLocals->insert(arg);
            }
            return true;
        }

        bool visit(AstStatLocal* node) override
        {
            for (size_t i = 0; i < node->vars.size && i < node->values.size; ++i)
            {
                if (unwrapGroup(node->values.data[i])->is<AstExprTable>())
                    containerLocals->insert(node->vars.data[i]);
            }
            return true;
        }

        void assigned(AstExpr* target) override
        {
            if (AstExprLocal* local = unwrapGroup(target)->as<AstExprLocal>())
                assignedLocals->insert(local->local);
        }
    };

    // NewValueComparison: a table or function literal makes a new value, which nothing else can be equal to
    bool visit(AstExprBinary* node) override
    {
        if (!enabled.newValueComparison || (node->op != AstExprBinary::CompareEq && node->op != AstExprBinary::CompareNe))
            return true;

        AstExpr* left = unwrapGroup(node->left);
        AstExpr* right = unwrapGroup(node->right);
        bool table = left->is<AstExprTable>() || right->is<AstExprTable>();
        bool function = left->is<AstExprFunction>() || right->is<AstExprFunction>();
        if (!table && !function)
            return true;

        const char* always = node->op == AstExprBinary::CompareEq ? "false" : "true";
        if (table)
            emitWarning(
                *context,
                LintWarning::Code_NewValueComparison,
                node->location,
                "This comparison is always %s: a table literal makes a new table, which is never equal to another value; to check "
                "whether a table is empty, use 'next(t) == nil'",
                always
            );
        else
            emitWarning(
                *context,
                LintWarning::Code_NewValueComparison,
                node->location,
                "This comparison is always %s: a function literal makes a new function, which is never equal to another value",
                always
            );

        return true;
    }

    // TableTruthiness: an array, a map or an empty table (a table with no fields) is truthy even when it's empty, which
    // people used to Python and JavaScript's falsy empty containers don't expect. A table with fields is left alone:
    // testing a record that isn't optional is a defensive nil check, not this mistake.
    bool isContainer(AstExpr* expr) const
    {
        AstExprLocal* local = expr->as<AstExprLocal>();
        if (!local || !containerLocals.contains(local->local) || assignedLocals.contains(local->local))
            return false;

        std::optional<TypeId> ty = context->getType(expr);
        const TableType* table = ty ? get<TableType>(follow(*ty)) : nullptr;
        return table && table->props.empty();
    }

    void checkCondition(AstExpr* condition)
    {
        if (!enabled.tableTruthiness)
            return;

        condition = unwrapGroup(condition);
        AstExprUnary* negation = condition->as<AstExprUnary>();
        bool negated = negation && negation->op == AstExprUnary::Op::Not;
        AstExpr* tested = negated ? unwrapGroup(negation->expr) : condition;
        if (!isContainer(tested))
            return;

        std::string name = describe(tested, "this table");
        if (negated)
            emitWarning(
                *context,
                LintWarning::Code_TableTruthiness,
                condition->location,
                "'not %s' is always false: a table is truthy even when it's empty; to check whether %s is empty, use 'next(%s) == nil'",
                spellMemberChain(tested).value_or("t").c_str(),
                name.c_str(),
                spellMemberChain(tested).value_or("t").c_str()
            );
        else
            emitWarning(
                *context,
                LintWarning::Code_TableTruthiness,
                condition->location,
                "%s is a table, which is truthy even when it's empty; to check whether it has entries, use 'next(%s) ~= nil' (or "
                "'#%s > 0' for an array)",
                name.c_str(),
                spellMemberChain(tested).value_or("t").c_str(),
                spellMemberChain(tested).value_or("t").c_str()
            );
    }

    bool visit(AstStatIf* node) override
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): each clause of a `when` chain is tested for truthiness, a binding's value
        // included
        if (node->clauses.size == 0)
            checkCondition(node->condition);

        for (const AstIfClause& clause : node->clauses)
            checkCondition(clause.expr);

        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        // Luwu If Local (rfcs/control-flow/if-local.md): as for `if`
        if (node->clauses.size == 0)
            checkCondition(node->condition);

        for (const AstIfClause& clause : node->clauses)
            checkCondition(clause.expr);

        return true;
    }

    bool visit(AstStatRepeat* node) override
    {
        checkCondition(node->condition);
        return true;
    }

    // DiscardedResult: builtins that only compute a result, by library (empty for globals). Ones with an effect besides
    // their result (`math.random`, `table.freeze`, `buffer.write*`) aren't here.
    static bool isPureBuiltin(std::string_view library, std::string_view name)
    {
        static const std::unordered_set<std::string> kGlobals = {
            "tostring", "tonumber", "type", "typeof", "rawget", "rawequal", "rawlen", "select", "getmetatable", "next", "ipairs", "pairs", "unpack",
        };
        static const std::unordered_set<std::string> kString = {
            "byte", "char", "find", "format", "gmatch", "gsub", "len", "lower", "match", "rep", "reverse", "sub", "upper", "split",
            "pack", "packsize", "unpack", "trim", "trimstart", "trimend", "startswith", "endswith", "contains", "replace",
        };
        static const std::unordered_set<std::string> kTable = {
            "clone", "concat", "create", "find", "pack", "unpack", "maxn", "getn", "isfrozen",
        };
        static const std::unordered_set<std::string> kMath = {
            "abs", "acos", "asin", "atan", "atan2", "ceil", "clamp", "cos", "cosh", "deg", "exp", "floor", "fmod", "frexp", "ldexp", "lerp",
            "log", "log10", "map", "max", "min", "modf", "noise", "pow", "rad", "round", "sign", "sin", "sinh", "sqrt", "tan", "tanh",
            "isclose", "ulp",
        };
        static const std::unordered_set<std::string> kBit32 = {
            "arshift", "band", "bnot", "bor", "btest", "bxor", "byteswap", "countlz", "countrz", "extract", "lrotate", "lshift", "replace",
            "rrotate", "rshift",
        };
        static const std::unordered_set<std::string> kUtf8 = {"char", "codes", "codepoint", "len", "offset"};
        static const std::unordered_set<std::string> kBuffer = {
            "create", "fromstring", "tostring", "len", "readi8", "readu8", "readi16", "readu16", "readi32", "readu32", "readf32", "readf64",
            "readstring", "readbits",
        };
        static const std::unordered_set<std::string> kOs = {"time", "clock", "date", "difftime"};

        const std::unordered_set<std::string>* names = nullptr;
        if (library.empty())
            names = &kGlobals;
        else if (library == "string")
            names = &kString;
        else if (library == "table")
            names = &kTable;
        else if (library == "math")
            names = &kMath;
        else if (library == "bit32")
            names = &kBit32;
        else if (library == "utf8")
            names = &kUtf8;
        else if (library == "buffer")
            names = &kBuffer;
        else if (library == "os")
            names = &kOs;

        return names && names->count(std::string(name)) > 0;
    }

    // `string.upper`, `tostring`, or `s:upper` on a string: which pure builtin a call is, if any
    bool callsPureBuiltin(AstExprCall* call) const
    {
        if (AstExprGlobal* global = call->func->as<AstExprGlobal>())
            return isPureBuiltin("", global->name.value);

        AstExprIndexName* function = call->func->as<AstExprIndexName>();
        if (!function)
            return false;

        if (call->self)
        {
            std::optional<TypeId> receiver = context->getType(function->expr);
            return receiver && isString(*receiver) && isPureBuiltin("string", function->index.value);
        }

        AstExprGlobal* library = function->expr->as<AstExprGlobal>();
        return library && isPureBuiltin(library->name.value, function->index.value);
    }

    // `const _ = ...`, how to discard a result on purpose
    static std::string discardOnPurpose(AstExprCall* call)
    {
        return "const _ = " + spellMemberChain(call->func).value_or("f") + "(...)";
    }

    bool visit(AstStatExpr* node) override
    {
        if (!enabled.discardedResult)
            return true;

        AstExprCall* call = node->expr->as<AstExprCall>();
        if (!call)
            return true;

        if (callsPureBuiltin(call))
        {
            std::string callee = describe(call->func, "this function");
            std::string discard = discardOnPurpose(call);

            // `s:upper()` on its own line: strings can't be changed in place
            AstExprIndexName* method = call->self ? call->func->as<AstExprIndexName>() : nullptr;
            std::optional<std::string> receiver = method ? spellMemberChain(unwrapGroup(method->expr)) : std::nullopt;
            if (receiver)
                emitWarning(
                    *context,
                    LintWarning::Code_DiscardedResult,
                    call->location,
                    "%s returns a new string and doesn't change '%s', so calling it without using the result does nothing; did you "
                    "mean '%s = %s:%s(...)'? To discard the result on purpose, write '%s'",
                    callee.c_str(),
                    receiver->c_str(),
                    receiver->c_str(),
                    receiver->c_str(),
                    method->index.value,
                    discard.c_str()
                );
            else
                emitWarning(
                    *context,
                    LintWarning::Code_DiscardedResult,
                    call->location,
                    "%s only returns a result, so calling it without using the result does nothing; use the result, or write '%s' to "
                    "discard it on purpose",
                    callee.c_str(),
                    discard.c_str()
                );
            return true;
        }

        std::optional<TypeId> calleeType = context->getType(call->func);
        const FunctionType* function = calleeType ? get<FunctionType>(follow(*calleeType)) : nullptr;
        if (!function || !function->isNodiscard)
            return true;

        std::string callee = describe(call->func, "this function");
        std::string discard = discardOnPurpose(call);
        std::string reason = function->nodiscardReason.empty() ? std::string() : ": " + function->nodiscardReason;
        emitWarning(
            *context,
            LintWarning::Code_DiscardedResult,
            call->location,
            "The result of %s shouldn't be discarded%s; to discard it on purpose, write '%s'",
            callee.c_str(),
            reason.c_str(),
            discard.c_str()
        );

        return true;
    }
};

// Luwu: `local` declarations that could be `const`: every variable they declare is never reassigned. Off by default, since
// it's about style -- the compiler already knows which locals are never reassigned -- and it would flag most existing
// code; a module turns it on with `--!lint ConstLocal`, a codebase in its config.
class LintConstLocal : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintConstLocal pass;
        pass.context = &context;

        AssignmentCollector assignments{&pass.assigned};
        context.root->visit(&assignments);

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    DenseHashSet<AstLocal*> assigned{nullptr};

    struct AssignmentCollector : AssignmentTargetVisitor
    {
        DenseHashSet<AstLocal*>* assignedLocals;

        explicit AssignmentCollector(DenseHashSet<AstLocal*>* assignedLocals)
            : assignedLocals(assignedLocals)
        {
        }

        void assigned(AstExpr* target) override
        {
            if (AstExprLocal* local = unwrapGroup(target)->as<AstExprLocal>())
                assignedLocals->insert(local->local);
        }
    };

    bool visit(AstStatLocal* node) override
    {
        // A destructuring declaration desugars to several locals, and one without a value can't be `const`
        bool candidate = !node->isConst && node->values.size > 0 && !node->destructure && !node->isDesugaredField();
        if (!candidate)
            return true;

        std::string names;
        for (size_t i = 0; i < node->vars.size; ++i)
        {
            if (assigned.contains(node->vars.data[i]))
                return true;

            if (i > 0)
                names += i + 1 == node->vars.size ? " and " : ", ";
            names += "'" + std::string(node->vars.data[i]->name.value) + "'";
        }

        const char* verb = node->vars.size == 1 ? "is" : "are";
        emitWarning(
            *context,
            LintWarning::Code_ConstLocal,
            node->vars.data[0]->location,
            "%s %s immutable and can be marked 'const'",
            names.c_str(),
            verb
        );
        return true;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        if (node->isConst || assigned.contains(node->name))
            return true;

        emitWarning(
            *context,
            LintWarning::Code_ConstLocal,
            node->name->location,
            "'%s' should be a 'const function'",
            node->name->name.value
        );
        return true;
    }
};

// Luwu try expressions: calls outside a `try` to a function whose error hints say it can raise. Off by default: a
// scope that should handle every error it can expect turns it on with `@[lint(UncaughtErrors)]`. weakunknown, which any
// call can raise, doesn't count.
class LintUncaughtErrors : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        if (!context.module)
            return;

        LintUncaughtErrors pass;
        pass.context = &context;
        context.root->visit(&pass);
    }

private:
    LintContext* context;
    // `try` expressions around the code being visited, within the innermost function
    int tryDepth = 0;

    bool visit(AstExprTry* node) override
    {
        tryDepth++;
        node->expr->visit(this);
        tryDepth--;
        return false;
    }

    // A function's body runs when it's called, not where it's written, so a `try` around it doesn't cover it
    bool visit(AstExprFunction* node) override
    {
        int outer = tryDepth;
        tryDepth = 0;
        node->body->visit(this);
        tryDepth = outer;
        return false;
    }

    bool visit(AstExprCall* node) override
    {
        if (tryDepth > 0)
            return true;

        std::optional<std::string> hints = hintedErrors(node);
        if (!hints)
            return true;

        std::string message = describe(node->func, "This call") + " can raise " + *hints + "; write 'try' before the call to handle it";
        Helpifier{}.appendTo(message, "uncaught errors", {errorHandlingLink("catching-failures")});
        emitWarning(*context, LintWarning::Code_UncaughtErrors, node->location, "%s", message.c_str());
        return true;
    }

    // The callee's error hints without weakunknown, or nullopt when it has none
    std::optional<std::string> hintedErrors(AstExprCall* call)
    {
        const TypeId* callee = context->module->astOriginalCallTypes.find(call->func);
        const FunctionType* function = callee ? get<FunctionType>(follow(*callee)) : nullptr;
        if (!function || !function->errorHint)
            return std::nullopt;

        std::vector<TypeId> hints;
        TypeId hint = follow(*function->errorHint);
        if (const UnionType* options = get<UnionType>(hint))
            hints.assign(options->options.begin(), options->options.end());
        else
            hints.push_back(hint);

        std::string names;
        for (TypeId option : hints)
        {
            if (get<UnknownType>(follow(option)))
                continue;
            if (!names.empty())
                names += " | ";
            names += toString(option);
        }
        if (names.empty())
            return std::nullopt;
        return names;
    }
};

// Luwu: `xs[#xs / 2]`. `/` always gives a float, so an index computed with it reads `nil` whenever the result isn't
// whole, which for `#xs / 2` is every odd length.
class LintFloatIndex : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintFloatIndex pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // The `/` that makes `expr` a float: `expr` itself, or one inside the arithmetic around it (`#xs / 2 + 1`). A call
    // in between (`math.floor(n / 2)`) makes its own value, so it isn't looked into.
    static AstExprBinary* findDivision(AstExpr* expr)
    {
        expr = unwrapGroup(expr);

        if (AstExprBinary* binary = expr->as<AstExprBinary>())
        {
            if (binary->op == AstExprBinary::Div)
                return binary;

            bool keepsFraction = binary->op == AstExprBinary::Add || binary->op == AstExprBinary::Sub || binary->op == AstExprBinary::Mul;
            if (!keepsFraction)
                return nullptr;

            if (AstExprBinary* division = findDivision(binary->left))
                return division;
            return findDivision(binary->right);
        }

        if (AstExprUnary* unary = expr->as<AstExprUnary>(); unary && unary->op == AstExprUnary::Op::Minus)
            return findDivision(unary->expr);

        return nullptr;
    }

    bool visit(AstExprIndexExpr* node) override
    {
        if (AstExprBinary* division = findDivision(node->index))
            emitWarning(
                *context,
                LintWarning::Code_FloatIndex,
                division->location,
                "'/' always gives a float, so this index reads nil whenever the result isn't whole; use '//' to divide to an "
                "integer"
            );

        return true;
    }
};

// Luwu: `any` in a type, which turns off type checking for everything it touches. AnyCast reports `x :: any` without a
// comment saying why, on its line or the line above; a stub whose whole body is `return nil :: any` is left alone.
// AnyAnnotation reports `any` as a parameter's, local's or property's whole annotation, except for `self` and `this`.
// The Any group, when it's on, reports every other `any` in a type, and the ones whose part is off. Strict modules
// only: nonstrict code is unchecked anyway.
class LintAny : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context, const std::vector<Comment>* comments)
    {
        if (!context.module || context.module->mode != Mode::Strict)
            return;

        LintAny pass;
        pass.context = &context;
        pass.comments = comments;

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    const std::vector<Comment>* comments;
    // The `any`s a part that is on covers, so the group's own check leaves them to it, and the exempt ones
    DenseHashSet<AstType*> covered{nullptr};

    // Whether the part reports in this module; the group's check reports what a part that is off would have
    bool partOn(LintWarning::Code part)
    {
        return context->warningEnabled(part);
    }

    bool hasReasonComment(const Location& cast)
    {
        if (!comments)
            return false;

        for (const Comment& comment : *comments)
        {
            bool sameLine = comment.location.begin.line >= cast.begin.line && comment.location.begin.line <= cast.end.line;
            bool lineAbove = comment.location.end.line + 1 == cast.begin.line;
            if (sameLine || lineAbove)
                return true;
        }

        return false;
    }

    // `return nil :: any` as a function's whole body, a stub that only has to typecheck
    static bool isStubReturn(AstExprFunction* function, AstExprTypeAssertion* cast)
    {
        if (!function || function->body->body.size != 1)
            return false;

        AstStatReturn* ret = function->body->body.data[0]->as<AstStatReturn>();
        return ret && ret->list.size == 1 && ret->list.data[0] == cast && cast->expr->is<AstExprConstantNil>();
    }

    // The innermost function the cast is in
    std::vector<AstExprFunction*> functions;

    bool visit(AstExprFunction* node) override
    {
        for (AstLocal* arg : node->args)
            checkAnnotation(arg->name.value, arg->annotation);

        functions.push_back(node);
        node->body->visit(this);
        functions.pop_back();

        // the annotations were visited above; the rest of the signature is the group's
        for (AstLocal* arg : node->args)
        {
            if (arg->annotation)
                arg->annotation->visit(this);
        }
        if (node->varargAnnotation)
            node->varargAnnotation->visit(this);
        if (node->returnAnnotation)
            node->returnAnnotation->visit(this);
        return false;
    }

    bool visit(AstExprTypeAssertion* node) override
    {
        if (!isTypeNamed(node->annotation, "any") || !partOn(LintWarning::Code_AnyCast))
            return true;

        covered.insert(node->annotation);

        AstExprFunction* function = functions.empty() ? nullptr : functions.back();
        if (isStubReturn(function, node) || hasReasonComment(node->location))
            return true;

        std::optional<std::string> name = spellMemberChain(node->expr);
        if (!name)
            emitWarning(
                *context,
                LintWarning::Code_AnyCast,
                node->location,
                "This cast to 'any' bypasses type checking; add a comment explaining why, or cast to 'unknown'"
            );
        else
            emitWarning(
                *context,
                LintWarning::Code_AnyCast,
                node->location,
                "'%s :: any' bypasses type checking; add a comment explaining why, or cast to 'unknown'",
                name->c_str()
            );
        return true;
    }

    void checkAnnotation(const char* name, AstType* annotation)
    {
        if (!isTypeNamed(annotation, "any"))
            return;

        // `self` and `this` are exempt from the group too
        bool selfOrThis = strcmp(name, "self") == 0 || strcmp(name, "this") == 0;
        if (selfOrThis)
            covered.insert(annotation);
        if (selfOrThis || !partOn(LintWarning::Code_AnyAnnotation))
            return;

        covered.insert(annotation);

        emitWarning(
            *context,
            LintWarning::Code_AnyAnnotation,
            annotation->location,
            "'any' turns off type checking for '%s'; annotate it with 'unknown' instead",
            name
        );
    }

    bool visit(AstStatLocal* node) override
    {
        for (AstLocal* local : node->vars)
            checkAnnotation(local->name.value, local->annotation);
        return true;
    }

    bool visit(AstStatClass* node) override
    {
        if (node->primaryConstructor)
        {
            for (AstLocal* arg : node->primaryConstructor->args)
                checkAnnotation(arg->name.value, arg->annotation);
        }

        for (const AstClassMember& member : node->members)
        {
            if (const AstClassProperty* property = member.get_if<AstClassProperty>())
                checkAnnotation(property->name.value, property->ty);
        }
        return true;
    }

    bool visit(AstTypeTable* node) override
    {
        for (const AstTableProp& prop : node->props)
            checkAnnotation(prop.name.value, prop.type);
        return true;
    }

    bool visit(AstTypeReference* node) override
    {
        if (isTypeNamed(node, "any") && !covered.contains(node) && context->warningEnabled(LintWarning::Code_Any))
            emitWarning(
                *context,
                LintWarning::Code_Any,
                node->location,
                "'any' turns off type checking here; use 'unknown' or the type this should be"
            );
        return true;
    }

    bool visit(AstType* node) override
    {
        return true;
    }

    bool visit(AstTypePack* node) override
    {
        return true;
    }
};

// Luwu Integers (rfcs/integers.md): `UnprovenInteger` reports a bit method call passed as the last argument of another
// bit function when the compiler can't prove the inner call's receiver is an integer. Then the inner call might return
// several values, and the outer call can't run as a builtin. Code that calls these functions wants every bit of speed, so
// the hint asks for locals and asserts even where writing them is tedious. The compiler's findIntegerCalls says what's
// proven.
class LintUnprovenInteger : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context, AstNameTable& names)
    {
        LintUnprovenInteger pass;
        pass.context = &context;
        context.root->visit(&pass);

        // the compiler's analysis only runs for a module that has such a call, and most don't
        AstStatBlock* module = context.root->as<AstStatBlock>();
        if (pass.nestedCalls.empty() || !module)
            return;

        IntegerCalls calls = findIntegerCalls(module, names);
        for (const NestedCall& nested : pass.nestedCalls)
            pass.report(nested, calls);
    }

private:
    // A bit method call passed as the last argument of `outer`
    struct NestedCall
    {
        AstExprCall* outer;
        AstExprCall* inner;
    };

    LintContext* context;
    std::vector<NestedCall> nestedCalls;

    // the bit method `call` names, whatever its receiver, or null
    static const IntegerBitBuiltin* methodBits(AstExprCall* call)
    {
        AstExprIndexName* method = call->self ? call->func->as<AstExprIndexName>() : nullptr;
        if (!method || method->qualifiedTrait || method->selfQualified)
            return nullptr;

        return findIntegerBitBuiltin(method->index.value);
    }

    // Whether a value of type `ty` could be an integer that `method` is called on. Only a type that's known not to be one
    // rules it out: another primitive, a function, an object or a table that declares a `method` function. The shape
    // inferred for an unannotated parameter from its calls declares nothing, so its properties have no source location.
    static bool mayBeInteger(TypeId ty, const char* method)
    {
        ty = follow(ty);
        if (integerModesOf(ty))
            return true;

        if (const UnionType* options = get<UnionType>(ty))
        {
            for (TypeId option : options)
            {
                if (mayBeInteger(option, method))
                    return true;
            }
            return false;
        }

        if (const TableType* table = get<TableType>(ty))
        {
            auto prop = table->props.find(method);
            bool declared = prop != table->props.end() && (prop->second.location || prop->second.typeLocation);
            bool hasMethod = declared && prop->second.readTy && get<FunctionType>(follow(*prop->second.readTy));
            return !hasMethod;
        }

        bool notInteger = get<PrimitiveType>(ty) || get<SingletonType>(ty) || get<FunctionType>(ty) || get<ExternType>(ty) ||
                          get<MetatableType>(ty);
        return !notInteger;
    }

    bool visit(AstExprCall* node) override
    {
        AstExprCall* inner = node->args.size > 0 ? node->args.data[node->args.size - 1]->as<AstExprCall>() : nullptr;
        if (inner && methodBits(inner))
            nestedCalls.push_back({node, inner});

        return true;
    }

    void report(const NestedCall& nested, const IntegerCalls& calls)
    {
        AstExprCall* inner = nested.inner;
        if (calls.methods.contains(inner))
            return;

        // whether the outer call runs as a builtin when its last argument gives one value
        const IntegerBitBuiltin* method = methodBits(nested.outer);
        const IntegerBitBuiltin* const* function = calls.functions.find(nested.outer);
        int argCount = int(nested.outer->args.size);
        bool canRunAsBuiltin = method ? argCount >= method->minArgs && argCount <= method->maxArgs : function && argCount <= 3;
        if (!canRunAsBuiltin)
            return;

        AstExprIndexName* innerMethod = inner->func->as<AstExprIndexName>();
        AstExpr* receiver = unwrapGroup(innerMethod->expr);
        std::optional<TypeId> receiverType = context->getType(receiver);
        if (receiverType && !mayBeInteger(*receiverType, innerMethod->index.value))
            return;

        std::string outer = method ? method->name : std::string("integer.") + (*function)->name;

        // the assert that proves `name` is an integer, as a pattern where patterns are on
        auto proof = [](const char* name)
        {
            if (FFlag::DebugLuwuMatchExpressions)
                return format("assert(%s is integer)", name);
            return format("assert(type(%s) == \"integer\")", name);
        };

        AstExprLocal* le = receiver->as<AstExprLocal>();
        if (le && !le->upvalue)
        {
            const char* name = le->local->name.value;
            emitWarning(
                *context,
                LintWarning::Code_UnprovenInteger,
                inner->location,
                "Add '%s' above this so the compiler knows '%s' is an integer and runs '%s' as a fast builtin",
                proof(name).c_str(),
                name,
                outer.c_str()
            );
        }
        else if (le)
        {
            const char* name = le->local->name.value;
            emitWarning(
                *context,
                LintWarning::Code_UnprovenInteger,
                inner->location,
                "Copy '%s' into a local with 'local %s = %s' and add '%s' so the compiler runs '%s' as a fast builtin: it "
                "proves nothing about upvalues",
                name,
                name,
                name,
                proof(name).c_str(),
                outer.c_str()
            );
        }
        else
        {
            AstExprIndexName* field = receiver->as<AstExprIndexName>();
            const char* name = field ? field->index.value : "value";
            emitWarning(
                *context,
                LintWarning::Code_UnprovenInteger,
                inner->location,
                "Read '%s' into a local with 'local %s = ...' and add '%s' so the compiler runs '%s' as a fast builtin: it only "
                "proves locals are integers",
                name,
                name,
                proof(name).c_str(),
                outer.c_str()
            );
        }
    }
};

// Luwu: a Luwu-only library member read in a Luau or Lua module (its config's `language`, from a `.luau` or `.lua`
// file), as `library.member` or as a method on a value of that library's type (`s:startswith`, a `string` method). Luwu
// code goes in `.luwu` files. The members are isLuwuOnlyMember's.
// Luwu Integers (rfcs/integers.md): Lua 5.3's integer functions (`math.tointeger`, ...), which neither Luau nor Luwu has.
// The type checker reports them in Luau and Luwu modules; this lint is for Lua modules, which are rarely type checked, and
// for modules nothing type checks.
class LintLuaIntegerUse : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        if (!context.module)
            return;

        bool checked = context.module->language != Language::Lua && context.module->mode != Mode::NoCheck;
        if (checked)
            return;

        LintLuaIntegerUse pass;
        pass.context = &context;
        context.root->visit(&pass);
    }

private:
    LintContext* context;

    bool visit(AstExprIndexName* node) override
    {
        if (std::optional<std::string> name = luaIntegerName(node))
        {
            std::string message = luaIntegerUseMessage(context->module->language, *name);
            emitWarning(*context, LintWarning::Code_LuaIntegerUse, node->location, "%s", message.c_str());
        }
        return true;
    }
};

// Luwu Tags (rfcs/tags.md): a class member indented under a tag declared in the class body. The layout says
// it's a member of the tag, but only a `with` body gives a tag members.
class LintMisleadingIndentation : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintMisleadingIndentation pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    bool visit(AstStatClass* node) override
    {
        // every member's start, in source order
        std::vector<Position> starts;
        for (const AstClassMember& member : node->members)
        {
            // a member starts at its access specifier, when it has one
            if (const AstClassProperty* prop = member.get_if<AstClassProperty>())
                starts.push_back(prop->qualifierLocation ? prop->qualifierLocation->begin : prop->nameLocation.begin);
            else if (const AstClassMethod* method = member.get_if<AstClassMethod>())
                starts.push_back(method->qualifierLocation ? method->qualifierLocation->begin : method->keywordLocation.begin);
        }
        for (const AstClassNestedDeclaration& nested : node->nestedDeclarations)
            starts.push_back(nested.location().begin);

        std::sort(starts.begin(), starts.end());

        for (const AstClassNestedDeclaration& nested : node->nestedDeclarations)
        {
            const AstStatClass* tag = nested.classDecl;
            bool hasNoBody = tag && tag->isTag();
            if (!hasNoBody)
                continue;

            auto next = std::upper_bound(starts.begin(), starts.end(), tag->location.end);
            bool indentedUnder = next != starts.end() && next->line > tag->location.end.line &&
                                 next->column > tag->keywordLocation.begin.column;
            if (indentedUnder)
                emitWarning(
                    *context,
                    LintWarning::Code_MisleadingIndentation,
                    tag->name->location,
                    // prose: left for integration
                    "Did you mean to give tag '%s' a 'with' body?",
                    tag->declaredName()
                );
        }

        return true;
    }
};

class LintLuwuOnlyApi : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        if (!context.module || context.module->language == Language::Luwu)
            return;

        LintLuwuOnlyApi pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // The library `node` reads a member of: a global library (`table.discard`), or `string` for a method on a string. A
    // local named `table` is the reader's own, so it doesn't count.
    std::optional<std::string> libraryOf(AstExprIndexName* node)
    {
        if (node->op == '.')
        {
            if (AstExprGlobal* global = node->expr->as<AstExprGlobal>())
                return std::string(global->name.value);
            return std::nullopt;
        }

        std::optional<TypeId> receiver = context->getType(node->expr);
        if (receiver && isString(follow(*receiver)))
            return std::string("string");
        return std::nullopt;
    }

    void report(const Location& location, const std::string& name)
    {
        const char* language = context->module->language == Language::Lua ? "Lua" : "Luau";
        emitWarning(
            *context,
            LintWarning::Code_LuwuOnlyApi,
            location,
            "'%s' only exists in Luwu, but this is a %s file; rename it to '.luwu' if it's Luwu code",
            name.c_str(),
            language
        );
    }

    bool visit(AstExprIndexName* node) override
    {
        std::optional<std::string> library = libraryOf(node);
        if (library && isLuwuOnlyMember(*library, node->index.value))
            report(node->location, *library + "." + node->index.value);
        return true;
    }

    bool visit(AstExprGlobal* node) override
    {
        if (isLuwuOnlyGlobal(node->name.value))
            report(node->location, node->name.value);
        return true;
    }

    // A Luwu-only library's types (`collections.Vec<T>`, or `type .{ Vec } = collections`, which desugars to it)
    bool visit(AstTypeReference* node) override
    {
        if (node->prefix && isLuwuOnlyGlobal(node->prefix->value))
            report(node->location, std::string(node->prefix->value) + "." + node->name.value);
        return true;
    }
};

// Luwu: reports a Luwu-only attribute (`@noinline`) on a function in a Luau or Lua module, because upstream Luau can't parse
// it. The parser already reports one written anywhere else. An attribute that only static analysis reads can be written as
// a comment instead. The comment form of one that changes how a function compiles (`--@[noinline]`) is reported too.
class LintLuwuOnlyAttribute : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context, const std::vector<HotComment>& hotcomments)
    {
        if (!context.module || context.module->language == Language::Luwu)
            return;

        LintLuwuOnlyAttribute pass;
        pass.context = &context;
        pass.knownAttributes = getKnownAttributes();

        context.root->visit(&pass);

        for (const HotComment& comment : hotcomments)
        {
            if (comment.attribute)
                pass.checkComment(comment);
        }
    }

private:
    LintContext* context;
    std::vector<AttributeInfo> knownAttributes;

    // The attribute called `name`, or null when it isn't a Luwu-only one.
    const AttributeInfo* findLuwuOnly(std::string_view name) const
    {
        for (const AttributeInfo& info : knownAttributes)
        {
            if (name == info.name)
                return info.inLuau ? nullptr : &info;
        }
        return nullptr;
    }

    const char* languageName() const
    {
        return context->module->language == Language::Lua ? "Lua" : "Luau";
    }

    void reportUnsupported(const Location& location, const AttributeInfo& info)
    {
        emitWarning(
            *context,
            LintWarning::Code_LuwuOnlyAttribute,
            location,
            "'@%s' isn't supported in %s files. To use this Luwu attribute, rename the file to '.luwu'",
            info.name,
            languageName()
        );
    }

    // Reports an attribute that works in this file when it's written as a comment.
    void reportNeedsComment(const AstAttr* attribute)
    {
        LintWarning* warning = emitWarning(
            *context,
            LintWarning::Code_LuwuOnlyAttribute,
            attribute->location,
            // prose: user's wording
            "Prefix with a comment: '--@[%s%s]' to write this Luwu-only attribute in %s",
            attribute->name.value,
            attribute->args.size != 0 ? "(..)" : "",
            languageName()
        );

        const AstAttr::CommentFix* fix = attribute->commentFix;
        if (warning && fix)
        {
            const std::string title(fix->title.data, fix->title.size);
            const std::string replacement(fix->replacement.data, fix->replacement.size);
            warning->fixes.push_back({title, {{fix->range, replacement}}});
        }
    }

    // Reports the attributes in a comment like `--@[deprecated, noinline]`.
    void checkComment(const HotComment& comment)
    {
        Allocator allocator;
        AstNameTable names(allocator);

        // The content starts after the `--`.
        const Position start{comment.location.begin.line, comment.location.begin.column + 2};
        Lexer lexer(comment.content.data(), comment.content.size(), names, start);
        lexer.next();
        if (lexer.current().type != Lexeme::AttributeOpen)
            return;

        // How many brackets of an attribute's arguments are open.
        size_t depth = 0;
        bool nameExpected = true;

        for (lexer.next(); lexer.current().type != Lexeme::Eof; lexer.next())
        {
            const Lexeme token = lexer.current();
            if (depth == 0 && token.type == ']')
                return;

            if (nameExpected && token.type == Lexeme::Name)
            {
                // Another word after the name makes it prose: `--@[inline this later]`.
                const AttributeInfo* info = findLuwuOnly(token.name);
                if (info && info->changesCompilation && lexer.lookahead().type != Lexeme::Name)
                    reportUnsupported(token.location, *info);
            }

            if (token.type == '(' || token.type == '{' || token.type == '[')
                depth++;
            else if (depth > 0 && (token.type == ')' || token.type == '}' || token.type == ']'))
                depth--;

            nameExpected = depth == 0 && token.type == ',';
        }
    }

    bool visit(AstExprFunction* node) override
    {
        for (const AstAttr* attribute : node->attributes)
        {
            const AttributeInfo* info = attribute->comment ? nullptr : findLuwuOnly(attribute->name.value);
            if (!info)
                continue;

            if (info->changesCompilation)
                reportUnsupported(attribute->location, *info);
            else
                reportNeedsComment(attribute);
        }
        return true;
    }
};

// Luwu: a call giving more than one value where only its first is kept. An if-else expression gives exactly one value, so
// `local ok, err = if c then pcall(f) else nil, nil` sets `err` to the second `nil`, never to what `pcall` gives. In an argument
// list, a bundle, a table constructor or a list of values, only the last call keeps every value: `foo(a(), b)` passes one
// value of `a()`. Parentheses around the call say the truncation is meant.
class LintDiscardedValues : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintDiscardedValues pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // The longest string literal the message quotes; a longer one is "another value"
    static constexpr size_t kMaxQuotedString = 20;

    // A builtin whose values past the first are seldom used, so keeping only the first is how it's called:
    // `string.gsub(string.gsub(s, " ", ""), "-", "")` drops the counts on purpose, and `string.find` is mostly asked where
    // a match starts, or whether there is one
    static bool keepsOnlyFirstUsually(AstExprCall* call)
    {
        AstExprIndexName* index = call->func->as<AstExprIndexName>();
        if (!index)
            return false;

        if (call->self)
            return index->index == "gsub" || index->index == "find";

        AstExprGlobal* library = index->expr->as<AstExprGlobal>();
        bool isStringFunction = library && library->name == "string" && (index->index == "gsub" || index->index == "find");
        bool isUtf8Len = library && library->name == "utf8" && index->index == "len";
        return isStringFunction || isUtf8Len;
    }

    // How many values past the first a call gives, as the warning says it, or "" when it may give only one
    std::string discardedValues(AstExprCall* call)
    {
        if (keepsOnlyFirstUsually(call))
            return "";

        const TypePackId* pack = context->module ? context->module->astTypePacks.find(call) : nullptr;
        if (!pack)
            return "";

        // A call whose values past the first are all a variadic or generic tail may well give exactly one.
        auto [values, tail] = flatten(*pack);
        if (values.size() < 2)
            return "";

        size_t count = values.size() - 1;
        std::string discarded = std::to_string(count);
        if (tail)
            discarded += " or more values";
        else
            discarded += count == 1 ? " value" : " values";
        return discarded;
    }

    // `expr` as the message quotes it (`b`, `t.x`, `1`, `"a"`, `two()`, `string.find(...)`), or nullopt when it's too long
    static std::optional<std::string> quoted(AstExpr* expr)
    {
        if (std::optional<std::string> name = spellMemberChain(expr))
            return name;

        if (AstExprCall* call = expr->as<AstExprCall>())
        {
            std::optional<std::string> function = spellMemberChain(call->func);
            if (!function)
                return std::nullopt;

            return *function + (call->args.size == 0 ? "()" : "(...)");
        }

        if (AstExprConstantNumber* number = expr->as<AstExprConstantNumber>())
            return format("%.14g", number->value);
        if (AstExprConstantBool* boolean = expr->as<AstExprConstantBool>())
            return std::string(boolean->value ? "true" : "false");
        if (expr->is<AstExprConstantNil>())
            return std::string("nil");

        AstExprConstantString* text = expr->as<AstExprConstantString>();
        bool shortString = text && text->value.size <= kMaxQuotedString;
        if (shortString)
            return "\"" + std::string(text->value.data, text->value.size) + "\"";

        return std::nullopt;
    }

    // An if-else expression gives one value, so a branch that's a call keeps only its first
    void checkBranch(AstExpr* branch)
    {
        AstExprCall* call = branch->as<AstExprCall>();
        std::string discarded = call ? discardedValues(call) : "";
        if (discarded.empty())
            return;

        emitWarning(
            *context,
            LintWarning::Code_DiscardedValues,
            call->location,
            "An if-else expression truncates this call to its first return, discarding %s. Wrap in parentheses to silence",
            discarded.c_str()
        );
    }

    // `expr` comes before `next` in a list, so a call there keeps only its first value
    void checkBefore(AstExpr* expr, AstExpr* next)
    {
        AstExprCall* call = expr->as<AstExprCall>();
        bool discards = call && !discardedValues(call).empty();
        if (!discards)
            return;

        std::optional<std::string> callText = quoted(call);
        std::optional<std::string> nextText = quoted(next);
        std::string after = nextText ? "expression '" + *nextText + "'" : std::string("another value");
        std::string wrap = callText ? "'" + *callText + "'" : std::string("the call");

        emitWarning(
            *context,
            LintWarning::Code_DiscardedValues,
            call->location,
            "This call is truncated to its first value at runtime because %s is used directly after it in a list of values. "
            "If this is intentional, wrap %s in parentheses to silence",
            after.c_str(),
            wrap.c_str()
        );
    }

    // `operator` gives one value, so a call as its operand keeps only its first
    void checkOperand(AstExpr* operand, const char* operatorName)
    {
        AstExprCall* call = operand->as<AstExprCall>();
        bool discards = call && !discardedValues(call).empty();
        if (!discards)
            return;

        std::optional<std::string> callText = quoted(call);
        std::string wrap = callText ? "'" + *callText + "'" : std::string("the call");

        emitWarning(
            *context,
            LintWarning::Code_DiscardedValues,
            call->location,
            "This call is truncated to its first value at runtime because %s gives one value. If this is intentional, wrap %s in "
            "parentheses to silence",
            operatorName,
            wrap.c_str()
        );
    }

    // The last value of a list, where a call keeps every value: `return x or f()` gives only f's first, unlike `return f()`.
    // Only the right operand is checked, since `string.find(s, ",") or #s + 1` tests the left one's first value on purpose.
    void checkLast(AstExpr* expr)
    {
        AstExprBinary* binary = expr->as<AstExprBinary>();
        if (binary && binary->op == AstExprBinary::Or)
            checkOperand(binary->right, "'or'");
        else if (binary && binary->op == AstExprBinary::And)
            checkOperand(binary->right, "'and'");
        // Luwu ok operators: `res ? default()` and a chain ending in a call (`a?.b()`) give one value too. `?` groups to
        // the right, so `a ? b ? f()` checks the `?` on its right.
        else if (AstExprOkCoalesce* coalesce = expr->as<AstExprOkCoalesce>())
        {
            if (coalesce->right->is<AstExprOkCoalesce>())
                checkLast(coalesce->right);
            else
                checkOperand(coalesce->right, "'?'");
        }
        else if (AstExprOkChain* chain = expr->as<AstExprOkChain>())
            checkOperand(chain->expr, "a '?' chain");
    }

    // An argument list, a return or a table constructor uses every value its last item gives
    static constexpr size_t kEveryValue = ~size_t(0);

    // Every item of `list`. `kept` is how many of the values are used, like a declaration's names: a call whose extra
    // values would go past them loses nothing.
    void checkList(const AstArray<AstExpr*>& list, size_t kept)
    {
        for (size_t i = 0; i + 1 < list.size && i + 1 < kept; ++i)
            checkBefore(list.data[i], list.data[i + 1]);

        if (list.size != 0 && kept > list.size)
            checkLast(list.data[list.size - 1]);
    }

    bool visit(AstExprIfElse* node) override
    {
        checkBranch(node->trueExpr);
        checkBranch(node->falseExpr);
        return true;
    }

    // `assert(string.find(s, x), "message")` tests the call's first value on purpose
    bool assertsWithMessage(AstExprCall* call)
    {
        AstExprGlobal* callee = call->func->as<AstExprGlobal>();
        if (!callee || callee->name != "assert" || call->args.size < 2)
            return false;

        AstExpr* message = call->args.data[1];
        if (message->is<AstExprConstantString>() || message->is<AstExprInterpString>())
            return true;

        // A message may be optional, or not typed at all. Only a known non-string (`assert(f(), code)`) isn't one.
        std::optional<TypeId> messageType = context->getType(message);
        if (!messageType)
            return true;

        TypeId ty = follow(*messageType);
        if (is<AnyType, UnknownType, ErrorType>(ty))
            return true;

        if (const UnionType* options = get<UnionType>(ty))
        {
            for (TypeId option : options)
            {
                TypeId followed = follow(option);
                if (!isString(followed) && !isNil(followed))
                    return false;
            }
            return true;
        }

        return isString(ty);
    }

    bool visit(AstExprCall* node) override
    {
        if (!assertsWithMessage(node))
            checkList(node->args, kEveryValue);
        return true;
    }

    bool visit(AstExprTable* node) override
    {
        // only a list item can keep several values, and only as the constructor's last item
        for (size_t i = 0; i + 1 < node->items.size; ++i)
        {
            const AstExprTable::Item& item = node->items.data[i];
            if (item.kind == AstExprTable::Item::Kind::List)
                checkBefore(item.value, node->items.data[i + 1].value);
        }

        if (node->items.size != 0 && node->items.data[node->items.size - 1].kind == AstExprTable::Item::Kind::List)
            checkLast(node->items.data[node->items.size - 1].value);
        return true;
    }

    bool visit(AstStatLocal* node) override
    {
        checkList(node->values, node->vars.size);
        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        checkList(node->values, node->vars.size);
        return true;
    }

    bool visit(AstStatReturn* node) override
    {
        checkList(node->list, kEveryValue);
        return true;
    }
};

// Luwu: how many union or intersection members deep classifyIterated looks. Types can be cyclic.
constexpr int kMaxIterationTypeDepth = 8;

// Luwu: what iterating a value directly (`for k, v in t`) does differently from `pairs(t)` and `ipairs(t)`, from its type.
// A union or intersection has a fact when any of its members does.
struct IteratedValue
{
    // `for k, v in t` calls `t`: its metatable has `__call` and no `__iter`
    bool callsIt = false;
    // `pairs` and `ipairs` skip its `__iter`
    bool hasIter = false;
    // An object or extern type, which `pairs` and `ipairs` can't iterate at all
    bool notATable = false;
    // Keys `ipairs` doesn't visit and `for i, v in t` would: named properties, or an indexer whose keys aren't numbers
    bool hasNonArrayKeys = false;
    // Elements that can be `nil`, where `ipairs` stops and `for i, v in t` doesn't
    bool hasOptionalElements = false;
};

static void classifyIterated(TypeId ty, IteratedValue& result, int depth)
{
    if (depth > kMaxIterationTypeDepth)
        return;

    ty = follow(ty);

    std::vector<TypeId> members;
    if (const UnionType* ut = get<UnionType>(ty))
        members = ut->options;
    else if (const IntersectionType* it = get<IntersectionType>(ty))
        members = it->parts;

    if (!members.empty())
    {
        for (TypeId member : members)
            classifyIterated(member, result, depth + 1);
        return;
    }

    if (get<ExternType>(ty))
    {
        result.notATable = true;
        return;
    }

    const TableType* table = get<TableType>(ty);
    if (const MetatableType* mtv = get<MetatableType>(ty))
    {
        table = get<TableType>(follow(mtv->table));
        if (const TableType* metamethods = get<TableType>(follow(mtv->metatable)))
        {
            const bool hasIter = metamethods->props.count("__iter") > 0;
            result.hasIter |= hasIter;
            result.callsIt |= !hasIter && metamethods->props.count("__call") > 0;
        }
    }

    if (!table)
        return;

    if (!table->props.empty())
        result.hasNonArrayKeys = true;

    if (table->indexer)
    {
        if (!isNumber(follow(table->indexer->indexType)))
            result.hasNonArrayKeys = true;
        if (isOptional(table->indexer->indexResultType))
            result.hasOptionalElements = true;
    }
}

// Luwu: `a` or `a.b.c`, how a message names the iterated value in the code it suggests; "t" for anything else
static std::string iteratedName(AstExpr* expr)
{
    if (AstExprGroup* group = expr->as<AstExprGroup>())
        return iteratedName(group->expr);
    if (AstExprLocal* local = expr->as<AstExprLocal>())
        return local->local->name.value;
    if (AstExprGlobal* global = expr->as<AstExprGlobal>())
        return global->name.value;
    if (AstExprIndexName* index = expr->as<AstExprIndexName>(); index && index->op == '.')
    {
        std::string base = iteratedName(index->expr);
        if (base != "t")
            return base + "." + index->index.value;
    }
    return "t";
}

// Luwu: `pairs` and `ipairs`, which generalized iteration (`for k, v in t`) replaces. Each is its own lint so a module
// can keep using one without turning off DeprecatedApi or the other. A call is only reported where iterating the value
// directly does the same thing, or where `pairs` is the likely mistake: it skips an `__iter` the value was made to be
// iterated with. Code that reads raw entries on purpose (a pretty printer) is told how to silence it, since a value
// typed as a plain table can still have a metatable at runtime. Nothing is suggested for a table with `__call`
// (iterating it calls it), an object or extern type (neither form iterates it), or, for `ipairs`, a table with other
// keys or `nil` elements.
class LintLuaIterators : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintLuaIterators pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // `pairs(t)` and `ipairs(t)` loop calls in a branch of an `if` whose other branch iterates `t` directly. Code that
    // writes both forms for the same value chose `pairs` on purpose:
    // `if tt.caniteratenormally(t) then for k, v in t do ... else for k, v in pairs(t) do ...`
    DenseHashSet<AstExprCall*> chosenOnPurpose{nullptr};

    // The values a branch iterates directly (`for k, v in t`) and its `pairs(t)`/`ipairs(t)` loop calls, outside functions
    struct BranchLoops : AstVisitor
    {
        std::vector<AstExpr*> direct;
        std::vector<AstExprCall*> viaPairs;

        bool visit(AstStatForIn* node) override
        {
            if (node->values.size != 1)
                return true;

            AstExpr* value = unwrapGroup(node->values.data[0]);
            AstExprCall* call = value->as<AstExprCall>();
            AstExprGlobal* global = call ? call->func->as<AstExprGlobal>() : nullptr;
            bool viaIterator = global && call->args.size == 1 && (global->name == "pairs" || global->name == "ipairs");
            if (viaIterator)
                viaPairs.push_back(call);
            else
                direct.push_back(value);
            return true;
        }

        bool visit(AstExprFunction*) override
        {
            return false;
        }
    };

    bool visit(AstStatIf* node) override
    {
        // The `then` block, each `elseif`'s, and the final `else`
        std::vector<BranchLoops> branches;
        for (AstStatIf* clause = node; clause;)
        {
            branches.emplace_back();
            clause->thenbody->visit(&branches.back());

            AstStat* rest = clause->elsebody;
            clause = rest ? rest->as<AstStatIf>() : nullptr;
            if (rest && !clause)
            {
                branches.emplace_back();
                rest->visit(&branches.back());
            }
        }

        for (size_t i = 0; i < branches.size(); ++i)
        {
            for (AstExprCall* call : branches[i].viaPairs)
                markIfIteratedDirectly(call, branches, i);
        }

        return true;
    }

    void markIfIteratedDirectly(AstExprCall* call, const std::vector<BranchLoops>& branches, size_t branch)
    {
        for (size_t j = 0; j < branches.size(); ++j)
        {
            if (j == branch)
                continue;

            for (AstExpr* value : branches[j].direct)
            {
                if (sameTarget(call->args.data[0], value))
                    chosenOnPurpose.insert(call);
            }
        }
    }

    bool visit(AstExprCall* node) override
    {
        AstExprGlobal* global = node->func->as<AstExprGlobal>();
        const bool isPairs = global && global->name == "pairs";
        const bool isIpairs = global && global->name == "ipairs";
        if (!isPairs && !isIpairs)
            return true;

        if (chosenOnPurpose.contains(node))
        {
            for (AstExpr* arg : node->args)
                arg->visit(this);
            return false;
        }

        IteratedValue iterated;
        std::string name = "t";
        if (node->args.size > 0)
        {
            AstExpr* arg = node->args.data[0];
            name = iteratedName(arg);
            if (std::optional<TypeId> ty = context->getType(arg))
                classifyIterated(*ty, iterated, 0);
        }

        // Iterating it directly wouldn't iterate its entries, so there's nothing to suggest
        const bool suggestible = !iterated.callsIt && !iterated.notATable;
        const bool ipairsMeansIt = isIpairs && (iterated.hasNonArrayKeys || iterated.hasOptionalElements);
        if (suggestible && iterated.hasIter)
            reportSkippedIter(global, name);
        else if (suggestible && !ipairsMeansIt)
            report(global, name);

        for (AstExpr* arg : node->args)
            arg->visit(this);
        return false;
    }

    bool visit(AstExprGlobal* node) override
    {
        report(node, "t");
        return true;
    }

    void report(AstExprGlobal* node, const std::string& name)
    {
        if (node->name == "pairs")
            emitWarning(
                *context,
                LintWarning::Code_Pairs,
                node->location,
                "'pairs' is deprecated; use 'for key, value in %s do' directly.\n"
                "\n"
                "Help (pairs):\n"
                "  - In Luau and Luwu you can directly iterate over tables (generalized iteration)\n"
                "  - Unlike 'pairs', generalized iteration uses the '__iter' metamethod of a table, object or extern type when it "
                "has one\n"
                "  - To skip '__iter' on purpose (in a pretty printer or a serializer), add '--@[nolint(Pairs)]' above it or "
                "'--!nolint LuaIterators'",
                name.c_str()
            );
        else if (node->name == "ipairs")
            emitWarning(
                *context,
                LintWarning::Code_Ipairs,
                node->location,
                "'ipairs' is deprecated; use 'for index, value in %s do' directly.\n"
                "\n"
                "Help (ipairs):\n"
                "  - In Luau and Luwu you can directly iterate over tables (generalized iteration)\n"
                "  - Unlike 'ipairs', generalized iteration doesn't stop at the first 'nil'\n"
                "  - If you want to stop at the first nil, add '--@[nolint(Ipairs)]' above it or '--!nolint LuaIterators' to silence",
                name.c_str()
            );
    }

    void reportSkippedIter(AstExprGlobal* node, const std::string& name)
    {
        const bool isPairs = node->name == "pairs";
        emitWarning(
            *context,
            isPairs ? LintWarning::Code_Pairs : LintWarning::Code_Ipairs,
            node->location,
            "'%s' skips the '__iter' of '%s'; iterate it with 'for %s, value in %s do'.\n"
            "\n"
            "Help (%s):\n"
            "  - To skip '__iter' on purpose (in a pretty printer or a serializer), add '--@[nolint(%s)]' above it or "
            "'--!nolint LuaIterators'",
            node->name.value,
            name.c_str(),
            isPairs ? "key" : "index",
            name.c_str(),
            node->name.value,
            isPairs ? "Pairs" : "Ipairs"
        );
    }
};

// Luwu structured runtime errors: a string error that says "unreachable" or "TODO", which the `unreachable` and `todo`
// globals raise as `Error.Unreachable` and `Error.Unimplemented`. Only in Luwu modules, where those globals exist.
class LintErrorStrings : AstVisitor
{
public:
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the clauses of `v is A(n) | B(n)` end in an
    // `error("unreachable")` nobody wrote
    bool visitsPatternClauses() const override
    {
        return false;
    }

    LUAU_NOINLINE static void process(LintContext& context)
    {
        if (!context.module || context.module->language != Language::Luwu || !resultLibraryEnabled())
            return;

        LintErrorStrings pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // The global the error points at, and what goes in its call
    struct Replacement
    {
        const char* global;
        // the text after the keyword, empty for none
        std::string message;
    };

    // `text` is `keyword` alone or `keyword: message`, ignoring case and the spaces around them
    static std::optional<std::string> matchKeyword(std::string_view text, std::string_view keyword)
    {
        auto trimmed = [](std::string_view s)
        {
            size_t first = s.find_first_not_of(" \t");
            if (first == std::string_view::npos)
                return std::string_view();
            size_t last = s.find_last_not_of(" \t");
            return s.substr(first, last - first + 1);
        };

        std::string_view body = trimmed(text);
        if (body.size() < keyword.size())
            return std::nullopt;
        for (size_t i = 0; i < keyword.size(); ++i)
        {
            if (tolower((unsigned char)body[i]) != keyword[i])
                return std::nullopt;
        }

        std::string_view rest = trimmed(body.substr(keyword.size()));
        if (rest.empty())
            return std::string();
        if (rest[0] != ':')
            return std::nullopt;
        return std::string(trimmed(rest.substr(1)));
    }

    static std::optional<Replacement> replacementFor(std::string_view text)
    {
        if (std::optional<std::string> message = matchKeyword(text, "unreachable"))
            return Replacement{"unreachable", *message};
        for (std::string_view keyword : {"todo", "not implemented", "unimplemented"})
        {
            if (std::optional<std::string> message = matchKeyword(text, keyword))
                return Replacement{"todo", *message};
        }
        return std::nullopt;
    }

    // `s` as a double-quoted string literal
    static std::string quoted(const std::string& s)
    {
        std::string result = "\"";
        for (char c : s)
        {
            if (c == '"' || c == '\\')
                result += '\\';
            result += c;
        }
        return result + "\"";
    }

    bool visit(AstExprCall* node) override
    {
        // `error("unreachable")`; a level argument changes where the error points, which the globals don't take
        AstExprConstantString* text = nullptr;
        if (isGlobalCall(node, "error") && node->args.size == 1)
            text = node->args.data[0]->as<AstExprConstantString>();

        // `assert(false, "unreachable")`
        bool assertsFalse = isGlobalCall(node, "assert") && node->args.size == 2 && node->args.data[0]->is<AstExprConstantBool>() &&
                            !node->args.data[0]->as<AstExprConstantBool>()->value;
        if (assertsFalse)
            text = node->args.data[1]->as<AstExprConstantString>();

        if (!text)
            return true;

        std::optional<Replacement> replacement = replacementFor(std::string_view(text->value.data, text->value.size));
        if (!replacement)
            return true;

        bool needsReason = strcmp(replacement->global, "unreachable") == 0 && replacement->message.empty();
        if (needsReason)
        {
            emitWarning(
                *context,
                LintWarning::Code_ErrorStrings,
                node->location,
                "Use 'unreachable(\"...\")' here, with a reason this can't happen; it raises an Error.Unreachable that 'try' can match"
            );
            return true;
        }

        std::string call = std::string(replacement->global) + "(" + (replacement->message.empty() ? "" : quoted(replacement->message)) + ")";
        const char* variant = strcmp(replacement->global, "unreachable") == 0 ? "Error.Unreachable" : "Error.Unimplemented";
        LintWarning* warning = emitWarning(
            *context,
            LintWarning::Code_ErrorStrings,
            node->location,
            "Use '%s' here; it raises an %s that 'try' can match",
            call.c_str(),
            variant
        );
        if (warning)
            warning->fixes.push_back({"Call '" + std::string(replacement->global) + "' instead", {{node->location, call}}});
        return true;
    }
};

// Luwu try expressions: reports a condition that is only a `try`. `if try f() then` always runs its
// body because `Ok` and `Err` are both truthy.
class LintTryTruthiness : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintTryTruthiness pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    // Longer code is cut to `...` in the message
    static constexpr size_t kMaxShownCode = 40;

    LintContext* context;

    // What the user should have written instead of a condition
    struct Rewrite
    {
        std::string condition;
        // the test was written, but inside the `try`
        bool movesTest = false;
    };

    // The source of `(try f())` followed by a test that it worked, or nullopt when no syntax for that test is on
    static std::optional<std::string> withOkTest(const std::string& tried, bool negated)
    {
        // Luwu ok operators: `(try f())?`
        if (FFlag::DebugLuwuOkOperators)
            return (negated ? "not " : "") + tried + "?";
        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `(try f()) is Ok`
        if (FFlag::DebugLuwuMatchExpressions)
            return tried + (negated ? " is not Ok" : " is Ok");
        return std::nullopt;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): whether every alternative is `Ok` or `Err`, so the
    // pattern was written for the `try`'s result and not for what its call returned
    static bool testsResult(const AstExprMatchPattern* pattern)
    {
        for (const AstPatternAlternative& alternative : pattern->alternatives)
        {
            AstExprGlobal* tested = alternative.operand ? alternative.operand->as<AstExprGlobal>() : nullptr;
            if (!tested || (tested->name != "Ok" && tested->name != "Err"))
                return false;
        }
        return !pattern->implements;
    }

    // `(try f()) is Err(NotFound)` for the `f() is Err(NotFound)` inside a `try`, or nullopt when the pattern tests what
    // `f()` returned
    static std::optional<Rewrite> rewritePattern(AstExprMatchPattern* pattern, bool negated)
    {
        AstExprCall* call = pattern->value ? pattern->value->as<AstExprCall>() : nullptr;
        if (!call || !testsResult(pattern))
            return std::nullopt;

        std::string value = toString(call);
        std::string code = toString(pattern);
        std::string_view keyword = pattern->negated ? "is not " : "is ";
        size_t start = code.find(keyword, value.size());
        if (start == std::string::npos)
            return std::nullopt;

        std::optional<std::string> alternatives = shortCode(code.substr(start + keyword.size()));
        if (!alternatives)
            alternatives = toString(pattern->alternatives.data[0].operand) + "(...)";

        const char* test = negated != pattern->negated ? " is not " : " is ";
        return Rewrite{"(try " + shown(call) + ")" + test + *alternatives, /* movesTest= */ true};
    }

    // The source of `expr` when it's short, or nullopt. Its strings are written in double quotes because the message puts
    // the code in single quotes.
    static std::optional<std::string> shortCode(AstExpr* expr)
    {
        return shortCode(toString(expr));
    }

    static std::optional<std::string> shortCode(std::string code)
    {
        bool onlySingleQuotes = code.find_first_of("\"`") == std::string::npos;
        if (onlySingleQuotes)
            std::replace(code.begin(), code.end(), '\'', '"');

        bool fits = code.size() <= kMaxShownCode && code.find_first_of("'\n") == std::string::npos;
        return fits ? std::optional<std::string>(code) : std::nullopt;
    }

    // `expr` on one line. The arguments of a long call become `...`, as in `read(...)`
    static std::string shown(AstExpr* expr)
    {
        if (std::optional<std::string> code = shortCode(expr))
            return *code;

        AstExprCall* call = expr->as<AstExprCall>();
        std::optional<std::string> callee = call ? shortCode(call->func) : std::nullopt;
        return callee ? *callee + "(...)" : "...";
    }

    // Moves the `try` over the first call of `operand`, the whole expression `try` takes, and tests the result. `try f() and x`
    // becomes `(try f())? and x`. Returns nullopt when `operand` doesn't start with a call: `try` may not be what the
    // condition needs there.
    static std::optional<Rewrite> rewrite(AstExpr* operand, bool negated)
    {
        AstExprBinary* binary = operand->as<AstExprBinary>();
        bool joins = binary && (binary->op == AstExprBinary::And || binary->op == AstExprBinary::Or);
        if (joins)
        {
            std::optional<Rewrite> left = rewrite(binary->left, negated);
            if (left)
                left->condition += " " + toString(binary->op) + " " + shown(binary->right);
            return left;
        }

        if (AstExprMatchPattern* pattern = operand->as<AstExprMatchPattern>())
            return rewritePattern(pattern, negated);

        // Luwu ok operators: `try f()?` tests what `f()` returned, inside the `try`
        AstExprOkTest* test = operand->as<AstExprOkTest>();
        if (test)
            operand = test->expr;

        if (!operand->is<AstExprCall>())
            return std::nullopt;

        std::optional<std::string> tested = withOkTest("(try " + shown(operand) + ")", negated);
        return tested ? std::optional<Rewrite>(Rewrite{*tested, test != nullptr}) : std::nullopt;
    }

    // `opening` and `closing` are the words around the condition: `if` and ` then`
    void check(AstExpr* condition, const std::string& opening, const char* closing)
    {
        condition = unwrapGroup(condition);
        AstExprUnary* negation = condition->as<AstExprUnary>();
        bool negated = negation && negation->op == AstExprUnary::Op::Not;
        AstExprTry* tried = (negated ? unwrapGroup(negation->expr) : condition)->as<AstExprTry>();
        if (!tried)
            return;

        std::optional<Rewrite> fixed = rewrite(tried->expr, negated);
        std::string message;
        if (fixed)
            message = "Did you mean '" + opening + " " + fixed->condition + closing + "'?";

        bool explains = !fixed || !fixed->movesTest;
        if (explains)
        {
            message += message.empty() ? "" : " ";
            message += std::string("'") + (negated ? "not " : "") + "try " + shown(tried->expr) + "' is always " + (negated ? "false." : "truthy.");
        }
        Helpifier{}.appendTo(message, "try in a condition", {errorHandlingLink("keeping-the-outcome-as-a-value")});
        emitWarning(*context, LintWarning::Code_TryTruthiness, condition->location, "%s", message.c_str());
    }

    // `if`, or `elseif` for a clause of the `if` around it
    static const char* ifKeyword(const Location& location)
    {
        bool elseif = location.end.column - location.begin.column == strlen("elseif");
        return elseif ? "elseif" : "if";
    }

    // Luwu Guards (rfcs/control-flow/guards.md): the start of a guard, `break if`. A `return`'s values are cut.
    static std::string guardOpening(const AstStatIf* guard)
    {
        AstStat* leave = guard->thenbody->body.data[0];
        if (AstStatReturn* returned = leave->as<AstStatReturn>())
            return returned->list.size == 0 ? "return if" : "return ... if";
        if (leave->is<AstStatGive>())
            return "give ... if";
        return leave->is<AstStatBreak>() ? "break if" : "continue if";
    }

    // A `when` chain keeps its conditions in `clauses`, and `condition` is only the first one's expression, which may be a
    // binding's value (`if const r = try f() when ...`)
    bool visit(AstStatIf* node) override
    {
        if (node->isLeaveGuard)
            check(node->condition, guardOpening(node), "");
        else if (node->clauses.size == 0 && !node->isWhenGuard)
            check(node->condition, ifKeyword(node->ifLocation), " then");
        return true;
    }

    bool visit(AstExprIfElse* node) override
    {
        if (node->clauses.size == 0)
            check(node->condition, ifKeyword(node->ifLocation), " then");
        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        if (node->clauses.size == 0)
            check(node->condition, "while", " do");
        return true;
    }

    bool visit(AstStatRepeat* node) override
    {
        check(node->condition, "until", "");
        return true;
    }
};

// Luwu structured runtime errors: every `todo()` call, so `--!lint Todo` lists the code a module still needs
class LintTodo : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintTodo pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    bool visit(AstExprCall* node) override
    {
        if (!isGlobalCall(node, "todo"))
            return true;

        AstExprConstantString* message = node->args.size == 1 ? node->args.data[0]->as<AstExprConstantString>() : nullptr;
        if (message)
            emitWarning(*context, LintWarning::Code_Todo, node->location, "TODO: %.*s", int(message->value.size), message->value.data);
        else
            emitWarning(*context, LintWarning::Code_Todo, node->location, "TODO: this code isn't written yet");

        return true;
    }
};

// Luwu: `x = x` and `t.x = t.x`, which do nothing; usually a typo for another name
class LintSelfAssignment : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintSelfAssignment pass;
        pass.context = &context;
        pass.strict = context.module && context.module->mode == Mode::Strict;

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    // Assigning a field to itself can be meant to run its `__newindex`, so only strict reports it.
    // TODO(strictness presets): the middle preset should report it too (STRICTNESS.CLAUDE.md, S13).
    bool strict = false;

    bool visit(AstStatAssign* node) override
    {
        size_t pairs = std::min(node->vars.size, node->values.size);
        for (size_t i = 0; i < pairs; ++i)
        {
            AstExpr* var = node->vars.data[i];
            AstExpr* target = unwrapGroup(var);
            bool isName = target->is<AstExprLocal>() || target->is<AstExprGlobal>();
            if (!isName && !strict)
                continue;

            // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x = x or return nil` assigns `x` to itself; the guard alone,
            // `x or return nil`, narrows `x` the same way
            AstExprBinary* guard = asOrLeave(node->values.data[i]);
            if (guard && sameTarget(var, guard->left))
            {
                // A replacement longer than this is described instead of quoted
                constexpr size_t kMaxSuggestionLength = 80;

                Location assignment(var->location.begin, guard->location.end);
                std::string suggestion = toString(guard);
                if (suggestion.size() <= kMaxSuggestionLength)
                    emitWarning(*context, LintWarning::Code_SelfAssignment, assignment, "Replace this with '%s'", suggestion.c_str());
                else
                    emitWarning(*context, LintWarning::Code_SelfAssignment, assignment, "Replace this with the guard on its own");
                continue;
            }

            if (!sameTarget(var, node->values.data[i]))
                continue;

            emitWarning(
                *context,
                LintWarning::Code_SelfAssignment,
                Location(var->location, node->values.data[i]->location),
                "Assigning %s to itself does nothing; did you mean to assign something else?",
                describe(var, "this").c_str()
            );
        }

        return true;
    }

    // Luwu If Local (rfcs/control-flow/if-local.md): `if const s = s then` binds `s` to itself, which tests nothing `if s then` doesn't.
    // An annotated binding (`if local s: string = s`) says something about the type, so it isn't reported.
    void checkClauses(const AstArray<AstIfClause>& clauses, const char* head)
    {
        for (const AstIfClause& clause : clauses)
        {
            if (!clause.local || clause.local->annotation || !clause.expr)
                continue;

            AstExpr* value = unwrapGroup(clause.expr);
            AstName valueName;
            if (AstExprLocal* local = value->as<AstExprLocal>())
                valueName = local->local->name;
            else if (AstExprGlobal* global = value->as<AstExprGlobal>())
                valueName = global->name;

            if (valueName != clause.local->name)
                continue;

            const char* keyword = clause.whenLocation ? "when" : head;
            emitWarning(
                *context,
                LintWarning::Code_SelfAssignment,
                Location(clause.local->location, clause.expr->location),
                "Binding '%s' to itself does nothing; test it directly with '%s %s'",
                clause.local->name.value,
                keyword,
                clause.local->name.value
            );
        }
    }

    bool visit(AstStatIf* node) override
    {
        checkClauses(node->clauses, "if");
        return true;
    }

    bool visit(AstExprIfElse* node) override
    {
        checkClauses(node->clauses, "if");
        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        checkClauses(node->clauses, "while");
        return true;
    }
};

// Luwu: a call that passes more arguments than the function it calls takes. The type checker allows it on purpose for a
// function written in Luau or Luwu. That function ignores extra arguments and can stand in for one that takes more (arity
// subtyping). Extra arguments in a direct call are usually a mistake, like `Paragraph("a", Code("b"))` for
// `Paragraph({ "a", Code("b") })`.
class LintExtraArguments : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintExtraArguments pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // The function a call runs and how many of its parameters the call fills without an argument: `self` for a method
    // call, and the class for a constructor (a class value's `__call`)
    struct Callee
    {
        const FunctionType* function = nullptr;
        size_t implicitParameters = 0;
    };

    // Luwu Traits (rfcs/classes/traits.md): calling a trait runs its `__create`, a factory that may hand its arguments to
    // classes taking more than it declares
    static bool isTraitValue(const ExternType* value)
    {
        const Obj* object = value->relation ? value->relation->get_if<Obj>() : nullptr;
        const ExternType* instance = object ? get<ExternType>(follow(object->ty)) : nullptr;
        return instance && isTraitLike(instance);
    }

    std::optional<Callee> calleeOf(AstExprCall* call) const
    {
        std::optional<TypeId> calleeType = context->getType(call->func);
        if (!calleeType)
            return std::nullopt;

        size_t self = call->self ? 1 : 0;
        TypeId callee = follow(*calleeType);
        if (const FunctionType* function = get<FunctionType>(callee))
            return Callee{function, self};

        const ExternType* cls = get<ExternType>(callee);
        if (cls && isTraitValue(cls))
            return std::nullopt;

        const TableType* metatable = cls && cls->metatable ? get<TableType>(follow(*cls->metatable)) : nullptr;
        if (!metatable)
            return std::nullopt;

        auto constructor = metatable->props.find("__call");
        if (constructor == metatable->props.end() || !constructor->second.readTy)
            return std::nullopt;

        const FunctionType* function = get<FunctionType>(follow(*constructor->second.readTy));
        if (!function)
            return std::nullopt;
        return Callee{function, self + 1};
    }

    // Whether the parameters end in the hidden `...any` tail the type checker gives a function written without `...`
    static bool ignoresExtraArguments(std::optional<TypePackId> tail)
    {
        const VariadicTypePack* variadic = tail ? get<VariadicTypePack>(follow(*tail)) : nullptr;
        return variadic && variadic->hidden;
    }

    static bool isArrayType(TypeId ty)
    {
        const TableType* table = get<TableType>(follow(ty));
        return table && table->indexer && isNumber(follow(table->indexer->indexType));
    }

    // Whether the arguments could have been meant as one array: `ty` accepts an array
    static bool acceptsArray(TypeId ty)
    {
        ty = follow(ty);
        const UnionType* options = get<UnionType>(ty);
        if (!options)
            return isArrayType(ty);

        for (TypeId option : options)
        {
            if (isArrayType(option))
                return true;
        }
        return false;
    }

    static std::string countArguments(size_t count)
    {
        if (count == 0)
            return "no arguments";
        if (count == 1)
            return "1 argument";
        return std::to_string(count) + " arguments";
    }


    bool visit(AstExprCall* call) override
    {
        if (call->args.size == 0)
            return true;

        // `f(x, ...)` forwards whatever the caller passed. A call in the last position is counted as one argument: it's
        // extra even when it gives no values.
        AstExpr* last = call->args.data[call->args.size - 1];
        if (last->is<AstExprVarargs>())
            return true;

        std::optional<Callee> callee = calleeOf(call);
        if (!callee)
            return true;

        auto [parameters, tail] = flatten(callee->function->argTypes);
        if (!ignoresExtraArguments(tail) || parameters.size() < callee->implicitParameters)
            return true;

        size_t takes = parameters.size() - callee->implicitParameters;
        if (call->args.size <= takes)
            return true;

        std::string name = describe(call->func, "This function");
        std::string passes = countArguments(takes) + " but this call passes " + std::to_string(call->args.size);
        AstExpr* first = call->args.data[0];
        bool couldBeOneArray = takes == 1 && !unwrapGroup(first)->is<AstExprTable>() && acceptsArray(parameters[callee->implicitParameters]);
        if (couldBeOneArray)
        {
            std::string wrapped = spellMemberChain(unwrapGroup(call->func)).value_or("f") + "({ ... })";
            emitWarning(
                *context,
                LintWarning::Code_ExtraArguments,
                Location(first->location, last->location),
                "%s takes %s. Write '%s' to pass them as one array",
                name.c_str(),
                passes.c_str(),
                wrapped.c_str()
            );
            return true;
        }

        emitWarning(
            *context,
            LintWarning::Code_ExtraArguments,
            Location(call->args.data[takes]->location, last->location),
            "%s takes %s",
            name.c_str(),
            passes.c_str()
        );
        return true;
    }
};

// Luwu Traits (rfcs/classes/traits.md): a trait method returning `self`, or a new object of self's class
// (`class.of(self)(...)`), with the trait as its return type. That type forgets self's class and its other traits;
// `Self` keeps them. Returning `self` is right; the return type is what to fix, so that is where it is reported. With
// the return type left out, a method returning `self` already returns `Self`.
class LintReturnSelf : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintReturnSelf pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // The return type annotation of a method that says it returns the trait
    static std::optional<Location> traitReturnType(const AstClassMethod& method, AstName trait)
    {
        AstExprFunction* fn = method.function;
        if (!fn->returnAnnotation)
            return std::nullopt;

        AstTypePackExplicit* pack = fn->returnAnnotation->as<AstTypePackExplicit>();
        if (!pack || pack->typeList.types.size != 1 || pack->typeList.tailType)
            return std::nullopt;

        AstTypeReference* ref = pack->typeList.types.data[0]->as<AstTypeReference>();
        if (!ref || ref->prefix || ref->name != trait)
            return std::nullopt;

        return ref->location;
    }

    bool visit(AstStatClass* cls) override
    {
        if (!cls->isTrait)
            return true;

        for (const AstClassMember& member : cls->members)
        {
            const AstClassMethod* method = member.get_if<AstClassMethod>();
            AstExprFunction* fn = method ? method->function : nullptr;
            if (!fn || method->expectLocation)
                continue;

            std::optional<Location> returnType = traitReturnType(*method, cls->name->name);
            if (returnType && returnsSelf(fn, methodSelf(fn)))
                emitWarning(
                    *context,
                    LintWarning::Code_ReturnSelf,
                    *returnType,
                    "Did you mean to return 'Self' here?\n\n"
                    "Help (method returns trait instead of Self):\n"
                    "  - Returning '%s' here loses self's class and any other traits on it\n"
                    "  - Callers rely on knowing self's class to pass into other functions\n"
                    "  - Return 'Self' here so the type checker knows to use the class type instead of the trait type",
                    cls->name->name.value
                );
        }

        return true;
    }
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an `if` or a `match` that tests one value for the members
// of its union type and leaves some out. Only a chain whose every arm tests that value for one or a few members is
// reported, once its arms name most of the union. `@nonexhaustive` turns the lint off for a chain.
class LintNonExhaustive : ArmChainVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        // Every member comes from the type checker
        if (!context.module)
            return;

        LintNonExhaustive pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    // The arms have to name at least this many members, and this share of them unless only one is left out
    static constexpr size_t kMinNamed = 2;
    static constexpr size_t kMinNamedPercent = 75;
    // A message names this many missing members and counts the rest
    static constexpr size_t kMaxShown = 5;

    // One member of the tested value's type
    struct Member
    {
        // How code writes it: `"Leave"`, `true`, `string`, or a class's or trait's name
        std::string text;
        // What it is: one of these, or a primitive `type()` names when both are null
        const SingletonType* singleton = nullptr;
        const ExternType* nominal = nullptr;
        bool named = false;

        // Luwu Nested Declarations (rfcs/nested-declarations.md): how code reaches the class or trait (`Shape.Circle`)
        const Name& path() const
        {
            return nominal->path.empty() ? nominal->name : nominal->path;
        }

        std::string shown() const
        {
            return singleton ? text : "'" + text + "'";
        }
    };

    // The indices of the members a condition tests the chain's value for
    using Test = std::vector<size_t>;

    using ArmChainVisitor::visit;

    LintContext* context = nullptr;
    // The chains whose `@nonexhaustive` is on the statement or table property using their value
    DenseHashSet<AstExpr*> allowed{nullptr};
    // Luwu Enums (rfcs/nested-declarations.md): holds the variants of generic enums with their type arguments
    TypeArena variantTypes;

    static bool isNonexhaustive(const AstArray<AstAttr*>& attributes)
    {
        for (AstAttr* attribute : attributes)
        {
            if (attribute->type == AstAttr::Type::Nonexhaustive)
                return true;
        }
        return false;
    }

    static AstExpr* withoutGroupsAndCasts(AstExpr* expr)
    {
        while (true)
        {
            expr = unwrapGroup(expr);
            AstExprTypeAssertion* cast = expr->as<AstExprTypeAssertion>();
            if (!cast)
                return expr;
            expr = cast->expr;
        }
    }

    void allowValues(const AstArray<AstAttr*>& attributes, const AstArray<AstExpr*>& values)
    {
        if (!isNonexhaustive(attributes))
            return;

        for (AstExpr* value : values)
            allowed.insert(withoutGroupsAndCasts(value));
    }

    // Adds the members of `ty`. Gives false when a test can't name one.
    bool addMembers(TypeId ty, std::vector<Member>& members)
    {
        ty = follow(ty);

        if (const UnionType* options = get<UnionType>(ty))
        {
            for (TypeId option : options)
            {
                if (!addMembers(option, members))
                    return false;
            }
            return true;
        }

        // Luwu Enums (rfcs/nested-declarations.md): the members of an enum are its variants
        const std::vector<TypeId> variants = enumVariants(NotNull{&variantTypes}, ty);
        if (!variants.empty())
        {
            for (TypeId variant : variants)
            {
                if (!addMembers(variant, members))
                    return false;
            }
            return true;
        }

        Member member;
        if (const SingletonType* singleton = get<SingletonType>(ty))
        {
            member.singleton = singleton;
            if (const StringSingleton* string = get<StringSingleton>(singleton))
                member.text = "\"" + escape(string->value) + "\"";
            else if (const BooleanSingleton* boolean = get<BooleanSingleton>(singleton))
                member.text = boolean->value ? "true" : "false";
        }
        else if (const ExternType* nominal = get<ExternType>(ty))
        {
            member.nominal = nominal;
            member.text = member.path();
        }
        else if (const PrimitiveType* primitive = get<PrimitiveType>(ty))
        {
            switch (primitive->type)
            {
            // A chain can leave these out: code usually handles "no value" before it or in its `else`
            case PrimitiveType::NilType:
            case PrimitiveType::NoneType:
                return true;
            case PrimitiveType::Boolean:
            {
                static const SingletonType kTrue{BooleanSingleton{true}};
                static const SingletonType kFalse{BooleanSingleton{false}};
                members.push_back(Member{"true", &kTrue});
                members.push_back(Member{"false", &kFalse});
                return true;
            }
            default:
                member.text = toString(ty);
            }
        }
        else if (get<TableType>(ty) || get<MetatableType>(ty))
        {
            member.text = "table";
        }
        else if (get<FunctionType>(ty))
        {
            member.text = "function";
        }
        else
        {
            return false;
        }

        // A test can't tell two table types apart
        for (const Member& known : members)
        {
            if (known.text == member.text && !known.nominal && !member.nominal)
                return true;
        }
        members.push_back(std::move(member));
        return true;
    }

    // The members a test for `ty` names: none for `nil`. Nothing when it isn't a test for one member, like a trait several
    // of them implement.
    static std::optional<Test> testFor(TypeId ty, const std::vector<Member>& members)
    {
        ty = follow(ty);
        if (const PrimitiveType* primitive = get<PrimitiveType>(ty))
        {
            if (primitive->type == PrimitiveType::NilType || primitive->type == PrimitiveType::NoneType)
                return Test{};
        }

        const SingletonType* singleton = get<SingletonType>(ty);
        const ExternType* nominal = get<ExternType>(ty);
        if (nominal && nominal->relation)
        {
            // A class value stands for its objects
            if (const Obj* object = nominal->relation->get_if<Obj>())
                nominal = get<ExternType>(follow(object->ty));
        }

        Test test;
        bool exact = false;
        for (size_t i = 0; i < members.size(); ++i)
        {
            const Member& member = members[i];
            const bool sameSingleton = singleton && member.singleton && *singleton == *member.singleton;
            const bool related = nominal && member.nominal && (isSubclass(member.nominal, nominal) || isSubclass(nominal, member.nominal));
            if (sameSingleton || related)
                test.push_back(i);
            exact |= related && isSubclass(member.nominal, nominal) && isSubclass(nominal, member.nominal);
        }

        // Luwu Enums (rfcs/nested-declarations.md): `is Shape` lists every variant of `Shape`
        const bool isEnum = nominal && nominal->traitInfo && nominal->traitInfo->isEnum;
        const bool namesOne = test.size() == 1 || ((exact || isEnum) && !test.empty());
        return namesOne ? std::optional<Test>(test) : std::nullopt;
    }

    static std::optional<Test> testForTag(AstName tag, const std::vector<Member>& members)
    {
        const std::string_view name = tag.value;
        const bool isBoolean = name == "boolean";

        Test test;
        for (size_t i = 0; i < members.size(); ++i)
        {
            const Member& member = members[i];
            const bool boolean = member.singleton && get<BooleanSingleton>(member.singleton);
            const bool string = member.singleton && !boolean;
            const bool matches = member.singleton ? (boolean ? isBoolean : name == "string" && string) : !member.nominal && member.text == name;
            if (matches)
                test.push_back(i);
        }

        const bool namesOne = test.size() == 1 || (isBoolean && !test.empty());
        return namesOne ? std::optional<Test>(test) : std::nullopt;
    }

    std::optional<Test> testForOperand(AstExpr* operand, const std::vector<Member>& members)
    {
        operand = unwrapGroup(operand);
        if (operand->is<AstExprConstantNil>())
            return Test{};

        if (AstExprConstantString* string = operand->as<AstExprConstantString>())
        {
            SingletonType singleton{StringSingleton{std::string(string->value.data, string->value.size)}};
            return testForSingleton(singleton, members);
        }
        if (AstExprConstantBool* boolean = operand->as<AstExprConstantBool>())
            return testForSingleton(SingletonType{BooleanSingleton{boolean->value}}, members);

        std::optional<TypeId> type = isStablePath(operand) ? context->getType(operand) : std::nullopt;
        return type ? testFor(*type, members) : std::nullopt;
    }

    static std::optional<Test> testForSingleton(const SingletonType& singleton, const std::vector<Member>& members)
    {
        for (size_t i = 0; i < members.size(); ++i)
        {
            if (members[i].singleton && *members[i].singleton == singleton)
                return Test{i};
        }
        return std::nullopt;
    }

    std::optional<Test> testOfPattern(AstExprMatchPattern* pattern, const std::vector<Member>& members)
    {
        if (pattern->negated)
            return std::nullopt;

        Test test;
        for (const AstPatternAlternative& alternative : pattern->alternatives)
        {
            const bool isTag = alternative.kind == AstPatternAlternative::Tag;
            if (!isTag && !alternative.operand)
                return std::nullopt;

            std::optional<Test> named = isTag ? testForTag(alternative.tag, members) : testForOperand(alternative.operand, members);
            if (!named)
                return std::nullopt;
            test.insert(test.end(), named->begin(), named->end());
        }
        return test;
    }

    // The members `condition` tests `subject` for, or nothing when it asks anything else. `x == "a" and ready` still
    // names "a".
    std::optional<Test> testOf(AstExpr* condition, AstExpr* subject, AstLocal* matchedLocal, const std::vector<Member>& members)
    {
        condition = unwrapGroup(condition);

        if (AstExprMatchPattern* pattern = condition->as<AstExprMatchPattern>())
        {
            const bool testsSubject = pattern->value && readsSubject(pattern->value, subject, matchedLocal);
            return testsSubject ? testOfPattern(pattern, members) : std::nullopt;
        }

        if (AstExprUnary* unary = condition->as<AstExprUnary>())
        {
            const bool isFalsy = unary->op == AstExprUnary::Op::Not && readsSubject(unary->expr, subject, matchedLocal);
            if (!isFalsy)
                return std::nullopt;
            std::optional<Test> falseTest = testForSingleton(SingletonType{BooleanSingleton{false}}, members);
            return falseTest ? falseTest : Test{};
        }

        AstExprBinary* binary = condition->as<AstExprBinary>();
        if (!binary)
            return std::nullopt;

        if (binary->op == AstExprBinary::CompareEq)
        {
            if (readsSubject(binary->left, subject, matchedLocal))
                return testForOperand(binary->right, members);
            if (readsSubject(binary->right, subject, matchedLocal))
                return testForOperand(binary->left, members);
            return std::nullopt;
        }

        const bool joins = binary->op == AstExprBinary::And || binary->op == AstExprBinary::Or;
        if (!joins)
            return std::nullopt;

        std::optional<Test> left = testOf(binary->left, subject, matchedLocal, members);
        std::optional<Test> right = testOf(binary->right, subject, matchedLocal, members);
        if (binary->op == AstExprBinary::And)
            return left ? left : right;
        if (!left || !right)
            return std::nullopt;

        left->insert(left->end(), right->begin(), right->end());
        return left;
    }

    std::optional<Test> testOf(const ChainArm& arm, AstExpr* subject, AstLocal* matchedLocal, const std::vector<Member>& members)
    {
        if (arm.isCase)
        {
            AstExprMatchPattern* pattern = arm.casePattern ? arm.casePattern->as<AstExprMatchPattern>() : nullptr;
            return pattern ? testOfPattern(pattern, members) : std::nullopt;
        }

        if (arm.clauses.size == 0)
            return arm.condition ? testOf(arm.condition, subject, matchedLocal, members) : std::nullopt;

        for (const AstIfClause& clause : arm.clauses)
        {
            if (clause.declaration || !clause.expr)
                continue;
            if (std::optional<Test> test = testOf(clause.expr, subject, matchedLocal, members))
                return test;
        }
        return std::nullopt;
    }

    // The values `condition` tests. The chain could be about any of these.
    static void collectSubjects(AstExpr* condition, std::vector<AstExpr*>& subjects)
    {
        condition = unwrapGroup(condition);

        if (AstExprMatchPattern* pattern = condition->as<AstExprMatchPattern>())
        {
            if (pattern->value && isStablePath(pattern->value))
                subjects.push_back(pattern->value);
        }
        else if (AstExprUnary* unary = condition->as<AstExprUnary>())
        {
            if (unary->op == AstExprUnary::Op::Not && isStablePath(unary->expr))
                subjects.push_back(unary->expr);
        }
        else if (AstExprBinary* binary = condition->as<AstExprBinary>())
        {
            if (binary->op == AstExprBinary::And || binary->op == AstExprBinary::Or)
            {
                collectSubjects(binary->left, subjects);
                collectSubjects(binary->right, subjects);
            }
            else if (binary->op == AstExprBinary::CompareEq)
            {
                for (AstExpr* side : {binary->left, binary->right})
                {
                    if (isStablePath(side))
                        subjects.push_back(side);
                }
            }
        }
    }

    void check(const ArmChain& chain)
    {
        if (chain.arms.size() < 2)
            return;

        std::vector<AstExpr*> subjects;
        if (chain.matched)
        {
            subjects.push_back(chain.matched);
        }
        else
        {
            const ChainArm& first = chain.arms.front();
            if (first.clauses.size == 0 && first.condition)
                collectSubjects(first.condition, subjects);
            for (const AstIfClause& clause : first.clauses)
            {
                if (!clause.declaration && clause.expr)
                    collectSubjects(clause.expr, subjects);
            }
        }

        for (AstExpr* subject : subjects)
        {
            if (check(chain, subject))
                return;
        }
    }

    // Whether `subject` is what the chain tests. Its type is read where the first arm tests it: later arms see it narrowed.
    bool check(const ArmChain& chain, AstExpr* subject)
    {
        std::optional<TypeId> type = context->getType(subject);
        std::vector<Member> members;
        if (!type || !addMembers(*type, members))
            return false;

        // The `string` in `"Linux" | "Windows" | string` stands for strings nobody listed. No arm can name those.
        const auto isStringSingleton = [](const Member& member)
        {
            return member.singleton && get<StringSingleton>(member.singleton);
        };
        if (std::any_of(members.begin(), members.end(), isStringSingleton))
        {
            const auto isString = [](const Member& member)
            {
                return !member.singleton && !member.nominal && member.text == "string";
            };
            members.erase(std::remove_if(members.begin(), members.end(), isString), members.end());
        }

        if (members.size() <= kMinNamed)
            return false;

        size_t namingArms = 0;
        for (const ChainArm& arm : chain.arms)
        {
            std::optional<Test> test = testOf(arm, subject, chain.matchedLocal, members);
            if (!test)
                return false;

            for (size_t index : (*test))
                members[index].named = true;
            namingArms += !test->empty();
        }

        std::vector<const Member*> missing;
        for (const Member& member : members)
        {
            if (!member.named)
                missing.push_back(&member);
        }

        const size_t named = members.size() - missing.size();
        const bool namesMost = missing.size() == 1 || named * 100 >= members.size() * kMinNamedPercent;
        const bool listsMembers = namingArms >= 2 && named >= kMinNamed && namesMost;
        if (listsMembers && !missing.empty())
            report(chain, subject, missing);
        return true;
    }

    void report(const ArmChain& chain, AstExpr* subject, const std::vector<const Member*>& missing)
    {
        std::vector<std::string> names;
        for (const Member* member : missing)
        {
            if (names.size() == kMaxShown)
            {
                names.push_back(std::to_string(missing.size() - kMaxShown) + " more");
                break;
            }
            names.push_back(member->shown());
        }

        const bool isMatch = chain.matched != nullptr;
        const bool single = missing.size() == 1;
        const char* arm = isMatch ? (single ? "a case for it" : "cases for these") : (single ? "a branch for it" : "branches for these");
        const char* attribute = context->module->language == Language::Luwu ? "@nonexhaustive" : "--@[nonexhaustive]";
        std::string value = describe(subject, "The value");

        Location head{chain.keywordLocation.begin, chain.keywordLocation.end};
        if (subject->location.begin.line == head.begin.line)
            head.end = subject->location.end;

        LintWarning* warning = emitWarning(
            *context,
            LintWarning::Code_NonExhaustive,
            head,
            "%s can also be %s. Add %s or put '%s' above this '%s'.",
            value.c_str(),
            MismatchWording::joinedWithOr(names).c_str(),
            arm,
            attribute,
            chain.keyword
        );
        if (warning)
            addFix(*warning, chain, subject, missing);
    }

    // The code naming the class or trait of `member`. It is spelled like the names already in the chain (`Shapes.Circle`).
    std::optional<std::string> nominalCode(const ArmChain& chain, const Member& member)
    {
        for (const ChainArm& arm : chain.arms)
        {
            AstExprMatchPattern* pattern = arm.isCase ? arm.casePattern->as<AstExprMatchPattern>() : nullptr;
            if (!pattern && arm.condition)
                pattern = unwrapGroup(arm.condition)->as<AstExprMatchPattern>();
            if (!pattern)
                continue;

            for (const AstPatternAlternative& alternative : pattern->alternatives)
            {
                AstExprIndexName* path = alternative.operand ? alternative.operand->as<AstExprIndexName>() : nullptr;
                std::optional<TypeId> holder = path ? context->getType(path->expr) : std::nullopt;
                std::optional<TypeId> value = holder ? memberOf(*holder, member.nominal->name) : std::nullopt;
                if (value && isValueOf(*value, member))
                    return toString(path->expr) + "." + member.nominal->name;
            }
        }

        // Luwu Nested Declarations (rfcs/nested-declarations.md): read `Shape.Circle` from the `Shape` in scope
        const std::vector<std::string_view> names = split(member.path(), '.');
        ScopePtr scope = findScopeAtPosition(*context->module, chain.keywordLocation.begin);
        std::optional<Binding> binding = scope ? scope->linearSearchForBinding(std::string(names.front())) : std::nullopt;
        std::optional<TypeId> value = binding ? std::optional<TypeId>(binding->typeId) : std::nullopt;
        for (size_t i = 1; value && i < names.size(); ++i)
            value = memberOf(*value, Name(names[i]));

        if (value && isValueOf(*value, member))
            return member.path();
        return std::nullopt;
    }

    // The type `holder.name` reads
    static std::optional<TypeId> memberOf(TypeId holder, const Name& name)
    {
        if (const ExternType* nominal = get<ExternType>(follow(holder)))
        {
            const Property* nested = lookupExternTypeProp(nominal, name);
            return nested ? nested->readTy : std::nullopt;
        }

        const TableType* table = getTableType(holder);
        if (!table)
            return std::nullopt;

        auto prop = table->props.find(name);
        return prop != table->props.end() ? prop->second.readTy : std::nullopt;
    }

    // Whether `value` is the class or trait whose objects `member` is
    static bool isValueOf(TypeId value, const Member& member)
    {
        const ExternType* nominal = get<ExternType>(follow(value));
        // Luwu Tags (rfcs/tags.md): the name of a bodyless tag (`tag Stop`) holds the tag itself
        if (nominal && luwuNominalKindOf(value) == LuwuNominalKind::Tag)
            return nominal == member.nominal;

        const Obj* object = nominal && nominal->relation ? nominal->relation->get_if<Obj>() : nullptr;
        const ExternType* objectType = object ? get<ExternType>(follow(object->ty)) : nullptr;
        return objectType && isSubclass(member.nominal, objectType);
    }

    // The header of an arm for `member`, or nothing when the code here has no name for it
    std::optional<std::string> newHeader(const ArmChain& chain, AstExpr* subject, const Member& member)
    {
        std::string code = member.text;
        if (member.nominal)
        {
            std::optional<std::string> name = nominalCode(chain, member);
            if (!name)
                return std::nullopt;
            code = *name;
        }

        const char* test = member.nominal && isTraitLike(member.nominal) ? "implements" : "is";
        if (chain.matched)
            return std::string("case ") + test + " " + code + " then";
        return "elseif " + toString(subject) + " " + (member.singleton ? "==" : test) + " " + code + " then";
    }

    void addFix(LintWarning& warning, const ArmChain& chain, AstExpr* subject, const std::vector<const Member*>& missing)
    {
        const ChainArm& last = chain.arms.back();
        if (!chain.newArmAt || !last.body)
            return;

        const Position at = *chain.newArmAt;
        const unsigned armColumn = last.keyword.begin.column;
        const unsigned bodyColumn = last.body->location.begin.column;
        const bool bodyOnOwnLine = last.body->location.begin.line > last.keyword.begin.line;
        const bool armOnOwnLine = at.line > last.body->location.end.line;

        // A tab counts as one column: a body one column in is indented with tabs
        const char indent = bodyOnOwnLine && bodyColumn == armColumn + 1 ? '\t' : ' ';
        const std::string armIndent(armColumn, indent);
        const std::string bodyBreak = bodyOnOwnLine ? "\n" + std::string(bodyColumn, indent) : " ";
        const std::string armBreak = armOnOwnLine ? "\n" + std::string(at.column, indent) : " ";

        // `todo` is a global where the try expressions library is loaded
        ScopePtr scope = findScopeAtPosition(*context->module, chain.keywordLocation.begin);
        const char* body = scope && scope->linearSearchForBinding("todo") ? "todo()" : "error(\"TODO\")";

        std::string arms;
        for (const Member* member : missing)
        {
            std::optional<std::string> header = newHeader(chain, subject, *member);
            if (!header)
                return;

            const bool continues = !arms.empty() && armOnOwnLine;
            if (continues)
                arms += "\n" + armIndent;
            else if (!arms.empty())
                arms += " ";
            else if (armOnOwnLine && at.column < armColumn)
                arms += std::string(armColumn - at.column, indent);
            arms += *header + bodyBreak + body;
        }
        arms += armBreak;

        const char* arm = chain.matched ? "case" : "branch";
        const std::string title = missing.size() == 1 ? std::string("Add a ") + arm + " for " + missing[0]->shown()
                                                      : std::string("Add the missing ") + (chain.matched ? "cases" : "branches");
        warning.fixes.push_back({title, {{Location{at, at}, arms}}});
    }

    void visitChain(const ArmChain& chain) override
    {
        if (!isNonexhaustive(chain.attributes) && !allowed.contains(chain.expr))
            check(chain);
    }

    bool visit(AstStatLocal* node) override
    {
        allowValues(node->attributes, node->values);
        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        allowValues(node->attributes, node->values);
        return true;
    }

    bool visit(AstStatReturn* node) override
    {
        allowValues(node->attributes, node->list);
        return true;
    }

    bool visit(AstExprTable* node) override
    {
        for (const AstExprTable::Item& item : node->items)
        {
            if (isNonexhaustive(item.attributes))
                allowed.insert(withoutGroupsAndCasts(item.value));
        }
        return true;
    }
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an arm of a `match` or an `if` that never runs because
// earlier arms take every value it matches, such as a repeated `case is Cat` or anything after `case other`
class LintUnreachableArm : ArmChainVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintUnreachableArm pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context = nullptr;

    static std::string linesOf(const std::vector<Location>& arms)
    {
        std::vector<std::string> lines;
        for (const Location& arm : arms)
        {
            std::string line = std::to_string(arm.begin.line + 1);
            if (lines.empty() || lines.back() != line)
                lines.push_back(std::move(line));
        }
        return (lines.size() == 1 ? "line " : "lines ") + MismatchWording::joinedWithAnd(lines);
    }

    void visitChain(const ArmChain& chain) override
    {
        for (const UnreachableArm& unreachable : findUnreachableArms(chain, context->module))
        {
            const ChainArm& arm = *unreachable.arm;
            const bool single = unreachable.takenBy.size() == 1;
            const std::string kind = chain.matched ? "arm" : "branch";
            const std::string earlier = kind + (single ? "" : chain.matched ? "s" : "es");
            const std::string verb = single ? "takes" : "take";
            const std::string values = unreachable.afterCatchAll ? "every value" : "every value this one matches";
            AstExpr* test = arm.casePattern ? arm.casePattern : arm.condition;

            std::string message = "This " + kind + " never runs because the " + earlier + " on " + linesOf(unreachable.takenBy) + " " + verb + " " + values;
            emitWarningWithNote(
                *context,
                LintWarning::Code_UnreachableArm,
                test ? Location{arm.keyword.begin, test->location.end} : arm.keyword,
                std::move(message),
                unreachable.takenBy.front(),
                "This " + kind + " takes those values first"
            );
        }
    }
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `x is "meow"` or `x is not LIMIT`, a pattern with one
// value that reads better as `x == "meow"` or `x ~= LIMIT`. A union of values (`x is "Meow" | "meow"`) saves repeating `x`
// and isn't reported, and neither is a `case` arm.
class LintIsComparison : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintIsComparison pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // Every value of the type is a primitive or a singleton, so a name holding one can't be a class
    static bool holdsPlainValues(TypeId ty)
    {
        ty = follow(ty);
        if (get<PrimitiveType>(ty) || get<SingletonType>(ty))
            return true;

        const UnionType* options = get<UnionType>(ty);
        if (!options)
            return false;

        for (TypeId option : options)
        {
            if (!holdsPlainValues(option))
                return false;
        }
        return true;
    }

    // `nil` or `none`, which a pattern checks for like a type (`x is None`)
    static bool isNothing(TypeId ty)
    {
        const PrimitiveType* primitive = get<PrimitiveType>(follow(ty));
        return primitive && (primitive->type == PrimitiveType::NilType || primitive->type == PrimitiveType::NoneType);
    }

    // A literal other than `nil` and `none`, or a name holding other plain values, with nothing destructured from it. Type
    // checks (`x is string`) are never comparisons.
    bool comparesOneValue(const AstPatternAlternative& alternative)
    {
        AstExpr* operand = alternative.operand;
        if (!operand || alternative.location != operand->location)
            return false;

        if (alternative.kind == AstPatternAlternative::Value)
            return operand->is<AstExprConstantString>() || operand->is<AstExprConstantNumber>() || operand->is<AstExprConstantBool>();

        std::optional<TypeId> type = alternative.kind == AstPatternAlternative::Class ? context->getType(operand) : std::nullopt;
        return type && !isNothing(*type) && holdsPlainValues(*type);
    }

    // The operand as the user wrote it: a string keeps its quotes, which the printer turns into single quotes
    static std::string operandText(AstExpr* operand)
    {
        const AstExprConstantString* string = operand->as<AstExprConstantString>();
        if (!string || string->quoteStyle != AstExprConstantString::QuoteStyle::QuotedSimple)
            return toString(operand);
        return "\"" + std::string(string->value.data, string->value.size) + "\"";
    }

    bool visit(AstExprMatchPattern* node) override
    {
        bool comparison = node->value && !node->implements && node->alternatives.size == 1 && comparesOneValue(node->alternatives.data[0]);
        if (comparison)
        {
            std::string value = toString(node->value);
            std::string operand = operandText(node->alternatives.data[0].operand);
            emitWarning(
                *context, LintWarning::Code_IsComparison, node->location, "Did you mean '%s %s %s'?", value.c_str(), node->negated ? "~=" : "==", operand.c_str()
            );
        }
        return true;
    }
};

// Luwu Traits (rfcs/classes/traits.md): an `inherit(...)` pattern that a keyword spells, or that is the member's placement
// without any modifier. `static`, `shared` and `own` read faster than the words they stand for.
class LintPlacementKeyword : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintPlacementKeyword pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    bool visit(AstStatClass* node) override
    {
        for (const AstClassMember& member : node->members)
        {
            const AstClassProperty* prop = member.get_if<AstClassProperty>();
            const AstClassMethod* method = member.get_if<AstClassMethod>();
            const AstClassInheritPattern* pattern = prop ? prop->inheritPattern : method->inheritPattern;
            if (!pattern || pattern->placement.empty())
                continue;

            const bool takesSelf = method && hasSelfParameter(*method->function);
            check(node, *pattern, prop != nullptr, takesSelf, prop ? wordAfter(*prop, *pattern) : wordAfter(*method, *pattern));
        }

        return true;
    }

    // where the word after `pattern` starts: another modifier, or the field's name or the `function`
    template<typename Member>
    static Position wordAfter(const Member& member, const AstClassInheritPattern& pattern)
    {
        Position next{0, 0};
        if constexpr (std::is_same_v<Member, AstClassProperty>)
            next = member.nameLocation.begin;
        else
            next = member.keywordLocation.begin;

        std::vector<std::optional<Location>> modifiers = {member.expectLocation, member.finalLocation, member.scopedLocation};
        if constexpr (std::is_same_v<Member, AstClassProperty>)
            modifiers.push_back(member.constLocation);
        for (const std::optional<Location>& modifier : modifiers)
        {
            if (modifier && modifier->begin >= pattern.location.end && modifier->begin < next)
                next = modifier->begin;
        }
        return next;
    }

    void check(
        const AstStatClass* decl,
        const AstClassInheritPattern& pattern,
        bool isField,
        bool takesSelf,
        Position nextWord
    )
    {
        const Placement placement = pattern.placement.in(decl->isTrait);
        std::string written = classInheritPatternText(pattern);

        bool fieldDefault = isField && placement == PlacementWord::Objects;
        bool methodDefault = !isField && takesSelf && placement == kSharedPlacement;
        if (fieldDefault || methodDefault)
        {
            const char* kind = isField ? "a field" : "a method";
            LintWarning* warning = emitWarning(
                *context, LintWarning::Code_PlacementKeyword, pattern.location, "Remove '%s': %s has this placement without it", written.c_str(), kind
            );
            if (warning)
            {
                // one column between the two is a space, and a wider gap can hold a comment
                const Position afterSpace{pattern.location.end.line, pattern.location.end.column + 1};
                const Position end = nextWord == afterSpace ? nextWord : pattern.location.end;
                warning->fixes.push_back({"Remove '" + written + "'", {{Location(pattern.location.begin, end), ""}}});
            }
            return;
        }

        if (const char* keyword = toString(keywordOf(placement)))
        {
            LintWarning* warning = emitWarning(
                *context, LintWarning::Code_PlacementKeyword, pattern.location, "Write '%s' here: '%s' is the same placement", keyword, written.c_str()
            );
            suggestReplacing(warning, pattern.location, written, keyword);
        }
    }
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `_` before `is` that binds nothing the pattern
// wouldn't bind without it (`case _ is Cat`, `Err(_ is NotFound)`). Each one is reported on its `_`, quoting the arm's head
// or the whole pattern without any of them.
class LintUnneededPlaceholder : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintUnneededPlaceholder pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // The longest rewritten code the message quotes
    static constexpr size_t kMaxQuotedLength = 60;

    void report(const std::vector<Location>& placeholders, const std::string& rewritten)
    {
        bool quotable = rewritten.size() <= kMaxQuotedLength && rewritten.find('\n') == std::string::npos;
        for (const Location& placeholder : placeholders)
        {
            if (quotable)
            {
                emitWarning(
                    *context,
                    LintWarning::Code_UnneededPlaceholder,
                    placeholder,
                    "This placeholder isn't needed here; you can write '%s'",
                    rewritten.c_str()
                );
            }
            else
            {
                emitWarning(
                    *context, LintWarning::Code_UnneededPlaceholder, placeholder, "This placeholder isn't needed here; remove the '_' before 'is'"
                );
            }
        }
    }

    // Luwu Destructuring (rfcs/destructuring.md): the `_`s in `pattern`'s elements (`Cat(_ is string)`) and in the patterns
    // nested in it. A field's `as _ is` needs its `_`.
    static void collectPlaceholders(const AstDestructurePattern& pattern, std::vector<Location>& placeholders)
    {
        bool elements = pattern.positional || pattern.array;
        for (const AstDestructureField& field : pattern.fields)
        {
            const AstDestructurePattern& target = field.target;
            if (elements && target.placeholder && target.test)
                placeholders.push_back(*target.placeholder);

            collectPlaceholders(target, placeholders);
            if (target.test)
                collectPlaceholders(*target.test, placeholders);
        }
    }

    static void collectPlaceholders(const AstExprMatchPattern& pattern, std::vector<Location>& placeholders)
    {
        for (const AstPatternAlternative& alternative : pattern.alternatives)
        {
            if (alternative.fields)
                collectPlaceholders(*alternative.fields, placeholders);
        }
    }

    void reportArms(const AstArray<AstMatchArm>& arms)
    {
        for (const AstMatchArm& arm : arms)
        {
            std::vector<Location> placeholders;
            if (std::optional<Location> binding = arm.unneededPlaceholder())
                placeholders.push_back(*binding);
            if (AstExpr* pattern = arm.pattern())
                collectPlaceholders(*pattern->as<AstExprMatchPattern>(), placeholders);

            if (!placeholders.empty())
                report(placeholders, toStringCaseHead(arm));
        }
    }

    // A pattern outside a `case` arm (`if r is Err(_ is NotFound) then`). A pattern nested in another has no value.
    bool visit(AstExprMatchPattern* node) override
    {
        if (!node->value)
            return true;

        std::vector<Location> placeholders;
        collectPlaceholders(*node, placeholders);
        if (!placeholders.empty())
            report(placeholders, toStringWithoutPlaceholders(node));
        return true;
    }

    bool visit(AstExprMatch* node) override
    {
        reportArms(node->writtenArms());
        return true;
    }

    bool visit(AstStatMatch* node) override
    {
        reportArms(node->arms);
        return true;
    }
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): an arm that binds its value with a class pattern and
// reads a position of it (`case err is NotFound then return err.1`). The pattern can bind the position by name instead
// (`case is NotFound(what) then return what`). It's a hint, since reading the position works.
class LintArmPositionRead : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintArmPositionRead pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // The longest rewritten head the message quotes
    static constexpr size_t kMaxQuotedLength = 60;

    // What an arm does with the name its `case` binds
    struct BindingUses : AstVisitor
    {
        AstLocal* binding = nullptr;
        // The reads of a constant position, `err.1`
        std::vector<AstExprIndexExpr*> positionReads;
        bool otherUses = false;
        // The names the arm reads or declares. A position bound under one of them would hide it.
        std::set<std::string> names;

        bool visit(AstExprIndexExpr* node) override
        {
            AstExprLocal* object = node->expr->as<AstExprLocal>();
            bool readsPosition = node->positional && object && object->local == binding && node->index->is<AstExprConstantNumber>();
            if (!readsPosition)
                return true;

            positionReads.push_back(node);
            return false;
        }

        bool visit(AstExprLocal* node) override
        {
            otherUses = otherUses || node->local == binding;
            names.insert(node->local->name.value);
            return true;
        }

        bool visit(AstExprGlobal* node) override
        {
            names.insert(node->name.value);
            return true;
        }

        bool visit(AstStatLocal* node) override
        {
            for (AstLocal* local : node->vars)
                names.insert(local->name.value);
            return true;
        }

        bool visit(AstExprFunction* node) override
        {
            for (AstLocal* arg : node->args)
                names.insert(arg->name.value);
            return true;
        }
    };

    // The class of an arm with one class pattern and nothing bound inside it (`case err is NotFound`), or null
    static AstExpr* patternClass(const AstMatchArm& arm)
    {
        AstExprMatchPattern* pattern = arm.pattern() ? arm.pattern()->as<AstExprMatchPattern>() : nullptr;
        bool plainTest = pattern && !pattern->negated && !pattern->implements && pattern->alternatives.size == 1;
        if (!plainTest)
            return nullptr;

        const AstPatternAlternative& alternative = pattern->alternatives.data[0];
        bool bareClass = alternative.kind == AstPatternAlternative::Class && alternative.operand && !alternative.fields;
        return bareClass ? alternative.operand : nullptr;
    }

    // The names of the class's positions, from the type of the value the arm binds
    const std::vector<Name>* positionNames(AstExprIndexExpr* read)
    {
        std::optional<TypeId> type = context->getType(read->expr);
        const ClassFieldUserData* data = type ? getClassFieldUserData(*type) : nullptr;
        return data && data->positionalFields ? &*data->positionalFields : nullptr;
    }

    void check(const AstMatchArm& arm)
    {
        bool binds = arm.binding && arm.binding->name != "_";
        AstExpr* cls = binds ? patternClass(arm) : nullptr;
        if (!cls)
            return;

        BindingUses uses;
        uses.binding = arm.binding;
        arm.visitCondition(&uses);
        if (arm.value)
            arm.value->visit(&uses);
        if (arm.body)
            arm.body->visit(&uses);

        if (uses.positionReads.empty())
            return;

        const std::vector<Name>* names = positionNames(uses.positionReads.front());
        if (!names)
            return;

        // the elements up to the last position read: its name where it's read, `_` elsewhere
        std::vector<std::string> elements;
        for (AstExprIndexExpr* read : uses.positionReads)
        {
            size_t position = size_t(read->index->as<AstExprConstantNumber>()->value);
            bool named = position >= 1 && position <= names->size() && !uses.names.count((*names)[position - 1]);
            if (!named)
                return;

            if (elements.size() < position)
                elements.resize(position, "_");
            elements[position - 1] = (*names)[position - 1];
        }

        std::string head = arm.kind == AstMatchArm::Catch ? "catch " : "case ";
        if (uses.otherUses)
            head += std::string(arm.binding->name.value) + " ";
        head += "is " + toString(cls) + "(" + join(elements, ", ") + ")";

        for (AstExprIndexExpr* read : uses.positionReads)
        {
            const std::string& name = (*names)[size_t(read->index->as<AstExprConstantNumber>()->value) - 1];
            if (head.size() <= kMaxQuotedLength)
            {
                emitWarning(
                    *context,
                    LintWarning::Code_ArmPositionRead,
                    read->location,
                    "Bind this position in the pattern as '%s': '%s'",
                    name.c_str(),
                    head.c_str()
                );
            }
            else
            {
                emitWarning(*context, LintWarning::Code_ArmPositionRead, read->location, "Bind this position in the pattern as '%s'", name.c_str());
            }
            context->result.back().hint = true;
        }
    }

    bool visit(AstExprMatch* node) override
    {
        for (const AstMatchArm& arm : node->arms)
            check(arm);
        return true;
    }

    bool visit(AstStatMatch* node) override
    {
        for (const AstMatchArm& arm : node->arms)
            check(arm);
        return true;
    }
};

// Luwu try expressions: a `match` that reads the field of a `try`'s result, as `match (try e).value` does, which can match
// on the `try` (MatchTryField). A `try` inside a `match` arm also takes the `case`s and `when`s after it, even ones lined
// up with that arm (MisleadingIndentation).
class LintMatchTry : AstVisitor
{
public:
    struct Enabled
    {
        bool matchTryField = false;
        bool misleadingIndentation = false;
    };

    LUAU_NOINLINE static void process(LintContext& context, const Enabled& enabled)
    {
        LintMatchTry pass;
        pass.context = &context;
        pass.enabled = enabled;

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    Enabled enabled;

    // An enclosing match, whose next arms can follow the code being visited
    struct OpenMatch
    {
        AstNode* node;
        // Null for a bracketed expression or a function: a `try` in one takes no arms written after it
        const AstArray<AstMatchArm>* arms;
        const char* keyword;
        Position subjectEnd;
    };

    std::vector<OpenMatch> openMatches;



    // Whether arm `i` is the first thing on its line, after a subject ending at `subjectEnd`
    static bool startsLine(const AstArray<AstMatchArm>& arms, size_t i, Position subjectEnd)
    {
        unsigned int before = i == 0 ? subjectEnd.line : arms.data[i - 1].keywordLocation.begin.line;
        return arms.data[i].keywordLocation.begin.line > before;
    }

    // The innermost match around `tried` whose arms start at `column` or past it, or null
    const OpenMatch* matchLinedUpWith(const AstExprTry* tried, unsigned int column) const
    {
        for (auto open = openMatches.rbegin(); open != openMatches.rend() && open->arms; ++open)
        {
            const AstArray<AstMatchArm>& arms = *open->arms;
            for (size_t i = 0; i < arms.size && arms.data[i].keywordLocation.begin < tried->location.begin; ++i)
            {
                if (startsLine(arms, i, open->subjectEnd) && column <= arms.data[i].keywordLocation.begin.column)
                    return &*open;
            }
        }
        return nullptr;
    }

    // `case is "a" then try f()` with the match's next `case` on the line below: the `try` takes that arm and every arm
    // after it. Arms written for the `try` are indented past the arm it's in.
    void checkTakenArms(const AstExprMatch* node, const AstExprTry* tried)
    {
        for (size_t i = 0; i < node->writtenArms().size; ++i)
        {
            const AstMatchArm& arm = node->arms.data[i];
            if (!startsLine(node->arms, i, tried->location.end))
                continue;

            const OpenMatch* outer = matchLinedUpWith(tried, arm.keywordLocation.begin.column);
            if (!outer)
                continue;

            emitWarning(
                *context,
                LintWarning::Code_MisleadingIndentation,
                arm.keywordLocation,
                "Put parentheses around the 'try' on line %d%s: this arm and any after it belong to that 'try', not to the '%s' on line %d "
                "they line up with",
                tried->tryLocation.begin.line + 1,
                i == 0 ? "" : " and its own arms",
                outer->keyword,
                outer->node->location.begin.line + 1
            );
            return;
        }
    }

    // `(try e).value` or `(try e).error`
    void checkSubjectField(const AstMatchSubject& subject)
    {
        AstExprIndexName* field = subject.value->as<AstExprIndexName>();
        bool resultField = field && (field->index == "value" || field->index == "error") && withoutGroups(field->expr)->is<AstExprTry>();
        if (!enabled.matchTryField || !resultField)
            return;

        emitWarning(
            *context,
            LintWarning::Code_MatchTryField,
            field->location,
            "Pattern match on this 'try' directly instead of accessing its %s",
            field->index.value
        );
    }

    // A `try` in brackets or in a function takes no arms written after its closing bracket or `end`
    bool visit(AstExpr* node) override
    {
        bool bracketed = node->is<AstExprGroup>() || node->is<AstExprCall>() || node->is<AstExprTable>() || node->is<AstExprFunction>();
        if (bracketed)
            openMatches.push_back({node, /* arms= */ nullptr, /* keyword= */ nullptr, Position{0, 0}});
        return true;
    }

    void endVisit(AstNode* node) override
    {
        if (!openMatches.empty() && openMatches.back().node == node)
            openMatches.pop_back();
    }

    bool visit(AstExprMatch* node) override
    {
        checkSubjectField(node->subject);

        AstExprTry* takesArms = node->subject.tried;
        if (enabled.misleadingIndentation && takesArms)
            checkTakenArms(node, takesArms);

        const char* opener = takesArms ? "try" : node->okPosition ? "?" : "match";
        openMatches.push_back({node, &node->arms, opener, node->subject.value->location.end});

        return true;
    }

    bool visit(AstStatMatch* node) override
    {
        checkSubjectField(node->subject);
        openMatches.push_back({node, &node->arms, node->subject.tried ? "try" : "match", node->subject.value->location.end});
        return true;
    }
};

// Luwu try expressions: `catch` arms that take more or fewer errors than they seem to. `catch err then` takes every
// failure and no bug (BroadCatch), `catch err implements Error then` leaves out raised strings (CatchNotExhaustive), and an
// arm for a class that implements `Error.Uncatchable` never runs (CatchUncatchable). An arm for an error that's nearly always
// a bug hardly ever runs (CatchBug). A `when` can't test for an interrupt because the arm already left it out
// (CatchInterrupt).
class LintCatchArms : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintCatchArms pass;
        pass.context = &context;

        pass.uncatchable = pass.builtinClass("Error", "Uncatchable");
        pass.interrupt = pass.builtinClass("Error", "Interrupt");

        for (const char* name : kBugErrors)
        {
            if (const ExternType* variant = pass.builtinClass("Error", name))
                pass.bugErrors.push_back(variant);
        }

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    // The trait `Error.Uncatchable`, or null when no types are known
    const ExternType* uncatchable = nullptr;
    // The errors named by kBugErrors, as far as their types are known
    std::vector<const ExternType*> bugErrors;
    // `Error.Interrupt`, or null when no types are known
    const ExternType* interrupt = nullptr;

    // The variants of `Error` that code rarely raises as a failure. The VM, `assert`, and `todo` raise them as bugs.
    // CatchUncatchable reports `Unreachable`.
    static constexpr const char* kBugErrors[] = {
        "NotIndexable",
        "InvalidKey",
        "NotCallable",
        "InvalidOperation",
        "MissingMember",
        "ReadOnly",
        "DivisionByZero",
        "NotYieldable",
        "StackOverflow",
        "AssertionFailed",
        "Unimplemented",
    };

    // The most errors that BroadCatch offers to catch by name
    static constexpr size_t kMaxNamedErrors = 4;

    // A class that the builtin definitions declare in `owner`, whatever `Error` is in this module
    const ExternType* builtinClass(const char* owner, const char* name) const
    {
        const Scope* scope = context->scope.get();
        while (scope && scope->parent)
            scope = scope->parent.get();

        std::optional<TypeFun> declared = scope ? scope->lookupImportedType(owner, name) : std::nullopt;
        return declared ? get<ExternType>(follow(declared->type)) : nullptr;
    }

    static bool hasGuard(const AstMatchArm& arm)
    {
        return arm.clauses.size > arm.headClauses;
    }

    // The type of the class or trait that `alternative` tests for, or null when its type isn't known to be one
    std::optional<TypeId> namedClass(const AstPatternAlternative& alternative) const
    {
        std::optional<TypeId> type = alternative.operand ? context->getType(alternative.operand) : std::nullopt;
        const ExternType* value = type ? get<ExternType>(follow(*type)) : nullptr;
        const Obj* object = value && value->relation ? value->relation->get_if<Obj>() : nullptr;
        if (!object || !get<ExternType>(follow(object->ty)))
            return std::nullopt;
        return follow(object->ty);
    }

    // Whether each error of `cls` is an interrupt, because the class is `Error.Interrupt` or its `blame` is that by default
    bool isInterrupt(const ExternType* cls) const
    {
        if (interrupt && isSubclass(cls, interrupt))
            return true;
        if (cls->blamesInterrupt)
            return *cls->blamesInterrupt;

        for (TypeId trait : cls->implementedTraits)
        {
            const ExternType* declaring = get<ExternType>(follow(trait));
            if (declaring && declaring->blamesInterrupt.value_or(false))
                return true;
        }
        return false;
    }

    // A test of an arm's own name in one of its `when`s: `err is string` in `catch err when ready and err is string then`
    struct WhenTest
    {
        size_t clause;
        AstExprMatchPattern* pattern;
    };

    // The tests that have to pass for the arm to run: each `when` that's only a test, or a side of an `and` in it
    static std::vector<WhenTest> whenTests(const AstMatchArm& arm)
    {
        std::vector<WhenTest> tests;
        for (size_t i = arm.headClauses; i < arm.clauses.size; ++i)
        {
            const AstIfClause& clause = arm.clauses.data[i];
            if (arm.binding && clause.expr && !clause.local)
                collectTests(clause.expr, arm.binding, i, tests);
        }
        return tests;
    }

    static void collectTests(AstExpr* condition, const AstLocal* name, size_t clause, std::vector<WhenTest>& tests)
    {
        condition = withoutGroups(condition);
        if (AstExprBinary* both = condition->as<AstExprBinary>(); both && both->op == AstExprBinary::And)
        {
            collectTests(both->left, name, clause, tests);
            collectTests(both->right, name, clause, tests);
            return;
        }

        AstExprMatchPattern* pattern = condition->as<AstExprMatchPattern>();
        AstExprLocal* tested = pattern && pattern->value ? withoutGroups(pattern->value)->as<AstExprLocal>() : nullptr;
        if (tested && tested->local == name)
            tests.push_back({clause, pattern});
    }

    static AstExpr* withoutGroups(AstExpr* expr)
    {
        while (AstExprGroup* group = expr->as<AstExprGroup>())
            expr = group->expr;
        return expr;
    }


    // `catch err implements Error then`
    static bool takesEveryErrorObject(const AstMatchArm& arm)
    {
        AstExprMatchPattern* pattern = arm.kind == AstMatchArm::Catch && arm.pattern() ? arm.pattern()->as<AstExprMatchPattern>() : nullptr;
        bool oneTrait = pattern && pattern->implements && !pattern->negated && pattern->alternatives.size == 1;
        if (!oneTrait || hasGuard(arm))
            return false;

        const AstPatternAlternative& alternative = pattern->alternatives.data[0];
        AstExprGlobal* trait = alternative.operand ? alternative.operand->as<AstExprGlobal>() : nullptr;
        return trait && trait->name == "Error" && !alternative.fields;
    }

    // The name an arm binds, `err` in `catch err then`
    static const AstLocal* boundName(const AstMatchArm& arm)
    {
        const AstIfClause& last = arm.clauses.data[arm.headClauses - 1];
        return last.local && last.local->isCaseBinding ? last.local : nullptr;
    }

    // The code for a new arm, `catch err implements Error then todo()`. The `todo()` raises until the arm is written. A
    // statement with one arm per line gets it on a line below, one level in from `column`.
    static std::string newArm(const std::string& head, unsigned int column, bool ownLines)
    {
        std::string separator = ownLines ? "\n" + std::string(column + 4, ' ') : " ";
        return head + " then" + separator + "todo()";
    }

    // The errors that the type of `error` names: `Error.NotFound` and `string` for `Error.NotFound | string`
    std::vector<std::string> namedErrors(AstExpr* error) const
    {
        std::optional<TypeId> type = context->getType(error);
        if (!type)
            return {};

        std::vector<TypeId> options;
        if (const UnionType* choices = get<UnionType>(follow(*type)))
            options.assign(begin(choices), end(choices));
        else
            options.push_back(follow(*type));

        std::vector<std::string> names;
        for (TypeId option : options)
        {
            option = follow(option);
            const PrimitiveType* primitive = get<PrimitiveType>(option);
            const ExternType* cls = get<ExternType>(option);
            // A pattern names a class by its path without type arguments. The path's first name has to be in scope.
            std::string name = primitive ? toString(option) : "";
            if (cls && context->scope)
            {
                const std::string& path = cls->path.empty() ? cls->name : cls->path;
                if (context->scope->linearSearchForBinding(path.substr(0, path.find('.')), /* traverseScopeChain= */ true))
                    name = path;
            }
            bool usable = isNamePath(name) && name != "nil" && name != "Error" && std::find(names.begin(), names.end(), name) == names.end();
            if (usable && names.size() < kMaxNamedErrors)
                names.push_back(name);
        }
        return names;
    }

    void checkBroadCatch(const AstMatchArm& arm, bool isStatement)
    {
        const AstLocal* name = boundName(arm);
        if (!name)
            return;

        std::string message = "Are you sure you want to catch all and only failures?";
        Helpifier{}.appendTo(
            message,
            "catch err",
            {"'catch' is for catching specific failures, and doesn't catch misuses or defects (bugs)",
             "Consider naming explicit variants instead, like 'catch err is Error.NotFound' or 'catch err is string'",
             "If you absolutely must catch bugs, use 'debug.rescue'",
             "Use 'pcall', not 'try', if you must ensure code does not raise",
             "Failures: https://luwu.org/guide/error-handling.html#failures-and-bugs",
             "Misuses and defects: https://luwu.org/guide/error-handling/failures-and-bugs.html#misuses-and-defects",
             "Catching bugs: https://luwu.org/guide/error-handling/failures-and-bugs.html#catching-bugs"}
        );

        Location head(arm.keywordLocation.begin, name->location.end);
        LintWarning* warning = emitWarning(*context, LintWarning::Code_BroadCatch, head, "%s", message.c_str());
        if (!warning)
            return;

        for (const std::string& error : namedErrors(arm.clauses.data[1].expr))
            warning->fixes.push_back({"Catch only '" + error + "'", {{Location(name->location.end, name->location.end), " is " + error}}});

        Position start = arm.keywordLocation.begin;
        bool bodyBelow = isStatement && arm.thenLocation && arm.body && arm.body->body.size > 0 &&
                         arm.body->body.data[0]->location.begin.line > arm.thenLocation->end.line;
        std::string added = newArm("catch " + std::string(name->name.value) + " implements Error", start.column, bodyBelow);
        added += "\n" + std::string(start.column, ' ');
        warning->fixes.push_back({"Add 'catch " + std::string(name->name.value) + " implements Error' above", {{Location(start, start), added}}});
    }

    // `end` is where the arms end: at a statement's `end`, or after the last value of an expression
    void checkErrorObjectsOnly(const AstMatchArm& arm, Position end, bool isStatement)
    {
        std::string message = "Did you forget a 'catch err then' branch to handle non-Error raises?";
        Helpifier{}.appendTo(
            message,
            "catch not exhaustive",
            {"Luau code often raises strings which 'catch err implements Error' does not catch",
             "Wrap this in 'pcall' if you must ensure code does not raise",
             errorHandlingLink("catching-every-failure")}
        );

        Position headEnd = arm.pattern()->location.end;
        LintWarning* warning =
            emitWarning(*context, LintWarning::Code_CatchNotExhaustive, Location(arm.keywordLocation.begin, headEnd), "%s", message.c_str());
        if (!warning)
            return;

        unsigned int column = arm.keywordLocation.begin.column;
        std::string head = "catch err";
        std::string added;
        if (!isStatement)
        {
            added = "\n" + std::string(column, ' ') + newArm(head, column, /* ownLines= */ false);
        }
        else
        {
            // The new arm goes before the statement's `end` and only needs the spaces an arm has past that column
            bool ownLines = end.line > arm.keywordLocation.begin.line;
            unsigned int indent = ownLines && column > end.column ? column - end.column : 0;
            added = std::string(indent, ' ') + newArm(head, column, ownLines);
            added += ownLines ? "\n" + std::string(end.column, ' ') : " ";
        }
        warning->fixes.push_back({"Add a 'catch err then' arm", {{Location(end, end), added}}});
    }

    LintWarning* reportArm(LintWarning::Code code, const Location& location, std::string message)
    {
        Helpifier{}.appendTo(message, "catch bugs", {"Read more: https://luwu.org/guide/error-handling/failures-and-bugs.html#arms-that-never-run"});
        return emitWarning(*context, code, location, "%s", message.c_str());
    }

    // Reports an alternative that names a class whose errors `catch` can't take or hardly ever takes
    void checkNamedError(const AstPatternAlternative& alternative)
    {
        std::optional<TypeId> type = namedClass(alternative);
        if (!type)
            return;

        const ExternType* named = get<ExternType>(*type);
        std::string name = toString(*type);
        if (uncatchable && isSubclass(named, uncatchable))
        {
            reportArm(
                LintWarning::Code_CatchUncatchable,
                alternative.location,
                "This arm never runs because errors of '" + name +
                    "' can't be caught. Report the bug to the maintainer of the code that raised it, or use 'pcall' if this code can't stop"
            );
        }
        else if (std::find(bugErrors.begin(), bugErrors.end(), named) != bugErrors.end())
        {
            reportArm(
                LintWarning::Code_CatchBug,
                alternative.location,
                "This arm almost never runs because '" + name +
                    "' is nearly always a bug, and 'catch' only takes failures. Fix the code that raises it, or use 'debug.rescue' if this "
                    "code has to keep running"
            );
        }
    }

    // Whether `catch err is <pattern>` takes an interrupt and every other error that `catch err when err is <pattern>` takes
    bool worksAfterCatch(const AstExprMatchPattern* pattern) const
    {
        for (const AstPatternAlternative& alternative : pattern->alternatives)
        {
            // what the pattern binds may be used by the rest of the `when`
            if (alternative.fields)
                return false;

            bool isPrimitive = alternative.kind == AstPatternAlternative::Tag && !alternative.tagIsTypeof && alternative.tag != "object";
            if (isPrimitive || alternative.kind == AstPatternAlternative::Value)
                continue;

            // an arm that names an uncatchable error raises it again
            std::optional<TypeId> type = alternative.kind == AstPatternAlternative::Class ? namedClass(alternative) : std::nullopt;
            if (!type || (uncatchable && isSubclass(get<ExternType>(*type), uncatchable)))
                return false;
        }
        return true;
    }

    // The code of `condition` without the `tested` side of an `and`, or empty when it's only that test
    static std::string withoutTest(AstExpr* condition, const AstExprMatchPattern* tested)
    {
        AstExpr* inner = withoutGroups(condition);
        if (inner == tested)
            return "";

        AstExprBinary* both = inner->as<AstExprBinary>();
        if (!both || both->op != AstExprBinary::And || !both->location.encloses(tested->location))
            return toString(condition);

        std::string left = withoutTest(both->left, tested);
        std::string right = withoutTest(both->right, tested);
        return left.empty() ? right : right.empty() ? left : left + " and " + right;
    }

    // The range of the `tested` side of an `and` in `condition`, with the `and`
    static Location rangeWithAnd(AstExpr* condition, const AstExprMatchPattern* tested)
    {
        AstExprBinary* both = withoutGroups(condition)->as<AstExprBinary>();
        LUAU_ASSERT(both && both->op == AstExprBinary::And);
        bool inLeft = both->left->location.encloses(tested->location);
        AstExpr* side = inLeft ? both->left : both->right;
        if (withoutGroups(side) != tested)
            return rangeWithAnd(side, tested);
        return inLeft ? Location(both->left->location.begin, both->right->location.begin)
                      : Location(both->left->location.end, both->right->location.end);
    }

    // The edits that move `test` from its `when` to right after the arm's name
    std::vector<LintWarning::Edit> moveAfterCatch(const AstMatchArm& arm, const WhenTest& test, const std::string& moved) const
    {
        AstExpr* condition = arm.clauses.data[test.clause].expr;
        Position nameEnd = arm.binding->location.end;
        if (withoutGroups(condition) != test.pattern)
            return {{Location(nameEnd, nameEnd), moved}, {rangeWithAnd(condition, test.pattern), ""}};

        // the whole `when` goes, from the end of the clause before it
        Position before = nameEnd;
        for (size_t i = arm.headClauses; i < test.clause; ++i)
        {
            const AstIfClause& earlier = arm.clauses.data[i];
            if (earlier.expr && !earlier.fromPattern)
                before = std::max(before, earlier.expr->location.end);
        }
        Location whole(before, condition->location.end);
        if (before == nameEnd)
            return {{whole, moved}};
        return {{Location(nameEnd, nameEnd), moved}, {whole, ""}};
    }

    void checkInterruptInWhen(const AstMatchArm& arm, const WhenTest& test, const AstPatternAlternative& alternative)
    {
        // an arm whose head names a class takes that class's interrupts
        bool leavesOutInterrupts = arm.errors == AstMatchArm::Failures || arm.errors == AstMatchArm::TestedFailures;
        std::optional<TypeId> type = namedClass(alternative);
        bool neverSeen = type && isInterrupt(get<ExternType>(*type));
        if (arm.kind != AstMatchArm::Catch || !leavesOutInterrupts || !neverSeen || test.pattern->negated || test.pattern->implements)
            return;

        std::string name = arm.binding->name.value;
        std::string written_test = toString(test.pattern);
        std::string moved = written_test.substr(std::min(written_test.find(" is "), written_test.size()));
        bool movable = arm.errors == AstMatchArm::Failures && !moved.empty() && worksAfterCatch(test.pattern);
        if (!movable)
        {
            reportArm(
                LintWarning::Code_CatchInterrupt,
                alternative.location,
                "This never matches because only an arm that names the class of an interrupt before its 'when' catches one. Add an arm for it, "
                "like 'catch " + name + " is " + toString(alternative.operand) + "'"
            );
            return;
        }

        std::string written = "catch " + name + moved;
        std::string rest = withoutTest(arm.clauses.data[test.clause].expr, test.pattern);
        bool severalClauses = arm.clauses.size > arm.headClauses + 1;
        if (severalClauses)
            written += " when ...";
        else if (!rest.empty())
            written += " when " + rest;

        LintWarning* warning = reportArm(
            LintWarning::Code_CatchInterrupt,
            alternative.location,
            "Did you mean '" + written + "'? Only an arm that names the class of an interrupt before its 'when' catches one"
        );
        if (warning)
            warning->fixes.push_back({"Move the test before 'when'", moveAfterCatch(arm, test, moved)});
    }

    void checkWhenTests(const AstMatchArm& arm)
    {
        for (const WhenTest& test : whenTests(arm))
        {
            if (test.pattern->negated)
                continue;
            for (const AstPatternAlternative& alternative : test.pattern->alternatives)
            {
                checkNamedError(alternative);
                checkInterruptInWhen(arm, test, alternative);
            }
        }
    }

    // Checks the patterns of an arm before its `when`
    struct NamedErrorChecker : AstVisitor
    {
        LintCatchArms* pass = nullptr;

        bool visit(AstExprFunction*) override
        {
            return false;
        }

        bool visit(AstExprMatchPattern* pattern) override
        {
            for (const AstPatternAlternative& alternative : pattern->alternatives)
            {
                if (!pattern->negated)
                    pass->checkNamedError(alternative);
            }
            return true;
        }
    };

    void checkArms(const AstArray<AstMatchArm>& arms, Position end, bool isStatement)
    {
        const AstMatchArm* errorObjects = nullptr;
        bool failuresTaken = false;

        for (const AstMatchArm& arm : arms)
        {
            if (arm.errors == AstMatchArm::NoErrors)
                continue;

            NamedErrorChecker checker;
            checker.pass = this;
            for (size_t i = 0; i < arm.headClauses; ++i)
            {
                if (arm.clauses.data[i].expr)
                    arm.clauses.data[i].expr->visit(&checker);
            }
            checkWhenTests(arm);

            if (takesEveryErrorObject(arm) && !errorObjects)
                errorObjects = &arm;
            if (!arm.takesEveryFailure)
                continue;

            // after `catch err implements Error`, `catch err` is for the values that aren't an `Error`
            if (arm.kind == AstMatchArm::Catch && !errorObjects)
                checkBroadCatch(arm, isStatement);
            failuresTaken = true;
        }

        if (errorObjects && !failuresTaken)
            checkErrorObjectsOnly(*errorObjects, end, isStatement);
    }

    bool visit(AstExprMatch* node) override
    {
        AstArray<AstMatchArm> arms = node->writtenArms();
        if (node->subject.tried && arms.size > 0)
            checkArms(arms, arms.data[arms.size - 1].value->location.end, /* isStatement= */ false);
        return true;
    }

    bool visit(AstStatMatch* node) override
    {
        Position end = node->location.end;
        if (node->hasEnd && end.column >= 3)
            end.column -= 3;
        if (node->subject.tried && node->arms.size > 0)
            checkArms(node->arms, end, /* isStatement= */ true);
        return true;
    }

    // Types can hold expressions (`typeof(...)`), but no arms that run
    bool visit(AstType*) override
    {
        return false;
    }
};

// Luwu: a computed value stored in a local and overwritten, in the same block, before anything reads it. The work that
// produced it was for nothing, which usually means a use of it was forgotten. Only computed values count (calls,
// arithmetic, ...): `local x = 0` then `x = f()` is just a default.
class LintDeadStore : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintDeadStore pass;
        pass.context = &context;

        // A local some closure uses can be read whenever that closure runs, which a block-by-block look can't see
        CaptureFinder captures{&pass.captured};
        context.root->visit(&captures);

        context.root->visit(&pass);
    }

private:
    LintContext* context;
    DenseHashSet<AstLocal*> captured{nullptr};

    struct CaptureFinder : AstVisitor
    {
        DenseHashSet<AstLocal*>* captured;

        explicit CaptureFinder(DenseHashSet<AstLocal*>* captured)
            : captured(captured)
        {
        }

        bool visit(AstExprLocal* node) override
        {
            if (node->upvalue)
                captured->insert(node->local);
            return true;
        }
    };

    // The locals a statement reads, and whether it can leave the block early (so what follows it might not run)
    struct Effects : AstVisitor
    {
        DenseHashSet<AstLocal*> reads{nullptr};
        bool leaves = false;
        int loopDepth = 0;
        int functionDepth = 0;

        bool visit(AstExprLocal* node) override
        {
            reads.insert(node->local);
            return true;
        }

        // Writing a local isn't reading it
        bool visit(AstStatAssign* node) override
        {
            for (AstExpr* var : node->vars)
                if (!unwrapGroup(var)->is<AstExprLocal>())
                    var->visit(this);
            for (AstExpr* value : node->values)
                value->visit(this);
            return false;
        }

        bool visit(AstExprFunction* node) override
        {
            ++functionDepth;
            node->body->visit(this);
            --functionDepth;
            return false;
        }

        bool visit(AstStatReturn* node) override
        {
            leaves |= functionDepth == 0;
            return true;
        }

        bool visit(AstStatBreak* node) override
        {
            leaves |= functionDepth == 0 && loopDepth == 0;
            return true;
        }

        bool visit(AstStatContinue* node) override
        {
            leaves |= functionDepth == 0 && loopDepth == 0;
            return true;
        }

        // A `break` or `continue` inside a nested loop leaves that loop, not the block being looked at
        bool visit(AstStatWhile* node) override
        {
            node->visitCondition(this);
            ++loopDepth;
            node->body->visit(this);
            --loopDepth;
            return false;
        }

        bool visit(AstStatRepeat* node) override
        {
            ++loopDepth;
            node->body->visit(this);
            --loopDepth;
            node->condition->visit(this);
            return false;
        }

        bool visit(AstStatFor* node) override
        {
            node->from->visit(this);
            node->to->visit(this);
            if (node->step)
                node->step->visit(this);
            ++loopDepth;
            node->body->visit(this);
            --loopDepth;
            return false;
        }

        bool visit(AstStatForIn* node) override
        {
            for (AstExpr* value : node->values)
                value->visit(this);
            ++loopDepth;
            node->body->visit(this);
            --loopDepth;
            return false;
        }
    };

    struct Store
    {
        AstLocal* local;
        Location location;
    };

    static bool isComputed(AstExpr* value)
    {
        value = unwrapGroup(value);
        return value->is<AstExprCall>() || value->is<AstExprBinary>() || value->is<AstExprUnary>() || value->is<AstExprIfElse>() ||
               value->is<AstExprInterpString>();
    }

    // Forgets the stores `node` reads, or all of them when it can leave the block. Walking `node` is what this costs, and
    // nested blocks are walked again on their own, so it's skipped when nothing is pending.
    static void forgetRead(std::vector<Store>& pending, AstNode* node)
    {
        if (pending.empty())
            return;

        Effects effects;
        node->visit(&effects);

        if (effects.leaves)
        {
            pending.clear();
            return;
        }

        pending.erase(
            std::remove_if(
                pending.begin(),
                pending.end(),
                [&](const Store& store)
                {
                    return effects.reads.contains(store.local);
                }
            ),
            pending.end()
        );
    }

    void remember(std::vector<Store>& pending, AstLocal* local, AstExpr* value, const Location& location)
    {
        if (isComputed(value) && !captured.contains(local))
            pending.push_back(Store{local, location});
    }

    bool visit(AstStatBlock* block) override
    {
        std::vector<Store> pending;

        for (AstStat* stat : block->body)
        {
            if (AstStatLocal* local = stat->as<AstStatLocal>())
            {
                for (AstExpr* value : local->values)
                    forgetRead(pending, value);

                if (local->vars.size == 1 && local->values.size == 1)
                    remember(pending, local->vars.data[0], local->values.data[0], local->vars.data[0]->location);
                continue;
            }

            AstStatAssign* assign = stat->as<AstStatAssign>();
            if (!assign)
            {
                forgetRead(pending, stat);
                continue;
            }

            // The values and any table being indexed are read before the locals are written
            forgetRead(pending, assign);

            for (size_t i = 0; i < assign->vars.size; ++i)
            {
                AstExprLocal* target = unwrapGroup(assign->vars.data[i])->as<AstExprLocal>();
                if (!target)
                    continue;

                auto overwritten = std::find_if(
                    pending.begin(),
                    pending.end(),
                    [&](const Store& store)
                    {
                        return store.local == target->local;
                    }
                );

                if (overwritten != pending.end())
                {
                    emitWarning(
                        *context,
                        LintWarning::Code_DeadStore,
                        overwritten->location,
                        "The value stored in '%s' here is never read: line %d overwrites it first; did you forget to use it?",
                        target->local->name.value,
                        assign->location.begin.line + 1
                    );
                    pending.erase(overwritten);
                }

                if (assign->vars.size == assign->values.size)
                    remember(pending, target->local, assign->values.data[i], assign->vars.data[i]->location);
            }
        }

        return true;
    }
};

// Luwu String Extensions (rfcs/string-extensions.md): what LuaStringHelper and StringOperations share

// A suggestion quotes expressions up to this long and writes `...` for longer ones
constexpr size_t kMaxQuotedLength = 40;

// A call to a string library function: `string.name(s, ...)`, or `s:name(...)` on a string
struct StringCall
{
    AstExprCall* call;
    AstName name;
    AstExpr* subject;
    bool method;

    // The arguments after the subject
    AstExpr* arg(size_t i) const
    {
        size_t index = method ? i : i + 1;
        return index < call->args.size ? call->args.data[index] : nullptr;
    }

    size_t argCount() const
    {
        return method ? call->args.size : call->args.size - 1;
    }
};

static bool mayBeString(LintContext& context, AstExpr* expr)
{
    std::optional<TypeId> type = context.getType(expr);
    return !type || isString(follow(*type));
}

static std::optional<StringCall> asStringCall(LintContext& context, AstExpr* expr)
{
    AstExprCall* call = unwrapGroup(expr)->as<AstExprCall>();
    AstExprIndexName* function = call ? call->func->as<AstExprIndexName>() : nullptr;
    if (!function)
        return std::nullopt;

    if (call->self)
    {
        if (!mayBeString(context, function->expr))
            return std::nullopt;

        return StringCall{call, function->index, function->expr, /* method= */ true};
    }

    AstExprGlobal* library = function->expr->as<AstExprGlobal>();
    if (!library || library->name != "string" || call->args.size == 0)
        return std::nullopt;

    return StringCall{call, function->index, call->args.data[0], /* method= */ false};
}

// `"lit"` for a suggestion, escaping what a Luau string needs
static std::string stringLiteral(std::string_view text)
{
    std::string result = "\"";
    for (char c : text)
    {
        if (c == '"' || c == '\\')
            result += std::string("\\") + c;
        else if (c == '\n')
            result += "\\n";
        else if (c == '\r')
            result += "\\r";
        else if (c == '\t')
            result += "\\t";
        else if ((unsigned char)c < 0x20)
            result += format("\\x%02X", (unsigned char)c);
        else
            result += c;
    }
    return result + "\"";
}

static std::string quote(AstExpr* expr)
{
    std::string text;
    if (AstExprConstantString* string = unwrapGroup(expr)->as<AstExprConstantString>())
        text = stringLiteral(std::string_view(string->value.data, string->value.size));
    else
        text = toString(expr);

    return text.size() <= kMaxQuotedLength ? text : "...";
}

// The string library function a call names, the way the code wrote it: `path:find` or `string.find`
static std::string calledAs(const StringCall& call)
{
    if (call.method)
        return quote(call.subject) + ":" + call.name.value;
    return std::string("string.") + call.name.value;
}

static bool isNumber(AstExpr* expr, double value)
{
    AstExprConstantNumber* number = expr ? unwrapGroup(expr)->as<AstExprConstantNumber>() : nullptr;
    return number && number->value == value;
}

static std::optional<std::string_view> constantString(AstExpr* expr)
{
    AstExprConstantString* string = expr ? unwrapGroup(expr)->as<AstExprConstantString>() : nullptr;
    if (!string)
        return std::nullopt;

    return std::string_view(string->value.data, string->value.size);
}

// Luwu String Extensions (rfcs/string-extensions.md): in a Luwu file, Lua-style code that does by hand what
// startswith, endswith, contains, trim, trimstart, trimend or replace does. That's a 'sub' result compared with a string,
// an anchored pattern or a plain find used as a condition, a whitespace pattern, a gsub with nothing special in its
// pattern, a helper function with one of their names that does the string work itself, or a call to another library's
// version. Suggestions are method calls.
class LintLuaStringHelper : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintLuaStringHelper pass;
        pass.context = &context;

        context.root->visit(&pass);
    }

private:
    LintContext* context;

    // Calls whose extra results something reads (`return s:gsub(a, b)`): a builtin returning one value can't replace these
    DenseHashSet<AstExprCall*> multretCalls{nullptr};

    static constexpr const char* kWhitespacePatternMessage = "Replace this with '%s' to correctly trim Unicode whitespace";

    static const char* prefixOrSuffixMessage(const char* builtin)
    {
        return strcmp(builtin, "startswith") == 0 ? "Consider '%s' instead of a manual prefix check" : "Consider '%s' instead of a manual suffix check";
    }

    // `s:builtin(args)`, or `string.builtin(s, args)` when a method call can't follow the subject as written (`a .. b`):
    // `string.startswith(a .. b, x)` reads better than `(a .. b):startswith(x)`
    static std::string suggestion(const StringCall& manual, const char* builtin, const std::vector<std::string>& args)
    {
        AstExpr* subject = unwrapGroup(manual.subject);
        bool takesMethodCall = subject->is<AstExprLocal>() || subject->is<AstExprGlobal>() || subject->is<AstExprIndexName>() ||
                               subject->is<AstExprIndexExpr>() || subject->is<AstExprCall>();
        if (takesMethodCall)
            return quote(manual.subject) + ":" + builtin + "(" + join(args, ", ") + ")";

        std::vector<std::string> allArgs = {quote(manual.subject)};
        allArgs.insert(allArgs.end(), args.begin(), args.end());
        return std::string("string.") + builtin + "(" + join(allArgs, ", ") + ")";
    }

    // `-n` as a constant
    static bool isNegativeNumber(AstExpr* expr, double value)
    {
        AstExprUnary* minus = expr ? unwrapGroup(expr)->as<AstExprUnary>() : nullptr;
        if (minus && minus->op == AstExprUnary::Op::Minus)
            return isNumber(minus->expr, value);

        return isNumber(expr, -value);
    }

    // `#x`, the operand, or nullptr
    static AstExpr* lengthOf(AstExpr* expr)
    {
        AstExprUnary* length = expr ? unwrapGroup(expr)->as<AstExprUnary>() : nullptr;
        return length && length->op == AstExprUnary::Op::Len ? length->expr : nullptr;
    }

    // `-#x`, the operand, or nullptr
    static AstExpr* negatedLengthOf(AstExpr* expr)
    {
        AstExprUnary* minus = expr ? unwrapGroup(expr)->as<AstExprUnary>() : nullptr;
        return minus && minus->op == AstExprUnary::Op::Minus ? lengthOf(minus->expr) : nullptr;
    }

    // A pattern with no special characters, unescaped: `%.luwu` is `.luwu`. Nothing for any other pattern.
    static std::optional<std::string> literalPattern(std::string_view pattern)
    {
        std::string literal;

        for (size_t i = 0; i < pattern.size(); ++i)
        {
            char c = pattern[i];

            if (c == '%')
            {
                bool escapesPunctuation = i + 1 < pattern.size() && !isalnum((unsigned char)pattern[i + 1]);
                if (!escapesPunctuation)
                    return std::nullopt;

                literal += pattern[++i];
            }
            else if (strchr("^$*+?.([])-", c))
                return std::nullopt;
            else
                literal += c;
        }

        return literal;
    }

    void report(AstNode* node, const char* message, const std::string& replacement)
    {
        emitWarning(*context, LintWarning::Code_LuaStringHelper, node->location, message, replacement.c_str());
    }

    // `sub(s, 1, n) == lit`, `sub(s, 1, #p) == p`, `sub(s, -n) == lit` and `sub(s, -#p) == p`
    void checkSubComparison(AstExprBinary* comparison, AstExpr* side, AstExpr* needle)
    {
        std::optional<StringCall> sub = asStringCall(*context, side);
        if (!sub || sub->name != "sub")
            return;

        std::optional<std::string_view> literal = constantString(needle);
        AstExpr* first = sub->arg(0);
        AstExpr* last = sub->arg(1);

        bool literalPrefix = literal && isNumber(first, 1) && isNumber(last, double(literal->size()));
        bool expressionPrefix = isNumber(first, 1) && lengthOf(last) && similar(lengthOf(last), needle);
        bool literalSuffix = literal && sub->argCount() == 1 && isNegativeNumber(first, double(literal->size()));
        bool expressionSuffix = sub->argCount() == 1 && negatedLengthOf(first) && similar(negatedLengthOf(first), needle);

        const char* builtin = nullptr;
        if (literalPrefix || expressionPrefix)
            builtin = "startswith";
        else if (literalSuffix || expressionSuffix)
            builtin = "endswith";
        else
            return;

        std::string replacement = suggestion(*sub, builtin, {quote(needle)});
        if (comparison->op == AstExprBinary::CompareNe)
            replacement = "not " + replacement;

        report(comparison, prefixOrSuffixMessage(builtin), replacement);
    }

    // An anchored pattern (`"^lit"`, `"lit$"`) or a plain find, used as a condition
    void checkSearch(AstExpr* expr, bool negated)
    {
        std::optional<StringCall> search = asStringCall(*context, expr);
        if (!search || (search->name != "match" && search->name != "find"))
            return;

        AstExprConstantBool* plain = search->arg(2) ? unwrapGroup(search->arg(2))->as<AstExprConstantBool>() : nullptr;
        // `find("")` is StringOperations' to report
        std::optional<std::string_view> needle = constantString(search->arg(0));
        bool emptyNeedle = needle && needle->empty();
        bool plainFind = search->name == "find" && search->argCount() == 3 && isNumber(search->arg(1), 1) && plain && plain->value;
        if (emptyNeedle)
            return;

        std::string replacement;
        const char* message = nullptr;

        if (plainFind)
        {
            replacement = suggestion(*search, "contains", {quote(search->arg(0))});
            if (negated)
                replacement = "not " + replacement;

            emitWarning(
                *context,
                LintWarning::Code_LuaStringHelper,
                search->call->location,
                "Consider '%s' for a substring check instead of '%s' with plain matching",
                replacement.c_str(),
                calledAs(*search).c_str()
            );
            return;
        }
        else if (std::optional<std::string_view> pattern = constantString(search->arg(0)); pattern && search->argCount() == 1 && pattern->size() > 1)
        {
            bool anchoredStart = pattern->front() == '^';
            bool anchoredEnd = pattern->back() == '$' && (*pattern)[pattern->size() - 2] != '%';
            if (anchoredStart == anchoredEnd)
                return;

            std::string_view body = anchoredStart ? pattern->substr(1) : pattern->substr(0, pattern->size() - 1);
            std::optional<std::string> literal = literalPattern(body);
            if (!literal || literal->empty())
                return;

            const char* builtin = anchoredStart ? "startswith" : "endswith";
            replacement = suggestion(*search, builtin, {stringLiteral(*literal)});
            message = prefixOrSuffixMessage(builtin);
        }
        else
            return;

        if (negated)
            replacement = "not " + replacement;

        report(search->call, message, replacement);
    }

    // The parts of a condition whose truthiness is all that's read
    void checkCondition(AstExpr* expr, bool negated = false)
    {
        expr = unwrapGroup(expr);

        if (AstExprUnary* unary = expr->as<AstExprUnary>(); unary && unary->op == AstExprUnary::Op::Not)
            return checkCondition(unary->expr, !negated);

        if (AstExprBinary* binary = expr->as<AstExprBinary>())
        {
            if (binary->op == AstExprBinary::And || binary->op == AstExprBinary::Or)
            {
                checkCondition(binary->left, negated);
                checkCondition(binary->right, negated);
            }
            else if (binary->op == AstExprBinary::CompareEq || binary->op == AstExprBinary::CompareNe)
            {
                // `x ~= nil` tests the same thing as `x`, and `x == nil` its opposite
                bool equal = binary->op == AstExprBinary::CompareEq;
                if (unwrapGroup(binary->right)->is<AstExprConstantNil>())
                    checkSearch(binary->left, negated != equal);
                else if (unwrapGroup(binary->left)->is<AstExprConstantNil>())
                    checkSearch(binary->right, negated != equal);
            }
            return;
        }

        checkSearch(expr, negated);
    }

    // Whitespace patterns, and a gsub whose pattern has no special characters
    void checkPatternCall(AstExprCall* node)
    {
        std::optional<StringCall> manual = asStringCall(*context, node);
        if (!manual)
            return;

        std::optional<std::string_view> pattern = constantString(manual->arg(0));
        if (!pattern)
            return;

        if (manual->name == "match" && manual->argCount() == 1 && *pattern == "^%s*(.-)%s*$")
            return report(node, kWhitespacePatternMessage, suggestion(*manual, "trim", {}));

        if (manual->name != "gsub" || multretCalls.contains(node))
            return;

        std::optional<std::string_view> replacement = constantString(manual->arg(1));
        if (!replacement)
            return;

        bool trimsStart = *pattern == "^%s+" || *pattern == "^%s*";
        bool trimsEnd = *pattern == "%s+$" || *pattern == "%s*$";
        if ((trimsStart || trimsEnd) && replacement->empty() && manual->argCount() == 2)
        {
            const char* builtin = trimsStart ? "trimstart" : "trimend";
            return report(node, kWhitespacePatternMessage, suggestion(*manual, builtin, {}));
        }

        std::optional<std::string> literal = literalPattern(*pattern);
        bool literalReplacement = replacement->find('%') == std::string_view::npos;
        if (!literal || literal->empty() || !literalReplacement || manual->argCount() > 3)
            return;

        std::vector<std::string> args = {stringLiteral(*literal), stringLiteral(*replacement)};
        if (AstExpr* max = manual->arg(2))
            args.push_back(quote(max));

        emitWarning(
            *context,
            LintWarning::Code_LuaStringHelper,
            node->location,
            "Consider '%s' instead of '%s' here because this pattern doesn't have magic characters",
            suggestion(*manual, "replace", args).c_str(),
            calledAs(*manual).c_str()
        );
    }

    // The builtin a helper named `name` does the work of, or nullptr
    static const char* builtinForHelper(std::string_view name)
    {
        static const std::pair<const char*, const char*> kHelpers[] = {
            {"startswith", "startswith"},
            {"starts_with", "startswith"},
            {"startsWith", "startswith"},
            {"starts", "startswith"},
            {"endswith", "endswith"},
            {"ends_with", "endswith"},
            {"endsWith", "endswith"},
            {"ends", "endswith"},
            {"trim", "trim"},
            {"strip", "trim"},
            {"trimstart", "trimstart"},
            {"trim_start", "trimstart"},
            {"trimStart", "trimstart"},
            {"trimfront", "trimstart"},
            {"ltrim", "trimstart"},
            {"lstrip", "trimstart"},
            {"trimend", "trimend"},
            {"trim_end", "trimend"},
            {"trimEnd", "trimend"},
            {"trimback", "trimend"},
            {"rtrim", "trimend"},
            {"rstrip", "trimend"},
        };

        for (const auto& [helper, builtin] : kHelpers)
        {
            if (name == helper)
                return builtin;
        }

        return nullptr;
    }

    static bool isTrim(const char* builtin)
    {
        return strncmp(builtin, "trim", 4) == 0;
    }

    // A string written as a pattern: a magic character other than `.` and `-`, which plain strings use often (".luau",
    // "my-file"), or an anchor at either end
    static bool looksLikePattern(std::string_view text)
    {
        bool anchored = !text.empty() && (text.front() == '^' || text.back() == '$');
        return anchored || text.find_first_of("%[]()*+?") != std::string_view::npos;
    }

    // What a builtin's call checks or does, for a message: "a suffix check"
    static const char* purposeOf(const char* builtin)
    {
        if (strcmp(builtin, "startswith") == 0)
            return "a prefix check";
        if (strcmp(builtin, "endswith") == 0)
            return "a suffix check";
        if (strcmp(builtin, "trimstart") == 0)
            return "trimming leading whitespace";
        if (strcmp(builtin, "trimend") == 0)
            return "trimming trailing whitespace";
        return "trimming whitespace";
    }

    // Whether a function body uses the string library the way a hand-written helper does
    struct StringWorkFinder : AstVisitor
    {
        bool found = false;

        bool visit(AstExprCall* node) override
        {
            AstExprIndexName* function = node->func->as<AstExprIndexName>();
            if (function)
            {
                const char* name = function->index.value;
                bool stringWork = !strcmp(name, "sub") || !strcmp(name, "find") || !strcmp(name, "match") || !strcmp(name, "gsub");
                found = found || stringWork;
            }
            return !found;
        }
    };

    void checkHelperDefinition(AstName name, const Location& location, AstExprFunction* function)
    {
        const char* builtin = builtinForHelper(name.value);
        if (!builtin || function->args.size == 0)
            return;

        StringWorkFinder finder;
        function->body->visit(&finder);
        if (!finder.found)
            return;

        if (isTrim(builtin))
        {
            emitWarning(
                *context, LintWarning::Code_LuaStringHelper, location, "Consider 'string.%s' instead of defining '%s'", builtin, name.value
            );
            return;
        }

        emitWarning(
            *context,
            LintWarning::Code_LuaStringHelper,
            location,
            "Consider 'string.%s' for %s instead of defining '%s'",
            builtin,
            purposeOf(builtin),
            name.value
        );
    }

    // A call like `str.startswith(s, p)` to another library's version with string arguments. A trim given more than the
    // string is left alone, and so is a call given a string that looks like a pattern, because a library's version may
    // take one (seal's trims do).
    void checkHelperCall(AstExprCall* node)
    {
        AstExprIndexName* function = node->self ? nullptr : node->func->as<AstExprIndexName>();
        AstExprGlobal* library = function ? function->expr->as<AstExprGlobal>() : nullptr;
        if (!function || (library && library->name == "string") || node->args.size == 0)
            return;

        const char* builtin = builtinForHelper(function->index.value);
        if (!builtin)
            return;

        bool argumentsFit = isTrim(builtin) ? node->args.size == 1 : node->args.size >= 2;
        if (!argumentsFit)
            return;

        std::vector<std::string> args;
        for (AstExpr* arg : node->args)
        {
            if (!mayBeString(*context, arg) || !context->getType(arg))
                return;
            if (arg == node->args.data[0])
                continue;

            // An empty string is StringOperations' to report
            std::optional<std::string_view> constant = constantString(arg);
            if (constant && (constant->empty() || looksLikePattern(*constant)))
                return;
            args.push_back(quote(arg));
        }

        StringCall helper{node, function->index, node->args.data[0], /* method= */ false};
        std::string replacement = suggestion(helper, builtin, args);
        emitWarning(
            *context,
            LintWarning::Code_LuaStringHelper,
            node->location,
            "Consider '%s' for %s if '%s' does nothing more",
            replacement.c_str(),
            purposeOf(builtin),
            toString(node->func).c_str()
        );
    }

    void markMultret(const AstArray<AstExpr*>& list)
    {
        if (list.size == 0)
            return;

        if (AstExprCall* call = list.data[list.size - 1]->as<AstExprCall>())
            multretCalls.insert(call);
    }

    bool visit(AstStatReturn* node) override
    {
        markMultret(node->list);
        return true;
    }

    bool visit(AstStatLocal* node) override
    {
        if (node->vars.size > node->values.size)
            markMultret(node->values);
        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        if (node->vars.size > node->values.size)
            markMultret(node->values);
        return true;
    }

    bool visit(AstExprTable* node) override
    {
        if (node->items.size > 0 && node->items.data[node->items.size - 1].kind == AstExprTable::Item::Kind::List)
        {
            if (AstExprCall* call = node->items.data[node->items.size - 1].value->as<AstExprCall>())
                multretCalls.insert(call);
        }
        return true;
    }

    bool visit(AstExprCall* node) override
    {
        markMultret(node->args);
        checkPatternCall(node);
        checkHelperCall(node);
        return true;
    }

    bool visit(AstExprBinary* node) override
    {
        if (node->op == AstExprBinary::CompareEq || node->op == AstExprBinary::CompareNe)
        {
            checkSubComparison(node, node->left, node->right);
            checkSubComparison(node, node->right, node->left);
        }
        return true;
    }

    bool visit(AstStatIf* node) override
    {
        checkCondition(node->condition);
        return true;
    }

    bool visit(AstStatWhile* node) override
    {
        checkCondition(node->condition);
        return true;
    }

    bool visit(AstStatRepeat* node) override
    {
        checkCondition(node->condition);
        return true;
    }

    bool visit(AstExprIfElse* node) override
    {
        checkCondition(node->condition);
        return true;
    }

    // `assert(s:find(x, 1, true), "message")` as a statement only reads whether the search found something. An assert
    // whose result is used passes the search's position on.
    bool visit(AstStatExpr* node) override
    {
        AstExprCall* call = node->expr->as<AstExprCall>();
        AstExprGlobal* callee = call ? call->func->as<AstExprGlobal>() : nullptr;
        if (callee && callee->name == "assert" && call->args.size > 0)
            checkCondition(call->args.data[0]);
        return true;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        checkHelperDefinition(node->name->name, node->name->location, node->func);
        return true;
    }

    bool visit(AstStatFunction* node) override
    {
        if (AstExprIndexName* index = node->name->as<AstExprIndexName>())
            checkHelperDefinition(index->index, index->indexLocation, node->func);
        else if (AstExprGlobal* global = node->name->as<AstExprGlobal>())
            checkHelperDefinition(global->name, global->location, node->func);
        else if (AstExprLocal* local = node->name->as<AstExprLocal>())
            checkHelperDefinition(local->local->name, local->location, node->func);
        return true;
    }
};

// Luwu String Extensions (rfcs/string-extensions.md): a string library call that `""` as its first argument after the
// string makes pointless or wrong: `s:startswith("")` is always true, and `s:replace("", r)` always raises
class LintStringOperations : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintStringOperations pass{&context};
        context.root->visit(&pass);
    }

private:
    LintContext* context;

    explicit LintStringOperations(LintContext* context)
        : context(context)
    {
    }

    // What a call does with `""` as its first argument after the string, or nullptr when that's fine
    static const char* emptyArgumentMessage(const StringCall& call)
    {
        std::string_view name = call.name.value;
        bool alwaysTrue = name == "startswith" || name == "endswith" || name == "contains";
        bool findsFromTheStart = name == "find" && (call.argCount() == 1 || isNumber(call.arg(1), 1));

        if (alwaysTrue)
            return "'%s' is always true";
        if (findsFromTheStart)
            return "'%s' always returns 1";
        if (name == "replace")
            return "'%s' always raises because the string to replace can't be empty";
        if (name == "gsub")
            return "'%s' puts the replacement before every character and at the end";
        return nullptr;
    }

    bool visit(AstExprCall* node) override
    {
        std::optional<StringCall> call = asStringCall(*context, node);
        std::optional<std::string_view> needle = call ? constantString(call->arg(0)) : std::nullopt;
        if (!needle || !needle->empty())
            return true;

        if (const char* message = emptyArgumentMessage(*call))
        {
            std::string written = writtenAs(*call);
            emitWarning(*context, LintWarning::Code_StringOperations, node->location, message, written.c_str());
        }

        return true;
    }

    // The call as the code wrote it (`path:startswith("")`), or just what it calls when that's too long to quote
    static std::string writtenAs(const StringCall& call)
    {
        // A function call's arguments start with the string, which a method call has before the `:`
        std::vector<std::string> args;
        for (AstExpr* arg : call.call->args)
            args.push_back(quote(arg));

        std::string written = calledAs(call) + "(" + join(args, ", ") + ")";
        return written.size() <= kMaxQuotedLength ? written : calledAs(call);
    }
};

// Luwu: `--!nolint` with no lint names, the way LintWarning::parseMask recognizes it
static bool isBareNolint(const HotComment& hc)
{
    return hc.header && hc.content.compare(0, 6, "nolint") == 0 && hc.content.find_first_not_of(" \t", 6) == std::string::npos;
}

// Luwu: a bare `--!nolint` turns off every lint but this one (see LintWarning::parseMask)
static void lintBareNolint(LintContext& context, const std::vector<HotComment>& hotcomments)
{
    for (const HotComment& hc : hotcomments)
    {
        if (isBareNolint(hc))
            emitWarning(
                context,
                LintWarning::Code_BareNolint,
                hc.location,
                "'--!nolint' without lint names turns off every lint; did you forget to specify lints? Name them "
                "('--!nolint LocalUnused'), or write '--!nolint All' to turn them all off on purpose"
            );
    }
}

// Luwu: AnyCast and AnyAnnotation are on by default in Luwu modules only. A Luau module has to ask for them, with
// `--!lint` or `@[lint]`.
static void turnOffUnaskedLuwuDefaults(LintContext& context, const std::vector<HotComment>& hotcomments)
{
    if (!context.module || context.module->language == Language::Luwu)
        return;

    LintMask asked = LintWarning::parseEnableMask(hotcomments);
    for (LintWarning::Code part : {LintWarning::Code_AnyCast, LintWarning::Code_AnyAnnotation})
    {
        if (!asked.test(part))
            context.options.warningMask.reset(part);
    }
}

// Luwu: the group a lint is part of, or Code_Unknown. A part follows its group: it's on only where the group is on too,
// so turning the group off turns all its parts off, and each part can still be turned off alone.
static LintWarning::Code lintGroupOf(LintWarning::Code code)
{
    switch (code)
    {
    case LintWarning::Code_LoopConcat:
    case LintWarning::Code_InefficientTableInsert:
    case LintWarning::Code_InefficientTableRemove:
    case LintWarning::Code_MethodsNotInlined:
    case LintWarning::Code_FloorDivision:
    case LintWarning::Code_FenvDeoptimization:
    case LintWarning::Code_UnprovenInteger:
        return LintWarning::Code_OptimizationHint;
    case LintWarning::Code_Pairs:
    case LintWarning::Code_Ipairs:
        return LintWarning::Code_LuaIterators;
    case LintWarning::Code_ConstLocal:
    case LintWarning::Code_SameLineStatement:
    case LintWarning::Code_MultiLineStatement:
    case LintWarning::Code_OneLineStatement:
    case LintWarning::Code_OneLineGuard:
    case LintWarning::Code_InlineOrLeave:
    case LintWarning::Code_LuaGuard:
    case LintWarning::Code_ConfusingGuard:
    case LintWarning::Code_IsComparison:
    case LintWarning::Code_UnneededPlaceholder:
    case LintWarning::Code_PlacementKeyword:
    case LintWarning::Code_ArmPositionRead:
    case LintWarning::Code_MatchTryField:
        return LintWarning::Code_Style;
    case LintWarning::Code_DuplicateKey:
    case LintWarning::Code_DuplicateProperty:
    case LintWarning::Code_DuplicateReadWrite:
        return LintWarning::Code_TableLiteral;
    default:
        return LintWarning::Code_Unknown;
    }
}

static bool lintEnabledIn(const LintMask& mask, LintWarning::Code code)
{
    LintWarning::Code group = lintGroupOf(code);
    return mask.test(code) && (group == LintWarning::Code_Unknown || mask.test(group));
}

// Luwu: `@[nolint(...)]` or `@[lint(...)]` on a function, class or class field: the lints it turns off or on within
// `range`. Inner scopes apply after the ones around them.
struct LintScope
{
    Location range;
    LintMask enable;
    LintMask disable;
};

// Luwu: every statement in visit order, so the outer one comes first where two start together
struct StatementCollector : AstVisitor
{
    std::vector<AstStat*> statements;

    bool visit(AstStat* node) override
    {
        statements.push_back(node);
        return true;
    }
};

class LintScopeCollector : AstVisitor
{
public:
    // Also reports names that aren't lints, as CommentDirective does for `--!nolint`
    static std::vector<LintScope> collect(LintContext& context, const std::vector<HotComment>& hotcomments)
    {
        LintScopeCollector collector;
        collector.context = &context;
        context.root->visit(&collector);
        collector.addCommentScopes(hotcomments);
        return std::move(collector.scopes);
    }

private:
    // A lint name an attribute or comment names, and where
    struct LintName
    {
        std::string name;
        Location location;
    };

    LintContext* context;
    std::vector<LintScope> scopes;
    // Functions whose attributes a statement form already took, with the statement's wider range
    DenseHashSet<AstExprFunction*> handled{nullptr};

    static std::optional<std::string> argumentName(AstExpr* arg)
    {
        if (AstExprGlobal* global = arg->as<AstExprGlobal>())
            return std::string(global->name.value);
        if (AstExprLocal* local = arg->as<AstExprLocal>())
            return std::string(local->local->name.value);
        if (AstExprConstantString* string = arg->as<AstExprConstantString>())
            return std::string(string->value.data, string->value.size);
        return std::nullopt;
    }

    LintMask maskOf(AstAttr* attr)
    {
        std::vector<LintName> names;
        for (AstExpr* arg : attr->args)
        {
            if (std::optional<std::string> name = argumentName(arg))
                names.push_back(LintName{std::move(*name), arg->location});
        }
        // An argument that isn't a name still counts, so `@[nolint(1)]` isn't read as a bare `@[nolint]`
        const bool bare = attr->args.size == 0;
        return maskOf(attr->type == AstAttr::Type::Nolint, attr->name.value, names, bare, attr->location);
    }

    // `nolint` turns the names off, else they're turned on. `attributeName` is what a warning calls the attribute.
    LintMask maskOf(bool nolint, const char* attributeName, const std::vector<LintName>& names, bool bare, const Location& location)
    {
        // Without names, every lint but BareNolint, which asks whether that was meant (`@[nolint]`; the parser makes
        // `@[lint]` name them)
        if (bare && nolint)
        {
            if (context->warningEnabled(LintWarning::Code_BareNolint))
                emitWarning(
                    *context,
                    LintWarning::Code_BareNolint,
                    location,
                    "'@nolint' without lint names turns off every lint in here; did you forget to specify lints? Name them "
                    "('@[nolint(LocalUnused)]'), or write '@[nolint(All)]' to turn them all off on purpose"
                );

            return LintMask().set().reset(LintWarning::Code_BareNolint);
        }

        LintMask mask;
        for (const LintName& lintName : names)
        {
            const std::string& name = lintName.name;
            const Location& nameLocation = lintName.location;

            // `@[lint(All)]` would also turn on the lints the type checking mode turns off because the checker already
            // reports them (UnknownGlobal in strict mode), which is why `@[lint]` has to name what it turns on
            if (LintWarning::isAllName(name.c_str()))
            {
                if (nolint)
                    mask.set();
                else if (context->warningEnabled(LintWarning::Code_CommentDirective))
                    emitWarning(
                        *context,
                        LintWarning::Code_CommentDirective,
                        nameLocation,
                        "'All' can only turn lints off; name the lints to turn on, like '@[lint(LocalUnused)]'"
                    );
                continue;
            }

            LintWarning::Code code = LintWarning::parseName(name.c_str());
            if (code != LintWarning::Code_Unknown)
            {
                mask.set(code);
                continue;
            }

            if (!context->warningEnabled(LintWarning::Code_CommentDirective))
                continue;

            if (const char* suggestion = fuzzyMatch(name, kWarningNames + 1, LintWarning::Code__Count - 1))
            {
                LintWarning* warning = emitWarning(
                    *context,
                    LintWarning::Code_CommentDirective,
                    nameLocation,
                    "%s attribute refers to unknown lint rule '%s'; did you mean '%s'?",
                    attributeName,
                    name.c_str(),
                    suggestion
                );
                suggestReplacing(warning, nameLocation, name, suggestion);
            }
            else
                emitWarning(
                    *context,
                    LintWarning::Code_CommentDirective,
                    nameLocation,
                    "%s attribute refers to unknown lint rule '%s'",
                    attributeName,
                    name.c_str()
                );
        }
        return LintWarning::withGroupParts(mask);
    }

    // `bindings` are the locals a `local` or `const` declares, which a `nolint` also covers wherever they're used
    void addScope(bool nolint, LintMask mask, const Location& range, const AstArray<AstLocal*>* bindings)
    {
        if (!nolint)
        {
            scopes.push_back(LintScope{range, mask, LintMask()});
            return;
        }

        scopes.push_back(LintScope{range, LintMask(), mask});
        if (bindings)
        {
            for (AstLocal* local : *bindings)
                context->bindingNolints[local] |= mask;
        }
    }

    void addScopes(const AstArray<AstAttr*>& attributes, const Location& range, const AstArray<AstLocal*>* bindings = nullptr)
    {
        for (AstAttr* attr : attributes)
        {
            const bool lintAttribute = attr->type == AstAttr::Type::Nolint || attr->type == AstAttr::Type::Lint;
            if (lintAttribute)
                addScope(attr->type == AstAttr::Type::Nolint, maskOf(attr), range, bindings);
        }
    }

    // What a `--@[nolint(...)]` or `--@[lint(...)]` comment says
    struct CommentAttribute
    {
        bool nolint = false;
        // `nolint` or `lint`, as written
        std::string name;
        std::vector<LintName> lints;
        // No parenthesized list at all
        bool bare = true;
    };

    // Reads `content`, the comment after its `--`, which starts at `start`. nullopt for any other comment that starts
    // with `@[`.
    static std::optional<CommentAttribute> parseCommentAttribute(const std::string& content, Position start)
    {
        auto isNameChar = [](char c)
        {
            return isalnum(static_cast<unsigned char>(c)) || c == '_';
        };
        auto at = [&](size_t offset)
        {
            return Position(start.line, start.column + unsigned(offset));
        };

        size_t i = 2; // past `@[`
        size_t nameEnd = i;
        while (nameEnd < content.size() && isNameChar(content[nameEnd]))
            nameEnd++;

        CommentAttribute result;
        result.name = content.substr(i, nameEnd - i);
        if (result.name != "nolint" && result.name != "lint")
            return std::nullopt;
        result.nolint = result.name == "nolint";

        i = nameEnd;
        if (i < content.size() && content[i] == '(')
        {
            size_t close = content.find(')', i);
            if (close == std::string::npos)
                return std::nullopt;

            result.bare = false;
            for (size_t item = i + 1; item < close;)
            {
                size_t itemEnd = std::min(content.find(',', item), close);
                size_t first = content.find_first_not_of(" \t\"'", item);
                size_t last = content.find_last_not_of(" \t\"'", itemEnd - 1);
                if (first != std::string::npos && first < itemEnd && last >= first)
                    result.lints.push_back(LintName{content.substr(first, last - first + 1), Location(at(first), at(last + 1))});
                item = itemEnd + 1;
            }
            i = close + 1;
        }

        if (i >= content.size() || content[i] != ']')
            return std::nullopt;
        return result;
    }

    // Each `--@[nolint(...)]` covers the statement after it, as the attribute covers the function or local it's on
    void addCommentScopes(const std::vector<HotComment>& hotcomments)
    {
        std::vector<const HotComment*> comments;
        for (const HotComment& hc : hotcomments)
        {
            if (hc.attribute)
                comments.push_back(&hc);
        }
        if (comments.empty())
            return;

        StatementCollector collector;
        context->root->visit(&collector);

        for (const HotComment* hc : comments)
        {
            // The content starts after the comment's `--`
            Position contentStart(hc->location.begin.line, hc->location.begin.column + 2);
            std::optional<CommentAttribute> attribute = parseCommentAttribute(hc->content, contentStart);
            if (!attribute)
                continue;

            // `@[lint]` can't be written without names, so the comment says what's missing instead of doing nothing
            const bool bareLint = !attribute->nolint && attribute->bare;
            if (bareLint)
            {
                if (context->warningEnabled(LintWarning::Code_CommentDirective))
                    emitWarning(
                        *context,
                        LintWarning::Code_CommentDirective,
                        hc->location,
                        "Please specify the lints to enable (like '--@[lint(ConstLocal)]')"
                    );
                continue;
            }

            AstStat* next = nullptr;
            for (AstStat* stat : collector.statements)
            {
                const bool after = hc->location.end <= stat->location.begin;
                if (after && (!next || stat->location.begin < next->location.begin))
                    next = stat;
            }
            if (!next)
                continue;

            LintMask mask = maskOf(attribute->nolint, attribute->name.c_str(), attribute->lints, attribute->bare, hc->location);
            const AstStatLocal* local = next->as<AstStatLocal>();
            addScope(attribute->nolint, mask, next->location, local ? &local->vars : nullptr);
        }
    }

    // A `local` or `const`: the declaration itself, and the bindings wherever a lint reports their use (see
    // LintContext::bindingNolints)
    bool visit(AstStatLocal* node) override
    {
        addScopes(node->attributes, node->location, &node->vars);
        return true;
    }

    bool visit(AstExprFunction* node) override
    {
        if (!handled.contains(node))
            addScopes(node->attributes, node->location);
        return true;
    }

    // The statement forms also cover the function's name, where warnings about the function itself point
    bool visit(AstStatFunction* node) override
    {
        addScopes(node->func->attributes, node->location);
        handled.insert(node->func);
        return true;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        addScopes(node->func->attributes, node->location);
        handled.insert(node->func);
        return true;
    }

    bool visit(AstStatClass* node) override
    {
        addScopes(node->attributes, node->location);

        for (const AstClassMember& member : node->members)
        {
            const AstClassProperty* field = member.get_if<AstClassProperty>();
            if (!field)
                continue;

            Location range = field->nameLocation;
            if (field->defaultValue)
                range = Location(range, field->defaultValue->location);
            addScopes(field->attributes, range);
        }

        return true;
    }
};

// Drops the warnings a scope turned off, and the ones a module-level setting turned off that no scope turned back on.
// `moduleMask` is what the module's options allow outside every scope.
static void filterByLintScopes(std::vector<LintWarning>& warnings, std::vector<LintScope> scopes, const LintMask& moduleMask)
{
    // Scopes nest, so the ones around a position start no later than the ones inside it
    std::sort(
        scopes.begin(),
        scopes.end(),
        [](const LintScope& a, const LintScope& b)
        {
            if (a.range.begin != b.range.begin)
                return a.range.begin < b.range.begin;
            return b.range.end < a.range.end;
        }
    );

    auto disabledAt = [&](const LintWarning& warning)
    {
        LintMask mask = moduleMask;
        for (const LintScope& scope : scopes)
        {
            if (scope.range.encloses(warning.location))
                mask = (mask | scope.enable) & ~scope.disable;
        }
        return !lintEnabledIn(mask, warning.code);
    };

    warnings.erase(std::remove_if(warnings.begin(), warnings.end(), disabledAt), warnings.end());
}

// Luwu Final Bindings (rfcs/final-bindings.md): whether the function's first parameter is `self` or `Self`
static bool takesSelf(const AstExprFunction* function)
{
    return function->args.size > 0 && (function->args.data[0]->name == "self" || function->args.data[0]->name == "Self");
}

// Luwu Final Bindings (rfcs/final-bindings.md): reports functions that `final function` would hoist:
// - a global function that the module's top level declares and nothing assigns to again
// - a function assigned once to a local declared above it (`local foo` ... `foo = function() end`)
class LintFinalFunction : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        if (!context.module || context.module->language != Language::Luwu)
            return;

        LintFinalFunction pass;
        pass.context = &context;
        context.root->visit(&pass);
        pass.report();
    }

private:
    struct Candidate
    {
        Symbol name;
        Location location;
        AstStatBlock* block;
    };

    struct Usage
    {
        int writes = 0;
        // Reading a final binding here is a syntax error
        bool isReadAbove = false;
    };

    LintContext* context = nullptr;
    std::vector<Candidate> candidates;
    DenseHashMap<Symbol, Usage> usages{Symbol{}};
    DenseHashMap<AstLocal*, AstStatBlock*> declaredWithoutValue{nullptr};
    int functionDepth = 0;
    AstNode* deferred = nullptr;

    void report()
    {
        for (const Candidate& candidate : candidates)
        {
            const Usage& usage = usages[candidate.name];
            bool canBeFinal = usage.writes == 1 && !usage.isReadAbove && !sharesName(candidate);
            if (!canBeFinal)
                continue;

            const char* name = candidate.name.c_str();
            if (AstLocal* local = candidate.name.local)
                emitWarning(
                    *context,
                    LintWarning::Code_FinalFunction,
                    candidate.location,
                    "Use 'final function %s' here and remove 'local %s' on line %d",
                    name,
                    name,
                    local->location.begin.line + 1
                );
            else
                emitWarning(
                    *context,
                    LintWarning::Code_FinalFunction,
                    candidate.location,
                    "Use 'final function %s' unless another script needs the global function '%s'",
                    name,
                    name
                );
        }
    }

    // Whether the block has another binding with the candidate's name
    static bool sharesName(const Candidate& candidate)
    {
        auto conflicts = [&](AstLocal* local)
        {
            return local != candidate.name.local && local->name == candidate.name.c_str();
        };

        for (AstStat* stat : candidate.block->body)
        {
            if (AstStatLocal* declaration = stat->as<AstStatLocal>())
            {
                if (std::any_of(declaration->vars.begin(), declaration->vars.end(), conflicts))
                    return true;
            }
            else if (AstStatLocalFunction* function = stat->as<AstStatLocalFunction>(); function && conflicts(function->name))
                return true;
            else if (AstStatClass* decl = stat->as<AstStatClass>(); decl && conflicts(decl->name))
                return true;
        }

        return false;
    }

    // The variable `expr` names, or an empty symbol
    static Symbol variableOf(AstExpr* expr)
    {
        if (AstExprLocal* local = expr->as<AstExprLocal>())
            return local->local;
        if (AstExprGlobal* global = expr->as<AstExprGlobal>())
            return global->name;
        return {};
    }

    void addCandidate(AstStatBlock* block, AstExpr* target, AstExprFunction* function)
    {
        Symbol name = variableOf(target);
        // `final function` with `self` would get a MisplacedTraitFunction warning
        if (!name || takesSelf(function))
            return;

        bool isHoistable = false;
        if (name.local)
        {
            AstStatBlock** declaredIn = declaredWithoutValue.find(name.local);
            isHoistable = declaredIn && *declaredIn == block && !name.local->isExported;
        }
        else
            isHoistable = block == context->root && !context->builtinGlobals.contains(name.global);

        if (isHoistable)
            candidates.push_back({name, target->location, block});
    }

    void write(AstExpr* target)
    {
        if (Symbol name = variableOf(target))
            usages[name].writes++;
        else
            target->visit(this);
    }

    void read(Symbol name)
    {
        Usage& usage = usages[name];
        if (functionDepth == 0 && usage.writes == 0)
            usage.isReadAbove = true;
    }

    bool visit(AstStatBlock* block) override
    {
        for (AstStat* stat : block->body)
        {
            if (AstStatLocal* declaration = stat->as<AstStatLocal>(); declaration && declaration->values.size == 0)
            {
                for (AstLocal* local : declaration->vars)
                    declaredWithoutValue[local] = block;
            }
            else if (AstStatFunction* function = stat->as<AstStatFunction>())
                addCandidate(block, function->name, function->func);
            else if (AstStatAssign* assign = stat->as<AstStatAssign>(); assign && assign->vars.size == 1 && assign->values.size == 1)
            {
                AstExprFunction* function = assign->values.data[0]->as<AstExprFunction>();
                if (function && assign->vars.data[0]->is<AstExprLocal>())
                    addCandidate(block, assign->vars.data[0], function);
            }
        }

        return true;
    }

    bool visit(AstStatFunction* node) override
    {
        write(node->name);
        node->func->visit(this);
        return false;
    }

    bool visit(AstStatAssign* node) override
    {
        for (AstExpr* target : node->vars)
            write(target);
        for (AstExpr* value : node->values)
            value->visit(this);
        return false;
    }

    bool visit(AstStatCompoundAssign* node) override
    {
        write(node->var);
        node->value->visit(this);
        return false;
    }

    // Visits the children of a node whose code runs later
    bool visitDeferred(AstNode* node)
    {
        if (deferred == node)
            return true;

        deferred = node;
        functionDepth++;
        node->visit(this);
        functionDepth--;
        return false;
    }

    bool visit(AstExprFunction* node) override
    {
        return visitDeferred(node);
    }

    // Field defaults run when an object is made
    bool visit(AstStatClass* node) override
    {
        return visitDeferred(node);
    }

    bool visit(AstExprLocal* node) override
    {
        read(node->local);
        return false;
    }

    bool visit(AstExprGlobal* node) override
    {
        read(node->name);
        return false;
    }
};

// Luwu Final Bindings (rfcs/final-bindings.md): `final function` with a `self` parameter outside a trait. In a trait it
// declares a function that classes can't override.
class LintMisplacedTraitFunction : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintMisplacedTraitFunction pass;
        pass.context = &context;
        context.root->visit(&pass);
    }

private:
    LintContext* context = nullptr;

    bool visit(AstStatLocalFunction* node) override
    {
        // `export` can't be in a trait
        if (node->name->isFinal && !node->name->isExported && takesSelf(node->func))
            emitWarning(
                *context,
                LintWarning::Code_MisplacedTraitFunction,
                node->name->location,
                "'%s' looks like a trait's final function outside its trait. Move '%s' into the trait or use 'const function %s' here",
                node->name->name.value,
                node->name->name.value,
                node->name->name.value
            );

        return true;
    }
};

std::vector<LintWarning> lint(
    AstStat* root,
    AstNameTable& names,
    const ScopePtr& env,
    const Module* module,
    const std::vector<HotComment>& hotcomments,
    const LintOptions& options,
    const std::vector<Comment>* comments
)
{
    LintContext context;

    context.options = options;
    context.root = root;
    context.placeholder = names.get("_");
    context.deprecatedAttribute = names.get("deprecated");
    context.scope = env;
    context.module = module;
    context.asksForSpeed = asksForSpeed(hotcomments);

    fillBuiltinGlobals(context, names, env);

    if (context.warningEnabled(LintWarning::Code_BareNolint))
        lintBareNolint(context, hotcomments);

    turnOffUnaskedLuwuDefaults(context, hotcomments);
    const LintMask moduleMask = context.options.warningMask;

    // Luwu: a lint a scope turns on has to run even where the module turns it off; filterByLintScopes then drops what
    // isn't on where it was reported
    std::vector<LintScope> scopes = LintScopeCollector::collect(context, hotcomments);
    for (const LintScope& scope : scopes)
        context.options.warningMask |= scope.enable;

    // Luwu: these lints suggest Luau replacements for Lua idioms, which a Lua module can't use
    if (module && module->language == Language::Lua)
    {
        context.options.warningMask.reset(LintWarning::Code_LuaIterators);
        context.options.warningMask.reset(LintWarning::Code_Pairs);
        context.options.warningMask.reset(LintWarning::Code_Ipairs);
        context.options.warningMask.reset(LintWarning::Code_LuaAndOr);
    }

    if (context.warningEnabled(LintWarning::Code_UnknownGlobal) || context.warningEnabled(LintWarning::Code_DeprecatedGlobal) ||
        context.warningEnabled(LintWarning::Code_GlobalUsedAsLocal) || context.warningEnabled(LintWarning::Code_PlaceholderRead) ||
        context.warningEnabled(LintWarning::Code_BuiltinGlobalWrite))
    {
        LintGlobalLocal::process(context);
    }

    if (context.warningEnabled(LintWarning::Code_MultiLineStatement))
        LintMultiLineStatement::process(context);

    if (context.warningEnabled(LintWarning::Code_SameLineStatement))
        LintSameLineStatement::process(context);

    if (context.warningEnabled(LintWarning::Code_LocalShadow) || context.warningEnabled(LintWarning::Code_FunctionUnused) ||
        context.warningEnabled(LintWarning::Code_ImportUnused) || context.warningEnabled(LintWarning::Code_LocalUnused))
    {
        LintLocalHygiene::process(context);
    }

    // Luwu Tags (rfcs/tags.md): the code may be right. A comparison that can't match is an error instead.
    if (FFlag::DebugLuwuTags && context.warningEnabled(LintWarning::Code_RecursiveTag))
    {
        for (const TagIdentityProblem& problem : findTagIdentityProblems(context.root->as<AstStatBlock>()))
            if (!problem.isCertain())
                emitWarning(context, LintWarning::Code_RecursiveTag, problem.location, "%s", toString(problem).c_str());
    }

    if (context.warningEnabled(LintWarning::Code_NestedShadow))
        LintNestedShadow::process(context);

    if (context.warningEnabled(LintWarning::Code_FunctionUnused))
        LintUnusedFunction::process(context);

    if (context.warningEnabled(LintWarning::Code_UnreachableCode))
        LintUnreachableCode::process(context);

    if (context.warningEnabled(LintWarning::Code_UnknownType))
        LintUnknownType::process(context);

    if (context.warningEnabled(LintWarning::Code_ForRange))
        LintForRange::process(context);

    if (context.warningEnabled(LintWarning::Code_UnbalancedAssignment))
        LintUnbalancedAssignment::process(context);

    if (context.warningEnabled(LintWarning::Code_ImplicitReturn))
        LintImplicitReturn::process(context);

    if (context.warningEnabled(LintWarning::Code_FormatString))
        LintFormatString::process(context);

    if (context.warningEnabled(LintWarning::Code_TableLiteral))
        LintTableLiteral::process(context);

    if (context.warningEnabled(LintWarning::Code_UninitializedLocal))
        LintUninitializedLocal::process(context);

    if (context.warningEnabled(LintWarning::Code_DuplicateFunction))
        LintDuplicateFunction::process(context);

    if (context.warningEnabled(LintWarning::Code_DeprecatedApi))
        LintDeprecatedApi::process(context);

    if (context.warningEnabled(LintWarning::Code_TableOperations))
        LintTableOperations::process(context);

    if (context.warningEnabled(LintWarning::Code_DuplicateCondition))
        LintDuplicateCondition::process(context);

    if (context.warningEnabled(LintWarning::Code_DuplicateLocal))
        LintDuplicateLocal::process(context);

    if (context.warningEnabled(LintWarning::Code_MisleadingAndOr) || context.warningEnabled(LintWarning::Code_LuaAndOr))
        LintMisleadingAndOr::process(context);

    if (context.warningEnabled(LintWarning::Code_CommentDirective))
        lintComments(context, hotcomments);

    if (context.warningEnabled(LintWarning::Code_IntegerParsing))
        LintIntegerParsing::process(context);

    if (context.warningEnabled(LintWarning::Code_ComparisonPrecedence))
        LintComparisonPrecedence::process(context);

    LintNameShadow::Enabled nameShadow;
    nameShadow.keyword = context.warningEnabled(LintWarning::Code_KeywordShadow);
    nameShadow.builtin = context.warningEnabled(LintWarning::Code_BuiltinShadow);
    if (nameShadow.keyword || nameShadow.builtin)
        LintNameShadow::process(context, nameShadow);

    if (FFlag::LuwuIfLocal && context.warningEnabled(LintWarning::Code_BindingSwallowsCondition))
        LintBindingSwallowsCondition::process(context);

    LintStyle::Enabled style;
    style.oneLineStatement = context.warningEnabled(LintWarning::Code_OneLineStatement);
    style.oneLineGuard = context.warningEnabled(LintWarning::Code_OneLineGuard);
    style.luaGuard = context.warningEnabled(LintWarning::Code_LuaGuard);
    style.inlineOrLeave = FFlag::LuwuDoExpr && context.warningEnabled(LintWarning::Code_InlineOrLeave);
    style.confusingGuard = FFlag::LuwuDoExpr && context.warningEnabled(LintWarning::Code_ConfusingGuard);
    if (style.oneLineStatement || style.oneLineGuard || style.luaGuard || style.inlineOrLeave || style.confusingGuard)
        LintStyle::process(context, style);

    if (FFlag::LuwuDoExpr && context.warningEnabled(LintWarning::Code_OrReturnComma))
        LintOrReturnComma::process(context);

    if (context.warningEnabled(LintWarning::Code_NonExhaustive))
        LintNonExhaustive::process(context);

    if (context.warningEnabled(LintWarning::Code_UnreachableArm))
        LintUnreachableArm::process(context);

    if (FFlag::DebugLuwuMatchExpressions && context.warningEnabled(LintWarning::Code_IsComparison))
        LintIsComparison::process(context);

    if (FFlag::DebugLuwuMatchExpressions && context.warningEnabled(LintWarning::Code_UnneededPlaceholder))
        LintUnneededPlaceholder::process(context);

    if (FFlag::DebugLuwuMatchExpressions && context.warningEnabled(LintWarning::Code_ArmPositionRead))
        LintArmPositionRead::process(context);

    if (FFlag::LuwuTraits && context.warningEnabled(LintWarning::Code_PlacementKeyword))
        LintPlacementKeyword::process(context);

    LintMatchTry::Enabled matchTry;
    matchTry.matchTryField = context.warningEnabled(LintWarning::Code_MatchTryField);
    matchTry.misleadingIndentation = context.warningEnabled(LintWarning::Code_MisleadingIndentation);
    bool lintsMatchTry = matchTry.matchTryField || matchTry.misleadingIndentation;
    if (FFlag::DebugLuwuMatchExpressions && FFlag::DebugLuwuTryExpressions && lintsMatchTry)
        LintMatchTry::process(context, matchTry);

    bool lintsCatchArms = context.anyWarningEnabled(
        {LintWarning::Code_BroadCatch, LintWarning::Code_CatchNotExhaustive, LintWarning::Code_CatchUncatchable, LintWarning::Code_CatchBug,
         LintWarning::Code_CatchInterrupt}
    );
    if (FFlag::DebugLuwuMatchExpressions && FFlag::DebugLuwuTryExpressions && lintsCatchArms)
        LintCatchArms::process(context);

    // UnflippedGuard also checks plain `if` guards, so it runs without do expressions
    LintDoExpressions::Enabled doExpressions;
    doExpressions.returnOnNextLine = FFlag::LuwuDoExpr && context.warningEnabled(LintWarning::Code_ReturnOnNextLine);
    doExpressions.orContinue = FFlag::LuwuDoExpr && context.warningEnabled(LintWarning::Code_OrContinue);
    doExpressions.misleadingIndentation = FFlag::LuwuDoExpr && context.warningEnabled(LintWarning::Code_MisleadingIndentation);
    doExpressions.ambiguousContinuation = FFlag::LuwuDoExpr && context.warningEnabled(LintWarning::Code_AmbiguousContinuation);
    doExpressions.unflippedGuard = context.warningEnabled(LintWarning::Code_UnflippedGuard);
    bool anyDoExpressionLint = doExpressions.returnOnNextLine || doExpressions.orContinue || doExpressions.misleadingIndentation ||
                               doExpressions.ambiguousContinuation || doExpressions.unflippedGuard;
    if (anyDoExpressionLint)
        LintDoExpressions::process(context, doExpressions);

    if (FFlag::LuwuNonePrimitive && context.warningEnabled(LintWarning::Code_NilNoneComparison))
        LintNilNoneComparison::process(context);

    // Luwu: deliberately unflagged. A cast truncating a call's values is a footgun in Luau code too.
    if (context.warningEnabled(LintWarning::Code_VarargCast))
        LintVarargCast::process(context);

    if (context.warningEnabled(LintWarning::Code_DeclareMismatch))
        LintDeclareMismatch::process(context);

    if (context.warningEnabled(LintWarning::Code_ConstLocal))
        LintConstLocal::process(context);

    if (context.warningEnabled(LintWarning::Code_UncaughtErrors))
        LintUncaughtErrors::process(context);

    if (context.warningEnabled(LintWarning::Code_FloatIndex))
        LintFloatIndex::process(context);

    if (context.warningEnabled(LintWarning::Code_DiscardedValues))
        LintDiscardedValues::process(context);

    if (context.anyWarningEnabled({LintWarning::Code_Any, LintWarning::Code_AnyCast, LintWarning::Code_AnyAnnotation}))
        LintAny::process(context, comments);

    if (context.warningEnabled(LintWarning::Code_LuwuOnlyApi))
        LintLuwuOnlyApi::process(context);

    if (context.warningEnabled(LintWarning::Code_LuwuOnlyAttribute))
        LintLuwuOnlyAttribute::process(context, hotcomments);

    bool luwuModule = !module || module->language == Language::Luwu;
    if (FFlag::LuwuStringExtensions && luwuModule && context.warningEnabled(LintWarning::Code_LuaStringHelper))
        LintLuaStringHelper::process(context);

    if (context.warningEnabled(LintWarning::Code_StringOperations))
        LintStringOperations::process(context);

    if (context.warningEnabled(LintWarning::Code_MisleadingIndentation))
        LintMisleadingIndentation::process(context);

    if (context.warningEnabled(LintWarning::Code_LuaIntegerUse))
        LintLuaIntegerUse::process(context);

    if (FFlag::DebugLuwuIntegers && context.warningEnabled(LintWarning::Code_UnprovenInteger))
        LintUnprovenInteger::process(context, names);

    if (context.warningEnabled(LintWarning::Code_Pairs) || context.warningEnabled(LintWarning::Code_Ipairs))
        LintLuaIterators::process(context);

    if (context.warningEnabled(LintWarning::Code_SelfAssignment))
        LintSelfAssignment::process(context);

    if (context.warningEnabled(LintWarning::Code_ErrorStrings))
        LintErrorStrings::process(context);

    if (context.warningEnabled(LintWarning::Code_TryTruthiness))
        LintTryTruthiness::process(context);

    if (context.warningEnabled(LintWarning::Code_Todo))
        LintTodo::process(context);

    if (context.warningEnabled(LintWarning::Code_DeadStore))
        LintDeadStore::process(context);

    if (context.warningEnabled(LintWarning::Code_ExtraArguments))
        LintExtraArguments::process(context);

    if (context.warningEnabled(LintWarning::Code_ReturnSelf))
        LintReturnSelf::process(context);

    if (context.anyWarningEnabled(
            {LintWarning::Code_NewValueComparison, LintWarning::Code_TableTruthiness, LintWarning::Code_DiscardedResult}
        ))
    {
        LintValueMistakes::process(context);
    }

    if (context.anyWarningEnabled(
            {LintWarning::Code_RemoveWhileIterating,
             LintWarning::Code_LoopVariableWrite,
             LintWarning::Code_IteratedTableWrite,
             LintWarning::Code_ForeverLoop,
             LintWarning::Code_UselessLoop,
             LintWarning::Code_StringIndexZero}
        ))
    {
        LintLoopMistakes::process(context);
    }

    if (context.anyWarningEnabled(
            {LintWarning::Code_OptimizationHint,
             LintWarning::Code_MethodsNotInlined,
             LintWarning::Code_FloorDivision,
             LintWarning::Code_FenvDeoptimization}
        ))
    {
        LintOptimizationHint::process(context, hotcomments);
    }

    if (context.anyWarningEnabled(
            {LintWarning::Code_LoopConcat, LintWarning::Code_InefficientTableInsert, LintWarning::Code_InefficientTableRemove}
        ))
    {
        LintLoopHints::process(context);
    }

    if (FFlag::DebugLuwuFinalBindings && context.warningEnabled(LintWarning::Code_FinalFunction))
        LintFinalFunction::process(context);

    if (FFlag::DebugLuwuFinalBindings && context.warningEnabled(LintWarning::Code_MisplacedTraitFunction))
        LintMisplacedTraitFunction::process(context);

    if (context.warningEnabled(LintWarning::Code_RedundantNativeAttribute))
    {
        if (hasNativeCommentDirective(hotcomments))
            LintRedundantNativeAttribute::process(context);
    }

    if (!scopes.empty())
        filterByLintScopes(context.result, std::move(scopes), moduleMask);

    std::sort(context.result.begin(), context.result.end(), WarningComparator());

    return context.result;
}

std::vector<AstName> getDeprecatedGlobals(const AstNameTable& names)
{
    LintContext context;

    std::vector<AstName> result;
    result.reserve(context.builtinGlobals.size());

    for (auto& p : context.builtinGlobals)
        if (p.second.deprecated)
            result.push_back(p.first);

    return result;
}

void fuzzFormatString(const char* data, size_t size)
{
    LintFormatString::fuzz(data, size);
}

} // namespace Luau
