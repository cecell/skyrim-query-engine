#include "strings.h"

#include <windows.h>

#include <bsa/reader.hpp>

#include <cstring>
#include <vector>

#include "pattern_value.h"

namespace skqe {

const char* const kGameLanguages[9] = {"english", "french", "german", "italian", "spanish",
                                       "polish",  "russian", "japanese", "chinese"};

bool IsGameLanguage(const std::string& lowerName) {
    for (const char* l : kGameLanguages)
        if (lowerName == l) return true;
    return false;
}

const char* StringsExt(int c) {
    static const char* kExt[3] = {"STRINGS", "DLSTRINGS", "ILSTRINGS"};
    return c >= 0 && c < 3 ? kExt[c] : "";
}

int StringsClassIndex(const std::string& cls) {
    if (cls == "strings") return 0;
    if (cls == "dlstrings") return 1;
    if (cls == "ilstrings") return 2;
    return -1;
}

namespace {

// Bethesda's largest strings file is a few MB; anything this size is damage.
constexpr size_t kMaxStringsFile = size_t{64} << 20;

uint32_t U32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

void PutU32(std::vector<uint8_t>* out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out->push_back(static_cast<uint8_t>(v >> (8 * i)));
}

bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>* out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && static_cast<uint64_t>(size.QuadPart) <= kMaxStringsFile;
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = out->empty() ||
             (ReadFile(h, out->data(), static_cast<DWORD>(out->size()), &got, nullptr) && got == out->size());
    }
    CloseHandle(h);
    return ok;
}

// One file from a BSA, through bsa-reader: open, read, close (a mapping held
// open would stop other tools rewriting the archive). Any failure is a miss.
bool ReadFromBsa(const std::wstring& bsaPath, const std::string& path, std::vector<uint8_t>* out) {
    bsa::Reader r;
    if (r.open(bsaPath) != bsa::Status::Ok) return false;
    bsa::Entry e;
    return r.find(path, e) == bsa::Status::Ok && r.read(e, *out, kMaxStringsFile) == bsa::Status::Ok;
}

void AddDamage(StringFile* out, const std::string& why) {
    if (out->damage.empty()) out->damage = why;
    else if (out->damage.find("; and more") == std::string::npos) out->damage += "; and more";
}

}  // namespace

std::string StringFile::Where() const {
    int n = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, s.data(), n, nullptr, nullptr);
    return inBsa ? s + "|" + member : s;
}

bool ParseStringFile(int c, const uint8_t* data, size_t size, StringFile* out) {
    if (c < 0 || c > 2) return false;
    if (size < 8) {
        AddDamage(out, "shorter than its 8-byte header");
        return false;
    }
    uint64_t count = U32(data), dataSize = U32(data + 4);
    uint64_t dirEnd = 8 + count * 8;
    if (dirEnd + dataSize > size) {
        AddDamage(out, "its directory (" + std::to_string(count) + " entries) and data (" + std::to_string(dataSize) +
                           " bytes) run past the end of the file (" + std::to_string(size) + " bytes)");
        return false;
    }
    const uint8_t* blob = data + dirEnd;
    for (uint64_t i = 0; i < count; ++i) {
        uint32_t id = U32(data + 8 + i * 8), off = U32(data + 12 + i * 8);
        if (off >= dataSize) {
            AddDamage(out, "entry " + std::to_string(id) + " points past the data");
            continue;
        }
        const uint8_t* s = blob + off;
        size_t len;
        if (c == 0) {  // zero-terminated; a last entry without its NUL ends with the data
            len = strnlen(reinterpret_cast<const char*>(s), static_cast<size_t>(dataSize - off));
        } else {  // dl / il: length-prefixed, the length counting the NUL
            if (off + 4 > dataSize) {
                AddDamage(out, "entry " + std::to_string(id) + "'s length runs past the data");
                continue;
            }
            len = U32(s);
            s += 4;
            if (off + 4 + static_cast<uint64_t>(len) > dataSize) {
                AddDamage(out, "entry " + std::to_string(id) + "'s text runs past the data");
                continue;
            }
            if (len && s[len - 1] == 0) --len;
        }
        std::string text(reinterpret_cast<const char*>(s), len);
        auto it = out->raw.find(id);
        if (it != out->raw.end()) {
            ++out->duplicates;
            if (it->second != text) out->conflicts.insert(id);
            continue;
        }
        out->raw.emplace(id, std::move(text));
    }
    return true;
}

