// skqe corpus add-files with libpq (SKQE_PG). See src/corpus_assets_pg.h and DESIGN.md.
//
// Threads:
//   * the caller's thread plans: reads the input lines in groups of 1,000, looks their public.arch_out rows and their
//     skyrim.file_content / content / extraction up in one query, skips what is already there (same size, mtime and
//     CRC as when hashed, same Data path, every extraction of its kind at the current version) and queues the rest;
//   * N readers: hash each file (SHA-256 + CRC-32, one read, 1 MiB at a time, keeping only the bytes a reader needs),
//     take its kind from the bytes, read its facts with build-assets' readers (src/asset_facts.h); a BSA not listed
//     yet at this version is opened (bsa-reader maps it, nothing is loaded whole) and its files are split in chunks
//     that every reader works on (queued in front), each unpacked file hashed and read the same way;
//   * one writer: batches of about 2,000 files. Contents and paths are interned first (sorted, looked up before they
//     are inserted, in short statements of their own, so parallel runs neither wait on each other nor deadlock); then
//     one transaction writes the facts of the contents whose extraction is missing (COPY into temporary tables,
//     INSERT ... ON CONFLICT DO NOTHING, so a parallel run writing the same content is harmless), file_content
//     (upsert: an unchanged row is not touched), the BSAs and their files, and the extraction rows.
// "Current" (SCHEMA_UPGRADE.md): an extraction row of this extractor version (skyrim.data_version 'assets', "assets N") with
// is_current; the run refuses to start when the database's recorded version is not this build's. A BSA whose listing is current
// but some of whose files' facts are not (a new asset version that changed those kinds) is opened again for exactly those files
// (FileTask::memberPaths, BsaOut::membersOnly): their facts are written, its listing is kept. --kinds limits both the loose files
// and the BSA files read again.
// A file that cannot be read (open, read, a BSA that cannot be mapped) gives an error line and nothing is stored for it,
// so a rerun tries it again. Only the bytes' own damage is stored (extraction.status 'unreadable' / 'partial', bsa.status
// 'corrupt' / 'partial').
#include "corpus_assets_pg.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <csetjmp>
#include <csignal>
#endif

#include <asset/metadata.hpp>
#include <bsa/reader.hpp>

#include "asset_facts.h"
#include "asset_readers.h"
#include "corpus_pg.h"
#include "corpus_pg_conn.h"
#include "pattern_value.h"
#include "platform/platform.h"

namespace skqe {

namespace {

using namespace pgc;

constexpr size_t kChunk = size_t{1} << 20;          // file reads
constexpr size_t kKeepMin = size_t{256} << 10;      // bytes kept of any file (its kind may come from them)
constexpr size_t kMemberMax = size_t{512} << 20;    // largest file in a BSA that is unpacked (hash and facts)
constexpr uint32_t kChunkEntries = 64;              // files of a BSA per reader task
constexpr uint32_t kBigMember = 64u << 20;          // a file of a BSA this large unpacked: only kBigReaders at a time
constexpr int kBigReaders = 2;
constexpr size_t kPlanLines = 1000;                 // input lines per planning query
constexpr size_t kFlushRows = 200000;               // a write batch also ends at this many rows
constexpr size_t kCacheMax = 500000;
constexpr int64_t kLockBuckets = 256;               // advisory lock keys a write transaction may take
constexpr int32_t kLockClass = 0x736B7165;          // skqe's advisory lock class ("skqe"), as corpus add's                // sha / path cache entries (cleared when full)

// The asset extractors (name, kinds, tables): CorpusAssetExtractors() (src/corpus_assets_common.cpp).

// The kinds counted per file in the progress lines.
const char* const kKinds[] = {"dds", "nif", "hkx", "bsa", "ba2", "fuz", "wav", "xwm", "lip", "pex", "psc", "tri", "tga", "strings", "plugin", "other"};
constexpr int kKindCount = sizeof(kKinds) / sizeof(kKinds[0]);
int KindIndex(const std::string& k) {
    for (int i = 0; i < kKindCount; ++i)
        if (k == kKinds[i]) return i;
    return kKindCount - 1;
}

bool HasReader(const std::string& kind) { return kind != "bsa" && kind != "ba2" && assets::HasFactReader(kind); }

// build-assets' main detail table of a kind.
std::string MainTable(const std::string& kind) {
    if (kind == "fuz" || kind == "wav" || kind == "xwm") return "audio";
    for (const char* k : {"dds", "nif", "hkx", "lip", "tri", "tga", "pex"})
        if (kind == k) return kind;
    return std::string();
}

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

bool Contains(const std::string& s, const char* what) { return Lower(s).find(what) != std::string::npos; }

double PeakMb() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) return pmc.PeakWorkingSetSize / 1048576.0;
    return 0;
#else
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    double mb = 0;
    while (fgets(line, sizeof(line), f))
        if (strncmp(line, "VmHWM:", 6) == 0) mb = atof(line + 6) / 1024.0;
    fclose(f);
    return mb;
#endif
}

// The process's private (anonymous) memory now, in MB: what it allocated, without the BSA mappings' file pages that
// the peak working set / VmHWM also count.
double PrivateMb() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return pmc.PrivateUsage / 1048576.0;
    return 0;
#else
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    double mb = 0;
    while (fgets(line, sizeof(line), f))
        if (strncmp(line, "RssAnon:", 8) == 0) mb = atof(line + 8) / 1024.0;
    fclose(f);
    return mb;
#endif
}

// ---------------------------------------------------------------- reading a mapped BSA safely
//
// bsa-reader maps the archive. A page that cannot be read (a bad sector, the file truncated or rewritten while it is
// mapped) is SIGBUS on Linux and EXCEPTION_IN_PAGE_ERROR on Windows. bsa-reader turns the Windows one into
// Status::IoError itself; on Linux MappedCall catches the signal around every call that touches the mapping, so the
// archive gets a transient error line and the run goes on. (Frames the jump skips may leak what they had allocated:
// a few buffers for a rare event.) The bytes of a stored file are copied out of the mapping by CopyMapped, under the
// same guard (Windows: SEH).

#ifdef _WIN32
template <class F>
bool MappedCall(F&& fn) {
    fn();
    return true;
}
bool CopyMapped(uint8_t* dst, const uint8_t* src, size_t n) {
    __try {
        memcpy(dst, src, n);
    } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
    return true;
}
#else
thread_local sigjmp_buf* tlsBusJump = nullptr;

void OnBusError(int sig, siginfo_t*, void*) {
    if (tlsBusJump) siglongjmp(*tlsBusJump, 1);
    signal(sig, SIG_DFL);  // not inside a guarded read: the default (the process ends)
    raise(sig);
}

void InstallBusGuard() {
    static std::once_flag once;
    std::call_once(once, [] {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_sigaction = OnBusError;
        sa.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGBUS, &sa, nullptr);
    });
}

bool GuardedCall(void (*call)(void*), void* arg) {
    InstallBusGuard();
    sigjmp_buf jump;
    sigjmp_buf* const prev = tlsBusJump;
    if (sigsetjmp(jump, 1)) {
        tlsBusJump = prev;
        return false;
    }
    tlsBusJump = &jump;
    call(arg);
    tlsBusJump = prev;
    return true;
}

template <class F>
bool MappedCall(F&& fn) {
    return GuardedCall([](void* p) { (*static_cast<F*>(p))(); }, &fn);
}
bool CopyMapped(uint8_t* dst, const uint8_t* src, size_t n) {
    memcpy(dst, src, n);
    return true;
}
#endif

// ---------------------------------------------------------------- what the readers produce

struct Facts {
    std::string status;   // extraction.status
    std::string message;  // what build-assets would store in files.error
    std::vector<assets::FactRow> rows;
    bool volume = false;  // DDS: a volume texture (depth stored)
    int64_t depth = 0;
    bool hasPex = false;
    assets::PexInfo pex;
    bool oom = false;  // a reader ran out of memory: nothing is stored, the file is tried again
};

struct Content {
    std::string sha;  // 32 bytes
    int64_t size = 0;
    std::string kind;
    std::string magic;  // the first bytes, kind 'other'
    bool hasFacts = false;
    Facts facts;
};

struct FileOut {
    int64_t archOutId = 0;
    Content content;
    bool gameData = false;
    std::string dataPath, option;
    uint32_t crc = 0;
};

struct Member {
    std::string path;    // "folder\name" as the BSA spells it ('' = its entry did not read)
    bool read = false;   // content holds the unpacked file
    Content content;
    int64_t size = -1, packed = -1;
};

struct BsaOut {
    int64_t archOutId = 0;
    Content content;  // the archive's own (not hashed for a members-only read: then only contentId)
    // A members-only read: the archive is listed at the current version already; only the files of it whose facts are not
    // current (memberPaths) are read again, and only their facts are written (no bsa / bsa_file / listing rows).
    bool membersOnly = false;
    int64_t contentId = 0;
    std::string claimKey;  // bsaClaimed_'s key
    std::string status = "ok", message;
    bool hasHeader = false;
    uint32_t version = 0, archiveFlags = 0, fileFlags = 0, fileCount = 0;
    int64_t unpacked = 0;
    std::vector<Member> members;
};

// A file whose bytes and facts are stored but whose Data path or option the rules now give otherwise: its
// file_content row is updated without reading the file.
struct Relink {
    int64_t archOutId = 0, contentId = 0;
    bool gameData = false;
    std::string dataPath, option;
};

struct WriteItem {
    std::unique_ptr<FileOut> file;
    std::unique_ptr<BsaOut> bsa;
    std::unique_ptr<Relink> relink;
    int64_t ArchOutId() const { return file ? file->archOutId : bsa ? bsa->archOutId : relink ? relink->archOutId : 0; }
};

