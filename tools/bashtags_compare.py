"""Compares two bash tag CSVs in BashTags.csv's layout ("Plugin","Bash Tags"), per tag and per plugin.

  python -I tools/bashtags_compare.py --ours ours.csv --theirs ref.csv [--plugins list.txt] [--out report.csv] [--diff diff.csv]

Only the plugins in --plugins (one name per line) are compared; without it, the plugins of either file. A plugin that is
in the plugin list but not in a file has no tags there. Plugin names are compared without regard to case.
Per tag: matches (both give the tag), ours-only, theirs-only. Per plugin: exact set agreement.
"""
import argparse
import collections
import csv


def load(path):
    out = {}
    with open(path, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.reader(f))
    for r in rows[1:]:
        if len(r) >= 2 and r[0]:
            out[r[0].lower()] = [t.strip() for t in r[1].split(",") if t.strip()]
    return out


def drop_substrings(tags):
    """The tags in listed order, without one that is a substring of an earlier one ('Stats' after 'Actors.Stats')."""
    out = []
    for t in tags:
        if not any(t in e for e in out):
            out.append(t)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ours", required=True)
    ap.add_argument("--theirs", required=True)
    ap.add_argument("--plugins")
    ap.add_argument("--out")
    ap.add_argument("--diff")
    ap.add_argument("--substring-dedupe", action="store_true", help="apply to --ours the reference writer's rule: a tag that is a substring of an earlier tag is dropped")
    a = ap.parse_args()
    ours, theirs = load(a.ours), load(a.theirs)
    if a.substring_dedupe:
        ours = {k: drop_substrings(v) for k, v in ours.items()}
    if a.plugins:
        names = [l.strip().lower() for l in open(a.plugins, encoding="utf-8") if l.strip()]
    else:
        names = sorted(set(ours) | set(theirs))
    match, oo, to = collections.Counter(), collections.Counter(), collections.Counter()
    exact = 0
    diffs = []
    for n in names:
        o, t = set(ours.get(n, [])), set(theirs.get(n, []))
        for tag in o & t:
            match[tag] += 1
        for tag in o - t:
            oo[tag] += 1
        for tag in t - o:
            to[tag] += 1
        if o == t:
            exact += 1
        else:
            diffs.append((n, ", ".join(sorted(o - t)), ", ".join(sorted(t - o))))
    tags = sorted(set(match) | set(oo) | set(to), key=str.lower)
    rows = [(t, match[t], oo[t], to[t], round(100.0 * match[t] / (match[t] + oo[t] + to[t]), 1) if match[t] + oo[t] + to[t] else 100.0) for t in tags]
    print("plugins compared: %d, identical tag sets: %d (%.1f%%)" % (len(names), exact, 100.0 * exact / max(1, len(names))))
    print("%-24s %8s %9s %11s %8s" % ("tag", "matches", "ours-only", "theirs-only", "jaccard%"))
    for r in rows:
        print("%-24s %8d %9d %11d %8.1f" % r)
    print("%-24s %8d %9d %11d" % ("TOTAL", sum(match.values()), sum(oo.values()), sum(to.values())))
    if a.out:
        with open(a.out, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["tag", "matches", "ours_only", "theirs_only", "jaccard_pct"])
            w.writerows(rows)
    if a.diff:
        with open(a.diff, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["plugin", "ours_only", "theirs_only"])
            w.writerows(diffs)


if __name__ == "__main__":
    main()
