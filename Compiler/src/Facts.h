// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"
#include "Luau/ParseOptions.h"

#include <algorithm>
#include <memory>
#include <stdint.h>
#include <string>
#include <type_traits>
#include <vector>

// Luwu unified AST walk: the compiler's whole-module questions (is this local written, which class owns this function)
// are answered by facts that one walk over the AST fills in, instead of a visitor per question with its own list of
// children. A fact is a struct with `enter` and `exit` handlers for the node kinds it cares about. The walk calls them
// in pre-order and post-order, and the fact never walks children itself, so new syntax reaches every fact.

namespace Luau
{
namespace Compile
{

LUAU_NORETURN void raiseCompileBudgetStop(const Location& location);

// Spends a unit of the embedder's budget and raises the CompileError that stops the compile when it asks to stop
inline void spendCompileBudget(CompileBudget* budget, const Location& location)
{
    if (budget && budget->spend())
        raiseCompileBudgetStop(location);
}

template<typename... Kinds>
struct NodeKinds
{
};

// Calls X(Class) for every AST node class. A branch that adds a node class adds it here, and the `CompilerFacts` tests
// then fail until every fact says whether it handles or ignores the new kind.
#define LUWU_AST_NODE_KINDS(X) \
    X(AstAttr) \
    X(AstGenericType) \
    X(AstGenericTypePack) \
    X(AstExprGroup) \
    X(AstExprConstantNil) \
    X(AstExprConstantBool) \
    X(AstExprConstantNumber) \
    X(AstExprConstantInteger) \
    X(AstExprConstantString) \
    X(AstExprLocal) \
    X(AstExprGlobal) \
    X(AstExprVarargs) \
    X(AstExprCall) \
    X(AstExprIndexName) \
    X(AstExprIndexExpr) \
    X(AstExprFunction) \
    X(AstExprTable) \
    X(AstExprUnary) \
    X(AstExprBinary) \
    X(AstExprCompareChain) \
    X(AstExprTypeAssertion) \
    X(AstExprIfElse) \
    X(AstExprInterpString) \
    X(AstExprInstantiate) \
    X(AstExprSelfClass) \
    X(AstExprDo) \
    X(AstExprMatchPattern) \
    X(AstExprMatch) \
    X(AstExprTableComprehension) \
    X(AstExprTry) \
    X(AstExprPop) \
    X(AstStatPush) \
    X(AstExprOkStep) \
    X(AstExprOkTest) \
    X(AstExprOkChain) \
    X(AstExprOkCoalesce) \
    X(AstStatOkAssign) \
    X(AstExprGlobDestructure) \
    X(AstExprError) \
    X(AstStatBlock) \
    X(AstStatIf) \
    X(AstStatWhile) \
    X(AstStatRepeat) \
    X(AstStatBreak) \
    X(AstStatContinue) \
    X(AstStatReturn) \
    X(AstStatExpr) \
    X(AstStatLocal) \
    X(AstStatFor) \
    X(AstStatForIn) \
    X(AstStatAssign) \
    X(AstStatCompoundAssign) \
    X(AstStatFunction) \
    X(AstStatLocalFunction) \
    X(AstStatClass) \
    X(AstStatTypeAlias) \
    X(AstStatTypeFunction) \
    X(AstStatDeclareGlobal) \
    X(AstStatDeclareFunction) \
    X(AstStatDeclareExternType) \
    X(AstStatDeclareClass) \
    X(AstStatError) \
    X(AstStatGive) \
    X(AstStatComprehensionItem) \
    X(AstStatMatch) \
    X(AstTypeReference) \
    X(AstTypeTable) \
    X(AstTypeFunction) \
    X(AstTypeTypeof) \
    X(AstTypeOptional) \
    X(AstTypeUnion) \
    X(AstTypeIntersection) \
    X(AstTypeNegation) \
    X(AstTypeSingletonBool) \
    X(AstTypeSingletonString) \
    X(AstTypeGroup) \
    X(AstTypeError) \
    X(AstTypePackExplicit) \
    X(AstTypePackVariadic) \
    X(AstTypePackGeneric)

template<typename List>
struct DropFirstKind;

template<typename First, typename... Rest>
struct DropFirstKind<NodeKinds<First, Rest...>>
{
    using Type = NodeKinds<Rest...>;
};

#define LUWU_NODE_KIND_TYPE(Class) , Class

// Every AST node class
using AllNodeKinds = DropFirstKind<NodeKinds<void LUWU_AST_NODE_KINDS(LUWU_NODE_KIND_TYPE)>>::Type;

#undef LUWU_NODE_KIND_TYPE

// The node kinds of type annotations and type packs. `AstVisitor` doesn't walk into them unless a visitor asks, and code
// in them (`typeof(f())`) never runs. A fact sees them only if it sets `kSeesTypes`; generic parameters aren't types.
using TypeNodeKinds = NodeKinds<
    AstTypeReference,
    AstTypeTable,
    AstTypeFunction,
    AstTypeTypeof,
    AstTypeOptional,
    AstTypeUnion,
    AstTypeIntersection,
    AstTypeNegation,
    AstTypeSingletonBool,
    AstTypeSingletonString,
    AstTypeGroup,
    AstTypeError,
    AstTypePackExplicit,
    AstTypePackVariadic,
    AstTypePackGeneric>;

// Every node kind but types, functions, classes, type functions and globals: the kinds most facts ignore or take a few
// handled kinds out of with `Without`. A new node kind doesn't go in this list without checking every fact that uses it.
using OrdinaryNodeKinds = NodeKinds<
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
    AstStatDeclareClass,
    AstStatGive,
    AstStatComprehensionItem,
    AstStatMatch,
    AstStatOkAssign,
    AstStatError>;

// Joins node kind lists: `Concat<A, B>` lists the kinds of both
template<typename... Lists>
struct ConcatKinds;

template<>
struct ConcatKinds<>
{
    using Type = NodeKinds<>;
};

template<typename... A>
struct ConcatKinds<NodeKinds<A...>>
{
    using Type = NodeKinds<A...>;
};

template<typename... A, typename... B, typename... Rest>
struct ConcatKinds<NodeKinds<A...>, NodeKinds<B...>, Rest...>
{
    using Type = typename ConcatKinds<NodeKinds<A..., B...>, Rest...>::Type;
};

template<typename... Lists>
using Concat = typename ConcatKinds<Lists...>::Type;

// Whether the list has the kind `T`
template<typename T, typename List>
struct ContainsKind;

template<typename T, typename... Kinds>
struct ContainsKind<T, NodeKinds<Kinds...>> : std::bool_constant<(std::is_same_v<T, Kinds> || ...)>
{
};

// Whether no kind is in both lists
template<typename A, typename B>
struct DisjointKinds;

template<typename... A, typename B>
struct DisjointKinds<NodeKinds<A...>, B> : std::bool_constant<(!ContainsKind<A, B>::value && ...)>
{
};

// `List` without `Removed...`: `Without<SomeIgnores, AstExprLocal>` for a fact that handles locals and ignores the rest of
// a shared list. Build ignore lists from explicit lists like that, never from every node kind, so a new kind still falls
// back in every fact until someone classifies it.
template<typename List, typename... Removed>
struct WithoutKinds;

template<typename... Removed>
struct WithoutKinds<NodeKinds<>, Removed...>
{
    using Type = NodeKinds<>;
};

template<typename First, typename... Rest, typename... Removed>
struct WithoutKinds<NodeKinds<First, Rest...>, Removed...>
{
    using Tail = typename WithoutKinds<NodeKinds<Rest...>, Removed...>::Type;
    using Type = std::conditional_t<(std::is_same_v<First, Removed> || ...), Tail, Concat<NodeKinds<First>, Tail>>;
};

template<typename List, typename... Removed>
using Without = typename WithoutKinds<List, Removed...>::Type;

// The name of a node's class, for messages about the walk
const char* nodeKindName(int classIndex);

// Whether each node class is an expression, by class index: a check without `asExpr`'s virtual call
const std::vector<bool>& expressionNodeKinds();

// Whether `parent` writes its child `node`: a target of `a, b = ...` or `x += v`, or the name of `function x() end`
bool isWriteTarget(AstNode* parent, AstNode* node);

// One node in walk order. Nodes are numbered in pre-order, so a subtree is the range of numbers [number, exit).
struct WalkedNode
{
    AstNode* node;
    // The number of the first node after this node's subtree
    uint32_t exit;
    // The number of the node's parent, or kNoNode for the root
    uint32_t parent;
    // Whether the node is a type annotation or inside one: code there never runs
    bool inType;
};

constexpr uint32_t kNoNode = ~0u;

// What a replay's `enter` says to do with a node (NodeIndex::replay)
enum class ReplayStep : uint8_t
{
    // Go into the node's children, then call `exit`
    Descend,
    // Skip the node's children and call `exit` right away
    Leaf,
    // Skip the node and its children without calling `exit`
    Skip,
};

// The walk's numbering, kept after the walk so facts and codegen can ask about ranges
class NodeIndex
{
public:
    // An index that stamps nodes writes each node's number into `AstNode::walkNumber`, so `numberOf` needs no hash map.
    // Only the compiler's module index stamps: an index of part of the module would overwrite the module's numbers.
    explicit NodeIndex(bool stampsNodes = false)
        : stampsNodes(stampsNodes)
        , readsStamps(stampsNodes)
    {
    }

