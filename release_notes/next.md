Draft for the next release (version number not set yet).

## Building

- **`SKQE_EMBED_DATA_FILES`:** with `SKQE_EMBED_DATA=ON`, the data files to build in (names under `data/`, default all nine). A project linking the skqe library can build in only what it reads, e.g. `patterns.json`; a file not built in is read from `SKQE_DATA` or next to the exe as before. An unknown name stops the configure.

## skqeedit

- **Counted lists never outgrow their count:** no op (add-sub, add-item, set raw, add-record, ...) leaves a list longer than its count field can say (LVLO over 255 under the 1-byte LLCT, IDLA under IDLC, DSTD under DEST.count, XLRM under XRMR, MGEF ESCE over 32767 under the signed 16-bit counter_effect_count), forced or not: `count_overflow`, naming the record, list, count, its width and the length. New rule `R-SHARED-002` in `check` reports a plugin that already has such a list (an edit that does not lengthen it carries it, one that does is refused; a removal that leaves it over-long is fine).
