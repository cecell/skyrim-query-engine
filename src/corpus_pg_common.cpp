// What skqe corpus pg-schema runs and corpus add's extractor version, with or without PostgreSQL support built in
// (the tests compare the schema with the docs).
#include "corpus_pg.h"

#include <cstdlib>
#include <vector>

#include "corpus_decode.h"
#include "data_files.h"
#include "platform/platform.h"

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

std::string CorpusExtractorVersion(const std::wstring& patterns, int decoder, std::string* patternsText, std::string* error) {
    // The data files whose content decides the decoded rows: the catalog (every field), the localized-field list
    // (the catalog's lstring fields, kept beside it), the Bethesda plugin names (plugin.is_reference).
    if (patterns.empty()) {
        if (!ReadDataFile(L"patterns.json", patternsText)) {
            *error = "cannot find patterns.json (in SKQE_DATA, next to the exe, or built in)";
            return std::string();
        }
    } else {
        std::vector<uint8_t> b;
        if (!platform::ReadWholeFile(patterns, &b)) {
            *error = "cannot read " + platform::ToUtf8(patterns);
            return std::string();
        }
        patternsText->assign(b.begin(), b.end());
    }
    platform::Sha256 h;
    auto add = [&](const char* name, const std::string& text) {
        // Line ends do not count: a Windows checkout's CRLF copy hashes as the LF one.
        std::string t;
        t.reserve(text.size());
        for (char c : text)
            if (c != '\r') t += c;
        const std::string head = std::string(name) + '\n' + std::to_string(t.size()) + '\n';
        h.Add(reinterpret_cast<const uint8_t*>(head.data()), head.size());
        h.Add(reinterpret_cast<const uint8_t*>(t.data()), t.size());
    };
    add("patterns.json", *patternsText);
    for (const wchar_t* name : {L"localized_fields.csv", L"bethesda_plugins.txt"}) {
        std::string text;
        if (!ReadDataFile(name, &text)) {
            *error = "cannot find " + platform::ToUtf8(name) + " (in SKQE_DATA, next to the exe, or built in)";
            return std::string();
        }
        add(platform::ToUtf8(name).c_str(), text);
    }
    const std::string digest = h.Finish();
    if (digest.size() != 32) {
        *error = "cannot hash the data files";
        return std::string();
    }
    static const char* d = "0123456789abcdef";
    std::string hex;
    for (size_t i = 0; i < 6; ++i) {
        hex += d[static_cast<unsigned char>(digest[i]) >> 4];
        hex += d[static_cast<unsigned char>(digest[i]) & 15];
    }
    return "decoder " + std::to_string(decoder > 0 ? decoder : kCorpusDecoderVersion) + "; catalog " + hex;
}

}  // namespace skqe

namespace skqe {

uint32_t CorpusCrc32(uint32_t crc, const uint8_t* p, size_t n) {
    static uint32_t table[256];
    static const bool ready = [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return true;
    }();
    (void)ready;
    crc = ~crc;
    while (n--) crc = table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

}  // namespace skqe