    const std::vector<WalkedNode>& nodes() const
    {
        return walked;
    }

    // The node's number, or kNoNode if the walk didn't reach it
    LUAU_FORCEINLINE uint32_t numberOf(AstNode* node) const
    {
        if (LUAU_UNLIKELY(!readsStamps))
            return hashedNumberOf(node);

        uint32_t number = node->walkNumber;
        return number < walkedCount && walked[number].node == node ? number : kNoNode;
    }

    // Whether any node of class `classIndex` has a number in [begin, end)
    bool any(int classIndex, uint32_t begin, uint32_t end) const;

    template<typename T>
    bool any(uint32_t begin, uint32_t end) const
    {
        return any(T::ClassIndex(), begin, end);
    }

    // Whether `inner` is `outer` or inside its subtree
    bool contains(AstNode* outer, AstNode* inner) const;

    // Calls `f` with each node of class `T` in `node`'s subtree, `node` included, in walk order, leaving out code in
    // type annotations. A node this index doesn't have, like one the compiler synthesized, is walked on its own.
    template<typename T, typename F>
    void forEachIn(AstNode* node, F&& f) const
    {
        uint32_t number = numberOf(node);
        if (number == kNoNode)
        {
            for (AstNode* found : unnumberedNodesOfKindIn(node, T::ClassIndex()))
                f(static_cast<T*>(found));
            return;
        }

        KindNumbers numbersOfKind = numbersOf(T::ClassIndex());
        uint32_t exit = walked[number].exit;
        for (const uint32_t* it = std::lower_bound(numbersOfKind.begin, numbersOfKind.end, number); it != numbersOfKind.end && *it < exit; ++it)
        {
            if (walked[*it].inType)
                continue;

            spendCompileBudget(budget, walked[*it].node->location);
            f(static_cast<T*>(walked[*it].node));
        }
    }

