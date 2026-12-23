// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <string>

// Luwu Serialization (rfcs/serialization.md): how Luwon text writes numbers and comments, which reading and writing share

namespace Luau
{
namespace Serialization
{

// A number the way the VM's `tostring` writes it, which `..` and interpolation in a data file give
std::string formatLuwonNumber(double number);

// Appends formatLuwonNumber's text for a finite number to `out`
void appendLuwonNumber(std::string& out, double number);

// Whether `text` is one whole Luwon comment: a `--` line comment without a line break, or a block comment that ends at
// its end
bool isWholeLuwonComment(const std::string& text);

} // namespace Serialization
} // namespace Luau
