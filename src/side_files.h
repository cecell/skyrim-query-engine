// The rule for every file a command writes: it never replaces a file the command did not write.
//
// A side file (a path derived from another one: the stats file beside a database, a table in an output folder, a
// database's temp file) replaces an existing file only when that file is recognisably the command's own. A file named
// on the command line (--out, --csv) never replaces an input of the run.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace skqe {

// Whether two paths name one file: the same file when both exist (relative or absolute, links followed, hard links,
// case where the volume ignores it), else the same full path.
bool SameFilePath(const std::wstring& a, const std::wstring& b);
bool SameAsAny(const std::wstring& path, const std::vector<std::wstring>& others);

// Every argument but args[skip]: what a command line names besides the output being checked.
std::vector<std::wstring> OtherArgs(const std::vector<std::wstring>& args, size_t skip);

// A load order or plugin list by its name: plugins.txt, loadorder.txt, modlist.txt, Skyrim.ccc.
bool IsLoadOrderFileName(const std::wstring& path);

// May a side file be written at `path`? Yes when nothing is there. An existing one only when it is none of `inputs`
// and `isOwn` accepts its first 64 KB. False with *why ("<path> ... left as it is").
// `fix` ends the message ("; <fix>"): what the user can do instead; empty for none.
bool MayWriteSideFile(const std::wstring& path, const std::vector<std::wstring>& inputs,
                      const std::function<bool(const std::string& head)>& isOwn, std::string* why,
                      const char* fix = "move it away or give another name or folder");

// A CSV table in an output folder: the command's own when its first line is `header`, or a CSV header of the same
// columns of an older version (the first column the same, names made of letters, digits and _, at least half of the
// expected columns among them).
bool MayWriteTable(const std::wstring& path, const std::string& header, std::string* why);
// Every table (path, header) of a run, checked before any is opened: a run never leaves a folder half rewritten.
bool MayWriteTables(const std::vector<std::pair<std::wstring, std::string>>& tables, std::string* why);

// A database a build writes (--out): none of `inputs`, and nothing there, an empty file or an SQLite database.
// unfinished: also a file whose first 16 bytes are zero (a build that stopped before its first page was written).
bool MayWriteDatabase(const std::wstring& path, const std::vector<std::wstring>& inputs, std::string* why, bool unfinished = false);
// MayWriteDatabase for --out and for each temp file the build makes beside it (--out + suffix).
bool MayBuildDatabase(const std::wstring& out, const std::vector<std::wstring>& temps, const std::vector<std::wstring>& inputs,
                      std::string* why);

// A text file named on the command line (--out, --csv, --report): refused when it is one of `inputs`, or an existing
// plugin, archive, string table (.STRINGS, .ILSTRINGS, .DLSTRINGS), .ini, compiled script (.pex) or load order list.
// Any other existing file is replaced, as asked.
bool MayWriteReport(const std::wstring& path, const std::vector<std::wstring>& inputs, std::string* why);

}  // namespace skqe
