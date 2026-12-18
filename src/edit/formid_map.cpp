#include "edit/formid_map.h"
#include "side_files.h"
#include "edit/eslify.h"
#include "edit/eslmap.h"
#include "edit/ops.h"

#include "platform/platform.h"

#include <cstring>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "pattern_value.h"

namespace skqe::edit {
namespace {

uint32_t Crc32Update(uint32_t c, const uint8_t* p, size_t n) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int k = 0; k < 8; ++k) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            table[i] = v;
        }
        ready = true;
    }
    c = ~c;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

std::string Narrow(const std::wstring& w) {
    return skqe::platform::ToUtf8(w);
}

Value IdentityValue(const FileIdentity& id) {
    Value v = Value::Map();
    v.Set("size", Value::Int(static_cast<int64_t>(id.size)));
    v.Set("mtime", Value::Str(id.mtime));
    v.Set("mtime_epoch", Value::Int(id.mtimeEpoch));
    v.Set("crc32", Value::Str(id.crc32));
    return v;
}

void ReadIdentity(const Value* v, FileIdentity* out) {
    if (!v || v->kind() != Value::Kind::Map) return;
    const Value* crc = v->Find("crc32");
    out->known = crc && crc->kind() == Value::Kind::String && !crc->AsString().empty();  // "original": {} identifies nothing
    if (const Value* x = v->Find("size")) out->size = static_cast<uint64_t>(x->AsInt());
    if (const Value* x = v->Find("mtime")) out->mtime = x->AsString();
    if (const Value* x = v->Find("mtime_epoch")) out->mtimeEpoch = x->AsInt();
    if (const Value* x = v->Find("crc32")) out->crc32 = x->AsString();
}

