// skqe without PostgreSQL support (SKQE_PG off or libpq not found): corpus add-files says so.
#include "corpus_assets_pg.h"

namespace skqe {

CorpusAddFilesResult CorpusAddFiles(const CorpusAddFilesOptions&) {
    CorpusAddFilesResult r;
    r.exitCode = 1;
    r.error =
        "PostgreSQL support is not built into this skqe (configure with -DSKQE_PG=ON and libpq: vcpkg libpq on Windows, "
        "libpq-dev on Ubuntu)";
    return r;
}

}  // namespace skqe
