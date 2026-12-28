// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <optional>

// Luwu object notation: `--json <file>` writes a data file as JSON, and `--luwon <file>` writes JSON or JSONC as a data
// file, both to stdout, through the `serialization` library. `-` reads stdin. `--luwon-to-json` and `--json-to-luwon` are
// the long spellings.

// Runs the conversion `argv` asks for and returns the exit code, or nullopt when it asks for none
std::optional<int> runLuwonJsonCommand(int argc, char** argv);
