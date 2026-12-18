#include "side_files.h"

#include <cstdint>
#include <filesystem>

#include "platform/platform.h"

namespace skqe {

namespace {

namespace fs = std::filesystem;

std::string Shown(const std::wstring& p) { return platform::ToUtf8(platform::ShownPath(p)); }

// The full path with the folder's links resolved, for a file that may not exist.
std::wstring Canonical(const std::wstring& p) {
    const std::wstring full = platform::FullPath(p);
    const size_t k = full.find_last_of(L"\\/");
    if (k == std::wstring::npos) return full;
    const std::wstring folder = platform::ShownPath(platform::FinalPath(full.substr(0, k + 1)));
    const std::wstring name = full.substr(k + 1);
    if (folder.empty()) return full;
    return folder.back() == L'\\' || folder.back() == L'/' ? folder + name : folder + platform::kSep + name;
}

bool Identity(const std::wstring& p, platform::FileIdentity* out) {
    return platform::IdentityOf(platform::LongFsPath(fs::path(p)), out);
}

// The first `max` bytes of an existing file. False when it cannot be read.
bool Head(const std::wstring& path, size_t max, std::string* out) {
    std::vector<uint8_t> bytes;
    if (!platform::ReadPrefix(platform::LongFsPath(fs::path(path)), max, &bytes)) return false;
    out->assign(bytes.begin(), bytes.end());
    return true;
}

// The first line, without its line end.
std::string FirstLine(const std::string& head) {
    std::string line = head.substr(0, head.find('\n'));
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

bool Refuse(std::string* why, const std::string& text) {
    if (why) *why = text;
    return false;
}

}  // namespace

bool SameFilePath(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    platform::FileIdentity ia{}, ib{};
    const bool ea = Identity(a, &ia), eb = Identity(b, &ib);
    if (ea && eb) return ia.volume == ib.volume && ia.index == ib.index;
    if (ea != eb) return false;
    const std::wstring ca = Canonical(a), cb = Canonical(b);
    return platform::NamesIgnoreCase(fs::path(ca)) ? platform::EqualsIgnoreCase(ca, cb) : ca == cb;
}

bool SameAsAny(const std::wstring& path, const std::vector<std::wstring>& others) {
    for (const auto& o : others)
        if (SameFilePath(path, o)) return true;
    return false;
}

std::vector<std::wstring> OtherArgs(const std::vector<std::wstring>& args, size_t skip) {
    std::vector<std::wstring> out;
    for (size_t i = 0; i < args.size(); ++i)
        if (i != skip) out.push_back(args[i]);
    return out;
}

bool IsLoadOrderFileName(const std::wstring& path) {
    const std::wstring name = platform::FileNameOf(path);
    for (const wchar_t* n : {L"plugins.txt", L"loadorder.txt", L"modlist.txt", L"Skyrim.ccc"})
        if (platform::EqualsIgnoreCase(name, n)) return true;
    return false;
}

bool MayWriteSideFile(const std::wstring& path, const std::vector<std::wstring>& inputs,
                      const std::function<bool(const std::string& head)>& isOwn, std::string* why) {
    // An input that does not exist yet (a --settings file) is not to be made by a side file either.
    if (SameAsAny(path, inputs)) return Refuse(why, Shown(path) + " is an input of this run: it is left as it is");
    platform::FileInfo info;
    if (!platform::Stat(platform::LongFsPath(fs::path(path)), &info)) return true;
    if (info.isDir) return Refuse(why, Shown(path) + " is a folder");
    std::string head;
    if (!Head(path, 65536, &head)) return Refuse(why, Shown(path) + " exists and cannot be read: it is left as it is");
    if (!isOwn(head)) return Refuse(why, Shown(path) + " exists and was not written by this command: it is left as it is");
    return true;
}

bool MayWriteTable(const std::wstring& path, const std::string& header, std::string* why) {
    return MayWriteSideFile(path, {}, [&](const std::string& head) { return head.empty() || FirstLine(head) == header; }, why);
}

bool MayWriteDatabase(const std::wstring& path, const std::vector<std::wstring>& inputs, std::string* why) {
    if (SameAsAny(path, inputs)) return Refuse(why, Shown(path) + " is an input of this run: it is left as it is");
    platform::FileInfo info;
    if (!platform::Stat(platform::LongFsPath(fs::path(path)), &info) || info.isDir) return true;
    std::string head;
    if (!Head(path, 16, &head)) {
        if (!platform::NotInUse(platform::LongFsPath(fs::path(path)))) return true;  // the writer says it is in use
        return Refuse(why, Shown(path) + " exists and cannot be read: it is left as it is");
    }
    // An interrupted build (journal_mode=OFF) can leave the first page still unwritten: zeros.
    if (head.empty() || head == std::string("SQLite format 3\0", 16) || head == std::string(head.size(), '\0')) return true;
    return Refuse(why, Shown(path) + " exists and is not a database: it is left as it is");
}

bool MayBuildDatabase(const std::wstring& out, const std::vector<std::wstring>& temps, const std::vector<std::wstring>& inputs,
                      std::string* why) {
    if (!MayWriteDatabase(out, inputs, why)) return false;
    for (const auto& suffix : temps)
        if (!MayWriteDatabase(out + suffix, inputs, why)) return false;
    return true;
}

bool MayWriteReport(const std::wstring& path, const std::vector<std::wstring>& inputs, std::string* why) {
    if (path.empty()) return true;
    platform::FileInfo info;
    if (!platform::Stat(platform::LongFsPath(fs::path(path)), &info) || info.isDir) return true;
    if (SameAsAny(path, inputs)) return Refuse(why, Shown(path) + " is an input of this run: it is left as it is");
    if (IsLoadOrderFileName(path)) return Refuse(why, Shown(path) + " is a load order file: it is left as it is");
    std::string head;
    if (Head(path, 4, &head) && (head == "TES4" || head == std::string("BSA\0", 4)))
        return Refuse(why, Shown(path) + " is a plugin or an archive: it is left as it is");
    return true;
}

}  // namespace skqe
