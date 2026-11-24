"""Rule-based patch categories from a `skqeedit patch-decisions` database (read only).

Usage: python -I tools/patch_decision_categories.py <decisions.db> <out folder> [--min-share 0.8] [--min-rows 50]

Every decision row (one field of one override record) is put in a category by its record type and the top-level
subrecord of its field (the first rule that matches wins, see CATEGORIES). A record belongs to the categories of its
rows; a plugin's primary category is the one with the most rows, and it is listed in every category that holds at
least 20 percent of its rows.

Automatability: for each category and each (type, field) the share of rows that a candidate rule reproduces
(r_winner: keep the last master copy; r_last_change: the last copy that changed the field from the base wins;
r_merge: lists and flags merged from the base by every copy's additions and removals, scalars as r_last_change;
r_base: the vanilla or defining copy). Shares are given on the contested rows (some master's edit would be lost
without a patch) and on the judged rows (every row but own edits). A category or field is automatable when its best
single rule reproduces at least --min-share of its contested rows and there are at least --min-rows of them.

Writes: categories.csv, category_fields.csv, plugin_categories.csv, aspects.csv, examples.csv, record_classes.csv.
contested_rows are the contested rows where the patch took an existing value (the rule shares' base); contested_own_rows
are contested rows where it wrote a value of its own (no rule can reproduce those).
"""
import csv
import os
import sqlite3
import sys

REF_TYPES = {"REFR", "ACHR", "PGRE", "PMIS", "PBEA", "PFLA", "PCON", "PBAR", "PARW", "PHZD"}
ITEM_TYPES = {"WEAP", "ARMO", "ARMA", "AMMO", "ALCH", "BOOK", "MISC", "INGR", "SLGM", "KEYM", "SCRL", "APPA"}
MAGIC_TYPES = {"SPEL", "MGEF", "ENCH", "PERK", "SHOU", "WOOP"}
OBJECT_TYPES = {"CONT", "ACTI", "FURN", "DOOR", "STAT", "MSTT", "FLOR", "TREE", "LIGH", "TACT", "SCOL", "IDLM"}
NPC_LOOK = {"TINI", "TINC", "TIAS", "TINV", "TETI", "TEND", "QNAM", "PNAM", "HCLF", "NAM6", "NAM7", "NAM8", "NAM9",
            "NAMA", "FTST", "WNAM", "ANAM", "MODL", "MODT", "OBND"}
CELL_LIGHT = {"XCLL", "LTMP", "XCIM"}
CELL_WATER = {"XCLW", "XCWT", "XWEM", "XWCN", "XWCU", "XWCS"}
CELL_ENV = {"XCAS", "XCMO", "XLCN", "XCLR", "XOWN", "XILL", "XEZN", "XCCM", "XRNK", "XCMT"}
REF_PLACE = {"DATA", "XSCL", "XESP", "<flags>"}

