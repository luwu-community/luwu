// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/TagIdentity.h"

#include "Luau/DenseHash.h"
#include "Luau/StringUtils.h"

#include <algorithm>
#include <map>
#include <memory>

namespace Luau
{

namespace
{

AstExpr* unwrap(AstExpr* expr)
{
    for (;;)
    {
        if (AstExprGroup* group = expr->as<AstExprGroup>())
            expr = group->expr;
        else if (AstExprTypeAssertion* assertion = expr->as<AstExprTypeAssertion>())
            expr = assertion->expr;
        else
            return expr;
    }
}

bool isGlobal(AstExpr* expr, const char* name)
{
    AstExprGlobal* global = unwrap(expr)->as<AstExprGlobal>();
    return global && global->name == name;
}

// `library.name`
bool isLibraryFunction(AstExpr* expr, const char* library, const char* name)
{
    AstExprIndexName* index = unwrap(expr)->as<AstExprIndexName>();
    return index && index->index == name && isGlobal(index->expr, library);
}

struct FunctionInfo
{
    AstExprFunction* function = nullptr;
    FunctionInfo* parent = nullptr;
    // the class it's a method of
    AstStatClass* cls = nullptr;
    AstName name;
    std::vector<FunctionInfo*> nested;
    std::vector<AstExprCall*> calls;

