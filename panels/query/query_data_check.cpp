// Prints what the panel's data layer returns for a few lookups, without Qt.
// query_data_check <plugins.db> [assets.db] [question] [form_key hex]
#include "query_data.h"
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
using namespace skqe::panel;
int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: query_data_check plugins.db [assets.db] [question] [key-hex]\n"); return 2; }
    try {
        QueryData d;
        OpenResult o = d.Open(argv[1], argc > 2 ? argv[2] : "");
        std::printf("open ok=%d schema=%d assets=%d err=%s plugins=%lld forms=%lld\n", o.ok, o.schema, o.assetSchema,
                    o.error.c_str(), (long long)o.plugins, (long long)o.forms);
        if (!o.ok) return 1;
        std::printf("scope: %zu plugins\n", d.Scope().size());
        const std::string q = argc > 3 ? argv[3] : "id:801";
        Result r = d.Ask(q, {}, 0, 20);
        if (const char* rep = std::getenv("QDC_REPEAT"))   // timing: the same question again, warm
            for (int i = 0, n = std::atoi(rep); i < n; ++i) {
                Result w = d.Ask(q, {}, 0, 500);
                std::printf("  repeat %d: first page of %zu rows in %.0f ms\n", i + 1, w.rows.size(), w.ms);
            }
        std::printf("ask '%s': kind=%d rows=%zu total=%lld openKey=%llx msg=%s interp=%s (%.0f ms)\n", q.c_str(), (int)r.kind,
                    r.rows.size(), (long long)r.total, (long long)r.openKey, r.message.c_str(), r.interpreted.c_str(), r.ms);
        for (size_t i = 0; i < r.rows.size() && i < 5; ++i) {
            for (auto& c : r.rows[i]) std::printf("%s | ", c.c_str());
            std::printf("\n");
        }
        const long long key = argc > 4 ? std::stoll(argv[4], nullptr, 16) : (r.openKey >= 0 ? r.openKey : 0x801);
        RecordView v = d.Record(key);
        std::printf("record %llx ok=%d err=%s %s %s %s copies=%zu winner=%s\n", key, v.ok, v.error.c_str(), v.type.c_str(),
                    v.edid.c_str(), v.form.c_str(), v.copies.size(), v.winner.c_str());
        for (auto& f : v.fields)
            if (f.state != FieldRow::State::Absent)
                std::printf("  [%d] %-28s = %-30s | %s %s\n", (int)f.state, f.label.c_str(), f.finalValue.substr(0, 30).c_str(),
                            f.chain.c_str(), f.lostNote.c_str());
        Inspect in = d.InspectRecord(key);
        std::printf("inspect uses=%lld usedBy=%lld files=%zu issues=%zu text=%zu\n", (long long)in.usesTotal,
                    (long long)in.usedByTotal, in.files.size(), in.issues.size(), in.text.size());
        for (auto& f : in.files) std::printf("  file %s | %s | %s\n", f[0].c_str(), f[1].c_str(), f[2].c_str());
        for (auto& f : in.issues) std::printf("  issue %s | %s\n", f[0].c_str(), f[1].c_str());
    } catch (const std::exception& e) {
        std::printf("EXCEPTION %s\n", e.what());
        return 1;
    }
    return 0;
}
