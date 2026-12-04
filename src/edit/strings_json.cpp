#include "edit/strings_json.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "edit/eslify.h"
#include "edit/ops.h"
#include "string_tables.h"

namespace skqe::edit {

namespace {

std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Json(const Value& v) {
    std::string s;
    WriteJson(v, &s);
    return s;
}

const char* const kTableNames[3] = {"strings", "dlstrings", "ilstrings"};

std::string ToHex(const std::string& s) {
    static const char kHex[] = "0123456789abcdef";
    std::string h;
    for (unsigned char c : s) {
        h.push_back(kHex[c >> 4]);
        h.push_back(kHex[c & 15]);
    }
    return h;
}

int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Text a JSON string can carry as it is.
bool PlainText(const std::string& t) {
    return t.find('\0') == std::string::npos && IsValidUtf8(reinterpret_cast<const uint8_t*>(t.data()), t.size());
}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>* out) {
    std::ifstream f{LongPathOf(std::filesystem::path(path)), std::ios::binary};
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool IsPluginExt(const std::wstring& ext) { return ext == L".esm" || ext == L".esp" || ext == L".esl"; }

}  // namespace

bool DecompileStrings(const std::wstring& input, const std::string& languageArg, StringsDecompiled* out, std::string* error) {
    const std::filesystem::path p(input);
    std::wstring ext = p.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), towlower);
    StringFile files[3];
    std::string language = Lower(languageArg);
    Value plugin;  // null unless a plugin was given
    const bool isPlugin = IsPluginExt(ext);

    if (isPlugin) {
        if (language.empty()) language = "english";
        plugin = Value::Str(Narrow(p.filename().wstring()));
        std::wstring dir = p.parent_path().wstring();
        if (dir.empty()) dir = L".";
        if (dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
        const std::string base = Narrow(p.stem().wstring());
        for (int c = 0; c < 3; ++c) FindStringFile(dir, base, language, c, &files[c]);
    } else {
        int c = -1;
        for (int i = 0; i < 3; ++i) {
            std::wstring e = Widen(std::string(".") + StringsExt(i));
            std::transform(e.begin(), e.end(), e.begin(), towlower);
            if (ext == e) c = i;
        }
        if (c < 0) {
            *error = "the input must be a plugin (.esm, .esp, .esl) or a string table (.STRINGS, .DLSTRINGS, .ILSTRINGS)";
            return false;
        }
        // The language from the name <base>_<language>.<EXT> unless given.
        if (language.empty()) {
            const std::string stem = Narrow(p.stem().wstring());
            const size_t us = stem.rfind('_');
            if (us != std::string::npos && IsGameLanguage(Lower(stem.substr(us + 1)))) language = Lower(stem.substr(us + 1));
            else language = "english";
        }
        StringFile& f = files[c];
        if (!ReadFileBytes(input, &f.bytes)) {
            *error = "cannot read " + Narrow(input);
            return false;
        }
        f.found = true;
        f.path = input;
        if (!ParseStringFile(c, f.bytes.data(), f.bytes.size(), &f)) f.raw.clear();
    }

    Value sources = Value::Map(), notes = Value::Map();
    std::string tables;
    bool first = true;
    out->anyTable = false;
    std::string unreadable;
    for (int c = 0; c < 3; ++c) {
        const StringFile& f = files[c];
        if (!f.found) continue;
        Value note = Value::Map();
        if (!f.damage.empty()) note.Set("damage", Value::Str(f.damage));
        if (f.duplicates) note.Set("duplicates", Value::Int(static_cast<int64_t>(f.duplicates)));
        if (!f.conflicts.empty()) {
            std::vector<Value> ids;
            for (uint32_t id : f.conflicts) ids.push_back(Value::Int(id));
            note.Set("conflicts", Value::List(std::move(ids)));
        }
        std::vector<Value> nul;
        // A table that could not be read at all is only a note (no entries; not an empty table).
        if (f.raw.empty() && !f.damage.empty()) {
            unreadable += (unreadable.empty() ? "" : "; ") + std::string(kTableNames[c]) + ": " + f.damage;
        } else {
            out->anyTable = true;
            sources.Set(kTableNames[c], Value::Str(f.Where()));
            if (!first) tables += ",\n";
            first = false;
            tables += Json(Value::Str(kTableNames[c])) + ":{";
            bool firstEntry = true;
            for (const auto& [id, text] : f.raw) {
                tables += firstEntry ? "\n" : ",\n";
                firstEntry = false;
                tables += "\"" + std::to_string(id) + "\":";
                if (PlainText(text)) {
                    tables += Json(Value::Str(text));
                } else {
                    Value h = Value::Map();
                    h.Set("hex", Value::Str(ToHex(text)));
                    tables += Json(h);
                    if (text.find('\0') != std::string::npos) nul.push_back(Value::Int(id));
                }
            }
            tables += firstEntry ? "}" : "\n}";
        }
        if (!nul.empty()) note.Set("text_with_nul", Value::List(std::move(nul)));  // compile refuses these
        if (!note.Members().empty()) notes.Set(kTableNames[c], note);
    }
    if (!out->anyTable) {
        if (!unreadable.empty()) *error = "the string table can't be read: " + unreadable;
        else if (isPlugin)
            *error = "no string tables found for " + Narrow(p.filename().wstring()) + " (language " + language +
                     "): looked for Strings\\<name>_" + language + ".<EXT> beside it, in <name>.bsa and in Skyrim - Interface.bsa";
        else *error = "no string table";
        return false;
    }
    out->json = "{\n\"plugin\":" + Json(plugin) + ",\n\"language\":" + Json(Value::Str(language)) + ",\n\"tables\":{\n" + tables +
                "\n},\n\"sources\":" + Json(sources) + ",\n\"notes\":" + Json(notes) + "\n}\n";
    return true;
}

