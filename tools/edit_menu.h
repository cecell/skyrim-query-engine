// skqeedit edit: the terminal edit menu over one record of a plugin. See edit_menu.cpp.
#pragma once

#include <string>
#include <vector>

namespace skqeedit {

// skqeedit edit <plugin> --form <Owner.esm:XXXXXX> [--data <folder>] [--load-order <plugins.txt>] [--db <x.db>]..
// [--overwrite] [--ascii] [--no-color]. Exit code 0: saved or quit; otherwise an error, on stderr.
int CmdEdit(const std::vector<std::wstring>& args);

}  // namespace skqeedit
