"""Builds data/ut_reference.sql from the earlier database's ut_ lookup tables.

An earlier database of this project defined these lookup tables: CTDA
functions, data types, display transforms, enum and flag kinds with their
values, stored formats. This takes their .sql exports (schema + INSERTs, one
file per table) and writes one file build-db runs inside its own transaction
(so BEGIN / COMMIT are dropped).

Then it renames the kinds and writes ut_field_links from data/ut_kind_names.csv:
one row per usage of a flag or enum kind (record type, subrecord, field), with
its name by the rule {rt}_{fs} for flag sets, {rt}_{fs}_{leaf} for enumerations
and {rt}_head for record header flags (all 4 characters of each signature, no
"_flags" suffix; user, 2026-11-15). A kind several fields used gets one copy per
usage. The map was made from the earlier database's own field links (its
st_record_types / st_rt_fs_columns / st_fs_fields exports) and the links added
2026-11-10, as build-db bound them at schema 11. build-db binds st_columns by
these links first, then by name.

Between the two, data/ut_value_fixes.csv corrects the lists themselves (by the kinds' earlier names, so a
kind copied per usage carries the corrected values): one row per value or bit to name ("set", replacing an
older name), to remove ("drop": not a value the field can hold), a new kind ("kind"), or a whole kind to remove
("delete": a list no field uses any more).

usage: python -I tools/import_ut_tables.py <ut export dir> data/ut_kind_names.csv data/ut_reference.sql
           [data/ut_value_fixes.csv]
       python -I tools/import_ut_tables.py --value-names data/ut_reference.sql

The second form only rewrites the block made from data/ut_value_names.csv and data/ut_value_links.csv (value
names shown by describe and bound by build-db; they change nothing a write accepts).
"""
import csv
import os
import sys

# Links the earlier database didn't have, added 2026-11-10: flag sets it
# defined but never bound to a field. Each was checked against the 5 masters +
# USSEP: every set bit of the column has a name in the set (quest aliases'
# bit 16 excepted, on 43 aliases). "*" = every record type with that field.
# Notes: QUST FNAM holds both reference- and location-alias flags; the
# reference-alias set names the same bit positions (only bit 0's wording,
# Reserves Reference / Location, differs). SCEN FNAM is the scene's and each
# action's; the action set is the scene set plus bits 15-17.
# A curated link replaces the earlier database's link for the same field:
# EFSH DATA's efsh_flags names the same bits 0-7 as its efsh_flags_unused and
# 7 more. CAMS DATA keeps the earlier link (cams_data_flags): cams_flags swaps
# bits 1 and 2, and no camera shot in the 80 Bethesda plugins sets only one
# of them, so neither order can be confirmed from data.
EXTRA_LINKS = [
    ("ARMA", "DNAM", "weight_slider_female", None, "arma_dnam_weight_slider"),
    ("ARMA", "DNAM", "weight_slider_male", None, "arma_dnam_weight_slider"),
    ("BOOK", "DATA", "flags", None, "book_flags"),
    ("CELL", "XCLL", "inherits", None, "cell_xcll_inherit_flags"),
    ("DUAL", "DATA", "inherit_scale", None, "dual_inherit_flags"),
    ("EFSH", "DATA", "flags_unused", None, "efsh_flags"),
    ("FURN", "FNPR", "entry_points", None, "furn_entry_point_flags"),
    ("FURN", "MNAM", "active_markers", None, "furn_mnam_flags"),
    ("LCTN", "ACEP", "flags", None, "lctn_enable_parent_flags"),
    ("LCTN", "LCEP", "flags", None, "lctn_enable_parent_flags"),
    ("PACK", "PKDT", "general_flags", None, "pack_pkdt_flags"),
    ("PERK", "EPF3", "script_flags", None, "perk_epf3_flags"),
    ("QUST", "FNAM", "flags_ref_alias", None, "qust_alias_fnam_flags"),
    ("RACE", "DATA", "flags_2", None, "race_data_flags2"),
    ("SCEN", "FNAM", "flags", None, "scen_action_fnam_flags"),
    ("WTHR", "NAM1", "disabled_cloud_layers", None, "wthr_nam1_cloud_layers"),
    ("*", "DSTD", "flags", None, "dstd_stage_flags"),
]

TABLES = ["ut_data_types", "ut_stored_formats", "ut_disp_transforms", "ut_enum_kinds", "ut_enum_values",
          "ut_flag_kinds", "ut_flag_values", "ut_ctda_functions"]


