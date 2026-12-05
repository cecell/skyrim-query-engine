Draft for the next release (version number not set yet).

## Building

- **`SKQE_EMBED_DATA_FILES`:** with `SKQE_EMBED_DATA=ON`, the data files to build in (names under `data/`, default all nine). A project linking the skqe library can build in only what it reads, e.g. `patterns.json`; a file not built in is read from `SKQE_DATA` or next to the exe as before. An unknown name stops the configure.

## skqeedit

- **Counted lists never outgrow their count:** no op (add-sub, add-item, set raw, add-record, ...) leaves a list longer than its count field can say (LVLO over 255 under the 1-byte LLCT, IDLA under IDLC, DSTD under DEST.count, XLRM under XRMR, MGEF ESCE over 32767 under the signed 16-bit counter_effect_count), forced or not: `count_overflow`, naming the record, list, count, its width and the length. New rule `R-SHARED-002` in `check` reports a plugin that already has such a list (an edit that does not lengthen it carries it; while the list is over the limit it may only shrink, and any add that lengthens it, a duplicate or copy of it included, is refused, forced or not).
- **Warning on an over-long list:** every op that leaves a record holding a list longer than its count can say (a leveled list over 255 entries, ...) warns once for that record, naming the form, the list, its length, the limit and what the game does (for LVLO the count byte wraps and entries are lost; the Creation Kit keeps only the last ones), whatever the op changed; `apply` also warns about such records it did not change, for the plugin as it is. A shrink that is still over warns, one that reaches the limit does not.
- **Over-long lists, details:** a list whose count holder is missing (DSTD with no DEST, XLRM with no XRMR) keeps its limit; a forced change or removal of the count of an over-long list is refused at the save; the refusal for a list with two LLCT / IDLC names the second count and says to remove it (`remove-sub` of it with force); `apply` says an over-long list once per record for the whole run and puts the records it did not change under `plugin_warnings` in its result, scanning only the record types the rule names.
- **Over-long lists, later fixes:** an over-long MGEF ESCE list with a true count can be shortened after a FormID change or as a copy; a forced count passes the save only when the record held it before the op (not after a FormID swap or `copy-as-override --replace`); `apply` keeps the last warning of a record and none when it ends at or under the limit; `plugin_warnings` is described in SKQEEDIT_REFERENCE.md.

- **ECZN max level:** a `set` (or any op) that writes a max level on an ECZN below form version 39, where the game reads it as 0, raises that record to form version 44 (warning, ripple, journaled); nothing else changes.

- **ECZN max level:** a `set` (or any op) that writes a max level on an ECZN below form version 39, where the game reads it as 0, raises that record to form version 44, or 43 in an older-format (HEDR 0.94) plugin (warning, ripple, journaled); nothing else changes.

- **ECZN max level:** a `set` (or any op) that writes a max level on an ECZN below form version 39, where the game reads it as 0, raises that record to form version 44, or 43 in an HEDR 0.94 plugin (the only format upgrade-le takes; warning, ripple, journaled); nothing else changes.
- **check B-ECZN-004:** a new warning for an ECZN below form version 39 that holds a max level (the game reads it as 0; an op that writes the level raises the record, see above).
- **finalize-navmesh and a parent's finding:** a persistent cell (or other parent) a door's copy brings along now counts the finding it holds in the mod's copy as the input's own, like the door's: the save accepts it, with a "carries findings" warning, instead of refusing it.
- **restore:** a rollback plan that changes a record and removes or re-heads another child of the same group no longer reads freed memory (a read only; the file it wrote was right).
- **finalize-navmesh and crash findings:** a door the op writes from a mod that is not a master of the output, and a door of an added master that has the object ID of one of the plugin's own records, are no longer refused for the mod's own finding; the op says it carries the finding.
