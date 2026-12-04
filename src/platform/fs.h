// std::filesystem with skqe's path rules: on Linux every path goes through platform::ResolveCase first ('\' becomes
// '/', and an existing name matches whatever its case), so a path built Windows-style (as Skyrim's are) finds its
// file. On Windows each call is the std::filesystem one, unchanged.
#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "platform/platform.h"

namespace skqe::pfs {

namespace sfs = std::filesystem;
using path = sfs::path;
using copy_options = sfs::copy_options;

inline path P(const path& p) { return skqe::platform::ResolveCase(p); }

inline bool exists(const path& p) { return sfs::exists(P(p)); }
inline bool exists(const path& p, std::error_code& ec) { return sfs::exists(P(p), ec); }
inline bool is_directory(const path& p) { return sfs::is_directory(P(p)); }
inline bool is_directory(const path& p, std::error_code& ec) { return sfs::is_directory(P(p), ec); }
inline bool create_directories(const path& p) { return sfs::create_directories(P(p)); }
inline bool create_directories(const path& p, std::error_code& ec) { return sfs::create_directories(P(p), ec); }
inline uintmax_t remove_all(const path& p) { return sfs::remove_all(P(p)); }
inline uintmax_t remove_all(const path& p, std::error_code& ec) { return sfs::remove_all(P(p), ec); }
inline bool remove(const path& p) { return sfs::remove(P(p)); }
inline bool remove(const path& p, std::error_code& ec) { return sfs::remove(P(p), ec); }
inline uintmax_t file_size(const path& p) { return sfs::file_size(P(p)); }
inline uintmax_t file_size(const path& p, std::error_code& ec) { return sfs::file_size(P(p), ec); }
inline bool copy_file(const path& a, const path& b) { return sfs::copy_file(P(a), P(b)); }
inline bool copy_file(const path& a, const path& b, std::error_code& ec) { return sfs::copy_file(P(a), P(b), ec); }
inline bool copy_file(const path& a, const path& b, copy_options o) { return sfs::copy_file(P(a), P(b), o); }
inline bool copy_file(const path& a, const path& b, copy_options o, std::error_code& ec) {
    return sfs::copy_file(P(a), P(b), o, ec);
}
inline void rename(const path& a, const path& b) { sfs::rename(P(a), P(b)); }
inline void rename(const path& a, const path& b, std::error_code& ec) { sfs::rename(P(a), P(b), ec); }
inline sfs::file_time_type last_write_time(const path& p) { return sfs::last_write_time(P(p)); }
inline sfs::file_time_type last_write_time(const path& p, std::error_code& ec) { return sfs::last_write_time(P(p), ec); }
inline void last_write_time(const path& p, sfs::file_time_type t) { sfs::last_write_time(P(p), t); }
inline void last_write_time(const path& p, sfs::file_time_type t, std::error_code& ec) { sfs::last_write_time(P(p), t, ec); }
inline path temp_directory_path() { return sfs::temp_directory_path(); }
inline path temp_directory_path(std::error_code& ec) { return sfs::temp_directory_path(ec); }

inline sfs::path absolute(const path& p) { return sfs::absolute(P(p)); }
inline sfs::path absolute(const path& p, std::error_code& ec) { return sfs::absolute(P(p), ec); }
inline sfs::path weakly_canonical(const path& p) { return sfs::weakly_canonical(P(p)); }
inline sfs::path weakly_canonical(const path& p, std::error_code& ec) { return sfs::weakly_canonical(P(p), ec); }
inline bool is_regular_file(const path& p) { return sfs::is_regular_file(P(p)); }
inline bool is_regular_file(const path& p, std::error_code& ec) { return sfs::is_regular_file(P(p), ec); }
inline bool create_directory(const path& p) { return sfs::create_directory(P(p)); }
inline bool create_directory(const path& p, std::error_code& ec) { return sfs::create_directory(P(p), ec); }

}  // namespace skqe::pfs
