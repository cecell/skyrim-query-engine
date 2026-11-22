#!/usr/bin/env python
"""Reads the text log a bashed patch build wrote and writes the predictor's config (skqeedit bashed-patch compare --input).

usage: bashpatch_log.py <log.txt> <config.json> [<log_counts.json>] [--plugins-txt <plugins.txt> --ccc <Skyrim.ccc>]

config.json: loadOrder (the "Active Plugins" list, in order), tags (applied tags per plugin), importers (each with its
"Source Mods" list), excluded (plugins the log says were skipped: load errors, missing masters without a filter tag).
log_counts.json: per importer, the "Modified <TYPE> Records: n" lines (and the per-master lines of the list importers).
"""
import json
import re
import sys

IMPORTERS = {
    "Import Actors": "Actors", "Import Actors: AI Packages": "Actors.AIPackages", "Import Actors: Factions": "Actors.Factions",
    "Import Actors: Perks": "Actors.Perks", "Import Actors: Spells": "Actors.Spells", "Import Cells": "Cells",
    "Import Effect Stats": "EffectStats", "Import Enchantment Stats": "EnchantmentStats", "Import Enchantments": "Enchantments",
    "Import Graphics": "Graphics", "Import Inventory": "Inventory", "Import Keywords": "Keywords", "Import Names": "Names",
    "Import Object Bounds": "ObjectBounds", "Import Outfits": "Outfits", "Import Races": "Races", "Import Races: Spells": "Races.Spells",
    "Import Relations": "Relations", "Import Sounds": "Sounds", "Import Spell Stats": "SpellStats", "Import Text": "Text",
    "Import Stats": "Stats", "Import Destructible": "Destructible", "Import Actors: Death Items": "Actors",
}


def parse(path):
    lines = open(path, encoding="utf-8-sig").read().split("\n")
    load_order, tags, excluded = [], {}, []
    importers, counts = {}, {}
    sect = None      # "= ..." level-1 heading
    sub = None       # "=== ..." heading
    for raw in lines:
        l = raw.rstrip("\r")
        if l.startswith("= "):
            sect = l[2:].strip()
            sub = None
            continue
        if l.startswith("==="):
            sub = l.strip("= ").strip()
            continue
        if sect == "Overview" and sub in ("Plugins Needing Filter Tag", "Load Error Plugins"):
            m = re.match(r"\* (.+?)(?:: .*)?$", l)
            if m and not l.startswith("*  "):
                excluded.append(m.group(1))
            continue
        if sect == "Overview" and sub == "Active Plugins":
            m = re.match(r"\* ([0-9A-F]+) (.*)$", l)
            if not m:
                continue
            name, groups = m.group(2), []
            while True:
                g = re.search(r" \[([^\[\]]*)\]$", name)
                if not g:
                    break
                groups.insert(0, g.group(1))
                name = name[:g.start()]
            load_order.append(name)
            t = [x.strip() for g in groups if not g.startswith("Version") for x in g.split(",") if x.strip()]
            if t:
                tags[name] = t
            continue
        if sect in IMPORTERS:
            imp = IMPORTERS[sect]
            d = importers.setdefault(imp, {"sources": []})
            c = counts.setdefault(imp, {})
            m = re.match(r"\* Modified (\S+) Records: (\d+)$", l)
            if m:
                c[m.group(1)] = int(m.group(2))
            elif sub and sub.startswith("Source Mods") and l.startswith("* "):
                d["sources"].append(l[2:].strip())
    return {"loadOrder": load_order, "tags": tags, "importers": importers, "excluded": excluded}, counts


def all_order(plugins_txt, ccc):
    """The five base masters, Skyrim.ccc, then every plugins.txt line (active or not)."""
    out = ["Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"]
    if ccc:
        out += [l.strip() for l in open(ccc, encoding="utf-8", errors="replace") if l.strip()]
    for l in open(plugins_txt, encoding="utf-8", errors="replace"):
        l = l.strip()
        if l and not l.startswith("#"):
            out.append(l.lstrip("*"))
    return out


if __name__ == "__main__":
    cfg, counts = parse(sys.argv[1])
    if "--plugins-txt" in sys.argv:
        cfg["allOrder"] = all_order(sys.argv[sys.argv.index("--plugins-txt") + 1], sys.argv[sys.argv.index("--ccc") + 1] if "--ccc" in sys.argv else None)
    json.dump(cfg, open(sys.argv[2], "w", encoding="utf-8"), indent=1)
    if len(sys.argv) > 3:
        json.dump(counts, open(sys.argv[3], "w", encoding="utf-8"), indent=1)
    print(len(cfg["loadOrder"]), "plugins,", len(cfg["tags"]), "with tags,", len(cfg["importers"]), "importers, excluded:", cfg["excluded"])
