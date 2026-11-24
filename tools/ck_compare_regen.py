"""Compare skqeedit's regenerated data with the Creation Kit's saves (black-box runs).

  python ck_compare_regen.py <item> <item folder> --skqeedit <exe> --skqe <exe> --data <Data> --scratch <dir> [--verbose]

item: seq (13), world (11: WRLD / CELL fields), info (12: INFO PNAM / order, DIAL TIFC).
Each CK input is run through skqeedit, the result is read with skqe and compared with the CK's output record by
record, two-way: a record or field only one side writes is a mismatch. Prints one line per variant and a total.
"""
import argparse, json, os, shutil, subprocess, sys


def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return p.returncode, p.stdout + p.stderr


def export(skqe, plugin, types):
    rc, out = run([skqe, "export", plugin, "--type", ",".join(types), "--json"])
    if rc:
        raise RuntimeError("skqe export %s: %s" % (plugin, out[:400]))
    i = out.find("[")
    return json.loads(out[i:]) if i >= 0 else []


# ---------------------------------------------------------------- 13: SEQ
def seq_variants(folder):
    inp = os.path.join(folder, "inputs")
    out = os.path.join(folder, "outputs")
    for name in sorted(os.listdir(inp)):
        p = os.path.join(inp, name)
        if os.path.isdir(p):
            for f in sorted(os.listdir(p)):
                stem = os.path.splitext(f)[0]
                o = os.path.join(out, stem + ".seq")
                if os.path.exists(o):
                    yield stem, os.path.join(p, f), o
        elif name.lower().endswith((".esp", ".esm", ".esl")):
            stem = os.path.splitext(name)[0]
            o = os.path.join(out, stem + ".seq")
            if os.path.exists(o):
                yield stem, p, o