    // Calls `f(node, isWriteTarget)` for each node in `root`'s subtree in walk order, `root` included, leaving out code in
    // type annotations. When `f` returns false, its node's children are skipped. `isWriteTarget` says whether the
    // node's parent writes it, and is false for `root`. A node this index doesn't have is walked on its own.
    template<typename F>
    void forEachNodeIn(AstNode* root, F&& f) const
    {
        uint32_t number = numberOf(root);
        if (number == kNoNode)
        {
            NodeIndex subtree;
            subtree.budget = budget;
            subtree.numberSubtree(root);
            subtree.forEachNodeIn(root, f);
            return;
        }

        uint32_t end = walked[number].exit;
        for (uint32_t i = number; i < end;)
        {
            const WalkedNode& current = walked[i];
            if (current.inType)
            {
                i = current.exit;
                continue;
            }

            spendCompileBudget(budget, current.node->location);

            bool target = i != number && isWriteTarget(walked[current.parent].node, current.node);
            i = f(current.node, target) ? i + 1 : current.exit;
        }
    }

    // Calls `visitor.enter(index, number, parent)` and `visitor.exit(index, number, parent)` for each node in `root`'s
    // subtree, `root` included, in walk order, leaving out code in type annotations. `enter` returns a ReplayStep.
    // `parent` is nullptr for `root`. The numbering stands in for the tree, so nothing is walked. An analysis that has
    // to skip code, like dead branches or nested functions, replays instead of being a fact. A node this index doesn't
    // have is numbered on its own first, and `index` is then that numbering.
    template<typename V>
    void replay(AstNode* root, V& visitor) const
    {
        uint32_t number = numberOf(root);
        if (number == kNoNode)
        {
            NodeIndex subtree;
            subtree.budget = budget;
            subtree.numberSubtree(root);
            subtree.replay(root, visitor);
            return;
        }

        // The innermost node that was entered and not left yet, which is the parent of the next node entered. The nodes
        // around it are its ancestors up to `root`.
        uint32_t open = kNoNode;
        uint32_t end = walked[number].exit;

        auto leave = [&]()
        {
            uint32_t leaving = open;
            open = leaving == number ? kNoNode : walked[leaving].parent;
            visitor.exit(*this, leaving, open == kNoNode ? nullptr : walked[open].node);
        };

        for (uint32_t i = number; i < end;)
        {
            while (open != kNoNode && walked[open].exit <= i)
                leave();

            const WalkedNode& current = walked[i];
            if (current.inType)
            {
                i = current.exit;
                continue;
            }

            spendCompileBudget(budget, current.node->location);

            AstNode* parent = open == kNoNode ? nullptr : walked[open].node;
            switch (visitor.enter(*this, i, parent))
            {
            case ReplayStep::Descend:
                open = i;
                i++;
                break;
            case ReplayStep::Leaf:
                visitor.exit(*this, i, parent);
                i = current.exit;
                break;
            case ReplayStep::Skip:
                i = current.exit;
                break;
            }
        }

        while (open != kNoNode)
            leave();
    }

