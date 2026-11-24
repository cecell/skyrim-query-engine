"""Compare skqeedit's regenerated data with the Creation Kit's saves (black-box runs).

  python ck_compare_regen.py <item> <item folder> --skqeedit <exe> --skqe <exe> --data <Data> --scratch <dir> [--verbose]

item: seq (13, 20), world (11, 19: WRLD / CELL fields), info (12, 17: INFO PNAM / order, DIAL TIFC).
Folder layouts differ; each item looks at what is there (see seq_variants, cmp_world, cmp_info). A variant that needs masters
beside it (a plugin of its own folder) gets them copied into --data for the run (and removed again): --data is a scratch
folder that holds the five base masters, never the game's Data folder.
A difference with a known explanation is printed as EXPLAINED and counted apart.
Each CK input is run through skqeedit, the result is read with skqe and compared with the CK's output record by
record, two-way: a record or field only one side writes is a mismatch. Prints one line per variant and a total.
"""
import argparse, json, os, re, shutil, subprocess, sys


def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return p.returncode, p.stdout + p.stderr


def export(skqe, plugin, types):
    rc, out = run([skqe, "export", plugin, "--type", ",".join(types), "--json"])
    if rc:
        raise RuntimeError("skqe export %s: %s" % (plugin, out[:400]))
    i = out.find("[")
    return json.loads(out[i:]) if i >= 0 else []


# ---------------------------------------------------------------- 13 / 20: SEQ
# Runs where the Creation Kit's own index differs from the plugin's file index only because a non-base master's file time was
# newer than the time the CK's tool gives the active plugin (now - 10 min): the CK then numbers the plugin one lower (05 for
# a plugin with one non-base master) and lists SGE quests of files numbered after it (the master's overrides). A real session
# has the plugin last, so the rule here (own index = the number of masters, overrides never listed) is the right one.
# Folder 20 showed it: the same files give 06 with the master saved earlier. Run names (output stem) of those runs:
FILE_TIME_ARTIFACT = {
    "times_t2_A_just_built", "times_t4_esl_A_just_built", "times_t5_A_5min_old", "names_n1_B_sorts_before_A", "names_n2_B_sorts_after_A",
    "names_n3_A_newer_file", "names_n4_esl_B_sorts_before_A", "d2d_alone", "ctl13_n01_B", "ctl13_m01_B", "e_A_newer",
}
# Folder 13's n / m series (plugin B on a non-base master A, every input built just before the run): the same artifact.
FILE_TIME_ARTIFACT_PREFIX = ("bb13_m", "bb13_n")
SEQ_EXTRA = {"rerun_d2d_in_place": "bb20_d2d_regular_B_master_A.esp"}


def plugins_in(d):
    return sorted(f for f in os.listdir(d) if f.lower().endswith((".esp", ".esm", ".esl")))


def active_plugin(skqe, d):
    """The plugin of a run folder the .seq was made for: the one that has another plugin of the folder as a master."""
    ps = plugins_in(d)
    if len(ps) == 1:
        return ps[0]
    for f in ps:
        rc, txt = run([skqe, "info", os.path.join(d, f), "--json"])
        if rc == 0:
            names = {m["name"].lower() for m in json.loads(txt[txt.find("{"):])["masters"]}
            if any(o.lower() in names for o in ps if o != f):
                return f
    return ps[-1]


def master_count(skqe, plugin):
    rc, txt = run([skqe, "info", plugin, "--json"])
    if rc:
        raise RuntimeError("skqe info %s: %s" % (plugin, txt[:400]))
    return len(json.loads(txt[txt.find("{"):])["masters"])


