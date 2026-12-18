# skqe-w reference (compact)

A short reference for scripts and assistants. The long version for people is on the wiki: https://github.com/cecell/skyrim-query-engine/wiki/skqe-w-Overview
skqe-w was called skqeedit before. Its environment variables are `SKQE_W_<NAME>` (`SKQE_W_JOURNAL`, `SKQE_W_JOURNAL_RECORDS`, ...); the old
names `SKQEEDIT_<NAME>` still work for at least one release, and the new name wins when both are set. The default journal folder is
`%LOCALAPPDATA%\skqe-w\journal`; a journal kept under the old name (`%LOCALAPPDATA%\skqeedit\journal`) is read and kept in use while there
is no new folder (nothing is moved: copy or move it yourself, or set `SKQE_W_JOURNAL`). Journals written under the old name read as they
are; a journal group's tool-version key is now `skqe_w` (it was `skqeedit`), and nothing reads it. Rule IDs and the journal format did not change.
On Linux the journal is in `$XDG_DATA_HOME/skqe-w/journal` (else `~/.local/share/skqe-w/journal`), and the old `.../skqeedit/journal` is used while it is the only one; eslify runs `pex` (the Linux build of skqe-papyrus-tools) instead of `pex.exe`. The paths skqe-w writes into files (plugin subrecords, plans, manifests, map documents) use Skyrim's backslashes on every system.
This page has no per-field lists on purpose: **ask the tool** (`skqe-w describe`, below) what a field is,
holds and takes.

## Running ops

```
skqe-w <op> X.esp --key value ... (--out Y.esp | --dry-run) [--data <masters folder>] [--load-order plugins.txt]
skqe-w apply X.esp --ops ops.json (--out Y.esp | --dry-run)      a JSON list of ops; the first failure saves nothing
skqe-w ops                                                       every op with all its arguments
```

- `--key value` becomes the op's `"key": value`; values parse as JSON (numbers, lists, objects), else text.
  Every op that `apply` accepts also works in this flag form (`skqe-w ops` lists them), the `vmad-*` ops and
  `add-condition` / `move-condition` included. A nested value (a condition, a property value, a position such as
  `{"after":"NEXT"}`) is JSON text after the flag, e.g. `--condition '{"type_flags":0,"comp_value":1,"func_idx":72}'`.
  `form`, `field`, `sig` and similar keys are always text. `--text T` gives a value that is text even if it
  looks like a number. In bash, quote JSON in single quotes: `--value '{"remove":["Unique"]}'`.
- `F` below is a form as `Owner.esm:XXXXXX` (the owner's name and the object ID).
- `--data` lets ops read the masters' files (copying a master's record, naming a master's cell).
- Every op is all or nothing; the result is JSON: `ok`, `changes` (`before` / `after`), `warnings`, or `code`
  and `message`. `force: true` lets an op past a refusal that says "force"; it then warns. It does not answer
  `persistence_needed`.
- A refusal that is a question carries `"confirm": KIND`: the same op with `"confirm": ["KIND", ..]` (CLI:
  `--confirm KIND[,KIND]`) is written, with a warning. Kinds: `cell_crossing`, `unknown_area` (below), `persistence_needed`, `make_persistent` (Persistence). An unknown
  kind is `bad_op`.
- Never writes into a game's Data folder (any `Skyrim Special Edition\Data`, or the `Data` beside `SkyrimSE.exe`, and
  below it) or into the game's folder itself (beside `SkyrimSE.exe`; its other subfolders, such as an MO2 instance,
  are fine), and never replaces its input. The same rule covers every file it writes: string tables, FormID map
  documents, `--csv` reports, `rebuild --out-dir`. A report (`--csv`, `--report`) is never written over an input, a plugin, an archive
  or a load order file; a file with a name the command makes itself (tables in an output folder, map documents, plan files) replaces
  only the command's own earlier one; `rebuild` keeps an existing plugin in `--out-dir` unless `--overwrite`.

## Ops

