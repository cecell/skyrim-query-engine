#include "nif/nif_source.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include <bsa/reader.hpp>

namespace skqe {
namespace nif {

namespace {

namespace fs = std::filesystem;

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

bool IsFile(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool SameFile(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(a, b, ec) && !ec;
}

// The text of a small file, lines split on \n (a trailing \r dropped), a UTF-8 BOM dropped.
std::vector<std::string> ReadLines(const fs::path& p) {
    std::vector<std::string> out;
    std::ifstream f(p, std::ios::binary);
    std::string line;
    bool first = true;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line.erase(0, 3);
        first = false;
        out.push_back(line);
    }
    return out;
}

}  // namespace

struct MeshArchive::Impl {
    bsa::Reader reader;
};

MeshArchive::MeshArchive() : impl_(new Impl) {}
MeshArchive::~MeshArchive() = default;

bool MeshArchive::Open(const std::wstring& path, std::string* error) {
    bsa::Status s = impl_->reader.open(fs::path(path));
    if (s != bsa::Status::Ok) {
        if (error) *error = std::string("bsa: ") + bsa::to_string(s);
        return false;
    }
    return true;
}

uint32_t MeshArchive::Count() const { return impl_->reader.is_open() ? impl_->reader.header().fileCount : 0; }

bool MeshArchive::Path(uint32_t i, std::string* path) const {
    bsa::Entry e;
    std::string_view folder, name;
    if (impl_->reader.entry(i, e) != bsa::Status::Ok || impl_->reader.folder_name(e.folderIndex, folder) != bsa::Status::Ok ||
        impl_->reader.file_name(e, name) != bsa::Status::Ok)
        return false;
    path->assign(folder);
    if (!path->empty()) path->push_back('\\');
    path->append(name);
    return true;
}

bool MeshArchive::Read(uint32_t i, std::vector<uint8_t>* out, std::string* error) const {
    out->clear();
    bsa::Entry e;
    bsa::Status s = impl_->reader.entry(i, e);
    if (s == bsa::Status::Ok) s = impl_->reader.read(e, *out, static_cast<size_t>(kMaxMeshBytes));
    if (s != bsa::Status::Ok) {
        out->clear();
        if (error) *error = std::string("bsa: ") + bsa::to_string(s);
        return false;
    }
    return true;
}

FindStatus MeshArchive::Find(const std::string& path, std::vector<uint8_t>* out, std::string* error) const {
    out->clear();
    bsa::Entry e;
    bsa::Status s = impl_->reader.find(path, e);
    if (s == bsa::Status::NotFound) return FindStatus::NotFound;
    if (s == bsa::Status::Ok) s = impl_->reader.read(e, *out, static_cast<size_t>(kMaxMeshBytes));
    if (s == bsa::Status::Ok) return FindStatus::Found;
    out->clear();
    if (error) *error = std::string("bsa: ") + bsa::to_string(s);
    return FindStatus::Error;
}

bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>* out, std::string* error) {
    out->clear();
    std::error_code ec;
    uint64_t size = fs::file_size(fs::path(path), ec);
    if (ec) {
        if (error) *error = "cannot read " + Narrow(path) + ": " + ec.message();
        return false;
    }
    if (size > kMaxMeshBytes) {
        if (error) *error = Narrow(path) + " is " + std::to_string(size) + " bytes, over the " + std::to_string(kMaxMeshBytes) + " a mesh may be";
        return false;
    }
    std::ifstream f(fs::path(path), std::ios::binary);
    out->resize(static_cast<size_t>(size));
    if (size) f.read(reinterpret_cast<char*>(out->data()), static_cast<std::streamsize>(size));
    if (!f || static_cast<uint64_t>(f.gcount()) != size) {
        out->clear();
        if (error) *error = "cannot read " + Narrow(path) + ": the read stopped early";
        return false;
    }
    return true;
}

std::string NormalizeMeshPath(const std::string& utf8) {
    std::string p = utf8;
    for (auto& c : p) {
        if (c == '/') c = '\\';
        else c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    for (;;) {
        if (p.rfind(".\\", 0) == 0) p.erase(0, 2);
        else if (!p.empty() && p[0] == '\\') p.erase(0, 1);
        else if (p.rfind("data\\", 0) == 0) p.erase(0, 5);
        else break;
    }
    return p;
}

std::vector<std::wstring> GameArchiveOrder(const std::wstring& dataDir, const std::wstring& loadOrder,
                                           std::vector<std::wstring>* unloaded) {
    // The archives in the data folder: lower-case name -> real name.
    std::map<std::wstring, std::wstring> present;
    std::error_code ec;
    for (fs::directory_iterator it(dataDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (Lower(it->path().extension().wstring()) == L".bsa") present[Lower(it->path().filename().wstring())] = it->path().filename().wstring();
    }
    std::vector<std::wstring> order;
    std::set<std::wstring> used;
    auto add = [&](const std::wstring& lowerName) {
        auto it = present.find(lowerName);
        if (it != present.end() && used.insert(lowerName).second) order.push_back(it->second);
    };
    // sResourceArchiveList and sResourceArchiveList2 of the game's own ini.
    for (const wchar_t* n : {L"skyrim - misc.bsa", L"skyrim - shaders.bsa", L"skyrim - interface.bsa", L"skyrim - animations.bsa",
                             L"skyrim - meshes0.bsa", L"skyrim - meshes1.bsa", L"skyrim - sounds.bsa", L"skyrim - voices_en0.bsa",
                             L"skyrim - textures0.bsa", L"skyrim - textures1.bsa", L"skyrim - textures2.bsa", L"skyrim - textures3.bsa",
                             L"skyrim - textures4.bsa", L"skyrim - textures5.bsa", L"skyrim - textures6.bsa", L"skyrim - textures7.bsa",
                             L"skyrim - textures8.bsa"})
        add(n);
    // Plugins in load order.
    std::vector<std::wstring> plugins = {L"skyrim.esm", L"update.esm", L"dawnguard.esm", L"hearthfires.esm", L"dragonborn.esm"};
    for (const auto& l : ReadLines(fs::path(dataDir).parent_path() / L"Skyrim.ccc")) {
        if (!l.empty() && l[0] != '#') plugins.push_back(Lower(Widen(l)));
    }
    if (!loadOrder.empty()) {
        for (const auto& l : ReadLines(fs::path(loadOrder))) {
            if (l.empty() || l[0] != '*') continue;  // a plugin without the star is off
            plugins.push_back(Lower(Widen(l.substr(1))));
        }
    }
    for (const auto& p : plugins) {
        std::wstring stem = fs::path(p).stem().wstring();
        add(stem + L".bsa");
        add(stem + L" - textures.bsa");  // the only other archive the game loads for a plugin
    }
    size_t loaded = order.size();
    for (const auto& kv : present) {
        if (used.count(kv.first)) continue;
        order.push_back(kv.second);
    }
    if (unloaded) unloaded->assign(order.begin() + static_cast<std::ptrdiff_t>(loaded), order.end());
    return order;
}

ReadStatus ReadMesh(const ReadOptions& opt, const std::wstring& spec, std::vector<uint8_t>* out, std::string* where,
                    std::string* error, std::vector<std::string>* candidates) {
    out->clear();
    auto fail = [&](ReadStatus st, const std::string& why) {
        if (error) *error = why;
        return st;
    };
    // <archive>.bsa:<path>
    const std::wstring low = Lower(spec);
    size_t at = low.find(L".bsa:");
    if (at != std::wstring::npos) {
        fs::path ap(spec.substr(0, at + 4));
        const std::string inner = NormalizeMeshPath(Narrow(spec.substr(at + 5)));
        if (ap.is_relative()) {
            std::error_code ec;
            fs::path here = fs::absolute(ap, ec), under = opt.dataDir.empty() ? fs::path() : fs::path(opt.dataDir) / ap;
            const bool hereOk = !ec && IsFile(here), underOk = !under.empty() && IsFile(under);
            if (hereOk && underOk && !SameFile(here, under)) {
                if (candidates) {
                    candidates->push_back(Narrow(here.wstring()));
                    candidates->push_back(Narrow(under.wstring()));
                }
                return fail(ReadStatus::Ambiguous, Narrow(ap.wstring()) + " exists under the current folder and under the Data folder; give a full path");
            }
            if (underOk) ap = under;
            else if (hereOk) ap = here;
        }
        MeshArchive a;
        std::string err;
        if (!a.Open(ap.wstring(), &err)) return fail(ReadStatus::ReadError, Narrow(ap.wstring()) + ": " + err);
        FindStatus fs_ = a.Find(inner, out, &err);
        if (fs_ == FindStatus::NotFound) return fail(ReadStatus::NotFound, inner + " is not in " + Narrow(ap.wstring()));
        if (fs_ == FindStatus::Error) return fail(ReadStatus::ReadError, inner + " in " + Narrow(ap.wstring()) + " cannot be read: " + err);
        if (where) *where = Narrow(ap.wstring()) + ":" + inner;
        return ReadStatus::Ok;
    }
    // A file on disk: absolute as given; a relative one under the current folder and under the Data folder.
    fs::path given(spec);
    std::vector<fs::path> hits;
    if (given.is_absolute()) {
        if (IsFile(given)) hits.push_back(given);
    } else {
        std::error_code ec;
        fs::path here = fs::absolute(given, ec);
        if (!ec && IsFile(here)) hits.push_back(here);
        if (!opt.dataDir.empty()) {
            fs::path under = fs::path(opt.dataDir) / given;
            if (IsFile(under) && (hits.empty() || !SameFile(hits[0], under))) hits.push_back(under);
        }
    }
    if (hits.size() > 1) {
        if (candidates)
            for (const auto& h : hits) candidates->push_back(Narrow(h.wstring()));
        return fail(ReadStatus::Ambiguous, Narrow(spec) + " exists under the current folder and under the Data folder; give a full path");
    }
    if (hits.size() == 1) {
        std::string err;
        if (!ReadWholeFile(hits[0].wstring(), out, &err)) return fail(ReadStatus::ReadError, err);
        if (where) *where = Narrow(hits[0].wstring());
        return ReadStatus::Ok;
    }
    // Not loose: the archives of the Data folder.
    if (!opt.dataDir.empty()) {
        const std::string inner = NormalizeMeshPath(Narrow(spec));
        std::vector<std::wstring> order = GameArchiveOrder(opt.dataDir, opt.loadOrder);
        std::vector<std::wstring> unloaded;
        GameArchiveOrder(opt.dataDir, opt.loadOrder, &unloaded);
        std::set<std::wstring> unloadedSet(unloaded.begin(), unloaded.end());
        std::vector<std::wstring> holders;  // in game order
        for (const auto& name : order) {
            MeshArchive a;
            std::string err;
            if (!a.Open((fs::path(opt.dataDir) / name).wstring(), &err)) continue;  // not a readable archive: not a holder
            std::vector<uint8_t> tmp;
            FindStatus st = a.Find(inner, &tmp, &err);
            if (st == FindStatus::Error)
                return fail(ReadStatus::ReadError, inner + " in " + Narrow(name) + " cannot be read: " + err);
            if (st == FindStatus::Found) holders.push_back(name);
        }
        if (holders.empty()) return fail(ReadStatus::NotFound, Narrow(spec) + " is neither a file nor in an archive of the Data folder");
        std::wstring chosen;
        if (holders.size() == 1) {
            chosen = holders[0];
        } else {
            std::wstring winner;
            for (const auto& h : holders)
                if (!unloadedSet.count(h)) winner = h;  // the last one the game loads
            if (opt.gameWinner && !winner.empty()) {
                chosen = winner;
            } else {
                if (candidates)
                    for (const auto& h : holders) candidates->push_back(Narrow(h) + ":" + inner + (h == winner ? "  (the game loads this one last)" : ""));
                const std::string n = std::to_string(holders.size());
                if (opt.gameWinner && opt.loadOrder.empty())
                    return fail(ReadStatus::Ambiguous, inner + " is in " + n + " archives, and without --load-order no plugin loads any of them by name, so the game's winner cannot be told; give --load-order <plugins.txt> or name an archive (archive.bsa:path)");
                if (opt.gameWinner)
                    return fail(ReadStatus::Ambiguous, inner + " is in " + n + " archives, but no plugin of the load order loads any of them by name; name an archive (archive.bsa:path)");
                return fail(ReadStatus::Ambiguous, inner + " is in " + n + " archives; name one (archive.bsa:path) or ask for the one the game loads last (--game-winner, with --load-order)");
            }
        }
        MeshArchive a;
        std::string err;
        if (!a.Open((fs::path(opt.dataDir) / chosen).wstring(), &err)) return fail(ReadStatus::ReadError, Narrow(chosen) + ": " + err);
        if (a.Find(inner, out, &err) != FindStatus::Found) return fail(ReadStatus::ReadError, inner + " in " + Narrow(chosen) + " cannot be read: " + err);
        if (where) *where = Narrow((fs::path(opt.dataDir) / chosen).wstring()) + ":" + inner;
        return ReadStatus::Ok;
    }
    return fail(ReadStatus::NotFound, Narrow(spec) + " is not a file (no Data folder given for archives)");
}

}  // namespace nif
}  // namespace skqe
