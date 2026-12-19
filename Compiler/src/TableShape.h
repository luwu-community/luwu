// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include <memory>

namespace Luau
{
namespace Compile
{

struct TableShape
{
    unsigned int arraySize = 0;
    unsigned int hashSize = 0;
};

class ErasedFact;

// Predicts the size of tables that start empty from the fields and array items code assigns to them afterwards
std::unique_ptr<ErasedFact> makeTableShapeFact(DenseHashMap<AstExprTable*, TableShape>& shapes);

} // namespace Compile
} // namespace Luau