// An editor ID as a map document holds it: UTF-8. Older documents wrote the plugin's Windows-1252 bytes as they
// were; those read as Windows-1252.
std::string EditorIdText(const std::string& s) { return TextToUtf8(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

std::string Str(const Value& v, const char* key) {
    const Value* x = v.Find(key);
    return x && x->kind() == Value::Kind::String ? x->AsString() : std::string();
}

// "# original: size 1888, mtime 2020-11-12T21:07:54Z, crc32 4F5D9A1F"
void ParseIdentityLine(const std::string& rest, FileIdentity* out) {
    unsigned long long size = 0;
    char mtime[64] = {0}, crc[16] = {0};
    if (sscanf(rest.c_str(), " size %llu, mtime %63[^,], crc32 %15s", &size, mtime, crc) == 3) {
        out->known = true;
        out->size = size;
        out->mtime = mtime;
        out->crc32 = crc;
    }
}

std::vector<std::string> SplitCsv(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quoted) {
            if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') {
                cur.push_back('"');
                ++i;
            } else if (c == '"') {
                quoted = false;
            } else {
                cur.push_back(c);
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

std::string CsvField(const std::string& s) {
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string q = "\"";
    for (char c : s) {
        if (c == '"') q += "\"\"";
        else q.push_back(c);
    }
    return q + "\"";
}

bool ReadCsv(const std::string& text, MapDocument* out, std::string* error) {
    std::istringstream in(text);
    std::string line;
    DependentSection* dep = nullptr;
    AnomalousPatch* anomalous = nullptr;
    bool header = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line[0] == '#') {
            std::string body = line.substr(1);
            while (!body.empty() && body[0] == ' ') body.erase(0, 1);
            auto after = [&](const char* key) -> const char* {
                size_t n = strlen(key);
                return body.compare(0, n, key) == 0 ? body.c_str() + n : nullptr;
            };
            if (const char* r = after("plugin:")) out->plugin = std::string(r + (*r == ' '));
            else if (const char* r2 = after("dependent:")) {
                out->dependents.push_back({});
                dep = &out->dependents.back();
                dep->plugin = std::string(r2 + (*r2 == ' '));
            } else if (const char* r3 = after("original:")) ParseIdentityLine(r3, dep ? &dep->original : &out->original);
            else if (const char* r4 = after("compacted:")) ParseIdentityLine(r4, &out->compacted);
            else if (const char* r5 = after("updated:")) {
                if (dep) ParseIdentityLine(r5, &dep->updated);
            } else if (const char* r6 = after("map source:")) out->mapSource = std::string(r6 + (*r6 == ' '));
            else if (const char* r7 = after("uses ")) {
                if (dep) dep->usesRecords = strtoul(r7, nullptr, 10);
            } else if (const char* r8 = after("anomalous patch:")) {
                out->anomalous.push_back({});
                out->anomalous.back().plugin = std::string(r8 + (*r8 == ' '));
                anomalous = &out->anomalous.back();
                dep = nullptr;
            } else if (const char* r9 = after("identity:")) {
                if (anomalous) ParseIdentityLine(r9, &anomalous->identity);
            } else if (const char* r10 = after("injected record:")) {
                if (anomalous) anomalous->records.push_back(std::string(r10 + (*r10 == ' ')));
            } else if (const char* r11 = after("status:")) {
                if (anomalous) anomalous->status = std::string(r11 + (*r11 == ' '));
            } else if (const char* r12 = after("next object id:")) {
                uint32_t id = 0;
                std::string t(r12 + (*r12 == ' '));
                t = t.substr(0, t.find(' '));
                if (ParseHexId(t, &id)) out->nextObjectId = id;
            }
            continue;
        }
        auto f = SplitCsv(line);
        if (f.size() >= 2 && f[0] == "old_id") {
            header = true;
            continue;
        }
        if (!header || f.size() < 2) {
            *error = "not a map: expected old_id,new_id rows after a header line";
            return false;
        }
        if (dep) {
            MiniRow r;
            if (!ParseHexId(f[0], &r.oldId) || !ParseHexId(f[1], &r.newId)) {
                *error = "bad row: " + line;
                return false;
            }
            dep->map.push_back(r);
            continue;
        }
        MapRow r;
        if (!ParseHexId(f[0], &r.oldId)) {
            *error = "bad row: " + line;
            return false;
        }
        r.placed = !f[1].empty();
        if (r.placed && !ParseHexId(f[1], &r.newId)) {
            *error = "bad new_id: " + line;
            return false;
        }
        if (f.size() > 2) r.type = f[2];
        if (f.size() > 3) r.editorId = EditorIdText(f[3]);
        if (f.size() > 4) r.how = f[4];
        out->rows.push_back(std::move(r));
    }
    return true;
}

bool ReadJson(const std::string& text, MapDocument* out, std::string* error) {
    Value v;
    if (!ParseJson(text, &v, error) || v.kind() != Value::Kind::Map) {
        if (error->empty()) *error = "not a JSON object";
        return false;
    }
    out->plugin = Str(v, "plugin");
    ReadIdentity(v.Find("original"), &out->original);
    ReadIdentity(v.Find("compacted"), &out->compacted);
    out->mapSource = Str(v, "map_source");
    if (uint32_t id = 0; ParseHexId(Str(v, "next_object_id"), &id)) out->nextObjectId = id;
    const Value* map = v.Find("map");
    if (!map || map->kind() != Value::Kind::List) {
        *error = "no \"map\" list";
        return false;
    }
    for (const Value& item : map->Items()) {
        MapRow r;
        if (!ParseHexId(Str(item, "old_id"), &r.oldId)) {
            *error = "a map row without a valid old_id";
            return false;
        }
        std::string nid = Str(item, "new_id");
        r.placed = !nid.empty();
        if (r.placed && !ParseHexId(nid, &r.newId)) {
            *error = "a map row with a bad new_id: \"" + nid + "\"";
            return false;
        }
        r.type = Str(item, "type");
        r.editorId = EditorIdText(Str(item, "editor_id"));
        r.how = Str(item, "how");
        r.hash = Str(item, "hash");
        out->rows.push_back(std::move(r));
    }
    if (const Value* deps = v.Find("dependents"); deps && deps->kind() == Value::Kind::List) {
        for (const Value& d : deps->Items()) {
            DependentSection s;
            s.plugin = Str(d, "plugin");
            ReadIdentity(d.Find("original"), &s.original);
            ReadIdentity(d.Find("updated"), &s.updated);
            if (const Value* u = d.Find("uses_records")) s.usesRecords = static_cast<size_t>(u->AsInt());
            if (const Value* m = d.Find("map"); m && m->kind() == Value::Kind::List) {
                for (const Value& item : m->Items()) {
                    MiniRow r;
                    if (ParseHexId(Str(item, "old_id"), &r.oldId) && ParseHexId(Str(item, "new_id"), &r.newId)) s.map.push_back(r);
                }
            }
            out->dependents.push_back(std::move(s));
        }
    }
    if (const Value* an = v.Find("anomalous_patches"); an && an->kind() == Value::Kind::List) {
        for (const Value& a : an->Items()) {
            AnomalousPatch ap;
            ap.plugin = Str(a, "plugin");
            ReadIdentity(a.Find("identity"), &ap.identity);
            ap.status = Str(a, "status");
            if (ap.status.rfind("not updated: injects records", 0) == 0) ap.status.clear();  // the default text
            if (const Value* rs = a.Find("injected_records"); rs && rs->kind() == Value::Kind::List)
                for (const Value& r : rs->Items())
                    if (r.kind() == Value::Kind::String) ap.records.push_back(r.AsString());
            out->anomalous.push_back(std::move(ap));
        }
    }
    return true;
}

std::string IdentityLine(const char* label, const FileIdentity& id) {
    char buf[256];
    snprintf(buf, sizeof(buf), "# %s: size %llu, mtime %s, crc32 %s\n", label, static_cast<unsigned long long>(id.size), id.mtime.c_str(),
             id.crc32.c_str());
    return buf;
}

}  // namespace

