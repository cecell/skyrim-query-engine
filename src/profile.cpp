#include "profile.h"
#include "side_files.h"

#include "platform/platform.h"
#include "platform/fs.h"

#include <cstring>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <set>

#include "record_diff.h"
#include "itm.h"

namespace skqe::profile {

namespace fs = std::filesystem;
using recdiff::SigMap;

const char* KindName(MasterKind k) {
    switch (k) {
        case MasterKind::Bethesda: return "bethesda";
        case MasterKind::CreationClub: return "cc";
        case MasterKind::Mod: return "mod";
    }
    return "mod";
}

namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::wstring Widen1252(const std::string& s) {
    return platform::From1252(s);
}

std::string Narrow(const std::wstring& w) {
    return platform::ToUtf8(w);
}

std::wstring LowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool IEquals(const std::string& a, const std::string& b) { return Lower(a) == Lower(b); }

bool FileExists(const std::wstring& p) { return platform::IsFile(p); }

bool ReadAll(const std::wstring& p, std::vector<uint8_t>* out) {
    std::ifstream f(skqe::platform::ResolveCase(p), std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool SameBytes(const std::wstring& a, const std::wstring& b) {
    std::error_code ec;
    const auto sa = skqe::pfs::file_size(a, ec);
    if (ec) return false;
    const auto sb = skqe::pfs::file_size(b, ec);
    if (ec || sa != sb) return false;
    std::ifstream fa(skqe::platform::ResolveCase(a), std::ios::binary), fb(skqe::platform::ResolveCase(b), std::ios::binary);
    if (!fa || !fb) return false;
    std::vector<char> x(1 << 20), y(1 << 20);
    while (fa && fb) {
        fa.read(x.data(), x.size());
        fb.read(y.data(), y.size());
        if (fa.gcount() != fb.gcount() || memcmp(x.data(), y.data(), static_cast<size_t>(fa.gcount())) != 0) return false;
        if (fa.gcount() == 0) break;
    }
    return true;
}

const std::set<std::string>& RefTypes() {
    static const std::set<std::string> s = {"REFR", "ACHR", "PGRE", "PMIS", "PBEA", "PFLA", "PCON", "PBAR", "PARW", "PHZD"};
    return s;
}

const std::set<std::string>& BaseMasters() {
    static const std::set<std::string> s = {"skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm"};
    return s;
}

std::string Hex6(uint32_t v) {
    char b[16];
    snprintf(b, sizeof(b), "%06X", v & 0xFFFFFF);
    return b;
}

std::string Join(const std::vector<std::string>& v, const char* sep) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) s += (i ? sep : "") + v[i];
    return s;
}

}  // namespace

// ---- the profiler -------------------------------------------------------------------------------------------------

struct Profiler::Impl {
    const PatternCatalog& cat;
    Options opt;
    std::set<std::string> ccc;
    bool haveCcc = false;
    std::shared_ptr<MasterCache> masters;  // Options::masterCache, else a cache of this Profiler's own
    std::set<std::string> ambiguous;
    std::map<std::wstring, bool> sameCache;

    Impl(const PatternCatalog& c, Options o) : cat(c), opt(std::move(o)) {
        masters = opt.masterCache ? opt.masterCache : std::make_shared<MasterCache>(cat, opt.masterCacheBytes);
        if (!opt.cccPath.empty()) {
            std::ifstream f(skqe::platform::ResolveCase(opt.cccPath));
            std::string line;
            while (std::getline(f, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) ccc.insert(Lower(line));
            }
            haveCcc = !ccc.empty();
        }
    }

    MasterKind KindOf(const std::string& name) const {
        const std::string l = Lower(name);
        if (BaseMasters().count(l)) return MasterKind::Bethesda;
        if (haveCcc) return ccc.count(l) ? MasterKind::CreationClub : MasterKind::Mod;
        const size_t sse = l.find("sse");
        if (l.rfind("cc", 0) == 0 && sse != std::string::npos && sse + 3 < l.size() && std::isdigit(static_cast<unsigned char>(l[sse + 3])))
            return MasterKind::CreationClub;
        return MasterKind::Mod;
    }

    // The file a master name stands for: the plugin's own folder first, then the data folders.
    bool Locate(const std::string& rawName, const std::wstring& ownDir, std::wstring* path, std::string* note) {
        if (rawName.find_first_of("\\/:") != std::string::npos || rawName.find("..") != std::string::npos) {
            *note += (note->empty() ? "" : "; ") + std::string("master name with a path: not looked for");
            return false;
        }
        const std::wstring w = Widen1252(rawName);
        std::vector<std::wstring> cands;
        std::set<std::wstring> seen;
        auto tryDir = [&](const std::wstring& dir) {
            if (dir.empty()) return;
            std::wstring p = dir;
            if (p.back() != L'\\' && p.back() != L'/') p += platform::kSep;
            p += w;
            if (FileExists(p) && seen.insert(LowerW(fs::path(p).lexically_normal().wstring())).second) cands.push_back(p);
        };
        tryDir(ownDir);
        for (const auto& d : opt.dataDirs) tryDir(d);
        if (cands.empty()) return false;
        *path = cands[0];
        for (size_t i = 1; i < cands.size(); ++i) {
            std::error_code ec;
            const std::wstring key = LowerW(cands[0]) + L"|" + LowerW(cands[i]) + L"|" + std::to_wstring(static_cast<unsigned long long>(skqe::pfs::file_size(cands[0], ec))) + L"|" +
                                     std::to_wstring(static_cast<unsigned long long>(skqe::pfs::file_size(cands[i], ec))) + L"|" + std::to_wstring(static_cast<long long>(skqe::pfs::last_write_time(cands[0], ec).time_since_epoch().count())) + L"|" +
                                     std::to_wstring(static_cast<long long>(skqe::pfs::last_write_time(cands[i], ec).time_since_epoch().count()));
            auto it = sameCache.find(key);
            if (it == sameCache.end()) it = sameCache.emplace(key, SameBytes(cands[0], cands[i])).first;
            if (!it->second) {
                const std::string n = rawName + ": " + Narrow(cands[0]) + " (used) and " + Narrow(cands[i]) + " differ";
                *note += (note->empty() ? "" : "; ") + n;
                ambiguous.insert(n);
            }
        }
        return true;
    }

    std::shared_ptr<const Plugin> OpenCached(const std::wstring& path, std::string* err) { return masters->Get(path, err); }
};

Profiler::Profiler(const PatternCatalog& c, Options o) : impl_(new Impl(c, std::move(o))) {}
Profiler::~Profiler() = default;

std::vector<std::string> Profiler::TakeAmbiguous() {
    std::vector<std::string> out(impl_->ambiguous.begin(), impl_->ambiguous.end());
    impl_->ambiguous.clear();
    return out;
}

