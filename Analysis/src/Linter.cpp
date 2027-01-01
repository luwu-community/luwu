// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Linter.h"

#include "Luau/AstQuery.h"
#include "Luau/LinterConfig.h"
#include "Luau/Module.h"
#include "Luau/NeverReturns.h"
#include "Luau/ParseResult.h"
#include "Luau/PrettyPrinter.h"
#include "Luau/Scope.h"
#include "Luau/ToString.h"
#include "Luau/TypeInfer.h"
#include "Luau/TypeUtils.h"
#include "Luau/UnknownVariable.h"
#include "Luau/StringUtils.h"
#include "Luau/ToString.h"
#include "Luau/Common.h"

#include <algorithm>
#include <cmath>
#include <climits>

LUAU_FASTINTVARIABLE(LuauSuggestionDistance, 4)
LUAU_FASTFLAGVARIABLE(LuauFunctionUnusedRecursiveLinting)
LUAU_FASTFLAG(DebugLuwuCompilerTrustsTypeAnnotations)
LUAU_FASTFLAGVARIABLE(LuwuTableRemoveFootgunLint)
// Defined by the VM, which introduces `none`; without it there is nothing to mix up with `nil`.
LUAU_FASTFLAG(LuwuNonePrimitive)

namespace Luau
{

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

    LintContext()
        : root(nullptr)
        , builtinGlobals(AstName())
        , module(nullptr)
    {
    }

    bool warningEnabled(LintWarning::Code code)
    {
        return (options.warningMask & (1ull << code)) != 0;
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

static bool similar(AstExpr* lhs, AstExpr* rhs)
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
    CASE(AstExprIfElse) return similar(le->condition, re->condition) && similar(le->trueExpr, re->trueExpr) && similar(le->falseExpr, re->falseExpr);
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
                    unknownVariables = std::make_unique<UnknownVariableExplainer>(context->root->as<AstStatBlock>());
                    for (const auto& [name, global] : globals)
                    {
                        if (global.assigned || global.builtin)
                            knownGlobals.emplace_back(name.value);
                    }
                }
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
        node->condition->visit(this);
        node->thenbody->visit(this);
        if (node->elsebody)
            node->elsebody->visit(this);