std::string Hex6Id(uint32_t id) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%06X", id & 0xFFFFFF);
    return buf;
}

bool ParseHexId(const std::string& s, uint32_t* out) {
    if (s.empty() || s.size() > 8) return false;
    uint64_t v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;  // signs, spaces, "0x", anything not hex
        v = v << 4 | static_cast<uint64_t>(d);
    }
    if (v > 0xFFFFFF) return false;  // 7-8 digits name a load order index: only 00 is an object ID
    *out = static_cast<uint32_t>(v);
    return true;
}

uint32_t LowestInjectedId(const std::vector<MapRow>& rows) {
    uint32_t lowest = 0;
    for (const auto& r : rows)
        if (IsInjectedRow(r) && r.placed && (lowest == 0 || r.newId < lowest)) lowest = r.newId;
    return lowest;
}

bool SameRenumbering(const MapDocument& a, const MapDocument& b) {
    auto key = [](const MapDocument& d) {
        std::vector<std::pair<uint32_t, int64_t>> k;
        for (const auto& r : d.rows) {
            if (!r.placed) k.push_back({r.oldId, -1});
            else if (r.newId != r.oldId) k.push_back({r.oldId, static_cast<int64_t>(r.newId)});
        }
        std::sort(k.begin(), k.end());
        return k;
    };
    return key(a) == key(b);
}

std::vector<FileNamedById> FilesNamedByIds(const std::string& plugin, const std::vector<MapRow>& rows) {
    // FaceGen and voice files name the record by its FormID with index 00, eight hex digits. The seq file
    // (seq\<plugin without extension>.seq) lists the start-game-enabled quests by FormID.
    std::vector<FileNamedById> out;
    auto id8 = [](uint32_t id) { return "00" + Hex6Id(id); };
    const std::string geom = "meshes\\actors\\character\\facegendata\\facegeom\\" + plugin + "\\";
    const std::string tint = "textures\\actors\\character\\facegendata\\facetint\\" + plugin + "\\";
    const std::string voice = "sound\\voice\\" + plugin + "\\*\\*_";
    bool quest = false;
    for (const auto& r : rows) {
        if (!r.placed || r.newId == r.oldId) continue;
        if (r.type == "NPC_") {
            out.push_back({r.type, geom + id8(r.oldId) + ".nif", geom + id8(r.newId) + ".nif"});
            out.push_back({r.type, tint + id8(r.oldId) + ".dds", tint + id8(r.newId) + ".dds"});
        } else if (r.type == "INFO") {
            out.push_back({r.type, voice + id8(r.oldId) + "_*", voice + id8(r.newId) + "_*"});
        } else if (r.type == "QUST") {
            quest = true;
        }
    }
    if (quest) out.push_back({"QUST", "seq\\" + plugin.substr(0, plugin.find_last_of('.')) + ".seq", ""});
    return out;
}