    // The first child of node `number` that isn't a type annotation, or the node's exit when it has none. With
    // nextChild, this lists a node's children in walk order: the order its `visit` reaches them in.
    uint32_t firstChild(uint32_t number) const
    {
        return skipTypes(number + 1, walked[number].exit);
    }

    // The child after `child` of node `parent`, or the parent's exit after the last one
    uint32_t nextChild(uint32_t parent, uint32_t child) const
    {
        return skipTypes(walked[child].exit, walked[parent].exit);
    }

    AstNode* nodeAt(uint32_t number) const
    {
        return walked[number].node;
    }

    // Numbers `root`'s subtree into this empty index without running any fact
    void numberSubtree(AstNode* root);

    // Used by the walk
    uint32_t add(AstNode* node, uint32_t parent, bool inType);
    void close(uint32_t number);
    void clear();

    // Every node a walk numbers, a replay enters or a forEachIn or forEachNodeIn reaches spends a unit of it, and the indexes made from this one share it
    CompileBudget* budget = nullptr;

private:
    std::vector<WalkedNode> walked;
    // `walked`'s size, which `numberOf` reads often
    uint32_t walkedCount = 0;
    bool stampsNodes;
    // Whether `numberOf` reads the nodes' stamps: the index stamps nodes and every number fits in a stamp
    bool readsStamps;

    // The numbers of the nodes of one class, ascending
    struct KindNumbers
    {
        const uint32_t* begin;
        const uint32_t* end;
    };

    KindNumbers numbersOf(int classIndex) const;

    uint32_t skipTypes(uint32_t child, uint32_t end) const
    {
        while (child < end && walked[child].inType)
            child = walked[child].exit;
        return child;
    }

    // `numberOf` for an index that can't read stamps
    uint32_t hashedNumberOf(AstNode* node) const;

    // Builds `numbers` and the kind lists the first time a query needs them, so a walk nobody queries only fills `walked`
    void buildLookups() const;

    // forEachIn for a node outside the index: walks it into an index of its own
    static std::vector<AstNode*> unnumberedNodesOfKindIn(AstNode* node, int classIndex);

    mutable bool lookupsBuilt = false;
    mutable DenseHashMap<AstNode*, uint32_t> numbers{nullptr};
    // Every number, grouped by the node's class and ascending in each group. A class's group starts at
    // kindStarts[classIndex] and ends where the next class's starts.
    mutable std::vector<uint32_t> byKind;
    mutable std::vector<uint32_t> kindStarts;
};

// Goes through a node's children in walk order. An analysis that names a child by its field asks for it with `take`,
// which costs nothing when the children come in the order the analysis expects them.
class ChildCursor
{
public:
    ChildCursor(const NodeIndex& index, uint32_t parent)
        : index(index)
        , parent(parent)
        , end(index.nodes()[parent].exit)
        , current(index.firstChild(parent))
    {
    }

    // The number of `child`, which should be the next child
    LUAU_FORCEINLINE uint32_t take(AstNode* child)
    {
        uint32_t number = current;
        if (LUAU_UNLIKELY(number >= end || index.nodeAt(number) != child))
            number = find(child);

        current = index.nextChild(parent, number);
        return number;
    }

private:
    LUAU_NOINLINE uint32_t find(AstNode* child) const
    {
        uint32_t number = index.numberOf(child);
        LUAU_ASSERT(number != kNoNode);
        return number;
    }

    const NodeIndex& index;
    uint32_t parent;
    uint32_t end;
    uint32_t current;
};

// A map from nodes to the values a compiler pass gives them. A node the index numbered is found by its number, with no
// hashing. Other nodes, like the ones the compiler synthesizes, go in a hash map. The index must be complete before the
// first insert, since a node numbered later wouldn't be found.
template<typename Key, typename Value>
class NodeMap
{
public:
    explicit NodeMap(const NodeIndex& index)
        : index(&index)
    {
    }

