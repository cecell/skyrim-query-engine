// Localized plugin strings (.STRINGS / .DLSTRINGS / .ILSTRINGS): the text a
// localized plugin's name and description fields point at by number.
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace skqe {

// The languages the game ships string tables for.
extern const char* const kGameLanguages[9];
bool IsGameLanguage(const std::string& lowerName);

// "STRINGS", "DLSTRINGS", "ILSTRINGS" for table 0, 1, 2.
const char* StringsExt(int c);
// "strings" -> 0, "dlstrings" -> 1, "ilstrings" -> 2, anything else -> -1.
int StringsClassIndex(const std::string& cls);

// One strings file of one plugin and language, as found.
struct StringFile {
    bool found = false;
    bool inBsa = false;
    std::wstring path;           // the loose file, or the archive it came from
    std::string member;          // in an archive: the path inside it
    std::vector<uint8_t> bytes;  // the file as read
    std::string damage;          // why the file can't be trusted (sizes, offsets); empty when sound
    // ID -> the entry's text bytes as stored, without its terminator. The first
    // directory entry of an ID.
    std::map<uint32_t, std::string> raw;
    std::set<uint32_t> conflicts;  // IDs with two directory entries of different text
    size_t duplicates = 0;         // directory entries that repeat an ID
    std::string Where() const;     // for messages: the file, or archive|member
};

// Parses one strings file (table c: 0 strings, 1 dlstrings, 2 ilstrings).
// False when the header's sizes don't fit the file (nothing is read then).
// Entries pointing outside the data are skipped and named in damage.
bool ParseStringFile(int c, const uint8_t* data, size_t size, StringFile* out);

// The bytes of a table holding these entries: count and data size, the
// directory sorted by ID, then one copy of each text in ID order (strings:
// text + NUL; dlstrings / ilstrings: u32 length with the NUL, text, NUL).
std::vector<uint8_t> WriteStringFile(int c, const std::map<uint32_t, std::string>& raw);

// Finds one table of a plugin: <dir>Strings\<base>_<language>.<ext>, then
// inside <dir><base>.bsa, then "Skyrim - Interface.bsa" (where Bethesda's
// are). The first place that has the file wins, whole (a loose table hides
// every entry of the archive's). `dir` ends with a backslash.
void FindStringFile(const std::wstring& dir, const std::string& pluginBaseName, const std::string& language, int c,
                    StringFile* out);

class StringTables {
public:
    // Looks for <plugin>_<language>.<ext> as FindStringFile does. Missing or
    // damaged tables are fine: lookups just fail.
    void Load(const std::wstring& dir, const std::string& pluginBaseName, const std::string& language = "english");

    // Parses one strings file already in memory into table `c` (0 strings,
    // 1 dlstrings, 2 ilstrings). Entries pointing outside the file are
    // skipped. Returns false when the file's own sizes do not fit.
    bool Parse(int c, const uint8_t* data, size_t size);

    // The text for an ID: in the field's own table ("strings", "dlstrings" or
    // "ilstrings"; empty = strings), else in the first of the other two that
    // holds it (text a mod put in another table still reads). An ID whose
    // directory entries disagree has no text.
    const std::string* Find(uint32_t id, const std::string& cls) const;
    // The same in the field's own table only (checks that an ID is where the
    // catalog says its field's text is).
    const std::string* FindOwn(uint32_t id, const std::string& cls) const;
    // One table: 0 strings, 1 dlstrings, 2 ilstrings.
    const std::unordered_map<uint32_t, std::string>& table(int c) const { return tables_[c]; }
    const StringFile& file(int c) const { return files_[c]; }
    bool empty() const { return tables_[0].empty() && tables_[1].empty() && tables_[2].empty(); }
    bool anyFound() const { return files_[0].found || files_[1].found || files_[2].found; }

private:
    void Index(int c);
    std::unordered_map<uint32_t, std::string> tables_[3];  // strings, dlstrings, ilstrings (UTF-8)
    StringFile files_[3];
};

}  // namespace skqe