bool IdentityOf(const std::wstring& path, FileIdentity* out) {
    std::ifstream in(LongPathOf(std::filesystem::path(path)), std::ios::binary);
    if (!in) return false;
    uint32_t crc = 0;
    uint64_t size = 0;
    std::vector<char> buf(1 << 20);
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        std::streamsize got = in.gcount();
        if (got <= 0) break;
        crc = Crc32Update(crc, reinterpret_cast<const uint8_t*>(buf.data()), static_cast<size_t>(got));
        size += static_cast<uint64_t>(got);
    }
    skqe::platform::FileInfo fi;
    if (!skqe::platform::Stat(std::filesystem::path(path), &fi)) return false;
    const int64_t epoch = skqe::platform::UnixFromFileTime(fi.writeTime);
    time_t tt = static_cast<time_t>(epoch);
    tm utc{};
    skqe::platform::UtcTime(tt, &utc);
    char when[32];
    strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &utc);
    char crcText[16];
    snprintf(crcText, sizeof(crcText), "%08X", crc);
    out->known = true;
    out->size = size;
    out->mtime = when;
    out->mtimeEpoch = epoch;
    out->crc32 = crcText;
    return true;
}

bool ReadMapDocument(const std::wstring& path, MapDocument* out, std::string* error) {
    std::wstring ext = std::filesystem::path(path).extension().wstring();
    for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
    if (ext == L".txt") {
        // The ESLification catalog's own format (<plugin>_FormIDMap.txt).
        EslMap m;
        if (!ReadEslMap(path, &m, error)) return false;
        return EslMapToDocument(m, out, error);
    }
    std::ifstream in(LongPathOf(std::filesystem::path(path)), std::ios::binary);
    if (!in) {
        *error = "cannot read " + Narrow(path);
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    *out = MapDocument{};
    bool ok = ext == L".csv" ? ReadCsv(text, out, error) : ReadJson(text, out, error);
    if (ok && out->plugin.empty()) {
        *error = "the map does not name its plugin";
        return false;
    }
    if (!ok && !error->empty()) *error = Narrow(path) + ": " + *error;
    return ok;
}

bool MayWriteMapFile(const std::wstring& path, std::string* why) {
    std::wstring ext = std::filesystem::path(path).extension().wstring();
    for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
    const bool json = ext == L".json";
    // The two forms WriteMapDocument writes: JSON with a "map_source" key, CSV that begins "# plugin: ".
    return MayWriteSideFile(path, {}, [&](const std::string& head) {
        return head.empty() || (json ? head[0] == '{' && head.find("\"map_source\"") != std::string::npos
                                     : head.compare(0, 10, "# plugin: ") == 0);
    }, why, "move it away, or give another place for the map document (--map-doc, --out-plan)");
}

bool WriteMapDocument(const std::wstring& path, const MapDocument& doc, std::string* error) {
    std::filesystem::path base(path);
    std::wstring ext = base.extension().wstring();
    for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
    if (ext == L".json" || ext == L".csv") base.replace_extension();
    std::filesystem::path jsonPath = base, csvPath = base;
    jsonPath += L".json";
    csvPath += L".csv";
    if (InGameFolder(jsonPath.wstring()) || InGameFolder(csvPath.wstring())) {
        *error = std::string("refused: the FormID map document ") + kGameFolderRefusal;
        return false;
    }
    for (const auto& p : {jsonPath, csvPath}) {
        std::string why;
        if (!MayWriteMapFile(p.wstring(), &why)) {
            *error = "refused: " + why;
            return false;
        }
    }

    size_t renumbered = 0, notPlaced = 0;
    for (const auto& r : doc.rows) {
        if (!r.placed) ++notPlaced;
        else if (r.newId != r.oldId) ++renumbered;
    }
    // Key order: plugin, identities, counts, dependents, then the map (the published format).
    Value v = Value::Map();
    v.Set("plugin", Value::Str(doc.plugin));
    v.Set("original", IdentityValue(doc.original));
    v.Set("compacted", IdentityValue(doc.compacted));
    v.Set("map_source", Value::Str(doc.mapSource));
    v.Set("records", Value::Int(static_cast<int64_t>(doc.rows.size())));
    v.Set("renumbered", Value::Int(static_cast<int64_t>(renumbered)));
    v.Set("not_placed", Value::Int(static_cast<int64_t>(notPlaced)));
    const uint32_t lowestInjected = LowestInjectedId(doc.rows);
    if (doc.nextObjectId) v.Set("next_object_id", Value::Str(Hex6Id(doc.nextObjectId)));
    if (doc.nextObjectId && lowestInjected) {
        int64_t room = lowestInjected > doc.nextObjectId ? static_cast<int64_t>(lowestInjected - doc.nextObjectId) : 0;
        v.Set("ids_before_accepted_injections", Value::Int(room));
        v.Set("ids_before_accepted_injections_note",
              Value::Str("the next object ID " + Hex6Id(doc.nextObjectId) + " counts up toward the accepted injections at " + Hex6Id(lowestInjected) +
                         ": after " + std::to_string(room) + " new record(s) the plugin's own new records take IDs the injected records hold"));
    }
    const auto files = FilesNamedByIds(doc.plugin, doc.rows);
    if (!files.empty()) {
        Value fv = Value::Map();
        fv.Set("note", Value::Str("files named by the old IDs (FaceGen, voice) or holding them (seq): rename or regenerate them; skqe-w "
                                  "does not. * stands for any voice type folder or text."));
        Value list = Value::List();
        for (const auto& f : files) {
            Value e = Value::Map();
            e.Set("type", Value::Str(f.type));
            e.Set("old", Value::Str(f.oldPath));
            e.Set("new", Value::Str(f.newPath.empty() ? "(regenerate: it lists quests by FormID)" : f.newPath));
            list.Items().push_back(std::move(e));
        }
        fv.Set("files", std::move(list));
        v.Set("files_named_by_ids", std::move(fv));
    }
    Value deps = Value::List();
    for (const auto& d : doc.dependents) {
        Value dv = Value::Map();
        dv.Set("plugin", Value::Str(d.plugin));
        dv.Set("original", IdentityValue(d.original));
        dv.Set("updated", IdentityValue(d.updated));
        dv.Set("uses_records", Value::Int(static_cast<int64_t>(d.usesRecords)));
        dv.Set("renumbered_records_used", Value::Int(static_cast<int64_t>(d.map.size())));
        Value m = Value::List();
        for (const auto& r : d.map) {
            Value rv = Value::Map();
            rv.Set("old_id", Value::Str(Hex6Id(r.oldId)));
            rv.Set("new_id", Value::Str(Hex6Id(r.newId)));
            m.Items().push_back(std::move(rv));
        }
        dv.Set("map", std::move(m));
        deps.Items().push_back(std::move(dv));
    }
    v.Set("dependents", std::move(deps));
    if (!doc.anomalous.empty()) {
        Value an = Value::List();
        for (const auto& a : doc.anomalous) {
            Value av = Value::Map();
            av.Set("plugin", Value::Str(a.plugin));
            av.Set("identity", IdentityValue(a.identity));
            av.Set("status", Value::Str(a.status.empty() ? "not updated: injects records into " + doc.plugin + "; most likely an out-of-date patch, replace it"
                                                         : a.status));
            Value rs = Value::List();
            for (const auto& r : a.records) rs.Items().push_back(Value::Str(r));
            av.Set("injected_records", std::move(rs));
            an.Items().push_back(std::move(av));
        }
        v.Set("anomalous_patches", std::move(an));
    }
    Value rows = Value::List();
    for (const auto& r : doc.rows) {
        Value rv = Value::Map();
        rv.Set("old_id", Value::Str(Hex6Id(r.oldId)));
        rv.Set("new_id", Value::Str(r.placed ? Hex6Id(r.newId) : std::string()));
        rv.Set("type", Value::Str(r.type));
        rv.Set("editor_id", Value::Str(r.editorId));
        rv.Set("how", Value::Str(r.how));
        if (!r.hash.empty()) rv.Set("hash", Value::Str(r.hash));
        rows.Items().push_back(std::move(rv));
    }
    v.Set("map", std::move(rows));
    std::string json;
    WriteJson(v, &json);
    json += "\n";

    std::string csv = "# plugin: " + doc.plugin + "\n";
    csv += IdentityLine("original", doc.original);
    csv += IdentityLine("compacted", doc.compacted);
    csv += "# map source: " + doc.mapSource + "\n";
    if (doc.nextObjectId) {
        csv += "# next object id: " + Hex6Id(doc.nextObjectId);
        if (lowestInjected)
            csv += " (" + std::to_string(lowestInjected > doc.nextObjectId ? lowestInjected - doc.nextObjectId : 0) +
                   " ID(s) before the accepted injections at " + Hex6Id(lowestInjected) + ")";
        csv += "\n";
    }
    for (const auto& f : files)
        csv += "# file named by an ID: " + f.type + " " + f.oldPath + " -> " + (f.newPath.empty() ? "(regenerate)" : f.newPath) + "\n";
    csv += "old_id,new_id,type,editor_id,how\n";
    for (const auto& r : doc.rows)
        csv += Hex6Id(r.oldId) + "," + (r.placed ? Hex6Id(r.newId) : std::string()) + "," + CsvField(r.type) + "," + CsvField(r.editorId) + "," +
               CsvField(r.how) + "\n";
    for (const auto& d : doc.dependents) {
        csv += "\n# dependent: " + d.plugin + "\n";
        csv += IdentityLine("original", d.original);
        csv += IdentityLine("updated", d.updated);
        csv += "# uses " + std::to_string(d.usesRecords) + " of this plugin's records, " + std::to_string(d.map.size()) +
               " of them renumbered\n";
        csv += "old_id,new_id\n";
        for (const auto& r : d.map) csv += Hex6Id(r.oldId) + "," + Hex6Id(r.newId) + "\n";
    }
    for (const auto& a : doc.anomalous) {
        csv += "\n# anomalous patch: " + a.plugin + "\n";
        csv += IdentityLine("identity", a.identity);
        if (a.status.empty())
            csv += "# not updated: injects " + std::to_string(a.records.size()) + " record(s) into " + doc.plugin +
                   "; most likely an out-of-date patch, replace it\n";
        else
            csv += "# status: " + a.status + "\n";
        for (const auto& r : a.records) csv += "# injected record: " + r + "\n";
    }
    for (const auto& [p, text] : {std::pair{jsonPath, &json}, std::pair{csvPath, &csv}}) {
        std::ofstream o(LongPathOf(p), std::ios::binary | std::ios::trunc);
        o << *text;
        if (!o) {
            *error = "cannot write " + Narrow(p.wstring());
            return false;
        }
    }
    return true;
}

// Two renumberings of one plugin in one run (apply-map, change-formid) make one map: the input's IDs to the output's.
// `later`'s rows hold every own record at its time, keyed by the ID `earlier` gave it. A later row no earlier row
// reaches is a record made in between: not in the input, so not in the map (its ID may even be an input ID that was
// renumbered away, which would list that old ID twice).
void ComposeMapRows(MapDocument* earlier, const MapDocument& later) {
    std::map<uint32_t, const MapRow*> byOld;
    for (const auto& r : later.rows) byOld[r.oldId] = &r;
    for (auto& r : earlier->rows) {
        if (!r.placed) continue;
        auto it = byOld.find(r.newId);
        if (it == byOld.end()) continue;
        const MapRow& l = *it->second;
        if (l.placed && l.newId != l.oldId) {
            r.newId = l.newId;
            r.how = r.how == "unchanged" || r.how.empty() ? l.how : r.how + "; " + l.how;
        }
        if (!l.editorId.empty()) r.editorId = l.editorId;
    }
    std::sort(earlier->rows.begin(), earlier->rows.end(), [](const MapRow& a, const MapRow& b) { return a.oldId < b.oldId; });
    if (earlier->mapSource != later.mapSource) earlier->mapSource += "; then " + later.mapSource;
}

}  // namespace skqe::edit
