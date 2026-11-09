#!/usr/bin/env python
"""Second opinion on `skqeedit rebuild`: runs `skqe diff --include-unknown` on every
plugin that did not come back byte for byte, and adds the verdict to the CSV.

  python -I tools/rebuild_check.py <results.csv> <rebuilt folder> <Data folder> <out.csv> [skqe.exe]

Only reads the Data folder. `results.csv` is what `skqeedit rebuild --csv` wrote;
rebuilt plugins that matched byte for byte were removed by it and aren't diffed.
"""
import csv
import json
import os
import subprocess
import sys
from collections import Counter


def main():
    if len(sys.argv) < 5:
        print(__doc__)
        return 2
    results, rebuilt, data, out = sys.argv[1:5]
    skqe = os.path.abspath(sys.argv[5] if len(sys.argv) > 5 else os.path.join(os.path.dirname(__file__), "..", "build", "skqe.exe"))
    with open(results, newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    tally = Counter()
    with open(out, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["plugin", "size", "step", "cause", "skqe_diff", "fields_that_differ"])
        for r in rows:
            name = r["plugin"]
            verdict, fields = "not_run", ""
            target = os.path.join(rebuilt, name)
            if r["step"] == "c_bytes":
                verdict = "bytes_identical"
            elif os.path.exists(target):
                p = subprocess.run([skqe, "diff", target, os.path.join(data, name), "--include-unknown", "--summary"],
                                   capture_output=True)
                try:
                    doc = json.loads(p.stdout.decode("utf-8", "replace"))
                    s = doc.get("summary", {})
                    # `identical` only says the files have the same bytes.
                    no_fields = not s.get("forms_with_different_fields") and not s.get("forms_not_in_every_copy")
                    verdict = ("same_decoded_data" if no_fields else "fields_differ") if not doc.get("header") else "header_differs"
                    fields = " ".join(sorted(s.get("by_field", {}).keys()))[:300]
                except ValueError:
                    verdict = "diff_failed"
            tally[verdict] += 1
            w.writerow([name, r["size"], r["step"], r["cause"], verdict, fields])
    for k, v in tally.most_common():
        print(f"{v:6d}  {k}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