        return false;
    }

    bool visit(AstStatWhile* node) override
    {
        HoldConditionalExecution ce(*this);
        node->condition->visit(this);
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

    bool visit(AstStatBlock* node) override
    {
        for (size_t i = 1; i < node->body.size; ++i)
        {
            const Location& last = node->body.data[i - 1]->location;
            const Location& location = node->body.data[i]->location;

            if (location.begin.line != last.end.line)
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

    bool visit(AstExpr* node) override
    {
        Statement& top = stack.back();

        // Luwu: an error expression sits where the parser gave up, often on the next line (`local t =` with nothing
        // after it), so it says nothing about how the statement was laid out. Upstream reports the untouched next line.
        if (!top.flagged && !node->is<AstExprError>())
        {
            Location location = node->location;

            if (location.begin.line > top.lastLine)
            {
                top.lastLine = location.begin.line;

                if (location.begin.column <= top.start.begin.column)
                {
                    emitWarning(
                        *context, LintWarning::Code_MultiLineStatement, location, "Statement spans multiple lines; use indentation to silence"
                    );

                    top.flagged = true;
                }
            }
        }

        return true;
    }

    bool visit(AstExprTable* node) override
    {
        (void)node;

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

class LintLocalHygiene : AstVisitor
{
public:
    LUAU_NOINLINE static void process(LintContext& context)
    {
        LintLocalHygiene pass;
        pass.context = &context;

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
    DenseHashMap<AstName, AstLocal*> imports;
    DenseHashMap<AstName, Global> globals;
    DenseHashMap<AstName, AstStatClass*> classes;

    LintLocalHygiene()
        : locals(NULL)
        , imports(AstName())
        , globals(AstName())
        , classes(AstName())
    {
    }

    void report()
    {
        for (auto& l : locals)
        {
            // Luwu: a local the parser declared in place of a missing name (`local` with nothing after it). Upstream
            // reports it as "Variable '%error-id%' is never used", on the untouched next line.
            if (l.first->name == kParseNameError)
                continue;

            bool shadowsClass = l.second.defined && reportClassShadow(l.first);

            if (l.second.used)
            {
                if (!shadowsClass)
                    reportUsedLocal(l.first, l.second);
            }
            else if (l.second.defined)
                reportUnusedLocal(l.first, l.second);
        }
    }

    // Luwu Classes (rfcs/classes): classes are declared at the top level and a class binding is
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
            "Variable '%s' shadows class '%s' declared at line %d",
            local->name.value,
            (*cls)->name->name.value,
            (*cls)->name->location.begin.line + 1
        );
        return true;
    }

    void reportUsedLocal(AstLocal* local, const Local& info)
    {
        if (AstLocal* shadow = local->shadow)
        {
            // LintDuplicateFunctions will catch this.
            Local* shadowLocal = locals.find(shadow);
            if (context->options.isEnabled(LintWarning::Code_DuplicateFunction) && info.function && shadowLocal && shadowLocal->function)
                return;

            // LintDuplicateLocal will catch this.
            if (context->options.isEnabled(LintWarning::Code_DuplicateLocal) && shadowLocal && shadowLocal->defined == info.defined)
                return;

            // don't warn on inter-function shadowing since it is much more fragile wrt refactoring
            if (shadow->functionDepth == local->functionDepth)
                emitWarning(
                    *context,
                    LintWarning::Code_LocalShadow,
                    local->location,
                    "Variable '%s' shadows previous declaration at line %d",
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

    void reportUnusedLocal(AstLocal* local, const Local& info)
    {
        if (local->name.value[0] == '_')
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
        else
        {
            emitWarning(*context, LintWarning::Code_LocalUnused, local->location, "Variable '%s' is never used; prefix with '_' to silence", local->name.value);
        }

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

    bool visit(AstStatLocal* node) override
    {
        if (node->vars.size == 1 && node->values.size == 1)
        {
            Local& l = locals[node->vars.data[0]];

            l.defined = node;
            l.import = isRequireCall(node->values.data[0]);

            if (l.import)
                imports[node->vars.data[0]->name] = node->vars.data[0];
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
        Local& l = locals[node->name];

        l.defined = node;
        l.function.emplace(node->location);

        return true;
    }

    bool visit(AstStatClass* node) override
    {
        classes[node->name->name] = node;
        return true;
    }

    bool visit(AstExprLocal* node) override
    {
        Local& l = locals[node->local];

        if (l.function && l.function.value().contains(node->location.begin))
            l.softUsed = true;
        else
            l.used = true;

        return true;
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
        if (!node->prefix)
            return true;

        if (!imports.contains(*node->prefix))
            return true;

        AstLocal* astLocal = imports[*node->prefix];
        Local& local = locals[astLocal];
        LUAU_ASSERT(local.import);
        local.used = true;

        return true;
    }

    bool visit(AstExprFunction* node) override
    {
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

    // Note: this enum is order-sensitive!
    // The order is in the "severity" of the termination and affects merging of status codes from different branches
    // For example, if one branch breaks and one returns, the merged result is "break"
    enum Status
    {
        Unknown,
        Continue,
        Break,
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
                    // Luwu never-returning calls: a call that never returns followed by `return` is silenced the same way.
                    bool neverReturningCall = step == Error || step == NeverReturns;
                    if (neverReturningCall && si->is<AstStatExpr>() && next->is<AstStatReturn>() && i + 2 == stat->body.size)
                        return step;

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
        else if (AstStatIf* stat = node->as<AstStatIf>())
        {
            Status ifs = analyze(stat->thenbody);
            Status elses = stat->elsebody ? analyze(stat->elsebody) : Unknown;

            return std::min(ifs, elses);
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
        else if (node->is<AstStatReturn>())
        {
            return Return;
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

            return Unknown;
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

    bool visit(AstExprFunction* node) override
    {
        analyze(node->body);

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

    bool visit(AstStatFor* node) override
    {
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
        const AstStat* bodyf = getFallthrough(node->body, context->neverReturningCalls());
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
                        LintWarning::Code_TableLiteral,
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
                        LintWarning::Code_TableLiteral,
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
                            LintWarning::Code_TableLiteral,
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
                            LintWarning::Code_TableLiteral,
                            item.location,
                            "Table type property '%s' is a duplicate; previously defined at line %d",
                            item.name.value,
                            rec->location.begin.line + 1
                        );
                    else if (rec->access == AstTableAccess::ReadWrite)
                        emitWarning(
                            *context,
                            LintWarning::Code_TableLiteral,
                            item.location,
                            "Table type property '%s' is already read-write; previously defined at line %d",
                            item.name.value,
                            rec->location.begin.line + 1
                        );
                    else if (rec->access == AstTableAccess::Read)
                        emitWarning(
                            *context,
                            LintWarning::Code_TableLiteral,
                            rec->location,
                            "Table type property '%s' already has a read type defined at line %d",
                            item.name.value,
                            rec->location.begin.line + 1
                        );
                    else if (rec->access == AstTableAccess::Write)
                        emitWarning(
                            *context,
                            LintWarning::Code_TableLiteral,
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
                    LintWarning::Code_TableLiteral,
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
        checkIndexer(node, node->expr, node->index.value);

        if (std::optional<TypeId> ty = context->getType(node->expr))
            check(node, follow(*ty));
        else if (AstExprGlobal* global = node->expr->as<AstExprGlobal>())
            check(node->location, global->name, node->index);

        return true;
    }

    bool visit(AstExprCall* node) override
    {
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
            head->condition->visit(this);
            head->thenbody->visit(this);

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
            head->condition->visit(this);
            head->trueExpr->visit(this);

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

    bool visit(AstExprBinary* node) override
    {
        if (node->op != AstExprBinary::Or)
            return true;

        AstExprBinary* and_ = node->left->as<AstExprBinary>();
        if (!and_ || and_->op != AstExprBinary::And)
            return true;

        const char* alt = nullptr;

        if (and_->right->is<AstExprConstantNil>())
            alt = "nil";
        else if (AstExprConstantBool* c = and_->right->as<AstExprConstantBool>(); c && c->value == false)
            alt = "false";

        if (alt)
            emitWarning(
                *context,
                LintWarning::Code_MisleadingAndOr,
                node->location,
                "The and-or expression always evaluates to the second alternative because the first alternative is %s; consider using if-then-else "
                "expression instead",
                alt
            );

        return true;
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
        case ConstantNumberParseResult::IntOverflow:
            emitWarning(*context, LintWarning::Code_IntegerParsing, node->location, "Integer number literal was clamped because it was out of range");
            break;
        }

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
                else if (LintWarning::parseName(hc.content.c_str() + notspace) == LintWarning::Code_Unknown)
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
                static const char* kHotComments[] = {
                    "nolint",
                    "nocheck",
                    "nonstrict",
                    "strict",
                    "optimize",
                    "native",
                    "trust",
                };

                if (const char* suggestion = fuzzyMatch(first, kHotComments, std::size(kHotComments)))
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

static bool hasNativeCommentDirective(const std::vector<HotComment>& hotcomments)
{
    for (const HotComment& hc : hotcomments)
    {
        if (hc.content.empty() || hc.content[0] == ' ' || hc.content[0] == '\t')
            continue;

        if (hc.header)
        {
            size_t space = hc.content.find_first_of(" \t");
            std::string_view first = std::string_view(hc.content).substr(0, space);

            if (first == "native")
                return true;
        }
    }

    return false;
}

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
        conditions[unwrapGroup(node->condition)] = "if";
        return true;
    }

    bool visit(AstStatWhile* node) override
    {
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

    static bool isNoneGlobal(AstExpr* expr)
    {
        AstExprGlobal* global = expr->as<AstExprGlobal>();
        return global && global->name == "none";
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
        const char* compared = comparesNil ? "nil" : "none";
        const char* instead = comparesNil ? "none" : "nil";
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

        for (const auto& [name, prop] : externType->props)
        {
            result += "; " + name;
            if (prop.isPrivate)
                result += " private";
            if (prop.isConst)
                result += " const";
            if (prop.readTy)
                result += " read " + toString(*prop.readTy, exact);
            if (prop.writeTy)
                result += " write " + toString(*prop.writeTy, exact);
        }

        if (externType->indexer)
            result += "; [" + toString(externType->indexer->indexType, exact) + "]: " + toString(externType->indexer->indexResultType, exact);

        if (externType->metatable)
            result += "; metatable " + toString(*externType->metatable, exact);

        if (describeClassValue && externType->relation)
        {
            if (const Klass* klass = externType->relation->get_if<Klass>())
                result += "; class " + describeType(klass->ty, /* describeClassValue= */ false);
        }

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

std::vector<LintWarning> lint(
    AstStat* root,
    const AstNameTable& names,
    const ScopePtr& env,
    const Module* module,
    const std::vector<HotComment>& hotcomments,
    const LintOptions& options
)
{
    LintContext context;

    context.options = options;
    context.root = root;
    context.placeholder = names.get("_");
    context.deprecatedAttribute = names.get("deprecated");
    context.scope = env;
    context.module = module;

    fillBuiltinGlobals(context, names, env);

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

    if (context.warningEnabled(LintWarning::Code_MisleadingAndOr))
        LintMisleadingAndOr::process(context);

    if (context.warningEnabled(LintWarning::Code_CommentDirective))
        lintComments(context, hotcomments);

    if (context.warningEnabled(LintWarning::Code_IntegerParsing))
        LintIntegerParsing::process(context);

    if (context.warningEnabled(LintWarning::Code_ComparisonPrecedence))
        LintComparisonPrecedence::process(context);

    if (FFlag::LuwuNonePrimitive && context.warningEnabled(LintWarning::Code_NilNoneComparison))
        LintNilNoneComparison::process(context);

    // Luwu: deliberately unflagged. A cast truncating a call's values is a footgun in plain Luau code too.
    if (context.warningEnabled(LintWarning::Code_VarargCast))
        LintVarargCast::process(context);

    if (context.warningEnabled(LintWarning::Code_DeclareMismatch))
        LintDeclareMismatch::process(context);

    if (context.warningEnabled(LintWarning::Code_RedundantNativeAttribute))
    {
        if (hasNativeCommentDirective(hotcomments))
            LintRedundantNativeAttribute::process(context);
    }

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