# id, name, rule text, matcher(type, sig)
CATEGORIES = [
    ("C01", "placement", "REFR/ACHR/PGRE/... DATA (position, rotation), XSCL, XESP (enable parent), header flags",
     lambda t, s: t in REF_TYPES and s in REF_PLACE),
    ("C02", "reference properties", "the other fields of placed references (base NAME, links, lock, owner, teleport, location ref types, scripts ...)",
     lambda t, s: t in REF_TYPES),
    ("C03", "navmesh", "NAVM, NAVI", lambda t, s: t in ("NAVM", "NAVI")),
    ("C04", "landscape", "LAND", lambda t, s: t == "LAND"),
    ("C05", "cell lighting", "CELL XCLL, LTMP, XCIM", lambda t, s: t == "CELL" and s in CELL_LIGHT),
    ("C06", "cell water", "CELL XCLW, XCWT, XWEM, XWCN, XWCU", lambda t, s: t == "CELL" and s in CELL_WATER),
    ("C07", "cell environment", "CELL XCAS (acoustics), XCMO (music), XLCN (location), XCLR (regions), XOWN, XEZN, XCCM, XILL",
     lambda t, s: t == "CELL" and s in CELL_ENV),
    ("C08", "cell flags and names", "the other CELL fields (DATA flags, FULL, EDID, XCLC, header flags ...)", lambda t, s: t == "CELL"),
    ("C09", "worldspace", "WRLD", lambda t, s: t == "WRLD"),
    ("C10", "dialogue", "DIAL, INFO", lambda t, s: t in ("DIAL", "INFO")),
    ("C11", "quests and scenes", "QUST, SCEN", lambda t, s: t in ("QUST", "SCEN")),
    ("C12", "form lists", "FLST", lambda t, s: t == "FLST"),
    ("C13", "crafting", "COBJ", lambda t, s: t == "COBJ"),
    ("C14", "leveled lists", "LVLI, LVLN, LVSP", lambda t, s: t in ("LVLI", "LVLN", "LVSP")),
    ("C15", "NPC appearance", "NPC_ face and body: tint layers, QNAM, PNAM head parts, HCLF, NAM6-NAMA, FTST, WNAM, ANAM, model, bounds",
     lambda t, s: t == "NPC_" and s in NPC_LOOK),
    ("C16", "NPC gameplay and AI", "the other NPC_ fields (ACBS, AIDT, PKID, SNAM factions, SPLO, CNTO, outfits, class, race, voice, perks, scripts ...)",
     lambda t, s: t == "NPC_"),
    ("C17", "races", "RACE", lambda t, s: t == "RACE"),
    ("C18", "items", "WEAP, ARMO, ARMA, AMMO, ALCH, BOOK, MISC, INGR, SLGM, KEYM, SCRL, APPA", lambda t, s: t in ITEM_TYPES),
    ("C19", "magic and perks", "SPEL, MGEF, ENCH, PERK, SHOU, WOOP", lambda t, s: t in MAGIC_TYPES),
    ("C20", "objects", "CONT, ACTI, FURN, DOOR, STAT, MSTT, FLOR, TREE, LIGH, TACT, SCOL, IDLM", lambda t, s: t in OBJECT_TYPES),
    ("C21", "locations, regions, encounter zones", "LCTN, REGN, ECZN, LCRT", lambda t, s: t in ("LCTN", "REGN", "ECZN", "LCRT")),
    ("C22", "factions and classes", "FACT, CLAS, OTFT, CSTY, VTYP", lambda t, s: t in ("FACT", "CLAS", "OTFT", "CSTY", "VTYP")),
    ("C23", "packages and idles", "PACK, IDLE", lambda t, s: t in ("PACK", "IDLE")),
    ("C24", "weather, sound and visuals", "WTHR, CLMT, IMGS, IMAD, LGTM, WATR, SOUN, SNDR, MUSC, MUST, EFSH",
     lambda t, s: t in ("WTHR", "CLMT", "IMGS", "IMAD", "LGTM", "WATR", "SOUN", "SNDR", "MUSC", "MUST", "EFSH")),
    ("C25", "other", "any other record type", lambda t, s: True),
]

# Cross-cutting aspects (reported apart, any record type).
ASPECTS = [("keywords", {"KWDA", "KSIZ"}), ("scripts", {"VMAD"}), ("conditions", {"CTDA", "CIS1", "CIS2"}),
           ("names and text", {"FULL", "DESC", "NNAM", "RNAM", "ITXT", "SHRT"}), ("models", {"MODL", "MODS", "MODT", "MOD2", "MOD3", "MOD4", "MOD5"})]

OWN = {"new_value", "added", "removed", "new_entries", "removed_entries", "merged_plus_new", "reordered"}  # as the scanner's own-edit set
NOT_JUDGED = {"count_of_list", "unknown_text", "unused_field"}
RULES = ["r_winner", "r_last_change", "r_merge", "r_base"]


def sig_of(field):
    if field.startswith("<"):
        return field
    return field.split(".")[0].split("[")[0].split("@")[0]


def category_of(t, s, cache={}):
    k = (t, s)
    if k not in cache:
        for cid, name, _, m in CATEGORIES:
            if m(t, s):
                cache[k] = cid
                break
    return cache[k]


def columns(db, table):
    return {r[1] for r in db.execute("PRAGMA table_info(%s)" % table)}