// Facts of one content, from its first `n` bytes (`size` in all) as build-assets reads a loose file, or (member) the
// whole unpacked file as it reads a file in a BSA: build-assets schema 7's rows (ReadFileFacts `full`), extractor "assets 2".
Facts ReadFacts(const std::string& kind, const uint8_t* d, size_t n, int64_t size, bool member) {
    Facts f;
    bool more = false;
    std::string err;
    if (member) {
        err = assets::ReadFileFacts(kind, d, n, true, true, &f.rows, &more, true);
    } else {
        const size_t probe = std::min<size_t>(assets::FactProbeBytes(kind), static_cast<size_t>(size));
        const size_t n1 = std::min(probe, n);
        err = assets::ReadFileFacts(kind, d, n1, static_cast<int64_t>(n1) >= size, true, &f.rows, &more, true);
        if (more) {
            const size_t n2 = std::min({assets::FactMaxBytes(kind), static_cast<size_t>(size), n});
            f.rows.clear();
            err = assets::ReadFileFacts(kind, d, n2, true, static_cast<int64_t>(n2) >= size, &f.rows, &more, true);
        }
    }
    f.message = err;
    f.oom = Contains(err, "out of memory");
    const std::string main = MainTable(kind);
    const assets::FactRow* mainRow = nullptr;
    for (const auto& r : f.rows)
        if (r.table == main) mainRow = &r;
    if (kind == "hkx") {
        const bool valid = mainRow && mainRow->cells.size() > 4 && mainRow->cells[4].i == 1;
        f.status = valid ? (err.empty() ? "ok" : "partial")
                         : (Contains(err, "xml") || Contains(err, "tagfile") || Contains(err, "unsupported") || Contains(err, "read cap"))
                               ? "unsupported"
                               : "unreadable";
    } else if (!mainRow) {
        f.status = Contains(err, "unsupported") ? "unsupported" : "unreadable";
    } else {
        f.status = err.empty() ? "ok" : "partial";
    }
    if (kind == "dds" && mainRow) {
        asset::DdsInfo i;
        if (asset::read_dds(d, n, i) == asset::Status::Ok && i.volume) {
            f.volume = true;
            f.depth = i.depth;
        }
    }
    if (kind == "pex" && mainRow) {
        std::string e;
        f.hasPex = assets::ReadPex(d, n, &f.pex, &e);
    }
    return f;
}

// ---------------------------------------------------------------- queues

struct FileTask {
    int64_t archOutId = 0;
    std::string path;      // to read
    std::string fileName;  // arch_out.filename
    // A BSA listed at the current version whose files' facts are not all current: read only those (BsaOut::membersOnly).
    int64_t bsaContentId = 0;
    std::shared_ptr<const std::unordered_set<std::string>> memberPaths;
    bool gameData = false;
    std::string dataPath, option;
    int64_t aoSize = -1;
    bool hasAoCrc = false;
    int32_t aoCrc = 0;
};

struct BsaJob {
    std::unique_ptr<BsaOut> out;
    std::unique_ptr<bsa::Reader> reader;
    std::shared_ptr<const std::unordered_set<std::string>> only;  // members-only: the files to read (paths as stored)
    std::atomic<int> chunksLeft{0};
    std::atomic<bool> transient{false};
    std::mutex m;
    std::string transientWhy;
    std::atomic<int64_t> bytesRead{0};
};

struct Task {
    bool chunk = false;
    FileTask file;
    std::shared_ptr<BsaJob> job;
    uint32_t from = 0, to = 0;
};

class WorkQueue {
public:
    explicit WorkQueue(size_t cap) : cap_(cap) {}
    void PushBack(Task t) {
        std::unique_lock<std::mutex> lk(m_);
        notFull_.wait(lk, [&] { return q_.size() < cap_ || stop_; });
        if (stop_) return;
        q_.push_back(std::move(t));
        notEmpty_.notify_one();
    }
    void PushFront(std::vector<Task> ts) {
        std::lock_guard<std::mutex> lk(m_);
        for (auto it = ts.rbegin(); it != ts.rend(); ++it) q_.push_front(std::move(*it));
        notEmpty_.notify_all();
    }
    bool Pop(Task* t) {
        std::unique_lock<std::mutex> lk(m_);
        notEmpty_.wait(lk, [&] { return !q_.empty() || stop_ || (inputDone_ && active_ == 0); });
        if (q_.empty() || stop_) return false;
        *t = std::move(q_.front());
        q_.pop_front();
        ++active_;
        notFull_.notify_one();
        return true;
    }
    void Done() {
        std::lock_guard<std::mutex> lk(m_);
        if (--active_ == 0 && inputDone_) notEmpty_.notify_all();
    }
    void Finish() {
        std::lock_guard<std::mutex> lk(m_);
        inputDone_ = true;
        notEmpty_.notify_all();
    }
    void Stop() {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
        q_.clear();
        notEmpty_.notify_all();
        notFull_.notify_all();
    }

private:
    std::mutex m_;
    std::condition_variable notEmpty_, notFull_;
    std::deque<Task> q_;
    size_t cap_;
    bool inputDone_ = false, stop_ = false;
    int active_ = 0;
};

class WriteQueue {
public:
    explicit WriteQueue(size_t cap) : cap_(cap) {}
    void Push(WriteItem w) {
        std::unique_lock<std::mutex> lk(m_);
        notFull_.wait(lk, [&] { return q_.size() < cap_ || stop_; });
        if (stop_) return;
        q_.push_back(std::move(w));
        notEmpty_.notify_one();
    }
    // Waits up to `wait` for an item; false when none came. *ended: no item will come any more.
    bool Pop(WriteItem* w, std::chrono::milliseconds wait, bool* ended) {
        std::unique_lock<std::mutex> lk(m_);
        notEmpty_.wait_for(lk, wait, [&] { return !q_.empty() || closed_ || stop_; });
        *ended = q_.empty() && (closed_ || stop_);
        if (q_.empty()) return false;
        *w = std::move(q_.front());
        q_.pop_front();
        notFull_.notify_one();
        return true;
    }
    void Close() {
        std::lock_guard<std::mutex> lk(m_);
        closed_ = true;
        notEmpty_.notify_all();
    }
    void Stop() {
        std::lock_guard<std::mutex> lk(m_);
        stop_ = true;
        q_.clear();
        notEmpty_.notify_all();
        notFull_.notify_all();
    }

private:
    std::mutex m_;
    std::condition_variable notEmpty_, notFull_;
    std::deque<WriteItem> q_;
    size_t cap_;
    bool closed_ = false, stop_ = false;
};

// ---------------------------------------------------------------- the run

struct PathParts {
    std::string path, key, dir, name, ext;
};
PathParts SplitGamePath(const std::string& p) {
    PathParts r;
    r.path = PgText(p);
    r.key = Lower(r.path);
    std::replace(r.key.begin(), r.key.end(), '/', '\\');
    const size_t slash = r.key.find_last_of('\\');
    r.dir = slash == std::string::npos ? std::string() : r.key.substr(0, slash);
    r.name = slash == std::string::npos ? r.key : r.key.substr(slash + 1);
    const size_t dot = r.name.find_last_of('.');
    r.ext = dot == std::string::npos ? std::string() : r.name.substr(dot + 1);
    return r;
}

class Run {
public:
    explicit Run(const CorpusAddFilesOptions& o) : opt_(o), work_(256), writes_(1024) {
        for (auto& k : byKind_) k = 0;
    }
    CorpusAddFilesResult Go();

private:
    // setup
    bool Setup(std::string* error);
    // planning (caller's thread)
    void Plan();
    bool PlanGroup(std::vector<std::pair<int64_t, std::string>>& group, std::string* error);
    std::string SharePath(const std::string& given) const;
    // readers
    void Reader();
    void ProcessFile(const FileTask& t, std::vector<uint8_t>* buf, std::vector<uint8_t>* keep);
    void StartBsa(const FileTask& t, const Content& c);
    void StartBsaMembers(const FileTask& t);
    void OpenBsa(const FileTask& t, std::unique_ptr<BsaOut> out, std::shared_ptr<const std::unordered_set<std::string>> only);
    void ProcessChunk(const std::shared_ptr<BsaJob>& job, uint32_t from, uint32_t to, std::vector<uint8_t>* buf);
    void FinishBsa(const std::shared_ptr<BsaJob>& job);
    bool BsaListed(const std::string& sha, bool* listed, std::string* error);
    // writer
    void Writer();
    bool Flush(std::vector<WriteItem>* items, std::string* error, std::string* state);
    bool WriteBatch(std::vector<WriteItem>* items);
    bool InternContents(std::vector<const Content*>& all, std::unordered_map<std::string, std::pair<int64_t, std::string>>* ids,
                        std::string* error);
    bool InternPaths(const std::vector<std::string>& paths, std::unordered_map<std::string, int64_t>* ids, std::string* error);
    bool EnsureRun(std::string* error);
    // output
    void ErrorLine(int64_t id, const std::string& why);
    void FileDone(int64_t n = 1);
    std::string Counts(bool final);
    void Fatal(const std::string& e);

    const CorpusAddFilesOptions& opt_;
    std::string version_;
    std::map<std::string, int16_t> extractorOfKind_;  // kind -> extractor_id (asset kinds and bsa / ba2)
    std::vector<int64_t> extractorIds_;
    std::string kindArray_, extArray_;  // for the planning query
    std::string memberKinds_;           // the kinds whose facts a BSA's files are read again for (--kinds, else every reader's)
    std::string extractorNames_;         // every asset extractor's name, as a text[]
    Conn plan_, write_, lookup_;
    std::mutex lookupM_;
    WorkQueue work_;
    WriteQueue writes_;
    std::mutex claimM_;
    std::unordered_set<std::string> bsaClaimed_;
    int64_t runId_ = 0;
    std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();
    // caches (writer only)
    std::unordered_map<std::string, std::pair<int64_t, std::string>> contentCache_;
    std::unordered_map<std::string, int64_t> pathCache_;
    // counts
    std::atomic<int64_t> lines_{0}, done_{0}, already_{0}, skipPlugin_{0}, skipMac_{0}, skipKind_{0}, errors_{0};
    std::atomic<int64_t> hashed_{0}, bytes_{0}, newContents_{0}, facts_{0}, damaged_{0}, crcMismatch_{0};
    std::atomic<int64_t> bsasListed_{0}, bsaFiles_{0}, fcWritten_{0}, relinked_{0}, bsaMembersRead_{0}, bsaMemberJobs_{0};
    // At most kBigReaders readers unpack a file of a BSA larger than kBigMember at a time, so the memory a run holds
    // does not grow with the threads.
    std::mutex bigM_;
    std::condition_variable bigCv_;
    int bigBusy_ = 0;
    std::atomic<int64_t> byKind_[kKindCount];
    std::atomic<bool> fatal_{false};
    std::mutex peakM_;
    double peakPrivate_ = 0;
    void SamplePrivate() {
        const double mb = PrivateMb();
        std::lock_guard<std::mutex> lk(peakM_);
        peakPrivate_ = std::max(peakPrivate_, mb);
    }
    std::mutex outM_;
    std::string fatalWhy_;
    int64_t nextProgress_ = 1000;
};

void Run::ErrorLine(int64_t id, const std::string& why) {
    ++errors_;
    std::lock_guard<std::mutex> lk(outM_);
    std::string w = why;
    std::replace(w.begin(), w.end(), '\n', ' ');
    std::replace(w.begin(), w.end(), '\t', ' ');
    if (opt_.err) opt_.err((id ? std::to_string(id) : std::string("?")) + "\t" + w);
}

void Run::Fatal(const std::string& e) {
    {
        std::lock_guard<std::mutex> lk(outM_);
        if (fatal_) return;
        fatal_ = true;
        fatalWhy_ = e;
    }
    work_.Stop();
    writes_.Stop();
}