def read_csv(folder, name):
    with open(os.path.join(folder, name + ".csv"), encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f))


def sql_text(s):
    return "NULL" if s is None else "'" + s.replace("'", "''") + "'"


def field_links(ut_dir, st_dir):
    enum = {r["id"]: r["kind_name"] for r in read_csv(ut_dir, "ut_enum_kinds")}
    flag = {r["id"]: r["kind_name"] for r in read_csv(ut_dir, "ut_flag_kinds")}
    sig = {r["id"]: r["sig"] for r in read_csv(st_dir, "st_record_types")}
    fs = {r["id"]: (sig.get(r["fk_record_type"]), r["fs_sig"]) for r in read_csv(st_dir, "st_rt_fs_columns")}
    links = set()
    for r in read_csv(st_dir, "st_fs_fields"):
        e, g = enum.get(r["fk_lookup_kind"]), flag.get(r["fk_flag_kind"])
        rt, sub = fs.get(r["fk_rt_fs"], (None, None))
        if not (e or g) or not rt or not sub or sub == "Record Header":  # record flags: record_flags_v
            continue
        links.add((rt, sub, r["leaf_id"], e, g))
    return sorted(links, key=lambda x: (x[0], x[1], x[2]))


def read_kind_map(path):
    with open(path, encoding="utf-8", newline="") as f:
        return list(csv.DictReader(line for line in f if not line.startswith("#")))


def value_fixes_sql(path):
    """kind_table (enum / flag), kind, value (a position, or a bit for flags), action (kind / set / drop / delete), label."""
    out = ["-- value fixes: data/ut_value_fixes.csv"]
    with open(path, encoding="utf-8", newline="") as f:
        rows = list(csv.DictReader(line for line in f if not line.startswith("#")))
    for r in rows:
        k, v, col = ("ut_flag_kinds", "ut_flag_values", "bit") if r["kind_table"] == "flag" else ("ut_enum_kinds", "ut_enum_values", "position")
        kind = sql_text(r["kind"])
        fk = f"(SELECT id FROM {k} WHERE kind_name = {kind})"
        if r["action"] == "kind":
            out.append(f"INSERT INTO {k} (kind_name, description) VALUES ({kind}, {sql_text(r['label'] or None)});")
        elif r["action"] == "set":
            out.append(f"INSERT INTO {v} (fk_kind, {col}, label) VALUES ({fk}, {int(r['value'])}, {sql_text(r['label'])}) "
                       f"ON CONFLICT (fk_kind, {col}) DO UPDATE SET label = excluded.label;")
        elif r["action"] == "drop":
            out.append(f"DELETE FROM {v} WHERE fk_kind = {fk} AND {col} = {int(r['value'])};")
        elif r["action"] == "delete":  # a whole list no field uses any more, values and all
            out.append(f"DELETE FROM {v} WHERE fk_kind = {fk};")
            out.append(f"DELETE FROM {k} WHERE kind_name = {kind};")
        else:
            sys.exit("unknown action in " + path + ": " + r["action"])
    return out


MARK = "-- value names: data/ut_value_names.csv, data/ut_value_links.csv"


def value_links_sql(data):
    """The display-only value names: the lists of data/ut_value_names.csv and table ut_value_links."""
    def rows(name):
        with open(os.path.join(data, name), encoding="utf-8", newline="") as f:
            return list(csv.DictReader(line for line in f if not line.startswith("#")))

    out = [MARK]
    made = set()
    for r in rows("ut_value_names.csv"):
        k, v, col = ("ut_flag_kinds", "ut_flag_values", "bit") if r["list_type"] == "flag" else ("ut_enum_kinds", "ut_enum_values", "position")
        if r["list"] not in made:
            made.add(r["list"])
            out.append(f"INSERT INTO {k} (kind_name, description) VALUES ({sql_text(r['list'])}, NULL);")
        out.append(f"INSERT INTO {v} (fk_kind, {col}, label) VALUES ((SELECT id FROM {k} WHERE kind_name = {sql_text(r['list'])}), "
                   f"{int(r['value'])}, {sql_text(r['label'])});")
    out.append("CREATE TABLE ut_value_links (record_type TEXT NOT NULL, subrecord TEXT NOT NULL, field TEXT NOT NULL,"
               " enum_kind TEXT, flag_kind TEXT, PRIMARY KEY (record_type, subrecord, field)) WITHOUT ROWID;")
    for r in rows("ut_value_links.csv"):
        enum = r["list"] if r["list_type"] == "enum" else None
        flag = r["list"] if r["list_type"] == "flag" else None
        out.append(f"INSERT INTO ut_value_links VALUES({sql_text(r['record_type'])},{sql_text(r['subrecord'])},"
                   f"{sql_text(r['field'])},{sql_text(enum)},{sql_text(flag)});")
    out.append("")
    return out


