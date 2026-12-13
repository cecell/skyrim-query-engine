# Skyrim Query Engine (`skqe`)

Reads Skyrim SE plugins (`.esm`, `.esp`, `.esl`) and gives you any field of any record as JSON or
CSV, or a whole load order and every asset file as SQLite databases. It's a command-line tool for
people and for AI assistants, so nobody has to parse plugin bytes by hand.

It only reads: `skqe` never changes a plugin. It decodes every subrecord with a catalog of 2,010
patterns across 134 record types, and it handles compressed records, master-relative FormIDs,
localized strings (loose or in BSAs) and fields whose layout depends on context. Its companion,
`skqe-w`, writes plugins.

**The documentation is on the [wiki](https://github.com/cecell/skyrim-query-engine/wiki).** Start with
[I want to ...](https://github.com/cecell/skyrim-query-engine/wiki/I-Want-To) (one line per task) or the
[Command Index](https://github.com/cecell/skyrim-query-engine/wiki/Command-Index).

## Download

Get it from [Nexus Mods](https://www.nexusmods.com/skyrimspecialedition/mods/198184) or the
[releases page](https://github.com/cecell/skyrim-query-engine/releases). Its data files are built in, so it
needs nothing else.

- **Windows** (64-bit Windows 10 or 11): unzip `skqe-<version>.zip` anywhere. `skqe.exe` runs in a
  terminal: double-clicking it only flashes a window, so open PowerShell or Command Prompt in its folder.
  [Installation](https://github.com/cecell/skyrim-query-engine/wiki/Installation)
- **Linux** (64-bit, glibc 2.38 or newer: Ubuntu 24.04 and later, current SteamOS and Arch): unpack
  `skqe-<version>-linux-x86_64.zip` (Nexus and GitHub) or `.tar.gz` (GitHub) and run `./skqe`; on ARM64 (aarch64) take
  `skqe-<version>-linux-arm64.zip` / `.tar.gz`. Paths, where it finds the game under Proton, and
  what's different: [Linux](https://github.com/cecell/skyrim-query-engine/wiki/Linux).
- **macOS** (Apple silicon, macOS 14 or newer): unpack `skqe-<version>-macos-arm64.zip` (Nexus and GitHub) or `.tar.gz`
  (GitHub) and run `./skqe` in Terminal. The programs are not signed: allow them once with
  `xattr -dr com.apple.quarantine skqe-<version>-macos-arm64` or System Settings > Privacy & Security > Open Anyway.
  The game isn't found by itself there (no Proton): give `--data` and `--load-order`. See [BUILDING-MACOS.md](BUILDING-MACOS.md).

Every download holds both programs: `skqe` (reads) and `skqe-w` (writes), with the data files `skqe-w` reads next to it.

## Quick start

Run `skqe help` for an overview and `skqe help <command>` for any command. Then:

```
skqe info Skyrim.esm
skqe fields Skyrim.esm WEAP
skqe export Skyrim.esm --type WEAP --fields EDID,FULL,DATA.damage --csv
```

```
form,type,in,EDID,FULL,DATA.damage
Skyrim.esm:012EB7,WEAP,,IronSword,Iron Sword,7
```

Point it at a plugin in your `Data` folder. Plugins and their strings need to be in the same folder
structure the game uses, so that localized text can be found. More in
[Quick Start](https://github.com/cecell/skyrim-query-engine/wiki/Quick-Start).

## What it does

| Command | What it does |
|---|---|
| [`skqe info`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-info), [`fields`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-fields), [`export`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-export) | A plugin's header, its record types' fields, and chosen fields of chosen forms as JSON or CSV. Across a load order, `export` gives every copy with the winner and what conflicts. |
| [`skqe diff`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-diff) | What differs between copies of a plugin. |
| [`skqe build-db`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-build-db), [`db`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-db) | A whole load order as one SQLite database: every override, the winners, one table per record type, and every reference between forms. Kept up to date with `db sync` and `db watch`. |
| [`skqe build-assets`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-build-assets), [`search`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-search) | Every asset file in Data, the mod manager's staging folder and every BSA, with the copy the game loads. |
| [`skqe dbq`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-dbq) | Questions in plain English, answered from those databases with tested SQL. |
| [`skqe corpus`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-corpus) | A whole mod collection: which mods touch a cell or a form. |
| [`skqe dump-strings`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-dump-strings) | A plugin's text, to translate or normalize. |
| [`skqe invalid-refs`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-invalid-refs), [`bash-tags`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-bash-tags) | References to forms that don't exist; Wrye Bash tags as a CSV. |
| [`skqe staging`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-staging), [`settings`](https://github.com/cecell/skyrim-query-engine/wiki/Snapshots-and-Settings) | Where Vortex or MO2 keeps the mods; skqe's own settings. |
| [`skqe-w`](https://github.com/cecell/skyrim-query-engine/wiki/skqe-w-Overview) | Writes plugins: change values, add or clean masters, copy records, clean ITMs, compact to ESL, check a plugin for errors. Unedited bytes are copied as they are, and it never writes into your Data folder. |

## How far to trust it

The decoder was checked value for value against an xEdit dump of the 80 Bethesda plugins: 1,251,209
records and 5,763,688 values, with 0 mismatches. That shows it agrees with xEdit, not that it's right.
Further research has since found errors in both, and those corrections are being applied to the catalog
in batches. Damaged and hostile files are refused or kept raw, never trusted. Details:
[Limits and Trust](https://github.com/cecell/skyrim-query-engine/wiki/Limits-and-Trust).

## Building

- **Windows:** Visual Studio 2026 with the MSVC 14.44 toolset, CMake and Ninja. Run `build.cmd`. The output is
  `build\skqe.exe` and `build\skqe-w.exe`, with their data files next to them.
- **Linux** (x86-64 or ARM64): GCC 13 or newer, CMake and Ninja. See [BUILDING-LINUX.md](BUILDING-LINUX.md).
- **macOS** (Apple silicon): Apple clang (Command Line Tools), CMake and Ninja. See [BUILDING-MACOS.md](BUILDING-MACOS.md).

The first configure downloads bsa-reader, beth-asset-metadata and mimalloc from GitHub, pinned to commits in
`CMakeLists.txt`. Build options, the optional NIF support, tests, fuzzing, the source layout and how to make a
release are on [Building from Source](https://github.com/cecell/skyrim-query-engine/wiki/Building-from-Source).
The pattern catalog's format is on [Pattern Catalog](https://github.com/cecell/skyrim-query-engine/wiki/Pattern-Catalog).

## Credits

`skqe` wouldn't exist in this form without these:

- **xEdit**, by ElminsterAU with Hlp, Zilav and Sharlikran: `skqe` uses its names, condition function
  table and comparison rules, and was checked against its output. MPL 2.0.
- **puff**, by Mark Adler: the inflate code is altered from it.
- **SQLite**, by D. Richard Hipp and the SQLite developers: public domain.
- **zlib**, by Jean-loup Gailly and Mark Adler: `skqe-w`'s compression.
- **mimalloc**, by Microsoft Corporation and Daan Leijen: the allocator of `skqe.exe` and `skqe-w.exe`. MIT.

[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) has the full notices and says which files each one
covers. The Elder Scrolls and Skyrim are trademarks of ZeniMax Media Inc. or its affiliates; this
project isn't affiliated with or endorsed by Bethesda Softworks or ZeniMax Media.

## Licence

GNU General Public License v3.0: see [`LICENSE`](LICENSE). Parts that came from other projects keep
their own terms, listed in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

---

<div align="center">

### xQE & WHAM project family

Tools for reading, editing and managing Skyrim mods. They share their readers and work well together.

</div>

<table align="center">
<tr>
<th>🧰 Apps</th>
<th>📦 Packages</th>
<th>🎮 Mods</th>
</tr>
<tr valign="top">
<td>

**[skyrim-query-engine](https://github.com/cecell/skyrim-query-engine)** (skqe)<br>
<sub>Read any field of any plugin; load orders and assets as SQLite</sub>

**[xqe-fomod-tool](https://github.com/cecell/xqe-fomod-tool)**<br>
<sub>FOMOD installer management</sub>

**[skqe-papyrus-decompiler](https://github.com/cecell/skqe-papyrus-decompiler)**<br>
<sub>Papyrus script decompiler</sub>

**[wham-nexus-api-tool](https://github.com/cecell/wham-nexus-api-tool)**<br>
<sub>Nexus Mods from the command line</sub>

**[wham-asset-manager](https://github.com/cecell/wham-asset-manager)**<br>
<sub>Game assets in Windows Explorer</sub>

</td>
<td>

**[beth-asset-metadata](https://github.com/cecell/beth-asset-metadata)**<br>
<sub>Header facts from DDS, TGA, NIF and audio files</sub>

**[bsa-reader](https://github.com/cecell/bsa-reader)**<br>
<sub>Reads v103/104/105 BSA archives</sub>

</td>
<td>

**[skyrim-which-plugin](https://github.com/cecell/skyrim-which-plugin)**<br>
<sub>The <code>wp</code> console command: which plugin a form comes from</sub>

</td>
</tr>
</table>
