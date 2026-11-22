"""Sorts the disagreements between our bash tags and a reference run into classes.

  python -I tools/bashtags_classify.py --diff diff.csv --evidence evidence.csv --reference-rows BashTagAnalysis.csv [--silent TAG,TAG..]

diff.csv is bashtags_compare.py's --diff (plugin, ours_only, theirs_only); evidence.csv is `skqeedit profile --out`'s;
--reference-rows is the reference run's per-tag justification rows (any number of files; several --reference-rows allowed).
Classes (each disagreement is one plugin and tag):
  silent-tag       the reference run never gives the tag (checked with single-edit scenarios)
  path-gap         our rule looks at a field the reference run's path does not reach (QUST NNAM objectives)
  flag-count       the reference compares how many flags are set, we compare which bits (same count, other bits)
  renamed-target   the reference shows a reference as text and the target record was renamed (same FormID before and after)
  unread-text      the reference run could not read a localized string
  other            not explained
"""
import argparse
import collections
import csv
import re

csv.field_size_limit(1 << 28)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--diff", required=True)
    ap.add_argument("--evidence", required=True)
    ap.add_argument("--reference-rows", action="append", default=[])
    ap.add_argument("--silent", default="EffectStats,NPC.Perks.Add,NPC.Perks.Remove,NPC.Perks.Change,Outfits.Add,Outfits.Remove,Relations.Add,Relations.Change,Relations.Remove,SpellStats")
    ap.add_argument("--list", action="store_true", help="print the 'other' ones")
    a = ap.parse_args()
    silent = set(a.silent.split(","))
    ev = collections.defaultdict(list)
    with open(a.evidence, encoding="utf-8", errors="replace", newline="") as f:
        for r in csv.DictReader(f):
            ev[(r["plugin"].lower(), r["tag"])].append(r)
    ref = collections.defaultdict(list)
    for p in a.reference_rows:
        with open(p, encoding="cp1252", errors="replace", newline="") as f:
            for r in csv.DictReader(f):
                ref[(r["Plugin"].lower(), r["Tag"])].append(r)
    classes = collections.Counter()
    other = []
    for d in csv.DictReader(open(a.diff, encoding="utf-8")):
        n = d["plugin"]
        for t in [x.strip() for x in d["ours_only"].split(",") if x.strip()]:
            e = ev.get((n, t), [])
            c = "other"
            if t in silent:
                c = "silent-tag"
            elif any(x["field"] == "NNAM" for x in e[:1]):
                c = "path-gap"
            elif t.endswith("RecordFlags") or t == "C.MiscFlags":
                m = re.match(r"^(\d+) -> (\d+)$", (e[0]["old"] + " -> " + e[0]["new"]) if e else "")
                if m and bin(int(m.group(1))).count("1") == bin(int(m.group(2))).count("1"):
                    c = "flag-count"
            classes[("ours-only", c)] += 1
            if c == "other":
                other.append(("ours-only", n, t, (e[0]["record"] + " " + e[0]["field"] + " " + e[0]["old"][:50] + " -> " + e[0]["new"][:50]) if e else ""))
        for t in [x.strip() for x in d["theirs_only"].split(",") if x.strip()]:
            rows = ref.get((n, t), [])
            j = rows[0]["Justification"] if rows else ""
            c = "other"
            ids = re.findall(r"\[[A-Z_0-9]{4}:([0-9A-F]{8})\]", j)
            if "<Error: lstring" in j:
                c = "unread-text"
            elif len(ids) == 2 and ids[0] == ids[1]:
                c = "renamed-target"
            elif "child count" in j:
                c = "flag-count"
            classes[("theirs-only", c)] += 1
            if c == "other":
                other.append(("theirs-only", n, t, j[:160]))
    for (side, c), k in sorted(classes.items()):
        print("%-12s %-16s %4d" % (side, c, k))
    if a.list:
        for o in other:
            print(" | ".join(o))


if __name__ == "__main__":
    main()
