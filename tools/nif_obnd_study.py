#!/usr/bin/env python
"""Fits the rule that turns a mesh's raw bounds into a record's OBND.

Observation only. Input: the table `skqeedit_tests` writes when SKQE_NIF_RESULTS
is set (d_obnd_dump.csv: one row per base record with a model and an OBND, the
stored box, and every raw box the NIF library reports). Output, next to the
input: d_rule_fit.csv (match rates per type for every candidate rule),
d_obnd_mismatches.csv (the records the best rule does not reproduce, with the
differences and a class), and a summary on stdout.

  python tools/nif_obnd_study.py <results folder>

A rule is: which box (aabb = root transform not applied, visible = hidden
shapes left out, root = root transform applied, collision*) and how each of
the six numbers is turned into an integer (floor, ceil, round half up, trunc =
toward zero). A record matches when all six numbers agree. Records whose OBND
is all zeros are counted apart: no rule reproduces an OBND nobody set.
"""
import csv
import math
import os
import sys
from collections import Counter, defaultdict

BOXES = ["aabb", "active_branch", "visible", "root", "collision", "collision_root", "collision_solid"]
MODES = {  # trunc first: on a tie (every value of a small type has the same sign) it is the one reported
    "trunc": lambda x: int(x),
    "floor": math.floor,
    "ceil": math.ceil,
    "round": lambda x: math.floor(x + 0.5),
}
COLS = ["x1", "y1", "z1", "x2", "y2", "z2"]
NOISE = 0.002  # raw floats within this of an integer may sit on either side of it (float rounding in the transforms)


def box(s):
    return [float(v) for v in s.split(";")] if s else None


def predict(b, lo, hi):
    f_lo, f_hi = MODES[lo], MODES[hi]
    return [f_lo(b[i]) if i < 3 else f_hi(b[i]) for i in range(6)]


def element_ok(raw, stored, mode, noise):
    """The stored integer is the rule's value for raw, or (with noise) for a value within NOISE of raw."""
    f = MODES[mode]
    if f(raw) == stored:
        return True
    return noise and (f(raw - NOISE) == stored or f(raw + NOISE) == stored)