namespace {

struct Counts {
    std::map<std::string, uint32_t> sigs;  // signature -> overrides
};

void FinishType(TypeRow* t, const Options& opt, uint32_t resolved) {
    std::vector<SigRow> changed;
    for (auto& s : t->sigs)
        if (s.signature != "(identical)") changed.push_back(s);
    std::sort(t->sigs.begin(), t->sigs.end(), [](const SigRow& a, const SigRow& b) {
        return a.count != b.count ? a.count > b.count : a.signature < b.signature;
    });
    for (auto& s : t->sigs) s.share = resolved ? static_cast<double>(s.count) / resolved : 0;
    std::sort(changed.begin(), changed.end(), [](const SigRow& a, const SigRow& b) {
        return a.count != b.count ? a.count > b.count : a.signature < b.signature;
    });
    uint32_t n = 0;
    for (const auto& s : changed) n += s.count;
    t->changed = n;
    if (changed.empty()) return;
    t->topSignature = changed[0].signature;
    t->topShare = static_cast<double>(changed[0].count) / n;
    for (int pct : {75, 90}) {
        uint32_t cum = 0, sigs = 0;
        std::set<std::string> fields;
        for (const auto& s : changed) {
            cum += s.count, ++sigs;
            for (auto& f : recdiff::Split(s.signature, '|')) fields.insert(f);
            if (cum * 100ull >= static_cast<uint64_t>(pct) * n) break;
        }
        const bool focused = n >= opt.focusMinOverrides && (changed[0].count * 100ull >= static_cast<uint64_t>(pct) * n || fields.size() <= opt.focusMaxFields);
        if (pct == 75) t->cover75Sigs = sigs, t->cover75Fields = static_cast<uint32_t>(fields.size()), t->focused75 = focused;
        else t->cover90Sigs = sigs, t->cover90Fields = static_cast<uint32_t>(fields.size()), t->focused90 = focused;
    }
}

}  // namespace

