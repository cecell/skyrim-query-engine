#include "edit/nav_ops.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <set>
#include <map>

namespace skqe::edit::navops {

std::string BaseName(const std::string& file) {
    const size_t dot = file.rfind('.');
    return dot == std::string::npos || dot == 0 ? file : file.substr(0, dot);
}

namespace {

// Spaces out, the first letter of each word a capital, the rest as it is.
std::string CamelNoSpaces(const std::string& s) {
    std::string out;
    bool start = true;
    for (char c : s) {
        if (c == ' ') {
            start = true;
            continue;
        }
        out += start ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
        start = false;
    }
    return out;
}

}  // namespace

namespace {
// "Some Mod patch" -> "Some Mod": the name adds " patch" itself, so a base name that ends in it would say it twice.
std::string WithoutPatchSuffix(const std::string& base) {
    static const char kSuffix[] = " patch";
    const size_t n = sizeof(kSuffix) - 1;
    if (base.size() <= n) return base;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower(static_cast<unsigned char>(base[base.size() - n + i])) != kSuffix[i]) return base;
    return base.substr(0, base.size() - n);
}
}  // namespace

PatchNameResult PatchName(const std::string& droppedBaseIn, const std::string& overrideBaseIn, bool loadOrderScope) {
    PatchNameResult r;
    const std::string droppedBase = WithoutPatchSuffix(droppedBaseIn), overrideBase = WithoutPatchSuffix(overrideBaseIn);
    const bool two = !loadOrderScope && !overrideBase.empty();
    auto build = [&](const std::string& d, const std::string& o, bool camel) {
        const std::string tail = loadOrderScope ? " LO NAVM patch" : " patch";
        std::string name = d;
        if (two) name += "-" + o;
        name += camel ? CamelNoSpaces(tail) : tail;
        return name + ".esp";
    };
    std::string name = build(droppedBase, overrideBase, false);
    if (name.size() <= kMaxPatchName) {
        r.ok = true;
        r.name = name;
        return r;
    }
    r.camelCased = true;
    const std::string d0 = CamelNoSpaces(droppedBase), o0 = two ? CamelNoSpaces(overrideBase) : std::string();
    name = build(d0, o0, true);
    for (int k = 1; name.size() > kMaxPatchName; ++k) {
        if (d0.size() <= static_cast<size_t>(k) || (two && o0.size() <= static_cast<size_t>(k))) {
            r.why = "the name does not fit in " + std::to_string(kMaxPatchName) + " characters even with every base name cut to one character: give a name";
            return r;
        }
        r.truncatedBy = k;
        name = build(d0.substr(0, d0.size() - static_cast<size_t>(k)), two ? o0.substr(0, o0.size() - static_cast<size_t>(k)) : std::string(), true);
    }
    r.ok = true;
    r.name = name;
    return r;
}

// One vertex height after the drop. Worked in double and rounded once: z - lo is exact there, so the lowest vertex lands on kDropZ
// exactly and none lands below it (a float shift added to a float z can round under it).
static float DroppedZ(float z, float lo) { return z == lo ? kDropZ : static_cast<float>(static_cast<double>(z) - static_cast<double>(lo) + static_cast<double>(kDropZ)); }

bool DropToFloor(navfin::Nav* n, float* shift, float* lowestBefore) {
    if (n->verts.empty()) return false;
    float lo = n->verts[0].z;
    for (const navfin::V3& v : n->verts) lo = std::min(lo, v.z);
    *lowestBefore = lo;
    if (lo == kDropZ) {
        *shift = 0.0f;
        return true;
    }
    *shift = kDropZ - lo;
    for (navfin::V3& v : n->verts) v.z = DroppedZ(v.z, lo);
    return true;
}

bool DropNvnmBytes(std::vector<uint8_t>* nvnm, float* shift, float* lowestBefore, size_t* vertices) {
    if (nvnm->size() < 20) return false;
    uint32_t count;
    std::memcpy(&count, nvnm->data() + 16, 4);
    if (count == 0 || 20 + static_cast<uint64_t>(count) * 12 > nvnm->size()) return false;
    *vertices = count;
    auto zAt = [&](uint32_t i) {
        float z;
        std::memcpy(&z, nvnm->data() + 20 + static_cast<size_t>(i) * 12 + 8, 4);
        return z;
    };
    float lo = zAt(0);
    for (uint32_t i = 1; i < count; ++i) lo = std::min(lo, zAt(i));
    *lowestBefore = lo;
    if (lo == kDropZ) {
        *shift = 0.0f;
        return true;
    }
    *shift = kDropZ - lo;
    for (uint32_t i = 0; i < count; ++i) {
        const float z = zAt(i);
        const float nz = DroppedZ(z, lo);
        std::memcpy(nvnm->data() + 20 + static_cast<size_t>(i) * 12 + 8, &nz, 4);
    }
    return true;
}