def seq_variants(folder, skqe="skqe"):
    inp = os.path.join(folder, "inputs")
    out = os.path.join(folder, "outputs")

    def find(cands):
        for c in cands:
            o = os.path.join(out, c + ".seq")
            if os.path.exists(o):
                return c, o
        return None, None

    for name in sorted(os.listdir(inp)):
        p = os.path.join(inp, name)
        if os.path.isdir(p):
            kids = [x for x in sorted(os.listdir(p)) if os.path.isdir(os.path.join(p, x))]
            runs = [(name + "_" + x, os.path.join(p, x), [name + "_" + x, x]) for x in kids] if kids else [(name, p, [name])]
            for run_name, d, cands in runs:
                rev = "_".join(reversed(run_name.split("_", 1)))
                stem, o = find(cands + [rev, run_name + "_B"])
                if o:
                    yield stem, os.path.join(d, active_plugin(skqe, d)), o
                else:  # folder 13: a folder of plugins, one .seq each, named by the plugin
                    for f in plugins_in(d):
                        o = os.path.join(out, os.path.splitext(f)[0] + ".seq")
                        if os.path.exists(o):
                            yield os.path.splitext(f)[0], os.path.join(d, f), o
        elif name.lower().endswith((".esp", ".esm", ".esl")):
            stem = os.path.splitext(name)[0]
            o = os.path.join(out, stem + ".seq")
            if os.path.exists(o):
                yield stem, p, o
    for stem, plug in SEQ_EXTRA.items():
        o = os.path.join(out, stem + ".seq")
        if os.path.exists(o) and os.path.exists(os.path.join(inp, plug)):
            yield stem, os.path.join(inp, plug), o