    Value* find(Key* key)
    {
        return const_cast<Value*>(static_cast<const NodeMap*>(this)->find(key));
    }

    const Value* find(Key* key) const
    {
        uint32_t number = index->numberOf(key);
        if (number == kNoNode)
            return others.find(key);

        if (number >= slots.size() || slots[number] == kNoSlot)
            return nullptr;

        return &values[slots[number]];
    }

    // Finds `key`, which has the number `number` in `from`. An analysis that knows a node's number saves looking it up.
    const Value* findNumbered(const NodeIndex& from, uint32_t number, Key* key) const
    {
        if (LUAU_UNLIKELY(&from != index))
            return find(key);

        if (number >= slots.size() || slots[number] == kNoSlot)
            return nullptr;

        return &values[slots[number]];
    }

    Value* findNumbered(const NodeIndex& from, uint32_t number, Key* key)
    {
        return const_cast<Value*>(static_cast<const NodeMap*>(this)->findNumbered(from, number, key));
    }

    // operator[] for a key that has the number `number` in `from`
    Value& atNumbered(const NodeIndex& from, uint32_t number, Key* key)
    {
        return LUAU_LIKELY(&from == index) ? atNumber(number) : (*this)[key];
    }

    bool contains(Key* key) const
    {
        return find(key) != nullptr;
    }

    Value& operator[](Key* key)
    {
        uint32_t number = index->numberOf(key);
        return number == kNoNode ? others[key] : atNumber(number);
    }

    bool empty() const
    {
        return values.empty() && others.empty();
    }

private:
    static constexpr uint32_t kNoSlot = ~0u;

    Value& atNumber(uint32_t number)
    {
        if (slots.size() != index->nodes().size())
        {
            LUAU_ASSERT(slots.empty());
            slots.resize(index->nodes().size(), kNoSlot);
        }

        uint32_t& slot = slots[number];
        if (slot == kNoSlot)
        {
            slot = uint32_t(values.size());
            values.emplace_back();
        }

        return values[slot];
    }

    const NodeIndex* index;
    // Where each numbered node's value is in `values`, by number
    std::vector<uint32_t> slots;
    std::vector<Value> values;
    DenseHashMap<Key*, Value> others{nullptr};
};

// What a handler can ask about the node it was called for
class WalkContext
{
public:
    explicit WalkContext(const NodeIndex& index)
        : index(index)
    {
    }

    AstNode* node() const
    {
        return current;
    }

    uint32_t number() const
    {
        return currentNumber;
    }

    // The node's parent, nullptr for the root
    AstNode* parent() const
    {
        return currentParent;
    }

    // The innermost function the node is in, the node itself excluded: nullptr outside every function
    AstExprFunction* function() const
    {
        return functions.empty() ? nullptr : functions.back();
    }

    // Whether the node is a type annotation or inside one
    bool inType() const
    {
        return typeDepth > 0;
    }

    // Whether the parent statement writes the node: a target of `a, b = ...` or `x += v`, or the name of
    // `function x() end`. Reads in a target (`t` in `t.x = 1`) aren't targets themselves.
    bool isWriteTarget() const;

    const NodeIndex& index;

private:
    template<typename... Facts>
    friend class FactsWalk;

