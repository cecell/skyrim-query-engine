#!/usr/bin/env python
"""Compares the bash tags `skqeedit profile` detects with the tags a Wrye Bash build log shows for the active plugins.

usage: bashpatch_tag_compare.py <config_log_only.json> <profile folder> <out folder> [<sourced_tags.json>]

<profile folder>: the --out folder of `skqeedit profile` on the active plugins (tags.N.csv, evidence.N.csv, BashTags.N.csv).
<sourced_tags.json>: bashpatch_tags_sources.py --validate output (where Wrye Bash could have read each plugin's tags: the LOOT masterlist,
Data\\BashTags\\<plugin>.txt, the plugin description).

Never counted: ForceAdd tags and C.ForceHideLand (never detected, a user's choice), the tags that only instruct Wrye Bash (Deactivate, Filter,
MustBeActiveIfImported, NoMerge). The log's single Actors.Factions (Wrye Bash 315) is matched by any of our three Actors.Factions.* tags.

Writes by_tag.csv (matches / ours only / theirs only per tag), by_plugin.csv, theirs_only.csv and ours_only.csv (each pair with the evidence).
"""
import collections
import csv
import glob
import json
import os
import sys

NEVER = {"Actors.AIPackagesForceAdd", "Actors.SpellsForceAdd", "C.ForceHideLand"}
INSTRUCT = {"Deactivate", "Filter", "MustBeActiveIfImported", "NoMerge"}
FACT3 = {"Actors.Factions.Add", "Actors.Factions.Change", "Actors.Factions.Remove"}


def main():
    cfgp, prof, out = sys.argv[1:4]
    sourced = json.load(open(sys.argv[4], encoding="utf-8")) if len(sys.argv) > 4 else {}
    os.makedirs(out, exist_ok=True)
    cfg = json.load(open(cfgp, encoding="utf-8"))
    theirs_all = {k.lower(): set(v) for k, v in cfg["tags"].items()}
    ours = {}
    for p in sorted(glob.glob(os.path.join(prof, "BashTags.*.csv"))):
        for row in csv.reader(open(p, encoding="utf-8", newline="")):
            if row and row[0] != "Plugin":
                ours[row[0].lower()] = {t.strip() for t in row[1].split(",") if t.strip()}
    recs = collections.defaultdict(dict)  # plugin -> tag -> records
    for p in sorted(glob.glob(os.path.join(prof, "tags.*.csv"))):
        for r in csv.DictReader(open(p, encoding="utf-8", newline="")):
            recs[r["plugin"].lower()][r["tag"]] = int(r["records"])
    evid = {}
    for p in sorted(glob.glob(os.path.join(prof, "evidence.*.csv"))):
        for r in csv.DictReader(open(p, encoding="utf-8", newline="")):
            if r["possible"] == "0":
                evid.setdefault((r["plugin"].lower(), r["tag"]), "%s %s: %s -> %s" % (r["record"], r["field"], r["old"][:60], r["new"][:60]))
    plugins = [n.lower() for n in cfg["loadOrder"]]
    by_tag = collections.defaultdict(lambda: [0, 0, 0])
    by_tag_t = collections.defaultdict(lambda: [0, 0, 0])  # only the plugins Wrye Bash gave at least one tag
    by_plugin = []
    th_rows, our_rows = [], []
    agree_plugins = 0
    for name in plugins:
        th = {t for t in theirs_all.get(name, set()) if t not in NEVER and t not in INSTRUCT}
        th_never = {t for t in theirs_all.get(name, set()) if t in NEVER or t in INSTRUCT}
        o = {t for t in ours.get(name, set()) if t not in NEVER}
        o_f = o & FACT3
        if "Actors.Factions" in th and o_f:
            o = (o - o_f) | {"Actors.Factions"}
        elif o_f:
            o = (o - o_f) | {"Actors.Factions.*"}
        m = th & o
        to = th - o
        oo = o - th
        for t in m:
            by_tag[t][0] += 1
            if th:
                by_tag_t[t][0] += 1
        for t in oo:
            by_tag[t][1] += 1
            if th:
                by_tag_t[t][1] += 1
        for t in to:
            by_tag[t][2] += 1
            if th:
                by_tag_t[t][2] += 1
        by_plugin.append([name, len(m), len(oo), len(to), ",".join(sorted(m)), ",".join(sorted(oo)), ",".join(sorted(to)), ",".join(sorted(th_never))])
        if th == o:
            agree_plugins += 1
        src = sourced.get(cfg["loadOrder"][plugins.index(name)], {}) if sourced else {}
        for t in sorted(to):
            frm = src.get("from", {})
            where = [k for k in ("loot", "file", "desc") if t in frm.get(k, [])]
            th_rows.append([name, t, "+".join(where) if where else "not in LOOT, BashTags file or description (manual choice or an older source)"])
        for t in sorted(oo):
            key = "Actors.Factions.Add" if t == "Actors.Factions.*" else t
            ev = ""
            n = 0
            for tt in ([t] if t != "Actors.Factions.*" else sorted(FACT3)):
                if (name, tt) in evid:
                    ev, n = evid[(name, tt)], recs[name].get(tt, 0)
                    break
            our_rows.append([name, t, n, ev])
    with open(os.path.join(out, "by_tag.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["tag", "matches", "ours_only", "theirs_only"])
        for t in sorted(by_tag):
            w.writerow([t] + by_tag[t])
    with open(os.path.join(out, "by_tag_tagged_plugins.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["tag", "matches", "ours_only", "theirs_only"])
        for t in sorted(by_tag_t):
            w.writerow([t] + by_tag_t[t])
    with open(os.path.join(out, "by_plugin.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["plugin", "matches", "ours_only", "theirs_only", "matching_tags", "ours_only_tags", "theirs_only_tags", "theirs_never_counted"])
        w.writerows(by_plugin)
    with open(os.path.join(out, "theirs_only.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["plugin", "tag", "where_wrye_bash_could_read_it"])
        w.writerows(th_rows)
    with open(os.path.join(out, "ours_only.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["plugin", "tag", "records_firing", "first_evidence"])
        w.writerows(our_rows)
    tm = sum(v[0] for v in by_tag.values())
    to = sum(v[1] for v in by_tag.values())
    tt = sum(v[2] for v in by_tag.values())
    withtags = sum(1 for n in plugins if theirs_all.get(n) or ours.get(n))
    print("plugins %d, with a tag on either side %d, same tag set %d (%.1f%% of those)" % (len(plugins), withtags, agree_plugins - (len(plugins) - withtags), 100.0 * (agree_plugins - (len(plugins) - withtags)) / max(1, withtags)))
    print("tag pairs: match %d, ours only %d, theirs only %d" % (tm, to, tt))
    tagged = [r for r in by_plugin if r[1] + r[3] > 0]
    print("plugins Wrye Bash gave a tag: %d; same tag set %d; plugins with no Wrye Bash tag and a tag of ours: %d" % (
        len(tagged), sum(1 for r in tagged if r[2] == 0 and r[3] == 0), sum(1 for r in by_plugin if r[1] + r[3] == 0 and r[2] > 0)))
    print("restricted to those plugins: match %d, ours only %d, theirs only %d" % (
        sum(v[0] for v in by_tag_t.values()), sum(v[1] for v in by_tag_t.values()), sum(v[2] for v in by_tag_t.values())))


main()
