// skqe's own settings: a small key/value file, settings.json in
// %LOCALAPPDATA%\skqe (SKQE_SETTINGS_DIR: another folder, for tests). Shared by
// the CLI and the UIs that host the library (the dbq console, a Qt panel).
//
//   watch.mode   "auto" (sync a detected change at once) or "ask" (confirm first)
#pragma once

#include <string>

namespace skqe {

// The folder settings.json lives in (created when missing).
std::wstring SettingsDir();

// A setting's value, or "" when it is not set.
std::string GetSetting(const std::string& key);

// Sets (empty value: removes) a setting. False when the file can't be written.
bool SetSetting(const std::string& key, const std::string& value, std::string* error);

}  // namespace skqe
