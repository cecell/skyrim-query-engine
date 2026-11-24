#!/usr/bin/env python3
"""Compare skqeedit regenerate-locations with the Creation Kit's own saves.

usage: ck_compare_locations.py <item folder> <skqeedit.exe> <game Data folder> [--scratch DIR] [--only v1,v2]

The item folder holds inputs\\<v>.esp and outputs\\<v>.plain.esp (the Creation Kit's save of the input).
For each input: skqeedit regenerate-locations <input> --data <Data> --out <scratch>\\<v>.esp, then every
LCTN of both files is read with skqe export --json and compared list by list as SETS of entries (the order
of the entries is not compared; an entry or a list only one side writes is a mismatch), and the XLRL of
every placed reference. Plugin names in own FormIDs are normalised, so input and output compare.
The lists of every kind are compared, LCID / ACID / RCID and LCEP / ACEP too: those two are compared as multisets (a
reference in two lists has two entries) and without the three unused bytes of an enable parent entry (the Creation Kit
writes whatever is in its memory there). The XLRT of every reference is compared as well (the Creation Kit keeps the
last one of several).
Folders 10 and 18 share the layout. KNOWN names a variant whose remaining difference has an explanation (printed as
"known", counted separately); with --strict it is a mismatch again.
Prints one line a variant (match / known / MISMATCH, with the differences) and a total. Exit 0 when all match or are known.
"""
import collections
import json
import os
import subprocess
import sys

SKQE = os.environ.get("SKQE_EXE", "C:/projects/spf-flags/build/skqe.exe")
LISTS = ["LCPR", "ACPR", "RCPR", "LCUN", "ACUN", "RCUN", "LCSR", "ACSR", "RCSR", "ACEC", "RCEC", "LCEC", "LCEP", "ACEP", "LCID", "ACID", "RCID"]
MULTI = ("LCEP", "ACEP", "LCID", "ACID", "RCID")
# A difference the Creation Kit session left unexplained: nobody knows why the CK wrote no RC list there.
# Each entry: the explanation and the exact difference lines it accounts for; any other line is a mismatch.
KNOWN = {
    "b6b_override_delete_vanilla_disabled_actor": ("the Creation Kit wrote no RC list for the delete of vanilla ACHR 0EA26D (unexplained by the CK session; "
                                                   "four similar deletes gave RCPR / RCUN); no special case here", [
        "Skyrim.esm:0EE3FE RCPR: only ours ['Skyrim.esm:0EA26D']; only CK []",
        "Skyrim.esm:0EE3FE RCUN: only ours ['Skyrim.esm:0E16CD']; only CK []",
    ]),
}


def skqe_export(plugin, rtype, fields=None):
    cmd = [SKQE, "export", plugin, "--type", rtype, "--json"]
    if fields:
        cmd += ["--fields", ",".join(fields)]
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if p.returncode != 0:
        raise RuntimeError("skqe export failed: " + p.stderr.strip()[:300])
    text = p.stdout.strip()
    return json.loads(text) if text else []


def norm_name(v, own):
    """Replace the plugin's own file name in a FormID text by '@'."""
    if isinstance(v, str):
        pre = own.lower() + ":"
        if v.lower().startswith(pre):
            return "@:" + v[len(pre):]
    return v


def norm_entry(e, own):
    if isinstance(e, dict):
        return tuple(sorted((k, norm_entry(x, own)) for k, x in e.items() if k != "unused"))
    if isinstance(e, list):
        return tuple(norm_entry(x, own) for x in e)
    return norm_name(e, own)


def list_entries(name, value, own):
    """The entries of one list field as a Counter of hashable tuples (a set for the lists that are sets)."""
    out = collections.Counter()
    if value is None:
        return out
    if name in ("LCEC", "ACEC", "RCEC"):
        groups = value if isinstance(value, list) and value and isinstance(value[0], dict) and "world" in value[0] else [value]
        for g in groups:
            if not isinstance(g, dict):
                continue
            world = norm_name(g.get("world"), own)
            for key, cells in g.items():
                if key != "world" and isinstance(cells, list):
                    for c in cells:
                        out[(world, c.get("grid_x"), c.get("grid_y"))] += 1
        return out if name in MULTI else collections.Counter(dict.fromkeys(out, 1))
    items = value if isinstance(value, list) else [value]
    for it in items:
        out[norm_entry(it, own)] += 1
    return out if name in MULTI else collections.Counter(dict.fromkeys(out, 1))


