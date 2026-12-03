Draft for the next release (version number not set yet).

## Upgrading

**Rebuild your plugin databases (dml 11)** with build-db or `db sync`: a few decoded values change (below).

## Changed

- **Form version 0:** a record whose header says form version 0 (written by a tool that left it unset; no Bethesda record has it) is read with the newest (SE) layouts instead of the oldest. A STAT DNAM of 12 bytes now shows its direction material and snow flag there.
- **PERK EPFD with no function type:** an EPFD after no EPFT, or after EPFT 0, is shown as raw bytes (no plugin has one; the old reading guessed a layout that disagreed with type 2).
- **dbq wording:** an item answer keeps the question's spelling and article ("have an IronSword in their inventory", was "have a ironsword").

## skqeedit

- **localize "ids":** `{"op":"localize","ids":"<plugin>.strings.json"}` takes each text's string ID from a `skqe dump-strings` strings file (its number there), so fields with the same text share one ID, as in Bethesda's tables; a field whose text the file lacks refuses the op (`not_in_ids`). Without `ids`, IDs are given in file order as before.
