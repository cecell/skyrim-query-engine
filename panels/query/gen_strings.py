"""Writes <id>.strings.json (key -> English) from every tr_("panel.skqe.query...", "English")
call in the panel source, so the shipped strings can never drift from the code.
Usage: gen_strings.py query_panel.cpp skqe.query.strings.json"""
import json
import re
import sys


def main():
    src, out = sys.argv[1], sys.argv[2]
    text = open(src, encoding="utf-8").read()
    # tr_("key", "English" "continued") and the {chip, key, en} table rows
    pat = re.compile(r'"(panel\.skqe\.query\.[a-z0-9_.]+)"\s*,\s*((?:"(?:[^"\\]|\\.)*"\s*)+)')
    strings = {"panel.skqe.query.panel.title": "Query"}
    for m in pat.finditer(text):
        parts = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(2))
        english = "".join(parts).encode("utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")
        key = m.group(1)
        if key in strings and strings[key] != english and key != "panel.skqe.query.panel.title":
            print(f"strings: {key} has two English texts", file=sys.stderr)
            return 1
        strings[key] = english
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(dict(sorted(strings.items())), f, indent=2, ensure_ascii=False)
        f.write("\n")
    print(f"strings: {len(strings)} keys -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
