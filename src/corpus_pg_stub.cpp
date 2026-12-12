// skqe without PostgreSQL support (SKQE_PG off or libpq not found): corpus add and pg-schema say so.
#include "corpus_pg.h"

namespace skqe {

namespace {
const char kNotBuilt[] =
    "PostgreSQL support is not built into this skqe (configure with -DSKQE_PG=ON and libpq: vcpkg libpq on Windows, "
    "libpq-dev on Ubuntu)";
}

bool CorpusPgBuilt() { return false; }

bool CorpusPgConninfo(const std::string&, std::string*, std::string* error) {
    *error = kNotBuilt;
    return false;
}

CorpusAddResult CorpusAdd(const CorpusAddOptions&) {
    CorpusAddResult r;
    r.exitCode = 1;
    r.error = kNotBuilt;
    return r;
}

bool CorpusPgQuery(const std::string&, const std::string&, std::vector<std::vector<std::string>>*, std::string* error) {
    *error = kNotBuilt;
    return false;
}

CorpusPgSchemaResult CorpusPgSchema(const std::string&, const std::wstring&, const CorpusPgSchemaOptions&) {
    CorpusPgSchemaResult r;
    r.exitCode = 1;
    r.error = kNotBuilt;
    return r;
}

CorpusStatusResult CorpusPgStatus(const std::string&) {
    CorpusStatusResult r;
    r.exitCode = 1;
    r.error = kNotBuilt;
    return r;
}

CorpusStatusResult CorpusPgPreflight(const std::string&) {
    CorpusStatusResult r;
    r.exitCode = 1;
    r.error = kNotBuilt;
    return r;
}

CorpusPruneResult CorpusPgPruneOrphans(const CorpusPruneOptions&) {
    CorpusPruneResult r;
    r.exitCode = 1;
    r.error = kNotBuilt;
    return r;
}

CorpusDeclareResult CorpusPgDeclareCurrent(const CorpusDeclareOptions&) {
    CorpusDeclareResult r;
    r.exitCode = 1;
    r.error = kNotBuilt;
    return r;
}

}  // namespace skqe