bool CompileStrings(const std::string& jsonText, const std::string& nameOverride,
                    std::vector<std::pair<std::string, std::vector<uint8_t>>>* files, std::string* error) {
    files->clear();
    std::string_view text(jsonText);
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    Value doc;
    std::string perr;
    if (!ParseJson(text, &doc, &perr)) {
        *error = "not JSON: " + perr;
        return false;
    }
    if (doc.kind() != Value::Kind::Map) {
        *error = "the document must be a JSON object";
        return false;
    }
    std::string name = nameOverride;
    if (name.empty()) {
        const Value* pl = doc.Find("plugin");
        if (pl && !pl->IsNull()) {
            if (!pl->IsString() || pl->AsString().empty()) {
                *error = "\"plugin\" must be a name or null";
                return false;
            }
            name = pl->AsString();
            const size_t dot = name.find_last_of('.');
            if (dot != std::string::npos && IsPluginExt(Widen(Lower(name.substr(dot))))) name.resize(dot);
        }
    }
    if (name.empty()) {
        *error = "the document has no \"plugin\" to name the files after: give --name <base>";
        return false;
    }
    std::string language = "english";
    if (const Value* l = doc.Find("language")) {
        if (!l->IsString() || l->AsString().empty()) {
            *error = "\"language\" must be a name such as \"english\"";
            return false;
        }
        language = l->AsString();
    }
    for (const std::string* part : {&name, &language}) {
        if (part->find_first_of("\\/:*?\"<>|") != std::string::npos ||
            std::any_of(part->begin(), part->end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; })) {
            *error = "\"" + *part + "\" can't be part of a file name";
            return false;
        }
    }
    const Value* tables = doc.Find("tables");
    if (!tables || tables->kind() != Value::Kind::Map) {
        *error = "\"tables\" must be an object holding strings, dlstrings and / or ilstrings";
        return false;
    }
    for (const auto& m : tables->Members()) {
        if (StringsClassIndex(m.first) < 0) {
            *error = "unknown table \"" + m.first + "\" (strings, dlstrings, ilstrings)";
            return false;
        }
    }
    for (int c = 0; c < 3; ++c) {
        const Value* t = tables->Find(kTableNames[c]);
        if (!t) continue;
        const std::string where = std::string("table ") + kTableNames[c];
        if (t->kind() != Value::Kind::Map) {
            *error = where + " must be an object of ID: text";
            return false;
        }
        std::map<uint32_t, std::string> raw;
        for (const auto& [key, v] : t->Members()) {
            if (key.empty() || key.size() > 10 || key.find_first_not_of("0123456789") != std::string::npos) {
                *error = where + ": the ID \"" + key + "\" is not a decimal number";
                return false;
            }
            const uint64_t id = std::stoull(key);
            if (id == 0) {
                *error = where + ": ID 0 is not allowed";
                return false;
            }
            if (id > 0xFFFFFFFFull) {
                *error = where + ": the ID " + key + " does not fit 32 bits";
                return false;
            }
            std::string bytes;
            if (v.IsString()) {
                bytes = v.AsString();
                if (!IsValidUtf8(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size())) {
                    *error = where + ", ID " + key + ": the text is not valid UTF-8 (use {\"hex\":\"..\"} for other bytes)";
                    return false;
                }
            } else if (v.kind() == Value::Kind::Map && v.Members().size() == 1 && v.Find("hex") && v.Find("hex")->IsString()) {
                const std::string& h = v.Find("hex")->AsString();
                if (h.size() % 2) {
                    *error = where + ", ID " + key + ": \"hex\" has an odd number of digits";
                    return false;
                }
                for (size_t i = 0; i < h.size(); i += 2) {
                    const int a = HexVal(h[i]), b = HexVal(h[i + 1]);
                    if (a < 0 || b < 0) {
                        *error = where + ", ID " + key + ": \"hex\" holds a character that is not a hex digit";
                        return false;
                    }
                    bytes.push_back(static_cast<char>(a * 16 + b));
                }
            } else {
                *error = where + ", ID " + key + ": the text must be a string or {\"hex\":\"..\"}";
                return false;
            }
            if (bytes.find('\0') != std::string::npos) {
                *error = where + ", ID " + key + ": the text contains a NUL byte";
                return false;
            }
            if (!raw.emplace(static_cast<uint32_t>(id), std::move(bytes)).second) {
                *error = where + ": the ID " + std::to_string(id) + " is written twice (with different leading zeros)";
                return false;
            }
        }
        files->emplace_back(name + "_" + language + "." + StringsExt(c), WriteStringFile(c, raw));
    }
    if (files->empty()) {
        *error = "the document holds no table";
        return false;
    }
    return true;
}