def cmp_seq(a, folder):
    res = []
    for stem, plugin, ck in seq_variants(folder):
        ours = os.path.join(a.scratch, stem + ".seq")
        if os.path.exists(ours):
            os.remove(ours)
        rc, txt = run([a.skqeedit, "generate-seq", plugin, "--out", ours, "--overwrite"])
        if rc or not os.path.exists(ours):
            res.append((stem, False, "skqeedit failed: " + txt.strip()[:300]))
            continue
        x, y = open(ours, "rb").read(), open(ck, "rb").read()
        if x == y:
            res.append((stem, True, "%d entries" % (len(x) // 4)))
        else:
            def ids(b):
                return ["%08X" % int.from_bytes(b[i:i + 4], "little") for i in range(0, len(b) - 3, 4)]
            res.append((stem, False, "ours %s ck %s" % (ids(x), ids(y))))
    return res


# ---------------------------------------------------------------- generic record compare
def by_form(recs):
    d = {}
    for r in recs:
        d[(r["type"], r["form"])] = r
    return d


def strip(v, drop):
    if isinstance(v, dict):
        return {k: strip(x, drop) for k, x in v.items() if k not in drop}
    if isinstance(v, list):
        return [strip(x, drop) for x in v]
    return v


def cmp_records(ours, ck, drop_fields=(), drop_keys=(), field_ok=None):
    """Two-way: (type, form) presence, deleted flag, and every field. Returns a list of difference strings."""
    diffs = []
    A, B = by_form(ours), by_form(ck)
    for k in sorted(set(A) | set(B)):
        if k not in A:
            diffs.append("%s %s only in the CK's output" % k)
            continue
        if k not in B:
            diffs.append("%s %s only in ours" % k)
            continue
        ra, rb = A[k], B[k]
        if bool(ra.get("deleted")) != bool(rb.get("deleted")):
            diffs.append("%s %s deleted ours=%s ck=%s" % (k + (ra.get("deleted"), rb.get("deleted"))))
        if ra.get("in") != rb.get("in"):
            diffs.append("%s %s parent ours=%s ck=%s" % (k + (ra.get("in"), rb.get("in"))))
        fa = {f: v for f, v in ra.get("fields", {}).items() if v is not None and f not in drop_fields}
        fb = {f: v for f, v in rb.get("fields", {}).items() if v is not None and f not in drop_fields}
        for f in sorted(set(fa) | set(fb)):
            va, vb = strip(fa.get(f), drop_keys), strip(fb.get(f), drop_keys)
            if field_ok and f in fa and f in fb and field_ok(k[0], f, va, vb):
                continue
            if va != vb:
                diffs.append("%s %s %s ours=%s ck=%s" % (k[0], k[1], f, json.dumps(va)[:160], json.dumps(vb)[:160]))
    return diffs


def regen(a, plugin, what, stem, name):
    # our output takes the CK output's file name: the plugin's own forms are named by it
    d = os.path.join(a.scratch, stem)
    os.makedirs(d, exist_ok=True)
    out = os.path.join(d, name)
    rc, txt = run([a.skqeedit, "regenerate", plugin, "--what", what, "--data", a.data, "--out", out, "--overwrite"])
    if rc:
        # "nothing changed" is not a failure: the input is then what we would write
        return None, txt
    return out, txt


# ---------------------------------------------------------------- 11: WRLD / CELL
def cmp_world(a, folder):
    res = []
    inp, out = os.path.join(folder, "inputs"), os.path.join(folder, "outputs")
    for name in sorted(os.listdir(inp)):
        if not name.endswith(".esp"):
            continue
        stem = name[:-4]
        ck = os.path.join(out, stem + ".plain.esp")
        if not os.path.exists(ck):
            res.append((stem, None, "no CK output (crash evidence)"))
            continue
        ours, txt = regen(a, os.path.join(inp, name), a.what or "world-bounds,cell-fields", stem, os.path.basename(ck))
        if not ours:
            res.append((stem, False, "skqeedit failed: " + txt.strip()[:300]))
            continue
        types = ["WRLD", "CELL"]

        def xclr_sorted(t, f, va, vb):  # the CK writes a cell's region list reversed: compare as a set
            return f == "XCLR" and isinstance(va, list) and isinstance(vb, list) and sorted(map(json.dumps, va)) == sorted(map(json.dumps, vb))
        d = cmp_records(export(a.skqe, ours, types), export(a.skqe, ck, types),
                        drop_fields=set(a.ignore), drop_keys={"unused"}, field_ok=xclr_sorted)
        res.append((stem, not d, "; ".join(d) if d else "match"))
    return res


# ---------------------------------------------------------------- 12: INFO / DIAL
def cmp_info(a, folder):
    res = []
    inp, out = os.path.join(folder, "inputs"), os.path.join(folder, "outputs")
    for v in sorted(os.listdir(inp)):
        vin = os.path.join(inp, v)
        if not os.path.isdir(vin):
            continue
        plug = "bb12_%s.esp" % v
        src, ck = os.path.join(vin, plug), os.path.join(out, v, plug)
        if not (os.path.exists(src) and os.path.exists(ck)):
            continue
        # the variant's own masters (plugin A of the b variants) sit beside it: --data must be a folder that has
        # them next to the base masters (skqeedit looks masters up in --data only)
        for f in os.listdir(vin):
            if f != plug and f.lower().endswith((".esp", ".esm")):
                shutil.copyfile(os.path.join(vin, f), os.path.join(a.data, f))
        ours, txt = regen(a, src, "info-chain", v, plug)
        if not ours:
            res.append((v, False, "skqeedit failed: " + txt.strip()[:300]))
            continue
        ra, rb = export(a.skqe, ours, ["DIAL", "INFO"]), export(a.skqe, ck, ["DIAL", "INFO"])
        # the CK also zeroes a condition's unused padding (CTDA unused_1 / unused_2) on save: not this item's data
        d = cmp_records(ra, rb, drop_keys={"unused_1", "unused_2"})

        def seq(rs):  # INFO file order per topic, with deleted flags
            s = {}
            for r in rs:
                if r["type"] == "INFO":
                    s.setdefault(r.get("in"), []).append(r["form"] + ("(deleted)" if r.get("deleted") else ""))
            return s
        sa, sb = seq(ra), seq(rb)
        for t in sorted(set(sa) | set(sb), key=str):
            if sa.get(t) != sb.get(t):
                d.append("topic %s order ours=%s ck=%s" % (t, sa.get(t), sb.get(t)))
        res.append((v, not d, "; ".join(d) if d else "match"))
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("item", choices=["seq", "world", "info"])
    ap.add_argument("folder")
    ap.add_argument("--skqeedit", required=True)
    ap.add_argument("--skqe", default="skqe")
    ap.add_argument("--data", default="")
    ap.add_argument("--scratch", required=True)
    ap.add_argument("--what", default="", help="world: the regenerate kinds to run")
    ap.add_argument("--ignore", action="append", default=[], help="world: a field left out of the comparison (repeat)")
    a = ap.parse_args()
    os.makedirs(a.scratch, exist_ok=True)
    res = {"seq": cmp_seq, "world": cmp_world, "info": cmp_info}[a.item](a, a.folder)
    ok = sum(1 for r in res if r[1] is True)
    bad = sum(1 for r in res if r[1] is False)
    for stem, good, msg in res:
        print("%-40s %s  %s" % (stem, {True: "MATCH", False: "DIFF ", None: "skip "}[good], msg))
    print("total: %d match, %d differ, %d skipped" % (ok, bad, len(res) - ok - bad))
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
