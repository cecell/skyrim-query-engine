"""Summarises the tables `skqeedit profile --out <dir>` wrote (all shards of one slice).

  python -I tools/modprofile_summary.py <results dir> [--top N]

Writes into the folder: category_counts.csv, uncovered_agg.csv (by record type and uncovered field: plugins, records, an
example), tag_counts.csv, and prints the headline numbers.
"""
import argparse
import collections
import csv
import glob
import os
import sys

csv.field_size_limit(1 << 28)


def rows(d, name):
    for p in sorted(glob.glob(os.path.join(d, name + ".csv")) + glob.glob(os.path.join(d, name + ".[0-9]*.csv"))):
        with open(p, encoding="utf-8", errors="replace", newline="") as f:
            for r in csv.DictReader(f):
                yield r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--top", type=int, default=40)
    a = ap.parse_args()
    d = a.dir
    plugins = list(rows(d, "plugins"))
    ok = [p for p in plugins if not p["error"]]
    print("plugins: %d, unreadable: %d" % (len(plugins), len(plugins) - len(ok)))
    cat = collections.Counter(p["category"] for p in ok)
    rule = collections.Counter((p["category_rule"], p["category"]) for p in ok)
    with open(os.path.join(d, "category_counts.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["rule", "category", "plugins"])
        for (r, c), n in sorted(rule.items()):
            w.writerow([r, c, n])
    print("categories:")
    for (r, c), n in sorted(rule.items()):
        print("  %s %-42s %5d" % (r, c, n))

    def flag(k):
        return sum(1 for p in ok if p[k] == "1")

    print("only overrides: %d, adds references: %d, patch-like: %d, dominant>50: %d >75: %d >90: %d" % (
        flag("only_overrides"), sum(1 for p in ok if int(p["new_refs"] or 0) > 0), flag("patch_like"), flag("dominant50"), flag("dominant75"), flag("dominant90")))
    print("masters missing in %d plugins, ambiguous in %d" % (sum(1 for p in ok if int(p["masters_missing"]) > 0), sum(1 for p in ok if int(p["masters_ambiguous"]) > 0)))
    print("itm known for %d plugins, total ITM records %d, deleted %d, injected %d" % (
        sum(1 for p in ok if p["itm_known"] == "1"), sum(int(p["itm"] or 0) for p in ok), sum(int(p["deleted"]) for p in ok), sum(int(p["injected"]) for p in ok)))
    tagc = collections.Counter()
    for p in ok:
        for t in filter(None, p["tags"].split(";")):
            tagc[t] += 1
    with open(os.path.join(d, "tag_counts.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["tag", "plugins"])
        for t, n in sorted(tagc.items(), key=lambda x: -x[1]):
            w.writerow([t, n])
    print("plugins with at least one tag: %d" % sum(1 for p in ok if p["tags"]))
    # types: focused counts
    foc75 = collections.Counter()
    foc90 = collections.Counter()
    for t in rows(d, "types"):
        if t["focused75"] == "1":
            foc75[t["type"]] += 1
        if t["focused90"] == "1":
            foc90[t["type"]] += 1
    print("types focused>=75 in most plugins:", foc75.most_common(8))
    # uncovered
    agg = {}
    for r in rows(d, "uncovered"):
        k = (r["type"], r["field"])
        e = agg.setdefault(k, {"plugins": 0, "records": 0, "ex": r})
        e["plugins"] += 1
        e["records"] += int(r["records"])
    srt = sorted(agg.items(), key=lambda x: (-x[1]["plugins"], -x[1]["records"]))
    with open(os.path.join(d, "uncovered_agg.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["type", "field", "plugins", "records", "example_plugin", "example_record", "example_old", "example_new"])
        for (t, fld), e in srt:
            x = e["ex"]
            w.writerow([t, fld, e["plugins"], e["records"], x["plugin"], x["example_record"], x["example_old"], x["example_new"]])
    print("uncovered (type, field) by plugins touching it:")
    for (t, fld), e in srt[: a.top]:
        print("  %-5s %-34s plugins %5d records %9d" % (t, fld, e["plugins"], e["records"]))
    # by uncovered field set (from the signature table)
    sets = {}
    for r in rows(d, "signatures"):
        u = r.get("uncovered_fields", "")
        if not u or r["signature"].startswith("("):
            continue
        k = (r["type"], u)
        e = sets.setdefault(k, {"plugins": set(), "records": 0, "all": r["all_uncovered"] == "1"})
        e["plugins"].add(r["path"])
        e["records"] += int(r["count"])
    with open(os.path.join(d, "uncovered_sets.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["type", "uncovered_field_set", "plugins", "records"])
        for (t, u), e in sorted(sets.items(), key=lambda x: (-len(x[1]["plugins"]), -x[1]["records"])):
            w.writerow([t, u, len(e["plugins"]), e["records"]])
    print("uncovered field sets (type, set) by plugins:")
    for (t, u), e in sorted(sets.items(), key=lambda x: (-len(x[1]["plugins"]), -x[1]["records"]))[: a.top]:
        print("  %-5s %-60s plugins %5d records %9d" % (t, u[:60], len(e["plugins"]), e["records"]))
    tot = sum(int(p["overrides_with_uncovered"] or 0) for p in ok)
    ovr = sum(int(p["override_records"]) for p in ok)
    allu = sum(int(p["overrides_all_uncovered"] or 0) for p in ok)
    print("override records: %d; with an uncovered change: %d (%.1f%%); only uncovered changes: %d (%.1f%%)" % (ovr, tot, 100.0 * tot / max(1, ovr), allu, 100.0 * allu / max(1, ovr)))


if __name__ == "__main__":
    main()
