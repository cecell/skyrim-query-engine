# skqeedit reference (compact)

A short reference for scripts and assistants. The README's `skqeedit` section is the long version for people.
This page has no per-field lists on purpose: **ask the tool** (`skqeedit describe`, below) what a field is,
holds and takes.

## Running ops

```
skqeedit <op> X.esp --key value ... (--out Y.esp | --dry-run) [--data <masters folder>] [--load-order plugins.txt]
skqeedit apply X.esp --ops ops.json (--out Y.esp | --dry-run)      a JSON list of ops; the first failure saves nothing
skqeedit ops                                                       every op with all its arguments
```

- `--key value` becomes the op's `"key": value`; values parse as JSON (numbers, lists, objects), else text.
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
  documents, `--csv` reports, `rebuild --out-dir`.

## Ops

| op | required | what it does |
|---|---|---|
| `set` | `form` or `type`, `field`, `value` or `raw` | one value (`DATA.damage`), several (`"value":{...}`), or a whole subrecord's bytes; `type` in place of `form`: every record of that type (an unknown type such as `npc_` is `bad_type`; none in the plugin is a warning) |
| `add-sub` | `form`, `sig`, `value` or `raw` | a new subrecord, placed where the Creation Kit writes it |
| `remove-sub` | `form`, `sig` | a subrecord (`occurrence` for one of several); list counts follow |
| `move-sub` | `form`, `sig`, `occurrence`, `to` | reorder subrecords of one signature |
| `add-item` / `remove-item` | `form`, `sig`, `item` | a FormID list's item (KWDA, CNTO, LVLO, ...); counts follow |
| `add-record` | `type` | a new record (`edid`, `subs`, `parent` for cell children) |
| `copy-as-override` | `from`, `form` | a master's record into this plugin as an override |
| `copy-as-new` | `from`, `form` | a record of another plugin as a new record of this one |
| `duplicate` | `form` | a copy of a record with a new FormID, named `<stem>DUPLICATE001` and up as the Creation Kit names it unless `edid` is given (result: `newEditorId`) |
| `change-formid` | `form`, `objectId` | renumber one own record and every reference to it |
| `remove-override` / `delete-record` | `form` | drop an override / delete a record (`withChildren`) |
| `set-flags` | `form`, `set` / `clear` | record header flags (`"0x400"`) |
| `move-ref` | `form`, `cell` or `position` (`world`) | move a placed reference to another cell, by cell or by position |
| `move-vertex` | `form`, `index`, `x`, `y`, `z` | move one vertex of a NAVM's geometry (NVNM); it moves for every triangle that uses it; the result's `stale` lists the derived data now out of date |
| `move-edge` | `form`, `triangle`, `edge`, `a`, `b` | set both end points (`{"x":..,"y":..,"z":..}`) of a triangle's edge (edge 0: vertex 0 to 1, 1: 1 to 2, 2: 2 to 0) |
| `snap-edge-to-cell-border` | `form`, `triangle`, `edge` | put an open edge of an exterior navmesh onto the nearest cell line (cells are 4096 units) |
| `finalize-navmesh` | `cell` (`split-tjunctions`, `empty-navmeshes`, `clockwise`, `grid`, `plan`) | what the Creation Kit's Finalize Cell does to a cell's navmeshes, from plugin data (needs `--data`, `--load-order`): portals along the borders, triangle grids, door links and XNDP, the save-time rules, the NAVI entries and bounds; only changed records are written (section below) |
| `add-condition` / `move-condition` | `form`, `condition` | CTDA conditions, checked as the Creation Kit does |
| `vmad-*` | `form`, ... | scripts, properties, fragments, aliases (see `skqeedit ops`) |
| `add-master` / `remove-master` | `name` | masters, placed by the load order rules (`redirect` to move references) |
| `sort-masters` / `clean-masters` | | order masters by load order / drop unused ones |
| `set-header` | any of `author`, `description`, `version`, `esm`, `esl`, `nextObjectId` | the TES4 header |
| `set-form-version` | `form`, `version` | a record's form version |
| `refresh-header` / `rebuild-onam` | | record count, next object ID, ONAM |
| `regenerate` | `what` (`world-bounds`, `cell-fields`, `info-chain`, `location-lists`, or `all`; a list or a comma string), `keep_rnam_ofst` (the old `drop_rnam_ofst: true` is accepted and does nothing; `false` is refused) | data the Creation Kit rewrites on every save: a world's NAM0 / NAM9 from its cells (masters' included), exterior and persistent cells' DATA 0x02 (overrides too) and, for the plugin's own new cells only, XCLW / LTMP / persistent XCLC, new-world defaults, every held world's RNAM and OFST dropped (the Creation Kit writes neither, whatever its settings; `keep_rnam_ofst` keeps them), and each topic's INFO order, PNAM chain and TIFC (a PNAM naming an INFO that is not in the chain yet, a later one, another topic's, a missing form or the INFO itself, puts the INFO first, like a PNAM of 0). A child world's bounds cover its own cells only. Masters needed for worlds and topics they own (`--data`; `needs_data` / `master_missing`). `skqeedit regenerate X.esp --what world-bounds,info-chain --data D --out Y.esp`. `location-lists` (also the op `regenerate-locations`): the lists as the Creation Kit writes them, LCID / ACID (Initially Disabled references without XESP, one entry per list entry), LCEP / ACEP (one {ref, parent, flags} entry per list entry of a reference with XESP, unused bytes zero), only the last XLRT of a reference counts and the earlier ones are removed from it, and a master's cell given a new location lists the cell's unoverridden master temporary references (and, for an exterior cell, the world's persistent references that lie in it) in LCSR. Refusals leave the plugin unchanged: `unnamed_form`, `split_info_group` (info-chain), `opaque_record`. `skqeedit regenerate-locations X.esp --data D --out Y.esp` works as a command too |
| `localize` / `delocalize` / `convert-text-utf8` | | text into / out of string tables; text to UTF-8 |
| `undelete-refs` / `clean-itm` / `clean` | | undelete and disable deleted references; drop identical-to-master records |
| `upgrade-le` | | a Skyrim LE plugin to SE form |
| `compact-light` / `renumber` / `apply-map` | `esl` (compact-light) | renumber own records (writes a FormID map); update a plugin by a map. compact-light: 0x800-0xFFF for up to 2,048 own records, 0x001-0xFFF for 2,049-4,095 (HEDR 1.71 + master only); `esl` sets the ESL flag afterwards; an ESL-flagged plugin is refused (`already_light`, `force` overrides) |

`generate-seq <plugin> (--out <file.seq> | --out-dir <folder>) [--overwrite]` writes the plugin's .seq file: the FormIDs
((master count << 24) | object ID, u32 little-endian, no header) of its own new, non-deleted quests whose DNAM flags have
bit 0x1 (Start Game Enabled), in file order; overrides of a master's quests are never listed; no such quest gives a
0-byte file. The index is the plugin's own place in its master list, whatever its light flag; it does not copy the odd numbering the Creation Kit gave in a test session whose non-base master file was newer than the plugin's (see `seq.h`). `--out-dir` writes `<folder>\seq\<plugin without extension>.seq` (`Ambriel.esp` -> `seq\Ambriel.seq`); `--out` naming the plugin itself is refused. Never into a game Data folder (the same guard as every
file); library: `src/edit/seq.h` (`SeqEntriesOf`, `SeqBytes`, `WriteSeqFile`, `SeqFileNameOf`).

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
| `float` | a number, or text parsed exactly (`"1.5"`); `"Default"` where the field has a default. float32: any value whose float32 rounding is finite, so `"3.4028235e38"` (FLT_MAX) is in range | NaN and infinity on every float-based kind (float32, div / scaled, color 0-255, radians shown as degrees); out of the type's range (`*_div100` and scaled types: their shown range) |
| `bool` | `true` / `false`, `"true"` / `"false"` in any case, `1` / `0` | another number is written only with `force` (it is what a byte the game reads as true can hold) |
| `formid` | `Owner.esm:XXXXXX`; `""` or `0` for none | a form of the wrong record type (`wrong_type`), an owner that is no master |
| `string` / `lstring` | text (UTF-8); a localized plugin's text field takes text (a string table entry) or a string ID | |
| packed member | as its kind (`int` within its bits, e.g. bits 0-29: `0 to 1073741823`; `bool`; `enum` / `flags` when linked); the integer's other bits stay | |
| any | `"raw:<hex>"` for the exact bytes of one value; `"raw":"<hex>"` (in the op) for a whole subrecord | |

Several values of one subrecord at once: `"field":"DATA","value":{"pos_x":10.0,"pos_z":3.0}` (each member is an
ordinary set with every check).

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
C-NAVM-002 to 006 and 012 to 017 (more rules: C-NAVM-018 to 049, section Navmesh integrity below) (an NVNM that does not decode, or does not read to its end, is an error: 017; a vertex or edge-link index out of range, a door link triangle out of range, NaN or
infinite vertices, repeated vertices, the grid's cell count, a missing grid, flat triangles); those the game crashes
on are errors.

## Finalize a cell: `finalize-navmesh`

```
skqeedit finalize-navmesh --cell Owner.esm:XXXXXX --data <Data> --load-order <plugins.txt> [--plugin out.esp] [--split-tjunctions ask|yes|no] [--empty-navmeshes ask|delete|keep] [--clockwise report|rewind] [--grid ck|safe]
skqeedit finalize-navmesh X.esp --cell .. --data .. --out Y.esp        on an existing plugin, like any op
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
the cells and worlds those records sit in, and the NAVI record.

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
and its islands counted (triangles joined by a shared pair of vertex indices; a navmesh with several is reported, with what the
Creation Kit would make of each, and never split into new navmeshes); (6) the `NAVI` entries (`NVMI`) of C's navmeshes and of those that lost or gained a portal are rebuilt, with
the island bounds of C and its neighbours (**not for a cell whose navmeshes overlap**: the simplified bounds are not
computed; its entries keep the bounds they had or have none, and a warning names each entry when the cell holds a navmesh with no
entry or one that changed, `navi.bounds_not_recomputed`); `NVPP` is copied from the last `NAVI` and not recomputed, and no `NVSI`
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
(XNDP before and after); `splits`; `islands` (per navmesh with several: `ck_would_split` (the Creation Kit splits only a navmesh with no inconsistent edge: an open slot
where another triangle shares the vertex pair, a slot naming a triangle that does not share it, or two triangles running a shared edge the same way; otherwise it writes the navmesh back
as it is, islands kept, and `blocking_counts` and `blocking_edges` (kind, rule, triangle, edge) say why; what follows is what a split would make), `stays` and `new_navmeshes`, each with its triangles and
vertices as original indices in the order the Creation Kit gives them, and `new_object_id`: the plugin's next object id + 0x5100
(the jump the Creation Kit makes over the base masters it loads, so it depends on them) + 1 for each further one; the neighbours'
portals into the moved triangles are removed, not moved); `empty_navmeshes`; `one_way_links_cleaned` (portals into C with none back); `markers_on_no_navmesh`;
`doors_without_partner`; `link_order_only_kept_as_was`; and `navi` (the entries written, the cells whose bounds were
rebuilt, where `NVPP` came from). Refusals: `needs_data`, `not_found` (no such cell), `bad_op` (a persistent cell, a bad
argument), `not_decodable` (a navmesh of C does not read), `split_tjunction`, `empty_navmesh`.

`add-sub` and `remove-sub` of a whole `NAVM` `NVNM` are refused (`navmesh_geometry`) unless `force`: the geometry is changed
with `move-vertex`, `move-edge`, `snap-edge-to-cell-border` or `set NVNM` (guarded), and a navmesh is removed with
`delete-record`.

## Navmesh integrity: `check` rules C-NAVM-018 to 049, `navmesh-report`, `navmesh-world`

`check` judges a plugin's navmeshes, navmesh info entries (`NAVI` `NVMI`) and doors that name a navmesh with 32 rules beyond the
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

Open edges are also compared between the navmeshes of one cell (042 to 044, `tri` the first navmesh's triangle). The cell the game
files an unparented navmesh under (its scratch cell, `Skyrim.esm:000025`) is not paired. A navmesh with no parent cell in the plugin,
or with record flag 0x80000000, counts as being in no worldspace for C-NAVM-028, as a source and as a target.

Plugins are identified by their full path, never by file name. A plugin that is listed is always read from its own path; a master is
found by name in the `--data` folders and then in the plugin's own folder (`navmesh-report` without `--data` has no fixed folder: every plugin finds its masters in its own folder only); a master name found as two files there, or a world
with two plugins of one file name, is ambiguous only when the bytes differ (a copy of the same file is the same plugin); an ambiguity is reported (`plugins_ambiguous`, a skipped line in `check`) and not judged. The info map rules (029 to 031, 039,
040) use the model the Creation Kit's black-box runs give: 030 walks both lists of an entry (the edge list and the preferred list) and reports an id with no info entry the same way; 031 takes a portal listed in either list as listed; 029 is for id 0 and for an id whose entry the map leaves out (the one other source of that line is not known); an entry the map
leaves out (flag 0x08, a deleted or empty navmesh, a navmesh listed as deleted by a NAVI) is judged for nothing. A findings list is capped per
rule and call, and the cap only limits what is listed: the counters in `counts.csv` and the closing row (`N more like these were not listed`, also for the mirrors with `--mirrors`) are exact. A navmesh flagged 0x80000000 is no partner of any overlap or open-edge test (035, 042 to 044).

`skqeedit navmesh-world --plugins <list file> --csv <out.csv> [--member N | --all] [--mirrors] [--flip] [--rule ID,..]` runs these
rules over a whole load order given as a list of plugin paths (one per line, load order): the findings of the last plugin, of
plugin N (0 is the first) or of every plugin, with every navmesh, cell and info entry taken from the winner in the whole list (only C-NAVM-034 and 036 look at the order of the files). `--mirrors` keeps a finding that is the same as an
earlier one seen from the other triangle (C-NAVM-019 and 022 are found from both triangles); `--flip` judges the links of the mesh
as a Creation Kit save leaves it after it turns every clockwise triangle over (first two vertices, slots and link bits trade places).

`skqeedit navmesh-report <plugin|folder|--list file>... --out <folder> [--data <folder>]... [--shard i/n] [--no-overlap] [--no-rules] [--cap N]`
writes tables for many plugins, each judged with its masters (searched in the `--data` folders, then the plugin's own folder) and
counting only the records the plugin holds itself:

- `item1_navi_connections.csv`: `NVMI` connections (edge and preferred-edge lists) between navmeshes in cells that do not touch.
  Classes: `adjoining_orth`, `same_cell`, `diagonal`, `dist2plus`, `other_world`, `interior_exterior`, `interior_other_cell`,
  `unknown_position` (an exterior cell no CELL record of the world gives a grid position, and the navmesh key and info entry do not either: a deleted copy takes the position of the master's copy), `unresolved` (the target's cell is in no file read). Only the non-adjoining, unknown and unresolved ones are listed; all are counted.
- `item2_portals.csv`: the same classes for the edge link table of each navmesh's `NVNM`.
- `item3_empty_navmeshes.csv`: deleted, no `NVNM`, zero vertices, zero triangles, undecodable.
- `item4_islands.csv`: navmeshes with two or more islands (triangles joined by a shared pair of vertex indices), triangles per island, portals per island,
  and the number of components when one shared vertex joins, and whether the Creation Kit would split them when it saves (`ck_would_split`: only a navmesh with no
  inconsistent edge is split; the three kinds of blocking edge are counted: an open slot where another triangle shares the vertex pair, a slot naming a triangle that does not
  share it, two triangles running a shared edge the same way). The counters `i4.multi_island_ck_would_split` / `_would_not_split`, `i4.multi_island_blocked_<kind>` and
  `i4.single_island_blocked` carry the totals.
- `item5_overlaps.csv`: pairs of navmeshes of one cell (at least one held by the plugin) and pairs of islands of one navmesh that lie
  on one another. A vertex screen (count of a's vertices inside one of b's triangles in plan view, and within 1, 2, 8, 16, 64 units of its
  plane) both ways; for a pair with a vertex within 64 units, the exact plan area of a within N units of b and the other way round
  (clipping, N = 1, 2, 8, 16, 64), the plan overlap at any height, the mean and largest vertical gap. Class: `exact_copy` (same vertex set within 0.01),
  `near_duplicate` (90 percent of each within 2 units), `partial_overlap`, `stacked_layer` (overlapping in plan view, nearly nothing within 64 units),
  `touching` (counted, not listed: under one square unit of overlap).
- `findings.csv` and `counts.csv`/`totals.csv`: every rule's findings (at most `--cap` per plugin and rule) and exact counters.

## Mod profile and bash tags: `profile`

`skqeedit profile <plugin|folder>... [--list file] [--data <folder>]... [--load-order plugins.txt] [--json | --csv] [--out <folder>] [--bash-tags-csv <file>] [--shard i/n] [--threads N] [--tag-lists ordered|unordered] [--tags-compat analyzer] [--base-copy winning|defining] [--include-bethesda] [--pending-mb N] [--no-itm] [--no-tags] [--tags <csv>] [--itm-masters <folder>] [--evidence N] [--ccc <Skyrim.ccc>]`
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

Library (linked by skqe and skqeedit, `src/profile.h`): load the table once with `bashtags::Table::LoadData` (or `LoadAnalyzerData` for the analyzer's rules,
`LoadFile`), then
`Options o; o.dataDirs = {Data}; o.tags = &table; o.loadOrder = LoadOrder(...); o.evidencePerTag = N; Profiler(catalog, o).Run(path, &profile, &err)` (`LoadOrder` is
`skqe::LoadOrder`, db_build.h: without it the masters' list order picks the copy a plugin overrides, and no FormID is checked against the loaded plugins).
`Options::itm` is off by default. One `Profiler` per thread; the catalog and the table may be shared. `profile.tags` holds the tags in first-fired order, each with
its record count and evidence (record, field, what, old, new); `BashTagsCsvHeader()` / `BashTagsCsvRow(profile)` write the BashTags.csv layout;
`TakeAmbiguous()` lists masters found as two files.

### Bashed patch: `bashed-patch compare`

`skqeedit bashed-patch compare --input <config.json> --patch <patch.esp> --data <Data> --out <folder> [--winner-only] [--no-carry-compression] [--mergers 315|dev] [--threads N]`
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

`skqeedit ops` describes every op's own refusals.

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
skqeedit why X.esp --form F [--data <folder>] [--load-order <plugins.txt> | --db <x.db>] [--json]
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

**Check rules** (`skqeedit check`, validation rows with `status` `code`, ids from `persistence_reasons.csv`):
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
  `skqeedit rules`; `--rule` limits the cycle checks to the rules named). A leveled-list cycle the game can't avoid (chance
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
skqeedit describe X.esp --form F [--field SPIT.cast_type] [--json] [--full] [--data <masters folder>]
skqeedit describe --type NPC_ --field ACBS.flags [--json]        from the catalogue and lookup tables alone
```

For each value (all of a record's, a subrecord's with `--field SPIT`, or one): `field` (the path `set` takes),
`kind`, `type`, `value`, the current `label` / `set` flags, `range`, `from` and `options` / `flags` (listed with
`--field` or `--full`, else counted), FormID `targets`, `editable: false` with `why`, a `note`, and `rules`.
Read-only. Example:

```
$ skqeedit describe Skyrim.esm --form Skyrim.esm:1076ED --field DATA.casting_type --json
{"ok":true,"form":"Skyrim.esm:1076ED","type":"MGEF","edid":"MGR21RestorationEffect","leaves":[
 {"field":"DATA.casting_type","kind":"enum","type":"int32","value":1,"label":"Fire and Forget",
  "range":["-2147483648","2147483647"],"from":"mgef_data_casting_type",
  "options":[[0,"Constant Effect"],[1,"Fire and Forget"],[2,"Concentration"]]}]}

$ skqeedit set Skyrim.esm --form Skyrim.esm:1076ED --field DATA.casting_type --value '"Concentration"' --out Y.esp
```

Read-only values say why: a list's count (`KSIZ` follows `KWDA`), a count kept in another value, a computed value,
a marker, a layout the catalogue has in question. Use `set` with `raw` or `force` only when you mean it.

## The edit menu: `edit`

```
skqeedit edit X.esp --form F [--data <folder>] [--load-order plugins.txt] [--db x.db].. [--overwrite] [--ascii] [--no-color]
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
| `/ops [file]` | the op list that reproduces the session (`skqeedit apply X.esp --ops file --out Y.esp`); the same folder rules as `/save` |
| `/find <question>` | `skqe dbq "<question>" --json` (skqe.exe beside skqeedit.exe; `--db` passed on), its rows numbered; a number opens the row's record in the plugin the row names (another plugin: a new menu), never a guess |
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
skqeedit eslify plan   --data <Data> --plugin X.esp [--load-order plugins.txt] [--all-plugins] [--overlay <folder>] --out-plan <dir> [--overwrite]
skqeedit eslify verify <plan dir> --compacted <folder>
skqeedit eslify plan-check <plan dir>
skqeedit eslify run    --data <Data> --plugin X.esp --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--replace-catalog-map] [--pex <exe>] [--no-scripts]
skqeedit eslify rollback <project folder>
skqeedit eslify finish   <project folder>
skqeedit eslify run    <plan dir> --out <folder> [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts]
skqeedit eslify scan   --data <Data> [--plugin X.esp] [--load-order plugins.txt] [--all-plugins] [--out <folder>] [--report <file>] [--pex <exe>] [--no-scripts]
skqeedit eslify patch  --data <Data> --plugin <patch.esp> --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts] [--mod <folder>] [--master <name>]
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
died while it wrote) refuses the next run and says how to recover: `skqeedit eslify rollback <project>` finishes the undo from the manifest (a replaced file is put back from `backup\` only if a backup exists, else the file there must already match `replaced_sha256`; a new file is removed; `.skqe-part` leftovers are deleted) and marks it `rolled_back`; `skqeedit eslify finish <project>` checks that every listed file is in place with its SHA-256 and marks it `done` (for a run whose last manifest write failed).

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
to skqeedit.exe, else on PATH; `--no-scripts` skips them), `config` (runtime config files that hold plugin + FormID pairs,
found with `eslify_config_formats.txt` next to skqeedit.exe or the built-in formats), `ledger` (`ESLification\X_config_ledger.txt`,
the record of the configs written: file, SHA-256 of the map's id pairs, SHA-256 of the input, SHA-256 of the output), `facegen` (FaceGeom meshes and tints of
moved NPCs, renamed to the new ID, the mesh's tint path rewritten), `voice` (voice files of moved INFO records, renamed),
and `seq` (the target's `seq\<plugin without extension>.seq`, made from the RENUMBERED target with the same generator as `generate-seq`: written when the target has start-game quests; when it has none and an old file exists in out, Data or an archive, nothing is written and a note says the old file lists quests that no longer need it. An old file is compared through the map and every difference is a warning. The re-read after the commit checks the file equals `SeqBytes` of the written plugin. `eslify patch` does not rewrite the master or the patch's own quests, so it makes no seq file. A seq file of a rewritten dependent that has an entry starting with the target's index in that dependent gets a note: it is not regenerated).

Note on user formats: a `regex` line in `eslify_config_formats.txt` is run by `std::regex` (ECMAScript), which matches recursively. On a large config file a pattern with alternation or nested repeats (for example `(a|b)*`) can overflow the stack and end skqeedit. Keep user regexes simple and anchored on literal text.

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
skqeedit eslify scan --data <Data> [--plugin X.esp] [--load-order plugins.txt] [--all-plugins] [--out <folder>] [--report <file>] [--pex <exe>] [--no-scripts]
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
skqeedit eslify patch --data <Data> --plugin <patch.esp> --out <folder> [--load-order plugins.txt] [--all-plugins] [--dry-run] [--pex <exe>] [--no-scripts] [--mod <folder>]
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

## Meshes: `nif inspect`

`skqeedit nif inspect <mesh> [--what header,bounds,textures,strings,skin,extra,collision|all] [--data <Data>]`
prints the NIF library's JSON for one Skyrim LE or SE mesh (default sections: header, bounds, textures). `<mesh>`
is a file, a path under the Data folder (the loose file, else the first archive there that holds it) or
`<archive>.bsa:<path>`. Read-only. The file it read is printed on stderr (`source: ...`). A name that could mean
two files is refused (exit 1, the choices listed): a relative file under both the current folder and `--data`, or an
entry held by several archives; name one (`archive.bsa:path`) or give `--game-winner` (the archive the game loads
last: its own archives, then plugin archives in load order from the masters, Skyrim.ccc and `--load-order`). A
mesh over 64 MiB is refused. Exit 0 printed, 1 the mesh was refused (not found, ambiguous, unreadable, damaged, not
Skyrim LE/SE, or this build has no NIF support), 2 usage. `skqeedit nif version` and `skqeedit --version` name the library
(`nif-ffi 1.5.0 (<commit>)`) or say "NIF support not built". Bounds are raw floats in the mesh's own space with
the root node's own transform excluded (`aabb`), the variant with it (`aabb_root_transform_applied`) and the one
without hidden shapes (`aabb_visible_only`); no rounding. The library is built from a pinned source checkout
(`SKQE_NIF_FFI_DIR`, `SKQE_NIF=AUTO|ON|OFF`); a build without it works and skips every NIF feature and test (a
failure when `SKQE_NIF=ON` or `SKQE_REQUIRE_NIF=1`).

Test-only fault hooks: `SKQEEDIT_ESLIFY_FAIL_MOVE=<n>` (the n-th move of a commit fails) and `SKQEEDIT_ESLIFY_PATCH_CORRUPT=1` are compiled into every build, because the tests run the release skqeedit.exe; they do nothing unless `SKQEEDIT_TEST_HOOKS` is exactly `1`, and their value must be 1 to 9 digits and nothing else.
An option whose value starts with `--` (`--out --dry-run`) is refused as missing its value. `eslify run <plan dir> --replace-catalog-map` is refused (plan again with it). Plugin names in plan.json must be plain file names. The plan stamps the catalog map and map document in the out folder (present or absent); one placed or changed after the plan refuses the run.

Which copy of a compacted master counts (scan and patch): the game loads Data's copy, so that is the one checked; the out folder's copy is what a run wrote there, to be deployed. When both exist and differ, Data's must fit the map, else the state is `out copy not deployed / overridden in Data` (the out copy fits but Data's does not). A copy that is not the file the JSON map document records (size, CRC32) is accepted only when the records at the new IDs have the listed types and EDIDs, else `replaced since eslification`. A copy where some of the map's old IDs are still its records and some are not is `partly renumbered`; `uncompacted` means every moved old ID is its record. `eslify patch` refuses the three states above (exit 2) and `eslify scan` lists them under "Not in effect". `eslify patch --master <name>` patches one master at a time (for a config or script that names two compacted masters; the second run reads the first's result from the out folder).
Test hooks also include `SKQEEDIT_ESLIFY_PATCH_TOUCH=1` (the patch file changes between reading and the commit). A plugin path of 260 characters or more is opened through the extended-length form (a leading backslash-backslash-question-backslash).