bool Profiler::Run(const std::wstring& path, Profile* out, std::string* error) {
    const auto t0 = std::chrono::steady_clock::now();
    *out = Profile();
    out->path = path;
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring ownDir = slash == std::wstring::npos ? L"" : path.substr(0, slash + 1);
    out->name = Narrow(path.substr(slash == std::wstring::npos ? 0 : slash + 1));
    Impl& I = *impl_;
    std::string err;
    std::unique_ptr<Plugin> self = Plugin::Open(path, I.cat, &err);
    if (!self) {
        out->error = err;
        *error = err;
        return false;
    }
    const Plugin& P = *self;
    out->size = P.size();
    out->esm = P.info().esm;
    out->esl = P.info().light;
    out->localized = P.localized();

    // Masters.
    const auto& rawMasters = P.masters();
    const auto names = P.mastersUtf8();
    const size_t M = rawMasters.size();
    std::vector<std::shared_ptr<const Plugin>> mp(M);
    for (size_t i = 0; i < M; ++i) {
        MasterRow row;
        row.name = names[i];
        row.kind = I.KindOf(names[i]);
        std::wstring mpath;
        if (I.Locate(rawMasters[i], ownDir, &mpath, &row.note)) {
            std::string e2;
            mp[i] = I.OpenCached(mpath, &e2);
            row.found = mp[i] != nullptr;
            row.path = mpath;
            if (!mp[i]) row.note += (row.note.empty() ? "" : "; ") + e2;
        }
        if (!row.found) ++out->mastersMissing;
        if (!row.note.empty() && row.found) ++out->mastersAmbiguous;
        out->masters.push_back(std::move(row));
    }
    // map[j][i]: the FormID index that master j uses for the owner the plugin knows as master i (-1: j does not know it).
    std::vector<std::vector<int>> idxIn(M, std::vector<int>(M, -1));
    for (size_t j = 0; j < M; ++j) {
        if (!mp[j]) continue;
        const auto& jm = mp[j]->masters();
        for (size_t i = 0; i < M; ++i) {
            if (IEquals(rawMasters[i], mp[j]->name())) idxIn[j][i] = static_cast<int>(jm.size());
            else
                for (size_t k = 0; k < jm.size(); ++k)
                    if (IEquals(rawMasters[i], jm[k])) {
                        idxIn[j][i] = static_cast<int>(k);
                        break;
                    }
        }
    }

    // The masters in load order (the last one that has a record wins).
    std::vector<size_t> byLoad(M);
    {
        std::map<std::string, size_t> rank;
        for (size_t k = 0; k < I.opt.loadOrder.size(); ++k) rank.emplace(Lower(I.opt.loadOrder[k]), k + 1);
        std::vector<size_t> key(M, 0);
        for (size_t k = 0; k < M; ++k) {
            auto it = rank.find(Lower(names[k]));
            key[k] = it == rank.end() ? 0 : it->second;
            byLoad[k] = k;
        }
        std::stable_sort(byLoad.begin(), byLoad.end(), [&](size_t a, size_t b) { return key[a] < key[b]; });
    }

    // The plugins that are loaded (a FormID into another one skips a record for a tag); empty without a load order.
    std::set<std::string> activeNames;
    if (!I.opt.loadOrder.empty()) {
        for (const auto& n : I.opt.loadOrder) activeNames.insert(Lower(n));
        activeNames.insert(Lower(P.nameUtf8()));
    }

    std::map<std::string, TypeRow> types;
    std::map<std::string, std::map<std::string, uint32_t>> sigCounts;
    std::map<std::string, uint32_t> resolvedOf;  // type -> non-deleted resolved overrides
    std::map<std::string, TagRow> tagRows, possibleRows;
    std::map<std::string, std::map<std::string, std::set<std::string>>> sigTags;  // type -> signature -> tags fired
    std::map<std::pair<std::string, std::string>, UncoveredRow> uncov;
    std::map<std::string, std::map<std::string, bool>> sigUncovered;
    std::map<std::string, std::pair<uint32_t, uint32_t>> uncovPerType;  // with / all uncovered
    std::map<uint32_t, CellRow> cells;  // by the cell's stored FormID
    std::map<uint32_t, std::set<uint32_t>> worldCells;
    recdiff::DiffStats stats;
    std::vector<uint64_t> ownerCounts(M, 0);
    const auto& recs = P.records();

    for (size_t ri = 1; ri < recs.size(); ++ri) {
        const Record& r = recs[ri];
        TypeRow& tr = types[r.type];
        tr.type = r.type;
        ++tr.total;
        ++out->records;
        const bool deleted = (r.flags & 0x20) != 0;
        if (deleted) ++tr.deleted, ++out->deleted;
        const size_t idx = r.formId >> 24;
        if (idx > M) {
            ++out->badOwnerIndex;
            continue;
        }
        if (idx == M) {
            ++tr.added, ++out->added;
            if (RefTypes().count(r.type) && r.parent) {
                ++out->newRefs;
                ++out->newRefTypes[r.type];
                CellRow& c = cells[r.parent];
                ++c.refs[r.type];
            }
            continue;
        }
        ++tr.overrides, ++out->overrides;
        if (deleted) continue;  // nothing to compare
        // The winning copy among the masters: the last one in load order. A master that is missing, and loads after the
        // copy found (or where no copy was found), may have supplied the copy: then the base is unknown, not guessed.
        const Plugin* bp = nullptr;
        const Record* br = nullptr;
        size_t foundAt = 0;
        bool missingLater = false, anyMissing = false;
        for (size_t oi = M; oi-- > 0;) {
            const size_t j = byLoad[oi];
            if (!mp[j]) {
                if (j != idx) anyMissing = true;
                if (!br && j != idx) missingLater = true;
                continue;
            }
            if (I.opt.baseDefining && j != idx) continue;
            if (br || idxIn[j][idx] < 0) continue;
            if (const Record* c = mp[j]->Find((static_cast<uint32_t>(idxIn[j][idx]) << 24) | (r.formId & 0xFFFFFF))) {
                bp = mp[j].get(), br = c, foundAt = j;
            }
        }
        auto noteBase = [&](const char* why) {
            ++tr.baseUnknown, ++out->baseUnknown, ++ownerCounts[idx];
            if (out->unresolvedSamples.size() < 5) out->unresolvedSamples.push_back(P.FormKey(r.formId) + " [" + r.type + "] " + why);
        };
        if (!mp[idx]) {
            ++tr.unresolved, ++out->unresolved, ++ownerCounts[idx];
            if (out->unresolvedSamples.size() < 5) out->unresolvedSamples.push_back(P.FormKey(r.formId) + " [" + r.type + "] its master was not found");
            continue;
        }
        if (!br) {
            // The owner master is here and has no such record. Another master may have it (or a missing one may): the base
            // is unknown. Only when every master is here and none has it does the plugin add the record under that master's index.
            bool other = false;
            if (I.opt.baseDefining)
                for (size_t j = 0; j < M && !other; ++j)
                    other = j != idx && mp[j] && idxIn[j][idx] >= 0 &&
                            mp[j]->Find((static_cast<uint32_t>(idxIn[j][idx]) << 24) | (r.formId & 0xFFFFFF));
            if (other) {
                noteBase("another master than the owner has the record");
                continue;
            }
            if (anyMissing && !I.opt.baseDefining) {
                noteBase("a master that may have supplied the record is missing");
                continue;
            }
            ++tr.injected, ++out->injected;
            if (RefTypes().count(r.type) && r.parent) {
                ++out->newRefs;
                ++out->newRefTypes[r.type];
                ++cells[r.parent].refs[r.type];
            }
            continue;
        }
        if (missingLater && !I.opt.baseDefining) {
            noteBase("a master that loads after the copy found is missing");
            continue;
        }
        if (!out->masters[foundAt].note.empty()) {
            noteBase("the master with the copy is ambiguous (two different files)");
            continue;
        }
        ++ownerCounts[idx];
        SigMap so, sb;
        if (!recdiff::Decode(P, r, &so) || !recdiff::Decode(*bp, *br, &sb)) {
            ++tr.unresolved, ++out->unresolved;
            if (out->unresolvedSamples.size() < 5) out->unresolvedSamples.push_back(P.FormKey(r.formId) + " [" + r.type + "] a record could not be read");
            continue;
        }
        std::vector<std::string> changed = recdiff::ChangedFields(so, sb, &stats);
        ++resolvedOf[r.type];
        const std::string sig = changed.empty() ? "(identical)" : Join(changed, "|");
        ++sigCounts[r.type][sig];
        if (changed.empty()) ++tr.unchanged, ++out->unchanged;
        else ++out->changedOverrides;
        if (I.opt.tags && !changed.empty()) {
            size_t n = 0;
            for (const auto& c : changed) {
                if (I.opt.tags->Covers(r.type, c)) continue;
                ++n;
                UncoveredRow& u = uncov[{r.type, c}];
                if (u.records++ == 0) {
                    u.type = r.type, u.field = c;
                    u.example = P.FormKey(r.formId);
                    auto e = so.find("EDID");
                    if (e != so.end() && !e->second.empty() && e->second[0].IsString()) u.example += " " + e->second[0].AsString();
                    if (c == "<flags>") {
                        char b[40];
                        snprintf(b, sizeof(b), "%08X", br->flags), u.oldValue = b;
                        snprintf(b, sizeof(b), "%08X", r.flags), u.newValue = b;
                    } else {
                        auto dump = [&](const SigMap& m) {
                            auto v = recdiff::Pick(m, c);
                            if (v.empty()) return std::string("(absent)");
                            std::string d = v.size() == 1 ? recdiff::Dump(v[0]) : recdiff::Dump(Value::List(v));
                            return d.size() > 160 ? d.substr(0, 160) + "..." : d;
                        };
                        u.oldValue = dump(sb), u.newValue = dump(so);
                    }
                }
            }
            if (n) ++out->withUncovered, ++uncovPerType[r.type].first;
            if (n == changed.size()) ++out->allUncovered, ++uncovPerType[r.type].second;
        }
        if (I.opt.tags && !(r.flags & 0x1000u) && I.opt.tags->RulesFor(r.type)) {  // an ignored record is no source
            std::set<std::string> fired;
            std::string recText;
            // Every master's own copy of the record, in master list order (the default table asks whether the plugin differs from any).
            // The winning copy (sb) is already decoded: it is used where it is, not copied; the other masters' copies are decoded into
            // `copies` (reserved, so the pointers stay valid).
            std::vector<SigMap> copies;
            bashtags::EvalContext ctx;
            if (I.opt.tags->anyMaster()) {
                copies.reserve(M);
                ctx.bases.reserve(M);
                for (size_t j = 0; j < M; ++j) {
                    if (!mp[j] || idxIn[j][idx] < 0) continue;
                    const Record* c = mp[j]->Find((static_cast<uint32_t>(idxIn[j][idx]) << 24) | (r.formId & 0xFFFFFF));
                    if (!c) continue;
                    if (j == foundAt) {
                        ctx.bases.push_back(&sb);
                        continue;
                    }
                    copies.emplace_back();
                    if (recdiff::Decode(*mp[j], *c, &copies.back())) ctx.bases.push_back(&copies.back());
                    else copies.pop_back();
                }
            }
            if (ctx.bases.empty()) ctx.bases.push_back(&sb);
            ctx.winner = &sb;
            ctx.active = activeNames.empty() ? nullptr : &activeNames;
            std::set<std::string> firedPossible;
            bashtags::Evaluate(*I.opt.tags, r.type, so, ctx, [&](const bashtags::Evidence& ev) {
                if (ev.possible) {
                    TagRow& t = possibleRows[ev.tag];
                    if (t.tag.empty()) t.order = static_cast<uint32_t>(possibleRows.size());
                    t.tag = ev.tag;
                    if (firedPossible.insert(ev.tag).second) ++t.records;
                    if (t.evidence.size() < I.opt.evidencePerTag) {
                        std::string text = P.FormKey(r.formId) + " [" + r.type + "]";
                        t.evidence.push_back({text, ev});
                    }
                    return;
                }
                TagRow& t = tagRows[ev.tag];
                if (t.tag.empty()) t.order = static_cast<uint32_t>(tagRows.size());
                t.tag = ev.tag;
                if (fired.insert(ev.tag).second) ++t.records;
                sigTags[r.type][sig].insert(ev.tag);
                if (t.evidence.size() < I.opt.evidencePerTag) {
                    if (recText.empty()) {
                        recText = P.FormKey(r.formId);
                        auto e = so.find("EDID");
                        if (e != so.end() && !e->second.empty() && e->second[0].IsString()) recText += " " + e->second[0].AsString();
                        recText += " [" + r.type + "]";
                    }
                    t.evidence.push_back({recText, ev});
                }
            });
        }
    }
    out->unknownText = stats.unknownText;
    out->analyzerCompat = I.opt.tags && I.opt.tags->analyzerCompat();

    // Owners.
    for (size_t i = 0; i < M; ++i) {
        out->masters[i].overridden = ownerCounts[i];
        if (ownerCounts[i] && out->masters[i].kind != MasterKind::Bethesda) ++out->ownerMods;
    }
    out->patchLike = out->ownerMods >= 2;

    // New references: cells and worlds.
    {
        std::set<uint32_t> worlds;
        std::vector<CellRow> rows;
        for (auto& e : cells) {
            CellRow c = e.second;
            const Record* cr = P.Find(e.first);
            c.cell = P.FormKey(e.first);
            c.stored = e.first;
            c.newCell = (e.first >> 24) == M;
            if (cr && cr->parent) {
                c.world = P.FormKey(cr->parent);
                worlds.insert(cr->parent);
            } else {
                ++out->newRefInteriorCells;
            }
            rows.push_back(std::move(c));
        }
        out->newRefCells = static_cast<uint32_t>(rows.size());
        out->newRefWorlds = static_cast<uint32_t>(worlds.size());
        auto total = [](const CellRow& c) {
            uint32_t n = 0;
            for (auto& e : c.refs) n += e.second;
            return n;
        };
        std::sort(rows.begin(), rows.end(), [&](const CellRow& a, const CellRow& b) {
            const uint32_t x = total(a), y = total(b);
            return x != y ? x > y : a.cell < b.cell;
        });
        if (rows.size() > I.opt.maxCells) rows.resize(I.opt.maxCells);
        const Plugin::SigFilter wantEdid = [](const std::string& s) { return s == "EDID"; };
        for (auto& c : rows) {
            // The cell's EditorID, from this plugin (a new or an overriding cell record).
            if (const Record* cr = P.Find(c.stored)) {
                for (auto& f : P.Fields(*cr, nullptr, &wantEdid))
                    if (f.sig == "EDID" && f.value.IsString()) c.edid = f.value.AsString();
            }
        }
        out->cells = std::move(rows);
    }

    // Types, signatures, focus.
    for (auto& e : types) {
        TypeRow t = e.second;
        for (auto& s : sigCounts[e.first]) {
            SigRow sr;
            sr.signature = s.first;
            sr.count = s.second;
            sr.fields = s.first == "(identical)" ? 0 : static_cast<uint32_t>(recdiff::Split(s.first, '|').size());
            for (const auto& tg : sigTags[e.first][s.first]) sr.tags += (sr.tags.empty() ? "" : ";") + tg;
            if (I.opt.tags && s.first != "(identical)") {
                std::vector<std::string> un;
                for (const auto& f : recdiff::Split(s.first, '|'))
                    if (!I.opt.tags->Covers(e.first, f)) un.push_back(f);
                sr.uncovered = Join(un, "|");
                sr.allUncovered = un.size() == recdiff::Split(s.first, '|').size();
            }
            t.sigs.push_back(sr);
        }
        t.resolved = resolvedOf[e.first];
        t.withUncovered = uncovPerType[e.first].first, t.allUncovered = uncovPerType[e.first].second;
        FinishType(&t, I.opt, t.resolved);
        if (t.focused75) out->focused75Types.push_back(t.type);
        if (t.focused90) out->focused90Types.push_back(t.type);
        out->types.push_back(std::move(t));
    }
    std::sort(out->types.begin(), out->types.end(), [](const TypeRow& a, const TypeRow& b) {
        return a.total != b.total ? a.total > b.total : a.type < b.type;
    });
    if (!out->types.empty()) {
        out->topType = out->types[0].type;
        out->topTypeShare = static_cast<double>(out->types[0].total) / out->records;
        out->dominant50 = out->topTypeShare > 0.50;
        out->dominant75 = out->topTypeShare > 0.75;
        out->dominant90 = out->topTypeShare > 0.90;
    }
    for (auto& e : uncov) out->uncovered.push_back(std::move(e.second));
    std::sort(out->uncovered.begin(), out->uncovered.end(), [](const UncoveredRow& a, const UncoveredRow& b) {
        return a.records != b.records ? a.records > b.records : a.type != b.type ? a.type < b.type : a.field < b.field;
    });
    for (auto& e : possibleRows) out->possible.push_back(std::move(e.second));
    for (auto& e : tagRows) out->tags.push_back(std::move(e.second));
    std::sort(out->tags.begin(), out->tags.end(), [](const TagRow& a, const TagRow& b) { return a.order < b.order; });

    // ITM by the cleaning rules (the masters are loaded again, in their own reader).
    if (I.opt.itm && out->overrides > 0 && out->mastersMissing == 0) {
        if (!I.opt.itmMastersFolder.empty()) SetItmMastersFolder(I.opt.itmMastersFolder);
        ItmResult r = FindItms(path, I.cat);
        if (!I.opt.itmMastersFolder.empty()) SetItmMastersFolder(L"");
        if (r.ok && r.missingMasters.empty()) {
            out->itmKnown = true;
            std::map<std::string, uint32_t> per;
            for (auto& i : r.itms) ++per[i.type];
            for (auto& t : out->types) {
                auto it = per.find(t.type);
                t.itm = it == per.end() ? 0 : it->second;
                out->itm += t.itm;
            }
        }
    }
    Categorize(*out, &out->category, &out->categoryRule);
    out->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

// ---- categories ---------------------------------------------------------------------------------------------------

namespace {

// Record type families used by the rules.
bool In(const std::string& t, std::initializer_list<const char*> l) {
    for (const char* x : l)
        if (t == x) return true;
    return false;
}

// Fields that hold names, descriptions and other text, by record type (Names, Text and the cell and race name rows of the tag table).
bool IsTextField(const std::string& type, const std::string& sig) {
    if (sig == "FULL" || sig == "DESC") return true;
    static const std::set<std::pair<std::string, std::string>> k = {
        {"ACTI", "RNAM"}, {"FLOR", "RNAM"}, {"AMMO", "ONAM"}, {"ASTP", "FCHT"}, {"ASTP", "FPRT"}, {"ASTP", "MCHT"}, {"ASTP", "MPRT"},
        {"AVIF", "ANAM"}, {"BOOK", "CNAM"}, {"MGEF", "DNAM"}, {"NPC_", "SHRT"}, {"QUST", "NNAM"}, {"WOOP", "TNAM"}};
    return k.count({type, sig}) != 0;
}

std::string Family(const std::string& t) {
    if (In(t, {"ARMO", "ARMA", "WEAP", "AMMO", "MISC", "ALCH", "INGR", "BOOK", "SCRL", "KEYM", "SLGM", "APPA", "LIGH", "COBJ"})) return "items";
    if (In(t, {"NPC_", "RACE", "HDPT", "EYES", "CLAS", "FACT", "OTFT", "CSTY"})) return "actors";
    if (In(t, {"QUST", "DIAL", "INFO", "SCEN", "PACK", "DLBR", "DLVW", "IDLE", "ASTP", "AACT", "SMQN", "SMBN", "SMEN"})) return "quests";
    if (In(t, {"SPEL", "MGEF", "PERK", "ENCH", "SHOU", "WOOP", "AVIF", "EXPL", "PROJ", "HAZD", "IPCT", "IPDS"})) return "magic";
    if (In(t, {"LVLI", "LVLN", "LVSP"})) return "leveled";
    if (In(t, {"CELL", "WRLD", "LAND", "LCTN", "REGN", "WATR", "LGTM", "IMGS", "IMAD", "WTHR", "CLMT", "ECZN", "NAVM", "NAVI", "ACTI", "STAT", "MSTT", "TREE", "FLOR", "FURN", "DOOR", "CONT", "GRAS", "SNCT", "SNDR", "SOUN", "REVB", "ASPC", "MUSC", "MUST", "TXST", "ARTO", "ADDN", "DEBR", "EFSH", "TACT", "DOBJ"}))
        return "world";
    return "other";
}

}  // namespace

const std::vector<CategoryRule>& CategoryRules() {
    static const std::vector<CategoryRule> r = {
        {"R01", "unreadable", "the plugin could not be read"},
        {"R02", "empty", "no records besides the header"},
        {"R03", "patch for several mods", "overrides records of two or more masters that are not the five base masters (mods and Creation Club plugins), and at least half of its records are overrides"},
        {"R04", "adds a location", "at least half of the records are new, and some are new CELL or WRLD records"},
        {"R05", "adds actors in existing cells", "at least half new; new placed references but no new cell or world; new NPC_ records"},
        {"R06", "places references in existing cells", "at least half new; new placed references, no new cell or world, no new NPC_"},
        {"R07", "adds items", "at least half new, no placed references; the commonest new type is an item (ARMO, WEAP, MISC, ALCH, BOOK, ...)"},
        {"R08", "adds actors and races", "at least half new, no placed references; the commonest new type is NPC_, RACE, HDPT, FACT, OTFT ..."},
        {"R09", "adds quests and dialogue", "at least half new, no placed references; the commonest new type is QUST, DIAL, INFO, SCEN, PACK ..."},
        {"R10", "adds magic and perks", "at least half new, no placed references; the commonest new type is SPEL, MGEF, PERK, ENCH, SHOU ..."},
        {"R11", "adds other records", "at least half new, no placed references; any other commonest new type (statics, sounds, cells settings ...)"},
        {"R12", "overrides with some new records", "more than half overrides, and some new records or injected ones"},
        {"R13", "identical copies", "only overrides, and every override is identical to its master (a cleaning candidate)"},
        {"R14", "override-only: leveled lists", "only overrides; leveled lists (LVLI, LVLN, LVSP) are over half the records"},
        {"R15", "override-only: text and names", "only overrides; at least half of the changed overrides change only names, descriptions or other text"},
        {"R16", "override-only: cell and world settings", "only overrides; cells, worlds, regions, lighting, water, weather or navmeshes are over half the records"},
        {"R17", "override-only: actors", "only overrides; actors, races, factions, classes or outfits are over half the records"},
        {"R18", "override-only: items", "only overrides; items are over half the records"},
        {"R19", "override-only: magic and perks", "only overrides; spells, effects, perks, shouts or projectiles are over half the records"},
        {"R20", "override-only: placement edits", "only overrides; placed references (REFR, ACHR, ...) are over half the records"},
        {"R21", "override-only: other", "only overrides; none of the above"},
    };
    return r;
}

void Categorize(const Profile& p, std::string* category, std::string* rule) {
    auto set = [&](const char* id) {
        for (const auto& r : CategoryRules())
            if (std::string(r.id) == id) {
                *category = r.category;
                *rule = id;
                return;
            }
    };
    if (!p.error.empty()) return set("R01");
    if (p.records == 0) return set("R02");
    const uint32_t fresh = p.added + p.injected;  // new records, and records added under a master's index
    const uint32_t trueOverrides = p.overrides - p.injected;
    if (p.patchLike && trueOverrides * 2 >= p.records) return set("R03");
    std::map<std::string, uint32_t> newOf;  // new records by type
    for (const auto& t : p.types) newOf[t.type] = t.added + t.injected;
    if (fresh > 0 && fresh * 2 >= p.records) {
        if (newOf["CELL"] > 0 || newOf["WRLD"] > 0) return set("R04");
        if (p.newRefs > 0) return set(newOf["NPC_"] > 0 ? "R05" : "R06");
        std::string top;
        uint32_t best = 0;
        for (const auto& e : newOf)
            if (e.second > best) best = e.second, top = e.first;
        const std::string f = Family(top);
        if (f == "items") return set("R07");
        if (f == "actors") return set("R08");
        if (f == "quests") return set("R09");
        if (f == "magic") return set("R10");
        return set("R11");
    }
    if (fresh > 0) return set("R12");
    // only overrides
    if (p.itmKnown && p.overrides > 0 && p.itm == p.overrides) return set("R13");
    // The share of the plugin's records in each family.
    std::map<std::string, uint32_t> fam;
    for (const auto& t : p.types) fam[RefTypes().count(t.type) ? "refs" : Family(t.type)] += t.total;
    auto over = [&](const char* f) { return fam[f] * 2 > p.records; };
    if (over("leveled")) return set("R14");
    // Text: the changed fields are names and descriptions.
    {
        uint32_t textual = 0, changed = 0;
        for (const auto& t : p.types) {
            for (const auto& s : t.sigs) {
                if (s.signature == "(identical)") continue;
                changed += s.count;
                bool all = true;
                for (const auto& f : recdiff::Split(s.signature, '|')) all = all && IsTextField(t.type, f.substr(0, 4));
                if (all) textual += s.count;
            }
        }
        if (changed > 0 && textual * 2 >= changed) return set("R15");
    }
    if (over("world")) return set("R16");
    if (over("actors")) return set("R17");
    if (over("items")) return set("R18");
    if (over("magic")) return set("R19");
    if (over("refs")) return set("R20");
    return set("R21");
}

std::string BashTagsCsvHeader() { return "\"Plugin\",\"Bash Tags\"\r\n"; }

std::string BashTagsCsvRow(const Profile& p) {
    if (p.tags.empty()) return {};
    std::string tags;
    std::vector<std::string> kept;
    for (const auto& t : p.tags) {
        bool sub = false;
        if (p.analyzerCompat && p.tagSource.empty())
            for (const auto& k : kept) sub = sub || k.find(t.tag) != std::string::npos;
        if (!sub) kept.push_back(t.tag);
    }
    for (const auto& t : kept) tags += (tags.empty() ? "" : ", ") + t;
    if (tags.empty()) return {};
    return "\"" + p.name + "\",\"" + tags + "\"\r\n";
}

// ---- JSON ---------------------------------------------------------------------------------------------------------

namespace {
size_t StrBytes(const std::string& s) { return s.size() + 32; }
}  // namespace

size_t EstimateBytes(const Profile& p) {
    size_t n = sizeof(Profile) + StrBytes(p.name) + StrBytes(p.error) + StrBytes(p.topType) + StrBytes(p.category) + StrBytes(p.categoryRule) +
               StrBytes(p.skipReason) + StrBytes(p.tagSource) + StrBytes(p.note) + p.path.size() * sizeof(wchar_t) + 32;
    for (const auto& d : p.deprecatedTags) n += StrBytes(d);
    for (const auto& r : p.renamedTags) n += StrBytes(r.first) + StrBytes(r.second);
    for (const auto& sp : p.splits) {
        n += sizeof(SplitRow) + StrBytes(sp.from);
        for (const auto& t : sp.successors) n += StrBytes(t);
        for (const auto& t : sp.found) n += StrBytes(t);
    }
    for (const auto& m : p.masters) n += sizeof(MasterRow) + StrBytes(m.name) + StrBytes(m.note) + m.path.size() * sizeof(wchar_t);
    for (const auto& t : p.types) {
        n += sizeof(TypeRow) + StrBytes(t.type) + StrBytes(t.topSignature);
        for (const auto& s : t.sigs) n += sizeof(SigRow) + StrBytes(s.signature) + StrBytes(s.tags) + StrBytes(s.uncovered);
    }
    for (const auto* list : {&p.tags, &p.possible})
        for (const auto& t : *list) {
            n += sizeof(TagRow) + StrBytes(t.tag) + StrBytes(t.source);
            for (const auto& e : t.evidence)
                n += sizeof(TagEvidence) + StrBytes(e.record) + StrBytes(e.ev.tag) + StrBytes(e.ev.field) + StrBytes(e.ev.what) + StrBytes(e.ev.oldValue) + StrBytes(e.ev.newValue);
        }
    for (const auto& c : p.cells) n += sizeof(CellRow) + StrBytes(c.cell) + StrBytes(c.world) + StrBytes(c.edid) + c.refs.size() * 64;
    for (const auto& u : p.uncovered) n += sizeof(UncoveredRow) + StrBytes(u.type) + StrBytes(u.field) + StrBytes(u.example) + StrBytes(u.oldValue) + StrBytes(u.newValue);
    for (const auto& s : p.unresolvedSamples) n += StrBytes(s);
    for (const auto& s : p.focused75Types) n += StrBytes(s);
    for (const auto& s : p.focused90Types) n += StrBytes(s);
    n += p.newRefTypes.size() * 64;
    return n;
}

Value ToJson(const Profile& p) {
    auto num = [](double d) { return Value::Float(d); };
    auto cnt = [](uint64_t n) { return Value::Int(static_cast<int64_t>(n)); };
    Value o = Value::Map();
    o.Set("plugin", Value::Str(p.name));
    o.Set("path", Value::Str(Narrow(p.path)));
    if (!p.error.empty()) {
        o.Set("error", Value::Str(p.error));
        return o;
    }
    if (!p.skipReason.empty()) {
        o.Set("skipped", Value::Str(p.skipReason));
        if (!p.tagSource.empty()) {
            o.Set("tag_source", Value::Str(p.tagSource));
            Value tl = Value::List();
            for (const auto& t : p.tags) tl.Items().push_back(Value::Str(t.tag));
            o.Set("tags", std::move(tl));
            Value sl = Value::List();
            for (const auto& t : p.tags) sl.Items().push_back(Value::Str(t.source));
            o.Set("tag_sources", std::move(sl));
            Value dep = Value::List();
            for (const auto& d : p.deprecatedTags) dep.Items().push_back(Value::Str(d));
            o.Set("deprecated_tags", std::move(dep));
            Value spl = Value::List();
            for (const auto& sp : p.splits) {
                Value x = Value::Map();
                x.Set("from", Value::Str(sp.from));
                Value want = Value::List(), found = Value::List();
                for (const auto& t : sp.successors) want.Items().push_back(Value::Str(t));
                for (const auto& t : sp.found) found.Items().push_back(Value::Str(t));
                x.Set("looked_for", std::move(want));
                x.Set("found", std::move(found));
                x.Set("scanned", Value::Bool(sp.scanned));
                spl.Items().push_back(std::move(x));
            }
            o.Set("split_tags", std::move(spl));
            Value ren = Value::List();
            for (const auto& r : p.renamedTags) ren.Items().push_back(Value::Str(r.first + ">" + r.second));
            o.Set("renamed_tags", std::move(ren));
        }
        if (!p.note.empty()) o.Set("note", Value::Str(p.note));
        return o;
    }
    o.Set("size", cnt(p.size));
    o.Set("esm", Value::Bool(p.esm));
    o.Set("esl", Value::Bool(p.esl));
    o.Set("localized", Value::Bool(p.localized));
    Value ms = Value::List();
    for (const auto& m : p.masters) {
        Value x = Value::Map();
        x.Set("name", Value::Str(m.name));
        x.Set("kind", Value::Str(KindName(m.kind)));
        x.Set("found", Value::Bool(m.found));
        x.Set("overridden", cnt(m.overridden));
        if (!m.note.empty()) x.Set("note", Value::Str(m.note));
        ms.Items().push_back(std::move(x));
    }
    o.Set("masters", std::move(ms));
    Value rec = Value::Map();
    rec.Set("total", cnt(p.records));
    rec.Set("new", cnt(p.added));
    rec.Set("override", cnt(p.overrides));
    rec.Set("new_share", num(p.records ? static_cast<double>(p.added) / p.records : 0));
    rec.Set("override_share", num(p.records ? static_cast<double>(p.overrides) / p.records : 0));
    rec.Set("injected", cnt(p.injected));
    rec.Set("only_overrides", Value::Bool(p.added + p.injected == 0 && p.records > 0));
    rec.Set("deleted", cnt(p.deleted));
    rec.Set("identical_by_diff", cnt(p.unchanged));
    rec.Set("itm", p.itmKnown ? cnt(p.itm) : Value());
    rec.Set("unresolved_overrides", cnt(p.unresolved));
    rec.Set("base_unknown_overrides", cnt(p.baseUnknown));
    rec.Set("bad_owner_index", cnt(p.badOwnerIndex));
    o.Set("records", std::move(rec));
    Value refs = Value::Map();
    refs.Set("adds_references", Value::Bool(p.newRefs > 0));
    refs.Set("new_references", cnt(p.newRefs));
    Value rt = Value::Map();
    for (auto& e : p.newRefTypes) rt.Set(e.first, cnt(e.second));
    refs.Set("by_type", std::move(rt));
    refs.Set("cells", cnt(p.newRefCells));
    refs.Set("interior_cells", cnt(p.newRefInteriorCells));
    refs.Set("worlds", cnt(p.newRefWorlds));
    Value cl = Value::List();
    for (size_t i = 0; i < p.cells.size() && i < 20; ++i) {
        const auto& c = p.cells[i];
        Value x = Value::Map();
        x.Set("cell", Value::Str(c.cell));
        x.Set("edid", Value::Str(c.edid));
        x.Set("world", Value::Str(c.world));
        x.Set("new_cell", Value::Bool(c.newCell));
        Value rr = Value::Map();
        for (auto& e : c.refs) rr.Set(e.first, cnt(e.second));
        x.Set("refs", std::move(rr));
        cl.Items().push_back(std::move(x));
    }
    refs.Set("top_cells", std::move(cl));
    o.Set("references", std::move(refs));
    Value hist = Value::Map();
    hist.Set("top_type", Value::Str(p.topType));
    hist.Set("top_share", num(p.topTypeShare));
    hist.Set("over_50", Value::Bool(p.dominant50));
    hist.Set("over_75", Value::Bool(p.dominant75));
    hist.Set("over_90", Value::Bool(p.dominant90));
    o.Set("histogram_flags", std::move(hist));
    Value ts = Value::List();
    for (const auto& t : p.types) {
        Value x = Value::Map();
        x.Set("type", Value::Str(t.type));
        x.Set("total", cnt(t.total));
        x.Set("new", cnt(t.added));
        x.Set("override", cnt(t.overrides));
        x.Set("injected", cnt(t.injected));
        x.Set("resolved", cnt(t.resolved));
        x.Set("deleted", cnt(t.deleted));
        x.Set("identical_by_diff", cnt(t.unchanged));
        x.Set("changed", cnt(t.changed));
        x.Set("itm", p.itmKnown ? cnt(t.itm) : Value());
        x.Set("unresolved", cnt(t.unresolved));
        x.Set("base_unknown", cnt(t.baseUnknown));
        if (t.changed) {
            x.Set("top_signature", Value::Str(t.topSignature));
            x.Set("top_share", num(t.topShare));
            x.Set("focused_75", Value::Bool(t.focused75));
            x.Set("focused_90", Value::Bool(t.focused90));
            x.Set("cover75_fields", cnt(t.cover75Fields));
            x.Set("cover90_fields", cnt(t.cover90Fields));
        }
        Value sg = Value::List();
        for (size_t i = 0; i < t.sigs.size() && i < 10; ++i) {
            Value y = Value::Map();
            y.Set("signature", Value::Str(t.sigs[i].signature));
            y.Set("count", cnt(t.sigs[i].count));
            y.Set("share", num(t.sigs[i].share));
            sg.Items().push_back(std::move(y));
        }
        x.Set("signatures", std::move(sg));
        ts.Items().push_back(std::move(x));
    }
    o.Set("types", std::move(ts));
    o.Set("owner_mods", cnt(p.ownerMods));
    o.Set("patch_like", Value::Bool(p.patchLike));
    Value tg = Value::List();
    for (const auto& t : p.tags) {
        Value x = Value::Map();
        x.Set("tag", Value::Str(t.tag));
        x.Set("records", cnt(t.records));
        x.Set("pct_of_records", num(p.records ? 100.0 * t.records / p.records : 0));
        x.Set("pct_of_overrides", num(p.overrides ? 100.0 * t.records / p.overrides : 0));
        Value ev = Value::List();
        for (const auto& e : t.evidence) {
            Value y = Value::Map();
            y.Set("record", Value::Str(e.record));
            y.Set("field", Value::Str(e.ev.field));
            y.Set("what", Value::Str(e.ev.what));
            y.Set("old", Value::Str(e.ev.oldValue));
            y.Set("new", Value::Str(e.ev.newValue));
            ev.Items().push_back(std::move(y));
        }
        x.Set("evidence", std::move(ev));
        tg.Items().push_back(std::move(x));
    }
    o.Set("bash_tags", std::move(tg));
    o.Set("tag_new_records", cnt(p.added));
    Value pl = Value::List();
    for (const auto& t : p.possible) {
        Value x = Value::Map();
        x.Set("tag", Value::Str(t.tag));
        x.Set("records", cnt(t.records));
        if (!t.evidence.empty()) {
            x.Set("record", Value::Str(t.evidence[0].record));
            x.Set("what", Value::Str(t.evidence[0].ev.what));
        }
        pl.Items().push_back(std::move(x));
    }
    o.Set("possible_tags", std::move(pl));
    Value uc = Value::Map();
    uc.Set("changed_overrides", cnt(p.changedOverrides));
    uc.Set("overrides_with_uncovered", cnt(p.withUncovered));
    uc.Set("pct_overrides_with_uncovered", num(p.overrides ? 100.0 * p.withUncovered / p.overrides : 0));
    uc.Set("overrides_all_uncovered", cnt(p.allUncovered));
    uc.Set("pct_overrides_all_uncovered", num(p.overrides ? 100.0 * p.allUncovered / p.overrides : 0));
    Value ul = Value::List();
    for (size_t i = 0; i < p.uncovered.size() && i < 30; ++i) {
        const auto& u = p.uncovered[i];
        Value y = Value::Map();
        y.Set("type", Value::Str(u.type));
        y.Set("field", Value::Str(u.field));
        y.Set("records", cnt(u.records));
        y.Set("example", Value::Str(u.example));
        y.Set("old", Value::Str(u.oldValue));
        y.Set("new", Value::Str(u.newValue));
        ul.Items().push_back(std::move(y));
    }
    uc.Set("fields", std::move(ul));
    o.Set("uncovered_changes", std::move(uc));
    o.Set("unknown_text", cnt(p.unknownText));
    Value us = Value::List();
    for (const auto& u : p.unresolvedSamples) us.Items().push_back(Value::Str(u));
    o.Set("unresolved_samples", std::move(us));
    o.Set("category", Value::Str(p.category));
    o.Set("category_rule", Value::Str(p.categoryRule));
    return o;
}

// ---- tables -------------------------------------------------------------------------------------------------------

namespace {

std::string CsvEsc(const std::string& s) {
    bool q = false;
    for (char c : s) q = q || c == ',' || c == '"' || c == '\n' || c == '\r';
    if (!q) return s;
    std::string o = "\"";
    for (char c : s) {
        if (c == '"') o += '"';
        o += c == '\n' || c == '\r' ? ' ' : c;
    }
    return o + "\"";
}

std::string Num(double d) {
    char b[48];
    snprintf(b, sizeof(b), "%.4f", d);
    return b;
}

struct Table {
    FILE* f = nullptr;
    bool Open(const fs::path& p, const char* header) {
        f = platform::OpenFile(p, "wb");
        if (!f) return false;
        fputs(header, f);
        fputc('\n', f);
        return true;
    }
    void Row(const std::vector<std::string>& cols) {
        std::string line;
        for (size_t i = 0; i < cols.size(); ++i) line += (i ? "," : "") + CsvEsc(cols[i]);
        line += '\n';
        fwrite(line.data(), 1, line.size(), f);
    }
    ~Table() {
        if (f) fclose(f);
    }
};

std::string B(bool b) { return b ? "1" : "0"; }
std::string N(uint64_t n) { return std::to_string(n); }

}  // namespace

struct TableWriter::Impl {
    Table plugins, types, sigs, masters, tags, evidence, cells, uncovered;
    std::string error;
};

TableWriter::TableWriter(const std::wstring& dir, const std::string& suffix) : impl_(new Impl) {
    std::error_code ec;
    skqe::pfs::create_directories(dir, ec);
    const std::wstring sfx = suffix.empty() ? L"" : L"." + std::wstring(suffix.begin(), suffix.end());
    // Every table is checked before any is opened: a refusal leaves the folder as it was.
    struct Pending {
        Table* t;
        const wchar_t* name;
        const char* header;
    };
    std::vector<Pending> pending;
    auto open = [&](Table& t, const wchar_t* name, const char* header) { pending.push_back({&t, name, header}); };
    open(impl_->plugins, L"plugins",
         "plugin,path,size,esm,esl,localized,error,masters,masters_bethesda,masters_cc,masters_mod,masters_missing,masters_ambiguous,"
         "records,new_records,override_records,new_pct,override_pct,only_overrides,injected,deleted,identical_by_diff,itm,itm_known,unresolved,base_unknown,"
         "bad_owner_index,new_refs,new_ref_cells,new_ref_interior_cells,new_ref_worlds,new_ref_types,top_type,top_type_share,dominant50,"
         "dominant75,dominant90,owner_mods,patch_like,tags,possible_tags,focused75_types,focused90_types,unknown_text,changed_overrides,overrides_with_uncovered,"
         "pct_overrides_with_uncovered,overrides_all_uncovered,pct_overrides_all_uncovered,category,category_rule,skipped,tag_source,deprecated_tags,split_tags,split_found,renamed_tags,seconds");
    open(impl_->types, L"types",
         "plugin,path,type,total,new,override,injected,resolved,deleted,identical_by_diff,changed,itm,unresolved,base_unknown,top_signature,top_share,cover75_sigs,"
         "cover75_fields,cover90_sigs,cover90_fields,focused75,focused90,with_uncovered,all_uncovered");
    open(impl_->sigs, L"signatures", "plugin,path,type,signature,count,fields,share_of_overrides,tags,uncovered_fields,all_uncovered");
    open(impl_->masters, L"masters", "plugin,path,order,master,kind,found,master_path,overridden,note");
    open(impl_->tags, L"tags", "plugin,path,tag,records,pct_of_records,pct_of_overrides,new_records,override_records,source");
    open(impl_->uncovered, L"uncovered", "plugin,path,type,field,records,example_record,example_old,example_new");
    open(impl_->evidence, L"evidence", "plugin,path,tag,record,field,what,old,new,possible");
    open(impl_->cells, L"cells", "plugin,path,cell,edid,world,new_cell,refs,refs_by_type");
    std::vector<std::pair<std::wstring, std::string>> files;
    for (const auto& p : pending) files.emplace_back((fs::path(dir) / (std::wstring(p.name) + sfx + L".csv")).wstring(), p.header);
    std::string why;
    if (!MayWriteTables(files, &why)) {
        impl_->error = why;
        return;
    }
    for (const auto& p : pending)
        if (!p.t->Open(fs::path(dir) / (std::wstring(p.name) + sfx + L".csv"), p.header)) {
            impl_->error = "cannot write " + Narrow(p.name) + ".csv in " + Narrow(dir);
            return;
        }
}

TableWriter::~TableWriter() = default;
bool TableWriter::ok() const { return impl_->error.empty(); }
const std::string& TableWriter::error() const { return impl_->error; }

void TableWriter::Add(const Profile& p, const Options& opt) {
    Impl& w = *impl_;
    if (!w.error.empty()) return;  // a table could not be opened
    const std::string path = Narrow(p.path);
    uint32_t kinds[3] = {0, 0, 0};
    for (const auto& m : p.masters) ++kinds[static_cast<int>(m.kind)];
    std::vector<std::string> nrt;
    for (auto& e : p.newRefTypes) nrt.push_back(e.first + ":" + std::to_string(e.second));
    std::vector<std::string> tagNames, possibleNames;
    for (auto& t : p.tags) tagNames.push_back(t.tag);
    for (auto& t : p.possible) possibleNames.push_back(t.tag + ":" + std::to_string(t.records));
    std::vector<std::string> splitNames, splitFound, renamedText;
    for (const auto& sp : p.splits) {
        splitNames.push_back(sp.from);
        splitFound.push_back(sp.from + ":" + (sp.scanned ? Join(sp.found, "|") : "(not scanned)"));
    }
    for (const auto& r : p.renamedTags) renamedText.push_back(r.first + ">" + r.second);
    const double nn = p.records ? static_cast<double>(p.added) / p.records : 0;
    const double oo = p.records ? static_cast<double>(p.overrides) / p.records : 0;
    w.plugins.Row({p.name, path, N(p.size), B(p.esm), B(p.esl), B(p.localized), p.error, N(p.masters.size()), N(kinds[0]), N(kinds[1]),
                   N(kinds[2]), N(p.mastersMissing), N(p.mastersAmbiguous), N(p.records), N(p.added), N(p.overrides), Num(nn),
                   Num(oo), B(p.added + p.injected == 0 && p.records > 0), N(p.injected), N(p.deleted), N(p.unchanged), p.itmKnown ? N(p.itm) : "", B(p.itmKnown),
                   N(p.unresolved), N(p.baseUnknown), N(p.badOwnerIndex), N(p.newRefs), N(p.newRefCells), N(p.newRefInteriorCells), N(p.newRefWorlds),
                   Join(nrt, ";"), p.topType, Num(p.topTypeShare), B(p.dominant50), B(p.dominant75), B(p.dominant90), N(p.ownerMods),
                   B(p.patchLike), Join(tagNames, ";"), Join(possibleNames, ";"), Join(p.focused75Types, ";"), Join(p.focused90Types, ";"), N(p.unknownText),
                   N(p.changedOverrides), N(p.withUncovered), Num(p.overrides ? 100.0 * p.withUncovered / p.overrides : 0), N(p.allUncovered),
                   Num(p.overrides ? 100.0 * p.allUncovered / p.overrides : 0), p.category, p.categoryRule, p.skipReason, p.tagSource, Join(p.deprecatedTags, ";"), Join(splitNames, ";"), Join(splitFound, ";"), Join(renamedText, ";"), Num(p.seconds)});
    fflush(w.plugins.f);
    if (!p.error.empty()) return;
    if (!p.skipReason.empty()) {  // not scanned: the plugins row says why; the author's tags (tags in description) go to the tags and evidence tables
        for (const auto& t : p.tags) {
            const char* z = t.source.compare(0, 8, "detected") == 0 ? "" : "0";  // a scan of the successors only: no share of the plugin's records
            w.tags.Row({p.name, path, t.tag, N(t.records), z, z, z, z, t.source});
            for (const auto& e : t.evidence) w.evidence.Row({p.name, path, t.tag, e.record, e.ev.field, e.ev.what, e.ev.oldValue, e.ev.newValue, "0"});
        }
        for (const auto& t : p.possible)  // names Wrye Bash drops from a description: evidence only
            for (const auto& e : t.evidence) w.evidence.Row({p.name, path, t.tag, e.record, e.ev.field, e.ev.what, e.ev.oldValue, e.ev.newValue, "1"});
        return;
    }
    for (size_t i = 0; i < p.masters.size(); ++i) {
        const auto& m = p.masters[i];
        w.masters.Row({p.name, path, N(i), m.name, KindName(m.kind), B(m.found), Narrow(m.path), N(m.overridden), m.note});
    }
    for (const auto& t : p.types) {
        w.types.Row({p.name, path, t.type, N(t.total), N(t.added), N(t.overrides), N(t.injected), N(t.resolved), N(t.deleted), N(t.unchanged), N(t.changed),
                     p.itmKnown ? N(t.itm) : "", N(t.unresolved), N(t.baseUnknown), t.topSignature, t.changed ? Num(t.topShare) : "", t.changed ? N(t.cover75Sigs) : "",
                     t.changed ? N(t.cover75Fields) : "", t.changed ? N(t.cover90Sigs) : "", t.changed ? N(t.cover90Fields) : "",
                     B(t.focused75), B(t.focused90), N(t.withUncovered), N(t.allUncovered)});
        size_t shown = 0;
        uint32_t others = 0, otherSigs = 0;
        double otherShare = 0;
        for (const auto& s : t.sigs) {
            if (shown < opt.maxSignaturesPerType) {
                w.sigs.Row({p.name, path, t.type, s.signature, N(s.count), N(s.fields), Num(s.share), s.tags, s.uncovered, B(s.allUncovered)});
                ++shown;
            } else {
                others += s.count, ++otherSigs, otherShare += s.share;
            }
        }
        if (others) w.sigs.Row({p.name, path, t.type, "(others: " + std::to_string(otherSigs) + " signatures)", N(others), "", Num(otherShare), "", "", ""});
    }
    for (const auto& t : p.tags) {
        w.tags.Row({p.name, path, t.tag, N(t.records), Num(p.records ? 100.0 * t.records / p.records : 0), Num(p.overrides ? 100.0 * t.records / p.overrides : 0), N(p.added), N(p.overrides), t.source});
        for (const auto& e : t.evidence)
            w.evidence.Row({p.name, path, t.tag, e.record, e.ev.field, e.ev.what, e.ev.oldValue, e.ev.newValue, "0"});
    }
    for (const auto& t : p.possible)
        for (const auto& e : t.evidence)
            w.evidence.Row({p.name, path, t.tag, e.record, e.ev.field, e.ev.what, e.ev.oldValue, e.ev.newValue, "1"});
    for (const auto& u : p.uncovered) w.uncovered.Row({p.name, path, u.type, u.field, N(u.records), u.example, u.oldValue, u.newValue});
    for (const auto& c : p.cells) {
        std::vector<std::string> by;
        uint32_t n = 0;
        for (auto& e : c.refs) by.push_back(e.first + ":" + std::to_string(e.second)), n += e.second;
        w.cells.Row({p.name, path, c.cell, c.edid, c.world, B(c.newCell), N(n), Join(by, ";")});
    }
}

void DescriptionTagStats::Add(const Profile& p) {
    if (p.skipReason != "tags in description") return;
    ++described;
    if (!p.deprecatedTags.empty()) ++deprecatedPlugins;
    for (const auto& d : p.deprecatedTags) ++deprecated[d];
    if (!p.splits.empty()) ++splitPlugins;
    if (!p.renamedTags.empty()) ++renamedPlugins;
    for (const auto& sp : p.splits) {
        Split& s = splits[sp.from];
        ++s.plugins;
        if (!sp.scanned) ++s.notScanned;
        else if (sp.found.empty()) ++s.noneFound;
        for (const auto& t : sp.found) ++s.found[t];
    }
}

std::vector<std::string> DescriptionTagStats::Lines() const {
    std::vector<std::string> out;
    if (!described) return out;
    std::string dep;
    for (const auto& d : deprecated) dep += (dep.empty() ? " (" : ", ") + d.first + " " + std::to_string(d.second);
    if (!dep.empty()) dep += ")";
    out.push_back("description tags: " + std::to_string(described) + " plugin(s) with a block; deprecated tags in " + std::to_string(deprecatedPlugins) + dep +
                  "; split tags in " + std::to_string(splitPlugins) + "; renamed tags in " + std::to_string(renamedPlugins));
    for (const auto& sp : splits) {
        std::string f;
        for (const auto& t : sp.second.found) f += ", " + t.first + " " + std::to_string(t.second);
        if (sp.second.noneFound) f += ", none found " + std::to_string(sp.second.noneFound);
        if (sp.second.notScanned) f += ", not scanned " + std::to_string(sp.second.notScanned);
        out.push_back("  split " + sp.first + ": " + std::to_string(sp.second.plugins) + " plugin(s); found" + (f.empty() ? "" : ":" + f.substr(1)));
    }
    return out;
}

}  // namespace skqe::profile