std::vector<uint8_t> WriteStringFile(int c, const std::map<uint32_t, std::string>& raw) {
    std::vector<uint8_t> dir, blob;
    for (const auto& [id, text] : raw) {
        PutU32(&dir, id);
        PutU32(&dir, static_cast<uint32_t>(blob.size()));
        if (c != 0) PutU32(&blob, static_cast<uint32_t>(text.size() + 1));
        blob.insert(blob.end(), text.begin(), text.end());
        blob.push_back(0);
    }
    std::vector<uint8_t> out;
    out.reserve(8 + dir.size() + blob.size());
    PutU32(&out, static_cast<uint32_t>(raw.size()));
    PutU32(&out, static_cast<uint32_t>(blob.size()));
    out.insert(out.end(), dir.begin(), dir.end());
    out.insert(out.end(), blob.begin(), blob.end());
    return out;
}

void FindStringFile(const std::wstring& dir, const std::string& pluginBaseName, const std::string& language, int c,
                    StringFile* out) {
    *out = StringFile();
    std::string base;
    for (char ch : pluginBaseName) base += static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    std::string lang;
    for (char ch : language) lang += static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    std::string ext;
    for (const char* p = StringsExt(c); *p; ++p) ext += static_cast<char>(tolower(static_cast<unsigned char>(*p)));
    std::string fn = base + "_" + lang + "." + ext;
    int n = MultiByteToWideChar(CP_UTF8, 0, fn.c_str(), -1, nullptr, 0);
    std::wstring wfn(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, fn.c_str(), -1, wfn.data(), n);
    n = MultiByteToWideChar(CP_UTF8, 0, base.c_str(), -1, nullptr, 0);
    std::wstring wbase(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, base.c_str(), -1, wbase.data(), n);
    std::wstring loose = dir + L"Strings\\" + wfn;
    if (ReadWholeFile(loose, &out->bytes)) {
        out->found = true;
        out->path = loose;
        // The name as it is on disk, for messages.
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(loose.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            out->path = dir + L"Strings\\" + fd.cFileName;
            FindClose(h);
        }
    } else {
        for (const std::wstring& bsa : {dir + wbase + L".bsa", dir + L"Skyrim - Interface.bsa"}) {
            out->bytes.clear();
            if (ReadFromBsa(bsa, "strings\\" + fn, &out->bytes)) {
                out->found = true;
                out->inBsa = true;
                out->path = bsa;
                out->member = "strings\\" + fn;
                break;
            }
        }
    }
    if (!out->found) {
        out->bytes.clear();
        return;
    }
    if (!ParseStringFile(c, out->bytes.data(), out->bytes.size(), out)) out->raw.clear();
}

void StringTables::Index(int c) {
    tables_[c].clear();
    for (const auto& [id, text] : files_[c].raw) {
        if (files_[c].conflicts.count(id)) continue;  // which one the game reads is not known
        tables_[c].emplace(id, TextToUtf8(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
    }
}

bool StringTables::Parse(int c, const uint8_t* data, size_t size) {
    if (c < 0 || c > 2) return false;
    files_[c] = StringFile();
    files_[c].found = true;
    bool ok = ParseStringFile(c, data, size, &files_[c]);
    if (!ok) files_[c].raw.clear();
    Index(c);
    return ok;
}

void StringTables::Load(const std::wstring& dir, const std::string& pluginBaseName, const std::string& language) {
    for (int c = 0; c < 3; ++c) {
        FindStringFile(dir, pluginBaseName, language, c, &files_[c]);
        Index(c);
    }
}

const std::string* StringTables::FindOwn(uint32_t id, const std::string& cls) const {
    int c = cls == "dlstrings" ? 1 : cls == "ilstrings" ? 2 : 0;
    auto it = tables_[c].find(id);
    return it == tables_[c].end() ? nullptr : &it->second;
}

const std::string* StringTables::Find(uint32_t id, const std::string& cls) const {
    if (const std::string* own = FindOwn(id, cls)) return own;
    // Not in the field's own table: the first of the other two that holds the ID (text a mod put in another table).
    const int first = cls == "dlstrings" ? 1 : cls == "ilstrings" ? 2 : 0;
    for (int c = 0; c < 3; ++c) {
        if (c == first) continue;
        auto it = tables_[c].find(id);
        if (it != tables_[c].end()) return &it->second;
    }
    return nullptr;
}

}  // namespace skqe