def read_file(path):
    own = os.path.basename(path)
    lctn = {}
    for r in skqe_export(path, "LCTN"):
        form = norm_name(r["form"], own)
        f = r.get("fields", {})
        lctn[form] = {n: list_entries(n, f.get(n), own) for n in LISTS if f.get(n)}
    xlrl = {}
    for t in ("REFR", "ACHR"):
        for r in skqe_export(path, t, ["XLRL", "XLRT"]):
            f = r.get("fields", {})
            v = f.get("XLRL")
            if v:
                xlrl[norm_name(r["form"], own)] = norm_name(v, own)
            x = f.get("XLRT")
            if x is not None:
                xs = x if isinstance(x, list) else [x]
                xlrl["XLRT " + norm_name(r["form"], own)] = tuple(norm_name(i, own) for i in xs)
    return lctn, xlrl


def compare(ours, theirs):
    diffs = []
    (l1, x1), (l2, x2) = ours, theirs
    for form in sorted(set(l1) | set(l2)):
        a, b = l1.get(form, {}), l2.get(form, {})
        for n in LISTS:
            sa, sb = a.get(n, collections.Counter()), b.get(n, collections.Counter())
            if sa != sb:
                diffs.append("%s %s: only ours %s; only CK %s" % (form, n, sorted(map(str, (sa - sb).elements())), sorted(map(str, (sb - sa).elements()))))
    for ref in sorted(set(x1) | set(x2)):
        if x1.get(ref) != x2.get(ref):
            diffs.append("%s: ours %s, CK %s" % (ref if ref.startswith("XLRT") else ref + " XLRL", x1.get(ref), x2.get(ref)))
    return diffs


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--")]
    opts = {}
    for i, a in enumerate(argv[1:]):
        if a in ("--scratch", "--only") and i + 2 <= len(argv) - 1:
            opts[a] = argv[i + 2]
    args = [a for a in args if a not in opts.values()]
    if len(args) != 3:
        print(__doc__)
        return 2
    item, skqeedit, data = args
    skqeedit = os.path.abspath(skqeedit)
    scratch = opts.get("--scratch") or os.path.join(os.environ.get("TEMP", "."), "ck-regen-loc-scratch", "compare")
    os.makedirs(scratch, exist_ok=True)
    only = set(opts["--only"].split(",")) if "--only" in opts else None
    names = sorted(f[:-4] for f in os.listdir(os.path.join(item, "inputs")) if f.endswith(".esp"))
    strict = "--strict" in argv
    matches = total = known = 0
    for v in names:
        if only and v not in only:
            continue
        total += 1
        src = os.path.join(item, "inputs", v + ".esp")
        ck = os.path.join(item, "outputs", v + ".plain.esp")
        out = os.path.join(scratch, v + ".esp")
        if not os.path.exists(ck):
            print("%-28s no CK output" % v)
            continue
        p = subprocess.run([skqeedit, "regenerate-locations", src, "--data", data, "--out", out, "--overwrite"], capture_output=True, text=True, encoding="utf-8", errors="replace")
        if p.returncode != 0 or not os.path.exists(out):
            print("%-28s MISMATCH  skqeedit failed: %s" % (v, (p.stdout + p.stderr).strip()[:300]))
            continue
        try:
            diffs = compare(read_file(out), read_file(ck))
        except Exception as ex:  # noqa: BLE001
            print("%-28s MISMATCH  %s" % (v, ex))
            continue
        if diffs and v in KNOWN and not strict and all(d in KNOWN[v][1] for d in diffs):
            known += 1
            print("%-28s known difference: %s" % (v, KNOWN[v][0]))
            for d in diffs:
                print("    " + d)
        elif diffs:
            print("%-28s MISMATCH" % v)
            for d in diffs:
                print("    " + d)
        else:
            matches += 1
            print("%-28s match" % v)
    print("total: %d of %d variants match, %d known difference(s), %d mismatch" % (matches, total, known, total - matches - known))
    return 0 if matches + known == total else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
