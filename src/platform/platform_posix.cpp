// The platform layer on Linux and macOS (and other POSIX systems).
#ifndef _WIN32
#include "platform.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#ifdef __linux__
#include <sys/inotify.h>
#endif
#ifdef __APPLE__
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <objc/message.h>  // NSFileManager's trash, through the Objective-C runtime (no .mm file)
#include <objc/runtime.h>
#include <pthread.h>
#include <stdio.h>  // renamex_np
#include <sys/attr.h>  // getattrlist: a name as the volume stores it
// macOS names the nanosecond modification time st_mtimespec.
#define st_mtim st_mtimespec
#endif
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <iconv.h>
#include <cstring>
#include <cwctype>
#include <map>
#include <mutex>
#include <unordered_map>

extern char** environ;

namespace skqe::platform {

namespace fs = std::filesystem;

namespace {
// pipe2 is Linux-only: macOS gets pipe + fcntl. Between the two calls a posix_spawn on another thread would hand the new pipe's ends
// to its child (which then holds a write end open, and a reader of the pipe never sees its end); every spawn here takes the same lock
// (SpawnGuard), so none starts in that gap. (POSIX_SPAWN_CLOEXEC_DEFAULT would need every inherited descriptor named again.)
#ifndef __linux__
std::mutex g_pipeSpawnLock;
#endif
struct SpawnGuard {
#ifndef __linux__
    std::lock_guard<std::mutex> g{g_pipeSpawnLock};
#endif
};
int PipeFlags(int fds[2], int flags) {
#ifdef __linux__
    return pipe2(fds, flags);
#else
    [[maybe_unused]] SpawnGuard guard;
    if (pipe(fds) != 0) return -1;
    for (int i = 0; i < 2; ++i) {
        if (flags & O_CLOEXEC) fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        if (flags & O_NONBLOCK) fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
    }
    return 0;
#endif
}
}  // namespace

// ---------------------------------------------------------------- text

std::string ToUtf8(std::wstring_view w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t wc : w) {
        uint32_t c = static_cast<uint32_t>(wc);
        if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) c = 0xFFFD;
        if (c < 0x80) {
            s += static_cast<char>(c);
        } else if (c < 0x800) {
            s += static_cast<char>(0xC0 | (c >> 6));
            s += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            s += static_cast<char>(0xE0 | (c >> 12));
            s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            s += static_cast<char>(0xF0 | (c >> 18));
            s += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return s;
}

namespace {

// One code point from UTF-8 at s[i]; advances i. -1 for an invalid sequence (i moves past its first byte).
int32_t DecodeOne(std::string_view s, size_t* i) {
    const auto b = [&](size_t k) { return static_cast<uint8_t>(s[k]); };
    const uint8_t c = b(*i);
    if (c < 0x80) {
        ++*i;
        return c;
    }
    int len = 0;
    uint32_t cp = 0, min = 0;
    if ((c & 0xE0) == 0xC0) len = 2, cp = c & 0x1F, min = 0x80;
    else if ((c & 0xF0) == 0xE0) len = 3, cp = c & 0x0F, min = 0x800;
    else if ((c & 0xF8) == 0xF0) len = 4, cp = c & 0x07, min = 0x10000;
    else {
        ++*i;
        return -1;
    }
    if (*i + len > s.size()) {
        ++*i;
        return -1;
    }
    for (int k = 1; k < len; ++k) {
        if ((b(*i + k) & 0xC0) != 0x80) {
            ++*i;
            return -1;
        }
        cp = (cp << 6) | (b(*i + k) & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        ++*i;
        return -1;
    }
    *i += len;
    return static_cast<int32_t>(cp);
}

}  // namespace

std::wstring FromUtf8(std::string_view s) {
    std::wstring w;
    w.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const int32_t c = DecodeOne(s, &i);
        w += static_cast<wchar_t>(c < 0 ? 0xFFFD : c);
    }
    return w;
}

bool IsUtf8(std::string_view s) {
    for (size_t i = 0; i < s.size();)
        if (DecodeOne(s, &i) < 0) return false;
    return true;
}

namespace {

// Windows-1252 0x80..0x9F (the five unassigned bytes map to the C1 control of the same value, as Windows does).
const char16_t k1252[32] = {0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                            0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                            0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

}  // namespace

std::wstring From1252(std::string_view s) {
    std::wstring w;
    w.reserve(s.size());
    for (char ch : s) {
        const uint8_t c = static_cast<uint8_t>(ch);
        w += static_cast<wchar_t>(c >= 0x80 && c < 0xA0 ? k1252[c - 0x80] : c);
    }
    return w;
}

std::wstring FromUtf8OrAnsi(std::string_view s) { return IsUtf8(s) ? FromUtf8(s) : From1252(s); }

std::string To1252(std::wstring_view w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t wc : w) {
        const uint32_t c = static_cast<uint32_t>(wc);
        if (c < 0x80 || (c >= 0xA0 && c <= 0xFF)) {
            s += static_cast<char>(c);
            continue;
        }
        char out = '?';
        for (int k = 0; k < 32; ++k)
            if (k1252[k] == c) out = static_cast<char>(0x80 + k);
        s += out;
    }
    return s;
}

namespace {

locale_t Utf8Locale() {
    static locale_t loc = [] {
        locale_t l = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
        if (!l) l = newlocale(LC_CTYPE_MASK, "en_US.UTF-8", nullptr);
        return l;
    }();
    return loc;
}

wchar_t Lower(wchar_t c) {
    if (c < 0x80) return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c;
    locale_t l = Utf8Locale();
    return l ? static_cast<wchar_t>(towlower_l(static_cast<wint_t>(c), l)) : c;
}

wchar_t Upper(wchar_t c) {
    if (c < 0x80) return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - 32) : c;
    locale_t l = Utf8Locale();
    return l ? static_cast<wchar_t>(towupper_l(static_cast<wint_t>(c), l)) : c;
}

}  // namespace

std::wstring LowerInvariant(std::wstring_view w) {
    std::wstring out(w);
    for (auto& c : out) c = Lower(c);
    return out;
}

bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i] && Upper(a[i]) != Upper(b[i])) return false;
    return true;
}

