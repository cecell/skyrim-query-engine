# Building skqe on macOS

skqe (the library and the `skqe` command) and the plugin writer `skqe-w` build on macOS with Apple clang, with NIF
support, from the same CMake files as Windows and Linux (the query panel and the GUI are Windows-only).

Tested on Apple silicon with macOS 27.2, Apple clang 21 (Command Line Tools), CMake 4.5 and Ninja from
Homebrew, Rust 1.92.0 from rustup. CI builds on GitHub's `macos-15` runner (Apple silicon). Releases are **Apple silicon
only** (arm64) and run on **macOS 14 (Sonoma) or newer**; an Intel Mac is not built for (see "Intel Macs" below).

## Tools

```sh
xcode-select --install          # Apple clang, git, make (the Command Line Tools; a full Xcode works too)
brew install cmake ninja        # https://brew.sh
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal   # only for NIF support
```

No library from Homebrew is needed: every dependency is vendored or fetched by CMake (`git` is needed at configure
time for bsa-reader, beth-asset-metadata, mimalloc and skqe-papyrus-tools). The system's own libraries are linked:
CoreServices (folder watching through FSEvents), Foundation and libobjc (the Trash), and libiconv.

## Build and test

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="-Wformat -Werror=format"
cmake --build build
./build/skqe_tests data/patterns.json
./build/skqeedit_tests build             # the argument is the folder holding the data files
```

A release build adds `-DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 -DSKQE_EMBED_DATA=ON -DSKQE_PG=OFF` (without a deployment
target Apple clang builds for the system it runs on, so the binary would refuse to start on an older macOS).

Tests that need something only Windows has (sharing modes that show a file is held open, junctions, drive letters, batch
files, the Recycle Bin's size limits) print `(skipped: ...)` and do not count as failures, as on Linux.

## CMake options that differ from Windows

As on Linux (see [BUILDING-LINUX.md](BUILDING-LINUX.md)), except:

| Option | macOS default | Notes |
|---|---|---|
| `SKQE_EDIT` | `ON` | skqe-w and its tests. |
| `SKQE_STATIC_LIBSTDCXX` | `OFF` | Not needed: libc++ is part of macOS. |
| `SKQE_PG` | `AUTO` | On when libpq is found (`brew install libpq`, then `-DCMAKE_PREFIX_PATH=$(brew --prefix libpq)`); releases build without it. |
| `CMAKE_OSX_DEPLOYMENT_TARGET` | the running system | Releases use `14.0`. |

## NIF support (Rust)

As on Linux (BUILDING-LINUX.md, "NIF support"): clone [cecell/nif-rs](https://github.com/cecell/nif-rs) at the commit pinned in
`CMakeLists.txt` (`SKQE_NIF_FFI_COMMIT`) into `$HOME/build/nif-rs-<first 7 characters of the commit>` (or name the folder with
`-DSKQE_NIF_FFI_DIR=`), and configure with `-DSKQE_NIF=ON`. On Apple silicon the crate is built for `aarch64-apple-darwin`.
`cargo rustc -p nif-ffi --release -- --print native-static-libs` prints `-lSystem -lc -lm` there, all part of libSystem,
which every program links already, so `SKQE_NIF_NATIVE_LIBS` is empty on macOS (no framework is needed).
`skqe-w --version` says `nif-ffi 1.5.0 (<commit>)` when it is built in.

## Installing a release (unsigned)

The release zip `skqe-<version>-macos-arm64.zip` (Nexus and GitHub; also a `.tar.gz` on GitHub) holds `skqe`, `skqe-w` and
the data files skqe-w reads next to itself. The programs are **not signed or notarized**, so macOS's Gatekeeper stops them
the first time ("cannot be opened because Apple cannot check it for malicious software"). Either:

- in Terminal, take the quarantine mark off the unpacked folder once:
  `xattr -dr com.apple.quarantine skqe-<version>-macos-arm64`
- or run `./skqe` once, then **System Settings > Privacy & Security**, scroll to the message about `skqe` and click
  **Open Anyway** (once for `skqe`, once for `skqe-w`).

The same applies to the `.tar.gz` (whether `tar` passes the download's quarantine mark on to the files depends on how it is
unpacked; the `xattr` line above works either way).

## What is different on macOS

All operating-system calls are in `src/platform/` (`platform.h`, `platform_win.cpp` and `platform_posix.cpp`, which holds
the Linux and the macOS code, with `__APPLE__` sections where they differ). Paths stay `std::wstring` inside skqe (UTF-32
on macOS); they are converted to UTF-8 at that boundary.

**Case of names.** Skyrim's paths ignore case; macOS's APFS volumes do too by default (they keep the case a name was made
with but find it however it is spelled), unlike Linux. skqe asks each volume (`platform::NamesIgnoreCase`, `pathconf`'s
`_PC_CASE_SENSITIVE`): on a default volume a name opens as given and its stored spelling comes from the volume
(`getattrlist`), so messages, manifests and master lists show `Test_english.STRINGS` and `SKSE\Plugins`, not the spelling
asked for; on a case-sensitive APFS volume the Linux lookup (`platform::ResolveCase`) does the work, as on Linux. A rename that
changes only the case of a name is done as a rename (as on Windows), not refused as "exists".

**Links on the way.** macOS's temporary folders and `/tmp` are links into `/private`; paths are compared after links are
resolved (as Linux does), so a file named through `/var/...` and through `/private/var/...` is one file (the journal's
`--plugin ./x.esp`, the output guards).

**Where things are:**

| | Windows | macOS |
|---|---|---|
| settings.json | `%LOCALAPPDATA%\skqe` | `~/Library/Application Support/skqe` (`$XDG_CONFIG_HOME/skqe` when that is set) |
| dbq state (history, taught, build.log) | `%LOCALAPPDATA%\skqe\dbq` | `~/Library/Application Support/skqe/dbq` (`$XDG_DATA_HOME/skqe/dbq` when set) |
| local databases (`skqe db build --in local`) | `%LOCALAPPDATA%\skqe\db` | `~/Library/Application Support/skqe/db` |
| your own search_filters.txt | `%LOCALAPPDATA%\skqe` | `~/Library/Application Support/skqe` |
| skqe-w's journal | `%LOCALAPPDATA%\skqe-w\journal` | `~/Library/Application Support/skqe-w/journal` (`$XDG_DATA_HOME/skqe-w/journal` when set) |
| Recycle Bin (snapshot pruning) | the shell's Recycle Bin | the Finder's Trash (NSFileManager; "Put Back" works) |
| the game | the registry | not found by itself: give `--data` (see below) |
| plugins.txt, My Games | `%LOCALAPPDATA%`, Documents | not found by itself: give `--load-order` |

`SKQE_SETTINGS_DIR`, `SKQE_DBQ_STATE`, `SKQE_DATA`, `SKQE_W_JOURNAL`, `--data`, `--load-order` and `--journal` work as on
Windows. An `XDG_DATA_HOME` / `XDG_CONFIG_HOME` that is set to an absolute path is followed on macOS too (people who set them
want them used); otherwise macOS's own place for an application's files, `~/Library/Application Support`, is used.

**The game.** Skyrim Special Edition has no macOS version, and macOS has no Proton: it runs (if at all) in a Wine bottle
(CrossOver, Whisky, Apple's Game Porting Toolkit), each with its own `drive_c`. skqe does not search bottles. Its game-folder
helpers return:

- the game folder: `steamapps/common/Skyrim Special Edition` in a native Steam for Mac library
  (`~/Library/Application Support/Steam` and the libraries its `libraryfolders.vdf` names), which normally holds no Skyrim:
  empty, so give `--data <bottle>/drive_c/.../Skyrim Special Edition/Data` (or a copy of a Data folder);
- the Windows per-user folders inside the game's prefix (where plugins.txt and My Games are on Linux): always empty, so give
  `--load-order <bottle>/drive_c/users/<user>/AppData/Local/Skyrim Special Edition/plugins.txt`.

**Not available on macOS:** the "file still being written" check of `skqe db watch` (no sharing modes, as on Linux). Folder
watching uses FSEvents (one stream for the whole tree; no watch limit to raise; a burst of more changed names than the watch
buffer allows (256 KB / 64: about 4,000) is reported as an overflow and the folder is looked at again, as on the other systems). A
flush to disk (journal, saves) is `fcntl(F_FULLFSYNC)`, which reaches the medium as Windows' `FlushFileBuffers` does; plain
`fsync` only where a file system refuses it. `eslify` runs `pex` (not `pex.exe`): put a
macOS build of pex next to skqe-w or on PATH, give `--pex`, or run with `--no-scripts`.

## Intel Macs

Not built: the release is arm64 only. A source build on an Intel Mac should work (CMake picks the `x86_64-apple-darwin`
Rust target there), but it is not tested. A universal binary would need both Rust targets and a `lipo` of the two nif-ffi
libraries; it is not done.
