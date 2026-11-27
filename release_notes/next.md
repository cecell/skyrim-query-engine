Draft for the next release (version number not set yet). Field types corrected across the catalog, new value types and an optional display form, and many skqeedit changes. Rebuild your databases.

## Upgrading

**Rebuild your databases (schema 17, dml 9)** with build-db. Many decoded values change (see below), tables and columns were added, split or retyped, and `skqeedit rebuild` refuses a database built by another version, naming both versions. `db add` refuses an older database until it is rebuilt. Queries that name changed columns (listed below) need the new names.

## New

- **Packed values:** fields that keep several small values in the bits of one integer are now shown as those values, each with its own name and column: moon phases and flags of CLMT.TNAM, IMAD.DNAM depth-of-field mode, QUST.ALCA alias and create flag, REFR.XRMR room counts, RELA.DATA rank and secret flag, SNDR.LNAM rumble, SCEN.INAM action index, PROJ.DATA flags and type, NAVM.NVNM triangles. Bits no name covers are shown as `_unnamed_bits` when set, so nothing is hidden.
- **Fields read by their place:** a subrecord whose meaning depends on what comes before it is read the way the game reads it: SCEN.SNAM (start phase or timer), LENS.DNAM, AVIF.CNAM (skill category or perk tree node), QUST.FNAM (objective or alias flags), PACK.PNAM, the action blocks of XWCU, NVMI islands.
- **New value types:** 4-byte booleans (MATO.DATA) and 64-bit numbers (TES4.DATA, a master's file size). A 64-bit number is written as decimal text, in the database as 20 digits with leading zeros, so it sorts and compares as a number: compare with `printf('%020d', n)`.
- **Display form:** `skqe export --display` shows some values the way the Creation Kit shows them, scaled or inverted (fields of IMGS, LIGH, REVB, SMQN, RGDL, WEAP, WTHR, REFR.XPRM, WRLD.MHDT heights). Stored values are unchanged without it. In a database, `st_columns.disp_transform` says how a column's value is shown.
- **Texture hashes by form version:** MODT and the other model texture lists are read the way their form version stores them, so older plugins no longer show a misread count.

## Changed

- **build-assets and db sync skip Vortex bookkeeping:** `vortex.deployment.json`, `vortex.deployment.<type>.json`, their `.json.<random>.tmp` leftovers and the `__folder_managed_by_vortex` folder markers (any depth, any root) are not game files and are no longer indexed. The build prints and logs how many it skipped and their size; `db sync` removes them from an older database.
- **Field types corrected:** many fields now have their right size and signedness (for example enums that are signed 32-bit, values that read as large numbers before and now read as -1), padding is shown as bytes, repeating fields are child tables, and value and flag lists have better names and cover more fields. Decoded values change accordingly.
- **Booleans keep their number:** a boolean byte that holds something other than 0 or 1 now shows that number instead of `true`, so two copies that differ there no longer compare equal.
- **VMAD names:** script and property status and property types use the names the Creation Kit shows (`Added locally`, `Inherited from parent`, `Object[]` ...). skqeedit still accepts the old names as input.
- **COED in leveled lists, containers and NPCs:** the value after the owner is a Global's FormID when the owner is an NPC, else a faction rank. build-db adds a reference row for a Global (none for 0 or -1), and skqeedit rewrites it as a FormID when it renumbers, copies or changes masters.
- **Text from another string table:** a field whose text is only in another of the plugin's string tables reads again.
- **build-db:** no longer crashes when an inactive master has masters of its own.

## skqeedit

- **New subrecords where the Creation Kit writes them:** add-sub places a field at its place in the record, alias fields stay inside their alias, a new alias or perk entry goes after the last one, and an item's followers go with it. `remove-sub` takes a group of subrecords that belong together as a whole.
- **Leveled lists stay sorted by level**, each entry with its COED; a COED names the entry it belongs to with `entry`, or `after` with `occurrence`.
- **Fields the Creation Kit reads but never writes** (INFO QSTI, NPC_ ENAM / HEAD, RACE INAM / JNAM / XNAM) are refused unless `force` is given, with a warning.
- **New object IDs:** a new record never takes an ID that a broken reference in the plugin names (a COED Global included); a light plugin with header 1.71 and a master gives out its lowest free ID.
- **Navmesh integrity:** `check` has 30 new rules (C-NAVM-018 to 049): clockwise triangles, links that do not point back, shared edges that are not linked, every portal check, the navmesh info map against its navmeshes, doors that name a triangle with no door link, navmeshes lying over one another, and open edges, vertices and folded triangles by position. `navmesh-world` runs them over a load order; `navmesh-report` writes tables for many plugins (connections between cells that do not touch, empty navmeshes, navmeshes in several pieces, navmeshes and islands lying on one another).
- **new-plugin:** makes a new, empty plugin with the Creation Kit's header. **convert-text-utf8:** new text is always written as UTF-8, and existing text can be converted, each language with its own code page.
- **check:** new findings for alias and perk entry fields outside their item (`MEMBER_OUTSIDE_ITEM`) and items that never close (`ITEM_NOT_CLOSED`); a COED Global no record holds is reported as a broken reference, and the next object ID must pass it, as `refresh-header` does.
- Path options with a trailing separator work; a run with `--no-map-doc` says what it leaves out.
- **Operation journal and `skqeedit log`:** every op that changes a saved plugin is written to a journal (one JSON Lines file a month in `%LOCALAPPDATA%\skqeedit\journal`; `--journal <folder>`, `SKQEEDIT_JOURNAL`, `--no-journal`): the op as given, the files with SHA-256, and an entry for every value, subrecord and record that changed, found by comparing the bytes before and after, so a change an op made without saying so (a count kept in sync, a cleared reference, ONAM, header counts) is there too, tagged `ripple`; what the op named is `asked`. `skqeedit log` filters it (`--last`, `--since`, `--until`, `--form`, `--edid`, `--plugin`, `--type`, `--op`, `--field`, `--cause`, `--op-id`, `--batch`), prints text, `--json` or `--csv`, and `--rollback-plan` writes an `apply` ops file that puts the before bytes back. Dry runs, refused ops and refused saves write nothing; a journal that cannot be written is a warning, never a failed save.
