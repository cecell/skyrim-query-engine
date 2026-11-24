// The .seq file of a plugin: the list of its Start Game Enabled quests, which the game reads at start-up instead of
// opening every plugin to find them.
//
//   Entries: the plugin's own NEW quests (not overrides of a master's), not deleted, whose DNAM flags have bit 0x1
//   (Start Game Enabled) set, in the order the plugin holds them. Each entry is the quest's FormID as the plugin
//   stores it: (number of masters << 24) | object ID. The file is those values as little-endian u32, back to back,
//   with no header; no entry at all is a file of 0 bytes.
//
// The index is the plugin's own place in its master list (the number of its masters), a light (ESL) plugin included, and an
// override of any master's quest is never listed. Creation Kit runs saw other numbers only when a non-base master's file
// was newer than the file the tool treats as the active plugin (the plugin then got one index lower and the master's
// overrides were listed): an artifact of that run, which the same files lose when the master was saved earlier. Not copied.
//
// Pure over a Document, so a tool that rewrites a plugin's FormIDs (renumbering, light conversion) can make the list
// for the result and write it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "edit/document.h"

namespace skqe::edit {

// Deleted quests are not listed. That is inferred, not stated by any file: Creation Kit runs that removed a quest
// record gave a .seq without it.
//
// The entries of `doc` (FormIDs as the plugin stores them). False with *error when a quest's body can't be read.
bool SeqEntriesOf(const Document& doc, std::vector<uint32_t>* out, std::string* error);

// The file's bytes for a list of entries.
Bytes SeqBytes(const std::vector<uint32_t>& entries);

// Writes the file at `path` (its folder is made when missing). The same guard as every file written: refused in the
// game's folder or a game Data folder, over an existing file unless `overwrite`, and where the folder can't be made.
// The bytes are written to a temp file beside it and moved into place. `inputs` are the files the list was made from
// (the plugin): `path` is refused when it is one of them, even with `overwrite`.
bool WriteSeqFile(const std::wstring& path, const std::vector<uint32_t>& entries, bool overwrite, std::string* error,
                  const std::vector<std::wstring>& inputs = {});

// The file name of a plugin's .seq: its name WITHOUT the plugin extension ("Ambriel.esp" -> "Ambriel.seq"), as the game
// and the Creation Kit name it.
std::wstring SeqFileNameOf(const std::wstring& pluginName);

}  // namespace skqe::edit