namespace {

bool WriteSet(const std::vector<std::pair<std::wstring, const std::string*>>& items, bool overwrite,
              const std::vector<std::wstring>& inputs, std::string* error) {
    for (const auto& it : items) {
        if (InGameFolder(it.first)) {
            *error = std::string("refused: ") + kGameFolderRefusal;
            return false;
        }
        std::string why;
        if (!CanWriteOutput(it.first, overwrite, inputs, &why)) {
            *error = Narrow(it.first) + ": " + why;
            return false;
        }
    }
    std::vector<std::pair<std::wstring, std::wstring>> moves;
    auto cleanup = [&]() {
        for (const auto& m : moves) DeleteFileW(LongPathOf(std::filesystem::path(m.first)).c_str());
    };
    for (const auto& it : items) {
        std::filesystem::path p(it.first);
        std::error_code ec;
        if (p.has_parent_path()) std::filesystem::create_directories(LongPathOf(p.parent_path()), ec);
        if (ec) {
            *error = "cannot make the folder of " + Narrow(it.first);
            cleanup();
            return false;
        }
        const std::wstring temp = it.first + L".tmp" + std::to_wstring(GetCurrentProcessId());
        std::ofstream o{LongPathOf(std::filesystem::path(temp)), std::ios::binary | std::ios::trunc};
        if (o) {
            o.write(it.second->data(), static_cast<std::streamsize>(it.second->size()));
            o.close();
        }
        if (!o) {
            DeleteFileW(LongPathOf(std::filesystem::path(temp)).c_str());
            *error = "cannot write " + Narrow(temp);
            cleanup();
            return false;
        }
        moves.emplace_back(temp, it.first);
    }
    if (!CommitFiles(moves, error)) {
        cleanup();
        return false;
    }
    return true;
}

}  // namespace

bool WriteStringsFiles(const std::wstring& outDir, const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files,
                       bool overwrite, std::vector<std::wstring>* written, std::string* error) {
    std::vector<std::string> bodies;
    std::vector<std::pair<std::wstring, const std::string*>> items;
    bodies.reserve(files.size());
    for (const auto& f : files) bodies.emplace_back(f.second.begin(), f.second.end());
    std::wstring dir = outDir;
    while (dir.size() > 1 && (dir.back() == L'\\' || dir.back() == L'/') && !(dir.size() == 3 && dir[1] == L':')) dir.pop_back();
    for (size_t i = 0; i < files.size(); ++i) items.emplace_back(dir + L"\\Strings\\" + Widen(files[i].first), &bodies[i]);
    if (!WriteSet(items, overwrite, {}, error)) return false;
    if (written)
        for (const auto& it : items) written->push_back(it.first);
    return true;
}

bool WriteWholeFile(const std::wstring& path, const std::string& bytes, bool overwrite, const std::wstring& input,
                    std::string* error) {
    return WriteSet({{path, &bytes}}, overwrite, {input}, error);
}

}  // namespace skqe::edit
