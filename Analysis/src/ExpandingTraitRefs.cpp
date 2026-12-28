// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/ExpandingTraitRefs.h"

#include "Luau/DenseHash.h"

#include <algorithm>
#include <optional>

namespace Luau
{

// Luwu Traits (rfcs/classes/traits.md): instantiating a generic trait also instantiates the traits it needs and passes
// them type arguments. In `trait T<X> needs U<T<{X}>>`, the type `T<X>` needs `T<{X}>`. That type needs `T<{{X}}>`, and
// the chain never ends.
//
// The graph has a node for each type parameter of the block's generic classes, traits, and type aliases. A reference
// `R<a>` written in an entry (or an alias) of `D` adds an edge from each parameter of `D` in `a` to the parameter of `R`
// that `a` fills. The edge grows the type when `a` is more than the parameter itself (`{X}`, `Box<X>`, `X?`). The types
// are endless exactly when a cycle has a growing edge. A class's members don't count: they are instantiated when read.
namespace
{

struct Declaration
{
    // the class or trait, null for a type alias
    AstStatClass* owner = nullptr;
    // type parameters, then type pack parameters
    std::vector<AstName> params;
    // the graph node of the first parameter
    size_t firstNode = 0;
};

struct Edge
{
    size_t from = 0;
    size_t to = 0;
    bool grows = false;
    // the entry that wrote the reference, null for one in a type alias
    const AstClassTraitRef* ref = nullptr;
    size_t declaration = 0;
    AstName param;
};

// the parameters of one declaration that a type mentions
struct ParameterFinder : AstVisitor
{
    const std::vector<AstName>& params;
    std::vector<size_t> found;

    explicit ParameterFinder(const std::vector<AstName>& params)
        : params(params)
    {
    }

    void add(AstName name)
    {
        auto it = std::find(params.begin(), params.end(), name);
        if (it != params.end())
            found.push_back(it - params.begin());
    }

    bool visit(AstType*) override
    {
        return true;
    }

    bool visit(AstTypePack*) override
    {
        return true;
    }

    bool visit(AstTypeReference* node) override
    {
        if (!node->prefix)
            add(node->name);

        return true;
    }

    bool visit(AstTypePackGeneric* node) override
    {
        add(node->genericName);
        return true;
    }
};

// whether `argument` is the parameter `param` and nothing more
bool isParameterItself(const AstTypeOrPack& argument, AstName param)
{
    if (argument.typePack)
    {
        const AstTypePackGeneric* pack = argument.typePack->as<AstTypePackGeneric>();
        return pack && pack->genericName == param;
    }

    AstType* type = argument.type;
    while (AstTypeGroup* group = type->as<AstTypeGroup>())
        type = group->type;

    const AstTypeReference* reference = type->as<AstTypeReference>();
    return reference && !reference->prefix && !reference->hasParameterList && reference->name == param;
}

struct Graph
{
    std::vector<Declaration> declarations;
    DenseHashMap<AstName, size_t> declarationOf{AstName{}};
    std::vector<Edge> edges;
    size_t nodes = 0;

    void declare(AstName name, AstStatClass* owner, const AstArray<AstGenericType*>& generics, const AstArray<AstGenericTypePack*>& packs)
    {
        Declaration declaration{owner, {}, nodes};
        for (const AstGenericType* generic : generics)
            declaration.params.push_back(generic->name);
        for (const AstGenericTypePack* pack : packs)
            declaration.params.push_back(pack->name);

        if (declaration.params.empty() || declarationOf.contains(name))
            return;

        nodes += declaration.params.size();
        declarationOf[name] = declarations.size();
        declarations.push_back(std::move(declaration));
    }

    // the edges of a reference to `name` with `arguments`, written in the declaration at index `from`
    void addReference(size_t from, const AstClassTraitRef* ref, AstName name, const AstArray<AstTypeOrPack>& arguments)
    {
        const Declaration& source = declarations[from];

        // a generic of the declaration shadows a block name
        bool isOwnGeneric = std::find(source.params.begin(), source.params.end(), name) != source.params.end();
        const size_t* target = declarationOf.find(name);
        if (isOwnGeneric || !target)
            return;

        const Declaration& referenced = declarations[*target];
        for (size_t i = 0; i < arguments.size && i < referenced.params.size(); ++i)
        {
            const AstTypeOrPack& argument = arguments.data[i];
            ParameterFinder finder{source.params};
            if (argument.type)
                argument.type->visit(&finder);
            else if (argument.typePack)
                argument.typePack->visit(&finder);

            for (size_t param : finder.found)
            {
                bool grows = !isParameterItself(argument, source.params[param]);
                edges.push_back({source.firstNode + param, referenced.firstNode + i, grows, ref, from, source.params[param]});
            }
        }
    }
};

// adds the edges of every reference in a type written in the declaration at index `from`
struct ReferenceFinder : AstVisitor
{
    Graph& graph;
    size_t from;
    const AstClassTraitRef* ref;

    ReferenceFinder(Graph& graph, size_t from, const AstClassTraitRef* ref)
        : graph(graph)
        , from(from)
        , ref(ref)
    {
    }

    bool visit(AstType*) override
    {
        return true;
    }

    bool visit(AstTypePack*) override
    {
        return true;
    }