std::string Run::Counts(bool final) {
    Value v = Value::Map();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count();
    if (final) v.Set("done", Value::Bool(!fatal_));
    v.Set(final ? "lines" : "progress", Value::Int(final ? lines_.load() : done_.load()));
    if (final) v.Set("files", Value::Int(done_.load()));
    v.Set("hashed", Value::Int(hashed_));
    v.Set("already_there", Value::Int(already_));
    Value sk = Value::Map();
    sk.Set("plugin", Value::Int(skipPlugin_));
    sk.Set("macos", Value::Int(skipMac_));
    sk.Set("kind", Value::Int(skipKind_));
    v.Set("skipped", std::move(sk));
    v.Set("errors", Value::Int(errors_));
    v.Set("new_contents", Value::Int(newContents_));
    v.Set("facts", Value::Int(facts_));
    v.Set("damaged", Value::Int(damaged_));
    v.Set("bsas_listed", Value::Int(bsasListed_));
    v.Set("bsa_files", Value::Int(bsaFiles_));
    v.Set("file_content_written", Value::Int(fcWritten_));
    v.Set("relinked", Value::Int(relinked_));
    v.Set("bsa_member_reads", Value::Int(bsaMemberJobs_));
    v.Set("bsa_members_read", Value::Int(bsaMembersRead_));
    v.Set("bytes_read", Value::Int(bytes_));
    v.Set("crc_mismatch", Value::Int(crcMismatch_));
    Value k = Value::Map();
    for (int i = 0; i < kKindCount; ++i)
        if (byKind_[i]) k.Set(kKinds[i], Value::Int(byKind_[i]));
    v.Set("by_kind", std::move(k));
    v.Set("seconds", Value::Float(std::round(secs * 100) / 100));
    if (final) {
        v.Set("files_per_s", Value::Float(secs > 0 ? std::round(hashed_ / secs * 10) / 10 : 0));
        v.Set("mb_per_s", Value::Float(secs > 0 ? std::round(bytes_ / 1048576.0 / secs * 10) / 10 : 0));
        v.Set("peak_mb", Value::Float(std::round(PeakMb())));
        v.Set("peak_private_mb", Value::Float(std::round(peakPrivate_)));
        v.Set("run_id", runId_ ? Value::Int(runId_) : Value());
        v.Set("extractor_version", Value::Str(version_));
        v.Set("readers", Value::Str(CorpusAssetReadersNote()));
        if (fatal_) v.Set("error", Value::Str(fatalWhy_));
    }
    std::string s;
    WriteJson(v, &s);
    return s;
}

void Run::FileDone(int64_t n) {
    const int64_t d = done_ += n;
    std::lock_guard<std::mutex> lk(outM_);
    if (d >= nextProgress_) {
        SamplePrivate();
        while (nextProgress_ <= d) nextProgress_ += 1000;
        if (opt_.out) opt_.out(Counts(false));
    }
}

