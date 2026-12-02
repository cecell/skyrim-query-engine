# Localized fields of the Beth 80 (phase 1)

`localized_fields.csv`: every `RECORD.SIGNATURE` path that holds a localized string (lstring), with the string table it
reads from, and how many of the 80 Bethesda plugins (5 masters + the Skyrim.ccc plugins of the play install) and how many
records have it set (non-zero string ID). Every lstring in the catalog is a whole subrecord value (or the arm of a union
that holds one: GMST.DATA, PERK.EPF2, PERK.EPFD), so no path has a leaf part. A list position is not part of a path.

* 83 paths on 53 record types: 66 STRINGS, 16 DLSTRINGS, 1 ILSTRINGS (INFO.NAM1).
* 77 occur in at least one of the 80 plugins. 6 are in the catalog but never occur in them (plugins = 0):
  ALCH.DESC, AMMO.ONAM, APPA.DESC, BPTD.DESC, CLAS.DESC, SOPM.FULL. They stay on the list (other mods use them).
* All 80 plugins are localized (TES4 flag 0x80). The list is the catalog's `_lstrings` object plus what occurs; nothing
  occurred that the catalog did not name.

## Coverage proof (`lstring_audit`, `build\lstring_audit.exe --data <Data> --patterns data\patterns.json --empty-dir <empty folder>`)

Each plugin is opened with no language, so every localized field keeps its string ID. An ID of a plugin's string table is
"reached" when some field of some record holds it (ID 0 means no string and is skipped). Checked against the tables of all
9 languages (loose files or inside the plugin's .bsa / "Skyrim - Interface.bsa"): 80 plugins x 9 languages.

English (what the game ships; 80 STRINGS files, 74 DLSTRINGS, 21 ILSTRINGS):

| table | IDs in the files | reached by a field | not reached |
|---|---|---|---|
| STRINGS | 49140 | 49136 | 4 |
| DLSTRINGS | 5748 | 5748 | 0 |
| ILSTRINGS | 44570 | 44570 | 0 |

Per plugin and file type, all languages: see `lstring_audit_output.txt` next to this file (one line per plugin and language,
`STRINGS reached/total  DLSTRINGS reached/total  ILSTRINGS reached/total`). Across all 9 languages: STRINGS 442232 of 442436,
DLSTRINGS 51764 of 51944, ILSTRINGS 401130 of 401130 (counted per file, so an ID in 9 languages counts 9 times).

In English every ID of every plugin was reached through the field the catalog names for its table (no ID is read through a
field of another table). The IDs left over, all explained as orphans (text the Creation Kit kept in the table after the
record that used it was removed or changed; no field of any record holds them):

* English: ccBGSSSE008-Wraithguard.esl STRINGS 39 ("Bthardamz Arcanex") and 62 ("Calixto's House of Curiosities");
  ccBGSSSE018-Shadowrend.esl STRINGS 36 ("Prisoner"); ccRMSSSE001-NecroHouse.esl STRINGS 304 ("Soul Cairn").
* Other languages only (the same IDs, plus a few more the translators' tables hold that the English one does not): 18 plugins in all,
  at most 11 IDs each, 204 STRINGS + 180 DLSTRINGS file entries in all, listed with their languages in the output file.
* How they were shown to be unreferenced: no decoded lstring field holds them, and a scan of every subrecord's bytes
  for each of these IDs found it only in binary or count fields (NAVI.NVPP, XRGD, OFST, KSIZ, COCT, ALST, INDX...
  small numbers that happen to equal the ID), never in a field the catalog names as an lstring or as text.
