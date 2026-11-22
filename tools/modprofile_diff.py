#!/usr/bin/env python
"""Compares two `skqeedit profile --out` slices plugin by plugin (the plugins.N.csv tables): which counters changed, on the plugins read in both.

usage: modprofile_diff.py <slice A> <slice B> [<out csv>]

Prints, for each counter column, the number of plugins whose value differs and the sum in A and B (over the common plugins), the plugins read in
only one slice, and the plugins whose category, tag set or master resolution changed.
"""
import csv
import glob
import os
import sys

csv.field_size_limit(1 << 28)
COUNTERS = ["records", "new_records", "override_records", "injected", "deleted", "identical_by_diff", "itm", "unresolved", "base_unknown", "masters_missing",
            "masters_ambiguous", "new_refs", "owner_mods", "patch_like", "changed_overrides", "overrides_with_uncovered", "overrides_all_uncovered", "unknown_text"]


def load(d):
    out = {}
    for p in sorted(glob.glob(os.path.join(d, "plugins.[0-9]*.csv")) + glob.glob(os.path.join(d, "plugins.csv"))):
        for r in csv.DictReader(open(p, encoding="utf-8", errors="replace", newline="")):
            out[r["plugin"].lower()] = r
    return out


def num(x):
    try:
        return float(x)
    except ValueError:
        return 0.0


def main():
    a, b = load(sys.argv[1]), load(sys.argv[2])
    common = sorted(set(a) & set(b))
    only_a = sorted(n for n in set(a) - set(b))
    only_b = sorted(n for n in set(b) - set(a))
    unread_a = {n for n, r in a.items() if r["error"]}
    unread_b = {n for n, r in b.items() if r["error"]}
    common = [n for n in common if n not in unread_a and n not in unread_b]
    print("plugins: A %d, B %d, common and read in both %d; unreadable A %d, B %d (%s)" % (len(a), len(b), len(common), len(unread_a), len(unread_b), ", ".join(sorted(unread_b - unread_a))[:300]))
    changed = {}
    for c in COUNTERS:
        diff = [n for n in common if num(a[n][c]) != num(b[n][c])]
        print("%-26s plugins changed %4d   sum A %12d   sum B %12d" % (c, len(diff), sum(num(a[n][c]) for n in common), sum(num(b[n][c]) for n in common)))
        for n in diff:
            changed.setdefault(n, []).append("%s %s->%s" % (c, a[n][c], b[n][c]))
    for col in ("category", "tags", "possible_tags", "focused75_types", "dominant75", "patch_like"):
        diff = [n for n in common if a[n][col] != b[n][col]]
        print("%-26s plugins changed %4d" % (col, len(diff)))
        for n in diff:
            changed.setdefault(n, []).append("%s %s->%s" % (col, a[n][col][:60], b[n][col][:60]))
    cat_a = {n: a[n]["category"] for n in common}
    cat_b = {n: b[n]["category"] for n in common}
    moves = {}
    for n in common:
        if cat_a[n] != cat_b[n]:
            moves[(cat_a[n], cat_b[n])] = moves.get((cat_a[n], cat_b[n]), 0) + 1
    for k, v in sorted(moves.items(), key=lambda kv: -kv[1])[:15]:
        print("  category %s -> %s: %d" % (k[0], k[1], v))
    tagchg = {}
    for n in common:
        ta = {t.strip() for t in a[n]["tags"].split(",") if t.strip()} if "," in a[n]["tags"] else {t.strip() for t in a[n]["tags"].split(";") if t.strip()}
        tb = {t.strip() for t in b[n]["tags"].split(",") if t.strip()} if "," in b[n]["tags"] else {t.strip() for t in b[n]["tags"].split(";") if t.strip()}
        for t in ta - tb:
            tagchg[("lost", t)] = tagchg.get(("lost", t), 0) + 1
        for t in tb - ta:
            tagchg[("gained", t)] = tagchg.get(("gained", t), 0) + 1
    print("tags lost/gained by plugin:", sorted(tagchg.items(), key=lambda kv: -kv[1])[:20])
    if len(sys.argv) > 3:
        with open(sys.argv[3], "w", encoding="utf-8", newline="") as f:
            w = csv.writer(f)
            w.writerow(["plugin", "changes"])
            for n in sorted(changed):
                w.writerow([a[n]["plugin"], "; ".join(changed[n])])
    print("plugins with any change:", len(changed))


main()