    // Tarjan's algorithm: functions with the same `component` can all call each other
    int order = 0;
    int low = 0;
    int component = 0;
    bool recursive = false;
};

struct Loop
{
    AstStat* stat = nullptr;
    FunctionInfo* function = nullptr;
};

struct TagInfo
{
    AstStatClass* decl = nullptr;
    FunctionInfo* function = nullptr;
    const Loop* loop = nullptr;
    std::vector<AstExprLocal*> reads;
};

// `value == Tag`, `value ~= Tag`, or `class.isinstance(value, Tag)`
struct Comparison
{
    AstExpr* node;
    AstExpr* left;
    AstExpr* right;
    FunctionInfo* function;
    const Loop* loop;
};

struct Assignment
{
    // nullptr when the value isn't known
    AstExpr* value;
    Location location;
    FunctionInfo* function;
    const Loop* loop;
};

struct Collector : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value is Tag` is the `class.isinstance(value, Tag)` it's
    // checked as
    bool visitsPatternChecks() const override
    {
        return true;
    }

    using MemberKey = std::pair<const void*, std::string>;

    std::vector<std::unique_ptr<FunctionInfo>> functions;
    std::vector<std::unique_ptr<Loop>> loops;
    std::vector<TagInfo> tags;
    std::vector<Comparison> comparisons;
    DenseHashMap<AstExprFunction*, FunctionInfo*> infoOf{nullptr};
    DenseHashMap<AstLocal*, std::vector<Assignment>> assignments{nullptr};
    DenseHashMap<AstLocal*, size_t> tagIndex{nullptr};
    // The function a read of a tag is in, and the local a function is declared as
    DenseHashMap<AstExprLocal*, FunctionInfo*> readerOf{nullptr};
    DenseHashMap<AstExprFunction*, AstLocal*> holderOf{nullptr};
    // Classes at the top level by name. The ones in blocks and functions by the local they bind.
    DenseHashMap<AstName, AstStatClass*> classes{AstName()};
    DenseHashMap<AstLocal*, AstStatClass*> blockClasses{nullptr};
    // The function a name or a member has, or nullptr when it's given several values. A member's key is its table's local, its
    // table's global name, or its class.
    std::map<MemberKey, AstExprFunction*> members;
    DenseHashMap<AstName, AstExprFunction*> globals{AstName()};
    // Reads of a tag that don't let it out of the call, or only return it
    DenseHashSet<AstExpr*> compared{nullptr};
    DenseHashSet<AstExpr*> returned{nullptr};
    DenseHashSet<AstExpr*> stored{nullptr};
    DenseHashSet<AstExpr*> called{nullptr};
    // The locals with a read that doesn't call, compare, or return their value. A function in one can end up anywhere.
    DenseHashSet<AstLocal*> escaping{nullptr};

    FunctionInfo* current = nullptr;
    const Loop* loop = nullptr;

    // `expr` and, for a tag made in place (`Some(1)`), the `Some` in it
    static void markValue(AstExpr* expr, DenseHashSet<AstExpr*>& marked)
    {
        expr = unwrap(expr);
        if (AstExprCall* call = expr->as<AstExprCall>())
            expr = unwrap(call->func);
        if (expr->is<AstExprLocal>() || expr->is<AstExprFunction>())
            marked.insert(expr);
    }

    void assign(AstLocal* local, AstExpr* value, const Location& location)
    {
        assignments[local].push_back({value, location, current, loop});
        if (AstExprFunction* function = value ? unwrap(value)->as<AstExprFunction>() : nullptr)
            holderOf[function] = local;
    }

    // The value the variable at `index` gets from a list of values, whose last call or `...` gives all the rest
    static AstExpr* valueAt(const AstArray<AstExpr*>& values, size_t index)
    {
        if (index < values.size)
            return values.data[index];
        return values.size > 0 && unwrap(values.data[values.size - 1])->is<AstExprCall>() ? values.data[values.size - 1] : nullptr;
    }

    static const void* tableKey(AstExpr* table)
    {
        table = unwrap(table);
        if (AstExprLocal* local = table->as<AstExprLocal>())
            return local->local;
        AstExprGlobal* global = table->as<AstExprGlobal>();
        return global ? global->name.value : nullptr;
    }

    void defineMember(const void* table, AstName name, AstExprFunction* function)
    {
        auto [it, inserted] = members.try_emplace({table, name.value}, function);
        if (!inserted)
            it->second = nullptr;
    }

    void define(AstExpr* target, AstExpr* value, const Location& location)
    {
        AstExprFunction* function = value ? unwrap(value)->as<AstExprFunction>() : nullptr;

        if (AstExprLocal* local = target->as<AstExprLocal>())
        {
            assign(local->local, value, location);
        }
        else if (AstExprGlobal* global = target->as<AstExprGlobal>())
        {
            AstExprFunction** existing = globals.find(global->name);
            globals[global->name] = existing ? nullptr : function;
            if (value)
                markValue(value, stored);
        }
        else
        {
            AstExprIndexName* index = target->as<AstExprIndexName>();
            if (const void* table = index ? tableKey(index->expr) : nullptr)
                defineMember(table, index->index, function);
            if (value)
                markValue(value, stored);
        }
    }

    void visitFunction(AstExprFunction* node, AstStatClass* cls, AstName name)
    {
        functions.push_back(std::make_unique<FunctionInfo>());
        FunctionInfo* info = functions.back().get();
        info->function = node;
        info->parent = current;
        info->cls = cls;
        info->name = name.value ? name : node->debugname;
        infoOf[node] = info;
        if (current)
            current->nested.push_back(info);

        FunctionInfo* previous = current;
        const Loop* previousLoop = loop;
        current = info;
        loop = nullptr;

        for (AstExpr* argDefault : node->argsDefaults)
            if (argDefault)
                argDefault->visit(this);
        node->body->visit(this);

        current = previous;
        loop = previousLoop;
    }

    bool visit(AstExprFunction* node) override
    {
        visitFunction(node, nullptr, AstName());
        return false;
    }

    // Code above a tag in its block can read it
    bool visit(AstStatBlock* node) override
    {
        for (AstStat* stat : node->body)
        {
            AstStatClass* tag = stat->as<AstStatClass>();
            if (!tag || !tag->tagStatement.isLocal)
                continue;

            tagIndex[tag->name] = tags.size();
            tags.push_back({tag, current, loop, {}});
        }
        return true;
    }

    bool visit(AstStatClass* node) override
    {
        if (node->tagStatement.isLocal)
            return true;

        if (node->bindsLocal())
            blockClasses[node->name] = node;
        else
            classes[node->name->name] = node;
        for (size_t i = 0; node->primaryConstructor && i < node->primaryConstructor->argsDefaults.size; ++i)
            if (AstExpr* argDefault = node->primaryConstructor->argsDefaults.data[i])
                argDefault->visit(this);
        for (const AstClassNestedDeclaration& nested : node->nestedDeclarations)
            if (nested.classDecl)
                nested.classDecl->visit(this);
        for (const AstClassMember& member : node->members)
        {
            if (const AstClassMethod* method = member.get_if<AstClassMethod>(); method && method->function)
            {
                defineMember(node, method->functionName, method->function);
                visitFunction(method->function, node, method->functionName);
            }
            else if (const AstClassProperty* prop = member.get_if<AstClassProperty>(); prop && prop->defaultValue)
            {
                prop->defaultValue->visit(this);
            }
        }
        return false;
    }

    bool visit(AstStatLocal* node) override
    {
        for (size_t i = 0; i < node->vars.size; ++i)
            assign(node->vars.data[i], valueAt(node->values, i), node->location);
        return true;
    }

    bool visit(AstStatLocalFunction* node) override
    {
        assign(node->name, node->func, node->location);
        return true;
    }

    bool visit(AstStatFunction* node) override
    {
        define(node->name, node->func, node->location);
        return true;
    }

    bool visit(AstStatAssign* node) override
    {
        for (size_t i = 0; i < node->vars.size; ++i)
            define(node->vars.data[i], valueAt(node->values, i), node->location);
        return true;
    }

    bool visit(AstStatCompoundAssign* node) override
    {
        define(node->var, nullptr, node->location);
        return true;
    }

    bool visit(AstStatReturn* node) override
    {
        for (AstExpr* value : node->list)
            markValue(value, returned);
        return true;
    }

    void visitLoop(AstStat* node, AstStatBlock* body, AstExpr* conditionInBody)
    {
        loops.push_back(std::make_unique<Loop>(Loop{node, current}));
        const Loop* previous = loop;
        loop = loops.back().get();
        body->visit(this);
        if (conditionInBody)
            conditionInBody->visit(this);
        loop = previous;
    }

    bool visit(AstStatWhile* node) override
    {
        // the condition can't name a tag of the body, but it runs again on every pass
        visitLoop(node, node->body, node->condition);
        return false;
    }

    bool visit(AstStatRepeat* node) override
    {
        visitLoop(node, node->body, node->condition);
        return false;
    }

    bool visit(AstStatFor* node) override
    {
        node->from->visit(this);
        node->to->visit(this);
        if (node->step)
            node->step->visit(this);
        visitLoop(node, node->body, nullptr);
        return false;
    }

    bool visit(AstStatForIn* node) override
    {
        for (AstExpr* value : node->values)
            value->visit(this);
        for (AstLocal* var : node->vars)
            assign(var, node->values.size > 0 ? node->values.data[0] : nullptr, node->location);
        visitLoop(node, node->body, nullptr);
        return false;
    }

    void addComparison(AstExpr* node, AstExpr* left, AstExpr* right)
    {
        comparisons.push_back({node, left, right, current, loop});
        markValue(left, compared);
        markValue(right, compared);
    }

    bool visit(AstExprBinary* node) override
    {
        if (node->op == AstExprBinary::CompareEq || node->op == AstExprBinary::CompareNe)
            addComparison(node, node->left, node->right);
        return true;
    }

    bool visit(AstExprCall* node) override
    {
        if (current)
            current->calls.push_back(node);
        called.insert(unwrap(node->func));

        if (node->args.size == 2 && isLibraryFunction(node->func, "class", "isinstance"))
            addComparison(node, node->args.data[0], node->args.data[1]);

        // A thrown tag leaves the call as a returned one does. The other functions here only look at it.
        bool throws = isGlobal(node->func, "error");
        bool looks = isGlobal(node->func, "print") || isGlobal(node->func, "tostring") || isGlobal(node->func, "type") ||
                     isGlobal(node->func, "typeof");
        for (size_t i = 0; (throws || looks) && i < node->args.size; ++i)
            markValue(node->args.data[i], throws ? returned : compared);
        return true;
    }

    bool visit(AstExprLocal* node) override
    {
        if (!compared.contains(node) && !returned.contains(node) && !called.contains(node))
            escaping.insert(node->local);

        if (const size_t* index = tagIndex.find(node->local))
        {
            tags[*index].reads.push_back(node);
            readerOf[node] = current;
        }
        return true;
    }
};

struct TagIdentityChecker
{
    Collector& module;
    std::vector<TagIdentityProblem> problems;

    // Tarjan's algorithm
    int nextOrder = 1;
    int nextComponent = 1;
    std::vector<FunctionInfo*> open;

    // How many expressions isFromAnotherCall looks at before it gives up. Locals can be assigned from each other.
    static constexpr int kOriginLimit = 64;

    explicit TagIdentityChecker(Collector& module)
        : module(module)
    {
    }

    static AstStatClass* enclosingClass(FunctionInfo* function)
    {
        while (function && !function->cls)
            function = function->parent;
        return function ? function->cls : nullptr;
    }

    // The function `expr` certainly names, read from the code of `from`, or nullptr
    FunctionInfo* resolve(AstExpr* expr, FunctionInfo* from) const
    {
        expr = unwrap(expr);
        AstExprFunction* found = expr->as<AstExprFunction>();

        if (AstExprLocal* local = expr->as<AstExprLocal>())
        {
            const std::vector<Assignment>* values = module.assignments.find(local->local);
            const AstExpr* only = nullptr;
            for (size_t i = 0; values && i < values->size(); ++i)
            {
                // `local walk` alone gives it no value yet
                AstExpr* value = (*values)[i].value;
                if (!value && i == 0 && values->size() > 1)
                    continue;
                if (only || !value)
                    return nullptr;
                only = value;
                found = unwrap(value)->as<AstExprFunction>();
            }
        }
        else if (AstExprGlobal* global = expr->as<AstExprGlobal>())
        {
            if (AstExprFunction* const* function = module.globals.find(global->name))
                found = *function;
        }
        else if (AstExprIndexName* index = expr->as<AstExprIndexName>())
        {
            AstExpr* table = unwrap(index->expr);
            AstExprLocal* self = table->as<AstExprLocal>();
            const AstStatClass* named = classNamed(table);

            if (table->is<AstExprSelfClass>() || (self && self->local->name == "self" && enclosingClass(from)))
                found = member(enclosingClass(from), index->index.value);
            else if (named)
                found = member(named, index->index.value);
            else if (const void* key = Collector::tableKey(table))
                found = member(key, index->index.value);
        }

        if (const AstStatClass* cls = found ? nullptr : classNamed(expr))
            found = member(cls, "__init") ? member(cls, "__init") : member(cls, "__wrap");

        FunctionInfo* const* info = found ? module.infoOf.find(found) : nullptr;
        return info ? *info : nullptr;
    }

    // The class of this module that `name` reads, or nullptr
    const AstStatClass* classNamed(AstExpr* name) const
    {
        AstStatClass* const* cls = nullptr;
        if (AstExprGlobal* global = name->as<AstExprGlobal>())
            cls = module.classes.find(global->name);
        else if (AstExprLocal* local = name->as<AstExprLocal>())
            cls = module.blockClasses.find(local->local);
        return cls ? *cls : nullptr;
    }

    AstExprFunction* member(const void* table, const char* name) const
    {
        auto it = table ? module.members.find({table, name}) : module.members.end();
        return it != module.members.end() ? it->second : nullptr;
    }

    // The function a call runs. For `pcall(f, ...)` that's `f`.
    FunctionInfo* resolveCall(AstExprCall* call, FunctionInfo* from) const
    {
        bool calls = isGlobal(call->func, "pcall") || isGlobal(call->func, "xpcall");
        return calls && call->args.size > 0 ? resolve(call->args.data[0], from) : resolve(call->func, from);
    }

    // Finds the functions that can call each other. A function counts as calling the ones declared in it. This doesn't recurse
    // because a chain of calls can be as long as the module.
    void findCycles()
    {
        struct Visit
        {
            FunctionInfo* function;
            std::vector<FunctionInfo*> next;
            size_t index = 0;
        };

        std::vector<Visit> stack;
        auto enter = [&](FunctionInfo* function)
        {
            function->order = function->low = nextOrder++;
            open.push_back(function);

            Visit visit{function, function->nested};
            for (AstExprCall* call : function->calls)
                if (FunctionInfo* callee = resolveCall(call, function))
                    visit.next.push_back(callee);
            stack.push_back(std::move(visit));
        };

        for (const std::unique_ptr<FunctionInfo>& root : module.functions)
        {
            if (root->order == 0)
                enter(root.get());

            while (!stack.empty())
            {
                FunctionInfo* function = stack.back().function;
                if (stack.back().index < stack.back().next.size())
                {
                    FunctionInfo* next = stack.back().next[stack.back().index++];
                    if (next == function)
                        function->recursive = true;

                    if (next->order == 0)
                        enter(next);
                    else if (next->component == 0)
                        function->low = std::min(function->low, next->order);
                    continue;
                }

                stack.pop_back();
                if (!stack.empty())
                    stack.back().function->low = std::min(stack.back().function->low, function->low);

                if (function->low == function->order)
                    closeComponent(function);
            }
        }
    }

    void closeComponent(FunctionInfo* first)
    {
        bool several = open.back() != first;
        FunctionInfo* function = nullptr;
        do
        {
            function = open.back();
            open.pop_back();
            function->component = nextComponent;
            function->recursive = function->recursive || several;
        } while (function != first);
        nextComponent++;
    }

    static bool isInside(const FunctionInfo* function, const FunctionInfo* outer)
    {
        while (function && function != outer)
            function = function->parent;
        return function == outer;
    }

    // Whether every function between `read` and the function that declares the tag is only called or returned. A function that's
    // passed somewhere or stored could give its tag to another call.
    bool isKeptInCall(AstExprLocal* read, const TagInfo& tag) const
    {
        const FunctionInfo* const* reader = module.readerOf.find(read);
        for (const FunctionInfo* function = reader ? *reader : nullptr; function && function != tag.function; function = function->parent)
        {
            if (module.returned.contains(function->function) || module.called.contains(function->function))
                continue;

            AstLocal* const* holder = module.holderOf.find(function->function);
            if (!holder || module.escaping.contains(*holder))
                return false;
        }
        return true;
    }

    static bool namesTag(AstExpr* expr, const TagInfo& tag)
    {
        expr = unwrap(expr);
        if (AstExprCall* call = expr->as<AstExprCall>())
            expr = unwrap(call->func);
        AstExprLocal* local = expr->as<AstExprLocal>();
        return local && local->local == tag.decl->name;
    }

    // Whether the value of `expr` was made by another call of the function that declares `tag`, or before this one
    // started. False when any part of it might come from elsewhere. `through` gets the function that was called.
    bool isFromAnotherCall(AstExpr* expr, const TagInfo& tag, FunctionInfo* from, FunctionInfo*& through, int& budget) const
    {
        if (budget-- <= 0)
            return false;

        expr = unwrap(expr);

        if (AstExprCall* call = expr->as<AstExprCall>())
        {
            // a function declared in the same call as the tag can return that tag
            if (FunctionInfo* callee = resolveCall(call, from); callee && callee->component == tag.function->component)
            {
                through = callee;
                return callee == tag.function || !isInside(callee, tag.function);
            }

            // `coroutine.wrap(walk)`, and `make()()` for a function that another call returned
            bool wraps = call->args.size == 1 && isLibraryFunction(call->func, "coroutine", "wrap");
            if (wraps && resolve(call->args.data[0], from) == tag.function)
            {
                through = tag.function;
                return true;
            }
            return !call->self && isFromAnotherCall(call->func, tag, from, through, budget);
        }

        if (AstExprIndexName* index = expr->as<AstExprIndexName>())
            return isFromAnotherCall(index->expr, tag, from, through, budget);

        if (AstExprIndexExpr* index = expr->as<AstExprIndexExpr>())
            return isFromAnotherCall(index->expr, tag, from, through, budget);

        AstExprLocal* local = expr->as<AstExprLocal>();
        const std::vector<Assignment>* values = local ? module.assignments.find(local->local) : nullptr;
        if (!values)
            return false;

        bool fromCall = false;
        for (size_t i = 0; i < values->size(); ++i)
        {
            const Assignment& assignment = (*values)[i];
            // a value that's certainly not a tag doesn't matter
            bool plain = !assignment.value ? i == 0 && values->size() > 1 : isPlainConstant(assignment.value);
            if (plain)
                continue;
            if (!assignment.value || !isFromAnotherCall(assignment.value, tag, assignment.function, through, budget))
                return false;
            fromCall = true;
        }
        return fromCall;
    }

    static bool isPlainConstant(AstExpr* expr)
    {
        expr = unwrap(expr);
        return expr->is<AstExprConstantNil>() || expr->is<AstExprConstantBool>() || expr->is<AstExprConstantNumber>() ||
               expr->is<AstExprConstantInteger>() || expr->is<AstExprConstantString>();
    }

    // Whether `expr` is a parameter of the function that declares `tag`. Its value was made before the tag was.
    bool isParameter(AstExpr* expr, const TagInfo& tag) const
    {
        AstExprLocal* local = unwrap(expr)->as<AstExprLocal>();
        if (!local || module.assignments.contains(local->local))
            return false;

        const AstArray<AstLocal*>& args = tag.function->function->args;
        return std::find(args.begin(), args.end(), local->local) != args.end();
    }

    // Whether the local `expr` is given `tag` only below `comparison`, in the same loop body. The comparison then sees the
    // tag of an earlier pass.
    bool isFromEarlierPass(AstExpr* expr, const TagInfo& tag, const Comparison& comparison) const
    {
        AstExprLocal* local = unwrap(expr)->as<AstExprLocal>();
        const std::vector<Assignment>* values = local ? module.assignments.find(local->local) : nullptr;
        bool sameBody = tag.loop && comparison.loop == tag.loop && comparison.function == tag.function;
        if (!values || !sameBody || !(local->local->location.begin < tag.loop->stat->location.begin))
            return false;

        bool given = false;
        for (const Assignment& assignment : *values)
        {
            if (!assignment.value || !namesTag(assignment.value, tag))
            {
                // any other value might hold the tag, unless it's a constant
                if (assignment.value && !isPlainConstant(assignment.value))
                    return false;
                continue;
            }

            bool below = assignment.loop == tag.loop && assignment.function == tag.function &&
                         comparison.node->location.end <= assignment.location.begin;
            if (!below)
                return false;
            given = true;
        }
        return given;
    }

    static std::string nameOf(const FunctionInfo* function)
    {
        return function && function->name.value ? function->name.value : "";
    }

    void report(TagIdentityProblem::Kind kind, const Location& location, const TagInfo& tag, const FunctionInfo* through)
    {
        bool acrossCalls = kind != TagIdentityProblem::Kind::ComparesAcrossPasses;
        problems.push_back(
            {kind,
             location,
             tag.decl->name->name.value,
             acrossCalls ? nameOf(tag.function) : "",
             through && through != tag.function ? nameOf(through) : "",
             tag.decl->name->location}
        );
    }

    void check(const TagInfo& tag, const std::vector<const Comparison*>& comparisons)
    {
        bool recursive = tag.function && tag.function->recursive;

        // Where the tag goes besides comparisons. If it can reach another call, that call can give it back.
        bool leaves = false;
        bool contained = true;
        for (AstExprLocal* read : tag.reads)
        {
            leaves = leaves || module.returned.contains(read) || module.stored.contains(read);
            contained = contained && (module.compared.contains(read) || module.returned.contains(read)) && isKeptInCall(read, tag);
        }

        bool reported = false;
        for (const Comparison* comparison : comparisons)
        {
            AstExpr* other = namesTag(comparison->right, tag) ? comparison->left : comparison->right;

            if (isFromEarlierPass(other, tag, *comparison))
            {
                report(TagIdentityProblem::Kind::ComparesAcrossPasses, comparison->node->location, tag, nullptr);
                reported = true;
                continue;
            }

            if (!recursive)
                continue;

            FunctionInfo* through = nullptr;
            int budget = kOriginLimit;
            if (isParameter(other, tag) || (contained && isFromAnotherCall(other, tag, comparison->function, through, budget)))
            {
                report(TagIdentityProblem::Kind::ComparesAcrossCalls, comparison->node->location, tag, through);
                reported = true;
            }
        }

        if (recursive && leaves && !reported)
            report(TagIdentityProblem::Kind::LeavesRecursiveCall, tag.decl->name->location, tag, nullptr);
    }

    void run()
    {
        findCycles();

        std::vector<std::vector<const Comparison*>> comparisonsOf(module.tags.size());
        for (const Comparison& comparison : module.comparisons)
        {
            for (AstExpr* side : {comparison.left, comparison.right})
            {
                AstExpr* expr = unwrap(side);
                if (AstExprCall* call = expr->as<AstExprCall>())
                    expr = unwrap(call->func);
                AstExprLocal* local = expr->as<AstExprLocal>();
                if (const size_t* index = local ? module.tagIndex.find(local->local) : nullptr)
                    comparisonsOf[*index].push_back(&comparison);
            }
        }

        for (size_t i = 0; i < module.tags.size(); ++i)
            check(module.tags[i], comparisonsOf[i]);

        std::stable_sort(
            problems.begin(),
            problems.end(),
            [](const TagIdentityProblem& a, const TagIdentityProblem& b)
            {
                return a.location.begin < b.location.begin;
            }
        );
    }
};

} // namespace

bool TagIdentityProblem::operator==(const TagIdentityProblem& rhs) const
{
    return kind == rhs.kind && location == rhs.location && tag == rhs.tag && function == rhs.function && through == rhs.through &&
           declaration == rhs.declaration;
}

std::string toString(const TagIdentityProblem& problem)
{
    const char* tag = problem.tag.c_str();

    if (problem.kind == TagIdentityProblem::Kind::ComparesAcrossPasses)
        return format(
            "Declare tag '%s' above the loop to share it between passes: this value comes from an earlier pass that made a different '%s'",
            tag,
            tag
        );

    std::string function = problem.function.empty() ? "the function" : "'" + problem.function + "'";
    std::string through = problem.through.empty() ? "" : " through '" + problem.through + "'";
    const char* reason = problem.kind == TagIdentityProblem::Kind::ComparesAcrossCalls ? "this value comes from a call that made" : "every call makes";

    return format(
        "Declare tag '%s' outside %s to share it between calls: %s calls itself%s and %s a different '%s'",
        tag,
        function.c_str(),
        function.c_str(),
        through.c_str(),
        reason,
        tag
    );
}

// Looks for a tag declared in a function or block before anything is collected. Most modules have none.
struct LocalTagFinder : AstVisitor
{
    bool found = false;

    bool visit(AstNode*) override
    {
        return !found;
    }

    bool visit(AstStatClass* node) override
    {
        found = found || node->tagStatement.isLocal;
        return !found;
    }
};

std::vector<TagIdentityProblem> findTagIdentityProblems(AstStatBlock* root)
{
    LocalTagFinder finder;
    root->visit(&finder);
    if (!finder.found)
        return {};

    Collector module;
    root->visit(&module);

    TagIdentityChecker checker{module};
    checker.run();
    return std::move(checker.problems);
}

} // namespace Luau
