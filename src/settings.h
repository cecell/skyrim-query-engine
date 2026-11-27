// skqe's own settings: a small key/value file, settings.json in
// %LOCALAPPDATA%\skqe (SKQE_SETTINGS_DIR: another folder, for tests; the
// global --settings <file> flag: another file). Shared by the CLI and the UIs
// that host the library (the dbq console, a Qt panel). `skqe settings` lists
// and changes them; `skqe help settings` documents every key.
//
//   watch.mode        "auto" (sync a detected change at once) or "ask" (confirm first)
//   output.dir        the folder builds go to when --out is not given (src/snapshot.h)
//   output.max_gb     size limit of that folder, in GB; older snapshot sets go to the Recycle Bin
//   diagnostic        on | off (default off): a stats .txt next to each database
//   build.data        the Data folder   } defaults of build-db and build-assets;
//   build.load_order  the plugins.txt   } a flag on the command line always wins
//   build.threads     worker threads    }
//   build.mo2, build.profile   the MO2 setup of build-db and build-assets
//   build.staging, build.manager   build-assets' mod sources
//   data, staging     the folders `skqe staging --set-data / --set-staging` saved
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace skqe {

// The folder settings.json lives in (created when missing). With a settings
// file override: that file's folder.
std::wstring SettingsDir();

// The settings file in use: the --settings override, else SettingsDir()\settings.json.
std::wstring SettingsFile();

// Use this file instead of the default (every reader and writer follows).
// An empty path goes back to the default. The path is made absolute.
void SetSettingsFileOverride(const std::wstring& path);

// True when a --settings override is in force.
bool SettingsFileOverridden();

// A setting's value, or "" when it is not set.
std::string GetSetting(const std::string& key);

// Sets (empty value: removes) a setting. False when the file can't be written.
bool SetSetting(const std::string& key, const std::string& value, std::string* error);

// Sets (empty value: removes) several keys in one write, keeping every other
// key. `file` empty: the settings file in use; else that file (tests).
bool SetSettings(const std::vector<std::pair<std::string, std::string>>& changes, std::string* error,
                 const std::wstring& file = std::wstring());

// Every key in the file, in file order.
std::vector<std::pair<std::string, std::string>> AllSettings();

// The keys skqe knows, with what each means (for `skqe settings` and the help).
struct SettingInfo {
    const char* key;
    const char* what;  // one line
};
const std::vector<SettingInfo>& KnownSettings();

// Whether `value` is acceptable for a known key; "" ok, else the reason. Unknown keys are accepted as they are.
std::string ValidateSetting(const std::string& key, const std::string& value);

// output.max_gb as bytes; 0 = no limit (not set, or 0).
long long OutputMaxBytes();

// Whether diagnostic mode is on in the settings (--diagnostic / --no-diagnostic decide per run in the CLI).
bool DiagnosticSetting();

}  // namespace skqe
