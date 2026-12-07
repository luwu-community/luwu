// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

// Luwu: whether setLuauFlagsDefault turns the flag `name` on: a non-experimental `Luau*` or `Luwu*` flag
bool isDefaultAnalysisFlag(const char* name);
void setLuauFlagsDefault();
void setLuauFlags(const char* list);