int32_t GridOf(float v) { return static_cast<int32_t>(std::floor(v / 4096.0f)); }

size_t RemoveLinksTo(navfin::Nav* n, navfin::Handle target) {
    size_t removed = 0;
    size_t i = 0;
    while (i < n->links.size()) {
        if (n->links[i].nav != target) {
            ++i;
            continue;
        }
        const size_t last = n->links.size() - 1;
        for (navfin::Tri& t : n->tris)
            for (int e = 0; e < 3; ++e)
                if (t.Link(e) && t.slot[e] == i) {
                    t.word &= ~(1u << e);
                    t.slot[e] = 0xFFFF;
                }
        if (i != last) {
            n->links[i] = n->links[last];
            for (navfin::Tri& t : n->tris)
                for (int e = 0; e < 3; ++e)
                    if (t.Link(e) && t.slot[e] == last) t.slot[e] = static_cast<uint16_t>(i);
        }
        n->links.pop_back();
        ++removed;
    }
    return removed;
}

NvppUse NvppPathsNaming(const uint8_t* d, size_t n, uint32_t stored) {
    NvppUse use;
    auto u32 = [&](size_t p) { return static_cast<uint32_t>(d[p] | d[p + 1] << 8 | d[p + 2] << 16 | static_cast<uint32_t>(d[p + 3]) << 24); };
    size_t p = 0;
    if (n < 4) return use;
    const uint32_t paths = u32(p);
    p += 4;
    for (uint32_t i = 0; i < paths; ++i) {
        if (p + 4 > n) return use;
        const uint32_t c = u32(p);
        p += 4;
        if (p + static_cast<uint64_t>(c) * 4 > n) return use;
        bool named = false;
        for (uint32_t k = 0; k < c; ++k, p += 4) named = named || u32(p) == stored;
        if (named) ++use.paths;
    }
    if (p + 4 > n) return use;
    const uint32_t markers = u32(p);
    p += 4;
    for (uint32_t i = 0; i < markers; ++i, p += 8) {
        if (p + 8 > n) return use;
        if (u32(p) == stored) ++use.roadMarkers;
    }
    return use;
}

bool NvppNames(const uint8_t* d, size_t n, uint32_t stored) {
    const NvppUse use = NvppPathsNaming(d, n, stored);
    return use.paths != 0 || use.roadMarkers != 0;
}

std::vector<MarkerDoor> MarkersLeftOnNothing(const std::vector<MarkerDoor>& doors, const navfin::Nav& droppedBefore,
                                             const std::vector<const navfin::Nav*>& live) {
    std::vector<MarkerDoor> out;
    for (const MarkerDoor& d : doors) {
        if (navfin::FindTriangleAt(droppedBefore, d.marker) < 0) continue;  // it was not on the dropped navmesh: the drop does not touch it
        bool onLive = false;
        for (const navfin::Nav* n : live) onLive = onLive || navfin::FindTriangleAt(*n, d.marker) >= 0;
        if (!onLive) out.push_back(d);
    }
    return out;
}

// --- the box of a navmesh --------------------------------------------------------------------------------------------------------

bool TriangleBox(const navfin::Nav& n, navfin::V3* lo, navfin::V3* hi) {
    bool any = false;
    for (const navfin::Tri& t : n.tris)
        for (int k = 0; k < 3; ++k) {
            if (t.v[k] >= n.verts.size()) continue;
            const navfin::V3& v = n.verts[t.v[k]];
            if (!any) {
                *lo = *hi = v;
                any = true;
                continue;
            }
            lo->x = std::min(lo->x, v.x), lo->y = std::min(lo->y, v.y), lo->z = std::min(lo->z, v.z);
            hi->x = std::max(hi->x, v.x), hi->y = std::max(hi->y, v.y), hi->z = std::max(hi->z, v.z);
        }
    return any;
}

}  // namespace skqe::edit::navops
