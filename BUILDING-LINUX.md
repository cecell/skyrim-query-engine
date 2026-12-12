# Building skqe on Linux

skqe (the library and the `skqe` command) builds on Linux with GCC 13+ or Clang. The
plugin writer `skqe-w` and its tests build on Linux too, with NIF support (the query panel and the GUI are Windows-only for now).

Tested on Ubuntu 24.04 (also under WSL 2): GCC 13.3, CMake 3.28, Ninja 1.11, on x86-64 and on ARM64 (aarch64, natively and on
GitHub's `ubuntu-24.04-arm` runner). Releases ship both:
`skqe-<version>-linux-x86_64.*` and `skqe-<version>-linux-arm64.*`. For macOS see [BUILDING-MACOS.md](BUILDING-MACOS.md).

## Packages

```sh
sudo apt install build-essential cmake ninja-build git
```

`git` is needed at configure time: CMake fetches bsa-reader, beth-asset-metadata and
mimalloc from GitHub. Clang works too (`-DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang`).

## Build and test

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build
./build/skqe_tests                       # patterns.json next to the exe
./build/skqe_tests data/patterns.json    # or the repo's
```

Under WSL, build in the Linux filesystem (`~/src/...`), not on `/mnt/c`: it is many times
faster. Game files on `/mnt/c` or `/mnt/d` read fine.

Tests that need something only Windows has (sharing modes that show a file is held open,
the Recycle Bin's size limits) print `skipped: <test>: <reason>` and do not count as failures.

## CMake options that differ from Windows

| Option | Linux default | Notes |
|---|---|---|
| `SKQE_EDIT` | `ON` | skqe-w and its tests, as on Windows. The NIF library is built too (see "NIF support" below); `-DSKQE_NIF=OFF` leaves it out. |
| `SKQE_MIMALLOC` | `AUTO` | As on Windows. |
| `SKQE_FUZZ` | — | MSVC only (refused elsewhere). |
| `SKQE_STATIC_LIBSTDCXX` | `OFF` | Links libstdc++ and libgcc in (release builds): the binary then needs only glibc. |
| `SKQE_EMBED_DATA` | `OFF` | As on Windows: the data files built in (release builds). |
| `SKQE_PG` | `AUTO` | PostgreSQL for `skqe corpus add` / `pg-schema`: on when libpq is found (`sudo apt install libpq-dev`). Off: those two commands say so, nothing else changes. Their tests run when `SKQE_TEST_PG` names a server whose role may create a database (`host=127.0.0.1 port=5432 user=me dbname=postgres`), else they are counted as skipped. |

The compiler flags are `-Wall -Wextra`; MSVC's (`/utf-8 /W4 /permissive- /EHsc`) apply only
under MSVC, and the Windows system libraries (bcrypt, shell32, ole32, advapi32) only on Windows.

## Which systems the binary runs on

A build on Ubuntu 24.04 (GCC 13, glibc 2.39), x86-64 or ARM64 alike, needs **glibc 2.38 or newer**: glibc 2.38 redirects `strtol`,
`sscanf` and friends to their C23 versions (`__isoc23_*`). With `SKQE_STATIC_LIBSTDCXX=ON` that is all it needs;
without it, also libstdc++ with `GLIBCXX_3.4.30` (GCC 12 or newer). So it runs on Ubuntu 24.04+, current Arch and
SteamOS (stable ships glibc 2.39), but not on Ubuntu 22.04 (glibc 2.35); for that, build on 22.04.

Tested: the Ubuntu 24.04 build (both ways) passes skqe_tests on Arch (glibc 2.44), and skqe builds from source
there with GCC 16 and CMake 4.5.

## What is different on Linux

All operating-system calls are in `src/platform/` (`platform.h`, with `platform_win.cpp`
and `platform_posix.cpp`). Paths stay `std::wstring` inside skqe (UTF-32 on Linux); they are
converted to UTF-8 at that boundary.

**Paths are case-insensitive, as in the game.** Skyrim's paths ignore case and use `\`. On
Linux every file skqe opens, lists or checks goes through `platform::ResolveCase`: `\` becomes
`/`, and a part of the path that does not exist as spelled is matched, ignoring case, against
its folder's entries (a per-folder index of lower-cased names, cached and rebuilt when the
folder changes). So `--data`, plugin and master names, `Strings\`, BSAs and loose assets are
found whatever their case on disk. When two entries differ only in case, the first in byte
order wins.

**Where things are:**

| | Windows | Linux |
|---|---|---|
| settings.json | `%LOCALAPPDATA%\skqe` | `$XDG_CONFIG_HOME/skqe` (`~/.config/skqe`) |
| dbq state (history, taught, build.log) | `%LOCALAPPDATA%\skqe\dbq` | `$XDG_DATA_HOME/skqe/dbq` (`~/.local/share/skqe/dbq`) |
| local databases (`skqe db build --in local`) | `%LOCALAPPDATA%\skqe\db` | `$XDG_DATA_HOME/skqe/db` |
| your own search_filters.txt | `%LOCALAPPDATA%\skqe` | `$XDG_DATA_HOME/skqe` |
| Recycle Bin (snapshot pruning) | the shell's Recycle Bin | the freedesktop.org trash (`~/.local/share/Trash`, or `.Trash-$UID` on another mount) |
| the game | the registry | `steamapps/common/Skyrim Special Edition` in a Steam library (`~/.steam/steam`, `~/.local/share/Steam`, the Flatpak Steam; libraries from `libraryfolders.vdf`) |
| plugins.txt | `%LOCALAPPDATA%\Skyrim Special Edition` | the Proton prefix: `steamapps/compatdata/489830/pfx/drive_c/users/steamuser/AppData/Local/Skyrim Special Edition` |
| My Games (Skyrim.ini) | Documents | the Proton prefix's `users/steamuser/Documents` |

`SKQE_SETTINGS_DIR`, `SKQE_DBQ_STATE` and `SKQE_DATA` work as on Windows. Explicit `--data`
and `--load-order` always work. `Skyrim.ccc` is read next to the game's exe, as on Windows.

**Not available on Linux:** the "file still being written" check of `skqe db watch` (Linux has
no sharing modes, so a deploy in progress is not seen until its files stop changing), and
the same check when pruning an interrupted build's leftovers. Folder watching uses inotify
(one watch per folder; a very large tree may need a higher `fs.inotify.max_user_watches`).

## skqe-w on Linux

- Build as above; the tests are `./build/skqeedit_tests build` (the argument is the folder holding the data files). The exe reads
  `field_order.csv`, `catalog_open.csv`, `validation_rules.csv`, `persistence_reasons.csv` and `patterns.json` next to itself.
- The journal is in `$XDG_DATA_HOME/skqe-w/journal` (else `~/.local/share/skqe-w/journal`); `SKQE_W_JOURNAL` or `--journal` name another. A journal kept
  under the old name (`.../skqeedit/journal`) is used as it is while there is no new folder.
- Paths skqe-w writes into plugins, plans, manifests and map documents use Skyrim's backslashes on every system; the paths it shows on the console are the system's own.
- `eslify` runs `pex` (not `pex.exe`) for compiled scripts: put the Linux build of pex next to skqe-w or on PATH, or give `--pex`, or run with `--no-scripts`.
- Tests that need Windows-only things (a file held open without delete sharing, junctions, drive letters, batch files) print `(skipped: ...)`.
- Build with `-DCMAKE_CXX_FLAGS=-Wformat` as CI does: on Linux a `%ls` given a narrow string silently ends the output.

## NIF support (Rust)

skqe-w reads and edits meshes through nif-ffi, a Rust static library from the public repository
[cecell/nif-rs](https://github.com/cecell/nif-rs) (crate `crates/nif-ffi`), pinned by one commit in `CMakeLists.txt`
(`SKQE_NIF_FFI_COMMIT`, tag v1.5.0). The same CMake code builds it on Windows (x86_64-pc-windows-msvc, static CRT), Linux
(x86_64-unknown-linux-gnu, or aarch64-unknown-linux-gnu on ARM64, picked from `CMAKE_SYSTEM_PROCESSOR`; no crt-static) and macOS
(aarch64-apple-darwin).

1. Install Rust with rustup (`curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal`). The checkout's
   `rust-toolchain.toml` pins 1.92.0, which rustup installs by itself on the first cargo run there.
2. Clone the library at the pinned commit. The default place CMake looks is `$HOME/build/nif-rs-<first 7 characters of the commit>`
   (Windows: `C:/projects/nif-rs-<short>`); `-DSKQE_NIF_FFI_DIR=<folder>` names another:
   ```sh
   git clone https://github.com/cecell/nif-rs "$HOME/build/nif-rs-3581248"
   git -C "$HOME/build/nif-rs-3581248" checkout 3581248c7fb994d00cfff0f1453f3a6db9336c4d
   ```
3. Configure as above. `-DSKQE_NIF=AUTO` (the default) builds NIF when the checkout (at exactly the pinned commit, no changed file) and
   cargo work, and otherwise warns and builds without it; `-DSKQE_NIF=ON` makes any problem stop the configure and makes the NIF tests
   fail instead of skip; `-DSKQE_NIF=OFF` leaves it out.

CMake runs `cargo fetch --locked` once (the only step that uses the network; nothing when the crates are already in cargo's cache), then
builds with `cargo build --release --locked --offline`. The native libraries a Rust static library needs are listed in CMake
(`SKQE_NIF_NATIVE_LIBS`): on Linux `gcc_s util rt pthread m dl` (and libc; the same on x86-64 and ARM64), what
`cargo rustc -p nif-ffi --release -- --print native-static-libs` prints; on Windows `kernel32 ntdll userenv ws2_32 dbghelp`.
`skqe-w --version` says `nif-ffi 1.5.0 (<commit>)` when it is built in.