bool Run::Setup(std::string* error) {
    version_ = CorpusAssetExtractorVersion(opt_.assetVersionForTest);
    if (!plan_.Connect(opt_.conninfo, "skqe corpus add-files", error) || !write_.Connect(opt_.conninfo, "skqe corpus add-files", error) ||
        !lookup_.Connect(opt_.conninfo, "skqe corpus add-files", error))
        return false;
    Result r;
    if (!plan_.Query("SELECT version FROM skyrim.schema_version WHERE component = 'core'", {}, &r, error)) {
        *error = "schema skyrim is not there (run skqe corpus pg-schema first): " + *error;
        return false;
    }
    int want = 0;
    CorpusPgSchemaText(&want);
    if (r.Rows() == 0 || (want > 0 && r.Int(0, 0) != want)) {
        *error = "schema skyrim is core version " + (r.Rows() ? r.Text(0, 0) : std::string("?")) + ", this skqe writes " +
                 std::to_string(want) + " (skqe corpus pg-schema upgrades it)";
        return false;
    }
    // What the database calls current (pg-schema records it): this build writes only at that version.
    if (!plan_.Query("SELECT version FROM skyrim.data_version WHERE component = 'assets'", {}, &r, error)) return false;
    if (r.Rows() == 0 || r.Text(0, 0) != version_) {
        *error = "the database's current asset extractor is " + (r.Rows() ? r.Text(0, 0) : std::string("not recorded")) +
                 ", this skqe writes " + version_ + " (skqe corpus pg-schema with this build records it)";
        return false;
    }
    // The extractors of this version (created once; a new version is a new row).
    const std::string desc = "skqe corpus add-files: build-assets' readers (beth-asset-metadata, bsa-reader); first used by skqe " +
                             (opt_.skqeBuild.empty() ? std::string("(unknown build)") : opt_.skqeBuild);
    std::vector<std::string> kinds;
    std::vector<int64_t> ids;
    for (const auto& e : CorpusAssetExtractors()) {
        const char* find = "SELECT extractor_id FROM skyrim.extractor WHERE name = $1 AND version = $2";
        if (!plan_.Query(find, {e.name, version_}, &r, error)) return false;
        if (r.Rows() == 0) {
            if (!plan_.Query(std::string("INSERT INTO skyrim.extractor (name, version, applies_to, writes, description, note) VALUES ($1, $2, '") +
                                 e.appliesTo + "', '" + e.writes + "', $3, $4) ON CONFLICT (name, version) DO NOTHING",
                             {e.name, version_, desc, CorpusAssetReadersNote()}, nullptr, error) ||
                !plan_.Query(find, {e.name, version_}, &r, error))
                return false;
            if (r.Rows() == 0) {
                *error = "the extractor row vanished";
                return false;
            }
        }
        const int64_t id = r.Int(0, 0);
        extractorIds_.push_back(id);
        for (const char* k : e.kinds) {
            extractorOfKind_[k] = static_cast<int16_t>(id);
            kinds.push_back(k);
            ids.push_back(id);
        }
    }
    kindArray_ = TextArray(kinds);
    {
        std::vector<std::string> names, member;
        for (const auto& e : CorpusAssetExtractors()) names.push_back(e.name);
        extractorNames_ = TextArray(names);
        for (const auto& k : kinds)
            if (k != "bsa" && k != "ba2" && (opt_.kinds.empty() || opt_.kinds.count(k))) member.push_back(k);
        memberKinds_ = TextArray(member);
    }
    extArray_ = IntArray(ids);
    // The writer's staging tables: emptied by every commit.
    const char* temps =
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_content (n integer, sha256 bytea, size_bytes bigint, kind text, magic bytea);"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_path (n integer, path text, key text, dir text, name text, ext text);"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_fc (arch_out_id bigint, content_id bigint, data_path_id bigint, option text, "
        "  size_bytes bigint, crc integer) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_ex (content_id bigint, extractor_id smallint, status text, message text) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_bf (bsa_id bigint, path_id bigint, content_id bigint, size_bytes bigint, "
        "  packed_bytes bigint) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_dds (LIKE skyrim.asset_dds) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_nif (LIKE skyrim.asset_nif) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_nif_texture (LIKE skyrim.asset_nif_texture) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_hkx (LIKE skyrim.asset_hkx) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_hkx_name (LIKE skyrim.asset_hkx_name) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_audio (LIKE skyrim.asset_audio) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_lip (LIKE skyrim.asset_lip) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_tri (LIKE skyrim.asset_tri) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_tri_morph (LIKE skyrim.asset_tri_morph) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_tga (LIKE skyrim.asset_tga) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_pex (LIKE skyrim.asset_pex) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_nif_ref (LIKE skyrim.nif_ref) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_hkx_ref (LIKE skyrim.hkx_ref) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_pex_form_ref (LIKE skyrim.pex_form_ref) ON COMMIT DELETE ROWS;"
        "CREATE TEMP TABLE IF NOT EXISTS skqe_af_pex_lookup (LIKE skyrim.pex_lookup) ON COMMIT DELETE ROWS;";
    return write_.Exec(temps, error);
}

// ---------------------------------------------------------------- planning

void Run::Plan() {
    std::vector<std::pair<int64_t, std::string>> group;
    std::string line, error;
    while (!fatal_ && opt_.nextLine && opt_.nextLine(&line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;
        ++lines_;
        const size_t tab = line.find('\t');
        char* end = nullptr;
        const int64_t id = tab == std::string::npos ? 0 : strtoll(line.c_str(), &end, 10);
        if (tab == std::string::npos || id <= 0 || end != line.c_str() + tab || tab + 1 >= line.size()) {
            ErrorLine(0, "not \"<arch_out_id>\\t<path>\": " + line.substr(0, 200));
            FileDone();
            continue;
        }
        std::string path = line.substr(tab + 1);
        // The file name: plugins are corpus add's, macOS "._" files are not files of the mod.
        const size_t slash = path.find_last_of("/\\");
        const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
        const std::string guess = CorpusKindOfName(name);
        if (name.rfind("._", 0) == 0) {
            ++skipMac_;
            FileDone();
            continue;
        }
        if (guess == "plugin") {
            ++skipPlugin_;
            FileDone();
            continue;
        }
        // --kinds: decided in PlanGroup, by the stored content's kind when the file is known (a LOD mesh named .bto is a nif),
        // else by the extension; a BSA of a kind not asked for comes in only for the files inside it of the kinds asked for.
        group.emplace_back(id, std::move(path));
        if (group.size() >= kPlanLines) {
            if (!PlanGroup(group, &error)) {
                Fatal(error);
                break;
            }
            group.clear();
        }
    }
    if (!fatal_ && !group.empty() && !PlanGroup(group, &error)) Fatal(error);
    work_.Finish();
}

// A path of the input: absolute as it is, relative under the share root.
std::string Run::SharePath(const std::string& given) const {
    std::string p = given;
    const bool absolute = (!p.empty() && (p[0] == '/' || p[0] == '\\')) || (p.size() > 1 && p[1] == ':');
    if (!absolute) {
        std::string root = opt_.shareRoot;
        while (!root.empty() && (root.back() == '/' || root.back() == '\\')) root.pop_back();
        p = root + "/" + p;
    }
#ifdef _WIN32
    std::replace(p.begin(), p.end(), '/', '\\');
#endif
    return p;
}

bool Run::PlanGroup(std::vector<std::pair<int64_t, std::string>>& group, std::string* error) {
    std::vector<int64_t> ids;
    for (const auto& g : group) ids.push_back(g.first);
    Result r;
    // Per arch_out row: what nas-corpus knows of the file, and what skyrim holds for it. `current`: every extraction the
    // content's kind has is at this version and current (true when its kind has none). For a BSA listed at this version:
    // whether a file in it of the kinds asked for (memberKinds_) has facts that are not current (`members`).
    const char* sql =
        "SELECT o.id, coalesce(o.rel_path, ''), o.filename, o.size, o.crc, fc.content_id IS NOT NULL, "
        "  coalesce(fc.size_bytes = o.size AND fc.mtime IS NOT DISTINCT FROM o.mtime AND (o.crc IS NULL OR fc.crc = o.crc), false), "
        "  p.path, coalesce(fc.option, ''), "
        "  (k.extractor_id IS NULL OR EXISTS (SELECT 1 FROM skyrim.extraction e WHERE e.content_id = fc.content_id "
        "     AND e.extractor_id = k.extractor_id AND e.is_current)), fc.content_id, "
        "  (c.kind IN ('bsa', 'ba2') AND EXISTS (SELECT 1 FROM skyrim.bsa_file bf JOIN skyrim.content mc ON mc.content_id = bf.content_id "
        "     JOIN unnest($2::text[], $3::smallint[]) AS k2(kind, extractor_id) ON k2.kind = mc.kind "
        "     WHERE bf.bsa_id = fc.content_id AND mc.kind = ANY($4::text[]) AND NOT EXISTS (SELECT 1 FROM skyrim.extraction e2 "
        "     WHERE e2.content_id = mc.content_id AND e2.extractor_id = k2.extractor_id AND e2.is_current))), coalesce(c.kind, '') "
        "FROM (SELECT DISTINCT unnest($1::bigint[]) AS id) i "
        "JOIN public.arch_out o ON o.id = i.id "
        "LEFT JOIN skyrim.file_content fc ON fc.arch_out_id = o.id "
        "LEFT JOIN skyrim.content c ON c.content_id = fc.content_id "
        "LEFT JOIN skyrim.path p ON p.path_id = fc.data_path_id "
        "LEFT JOIN unnest($2::text[], $3::smallint[]) AS k(kind, extractor_id) ON k.kind = c.kind";
    if (!plan_.Query(sql, {IntArray(ids), kindArray_, extArray_, memberKinds_}, &r, error)) return false;
    struct Row {
        std::string rel, name;
        int64_t size;
        bool hasCrc;
        int32_t crc;
        bool known, relink, members;
        int64_t contentId;
        std::string kind;  // the stored content's ('' when none)
    };
    std::unordered_map<int64_t, Row> rows;
    std::vector<int64_t> memberBsas;
    for (int i = 0; i < r.Rows(); ++i) {
        Row row;
        row.rel = r.Text(i, 1);
        row.name = r.Text(i, 2);
        row.size = r.Int(i, 3);
        row.hasCrc = !r.Null(i, 4);
        row.crc = row.hasCrc ? static_cast<int32_t>(r.Int(i, 4)) : 0;
        std::string dataPath, option;
        const bool game = CorpusDataPath(row.rel, row.name, &dataPath, &option);
        const bool have = r.Text(i, 5) == "t", same = r.Text(i, 6) == "t", current = r.Text(i, 9) == "t";
        const bool pathSame = game ? (!r.Null(i, 7) && r.Text(i, 7) == PgText(dataPath) && r.Text(i, 8) == PgText(option))
                                   : (r.Null(i, 7) && r.Text(i, 8).empty());
        // Stored as it is now, at this version: nothing to read (but see relink and members).
        row.known = have && same && current;
        // Only the rules for the path changed: the row is updated, the file is not read again.
        row.relink = row.known && !pathSame;
        row.contentId = have ? r.Int(i, 10) : 0;
        row.members = row.known && r.Text(i, 11) == "t";
        row.kind = r.Text(i, 12);
        if (row.members) memberBsas.push_back(row.contentId);
        rows.emplace(r.Int(i, 0), std::move(row));
    }
    // The files of those BSAs to read again (as bsa_file names them: the path as the archive spells it).
    std::unordered_map<int64_t, std::shared_ptr<std::unordered_set<std::string>>> memberPaths;
    if (!memberBsas.empty()) {
        std::sort(memberBsas.begin(), memberBsas.end());
        memberBsas.erase(std::unique(memberBsas.begin(), memberBsas.end()), memberBsas.end());
        Result m;
        if (!plan_.Query("SELECT bf.bsa_id, p.path FROM skyrim.bsa_file bf JOIN skyrim.path p ON p.path_id = bf.path_id "
                         "JOIN skyrim.content mc ON mc.content_id = bf.content_id "
                         "JOIN unnest($2::text[], $3::smallint[]) AS k2(kind, extractor_id) ON k2.kind = mc.kind "
                         "WHERE bf.bsa_id = ANY($1::bigint[]) AND mc.kind = ANY($4::text[]) AND NOT EXISTS (SELECT 1 FROM "
                         "skyrim.extraction e2 WHERE e2.content_id = mc.content_id AND e2.extractor_id = k2.extractor_id AND e2.is_current)",
                         {IntArray(memberBsas), kindArray_, extArray_, memberKinds_}, &m, error))
            return false;
        for (int i = 0; i < m.Rows(); ++i) {
            auto& set = memberPaths[m.Int(i, 0)];
            if (!set) set = std::make_shared<std::unordered_set<std::string>>();
            set->insert(m.Text(i, 1));
        }
    }
    for (auto& g : group) {
        auto it = rows.find(g.first);
        if (it == rows.end()) {
            ErrorLine(g.first, "no public.arch_out row with this id");
            FileDone();
            continue;
        }
        const Row& row = it->second;
        // A BSA that came in only for its files (--kinds without bsa): nothing else of it is done.
        const std::string kind = row.kind.empty() ? CorpusKindOfName(row.name) : row.kind;
        const bool forMembers = !opt_.kinds.empty() && !opt_.kinds.count(kind);
        if (forMembers && !(row.members && (kind == "bsa" || kind == "ba2"))) {
            ++skipKind_;
            FileDone();
            continue;
        }
        if (row.known) {
            if (row.relink && !forMembers) {
                WriteItem w;
                w.relink = std::make_unique<Relink>();
                w.relink->archOutId = g.first;
                w.relink->contentId = row.contentId;
                w.relink->gameData = CorpusDataPath(row.rel, row.name, &w.relink->dataPath, &w.relink->option);
                writes_.Push(std::move(w));
            }
            auto mp = row.members ? memberPaths.find(row.contentId) : memberPaths.end();
            if (mp != memberPaths.end()) {  // its files of other kinds: read again, nothing else
                Task t;
                t.file.archOutId = g.first;
                t.file.path = SharePath(g.second);
                t.file.fileName = row.name;
                t.file.bsaContentId = row.contentId;
                t.file.memberPaths = mp->second;
                work_.PushBack(std::move(t));
                if (fatal_) return true;
                continue;  // (FileDone when the reader has started it)
            }
            if (!row.relink) ++already_;
            FileDone();
            continue;
        }
        Task t;
        t.file.archOutId = g.first;
        t.file.path = SharePath(g.second);
        t.file.fileName = it->second.name;
        t.file.gameData = CorpusDataPath(it->second.rel, it->second.name, &t.file.dataPath, &t.file.option);
        t.file.aoSize = it->second.size;
        t.file.hasAoCrc = it->second.hasCrc;
        t.file.aoCrc = it->second.crc;
        work_.PushBack(std::move(t));
        if (fatal_) return true;
    }
    return true;
}

// ---------------------------------------------------------------- readers

void Run::Reader() {
    std::vector<uint8_t> buf, keep;
    Task t;
    while (work_.Pop(&t)) {
        try {
            if (t.chunk) ProcessChunk(t.job, t.from, t.to, &buf);
            else ProcessFile(t.file, &buf, &keep);
        } catch (const std::bad_alloc&) {
            if (t.chunk) {
                std::lock_guard<std::mutex> lk(t.job->m);
                t.job->transient = true;
                t.job->transientWhy = "out of memory while reading the BSA";
            } else {
                ErrorLine(t.file.archOutId, "out of memory while reading");
                FileDone();
            }
        } catch (const std::exception& e) {
            if (t.chunk) {
                std::lock_guard<std::mutex> lk(t.job->m);
                t.job->transient = true;
                t.job->transientWhy = std::string("failed while reading the BSA: ") + e.what();
            } else {
                ErrorLine(t.file.archOutId, std::string("failed while reading: ") + e.what());
                FileDone();
            }
        }
        if (t.chunk && --t.job->chunksLeft == 0) FinishBsa(t.job);
        t = Task();
        work_.Done();
    }
}

void Run::ProcessFile(const FileTask& t, std::vector<uint8_t>* buf, std::vector<uint8_t>* keep) {
    if (t.bsaContentId) {  // a BSA's files only: the archive itself is not hashed again (it is stored as it is now)
        StartBsaMembers(t);
        FileDone();
        return;
    }
    const std::string guess = CorpusKindOfName(t.fileName);
    // How much to keep: what the readers of its kind may need (a kind from the bytes may ask for more: read again).
    size_t want = guess == "bsa" || guess == "ba2" ? 64 : std::max(kKeepMin, assets::FactMaxBytes(guess));
    if (opt_.readOkForTest && !opt_.readOkForTest(t.archOutId)) {
        ErrorLine(t.archOutId, "cannot read " + t.path + " (test)");
        FileDone();
        return;
    }
    const std::wstring wpath = platform::LongPath(platform::FromUtf8(t.path), platform::kMaxPath);
    auto readHead = [&](size_t limit, platform::Sha256* h, uint32_t* crc, int64_t* size, std::string* why) -> bool {
        platform::InputFile in;
        if (!in.Open(wpath, why)) {
            *why = "cannot open " + t.path + (why->empty() ? "" : " (" + *why + ")");
            return false;
        }
        keep->clear();
        buf->resize(kChunk);
        for (;;) {
            size_t got = 0;
            if (!in.Read(buf->data(), buf->size(), &got)) {
                *why = "cannot read " + t.path;
                return false;
            }
            if (got == 0) break;
            if (keep->size() < limit) keep->insert(keep->end(), buf->data(), buf->data() + std::min(got, limit - keep->size()));
            if (!h) {
                if (keep->size() >= limit) break;
                continue;
            }
            h->Add(buf->data(), got);
            *crc = CorpusCrc32(*crc, buf->data(), got);
            *size += static_cast<int64_t>(got);
            bytes_ += static_cast<int64_t>(got);
        }
        return true;
    };
    platform::Sha256 h;
    uint32_t crc = 0;
    int64_t size = 0;
    std::string why;
    if (!readHead(want, &h, &crc, &size, &why)) {
        ErrorLine(t.archOutId, why);
        FileDone();
        return;
    }
    auto out = std::make_unique<FileOut>();
    out->archOutId = t.archOutId;
    out->gameData = t.gameData;
    out->dataPath = t.dataPath;
    out->option = t.option;
    out->crc = crc;
    Content& c = out->content;
    c.sha = h.Finish();
    if (c.sha.size() != 32) {
        ErrorLine(t.archOutId, "cannot hash " + t.path);
        FileDone();
        return;
    }
    c.size = size;
    c.kind = CorpusContentKind(keep->data(), keep->size(), t.fileName);
    if (c.kind == "other") c.magic.assign(keep->begin(), keep->begin() + std::min<size_t>(keep->size(), 16));
    if (size != t.aoSize || (t.hasAoCrc && static_cast<int32_t>(crc) != t.aoCrc)) ++crcMismatch_;
    ++hashed_;
    ++byKind_[KindIndex(c.kind)];
    if (HasReader(c.kind)) {
        const size_t need = std::min<size_t>(assets::FactMaxBytes(c.kind), static_cast<size_t>(size));
        if (keep->size() < need) {  // the bytes said another kind than the name: read the head it needs
            platform::Sha256* none = nullptr;
            uint32_t ignored = 0;
            int64_t ignoredSize = 0;
            if (!readHead(need, none, &ignored, &ignoredSize, &why)) {
                ErrorLine(t.archOutId, why);
                FileDone();
                return;
            }
        }
        c.facts = ReadFacts(c.kind, keep->data(), keep->size(), size, false);
        c.hasFacts = true;
        if (c.facts.oom) {  // not a fact about the bytes: nothing stored, a rerun tries again
            ErrorLine(t.archOutId, "out of memory while reading the " + c.kind + " header of " + t.path);
            FileDone();
            return;
        }
        if (c.facts.status != "ok") ++damaged_;
    }
    // The head and the read buffer are kept between files only while small.
    if (keep->capacity() > (size_t{4} << 20)) std::vector<uint8_t>().swap(*keep);
    const bool archive = c.kind == "bsa" || c.kind == "ba2";
    Content bsaContent;
    if (archive) {
        bsaContent.sha = c.sha;
        bsaContent.size = c.size;
        bsaContent.kind = c.kind;
    }
    WriteItem w;
    w.file = std::move(out);
    writes_.Push(std::move(w));
    if (archive) StartBsa(t, bsaContent);
    FileDone();
}

bool Run::BsaListed(const std::string& sha, bool* listed, std::string* error) {
    std::lock_guard<std::mutex> lk(lookupM_);
    Result r;
    const std::string kind = "bsa";
    if (!lookup_.Query("SELECT 1 FROM skyrim.content c JOIN skyrim.extraction e ON e.content_id = c.content_id "
                       "WHERE c.sha256 = $1 AND e.extractor_id = $2 AND e.is_current",
                       {Param::Bytes(sha), Param::Int(extractorOfKind_.at(kind))}, &r, error))
        return false;
    *listed = r.Rows() > 0;
    return true;
}

void Run::StartBsa(const FileTask& t, const Content& c) {
    // Once per BSA content: not if another reader of this run has it, nor if the database has its listing at this version.
    {
        std::lock_guard<std::mutex> lk(claimM_);
        if (!bsaClaimed_.insert(c.sha).second) return;
    }
    auto unclaim = [&] {
        std::lock_guard<std::mutex> lk(claimM_);
        bsaClaimed_.erase(c.sha);
    };
    bool listed = false;
    std::string error;
    if (!BsaListed(c.sha, &listed, &error)) {
        unclaim();
        Fatal(error);
        return;
    }
    if (listed) return;
    auto out = std::make_unique<BsaOut>();
    out->archOutId = t.archOutId;
    out->content = c;
    out->claimKey = c.sha;
    if (c.kind == "ba2") {
        out->status = "unsupported";
        out->message = "a BA2 archive (bsa-reader reads BSA versions 103, 104 and 105)";
        WriteItem w;
        w.bsa = std::move(out);
        writes_.Push(std::move(w));
        return;
    }
    OpenBsa(t, std::move(out), nullptr);
}

void Run::StartBsaMembers(const FileTask& t) {
    // Once per BSA content and run, as a listing.
    const std::string key = "content " + std::to_string(t.bsaContentId);
    {
        std::lock_guard<std::mutex> lk(claimM_);
        if (!bsaClaimed_.insert(key).second) return;
    }
    ++bsaMemberJobs_;
    auto out = std::make_unique<BsaOut>();
    out->archOutId = t.archOutId;
    out->membersOnly = true;
    out->contentId = t.bsaContentId;
    out->content.kind = "bsa";
    out->claimKey = key;
    if (CorpusKindOfName(t.fileName) == "ba2" || !t.memberPaths || t.memberPaths->empty()) {  // (a BA2 lists no files)
        std::lock_guard<std::mutex> lk(claimM_);
        bsaClaimed_.erase(key);
        return;
    }
    OpenBsa(t, std::move(out), t.memberPaths);
}

void Run::OpenBsa(const FileTask& t, std::unique_ptr<BsaOut> out, std::shared_ptr<const std::unordered_set<std::string>> only) {
    const std::string claimKey = out->claimKey;
    auto unclaim = [&] {
        std::lock_guard<std::mutex> lk(claimM_);
        bsaClaimed_.erase(claimKey);
    };
    auto reader = std::make_unique<bsa::Reader>();
    bsa::Status s = bsa::Status::IoError;
    if (!MappedCall([&] { s = reader->open(std::filesystem::path(platform::LongPath(platform::FromUtf8(t.path), platform::kMaxPath))); }))
        s = bsa::Status::IoError;  // a page of its tables could not be read
    if (s == bsa::Status::Ok && opt_.afterBsaOpenForTest) opt_.afterBsaOpenForTest(t.path);
    if (s == bsa::Status::CannotOpen || s == bsa::Status::IoError || s == bsa::Status::OutOfMemory) {
        unclaim();
        ErrorLine(t.archOutId, std::string("cannot open the BSA ") + t.path + ": " + bsa::to_string(s));
        return;
    }
    if (s != bsa::Status::Ok && out->membersOnly) {  // it opened when it was listed: its bytes are not what was stored
        unclaim();
        ErrorLine(t.archOutId, std::string("the BSA ") + t.path + " no longer opens (" + bsa::to_string(s) + "): add it again without --kinds");
        return;
    }
    if (s != bsa::Status::Ok) {
        out->status = s == bsa::Status::Corrupt || s == bsa::Status::NoNames ? "corrupt" : "unsupported";
        out->message = std::string("bsa: ") + bsa::to_string(s);
        WriteItem w;
        w.bsa = std::move(out);
        writes_.Push(std::move(w));
        return;
    }
    const bsa::Header& hd = reader->header();
    out->hasHeader = true;
    out->version = hd.version;
    out->archiveFlags = hd.archiveFlags;
    out->fileFlags = hd.fileFlags;
    out->fileCount = hd.fileCount;
    out->members.resize(hd.fileCount);
    auto job = std::make_shared<BsaJob>();
    job->out = std::move(out);
    job->reader = std::move(reader);
    job->only = std::move(only);
    if (hd.fileCount == 0) {
        job->chunksLeft = 1;
        FinishBsa(job);  // (chunksLeft is ignored by FinishBsa)
        return;
    }
    std::vector<Task> chunks;
    for (uint32_t from = 0; from < hd.fileCount; from += kChunkEntries) {
        Task ct;
        ct.chunk = true;
        ct.job = job;
        ct.from = from;
        ct.to = std::min<uint32_t>(hd.fileCount, from + kChunkEntries);
        chunks.push_back(std::move(ct));
    }
    job->chunksLeft = static_cast<int>(chunks.size());
    work_.PushFront(std::move(chunks));
}

void Run::ProcessChunk(const std::shared_ptr<BsaJob>& job, uint32_t from, uint32_t to, std::vector<uint8_t>* buf) {
    const bsa::Reader& rd = *job->reader;
    auto transient = [&](const std::string& why) {
        std::lock_guard<std::mutex> lk(job->m);
        if (!job->transient) job->transientWhy = why;
        job->transient = true;
    };
    for (uint32_t i = from; i < to && !job->transient && !fatal_; ++i) {
        Member& m = job->out->members[i];
        bsa::Entry e;
        uint32_t usize = 0;
        bool sized = false;
        // The names and the size (the tables were checked at open; their pages can still fail to read).
        if (!MappedCall([&] {
                std::string_view folder, name;
                if (rd.entry(i, e) != bsa::Status::Ok || rd.folder_name(e.folderIndex, folder) != bsa::Status::Ok ||
                    rd.file_name(e, name) != bsa::Status::Ok)
                    return;
                std::string rel(folder);
                if (!rel.empty()) rel += '\\';
                rel.append(name);
                m.path = TextToUtf8(reinterpret_cast<const uint8_t*>(rel.data()), rel.size());
                sized = rd.uncompressed_size(e, usize) == bsa::Status::Ok;
            })) {
            transient("a page of the BSA could not be read (its file is damaged or changed while it was read)");
            return;
        }
        if (job->only && !job->only->count(PgText(m.path))) {  // members-only: not one of the files asked for
            m.path.clear();
            continue;
        }
        if (m.path.empty() || !sized) continue;
        m.size = usize;
        // A large file: at most kBigReaders readers hold one at a time.
        const bool big = usize > kBigMember;
        if (big) {
            std::unique_lock<std::mutex> lk(bigM_);
            bigCv_.wait(lk, [&] { return bigBusy_ < kBigReaders; });
            ++bigBusy_;
        }
        bsa::Status rs = bsa::Status::Ok;
        size_t rawSize = 0;
        const bool ok = MappedCall([&] {
            const uint8_t* raw = nullptr;
            const bool haveRaw = rd.raw(e, raw, rawSize) == bsa::Status::Ok;
            if (e.compressed && haveRaw) m.packed = static_cast<int64_t>(rawSize);
            if (!e.compressed && haveRaw) {  // stored: copied out of the mapping (a bad page fails here, not later)
                if (rawSize > kMemberMax) {
                    rs = bsa::Status::TooLarge;
                    return;
                }
                buf->resize(rawSize);
                if (rawSize && !CopyMapped(buf->data(), raw, rawSize)) rs = bsa::Status::IoError;
            } else {
                rs = rd.read(e, *buf, kMemberMax);
            }
        });
        if (!ok || rs == bsa::Status::IoError || rs == bsa::Status::OutOfMemory) {
            if (big) {
                std::lock_guard<std::mutex> lk(bigM_);
                --bigBusy_;
                bigCv_.notify_one();
            }
            transient(std::string("reading ") + m.path + " in the BSA: " + (ok ? bsa::to_string(rs) : "a page could not be read"));
            return;
        }
        if (rs == bsa::Status::Ok) {
            const uint8_t* d = buf->data();
            const size_t n = buf->size();
            job->bytesRead += static_cast<int64_t>(e.compressed ? rawSize : n);
            platform::Sha256 h;
            h.Add(d, n);
            m.content.sha = h.Finish();
            if (m.content.sha.size() == 32) {
                m.content.size = static_cast<int64_t>(n);
                const size_t slash = m.path.find_last_of('\\');
                m.content.kind = CorpusContentKind(d, n, slash == std::string::npos ? m.path : m.path.substr(slash + 1));
                if (m.content.kind == "other") m.content.magic.assign(reinterpret_cast<const char*>(d), std::min<size_t>(n, 16));
                if (HasReader(m.content.kind)) {
                    m.content.facts = ReadFacts(m.content.kind, d, n, static_cast<int64_t>(n), true);
                    m.content.hasFacts = true;
                }
                m.read = true;
                if (job->only) ++bsaMembersRead_;
                if (m.content.facts.oom) transient("out of memory while reading the " + m.content.kind + " header of " + m.path);
            }
        }
        // damaged or too large: listed without a content
        if (buf->capacity() > (size_t{4} << 20)) std::vector<uint8_t>().swap(*buf);
        if (big) {
            std::lock_guard<std::mutex> lk(bigM_);
            --bigBusy_;
            bigCv_.notify_one();
        }
    }
}

void Run::FinishBsa(const std::shared_ptr<BsaJob>& job) {
    std::unique_ptr<BsaOut> out = std::move(job->out);
    job->reader.reset();  // unmaps the archive
    bytes_ += job->bytesRead;
    if (job->transient) {
        {
            std::lock_guard<std::mutex> lk(claimM_);
            bsaClaimed_.erase(out->claimKey);
        }
        ErrorLine(out->archOutId, job->transientWhy + (out->membersOnly ? " (nothing of its files stored)" : " (nothing of the BSA's listing stored)"));
        return;
    }
    if (out->membersOnly) {
        WriteItem w;
        w.bsa = std::move(out);
        writes_.Push(std::move(w));
        return;
    }
    int64_t failed = 0;
    for (const auto& m : out->members) {
        if (m.size >= 0) out->unpacked += m.size;
        if (!m.read) ++failed;
    }
    if (failed) {
        out->status = "partial";
        out->message = std::to_string(failed) + " of " + std::to_string(out->members.size()) + " files did not read";
    }
    WriteItem w;
    w.bsa = std::move(out);
    writes_.Push(std::move(w));
}

// ---------------------------------------------------------------- writer

void Run::Writer() {
    std::vector<WriteItem> items;
    size_t files = 0, rows = 0;
    auto flush = [&]() {
        if (items.empty()) return true;
        if (!WriteBatch(&items)) return false;
        SamplePrivate();
        items.clear();
        files = rows = 0;
        return true;
    };
    auto last = std::chrono::steady_clock::now();
    for (;;) {
        WriteItem w;
        bool ended = false;
        const bool got = writes_.Pop(&w, std::chrono::milliseconds(200), &ended);
        if (got) {
            ++files;
            rows += 1;
            if (w.bsa) {
                rows += w.bsa->members.size();
                for (const auto& m : w.bsa->members) rows += m.content.facts.rows.size();
            }
            if (w.file) rows += w.file->content.facts.rows.size();
            items.push_back(std::move(w));
        }
        const bool stale = std::chrono::steady_clock::now() - last > std::chrono::seconds(5);
        if (files >= opt_.batchFiles || rows >= kFlushRows || (!got && stale) || ended) {
            if (fatal_ || !flush()) break;
            last = std::chrono::steady_clock::now();
        }
        if (ended) break;
    }
}

namespace {
bool Retryable(const std::string& state) { return state == "40P01" || state == "40001"; }  // deadlock, serialization
bool DataError(const std::string& state) {  // classes 22 (data exception) and 23 (integrity constraint)
    return state.size() == 5 && state[0] == '2' && (state[1] == '2' || state[1] == '3');
}
}  // namespace

// Writes a batch. A deadlock or serialization failure is tried again (a batch is idempotent); a data error makes the
// batch be written one file (or BSA) at a time, and the file that fails alone becomes an error line, so no single file
// can stop the run. Any other failure ends the run.
bool Run::WriteBatch(std::vector<WriteItem>* items) {
    auto attempt = [&](std::vector<WriteItem>* batch, std::string* error, std::string* state) {
        for (int tries = 0;; ++tries) {
            if (Flush(batch, error, state)) return true;
            std::string ignored;
            write_.Exec("ROLLBACK", &ignored);
            if (!Retryable(*state) || tries >= 4) return false;
        }
    };
    std::string error, state;
    if (attempt(items, &error, &state)) return true;
    if (!DataError(state)) {
        Fatal("writing to PostgreSQL: " + error);
        return false;
    }
    for (auto& w : *items) {
        std::vector<WriteItem> one;
        const int64_t id = w.ArchOutId();
        one.push_back(std::move(w));
        if (attempt(&one, &error, &state)) continue;
        if (!DataError(state)) {
            Fatal("writing to PostgreSQL: " + error);
            return false;
        }
        ErrorLine(id, "not stored, the database refused it: " + error);
    }
    return true;
}

bool Run::EnsureRun(std::string* error) {
    if (runId_) return true;
    Result r;
    if (!write_.Query("INSERT INTO skyrim.run (command) VALUES ('skqe corpus add-files') RETURNING run_id", {}, &r, error)) return false;
    runId_ = r.Int(0, 0);
    return true;
}

bool Run::InternContents(std::vector<const Content*>& all, std::unordered_map<std::string, std::pair<int64_t, std::string>>* ids,
                         std::string* error) {
    std::vector<const Content*> todo;
    for (const Content* c : all) {
        if (ids->count(c->sha)) continue;
        auto it = contentCache_.find(c->sha);
        if (it != contentCache_.end()) {
            ids->emplace(c->sha, it->second);
            continue;
        }
        ids->emplace(c->sha, std::make_pair(int64_t{0}, std::string()));
        todo.push_back(c);
    }
    if (todo.empty()) return true;
    std::sort(todo.begin(), todo.end(), [](const Content* a, const Content* b) { return a->sha < b->sha; });
    CopyRows rows;
    for (size_t i = 0; i < todo.size(); ++i) {
        rows.Int(static_cast<int64_t>(i)).Bytes(todo[i]->sha).Int(todo[i]->size).Text(todo[i]->kind);
        if (todo[i]->magic.empty()) rows.Null();
        else rows.Bytes(todo[i]->magic);
        rows.End();
    }
    Result r;
    if (!EnsureRun(error) || !write_.Exec("TRUNCATE skqe_af_content", error) ||
        !write_.Copy("COPY skqe_af_content FROM STDIN", rows.data(), error) ||
        !write_.Query("INSERT INTO skyrim.content (sha256, size_bytes, kind, magic, first_run) "
                      "SELECT i.sha256, i.size_bytes, i.kind, i.magic, $1 FROM skqe_af_content i "
                      "WHERE NOT EXISTS (SELECT 1 FROM skyrim.content c WHERE c.sha256 = i.sha256) "
                      "ORDER BY i.sha256 ON CONFLICT (sha256) DO NOTHING",
                      {Param::Int(runId_)}, &r, error))
        return false;
    newContents_ += r.Affected();
    if (!write_.Query("SELECT i.n, c.content_id, c.kind, c.first_run = $1 FROM skqe_af_content i JOIN skyrim.content c ON c.sha256 = i.sha256",
                      {Param::Int(runId_)}, &r, error))
        return false;
    if (contentCache_.size() > kCacheMax) contentCache_.clear();
    for (int i = 0; i < r.Rows(); ++i) {
        const size_t n = static_cast<size_t>(r.Int(i, 0));
        if (n >= todo.size()) continue;
        auto v = std::make_pair(r.Int(i, 1), r.Text(i, 2));
        (*ids)[todo[n]->sha] = v;
        contentCache_[todo[n]->sha] = v;
    }
    for (const Content* c : todo)
        if ((*ids)[c->sha].first == 0) {
            *error = "a content row did not come back";
            return false;
        }
    return true;
}

bool Run::InternPaths(const std::vector<std::string>& paths, std::unordered_map<std::string, int64_t>* ids, std::string* error) {
    std::vector<std::string> todo;
    for (const auto& p : paths) {
        const std::string t = PgText(p);
        if (ids->count(t)) continue;
        auto it = pathCache_.find(t);
        if (it != pathCache_.end()) {
            ids->emplace(t, it->second);
            continue;
        }
        ids->emplace(t, 0);
        todo.push_back(t);
    }
    if (todo.empty()) return true;
    CopyRows rows;
    for (size_t i = 0; i < todo.size(); ++i) {
        const PathParts p = SplitGamePath(todo[i]);
        rows.Int(static_cast<int64_t>(i)).Text(p.path).Text(p.key).Text(p.dir).Text(p.name).Text(p.ext).End();
    }
    Result r;
    if (!write_.Exec("TRUNCATE skqe_af_path", error) || !write_.Copy("COPY skqe_af_path FROM STDIN", rows.data(), error) ||
        !write_.Query("INSERT INTO skyrim.path (path, key, dir, name, ext) SELECT DISTINCT ON (md5(i.path)) i.path, i.key, i.dir, "
                      "i.name, i.ext FROM skqe_af_path i WHERE NOT EXISTS (SELECT 1 FROM skyrim.path p WHERE md5(p.path) = "
                      "md5(i.path) AND p.path = i.path) ORDER BY md5(i.path) ON CONFLICT DO NOTHING",
                      {}, nullptr, error) ||
        !write_.Query("SELECT i.n, p.path_id FROM skqe_af_path i JOIN skyrim.path p ON md5(p.path) = md5(i.path) AND p.path = i.path",
                      {}, &r, error))
        return false;
    if (pathCache_.size() > kCacheMax) pathCache_.clear();
    for (int i = 0; i < r.Rows(); ++i) {
        const size_t n = static_cast<size_t>(r.Int(i, 0));
        if (n >= todo.size()) continue;
        (*ids)[todo[n]] = r.Int(i, 1);
        pathCache_[todo[n]] = r.Int(i, 1);
    }
    for (const auto& t : todo)
        if ((*ids)[t] == 0) {
            *error = "a path row did not come back";
            return false;
        }
    return true;
}

// A cell of a build-assets row as COPY text. An integer outside the column's range (`wide`: bigint, else integer; the
// readers hand over u32 values from the file) is stored as NULL and *overflow set.
void Cell2Copy(CopyRows* rows, const Cell& c, bool* overflow, bool wide = false) {
    switch (c.t) {
        case Cell::T::Null: rows->Null(); break;
        case Cell::T::Int:
            if (!wide && (c.i > INT32_MAX || c.i < INT32_MIN)) {
                rows->Null();
                *overflow = true;
            } else {
                rows->Int(c.i);
            }
            break;
        case Cell::T::Real: rows->Real(c.d); break;
        case Cell::T::Text: rows->Text(c.s); break;
        case Cell::T::Blob: rows->Bytes(c.s); break;
    }
}

std::string TimeText(uint64_t secs) {
    if (secs == 0 || secs > 253402300799ULL) return std::string();
    const std::time_t t = static_cast<std::time_t>(secs);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[64];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d+00", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
             tm.tm_min, tm.tm_sec);
    return buf;
}

bool Run::Flush(std::vector<WriteItem>* items, std::string* error, std::string* state) {
    state->clear();
    auto failed = [&]() {
        *state = write_.LastState();
        return false;
    };
    // The last row per arch_out id (an id twice in the input is written once).
    {
        std::unordered_map<int64_t, size_t> lastOf;
        for (size_t i = 0; i < items->size(); ++i)
            if ((*items)[i].file) lastOf[(*items)[i].file->archOutId] = i;
        for (size_t i = 0; i < items->size(); ++i)
            if ((*items)[i].file && lastOf[(*items)[i].file->archOutId] != i) (*items)[i].file.reset();
    }
    // 1. Contents and paths (interned in statements of their own).
    std::vector<const Content*> contents;
    std::vector<std::string> paths;
    auto texturePaths = [&](const Content& c) {
        for (const auto& r : c.facts.rows) {
            if (r.table == "nif_textures" && r.cells.size() > 4) paths.push_back(r.cells[4].s);
            if (r.table == "nif_refs" && r.cells.size() > 6) paths.push_back(r.cells[6].s);
        }
    };
    for (const auto& w : *items) {
        if (w.relink && w.relink->gameData) paths.push_back(w.relink->dataPath);
        if (w.file) {
            contents.push_back(&w.file->content);
            if (w.file->gameData) paths.push_back(w.file->dataPath);
            texturePaths(w.file->content);
        }
        if (w.bsa) {
            if (!w.bsa->membersOnly) contents.push_back(&w.bsa->content);
            for (const auto& m : w.bsa->members) {
                if (!m.path.empty()) paths.push_back(m.path);
                if (m.read) {
                    contents.push_back(&m.content);
                    texturePaths(m.content);
                }
            }
        }
    }
    std::unordered_map<std::string, std::pair<int64_t, std::string>> cid;
    std::unordered_map<std::string, int64_t> pid;
    if (!EnsureRun(error) || !InternContents(contents, &cid, error) || !InternPaths(paths, &pid, error)) return failed();

    // 2. One transaction. First the locks of every content whose facts or listing this batch may write, in order (skqe's
    // two-key advisory locks, class 0x736B7165, on one of kLockBuckets keys per content: -1 - content_id % kLockBuckets,
    // apart from corpus add's per-content keys, and few enough for the shared lock table whatever the batch holds).
    // Then, under them, which of those still need it (no extraction row of this version) and which hold rows of
    // another version; another run that did them first is seen here.
    std::vector<int64_t> withFacts, bsaIds;
    for (const Content* c : contents) {
        const auto& id = cid[c->sha];
        if (c->hasFacts && id.second == c->kind) withFacts.push_back(id.first);
        if ((c->kind == "bsa" || c->kind == "ba2") && id.second == c->kind) bsaIds.push_back(id.first);
    }
    std::vector<int64_t> all = withFacts;
    all.insert(all.end(), bsaIds.begin(), bsaIds.end());
    if (!write_.Exec("BEGIN", error)) return failed();
    // The database still calls this version current, held so until the commit (FOR SHARE): a pg-schema recording another
    // waits for this batch, and this run stops at its next one, so no old-version row is committed as current.
    {
        Result v;
        if (!write_.Query("SELECT 1 FROM skyrim.data_version WHERE component = 'assets' AND version = $1 FOR SHARE", {version_}, &v, error))
            return failed();
        if (v.Rows() == 0) {
            *error = "the database's current asset extractor is no longer " + version_ +
                     " (pg-schema recorded another while this run went on): stopped, this batch not stored; run again with the build of the "
                     "recorded version";
            state->clear();  // not a data error: the run ends
            return false;
        }
    }
    std::unordered_set<std::string> done;  // "content_id/extractor_id"
    std::unordered_set<int64_t> older;     // contents with rows of another version of their extractor
    Result r;
    if (!all.empty()) {
        std::vector<int64_t> buckets;
        for (int64_t id : all) buckets.push_back(-1 - id % kLockBuckets);
        std::sort(buckets.begin(), buckets.end());
        buckets.erase(std::unique(buckets.begin(), buckets.end()), buckets.end());
        if (!write_.Query("SELECT count(pg_advisory_xact_lock($1::int4, k::int4)) FROM (SELECT k FROM unnest($2::bigint[]) k ORDER BY k) s",
                          {Param::Int(kLockClass), IntArray(buckets)}, nullptr, error) ||
            !write_.Query("SELECT x.content_id, x.extractor_id, e.version = $3 AND x.is_current FROM skyrim.extraction x JOIN "
                          "skyrim.extractor e USING (extractor_id) WHERE x.content_id = ANY($1::bigint[]) AND e.name = ANY($2::text[])",
                          {IntArray(all), extractorNames_, version_}, &r, error))
            return failed();
        for (int i = 0; i < r.Rows(); ++i) {
            if (r.Text(i, 2) == "t") done.insert(r.Text(i, 0) + "/" + r.Text(i, 1));
            else older.insert(r.Int(i, 0));
        }
    }
    auto isDone = [&](int64_t content, const std::string& kind) {
        auto e = extractorOfKind_.find(kind);
        return e == extractorOfKind_.end() || done.count(std::to_string(content) + "/" + std::to_string(e->second)) > 0;
    };

    // 3. Facts, file_content, BSAs, extraction.
    std::map<std::string, CopyRows> facts;  // asset table -> rows
    CopyRows ex, fc, bf;
    std::vector<int64_t> redo;  // contents whose old facts (another version) are replaced
    std::unordered_set<int64_t> written;
    int64_t factsHere = 0, overflows = 0;
    auto addFacts = [&](const Content& c) -> bool {
        const auto& id = cid[c.sha];
        if (!c.hasFacts || id.second != c.kind || isDone(id.first, c.kind) || !written.insert(id.first).second) return true;
        const int64_t content = id.first;
        if (older.count(content)) redo.push_back(content);
        bool overflow = false;
        auto Cell2Copy = [&overflow](CopyRows* o, const Cell& cell, bool wide = false) { skqe::Cell2Copy(o, cell, &overflow, wide); };
        for (const auto& row : c.facts.rows) {
            const auto& k = row.cells;
            auto cell = [&](size_t i) -> const Cell& {
                static const Cell kNull;
                return i < k.size() ? k[i] : kNull;
            };
            if (row.table == "dds") {
                CopyRows& o = facts["dds"];
                o.Int(content);
                Cell2Copy(&o, cell(1));
                Cell2Copy(&o, cell(2));
                if (c.facts.volume) Cell2Copy(&o, Cell::Int(c.facts.depth));
                else o.Null();
                for (size_t i : {3, 4, 5, 10, 6, 7, 8, 9}) Cell2Copy(&o, cell(i));
                o.End();
            } else if (row.table == "nif") {
                CopyRows& o = facts["nif"];
                o.Int(content);
                for (size_t i : {1, 2, 3, 8, 4, 5, 6, 7, 9, 10}) Cell2Copy(&o, cell(i), i == 6 || i == 7);  // vertex, triangle count: bigint
                o.End();
            } else if (row.table == "nif_textures") {
                CopyRows& o = facts["nif_texture"];
                o.Int(content);
                for (size_t i : {1, 2, 3}) Cell2Copy(&o, cell(i));
                o.Int(pid[PgText(cell(4).s)]);
                o.End();
            } else if (row.table == "nif_refs") {  // id, idx, block, field, kind, raw, path, name, path_id
                CopyRows& o = facts["nif_ref"];
                o.Int(content);
                for (size_t i : {1, 2, 3, 4, 5, 7}) Cell2Copy(&o, cell(i));
                o.Int(pid[PgText(cell(6).s)]);
                o.End();
            } else if (row.table == "hkx_refs") {  // id, idx, kind, raw, path, name, path_id, project_file_id
                CopyRows& o = facts["hkx_ref"];
                o.Int(content);
                for (size_t i : {1, 2, 3, 5}) Cell2Copy(&o, cell(i));
                o.End();
            } else if (row.table == "pex_form_refs" || row.table == "pex_lookups") {  // the columns of assets.db, in order
                const bool refs = row.table == "pex_form_refs";
                CopyRows& o = facts[refs ? "pex_form_ref" : "pex_lookup"];
                o.Int(content);
                for (size_t i = 1; i < (refs ? 14u : 9u); ++i) Cell2Copy(&o, cell(i), refs && (i == 8 || i == 9));  // raw_id, form_id: bigint
                o.End();
            } else if (row.table == "pex") {
                CopyRows& o = facts["pex"];
                o.Int(content);
                Cell2Copy(&o, cell(1));
                Cell2Copy(&o, cell(2));
                if (c.facts.hasPex) {
                    const auto& p = c.facts.pex;
                    if (p.gameId == 1) o.Text("skyrim");
                    else o.Text("game " + std::to_string(p.gameId));
                    const std::string at = TimeText(p.compiledAt);
                    if (at.empty()) o.Null();
                    else o.Text(at);
                    for (const std::string* s : {&p.sourceFile, &p.userName, &p.machineName}) {
                        if (s->empty()) o.Null();
                        else o.Text(*s);
                    }
                } else {
                    for (int i = 0; i < 5; ++i) o.Null();
                }
                o.End();
            } else {
                // The same columns in the same order: audio, lip, hkx, hkx_names, tri, tri_morphs, tga.
                const std::string t = row.table == "hkx_names" ? "hkx_name" : row.table == "tri_morphs" ? "tri_morph" : row.table;
                CopyRows& o = facts[t];
                o.Int(content);
                for (size_t i = 1; i < k.size(); ++i) Cell2Copy(&o, k[i]);
                o.End();
            }
        }
        std::string status = c.facts.status, message = c.facts.message;
        if (overflow) {  // a number from the file that no column of its kind can hold: stored as NULL
            if (status == "ok") status = "partial";
            message = (message.empty() ? std::string() : message + "; ") + "a value too large for its column (stored as NULL)";
            ++overflows;
        }
        ex.Int(content).Int(extractorOfKind_.at(c.kind)).Text(status);
        if (message.empty()) ex.Null();
        else ex.Text(message);
        ex.End();
        ++factsHere;
        return true;
    };
    for (const auto& w : *items) {
        if (w.file) {
            addFacts(w.file->content);
            const int64_t content = cid[w.file->content.sha].first;
            fc.Int(w.file->archOutId).Int(content);
            if (w.file->gameData) fc.Int(pid[PgText(w.file->dataPath)]);
            else fc.Null();
            if (w.file->option.empty()) fc.Null();
            else fc.Text(w.file->option);
            fc.Int(w.file->content.size).Int(static_cast<int32_t>(w.file->crc)).End();
        }
        if (w.bsa)
            for (const auto& m : w.bsa->members)
                if (m.read) addFacts(m.content);
    }
    // Old facts of another version: replaced (the extraction rows of the other versions go with them).
    if (!redo.empty()) {
        std::sort(redo.begin(), redo.end());
        const std::string arr = IntArray(redo);
        for (const char* t : {"asset_nif_texture", "nif_ref", "asset_hkx_name", "hkx_ref", "asset_tri_morph", "pex_form_ref", "pex_lookup",
                              "asset_dds", "asset_nif", "asset_hkx", "asset_audio", "asset_lip", "asset_tri", "asset_tga", "asset_pex"})
            if (!write_.Query(std::string("DELETE FROM skyrim.") + t + " WHERE content_id = ANY($1::bigint[])", {arr}, nullptr, error))
                return failed();
        if (!write_.Query("DELETE FROM skyrim.extraction x USING skyrim.extractor e WHERE x.content_id = ANY($1::bigint[]) AND "
                          "e.extractor_id = x.extractor_id AND e.name LIKE 'asset-%' AND (e.version <> $2 OR NOT x.is_current)",
                          {arr, version_}, nullptr, error))
            return failed();
    }
    // Parents before children (asset_nif before asset_nif_texture, ...).
    for (const char* t : {"dds", "nif", "nif_texture", "nif_ref", "hkx", "hkx_name", "hkx_ref", "audio", "lip", "tri", "tri_morph", "tga",
                          "pex", "pex_form_ref", "pex_lookup"}) {
        auto it = facts.find(t);
        if (it == facts.end() || it->second.rows() == 0) continue;
        const std::string tmp = std::string("skqe_af_") + t;
        const std::string table = std::string(t).find("_ref") != std::string::npos || std::string(t) == "pex_lookup"
                                      ? std::string(t)
                                      : "asset_" + std::string(t);
        if (!write_.Copy("COPY " + tmp + " FROM STDIN", it->second.data(), error) ||
            !write_.Exec("INSERT INTO skyrim." + table + " SELECT * FROM " + tmp + " ORDER BY 1, 2 ON CONFLICT DO NOTHING", error))
            return failed();
    }
    int64_t relinks = 0;
    for (const auto& w : *items) {
        if (!w.relink) continue;
        const Relink& l = *w.relink;
        if (!write_.Query("UPDATE skyrim.file_content SET data_path_id = $3, option = $4 WHERE arch_out_id = $1 AND content_id = $2",
                          {Param::Int(l.archOutId), Param::Int(l.contentId), l.gameData ? Param::Int(pid[PgText(l.dataPath)]) : Param::Null(),
                           l.option.empty() ? Param::Null() : Param(PgText(l.option))},
                          &r, error))
            return failed();
        relinks += r.Affected();
    }
    if (fc.rows()) {
        if (!write_.Copy("COPY skqe_af_fc FROM STDIN", fc.data(), error) ||
            !write_.Query("INSERT INTO skyrim.file_content AS fc (arch_out_id, content_id, data_path_id, option, size_bytes, mtime, crc, arch_id) "
                          "SELECT t.arch_out_id, t.content_id, t.data_path_id, t.option, t.size_bytes, o.mtime, t.crc, o.fk_arch "
                          "FROM skqe_af_fc t JOIN public.arch_out o ON o.id = t.arch_out_id ORDER BY t.arch_out_id "
                          "ON CONFLICT (arch_out_id) DO UPDATE SET content_id = EXCLUDED.content_id, "
                          "data_path_id = EXCLUDED.data_path_id, option = EXCLUDED.option, size_bytes = EXCLUDED.size_bytes, "
                          "mtime = EXCLUDED.mtime, crc = EXCLUDED.crc, arch_id = EXCLUDED.arch_id, hashed_at = now() "
                          "WHERE (fc.content_id, fc.data_path_id, fc.option, fc.size_bytes, fc.mtime, fc.crc, fc.arch_id) IS DISTINCT FROM "
                          "(EXCLUDED.content_id, EXCLUDED.data_path_id, EXCLUDED.option, EXCLUDED.size_bytes, EXCLUDED.mtime, EXCLUDED.crc, "
                          "EXCLUDED.arch_id)",
                          {}, &r, error))
            return failed();
        fcWritten_ += r.Affected();
    }
    // BSAs whose listing is not there at this version.
    std::unordered_set<int64_t> bsaWritten;
    int64_t listed = 0, members = 0;
    // In content order, so two runs writing the same archives lock their rows in the same order.
    std::vector<const BsaOut*> bsas;
    for (const auto& w : *items)
        if (w.bsa && !w.bsa->membersOnly) bsas.push_back(w.bsa.get());
    std::sort(bsas.begin(), bsas.end(), [&](const BsaOut* a, const BsaOut* b) { return cid[a->content.sha].first < cid[b->content.sha].first; });
    for (const BsaOut* bp : bsas) {
        const BsaOut& b = *bp;
        const auto& id = cid[b.content.sha];
        if (id.second != b.content.kind || isDone(id.first, b.content.kind) || !bsaWritten.insert(id.first).second) continue;
        std::vector<Param> p = {Param::Int(id.first)};
        if (b.hasHeader) {
            // version and file_count are integer columns, the flags and the size bigint.
            auto fit = [](uint32_t v) { return v > static_cast<uint32_t>(INT32_MAX) ? Param::Null() : Param::Int(v); };
            p.push_back(fit(b.version));
            p.push_back(Param::Int(b.archiveFlags));
            p.push_back(Param::Int(b.fileFlags));
            p.push_back(fit(b.fileCount));
            p.push_back(Param::Int(b.unpacked));
        } else {
            for (int i = 0; i < 5; ++i) p.push_back(Param::Null());
        }
        p.push_back(b.status);
        p.push_back(b.message.empty() ? Param::Null() : Param(PgText(b.message)));
        if (!write_.Query("INSERT INTO skyrim.bsa (content_id, version, archive_flags, file_flags, file_count, unpacked_bytes, status, message) "
                          "VALUES ($1, $2, $3, $4, $5, $6, $7, $8) ON CONFLICT (content_id) DO UPDATE SET version = EXCLUDED.version, "
                          "archive_flags = EXCLUDED.archive_flags, file_flags = EXCLUDED.file_flags, file_count = EXCLUDED.file_count, "
                          "unpacked_bytes = EXCLUDED.unpacked_bytes, status = EXCLUDED.status, message = EXCLUDED.message",
                          p, nullptr, error) ||
            !write_.Query("DELETE FROM skyrim.bsa_file WHERE bsa_id = $1", {Param::Int(id.first)}, nullptr, error) ||
            // A listing of another version is not kept: after A, B, A the archive is listed again (as corpus add's plugins).
            !write_.Query("DELETE FROM skyrim.extraction x USING skyrim.extractor e WHERE x.content_id = $1 AND e.extractor_id = "
                          "x.extractor_id AND e.name = 'bsa-list' AND (e.version <> $2 OR NOT x.is_current)",
                          {Param::Int(id.first), version_}, nullptr, error))
            return failed();
        bf.Clear();
        std::unordered_set<int64_t> seen;
        for (const auto& m : b.members) {
            if (m.path.empty()) continue;
            const int64_t path = pid[PgText(m.path)];
            if (!seen.insert(path).second) continue;  // a path twice in one archive: the first
            bf.Int(id.first).Int(path);
            if (m.read) bf.Int(cid[m.content.sha].first);
            else bf.Null();
            if (m.size >= 0) bf.Int(m.size);
            else bf.Null();
            if (m.packed >= 0) bf.Int(m.packed);
            else bf.Null();
            bf.End();
        }
        if (bf.rows() && (!write_.Copy("COPY skqe_af_bf FROM STDIN", bf.data(), error) ||
                          !write_.Exec("INSERT INTO skyrim.bsa_file SELECT * FROM skqe_af_bf ORDER BY 1, 2 ON CONFLICT DO NOTHING; TRUNCATE skqe_af_bf", error)))
            return failed();
        members += bf.rows();
        ex.Int(id.first).Int(extractorOfKind_.at(b.content.kind));
        ex.Text(b.status == "ok" ? "ok" : b.status == "partial" ? "partial" : b.status == "corrupt" ? "unreadable" : "unsupported");
        if (b.message.empty()) ex.Null();
        else ex.Text(b.message);
        ex.End();
        ++listed;
    }
    if (ex.rows() &&
        (!write_.Copy("COPY skqe_af_ex FROM STDIN", ex.data(), error) ||
         !write_.Query("INSERT INTO skyrim.extraction (content_id, extractor_id, run_id, status, message, is_current) "
                       "SELECT content_id, extractor_id, $1, status, message, true FROM skqe_af_ex ORDER BY content_id, extractor_id "
                       "ON CONFLICT (content_id, extractor_id) DO NOTHING",
                       {Param::Int(runId_)}, nullptr, error)))
        return failed();
    if (!write_.Exec("COMMIT", error)) return failed();
    bsasListed_ += listed;
    bsaFiles_ += members;
    facts_ += factsHere;
    damaged_ += overflows;
    relinked_ += relinks;
    return true;
}

CorpusAddFilesResult Run::Go() {
    CorpusAddFilesResult res;
    std::string error;
    if (!Setup(&error)) {
        res.exitCode = 1;
        res.error = error;
        return res;
    }
    int n = opt_.threads;
    if (n <= 0) n = std::max(1, std::min(16, static_cast<int>(std::thread::hardware_concurrency()) - 2));
    std::vector<std::thread> readers;
    for (int i = 0; i < n; ++i) readers.emplace_back([this] { Reader(); });
    std::thread writer([this] {
        try {
            Writer();
        } catch (const std::exception& e) {
            Fatal(std::string("the writer failed: ") + e.what());
        }
    });
    try {
        Plan();
    } catch (const std::exception& e) {
        Fatal(std::string("reading the input failed: ") + e.what());
        work_.Finish();
    }
    for (auto& t : readers) t.join();
    writes_.Close();
    writer.join();
    // The run row: finished, with the summary.
    if (runId_) {
        std::string ignored;
        write_.Query("UPDATE skyrim.run SET finished_at = now(), status = $2, stats = $3::jsonb WHERE run_id = $1",
                     {Param::Int(runId_), fatal_ ? "failed" : "ok", Counts(true)}, nullptr, &ignored);
    }
    res.summary = Counts(true);
    if (opt_.out) opt_.out(res.summary);
    res.lines = lines_;
    res.done = done_;
    res.alreadyThere = already_;
    res.skipped = skipPlugin_ + skipMac_ + skipKind_;
    res.errors = errors_;
    res.newContents = newContents_;
    res.factsWritten = facts_;
    res.bsasListed = bsasListed_;
    res.bsaFiles = bsaFiles_;
    res.bytesRead = bytes_;
    res.relinked = relinked_;
    if (fatal_) {
        res.exitCode = 1;
        res.error = fatalWhy_;
    } else if (errors_) {
        res.exitCode = 1;
    }
    return res;
}

}  // namespace

CorpusAddFilesResult CorpusAddFiles(const CorpusAddFilesOptions& opt) {
    Run run(opt);
    return run.Go();
}

}  // namespace skqe