    AstNode* current = nullptr;
    AstNode* currentParent = nullptr;
    uint32_t currentNumber = kNoNode;
    std::vector<AstExprFunction*> functions;
    size_t typeDepth = 0;
};

// Counts the nodes no fact said anything about, per fact and node kind, with the first one's location. A count above
// zero means a fact meets a node kind it doesn't classify and treats it conservatively. The `CompilerFacts` tests require
// zero over the conformance suite.
struct FactsFallback
{
    const char* fact;
    int classIndex;
    Location location;
    size_t count;
};

std::vector<FactsFallback> getFactsFallbacks();
void clearFactsFallbacks();
void recordFactsFallback(const char* fact, AstNode* node);

// Compilation fails under MSVC when this namespace shares the name of `Luau::detail` in DenseHash.h.
namespace factsdetail
{

enum class Classified : uint8_t
{
    Unknown,
    Ignored,
    Handled,
};

template<typename Fact, typename = void>
struct SeesTypes : std::false_type
{
};

template<typename Fact>
struct SeesTypes<Fact, std::void_t<decltype(Fact::kSeesTypes)>> : std::integral_constant<bool, Fact::kSeesTypes>
{
};

// Whether each node class is a type annotation or type pack, by class index
const std::vector<bool>& typeNodeKinds();

template<typename Fact, typename T, typename = void>
struct HasEnter : std::false_type
{
};

template<typename Fact, typename T>
struct HasEnter<Fact, T, std::void_t<decltype(std::declval<Fact&>().enter(std::declval<T*>(), std::declval<WalkContext&>()))>> : std::true_type
{
};

template<typename Fact, typename T, typename = void>
struct HasExit : std::false_type
{
};

template<typename Fact, typename T>
struct HasExit<Fact, T, std::void_t<decltype(std::declval<Fact&>().exit(std::declval<T*>(), std::declval<WalkContext&>()))>> : std::true_type
{
};

// Each fact's handlers by node class, built once
template<typename Fact>
struct FactTable
{
    // Takes the fact as `void*` so one walk's table can hold the handlers of facts of every type
    using Handler = void (*)(void*, AstNode*, WalkContext&);

    std::vector<Classified> classified;
    std::vector<Handler> enter;
    std::vector<Handler> exit;

    static const FactTable& get()
    {
        static const FactTable table = build();
        return table;
    }

private:
    template<typename T>
    static void enterThunk(void* fact, AstNode* node, WalkContext& context)
    {
        static_cast<Fact*>(fact)->enter(static_cast<T*>(node), context);
    }

    template<typename T>
    static void exitThunk(void* fact, AstNode* node, WalkContext& context)
    {
        static_cast<Fact*>(fact)->exit(static_cast<T*>(node), context);
    }

    template<typename T>
    void handle()
    {
        static_assert(HasEnter<Fact, T>::value || HasExit<Fact, T>::value, "a fact handles a node kind with neither enter nor exit");

        int index = T::ClassIndex();
        LUAU_ASSERT(classified[index] == Classified::Unknown);
        classified[index] = Classified::Handled;

        if constexpr (HasEnter<Fact, T>::value)
            enter[index] = &enterThunk<T>;
        if constexpr (HasExit<Fact, T>::value)
            exit[index] = &exitThunk<T>;
    }

    template<typename T>
    void ignore()
    {
        int index = T::ClassIndex();
        LUAU_ASSERT(classified[index] == Classified::Unknown);
        classified[index] = Classified::Ignored;
    }

    template<typename... T>
    void handleAll(NodeKinds<T...>)
    {
        (handle<T>(), ...);
    }

    template<typename... T>
    void ignoreAll(NodeKinds<T...>)
    {
        (ignore<T>(), ...);
    }

    static FactTable build()
    {
        static_assert(DisjointKinds<typename Fact::Handles, typename Fact::Ignores>::value, "a fact both handles and ignores a node kind");

        FactTable table;
        size_t size = size_t(gAstRttiIndex) + 1;
        table.classified.resize(size, Classified::Unknown);
        table.enter.resize(size, nullptr);
        table.exit.resize(size, nullptr);
        table.handleAll(typename Fact::Handles{});
        table.ignoreAll(typename Fact::Ignores{});
        return table;
    }
};

// Turns a node into its children: `visit` returns true for the node itself and records each child
struct ChildCollector : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the clauses a pattern makes are compiled like any
    // other, and the locals they bind are tracked like any other
    bool visitsPatternClauses() const override
    {
        return true;
    }

    AstNode* parent = nullptr;
    std::vector<AstNode*> children;
    // Leaves out type annotations when set: no fact in the walk looks at them
    const std::vector<bool>* skippedKinds = nullptr;

    bool collect(AstNode* node)
    {
        if (node == parent)
            return true;

        bool skipped = skippedKinds && (*skippedKinds)[node->classIndex];
        if (!skipped)
            children.push_back(node);
        return false;
    }

    // The walk numbers an attribute but not its arguments: they're data, not code (AstVisitor::visit(AstAttr*))
    bool collect(AstAttr* node)
    {
        return node == parent ? false : collect(static_cast<AstNode*>(node));
    }

    bool visit(AstNode* node) override
    {
        return collect(node);
    }

