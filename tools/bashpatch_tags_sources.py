#!/usr/bin/env python
"""Bash tags of plugins from the places Wrye Bash reads them: the LOOT masterlist, Data\BashTags\<plugin>.txt files and the
{{BASH:...}} line of the plugin description. Adds the tags of the plugins that are sources of an importer but inactive (the build
log prints tags for active plugins only) to a predictor config.

usage: bashpatch_tags_sources.py <config.json> <Data> <masterlist.yaml> <out.json> [--skqe <skqe.exe>] [--validate]

out.json: {"plugin": {"tags": [...], "from": {"loot": [...], "file": [...], "desc": [...]}, "unresolved": [...]}} for every plugin asked;
the config is updated in place: "tags" gets an entry for each importer source with no entry yet (inactive plugin).
--validate also asks the plugins that have tags in the config (the active ones) and prints how the sourced tags compare with the log's.
"""
import json
import os
import re
import subprocess
import sys

import yaml

IMPORT_TAGS = None


def load_masterlist(path):
    Loader = getattr(yaml, "CSafeLoader", yaml.SafeLoader)
    doc = yaml.load(open(path, encoding="utf-8"), Loader=Loader)
    exact, regex = {}, []
    for p in doc.get("plugins", []):
        name = p.get("name")
        tags = p.get("tag")
        if not name or not tags:
            continue
        if re.search(r"[\^$*+?()\[\]{}|]", name):
            try:
                regex.append((re.compile(name, re.I), tags))
            except re.error:
                pass
        else:
            exact.setdefault(name.lower(), []).extend(tags)
    return exact, regex


def cond_ok(cond, data, active):
    """A small evaluator for the commonest LOOT conditions: file("x"), active("x"), not, and, or. None when it cannot decide."""
    c = cond.strip()
    if re.search(r"checksum|version|product_version|filesize|many|regex|description|is_master", c):
        return None
    expr = c
    expr = re.sub(r'file\("([^"]+)"\)', lambda m: str(os.path.exists(os.path.join(data, m.group(1))) or m.group(1).lower() in active), expr)
    expr = re.sub(r'active\("([^"]+)"\)', lambda m: str(m.group(1).lower() in active), expr)
    expr = expr.replace(" and ", " and ").replace(" or ", " or ")
    if not re.fullmatch(r"(True|False|\(|\)|\s|and|or|not)+", expr):
        return None
    try:
        return bool(eval(expr))
    except Exception:
        return None


def loot_tags(name, exact, regex, data, active):
    items = list(exact.get(name.lower(), []))
    for rx, t in regex:
        if rx.fullmatch(name):
            items += t
    adds, unresolved = set(), []
    for t in items:
        if isinstance(t, dict):
            tag, cond = t.get("name", ""), t.get("condition")
            if cond is not None:
                ok = cond_ok(cond, data, active)
                if ok is None:
                    unresolved.append(tag + " if " + cond)
                    continue
                if not ok:
                    continue
        else:
            tag = t
        adds.add(tag)
    return adds, unresolved


# Wrye Bash 315 rewrites old tag names to the current ones when it reads tags, and drops tags the game does not know.
ALIASES = {
    "Actors.Perks.Add": ["NPC.Perks.Add"], "Actors.Perks.Change": ["NPC.Perks.Change"], "Actors.Perks.Remove": ["NPC.Perks.Remove"],
    "C.GridFlags": ["C.ForceHideLand"], "Derel": ["Relations.Remove"], "Factions": ["Actors.Factions"], "Invent": ["Invent.Add", "Invent.Remove"],
    "InventOnly": ["IIM", "Invent.Add", "Invent.Remove"], "Relations": ["Relations.Add", "Relations.Change"],
    "Body-Size-F": ["R.Body-Size-F"], "Body-Size-M": ["R.Body-Size-M"], "Voice-F": ["R.Voice-F"], "Voice-M": ["R.Voice-M"],
}
REMOVED = {"Merge", "ScriptContents"}
KNOWN = None