def main(folder):
    rows = list(csv.DictReader(open(os.path.join(folder, "d_obnd_dump.csv"), encoding="utf-8")))
    boxes = [b for b in BOXES if rows and b in rows[0]]  # a table from an older run may lack a column
    total = len(rows)
    status = Counter(r["status"] for r in rows)
    usable = []
    zero = Counter()
    for r in rows:
        if r["status"] != "ok":
            continue
        stored = [int(r[c]) for c in COLS]
        if not any(stored):
            zero[r["type"]] += 1
            continue
        usable.append((r, stored))
    print("records %d; status %s" % (total, dict(status)))
    print("with an all-zero OBND (nobody set it): %d (%s)" % (sum(zero.values()), dict(zero)))
    print("usable (mesh read, OBND set): %d" % len(usable))

    by_type = defaultdict(list)
    for r, s in usable:
        by_type[r["type"]].append((r, s))

    def score(items, bx, lo, hi):
        n = ok = 0
        for r, s in items:
            b = box(r[bx])
            if not b:
                continue
            n += 1
            if predict(b, lo, hi) == s:
                ok += 1
        return ok, n

    fit = []
    for t, items in [("ALL", usable)] + sorted(by_type.items()):
        for bx in boxes:
            for lo in MODES:
                for hi in MODES:
                    ok, n = score(items, bx, lo, hi)
                    if n:
                        fit.append((t, bx, lo, hi, ok, n))
    with open(os.path.join(folder, "d_rule_fit.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["type", "box", "min_rounding", "max_rounding", "records_matching", "records_compared", "rate"])
        for t, bx, lo, hi, ok, n in fit:
            w.writerow([t, bx, lo, hi, ok, n, "%.4f" % (ok / n)])

    best = {}
    for t, bx, lo, hi, ok, n in fit:
        if t not in best or ok > best[t][4]:
            best[t] = (t, bx, lo, hi, ok, n)
    a = best["ALL"]
    print("\nbest rule over all types: box=%s min=%s max=%s  %d / %d = %.2f%%" % (a[1], a[2], a[3], a[4], a[5], 100.0 * a[4] / a[5]))
    # the runners-up show how clear the choice is
    top = sorted([x for x in fit if x[0] == "ALL"], key=lambda x: -x[4])[:6]
    print("runners-up (ALL):")
    for t, bx, lo, hi, ok, n in top:
        print("  box=%-16s min=%-5s max=%-5s %6d / %d = %.2f%%" % (bx, lo, hi, ok, n, 100.0 * ok / n))

    # per-element rates of the best rule, and with float noise tolerated
    print("\nper number, best rule (%s, trunc both unless the table says otherwise):" % a[1])
    for i, c in enumerate(COLS):
        mode = a[2] if i < 3 else a[3]
        exact = noisy = n = 0
        for r, s in usable:
            b = box(r[a[1]])
            if not b:
                continue
            n += 1
            exact += element_ok(b[i], s[i], mode, False)
            noisy += element_ok(b[i], s[i], mode, True)
        print("  %s: exact %.2f%%, tolerating float noise %.2f%%" % (c, 100.0 * exact / n, 100.0 * noisy / n))

    print("\nper type (best rule for the type; the global rule's rate; float-noise tolerant rate of the global rule):")
    ga = (a[1], a[2], a[3])
    out_rows = []
    mism = []
    for t, items in sorted(by_type.items()):
        bt = best[t]
        g_ok, g_n = score(items, *ga)
        noise_ok = 0
        for r, s in items:
            b = box(r[ga[0]])
            if not b:
                continue
            good = all(element_ok(b[i], s[i], ga[1] if i < 3 else ga[2], True) for i in range(6))
            noise_ok += good
            if not good:
                mism.append((t, r, s, b))
        zero_n = zero.get(t, 0)
        print("  %-5s n=%5d  best: box=%s min=%s max=%s %.2f%%   global rule: %.2f%% (%.2f%% with float noise)   zero OBND: %d" % (
            t, g_n, bt[1], bt[2], bt[3], 100.0 * bt[4] / bt[5], 100.0 * g_ok / max(g_n, 1), 100.0 * noise_ok / max(g_n, 1), zero_n))

    # the mismatches: how far off, and what they are. A mesh that several records use with different stored boxes
    # shows the box is not a function of the mesh alone for those records.
    boxes_of_model = defaultdict(set)
    for r, s in usable:
        boxes_of_model[r["model"].lower()].add(tuple(s))
    cls = Counter()
    cls_by_type = defaultdict(Counter)
    with open(os.path.join(folder, "d_obnd_mismatches.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["type", "form", "edid", "model", "class", "stored", "rule_value", "raw_box", "max_abs_diff", "shapes", "hidden", "skinned", "skipped"])
        for t, r, s, b in mism:
            p = predict(b, ga[1], ga[2])
            d = [s[i] - p[i] for i in range(6)]
            m = max(abs(x) for x in d)
            if m <= 1:
                c = "within_1"
            elif len(boxes_of_model[r["model"].lower()]) > 1:
                c = "mesh_has_other_obnd"  # another record with this mesh stores a different box
            else:
                c = "within_4" if m <= 4 else "within_16" if m <= 16 else "far"
            cls[c] += 1
            cls_by_type[t][c] += 1
            w.writerow([t, r["form"], r["edid"], r["model"], c, " ".join(map(str, s)), " ".join(map(str, p)), r[ga[0]], m, r["shapes"], r["hidden"], r["skinned"], r["skipped"]])
    print("\nmismatches of the global rule (float noise tolerated): %d" % len(mism))
    for c in ["within_1", "mesh_has_other_obnd", "within_4", "within_16", "far"]:
        print("  %-20s %d" % (c, cls[c]))
    print("by type:")
    for t in sorted(cls_by_type):
        print("  %-5s %s" % (t, dict(cls_by_type[t])))
    print("\nwrote d_rule_fit.csv and d_obnd_mismatches.csv in %s" % folder)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