    // Each node kind goes straight to `collect`, instead of through AstVisitor's chain of virtual calls to its base classes
#define LUWU_COLLECT_NODE_KIND(Class) \
    bool visit(Class* node) override \
    { \
        return collect(node); \
    }
    LUWU_AST_NODE_KINDS(LUWU_COLLECT_NODE_KIND)
#undef LUWU_COLLECT_NODE_KIND
};

// One handler a fact registered for a node kind
struct Handler
{
    void* fact;
    void (*call)(void* fact, AstNode* node, WalkContext& context);
    // Whether it runs for code in type annotations
    bool seesTypes;
};

template<typename Fact>
void fallbackEnter(void* fact, AstNode* node, WalkContext& context)
{
    recordFactsFallback(Fact::kName, node);
    static_cast<Fact*>(fact)->fallback(node, context, true);
}

template<typename Fact>
void fallbackExit(void* fact, AstNode* node, WalkContext& context)
{
    static_cast<Fact*>(fact)->fallback(node, context, false);
}

} // namespace factsdetail

// Whether `Fact` says whether it handles or ignores every node kind
template<typename Fact>
bool classifiesEveryNodeKind(std::vector<const char*>* missing = nullptr)
{
    const factsdetail::FactTable<Fact>& table = factsdetail::FactTable<Fact>::get();
    bool every = true;
    for (int index = 1; index <= gAstRttiIndex; ++index)
    {
        bool reaches = factsdetail::SeesTypes<Fact>::value || !factsdetail::typeNodeKinds()[index];
        if (!reaches || table.classified[index] != factsdetail::Classified::Unknown)
            continue;

        every = false;
        if (missing)
            missing->push_back(nodeKindName(index));
    }
    return every;
}

// Every fact, for the tests that check each one classifies every node kind
struct RegisteredFact
{
    const char* name;
    bool (*classifiesEveryNodeKind)(std::vector<const char*>* missing);
};

const std::vector<RegisteredFact>& registeredFacts();
bool registerFact(const RegisteredFact& fact);

// Put this after a fact's definition, at namespace scope
#define LUWU_REGISTER_FACT(Fact) LUWU_REGISTER_FACT_AS(Fact, Fact)

// For a fact nested in a class: `LUWU_REGISTER_FACT_AS(CallSites, Compiler::CallSites)`
#define LUWU_REGISTER_FACT_AS(Id, Fact) \
    static const bool registered##Id = ::Luau::Compile::registerFact({Fact::kName, &::Luau::Compile::classifiesEveryNodeKind<Fact>})

// The handlers of every fact in a walk, by node kind. A node kind only runs the handlers of the facts that handle it, so
// a node no fact cares about costs no fact code. A kind a fact doesn't classify runs that fact's fallback.
class DispatchTable
{
public:
    // The handlers of one node kind, in the order their facts were added
    struct Handlers
    {
        const factsdetail::Handler* begin;
        const factsdetail::Handler* end;
    };

    template<typename Fact>
    void add(Fact& fact)
    {
        const factsdetail::FactTable<Fact>& table = factsdetail::FactTable<Fact>::get();
        bool factSeesTypes = factsdetail::SeesTypes<Fact>::value;
        seesTypes |= factSeesTypes;

        for (int index = 1; index <= gAstRttiIndex; ++index)
        {
            switch (table.classified[index])
            {
            case factsdetail::Classified::Handled:
                if (table.enter[index])
                    added.push_back({enterEvent(index), {&fact, table.enter[index], factSeesTypes}});
                if (table.exit[index])
                    added.push_back({exitEvent(index), {&fact, table.exit[index], factSeesTypes}});
                break;
            case factsdetail::Classified::Ignored:
                break;
            case factsdetail::Classified::Unknown:
                added.push_back({enterEvent(index), {&fact, &factsdetail::fallbackEnter<Fact>, factSeesTypes}});
                added.push_back({exitEvent(index), {&fact, &factsdetail::fallbackExit<Fact>, factSeesTypes}});
                break;
            }
        }
    }

    // Groups the added handlers by node kind. Call it after the last `add` and before the walk. Every module builds this
    // table, so the groups share one array instead of allocating a list per node kind.
    void finish();

    Handlers enterHandlers(int classIndex) const
    {
        return handlersOf(enterEvent(classIndex));
    }

    Handlers exitHandlers(int classIndex) const
    {
        return handlersOf(exitEvent(classIndex));
    }

    // Whether any fact looks at type annotations; when none does, the walk doesn't enter them
    bool seesTypes = false;

private:
    struct Added
    {
        size_t event;
        factsdetail::Handler handler;
    };

    // Entering and leaving a node kind are separate events, numbered next to each other
    static size_t enterEvent(int classIndex)
    {
        return size_t(classIndex) * 2;
    }

    static size_t exitEvent(int classIndex)
    {
        return size_t(classIndex) * 2 + 1;
    }