def known_tags(csv_path):
    import csv as _csv
    tags = {"Actors.Factions", "Deactivate", "Filter", "MustBeActiveIfImported", "NoMerge", "IIM"}
    for row in _csv.reader(open(csv_path, encoding="utf-8", newline="")):
        if row and not row[0].startswith("#") and row[0] != "tag":
            tags.add(row[0])
    for t in ("Actors.Factions.Add", "Actors.Factions.Change", "Actors.Factions.Remove"):
        tags.discard(t)
    return tags


def process_tags(tags):
    out = set(tags) - REMOVED
    for old, new in ALIASES.items():
        if old in tags:
            out.discard(old)
            out.update(new)
    if KNOWN:
        out &= KNOWN
    return out


def split_tags(s):
    return [x.strip() for x in re.split(r"[,\n]", s) if x.strip() and not x.strip().startswith("#")]


def file_tags(data, name):
    out = set()
    d = os.path.join(data, "BashTags")
    for cand in (name + ".txt", os.path.splitext(name)[0] + ".txt"):
        p = os.path.join(d, cand)
        if os.path.exists(p):
            for line in open(p, encoding="utf-8", errors="replace"):
                if line.lstrip().startswith("#"):
                    continue
                out.update(split_tags(line))
    return out


def desc_tags(skqe, data, name):
    try:
        r = subprocess.run([skqe, "info", os.path.join(data, name), "--json"], capture_output=True, text=True, timeout=60)
        j = json.loads(r.stdout)
    except Exception:
        return set()
    text = json.dumps(j)
    m = re.search(r"\{\{BASH:([^}]*)\}\}", text, re.I)
    return set(split_tags(m.group(1))) if m else set()


def main():
    args = sys.argv[1:]
    cfgp, data, ml, outp = args[:4]
    skqe = args[args.index("--skqe") + 1] if "--skqe" in args else "skqe"
    validate = "--validate" in args
    cfg = json.load(open(cfgp, encoding="utf-8"))
    active = set(n.lower() for n in cfg["loadOrder"])
    sources = {}
    for imp, v in cfg["importers"].items():
        for s in v["sources"]:
            sources.setdefault(s.lower(), s)
    have = set(k.lower() for k in cfg["tags"])
    ask = [s for l, s in sources.items() if l not in have and l not in active]
    if validate:
        ask += [n for n in cfg["loadOrder"] if n.lower() in have]
    global KNOWN
    KNOWN = known_tags(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "bash_tags.csv"))
    exact, regex = load_masterlist(ml)
    out = {}
    for name in ask:
        adds, unresolved = loot_tags(name, exact, regex, data, active)
        f = file_tags(data, name)
        d = desc_tags(skqe, data, name) if os.path.exists(os.path.join(data, name)) else set()
        allt = adds | f | d
        rem = {t[1:] for t in allt if t.startswith("-")}
        tags = sorted(process_tags({t for t in allt if not t.startswith("-") and t not in rem}))
        out[name] = {"tags": tags, "from": {"loot": sorted(adds), "file": sorted(f), "desc": sorted(d)}, "unresolved": unresolved}
    json.dump(out, open(outp, "w", encoding="utf-8"), indent=1)
    if not validate:
        for name, v in out.items():
            if v["tags"]:
                cfg["tags"][name] = v["tags"]
        json.dump(cfg, open(cfgp, "w", encoding="utf-8"), indent=1)
        miss = [n for n, v in out.items() if not v["tags"]]
        print("sourced tags for", len(out) - len(miss), "of", len(out), "inactive sources; no tags found for", len(miss))
    else:
        agree = diff = 0
        for name in ask:
            if name.lower() in have:
                theirs = set(cfg["tags"][name]) if name in cfg["tags"] else set(cfg["tags"].get(name.lower(), []))
                if theirs == set(out[name]["tags"]):
                    agree += 1
                else:
                    diff += 1
        print("validate: same tag set", agree, "different", diff)


main()
