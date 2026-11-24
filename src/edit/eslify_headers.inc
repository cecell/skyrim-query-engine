// check-headers (included at the end of eslify.cpp): the plugins whose header is older than 1.709 and that hold FormID
// values below 0x800 under an index that is not Skyrim.esm's. The game reads those as Skyrim.esm forms.

#include <atomic>
#include <thread>

namespace skqe::edit {
namespace {

// A value seen in a plugin before it is classified.
struct RawHeaderHit {
    uint32_t recordForm;
    std::string recordType, path;
    uint32_t value;
};

struct HeaderScan {
    bool ok = false;
    std::string error;
    float hedr = 0;
    std::vector<std::string> masters;  // UTF-8
    std::vector<RawHeaderHit> hits;
};

// What a plugin that other plugins name has to say: its header version and its own object IDs.
struct NamedPlugin {
    bool present = false;
    std::string disk;
    float hedr = 0;
    bool loaded = false;
    std::unordered_set<uint32_t> own;
    std::unique_ptr<Plugin> plugin;  // kept for Skyrim.esm (its types and editor IDs)
};

void ScanHeaderPlugin(const std::wstring& path, const PatternCatalog& catalog, HeaderScan* out) {
    auto pl = Plugin::Open(path, catalog, &out->error);
    if (!pl) return;
    out->ok = true;
    out->hedr = pl->info().version;
    out->masters = pl->mastersUtf8();
    // A plugin without a master cannot name another plugin: its index 0 is itself, and the low IDs it uses are the
    // engine's own (0x14 is the player reference), not stray values.
    if (out->hedr >= kHedr171 || out->masters.empty()) return;
    int skyrim = -1;
    IsMaster(out->masters, "Skyrim.esm", &skyrim);
    const uint32_t own = static_cast<uint32_t>(out->masters.size());
    std::string recType;
    uint32_t recForm = 0;
    auto note = [&](uint32_t value, const std::string& path2) {
        const uint32_t hi = value >> 24, obj = value & 0xFFFFFF;
        // Object 0 is a null reference, not a form. An index above the master list names nothing.
        if (obj == 0 || obj >= 0x800 || hi > own || static_cast<int>(hi) == skyrim) return;
        out->hits.push_back({recForm, recType, path2, value});
    };
    Plugin::FormIdMap cb = [&](uint32_t fid, const std::string& p) -> Value {
        note(fid, p);
        return Value();
    };
    for (size_t i = 1; i < pl->records().size(); ++i) {
        const Record& r = pl->records()[i];
        recType = r.type;
        recForm = r.formId;
        note(r.formId, "(record FormID)");
        pl->Fields(r, &cb);
    }
}

}  // namespace

bool CheckHeaders(const std::wstring& data, const std::unordered_set<std::string>* only, const PatternCatalog& catalog, HeaderReport* out,
                  std::string* error) {
    *out = HeaderReport{};
    // Every plugin file of the folder: lower-case name -> the name as the disk spells it.
    std::map<std::string, std::string> disk;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(data), ec)) {
        std::error_code e2;
        if (!e.is_regular_file(e2)) continue;
        const std::string ext = Lower(Narrow(e.path().extension().wstring()));
        if (ext != ".esp" && ext != ".esm" && ext != ".esl") continue;
        const std::string name = Narrow(e.path().filename().wstring());
        disk[Lower(name)] = name;
    }
    if (ec) {
        *error = "cannot list " + Narrow(data);
        return false;
    }
    std::vector<std::string> names;  // lower-case, to read
    for (const auto& [low, name] : disk)
        if (!only || only->count(low)) names.push_back(low);

    // Phase 1, in parallel: every header; the low values of the old ones.
    std::vector<HeaderScan> scans(names.size());
    std::atomic<size_t> next{0};
    auto work = [&]() {
        for (size_t i; (i = next++) < names.size();) ScanHeaderPlugin(data + L"\\" + Wide(disk[names[i]]), catalog, &scans[i]);
    };
    unsigned nThreads = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < nThreads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();

    // The header version of every plugin of the folder (a named plugin need not be among those checked).
    std::unordered_map<std::string, NamedPlugin> named;
    for (size_t i = 0; i < names.size(); ++i)
        if (scans[i].ok) {
            NamedPlugin& n = named[names[i]];
            n.present = true;
            n.disk = disk[names[i]];
            n.hedr = scans[i].hedr;
        }
    auto namedOf = [&](const std::string& lowName) -> NamedPlugin& {
        auto it = named.find(lowName);
        if (it == named.end()) {
            NamedPlugin& n = named[lowName];
            auto d = disk.find(lowName);
            if (d != disk.end()) {
                std::string err;
                auto pl = Plugin::Open(data + L"\\" + Wide(d->second), catalog, &err);
                if (pl) {
                    n.present = true;
                    n.disk = d->second;
                    n.hedr = pl->info().version;
                }
            }
            return n;
        }
        return it->second;
    };
    auto load = [&](NamedPlugin& n) {
        if (n.loaded) return;
        n.loaded = true;
        if (!n.present) return;
        std::string err;
        n.plugin = Plugin::Open(data + L"\\" + Wide(n.disk), catalog, &err);
        if (!n.plugin) {
            n.present = false;
            return;
        }
        const uint32_t self = static_cast<uint32_t>(n.plugin->masters().size());
        for (size_t i = 1; i < n.plugin->records().size(); ++i) {
            const uint32_t f = n.plugin->records()[i].formId;
            if ((f >> 24) == self) n.own.insert(f & 0xFFFFFF);
        }
    };

    for (size_t i = 0; i < names.size(); ++i) {
        const HeaderScan& s = scans[i];
        if (!s.ok) {
            out->problems.push_back(disk[names[i]] + ": " + s.error);
            continue;
        }
        ++out->read;
        if (s.hedr >= kHedr171) continue;
        ++out->older;
        if (s.hits.empty()) continue;
        HeaderPlugin hp;
        hp.name = disk[names[i]];
        hp.hedr = s.hedr;
        for (const RawHeaderHit& h : s.hits) {
            HeaderValue v;
            v.recordForm = h.recordForm;
            v.recordType = h.recordType;
            v.fieldPath = h.path;
            v.value = h.value;
            const uint32_t hi = h.value >> 24, obj = h.value & 0xFFFFFF;
            const std::string target = hi < s.masters.size() ? s.masters[hi] : hp.name;
            NamedPlugin& np = namedOf(Lower(target));
            v.named = np.present ? np.disk : target;
            v.namedPresent = np.present;
            v.namedHedr = np.hedr;
            bool broken = false;
            if (np.present && np.hedr >= kHedr171) {
                load(np);
                broken = np.present && np.own.count(obj);
            }
            if (broken) {
                v.status = HeaderValue::Broken;
            } else {
                NamedPlugin& sky = namedOf("skyrim.esm");
                load(sky);
                if (sky.present && sky.own.count(obj)) {
                    v.status = HeaderValue::AsSkyrim;
                    // Skyrim.esm's own records carry its own index (it has no master).
                    if (const Record* r = sky.plugin->Find((static_cast<uint32_t>(sky.plugin->masters().size()) << 24) | obj)) {
                        v.skyrimType = r->type;
                        Plugin::SigFilter want = [](const std::string& sig) { return sig == "EDID"; };
                        for (const Field& f : sky.plugin->Fields(*r, nullptr, &want))
                            if (f.sig == "EDID" && f.value.IsString()) v.skyrimEdid = f.value.AsString();
                    }
                } else {
                    v.status = HeaderValue::Nothing;
                }
            }
            hp.values.push_back(std::move(v));
        }
        out->plugins.push_back(std::move(hp));
    }
    return true;
}

}  // namespace skqe::edit