def add_value_names(path):
    """Rewrites only the value-names block at the end of an existing ut_reference.sql."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    text = text.split(MARK)[0].rstrip("\n") + "\n\n"
    text += "\n".join(value_links_sql(os.path.dirname(os.path.abspath(path))))
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def kind_names_sql(rows):
    """Renames the kinds (data/ut_kind_names.csv) and gives a kind shared by several
    usages one copy per usage, values and all: {rt}_{fs} flag sets, {rt}_{fs}_{leaf}
    enumerations, {rt}_head record header flags."""
    out = ["-- kind names: data/ut_kind_names.csv"]
    groups = {}
    for r in rows:
        names = groups.setdefault((r["kind"], r["old_name"]), [])
        if r["new_name"] not in names:
            names.append(r["new_name"])
    for (kind, old), names in sorted(groups.items()):
        k, v, col = ("ut_flag_kinds", "ut_flag_values", "bit") if kind == "flag" else ("ut_enum_kinds", "ut_enum_values", "position")
        first = names[0]
        if first != old:
            out.append(f"UPDATE {k} SET kind_name = {sql_text(first)} WHERE kind_name = {sql_text(old)};")
        for n in names[1:]:
            out.append(f"INSERT INTO {k} (kind_name, description) SELECT {sql_text(n)}, description FROM {k} WHERE kind_name = {sql_text(first)};")
            out.append(f"INSERT INTO {v} (fk_kind, {col}, label) SELECT (SELECT id FROM {k} WHERE kind_name = {sql_text(n)}), {col}, label "
                       f"FROM {v} WHERE fk_kind = (SELECT id FROM {k} WHERE kind_name = {sql_text(first)});")
    return out


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--value-names":
        add_value_names(sys.argv[2])
        return
    if len(sys.argv) not in (4, 5):
        sys.exit(__doc__)
    ut_dir, kind_map, out = sys.argv[1:4]
    lines = ["-- Lookup tables carried forward from an earlier database of this project,",
             "-- generated by tools/import_ut_tables.py. Do not edit by hand.", ""]
    for t in TABLES:
        with open(os.path.join(ut_dir, t + ".sql"), encoding="utf-8") as f:
            for line in f:
                s = line.rstrip("\n")
                if s.strip().upper() in ("BEGIN;", "COMMIT;", "BEGIN TRANSACTION;"):
                    continue
                lines.append(s)
        lines.append("")
    if len(sys.argv) == 5:
        lines += value_fixes_sql(sys.argv[4])
        lines.append("")
    rows = read_kind_map(kind_map)
    lines += kind_names_sql(rows)
    lines.append("")
    # one link per usage of a kind, by the kind's new name
    links = sorted({(r["record_type"], r["subrecord"], r["leaf"], r["new_name"] if r["kind"] == "enum" else None,
                     r["new_name"] if r["kind"] == "flag" else None) for r in rows if r["link"] == "1"},
                   key=lambda x: (x[0], x[1], x[2]))
    lines.append("-- ut_field_links")
    lines.append("CREATE TABLE ut_field_links (record_type TEXT NOT NULL, subrecord TEXT NOT NULL, leaf TEXT NOT NULL,"
                 " enum_kind TEXT, flag_kind TEXT, PRIMARY KEY (record_type, subrecord, leaf)) WITHOUT ROWID;")
    for rt, sub, leaf, e, g in links:
        lines.append(f"INSERT INTO ut_field_links VALUES({sql_text(rt)},{sql_text(sub)},{sql_text(leaf)},"
                     f"{sql_text(e)},{sql_text(g)});")
    lines.append("")
    lines += value_links_sql(os.path.dirname(os.path.abspath(out)))
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    print(f"wrote {out}: {len(lines)} lines, {len(links)} field links")


if __name__ == "__main__":
    main()
