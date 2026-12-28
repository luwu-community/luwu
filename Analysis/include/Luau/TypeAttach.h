// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Location.h"
#include "Luau/Module.h"

#include <optional>
#include <unordered_set>

namespace Luau
{

// The place an annotation goes. Its scope and position decide which type names the annotation can use.
struct TypeAnnotationSite
{
    const Scope* scope;
    Position position;
};

struct TypeRehydrationOptions
{
    std::unordered_set<std::string> bannedNames;
    bool expandExternTypeProps = false;

    // With a site, a recursive alias is written by name where it repeats (`number | { Tree }`), if that name means the
    // same type at the site. Without one the repeat is a cycle marker that doesn't parse.
    std::optional<TypeAnnotationSite> site = std::nullopt;
};

void attachTypeData(SourceModule& source, Module& result);

AstType* rehydrateAnnotation(TypeId type, Allocator* allocator, const TypeRehydrationOptions& options = {});

} // namespace Luau
