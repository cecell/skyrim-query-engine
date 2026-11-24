#include "edit/eslify.h"
#include "edit/seq.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <functional>

#include "edit/ops.h"

namespace skqe::edit {

namespace {

std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

}  // namespace

bool SeqEntriesOf(const Document& doc, std::vector<uint32_t>* out, std::string* error) {
    out->clear();
    const uint32_t masters = static_cast<uint32_t>(MastersOfDocument(doc).size());
    bool ok = true;
    std::function<void(const Node&)> walk = [&](const Node& g) {
        for (const NodePtr& c : g.children) {
            if (!ok) return;
            if (c->isGroup) {
                walk(*c);
                continue;
            }
            if (c->sig() != MakeSig("QUST")) continue;
            if (c->flags() & kFlagDeleted) continue;
            const uint32_t stored = c->formId();
            if ((stored >> 24) < masters) continue;  // an override of a master's quest
            Bytes scratch;
            const uint8_t* body = nullptr;
            size_t size = 0;
            if (!Document::PlainBody(*c, &scratch, &body, &size)) {
                ok = false;
                if (error) *error = "a quest's body does not inflate (" + std::to_string(stored & 0xFFFFFF) + ")";
                return;
            }
            ParsedBody pb = ParseBody(body, size);
            for (const SubView& s : pb.subs) {
                if (s.sig == MakeSig("DNAM") && s.size >= 2) {
                    if (s.data[0] & 1) out->push_back((masters << 24) | (stored & 0xFFFFFF));
                    break;
                }
            }
        }
    };
    for (const NodePtr& top : doc.root().children) {
        if (!top->isGroup || top->groupType() != 0) continue;
        if (top->groupLabel() != (uint32_t('Q') | uint32_t('U') << 8 | uint32_t('S') << 16 | uint32_t('T') << 24)) continue;
        walk(*top);
    }
    return ok;
}

Bytes SeqBytes(const std::vector<uint32_t>& entries) {
    Bytes b;
    b.reserve(entries.size() * 4);
    for (uint32_t v : entries)
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
    return b;
}

std::wstring SeqFileNameOf(const std::wstring& pluginName) {
    return std::filesystem::path(pluginName).stem().wstring() + L".seq";
}

bool WriteSeqFile(const std::wstring& path, const std::vector<uint32_t>& entries, bool overwrite, std::string* error,
                  const std::vector<std::wstring>& inputs) {
    std::string why;
    if (InGameFolder(path)) {
        if (error) *error = std::string("refused: ") + kGameFolderRefusal;
        return false;
    }
    if (!CanWriteOutput(path, overwrite, inputs, &why)) {
        if (error) *error = Narrow(path) + ": " + why;
        return false;
    }
    std::filesystem::path p(path);
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(LongPathOf(p.parent_path()), ec);  // past MAX_PATH too
    if (ec) {
        if (error) *error = "cannot make the folder of " + Narrow(path);
        return false;
    }
    const std::wstring temp = path + L".tmp" + std::to_wstring(GetCurrentProcessId());
    const Bytes bytes = SeqBytes(entries);
    {
        std::ofstream o{LongPathOf(std::filesystem::path(temp)), std::ios::binary | std::ios::trunc};
        if (!o) {
            if (error) *error = "cannot write " + Narrow(temp);
            return false;
        }
        o.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        o.close();
        if (!o) {
            DeleteFileW(LongPathOf(std::filesystem::path(temp)).c_str());
            if (error) *error = "cannot write " + Narrow(temp);
            return false;
        }
    }
    std::string commitError;
    if (!CommitFiles({{temp, path}}, &commitError)) {
        DeleteFileW(LongPathOf(std::filesystem::path(temp)).c_str());
        if (error) *error = commitError;
        return false;
    }
    return true;
}

}  // namespace skqe::edit
