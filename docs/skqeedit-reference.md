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
  and `message`. `force: true` lets an op past a refusal that says "force"; it then warns.
- Never writes into a `Skyrim Special Edition\Data` folder and never replaces its input.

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
| `duplicate` | `form` | a copy of a record with a new FormID |
| `change-formid` | `form`, `objectId` | renumber one own record and every reference to it |
| `remove-override` / `delete-record` | `form` | drop an override / delete a record (`withChildren`) |
| `set-flags` | `form`, `set` / `clear` | record header flags (`"0x400"`) |
| `move-ref` | `form`, `cell` or `position` (`world`) | move a placed reference to another cell, by cell or by position |
| `add-condition` / `move-condition` | `form`, `condition` | CTDA conditions, checked as the Creation Kit does |
| `vmad-*` | `form`, ... | scripts, properties, fragments, aliases (see `skqeedit ops`) |
| `add-master` / `remove-master` | `name` | masters, placed by the load order rules (`redirect` to move references) |
| `sort-masters` / `clean-masters` | | order masters by load order / drop unused ones |
| `set-header` | any of `author`, `description`, `version`, `esm`, `esl`, `nextObjectId` | the TES4 header |
| `set-form-version` | `form`, `version` | a record's form version |
| `refresh-header` / `rebuild-onam` | | record count, next object ID, ONAM |
| `localize` / `delocalize` / `convert-text-utf8` | | text into / out of string tables; text to UTF-8 |
| `undelete-refs` / `clean-itm` / `clean` | | undelete and disable deleted references; drop identical-to-master records |
| `upgrade-le` | | a Skyrim LE plugin to SE form |
| `compact-light` / `renumber` / `apply-map` | | renumber own records (writes a FormID map); update a plugin by a map |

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
its id as the code; `force` writes it with a warning.

- `cell_crossing`: a placed reference (REFR, ACHR, PGRE, ...) in an exterior cell of a world may not be moved
  into another cell by a `set` of `DATA.pos_x` / `pos_y` (one value, several, or raw bytes). The cell is
  `floor(v / 4096)` on each axis (so -1.0 is cell -1 and 4096.0 is cell 1), the same rule `move-ref` places by.
  The refusal names the destination cell (editor ID, else `Owner.esm:XXXXXX`), its grid and its world, or says
  no cell exists there (this plugin and, with `--data`, its masters searched). References in a world's
  persistent cell and interior references are exempt. Use `move-ref` to move a reference to another cell.

## Error codes (the common ones)

| code | meaning |
|---|---|
| `bad_op` | the op's shape: a missing or unknown key, two keys that exclude each other |
| `bad_value` | the value does not fit the field's kind or range (the message says what it takes) |
| `bad_field` / `not_found` / `ambiguous_field` | no such field or form; a field that occurs several times needs `SIG[n]` |
| `wrong_type` / `form_missing` / `index_past_masters` | a FormID of the wrong type, of a missing form, or of no master |
| `cell_crossing` | a position set would move an exterior reference into another cell (use `move-ref`) |
| `cell_placement` | a CELL edit that disagrees with where the cell sits |
| `layout_dependency` / `readback` | the write would change how later values decode, or does not read back as asked |
| `linked_subrecord` | a list's count: edit the list instead |
| `catalog_open` | the catalogue's layout of these bytes is in question: use `raw`, or `force` |
| `no_pattern` / `not_decodable` / `not_a_leaf` | the subrecord can only be set with `raw` |
| `load_only` | a field the Creation Kit reads but never writes |
| `needs_data` | the masters' files are needed: give `--data` |
| `no_cell` | `move-ref` to a grid with no cell |
| `localized_damage` / `strings_missing` | a localized plugin's text and its string tables disagree |
| `duplicate_edid` / `id_in_use` / `duplicate_form` | the editor ID or FormID is taken |
| `master_missing` / `master_in_use` / `master_order` | master list problems |
| `bad_header` | the TES4 header is damaged |

`skqeedit ops` describes every op's own refusals.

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