int CompareIgnoreCase(std::wstring_view a, std::wstring_view b) {
    // _wcsicmp: by lower case, code unit by code unit.
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const wchar_t x = Lower(a[i]), y = Lower(b[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

int CompareIgnoreCase(const char* a, const char* b) { return strcasecmp(a, b); }

// ---------------------------------------------------------------- paths

namespace {

std::string Slashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::string LowerUtf8(const std::string& s) {
    bool ascii = true;
    for (char c : s)
        if (static_cast<uint8_t>(c) >= 0x80) ascii = false;
    if (ascii) {
        std::string o = s;
        for (auto& c : o)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        return o;
    }
    return ToUtf8(LowerInvariant(FromUtf8(s)));
}

// The per-folder index of lower-cased name -> name on disk. A folder's index is rebuilt when its modification time
// changes (an entry was added, removed or renamed).
struct FolderIndex {
    struct timespec mtime {};
    std::unordered_map<std::string, std::string> byLower;
};

std::mutex g_indexLock;
std::unordered_map<std::string, FolderIndex> g_index;

// The name on disk in `dir` that equals `name` ignoring case; false when none.
bool FindFolded(const std::string& dir, const std::string& name, std::string* real) {
    struct stat st {};
    if (stat(dir.empty() ? "." : dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    std::lock_guard<std::mutex> g(g_indexLock);
    FolderIndex& idx = g_index[dir];
    if (idx.byLower.empty() || idx.mtime.tv_sec != st.st_mtim.tv_sec || idx.mtime.tv_nsec != st.st_mtim.tv_nsec) {
        idx.byLower.clear();
        idx.mtime = st.st_mtim;
        if (DIR* d = opendir(dir.empty() ? "." : dir.c_str())) {
            std::vector<std::string> names;
            while (dirent* e = readdir(d)) {
                const std::string n = e->d_name;
                if (n != "." && n != "..") names.push_back(n);
            }
            closedir(d);
            std::sort(names.begin(), names.end());  // two names equal but for case: the first in byte order wins
            for (const auto& n : names) idx.byLower.emplace(LowerUtf8(n), n);
        }
        if (g_index.size() > 4096) {  // a long walk over many folders: start over rather than grow without end
            FolderIndex keep = std::move(idx);
            g_index.clear();
            g_index.emplace(dir, std::move(keep));
        }
    }
    const FolderIndex& cur = g_index[dir];
    auto it = cur.byLower.find(LowerUtf8(name));
    if (it == cur.byLower.end()) return false;
    *real = it->second;
    return true;
}

std::string Resolve(const std::string& in) {
    std::string s = Slashes(in);
    struct stat st {};
    if (s.empty() || lstat(s.c_str(), &st) == 0) return s;
    // Walk the parts: each that does not exist as spelled is looked up ignoring case.
    std::string cur = s[0] == '/' ? "/" : "";
    size_t i = s[0] == '/' ? 1 : 0;
    bool lost = false;  // a part matched nothing: the rest stays as given
    while (i <= s.size()) {
        size_t j = s.find('/', i);
        if (j == std::string::npos) j = s.size();
        std::string part = s.substr(i, j - i);
        const bool last = j >= s.size();
        if (!part.empty()) {
            std::string next = cur + part;
            if (!lost && part != "." && part != ".." && lstat(next.c_str(), &st) != 0) {
                std::string real;
                if (FindFolded(cur.empty() ? std::string() : cur, part, &real)) next = cur + real;
                else lost = true;
            }
            cur = next;
            if (!last) cur += '/';
        } else if (!last && !cur.empty() && cur.back() != '/') {
            cur += '/';
        }
        if (last) break;
        i = j + 1;
    }
    if (!s.empty() && s.back() == '/' && (cur.empty() || cur.back() != '/')) cur += '/';
    return cur;
}

std::string Native(const fs::path& p) { return Resolve(p.string()); }

}  // namespace

fs::path ResolveCase(const fs::path& p) { return fs::path(Resolve(p.string())); }

bool NamesIgnoreCase(const fs::path& p) {
#ifdef __APPLE__
    // Ask the volume (APFS and HFS+ are case-insensitive by default, a case-sensitive APFS volume is not): pathconf of the path,
    // else of the nearest folder above it that exists. 1 = case-sensitive, 0 = not; an error (no such path anywhere) counts as
    // the default, insensitive.
    std::string s = Native(p);
    while (true) {
        errno = 0;
        const long v = pathconf(s.empty() ? "." : s.c_str(), _PC_CASE_SENSITIVE);
        if (v >= 0) return v == 0;
        if (errno != ENOENT && errno != ENOTDIR) return true;
        const size_t k = s.find_last_of('/');
        if (k == std::string::npos) s.clear();
        else if (k == 0) s = s.size() > 1 ? "/" : std::string();
        else s.resize(k);
        if (s.empty()) {
            const long d = pathconf(".", _PC_CASE_SENSITIVE);
            return d < 0 || d == 0;
        }
    }
#else
    // Linux: names are case-sensitive (a casefolded ext4 / f2fs folder or a mounted FAT / NTFS volume is not told apart here;
    // ResolveCase finds a differently spelled name on those anyway).
    (void)p;
    return false;
#endif
}

std::wstring NameOnDisk(const fs::path& p) {
    const std::string r = Native(p);
    struct stat st {};
    if (stat(r.c_str(), &st) != 0) return {};
#ifdef __APPLE__
    // On a case-insensitive volume a name opens however it is spelled, so the spelling given is not the stored one: ask the
    // volume for the entry's own name (the link itself, not what it points to: FindFirstFileW does the same on Windows).
    if (NamesIgnoreCase(fs::path(r))) {
        struct {
            uint32_t length;
            attrreference_t name;
            char buf[NAME_MAX * 3 + 1];
        } __attribute__((aligned(4), packed)) a {};
        struct attrlist al {};
        al.bitmapcount = ATTR_BIT_MAP_COUNT;
        al.commonattr = ATTR_CMN_NAME;
        if (getattrlist(r.c_str(), &al, &a, sizeof a, FSOPT_NOFOLLOW) == 0 && a.name.attr_length > 1) {
            const char* n = reinterpret_cast<const char*>(&a.name) + a.name.attr_dataoffset;
            const char* end = reinterpret_cast<const char*>(&a) + sizeof a;
            if (n >= reinterpret_cast<const char*>(&a.name) && n + a.name.attr_length <= end)
                return FromUtf8(std::string_view(n, strnlen(n, a.name.attr_length)));
        }
    }
#endif
    return fs::path(r).filename().wstring();
}

std::wstring FullPath(const std::wstring& p) {
    std::wstring s = p;
    std::replace(s.begin(), s.end(), L'\\', L'/');
    std::error_code ec;
    fs::path a = fs::absolute(fs::path(s), ec);
    if (ec) return s;
    std::wstring out = a.lexically_normal().wstring();
    if (out.size() > 1 && out.back() == L'/' && !(s.size() && s.back() == L'/')) out.pop_back();
    return out;
}

namespace {

// Appends the parts of `rest` to `*cur` (an absolute path whose links are all resolved), meeting a link the way open() does: it is
// replaced by its target at once, so a later `..` is the parent of the target. False when there are too many links (a loop).
bool WalkParts(std::string* cur, const std::string& rest, int* links) {
    size_t i = 0;
    while (i <= rest.size()) {
        size_t j = rest.find('/', i);
        if (j == std::string::npos) j = rest.size();
        const std::string part = rest.substr(i, j - i);
        i = j + 1;
        if (part.empty() || part == ".") {
            if (j >= rest.size()) break;
            continue;
        }
        if (part == "..") {
            const size_t k = cur->find_last_of('/');
            cur->resize(k == std::string::npos || k == 0 ? (cur->empty() ? 0 : 1) : k);
        } else {
            const std::string next = (cur->empty() || cur->back() != '/' ? *cur + "/" : *cur) + part;
            struct stat st {};
            if (lstat(next.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
                if (++*links > 40) return false;
                char buf[PATH_MAX + 1];
                const ssize_t n = readlink(next.c_str(), buf, PATH_MAX);
                if (n <= 0) {
                    *cur = next;
                } else {
                    const std::string target(buf, static_cast<size_t>(n));
                    if (target[0] == '/') *cur = "/";
                    if (!WalkParts(cur, target, links)) return false;
                }
            } else {
                *cur = next;
            }
        }
        if (j >= rest.size()) break;
    }
    return true;
}

}  // namespace

std::wstring KernelPath(const std::wstring& p) {
    const std::string s = Resolve(ToUtf8(p));  // '\' to '/', each part spelled as on disk
    std::string cur = "/";
    std::string rest = s;
    if (s.empty() || s[0] != '/') {
        char cwd[PATH_MAX + 1];
        if (!getcwd(cwd, sizeof cwd)) return p;
        cur = cwd;
    }
    int links = 0;
    if (!WalkParts(&cur, rest, &links)) return FromUtf8(s);
    return FromUtf8(cur);
}

void InitTextLocale() {
    if (!setlocale(LC_CTYPE, "C.UTF-8") && !setlocale(LC_CTYPE, "en_US.UTF-8")) setlocale(LC_CTYPE, "");
}

std::wstring LongPath(const std::wstring& p, size_t) { return p; }

std::wstring FullDir(const std::wstring& d) {
    if (d.empty()) return {};
    std::wstring out = FullPath(d);
    if (out.empty() || out.back() != L'/') out.push_back(L'/');
    return out;
}

std::wstring ExtendedPath(const std::wstring& p) { return p; }
std::wstring ShownPath(const std::wstring& p) { return p; }

std::wstring FinalPath(const std::wstring& p) {
    char buf[PATH_MAX + 1];
    if (!realpath(Native(std::filesystem::path(p)).c_str(), buf)) return p;
    return FromUtf8(buf);
}

std::wstring ExePath() {
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string raw(size, '\0');
    if (_NSGetExecutablePath(raw.data(), &size) != 0) return {};
    raw.resize(strlen(raw.c_str()));
    char real[PATH_MAX + 1];
    return FromUtf8(realpath(raw.c_str(), real) ? std::string(real) : raw);
#else
    char buf[PATH_MAX + 1];
    const ssize_t n = readlink("/proc/self/exe", buf, PATH_MAX);
    if (n <= 0) return {};
    return FromUtf8(std::string_view(buf, static_cast<size_t>(n)));
#endif
}

std::wstring TempDir() {
    std::wstring t;
    if (!GetEnv("TMPDIR", &t) || t.empty()) t = L"/tmp";
    if (t.back() != L'/') t += L'/';
    return t;
}

std::wstring HomeDir() {
    std::wstring h;
    if (GetEnv("HOME", &h) && !h.empty()) return h;
    if (passwd* pw = getpwuid(getuid())) return FromUtf8(pw->pw_dir);
    return {};
}

namespace {

std::wstring Xdg(const char* var, const wchar_t* fallback) {
    std::wstring v;
    if (GetEnv(var, &v) && !v.empty() && v[0] == L'/') return v;
    const std::wstring home = HomeDir();
    return home.empty() ? std::wstring() : home + L"/" + fallback;
}

}  // namespace

// macOS: an XDG variable that is set (to an absolute path) is followed, as on Linux (people who set them want them used, and the tests
// point them at temporary folders); otherwise data and settings both go where macOS keeps an application's own files,
// ~/Library/Application Support (Apple's file system guide: "Application Support" for data the app makes and settings files that are
// not a preferences plist).
#ifdef __APPLE__
std::wstring LocalAppDataDir() { return Xdg("XDG_DATA_HOME", L"Library/Application Support"); }
std::wstring ConfigDir() { return Xdg("XDG_CONFIG_HOME", L"Library/Application Support"); }
#else
std::wstring LocalAppDataDir() { return Xdg("XDG_DATA_HOME", L".local/share"); }
std::wstring ConfigDir() { return Xdg("XDG_CONFIG_HOME", L".config"); }
#endif
std::wstring UserDataDir() { return LocalAppDataDir(); }
std::wstring DocumentsDir() { return Xdg("XDG_DOCUMENTS_DIR", L"Documents"); }

// ---------------------------------------------------------------- environment

bool GetEnv(const char* name, std::wstring* value) {
    const char* v = getenv(name);
    if (!v) return false;
    if (value) *value = FromUtf8(v);
    return true;
}

void SetEnv(const char* name, const std::wstring& value) {
    if (value.empty()) unsetenv(name);
    else setenv(name, ToUtf8(value).c_str(), 1);
}

// ---------------------------------------------------------------- files

FILE* OpenFile(const fs::path& p, const char* mode) {
    std::string m = mode;
    if (m.find('e') == std::string::npos) m += 'e';  // O_CLOEXEC: started processes don't inherit it
    return fopen(Native(p).c_str(), m.c_str());
}

namespace {

int64_t Ticks(const struct timespec& t) { return FileTimeFromUnix(t.tv_sec, t.tv_nsec); }

}  // namespace

bool Stat(const fs::path& p, FileInfo* out) {
    struct stat st {};
    if (stat(Native(p).c_str(), &st) != 0) return false;
    if (out) {
        out->isDir = S_ISDIR(st.st_mode);
        out->readOnly = (st.st_mode & S_IWUSR) == 0;
        out->size = out->isDir ? 0 : static_cast<uint64_t>(st.st_size);
        out->writeTime = Ticks(st.st_mtim);
    }
    return true;
}

bool StatFile(const fs::path& p, FileInfo* out) {
    // stat() reads the inode of the file the path leads to (symlinks followed), never a directory entry: a hard link's names agree.
    return Stat(p, out);
}

bool ReadWholeFile(const fs::path& p, std::vector<uint8_t>* out, uint64_t maxBytes, int64_t* writeTime) {
    const int fd = open(Native(p).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st {};
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && static_cast<uint64_t>(st.st_size) <= maxBytes;
    if (ok) {
        if (writeTime) *writeTime = Ticks(st.st_mtim);
        out->resize(static_cast<size_t>(st.st_size));
        size_t done = 0;
        while (done < out->size()) {
            const ssize_t got = read(fd, out->data() + done, out->size() - done);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) {
                ok = false;
                break;
            }
            done += static_cast<size_t>(got);
        }
    }
    close(fd);
    return ok;
}

bool ReadPrefix(const fs::path& p, uint64_t maxBytes, std::vector<uint8_t>* out, uint64_t* fileSize) {
    const int fd = open(Native(p).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st {};
    if (fstat(fd, &st) != 0) {
        close(fd);
        return false;
    }
    if (fileSize) *fileSize = static_cast<uint64_t>(st.st_size);
    out->resize(static_cast<size_t>(std::min<uint64_t>(maxBytes, static_cast<uint64_t>(st.st_size))));
    size_t got = 0;
    while (got < out->size()) {
        const ssize_t n = read(fd, out->data() + got, out->size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    out->resize(got);
    close(fd);
    return true;
}

uint64_t PeakMemoryBytes() {
#ifdef __linux__
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    uint64_t kb = 0;
    while (fgets(line, sizeof line, f))
        if (strncmp(line, "VmHWM:", 6) == 0) kb = strtoull(line + 6, nullptr, 10);
    fclose(f);
    return kb * 1024;
#elif defined(__APPLE__)
    struct rusage ru {};
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0;
    return static_cast<uint64_t>(ru.ru_maxrss);  // bytes on macOS (kilobytes on Linux and the BSDs)
#else
    return 0;  // the BSDs: callers treat 0 as "unknown"
#endif
}

bool MoveReplacing(const fs::path& from, const fs::path& to) { return rename(Native(from).c_str(), Native(to).c_str()) == 0; }

bool MoveNoCopy(const fs::path& from, const fs::path& to) {
    const std::string f = Native(from), t = Native(to);
#ifdef __APPLE__
    if (renamex_np(f.c_str(), t.c_str(), RENAME_EXCL) == 0) return true;
#else
    if (renameat2(AT_FDCWD, f.c_str(), AT_FDCWD, t.c_str(), RENAME_NOREPLACE) == 0) return true;
#endif
    if (errno == EEXIST) {
        // A change of case only ("a.esp" to "A.esp") on a volume that ignores case: `to` "exists" because it is `from` itself.
        // rename() changes the stored spelling there, as MoveFileExW does on Windows.
        // Only the same directory entry counts: same folder (as spelled), last parts equal ignoring case, one inode, and one stored
        // name (two hard links of one file are two entries: "a.esp" -> "b.esp" stays refused; rename() would do nothing and say
        // it worked). A case change of a folder part (Dir/a -> dir/A) is refused too.
        struct stat a {}, b {};
        const fs::path pf(f), pt(t);
        if (f != t && pf.parent_path() == pt.parent_path() && strcasecmp(pf.filename().c_str(), pt.filename().c_str()) == 0 &&
            lstat(f.c_str(), &a) == 0 && lstat(t.c_str(), &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino &&
            NamesIgnoreCase(pt) && NameOnDisk(pf) == NameOnDisk(pt))
            return rename(f.c_str(), t.c_str()) == 0;
        errno = EEXIST;
        return false;
    }
    if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP) return false;
    // a file system without RENAME_NOREPLACE: look, then rename
    struct stat st {};
    if (lstat(t.c_str(), &st) == 0) {
        errno = EEXIST;
        return false;
    }
    return rename(f.c_str(), t.c_str()) == 0;
}

bool MovePath(const fs::path& from, const fs::path& to) { return MoveNoCopy(from, to); }

bool HardLink(const fs::path& link, const fs::path& target) { return ::link(Native(target).c_str(), Native(link).c_str()) == 0; }

bool RemoveFile(const fs::path& p, bool* sharingViolation) {
    if (sharingViolation) *sharingViolation = false;
    const std::string n = Native(p);
    struct stat st {};
    if (lstat(n.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return false;  // DeleteFileW deletes files only
    return unlink(n.c_str()) == 0;
}

bool OpenForWriting(const fs::path&) { return false; }

bool NotInUse(const fs::path& p) {
    const int fd = open(Native(p).c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    close(fd);
    return true;
}

bool SetReadOnly(const fs::path& p, bool readOnly) {
    const std::string n = Native(p);
    struct stat st {};
    if (stat(n.c_str(), &st) != 0) return false;
    const mode_t m = readOnly ? (st.st_mode & ~(S_IWUSR | S_IWGRP | S_IWOTH)) : (st.st_mode | S_IWUSR);
    return chmod(n.c_str(), m) == 0;
}

bool IdentityOf(const fs::path& p, FileIdentity* out) {
    struct stat st {};
    if (stat(Native(p).c_str(), &st) != 0) return false;
    if (out) {
        out->volume = static_cast<uint64_t>(st.st_dev);
        out->index = static_cast<uint64_t>(st.st_ino);
        out->isDir = S_ISDIR(st.st_mode);
    }
    return true;
}

uint32_t LastError() { return static_cast<uint32_t>(errno); }
bool ErrorIsNotFound(uint32_t err) { return err == ENOENT || err == ENOTDIR; }

bool MoveFileRetrying(const fs::path& from, const fs::path& to, bool replace, uint32_t* err, unsigned) {
    const std::string t = Native(to);
    if (!replace) {
        struct stat st {};
        if (lstat(t.c_str(), &st) == 0) {
            errno = EEXIST;
            if (err) *err = EEXIST;
            return false;
        }
    }
    if (replace) {
        // As on Windows (MoveFileEx does not replace a read-only file): a regular file without its owner's write bit is not replaced.
        struct stat st {};
        if (lstat(t.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & S_IWUSR) == 0) {
            errno = EACCES;
            if (err) *err = EACCES;
            return false;
        }
    }
    if (rename(Native(from).c_str(), t.c_str()) == 0) return true;
    if (err) *err = static_cast<uint32_t>(errno);
    return false;
}

uint32_t ProbeWritable(const fs::path& p) {
    const int fd = open(Native(p).c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return static_cast<uint32_t>(errno);
    close(fd);
    return 0;
}

bool FlushFile(const fs::path& p) {
    const int fd = open(Native(p).c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
#ifdef __APPLE__
    // macOS: fsync only hands the data to the drive, which may keep it in its cache; F_FULLFSYNC asks the drive to write it to the
    // medium (what FlushFileBuffers does on Windows). Some file systems (network shares, FAT) refuse it: then fsync.
    const bool ok = fcntl(fd, F_FULLFSYNC) == 0 || fsync(fd) == 0;
#else
    const bool ok = fsync(fd) == 0;
#endif
    close(fd);
    return ok;
}

bool CodePageToUtf8(uint32_t codePage, const uint8_t* bytes, size_t n, std::string* out) {
    if (n == 0) {
        out->clear();
        return false;  // (MultiByteToWideChar of nothing fails the same way)
    }
    if (codePage == 1252) {
        // (iconv rejects the five bytes 1252 leaves undefined, 0x81 0x8D 0x8F 0x90 0x9D; Windows maps each to the control character of the same value)
        *out = ToUtf8(From1252(std::string_view(reinterpret_cast<const char*>(bytes), n)));
        return true;
    }
    const iconv_t cd = iconv_open("UTF-8", ("CP" + std::to_string(codePage)).c_str());
    if (cd == reinterpret_cast<iconv_t>(-1)) return false;
    std::string res(n * 4 + 8, '\0');
    char* in = const_cast<char*>(reinterpret_cast<const char*>(bytes));
    size_t inLeft = n;
    char* o = res.data();
    size_t outLeft = res.size();
    const size_t r = iconv(cd, &in, &inLeft, &o, &outLeft);
    iconv_close(cd);
    if (r == static_cast<size_t>(-1) || inLeft != 0) return false;
    res.resize(res.size() - outLeft);
    *out = std::move(res);
    return true;
}

namespace {
std::vector<std::string> Utf8Args(const std::vector<std::wstring>& args);
std::vector<char*> Argv(std::vector<std::string>& a);
}  // namespace

std::string ErrorText(uint32_t err) { return strerror(static_cast<int>(err)); }

bool ErrorIsCrossDevice(uint32_t err) { return err == EXDEV; }

bool CanReplaceFile(const fs::path& p) {
    const std::string n = Native(p);
    struct stat st {};
    if (lstat(n.c_str(), &st) != 0) return false;
    std::string dir = n;
    const size_t slash = dir.find_last_of('/');
    dir = slash == std::string::npos ? "." : slash == 0 ? "/" : dir.substr(0, slash);
    return access(dir.c_str(), W_OK | X_OK) == 0;
}

bool RunWithTimeout(const std::vector<std::wstring>& args, const std::wstring& outFile, uint32_t timeoutMs, int* code, bool* timedOut,
                    std::string* error) {
    if (timedOut) *timedOut = false;
    if (args.empty()) {
        if (error) *error = "no program to run";
        return false;
    }
    const std::string out = Native(fs::path(outFile));
    std::vector<std::string> a = Utf8Args(args);
    a[0] = Native(fs::path(args[0]));
    std::vector<char*> argv = Argv(a);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);  // a session (and process group) of its own: killed as a whole
    pid_t pid = 0;
    const int rc = [&] { [[maybe_unused]] SpawnGuard guard; return posix_spawn(&pid, a[0].c_str(), &fa, &attr, argv.data(), environ); }();
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        if (error) *error = "cannot start " + ToUtf8(args[0]) + " (error " + std::to_string(rc) + ")";
        return false;
    }
    auto stop = [&] {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        int st = 0;
        waitpid(pid, &st, 0);
    };
    const uint64_t end = TickMs() + timeoutMs;
    int status = 0;
    for (;;) {
        const pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) {
            if (error) *error = "waiting for " + ToUtf8(args[0]) + " failed (error " + std::to_string(errno) + "); it was stopped";
            stop();
            return false;
        }
        if (TickMs() >= end) {
            stop();
            if (timedOut) *timedOut = true;
            *code = -1;
            return true;
        }
        SleepMs(10);
    }
    kill(-pid, SIGKILL);  // nothing it left running outlives this call
    *code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return true;
}

std::wstring FindOnPath(const std::wstring& name) {
    const char* path = getenv("PATH");
    if (!path || name.empty()) return {};
    const std::string n = ToUtf8(name);
    if (n.find('/') != std::string::npos) return access(n.c_str(), X_OK) == 0 ? name : std::wstring();
    std::string dirs = path;
    size_t at = 0;
    while (at <= dirs.size()) {
        size_t end = dirs.find(':', at);
        if (end == std::string::npos) end = dirs.size();
        const std::string d = end > at ? dirs.substr(at, end - at) : ".";
        const std::string full = d + "/" + n;
        struct stat st {};
        if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(full.c_str(), X_OK) == 0) return FromUtf8(full);
        at = end + 1;
    }
    return {};
}

std::filesystem::path LongFsPath(const std::filesystem::path& p) {
    std::error_code ec;
    const std::filesystem::path a = std::filesystem::absolute(ResolveCase(p), ec);
    return ec ? p : a;
}

std::wstring FromAnsi(std::string_view s) { return From1252(s); }

bool MakeDir(const fs::path& p) { return mkdir(Native(p).c_str(), 0777) == 0; }
bool RemoveDir(const fs::path& p) { return rmdir(Native(p).c_str()) == 0; }

bool SetWriteTime(const fs::path& p, int64_t writeTime) {
    struct timespec t[2];
    t[0].tv_sec = 0;
    t[0].tv_nsec = UTIME_OMIT;
    const int64_t unix100 = writeTime - 116444736000000000LL;
    t[1].tv_sec = static_cast<time_t>(unix100 / 10000000);
    t[1].tv_nsec = static_cast<long>((unix100 % 10000000) * 100);
    if (t[1].tv_nsec < 0) {
        t[1].tv_nsec += 1000000000L;
        --t[1].tv_sec;
    }
    return utimensat(AT_FDCWD, Native(p).c_str(), t, 0) == 0;
}

MappedFile::~MappedFile() { Close(); }

bool MappedFile::Open(const fs::path& p, bool* cannotOpen) {
    Close();
    if (cannotOpen) *cannotOpen = false;
    const int fd = open(Native(p).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (cannotOpen) *cannotOpen = true;
        return false;
    }
    struct stat st {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        const int why = fstat(fd, &st) != 0 ? errno : (S_ISDIR(st.st_mode) ? EISDIR : EINVAL);
        close(fd);
        errno = why;  // (the error number the caller reports is this one, not what an earlier call left)
        if (cannotOpen) *cannotOpen = true;
        return false;
    }
    size_ = static_cast<size_t>(st.st_size);
    if (size_ == 0) {
        close(fd);
        return true;
    }
    void* v = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);  // the mapping keeps the file
    if (v == MAP_FAILED) {
        size_ = 0;
        return false;
    }
    data_ = static_cast<const uint8_t*>(v);
    return true;
}

void MappedFile::Close() {
    if (data_) munmap(const_cast<uint8_t*>(data_), size_);
    data_ = nullptr;
    size_ = 0;
}

InputFile::~InputFile() { Close(); }

bool InputFile::Open(const fs::path& p, std::string* why) {
    Close();
    const int fd = open(Native(p).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (why) *why = "error " + std::to_string(errno);
        return false;
    }
#ifdef __linux__
    posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#elif defined(__APPLE__)
    fcntl(fd, F_RDAHEAD, 1);
#endif
    h_ = fd;
    return true;
}

bool InputFile::Read(uint8_t* dst, size_t n, size_t* got) {
    *got = 0;
    for (;;) {
        const ssize_t r = read(static_cast<int>(h_), dst, n);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return false;
        *got = static_cast<size_t>(r);
        return true;
    }
}

void InputFile::Close() {
    if (h_ >= 0) close(static_cast<int>(h_));
    h_ = -1;
}

bool ListDir(const fs::path& dir, std::vector<DirEntry>* out, uint32_t* volume) {
    out->clear();
    const std::string d = Native(dir);
    const int dfd = open(d.empty() ? "." : d.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return false;
    DIR* dp = fdopendir(dfd);
    if (!dp) {
        close(dfd);
        return false;
    }
    if (volume) {
        struct stat st {};
        if (fstat(dfd, &st) == 0) *volume = static_cast<uint32_t>(st.st_dev);
    }
    while (dirent* e = readdir(dp)) {
        const char* n = e->d_name;
        if (!strcmp(n, ".") || !strcmp(n, "..")) continue;
        struct stat st {};
        if (fstatat(dfd, n, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        DirEntry de;
        de.name = FromUtf8(n);
        if (S_ISLNK(st.st_mode)) {
            de.isLink = true;
            struct stat t {};
            if (fstatat(dfd, n, &t, 0) == 0) st = t;  // a link to a file counts as that file; a dangling one as empty
        }
        de.isDir = S_ISDIR(st.st_mode);
        de.size = de.isDir ? 0 : static_cast<uint64_t>(st.st_size);
        de.writeTime = Ticks(st.st_mtim);
        de.fileId = static_cast<uint64_t>(st.st_ino);
        out->push_back(std::move(de));
    }
    closedir(dp);
    // NTFS lists a folder in upper-case ordinal order; callers that keep the listing order see the same order here.
    std::sort(out->begin(), out->end(), [](const DirEntry& a, const DirEntry& b) {
        const size_t n = std::min(a.name.size(), b.name.size());
        for (size_t i = 0; i < n; ++i) {
            const wchar_t x = Upper(a.name[i]), y = Upper(b.name[i]);
            if (x != y) return x < y;
        }
        return a.name.size() != b.name.size() ? a.name.size() < b.name.size() : a.name < b.name;
    });
    return true;
}

bool VolumeSize(const fs::path& p, uint64_t* total, uint64_t* freeBytes) {
    struct statvfs v {};
    if (statvfs(Native(p).c_str(), &v) != 0) return false;
    if (total) *total = static_cast<uint64_t>(v.f_blocks) * v.f_frsize;
    if (freeBytes) *freeBytes = static_cast<uint64_t>(v.f_bavail) * v.f_frsize;
    return true;
}

// ---------------------------------------------------------------- the trash (freedesktop.org Trash spec 1.0)

size_t RecycleMaxPath() { return 0; }

namespace {

#ifndef __APPLE__  // the freedesktop.org trash (macOS uses the Finder's Trash, below)
std::string UrlEncodePath(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') o += static_cast<char>(c);
        else {
            o += '%';
            o += hex[c >> 4];
            o += hex[c & 15];
        }
    }
    return o;
}

bool MakeDirs(const std::string& p, mode_t mode) {
    std::error_code ec;
    fs::create_directories(p, ec);
    chmod(p.c_str(), mode);
    struct stat st {};
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// The trash folder for a file on device `dev`: the home trash when it is on the same device, else
// $topdir/.Trash-$uid on the file's mount. Empty when none can be made.
std::string TrashFor(const std::string& file, dev_t dev, bool* home) {
    std::wstring dataHome = LocalAppDataDir();
    const std::string homeTrash = ToUtf8(dataHome) + "/Trash";
    *home = false;
    if (!dataHome.empty() && MakeDirs(ToUtf8(dataHome), 0700)) {
        struct stat st {};
        if (stat(ToUtf8(dataHome).c_str(), &st) == 0 && st.st_dev == dev) {
            *home = true;
            return homeTrash;
        }
    }
    // The top of the file's mount: walk up while the device stays the same.
    fs::path top = fs::path(file).parent_path();
    for (;;) {
        const fs::path up = top.parent_path();
        struct stat st {};
        if (up == top || stat(up.c_str(), &st) != 0 || st.st_dev != dev) break;
        top = up;
    }
    return top.string() + "/.Trash-" + std::to_string(getuid());
}
#endif

}  // namespace

#ifdef __APPLE__
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void*);

bool RecycleFile(const fs::path& full, uint64_t, std::string* why, uint64_t* overLimit) {
    // macOS: the Finder's Trash, by -[NSFileManager trashItemAtURL:resultingItemURL:error:] (the call Finder's own "Move to Trash"
    // makes: the item goes to the Trash of its volume, and "Put Back" knows where it came from). CFURL and NSURL, CFError and NSError
    // are the same objects ("toll-free bridged"), so plain C calls build the URL and read the error.
    *overLimit = 0;
    const std::string path = Native(full);
    struct stat st {};
    if (lstat(path.c_str(), &st) != 0) {
        *why = "cannot find " + path;
        return false;
    }
    void* pool = objc_autoreleasePoolPush();
    bool ok = false;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(path.c_str()),
                                                           static_cast<CFIndex>(path.size()), S_ISDIR(st.st_mode));
    Class cls = objc_getClass("NSFileManager");
    if (!url || !cls) {
        *why = "cannot reach the Trash (no NSFileManager)";
    } else {
        id fm = reinterpret_cast<id (*)(Class, SEL)>(objc_msgSend)(cls, sel_registerName("defaultManager"));
        id result = nullptr;
        id error = nullptr;
        ok = reinterpret_cast<BOOL (*)(id, SEL, id, id*, id*)>(objc_msgSend)(
                 fm, sel_registerName("trashItemAtURL:resultingItemURL:error:"), reinterpret_cast<id>(const_cast<__CFURL*>(url)), &result,
                 &error) != NO;
        if (!ok) {
            std::string text = "the Trash refused it";
            if (error) {
                if (CFStringRef d = CFErrorCopyDescription(reinterpret_cast<CFErrorRef>(error))) {
                    char buf[1024];
                    if (CFStringGetCString(d, buf, sizeof buf, kCFStringEncodingUTF8)) text = buf;
                    CFRelease(d);
                }
            }
            *why = "cannot move it to the trash: " + text;
        }
    }
    if (url) CFRelease(url);
    objc_autoreleasePoolPop(pool);
    return ok;
}
#else
bool RecycleFile(const fs::path& full, uint64_t, std::string* why, uint64_t* overLimit) {
    *overLimit = 0;
    const std::string path = Native(full);
    struct stat st {};
    if (lstat(path.c_str(), &st) != 0) {
        *why = "cannot find " + path;
        return false;
    }
    bool home = false;
    const std::string trash = TrashFor(path, st.st_dev, &home);
    if (trash.empty() || !MakeDirs(trash + "/files", 0700) || !MakeDirs(trash + "/info", 0700)) {
        *why = "no trash folder can be made for it (" + trash + ")";
        return false;
    }
    const std::string base = fs::path(path).filename().string();
    // A free name: the info file is created first and exclusively, so two deletes never share a name.
    std::string name, info;
    int fd = -1;
    for (int k = 1; k < 10000 && fd < 0; ++k) {
        name = k == 1 ? base : base + "." + std::to_string(k);
        info = trash + "/info/" + name + ".trashinfo";
        struct stat x {};
        if (lstat((trash + "/files/" + name).c_str(), &x) == 0) continue;
        fd = open(info.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) {
        *why = "cannot write in " + trash + "/info";
        return false;
    }
    // Path: absolute in the home trash, relative to the mount's top in a $topdir trash.
    std::string shown = path;
    if (!home) {
        const std::string top = fs::path(trash).parent_path().string() + "/";
        if (shown.compare(0, top.size(), top) == 0) shown = shown.substr(top.size());
    }
    std::tm tm {};
    const time_t now = time(nullptr);
    localtime_r(&now, &tm);
    char date[32];
    strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &tm);
    const std::string text = "[Trash Info]\nPath=" + UrlEncodePath(shown) + "\nDeletionDate=" + date + "\n";
    const bool wrote = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    close(fd);
    if (!wrote || rename(path.c_str(), (trash + "/files/" + name).c_str()) != 0) {
        const int err = errno;
        unlink(info.c_str());
        *why = std::string("cannot move it to the trash: ") + strerror(err);
        return false;
    }
    return true;
}
#endif  // __APPLE__

// ---------------------------------------------------------------- locks

FileLock::~FileLock() { Unlock(); }

bool FileLock::Lock(const fs::path& p, bool wait) {
    Unlock();
    error_ = 0;
    held_ = false;
    const int fd = open(Native(p).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0) {
        error_ = static_cast<uint32_t>(errno);
        return false;
    }
    int rc;
    do rc = flock(fd, LOCK_EX | (wait ? 0 : LOCK_NB));
    while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        error_ = static_cast<uint32_t>(errno);
        held_ = errno == EWOULDBLOCK;
        close(fd);
        return false;
    }
    h_ = fd;
    return true;
}

bool FileLock::LockTemporary(const fs::path& p, const std::string& text) {
    Unlock();
    error_ = 0;
    held_ = false;
    const std::string n = Native(p);
    int fd = -1;
    // The lock is good only on a file the path still names: a holder that is releasing removes the name while it holds the lock,
    // so a file opened just before that is a dead name (its lock would be free, and no one else could ever see it).
    for (int attempt = 0; attempt < 50; ++attempt) {
        fd = open(n.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
        if (fd < 0) {
            error_ = static_cast<uint32_t>(errno);
            return false;
        }
        int rc;
        do rc = flock(fd, LOCK_EX | LOCK_NB);
        while (rc != 0 && errno == EINTR);
        if (rc != 0) {
            error_ = static_cast<uint32_t>(errno);
            held_ = errno == EWOULDBLOCK;
            close(fd);
            return false;
        }
        struct stat a {}, b {};
        if (fstat(fd, &a) == 0 && stat(n.c_str(), &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino) break;
        close(fd);
        fd = -1;
    }
    if (fd < 0) {
        error_ = static_cast<uint32_t>(EAGAIN);
        return false;
    }
    if (ftruncate(fd, 0) == 0) {
        size_t done = 0;
        while (done < text.size()) {
            const ssize_t w = write(fd, text.data() + done, text.size() - done);
            if (w <= 0) break;
            done += static_cast<size_t>(w);
        }
    }
    h_ = fd;
    temporary_ = true;
    path_ = fs::path(n);
    return true;
}

void FileLock::Unlock() {
    if (h_ < 0) return;
    const int fd = static_cast<int>(h_);
    if (temporary_) {
        // removed while still locked (only when the path still names this file)
        struct stat a {}, b {};
        if (fstat(fd, &a) == 0 && stat(path_.c_str(), &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino) unlink(path_.c_str());
    }
    temporary_ = false;
    path_.clear();
    flock(fd, LOCK_UN);
    close(fd);
    h_ = -1;
}

// ---------------------------------------------------------------- time, threads

uint64_t TickMs() {
    struct timespec t {};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000 + static_cast<uint64_t>(t.tv_nsec) / 1000000;
}

void SleepMs(unsigned ms) {
    struct timespec t {static_cast<time_t>(ms / 1000), static_cast<long>(ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {}
}

int64_t NowFileTime() {
    struct timespec t {};
    clock_gettime(CLOCK_REALTIME, &t);
    return Ticks(t);
}

bool LocalTime(time_t t, std::tm* out) { return localtime_r(&t, out) != nullptr; }
bool UtcTime(time_t t, std::tm* out) { return gmtime_r(&t, out) != nullptr; }
time_t TimeFromUtc(std::tm* t) { return timegm(t); }

void LowerThreadPriority() {
#ifdef __APPLE__
    // macOS: no per-thread nice value; the utility QoS class is the "below normal" of a worker thread.
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
    // Linux: a thread's nice value is its own. Windows' "below normal" is one step down; a few nice levels here.
    const pid_t tid = static_cast<pid_t>(syscall(SYS_gettid));
    errno = 0;
    const int base = getpriority(PRIO_PROCESS, static_cast<id_t>(getpid()));
    if (errno == 0) setpriority(PRIO_PROCESS, static_cast<id_t>(tid), std::min(19, base + 4));
#endif
}

unsigned ProcessId() { return static_cast<unsigned>(getpid()); }

// ---------------------------------------------------------------- processes

namespace {

std::vector<std::string> Utf8Args(const std::vector<std::wstring>& args) {
    std::vector<std::string> a;
    for (const auto& w : args) a.push_back(ToUtf8(w));
    if (!a.empty()) a[0] = Slashes(a[0]);
    return a;
}

std::vector<char*> Argv(std::vector<std::string>& a) {
    std::vector<char*> v;
    for (auto& s : a) v.push_back(s.data());
    v.push_back(nullptr);
    return v;
}

std::string ExeOf(pid_t pid) {
#ifdef __APPLE__
    char path[PROC_PIDPATHINFO_MAXSIZE];
    const int got = proc_pidpath(pid, path, sizeof path);
    return got > 0 ? std::string(path, static_cast<size_t>(got)) : std::string();
#endif
    char buf[PATH_MAX + 1];
    const std::string link = "/proc/" + std::to_string(pid) + "/exe";
    const ssize_t n = readlink(link.c_str(), buf, PATH_MAX);
    return n > 0 ? std::string(buf, static_cast<size_t>(n)) : std::string();
}

}  // namespace

Process::~Process() { Forget(); }

void Process::Forget() {
    h_ = 0;
    pid_ = 0;
}

bool Process::Start(const std::vector<std::wstring>& args, const std::wstring& outputFile, bool background, std::string* error) {
    Forget();
    if (args.empty()) return false;
    std::vector<std::string> a = Utf8Args(args);
    std::vector<char*> argv = Argv(a);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    const std::string out = outputFile.empty() ? std::string("/dev/null") : Native(outputFile);
    posix_spawn_file_actions_addopen(&fa, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid = 0;
    const int rc = [&] { [[maybe_unused]] SpawnGuard guard; return posix_spawnp(&pid, a[0].c_str(), &fa, nullptr, argv.data(), environ); }();
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        if (error) *error = "cannot start " + a[0] + ": " + strerror(rc);
        return false;
    }
    if (background) setpriority(PRIO_PROCESS, static_cast<id_t>(pid), 10);
    h_ = 1;
    pid_ = static_cast<unsigned>(pid);
    return true;
}

bool Process::Attach(unsigned pid, const std::wstring& exeName) {
    Forget();
    const std::string exe = ExeOf(static_cast<pid_t>(pid));
    if (exe.empty()) return false;
    std::wstring want = exeName;
    if (want.size() > 4 && EqualsIgnoreCase(want.substr(want.size() - 4), L".exe")) want.resize(want.size() - 4);
    std::wstring have = fs::path(exe).filename().wstring();
    const std::wstring deleted = L" (deleted)";  // the exe was replaced while it runs
    if (have.size() > deleted.size() && have.compare(have.size() - deleted.size(), deleted.size(), deleted) == 0)
        have.resize(have.size() - deleted.size());
    if (!EqualsIgnoreCase(have, want)) return false;
    h_ = 2;
    pid_ = pid;
    return true;
}

bool Process::Running(int* exitCode) {
    if (!h_) return false;
    if (h_ == 1) {
        int status = 0;
        const pid_t r = waitpid(static_cast<pid_t>(pid_), &status, WNOHANG);
        if (r == 0) return true;
        if (exitCode) *exitCode = r > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        h_ = 0;
        return false;
    }
    if (kill(static_cast<pid_t>(pid_), 0) == 0 && !ExeOf(static_cast<pid_t>(pid_)).empty()) return true;
    if (exitCode) *exitCode = -1;
    return false;
}

int Process::Wait() {
    if (!h_) return -1;
    if (h_ == 1) {
        int status = 0;
        pid_t r;
        do r = waitpid(static_cast<pid_t>(pid_), &status, 0);
        while (r < 0 && errno == EINTR);
        h_ = 0;
        return r > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    while (Running()) SleepMs(100);
    return -1;
}

int RunCommandLine(const std::wstring& commandLine, const fs::path& outputFile, unsigned timeoutMs) {
    std::string cmd = ToUtf8(commandLine);
    std::string out = Native(outputFile);
    const char* argv[] = {"/bin/sh", "-c", cmd.c_str(), nullptr};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid = 0;
    const int rc = [&] { [[maybe_unused]] SpawnGuard guard; return posix_spawn(&pid, "/bin/sh", &fa, nullptr, const_cast<char* const*>(argv), environ); }();
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return -1;
    const uint64_t end = TickMs() + timeoutMs;
    for (;;) {
        int status = 0;
        const pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (r < 0 && errno != EINTR) return -1;
        if (TickMs() >= end) return -1;  // still running (Windows also leaves it be)
        SleepMs(20);
    }
}

int RunCommandLineIO(const std::wstring& commandLine, const fs::path& stdinFile, const fs::path& stdoutFile, const fs::path& stderrFile,
                     unsigned timeoutMs) {
    std::string cmd = ToUtf8(commandLine);
    const std::string in = stdinFile.empty() ? std::string("/dev/null") : Native(stdinFile);
    const std::string out = Native(stdoutFile);
    const std::string err = stderrFile.empty() ? std::string() : Native(stderrFile);
    const char* argv[] = {"/bin/sh", "-c", cmd.c_str(), nullptr};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, in.c_str(), O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (err.empty()) posix_spawn_file_actions_adddup2(&fa, 1, 2);
    else posix_spawn_file_actions_addopen(&fa, 2, err.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    pid_t pid = 0;
    const int rc = [&] { [[maybe_unused]] SpawnGuard guard; return posix_spawn(&pid, "/bin/sh", &fa, nullptr, const_cast<char* const*>(argv), environ); }();
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return -1;
    const uint64_t end = TickMs() + timeoutMs;
    for (;;) {
        int status = 0;
        const pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (r < 0 && errno != EINTR) return -1;
        if (TickMs() >= end) return -1;
        SleepMs(10);
    }
}

int RunProcess(const std::vector<std::wstring>& args) {
    if (args.empty()) return -1;
    std::vector<std::string> a = Utf8Args(args);
    std::vector<char*> argv = Argv(a);
    pid_t pid = 0;
    if ([&] { [[maybe_unused]] SpawnGuard guard; return posix_spawnp(&pid, a[0].c_str(), nullptr, nullptr, argv.data(), environ); }() != 0) return -1;
    int status = 0;
    pid_t r;
    do r = waitpid(pid, &status, 0);
    while (r < 0 && errno == EINTR);
    return r > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int RunCaptureArgs(const std::vector<std::wstring>& args, std::string* output) {
    output->clear();
    if (args.empty()) return -1;
    int pipefd[2];
    if (PipeFlags(pipefd, O_CLOEXEC) != 0) return -1;
    std::vector<std::string> a = Utf8Args(args);
    std::vector<char*> argv = Argv(a);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], 1);
    pid_t pid = 0;
    fflush(stdout);
    const int rc = [&] { [[maybe_unused]] SpawnGuard guard; return posix_spawnp(&pid, a[0].c_str(), &fa, nullptr, argv.data(), environ); }();
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    if (rc != 0) {
        close(pipefd[0]);
        return -1;
    }
    char buf[65536];
    for (;;) {
        const ssize_t n = read(pipefd[0], buf, sizeof buf);
        if (n > 0) output->append(buf, static_cast<size_t>(n));
        else if (n < 0 && errno == EINTR) continue;
        else break;
    }
    close(pipefd[0]);
    int status = 0;
    pid_t r;
    do r = waitpid(pid, &status, 0);
    while (r < 0 && errno == EINTR);
    return r > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool StdinIsPerson() { return isatty(0) != 0; }

int RunCapture(const std::wstring& commandLine, std::string* output) {
    output->clear();
    FILE* p = [&] { [[maybe_unused]] SpawnGuard guard; return popen(ToUtf8(commandLine).c_str(), "r"); }();
    if (!p) return -1;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), p)) > 0;) output->append(buf, n);
    const int status = pclose(p);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// ---------------------------------------------------------------- console

void SetBinaryStdout() {}
void SetBinaryStdin() {}
bool IsTerminal(FILE* f) { return isatty(fileno(f)) != 0; }

namespace {
void (*g_interrupt)() = nullptr;
void InterruptHandler(int) {
    if (g_interrupt) g_interrupt();
}
}  // namespace

std::string TerminalId() {
    for (int fd : {0, 1, 2})
        if (const char* t = ttyname(fd)) return t;
    return "session " + std::to_string(getsid(0));
}

void OnInterrupt(void (*fn)()) {
    g_interrupt = fn;
    struct sigaction sa {};
    sa.sa_handler = InterruptHandler;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGINT, SIGTERM, SIGHUP}) sigaction(sig, &sa, nullptr);
}

std::vector<std::wstring> Arguments(int argc, char** argv) {
    std::vector<std::wstring> out;
    for (int i = 0; i < argc; ++i) out.push_back(FromUtf8(argv[i]));
    return out;
}

#ifdef __APPLE__
// ---------------------------------------------------------------- folder watching (FSEvents, macOS)

struct DirWatcher::Impl {
    FSEventStreamRef stream = nullptr;
    dispatch_queue_t queue = nullptr;
    int wake[2] = {-1, -1};  // [0] Wake; the event pipe is notify[]
    int notify[2] = {-1, -1};
    bool recursive = false;
    std::string root;  // real path, no trailing slash
    std::mutex mu;
    std::vector<std::string> pending;  // relative names
    size_t maxPending = 1024;          // past it, Overflow (as a full ReadDirectoryChangesW buffer / inotify queue)
    bool overflow = false, gone = false;

    static void Callback(ConstFSEventStreamRef, void* info, size_t n, void* paths, const FSEventStreamEventFlags flags[],
                         const FSEventStreamEventId[]) {
        auto* m = static_cast<Impl*>(info);
        auto** p = static_cast<char**>(paths);
        {
            std::lock_guard<std::mutex> lock(m->mu);
            for (size_t i = 0; i < n; ++i) {
                if (flags[i] & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped |
                                kFSEventStreamEventFlagKernelDropped)) {
                    m->overflow = true;
                    continue;
                }
                if (flags[i] & kFSEventStreamEventFlagRootChanged) {
                    m->gone = true;
                    continue;
                }
                std::string full = p[i];
                if (full.size() <= m->root.size() || full.compare(0, m->root.size(), m->root) != 0 || full[m->root.size()] != '/')
                    continue;
                std::string rel = full.substr(m->root.size() + 1);
                if (!m->recursive && rel.find('/') != std::string::npos) continue;
                if (m->overflow) continue;
                if (m->pending.size() >= m->maxPending) {  // too many to list: the reader looks again
                    m->overflow = true;
                    m->pending.clear();
                    continue;
                }
                m->pending.push_back(std::move(rel));
            }
        }
        const char c = 1;
        [[maybe_unused]] ssize_t r = write(m->notify[1], &c, 1);
    }
};

DirWatcher::DirWatcher() : impl_(std::make_unique<Impl>()) {
    if (PipeFlags(impl_->wake, O_CLOEXEC | O_NONBLOCK) != 0) impl_->wake[0] = impl_->wake[1] = -1;
    if (PipeFlags(impl_->notify, O_CLOEXEC | O_NONBLOCK) != 0) impl_->notify[0] = impl_->notify[1] = -1;
}

DirWatcher::~DirWatcher() {
    Close();
    for (int f : impl_->wake)
        if (f >= 0) close(f);
    for (int f : impl_->notify)
        if (f >= 0) close(f);
}

bool DirWatcher::Open(const fs::path& dir, bool recursive, size_t bufferBytes) {
    Close();  // the old stream's queue is drained there: no late callback reaches the state set below
    Impl& m = *impl_;
    // The same budget as the other systems: about one listed name per 64 bytes of the buffer the caller would give
    // ReadDirectoryChangesW / inotify.
    m.maxPending = std::max<size_t>(64, bufferBytes / 64);
    char real[PATH_MAX + 1];
    if (!realpath(Native(dir).c_str(), real)) return false;
    struct stat st {};
    if (stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    m.root = real;
    while (m.root.size() > 1 && m.root.back() == '/') m.root.pop_back();
    m.recursive = recursive;
    m.overflow = m.gone = false;
    m.pending.clear();
    CFStringRef path = CFStringCreateWithCString(nullptr, m.root.c_str(), kCFStringEncodingUTF8);
    CFArrayRef paths = CFArrayCreate(nullptr, reinterpret_cast<const void**>(&path), 1, &kCFTypeArrayCallBacks);
    FSEventStreamContext ctx{0, &m, nullptr, nullptr, nullptr};
    m.stream = FSEventStreamCreate(nullptr, &Impl::Callback, &ctx, paths, kFSEventStreamEventIdSinceNow, 0.05,
                                   kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer |
                                       kFSEventStreamCreateFlagWatchRoot);
    CFRelease(paths);
    CFRelease(path);
    if (!m.stream) return false;
    m.queue = dispatch_queue_create("skqe.dirwatcher", DISPATCH_QUEUE_SERIAL);
    FSEventStreamSetDispatchQueue(m.stream, m.queue);
    if (!FSEventStreamStart(m.stream)) {
        Close();
        return false;
    }
    return true;
}

DirWatcher::Result DirWatcher::Wait(std::vector<std::wstring>* names) {
    names->clear();
    Impl& m = *impl_;
    for (;;) {
        // Wake first, as the inotify Wait does: a stream that keeps reporting changes must not hold off a Stop.
        if (m.wake[0] >= 0) {
            pollfd w{m.wake[0], POLLIN, 0};
            if (poll(&w, 1, 0) > 0 && (w.revents & POLLIN)) return Result::Woken;
        }
        {
            std::lock_guard<std::mutex> lock(m.mu);
            if (m.gone) return Result::Error;
            if (m.overflow) {
                m.overflow = false;
                m.pending.clear();
                return Result::Overflow;
            }
            if (!m.pending.empty()) {
                for (auto& n : m.pending) names->push_back(FromUtf8(n));
                m.pending.clear();
                return Result::Changes;
            }
        }
        if (!m.stream) return Result::Error;
        pollfd p[2] = {{m.wake[0], POLLIN, 0}, {m.notify[0], POLLIN, 0}};
        const int n = poll(p, 2, -1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return Result::Error;
        if (p[0].revents & POLLIN) return Result::Woken;  // the pipe is never drained: woken stays woken
        char drain[256];
        while (read(m.notify[0], drain, sizeof drain) > 0) {
        }
    }
}

void DirWatcher::Wake() {
    if (impl_->wake[1] >= 0) {
        const char c = 1;
        [[maybe_unused]] ssize_t r = write(impl_->wake[1], &c, 1);
    }
}

void DirWatcher::Close() {
    Impl& m = *impl_;
    if (m.stream) {
        FSEventStreamStop(m.stream);
        FSEventStreamInvalidate(m.stream);
        // Stop and Invalidate unschedule the stream but do not wait for a callback already running on the queue: a block run
        // through the (serial) queue returns only after it, so after this no callback touches Impl or writes to notify[1]
        // (the pipe is closed, and Impl freed or reused, only after this).
        if (m.queue) dispatch_sync_f(m.queue, nullptr, [](void*) {});
        FSEventStreamRelease(m.stream);
        m.stream = nullptr;
    }
    if (m.queue) {
        dispatch_release(m.queue);
        m.queue = nullptr;
    }
    // What the old stream left: its names, flags and the bytes it wrote into the event pipe.
    if (m.notify[0] >= 0) {
        char drain[256];
        while (read(m.notify[0], drain, sizeof drain) > 0) {
        }
    }
    std::lock_guard<std::mutex> lock(m.mu);
    m.pending.clear();
    m.overflow = m.gone = false;
}
#else
// ---------------------------------------------------------------- folder watching (inotify)

struct DirWatcher::Impl {
    int fd = -1;
    int wake[2] = {-1, -1};
    bool recursive = false;
    std::string root;
    std::map<int, std::string> dirs;  // watch -> folder relative to the root ("" or "a/b/")
    std::vector<char> buf;

    void Add(const std::string& rel) {
        const uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB |
                              IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;
        const int wd = inotify_add_watch(fd, (root + "/" + rel).c_str(), mask);
        if (wd < 0) return;
        dirs[wd] = rel;
        if (!recursive) return;
        if (DIR* d = opendir((root + "/" + rel).c_str())) {
            while (dirent* e = readdir(d)) {
                const std::string n = e->d_name;
                if (n == "." || n == "..") continue;
                struct stat st {};
                if (lstat((root + "/" + rel + n).c_str(), &st) == 0 && S_ISDIR(st.st_mode)) Add(rel + n + "/");
            }
            closedir(d);
        }
    }
};

DirWatcher::DirWatcher() : impl_(std::make_unique<Impl>()) {
    if (PipeFlags(impl_->wake, O_CLOEXEC | O_NONBLOCK) != 0) impl_->wake[0] = impl_->wake[1] = -1;
}

DirWatcher::~DirWatcher() {
    Close();
    for (int f : impl_->wake)
        if (f >= 0) close(f);
}

bool DirWatcher::Open(const fs::path& dir, bool recursive, size_t bufferBytes) {
    Close();
    Impl& m = *impl_;
    m.root = Native(dir);
    while (m.root.size() > 1 && m.root.back() == '/') m.root.pop_back();
    m.recursive = recursive;
    m.buf.assign(std::max<size_t>(bufferBytes, 64 * 1024), 0);
    struct stat st {};
    if (stat(m.root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    m.fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (m.fd < 0) return false;
    m.Add("");
    if (m.dirs.empty()) {
        Close();
        return false;
    }
    return true;
}

DirWatcher::Result DirWatcher::Wait(std::vector<std::wstring>* names) {
    names->clear();
    Impl& m = *impl_;
    for (;;) {
        pollfd p[2] = {{m.wake[0], POLLIN, 0}, {m.fd, POLLIN, 0}};
        const int n = poll(p, m.fd >= 0 ? 2 : 1, -1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return Result::Error;
        if (p[0].revents & POLLIN) return Result::Woken;  // the pipe is never drained: woken stays woken
        if (m.fd < 0) return Result::Error;
        const ssize_t got = read(m.fd, m.buf.data(), m.buf.size());
        if (got < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (got <= 0) return Result::Error;
        bool overflow = false, gone = false;
        for (ssize_t off = 0; off < got;) {
            const auto* e = reinterpret_cast<const inotify_event*>(m.buf.data() + off);
            off += static_cast<ssize_t>(sizeof(inotify_event) + e->len);
            if (e->mask & IN_Q_OVERFLOW) {
                overflow = true;
                continue;
            }
            auto it = m.dirs.find(e->wd);
            if (it == m.dirs.end()) continue;
            const std::string rel = it->second;
            if (e->mask & IN_IGNORED) {
                m.dirs.erase(it);
                if (rel.empty()) gone = true;
                continue;
            }
            if ((e->mask & (IN_DELETE_SELF | IN_MOVE_SELF)) && rel.empty()) {
                gone = true;
                continue;
            }
            if (e->len == 0) continue;
            std::string name = rel + e->name;
            if (m.recursive && (e->mask & IN_ISDIR) && (e->mask & (IN_CREATE | IN_MOVED_TO))) m.Add(name + "/");
            names->push_back(FromUtf8(name));
        }
        if (gone) return Result::Error;
        if (overflow) return Result::Overflow;
        if (!names->empty()) return Result::Changes;
    }
}

void DirWatcher::Wake() {
    if (impl_->wake[1] >= 0) {
        const char c = 1;
        [[maybe_unused]] ssize_t r = write(impl_->wake[1], &c, 1);
    }
}

void DirWatcher::Close() {
    if (impl_->fd >= 0) close(impl_->fd);
    impl_->fd = -1;
    impl_->dirs.clear();
}
#endif  // __APPLE__

// ---------------------------------------------------------------- registry, Steam, the game

std::wstring RegistryString(bool, const wchar_t*, const wchar_t*) { return {}; }

namespace {

// The "path" values of a libraryfolders.vdf (KeyValues text: "key" "value" pairs and nested braces).
std::vector<std::string> VdfPaths(const std::string& text) {
    std::vector<std::string> tokens;
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '"') {
            std::string t;
            for (++i; i < text.size() && text[i] != '"'; ++i) {
                if (text[i] == '\\' && i + 1 < text.size()) ++i;
                t += text[i];
            }
            ++i;
            tokens.push_back(t);
        } else if (text[i] == '{' || text[i] == '}') {
            tokens.push_back(std::string(1, text[i]));
            ++i;
        } else {
            ++i;
        }
    }
    std::vector<std::string> out;
    for (size_t k = 0; k + 1 < tokens.size(); ++k) {
        std::string key = tokens[k];
        for (auto& c : key) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (key == "path" && tokens[k + 1] != "{" && tokens[k + 1] != "}") out.push_back(tokens[k + 1]);
    }
    return out;
}

}  // namespace

std::vector<std::wstring> SteamLibraries() {
    const std::string home = ToUtf8(HomeDir());
    if (home.empty()) return {};
#ifdef __APPLE__
    // macOS: the native Steam client's folder. Skyrim Special Edition has no macOS build, so Steam for Mac does not install it there;
    // a game copied into one of its libraries (steamapps/common/Skyrim Special Edition) is still found. A copy in a CrossOver, Whisky
    // or Game Porting Toolkit bottle is not searched: give its Data folder (--data) instead.
    const char* roots[] = {"/Library/Application Support/Steam"};
#else
    const char* roots[] = {"/.steam/steam", "/.steam/root", "/.local/share/Steam", "/.var/app/com.valvesoftware.Steam/.local/share/Steam",
                           "/.var/app/com.valvesoftware.Steam/data/Steam"};
#endif
    std::vector<std::wstring> out;
    std::vector<std::string> seen;
    auto add = [&](const std::string& lib) {
        char real[PATH_MAX];
        if (!realpath(lib.c_str(), real)) return;
        struct stat st {};
        if (stat((std::string(real) + "/steamapps").c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return;
        if (std::find(seen.begin(), seen.end(), real) != seen.end()) return;
        seen.push_back(real);
        out.push_back(FromUtf8(std::string(real) + "/"));
    };
    for (const char* r : roots) {
        const std::string root = home + r;
        add(root);
        std::vector<uint8_t> bytes;
        for (const char* vdf : {"/steamapps/libraryfolders.vdf", "/config/libraryfolders.vdf"})
            if (ReadWholeFile(root + vdf, &bytes, 16u << 20))
                for (const auto& p : VdfPaths(std::string(bytes.begin(), bytes.end()))) add(p);
    }
    return out;
}

std::wstring GameWindowsFolder(const char* var) {
#ifdef __APPLE__
    // macOS has no Proton: there is no prefix of Steam's to look in (a Wine bottle's drive_c is the user's to name), so empty.
    (void)var;
    return {};
#else
    const std::string v = var;
    const char* sub = v == "LOCALAPPDATA" ? "users/steamuser/AppData/Local"
                      : v == "APPDATA"    ? "users/steamuser/AppData/Roaming"
                      : v == "PROGRAMDATA" ? "ProgramData"
                      : v == "DOCUMENTS"   ? "users/steamuser/Documents"
                                           : nullptr;
    if (!sub) return {};
    for (const auto& lib : SteamLibraries()) {
        const std::wstring dir = lib + L"steamapps/compatdata/489830/pfx/drive_c/" + FromUtf8(sub);
        if (IsDir(dir)) return dir;
    }
    return {};
#endif
}

std::wstring GameFolder() {
    for (const auto& lib : SteamLibraries()) {
        const std::wstring dir = lib + L"steamapps/common/Skyrim Special Edition";
        if (IsDir(dir)) return ResolveCase(dir).wstring();
    }
    return {};
}

bool RunGuardingMappedReads(void (*fn)(void*), void* ctx) {
    fn(ctx);
    return true;
}

// ---------------------------------------------------------------- hashing (FIPS 180-4 SHA-256)

struct Sha256::Impl {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t block[64] = {};
    size_t used = 0;
    uint64_t total = 0;

    static uint32_t Rot(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void Compress(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t{p[4 * i]} << 24) | (uint32_t{p[4 * i + 1]} << 16) | (uint32_t{p[4 * i + 2]} << 8) | p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = Rot(w[i - 15], 7) ^ Rot(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = Rot(w[i - 2], 17) ^ Rot(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t t1 = hh + (Rot(e, 6) ^ Rot(e, 11) ^ Rot(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (Rot(a, 2) ^ Rot(a, 13) ^ Rot(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
    }
};

Sha256::Sha256() : impl_(std::make_unique<Impl>()) {}
Sha256::~Sha256() = default;

void Sha256::Add(const uint8_t* p, size_t n) {
    Impl& m = *impl_;
    m.total += n;
    while (n) {
        const size_t k = std::min(n, size_t{64} - m.used);
        std::memcpy(m.block + m.used, p, k);
        m.used += k;
        p += k;
        n -= k;
        if (m.used == 64) {
            m.Compress(m.block);
            m.used = 0;
        }
    }
}

std::string Sha256::Finish() {
    Impl& m = *impl_;
    const uint64_t bits = m.total * 8;
    const uint8_t one = 0x80, zero = 0;
    Add(&one, 1);
    while (m.used != 56) Add(&zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    Add(len, 8);
    std::string out(32, '\0');
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 4; ++j) out[4 * i + j] = static_cast<char>(m.h[i] >> (24 - 8 * j));
    return out;
}

}  // namespace skqe::platform
#endif  // !_WIN32