def cmp_seq(a, folder):
    res = []
    for stem, plugin, ck in seq_variants(folder, a.skqe):
        ours = os.path.join(a.scratch, stem + ".seq")
        if os.path.exists(ours):
            os.remove(ours)
        rc, txt = run([a.skqeedit, "generate-seq", plugin, "--out", ours, "--overwrite"])
        if rc or not os.path.exists(ours):
            res.append((stem, False, "skqeedit failed: " + txt.strip()[:300]))
            continue
        x, y = open(ours, "rb").read(), open(ck, "rb").read()

        def ids(b):
            return ["%08X" % int.from_bytes(b[i:i + 4], "little") for i in range(0, len(b) - 3, 4)]
        if x == y:
            res.append((stem, True, "%d entries" % (len(x) // 4)))
        elif stem in FILE_TIME_ARTIFACT or stem.startswith(FILE_TIME_ARTIFACT_PREFIX):
            # explained only if every entry of ours carries the plugin's own index (its number of masters, read from the header),
            # the CK's entries that do not carry the MASTER's index (the same number: the CK counts the newer master file after
            # the plugin) are exactly ours one index lower, in the same order, and the others (the master's overrides) carry the
            # master's index. Ours empty is then fine only when the CK lists nothing but the master's overrides.
            ox, oy = ids(x), ids(y)
            own = "%02X" % master_count(a.skqe, plugin)
            ok = all(i[:2] == own for i in ox)
            if ok:
                lower = ["%02X%s" % (int(i[:2], 16) - 1, i[2:]) for i in ox]
                core = [i for i in oy if i[:2] != own]
                ok = core == lower
            if ok:
                res.append((stem, "explained", "file-time artifact of the CK's tool: ours %s, ck %s" % (ox, oy)))
            else:
                res.append((stem, False, "ours %s ck %s (file-time run, but not the predicted shape)" % (ox, oy)))
        else:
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
        if "unchanged" in txt.lower() and not os.path.exists(out):
            shutil.copyfile(plugin, out)
            return out, txt
        return None, txt
    return out, txt


# ---------------------------------------------------------------- 11 / 19: WRLD / CELL
# Known, deliberate: a cell inside a world whose DATA has the interior bit is taken out of the world by the Creation Kit (it comes
# out as an interior cell with no XCLC); skqeedit leaves it where it is and warns.
# Each entry: the explanation and regular expressions for the difference lines it accounts for; any other line is a mismatch.
def split_expected(diffs, patterns):
    """(the lines an expected pattern matches, the other lines)."""
    known, rest = [], []
    for d in diffs:
        (known if any(re.match(p + r"\Z", d) for p in patterns) else rest).append(d)
    return known, rest


_P = r"d5_cell_flags\.plain\.esp:"
WORLD_EXPLAINED = {
    "d5_cell_flags": ("a cell with the interior bit inside a world: the CK turns it into an interior cell; skqeedit leaves it and warns", [
        r"CELL " + _P + r"00081[19] parent ours=" + _P + r"000801 ck=None",
        r"CELL " + _P + r'000811 DATA ours=\[\{"flags": 3\}\] ck=\[\{"flags": 1\}\]',
        r"CELL " + _P + r'000811 XCLC ours=\{"x": 1, "y": 0, "land_flags": 0\} ck=null',
        r"CELL " + _P + r'000819 XCLC ours=\{"x": 9, "y": 0, "land_flags": 0\} ck=null',
        r"CELL " + _P + r'00081[19] XCLL ours=null ck=\{"ambient_red": 0.*',
        r"WRLD " + _P + r'000801 NAM9 ours=\{"x": 10\.0, "y": 1\.0\} ck=\{"x": 9\.0, "y": 1\.0\}',
    ]),
}
def cmp_world(a, folder):
    res = []
    inp, out = os.path.join(folder, "inputs"), os.path.join(folder, "outputs")
    for name in sorted(os.listdir(inp)):
        if not name.endswith(".esp"):
            continue
        stem = name[:-4]
        ck = os.path.join(out, stem + "." + a.mode + ".esp")
        if not os.path.exists(ck):
            res.append((stem, None, "no CK output for this mode (a crash, or the run was not made)"))
            continue
        ours, txt = regen(a, os.path.join(inp, name), a.what or "world-bounds,cell-fields", stem + "." + a.mode, os.path.basename(ck))
        if not ours:
            res.append((stem, False, "skqeedit failed: " + txt.strip()[:300]))
            continue
        types = ["WRLD", "CELL"]

        def xclr_sorted(t, f, va, vb):  # the CK writes a cell's region list reversed: compare as a set
            return f == "XCLR" and isinstance(va, list) and isinstance(vb, list) and sorted(map(json.dumps, va)) == sorted(map(json.dumps, vb))
        d = cmp_records(export(a.skqe, ours, types), export(a.skqe, ck, types),
                        drop_fields=set(a.ignore), drop_keys={"unused"}, field_ok=xclr_sorted)
        if d and stem in WORLD_EXPLAINED:
            known, rest = split_expected(d, WORLD_EXPLAINED[stem][1])
            if rest:
                res.append((stem, False, "; ".join(rest)))
            else:
                res.append((stem, "explained", WORLD_EXPLAINED[stem][0]))
        else:
            res.append((stem, not d, "; ".join(d) if d else "match"))
    return res


# ---------------------------------------------------------------- 12 / 17: INFO / DIAL
# Variants the Creation Kit's session explains and skqeedit does not do: it adds a plugin that was only LOADED (not a master) to the
# master list of the plugin it saves, and chains behind that plugin's INFOs (folder 17, B2 with B1 loaded).
INFO_EXPLAINED = {
    "a2_van_b2_with_b1": ("B1 was loaded with B2: the CK chains B2 behind B1's INFOs and adds B1 to B2's masters (a load-order case skqeedit does not do)", [
        r"DIAL Skyrim\.esm:0142AE TIFC ours=7 ck=8",
        r'INFO bb17_a2_van_b2\.esp:000800 PNAM ours="bb17_a2_van\.esp:000801" ck="bb17_a2_van_b1\.esp:000800"',
    ]),
}


# One-parameter condition functions: the CK writes whatever is in its memory in param2 (folder 17: function 629).
ONE_PARAM_FUNCS = {629}


def drop_noise_param2(recs):
    for r in recs:
        c = r.get("fields", {}).get("CTDA")
        if isinstance(c, list):
            for e in c:
                if isinstance(e, dict) and e.get("func_idx") in ONE_PARAM_FUNCS:
                    e.pop("param2", None)
    return recs


INFO_BODY_NOISE = {"a4_branch_b", "a4_branch_two_new"}


def cmp_info(a, folder):
    res = []
    inp, out = os.path.join(folder, "inputs"), os.path.join(folder, "outputs")
    for v in sorted(os.listdir(inp)):
        vin = os.path.join(inp, v)
        if not os.path.isdir(vin):
            continue
        # the plugin under test is the one the CK saved: the .esp in outputs\<variant>
        cks = [f for f in os.listdir(os.path.join(out, v))] if os.path.isdir(os.path.join(out, v)) else []
        plugs = [f for f in cks if f.lower().endswith(".esp")]
        if not plugs:
            continue
        plug = plugs[0]
        src, ck = os.path.join(vin, plug), os.path.join(out, v, plug)
        if not os.path.exists(src):
            continue
        # the variant's own masters (plugin A of the b variants) sit beside it: --data must be a folder that has
        # them next to the base masters (skqeedit looks masters up in --data only)
        added, clash = [], None
        for f in os.listdir(vin):
            if f != plug and f.lower().endswith((".esp", ".esm")):
                dst = os.path.join(a.data, f)
                if os.path.exists(dst):
                    # never overwrite, or later delete, a file the script did not copy
                    if open(dst, "rb").read() != open(os.path.join(vin, f), "rb").read():
                        clash = f
                    continue
                shutil.copyfile(os.path.join(vin, f), dst)
                added.append(dst)
        if clash:
            for dst in added:
                os.remove(dst)
            res.append((v, False, "--data already has a different %s: use a scratch data folder" % clash))
            continue
        try:
            ours, txt = regen(a, src, "info-chain", v, plug)
        finally:
            for dst in added:
                try:
                    os.remove(dst)
                except OSError:
                    pass
        if not ours:
            res.append((v, False, "skqeedit failed: " + txt.strip()[:300]))
            continue
        # the CK also zeroes a condition's unused padding (CTDA unused_1 / unused_2) on save: not this item's data
        # (param2 too, for a one-parameter function: see drop_noise_param2)
        ra = drop_noise_param2(export(a.skqe, ours, ["DIAL", "INFO"]))
        rb = drop_noise_param2(export(a.skqe, ck, ["DIAL", "INFO"]))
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
        if d and v in INFO_BODY_NOISE:
            # the CK rewrites the body of a vanilla INFO copied into a branch topic (DATA becomes ENAM, QNAM / SCHR go): not
            # chain data. Only those four fields of the plugin's own (copied) INFOs; the order was checked above.
            known, rest = split_expected(d, [r"INFO %s:[0-9A-F]+ (DATA|ENAM|QNAM|SCHR) ours=.*" % re.escape(plug)])
            if known and not rest:
                res.append((v, "explained", "the CK normalises the body of a vanilla INFO in a branch topic (DATA / ENAM / QNAM / SCHR); the chain matches"))
                continue
            d = rest
        if d and v in INFO_EXPLAINED:
            known, rest = split_expected(d, INFO_EXPLAINED[v][1])
            if rest:
                res.append((v, False, "; ".join(rest)))
            else:
                res.append((v, "explained", INFO_EXPLAINED[v][0] + " | " + "; ".join(known)[:400]))
        else:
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
    ap.add_argument("--mode", default="plain", help="world: which CK output to compare with: plain, ofst_on or vanilla (folder 19)")
    ap.add_argument("--ignore", action="append", default=[], help="world: a field left out of the comparison (repeat)")
    a = ap.parse_args()
    os.makedirs(a.scratch, exist_ok=True)
    res = {"seq": cmp_seq, "world": cmp_world, "info": cmp_info}[a.item](a, a.folder)
    ok = sum(1 for r in res if r[1] is True)
    bad = sum(1 for r in res if r[1] is False)
    expl = sum(1 for r in res if r[1] == "explained")
    for stem, good, msg in res:
        print("%-40s %s  %s" % (stem, {True: "MATCH", False: "DIFF ", None: "skip ", "explained": "EXPLAINED"}[good], msg))
    print("total: %d match, %d differ, %d explained, %d skipped" % (ok, bad, expl, len(res) - ok - bad - expl))
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