    bool visit(AstTypeReference* node) override
    {
        if (!node->prefix)
            graph.addReference(from, ref, node->name, node->parameters);

        return true;
    }
};

// the strongly connected component of each node, by Tarjan's algorithm without recursion
std::vector<size_t> components(size_t nodes, const std::vector<Edge>& edges)
{
    std::vector<std::vector<size_t>> successors(nodes);
    for (const Edge& edge : edges)
        successors[edge.from].push_back(edge.to);

    constexpr size_t kNone = ~size_t(0);
    std::vector<size_t> index(nodes, kNone);
    std::vector<size_t> lowLink(nodes, 0);
    std::vector<size_t> component(nodes, kNone);
    std::vector<size_t> stack;
    // a node and how many of its successors have been walked
    std::vector<std::pair<size_t, size_t>> frames;
    size_t nextIndex = 0;
    size_t nextComponent = 0;

    auto enter = [&](size_t node)
    {
        index[node] = lowLink[node] = nextIndex++;
        stack.push_back(node);
        frames.emplace_back(node, 0);
    };

    for (size_t root = 0; root < nodes; ++root)
    {
        if (index[root] != kNone)
            continue;

        enter(root);
        while (!frames.empty())
        {
            const size_t node = frames.back().first;
            const size_t next = frames.back().second;
            if (next < successors[node].size())
            {
                ++frames.back().second;
                const size_t successor = successors[node][next];
                if (index[successor] == kNone)
                    enter(successor);
                else if (component[successor] == kNone)
                    lowLink[node] = std::min(lowLink[node], index[successor]);
                continue;
            }

            frames.pop_back();
            if (!frames.empty())
                lowLink[frames.back().first] = std::min(lowLink[frames.back().first], lowLink[node]);

            if (lowLink[node] != index[node])
                continue;

            while (!stack.empty())
            {
                const size_t member = stack.back();
                stack.pop_back();
                component[member] = nextComponent;
                if (member == node)
                    break;
            }
            ++nextComponent;
        }
    }

    return component;
}

std::optional<AstName> localEntryName(const AstClassTraitRef& ref)
{
    if (const AstExprGlobal* global = ref.trait->as<AstExprGlobal>())
        return global->name;

    return std::nullopt;
}

} // namespace

std::vector<ExpandingTraitRef> findExpandingTraitRefs(const AstArray<AstStat*>& block)
{
    Graph graph;
    std::vector<AstStatClass*> classes;
    std::vector<AstStatTypeAlias*> aliases;

    for (AstStat* stat : block)
    {
        AstStatDeclareClass* declared = stat->as<AstStatDeclareClass>();
        if (AstStatClass* cls = declared ? declared->shape : stat->as<AstStatClass>())
        {
            classes.push_back(cls);
            graph.declare(cls->name->name, cls, cls->generics, cls->genericPacks);
        }
        else if (AstStatTypeAlias* alias = stat->as<AstStatTypeAlias>())
        {
            aliases.push_back(alias);
            graph.declare(alias->name, nullptr, alias->generics, alias->genericPacks);
        }
    }

    // without a generic class or trait, nothing can grow
    bool anyGeneric = std::any_of(
        graph.declarations.begin(),
        graph.declarations.end(),
        [](const Declaration& declaration)
        {
            return declaration.owner != nullptr;
        }
    );
    if (!anyGeneric)
        return {};

    for (AstStatClass* cls : classes)
    {
        const size_t* from = graph.declarationOf.find(cls->name->name);
        if (!from || graph.declarations[*from].owner != cls)
            continue;

        for (const AstArray<AstClassTraitRef>* refs : {&cls->implements, &cls->needs})
        {
            for (const AstClassTraitRef& ref : *refs)
            {
                if (std::optional<AstName> name = localEntryName(ref))
                    graph.addReference(*from, &ref, *name, ref.typeArguments);

                for (const AstTypeOrPack& argument : ref.typeArguments)
                {
                    ReferenceFinder finder{graph, *from, &ref};
                    if (argument.type)
                        argument.type->visit(&finder);
                }
            }
        }
    }

    for (AstStatTypeAlias* alias : aliases)
    {
        const size_t* from = graph.declarationOf.find(alias->name);
        if (!from || graph.declarations[*from].owner)
            continue;

        ReferenceFinder finder{graph, *from, nullptr};
        alias->type->visit(&finder);
    }

    const std::vector<size_t> component = components(graph.nodes, graph.edges);

    // the parameter wrapped on the first growing edge inside each component
    DenseHashMap<size_t, AstName> grown{~size_t(0)};
    for (const Edge& edge : graph.edges)
    {
        if (edge.grows && component[edge.from] == component[edge.to] && !grown.contains(component[edge.from]))
            grown[component[edge.from]] = edge.param;
    }

    std::vector<ExpandingTraitRef> result;
    DenseHashSet<const AstClassTraitRef*> reported{nullptr};
    for (const Edge& edge : graph.edges)
    {
        const AstName* param = component[edge.from] == component[edge.to] ? grown.find(component[edge.from]) : nullptr;
        if (!param || !edge.ref || reported.contains(edge.ref))
            continue;

        reported.insert(edge.ref);
        result.push_back({graph.declarations[edge.declaration].owner, edge.ref, *param});
    }

    return result;
}

} // namespace Luau