    Handlers handlersOf(size_t event) const
    {
        return {handlers.data() + starts[event], handlers.data() + starts[event + 1]};
    }

    std::vector<Added> added;
    std::vector<factsdetail::Handler> handlers;
    // An event's handlers start at starts[event] and end where the next event's start
    std::vector<uint32_t> starts;
};

// A fact whose type the code running the walk doesn't know, so facts defined in several files can share one walk. It adds
// its handlers to the walk's table once and costs nothing per node.
class ErasedFact
{
public:
    virtual ~ErasedFact() = default;
    virtual void addTo(DispatchTable& table) = 0;
};

template<typename Fact>
class ErasedFactOf : public ErasedFact
{
public:
    template<typename... Args>
    explicit ErasedFactOf(Args&&... args)
        : fact(std::forward<Args>(args)...)
    {
    }

    void addTo(DispatchTable& table) override
    {
        table.add(fact);
    }

    Fact fact;
};

// Facts from several files, walked together
struct ErasedFacts
{
    std::vector<std::unique_ptr<ErasedFact>> facts;
};

namespace factsdetail
{

template<typename Fact>
void addToTable(DispatchTable& table, Fact& fact)
{
    table.add(fact);
}

inline void addToTable(DispatchTable& table, ErasedFacts& erased)
{
    for (const std::unique_ptr<ErasedFact>& fact : erased.facts)
        fact->addTo(table);
}

} // namespace factsdetail

// Walks a tree once and calls the facts' handlers for the node kinds they handle. Children come from each node's `visit`,
// so the walk reaches what `AstVisitor` reaches; type annotations only when a fact looks at them. It's iterative, so no
// tree is too deep for it.
template<typename... Facts>
class FactsWalk
{
public:
    FactsWalk(NodeIndex& index, Facts&... facts)
        : index(index)
        , context(index)
        , typeKinds(factsdetail::typeNodeKinds())
    {
        (factsdetail::addToTable(table, facts), ...);
        table.finish();
    }

    void run(AstNode* root)
    {
        struct Pending
        {
            AstNode* node;
            AstNode* parentNode;
            uint32_t parent;
            // The node's number once its subtree is done; kNoNode while it still has to be entered
            uint32_t number;
        };

        std::vector<Pending> pending;
        pending.push_back({root, nullptr, kNoNode, kNoNode});

        factsdetail::ChildCollector collector;
        if (!table.seesTypes)
            collector.skippedKinds = &typeKinds;

        while (!pending.empty())
        {
            Pending item = pending.back();
            pending.pop_back();

            context.currentParent = item.parentNode;

            if (item.number != kNoNode)
            {
                leave(item.node, item.number);
                continue;
            }

            spendCompileBudget(index.budget, item.node->location);

            bool inType = context.typeDepth > 0 || typeKinds[item.node->classIndex];
            uint32_t number = index.add(item.node, item.parent, inType);
            enter(item.node, number);
            pending.push_back({item.node, item.parentNode, item.parent, number});

            collector.parent = item.node;
            collector.children.clear();
            item.node->visit(&collector);

            for (size_t i = collector.children.size(); i > 0; --i)
                pending.push_back({collector.children[i - 1], item.node, number, kNoNode});
        }
    }

private:
    void call(DispatchTable::Handlers handlers, AstNode* node)
    {
        for (const factsdetail::Handler* handler = handlers.begin; handler != handlers.end; ++handler)
        {
            if (handler->seesTypes || !context.inType())
                handler->call(handler->fact, node, context);
        }
    }

    void enter(AstNode* node, uint32_t number)
    {
        if (typeKinds[node->classIndex])
            context.typeDepth++;

        context.current = node;
        context.currentNumber = number;
        call(table.enterHandlers(node->classIndex), node);

        if (AstExprFunction* function = node->as<AstExprFunction>())
            context.functions.push_back(function);
    }

    void leave(AstNode* node, uint32_t number)
    {
        if (node->is<AstExprFunction>())
        {
            LUAU_ASSERT(!context.functions.empty() && context.functions.back() == node);
            context.functions.pop_back();
        }

        index.close(number);
        context.current = node;
        context.currentNumber = number;
        call(table.exitHandlers(node->classIndex), node);

        if (typeKinds[node->classIndex])
            context.typeDepth--;
    }

    NodeIndex& index;
    DispatchTable table;
    WalkContext context;
    const std::vector<bool>& typeKinds;
};

} // namespace Compile
} // namespace Luau
