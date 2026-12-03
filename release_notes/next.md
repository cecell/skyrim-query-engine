Draft for the next release (version number not set yet).

## Upgrading

**Rebuild your plugin databases (dml 11)** with build-db or `db sync`: a few decoded values change (below).

## Changed

- **PERK EPFD with no function type:** an EPFD after no EPFT, or after EPFT 0, is shown as raw bytes (no plugin has one; the old reading guessed a layout that disagreed with type 2).
- **dbq wording:** an item answer keeps the question's spelling and article ("have an IronSword in their inventory", was "have a ironsword").

## skqeedit

- **journal: refused ops and saves:** a refused op, and a save that fails or is refused, are now written to the journal as groups of their own (`status` `refused` / `save_refused`, the refusal code and message, the op as given, and the ops of the call that were not saved; `dry_run: true` for a dry run; no entries). `skqeedit log` shows them, has `--status refused|saved` and `--code`, and `--rollback-plan` ignores them. Older journal files read as saved. `--no-journal` still writes nothing.
- **localize "ids":** `{"op":"localize","ids":"<plugin>.strings.json"}` takes each text's string ID from a `skqe dump-strings` strings file (its number there), so fields with the same text share one ID, as in Bethesda's tables; a field whose text the file lacks refuses the op (`not_in_ids`). Without `ids`, IDs are given in file order as before.
