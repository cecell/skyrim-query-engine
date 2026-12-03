Draft for the next release (version number not set yet).

## Upgrading

**Rebuild your plugin databases (dml 11)** with build-db or `db sync`: a few decoded values change (below).

## Changed

- **PERK EPFD with no function type:** an EPFD after no EPFT, or after EPFT 0, is shown as raw bytes (no plugin has one; the old reading guessed a layout that disagreed with type 2).
- **dbq wording:** an item answer keeps the question's spelling and article ("have an IronSword in their inventory", was "have a ironsword").

## skqeedit

- **journal: refused ops and saves:** a refused op, and a save that fails or is refused, are now written to the journal as groups of their own (`status` `refused` / `save_refused`, the refusal code and message, the op as given, and the ops of the call that were not saved; `dry_run: true` for a dry run; no entries). `skqeedit log` shows them, has `--status refused|saved` and `--code`, and `--rollback-plan` ignores them. Older journal files read as saved. `--no-journal` still writes nothing.
- **localize "ids":** `{"op":"localize","ids":"<plugin>.strings.json"}` takes each text's string ID from a `skqe dump-strings` strings file (its number there), so fields with the same text share one ID, as in Bethesda's tables; a field whose text the file lacks refuses the op (`not_in_ids`). Without `ids`, IDs are given in file order as before.
- **Enumerations (set, add-sub with a value):** a number that is not one of an enumeration's values is refused (`bad_value`, the allowed values named; `force` writes it with a warning), so HDPT NAM0 7, SCEN ANAM type 7, LAND quadrant 9 and BPTD part type 6 no longer reach the file. MGEF archetype takes 0 to 46, WEAP animation type 0 to 9, WEAP / PROJ VNAM 0 to 4. A scroll's SPIT cast type and AVIF CNAM only warn (Bethesda's plugins hold values outside the catalog's list there). Asking for the value a field holds stays `unchanged`.
- **XRGD:** `add-sub XRGD` with no value adds one zeroed 28-byte bone instead of an empty subrecord; an XRGD that is empty or not a multiple of 28 bytes is refused (`R-REFR-001`); setting the raw bytes to nothing removes the subrecord.
- **Leaders and followers:** removing a quest alias's fill type (ALFA, ALFE, ALEQ, ALNA, ALCO) takes its dependents (ALRT, ALFD, ALEA, ALNT, ALCA / ALCL) along, and adding one without its fill type is refused (`R-QUST-001`). Removing XWCU removes XWCN (and XWCN takes XWCU). A room marker's XRMR bits 15 / 14 follow LNAM / INAM when one is added or removed, and a set that leaves them out of step is refused. XCZA cannot be removed from XCZC / XCZR, the last topic of a patrol (PDTO) cannot be removed from it, and a condition's CIS1 / CIS2 cannot be removed from a function with a text parameter. `force` passes each with a warning.
- **Bounds:** MHDT on an interior cell, a fifth WTHR DALC, a PERK entry PRKC at or above its DATA tab count (either side set), and a package procedure naming a data input past PKCU are refused (`R-CELL-001`, `R-WTHR-001`, `R-PERK-001`, `R-PACK-001`).
- **check:** the shapes above are reported on plugins that already break them: new rules `R-REFR-001` to `R-REFR-005`, `R-SHARED-001`, `R-CELL-001`, `R-WTHR-001`, `R-PERK-001`, `R-PACK-001`, `R-QUST-001` (errors where the game crashes, warnings where it loses a subrecord). Bethesda's 80 plugins have none.
- **Crash rules everywhere:** every op that changes a record (add-record, add-condition, move-sub, ...) is judged by the `R-` rules, not only set, add-sub and remove-sub; bytes are judged like values (`set` raw, `add-sub` raw: new rules `R-HDPT-001`, `R-SCEN-001`, `R-LAND-001`, `R-MGEF-001`, `R-BPTD-001`, `R-WEAP-001`, `R-PROJ-001`). An add-sub may leave only its own bare leader unfinished (an add that splits a pair is refused), and the save refuses a record left unfinished (force on the add passes it). `R-QUST-001` follows the alias type in force, `R-REFR-004` checks the order, `R-PACK-001` refuses an input ID the package lacks, `R-CELL-001` covers MHDT before DATA, `R-PERK-001` covers conditions of a missing tab. `add-condition` refuses a text-parameter function without its text (force).
