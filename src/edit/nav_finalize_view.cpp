#include "edit/nav_finalize_view.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace skqe::edit::navfin {

std::string LowerKey(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string NormalKey(const std::string& text) {
    const size_t colon = text.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= text.size()) return std::string();
    char* end = nullptr;
    const unsigned long id = std::strtoul(text.c_str() + colon + 1, &end, 16);
    if (*end || id > 0xFFFFFF) return std::string();
    char buf[16];
    std::snprintf(buf, sizeof(buf), ":%06lx", id);
    return LowerKey(text.substr(0, colon)) + buf;
}

namespace {

uint32_t U32At(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
float F32At(const uint8_t* p) {
    const uint32_t u = U32At(p);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

// Calls f(signature, data, size) for each subrecord of a record body (an XXXX size marker sizes the next one).
template <typename F>
void WalkSubs(const uint8_t* b, size_t n, F f) {
    size_t p = 0;
    uint32_t big = 0;
    bool haveBig = false;
    while (p + 6 <= n) {
        const char* sig = reinterpret_cast<const char*>(b + p);
        size_t sz = b[p + 4] | b[p + 5] << 8;
        p += 6;
        if (std::memcmp(sig, "XXXX", 4) == 0 && sz == 4 && p + 4 <= n) {
            big = U32At(b + p);
            haveBig = true;
            p += 4;
            continue;
        }
        if (haveBig) {
            sz = big;
            haveBig = false;
        }
        if (p + sz > n) return;
        f(sig, b + p, sz);
        p += sz;
    }
}

}  // namespace

std::shared_ptr<FileScan> ScanFile(const Plugin& p, const std::string& name) {
    auto out = std::make_shared<FileScan>();
    out->name = name;
    out->plugin = &p;
    std::vector<uint8_t> scratch;
    uint32_t navOrder = 0, doorOrder = 0;
    for (const Record& r : p.records()) {
        const bool isCell = r.type == "CELL", isNav = r.type == "NAVM", isRef = r.type == "REFR", isNavi = r.type == "NAVI";
        if (!isCell && !isNav && !isRef && !isNavi) continue;
        const uint8_t* body = nullptr;
        size_t size = 0;
        const bool deleted = (r.flags & 0x20) != 0;
        if (!deleted) {
            scratch.clear();
            if (!p.Body(r, &scratch, &body, &size)) {
                body = nullptr;
                size = 0;
            }
        }
        if (isCell) {
            ScanCell c;
            c.key = LowerKey(p.FormKey(r.formId));
            if (r.parent) c.worldKey = LowerKey(p.FormKey(r.parent));
            c.flags = r.flags;
            c.deleted = deleted;
            c.persistent = (r.flags & 0x400) != 0;
            if (body)
                WalkSubs(body, size, [&](const char* sig, const uint8_t* d, size_t n) {
                    if (std::memcmp(sig, "XCLC", 4) == 0 && n >= 8) {
                        c.hasGrid = true;
                        c.gx = static_cast<int32_t>(U32At(d));
                        c.gy = static_cast<int32_t>(U32At(d + 4));
                    }
                });
            out->cells.push_back(std::move(c));
        } else if (isNav) {
            ScanNav n;
            n.key = LowerKey(p.FormKey(r.formId));
            if (r.parent) n.cellKey = LowerKey(p.FormKey(r.parent));
            n.deleted = deleted;
            n.stored = r.formId;
            n.flags = r.flags;
            n.order = navOrder++;
            if (body)
                WalkSubs(body, size, [&](const char* sig, const uint8_t*, size_t) {
                    if (std::memcmp(sig, "NVNM", 4) == 0) n.hasNvnm = true;
                });
            out->navs.push_back(std::move(n));
        } else if (isRef) {
            ++doorOrder;
            ScanDoor d;
            d.deleted = deleted;
            if (body)
                WalkSubs(body, size, [&](const char* sig, const uint8_t* b, size_t n) {
                    if (std::memcmp(sig, "XTEL", 4) == 0 && n >= 16) {
                        d.hasXtel = true;
                        const uint32_t partner = U32At(b);
                        if (partner) d.partnerKey = LowerKey(p.FormKey(partner));
                        d.pos = {F32At(b + 4), F32At(b + 8), F32At(b + 12)};
                    } else if (std::memcmp(sig, "NAME", 4) == 0 && n >= 4) {
                        const uint32_t base = U32At(b);
                        if (base) d.baseKey = LowerKey(p.FormKey(base));
                    } else if (std::memcmp(sig, "DATA", 4) == 0 && n >= 12) {
                        d.hasPlace = true;
                        d.refPos = {F32At(b), F32At(b + 4), F32At(b + 8)};
                    } else if (std::memcmp(sig, "XNDP", 4) == 0 && n >= 6) {
                        d.hasXndp = true;
                        const uint32_t nav = U32At(b);
                        if (nav) d.xndpKey = LowerKey(p.FormKey(nav));
                        d.xndpTri = static_cast<uint16_t>(b[4] | b[5] << 8);
                        d.xndpPadSet = n >= 8 && (b[6] || b[7]);
                    }
                });
            // A reference with neither is kept only when it overrides a master's (an earlier copy may have had XTEL or XNDP).
            if (!d.hasXtel && !d.hasXndp && !deleted && (r.formId >> 24) >= p.masters().size()) continue;
            d.key = LowerKey(p.FormKey(r.formId));
            if (r.parent) d.cellKey = LowerKey(p.FormKey(r.parent));
            d.stored = r.formId;
            d.order = doorOrder;
            out->doors.push_back(std::move(d));
        } else {
            out->hasNavi = true;
            out->naviStored = r.formId;
            if (!deleted && p.RawSubrecords(r, &out->naviSubs)) {
                for (size_t i = 0; i < out->naviSubs.size(); ++i) {
                    const auto& s = out->naviSubs[i];
                    if (s.sig == "NVMI" && s.bytes.size() >= 4) out->nvmi.push_back({LowerKey(p.FormKey(U32At(s.bytes.data()))), i});
                }
            }
        }
    }
    return out;
}

View BuildView(const std::vector<std::shared_ptr<FileScan>>& files) {
    View v;
    for (size_t fi = 0; fi < files.size(); ++fi) {
        const FileScan* f = files[fi].get();
        for (size_t i = 0; i < f->cells.size(); ++i) v.cells[f->cells[i].key] = {f, i};
        for (size_t i = 0; i < f->navs.size(); ++i) {
            const ScanNav& n = f->navs[i];
            auto it = v.navs.find(n.key);
            if (it == v.navs.end()) {
                v.navs[n.key] = {f, i, fi, n.order};
            } else {
                it->second.file = f;
                it->second.idx = i;
            }
        }
        for (size_t i = 0; i < f->doors.size(); ++i) {
            const ScanDoor& d = f->doors[i];
            {
                auto rf = v.refs.find(d.key);
                if (d.deleted) {
                    if (rf != v.refs.end()) v.refs.erase(rf);
                } else if (rf == v.refs.end()) {
                    v.refs[d.key] = {f, i, fi, d.order};
                } else {
                    rf->second.file = f;
                    rf->second.idx = i;
                }
            }
            auto it = v.doors.find(d.key);
            if (d.deleted || !d.hasXtel) {
                if (it != v.doors.end()) v.doors.erase(it);
                continue;
            }
            if (it == v.doors.end()) {
                v.doors[d.key] = {f, i, fi, d.order};
            } else {
                it->second.file = f;
                it->second.idx = i;
            }
        }
        if (f->hasNavi) {
            v.lastNavi = f;
            for (const ScanNvmi& e : f->nvmi) v.nvmi[e.key] = {f, e.sub};
        }
    }
    for (const auto& [key, w] : v.cells) {
        const ScanCell& c = v.Cell(w);
        if (c.deleted || c.persistent || !c.hasGrid || c.worldKey.empty()) continue;
        v.grid[std::make_tuple(c.worldKey, c.gx, c.gy)] = key;
    }
    struct Item {
        size_t firstFile;
        uint32_t firstOrder;
        std::string key;
    };
    std::map<std::string, std::vector<Item>> byCell;
    for (const auto& [key, w] : v.navs) {
        const ScanNav& n = v.Nav(w);
        if (n.deleted || !n.hasNvnm || n.cellKey.empty()) continue;
        byCell[n.cellKey].push_back({w.firstFile, w.firstOrder, key});
    }
    for (auto& [cell, items] : byCell) {
        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.firstFile != b.firstFile ? a.firstFile < b.firstFile : a.firstOrder < b.firstOrder; });
        for (const Item& i : items) v.navsOfCell[cell].push_back(i.key);
    }
    return v;
}

}  // namespace skqe::edit::navfin
