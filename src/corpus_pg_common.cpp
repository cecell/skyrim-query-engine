// What skqe corpus pg-schema runs, with or without PostgreSQL support built in (the tests compare it with the docs).
#include "corpus_pg.h"

#include <cstdlib>

#include "data_files.h"

namespace skqe {

std::string CorpusPgSchemaText(int* coreVersion) {
    *coreVersion = 0;
    std::string text;
    if (!ReadDataFile(L"corpus_pg_schema.sql", &text)) return std::string();
    // INSERT INTO skyrim.schema_version (component, version, note) VALUES ('core', 3, ...
    const std::string mark = "VALUES ('core', ";
    const size_t at = text.rfind(mark);
    if (at != std::string::npos) *coreVersion = atoi(text.c_str() + at + mark.size());
    return text;
}

}  // namespace skqe
