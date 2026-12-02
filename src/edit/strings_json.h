// String tables (.STRINGS / .DLSTRINGS / .ILSTRINGS) to an editable JSON file and back (skqeedit strings).
//
//   {"plugin":"Name.esp" or null, "language":"english",
//    "tables":{"strings":{"1":"text",...}, "dlstrings":{...}, "ilstrings":{...}},
//    "sources":{"strings":"where it was read from",...},
//    "notes":{"strings":{"damage":"...","duplicates":2,"conflicts":[7]}}}
//
// A table maps the decimal ID to its text, IDs in numeric order. Text that is valid UTF-8 (and has no NUL) is a JSON
// string; any other bytes are {"hex":"..."}, so the round trip is exact. A table that is not in the file is not
// written.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "pattern_value.h"

namespace skqe::edit {

// What a decompile read: the JSON text (laid out one entry to a line) and whether any table was found.
struct StringsDecompiled {
    std::string json;
    bool anyTable = false;
};

// Reads the tables of a plugin (.esm / .esp / .esl: loose Strings\<base>_<language>.<EXT> beside it, then
// <base>.bsa, then "Skyrim - Interface.bsa"), or one table file (by its extension). False with *error when the
// input is neither, or no table is found. `language` empty: english for a plugin, the file name's own (_<language>)
// for a table file.
bool DecompileStrings(const std::wstring& input, const std::string& language, StringsDecompiled* out, std::string* error);

// The files a JSON document stands for: (name under <folder>\Strings, bytes) per table present, with the
// directory sorted by ID. `nameOverride` (--name) replaces the document's plugin. False with *error naming the first
// thing wrong: a bad shape, a non-numeric ID, ID 0, text with a NUL, no name.
bool CompileStrings(const std::string& jsonText, const std::string& nameOverride,
                    std::vector<std::pair<std::string, std::vector<uint8_t>>>* files, std::string* error);

// Writes <outDir>\Strings\<name> for each file as one set. Refuses a game Data folder or the game's folder, and an
// existing file unless `overwrite`; nothing is written when any file is refused.
bool WriteStringsFiles(const std::wstring& outDir, const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files,
                       bool overwrite, std::vector<std::wstring>* written, std::string* error);

// One file (the decompile's JSON): the same guard, written through a temp file. Never over `input`.
bool WriteWholeFile(const std::wstring& path, const std::string& bytes, bool overwrite, const std::wstring& input,
                    std::string* error);

}  // namespace skqe::edit