def main():
    args = [a for a in sys.argv[1:]]
    min_share, min_rows = 0.8, 50
    if "--min-share" in args:
        i = args.index("--min-share"); min_share = float(args[i + 1]); del args[i:i + 2]
    if "--min-rows" in args:
        i = args.index("--min-rows"); min_rows = int(args[i + 1]); del args[i:i + 2]
    if len(args) != 2:
        print(__doc__)
        return 2
    dbp, out = args
    os.makedirs(out, exist_ok=True)
    db = sqlite3.connect("file:%s?mode=ro" % dbp.replace("\\", "/"), uri=True)
    dcols = columns(db, "decisions")
    has_contested = "contested" in dcols
    contested = "contested" if has_contested else "conflict"
    names = {cid: name for cid, name, _, _ in CATEGORIES}

    # One aggregate pass: plugin, type, field, class, contested -> rows and rule hits.
    # Only plugins that were read whole, and records whose copies are all known (decisions.incomplete marks a missing master between copies).
    where = "WHERE plugin_id IN (SELECT id FROM plugins WHERE status = 'ok')"
    if "incomplete" in dcols:
        where += " AND coalesce(incomplete, 0) = 0"
    q = ("SELECT plugin_id, type, field, class, %s, count(*), count(DISTINCT record_id), %s FROM decisions %s GROUP BY 1,2,3,4,5"
         % (contested, ", ".join("sum(coalesce(%s,0))" % r for r in RULES), where))
    cat = {}          # cid -> stats
    fields = {}       # (cid, type, field) -> stats
    plug = {}         # plugin_id -> cid -> rows
    aspect = {}       # aspect -> stats

    def new_stats():
        return {"rows": 0, "contested": 0, "contested_own": 0, "judged": 0, "own": 0, "classes": {}, "plugins": set(),
                "hit_c": [0] * 4, "hit_j": [0] * 4}

    def add(st, pid, cls, con, n, hits):
        st["rows"] += n
        st["classes"][cls] = st["classes"].get(cls, 0) + n
        st["plugins"].add(pid)
        if cls in NOT_JUDGED:
            return
        if cls in OWN:
            st["own"] += n
            if con:
                st["contested_own"] += n
            return
        st["judged"] += n
        for i in range(4):
            st["hit_j"][i] += hits[i]
        if con:
            st["contested"] += n
            for i in range(4):
                st["hit_c"][i] += hits[i]

    for pid, t, f, cls, con, n, nrec, *hits in db.execute(q):
        s = sig_of(f)
        cid = category_of(t, s)
        add(cat.setdefault(cid, new_stats()), pid, cls, con, n, hits)
        add(fields.setdefault((cid, t, f), new_stats()), pid, cls, con, n, hits)
        plug.setdefault(pid, {}).setdefault(cid, 0)
        plug[pid][cid] += n
        for an, sigs in ASPECTS:
            if s in sigs:
                add(aspect.setdefault(an, new_stats()), pid, cls, con, n, hits)

    pname = {pid: name for pid, name in db.execute("SELECT id, name FROM plugins")}
    primary = {}
    member = {}
    for pid, cs in plug.items():
        tot = sum(cs.values())
        primary[pid] = max(cs.items(), key=lambda kv: kv[1])[0]
        for cid, n in cs.items():
            if n * 5 >= tot:
                member.setdefault(cid, set()).add(pid)

    def best(st, key, base):
        if not st[base]:
            return "", 0.0
        i = max(range(4), key=lambda k: st[key][k])
        return RULES[i], st[key][i] / st[base]

    def top_classes(st, k=6):
        items = sorted(st["classes"].items(), key=lambda kv: -kv[1])[:k]
        return "; ".join("%s %d" % kv for kv in items)

    with open(os.path.join(out, "categories.csv"), "w", newline="", encoding="ascii", errors="replace") as fh:
        w = csv.writer(fh)
        w.writerow(["id", "category", "rule", "plugins_primary", "plugins_member", "plugins_any", "rows", "contested_rows",
                    "contested_own_rows", "own_rows", "judged_rows", "classes"] + ["%s_contested" % r for r in RULES] + ["best_contested", "best_contested_share"] +
                   ["%s_judged" % r for r in RULES] + ["best_judged", "best_judged_share", "automatable"])
        for cid, name, rule, _ in CATEGORIES:
            st = cat.get(cid)
            if not st:
                continue
            bc, bcs = best(st, "hit_c", "contested")
            bj, bjs = best(st, "hit_j", "judged")
            auto = "yes" if st["contested"] >= min_rows and bcs >= min_share else ("too few" if st["contested"] < min_rows else "no")
            w.writerow([cid, name, rule, sum(1 for p in primary.values() if p == cid), len(member.get(cid, ())), len(st["plugins"]),
                        st["rows"], st["contested"], st["contested_own"], st["own"], st["judged"], top_classes(st)] +
                       ["%.3f" % (st["hit_c"][i] / st["contested"]) if st["contested"] else "" for i in range(4)] + [bc, "%.3f" % bcs] +
                       ["%.3f" % (st["hit_j"][i] / st["judged"]) if st["judged"] else "" for i in range(4)] + [bj, "%.3f" % bjs, auto])

    with open(os.path.join(out, "category_fields.csv"), "w", newline="", encoding="ascii", errors="replace") as fh:
        w = csv.writer(fh)
        w.writerow(["category", "type", "field", "plugins", "rows", "contested_rows", "contested_own_rows", "own_rows", "classes", "best_contested",
                    "best_contested_share", "best_judged", "best_judged_share", "automatable"])
        for (cid, t, f), st in sorted(fields.items(), key=lambda kv: (kv[0][0], -kv[1]["rows"])):
            bc, bcs = best(st, "hit_c", "contested")
            bj, bjs = best(st, "hit_j", "judged")
            auto = "yes" if st["contested"] >= min_rows and bcs >= min_share else ("too few" if st["contested"] < min_rows else "no")
            w.writerow([names[cid], t, f, len(st["plugins"]), st["rows"], st["contested"], st["contested_own"], st["own"], top_classes(st, 4), bc,
                        "%.3f" % bcs, bj, "%.3f" % bjs, auto])

    with open(os.path.join(out, "aspects.csv"), "w", newline="", encoding="ascii", errors="replace") as fh:
        w = csv.writer(fh)
        w.writerow(["aspect", "plugins", "rows", "contested_rows", "own_rows", "classes", "best_contested", "best_contested_share"])
        for an, st in aspect.items():
            bc, bcs = best(st, "hit_c", "contested")
            w.writerow([an, len(st["plugins"]), st["rows"], st["contested"], st["own"], top_classes(st), bc, "%.3f" % bcs])

    with open(os.path.join(out, "plugin_categories.csv"), "w", newline="", encoding="utf-8") as fh:
        w = csv.writer(fh)
        w.writerow(["plugin", "primary", "categories", "rows"])
        for pid, cs in sorted(plug.items(), key=lambda kv: pname.get(kv[0], "").lower()):
            tot = sum(cs.values())
            cats = sorted((c for c, n in cs.items() if n * 5 >= tot), key=lambda c: -cs[c])
            w.writerow([pname.get(pid, pid), names[primary[pid]], ";".join(names[c] for c in cats), tot])

    # Examples: per category the 3 plugins with the most contested rows, and one contested row each.
    with open(os.path.join(out, "examples.csv"), "w", newline="", encoding="utf-8") as fh:
        w = csv.writer(fh)
        w.writerow(["category", "plugin", "plugin_rows", "form_key", "edid", "type", "field", "class", "source", "winner", "patch"])
        for cid, name, _, _ in CATEGORIES:
            pids = sorted(member.get(cid, ()), key=lambda p: -plug[p].get(cid, 0))[:3]
            for pid in pids:
                ex = None
                for row in db.execute(
                        "SELECT r.form_key, r.edid, d.type, d.field, d.class, d.source, substr(d.winner,1,120), substr(d.patch,1,120) "
                        "FROM decisions d JOIN records r ON r.id = d.record_id WHERE d.plugin_id = ? AND d.%s = 1 "
                        "ORDER BY d.class = 'kept_winner', d.id LIMIT 400" % contested, (pid,)):
                    if category_of(row[2], sig_of(row[3])) == cid:
                        ex = row
                        break
                w.writerow([name, pname.get(pid, pid), plug[pid].get(cid, 0)] + list(ex or ["", "", "", "", "", "", "", ""]))
    # Record classes by category of the record's type (placed references: placement).
    rc = {}
    for t, rcl, n in db.execute("SELECT type, record_class, count(*) FROM records WHERE status IN ('ok', 'copies_incomplete') AND "
                                "plugin_id IN (SELECT id FROM plugins WHERE status = 'ok') GROUP BY 1, 2"):
        cid = "C01" if t in REF_TYPES else category_of(t, "")
        rc.setdefault(cid, {})[rcl or "(none)"] = rc.get(cid, {}).get(rcl or "(none)", 0) + n
    with open(os.path.join(out, "record_classes.csv"), "w", newline="", encoding="ascii", errors="replace") as fh:
        w = csv.writer(fh)
        w.writerow(["category", "record_class", "records"])
        for cid, _, _, _ in CATEGORIES:
            for k, n in sorted(rc.get(cid, {}).items(), key=lambda kv: -kv[1]):
                w.writerow([names[cid], k, n])
    print("written to", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