| op | required | what it does |
|---|---|---|
| `set` | `form` or `type`, `field`, `value` or `raw` | one value (`DATA.damage`), several (`"value":{...}`), or a whole subrecord's bytes; `type` in place of `form`: every record of that type (an unknown type such as `npc_` is `bad_type`; none in the plugin is a warning) |
| `add-sub` | `form`, `sig`, `value` or `raw` | a new subrecord, placed where the Creation Kit writes it |
| `remove-sub` | `form`, `sig` | a subrecord (`occurrence` for one of several); list counts follow; its followers go with it (section "Enumerations and record shapes the game breaks on") |
| `move-sub` | `form`, `sig`, `occurrence`, `to` | reorder subrecords of one signature |
| `add-item` / `remove-item` | `form`, `sig`, `item` | a FormID list's item (KWDA, CNTO, LVLO, ...); counts follow |
| `add-record` | `type` | a new record (`edid`, `subs`, `parent` for cell children) |
| `copy-as-override` | `from`, `form` | a master's record into this plugin as an override |
| `copy-as-new` | `from`, `form` | a record of another plugin as a new record of this one |
| `duplicate` | `form` | a copy of a record with a new FormID, named `<stem>DUPLICATE001` and up as the Creation Kit names it unless `edid` is given (result: `newEditorId`) |
| `change-formid` | `form`, `objectId` | renumber one own record and every reference to it |
| `remove-override` / `delete-record` | `form` | drop an override / delete a record (`withChildren`) |
| `set-flags` | `form`, `set` / `clear` | record header flags as a number (`"0x400"`, `1024`); flag names are not taken. At least one of the two |
| `move-ref` | `form`, `cell` or `position` (`world`) | move a placed reference to another cell, by cell or by position |
| `move-vertex` | `form`, `index`, `x`, `y`, `z` | move one vertex of a NAVM's geometry (NVNM); it moves for every triangle that uses it; the result's `stale` lists the derived data now out of date |
| `move-edge` | `form`, `triangle`, `edge`, `a`, `b` | set both end points (`{"x":..,"y":..,"z":..}`) of a triangle's edge (edge 0: vertex 0 to 1, 1: 1 to 2, 2: 2 to 0) |
| `snap-edge-to-cell-border` | `form`, `triangle`, `edge` | put an open edge of an exterior navmesh onto the nearest cell line (cells are 4096 units) |
| `finalize-navmesh` | `cell` (`split-tjunctions`, `empty-navmeshes`, `clockwise`, `grid`, `plan`) | what the Creation Kit's Finalize Cell does to a cell's navmeshes, from plugin data (needs `--data`, `--load-order`): portals along the borders, triangle grids, door links and XNDP, the save-time rules, the NAVI entries and bounds; only changed records are written (section below) |
| `drop-navmesh`, `undelete-navmesh` | `navmesh` (`from`, `patch`, `scope`, `name`, `esl`, `out-dir`, `door-markers`, `door-marker-ignore-box-over`, `door-marker-collision`, the finalize options) | moves a navmesh to z -29999 and finalizes its cell, in a patch for the load order or in its plugin; undelete fills a deleted navmesh from its masters first (section below) |
| `delete-navmesh` | `navmesh` | removes a navmesh the plugin made and every reference to it in the plugin (section below) |
| `add-triangles` / `remove-triangles` | `form`, `vertices`, `triangles` / `triangles` (`prune-vertices`) | triangles appended, or taken out with their links and the others renumbered (section "Primitive navmesh ops") |
| `flip-triangle` | `form`, `triangle` (`mode` ck, full) | reverse a triangle's winding, as the Creation Kit does or with every slot on its edge |
| `set-navmesh-geometry` / `add-navmesh` | `form` / `cell`, `vertices`, `triangles`, `edge-links`, `door-links` (`grid` build, empty, keep) | replace a navmesh's geometry; a new NAVM in a cell (`navi`) |
| `trim-navi` / `remove-navi` | `keep` | cut the plugin's NAVI to chosen info entries; remove it |
| `move-record` | `form`, `before` / `after` / `to` | a record's place within its group |
| `add-condition` / `move-condition` | `form`, `condition` | CTDA conditions, checked as the Creation Kit does |
| `vmad-*` | `form`, ... | scripts, properties, fragments, aliases (see `skqe-w ops`) |
| `add-master` / `remove-master` | `name` | masters, placed by the load order rules (`redirect` to move references) |
| `sort-masters` / `clean-masters` | | order masters by load order / drop unneeded ones (rules 1 to 3 and nvpp_route below, step 11) |
| `restore` | `actions` | puts records and groups back as their bytes were (what `log --rollback-plan` writes; see the journal section) |
| `set-header` | any of `author`, `description`, `version`, `esm`, `esl`, `nextObjectId` | the TES4 header |
| `set-form-version` | `form`, `version` | a record's form version |
| `refresh-header` / `rebuild-onam` | (`deleted`) | record count, next object ID, ONAM; `deleted: true`: deleted temporary overrides are listed too |
| `persist-refs` | `forms` | a list of placed references: each gets the Persistent flag and its place (the persistent group of its interior cell, or of its world's persistent cell), also one that has the flag and sits in the wrong group; a light plugin's next object ID is moved to a free one when a new persistent cell needs it |
| `regenerate` | `what` (`world-bounds`, `cell-fields`, `info-chain`, `location-lists`, or `all`; a list or a comma string), `keep_rnam_ofst` (the old `drop_rnam_ofst: true` is accepted and does nothing; `false` is refused) | data the Creation Kit rewrites on every save: a world's NAM0 / NAM9 from its cells (masters' included), exterior and persistent cells' DATA 0x02 (overrides too) and, for the plugin's own new cells only, XCLW / LTMP / persistent XCLC, new-world defaults, every held world's RNAM and OFST dropped (the Creation Kit writes neither, whatever its settings; `keep_rnam_ofst` keeps them), and each topic's INFO order, PNAM chain and TIFC (a PNAM naming an INFO that is not in the chain yet, a later one, another topic's, a missing form or the INFO itself, puts the INFO first, like a PNAM of 0). A child world's bounds cover its own cells only. Masters needed for worlds and topics they own (`--data`; `needs_data` / `master_missing`). `skqe-w regenerate X.esp --what world-bounds,info-chain --data D --out Y.esp`. `location-lists` (also the op `regenerate-locations`): the lists as the Creation Kit writes them, LCID / ACID (Initially Disabled references without XESP, one entry per list entry), LCEP / ACEP (one {ref, parent, flags} entry per list entry of a reference with XESP, unused bytes zero), only the last XLRT of a reference counts and the earlier ones are removed from it, and a master's cell given a new location lists the cell's unoverridden master temporary references (and, for an exterior cell, the world's persistent references that lie in it) in LCSR. Refusals leave the plugin unchanged: `unnamed_form`, `split_info_group` (info-chain), `opaque_record`. `skqe-w regenerate-locations X.esp --data D --out Y.esp` works as a command too |
| `localize` / `delocalize` / `convert-text-utf8` | `localize`: `ids` (a `skqe dump-strings` .strings.json) | text into / out of string tables (with `ids`, each text takes its number from the file, shared by equal texts); text to UTF-8 |
| `undelete-refs` / `clean-itm` / `clean` | | undelete and disable deleted references; drop identical-to-master records |
| `upgrade-le` | | a Skyrim LE plugin to SE form |
| `compact-light` / `renumber` / `apply-map` | `esl` (compact-light) | renumber own records (writes a FormID map); update a plugin by a map. compact-light: 0x800-0xFFF for up to 2,048 own records, 0x001-0xFFF for 2,049-4,095 (HEDR 1.71 + master only); `esl` sets the ESL flag afterwards; an ESL-flagged plugin is refused (`already_light`, `force` overrides) |

`generate-seq <plugin> (--out <file.seq> | --out-dir <folder>) [--overwrite]` writes the plugin's .seq file: the FormIDs
((master count << 24) | object ID, u32 little-endian, no header) of its own new, non-deleted quests whose DNAM flags have
bit 0x1 (Start Game Enabled), in file order; overrides of a master's quests are never listed; no such quest gives a
0-byte file. The index is the plugin's own place in its master list, whatever its light flag; it does not copy the odd numbering the Creation Kit gave in a test session whose non-base master file was newer than the plugin's (see `seq.h`). `--out-dir` writes `<folder>\seq\<plugin without extension>.seq` (`Ambriel.esp` -> `seq\Ambriel.seq`); `--out` naming the plugin itself is refused. Never into a game Data folder (the same guard as every
file); library: `src/edit/seq.h` (`SeqEntriesOf`, `SeqBytes`, `WriteSeqFile`, `SeqFileNameOf`).

Every op that saves is journaled (`skqe-w log`, section "The operation journal"); the journal's rollback plan is made of
`restore` ops, which are not meant to be written by hand.

Read-only commands: `describe`, `show` (bytes and offsets), `tree`, `check`, `list-dependents`, `selfcheck`,
`roundtrip`.

## Value kinds: one input syntax each

`set` (and `add-sub` / `add-record` with `value`) read every value by its kind, the same way for every field of
that kind. A field the catalogue types as an enum or flags and an integer the lookup tables link to an
enumeration or a flag list take exactly the same inputs; only the names and the range differ by field.

| kind | takes | refused (`bad_value`) |
|---|---|---|
| `enum` | a label in any case (`"Concentration"`, `"concentration"`), an earlier name the catalogue keeps as an alias, or the number (`2`, `"2"`) | an unknown label (the message lists every option with its number); a label several values share (DIAL `DATA.subtype` "Custom" is 0, 3 and 14: give the number; `describe` lists such labels as `ambiguous`), unless the value holds one of them now (then unchanged); a number past the field's width (the message states the range); flag forms |
| `flags` | `{"add":[..],"remove":[..]}`, or a list that replaces the named bits (`["Female","Unique"]`); items are names in any case, bit numbers (`2`, `"2"`; 0 is the lowest) or `"0x.."` masks; or the whole number. Bits no name covers stay unless an item names them, and so do bits whose name several bits share ("Unused") | an unknown name (the message lists the names with their bits); a name several bits share (give bit numbers); a bit or mask past the width |
| `int` | a number (`9`, `"9"`, `"0x1F"`); also `{"add","remove"}` with bit numbers or masks. Text is decimal, or hex after `0x`: `"010"` is ten (never octal), as a whole value and as a bit number | out of range: `70000 is out of range: uint16 takes 0 to 65535`; `true` / `false` |
| `float` | a number, or text parsed exactly (`"1.5"`); `"Default"` where the field has a default. float32: any value whose float32 rounding is finite, so `"3.4028235e38"` (FLT_MAX) is in range. A float written is compared by its bits for "unchanged": `-0.0` over `0.0` writes `00000080`. Colour 0-255 (a float channel holding value / 255): 0 to 255. Radians shown as degrees (shown 0 to 360): -360 to 360 as given, stored as the radians of those degrees, not normalised (-45 is stored as -pi/4 and shows as 315), computed in double and rounded once to float32 | NaN and infinity on every float-based kind (float32, div / scaled, color 0-255, radians shown as degrees); out of the type's range, stated in the message (`*_div100` and scaled types: their shown range; colour 0-255: `0 to 255`; degrees: `-360 to 360`) |
| `bool` | `true` / `false`, `"true"` / `"false"` in any case, `1` / `0` | another number is written only with `force` (it is what a byte the game reads as true can hold) |
| `formid` | `Owner.esm:XXXXXX`; `""` or `0` clears it (none); JSON `null` is refused | a form of the wrong record type (`wrong_type`), an owner that is no master |
| `string` / `lstring` | text (UTF-8); a localized plugin's text field takes text (a string table entry) or a string ID | |
| packed member | as its kind (`int` within its bits, e.g. bits 0-29: `0 to 1073741823`; `bool`; `enum` / `flags` when linked); the integer's other bits stay | |
| `bytes` | hex digits (`"0A1B"`, any case), with or without `raw:`; a byte run of a set length takes that many bytes, one that runs to the end of the subrecord takes any number | odd digit counts, spaces, `0x`; a length other than a set-length run's |
| any | `"raw:<hex>"` for the exact bytes of one value; `"raw":"<hex>"` (in the op) for a whole subrecord. A value of a set size (a number, flags, a set-length byte run) takes exactly that many bytes | another length for a value of a set size (`bad_value`, or `force`) |

Several values of one subrecord at once: `"field":"DATA","value":{"pos_x":10.0,"pos_z":3.0}` (each member is an
ordinary set with every check).

`describe` also prints value names (`value_names`, or `bit_names` for flags, with `names_from`) for some numbers
`set` takes no names for, such as an effect shader's blend modes or a weapon's animation type. They are for reading:
give `set` the number.

## Rules on values

A value's spec carries the rules that apply to it (`describe` lists them). An `error` rule refuses the set with
its id as the code; `force` writes it with a warning. A rule marked `"confirm": true` is a question: the op passes
when its `confirm` list names the rule (`force` passes it too).

The two position questions judge every placed reference (REFR, ACHR, PGRE, ...) of a world that an op moves, on its
final position, whatever wrote it: `set` of one value, several or `raw:` bytes, `add-sub` / `remove-sub` of DATA,
`add-record` (a reference without DATA lies at (0, 0)), `move-ref` (a cell without a position too), `set-flags`
regrouping, a bulk `set --type`. Moved means: its position or its cell changed, or the op made it; a reference that
leaves the persistent cell is compared with its copy in the input, not with where it was while persistent. Deleted
records and ops that only change FormIDs (renumber, compact-light, change-formid, apply-map) are never asked. The cell
is `floor(v / 4096)` on each axis (-1.0 is cell -1, 4096.0 is cell 1), the rule `move-ref` places by. Interior
references are exempt.

- A temporary reference moved into an adjoining cell (max(|dx|, |dy|) = 1, diagonals too) is not asked: it goes into
  the cell its position lies in, as `move-ref` places it (an override of a master's cell is made), with a note
  (`notes` in the result); its changes are listed with `what` "re-home". A cell copy this session made only for
  re-homing goes again when the reference moves on and leaves it empty and as the master has it. Without that cell:
  `needs_data` (the masters' files not given) or `no_cell` (none exists); `force` leaves the reference outside its
  cell. The Creation Kit keeps every temporary reference in the cell of its position.
- Distances count from where the reference lay in the input (else the master's copy), so several short moves add
  up; a move that ends within one cell of it is not asked.
- `cell_crossing`: a temporary reference's position lies 2 or more cells from where it lay. The message names the
  destination (editor ID, else `Owner.esm:XXXXXX`), its grid and world, or says no cell exists there (this plugin
  and, with `--data`, its masters searched). Confirmed, the reference goes into that cell (where none exists it
  stays, with a warning). `move-ref` given a cell whose grid does not hold the position asks it too. Never asked for
  a persistent reference (it may lie anywhere in its world).
- `unknown_area`: the position lies in no cell with land (not asked for a move within the reference's own cell),
  for temporary and persistent references alike: no cell there, or one without LAND
  (here or in any master). A world whose PNAM has Use Land Data (the city worlds) shows its parent's land: the
  parent world's cell at the same grid counts. Asked after `cell_crossing`.

## Enumerations and record shapes the game breaks on

**Enumerations.** `set`, and `add-sub` with a value, take an enumeration's listed values only. A number outside the list
is refused (`bad_value`, the allowed values named); `force` writes it with a warning. Asking for the value the field
already holds stays `unchanged`. Where the game takes a range the catalog does not list, the range decides: MGEF DATA
`archetype` 0 to 46, WEAP DNAM `animation_type` 0 to 9, WEAP and PROJ `VNAM` 0 to 4 (the game indexes with these without
a check, or resets them). Two enumerations are incomplete in the catalog and only warn: a scroll's SPIT `cast_type`
(Bethesda's scrolls hold 3) and AVIF `CNAM` (text in 90 of 152 records). Everything else, among them HDPT `NAM0`
(0 to 2), SCEN `ANAM` type (0 to 2), LAND ATXT / BTXT `quadrant` (0 to 3) and BPTD `part_type` (0 to 5), refuses.

**Shapes read by position.** The game reads some subrecords by what stands next to them, not by their signature.
`check` reports a record that breaks one (the `R-` rules, in `validation_rules.csv`), and `set`, `add-sub` and
`remove-sub` refuse a change that makes a record break one it did not break before; `force` writes it with a warning.
A refusal is `linked_subrecord` for a leader and its follower and `bad_value` for a value. A leader added alone, with
its follower to come, is a warning, not a refusal.

| rule | severity | shape | the ops |
|---|---|---|---|
| `R-REFR-001` | error | XRGD is 1 to 255 bones of 28 bytes | `add-sub XRGD` with no value adds one zeroed bone; a size that breaks it is refused; the last bone gone (`set` raw to nothing) removes the subrecord |
| `R-QUST-001` | error | ALRT after ALFA, ALFD after ALFE, ALEA after ALEQ, ALCA / ALCL after ALCO, ALNT after ALNA, in the alias | removing the leader takes its followers; the follower with no leader is refused |
| `R-REFR-002` | warning | XCZC / XCZR followed by XCZA; XCZA after one | XCZA alone cannot be removed; XCZC / XCZR takes it along; XCZA with no leader is refused |
| `R-REFR-003` | warning | XWCN followed by XWCU; XWCU after an XWCN (a reference) | removing XWCU removes XWCN; XWCN takes XWCU; XWCU with no XWCN is refused |
| `R-REFR-004` | warning | XRMR bit 15 set when an LNAM follows, bit 14 when an INAM does | adding or removing LNAM / INAM sets or clears the bit; a set that leaves them out of step is refused |
| `R-REFR-005` | error | XPPA after an XPRD, with a topic (PDTO) or TNAM after it | the last PDTO of a patrol cannot be removed (remove XPRD for the whole group); XPPA with no XPRD is refused |
| `R-SHARED-001` | warning | a CTDA on a function with a text parameter is followed by its CIS1 / CIS2 | the CIS1 / CIS2 cannot be removed alone (the CTDA takes it along); a function change that leaves it out is refused |
| `R-CELL-001` | error | MHDT only on an exterior cell | refused on a cell whose DATA has bit 0x01 |
| `R-WTHR-001` | error | at most four WTHR DALC | a fifth is refused |
| `R-PERK-001` | error | a PERK entry's PRKC below the tab count (third byte) of its DATA | a set of either is checked against the other |
| `R-PACK-001` | error | a procedure's PKC2 names one of the first PKCU data inputs (255: none) | a set of PKC2, or of PKCU by raw bytes, is checked against the other |
| `R-SHARED-002` | error | a list is no longer than its count can say: LVLO under LLCT (counted as the array the loader builds: see below), IDLA under IDLC, DSTD under DEST.count (255), XLRM under XRMR (16383), MGEF ESCE under the signed 16-bit counter_effect_count (32767); counts of 4 bytes cannot be outgrown | an op that would leave such a list longer than it is now is refused while it is over the limit (it may only shrink; at or under the limit it may grow up to it) (`count_overflow`, naming the record, list, count, its width and the length), forced or not; an input that already has one is reported, and an edit that does not lengthen it carries it |

**Armor rating width (`A-ARMO-002`, warning, tier 3, proposed):** `ARMO.DNAM` is 4 bytes: the game and the Creation Kit read all 4 and use only
the low 2 as the rating (x 100, at most 655.35). `check` reports an armor whose bytes 3 and 4 are not zero. With byte 4 not zero it gives the rating all
4 bytes spell as one 32-bit number and the one the game uses (`00 A3 E1 11`: 3000000, the game uses 417.28). With byte 4 zero, byte 3 may also be a
condition level, so it says both readings are possible (`A0 86 01 00`: a 32-bit rating of 1000, or a condition level; the game uses 344.64).

There is no automatic fix. `set` of `DNAM.armor_rating` writes only the low 2 bytes (and refuses a rating over 655.35), so it leaves the extra bytes.
Clear them with `skqe-w apply` and these ops (the finding gives them with the record's form, only those for the bytes that are not zero):

```json
[{"op":"set","form":"X.esp:000800","field":"DNAM.condition_level","value":0},
 {"op":"set","form":"X.esp:000800","field":"DNAM.unused","value":"00"}]
```

The rating stays what the game already used. If the larger number is the one wanted, set `DNAM.armor_rating` again too, to at most 655.35.

**The leveled-list grow rule (R-SHARED-002 for LVLO in LVLI, LVLN, LVSP):** the loader (the game's and the Creation Kit's `AddEntry`) makes LLCT empty
slots and puts each LVLO in the first slot, from the front, whose level is not above its own: an empty slot (FormID 0) is taken as it is, and an entry
reached after a slot of a strictly higher level makes the array grow by one for it. An array with no empty slot ahead of the entry grows too. Equal
levels do not grow it, and levels are unsigned 16-bit numbers. So the array has LLCT + the growth slots, where the growth is the entries below the highest
level before them plus the entries past the free slots (`check` says how many of each). The count is one byte: when the array passes 255 slots the byte wraps,
the next entry starts a new one-slot array and the earlier entries are freed, and from then on every entry grows it. The text of the finding comes from that
simulation, entry by entry: the Creation Kit's run of LLCT 200, one level-100 entry and 199 level-1 entries is saved as LLCT 143 with the last 143 entries, and
Synthesis.esp's Skyrim.esm:10DF64 (171 unsorted entries, 311 slots) as LLCT 83 with the last 83 (both resaved by the Creation Kit). An unsorted list that
stays within 255 slots has its empty slots taken out at the link and is saved sorted with nothing lost. R-SHARED-002 is an error when the array passes 255; an
op that would take it past 255 is refused (`count_overflow`) forced or not, as for any list; a list over it in the input follows the shrink-only rule (a removal
that leaves it over is fine and warns). An LVLO added to a sorted list is put by its level before the list is judged; added to a list that is not sorted it goes
to the end, and the op says so. `C-LVLI-006` (a note) says that a list is not in level order, whatever its length. `check`'s set-count fix for LLCT is offered
only where it would be written (not where LLCT = the entries would make the array pass 255).

**R-SHARED-002 in `apply`:** an op that leaves a record holding a list longer than its count can say warns (the form, the list, its
length, the limit, what the game and the Creation Kit lose), once per record and list for the whole `apply`: the last op's warning, and
none when the list ends at or under the limit. A list that no op in the run warned about (a record the run did not touch, or one
only a FormID change or a restore touched) is under `plugin_warnings` in the result, a list of texts beside `results` (and on stderr). The
list is also given in a dry run and when the save is refused; a run with a failed op has none (and keeps every op's warnings as they were).
What is said is the state the plugin ends in: the text names the form the record has in the end, and the length it has in the end. Only the
record types the rule names are scanned. While a list is over the limit it may only shrink; a forced change or removal of
its count is refused at the save unless the count is what the record held before the op.

Every op that changes a record is judged, not only these three (`add-record`, `add-condition`, `move-sub`, ...): a new
finding is refused (`force` passes it), and a copy keeps what its source held. Bytes are judged like values: `set` with
`raw` or `raw:`, and `add-sub` with `raw`, are refused for a value the game breaks on, so these rules also exist for
values: `R-HDPT-001` (NAM0), `R-SCEN-001` (ANAM type), `R-LAND-001` (quadrant), `R-MGEF-001` (archetype) as errors,
`R-BPTD-001`, `R-WEAP-001` and `R-PROJ-001` as warnings. Only the leader itself may be added bare; an add that splits a
pair is refused, and the save refuses a record that is still unfinished (a bare leader): finish the group. `force` lets
the op through in memory but never the save: no file is written (nor does `apply --dry-run` pass) while a group is
unfinished, forced or not, as with a count that does not match its list; a value `force` wrote (not a group) is saved, except an empty XRGD (the game divides by zero: never saved). What a restore vouched for (its `result_sha256` matched) covers that restore's result only: any later op ends it, so a rollback followed by another op is judged as an edit (its own findings count: fail safe). A `restore` with a `snapshot` is a file copy: the restored plugin is not judged. A record that an op's FormID remap rewrote (a copy that adds a master, renumber, add-master) keeps only what it was accepted for; a record the copy brought in keeps what it holds, with a warning. `R-QUST-001` follows the alias type in force (the last of ALFR, ALFA, ALFE, ALCO, ALEQ, ALUA, ALNA);
`R-REFR-004` also checks that LNAM and INAM stand right after XRMR in that order; `R-PACK-001` also refuses a PKC2 that
no input has; `R-CELL-001` also covers MHDT before DATA; `R-PERK-001` also covers a condition that goes to a tab the entry
does not have. `add-condition` on a function with a text parameter needs `cis1` / `cis2` (`force` passes).

The text-parameter functions are the ones in `src/edit/ctda_param_types.inc` (425, 447, 629, 630, 675 and the others
there), except 53 and 79: Bethesda's plugins hold 79 in 31 conditions with no CIS2. The values and sizes in these rules are
behaviours of the game's loader as measured, not the Creation Kit's own checks, so a plugin the Creation Kit saved may
still break one (`check` says which).

## Positions at or below z -30000: `check` rule S-SHARED-199 (info)

`check` lists, at the information level only, a placed reference (REFR, ACHR, PGRE, PHZD, PMIS, PARW, PBAR, PBEA, PCON,
PFLA; exterior and interior) whose `DATA` position Z (`DATA.pos_z`) is at or below -30000, and a navmesh (`NAVM`) whose
`NVNM` has vertices at or below -30000. It is the long-standing modding convention for an object that is disabled, or a
navmesh that cannot be deleted, moved out of sight; it is never an error and the game reads such a position like any
other. A deleted record (flag 0x20) is not listed. A navmesh finding names the vertex numbers (indexes), at most 20.

A vertex whose x, y and z are all about 1.07e8 in size (z -1.07e8, the bytes `CC CC CC CC` read as a float; x or y may be positive) is reported apart, in a second
finding of the same rule, as probable garbage rather than a deliberate position (still information only). Seven
navmeshes of Skyrim.esm have such vertices: 070468, 0176B4, 0176B6, 0176BA, 0176BE, 0176C4 and 0176C5. The rule's fields
(`REFR.DATA`, `ACHR.DATA`, the other placed types' `DATA`, and `NAVM.NVNM`) are the keys of its row in
`validation_rules.csv`, so a field page can link it by rule id. Shown with `check --validation info` (the default shows errors and warnings).

## An encounter zone's max level below form version 39

The game and the Creation Kit read an ECZN's DATA `max_level` as 0 on a record below form version 39. An op that leaves such a
record with a max level it did not have before (`set` of the value, a raw `set` of DATA, any op that writes it) raises the
record's form version to 44, what the Creation Kit writes every record at (to 43 in a plugin upgrade-le accepts, HEDR 0.94, which then brings it to 44 like any record from 40 up; any other HEDR gets 44): nothing else of the header or the record changes. The
result says so in a warning ("raised from form version N to 44", or 43 in an HEDR 0.94 plugin) (the result's JSON carries warnings and notes, not ripples), and
the journal has the header change as a ripple of the op, with its reason. `check` reports an input ECZN below form version 39 that
holds a max level (`B-ECZN-004`, a warning: the game reads it as 0). A max level of 0, another field, another record type, and a record at form version 39 or above change nothing. A raise is not undone by a later op (a `set` of the max level to 0 afterwards leaves the record at 44): only Undo gives the old version back.

## Conditions: `set` of `CTDA[n].type_flags` and `CTDA[n].run_on`

Both read their input as their kind does (see Value kinds): `run_on` takes its labels in any case (`"Subject"`, `"quest alias"`), its number as a
number or as text; `type_flags` takes a number as a number or as text (`"0x41"`); `true` / `false` are refused (`bad_value`).

- Changing the Use Global bit (0x04) changes what the comparison value holds (a float, or a GLOB FormID). The new value must come in the same op as
  `comp_value` (a GLOB when the bit goes on, a number when it goes off); `0` (or `""` for a global) writes a zero on purpose. Without it the op is
  refused (`needs_value`), and `force` does not pass this: a comparison value is never zeroed or reinterpreted on the side.
- `comp_value` without a change of the Use Global bit is `bad_op`: set `CTDA[n].comp_value` on its own.
- Run on Reference needs `reference` in the op; Quest Alias, Package Data and Event Data need their index as `param3`. Leaving them clears
  the reference (a warning) and puts parameter 3 back to -1.

## Counts

A count that says how many entries a list holds (KSIZ, COCT, SPCT, LLCT, CITC, PRKZ, IDLC, QNAM, MGEF's counter effects, DEST.count, PKCU / PRCB,
XRMR and XWCN, IMAD's key array counts, the counts and length prefixes inside a subrecord such as VMAD, MODT, NVNM) always equals the list:

- `add-sub`, `remove-sub`, `add-item`, `remove-item`, `add-record` and `set` with `raw` of a list update the count; the condition, VMAD and navmesh ops write it.
- `set` of a count field is refused (`linked_subrecord`) unless `force`; `describe` shows it read-only.
- After every op, a record it changed that has a count wrong which it did not have before is refused (`count_mismatch`); `force` passes this.
- `save` refuses, writing nothing, while a changed record (or HEDR / INCC after a structure change) has a count that disagrees with its list. Records
  the session did not change are not judged, and neither is a count that was already wrong in the input.
- `check` judges every record, changed or not: `COUNT_MISMATCH`, one finding per record and count field, naming both numbers. A count is reported
  once: the validation rules that only say the same (S-SHARED-040 / 100 / 103 / 104 / 110 / 111 / 121, C-LVLI-003, A-CELL-021, E-SMQN-001 / 002,
  G-MGEF-004, B-IMAD-002..056) are left out where COUNT_MISMATCH reports the record. Its severity is the matching rule's (the rows are not changed);
  for a count no rule covers, an error where the game reads the list through the count or crashes on a wrong one, a warning where it repairs or ignores
  it or no game read was found. What is known, from the game's loader code (read, not run) and the Creation Kit's saves:
  - error, KSIZ (S-SHARED-100): the game reads KSIZ x 4 bytes from whatever field follows the count.
  - error, COCT above its entries (S-SHARED-103): the game allocates a slot per counted item and uses every slot with no test, so it crashes; COCT below
    its entries is a warning (S-SHARED-104): the items past the count are not read and the Creation Kit rewrites the count.
  - error, PRKZ (S-SHARED-110): the game reads PRKZ entries from the next subrecords without checking their type.
  - error, CITC (S-SHARED-040, E-SMQN-002; a package's CITC has no rule): the game loops CITC times over the next subrecords, so a wrong count swallows
    subrecords or leaves conditions.
  - error, QNAM of a story manager quest node (E-SMQN-001), XWCN / XWCS (A-CELL-021; Creation Kit evidence, no game read traced).
  - error, XRMR (no rule): the game trusts the room count and flag bits and reads the next fields without looking at their tags.
  - error, IMAD's key array counts (B-IMAD-002..056): the loader allocates the counted keys and reads at most count x 8 bytes; fewer keys drop the rest, more
    add zero keys.
  - warning, LLCT (C-LVLI-003): the game keeps its own byte counter when it adds entries and repairs a wrong LLCT; the Creation Kit rebuilds it (the 255
    limit is that counter, reported by R-SHARED-002 on its own (C-LVLI-004 is merged into it)).
  - warning, SPCT (S-SHARED-111), DEST.count (S-SHARED-121), MGEF's counter effect count (G-MGEF-004), PKCU, PRCB: no game read of the count was found;
    the Creation Kit rewrites it from the list on a save.
  - warning, IDLC: the game reads IDLA only when its size is exactly IDLC x 4 and drops the whole list otherwise; the Creation Kit rewrites IDLC on a save.
  - not reported here: the counts inside a subrecord (VMAD, MODT, NVNM, ...): a subrecord too short for its own counts, or with bytes left past them, is
    `SUBRECORD_UNDECODABLE` (a warning naming the subrecord and the bytes left over or why it does not read; NVNM is `C-NAVM-017`).
  - `SUBRECORD_UNKNOWN_LAYOUT` (a warning): the subrecord decodes only through a raw fallback of the catalog: a size or value union with explicit
    cases whose default is raw bytes under the reserved id `unexpected_size` (SNDR `FNAM` knows 1 and 4 bytes, NAVM `ONAM` 4 and 8; any other size is raw). It names the subrecord, its size and the cases the
    catalog knows. A field named `unknown` (an undocumented field) is never reported. It is a layout the catalog lacks (or damage), not a count.
  - a quest's counts are exempt as a whole when a count is missing (its aliases keep their items without COCT, KSIZ ...).
  `check --fix` sets the count to the list's length (a `set`, journaled, no `force`), each fix as its own op: errors when no code is named, warnings when
  `COUNT_MISMATCH` is. One that is refused is listed as not fixed and the other fixes are saved (any other fix that is refused stops the run and nothing is
  saved). Not fixed, with the reason: a list longer than its field holds (a one-byte LLCT over 255), a missing count, a count the catalog has no field for.

## Navmesh geometry: `move-vertex`, `move-edge`, `snap-edge-to-cell-border`

A NAVM's NVNM decodes with its vertices as `{x, y, z}` floats, cover triangles and grid cell entries as numbers.
The three ops change only the floats of the vertices they move, and `set` of `NVNM.vertices[i]` (or its `.x` / `.y`
/ `.z`) is the same op with the same guards and report (other parts of `vertices` are `bad_op`). `set` of `NVNM.triangles[i].v0` / `.v1` / `.v2` and `set NVNM --raw <hex>` go through
the same guards: an index must name a vertex (`bad_geometry`); a raw subrecord that does not decode, or does not read
to its end, is `not_decodable`, and one that decodes is judged like a move of the vertices and triangles that differ. Triangles hold
vertex indices, so a vertex moves for every triangle that uses it; vertices of the navmesh at the same old position
that no triangle shares by index stay (a warning names them).

Refusals:

| code | when |
|---|---|
| `bad_index` | the vertex, triangle or edge does not exist (`edge` is 0, 1 or 2) |
| `bad_geometry` | a triangle that uses a moved vertex names one the navmesh does not have; or the two ends of an edge are one vertex |
| `bad_value` | a coordinate that is not a finite number a float32 holds (NaN, infinity, 1e39): `set`'s own reading, so "3.4028235e38" is fine |
| `not_exterior`, `edge_not_open`, `not_border_edge` | `snap-edge-to-cell-border` only: an interior navmesh; an edge with a neighbour or an edge link; an edge that does not face the border (see below) |

Questions (each is passed by `"confirm":["kind"]`, or by `"force":"kind"` / `"force":["kind", ...]` / `--force kind,kind`; a bare
`"force":true` passes none, so forcing one never passes another):

| kind | when |
|---|---|
| `degenerate_triangle` | a sound triangle would repeat a point, lie on one line, or have (nearly) no area seen from above (x, y) |
| `folded_triangle` | a triangle would turn over (its points run the other way round) |
| `cell_crossing` | an exterior navmesh's vertex would leave its cell (the border counts as inside), or go farther out than it was. Interior navmeshes have no bounds |
| `portal_break` | the end of a portal (an edge link of type 0) would move more than 16 units across or 64 up from where the neighbour's edge meets it |
| `too_far` | `snap-edge-to-cell-border`: the nearest cell line is more than 64 units from the edge's farther end |

A triangle that was already degenerate or flat from above is not blamed for a move that leaves it so.
`snap-edge-to-cell-border` takes the cell line (east, west, north, south; 4096 units) both ends are nearest to, by
the larger of their two distances (ties to a line the edge faces). The edge faces it when it runs along it (more
along than across), the cell's interior is on its left (east: northward, west: southward, north: westward, south:
eastward) and the triangle's third point lies strictly on the inner side. Both ends then take the line's coordinate.

The result's `stale` (JSON) says what the move left out of date; none of it is rebuilt here: `moved_vertices`,
`triangles` (those using them), `grid` (`stale`, `bounds_changed`), `edge_links` (this navmesh's, on an edge that
touches a moved vertex: triangle, edge, link index, type, target navmesh and triangle), `incoming_links` (portals
other navmeshes hold into those triangles: in this plugin, in its masters from `--data` and, with `--load-order`, in
the plugins before it; without `--data` the masters are not searched and a warning says so), `door_links`, and `navi`
(the navmesh's NAVI entry; `neighbours` the navmeshes named above; `neighbour_cells` the cells across a border a
moved vertex lies on within 8 units, at its old or new position). `check` judges broken geometry with the rules
C-NAVM-002 to 006 and 012 to 017 (more rules: C-NAVM-018 to 055, section Navmesh integrity below) (an NVNM that does not decode, or does not read to its end, is an error: 017; a vertex or edge-link index out of range, a door link triangle out of range, NaN or
infinite vertices, repeated vertices, the grid's cell count, a missing grid, flat triangles); those the game crashes
on are errors.

## Finalize a cell: `finalize-navmesh`

```
skqe-w finalize-navmesh --cell Owner.esm:XXXXXX --data <Data> --load-order <plugins.txt> [--plugin out.esp] [--split-tjunctions ask|yes|no] [--empty-navmeshes ask|delete|keep] [--clockwise report|rewind] [--grid ck|safe]
skqe-w finalize-navmesh X.esp --cell .. --data .. --out Y.esp        on an existing plugin, like any op
{"op":"finalize-navmesh","cell":"Skyrim.esm:008FAA","split-tjunctions":"ask","empty-navmeshes":"ask","clockwise":"report","grid":"ck","plan":false}
```

The plugin is the output: only records whose bytes change are written into it, as overrides of what the load order has.
The load order is the game's: the five base masters, Skyrim.ccc (next to the Data folder's game), the **starred** lines of
`--load-order` (a line without a star is inactive and is not read), every master before the rest, cut at the output plugin
(all of it when the plugin is not in it); the plugin's own masters are read too. Without `--load-order` only the base masters and
the plugin's masters are read, and portals to navmeshes of other plugins are kept as they are (see below). `--plugin P` names the
plugin: a file that exists is edited and saved with `--out`; one that does not is created, empty, and written. Without
`--plugin` and `--out` nothing is written (a dry run; the result is the report). `"plan":true` in an op does the same
inside a script. It never needs the Creation Kit. It can write the navmeshes of C and of its four neighbour cells, navmeshes
anywhere that held a portal into C (found through the info entries), the doors whose marker lies in C (persistent cell included),
the cells and worlds those records sit in, and the NAVI record. Like the Creation Kit it considers only the plugins it is given (the
load order above): each cell or world that comes with a door or navmesh it copies is taken from its **winning copy** among them, the
last plugin of that load order that holds it, not from the plugin the door or navmesh came from. A crash-rule finding on that winning
copy comes along (the save accepts it, and a warning says the finalize carries it); one only on a losing copy does not. A winner can
add a master to the output (its cell or world names a form of a master the output lacks; one not in the Data folder is refused
`master_not_found`, naming the parent and the plugin). A winner that cannot be read (a localized plugin whose strings are not found, a file
that will not open) refuses the op (`parent_unreadable`: "X wins <form> but could not be read (why); Y's copy would be written"); with
`force` Y's copy is written and the same text is a warning. A winner that deletes the cell or the world a door's or navmesh's copy needs is refused, `force` or not (`parent_deleted`: "X deletes <form>, the cell this door's navmesh needs; the patch would hold a door in a deleted cell"; the same text is a warning): a door under a deleted cell can't be right. A selection that leaves the deleting plugin out writes the next winner. A cell or world the output already holds is left alone, unless the output's own copy is deleted: that is refused the same way, naming the output plugin. `force` only decides between refusing and writing the next
readable copy with a warning: a forced finalize never writes an unreadable winner (for instance with empty localized text).
`drop-navmesh`, `undelete-navmesh` and `delete-navmesh` take their parents by the same rule, in the finalize they run inside and in the
copies of their own patch.

What it does to the cell C, in order: (1) strips C's navmeshes of their own portals (exterior cell), of the portals other
navmeshes hold into them (every navmesh of C and its four orthogonal neighbours, and any navmesh their info entries
list), and of their door links and door flags; (2) in an exterior cell, makes the portals along the east, west, north
and south borders: a neighbour's vertex that lies along a border edge splits the edge first (the `split_tjunction`
question), then the edges that meet within 16 units across and 64 up are linked both ways; (3) rebuilds the triangle grid
of every navmesh of C; (4) links every door whose teleport marker lies in C (the marker is the partner door's `XTEL`
position; an exterior door belongs to the cell its marker lies in) to the triangle under it: a door link, flag 0x400 on
the triangle, `XNDP` on the door; (5) a changed navmesh gets what saving does: the cover list, a rebuilt grid, `XNDP`
for each door link, clockwise triangles listed (`clockwise_triangles`; the Creation Kit turns them over when it saves,
`--clockwise rewind` does what it does: swaps entries 0 and 1 (vertices, neighbour slots with their link bits, and the edge 0 and edge 1 cover fields,
whose second part changes: 1 and 2 trade places, cleared when the low nibble is 0 or 1), leaving slot 2 and the other bits; the slots then no longer sit on
their edges, which is why the default only lists them and warns),
and its disconnected parts counted (triangles joined by a shared pair of vertex indices; a navmesh with several is reported, with what the
Creation Kit would make of each; skqe-w never splits them and ignores them in the ops (no refusal, no warning): section "Disconnected parts" below); (6) the `NAVI` entries (`NVMI`) of C's navmeshes and of those that lost or gained a portal are rebuilt, with
the island bounds of C and its neighbours (**for a cell whose navmeshes overlap the bounds are the box only, and only for the navmeshes the
caller names** (`drop-navmesh` names the dropped one; see there): the other entries keep the bounds they had or have none, and a warning
names each entry when the cell holds a navmesh with no entry or one that changed, `navi.bounds_not_recomputed`); `NVPP` (and the `NVMI` entries the cell's navmeshes are compared with) comes from the plugin's own `NAVI`, else from the `NAVI` that wins among its masters (through their own), never from a plugin that is not a master although the finalize reads the wider load order for navmeshes and doors; it is copied, not recomputed (the paths through a navmesh the run deletes, `empty-navmeshes delete`, are re-routed: section "Road paths (NVPP)"), and no `NVSI`
is written (a normal plugin has none). A portal to a navmesh that no plugin read has is kept as it is, with a warning (give
`--load-order`). The new vertices of a split edge with several points are numbered from the point farthest from the edge's start,
as the Creation Kit numbers them; the portals other navmeshes hold into a split triangle, and the door links on it, follow.
A navmesh with no triangles gets no grid (divisor 0, bounds FLT_MAX / -FLT_MAX: values no observed data confirms). Edge-link and door-link tables keep their
entries in place: an entry is removed by moving the last into its place, and new ones are appended; a navmesh whose
tables only come out in another order is left as it was.

A navmesh with no triangles that the output plugin holds as an override is saved by the Creation Kit as a deleted record, with every
link to it removed from the other navmeshes, and no info entry; one held by another plugin is left alone (a warning), and one the
output plugin made is not saved at all by the Creation Kit (no record, not even a deleted one, no info entry, the next object id unchanged): `delete`
drops it (in a neighbour cell only with `delete`; `ask` warns and carries on), and the doors whose `XNDP` names it are named in a warning: `--empty-navmeshes ask` (default) refuses with the question `empty_navmesh` (nothing is written; `--confirm
empty_navmesh` passes it), `delete` does that, `keep` leaves such a navmesh as it is.
A new navmesh the output plugin no longer saves may still be named elsewhere: with `--load-order`, a warning names each later plugin that has a record
holding its form (a field naming it, or an override of it; they lose their base record). The output plugin's own `NVPP` path list is re-routed around it. The entry
is left as it is. An own copy of a navmesh keeps the info entry the load order has for it only while it is the same navmesh as the copy right before it in the load
order (compared as parsed navmeshes, links resolved to forms, so another master order does not matter); a deleted or NVNM-less copy before it counts as different, and the entry is made again.

A door whose marker lies on no navmesh keeps its `XNDP` unless a door link in the cell's navmeshes named it (the link and the `XNDP` go together).

The door search looks, in each navmesh of the cell in the load order's order, at the triangles that hold the marker in x and y
(edges and corners included). The marker's height over the triangle's surface must lie in -64 < dz <= 180. Triangles are tried
in index order; the first with -40 < dz <= 40 ends the search, otherwise the smallest |dz| wins (the lowest index on a tie).
The first navmesh that has a triangle wins, even if a later one is closer.

`--split-tjunctions`: `ask` (default) refuses with the question `split_tjunction` when an edge would be split (the
message names border, navmesh, triangle, edge and the points; nothing is written) and passes it with `--confirm
split_tjunction`; `yes` splits; `no` leaves such edges unlinked. `--grid`: `ck` is the Creation Kit's grid rule; `safe`
lists a triangle in every cell it touches (a superset: a lookup never misses).

The result's `finalize` lists, for each navmesh changed, `links_added` and `links_removed` (triangle, edge, type, target,
target triangle), door links, the vertex and triangle counts, whether the grid and cover list changed; `doors_changed`
(XNDP before and after); `splits`; `disconnected_parts` (per navmesh with several: `ck_would_split` (the Creation Kit splits only a navmesh with no inconsistent edge: an open slot
where another triangle shares the vertex pair, a slot naming a triangle that does not share it, or two triangles running a shared edge the same way; otherwise it writes the navmesh back
as it is, disconnected parts kept, and `blocking_counts` and `blocking_edges` (kind, rule, triangle, edge) say why; what follows is analysis only: what a split would make), `stays` and `new_navmeshes`, each with its triangles and
vertices as original indices in the order the Creation Kit gives them, and `new_object_id`: the Creation Kit's FormID rule (the plugin's next object id + 0x5100, a jump
that depends on the base masters it loads, + 1 for each further one)); `empty_navmeshes`; `one_way_links_cleaned` (portals into C with none back, and a link from a navmesh of C to another navmesh that has no link back: an interior cell's ledge link, whatever its type); `markers_on_no_navmesh`;
`doors_without_partner`; `link_order_only_kept_as_was`; and `navi` (the entries written, the cells whose bounds were
rebuilt, where `NVPP` came from). Refusals: `needs_data`, `not_found` (no such cell), `bad_op` (a persistent cell, a bad
argument), `not_decodable` (a navmesh of C does not read), `split_tjunction`, `empty_navmesh`.

`add-sub` and `remove-sub` of a whole `NAVM` `NVNM` are refused (`navmesh_geometry`) unless `force`: the geometry is changed
with `move-vertex`, `move-edge`, `snap-edge-to-cell-border` or `set NVNM` (guarded), and a navmesh is removed with
`delete-record`.

## Drop, undelete and delete a navmesh: `drop-navmesh`, `undelete-navmesh`, `delete-navmesh`

```
skqe-w drop-navmesh --navmesh Owner.esm:XXXXXX --data <Data> --load-order <plugins.txt> [--from Plugin.esm] [--patch ask|yes|no|explain] [--scope ask|pair|load-order] [--name X.esp] [--esl auto|yes|no] [--door-markers fix|report] [--door-marker-ignore-box-over N] [--door-marker-collision auto|mesh|obnd] (--out-dir <folder> | --out <file>)
skqe-w drop-navmesh Plugin.esm --navmesh .. --patch no --data .. --out Y.esm       the plugin that holds the navmesh is the document
skqe-w undelete-navmesh --navmesh ..                                                   the same arguments
skqe-w delete-navmesh Mine.esp --navmesh Mine.esp:000800 --data <Data> [--load-order ..] --out Y.esp
{"op":"drop-navmesh","navmesh":"Skyrim.esm:000800","patch":"yes","scope":"pair"}
```

**Drop**: every vertex of the navmesh moves down by one amount so that its lowest vertex sits at z -29999 (the shape stays), and
the navmesh's cell is finalized (`finalize-navmesh`; its questions `split-tjunctions`, `empty-navmeshes`, `clockwise`, `grid`
are passed through). `--from` is the plugin that holds the navmesh (the Dropped NAVM Plugin; default the owner of the FormID,
for `undelete-navmesh` the plugin that deletes it). First question, `navmesh_patch` (`--patch`, default `ask`; confirming it
answers yes): `explain` lists the steps and writes nothing.

`--patch no`: the document is the Dropped NAVM Plugin (read from the data folder, saved with `--out`, never there): the drop and
a finalize of the cell with the load order before it. The navmesh info map of that plugin is rebuilt. When another plugin's copy of the navmesh is the one the load order uses, a warning says the change has no effect in the game. `patch no` is saved with `--out` (`--out-dir` alone is refused: it is for a patch). Door markers are not moved with `patch no` (the partner doors are other plugins' records). A door of the plugin whose `XNDP` still names the dropped navmesh after the finalize (no door link of the navmesh named it, e.g. the plugin's own door when the undeleted master copy has no link for it) loses the `XNDP` (`doors_xndp_cleared`), as in a patch.

`--patch yes`: the document is a new, empty plugin (the CLI makes it; a plugin that has records is refused, `patch_not_empty`),
saved in `--out-dir` under the name the op chose (`patch_name`, also `--out`). Steps, as built:
1. The Override Plugin is the plugin that holds the winning later copy of the navmesh (if any). The Compiled Masters are the base
   masters present, the Dropped NAVM Plugin and the Override Plugin with their masters, in load order.
2. The Relevant CELLs are the navmesh's cell and, outdoors, the orthogonal neighbours that exist (interior: the cell only). The
   Necessary Records are the live winning navmeshes in them and the load doors: references whose base is a DOOR and that have a
   teleport, found by position (a persistent reference stored under the world's persistent cell counts where it stands; so does one
   whose partner's teleport marker lies in the cells). The whole load order is scanned for the plugins holding them: the plugins that
   hold a winning navmesh or load door there, and those that win a Relevant CELL or the world record (the context records the patch
   carries). Only the Dropped NAVM Plugin and the Override Plugin hold them: nothing is asked (`scope_branch` 2.4). Other holders that
   are all among the Compiled Masters: the same (`2.4-compiled`). Other holders that are not: the question `patch_scope` (`--scope pair`:
   the Compiled Masters are the Scoped Plugins; `load-order`: and the holders with their masters; confirming answers load-order), 2.5.
   A pair patch that carries a context cell from an older plugin than the load order's winner names it (`cells_older_than_load_order`,
   a warning): loaded last, the patch would revert that plugin's cell data.
3. Masters are added in load order before anything is copied.
4. The name: `<Dropped>-<Override> patch.esp` (`<Dropped> patch.esp` with no override; `<Dropped> LO NAVM patch.esp` for load-order),
   80 characters at most with the extension. Longer: camel case with the spaces removed, then every base name loses the same number
   of characters from its end (`name_camel_cased`, `name_truncated_by`; none left: `patch_name_too_long`). A name that exists in
   the data folder or `--out-dir` is the question `patch_name_numbered` (adds " 2", " 3"); a given `--name` that exists is `patch_name_exists`.
   A base name that already ends in " patch" loses it (the name adds its own). `--name` is a file name (a folder in it is `bad_op`; one
   with no plugin extension gets `.esp`).
5. The winning versions (among the Scoped Plugins) of the Relevant CELLs are copied as context.
6. The navmesh itself is copied from the Dropped NAVM Plugin, never from another plugin's copy; then the other winning navmeshes of the cells and the load doors.
7. Each door's winning partner and the cell the partner stands in are copied (`destination_cells`).
8. Whatever else the finalize needs, it copies from the Scoped Plugins itself; `step8_added` lists those records.
9. The drop (every vertex down by one amount, worked in double so the lowest is exactly -29999 and none is below it). Doors whose `XNDP`
   names the dropped navmesh (whichever plugin's copy wins) are copied into the patch (`doors_naming_dropped_navmesh`). Door markers:
   a load door whose marker (the partner door's XTEL position) lay on the navmesh, as the load order's winning copy had it or as the
   Dropped NAVM Plugin's copy had it, and now lies on no other live navmesh of the cell, gets a new one (`door-markers fix`, the default;
   `door-markers report` only lists such doors in `doors_needing_marker_fix`, with a warning). The new marker comes from the placement
   procedure: steps of 25 units straight away from the door, at most 12 (300 units), on ground that is free of placed objects, near a
   live navmesh of the Scoped Plugins and within the door search window finalize uses. The partner door is copied into the patch when it
   is not there, its XTEL position and heading are written, and each move is reported in `door_markers_moved` (door, partner, before and
   after position and heading, distance, steps). A door for which no place was found (or whose partner or base cannot be read) is in
   `doors_for_manual_handling` with the reason, and a warning; the op still succeeds. A door with no marker place in the search's range (12 steps of 25 units, 300 units out from the door's front) gets no marker and is refused with the range named, for one of two reasons: `no_floor_in_range` when NO step has a floor (no collision object over the point that reaches below the search's start, no live navmesh surface at the door's height, outdoors no land), `detail` "no floor within 300 units in front of the door ..."; `no_live_navmesh_in_range` when floors exist but no step has a live navmesh (the dropped one is not live) under the point at the floor's height, `detail` "no live navmesh within 300 units in front of the door: there is a floor, but ..." (a kit-piece cave or mine cell whose only navmesh is dropped is this case, not "no floor"); `range_units` 300 in both (the number is the search's own step times its maximum steps, not a separate setting). A portal-type load door (a walk-into door: see below) is never placed: it is in
   `doors_for_manual_handling` with the reason `portal_door` (and a `detail`). The navmesh's cell, and the cell a moved marker
   lies in when that is another, is then finalized in the patch (it reads the Scoped Plugins and the patch only), which links the door
   and rebuilds the navmesh info. A door whose XNDP still names the dropped navmesh after that (its marker is on no live navmesh) loses
   the XNDP (`doors_xndp_cleared`). The navmesh info entry of the dropped navmesh keeps the old island data otherwise (it says where the navmesh was), so the island data
   is made again for it (`island_data_box_only_for`): in a cell whose navmeshes overlap, the island section holds the box of the navmesh's triangle vertices at the new height
   (the box is the Creation Kit's to the bit) and no outline (0 triangles, 0 vertices); a warning says that the simplified outline of an overlapping cell is not reproduced (box only). `island_data_box_only_for` and that warning are given only for a navmesh that actually took this path: finalize reports them (`finalize.navi.island_box_only`) and the drop copies the list. A drop in a cell where nothing overlaps (the dropped navmesh is the only one of its cell, or the navmeshes do not overlap after the drop) reports none.
   The other navmeshes of the cell keep what they hold. A cell whose navmeshes no longer overlap gets the plain box sections, as finalize makes them.
   Which side of the door the walk goes to: THE side the door's existing marker is on (the marker is very reliable: the side of the door's plane it lies
   on, more than 1 unit off the plane). Only when the marker lies on the plane or is missing does the door's own local +Y decide (fallback).
   Outdoors the first step's ground is the landscape (LAND heights). Indoors there is no landscape and no fixed offset below the door: at each step
   the search starts at the door's z (its reference position, exactly; no offset) and goes DOWN; the first
   placed reference with collision that is met is the floor, and the marker stands on top of it (the free-space, raise and door-triangle checks run
   from that floor). When no collision box is met at a step, the surface of the live navmesh under the step is the floor (the triangle plane nearest
   the door's z, within 150 units; a door's origin can lie below the floor it opens onto), reported as `floor_source` `navmesh` (no floor reference);
   DEVIATION from "going down from the door's z", for the user to confirm: this fallback also looks ABOVE the door's z (the nearest plane wins, so an upper level 100
   above can beat a floor 120 below); the three placed mine doors use a plane 2 to 16 units above the door's origin; a box that reaches below and above that surface over the marker's footprint is the floor piece itself (one collision object for floor, walls and
   ceiling) and neither lifts nor blocks the marker. A step with neither a floor box nor a live navmesh surface, and no collision object over the point either, is `no_floor`; a step with a collision object over the point (a kit piece) but no live navmesh at the floor is `no_navmesh`. A reference counts as having collision when its mesh has a solid collision object
   (the NIF library's collision section: `--door-marker-collision auto`, the default, uses it indoors); a base with no model or whose mesh has no
   solid collision object (lights, clutter with dynamic collision, effects, markers) does not count; a mesh that cannot be read falls back to the
   base's OBND box. Each moved indoor marker reports its floor reference and `floor_source` (`nif`, `obnd` or `navmesh`). Limits of the procedure: the NIF library
   gives the BOUNDS of each solid collision object, not its triangles, so a mesh whose collision is one object for floor and walls together (cave and
   mine kit pieces) has a box that reaches over the room and no box is "met going down": the navmesh stands in for the floor there (measured: Skyrim.esm cell
   03B698, 4 of 4 doors placed, 15 to 52 units from the game's marker. The fourth, Update.esm:002FC9, is a door whose base has an all-zero OBND: with no thickness to compare, the plane normal is the door's local Y (the way it faces, here heading 4.82, toward -x), and the visible side is the one its existing marker is on (40.0 units along the heading, 0.1 to the side); the walk goes that way, away from the door, and the live navmesh under the door (Skyrim.esm:0A3DBF) places it at step 1, 15 units from the game's marker. Before this the tie chose local x, so the steps ran along the wall (+y), perpendicular to the marker's direction, and found nothing. With ccEEJSSE003-Hollow.esl in the order its override of the partner Update.esm:002FCC moves that marker to the far side of the NavCut volume Update.esm:002FCE (294.7 units out; the volume is an XPRM primitive, skipped like every primitive, so it plays no part) and the marker is placed on the door's side of it. With the cell's one navmesh (Skyrim.esm:0A3DBF) dropped the mine's kit pieces are still a floor in front of the door (12 steps: 9 `no_navmesh`, 3 `no_floor` past the cell's pieces), no live navmesh is left, and the door is refused with `no_live_navmesh_in_range`; houses and halls whose floors are separate statics, 5 of 5 within 66 units of the game's
   marker, same floor level, the same numbers without the old +20 offset). An
   exact floor needs the library to export the collision triangles (the library has them; it has no accessor for them yet). Outdoors the placed objects
   stay OBND boxes by default (`--door-marker-collision mesh` uses the collision bounds there too: measured on six Whiterun doors, 2 placed against 4 with OBND,
   so it is not the default); the OBND box of a building covers its porch and is not solid, so boxes whose half extent in x or y is over
   `--door-marker-ignore-box-over` (default 700; 0 keeps every box) are left out (collision bounds do not make this filter unnecessary: with them and no
   filter 1 of 6 doors was placed). A door whose base has no OBND is left for manual handling when no mesh collision is used for it.
   **Portal-type load doors** (walk-into doors at cave mouths and the like: not interactive, shown in the Creation Kit as large spheres with the root at the centre; their usual marker
   position differs from an interactive door's): the user has not given a rule for them, so none is invented. They are detected and reported as their own class: `doors_for_manual_handling` with
   `reason` `portal_door` (and a `detail`), never placed. The detection criterion is PROVISIONAL, derived from the vanilla masters only (black box: skqe exports of the five masters' DOOR records and
   their references), pending the user's description: the door's base has the Automatic Door flag (`FNAM` flags bit 0x02), or its model is an `AutoLoadMarker` mesh. In the five masters that is exactly three
   bases and no other of the 244 DOOR records: `AutoLoadDoor01` (031897), `AutoLoadDoorMinUse01` (0180D8) and `AutoLoadDoorHiddenMinUse01` (0351EB), flags 2, 10 and 14, model `AutoLoadMarker01.nif`, OBND
   1200 x 1200 x 256. 315 load door references use them (Skyrim.esm 248, Dawnguard 41, Dragonborn 21, Update 5; 289, 21 and 5 by
   base). Their marker (the partner's `XTEL`) lies a median 653 units from the partner door (quartiles 630 to 688, 5th percentile 184, 95th 783) against a median 64 (quartiles 48 to 93) for the 1,681
   ordinary load door references; of the ordinary ones only six have a marker 450 to 1000 units off. 298 of the 315 have a portal-type partner. Not established: which of them stand at a cave mouth outdoors
   (the cell type was not tabulated), and whether a mod's walk-into door always carries the flag or the model. Checked afterwards against the user's load order (940 DOOR copies) and a sample of mod archives: the flag occurs only on `AutoLoadMarker01` bases (the three vanilla ones and three mod ones, no false positive); but the distance evidence is vanilla placement only: the markers of two mod portal doors lie a median 316 and 334 units from the partner (16 and 21 references), not about 653, so a rule must not key on the distance. Effect-model teleport doors of some mods were not measured.
10. Cleaning: a record the patch holds that is identical to the last copy among the patch's masters (not only to the defining master) is
   removed (`identical_removed`; a cell that still holds a changed child stays), then the records identical to their defining master
   (`clean-itm`). A navmesh the cleaning removed takes its navmesh info entry (NVMI) out of the patch's NAVI, as the Creation Kit does when it resaves a cleaned plugin (`navi_entries_dropped`); no entry is ever added by it.
11. Masters (`clean-masters`, after the ITMs are cleaned and the navmesh info is written, so a master only a removed record needed goes): a master stays when a record that is left (1) holds a FormID of it, (2) overrides a record the master also holds a copy of, where the plugin's copy differs from the master's (the plugin patches for that master, whether or not the master's copy is the one winning before the plugin; a copy identical to the master's adds no dependency, and a copy that is the very copy of master K is context taken from K (or a revert to K's version): it covers only the masters K itself loads after (K's masters, transitively), any other master with a differing copy stays, since it changed the record and could sort after the plugin; the navmesh info map NAVI never counts here, and its path list steps keep a master by rule 1 only; rule 2 never keeps a master whose order is forced anyway, the five base masters and, for a plugin that is not ESM-flagged, ESM-flagged masters (rule 3 does keep them: its triangle indexes need that version); the copies are compared by decoded values without unused/padding members, without OFST, with FormID owner names case-insensitively and, where one plugin is localized, a text against its string ID as equal; this is the rule, as the user decided: a patch between two mods that only touches vanilla records carries the changes of each mod it overrides a record of, and keeps both as masters, although only the later one was the winner before the patch), or (3) is a navmesh with edge links into a navmesh whose winning copy before the plugin is the master's (the load order up to the plugin; with no load order, the plugin's masters in list order; the triangle indexes are that version's). The steps of the navmesh info map's path list (NVPP) are not rule 3 (user's decision, 2026-11-30: master rule 3 for NVPP is decided from the catalogue alone): the catalogue's NVPP holds, per path, a count and navmesh FormIDs, and per road marker a navmesh FormID and the marker's number (`C-NAVI-019`: 0 up to the marker count less 1), so no step carries a triangle index and the reason for rule 3 (the triangle layout of that master's version) does not apply to it. An NVPP step keeps a master by rule 1 only (a FormID it owns). The plugin's own path list keeps a master for a reason of its own, `nvpp_route` (not a rule 3, no triangle index is involved): after the choices of rules 1 to 3, the list is judged as `check` judges it (C-NAVM-050 to 054: each navmesh a path or marker names, and each hop, against the winners among the plugin and its masters through their own), once against all the masters and once against those that stay; when the second judgement has a finding the first has not, a route that is valid only over a master's copy of a navmesh, the masters that fix it are put back (an irredundant set), and `masters_kept` names each with `reason` `nvpp_route`. A master that is still present as a master of a master the plugin keeps is not needed for this (the view is the same without it), which is why the real Y1 case (`drop-navmesh` of `Skyrim.esm:0E8687`, scope pair) still ends with 6 masters. `"winners":false` does not look at it; a plugin with a path list and no data folder is refused (`needs_data`) like the other winner rules. A master is also kept by rule 3 when its copy is the winner among the plugin's own masters (through theirs) of a navmesh the plugin's navmeshes link into (the view the navmesh ops judge by). The navmesh ops (drop, undelete, delete) judge by that view alone, so a plugin the patch does not have as a master cannot take the master's place; `"winners_among_masters":true` asks a plain `clean-masters` for the same. Context copies identical to the master's (cells, the world record) keep nothing; the navmesh info map, which the op rewrites, keeps a master only by rule 1 (a FormID it owns) and, for its path list, by `nvpp_route`. Rule 2 reads the masters' files only, so it does not depend on `--load-order` (the same plugin gets the same masters in any load order); rule 3 does. The result lists each kept master in `masters_kept` (`master`, `rule` 1/2/3, or 4 with `reason` `nvpp_route`, and an `example` record);
   `masters_kept_for_overrides` is the part kept by rule 2 or 3 only (nothing in the patch points at it). A plain `clean-masters` on the patch (with `--data`, and `--load-order` if the patch is placed in one) applies the same rules and keeps them. `check --fix` passes `--data` (and `--load-order`) through to its `clean-masters`; without `--data` it uses `winners:false` and prints a note saying so. Without `--data` a plugin that overrides a record of a master, or has navmesh links is refused (`needs_data`: give `--data`/`--load-order`, or `"winners":false` to judge by FormIDs only, the old rule); a plugin where rules 2 and 3 cannot matter is cleaned without data. A master whose file cannot be read, or a plugin of the load order that cannot be read when rule 3 walks it, keeps the masters concerned with a warning. A plugin that is not in the load order is judged with the whole list before it (a note says so). Winners are looked up once per record against cached master lists (the candidate masters are asked first, so a plugin none of whose unused masters holds its records costs one lookup each).
Then the patch is ESL-flagged when it qualifies (it holds overrides only; `--esl no` leaves it).

The road path list (NVPP) is re-routed around the dropped navmesh (section "Road paths (NVPP)" below): every path through it is mended in the plugin's `NAVI` (one is made when the
plugin has none), and `navmesh_op.nvpp` lists each change. A road marker on the dropped navmesh, or a path for which no route exists, is the question `nvpp_route`.
A plugin that is in `--load-order` but not in the data folder (the document, when it is a file being edited elsewhere) cuts the load order there: the plugins after it are not read
by the finalize, and it is not reported as missing (its own masters are still read when plugins.txt lists them after it). Where the cut falls depends on the document's group: a document in the masters group (an .esm, an .esl, or the ESM flag) loads after the masters-group plugins plugins.txt lists before it and before those it lists after it, and every plugin outside the group loads after it; a document outside the group loads after the plugins outside the group that plugins.txt lists after it, and the masters-group plugins load before it. What loads after the document is not read. A plugin's name in a master list or a report is the one Skyrim.ccc and plugins.txt spell (the loader gives the file system's spelling, and a Creation Club file can be in lower case on disk while
Skyrim.ccc has it in mixed case: `ccEEJSSE001-Hstead.esm`); a name neither lists keeps its own spelling when it has a capital letter, else the file system's.

**Differences from the Creation Kit, on purpose**: the Creation Kit's own drop leaves a door's XNDP naming the dropped navmesh when that door was not in the winner's door-link table; here every such XNDP is taken off or relinked (`doors_xndp_cleared`). The Creation Kit never moves teleport markers; the door-marker fix is an addition (`--door-markers report` turns it off).

**Undelete**: the deleted flag goes and the navmesh is filled again, record and all, from the last version before it among the plugin's
masters (through their masters) that is not deleted (`undeleted_from`; the record header, form version and flags included, is that copy's); a navmesh new in that plugin has none: `no_master_copy`
(use `delete-navmesh`). `not_deleted` when it is not deleted; drop of a deleted navmesh: `deleted_navmesh`. Then the drop above. Its
entry is back in the navmesh info map when the cell is finalized (and leaves a plugin's list of deleted navmeshes, NVSI).

**Delete** (a navmesh the plugin made; an override: `not_owned`, use drop): the navmesh's record is removed, with every reference in
the plugin: edge links to it in the plugin's navmeshes (the last link takes the freed place), the `XNDP` of doors that name it, its
navmesh info entry and the list entries that name it. No deleted record is left and the next object ID is as it was. Routes in the
path list (NVPP) through it are re-routed before anything else is touched (section "Road paths (NVPP)"; a road marker on it, or a path no usable navmesh bridges, is the question `nvpp_route`, and `nvpp_paths_naming_navmesh` says how many paths named it). What other plugins of the
load order hold of it (links from navmeshes in the cells around, `XNDP`s, info entries) is listed in `external_references` and not
edited. Then the cell is finalized in the plugin.

The result's `navmesh_op` holds the report (all names above), `finalize` the finalize report.

## Primitive navmesh ops: `add-triangles`, `remove-triangles`, `flip-triangle`, `set-navmesh-geometry`, `add-navmesh`, `trim-navi`, `remove-navi`, `move-record`

Small pieces a test input or a repair is built from. Each changes one record (or the `NAVI`), writes only bytes of that record, and says in the result's
`stale` what is left for `finalize-navmesh` (the grid, the cover list, portals other navmeshes hold into triangles that have another index now, the
doors' `XNDP`, the navmesh info entry). `navmesh_op` holds the op's own report. A navmesh is named by `form` (`Owner.esm:XXXXXX`). Vertices are
`{"x":..,"y":..,"z":..}` or `[x, y, z]` (float32). A triangle is `{"v":[a,b,c], "slots":[s0,s1,s2], "flags":N, "cover":N}`: `slots` are neighbour triangle
indices (`null` or 65535: open); `flags` is the 16-bit flag word, whose bits 0 to 2 say that the slot of that edge is an edge link index (door flag
0x400, preferred 0x40, ...); `cover` the 16-bit cover word. A refusal changes nothing.

```
{"op":"add-triangles","form":N,"vertices":[..],"triangles":[..]}
```
Appends the vertices, then the triangles. A vertex index may name an existing or a new vertex; a slot may name an existing triangle or one of the new
ones (its index in the finished navmesh). Reciprocal slots of existing triangles are not set. The grid and the cover list are not touched (stale).
Refused: `bad_geometry` (an index out of range, a value over 16 bits, more than 65535 vertices or triangles, a link bit whose index is not in the
link table), `bad_op`. Result: `first_new_vertex`, `first_new_triangle`.

```
{"op":"remove-triangles","form":N,"triangles":[i..],"prune-vertices":true}
```
Takes triangles out; the others keep their order and are renumbered down. A neighbour slot that named a removed triangle is open, the others follow. The
edge links of a removed triangle go (the table keeps no gap: the last entry takes the place, as finalize removes links), its door links go, the other
door links follow the renumbering. The cover list and the grid cells keep what they still name, renumbered (bounds and divisor as they were). Vertices
no triangle uses go only with `prune-vertices` (the others are renumbered down). `navmesh_op`: `triangle_map` (was, now), `vertex_map` (with prune),
the counts. `stale`: `incoming_links` (portals other navmeshes hold into triangles that are gone or renumbered; masters and load order searched when
`--data` is given), `door_links` (removed, or renumbered: the door's `XNDP` names the old triangle), `grid`, `cover_list`, `navi`,
`kept_edges_that_lost_their_link` (an edge of a kept triangle named an edge link entry that a removed triangle named too: the entry goes, so that edge is
open now; rare, a shared entry is not what the Creation Kit writes; also a warning). Refused: `bad_index` (a triangle that does not exist or is listed
twice), `bad_op`.

```
{"op":"flip-triangle","form":N,"triangle":i,"mode":"ck|full"}
```
Reverses a triangle's winding. `ck` (default) does what the Creation Kit does when it saves a clockwise triangle: entries 0 and 1 trade places (the first
two vertices, the first two slots with their link bits, the cover fields of edges 0 and 1, each turned: the 2-bit second part's values 1 and 2 trade
places, cleared when the low nibble is 0 or 1); slot 2 stays, so the neighbours no longer sit on the edges they belong to. `full` keeps every slot on its
own edge: vertices (v1, v0, v2), slots (s0, s2, s1), link bits likewise, the cover field of edge 0 turned, the field of edge 1 cleared (the new edge 1
is the old edge 2, which has no field: `cover_lost` says when a field was dropped). Neighbours' slots name the triangle, not an edge: they need nothing.
The cover rule of `full` (edge 0's field turned, edge 1's dropped) is inferred from what `ck` does; no Creation Kit output shows a geometry-true flip, so it is
not verified.

```
{"op":"set-navmesh-geometry","form":N,"vertices":[..],"triangles":[..],"edge-links":[{"type":0,"navmesh":F,"triangle":N}..],"door-links":[{"triangle":N,"door":F,"crc":N}..],"cover":[i..],"grid":"build|empty|keep"}
```
Replaces the NVNM's geometry wholesale and keeps its 16 header bytes (version, crc, parent world, grid or parent cell). `grid` says what becomes of the
grid: `build` (default) makes it by the Creation Kit's rule (`safe-grid` for the superset) and the cover list too unless `cover` is given; `empty` writes an
empty 12 x 12 grid (cell size 4096 / 12, the cell's bounds for an exterior navmesh, x and y of the vertices for an interior one, z of the vertices) and an
empty cover list unless `cover` is given: what a navmesh looks like that the Creation Kit has not saved yet, for test inputs (the grid and the cover list are
what the Creation Kit rebuilds when it saves); `keep` leaves the grid bytes the navmesh has (they may name triangles that are not there) and rebuilds the
cover list unless given. A flagged edge's slot is an index into `edge-links`.
`crc` of a door link defaults to the constant every door link holds. FormIDs of links must name this plugin or a master (`master_missing`). `stale`:
every portal into the old triangles, the doors' `XNDP`, the info entry.

```
{"op":"add-navmesh","cell":C,"vertices":..,"triangles":..,"edge-links":..,"door-links":..,"cover":..,"grid":"build|empty","objectId":..,"navi":true,"crc":N,"compressed":true}
```
A new NAVM in the temporary children of cell C: an interior cell, or an exterior cell with a grid position (a master's cell is copied in as an override
first, from `--data`). Header: version 12, the key crc 0xA5E9A03C every Bethesda navmesh holds (`crc` overrides), the parent world and the grid position
(y, x) or the parent cell. Geometry, `grid` (build or empty; `keep` is refused: a new navmesh has no grid to keep) and `cover` as in `set-navmesh-geometry`. FormID, record count and next object ID are add-record's;
the record is compressed as navmeshes are (`compressed: false` to leave it). With `navi` its info entry (`NVMI`, no island bounds) goes into the plugin's
`NAVI`. When the plugin has none, the `NAVI` is an override of the one the last of the plugin's masters that has one holds (needs `--data` and
`--load-order`), cut to its `NVER`, its path list `NVPP` (kept as the master's `NAVI` has it, as finalize-navmesh keeps it; not recomputed) and this entry (`NVMI` and `NVSI` of the master's `NAVI` are not this plugin's). No master is added because of
it: a master the copy brought in only for what was cut is taken out again (the change list shows both), a master the record itself needs (the file whose
`NAVI` it overrides, or a file its `NVPP` names) stays. A plugin none of whose masters has a `NAVI` is refused (`not_found`). Refused: `bad_parent` (the persistent cell,
or no grid position), `bad_geometry`, `not_found`, `needs_data`. Result: `navmesh` (the new FormID; also `newForm`).

```
{"op":"trim-navi","keep":[N..],"nvpp":"drop|keep"}     {"op":"remove-navi"}
```
`trim-navi` cuts the plugin's `NAVI` to its `NVER` and the info entries of the navmeshes in `keep` (in the order the `NAVI` has them, not the order of `keep`; an empty list keeps none); `NVPP` goes
unless `nvpp` is `keep`; `NVSI` always goes. Navmeshes in `keep` with no entry are listed (`kept_not_found`). `remove-navi` removes the plugin's `NAVI`
record (remove-override's rules). Both: `not_found` when the plugin has none.

```
{"op":"move-record","form":F,"before":G | "after":G | "to":"first|last"}
```
Changes a record's place within its group (a top group, a block, a cell's temporary children, ...); a cell, world or topic takes the group of its
children with it. G must be in the same group (`not_same_group`). Nothing changes when it is there already. A world's persistent cell is refused
(`bad_op`): it stays the first thing in the world's children, as the Creation Kit writes it. `position_was` / `position_now` count the records of the group,
not the groups between them.

**Disconnected parts: skqe-w never splits them.** A group of triangles of one navmesh that shares no edge (no two vertex indices) with the rest is a disconnected
part. When the Creation Kit saves a navmesh with several, and every edge of the navmesh is consistent, it splits them into separate navmeshes with new FormIDs.
skqe-w does not do that split (there is no `split-disconnected-parts` op and no option for it in `finalize-navmesh`), and it **ignores multi-part navmeshes in
the ops, clean and dirty alike** (user decision: they exist in the wild with no known side effects, and the split happens only if someone later re-saves in the Creation Kit, so it is not a clear
and present danger): `finalize-navmesh`, `drop-navmesh`, `undelete-navmesh` and `delete-navmesh` write every navmesh they write as it is, with no refusal and no warning about
disconnected parts, for the navmesh being dropped and for every neighbour alike. (The earlier `clean_disconnected_parts` refusal and the multi-part warnings are gone.)
The check rule C-NAVM-055 reports the clean multi-part navmeshes as information only (severity info; `check`, `navmesh-report`, `navmesh-world`). The `disconnected_parts` report of finalize stays
as data (kept, since it costs nothing and says what the Creation Kit would do): `pieces`, `ck_would_split`, and what the Creation Kit would make of each part (`stays`, `new_navmeshes` with their triangles and vertices as original
indices and the Creation Kit's FormID rule, the plugin's next object id + 0x5100). Not observed (`disconnected_parts_unverified`): which of two coincident
single-triangle parts gets the lower FormID (one case numbers them the other way round from the rule here).

## Road paths (NVPP): layout, re-route, checks

**Layout** (decoded with the catalogue, `NAVI.NVPP`): a path count (`N * N` for `N` road markers), that many paths (a step count, then the steps: navmesh FormIDs), a marker
count (`N`) and the markers (a navmesh and an index 0..N-1; listed in hash order, not index order). Path number `i * N + j` runs from the marker with index `i` to the one with
index `j`; a marker's own path has one step. What the five masters show (their last `NAVI`: 10 markers, 100 paths, 6,302 steps): every step is a navmesh whose edge link table
(`NVNM`) names the next step (links are one way: the way back is another entry), and none is deleted, dropped or without links. The paths are not the fewest steps (they follow
roads: they hold about twice the share of "preferred" triangles of the fewest-step route), so a path is a cost-based search that the tools do not reproduce.

**What the Creation Kit does** (black box `08-nvpp`, 32 changed paths in two runs, and `17-navmesh-ops` Y1, 12 more): deleting or dropping a navmesh that lies on routes changes exactly the paths through it,
and the new path is the old one with a window around the navmesh replaced (a window of two steps in 30 of 44 cases, up to five steps by up to four), except one pair of paths that is searched again whole (123 steps
became 145). Deleting a road marker's navmesh takes the marker and its 19 paths out and closes the indices up.

**The rule** (`navnvpp::Repair`, `src/edit/nav_nvpp.cpp`). Unusable steps: a navmesh that is deleted (winning record), a record that is not a navmesh, no record at all (or the null reference),
a navmesh with no `NVNM`, one dropped to the bottom (the lowest vertex a triangle uses at or below z -29999: a vertex no triangle uses, such as the sentinels some master navmeshes hold, does not count), one with no edge links on a path of two or more steps. A run repairs only the navmeshes it
made unusable (`drop-navmesh`, `undelete-navmesh` and `delete-navmesh`: the navmesh; `finalize-navmesh`: those it deletes with `empty-navmeshes delete`); what was unusable before is
left to the check. `repair-nvpp` repairs every unusable navmesh the winning list names and also every hop no edge link joins (a hop: two consecutive usable steps whose first navmesh has no edge link to the second; C-NAVM-054).
1. A road marker on an unusable navmesh: the question `nvpp_route`; confirmed, the marker and the paths from and to it go and the other markers' indices close up (what the Creation Kit does).
2. Every other path is mended problem by problem, from its start, until no problem is left that can be mended: a problem that cannot be mended is set aside (and reported) and the path goes on with the next one, so a later bridgeable step
   is never left because an earlier one was not. For an unusable step `b` (not at the path's ends) or a hop: each window (`b`, or the hop, and up to 3 steps either side of it; the steps outside stay) has the step just before it, `a`, and the
   step just after it, `c`; find every chain of the fewest usable navmeshes (0 to 5) that leads from `a` to `c` along edge links (each step's edge link table names the next; a chain does not use a navmesh the path keeps outside the window,
   and only a navmesh the written plugin can name, see below). Of all windows and chains the one that leaves the **shortest path** wins, then the **smallest window**, then the smaller left part of it, then the chain with the
   **most navmeshes `b` was linked to** (its edge links before the run), then the **most road** (the sum of the `preferred_pct` of the info entries), then the **shortest** (approximate positions), then the smaller FormIDs.
   This order was fitted to three Creation Kit runs (below): do not read it as a measured accuracy. A chain of none (`a` links `c` directly) is allowed.
3. No chain of up to 5: for each window the shortest chain of any length is searched over the edge links (a breadth-first search, no length cap), and the whole path is searched again between its markers (fewest steps over usable navmeshes,
   no cap on the navmeshes looked at); the shorter result wins, the detour on a tie.
4. Nothing found: the path is gone on with and every problem left on it is reported (`nvpp.unresolved`: path, navmesh, why, and for a hop the next navmesh) and the op asks `nvpp_route` ("could not be re-routed"); confirmed (or `force`),
   the rest is written and each problem left is a warning. Nothing is ever left silently. A report only says "no route exists" when the search over the whole graph found none; with a limit (`searchLimit`, a test option) it says "within the search limit".

Masters: a re-route never adds a master (the user's decision: the `NAVI` of a plugin is built with what is present). The routes are searched in the graph of the winning copies among the plugin itself and its masters (through their
own), not the whole load order: a plugin's own copy of a navmesh, or its master's, and nothing a plugin outside that set holds. A path those navmeshes cannot bridge is reported (`nvpp.unresolved`) and asks `nvpp_route`, as in 4. There is no `allow-new-masters` option any more
(`masters_added_for_routes`, `needs_masters` and `masters_that_would_open_routes` are gone; whether a route through some other plugin would exist is not said). In a drop / undelete patch the masters are the ones the scope step already added (the winners' plugins of the
navmeshes and doors of the Relevant CELLs). `scope load-order` adds the plugins that hold a winning navmesh or load door in the Relevant CELLs (the cell and, outdoors, its orthogonal neighbours) or win those cells or the world, with their masters; a navmesh a non-master plugin holds outside those cells is not in the graph. A path list copied from a master into a plugin that has none brings the masters it names (`masters_added_for_copied_list`): that is the copy, not a route.

**NAVI is judged on the active plugin.** (User's decision, 2026-11-30: "This must build on the 'active' plugin regardless. We won't be supporting a full load-order NAVI at this time.") What `check` and `navmesh-report` (rules C-NAVM-050 to 054) find, and what the re-route and `repair-nvpp` repair, is the plugin's own `NAVI` (its `NVPP` and `NVMI`) against the navmeshes present in the plugin and its masters (through their own). A later plugin's `NAVI` is never consulted, and there is no load-order-wide `NAVI` view; `nvpp.note` says so in every report. `navmesh-world` judges each member plugin's own `NAVI` against that member and its masters, exactly as `check` does for that plugin. A plugin with no path list of its own is judged as `repair-nvpp` acts on it: the list that wins among it and its masters, for the navmeshes the plugin itself holds a record of (it deletes or drops one the list names, or leaves it with no edge links), so `check` finds what `repair-nvpp` repairs there (the finding says whose list it is). A plugin one of whose masters is not among the plugins read before it (`navmesh-world` with a short list; `check` with a master missing) is not judged for these rules, and it is said.

The graph is the plugin and its masters, as above (the masters of the masters too: their navmeshes are in the graph, and can only be named when the path list is copied). A later plugin's path list is not looked at and not changed. The markers, their indices and the path count stay as they were (except in 1); each path keeps its first and last step. New steps are written as the plugin names them; old steps are written as they were.
Every change is a result `changes` entry (`nvpp-reroute`: path and markers, old steps, new steps) and an entry of `navmesh_op.nvpp.rerouted`: `path`, `from_marker`,
`to_marker`, `at_step`, `how` (`splice` or `search`), `old_steps`, `new_steps`, `why`; `paths_rerouted` counts the paths (a path can have several changes), `paths_unresolved` and `hops_not_linked` the others.
`nvpp_paths_naming_navmesh` and `nvpp_road_markers_naming_navmesh` count the paths and markers that named the navmesh before. The question `nvpp_route` also removes a road marker on the navmesh when one is affected.

**Against the Creation Kit's own re-routes** (test `TestNvppAgainstCk`; `SKQE_FIN_BLACKBOX` and `SKQE_GAME_DATA`): the rule changes the same paths as the Creation Kit (every path it changed, no other) and gives its new path exactly in 39 of the 44:

| run | the Creation Kit changed | exactly the same | same length |
|---|---|---|---|
| `08-nvpp` del-route (navmesh 0FA2A3 deleted, on 24 paths) | 24 | 23 | 23 |
| `08-nvpp` del-marker-c (road marker 0B87DF deleted: 19 paths removed, 8 re-routed) | 8 | 4 | 8 |
| `17-navmesh-ops` Y1 (0E8687 dropped) | 12 | 12 | 12 |

The five that differ: one path the Creation Kit searched again whole (a 145-step route; the rule keeps the old path but for a window of two); four where the Creation Kit replaced four steps with four (its cost favours roads) and the rule
took the shortest chain. Moving "smallest window" after "most road" and "shortest" in the tie-break (option `windowLast`, `SKQE_NVPP_WINDOW_LAST=1` in the test) changes none of the 44: the same 39 match, so the order is kept. Its pick among equal detours (0B87DC against 0B87CA) is the "most road" tie-break. Not tried: a path through two deleted navmeshes; whether a new navmesh that shortcuts a route makes the Creation Kit search every path again (untested, see `08-nvpp`).

**The checks** (`check`, `navmesh-report`, `navmesh-world`): C-NAVM-050 (deleted, error), 051 (dropped, warning), 052 (no edge links, warning), 053 (no such record or not a navmesh, or a list that does not read, error), 054 (a hop no edge link joins, warning). All of them judge a plugin's own `NAVI` against the winning navmeshes among that plugin and its masters (through their own; a plugin with no path list of its own: the list that wins among it and its masters, for the navmeshes it holds a record of); `navmesh-world` does it for each member plugin on its own, so its findings for a plugin are the ones `check` gives for it. A full load-order `NAVI` is not supported. One finding per navmesh and rule (054: per pair of navmeshes): the
first path (and the markers it runs between), how many more, whether it is a marker. A plugin's own path list is judged against that plugin and its masters (a plugin with no list of its own: see above). The five masters: no finding (6,302 steps, every hop linked). On the user's load order (2,769 plugins, read only) the earlier measurement of 21 findings was taken with the whole-list view of the last path list, which is not what the tool does now, so it is not repeated here; `repair-nvpp` on the plugin that holds that list, with no master added for a route: as the plugin ships its masters (Skyrim.esm, Lux - Resources.esp, ...) hold none of the 11 unusable navmeshes' winning copies (eight other plugins win them: TES Arena Legendary Cities AIO, Man Those Borders!, TGC Winterhold - JKs Skyrim patch, Gavrostead and Granite Hill Addon Patch, SexyBanditCaptives, Ryn's Saarthal, ClefJ's Half Moon Mill, Northern Roads - Lux Via patch), so it finds nothing to repair; with those eight as its masters (an experiment copy: what a patch's scope step would give) it re-routes 58 of its 100 paths (136 splices, no whole-path search) and leaves none unresolved.

`repair-nvpp` (`{"op":"repair-nvpp"[,"navmesh":N|[N..]]}`, needs `--data` and `--load-order`) applies the rule to every unusable navmesh the list that wins among the plugin and its masters names and every hop no edge link joins (or only those that touch the navmeshes given), writing the result into the plugin's `NAVI`; the question `nvpp_route` is as above.

## Navmesh integrity: `check` rules C-NAVM-018 to 055, `navmesh-report`, `navmesh-world`

`check` judges a plugin's navmeshes, navmesh info entries (`NAVI` `NVMI`), the road path list (`NAVI` `NVPP`) and doors that name a navmesh with 37 rules beyond the
geometry rules above. They run with the shipped rules (`--rule "C-NAVM-*"` selects them) on the records the plugin holds
itself, judged as the plugin and its masters see them (`--data` is the folder with the masters; without it the rules that look
into the masters are skipped and a line says so). Each finding names the plugin's navmesh (`Owner.esm:XXXXXX`), its cell, and
the triangle and edge indices (`triangle 3 edge 1 and triangle 7 edge 2`). An edge `e` of a triangle runs from vertex `e` to
vertex `(e + 1) % 3`; a neighbour slot holds the neighbouring triangle, 0xFFFF for none, or (link bit `e` set) an edge link table
entry. Every link test compares vertex indices, never positions.

| Rule | Severity | What it finds |
|---|---|---|
| C-NAVM-018 | warning | a triangle that winds clockwise seen from above (its normal points down; a triangle with no area never counts) |
| C-NAVM-019 | warning | two triangles that run their shared edge in the same direction (inconsistent winding) |
| C-NAVM-020 | warning | a triangle whose neighbour has no edge pointing back at it |
| C-NAVM-021 | warning | two triangles that point at each other, but across an edge with different vertex indices |
| C-NAVM-022 | warning | two triangles that share two vertex indices and do not point at each other (a portal, a third triangle or no link all count as not linked) |
| C-NAVM-023 | error | an edge marked as an edge link whose slot is past the edge link table |
| C-NAVM-024 | warning | a portal to navmesh 0, or to a navmesh no info entry names |
| C-NAVM-025 | warning | a portal whose target triangle is 0xFFFF |
| C-NAVM-026 | warning | a portal to a navmesh that is deleted, has no geometry or that no plugin of the world holds |
| C-NAVM-027 | warning | a portal to a triangle past the target navmesh's triangle count |
| C-NAVM-028 | warning | a portal to a navmesh in another worldspace (interior cells are all one: no worldspace) |
| C-NAVM-029 | warning | an info entry that lists navmesh 0, or an id whose entry the map leaves out (deleted or empty navmesh, flag 0x08, listed as deleted): "a portal with no navmesh" (an id with no entry at all is 030) |
| C-NAVM-030 | warning | a connection in the edge list or the preferred list that no edge of the navmesh has a portal to, including an id with no info entry |
| C-NAVM-031 | warning | a portal to a navmesh in the same or a neighbouring cell that the info entry does not list |
| C-NAVM-032 | warning | a cell with several info entries of which fewer than all but one carry island bounds ("should be refinalized") |
| C-NAVM-033 | warning | a door's `XNDP` triangle that has no door link in its navmesh |
| C-NAVM-034 | warning | a navmesh in the deleted-navmesh list (`NVSI`) of more than one plugin's `NAVI` |
| C-NAVM-035 | warning | navmeshes of one cell that lie over one another: the share of a navmesh's triangle centres inside another's triangles in plan view (stacked floors count) |
| C-NAVM-036 | warning | a navmesh held by two master files of which the later one does not list the earlier as its master (needs a load order: `navmesh-world`) |
| C-NAVM-037 | warning | two edges of one triangle that name the same neighbour |
| C-NAVM-038 | error | a door link whose triangle is past the triangle count |
| C-NAVM-039 | warning | the info entry's door list and the navmesh's door links differ |
| C-NAVM-040 | warning | an info entry whose navmesh is missing, deleted, has no geometry or no triangles (nothing else is judged about it) |
| C-NAVM-041 | info | a door link's triangle without the door flag 0x400 |
| C-NAVM-042 | info | two open edges (no neighbour, no link) whose ends are within 0.01 units, with different vertex indices: one edge drawn twice |
| C-NAVM-043 | info | the same within 1 unit (and not within 0.01) |
| C-NAVM-044 | info | two open edges on one line that overlap (a T-junction without a split) |
| C-NAVM-045 | info | two vertices within 0.01 units of each other |
| C-NAVM-046 | warning | two triangles that share an edge and lie on the same side of it seen from above (folded over) |
| C-NAVM-047 | info | a triangle with no area seen from above (twice its x, y area under 0.01; a repeated index is C-NAVM-013's, three points on a line are C-NAVM-016's) |
| C-NAVM-048 | warning | a vertex that a triangle uses beyond 1e7 units from the origin (reported, and left out of every position, grid and area test) |
| C-NAVM-049 | info | the same for a vertex no triangle uses (the Bethesda masters hold such sentinel vertices) |
| C-NAVM-050 | error | the road path list (`NVPP`) of the plugin's `NAVI` has a path (or a road marker) on a navmesh whose winning record is deleted (the game follows the path into a record that is gone and crashes) (`check`, `navmesh-report` and, for each member plugin on its own, `navmesh-world`: the plugin's own `NAVI` against the navmeshes of the plugin and its masters; a full load-order `NAVI` is not supported) |
| C-NAVM-051 | warning | the same for a navmesh dropped to the bottom of the world (its lowest vertex at or below z -29999; the drop also cuts its edge links, so only this rule says so) (`check`, `navmesh-report` and, for each member plugin on its own, `navmesh-world`: the plugin's own `NAVI` against the navmeshes of the plugin and its masters; a full load-order `NAVI` is not supported) |
| C-NAVM-052 | warning | the same for a navmesh with no edge links (or no geometry) on a path of two or more steps (a marker's own one-step path is not judged) (`check`, `navmesh-report` and, for each member plugin on its own, `navmesh-world`: the plugin's own `NAVI` against the navmeshes of the plugin and its masters; a full load-order `NAVI` is not supported) |
| C-NAVM-053 | error | the same for a reference to nothing: the null reference, a FormID no record of the plugin or its masters has, or a record that is not a navmesh (and a path list that does not read) (`check`, `navmesh-report` and, for each member plugin on its own, `navmesh-world`: the plugin's own `NAVI` against the navmeshes of the plugin and its masters; a full load-order `NAVI` is not supported) |
| C-NAVM-054 | warning | two consecutive steps of a path, both usable, where no edge link of the first navmesh leads to the second (one finding per pair; `repair-nvpp` re-routes it) (`check`, `navmesh-report` and, for each member plugin on its own, `navmesh-world`: the plugin's own `NAVI` against the navmeshes of the plugin and its masters; a full load-order `NAVI` is not supported) |
| C-NAVM-055 | info | a navmesh with several disconnected parts and every edge consistent: the Creation Kit would split it into separate navmeshes with new FormIDs if someone re-saves it there; information only, the navmesh ops write it like any other (`check`, `navmesh-report`, `navmesh-world`; one finding per navmesh; a navmesh with an inconsistent edge is not reported: the Creation Kit does not split it) |

Open edges are also compared between the navmeshes of one cell (042 to 044, `tri` the first navmesh's triangle). The cell the game
files an unparented navmesh under (its scratch cell, `Skyrim.esm:000025`) is not paired. A navmesh with no parent cell in the plugin,
or with record flag 0x80000000, counts as being in no worldspace for C-NAVM-028, as a source and as a target.

Plugins are identified by their full path, never by file name. A plugin that is listed is always read from its own path; a master is
found by name in the `--data` folders and then in the plugin's own folder (`navmesh-report` without `--data` has no fixed folder: every plugin finds its masters in its own folder only); a master name found as two files there, or a world
with two plugins of one file name, is ambiguous only when the bytes differ (a copy of the same file is the same plugin); an ambiguity is reported (`plugins_ambiguous`, a skipped line in `check`) and not judged. The info map rules (029 to 031, 039,
040) use the model the Creation Kit's black-box runs give: 030 walks both lists of an entry (the edge list and the preferred list) and reports an id with no info entry the same way; 031 takes a portal listed in either list as listed; 029 is for id 0 and for an id whose entry the map leaves out (the one other source of that line is not known); an entry the map
leaves out (flag 0x08, a deleted or empty navmesh, a navmesh listed as deleted by a NAVI) is judged for nothing. A findings list is capped per
rule and call, and the cap only limits what is listed: the counters in `counts.csv` and the closing row (`N more like these were not listed`, also for the mirrors with `--mirrors`) are exact. A navmesh flagged 0x80000000 is no partner of any overlap or open-edge test (035, 042 to 044).

`skqe-w navmesh-world --plugins <list file> --csv <out.csv> [--member N | --all] [--mirrors] [--flip] [--rule ID,..]` runs these
rules over a whole load order given as a list of plugin paths (one per line, load order): the findings of the last plugin, of
plugin N (0 is the first) or of every plugin, with every navmesh, cell and info entry taken from the winner in the whole list (only C-NAVM-034 and 036 look at the order of the files). `--mirrors` keeps a finding that is the same as an
earlier one seen from the other triangle (C-NAVM-019 and 022 are found from both triangles); `--flip` judges the links of the mesh
as a Creation Kit save leaves it after it turns every clockwise triangle over (first two vertices, slots and link bits trade places).

`skqe-w navmesh-report <plugin|folder|--list file>... --out <folder> [--data <folder>]... [--shard i/n] [--no-overlap] [--no-rules] [--cap N]`
writes tables for many plugins, each judged with its masters (searched in the `--data` folders, then the plugin's own folder) and
counting only the records the plugin holds itself:

- `item1_navi_connections.csv`: `NVMI` connections (edge and preferred-edge lists) between navmeshes in cells that do not touch.
  Classes: `adjoining_orth`, `same_cell`, `diagonal`, `dist2plus`, `other_world`, `interior_exterior`, `interior_other_cell`,
  `unknown_position` (an exterior cell no CELL record of the world gives a grid position, and the navmesh key and info entry do not either: a deleted copy takes the position of the master's copy), `unresolved` (the target's cell is in no file read). Only the non-adjoining, unknown and unresolved ones are listed; all are counted.
- `item2_portals.csv`: the same classes for the edge link table of each navmesh's `NVNM`.
- `item3_empty_navmeshes.csv`: deleted, no `NVNM`, zero vertices, zero triangles, undecodable.
- `item4_disconnected_parts.csv`: navmeshes with two or more disconnected parts (triangles joined by a shared pair of vertex indices), triangles per part, portals per part,
  and the number of components when one shared vertex joins, and whether the Creation Kit would split them when it saves (`ck_would_split`: only a navmesh with no
  inconsistent edge is split; the three kinds of blocking edge are counted: an open slot where another triangle shares the vertex pair, a slot naming a triangle that does not
  share it, two triangles running a shared edge the same way). The counters `i4.multi_part_ck_would_split` / `_would_not_split`, `i4.multi_part_blocked_<kind>` and
  `i4.single_part_blocked` carry the totals.
- `item5_overlaps.csv`: pairs of navmeshes of one cell (at least one held by the plugin) and pairs of disconnected parts of one navmesh that lie
  on one another. A vertex screen (count of a's vertices inside one of b's triangles in plan view, and within 1, 2, 8, 16, 64 units of its
  plane) both ways; for a pair with a vertex within 64 units, the exact plan area of a within N units of b and the other way round
  (clipping, N = 1, 2, 8, 16, 64), the plan overlap at any height, the mean and largest vertical gap. Class: `exact_copy` (same vertex set within 0.01),
  `near_duplicate` (90 percent of each within 2 units), `partial_overlap`, `stacked_layer` (overlapping in plan view, nearly nothing within 64 units),
  `touching` (counted, not listed: under one square unit of overlap).
- `findings.csv` and `counts.csv`/`totals.csv`: every rule's findings (at most `--cap` per plugin and rule) and exact counters.

## Mod profile and bash tags: `profile`

`skqe-w profile <plugin|folder>... [--list file] [--data <folder>]... [--load-order plugins.txt] [--json | --csv] [--out <folder>] [--bash-tags-csv <file>] [--shard i/n] [--threads N] [--tag-lists ordered|unordered] [--tags-compat analyzer] [--base-copy winning|defining] [--include-bethesda] [--pending-mb N] [--no-itm] [--no-tags] [--tags <csv>] [--itm-masters <folder>] [--evidence N] [--ccc <Skyrim.ccc>]`
is read only (it never writes a plugin or a Data folder). Per plugin it answers, from the records:

1. New records (a FormID that names the plugin itself) against overrides, per record type; how many new records are placed references
   (REFR, ACHR, PGRE, PMIS, PBEA, PFLA, PCON, PBAR, PARW, PHZD), and in which cells (interior or exterior, with the world). An override
   of a record its owner master does not have (the plugin adds it under that master's index) is `injected`; it counts as a new record
   for the references and for "only overrides".
2. Whether it only overrides, with the fractions.
3. The record type histogram, and whether the commonest type holds more than 50, 75 or 90 percent of the records.
4. For each overridden type, the set of fields each override changes against the copy it overrides: the winning copy among the plugin's
   own masters: the last copy in load order (`--load-order plugins.txt`; the master list is not always in load order, and without the option its order is used; a master of a master is reached through the master that lists it). `--base-copy defining` compares with the owner master's own copy instead. A field is
   a path such as `ACBS.Level`, `DATA.value`, `KWDA`; FormIDs compare by what they point at; an unread localized string is no change. A
   subrecord in one copy only or listed a different number of times is one path (its signature); `<flags>` is the record header flags
   (not the compression bit). The sorted set of paths is the override's signature. Per type: the commonest signatures with their share
   of the type's resolved overrides, `(identical)` for no change, and the focus flags: a type is focused at N (75 or 90) when it has at
   least 3 changed overrides and one signature covers N percent of them, or the fewest signatures that cover N percent change at most 3
   different fields.

Also: the masters with their kind (`bethesda`: the five base masters, or a name that is not in Skyrim.ccc is `mod`; `cc`: listed in
Skyrim.ccc, found beside the Data folder or given with `--ccc`; without that file a name that starts `cc` and has `sse` and a digit is
`cc`), ITM by the cleaning rules (`itm`; needs every master) next to the profile's own "identical to the winning copy" count, deleted
records, how many records of which masters it overrides (`patch_like`: records of two or more non-Bethesda masters), the bash tags and
a rule-based category (`profile` prints the rules in `CategoryRules()`).

An override whose copy to compare with may be in a master that is missing and loads after the copy found (or may have supplied the record), or in an ambiguous master, is `base unknown`: it is counted (`base_unknown`), listed in `unresolvedSamples`, not compared and never tagged. A master name with a path in it is not looked for.

Masters are looked for in the plugin's own folder, then in the `--data` folders. The same file name found as two different files is
reported (`mastersAmbiguous`, `masters.csv` note, stderr); the first is used and the other is never swapped in. `--itm-masters` makes
the ITM check look for masters in that folder instead of next to the plugin. With `--load-order plugins.txt` and `--data`, and no
plugin named, every plugin of the game's load order is profiled.

The plugins are profiled by one `Profiler` per thread (`--threads N`, default one per core up to 16, always 1 with ITM) and written in input order, so the tables do not depend on the thread count; `--list` and `bash-tags` share the runner in `src/bash_tags_run.h` (`RunProfiles`, `ReadPluginList`).

Speed. The workers share one master cache (`src/master_cache.h`): each master is opened and indexed once, every thread reads the same immutable plugin, and
the cache is bounded by an estimate (`Options::masterCacheBytes`, 3 GiB; the least recently used master nobody holds goes first; a file that cannot be opened is not
remembered, one that opens but is no readable plugin is; the key is the path, so a cache kept across runs does not notice a master changing on disk). The biggest files (by size on disk) are
started first so the long plugins do not end the run, while the sink still gets the results in input order: the finished profiles waiting for an earlier
one are bounded by their estimated bytes (`Options::maxPendingBytes`, 1.5 GiB of `EstimateBytes`; `RunStats::maxPendingBytes` reports the most held): at the bound the workers start only the
file the sink needs next (when it is not started), else they wait for it (it is running, so the wait ends); no worker waits for a file nobody is running. The executables allocate with mimalloc (CMake option `SKQE_MIMALLOC`, AUTO by default: on when it can be fetched, off with a
warning when not; ON fails the configure instead; OFF is the system allocator; it replaces `operator new` / `delete` only, static, no CRT DLL; OFF gives the
system allocator and the same results).

Skipped plugins. Three kinds of plugin are not scanned as subjects (`src/plugin_skip.h`); the decision reads only the TES4 record:
- the 80 Bethesda plugins (the five base masters and the Creation Club plugins), by file name against `data/bethesda_plugins.txt` (lower case, one per line;
  `--include-bethesda` scans them). They stay usable as masters, and Creation Club masters keep their kind in the masters table;
- a Bashed Patch: TES4 author exactly `BASHED PATCH` (as Wrye Bash tests it), whatever the file is called, always (also with `--include-bethesda`). A plugin only named
  `Bashed Patch, N.esp` whose author differs is scanned and noted;
- a plugin whose TES4 description holds a Wrye Bash block `{{BASH:Tag1,Tag2,...}}`: the author's tags win and the records are not read, except for the old names Wrye Bash split (below). The block is found the
  way Wrye Bash finds it (`{{ *BASH *:([^}]+)}}`, any case; the first match counts; an empty body is no block; a block may start inside a run of braces; the text is
  split at commas, each name stripped of blanks). Wrye Bash's code is the oracle for what its names mean; each name is one of:
  - a current SSE tag (`data/wrye_bash_sse_tags.txt`: its 74 tags, whatever bash tag table the run uses): the author's tag, kept without detection, source `description`;
  - a deprecated tag, removed by Wrye Bash with no successor (`Merge`, `ScriptContents`): not carried forward, reported;
  - an old name with one successor (18 of them: `Actors.Perks.*`, `Body-*`, `C.GridFlags`, `Derel`, `Eyes*`, `Hair`, `Npc.EyesOnly`, `Npc.HairOnly`, `Voice-*`): a pure rename, Wrye Bash treats it like any other alias, so the successor is emitted in place
    (source `description`, evidence `renamed from <name>`) and the rename is reported; a successor that is not an SSE tag (`R.Hair`, `R.Eyes`) is dropped and reported as unknown;
  - an old name Wrye Bash split into several tags (7: `Invent` -> `Invent.Add`, `Invent.Remove`; `InventOnly` -> `IIM`, `Invent.Add`, `Invent.Remove`; `Factions` and `Actors.Factions` -> `Actors.Factions.Add/Change/Remove`;
    `Relations` -> `Relations.Add`, `Relations.Change`; `R.Relations` -> `R.Relations.Add/Change/Remove`; `NpcFaces` -> `NPC.Eyes`, `NPC.Hair`, `NPC.FaceGen`): the old name is not carried forward and is reported. The plugin is scanned (the run's bash tag
    table, rules of the successors that are SSE tags only) and only the successors the scan finds are emitted, in Wrye Bash's order where the old name stood, source `detected (split from X)`; the author's block does not decide them. A successor the author
    also wrote as a current name stays the author's and is not scanned for. No SSE successor (`NpcFaces`, `R.Relations`) means nothing to scan. Without a bash tag table (`--no-tags`) nothing is scanned and the split name is reported "not scanned". With
    `--tags-compat analyzer` the scan uses the analyzer table's rules for those successors (its table has no `Actors.Factions.Add/Change/Remove` or `Relations.*`, so those are never found) and its substring writer rule is not applied to a described row;
  - anything else (unknown, `IIM`, a lower-case `invent`, `-Names`): dropped and reported. There is no removal prefix in a description (a leading minus belongs to the BashTags files).
  A block with nothing left, such as `{{BASH: }}`, is the author saying "no tags" (a split name still scanned for counts as a name left).
A skipped plugin has no row in the `--bash-tags-csv` / `skqe bash-tags` file, except a described one, whose row is its tags as resolved above (in the order written, a renamed name in place, a split name's detected successors where it stood; the BashTags.csv layout is unchanged). In `--out` the plugins table
has a row for every plugin with the columns `skipped` (the reason: `bethesda plugin`, `bashed patch`, `tags in description`), `tag_source` (`description`) and four columns for the description's names, before `seconds`: `deprecated_tags` (removed names, `;` joined),
`split_tags` (split names, `;` joined), `split_found` (`Old:Succ1|Succ2` per split name, empty after the colon when the scan found none, `(not scanned)` when no scan was possible), `renamed_tags` (`Old>New`). The tags of a described plugin are also in `tags.csv`
(zero counts for the author's tags; the record count of a scan's tag, with empty percentages) with a new last column `source` (`description` or `detected (split from X)`, empty for a computed tag) and in `evidence.csv`: one row per author's tag (what `author's tag` or `renamed from <name>`,
old value the block as found, new value the tag), one per tag a scan found (the scan's own evidence), and `possible` = 1 rows for what was not carried: `dropped: removed by Wrye Bash`, `dropped: unknown tag`, and for each split name `split: not carried forward; scanned, found ...` or `scanned, none found`;
the other tables get nothing for it. `--json` gives `skipped`, `tag_source`, `tags`, `tag_sources`, `deprecated_tags`, `split_tags` (`from`, `looked_for`, `found`, `scanned`), `renamed_tags`. The summary counts skipped plugins by reason (read + not read + skipped is the number of plugins given) and,
when there are described plugins, adds `description tags:` lines: plugins with a block, with deprecated tags (per name), with split tags and with renamed tags, then per split name how many plugins and which successors the scans found.

`--out <folder>` writes one set of CSV tables (a `.i` before `.csv` with `--shard i/n`): `plugins` (one row per plugin), `types` (per
plugin and type), `signatures` (per plugin, type and field signature, with `tags`, `uncovered_fields` and `all_uncovered` to join
on), `masters`, `tags` (records per tag with the percentage of all records and of override records), `evidence`, `uncovered`, `cells`.
`tools/modprofile_summary.py <folder>` aggregates the shards.

### Bash tags

`data/bash_tags.csv` (`tag,record,field,flag_bit,mode[,fid]`), found like `patterns.json` (`SKQE_DATA`, next to the exe, built in), holds the rules. It is
derived from Wrye Bash's documentation (the v316 Advanced Readme, Skyrim / Skyrim SE) and checked against its behaviour: the 70 tags that apply to
Skyrim SE, the records and subrecords each covers, member by member where skqe decodes the subrecord like Wrye Bash does (otherwise the whole
subrecord), with the field names of skqe's catalogue. Where the documentation and the behaviour differ the behaviour is followed. Subrecords the
catalogue lacks (APPA destructible stages, KEYM and APPA icons, WEAP `MO3S`) have no rule. The model and texture hash subrecords (`MODT`,
`MO2T`-`MO5T`, `DMDT`) are never compared. The old `Actors.Factions` is deprecated (it is `Actors.Factions.Add`, `.Change` and `.Remove`) and not
given. The tags that only tell Wrye Bash what to do (`Deactivate`, `Filter`, `MustBeActiveIfImported`, `NoMerge`) are never computed.

Modes: `default` (the field differs from **any** master's own copy of the record, not only the one that wins; a missing subrecord against a present one
differs), `winner` (differs from the winning copy: the spell and AI package lists, `R.ChangeSpells`), `flag_bits` (only bit `flag_bit`, 1 = lowest,
of a flags field), `entry_add` / `entry_remove` / `entry_change` (list entries compared whole, padding bytes included, against the last master's list
in master order: equal entries first, then entries with one key (the first member) are changes, the rest are added or removed), `delev` (an entry any
master has that the plugin's list lacks), `list_relev` (entries in both lists whose tuple of members, e.g. item, count, level, changed). A field is
`SIG`, `SIG.member`, `SIG[1]` (positional), `SIG.member[3]` (one element of a list member), `SIG@0` (only the first occurrence of a repeated subrecord, `SIG@n` the n-th), `A+B` (subrecords compared as one block; in a model group `MODL+MODS` the alternate texture list is a set), `A.x|B.x` (mode `equivalent`: two names of one field), `<flags32>` (the record header flags, all 32 bits, which is
`Actors.RecordFlags` and `C.RecordFlags`) or, for `list_relev`, `SIG.a,SIG.b` (the tuple; the first member names the entry).

Wrye Bash's rules that differ from a plain comparison, and are followed: a record that is new in the plugin never carries a tag; a deleted or
ignored record is no source; a FormID the record points at in a plugin that is not loaded skips the record for every tag of that importer when the field is one of the importer's FormID attributes (the table's `fid` column is 1: the NPC_ and race tags with FormIDs, the effect, enchantment and graphics FormIDs; not `Keywords`, `Destructible`, the cell tags, the armor addons list or a sound list; checked with `--load-order`; a table with no mark at all skips for every FormID field except `Keywords` and `Destructible`); an interior cell's water height is not carried; the extra data of an inventory entry (`COED`) is not part of the
entry here (skqe decodes it as its own subrecord); `Delev` looks at the entries only and `Relev` at the entries and the whole `LVLF` flags; the chance none, global and model are never compared (the leveled list merge carries them from every plugin, tagged or not). Lists that are sets (`KWDA`, `SNAM`, `SPLO`, `PKID`, `XCLR`, `INAM`, `PRKR`, the package override lists, race skill boosts) compare in any order
unless `--tag-lists ordered`; positional lists (`OBND`, destructible stages, `DALC`, objectives) always by position. Floats compare as float32: 2 ULP or less apart is the same value, and a value below 1e-30 is 0. The record flags tags (`Actors.RecordFlags`, `C.RecordFlags`) carry the whole dword, the compression bit included, as Wrye Bash does (checked on a real Bashed Patch: a difference in that bit alone is a tag like any other). A record counts for a tag when at least one of its changes falls under it. Tags are listed in the order they first fired.

`possible` evidence: `Profile::possible` (and `evidence.csv` rows with `possible` = 1, `possible_tags` in `plugins.csv`) lists suggestions that are not tags and never reach `BashTagsCsvRow`: the ForceAdd tags (`Actors.SpellsForceAdd`, `Actors.AIPackagesForceAdd`, mode `possible_add`: a user's choice in Wrye Bash, shown when the plugin adds a spell or package) only.
Known false negative: when a master that loads before the copy found is missing, the record is still tagged against the other masters; the missing copy could have made a tag fire.

What Wrye Bash carries as one attribute is one rule (checked against a real Bashed Patch): the object bounds (`OBND`, all six numbers), a model with its alternate textures (`MODL+MODS`, `MOD2+MO2S` ...: a difference in either, and the alternate texture lists are sets), the two biped data subrecords (`BODT.first_person_flags|BOD2.first_person_flags`), a quest's description (`NNAM@last`: the quest description follows the aliases, the objectives' texts come before; not every `NNAM`), the decal flags (`DODT.flags`, only the four bits Wrye Bash knows). What it carries leaf by leaf is one rule per leaf: the 36 skill values and offsets of an NPC (`DNAM.skill_values[0]` ...), the 56 cell lighting members (`XCLL.lighting.fog_max` ...), the five sound descriptor numbers (`BNAM.priority` ...). Still whole subrecords: `EFSH` `DATA`, `WTHR` `DALC` and the destructible stages.

`data/bash_tags_wb315.csv` holds the rules the build the user runs (Wrye Bash 315) has that the main table, which follows the newer tag set, does not: the single tag `Actors.Factions` (the whole faction list when it differs from any master's). `Table::AppendData` adds such a file.

A table loaded with `--tags` that has no `fid` column has no FormID marks: it skips a record for every FormID field except `Keywords` and `Destructible` (the older behaviour); the shipped table marks the importers' FormID attributes.

`--tags-compat analyzer` loads `data/bash_tags_analyzer.csv` instead: the rules of the user's earlier analyzer, which compares every rule with the
winning copy only, never gives EffectStats, Outfits.*, NPC.Perks.*, Relations.* and SpellStats, compares how many subrecord flags are set for the two
record flag tags (ACBS flags, CELL DATA flags), treats BODT and BOD2 as two fields, and with `--bash-tags-csv` leaves out a tag that is a substring of an
earlier tag. The profile's signatures, coverage and categories do not depend on the table's mode.

`--bash-tags-csv <file>` writes `"Plugin","Bash Tags"` rows (CRLF, tags joined by `, `, plugins with no tag left out).

Changes no tag covers: a changed path is covered when some rule of the record type names the same subrecord and member, a member
below it, or the whole subrecord. `plugins.csv` gives, per plugin, the overrides with at least one uncovered change and those whose
changes are all uncovered; `uncovered.csv` gives each (type, field) with its record count and an example (record, old, new).

Library (linked by skqe and skqe-w, `src/profile.h`): load the table once with `bashtags::Table::LoadData` (or `LoadAnalyzerData` for the analyzer's rules,
`LoadFile`), then
`Options o; o.dataDirs = {Data}; o.tags = &table; o.loadOrder = LoadOrder(...); o.evidencePerTag = N; Profiler(catalog, o).Run(path, &profile, &err)` (`LoadOrder` is
`skqe::LoadOrder`, db_build.h: without it the masters' list order picks the copy a plugin overrides, and no FormID is checked against the loaded plugins).
`Options::itm` is off by default. One `Profiler` per thread; the catalog and the table may be shared. `profile.tags` holds the tags in first-fired order, each with
its record count and evidence (record, field, what, old, new); `BashTagsCsvHeader()` / `BashTagsCsvRow(profile)` write the BashTags.csv layout;
`TakeAmbiguous()` lists masters found as two files.

### Bashed patch: `bashed-patch compare`

`skqe-w bashed-patch compare --input <config.json> --patch <patch.esp> --data <Data> --out <folder> [--winner-only] [--no-carry-compression] [--mergers 315|dev] [--threads N]`
is read only. It predicts what a Wrye Bash bashed patch holds from the load order and the bash tags applied to each plugin, then compares the prediction with the real patch record by record
and field by field. `config.json`: `loadOrder` (the active plugins, in order, the patch not included), `allOrder` (every plugin the load order file lists, active or not: the order the sources are
read in), `tags` (per plugin: the applied tags), `importers` (per importer, `sources`: the plugins the importer was given; an importer without a list takes every plugin carrying one of its tags),
`excluded` (plugins Wrye Bash skipped), `winnerOnly`, `carryCompression`, `mergers315`. `tools/bashpatch_log.py` writes it from the text log a build leaves, `tools/bashpatch_tags_sources.py` adds the tags of
the inactive sources the log does not print (LOOT masterlist, `Data\BashTags`, plugin description, with Wrye Bash 315's tag renames) and `tools/bashpatch_fill_tags.py` the detected tags for the rest;
`tools/bashpatch_report.py` makes the per-importer and per-tag tables from the output. `slots.csv` has one row per record and rule where the prediction or the patch differs from the winning copy
(`state`: `match`, `differs`, `order_only`, `not_in_patch`, `record_missing`, `patch_only`, `patch_only_uncovered` for a change no rule covers) with the source plugin and the three values; `records.csv` one row per record.

What the predictor models (library `src/bashed_patch.h`, `skqe::bashpatch::Predictor`, read only; a patch builder can be written on it): for each source plugin of each importer, every override
(not new, deleted or ignored) whose tagged fields differ from any master's own copy contributes its value; a later source in load order replaces an earlier one's value of the same field; a FormID into
a plugin that is not loaded skips the record for the importer (only the importer's FormID attributes). The patch record is the winning copy: the last active plugin holding the record, or, when only
inactive sources hold it, the plugin that defines it (the list mergers copy their sources' own records; the other importers write only records an active plugin holds). Lists: inventory, perks, relations and
outfits as deltas against the effective master list (Wrye Bash 315: by entry key, a change moves to the end, an addition only when the key is absent; `--mergers dev`: by entry and count), actor spells and AI
packages merged by position, race spells (`R.AddSpells` against the first master, `R.ChangeSpells` whole). Graphics writes a record only when a field differs ignoring case and, for a model, its path alone.
`Predictor::Run` refuses an order that is not a game order (`ValidateOrder`); `LoadOrderFromFiles` builds `loadOrder` and `allOrder` from plugins.txt. The comparison reports a change inside a covered field that no rule carries (another flag bit, list element or occurrence) as `patch_only_uncovered` with the note "uncovered member". Leveled lists (`Delev`, `Relev`) are not predicted. Wrye Bash writes no `XCLW` for an interior cell: `PatchOmitsField` says so, and the comparison treats the winner's water height of an interior cell as absent. Wrye Bash keeps some lists sorted (inventory, factions, relations, perks, outfits, race spells): their order is no difference. It writes text without trailing white
space, no hash subrecords (`MODT`, `MO2T`-`MO5T`), regenerates counts (`KSIZ`, `COCT`, `SPCT`, `PRKZ`) and does not write an interior cell's water height.

## Patch decisions: `patch-decisions`

Read only. For every override record of a patch-like plugin, per field, what the patch's author decided. Written to a SQLite
database and, with `--csv-dir`, to summary CSVs.

```
skqe-w patch-decisions <plugin|folder>... [--list file] --data <Data> [--load-order plugins.txt] [--ccc <Skyrim.ccc>] --db <out.db>
                         [--csv-dir <folder>] [--slice name] [--all] [--threads N] [--shard i/n] [--max-value-bytes N] [--append]
```

**Subjects.** A plugin with two or more masters that are not among the 80 Bethesda plugins (the base masters and the Creation Club
plugins, `data/bethesda_plugins.txt`); `--all` scans every plugin that is not skipped. The Bethesda plugins and Bashed Patches (TES4
author `BASHED PATCH`) are never subjects. A plugin whose description holds a `{{BASH:...}}` block is scanned (this is not tag
detection) and marked `desc_tags` = 1. A plugin that is not a subject gets a plugin row with status `not_subject`, a skipped one
status `skipped` with the reason. The Bethesda plugins are told by name; the Creation Club plugins `--ccc` (default: `Skyrim.ccc` beside the
Data folder) lists count as Bethesda plugins too. The database must not be inside a game
folder, and an existing database is refused unless `--append`.

**Copies.** For an override record (its FormID index names one of the plugin's masters, not deleted) the copies are the records of the
same form in every master of the plugin's master list that has it, found through each master's own master list and ordered by the
load order. The Bethesda masters always come first: the five base masters in their fixed order, then the Creation Club plugins in
`Skyrim.ccc` order. The mod masters follow in `--load-order` order (without it the master list order); a mod master the load order
does not name keeps its master list place relative to the ones it names. Masters are found in the plugin's own folder, then in
`--data`; two different files of one name make the records that read them `base_unknown_ambiguous` and are listed on stderr. Names:
`winner` the last copy; `defining` the owner master's copy; `vanilla` the last copy held by a Bethesda plugin (none for a mod's
record); `base` is vanilla, else defining, else the first copy. A master that is missing and loads after the last copy found may have
supplied the record: `base_unknown_missing`, no decisions. One that loads before the last copy found may have held a copy too: the
record is `copies_incomplete`, decided as usual, and its rows have `incomplete` = 1 so they can be filtered. A missing owner is
`unresolved_owner`; a record no master has is `injected`; a record the owner lacks but another master has is `injected_by_master`
(no decisions). A deleted override has record class `deleted` and no field rows.

**Fields.** The paths of the field diff over the patch and each copy (`ACBS.Level`, `KWDA`, `<flags>`). A field under a repeated
subrecord, or inside a list of structures, is the whole subrecord (`LVLO`, never `LVLO.count`); a plain structure that a copy lacks
is the whole structure (`XESP`, not `XESP.flags` beside it). A field where the patch and all copies
agree is no row (the order of a set-like list such as `KWDA` is ignored); `records.n_same` counts the subrecords that agree. Values are the field's decoded text; a text over
`--max-value-bytes` (default 1024) is stored cut with `...` and the row's `value_len` and `value_hash` (FNV-1a, 16 hex digits) are of
the whole patch text. Equality always uses the whole value (floats within 2 ULP are the same).

**Field classes** (the first that applies; P is the patch's value):

| class | meaning |
|---|---|
| `kept_winner` | P equals the winner's (`conflict` = the copies disagreed) |
| `reverted_vanilla` | P equals the base (vanilla) value and the winner does not; a copy that did not change the field is no source |
| `kept_defining` | the same for a mod's record, whose base is the defining copy |
| `took_master` | P equals the copy of a non-Bethesda master that is not the winner (it changed the field from the base); `source` is the last such in load order |
| `took_bethesda` | P equals a Bethesda copy that is not the vanilla one |
| `merged_union` | list: P is exactly the base entries no copy removed plus every entry a copy added, and two or more copies after the base changed the list (even when one copy happens to hold all of P) |
| `merged_partial` | the same, but P differs from that |
| `merged_plus_new` | list: such a merge plus entries no copy has (or entries from several copies plus new ones) |
| `removed_entries` | list: a smaller set of one copy's entries |
| `reordered` | list: the entries of a copy in another order (a positional list) |
| `new_entries` | list: one copy's entries plus entries no copy has |
| `elementwise_merge` | equal-length arrays (numbers, repeated values, a hex byte block): at each position where the sources differ the element is the base's or some copy's; two or more suppliers (the base counts) |
| `flag_merge` | a flags value: each differing bit is the base's or some copy's; two or more suppliers (the base counts) |
| `removed` / `added` | P lacks a value some copy has / P has a value no copy has |
| `count_of_list` | a number that is the length of a list in the record (`LLCT`, `KSIZ`, `COCT`, `SPCT`, `PRKZ`, or the number written right before a repeated subrecord or FormID array that has two or more entries in some copy and as many entries as the number says in every source): not judged, left out of record classes and rule statistics |
| `unknown_text` | a copy or P holds a localized string that could not be read: not judged |
| `unused_field` | a field the catalog names unused (padding a resave rewrites): not judged |
| `new_value` | anything else |

List entries are compared whole as multisets (a duplicate entry counts). A field is a list when a subrecord repeats, is held more
than once, or is an array of FormIDs or of structures; a lone tuple of mixed values (an inventory entry [item, count]) is one entry. `detail_json` of a list row
lists entry -> `base` / master name / `new` / `removed` (at most 200 entries, then `more`) and counts; of an elementwise or flag
merge, the elements or bits taken from each source.

**Record classes** (`records.record_class`): `deleted`; for placed references (REFR ACHR PGRE PMIS PBEA PFLA PCON PBAR PARW PHZD)
`disabled` (initially-disabled flag newly set, a player-parent opposite-flag enable parent where the winner has none, or z at or below
-30000 where the winner's is not), `moved` and `moved_as_master` (the position differs from the winner's by more than 0.01 plus a
millionth of the coordinates, or the rotation by more than 1e-4 radian, angles taken modulo a full turn; `moved_as_master` when another
copy has that position and rotation, i.e. a master's placement was forwarded; `pos_delta` against the winner, `pos_delta_base` against
the base, `rot_delta` the largest axis); else `identical_winner` (no field differs from the winner), `forward_vanilla` (P equals the
vanilla copy in every field), `forward_master` (P equals one other non-winner copy in every field), `mixed` (fields from two or more
sources), `own_edit` (only own values), `partial` (own values and one source). `sources_json` counts the field rows taken from each master (`(own)` for own values).

**Contested.** `decisions.contested` = 1 when a copy other than the winner changed the field from the base and the winner does not hold
that value, so that master's edit is lost without a patch; `conflict` only says the copies disagree. Both, and `n_distinct`, look only
at the copies from the base on (a Bethesda copy that a later Bethesda copy replaced is history, not an edit). `records.n_contested` counts such rows.

**Candidate automation rules** (one flag per field row; 0 for `count_of_list`, `unknown_text` and `unused_field`): `r_winner` (P is the winner's),
`r_last_change` (the value of the last copy after the base copy whose value differs from the base's; the base's when none), `r_merge`
(lists: the base multiset minus what any later copy removed plus what any later copy added; flags: the bits the copies changed from the
base; other fields: as `r_last_change`), `r_base` (P is the base value).

**Tables** (`--db`): `plugins`, `records`, `decisions`, `meta` (command line, build, date, load order hash). **CSV** (`--csv-dir`):
`class_by_type.csv` (record and field class counts per type, with how many are contested), `field_rules.csv` (per type and field:
rows, conflict rows, contested rows, a count per class, the share of rows each rule reproduces, the best rule and its share; derived
counts and unread text are left out), `rules_by_class.csv` (the same per type and class), `plugin_summary.csv` (record class counts
per plugin). Threads: worker threads (one scanner each, one shared master cache) and one writer thread that owns the database. A
plugin is handed to the writer in batches of 5000 records, one transaction each (a plugin whose scan fails after some batches lost
its rows again and keeps its plugin row with status `error`; the CSVs use only plugins with status `ok`); the indexes are built after the last insert, and an
`--append` waits up to a minute for another writer of the same file. `--shard i/n` takes every n-th plugin of the list.

## The operation journal: `log`

```
skqe-w log [filters] [--json | --csv | --entries | --raw | --rollback-plan [--out F [--overwrite]] [--force]]
skqe-w <any command that saves> ... [--journal <folder>] [--no-journal] [--journal-records N]
```

Every op that changed a saved plugin is journaled, once the save that holds it has succeeded. A successful dry run writes
nothing; a refused op and a refused save are journaled too (below, "Refusals"). One op is one group with a unique `op_id`; an `apply --ops` file of several ops gives each its own
group, in order, all with the same `batch` id (every group written by one process carries that process's batch id, so a
command that writes several plugins, `--dependents` or `eslify run`, links its groups by it). A group is written under a lock
file, in one buffer when it is small (past a few MB its entries wait in a temp file and are copied in chunks, still under the
lock), flushed, and ends with a commit line `{"line":"end","op_id":..,"entries":N}`. Before it, the writer makes sure the file ends
with a newline (a write cut short leaves one bad line, never a header swallowed by it). `log` calls a group with no commit line, or
with fewer entries than it names, **torn**: it is listed as such (`[TORN]`, `"torn":true`, a note on stderr) and never planned.
A journal that cannot be written is a warning in the result (`journal_warning`, naming the op ids that are not in it; the plugin is
saved all the same), never silent and never a failed save. `--journal` inside a game's Data folder is refused, as every file written.

Where: JSON Lines, one file per month (UTC), `journal-YYYY-MM.jsonl`, in `%LOCALAPPDATA%\skqe-w\journal` (`%LOCALAPPDATA%\skqeedit\journal` while only that exists); `SKQE_W_JOURNAL` (old name `SKQEEDIT_JOURNAL`)
or `--journal <folder>` name another (the option wins); `--no-journal` writes nothing for that call. `--journal` and
`--no-journal` are options, not values: `new-plugin X.esp --author --no-journal` has the author `--no-journal`.

Every entry point that saves is covered: `apply`, the flag form of every op (`set X.esp ...`, `regenerate`, `upgrade-le`,
`finalize-navmesh`, `drop-navmesh` / `undelete-navmesh` that write a patch, `compact-light`, `renumber`, `apply-map` with
`--dependents`, ...), `new-plugin`, `check --fix` (as `clean-masters` and the like), the edit menu (`/save`; an undo or redo of an op
that was journaled by an earlier save is itself journaled as an op `undo` / `redo`, an undo of one never saved leaves nothing), and
`eslify run` / `eslify patch` (their saves go to a staging folder: the groups wait, in temp files, until the files are in the out
folder, then are written naming the file written there). Not journaled: commands that write no edited plugin (`rebuild`,
`generate-seq`, `bashed-patch`, reports).

A group's header line (`"line":"op"`): `op_id`, `batch`, `seq` (the op's place in its call), `time` (UTC, ms), `skqe-w`
and `commit`, `how` (`apply`, `flag`, `new-plugin`, `check --fix`, `edit menu`, `eslify run`, `eslify patch`), `op_name`, `op`
(exactly as given; a restore op's bytes are in the entries), `plugin`, `input` and `input_sha256` (the plugin the call started from),
`output`, `output_name` and `output_sha256` (the file written; in a batch every op carries the batch's input and output), `status`
(`saved`; a group written before the field existed reads as saved), `entries`,
`asked`, `ripple`, `warnings`, and for an op that changed many records `mode`, `snapshot`, `snapshot_sha256` (below).

An entry line (`"line":"entry"`) carries the `op_id` and `n`, and a `kind`:

| kind | members |
|---|---|
| `value` | `form` (`Owner.esm:XXXXXX`, or `TES4`), `id` (the stored FormID, 8 hex digits), `type`, `edid`, `field` (as `set` takes it: `CTDA[2].run_on` when the record holds several CTDA, else `CTDA.run_on`; the record header's own values are `record.flags`, `record.formid`, `record.vc_info`, `record.form_version`), `before`, `after` (decoded with the catalog, FormIDs as the plugin stores them; none for a value that was not there), `cause`, `why`; `moved` when the record moved to another group |
| `sub` | one subrecord: `change` (`changed`, `added`, `removed`), `sig`, `field`, `occurrence`, `index_before`, `index_after`, `before_hex`, `after_hex` (its raw bytes), `cause` |
| `record` | one record: `change` (`changed`, `added`, `removed`), `key`, `id`, `type`, `edid`, `subs` (the signatures that changed, or that it holds); `before_hex` is the whole record as the file stores it (changed and removed), `before_id` its FormID then, `after_sha256` the hash of the record now (changed and added), `size`; a removed or added one carries `parent` (the group chain, `"<type>:<label>"`) and `at` (its place among the children); `within` marks a record inside a group that came or went (no bytes of its own; found by `--form`, `--type`, `--field SIG`) |
| `group` | a group added or removed with everything below it: `key`, `parent`, `at`, `records`, `forms`, `before_hex` (removed), `after_sha256` (added); or `change: "header"`: its label, stamp or unknown bytes changed, `before_hex` and `after_hex` of the 24-byte header |
| `order` | the children of a group in another order: `parent`, `before` and `after` (their keys) |
| `masters` | the master list, `before` and `after` |
| `string` | one string table entry of a localized plugin: `language`, `table`, `string_id`, `before`, `after`, `restorable: false` |

The entries are not what the op reports: they are computed by comparing every record the op touched, byte for byte, before
and after it (the order of children and the bytes of group headers too), and decoding each changed subrecord with the catalog.
So a change an op made without saying so (a count kept in sync, a reference cleared, ONAM, header counts, FormIDs renumbered, a
group made or emptied, a record moved) is in the journal as well. A group relabelled by a renumbering is paired with its old
self and its records compared; a record that left one group and came into another is compared with itself.
`cause` is `asked` for what the op named (its form and field, what it reports in `changes`, the record it adds or deletes; every
entry of a `restore`) and `ripple` for anything else, with a short `why` ("count kept in sync with its list", "cleared: it belonged
to run on 2", "header record count (HEDR) kept in sync", "FormIDs follow the master list", "inside a group that went", "side effect
of <op>"). A record that only came or went with its group is `asked` when the op names it, else `ripple`. An op that knows the
reason says it (`set CTDA.run_on` away from Reference: the cleared reference and the parameter-3 index). The order is the
tree's, not the order the op wrote.

**Big ops.** An op that changes more records than the setting (2000; `--journal-records N`, `SKQE_W_JOURNAL_RECORDS`) is
journaled at record level, `"mode":"records"`: one `record` entry per changed record (form, type, editor ID, `subs` = the
signatures that changed, `header` = which header fields, `cause`), the records of added and removed groups likewise, no decoded
values and no bytes; and the journal keeps a compressed snapshot of the file as it was before the op,
`<journal>\blobs\<op_id>.zlib` (`snapshot`, `snapshot_sha256` in the header). The rollback plan of such an op restores the
snapshot. (A renumbering of every record of an 84 MB plugin takes about as long with the journal as without it.) Group lines
and the snapshots are written to disk as they are made, not held in memory.

**Refusals.** An op that is refused, and a save that fails or is refused, are written as a group of their own, with a commit line
like any group and no entries (nothing changed). The header has the fields above, minus `output`, `output_name` and `output_sha256`
(nothing was written), and: `status` `refused` (an op) or `save_refused` (the save), `code` and `message` (the refusal as the
result gave it: `bad_value`, `linked_subrecord`, `readback`, ...; a refused save has code `save_refused` and the save's message),
`seq` (the refused op's place in its call, 1 for the first) and `batch_size` (the ops in the call), `dry_run: true` when the call was
a dry run (a refusal in a dry run is a rejection all the same; a successful dry run writes nothing), and `not_saved`: the other ops
of the call that were applied in memory and not saved, as given, each with no entries. A call stops at its first refusal and saves
nothing, so an `apply` of five ops whose third is refused is one group: the third op as `op`, `seq` 3, `batch_size` 5, and `not_saved`
holding the first two (the ops after the third never ran and are not listed). A refused save has `op_name` `save`, `op`
`{"op":"save","output":<the file it was to write>}` and every op of the call in `not_saved`. In the edit menu a refused op stops
nothing (the earlier ops stay in the session), so its group has an empty `not_saved`; a refused `/save` lists the session's unsaved
ops. `--no-journal` writes nothing, refusals included, and a journal that cannot be written is a warning (the refusal stands all the
same). The probes a command makes for itself (`eslify plan` / `scan`, the dependents' probes of a `--dependents` run) are not journaled
when refused; the target's own refusal is.

```
{"line":"op","op_id":"o20261204T101500-4120-1-a3f9","status":"refused","batch":"b20261204T101500-4120-77c1","seq":3,"batch_size":5,
 "time":"2026-12-04T10:15:00.412Z","skqe-w":"0.97","commit":"72cae4e","how":"apply","dry_run":true,"op_name":"set","op":{"op":"set",...},
 "code":"bad_value","message":"...","plugin":"X.esp","input":"C:\mods\X.esp","input_sha256":"...",
 "not_saved":[{"op":"set",...},{"op":"set",...}],"entries":0,"asked":0,"ripple":0,"warnings":[]}
{"line":"end","op_id":"o20261204T101500-4120-1-a3f9","entries":0}
```

Filters, all combinable (a group is listed when it passes every filter given; a filter given twice takes either value):

| filter | selects |
|---|---|
| `--last N` | the last N ops (after the other filters) |
| `--since T`, `--until T` | a time range: `2026-11-27`, `"2026-11-27 15:30"`, `2026-11-27T15:30:00.5Z` (a fraction is a fraction of a second); no `Z` means local time; a date alone for `--until` takes that whole local day; trailing text is refused; times are shown in local time, kept in UTC |
| `--op NAME`, `--op-id ID`, `--batch ID` | the op's name, one op, the ops of one call |
| `--plugin P` | a plugin by the path of its input or output (relative paths are taken from the current folder), or by a bare name; a bare name that names files in more than one folder is refused and the paths listed |
| `--form Owner.esm:XXXXXX`, `--edid X`, `--type NPC_` | an entry of that record (a record inside a removed or added group counts; the owner may be the output's own file name) |
| `--field DATA.value` | an entry of that field (`DATA` selects `DATA.value` too; `CTDA[0].run_on` is `CTDA.run_on`); `--field NAME` also finds a record that went with its group and holds a NAME |
| `--cause asked` / `ripple` | entries of that cause |
| `--status refused` / `saved` | groups that were refused (an op or a save; `save_refused` alone takes the refused saves) or saved |
| `--code C` | groups with that refusal code (`bad_value`, `save_refused`, ...) |

The op filters (`--op`, `--op-id`, `--batch`, `--plugin`, time) select groups; the entry filters (`--form`, `--edid`,
`--type`, `--field`, `--cause`) must all hold for one entry, and a group is listed when it has such an entry (only those
entries are shown). Output: text grouped by op (header, then its entries; `--raw` adds bytes), `--json` (a list of
`{"op":header,"entries":[..]}`), `--csv` (one row per op), `--entries` (one row per entry; with `--json` a list of entries
carrying their op's id, time and name). String table entries are marked `(not restorable)`. Exit code 0 when something was
found, 1 when nothing was, 2 for a usage problem. Refused groups show in the text (`[REFUSED code]`, `(dry run)`, the message, what
was not saved), in `--json` (their header, `status` on every group, `saved` for old ones), and in `--csv` (columns `status`,
`code`, `dry_run`, `message` after `torn`). An entry filter selects no refused group (they have no entries).

`--rollback-plan` ignores refused groups (they changed nothing; a note on stderr counts them, and when only refused groups were
selected it says so and writes no plan, exit 1). `--last N` counts them before they are left out. It writes an `apply` ops file that restores the before state of the selected ops (whole groups, last first):
one `restore` op per journaled op, with a `note` that names the op and the SHA-256 the file held after it. It is never
applied automatically; read it, then `skqe-w apply <the output> --ops plan.json --out <restored>`. It is made only when:
the output file on disk has the SHA-256 the last selected op left; the selected ops are the latest ops of that file in the
journal and no other op of it lies between them; none is torn; they wrote one file. `--force` makes each of these a warning
(and puts `"force":true` in the ops). The plan carries the checks to run time: the first `restore` has `expect_sha256` (the
file it is run on), the last has `result_sha256` (the file it must make, when the selection starts at the first op of its call:
a rollback to that state is judged as a whole, so the count guard does not refuse a rollback of an op that repaired a count),
and every action has the hash of what it replaces. A `restore` that finds anything else refuses (`restore_mismatch`); `"force":true`
in the op makes that a warning.

`restore` is the op the plan is made of: `{"op":"restore","actions":[..]}` with actions
`{"do":"replace-record","id":"0A001234" | "TES4","hex":..,"before_id":..,"expect_sha256":..}` (the record as the journal kept it,
byte for byte; a compressed record comes back with its stored bytes; it must be the type of the record it replaces and the form
the journal names), `{"do":"remove-node","parent":[..],"key":"r:0A001234" | "g:6:0A001234","expect_sha256":..}` (what the op
added), `{"do":"insert-node","parent":[..],"at":N,"hex":..}` (a record or group it removed; a record goes only into the top
group of its type, a top group only at the top), `{"do":"set-order","parent":[..],"keys":[..]}` and
`{"do":"set-group-header","parent":[..],"key":..,"hex":..}`; or `{"snapshot":"<blob>","snapshot_sha256":..}` for an op that
changed many records. It follows no count and runs none of the checks of an edit. String tables an op changed are not restored
(the plan's `note` and `not_restored` say so; a group whose only change is a string table gets no plan). The journal holds the
whole bytes of every changed record (below the record-level threshold), so an op near it makes a sizeable group.

## Error codes (the common ones)

| code | meaning |
|---|---|
| `bad_op` | the op's shape: a missing or unknown key, two keys that exclude each other |
| `bad_value` | the value does not fit the field's kind or range (the message says what it takes) |
| `bad_field` / `not_found` / `ambiguous_field` | no such field or form; a field that occurs several times needs `SIG[n]` |
| `wrong_type` / `form_missing` / `index_past_masters` | a FormID of the wrong type, of a missing form, or of no master |
| `cell_crossing` | a question: a temporary reference's new position is 2 or more cells away (`confirm`, or `move-ref`) |
| `split_tjunction` | a question: `finalize-navmesh` would split a border edge where a neighbour's vertex lies along it (`confirm`, or `split-tjunctions yes`) |
| `empty_navmesh` | a question: `finalize-navmesh` found a navmesh with no triangles (it would become a deleted record; `confirm`, or `empty-navmeshes delete`) |
| `navmesh_patch`, `patch_scope`, `patch_name_numbered`, `nvpp_route` | questions of `drop-navmesh` / `undelete-navmesh` / `delete-navmesh`: a patch or not (`patch yes\|no`), which scope (`scope pair\|load-order`), a numbered patch name, a road marker on the navmesh (it would go with its paths) or paths that no usable navmesh bridges (`nvpp_route`) |
| `no_master_copy`, `not_deleted`, `deleted_navmesh`, `not_owned`, `patch_name_exists`, `patch_not_empty` | refusals of those ops (see the section) |
| `navmesh_geometry` | `add-sub` / `remove-sub` of a NAVM's NVNM (use the geometry ops; `force` writes it) |
| `unknown_area` | a question: a reference's new position is in no cell with land (`confirm`) |
| `persistence_needed` | a question: clearing Persistent on a reference that has a reason (`confirm`) |
| `cell_placement` | a CELL edit that disagrees with where the cell sits |
| `layout_dependency` / `readback` | the write would change how later values decode, or does not read back as asked |
| `linked_subrecord` | a list's count: edit the list instead |
| `cycle` | the write would make a form lead back to itself (a leveled list that holds itself, an `NPC_` template loop, a world's, location's or perk's parent chain); the message names the cycle; `force` writes it with a warning |
| `catalog_open` | the catalogue's layout of these bytes is in question: use `raw`, or `force` |
| `no_pattern` / `not_decodable` / `not_a_leaf` | the subrecord can only be set with `raw` |
| `load_only` | a field the Creation Kit reads but never writes |
| `needs_data` | the masters' files are needed: give `--data` |
| `no_cell` | `move-ref` to a grid with no cell |
| `localized_damage` / `strings_missing` | a localized plugin's text and its string tables disagree |
| `duplicate_edid` / `id_in_use` / `duplicate_form` | the editor ID or FormID is taken |
| `edid_too_long` / `edid_number_too_large` | `duplicate`'s automatic name would be over 259 bytes, or its number can't count on: give `edid` |
| `same_name_source` | `copy-as-new` from another file with the edited plugin's name |
| `master_missing` / `master_in_use` / `master_order` | master list problems |
| `bad_header` | the TES4 header is damaged |

`skqe-w ops` describes every op's own refusals.

## Persistence: `why`, the questions and the check rules

A placed reference (REFR, ACHR, PGRE PMIS PARW PBEA PFLA PCON PBAR PHZD) is persistent when record flag 0x400 is set.
The Creation Kit makes a reference persistent for a fixed set of reasons: its base object (MapMarker, XMarker,
XMarkerHeading, RoomMarker, the dragon markers and the other built-in markers, a texture set, an activator with a
water type, a door with random teleport destinations), its own data (a teleport door, the PersistAll location,
Is Full LOD), where it is stored (with a world's persistent references), and every form that points at it: linked
references, enable and activate parents, teleport doors, rooms, portals, multibounds, horses, water, spawn and
merchant containers, script properties, quest alias forced references, package locations and targets, conditions
(the reference they run on, their reference parameters), faction jail / wait / stolen goods / vendor references,
location markers, form lists, navmesh doors, and any other FormID field. A location's lists (LCSR, LCPR, LCEP
children, LCID, LCUN, RCPR and the actor versions), a reference's XLRT / other persist locations, a worldspace's
large references, a navmesh's ONAM and a form pointing at itself are not reasons. The reasons and their texts are
`persistence_reasons.csv` next to the exe (ids P-001 to P-062).

```
skqe-w why X.esp --form F [--data <folder>] [--load-order <plugins.txt> | --db <x.db>] [--json]
```

Read-only. Text: the reference, its base, persistent or temporary, what was searched, then each reason: its short
reason, `Why?` with numbered steps, `Fix:`, and for a temporary reference what happens if it stays so; or "No reason
found" with what was searched. Searched: the plugin and its masters (`--data`, default the plugin's folder);
`--load-order`: also every active plugin of the load order (base masters, Skyrim.ccc, plugins.txt); a plugin that can
name the reference's owner is searched for links, and the load order's winning copy of each referrer counts, whatever
its masters (a later override without the link removes it). Plugins listed but not installed are named in
`not_searched`. `--db`: a `skqe build-db` database, whose `form_refs` find referrers in every plugin it holds (the
plugin itself is read from its file). The database holds no navmesh door links (P-060), so other plugins' navmesh
doors are not searched with `--db`; `not_searched` says so (`--load-order` finds them). Plugin names are given as
their files spell them, in every scope. Exit 0 (reasons or none), 1 (not a placed reference, not found), 2 (usage);
`why --help` prints this.

`--json` (stable keys, for a UI):

```
{"ok":true, "ref":"Owner.esm:XXXXXX", "type":"REFR", "edid":"..", "plugin":"<file whose copy was judged>",
 "base":{"form":"..","type":"STAT","edid":".."}, "persistent":false, "should_be_persistent":true,
 "master_group":false,
 "scope":{"kind":"plugin_and_masters"|"load_order"|"db", "searched":[".."], "not_searched":["<file>: why"]},
 "reasons":[{"id":"P-030", "kind":"base_object"|"extra_data"|"referenced_by"|"setting", "severity":"error"|"warning",
             "confidence":95, "referrer":{"form":"..","type":"..","edid":"..","plugin":".."} | null,
             "field":"XLKR.ref", "why_short":"..", "why_steps":["..",".."], "fix_hint":"..", "consequence":".."}],
 "summary":".."}
```

A failure is `{"ok":false,"code":"not_found"|"not_a_reference"|"bad_form"|"needs_data","message":"..","ref":".."}`.
`consequence` is for this plugin: a master-group plugin (`master_group`) gets the in-game effect; a plain plugin
gets "none" (the game makes every temporary reference of a non-master plugin persistent at load).

**Questions** (ops; the generic `confirm` mechanism). Both put a `persistence` object in the op's result:

```
"persistence":{"kind":"persistence_needed"|"make_persistent", "question":"..",
  "options":[{"answer":"yes","label":"Yes","confirm":true,"remember":false},
             {"answer":"yes_always","label":"Yes, and don't show this again","confirm":true,"remember":true},
             {"answer":"no","label":"No","confirm":false,"remember":false},
             {"answer":"no_always","label":"No, and don't show this again","confirm":false,"remember":true}],
  "default":"no", "written":false|true, "yes":"..", "no":"..", "refs":[<why JSON>, ..]}
```

- `persistence_needed`: an op clears 0x400 (`set-flags`) on a reference that has a reason. Refused with code and
  `confirm` `persistence_needed`; only the same op with `"confirm":["persistence_needed"]` (or the menu's answer)
  clears it (with a warning). `force` does not pass it: force stays for structural overrides.
- `make_persistent`: an op makes a field point at a temporary reference in a way that is a reason (a linked
  reference, an enable parent, a script property, a forced alias, a package target, a condition, ...). Without the
  kind in `confirm` the op is written and returns a warning and the question (`written: true`); with
  `"confirm":["make_persistent"]` the reference is made persistent too (a master's reference is copied here as an
  override first; `needs_data` without the masters' files). A link to a persistent reference, or one that is no
  reason, asks nothing.

**Check rules** (`skqe-w check`, validation rows with `status` `code`, ids from `persistence_reasons.csv`):
a temporary reference with a reason gives one finding per reason (code = the reason id, severity from the rule row,
the message its short reason); its own references and its masters' that it points at are judged, and an override it
made temporary is judged with its masters' referrers. `P-090` (warning): a persistent exterior reference whose grid
has no cell with LAND (a world with Use Land Data uses its parent's land at the same grid); a world with no LAND
at all (its parent's, with Use Land Data) is skipped. `P-091` (info, so off by
default): a persistent reference with no reason in the plugin and its masters.

## Cycles: `check` and the ops

A form that leads back to itself makes the game recurse or loop: one graph checker over FormID edges, applied to
leveled lists (`LVLI`, `LVLN`, `LVSP`: an `LVLO` entry naming a leveled list of any type: the game's evaluator recurses into all three), `NPC_` templates (`TPLT`, through
`NPC_` records only), worlds (`WNAM`, where every world in the loop takes its parent's land, LOD or climate: `PNAM`
bits 0x01, 0x02, 0x10), locations (`PNAM`) and perks (`NNAM`). The graph spans the plugin and its masters (`--data`),
each form's winning copy as the plugin sees it; iterative, linear in the graph (a 100,000-list chain is checked in
well under a second).

- `check`: one structural error per strongly connected group (a shortest cycle and the members, shortened past 100), listing its forms (`Owner.esm:XXXXXX` with the editor ID) and what the game
  does: codes `LEVELED_CYCLE`, `TEMPLATE_CYCLE`, `WORLD_PARENT_CYCLE`, `LOCATION_PARENT_CYCLE`, `PERK_CHAIN_CYCLE`; so
  `check` exits 1 without `--strict`. Each finding names its rule (`rule` in `--json`): `X-LVLI-CYCLE`, `X-LVLN-CYCLE`,
  `X-LVSP-CYCLE`, `X-NPC_-TPLT-CYCLE`, `X-WRLD-WNAM-CYCLE`, `X-LCTN-PNAM-CYCLE`, `X-PERK-NNAM-CYCLE` (listed by
  `skqe-w rules`; `--rule` limits the cycle checks to the rules named). A leveled-list cycle the game can't avoid (chance
  none 0, from `LVLD` or a readable `LVLG` global; and every list in it uses all its entries, `LVLF` exactly 0x04, or has
  only entries that lead back into it) is described as a crash; any other is still an error, described as not a certain
  crash; a spell list says no crash was found in the game code and the list can never resolve. An entry
  of count 0 is no edge.
- `check --load-order <plugins.txt> --data <Data>`: the graph spans every active plugin of the order (base masters, `Skyrim.ccc`,
  the starred lines of `plugins.txt`, every master before the other plugins: `skqe::LoadOrder`, shared with `build-db`, `why` and
  `list-dependents`), the last copy of a form winning; `--cycles-only` skips the per-plugin checks (seconds); a finding names the plugins whose copies make the
  group; reported for a plugin when its copy wins one of the members. Without it a plugin has its own masters only. Without the masters' files a cycle through a master
  can't be found, and the report says so (`skipped`).
- Ops: any op that would create a cycle is refused with `cycle` (the message names it; `force` writes it with a
  warning): `set` / `add-sub` of an `LVLO`, `TPLT`, a world's `PNAM`, a location's `PNAM`, a perk's `NNAM`, `remove-override`
  (the master's copy it uncovers), `add-record`,
  `duplicate`, `copy-as-new`, `copy-as-override`. Judged on the entries the op added. A world's `WNAM` that makes a
  loop of parents stays `circular_parent`, whatever the `PNAM` bits.

## Ask the tool: `describe`

```
skqe-w describe X.esp --form F [--field SPIT.cast_type] [--json] [--full] [--data <masters folder>]
skqe-w describe --type NPC_ --field ACBS.flags [--json]        from the catalogue and lookup tables alone
```

For each value (all of a record's, a subrecord's with `--field SPIT`, or one): `field` (the path `set` takes),
`kind`, `type`, `value`, the current `label` / `set` flags, `range`, `from` and `options` / `flags` (listed with
`--field` or `--full`, else counted), FormID `targets`, `editable: false` with `why`, a `note`, and `rules`.
Read-only. Example:

```
$ skqe-w describe Skyrim.esm --form Skyrim.esm:1076ED --field DATA.casting_type --json
{"ok":true,"form":"Skyrim.esm:1076ED","type":"MGEF","edid":"MGR21RestorationEffect","leaves":[
 {"field":"DATA.casting_type","kind":"enum","type":"int32","value":1,"label":"Fire and Forget",
  "range":["-2147483648","2147483647"],"from":"mgef_data_casting_type",
  "options":[[0,"Constant Effect"],[1,"Fire and Forget"],[2,"Concentration"]]}]}

$ skqe-w set Skyrim.esm --form Skyrim.esm:1076ED --field DATA.casting_type --value '"Concentration"' --out Y.esp
```

Read-only values say why: a list's count (`KSIZ` follows `KWDA`), a count kept in another value, a computed value,
a marker, a layout the catalogue has in question. Use `set` with `raw` or `force` only when you mean it.

## The edit menu: `edit`

```
skqe-w edit X.esp --form F [--data <folder>] [--load-order plugins.txt] [--db x.db].. [--overwrite] [--ascii] [--no-color]
```

A terminal menu over one record, for people. Its values are `describe`'s, numbered 1..N and grouped by subrecord.
A number edits one: an enum shows its options (the current one marked; a number picks), flags a `[x]` / `[ ]` list
(a number toggles, Enter finishes), any other value a prompt with its range; a refusal says why and asks again.
Every change is one `set` op; the menu has no rules of its own. A question (`cell_crossing`, `unknown_area`) is
asked: 1 Yes, 2 Yes and don't show this again, 3 No, 4 No and don't show this again; a kept answer is given
silently (a dim line) from then on.

| command | does |
|---|---|
| `/save <file>` | writes the plugin; refused in the game's folder (the one with SkyrimSE.exe) or below it, in the `--data` folder, onto the input unless `--overwrite`, onto another hard link of the input; a failed save keeps the session |
| `/undo`, `/diff` | take back the last change; the changes so far |
| `/check` | `check` on the plugin in memory |
| `/ops [file]` | the op list that reproduces the session (`skqe-w apply X.esp --ops file --out Y.esp`); the same folder rules as `/save` |
| `/find <question>` | `skqe dbq "<question>" --json` (skqe.exe beside skqe-w.exe; `--db` passed on), its rows numbered; a number opens the row's record in the plugin the row names (another plugin: a new menu), never a guess |
| `/prompts [reset [kind]]` | the questions and their kept answers; reset |
| `/clear`, `/help`, `/exit` | `/exit` asks once when changes are not saved |

At a value, option or answer prompt a line starting with `/` leaves the prompt and runs as a command (`//x` gives the
value `/x`). It reads a script of inputs on stdin too (each input echoed: a transcript); a script stops at the first
refusal, unknown number or unanswered question (exit code 1, the reason on stderr) unless `--keep-going`, and answers
a question with a line naming it: `cell_crossing 1`. Files: `edit_history.jsonl` and
`edit_settings.json` (kept answers) in `%LOCALAPPDATA%\skqe\dbq` (`SKQE_DBQ_STATE` overrides). Exit code 0: saved
or quit; anything else is an error, on stderr.

## ESLification plan, verify and run: `eslify`

```
skqe-w eslify plan   --data <Data> --plugin X.esp [--load-order plugins.txt] [--all-plugins] [--overlay <folder>] --out-plan <dir> [--overwrite]
skqe-w eslify verify <plan dir> --compacted <folder>
skqe-w eslify plan-check <plan dir>
skqe-w eslify run    --data <Data> --plugin X.esp --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--replace-catalog-map] [--pex <exe>] [--no-scripts]
skqe-w eslify rollback <project folder>
skqe-w eslify finish   <project folder>
skqe-w eslify run    <plan dir> --out <folder> [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts]
skqe-w eslify scan   --data <Data> [--plugin X.esp] [--load-order plugins.txt] [--all-plugins] [--out <folder>] [--report <file>] [--pex <exe>] [--no-scripts]
skqe-w eslify patch  --data <Data> --plugin <patch.esp> --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts] [--mod <folder>] [--master <name>]
```

`plan` is read only on Data (it refuses to write into a game Data folder). It decides whether the plugin can be
compacted and what that touches: eligibility (not already light: `already_light`; the own records fit a light
range: `too_many_records`; no record names a master index past the master list: `bad_master_index`; no dependent
with HEDR below 1.71 would receive an ID below 0x800: `dependent_header`; no dependent refused by apply-map:
`dependent_refused`, `dependent_unreadable`: a plugin that names the target but does not read; its master list is read
from its TES4 alone), the numbering (compact-light with `esl`, as a dry run: the one source of it), and every
dependent in Data, active or not. Per dependent: records to visit, overrides, expected changes, injected records (an
anomalous patch: left as it is, reported), `missing_refs` (CRITICAL: references to the plugin that no record
answers; when all of them are new IDs of the target's catalog map, `cause` says "made for the compacted <target>, but
Data holds the original: deploy the compacted copy, or reinstall a patch built for the original"). The catalog
(`<Data>\ESLification`) is read only: its map is compared with the numbering (`catalog_map`). A dependent with HEDR below
1.71 reads object IDs below 0x800 as Skyrim.esm's: such records are not injected, not missing, not the target's. The
plugin name is the one Data spells; `--out-plan` is guarded as the file plan.json (junctions included). It writes
`<dir>\plan.json` (a stamp of every plugin read: size, CRC32, SHA-256; range, counts, the per-dependent lists, `inputs`:
SHA-256 of the exe, patterns.json, plugins.txt, the plan's map files and the listing of Data's plugins, `order_free_lists`
and `known_lookalikes` (both empty), an `outside_files` placeholder with only the names of the FaceGen, voice and SEQ
files the map implies) and the map as `X.esp.json`, `X.esp.csv` and `X.esp_FormIDMap.txt`. Exit 0 eligible, 2 with the STOP
reasons (plan.json is still written, `eligible: false`).

`--overlay <folder>` (the out folder of earlier `eslify run`s): a plugin that is in the overlay folder is read from there
instead of Data, the target and the dependents alike; the dependents are the plugins named in either folder. Each stamp
in plan.json records the `path` it read, `overlay` records the folder, and plan-check, verify and run read the plugins
from those paths (a plan without `path` reads Data). The listing that plan-check compares covers the overlay folder's
plugins too, so a plugin added to either folder since the plan is noticed.

`plan-check` says whether the plan still describes Data (what `eslify run`, phase 3, calls first): every stamped
plugin, the listing of Data's plugins (and of the overlay folder's: name, size, time; a plugin added since may name the target as a master),
plugins.txt, patterns.json, the exe and the plan's own map files must be as planned; exit 0 yes, 2 with what changed.

`verify` runs plan-check, then compares a folder of compacted plugins (made with `compact-light --esl --dependents
--out`) with the originals the plan stamped in Data. A record twice, in the original or the copy, fails. Records the
plan did not list are byte-identical, header included. Listed records have the same header (flags such as Deleted and
Initially Disabled, form version, version control), decode to the planned values (old IDs mapped to new) with their
subrecords IN ORDER (only the field signatures in `order_free_lists` may have their list values compared as sets: none
by default), and hold no old FormID: not in a decoded field, not in a subrecord the decoder cannot read (unless
`known_lookalikes` lists that exact spot, "Plugin|FORMID|SIG@offset"); old-looking bytes in decoded non-FormID data
only warn. Overrides sit at their new IDs and under their renumbered parents; the groups around each record (temporary
or persistent children, blocks) are as before, an interior cell's block and sub-block following its own ID; no
record is added or lost. All of TES4: master list, flags, form version, every subrecord (ONAM with the renumbered IDs
mapped, INTV, INCC, author...), HEDR version, record count (follows the structure) and next object ID (the target: as
planned). The target has the ESL flag (not an .esl file). Every plugin the plan stamped is accounted for: a dependent
that needs no change or is an anomalous patch must be byte-identical when it is in the folder; a plugin in the folder
that the plan does not name fails; a missing active dependent fails, a missing inactive one warns; a Strings file in
the folder must be Data's. Localized plugins are compared without their text (the tables are compared as files).
Writes `<plan dir>\verify.txt`; exit 0 passed, 2 failed.

### `eslify run`

Compacts one plugin into an out folder, which is a mod of its own (a mod manager deploys it into Data):

```
<out>\X.esp                          the target (ESL flag set, unless it is an .esl file) and every dependent that needed an update
<out>\ESLification\X.esp_FormIDMap.txt   the catalog map (the old route's text format)
<out>\ESLification\X.esp.json, .csv      the map document: the numbering, the file before and after, each updated dependent
<out>\ESLification\projects\X.esp_<yyyymmdd_hhmmss>[_dry-run]\
        plan.json, plan.sha256, data_listing.txt, the plan's map files, verify.txt, run.txt (the console text),
        out_manifest.json, would_write.txt (dry run), backup\ (every file of <out> the run replaced, at its path)
```

`--out` is required: a folder that does not exist (it is made), an empty folder, or a folder that has an `ESLification\`
folder; any other folder is refused (`--out is required: an empty folder, or a folder holding existing eslification
projects (it has an ESLification\ folder)`; also when `--out` is the last argument with no value). An out folder inside
Data, or Data itself, is refused, and every file is written through the save guard. Data is never written: before
anything is made, and again for every file the run writes (the project folder, staging, backup, each destination), the
path is resolved past junctions and links and refused when it lies inside `--data` or a game folder (an `ESLification\`
junction in the out folder that leads into Data is refused). One run at a time per out folder: `<out>\ESLification\run.lock`
is held open with no sharing for the whole run and goes away with it (a file left by a dead process is no lock; a second
run says `another eslify run is using ...` only when the file is held open; any other failure gives the Windows error text and the path). A project whose `out_manifest.json` says `"state": "committing"` (a run that
died while it wrote) refuses the next run and says how to recover: `skqe-w eslify rollback <project>` finishes the undo from the manifest (a replaced file is put back from `backup\` only if a backup exists, else the file there must already match `replaced_sha256`; a new file is removed; `.skqe-part` leftovers are deleted) and marks it `rolled_back`; `skqe-w eslify finish <project>` checks that every listed file is in place with its SHA-256 and marks it `done` (for a run whose last manifest write failed).

With `--data` and `--plugin` the plan is made first (as `eslify plan`, with the out folder as `--overlay`: an earlier
run's output wins over Data's copy, so a dependent of two compacted plugins, compacted one after the other, ends with
both renumberings). With a plan dir, that plan is checked first (plan-check, and it must have been made for this out
folder: `eslify run --dry-run`, or `eslify plan --overlay <out>`); a stale plan, or one made for another folder, is refused
with nothing written. Stale includes a plan that read a plugin from Data while the out folder now holds a newer copy of
it (the stamp's path must be the file the plan would read now), and a plan that was run: after a commit the plan dir gets
a `committed.txt`, and a plan dir, or a project, that has been run is refused (`was already run`). A plan that is not
eligible: exit 2, the plan stays in the project folder, nothing else is written. The target's catalog map is read from
`<out>\ESLification` first, then Data's. A map in the out folder that is not the numbering the plan makes (a different
numbering, another kind of map, an unreadable file) stops the plan with `catalog_map_differs`, because the run would replace
it; `--replace-catalog-map` says to replace it (the old file goes to the backup like any replaced file). A catalog map in Data
is only reported.

The run: the target and every dependent the plan marks `update` (active or not) are renumbered into
`<project>\staging` (apply-map of the plan's map); a dependent marked `anomalous` is not touched and goes into the
injection report (`run.txt` and `out_manifest.json`: plugin, code, the records it injects); one marked `no_change` is
not written. The staged plugins are verified as `eslify verify` does; a failure removes staging, exits 2 and leaves
the out folder as it was (the project folder keeps plan.json, verify.txt and run.txt). The outside files (scripts,
configs, FaceGen, voice, SEQ) are then staged below `staging\` at the paths they get in the out folder (see "Outside files"
below). An error from that pass stops the run like a failed verify: staging is removed, the out folder is untouched, and the
project folder keeps run.txt with the reasons. Only then does anything
move into the out folder, in three steps. First every destination is checked and nothing is touched: the save guard, not
inside Data once links are resolved, nothing but a plain file in the way, a file there that can be renamed (nobody holds it
open without delete sharing; else `cannot be replaced`), and for a plugin that the copy there is the one the plan read.
Then `out_manifest.json` is written with `"state": "committing"` (every file, its new `sha256`, the `replaced_sha256` of the
file it replaces). Then each file that is replaced goes to `<project>\backup\<relative path>` (a rename, never a copy over
the destination: an out file that is a hard link of a Data file is moved away, not written into) and the staged file is
moved in; across volumes the bytes are copied beside the destination under a temporary name and renamed. Every written file
is read back and compared with the staged bytes by SHA-256. A failure puts every file back (`rolled back`; the manifest
says `"state": "rolled_back"`); a file that cannot be put back is named, and the manifest stays `committing`. At the end the
manifest says `"state": "done"`. It lists each file: path relative to the out folder, `kind` (plugin, map, script, config,
facegen, voice, seq), `source` (`out`, `loose`, `archive:<name>`, `generated`), `sha256` and, for a file that replaced one,
`replaced_sha256`. A file that was already in the out folder byte for byte is not written and not backed up: its entry has
`"unchanged": true` (and `replaced_sha256` equal to `sha256`), the console counts it apart, and undoing must leave it alone.
Undoing a run is putting its backup folder back over the out folder and deleting the manifest's other files that are not
`unchanged`.

A project that has been run is not verified again: `eslify verify <project>` on one (its `out_manifest.json` says `done` or
`committing`) refuses and says so, because its plan describes Data as it was before the run (the plugin listing and the
originals the run replaced, which are now in `backup\`, no longer match). What a run checks is checked in the run: the staged
plugins by verify before anything moves, every written file against its SHA-256 after. To verify later, verify a plan made
before the run (`eslify plan`, or the dry run's project folder, before it is run).

`--dry-run` makes the plan and the inventory of everything a real run would write: `would_write.txt` (each file with its
source, a renamed one with the path it was renamed from, the pending files, the script findings, the warnings), and plan.json's
`outside_files` (`counts` per kind, `files` with `old_path` and `source`, `notes`, `warnings`, `errors`, `pending`, and
`scripts`: the patched scripts, the FormIDs computed at run time, the literals that name the plugin but are not in the map,
the unreadable scripts); nothing is written outside the project folder. When the outside pass would fail (pex.exe not
found without `--no-scripts`, an unreadable file), the dry run says so and exits 2. `eslify run <that folder> --out <out>`
then makes the real run from it. `--all-plugins` (archives of inactive plugins count too), `--pex <exe>` and `--no-scripts`
belong to the outside-files pass. Exit 0 done, 2 refused or failed.

#### Outside files

Files that name the compacted plugin's records are renumbered into the out folder with the plugins, at their Data-relative
paths; each is read from the out folder first (an earlier run's output wins), then the loose file in Data, then the archive
the game loads last. Kinds in the manifest: `script` (compiled scripts patched by pex.exe: `--pex <exe>`, else pex.exe next
to skqe-w.exe, else on PATH; `--no-scripts` skips them), `config` (runtime config files that hold plugin + FormID pairs,
found with `eslify_config_formats.txt` next to skqe-w.exe or the built-in formats), `ledger` (`ESLification\X_config_ledger.txt`,
the record of the configs written: file, SHA-256 of the map's id pairs, SHA-256 of the input, SHA-256 of the output), `facegen` (FaceGeom meshes and tints of
moved NPCs, renamed to the new ID, the mesh's tint path rewritten), `voice` (voice files of moved INFO records, renamed),
and `seq` (the target's `seq\<plugin without extension>.seq`, made from the RENUMBERED target with the same generator as `generate-seq`: written when the target has start-game quests; when it has none and an old file exists in out, Data or an archive, nothing is written and a note says the old file lists quests that no longer need it. An old file is compared through the map and every difference is a warning. The re-read after the commit checks the file equals `SeqBytes` of the written plugin. `eslify patch` does not rewrite the master or the patch's own quests, so it makes no seq file. A seq file of a rewritten dependent that has an entry starting with the target's index in that dependent gets a note: it is not regenerated).

Note on user formats: a `regex` line in `eslify_config_formats.txt` is run by `std::regex` (ECMAScript), which matches recursively. On a large config file a pattern with alternation or nested repeats (for example `(a|b)*`) can overflow the stack and end skqe-w. Keep user regexes simple and anchored on literal text.

A config copy in the out folder that the ledger lists (found by its file and output SHA-256, whatever map made it) is never
renumbered itself: with the same id pairs it is left as it is (when the original it was made from is unchanged; if the original
changed, say a mod update, that is a warning and the new original is renumbered); under another map it is replaced by its
original renumbered under the new map, and if that original is gone or changed it is an error. A plugin name is read as the
target only when it is exactly the target; a prefix word listed in the format's `prefix` key (`NONE` by default) before the
name is trimmed, with a warning. A format whose `files` pattern searches the whole Data tree (`**.x` at the root) is said so
in a warning, and only the archive entries it matches are read. A plugin that is in neither Data nor the out folder loads no
archive; archive lists come from the `[Archive]` section of Skyrim.ini / SkyrimCustom.ini (a list the ini does not set keeps its
default, which ends with `Skyrim - Patch.bsa`); Skyrim.ccc is looked for next to Data and its absence is noted.

The outside files move in with the plugins: a replaced file goes to the backup first, each has a manifest entry with its
kind, source, SHA-256 and (renamed files) `old_path`. pex's state file `<out>.pexpatch.state` (beside the out folder, not
in it) is staged beside the staging folder and moved the same way (the old one goes to `<project>\backup`); the manifest has
it as `pex_state`. A file staged anywhere but under the staging folder is refused. The manifest also has `outside` (counts,
files, notes, warnings, pending, script findings) and `reread`.

After the commit every written file is read back (`reread` in the manifest and a line in run.txt, `ok` or `failed` per
file): its SHA-256 must equal the staged bytes'; a FaceGeom `.nif` is parsed and must name the new tint and not the old one;
a config is read again with its format and must hold no id of the plugin that the map still renumbers (ids that are also
another row's new id are left out of this check). A failed re-read rolls the commit back.

The catalog map text (`<Data>\ESLification\X.esp_FormIDMap.txt`: `!KEY=value` header lines, rows `OLD|NEW`) is read by
`apply-map --map` like a JSON or CSV map document; merge, version and rename maps are read, not applied. A line that
is not a valid row (bad hex, `;` for `|`, a `0x` prefix, one field or more than five) is an error naming the line.
Repeated header lines (`!STAGING`, `!PATCH`) are kept in order. A map text holds only the records that change: a
dependent overriding an unchanged record of the target is read as injecting it (use the JSON/CSV map document).

### `eslify scan`

```
skqe-w eslify scan --data <Data> [--plugin X.esp] [--load-order plugins.txt] [--all-plugins] [--out <folder>] [--report <file>] [--pex <exe>] [--no-scripts]
```

Read only; exit 0 always, 2 when it cannot run. What still uses the old IDs of the compacted plugins in the catalog. The maps are
every `*_FormIDMap.txt` compaction map of `<Data>\ESLification` and `<out>\ESLification` (the out folder's wins for a plugin), or
the one of `--plugin`. A map **fits** when the compacted plugin (the out folder's copy, else Data's) holds every moved new ID as an
own record and no moved old ID (an old ID that is also some row's new ID, a chain, does not count). Else it is listed under "Not in
effect" with the reason (`Data has the original, uncompacted plugin`, `the map does not fit the plugin`) and not scanned; a mapped
plugin that is not in Data is listed apart and not counted. For a fitting map: every active plugin naming it as master
(`--all-plugins`: every plugin, inactive ones marked `(inactive)`) is read with `AnalyseDependent`, the target's own IDs being the
compacted plugin's own records plus the old IDs (the text map holds only the rows that change, so an override of an unchanged record
is not an injection): `plugins to renumber` (overrides, references on old IDs), `ANOMALOUS` (records under the target's index that
are none of its records; such a patch is not offered for renumbering), `CRITICAL` (references no record answers). The outside files go
through the same library pass as `eslify run --dry-run` in scan mode: scripts (pex `--dry-run` with the catalog map: to patch, computed
IDs, not in the map; unreadable scripts are listed once at the end; pex not found is a note), FaceGen and voice files with the old
name and no file with the new name in any source, configs with pairs still on old IDs. A map with nothing to report prints no section.
The summary line is `N eslification(s) in effect, M with something to change, K not in effect`. `--report <file>` writes tagged lines
(`MAP`, `PLUGIN`, `ANOMALOUS`, `CRITICAL`, `SCRIPT`, `FACEGEN`, `VOICE`, `CONFIG`, `NOTEFFECT`, `ABSENT`, `UNREADABLE`, `SUMMARY`).

### `eslify patch`

```
skqe-w eslify patch --data <Data> --plugin <patch.esp> --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts] [--mod <folder>]
```

A patch installed after its masters were compacted. The patch is read from the out folder first, then Data (or the file given as a
path). Every master with a catalog map in effect on which the patch still has old IDs is applied in one run, in master order: one
apply-map per master (the map document is the JSON document beside the catalog map when it holds the same renumbering, else the text
map plus the compacted plugin's own records as unchanged rows), each step staged under the project folder and verified (the verify
rules of `eslify verify` for a dependent: only the listed records changed, no record added or lost, the rest byte-identical). A patch
that injects records under any of those masters is refused as ANOMALOUS (exit 2, nothing written, injection report); a patch with no
old ID is "nothing to do" (exit 0, nothing written, not even a project folder). After the chain, the staged patch is analysed again
against every applied map: no old ID left. Then the commit of `eslify run` (shared code): lock, backup of replaced files, manifest
(`out_manifest.json`, `command: patch`, `masters_applied`, `critical_missing_references`), re-read. The project folder is
`<out>\ESLification\projects\<patch>_patch_<stamp>[_dry-run]`. With `--mod <folder>` (the patch mod's own folder) its FaceGen, voice,
config and script files for those masters' forms are renumbered with the outside-files pass of `eslify run`; a file that names two of
the masters is refused (it cannot be renumbered for both in one pass). Without it the patch's own files are not looked at.
`--dry-run`: stages and verifies, writes `would_write.txt`, then drops staging.

`eslify run` prints, in run.txt and the console, an `INJECTION REPORT` (anomalous patches) and `CRITICAL MISSING REFERENCES`
(references no record answers); out_manifest.json has `injection_report` and `critical_missing_references`; plan.json has
`critical_missing_records`. A FaceGeom mesh is accepted by the re-read when it parses and names no old tint of its plugin; it must name
the new tint only when its source named the old one. Every file operation of run, patch and the editor's save uses the `\\?\` long path
form, so staged paths past 260 characters work.

## Giving a plugin the ESM flag: `esmify`

```
skqe-w esmify plan  --data <Data> --plugin X.esp --out-plan <folder> [--overlay <out folder>] [options]
skqe-w esmify run   --data <Data> --plugin X.esp --out <folder> [--dry-run] [options]
skqe-w esmify check --data <Data> --plugin X.esp [--overlay <out folder>] [options]
skqe-w esmify rollback <project folder>
skqe-w esmify finish   <project folder>
options: [--load-order <plugins.txt>] [--persist F[,F..]] [--persist-scripted] [--with-masters] [--no-scripts] [--allow-unreadable]
```

Turns `X.esp` into a master-flagged `X.esp`. The flag is the last change, made after everything it would break is fixed, refused or
reported. The name stays, no FormID changes, so archives, FaceGen, voice, SEQ, strings, scripts and dependents go on working as they
are and only the plugin itself is written.

**What the flag changes in the game.** A plain plugin's temporary references are made when the game starts and stay. A master's are made
when their cell loads and go when it unloads, so nothing finds them by FormID in between. A master's change to another master's
temporary reference, land or navmesh counts only when the header's ONAM lists it, and an ONAM entry without a record takes the
reference out of the game. A master's exterior cells are found by their grid through the world's groups (or its OFST table). Masters
load before all other plugins.

**Fixed:**

| rule | what | how |
|---|---|---|
| E-01 | a temporary reference with a persistence reason (section "Persistence"), in the plugin, its masters or any plugin in Data that can name it, active or not (a master's reference that the plugin changes: every plugin with that master); every copy of a referrer counts | made persistent and moved to the persistent references of its interior cell or its world |
| E-02 | a temporary reference that a compiled script (GetFormFromFile and the like, loose or in a loaded archive) or a config file (the formats of `eslify`) names by a literal FormID (not Base Object Swapper's `_SWAP.ini`, which compares FormIDs as references load) | the same |
| E-03 | a temporary change, or a deletion, of a reference that is persistent in a master | the same; the game would ignore it |
| E-04, E-05 | a persistent reference stored in a grid cell, or among temporary ones | moved to where the game reads a master's at start |
| E-06 | a temporary unique actor that no location's list names | made persistent |
| E-07 | a world's OFST | removed: the positions do not fit the changed file (`check`: one that fits the file, as in Bethesda's masters, is fine) |
| E-08, E-09 | ONAM, the record count, the next object ID | made again; deleted temporary overrides are listed too |
| E-10 | the ESM flag | set |

**Refused** (exit 2, nothing written):

- `plain_master`: a master of the plugin without the ESM flag. `--with-masters` converts the whole chain in order, all or nothing.
- `cell_unreachable`: an exterior cell the game would not find in a master (wrong block or sub-block, a second cell on the same grid, a
  persistent cell that is not marked), or whose references it would not read: the game makes one cell for a grid and reads a master's
  temporary references only for the cell of the plugin that loads last there. So another cell on the grid is refused when an active
  plugin that loads later has it (a plain one always does), and when one of the plugin's masters has it (then the master's references are
  the ones lost). A plugin that is flagged already has lost them, and neither plugin alone is at fault: that is reported.
- `persistent_cell`: the plugin's persistent cell for a world is not the first one the game reads, or the run would have to make a second.
  The game keeps the first and drops any other with its references.
- `cell_group`: cell children it would not read.
- `unreadable_plugin`: a plugin in Data that cannot be read, or has damaged records: it may name a reference that would be lost.
  `--allow-unreadable` goes on and lists it; `check` on a flagged plugin only lists it.
- A missing or unreadable master, damage in the plugin itself, a record twice, a bad master index, the Legendary Edition format.

**Reported**, for you to judge:

- **Load order** (E-30): every record the plugin wins today and loses as a master, with the plugin that wins then and whether the two copies
  hold different data. Those rows need a patch that loads last. All rows: `load_order_changes.csv`.
- **A plugin that is not active** is judged as if it and its masters were switched on, and the report says so: at its line in plugins.txt, or
  without one as the last plugin but for those that have it as a master. Plain plugins load after it once it is a master, and its own
  masters before it, at their lines; whether a master behind the last of those comes before or after it is not known, and the report
  names what depends on it.
- Exterior cells that scripts, packages or conditions name (E-31): none until the cell loads; the persistent flag does not help.
- Scripts that work out a FormID at run time, scripts and configs that do not read, config lines that name the plugin and are not understood (E-32). If one
  of them means a temporary reference, name it with `--persist`.
- Temporary references with scripts of their own (E-33): those scripts start with the game today, in a master when the cell first loads.
  `--persist <forms>` or `--persist-scripted` keeps them as they are.
- Large references (E-34), deleted navmeshes (E-35), other plugins' ONAM entries and changes that the game ignores (E-36, E-37).

**Saves.** The plugin's place in the load order changes. Best on a new game; what an existing save does is untested.

`plan` and `run` make the new file in a staging folder and check it there with a reader of their own, which repeats the game's way of
reading a master: every record is there once, with the same data, order and place but for the listed changes; every exterior cell is
found, every persistent reference read at start, every other one with its cell; ONAM is exact; no active plugin that loads later has another
cell on one of its grids; and the rules find nothing left. Any
difference: nothing is kept. `plan` then drops the file; `run` moves it into the out folder under `eslify run`'s rules (the same out folder
may hold the results of both, an earlier result is read before Data; lock, backup, manifest). Each writes `report.txt`, `report.json` and
`load_order_changes.csv` to its folder.

`check` looks at one plugin and writes nothing: exit 0 when it is master-flagged and has what a master needs, 2 when not; its last line says whether
`run` repairs it. A cell that loses its references to a plugin that loads later is listed (exit 0): `run` cannot repair that. What only other plugins,
scripts or configs ask for is listed and is no fault of the plugin (exit 0); unique actors (E-06) are a recommendation. The reader goes over the whole file too. `run` on
such a plugin repairs it. `rollback` undoes a run, finished or cut short, if the files are still the ones the run wrote, no plugin converted
later needs them, no other run in the folder stands half way, and nothing holds them open; else nothing is touched.

With the ESL flag too, both flags stay: the plugin is light and loads with the masters. `eslify` and `esmify` work in either order.

## String tables: `strings decompile` / `strings compile`

`skqe-w strings decompile <input> --out <file.json> [--language english] [--overwrite]` writes the string tables of a
plugin (.esm / .esp / .esl) or one table file (.STRINGS / .DLSTRINGS / .ILSTRINGS) as JSON. A plugin's tables are found as
the game finds them: loose `Strings\<name>_<language>.<EXT>` beside the plugin, then `<name>.bsa`, then
`Skyrim - Interface.bsa`; the first place that has a table wins, whole. The document is
`{"plugin":"Name.esp" or null,"language":"english","tables":{"strings":{"<id>":"text",...},"dlstrings":{...},"ilstrings":{...}},"sources":{...},"notes":{...}}`:
IDs are decimal strings in numeric order, text that is valid UTF-8 is a JSON string, anything else is `{"hex":"<bytes>"}`
(so is text with a NUL, which `compile` then refuses). A table that is not found is absent; `sources` names where each
came from (`file`, or `archive|member`); `notes` holds, per table, `damage` (entries pointing outside the file),
`duplicates` (directory entries that repeat an ID) and `conflicts` (IDs whose entries differ; the first entry is written).
A table file's language is taken from its name (`<base>_<language>.<EXT>`) unless `--language` is given; its `plugin` is
null.

`skqe-w strings compile <file.json> --out-dir <folder> [--name <base>] [--overwrite]` writes
`<folder>\Strings\<base>_<language>.<EXT>` for each table present, through the same writer the localize ops use (directory
sorted by ID, one copy of each text), so files written by that writer round-trip byte-identical; a file written by another
tool reads back to the same texts but may differ in entry order or shared texts. `<base>` is `plugin` without its
extension, or `--name`; a document with `plugin` null needs `--name`. Refused, with the reason and nothing written: not
JSON, a table that is not an object, an ID that is not a decimal number, ID 0, an ID over 32 bits, an ID written twice,
text that is neither a string nor `{"hex":..}`, bad hex, text with a NUL, and any existing file unless `--overwrite`.
Never into the game's folder or a game Data folder. Library: `src/edit/strings_json.h`.

## Asset files: `check-assets`

`skqe-w check-assets <folder | file.nif|.hkx|.dds|.pex | archive.bsa | plugin>... [--data <Data>] [--tier 2-4] [--strict] [--json] [--csv <file>] [--summary] [--threads N]`
looks for asset files that Skyrim Special Edition cannot use, or may not. Read-only; only headers and block tables are
read, nothing is decoded or converted (compiled scripts are read whole with the Papyrus reader, skqe-papyrus-tools).
`skqe-w check-assets --list-checks [--json]` prints the table below.

Inputs (several may be mixed; a file named twice is checked once):
- a folder: every `.nif`, `.hkx`, `.dds` and `.pex` under it, and every `.bsa` under it (linked folders are not followed);
- a `.nif`, `.hkx`, `.dds` or `.pex` file, or a `.bsa`;
- a plugin: the archives the game loads because of its name (`<name>.bsa`, `<name> - Textures.bsa` beside it, scripts in them included) and the
  loose folders named after it, `meshes\actors\character\facegendata\facegeom\<plugin>\` and
  `textures\actors\character\facegendata\facetint\<plugin>\`. Other loose files belong to no plugin by any rule:
  give the mod's folder. A bare plugin name is looked for in `--data`.

Tiers: 1 benign (worth knowing), 2 warning (wrong or odd, the game copes), 3 serious (not a proven crash, but not
good), 4 critical (might crash, will crash, or corrupts). `--tier` takes one (`3`), a list (`1,2,4`), a range (`2-4`)
or a mix (`1,3-4`); default `2-4`. The last column is the number of Bethesda files (the game's archives and the 74
Creation Club ones: 25433 meshes, 7705 Havok files, 35665 textures) the check finds; none of theirs is tier 2 or higher.

| ID | Tier | Finds | Bethesda files |
|---|---|---|---|
| AS-NIF-001 | 4 | Skyrim LE geometry: a NiTriStrips shape, or strips in a skin partition | 0 |
| AS-NIF-002 | 4 | a mesh that cannot be read (damaged, or not a NIF) | 0 |
| AS-NIF-003 | 4 | a NIF of another version (not Skyrim's; the game cannot load it) | 0 |
| AS-NIF-004 | 3 | a skinned mesh still in the LE layout (NiTriShape with a skin, no strips): not converted for SE | 0 |
| AS-HKX-001 | 4 | a 32-bit (Skyrim LE) Havok file | 0 |
| AS-HKX-002 | 4 | a Havok file that is XML or damaged | 0 |
| AS-HKX-003 | 1 | a Havok tagfile instead of a packfile | 6 |
| AS-DDS-001 | 3 | a texture that cannot be read (damaged, or not a DDS) | 0 |
| AS-DDS-002 | 3 | the file ends inside the largest mip | 0 |
| AS-DDS-003 | 3 | a format Direct3D 11 does not have, or a side over 16384 | 0 |
| AS-DDS-004 | 3 | a block-compressed (BC1-BC7) size that is not a multiple of 4 | 0 |
| AS-DDS-005 | 2 | smaller mips missing from the end of the file | 0 |
| AS-DDS-006 | 2 | more mips than the size allows | 0 |
| AS-DDS-007 | 1 | width or height not a power of two | 2 |
| AS-DDS-008 | 1 | not square (normal; there is no such requirement) | 1085 |
| AS-DDS-009 | 2 | a 24-bit RGB texture outside a `tintmasks` folder (Bethesda's 188 face tint masks are 24-bit and not reported) | 0 |
| AS-PEX-001 | 2 | `Game.GetForm` (byte 05 up to 0x7FFFFFFF) / `Game.GetFormEx` (byte 05-FD, FE light slot, FF a form created during play) with a hard-coded FormID | 0 |
| AS-PEX-002 | 2 | `Game.GetForm` / `Game.GetFormEx` with a computed FormID (cannot be checked statically) | 0 |
| AS-PEX-003 | 1 | `Game.GetForm` / `Game.GetFormEx` with a hard-coded FormID whose byte is 00-04 (the five official masters: reliable) | 2 scripts, 8 calls |
| AS-PEX-004 | 2 | `Game.GetForm` with a hard-coded FormID of 0x80000000 or above: always returns None | 0 |

Script checks (AS-PEX-*): `Game.GetForm(id)` takes a runtime FormID whose top byte is the plugin's position in the load order. That
position differs per installation, so a hard-coded id can point at another plugin's form, or at nothing; only the five official
masters (Skyrim.esm, Update.esm, Dawnguard.esm, HearthFires.esm, Dragonborn.esm, bytes 00-04) always load first in that order. Use
`Game.GetFormFromFile(<object id>, "<plugin>.esp")` instead. Creation Club content has no fixed position either: its .esm masters take slots from 05 up (by Skyrim.ccc and what is installed) and its .esl files are light plugins in the FE slot, so both are AS-PEX-001. Byte FF is the range of forms created during play, kept in the save, so a literal FF id depends on the save.
`Game.GetForm` takes a signed int, so it cannot take a FormID of 0x80000000 or above (unsigned; light-plugin FE ids and byte FF included): such a literal always returns None and is AS-PEX-004 instead of AS-PEX-001 (0x80000000 itself and below are fine; `Game.GetFormEx` is not affected). Use `Game.GetFormEx`, or better `Game.GetFormFromFile`. A computed id passed to `GetForm` that can reach that range needs `GetFormEx` too (said in AS-PEX-002).
One finding per call site: the script, the object, function and state, the instruction, the literal id (or `<computed FormID>`),
and the advice. A literal is a constant at the call, a local assigned a constant, or the initial value of an auto property or of a script variable the script never assigns (the finding says which: a plugin can set another value for a property, not for a plain variable). Only
`Game.GetForm` and `Game.GetFormEx` count (not `GetFormFromFile`, nor another class's `GetForm`). A script the Papyrus reader
refuses is not checked (a note counts them). AS-PEX-003 is tier 1: it is shown only with `--tier 1` or `--tier 1-4`.

Output: a text report (the findings under their check, then the counts), `--summary` the counts only; `--json` an
object with `tiers`, `checked`, `seconds`, `counts` (every check that found something, with `shown`), `findings`
(`id`, `tier`, `tier_name`, `file`, `entry` for a file in an archive, `detail`, `loaded`), `errors` and `notes`; `--csv <file>`
the shown findings (`tier,id,file,entry,detail,what,loaded,via,records`; `unknown` and two empty columns in file mode). The CSV is the only file written: never into the game's folder
or `--data`, and never under a game file's name.

Exit: 1 when a tier 4 finding is reported (with `--strict`, a tier 3 one too); a tier left out by `--tier` does not
count. 2 for a usage error, an input that is not there, or something that could not be read (and nothing failed).
Else 0. Uses up to 16 threads. Library: `src/asset_check.h`, the tier filter `src/check_tiers.h`.

### Database mode: only the files the game provably loads

`skqe-w check-assets --plugin-db <x_plugin.db> --assets-db <x_assets.db> [--loaded proven|possible|all] [--tier 2-4] [--strict] [--json] [--csv <file>] [--summary] [--threads N]`
or `skqe-w check-assets --build [--data <Data>] [--load-order <plugins.txt>] [--out-dir <folder>] ...` (the settings' `build.data`,
`build.load_order` and `output.dir` when not given; writes `<stamp>_plugin.db` and `<stamp>_assets.db`, one heavy run).

A troubled file matters only when the game loads it. The pair must be one snapshot: same `--stamp`, same Data folder and load
order, schema 20 (plugin) and 7 (assets), `asset_refs` and `nif_textures` built, and the same plugin files: build-assets records the
load order's plugins (name, size, write time) in `skqe_meta.load_order_plugins` and the check compares them, in order, with the plugin
database's `plugins` table (a mod update between the two builds is refused, naming the first plugin that differs; an assets database
from before this check is refused with "rebuild"). Checked first; a mismatch is refused with the way out. `--csv` and the output folder of `--build`
are never written inside the Data folder the databases were built from. A winning script the Papyrus reader refuses (`files.error` `pex calls: ...`)
loses its form lookups (and its AS-PEX-* findings); a note counts them.

Used forms (reachable from the roots over the form references of the winning records): placed objects (REFR ACHR PGRE PHZD PMIS
PARW PBAR PBEA PCON PFLA; initially disabled ones count, deleted ones do not), CELL, WRLD, LAND, LSCR, COBJ, IDLE, SMBN, SMQN,
SMEN, EQUP, MOVT, DOBJ, CLFM, WOOP, quests with Start Game Enabled (and the dialogue of used quests), playable RACE and HDPT, the
engine's forms, every Skyrim.esm form below 0x800, and forms a script fetches by literal: `GetFormFromFile` with a literal id and
plugin, `GetForm` / `GetFormEx` with a literal (the load order byte decides; a `GetForm` literal of 0x80000000 or above fetches nothing), `Quest.GetQuest` / `Keyword.GetKeyword` /
`GetFormFromEditorID` with a literal. Every winning script counts (loose or in an archive).

File graph: a winning record's `asset_refs` names (only its final values), a mesh's textures and extra data names, a Havok file's
resolved names (project -> character -> behaviour -> clips, `..\` applied), conventions (FaceGen and voice files of their NPC_ /
INFO, `meshes|textures\terrain\<worldspace>\`, `textures\interface\`, the `DynamicAnimationReplacer` and
`OpenAnimationReplacer` folders under `meshes\actors\`, which count as loaded). The file must be the winning copy of its path.

`loaded` levels: `proven`; `possible-script` (reached only through forms a script that computes the id or the plugin may fetch: the
plugin it names, or the script's own mod, i.e. the plugin whose archive holds it); `unused-records` (named only by winning records
nothing used reaches: harmless); `overridden-only`; `unreferenced`; `not-winner`. Tier: proven and possible-script keep the check's
tier, every other level is tier 1. `--loaded proven` (default) shows proven findings, `possible` adds possible-script, `all` every
level (add `--tier 1-4` to see the tier 1 ones). `via`: one shortest chain from a root (a script root says which call);
`records`: how many used records reach the file (`>=` when the search stopped at its cap). Exit 1 only for a proven finding of tier 4
(`--strict`: tier 3).

The checks and their IDs are the file mode's. Findings come from the facts the assets database holds (nif game / skin strips, hkx
pointer size and validity, dds header and size); a file the facts cannot settle (damaged or unlisted, or a mesh that may hold a
skinned NiTriShape) is read again whatever `--loaded` and `--tier` ask for (they only choose what is shown), so every run gives a
file the same verdict and the same counts per check ID and level. A copy of a path that does not win is read the same way (a mesh the facts call `both` may hold a skinned shape).
Scripts (AS-PEX-*): the call sites come from `pex_form_refs` (one row per Game.GetForm / GetFormEx call, the literal in `raw_id`, `kind
dynamic` for a computed one), no script is read. A script is as loaded as a record that attaches it makes it: the file graph has an
edge from a record to every script its VMAD names (`asset_refs`, scripts and fragments) and from a script to the script it extends
(`pex.parent_path`: the parent's code runs with the child's). So a script is `proven` when a used record attaches it, directly or
through a child, `unused-records` when only records nothing uses attach it, `overridden-only` when only an overridden version of a
record does, `unreferenced` when nothing does, `not-winner` for a copy another one beats. Limits: global-function libraries are not followed
(a script that no record attaches and that attached scripts only call global functions of, such as a shared `GetForm` helper, is `unreferenced`
here) and not shown by default (`--loaded all` shows it; a note counts such calls); scripts attached at run time by an SKSE
plugin are not seen either. AS-PEX-001, AS-PEX-002 and AS-PEX-004 are tier 2, so they never change the exit code.
A mesh the build recorded as `nif body: truncated` is AS-NIF-002
from the facts alone. The numbers of script-fetched and possibly fetched forms count distinct forms. A chain starts at a script
only for a form nothing else reaches; the chain of an overridden-only file names the plugin that holds the version and the one
that overrides it. Known limits: the plugin's own script lookups through JSON, INI distributors (SPID, KID, BOS) and
MCM/JContainers data are not followed; a script whose mod is not known (a loose script) does not take a computed lookup against any
plugin (a note counts them).

## Meshes: `nif inspect`

`skqe-w nif inspect <mesh> [--what header,bounds,textures,strings,skin,extra,collision|all] [--data <Data>]`
prints the NIF library's JSON for one Skyrim LE or SE mesh (default sections: header, bounds, textures). `<mesh>`
is a file, a path under the Data folder (the loose file, else the first archive there that holds it) or
`<archive>.bsa:<path>`. Read-only. The file it read is printed on stderr (`source: ...`). A name that could mean
two files is refused (exit 1, the choices listed): a relative file under both the current folder and `--data`, or an
entry held by several archives; name one (`archive.bsa:path`) or give `--game-winner` (the archive the game loads
last: its own archives, then plugin archives in load order from the masters, Skyrim.ccc and `--load-order`). A
mesh over 64 MiB is refused. Exit 0 printed, 1 the mesh was refused (not found, ambiguous, unreadable, damaged, not
Skyrim LE/SE, or this build has no NIF support), 2 usage. `skqe-w nif version` and `skqe-w --version` name the library
(`nif-ffi 1.5.0 (<commit>)`) or say "NIF support not built". Bounds are raw floats in the mesh's own space with
the root node's own transform excluded (`aabb`), the variant with it (`aabb_root_transform_applied`) and the one
without hidden shapes (`aabb_visible_only`); no rounding. The library is the Rust crate nif-ffi from the public repository
cecell/nif-rs (tag v1.5.0), built from a checkout pinned by one commit (`SKQE_NIF_FFI_DIR`, `SKQE_NIF=AUTO|ON|OFF`; the
release builds have it on Windows and Linux, see BUILDING-LINUX.md); a build without it works and skips every NIF feature and test (a
failure when `SKQE_NIF=ON` or `SKQE_REQUIRE_NIF=1`).

Test-only fault hooks: `SKQE_W_ESLIFY_FAIL_MOVE=<n>` (the n-th move of a commit fails) and `SKQE_W_ESLIFY_PATCH_CORRUPT=1` are compiled into every build, because the tests run the release skqe-w.exe; they do nothing unless `SKQE_W_TEST_HOOKS` is exactly `1`, and their value must be 1 to 9 digits and nothing else.
An option whose value starts with `--` (`--out --dry-run`) is refused as missing its value. `eslify run <plan dir> --replace-catalog-map` is refused (plan again with it). Plugin names in plan.json must be plain file names. The plan stamps the catalog map and map document in the out folder (present or absent); one placed or changed after the plan refuses the run.

Which copy of a compacted master counts (scan and patch): the game loads Data's copy, so that is the one checked; the out folder's copy is what a run wrote there, to be deployed. When both exist and differ, Data's must fit the map, else the state is `out copy not deployed / overridden in Data` (the out copy fits but Data's does not). A copy that is not the file the JSON map document records (size, CRC32) is accepted only when the records at the new IDs have the listed types and EDIDs, else `replaced since eslification`. A copy where some of the map's old IDs are still its records and some are not is `partly renumbered`; `uncompacted` means every moved old ID is its record. `eslify patch` refuses the three states above (exit 2) and `eslify scan` lists them under "Not in effect". `eslify patch --master <name>` patches one master at a time (for a config or script that names two compacted masters; the second run reads the first's result from the out folder).
Test hooks also include `SKQE_W_ESLIFY_PATCH_TOUCH=1` (the patch file changes between reading and the commit). A plugin path of 260 characters or more is opened through the extended-length form (a leading backslash-backslash-question-backslash).
