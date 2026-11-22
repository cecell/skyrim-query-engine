#!/usr/bin/env python
"""Per-importer and per-tag tables from `skqeedit bashed-patch compare` output (slots.csv, records.csv).

usage: bashpatch_report.py <run folder> <log_counts.json> <out folder> [<config.json>]

Writes by_importer.csv, by_tag.csv, by_type.csv (records by importer and record type), differences.csv (every row that is not a match)
and summary.txt. A record counts for an importer as:
  predicted   some field of the importer is predicted to differ from the winning copy
  present     some field of the importer differs from the winning copy in the patch
  exact       every row of the importer for the record is a match
  differing   the record is predicted and present but a field differs, is only predicted or is only in the patch
  pred only   predicted, nothing of the importer in the patch
  patch only  present in the patch, not predicted
"""
import collections
import csv
import json
import os
import sys

PRED = {"match", "differs", "order_only", "not_in_patch", "record_missing"}
PRES = {"match", "differs", "order_only", "patch_only"}


def read(path):
    return list(csv.DictReader(open(path, encoding="utf-8", newline="")))


def main():
    run, counts_path, out = sys.argv[1:4]
    cfg = json.load(open(sys.argv[4], encoding="utf-8")) if len(sys.argv) > 4 else {}
    os.makedirs(out, exist_ok=True)
    rows = [r for r in read(os.path.join(run, "slots.csv")) if r["importer"] not in ("", "(none)")]
    log_counts = json.load(open(counts_path, encoding="utf-8"))
    # per importer and record
    per = collections.defaultdict(lambda: collections.defaultdict(set))
    for r in rows:
        per[r["importer"]][r["key"]].add(r["state"])
    tbl = []
    for imp in sorted(per):
        recs = per[imp]
        pred = [k for k, s in recs.items() if s & PRED]
        pres = [k for k, s in recs.items() if s & PRES]
        exact = [k for k, s in recs.items() if s == {"match"}]
        pred_only = [k for k, s in recs.items() if s <= {"not_in_patch", "record_missing"}]
        patch_only = [k for k, s in recs.items() if s == {"patch_only"}]
        both = [k for k in recs if k in set(pred) and k in set(pres)]
        differing = [k for k in both if k not in set(exact)]
        slots = collections.Counter(r["state"] for r in rows if r["importer"] == imp)
        srcs = len(cfg.get("importers", {}).get(imp, {}).get("sources", []))
        logn = sum(log_counts.get(imp, {}).values())
        tbl.append([imp, srcs, logn, len(pred), len(pres), len(exact), len(differing), len(pred_only), len(patch_only),
                    slots["match"], slots["differs"] + slots["order_only"], slots["not_in_patch"] + slots["record_missing"], slots["patch_only"]])
    hdr = ["importer", "sources_in_log", "log_modified_records", "records_predicted", "records_present", "records_exact", "records_differing",
           "records_predicted_only", "records_patch_only", "fields_match", "fields_differ", "fields_predicted_only", "fields_patch_only"]
    with open(os.path.join(out, "by_importer.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(hdr)
        w.writerows(tbl)
    # per tag
    tags = collections.defaultdict(lambda: collections.defaultdict(set))
    tagslots = collections.defaultdict(collections.Counter)
    for r in rows:
        for t in (r["tag"].split("+") if r["tag"] else ["(unknown)"]):
            tags[t][r["key"]].add(r["state"])
            tagslots[t][r["state"]] += 1
    with open(os.path.join(out, "by_tag.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["tag", "importer", "records_predicted", "records_present", "records_exact", "records_differing", "records_predicted_only", "records_patch_only",
                    "fields_match", "fields_differ", "fields_predicted_only", "fields_patch_only"])
        imp_of = {}
        for r in rows:
            for t in (r["tag"].split("+") if r["tag"] else []):
                imp_of.setdefault(t, r["importer"])
        for t in sorted(tags):
            recs = tags[t]
            pred = {k for k, s in recs.items() if s & PRED}
            pres = {k for k, s in recs.items() if s & PRES}
            exact = {k for k, s in recs.items() if s == {"match"}}
            c = tagslots[t]
            w.writerow([t, imp_of.get(t, ""), len(pred), len(pres), len(exact), len((pred & pres) - exact), len({k for k, s in recs.items() if s <= {"not_in_patch", "record_missing"}}),
                        len({k for k, s in recs.items() if s == {"patch_only"}}), c["match"], c["differs"] + c["order_only"], c["not_in_patch"] + c["record_missing"], c["patch_only"]])
    # by type
    bt = collections.defaultdict(collections.Counter)
    for r in rows:
        bt[(r["importer"], r["type"])][r["state"]] += 1
    with open(os.path.join(out, "by_type.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["importer", "type", "match", "differs", "order_only", "not_in_patch", "record_missing", "patch_only"])
        for (imp, typ), c in sorted(bt.items()):
            w.writerow([imp, typ, c["match"], c["differs"], c["order_only"], c["not_in_patch"], c["record_missing"], c["patch_only"]])
    # differences
    with open(os.path.join(out, "differences.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow(["state", "importer", "tag", "type", "key", "edid", "field", "winner_plugin", "source", "winner_value", "predicted_value", "patch_value", "note"])
        for r in rows:
            if r["state"] != "match":
                w.writerow([r["state"], r["importer"], r["tag"], r["type"], r["key"], r["edid"], r["field"], r["winner_plugin"], r["source"], r["winner_value"],
                            r["predicted_value"], r["patch_value"], r["note"]])
    tot = collections.Counter(r["state"] for r in rows)
    recs = read(os.path.join(run, "records.csv"))
    with open(os.path.join(out, "summary.txt"), "w", encoding="utf-8") as f:
        f.write("fields (importer rules): %s\n" % dict(tot))
        f.write("records: in patch %d, predicted %d, both %d, patch only %d, predicted only %d\n" % (
            sum(1 for r in recs if r["in_patch"] == "1"), sum(1 for r in recs if r["predicted"] == "1"),
            sum(1 for r in recs if r["in_patch"] == "1" and r["predicted"] == "1"),
            sum(1 for r in recs if r["in_patch"] == "1" and r["predicted"] == "0"),
            sum(1 for r in recs if r["in_patch"] == "0" and r["predicted"] == "1")))
    print(open(os.path.join(out, "summary.txt")).read())
    for row in tbl:
        print("%-18s src %3d log %5d | pred %5d present %5d exact %5d differing %3d predOnly %3d patchOnly %3d | fields m %6d d %3d po %3d pa %3d" % tuple(row[:1] + row[1:]))


main()
