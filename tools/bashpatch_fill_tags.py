#!/usr/bin/env python
"""For every plugin a build log lists as a source of an importer but whose tags for that importer are not known (an inactive plugin the
log prints no tags for, with no tag in the places Wrye Bash reads them), adds the tags `skqeedit profile` detects, limited to that importer's
tags. Updates the predictor config in place.

usage: bashpatch_fill_tags.py <config.json> <BashTags.csv of the profile run> [<BashTags.csv> ...]
"""
import csv
import json
import sys

IMPORTER_TAGS = {
    "Actors": "Actors.ACBS Actors.AIData Actors.RecordFlags Actors.Stats Actors.CombatStyle Actors.DeathItem Actors.Voice NPC.AIPackageOverrides NPC.AttackRace NPC.Class NPC.CrimeFaction NPC.DefaultOutfit NPC.Race",
    "Actors.AIPackages": "Actors.AIPackages Actors.AIPackagesForceAdd",
    "Actors.Factions": "Actors.Factions Actors.Factions.Add Actors.Factions.Change Actors.Factions.Remove",
    "Actors.Perks": "NPC.Perks.Add NPC.Perks.Change NPC.Perks.Remove",
    "Actors.Spells": "Actors.Spells Actors.SpellsForceAdd",
    "Cells": "C.Acoustic C.Climate C.Encounter C.ForceHideLand C.ImageSpace C.Light C.Location C.LockList C.MiscFlags C.Music C.Name C.Owner C.RecordFlags C.Regions C.SkyLighting C.Water",
    "EffectStats": "EffectStats", "EnchantmentStats": "EnchantmentStats", "Enchantments": "Enchantments", "Graphics": "Graphics",
    "Inventory": "Invent.Add Invent.Change Invent.Remove", "Keywords": "Keywords", "Names": "Names", "ObjectBounds": "ObjectBounds",
    "Outfits": "Outfits.Add Outfits.Remove", "Races": "R.Body-Size-F R.Body-Size-M R.Description R.Skills R.Stats R.Voice-F R.Voice-M",
    "Races.Spells": "R.AddSpells R.ChangeSpells", "Relations": "Relations.Add Relations.Change Relations.Remove", "Sounds": "Sound",
    "SpellStats": "SpellStats", "Text": "Text", "Stats": "Stats", "Destructible": "Destructible",
}
IMPORTER_TAGS = {k: set(v.split()) for k, v in IMPORTER_TAGS.items()}

cfgp = sys.argv[1]
cfg = json.load(open(cfgp, encoding="utf-8"))
detected = {}
for p in sys.argv[2:]:
    for row in csv.reader(open(p, encoding="utf-8", newline="")):
        if row and row[0] != "Plugin":
            detected[row[0].lower()] = [t.strip() for t in row[1].split(",") if t.strip()]
tags = {k.lower(): set(v) for k, v in cfg["tags"].items()}
filled = {}
for imp, v in cfg["importers"].items():
    for s in v["sources"]:
        have = tags.get(s.lower(), set()) & IMPORTER_TAGS[imp]
        if have:
            continue
        add = set(detected.get(s.lower(), [])) & IMPORTER_TAGS[imp]
        if imp == "Actors.Factions":  # version 315 has the single tag
            if add & {"Actors.Factions.Add", "Actors.Factions.Change", "Actors.Factions.Remove"}:
                add = {"Actors.Factions"}
        if add:
            tags.setdefault(s.lower(), set()).update(add)
            filled.setdefault(s, []).append((imp, sorted(add)))
        else:
            filled.setdefault(s, []).append((imp, "none detected"))
byname = {k.lower(): k for k in cfg["tags"]}
for k, v in tags.items():
    cfg["tags"][byname.get(k, k)] = sorted(v)
cfg["tagsFilledFromDetection"] = {k: v for k, v in filled.items()}
json.dump(cfg, open(cfgp, "w", encoding="utf-8"), indent=1)
n = sum(1 for v in filled.values() for x in v if x[1] != "none detected")
print("filled", n, "(plugin, importer) pairs for", len(filled), "plugins;", sum(1 for v in filled.values() for x in v if x[1] == "none detected"), "pairs with nothing detected")
