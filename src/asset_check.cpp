#include "asset_check.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <iterator>
#include <memory>
#include <set>
#include <string_view>
#include <thread>

#include <asset/metadata.hpp>
#include <bsa/reader.hpp>
#include <papyrus/analysis.hpp>

#include "asset_build.h"
#include "pattern_value.h"
#include "platform/platform.h"

namespace skqe {
namespace assets {

namespace {

namespace fs = std::filesystem;

// ---- The checks ----

enum RuleIndex {
    kNifLe,
    kNifBad,
    kNifOtherVersion,
    kHkxLe,
    kHkxBad,
    kDdsBad,
    kDdsTopCut,
    kDdsFormat,
    kDdsBlockSize,
    kDdsTailCut,
    kDdsTooManyMips,
    kDdsNotPow2,
    kDdsNotSquare,
    kDds24Bit,
    kHkxTagfile,
    kNifLeSkinned,
    kPexLoadOrder,
    kPexComputed,
    kPexVanilla,
    kPexGetFormLimit,
    kRuleCount
};

// Every check: ID, tier, type, what, why that tier. In the order of RuleIndex. IDs are stable: a new check gets a new
// number, a number is never reused. Tiers are calibrated on Bethesda's own archives (the game's and the Creation
// Club's): no file of theirs gets a tier 3 or 4 finding.
const AssetRule kRules[] = {
    {"AS-NIF-001", 4, "nif", "Skyrim LE geometry (triangle strips)",
     "SE cannot use NiTriStrips shapes or strips in a skin partition; such a mesh is a known cause of crashes"},
    {"AS-NIF-002", 4, "nif", "mesh cannot be read (damaged or not a NIF)",
     "the file is not a whole NIF; a mesh the game cannot load can crash it"},
    {"AS-NIF-003", 4, "nif", "not a Skyrim NIF version", "a mesh of another game or an older exporter; the game cannot load it, and a mesh it cannot load can crash it"},
    {"AS-HKX-001", 4, "hkx", "32-bit (Skyrim LE) Havok file",
     "SE loads only 64-bit packfiles; a 32-bit animation or behaviour gives a T-pose or a crash"},
    {"AS-HKX-002", 4, "hkx", "not a binary Havok packfile (XML or damaged)",
     "the game's own files are binary; an animation or behaviour it cannot load can crash it"},
    {"AS-DDS-001", 3, "dds", "texture cannot be read (damaged or not a DDS)", "the game cannot load it; the effect is not proven"},
    {"AS-DDS-002", 3, "dds", "file ends inside the largest mip", "the texture's own image is cut off; a crash is not proven"},
    {"AS-DDS-003", 3, "dds", "format or size the game cannot load (unknown format, over 16384)",
     "Direct3D 11 has no such texture; the game shows it missing or wrong"},
    {"AS-DDS-004", 3, "dds", "block-compressed size not a multiple of 4",
     "Direct3D 11 requires it of BC1-BC7 textures; creating the texture can fail"},
    {"AS-DDS-005", 2, "dds", "smaller mips are missing from the file", "the file is shorter than its mip count says; the largest image is whole"},
    {"AS-DDS-006", 2, "dds", "more mips than the size allows", "the header's mip count is wrong; the extra levels do not exist"},
    {"AS-DDS-007", 1, "dds", "width or height not a power of two", "the game loads it (Bethesda ships such textures)"},
    {"AS-DDS-008", 1, "dds", "not square", "normal: many of Bethesda's own textures are not square"},
    {"AS-DDS-009", 2, "dds", "24-bit RGB outside a tint mask folder",
     "Direct3D 11 has no 24-bit format; Bethesda ships its face tint masks so (not reported there), elsewhere it is untested"},
    {"AS-HKX-003", 1, "hkx", "Havok tagfile instead of a packfile", "rare, but Bethesda ships some (Creation Club fishing)"},
    {"AS-NIF-004", 3, "nif", "skinned mesh still in the LE layout (NiTriShape with a skin, no strips)",
     "reported to be invisible or to crash in SE until converted; not proven here"},
    {"AS-PEX-001", 2, "pex", "Game.GetForm (byte 05 up to 0x7FFFFFFF) / GetFormEx (byte 05-FD, FE the light slot, or FF a form created during play) with a hard-coded FormID",
     "Game.GetForm takes a runtime FormID whose top byte is the plugin's position in the load order; that position differs per installation, so a hard-coded id can point at another "
     "plugin's form or at nothing (Creation Club masters take slots from 05 up and Creation Club .esl files sit in the FE light slot; byte FF is a form created during play, so it depends on the save): use "
     "Game.GetFormFromFile(<object id>, \"<plugin>.esp\") instead"},
    {"AS-PEX-002", 2, "pex", "Game.GetForm / GetFormEx with a computed FormID (cannot be checked statically)",
     "the argument is not a constant, so its load-order byte cannot be known from the script; if it is built from a hard-coded id it is as unreliable as AS-PEX-001 (use "
     "Game.GetFormFromFile(<object id>, \"<plugin>.esp\")), if it comes from a form's own GetFormID() it is fine. Game.GetForm cannot take ids of 0x80000000 or above (light-plugin FE ids included), so a computed "
     "id that can reach them needs Game.GetFormEx"},
    {"AS-PEX-003", 1, "pex", "Game.GetForm / GetFormEx with a hard-coded FormID whose load-order byte is 00-04 (an official master)",
     "reliable: Skyrim.esm, Update.esm, Dawnguard.esm, HearthFires.esm and Dragonborn.esm always load first in this order, so the byte is fixed; Game.GetFormFromFile(<object id>, "
     "\"<master>.esm\") is clearer about which plugin is meant"},
    {"AS-PEX-004", 2, "pex", "Game.GetForm with a literal FormID of 0x80000000 or above always returns None",
     "Game.GetForm takes a signed int, so a FormID of 0x80000000 or above cannot be passed to it (light-plugin FE ids and byte FF included; 0x7FFFFFFF and below are fine, "
     "Game.GetFormEx is not affected): use Game.GetFormEx, or better Game.GetFormFromFile(<object id>, \"<plugin>\")"},
};
static_assert(sizeof(kRules) / sizeof(kRules[0]) == kRuleCount, "one row per RuleIndex");

constexpr size_t kWholeCap = size_t{64} << 20;    // nif and hkx, as build-assets reads them
constexpr size_t kPackedCap = size_t{512} << 20;  // a texture in an archive is unpacked whole

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

void Add(std::vector<AssetProblem>* out, RuleIndex r, std::string detail) { out->push_back({&AssetRules()[r], std::move(detail)}); }

// ---- nif ----

// Whether any block of the mesh has this type.
bool HasBlock(const asset::NifInfo& head, const char* type) {
    for (uint16_t t : head.blockTypeIndex)
        if (t < head.blockTypes.size() && head.blockTypes[t] == type) return true;
    return false;
}

void CheckNif(const uint8_t* d, size_t n, std::vector<AssetProblem>* out) {
    if (n == 0) return Add(out, kNifBad, "empty file");
    asset::NifInfo head;
    const asset::Status s = asset::read_nif(d, n, head);
    if (s != asset::Status::Ok) return Add(out, kNifBad, std::string("header: ") + asset::to_string(s));
    asset::NifBody body;
    const asset::Status bs = asset::read_nif_body(d, n, body);
    // The rule build-assets labels a mesh "le" by.
    const asset::NifEngine engine = asset::nif_engine(head, body);
    if (engine == asset::NifEngine::SkyrimLe) {
        std::string how = head.stripGeometry ? "NiTriStrips shape" : "";
        if (body.skinStrips) how += std::string(how.empty() ? "" : ", ") + "strips in a skin partition";
        Add(out, kNifLe, how.empty() ? "LE geometry" : how);
    }
    if (engine == asset::NifEngine::Unknown) {
        std::string v = "NIF " + asset::nif_version_string(head.version) + ", user version " + std::to_string(head.userVersion);
        if (head.hasBsHeader) v += ", BS version " + std::to_string(head.bsVersion);
        return Add(out, kNifOtherVersion, v);
    }
    // Skinned and with no SE shape at all: its skinned geometry is LE's NiTriShape. (A mesh with strips is AS-NIF-001.)
    if (engine == asset::NifEngine::SkyrimEither && HasBlock(head, "NiTriShape") &&
        (HasBlock(head, "NiSkinInstance") || HasBlock(head, "BSDismemberSkinInstance")))
        Add(out, kNifLeSkinned, "BS version " + std::to_string(head.bsVersion));
    if (bs != asset::Status::Ok) Add(out, kNifBad, std::string("blocks: ") + asset::to_string(bs));
}

// ---- hkx ----

uint32_t Rd32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

void CheckHkx(const uint8_t* d, size_t n, std::vector<AssetProblem>* out) {
    if (n == 0) return Add(out, kHkxBad, "empty file");
    asset::HkxInfo i;
    const asset::Status s = asset::read_hkx(d, n, i);
    // A little-endian packfile with 4-byte pointers is LE's, whether or not the rest of it reads.
    if (i.pointerSize == 4 && i.littleEndian) {
        std::string detail = "pointer size 4";
        if (!i.version.empty()) detail += ", " + i.version;
        if (s != asset::Status::Ok) detail += std::string(" (and its body does not read: ") + asset::to_string(s) + ")";
        return Add(out, kHkxLe, detail);
    }
    if (s == asset::Status::Ok) return;
    if ((n >= 5 && (memcmp(d, "<?xml", 5) == 0 || memcmp(d, "<hkpa", 5) == 0)) || (n >= 5 && memcmp(d, "\xEF\xBB\xBF<?", 5) == 0))
        return Add(out, kHkxBad, "XML");
    if (i.pointerSize && !i.littleEndian) return Add(out, kHkxBad, "big-endian (console) packfile");
    if (n >= 8 && (Rd32(d) == 0xCAB00D1E || Rd32(d + 4) == 0xD011FACE)) return Add(out, kHkxTagfile, "tagfile");
    if (s == asset::Status::Unsupported) return Add(out, kHkxBad, "a packfile layout the game does not use (file version " + std::to_string(i.fileVersion) + ")");
    Add(out, kHkxBad, asset::to_string(s));
}

// ---- dds ----

// A FourCC Direct3D 11 has a format for (DirectXTex's legacy table): the BC names, the packed ones, and the numbered
// D3DFMT values of the 16-bit and float formats.
bool LoadableFourCc(const uint8_t* cc) {
    static const char* const kNames[] = {"DXT1", "DXT2", "DXT3", "DXT4", "DXT5", "ATI1", "ATI2", "BC4U", "BC4S", "BC5U", "BC5S", "RGBG", "GRGB", "YUY2", "DX10"};
    for (const char* name : kNames)
        if (memcmp(cc, name, 4) == 0) return true;
    const uint32_t v = Rd32(cc);
    return v == 36 || (v >= 110 && v <= 116);
}

void CheckDds(const uint8_t* d, size_t n, uint64_t fileSize, bool tintMask, std::vector<AssetProblem>* out) {
    if (fileSize == 0) return Add(out, kDdsBad, "empty file");
    asset::DdsInfo i;
    const asset::Status s = asset::read_dds(d, n, i);
    if (s != asset::Status::Ok) {
        std::string detail = asset::to_string(s);
        if (n >= 4 && memcmp(d + 1, "PNG", 3) == 0) detail += " (it is a PNG)";
        return Add(out, kDdsBad, detail);
    }
    const uint32_t w = i.width, h = i.height;
    const std::string size = std::to_string(w) + "x" + std::to_string(h);
    if (w == 0 || h == 0) return Add(out, kDdsBad, "size " + size);
    std::string format = asset::to_string(i.format);
    if (i.format == asset::DdsFormat::Other)
        format = i.dx10 ? "DXGI " + std::to_string(i.dxgiFormat) : i.fourcc[0] ? std::string("FourCC ") + i.fourcc : std::to_string(i.bitsPerPixel) + "-bit";
    bool loadable = true;
    if (i.bitsPerPixel == 24) {
        if (!tintMask) Add(out, kDds24Bit, size + " " + format);
    } else if (i.dx10 && (i.dxgiFormat == 0 || i.dxgiFormat > 132)) loadable = false;
    else if (!i.dx10 && (Rd32(d + 80) & 0x4) && !LoadableFourCc(d + 84)) loadable = false;
    if (!loadable) Add(out, kDdsFormat, size + " " + format);
    else if (w > 16384 || h > 16384) Add(out, kDdsFormat, size + " is over 16384");
    if (i.blockBytes && (w % 4 || h % 4)) Add(out, kDdsBlockSize, size + " " + format);
    if ((w & (w - 1)) || (h & (h - 1))) Add(out, kDdsNotPow2, size + " " + format);
    if (w != h) Add(out, kDdsNotSquare, size);
    const uint32_t depth = i.volume && i.depth ? i.depth : 1;
    uint32_t most = 1;
    for (uint32_t m = std::max(std::max(w, h), depth); m > 1; m >>= 1) ++most;
    if (i.mipmaps > most) Add(out, kDdsTooManyMips, std::to_string(i.mipmaps) + " mips, " + size + " has at most " + std::to_string(most));
    // Is the file as long as its levels need? Only where the size of a level is known.
    if (w > 65536 || h > 65536 || depth > 65536 || (!i.blockBytes && !i.bitsPerPixel)) return;
    uint64_t faces = 1;
    if (i.cubemap) {
        faces = 6;
        if (!i.dx10) {  // a legacy cube map says which faces it has
            uint64_t have = 0;
            for (uint32_t bit = 0x400; bit <= 0x8000; bit <<= 1)
                if (Rd32(d + 112) & bit) ++have;
            if (have) faces = have;
        }
    }
    const uint64_t slices = i.dx10 && i.arraySize > 1 ? std::min<uint64_t>(i.arraySize, 4096) : 1;
    const uint32_t levels = std::min(i.mipmaps, most);
    uint64_t top = 0, all = 0;
    for (uint32_t m = 0; m < levels; ++m) {
        const uint64_t mw = std::max<uint32_t>(1, w >> m), mh = std::max<uint32_t>(1, h >> m), md = std::max<uint32_t>(1, depth >> m);
        const uint64_t bytes = (i.blockBytes ? ((mw + 3) / 4) * ((mh + 3) / 4) * i.blockBytes : ((mw * i.bitsPerPixel + 7) / 8) * mh) * md;
        if (m == 0) top = bytes;
        all += bytes;
    }
    all *= faces * slices;
    const uint64_t header = i.dx10 ? 148 : 128;
    const uint64_t have = fileSize > header ? fileSize - header : 0;
    if (have < top) {
        Add(out, kDdsTopCut, size + " " + format + ": " + std::to_string(have) + " of " + std::to_string(top) + " bytes of the largest mip");
    } else if (have < all) {
        Add(out, kDdsTailCut, size + " " + format + ", " + std::to_string(levels) + " mip(s)" + (faces * slices > 1 ? " x " + std::to_string(faces * slices) : "") +
                                  ": " + std::to_string(have) + " of " + std::to_string(all) + " bytes");
    }
}

// Under a folder called "tintmasks" (Bethesda's face tint masks are 24-bit).
bool InTintMaskFolder(const std::string& path) {
    std::string p = "\\" + Lower(path);
    std::replace(p.begin(), p.end(), '/', '\\');
    return p.find("\\tintmasks\\") != std::string::npos;
}

// ---- pex ----

std::string Hex(uint32_t v, int digits) {
    char buf[16];
    snprintf(buf, sizeof(buf), "0x%0*X", digits, v);
    return buf;
}

}  // namespace

bool CheckScriptCall(const ScriptFormCall& c, AssetProblem* out) {
    const size_t dot = c.callee.rfind('.');
    const std::string cls = dot == std::string::npos ? std::string() : Lower(c.callee.substr(0, dot));
    const std::string fn = Lower(dot == std::string::npos ? c.callee : c.callee.substr(dot + 1));
    if (cls != "game" || (fn != "getform" && fn != "getformex")) return false;
    const std::string call = fn == "getform" ? "Game.GetForm" : "Game.GetFormEx";
    std::string where = c.object;
    if (!c.function.empty()) where += (where.empty() ? "" : ".") + c.function;
    if (!c.state.empty()) where += " (state " + c.state + ")";
    where += ", instruction " + std::to_string(c.ip);
    std::string kind = c.kind;
    for (char& ch : kind)
        if (ch == '-') ch = '_';
    if (kind == "dynamic") {
        out->rule = &AssetRules()[kPexComputed];
        out->detail = call + "(<computed FormID>) in " + where + ": the argument is not a constant, so its load-order byte cannot be checked statically; "
                      "if it is built from a hard-coded id, use Game.GetFormFromFile(<object id>, \"<plugin>.esp\")";
        if (fn == "getform") out->detail += "; Game.GetForm cannot take ids of 0x80000000 or above (light-plugin FE ids included), so if the id can reach them use Game.GetFormEx";
        return true;
    }
    const uint32_t raw = c.rawId, hi = raw >> 24;
    std::string text = call + "(" + Hex(raw, 8) + ") in " + where;
    if (kind == "property_default") {
        // Only an auto property's hidden variable (::<Property>_var, as the compiler names it) can be set by a plugin's VMAD.
        const std::string v = Lower(c.variable);
        const bool autoProperty = v.size() > 6 && v.compare(0, 2, "::") == 0 && v.compare(v.size() - 4, 4, "_var") == 0;
        text += autoProperty ? " (the default of a property: the plugin can set another)" : " (a script variable's initial value)";
    }
    if (fn == "getform" && raw > kGetFormMax) {
        out->rule = &AssetRules()[kPexGetFormLimit];
        out->detail = text + ": load-order byte " + Hex(hi, 2).substr(2);
        if (hi == 0xFE) out->detail += ", light slot " + Hex((raw >> 12) & 0xFFF, 3);
        out->detail += "; Game.GetForm takes a signed int and cannot take a FormID of 0x80000000 or above, so this call always returns None; use Game.GetFormEx";
        if (hi == 0xFE)
            out->detail += ", or better Game.GetFormFromFile(" + Hex(raw & 0xFFF, 3) + ", \"<plugin file name>\")";
        else if (hi != 0xFF)  // (FF is a form created during play: no plugin to name)
            out->detail += ", or better Game.GetFormFromFile(" + Hex(raw & 0xFFFFFF, 6) + ", \"<plugin>.esp\")";
    } else if (hi <= 4) {
        static const char* const kMasters[] = {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"};
        out->rule = &AssetRules()[kPexVanilla];
        out->detail = text + ": load-order byte " + Hex(hi, 2).substr(2) + " is " + kMasters[hi] + ", a fixed position, so it works; Game.GetFormFromFile(" + Hex(raw & 0xFFFFFF, 6) +
                      ", \"" + kMasters[hi] + "\") would be clearer";
    } else if (hi == 0xFE) {
        out->rule = &AssetRules()[kPexLoadOrder];
        out->detail = text + ": load-order byte FE, light slot " + Hex((raw >> 12) & 0xFFF, 3) + " (which plugin holds it depends on the load order); use Game.GetFormFromFile(" +
                      Hex(raw & 0xFFF, 3) + ", \"<plugin file name>\")";
    } else if (hi == 0xFF) {
        out->rule = &AssetRules()[kPexLoadOrder];
        out->detail = text + ": load-order byte FF, a form created during play (it exists only in that save), not a plugin's; for a plugin's form use Game.GetFormFromFile(<object id>, \"<plugin>.esp\")";
    } else {
        out->rule = &AssetRules()[kPexLoadOrder];
        out->detail = text + ": load-order byte " + Hex(hi, 2).substr(2) + " (which plugin holds it depends on the load order); use Game.GetFormFromFile(" + Hex(raw & 0xFFFFFF, 6) +
                      ", \"<plugin>.esp\")";
    }
    return true;
}

std::vector<AssetProblem> CheckScript(const uint8_t* d, size_t n, std::string* unreadable) {
    std::vector<AssetProblem> out;
    papyrus::pex::Script script;
    if (const papyrus::pex::Status st = papyrus::pex::read(d, n, script); st != papyrus::pex::Status::Ok) {
        if (unreadable) *unreadable = papyrus::pex::to_string(st);
        return out;
    }
    for (const auto& r : papyrus::pex::find_form_refs(script)) {
        ScriptFormCall c;
        c.callee = r.callee;
        c.object = r.object;
        c.state = r.state;
        c.function = r.function;
        c.ip = r.ip;
        c.kind = papyrus::pex::to_string(r.kind);
        c.rawId = static_cast<uint32_t>(r.formId);
        c.variable = r.variable;
        AssetProblem p;
        if (CheckScriptCall(c, &p)) out.push_back(std::move(p));
    }
    return out;
}

const std::vector<AssetRule>& AssetRules() {
    static const std::vector<AssetRule> rules(std::begin(kRules), std::end(kRules));
    return rules;
}

bool IsCheckedAsset(const std::string& ext) { return ext == "nif" || ext == "hkx" || ext == "dds" || ext == "pex"; }

size_t AssetBytesNeeded(const std::string& ext) {
    if (ext == "dds") return asset::kDdsProbeBytes;
    if (ext == "nif" || ext == "hkx" || ext == "pex") return kWholeCap;
    return 0;
}

std::vector<AssetProblem> CheckAsset(const std::string& ext, const uint8_t* d, size_t n, uint64_t fileSize, const std::string& path) {
    std::vector<AssetProblem> out;
    if (ext == "nif") CheckNif(d, n, &out);
    else if (ext == "hkx") CheckHkx(d, n, &out);
    else if (ext == "dds") CheckDds(d, n, fileSize, InTintMaskFolder(path), &out);
    else if (ext == "pex") out = CheckScript(d, n);
    return out;
}

// ---- Findings from facts ----

namespace {

struct FactFormat {
    bool known = false;
    uint32_t blockBytes = 0, bpp = 0;
};

// The size of a texel of a format as the dds row names it (asset::to_string(DdsFormat); an unlisted format is a FourCC or
// "DXGI n" there).
FactFormat FormatOfName(const std::string& f) {
    auto is = [&](const char* name) { return f.rfind(name, 0) == 0; };
    FactFormat r;
    r.known = true;
    if (is("BC1") || is("BC4")) r.blockBytes = 8;
    else if (is("BC2") || is("BC3") || is("BC5") || is("BC6H") || is("BC7")) r.blockBytes = 16;
    else if (is("R8G8B8A8") || is("B8G8R8A8") || is("B8G8R8X8")) r.bpp = 32;
    else if (is("R8G8B8") || is("B8G8R8")) r.bpp = 24;
    else if (f == "R8" || f == "A8" || f == "L8") r.bpp = 8;
    else if (f == "R8G8" || is("B5G6R5") || is("B5G5R5A1") || is("B4G4R4A4")) r.bpp = 16;
    else if (is("R16G16B16A16")) r.bpp = 64;
    else if (is("R32G32B32A32")) r.bpp = 128;
    else r.known = false;
    return r;
}

}  // namespace

namespace {

// What files.error says after its "<type>: " prefix, without the "(content is X)" tail ("truncated (empty file)" gives
// "truncated", with *empty set); the empty string when the error does not start with the prefix.
std::string ErrorStatus(const std::string& error, const char* prefix, bool* empty = nullptr, std::string* content = nullptr) {
    const std::string p = std::string(prefix) + ": ";
    if (empty) *empty = false;
    if (content) content->clear();
    if (error.compare(0, p.size(), p) != 0) return std::string();
    std::string s = error.substr(p.size());
    static const char kEmpty[] = " (empty file)";
    static const char kContent[] = " (content is ";
    const size_t e = s.find(kEmpty);
    if (e != std::string::npos) {
        if (empty) *empty = true;
        s.erase(e);
    }
    const size_t c = s.find(kContent);
    if (c != std::string::npos) {
        if (content) {
            *content = s.substr(c + sizeof(kContent) - 1);
            if (!content->empty() && content->back() == ')') content->pop_back();
        }
        s.erase(c);
    }
    return s;
}

}  // namespace

FactVerdict CheckFromFacts(const AssetFacts& f) {
    FactVerdict v;
    std::vector<AssetProblem>* out = &v.problems;
    if (f.ext == "nif") {
        if (!f.haveRow) {
            // CheckNif's wording, from what the build recorded.
            bool empty = false;
            const std::string status = ErrorStatus(f.error, "nif", &empty);
            Add(out, kNifBad, empty ? "empty file" : status.empty() ? "no readable header" : "header: " + status);
            v.needsRead = true;
        } else if (f.game == "le") {
            Add(out, kNifLe, f.skinStrips ? "strips in a skin partition" : "NiTriStrips shape");  // (a read adds the other cause, if any)
            v.needsRead = true;
        } else if (f.game == "unknown") {
            Add(out, kNifOtherVersion, "not a Skyrim NIF version");
            v.needsRead = true;
        } else if (f.game == "both") {
            v.mayHideMore = true;
        }
        // The header reads but the blocks do not (a truncated body): the mesh is damaged whatever its version (CheckNif's last
        // check). A mesh of an unknown version is only reported as that.
        if (f.haveRow && f.game != "unknown") {
            const std::string body = ErrorStatus(f.error, "nif body");
            if (!body.empty()) Add(out, kNifBad, "blocks: " + body);
        }
    } else if (f.ext == "hkx") {
        if (!f.haveRow || !f.valid) {
            Add(out, f.pointerSize == 4 ? kHkxLe : kHkxBad, f.pointerSize == 4 ? "pointer size 4" : "not a binary Havok packfile");
            v.needsRead = true;
        } else if (f.pointerSize == 4) {
            Add(out, kHkxLe, "pointer size 4");
            v.needsRead = true;
        }
    } else if (f.ext == "dds") {
        if (f.size == 0) {
            Add(out, kDdsBad, "empty file");
            return v;
        }
        if (!f.haveRow) {
            std::string content;
            const std::string status = ErrorStatus(f.error, "dds", nullptr, &content);
            Add(out, kDdsBad, status.empty() ? "no readable header" : status + (content == "PNG" ? " (it is a PNG)" : ""));
            v.needsRead = true;
            return v;
        }
        const uint32_t w = f.width, h = f.height;
        const std::string size = std::to_string(w) + "x" + std::to_string(h);
        if (w == 0 || h == 0) {
            Add(out, kDdsBad, "size " + size);
            return v;
        }
        const FactFormat fmt = FormatOfName(f.format);
        if (!fmt.known) v.needsRead = true;  // an unlisted format: the loadable test needs the header
        if (fmt.bpp == 24 && !InTintMaskFolder(f.path)) Add(out, kDds24Bit, size + " " + f.format);
        if (w > 16384 || h > 16384) Add(out, kDdsFormat, size + " is over 16384");
        if (fmt.blockBytes && (w % 4 || h % 4)) Add(out, kDdsBlockSize, size + " " + f.format);
        if ((w & (w - 1)) || (h & (h - 1))) Add(out, kDdsNotPow2, size + " " + f.format);
        if (w != h) Add(out, kDdsNotSquare, size);
        uint32_t most = 1;
        for (uint32_t m = std::max(w, h); m > 1; m >>= 1) ++most;
        if (f.mips > most) Add(out, kDdsTooManyMips, std::to_string(f.mips) + " mips, " + size + " has at most " + std::to_string(most));
        if (fmt.known && w <= 65536 && h <= 65536) {
            const uint64_t faces = f.cubemap ? 6 : 1;
            const uint64_t slices = f.dx10 && f.arraySize > 1 ? std::min<uint64_t>(f.arraySize, 4096) : 1;
            const uint32_t levels = std::min(f.mips, most);
            uint64_t top = 0, all = 0;
            for (uint32_t m = 0; m < levels; ++m) {
                const uint64_t mw = std::max<uint32_t>(1, w >> m), mh = std::max<uint32_t>(1, h >> m);
                const uint64_t bytes = fmt.blockBytes ? ((mw + 3) / 4) * ((mh + 3) / 4) * fmt.blockBytes : ((mw * fmt.bpp + 7) / 8) * mh;
                if (m == 0) top = bytes;
                all += bytes;
            }
            all *= faces * slices;
            const uint64_t header = f.dx10 ? 148 : 128;
            const uint64_t have = f.size > header ? f.size - header : 0;
            if (have < top) {
                Add(out, kDdsTopCut, size + " " + f.format + ": " + std::to_string(have) + " of " + std::to_string(top) + " bytes of the largest mip");
                v.needsRead = true;
            } else if (have < all) {
                Add(out, kDdsTailCut, size + " " + f.format + ": " + std::to_string(have) + " of " + std::to_string(all) + " bytes");
                v.needsRead = true;
            }
        }
    }
    return v;
}

// ---- The inputs ----

namespace {

struct LooseFile {
    std::wstring path;
    std::string ext;
};

struct Archive {
    std::wstring path;
    bsa::Reader reader;
};

struct Plan {
    std::vector<LooseFile> loose;
    std::vector<std::wstring> archives;
    std::vector<std::string> errors, notes;
    std::set<std::wstring> seen;  // one file is checked once, however it was named

    bool Once(const std::wstring& path) {
        std::wstring key = platform::KernelPath(path);
#ifdef _WIN32
        for (auto& c : key) c = static_cast<wchar_t>(towlower(c));
#endif
        return seen.insert(key).second;
    }
    void Loose(const std::wstring& path, const std::string& ext) {
        if (Once(path)) loose.push_back({path, ext});
    }
    void Bsa(const std::wstring& path) {
        if (Once(path)) archives.push_back(path);
    }
};

std::string ExtOf(const std::wstring& path) {
    const std::wstring name = platform::FileNameOf(path);
    const size_t dot = name.rfind(L'.');
    return dot == std::wstring::npos ? std::string() : Lower(platform::ToUtf8(name.substr(dot + 1)));
}

// Every asset file (and, with archivesToo, every archive) under a folder. Linked folders are not walked into (as
// build-assets does).
void Walk(const fs::path& root, bool archivesToo, Plan* plan) {
    std::vector<fs::path> todo = {root};
    std::vector<platform::DirEntry> entries;
    while (!todo.empty()) {
        const fs::path dir = std::move(todo.back());
        todo.pop_back();
        if (!platform::ListDir(platform::LongFsPath(dir), &entries)) {
            plan->errors.push_back(platform::ToUtf8(dir.wstring()) + ": the folder cannot be read");
            continue;
        }
        std::sort(entries.begin(), entries.end(), [](const platform::DirEntry& a, const platform::DirEntry& b) { return a.name < b.name; });
        for (const auto& e : entries) {
            if (e.isDir) {
                if (!e.isLink) todo.push_back(dir / e.name);
                continue;
            }
            const std::string ext = ExtOf(e.name);
            if (IsCheckedAsset(ext)) plan->Loose((dir / e.name).wstring(), ext);
            else if (ext == "bsa" && archivesToo) plan->Bsa((dir / e.name).wstring());
        }
    }
}

// A plugin's own assets: the archives the game loads because of its name (as build-assets decides: <Plugin>.bsa and
// <Plugin> - Textures.bsa beside it) and the loose folders named after it that hold checked types: its FaceGen meshes
// and tints.
void PluginAssets(const fs::path& plugin, Plan* plan) {
    fs::path folder = plugin.parent_path();
    if (folder.empty()) folder = L".";
    const std::wstring name = plugin.filename().wstring();
    const size_t before = plan->loose.size() + plan->archives.size();
    std::vector<platform::DirEntry> entries;
    std::vector<std::string> bsas;
    if (platform::ListDir(platform::LongFsPath(folder), &entries))
        for (const auto& e : entries)
            if (!e.isDir && ExtOf(e.name) == "bsa") bsas.push_back(platform::ToUtf8(e.name));
    std::sort(bsas.begin(), bsas.end());
    for (const auto& a : PlanArchives(bsas, {}, {platform::ToUtf8(name)})) plan->Bsa((folder / platform::FromUtf8(a.name)).wstring());
    for (const wchar_t* rel : {L"meshes\\actors\\character\\facegendata\\facegeom\\", L"textures\\actors\\character\\facegendata\\facetint\\"}) {
        const fs::path dir = platform::JoinRel(folder, std::wstring(rel) + name);
        std::error_code ec;
        if (fs::is_directory(platform::LongFsPath(dir), ec)) Walk(dir, false, plan);
    }
    if (plan->loose.size() + plan->archives.size() == before)
        plan->notes.push_back(platform::ToUtf8(name) + ": no archive of its name and no FaceGen folder of its name beside it");
}

bool PlanInputs(const AssetCheckOptions& opt, Plan* plan, std::string* error) {
    struct Input {
        fs::path path;
        std::string ext;
        bool folder;
    };
    std::vector<Input> inputs;
    for (const auto& in : opt.inputs) {
        fs::path p(in);
        const std::string ext = ExtOf(in);
        const bool plugin = ext == "esp" || ext == "esm" || ext == "esl";
        std::error_code ec;
        const bool dir = fs::is_directory(platform::LongFsPath(p), ec);
        bool file = !dir && fs::is_regular_file(platform::LongFsPath(p), ec);
        if (!dir && !file && plugin && p.is_relative() && !opt.data.empty()) {
            p = fs::path(opt.data) / p;
            file = fs::is_regular_file(platform::LongFsPath(p), ec);
        }
        if (!dir && !file) {
            *error = platform::ToUtf8(in) + ": no such file or folder";
            return false;
        }
        if (!dir && !plugin && ext != "bsa" && !IsCheckedAsset(ext)) {
            *error = platform::ToUtf8(in) + ": not a folder, a .nif / .hkx / .dds / .pex, a .bsa or a plugin";
            return false;
        }
        inputs.push_back({p, ext, dir});
    }
    for (const auto& in : inputs) {
        if (in.folder) Walk(in.path, true, plan);
        else if (in.ext == "bsa") plan->Bsa(in.path.wstring());
        else if (IsCheckedAsset(in.ext)) plan->Loose(in.path.wstring(), in.ext);
        else PluginAssets(in.path, plan);
    }
    return true;
}

// What one worker found.
struct Found {
    std::vector<AssetFinding> findings;
    std::vector<uint64_t> counts = std::vector<uint64_t>(kRuleCount, 0);
    uint64_t nif = 0, hkx = 0, dds = 0, pex = 0;
    std::vector<std::string> errors, unreadable;  // unreadable: scripts the Papyrus reader refuses ("file[:entry]: status")

    void Take(const std::string& ext, std::vector<AssetProblem> problems, const std::string& file, const std::string& entry, checks::TierSet tiers) {
        if (ext == "nif") ++nif;
        else if (ext == "hkx") ++hkx;
        else if (ext == "pex") ++pex;
        else ++dds;
        for (auto& p : problems) {
            ++counts[static_cast<size_t>(p.rule - AssetRules().data())];
            if (checks::HasTier(tiers, p.rule->tier)) findings.push_back({p.rule, file, entry, std::move(p.detail)});
        }
    }
};

std::string OverCap(uint64_t size, size_t cap) {
    return "not checked: " + std::to_string(size) + " bytes, over the " + std::to_string(cap) + " that are read";
}

void CheckLoose(const LooseFile& f, checks::TierSet tiers, std::vector<uint8_t>* buf, Found* out) {
    const std::string name = platform::ToUtf8(f.path);
    const fs::path path = platform::LongFsPath(f.path);
    const size_t want = AssetBytesNeeded(f.ext);
    uint64_t size = 0;
    // The size first: a mesh or Havok file over the cap is not read at all.
    platform::FileInfo info;
    if (f.ext != "dds" && platform::Stat(path, &info) && info.size > want) {
        out->errors.push_back(name + ": " + OverCap(info.size, want));
        return;
    }
    if (!platform::ReadPrefix(path, want, buf, &size)) {
        out->errors.push_back(name + ": cannot be read");
        return;
    }
    if (f.ext == "pex") {
        std::string unread;
        std::vector<AssetProblem> problems = CheckScript(buf->data(), buf->size(), &unread);
        if (!unread.empty()) return out->unreadable.push_back(name + ": " + unread);
        return out->Take(f.ext, std::move(problems), name, "", tiers);
    }
    out->Take(f.ext, CheckAsset(f.ext, buf->data(), buf->size(), size, name), name, "", tiers);
}

void CheckEntry(const Archive& a, uint32_t index, checks::TierSet tiers, std::vector<uint8_t>* buf, Found* out) {
    const std::string archive = platform::ToUtf8(a.path);
    bsa::Entry e;
    std::string_view folder, file;
    if (a.reader.entry(index, e) != bsa::Status::Ok || a.reader.folder_name(e.folderIndex, folder) != bsa::Status::Ok ||
        a.reader.file_name(e, file) != bsa::Status::Ok) {
        out->errors.push_back(archive + ": entry " + std::to_string(index) + " cannot be read");
        return;
    }
    std::string raw(folder);
    if (!raw.empty()) raw += '\\';
    raw.append(file);
    const std::string entry = TextToUtf8(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
    const size_t dot = entry.rfind('.');
    const std::string ext = dot == std::string::npos ? std::string() : Lower(entry.substr(dot + 1));
    if (!IsCheckedAsset(ext)) return;
    uint32_t size = 0;
    bsa::Status s = a.reader.uncompressed_size(e, size);
    if (s == bsa::Status::Ok) {
        const size_t cap = ext == "dds" ? kPackedCap : AssetBytesNeeded(ext);
        if (size > cap) {
            out->errors.push_back(archive + ":" + entry + ": " + OverCap(size, cap));
            return;
        }
        s = a.reader.read(e, *buf, cap);
    }
    if (s != bsa::Status::Ok) {
        // The entry is there but does not unpack: the game cannot load it either.
        if (ext == "pex") return out->unreadable.push_back(archive + ":" + entry + ": in the archive: " + bsa::to_string(s));
        const RuleIndex bad = ext == "nif" ? kNifBad : ext == "hkx" ? kHkxBad : kDdsBad;
        out->Take(ext, {{&AssetRules()[bad], std::string("in the archive: ") + bsa::to_string(s)}}, archive, entry, tiers);
        return;
    }
    if (ext == "pex") {
        std::string unread;
        std::vector<AssetProblem> problems = CheckScript(buf->data(), buf->size(), &unread);
        if (!unread.empty()) return out->unreadable.push_back(archive + ":" + entry + ": " + unread);
        return out->Take(ext, std::move(problems), archive, entry, tiers);
    }
    out->Take(ext, CheckAsset(ext, buf->data(), buf->size(), buf->size(), entry), archive, entry, tiers);
}

}  // namespace

bool CheckAssets(const AssetCheckOptions& opt, AssetCheckReport* out, std::string* error) {
    Plan plan;
    if (!PlanInputs(opt, &plan, error)) return false;
    // The work: every loose file, then every entry of every archive.
    std::vector<std::unique_ptr<Archive>> archives;
    std::vector<size_t> firstOf;  // per archive, the number of its first entry in the work
    size_t total = plan.loose.size();
    for (const auto& path : plan.archives) {
        auto a = std::make_unique<Archive>();
        a->path = path;
        const bsa::Status s = a->reader.open(platform::LongFsPath(path));
        if (s != bsa::Status::Ok) {
            plan.errors.push_back(platform::ToUtf8(path) + ": " + bsa::to_string(s));
            continue;
        }
        firstOf.push_back(total);
        total += a->reader.header().fileCount;
        archives.push_back(std::move(a));
    }
    int threads = opt.threads > 0 ? opt.threads : static_cast<int>(std::thread::hardware_concurrency());
    threads = std::max(1, std::min(threads, 16));
    std::atomic<size_t> next{0};
    std::vector<Found> found(static_cast<size_t>(threads));
    auto work = [&](Found* mine) {
        std::vector<uint8_t> buf;
        for (;;) {
            const size_t k = next++;
            if (k >= total) return;
            try {
                if (k < plan.loose.size()) {
                    CheckLoose(plan.loose[k], opt.tiers, &buf, mine);
                } else {
                    const size_t at = static_cast<size_t>(std::upper_bound(firstOf.begin(), firstOf.end(), k) - firstOf.begin()) - 1;
                    CheckEntry(*archives[at], static_cast<uint32_t>(k - firstOf[at]), opt.tiers, &buf, mine);
                }
            } catch (const std::exception& ex) {
                mine->errors.push_back(std::string("a file could not be checked: ") + ex.what());
            }
            if (buf.capacity() > (size_t{32} << 20)) std::vector<uint8_t>().swap(buf);
        }
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < threads; ++t) pool.emplace_back(work, &found[static_cast<size_t>(t)]);
    work(&found[0]);
    for (auto& t : pool) t.join();

    out->counts.assign(kRuleCount, 0);
    out->looseFiles = plan.loose.size();
    out->archives = archives.size();
    out->errors = std::move(plan.errors);
    out->notes = std::move(plan.notes);
    std::vector<std::string> fileErrors, unreadable;
    for (auto& f : found) {
        for (size_t r = 0; r < kRuleCount; ++r) out->counts[r] += f.counts[r];
        out->nif += f.nif;
        out->hkx += f.hkx;
        out->dds += f.dds;
        out->pex += f.pex;
        std::move(f.unreadable.begin(), f.unreadable.end(), std::back_inserter(unreadable));
        std::move(f.findings.begin(), f.findings.end(), std::back_inserter(out->findings));
        std::move(f.errors.begin(), f.errors.end(), std::back_inserter(fileErrors));
    }
    std::sort(fileErrors.begin(), fileErrors.end());
    std::move(fileErrors.begin(), fileErrors.end(), std::back_inserter(out->errors));
    if (!unreadable.empty()) {
        // (A note, not an error: there is no check for a script the reader refuses, and a folder of mods holds a few.)
        std::sort(unreadable.begin(), unreadable.end());
        std::string first;
        for (size_t i = 0; i < unreadable.size() && i < 3; ++i) first += (i ? "; " : "") + unreadable[i];
        out->notes.push_back(std::to_string(unreadable.size()) + " script(s) could not be read by the Papyrus reader, so their Game.GetForm calls are not checked: " + first +
                             (unreadable.size() > 3 ? "; ..." : ""));
    }
    std::sort(out->findings.begin(), out->findings.end(), [](const AssetFinding& a, const AssetFinding& b) {
        if (a.rule->tier != b.rule->tier) return a.rule->tier > b.rule->tier;
        if (a.rule != b.rule) return a.rule < b.rule;
        if (a.file != b.file) return a.file < b.file;
        if (a.entry != b.entry) return a.entry < b.entry;
        return a.detail < b.detail;
    });
    return true;
}

}  // namespace assets
}  // namespace skqe
