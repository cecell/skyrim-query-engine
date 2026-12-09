// skqe dump-strings: the text of every localized field (the fields of data/localized_fields.csv: the catalog's
// lstring fields) of one or more plugins, as two JSON files: by form (each form's texts by field) and by string
// (each distinct text once, numbered from 1, with where it is used and which other texts are nearly the same).
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pattern_engine.h"

namespace skqe {

struct DumpStringsOptions {
    std::vector<std::wstring> plugins;  // the plugins, in order (strings are numbered in this order)
    std::wstring outDir;                // empty = the folder of the first plugin
    std::string name;                   // output files' base name; empty = the first plugin's name without extension
    bool byForm = true;                 // write <name>.strings_by_form.json
    bool byString = true;               // write <name>.strings.json
    bool forms = true;                  // in it: each text's forms
    bool similar = true;                // in it: each text's similar texts
    double similarity = 0.95;           // normalized Levenshtein ratio, 0 < r <= 1
    int threads = 0;                    // 0 = the machine's, at most 16
    std::string language = "english";   // the string tables of a localized plugin
};

struct DumpStringsResult {
    std::string error;                  // empty on success
    std::vector<std::wstring> written;
    std::vector<std::string> notes;     // things to tell the user (printed by the command)
    int64_t plugins = 0, forms = 0, fields = 0, distinct = 0, similarPairs = 0, unresolved = 0;
    int64_t byFormBytes = 0, byStringBytes = 0;
    double readSeconds = 0, similarSeconds = 0, writeSeconds = 0;
};

// The localized fields of the catalog: "RT.SIG" and the string table each reads ("strings", "dlstrings", "ilstrings").
std::vector<std::pair<std::string, std::string>> LocalizedFields(const PatternCatalog& catalog);

class Plugin;
struct Record;

// One localized field occurrence of a record (a field of LocalizedFields).
struct LocalizedFieldText {
    std::string type, sig;  // record type, subrecord ("WEAP", "FULL")
    std::string cls;        // the table it reads: "strings", "dlstrings" or "ilstrings"
    int index = 0;          // its occurrence among the record's `sig` fields, from 0
    int total = 0;          // how many `sig` fields the record has
    bool lstring = false;   // a localized plugin: `id` is a string ID (never 0); otherwise `text` is the text
    uint32_t id = 0;
    std::string text;       // a plain plugin's inline text (may be empty)
};

// The localized fields of records, as skqe dump-strings reads them (unions holding text in one arm only are
// decided by the record's own fields). A localized plugin must be opened with a language that has no tables
// ("none-no-such-language") so each field keeps its string ID.
class LocalizedFieldReader {
public:
    explicit LocalizedFieldReader(const PatternCatalog& catalog);
    bool Handles(const std::string& type) const { return byType_.count(type) != 0; }
    // The record's localized fields in file order (`edid`: its EDID, empty when none).
    void Read(const Plugin& plugin, const Record& r, std::vector<LocalizedFieldText>* out, std::string* edid) const;

private:
    std::map<std::string, std::map<std::string, std::string>> byType_;  // type -> sig -> table class
    std::set<std::string> sigs_;
};

// Checks the suppression flags. Returns false with *message (the refusal: names the flags and what each
// suppresses) when nothing would be written. *note gets what to tell the user when file 2 is only the texts.
bool CheckDumpStringsFlags(const DumpStringsOptions& opt, const std::string& flagsUsed, std::string* message,
                           std::string* note);

// For each text, the indices of the other texts whose normalized Levenshtein ratio (1 - distance / the longer
// length, in characters, case-sensitive) is at least `threshold`. The texts must be distinct. Lists are sorted.
std::vector<std::vector<uint32_t>> SimilarTexts(const std::vector<std::string>& texts, double threshold, int threads,
                                                int64_t* pairs = nullptr);

// The exact ratio of two texts (for tests and checks).
double TextSimilarity(const std::string& a, const std::string& b);

DumpStringsResult DumpStrings(const DumpStringsOptions& opt, const PatternCatalog& catalog);

}  // namespace skqe
