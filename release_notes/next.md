Draft for the next release (version number not set yet).

## Building

- **`SKQE_EMBED_DATA_FILES`:** with `SKQE_EMBED_DATA=ON`, the data files to build in (names under `data/`, default all nine). A project linking the skqe library can build in only what it reads, e.g. `patterns.json`; a file not built in is read from `SKQE_DATA` or next to the exe as before. An unknown name stops the configure.

## skqeedit

- **Counted lists never outgrow their count:** no op (add-sub, add-item, set raw, add-record, ...) leaves a list longer than its count field can say (LVLO over 255 under the 1-byte LLCT, IDLA under IDLC, DSTD under DEST.count, XLRM under XRMR, MGEF ESCE over 32767 under the signed 16-bit counter_effect_count), forced or not: `count_overflow`, naming the record, list, count, its width and the length. New rule `R-SHARED-002` in `check` reports a plugin that already has such a list (an edit that does not lengthen it carries it; while the list is over the limit it may only shrink, and any add that lengthens it, a duplicate or copy of it included, is refused, forced or not).
- **Warning on an over-long list:** every op that leaves a record holding a list longer than its count can say (a leveled list over 255 entries, ...) warns once for that record, naming the form, the list, its length, the limit and what the game does (for LVLO the count byte wraps and entries are lost; the Creation Kit keeps only the last ones), whatever the op changed; `apply` also warns about such records it did not change, for the plugin as it is. A shrink that is still over warns, one that reaches the limit does not.
- **Over-long lists, details:** a list whose count holder is missing (DSTD with no DEST, XLRM with no XRMR) keeps its limit; a forced change or removal of the count of an over-long list is refused at the save; the refusal for a list with two LLCT / IDLC names the second count and says to remove it (`remove-sub` of it with force); `apply` says an over-long list once per record for the whole run and puts the records it did not change under `plugin_warnings` in its result, scanning only the record types the rule names.
