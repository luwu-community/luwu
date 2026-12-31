// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/GlobDestructureType.h"

#include "Luau/Ast.h"
#include "Luau/GlobDestructure.h"
#include "Luau/Scope.h"
#include "Luau/Type.h"
#include "Luau/TypeUtils.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace Luau
{

namespace
{

// The error carries every name for an editor to write, up to about as many as a function has room for
constexpr size_t kMaxNames = 200;
// How deep unions, intersections, and `__index` tables are followed
constexpr int kMaxDepth = 10;

struct ValueNames
{
    std::set<std::string> names;
    // The field each position reads, for a pattern that reads positions
    std::vector<std::string> positions;
    // Has a number indexer and may have no other keys
    bool isArray = false;
    // Completes "can't be listed because", when the type has values without saying their names
    std::string unlistable;
    // What a type without names is, like `nil`
    std::string nothing;
};

struct GlobTypeReader
{
    NotNull<BuiltinTypes> builtinTypes;
    const ModuleName& moduleName;
    Location location;
    GlobForm form;
    /// What each type read as at each depth. Types that refer to each other are otherwise read exponentially often.
    std::map<std::pair<TypeId, int>, ValueNames> namesAtDepth{};

    ValueNames read(TypeId type, int depth)
    {
        type = follow(type);

        const std::pair<TypeId, int> key{type, depth};
        auto known = namesAtDepth.find(key);
        if (known != namesAtDepth.end())
            return known->second;

        ValueNames result = readType(type, depth);
        namesAtDepth.emplace(key, result);
        return result;
    }

    ValueNames readType(TypeId type, int depth)
    {
        if (depth > kMaxDepth)
            return unlistable("its type is too deeply nested");
        if (const UnionType* options = get<UnionType>(type))
            return readUnion(options, depth);
        if (const IntersectionType* parts = get<IntersectionType>(type))
            return readIntersection(parts, depth);
        if (const TableType* table = get<TableType>(type))
            return readTable(table);
        if (const MetatableType* table = get<MetatableType>(type))
            return readMetatable(table, depth);
        if (const ExternType* cls = get<ExternType>(type))
            return readExternType(cls);
        if (const PrimitiveType* primitive = get<PrimitiveType>(type))
            return readPrimitive(primitive, depth);
        if (const SingletonType* singleton = get<SingletonType>(type))
            return read(get<StringSingleton>(singleton) ? builtinTypes->stringType : builtinTypes->booleanType, depth + 1);
        if (get<FunctionType>(type))
            return nothing("a function");
        if (get<AnyType>(type))
            return unlistable("its type is 'any'");
        if (get<UnknownType>(type))
            return unlistable("its type is 'unknown'");
        return unlistable("its type isn't known");
    }

    static ValueNames unlistable(std::string reason)
    {
        ValueNames result;
        result.unlistable = std::move(reason);
        return result;
    }

    static ValueNames nothing(std::string description)
    {
        ValueNames result;
        result.nothing = std::move(description);
        return result;
    }

    static ValueNames readTable(const TableType* table)
    {
        ValueNames result;
        for (const auto& [name, prop] : table->props)
        {
            if (prop.readTy)
                result.names.insert(name);
        }
        if (!result.names.empty())
            return result;

        if (!table->indexer)
            return nothing("an empty table");

        result.isArray = isNumber(follow(table->indexer->indexType));
        if (!result.isArray)
            result.unlistable = "its type doesn't say which keys it has";
        return result;
    }

    ValueNames readMetatable(const MetatableType* type, int depth)
    {
        ValueNames result = read(type->table, depth + 1);

        const TableType* metatable = get<TableType>(follow(type->metatable));
        if (!metatable)
            return result;

        auto index = metatable->props.find("__index");
        if (index == metatable->props.end() || !index->second.readTy)
            return result;

        if (get<FunctionType>(follow(*index->second.readTy)))
        {
            if (result.names.empty())
                result.unlistable = "its '__index' is a function";
            return result;
        }

        ValueNames inherited = read(*index->second.readTy, depth + 1);
        for (const std::string& name : inherited.names)
        {
            // A metatable holds metamethods for the VM next to the names meant to be read
            bool isMetamethod = name.rfind("__", 0) == 0;
            if (!isMetamethod)
                result.names.insert(name);
        }
        if (result.names.empty() && result.unlistable.empty())
            result.unlistable = inherited.unlistable;
        return result;
    }

    // Luwu bundles: one position per value, which has no name. The methods aren't listed.
    static ValueNames readBundle(const BundleShape& shape)
    {
        if (shape.head.empty())
            return shape.rest ? unlistable("its type doesn't say how many values it has") : nothing("an empty bundle");

        ValueNames result;
        result.positions.resize(shape.head.size());
        return result;
    }

    ValueNames readExternType(const ExternType* type)
    {
        if (std::optional<BundleShape> shape = bundleShape(type))
            return readBundle(*shape);

        ValueNames result;
        for (const ExternType* cls = type; cls; cls = cls->parent ? get<ExternType>(follow(*cls->parent)) : nullptr)
        {
            for (const auto& [name, prop] : cls->props())
            {
                bool isMetamethod = name.rfind("__", 0) == 0;
                bool isReadable = prop.readTy && (!prop.isPrivate || isInsideClassDeclaration(cls, moduleName, location));
                if (!isMetamethod && isReadable)
                    result.names.insert(name);
            }
        }

        if (form != GlobForm::Fields)
            result.positions = readPositions(type);

        if (!result.names.empty())
            return result;

        bool isClassValue = type->root == builtinTypes->classType;
        return nothing(
            isClassValue ? "a class with no static members this code can read" : "a '" + type->name + "' with no members this code can read"
        );
    }

    // The positions this code can read. A pattern can't skip one, so they end at the first private one.
    std::vector<std::string> readPositions(const ExternType* type)
    {
        std::vector<std::string> positions;
        const ClassFieldUserData* data = dynamic_cast<const ClassFieldUserData*>(type->userData.get());
        if (!data || !data->positionalFields)
            return positions;

        for (const Name& name : *data->positionalFields)
        {
            const Property* prop = lookupExternTypeProp(type, name);
            bool isReadable = prop && (!prop->isPrivate || isInsideClassDeclaration(type, moduleName, location));
            if (!isReadable)
                break;
            positions.push_back(name);
        }
        return positions;
    }

    ValueNames readPrimitive(const PrimitiveType* primitive, int depth)
    {
        if (primitive->type == PrimitiveType::String && primitive->metatable)
        {
            const TableType* metatable = get<TableType>(follow(*primitive->metatable));
            auto index = metatable ? metatable->props.find("__index") : TableType::Props::const_iterator{};
            if (metatable && index != metatable->props.end() && index->second.readTy)
                return read(*index->second.readTy, depth + 1);
        }

        switch (primitive->type)
        {
        case PrimitiveType::NilType:
            return nothing("nil");
        case PrimitiveType::Boolean:
            return nothing("a boolean");
        case PrimitiveType::Number:
            return nothing("a number");
        case PrimitiveType::Integer:
            return nothing("an integer");
        case PrimitiveType::String:
            return nothing("a string");
        case PrimitiveType::Thread:
            return nothing("a thread");
        case PrimitiveType::Function:
            return nothing("a function");
        case PrimitiveType::Buffer:
            return nothing("a buffer");
        case PrimitiveType::Table:
        case PrimitiveType::NoneType:
            break;
        }
        return unlistable("its type doesn't say which keys it has");
    }

    // The names every option has. `nil` has none and isn't counted: running the pattern on `nil` raises a different error.
    ValueNames readUnion(const UnionType* options, int depth)
    {
        std::optional<ValueNames> result;
        for (TypeId option : options)
        {
            if (isNil(option))
                continue;

            ValueNames names = read(option, depth + 1);
            if (!result)
            {
                result = std::move(names);
                continue;
            }

            std::set<std::string> common;
            std::set_intersection(
                result->names.begin(), result->names.end(), names.names.begin(), names.names.end(), std::inserter(common, common.end())
            );
            result->names = std::move(common);

            size_t samePositions = 0;
            while (samePositions < std::min(result->positions.size(), names.positions.size()) &&
                   result->positions[samePositions] == names.positions[samePositions])
                samePositions++;
            result->positions.resize(samePositions);

            result->isArray = result->isArray && names.isArray;
            if (result->unlistable.empty())
                result->unlistable = names.unlistable;
            if (result->nothing != names.nothing)
                result->nothing.clear();
        }

        if (!result)
            return nothing("nil");

        bool explained = !result->names.empty() || !result->positions.empty() || result->isArray || !result->unlistable.empty() || !result->nothing.empty();
        if (!explained)
            result->unlistable = "the types it can have share no names";
        return *result;
    }

    // The names any part has
    ValueNames readIntersection(const IntersectionType* parts, int depth)
    {
        ValueNames result;
        for (TypeId part : parts)
        {
            ValueNames names = read(part, depth + 1);
            result.names.insert(names.names.begin(), names.names.end());
            if (result.positions.empty())
                result.positions = names.positions;
            result.isArray = result.isArray || names.isArray;
            if (result.unlistable.empty())
                result.unlistable = names.unlistable;
            if (result.nothing.empty())
                result.nothing = names.nothing;
        }
        return result;
    }
};

} // namespace

GlobDestructure globDestructureError(const AstExprGlobDestructure* glob, TypeId valueType, NotNull<BuiltinTypes> builtinTypes, const Module& module)
{
    GlobDestructure error;
    error.source = decodeGlobSource(glob->source.data, glob->source.size);

    GlobTypeReader reader{builtinTypes, module.name, glob->location, error.source.form};
    ValueNames value = reader.read(valueType, 0);

    if (!value.names.empty() || !value.positions.empty())
    {
        GlobKeys keys{kMaxNames, error.source};
        for (const std::string& name : value.names)
            keys.add(name.data(), name.size());
        for (const std::string& name : value.positions)
            keys.addPosition(name);

        // The builtin globals are in the scopes around the module's
        ScopePtr moduleScope = module.getModuleScope();
        const Scope* builtins = moduleScope ? moduleScope->parent.get() : nullptr;
        auto isBuiltin = [builtins](const std::string& name)
        {
            return builtins && builtins->linearSearchForBinding(name).has_value();
        };

        error.shape = GlobDestructure::Names;
        error.pattern = keys.pattern(isBuiltin);
        return error;
    }

    if (value.isArray)
    {
        error.shape = GlobDestructure::Array;
        return error;
    }

    if (value.unlistable.empty())
    {
        error.shape = GlobDestructure::Nothing;
        error.detail = value.nothing;
        return error;
    }

    error.shape = GlobDestructure::Unlistable;
    error.detail = value.unlistable;
    return error;
}

} // namespace Luau
