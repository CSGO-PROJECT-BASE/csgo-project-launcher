#!/usr/bin/env python3
"""Builds launcher/assets/pattern_tiers.tsv from the "Rare Skin Patterns and
Tiers" doc (exported as markdown). Run: make_pattern_tiers.py <doc.md> <out.tsv>
"""
import re
import sys

doc = open(sys.argv[1], encoding="utf-8").read()
rows = {}      # (skin, seed) -> (tier, label)
phase_rows = []
wear_rows = []
problems = []

KNIFE = {
    "M9 Bayonet": "M9 Bayonet", "Bayonet": "Bayonet", "Butterfly": "Butterfly Knife",
    "Flip": "Flip Knife", "Flip Knife": "Flip Knife", "Talon": "Talon Knife",
    "Stiletto": "Stiletto Knife", "Skeleton": "Skeleton Knife", "Huntsman": "Huntsman Knife",
    "Bowie": "Bowie Knife", "Falchion": "Falchion Knife", "Gut": "Gut Knife",
    "Gut Knife": "Gut Knife", "Navaja": "Navaja Knife", "Shadow Daggers": "Shadow Daggers",
    "Classic": "Classic Knife", "Survival": "Survival Knife", "Paracord": "Paracord Knife",
    "Nomad": "Nomad Knife", "Ursus": "Ursus Knife", "Kukri": "Kukri Knife", "Karambit": "Karambit",
}


def nums(text):
    return [int(n) for n in re.findall(r"\b(\d{1,4})\b", text) if 0 <= int(n) <= 1000]


def add(skin, tier, label, seeds):
    if not seeds:
        problems.append(f"no seeds: {skin} / {label}")
    for seed in seeds:
        key = (skin, seed)
        # The same number in two groups of one skin keeps its best tier.
        if key not in rows or tier < rows[key][0]:
            rows[key] = (tier, label)


def section(title, level=3):
    """Text of the section whose heading is exactly `title`."""
    marks = "#" * level
    m = re.search(rf"^{marks} {re.escape(title)}\s*$", doc, re.M)
    if not m:
        problems.append(f"missing section {title}")
        return ""
    rest = doc[m.end():]
    end = re.search(r"^#{2,%d} " % level, rest, re.M)
    return rest[: end.start()] if end else rest


def table(text):
    """Rows of the first pipe table(s) in text, header and rule lines dropped."""
    out = []
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith("|"):
            continue
        cells = [c.strip() for c in line.strip("|").split("|")]
        if all(re.fullmatch(r"-+", c) for c in cells if c):
            continue
        out.append(cells)
    return out


def tier_of(cell):
    m = re.match(r"Tier (\d)", cell)
    return int(m.group(1)) if m else None


# --- Case Hardened: simple Tier | numbers tables ---------------------------
for title, skin in [
    ("AK-47 Case Hardened", "AK-47 | Case Hardened"),
    ("Karambit Case Hardened", "Karambit | Case Hardened"),
    ("Five-SeveN Case Hardened", "Five-SeveN | Case Hardened"),
    ("MAC-10 Case Hardened", "MAC-10 | Case Hardened"),
    ("Hydra Gloves Case Hardened", "Hydra Gloves | Case Hardened"),
]:
    for cells in table(section(title))[1:]:
        t = tier_of(cells[0])
        if t:
            add(skin, t, "Blue gem", nums(cells[1]))
        elif cells[0].startswith("Gold gem"):
            # "219 (Tier 1), 473 (Tier 2), 784, 538": tiered where given.
            for part in cells[1].split(","):
                n = nums(part.split("(")[0])
                pt = tier_of(part.split("(")[1]) if "(" in part else 3
                add(skin, pt or 3, "Gold gem", n)

for title, skin in [
    ("Desert Eagle Heat Treated", "Desert Eagle | Heat Treated"),
    ("Five-SeveN Heat Treated", "Five-SeveN | Heat Treated"),
]:
    for cells in table(section(title))[1:]:
        t = tier_of(cells[0]) or 3   # untiered purple and gold gem groups count as Tier 3
        add(skin, t, cells[1], nums(cells[2]))

for cells in table(section("Every other Case Hardened knife"))[1:]:
    skin = KNIFE[cells[0]] + " | Case Hardened"
    for t in (1, 2, 3):
        add(skin, t, "Blue gem", nums(cells[t]))
    if "none" not in cells[4]:
        add(skin, 3, "Gold gem", nums(cells[4]))

# --- Doppler phases (any knife or gun with Doppler / Gamma Doppler) --------
phase_rows += [
    (1, "Gem", "Sapphire,Ruby,Black Pearl,Emerald"),
    (3, "Phase 2 or 4", "Phase 2,Phase 4"),
    (4, "Phase 1 or 3", "Phase 1,Phase 3"),
]

# --- Fades -------------------------------------------------------------------
for cells in table(section("Fade percentage"))[1:]:
    if cells[0] == "Skin" or len(cells) != 2:
        continue
    name = cells[0].replace(" Fade", "")
    skin = (KNIFE.get(name, name)) + " | Fade"
    add(skin, 2, "Full fade (100 percent)", nums(cells[1].replace("100 percent", "")))

fire_ice = table(section("Marble Fade: Fire and Ice"))[1:]
for knife in ("Karambit", "Bayonet", "Flip Knife", "Gut Knife"):
    for cells in fire_ice:
        t = tier_of(cells[0])
        label = "Fire and Ice " + cells[1] if "max" in cells[1] else "Fake Fire and Ice"
        add(knife + " | Marble Fade", t, label, nums(cells[2]))

# --- Crimson Web ---------------------------------------------------------------
cw = section("Crimson Web")
parts = cw.split("triple web")
for cells in table(parts[0])[1:]:
    add("Karambit | Crimson Web", tier_of(cells[0]), "Centred web", nums(cells[1]))
for cells in table(cw[cw.find("| Knife |"):])[1:]:
    add(KNIFE[cells[0]] + " | Crimson Web", 1, "Triple web", nums(cells[1]))

# --- Slaughter: "Diamond 997, 986. Heart 147" per tier cell ---------------------
for cells in table(section("Slaughter"))[1:]:
    skin = KNIFE[cells[0]] + " | Slaughter"
    for t in (1, 2, 3):
        cell = cells[t] if t < len(cells) else ""
        for chunk in [c.strip() for c in cell.split(".") if c.strip()]:
            label = re.sub(r"[\d,()]|best", "", chunk).strip()
            add(skin, t, label.capitalize(), nums(chunk))

# --- Gun skins with Version | Tier 1 | Tier 2 | Tier 3 tables -------------------
for title, skin in [
    ("AWP PAW", "AWP | PAW"),
    ("POP AWP", "AWP | POP AWP"),
    ("Desert Eagle Emerald Jormungandr", "Desert Eagle | Emerald Jörmungandr"),
    ("XM1014 XOXO", "XM1014 | XOXO"),
    ("Hand Wraps Overprint", "Hand Wraps | Overprint"),
]:
    for cells in table(section(title))[1:]:
        label = cells[0]
        filled = [t for t in (1, 2, 3) if t < len(cells) and nums(cells[t])]
        for t in filled:
            add(skin, t, label, nums(cells[t]))

# XOXO single-word graffiti line, untiered: Tier 3.
m = re.search(r"Single word graffiti, no tiers: (.*)", section("XM1014 XOXO"))
for chunk in m.group(1).split("."):
    chunk = chunk.strip()
    if chunk:
        add("XM1014 | XOXO", 3, chunk.split()[0] + " graffiti", nums(chunk))

# Sun in Leo: Tier 1 | "Also worth having" (Tier 2).
for cells in table(section("AWP Sun in Leo"))[1:]:
    add("AWP | Sun in Leo", 1, cells[0], nums(cells[1]))
    add("AWP | Sun in Leo", 2, cells[0], nums(cells[2]))

# Tier | Version | numbers tables.
for title, skin in [
    ("Glock-18 Moonrise", "Glock-18 | Moonrise"),
    ("AWP Electric Hive", "AWP | Electric Hive"),
    ("MP5-SD Lab Rats", "MP5-SD | Lab Rats"),
    ("Galil AR Phoenix Blacklight", "Galil AR | Phoenix Blacklight"),
    ("Galil AR Sandstorm and Tec-9 Sandstorm", "Galil AR | Sandstorm"),
    ("Specialist Gloves Crimson Kimono", "Specialist Gloves | Crimson Kimono"),
]:
    for cells in table(section(title))[1:]:
        t = tier_of(cells[0]) or 3
        label = re.sub(r"\s*\(.*\)", "", cells[1])
        add(skin, t, label, nums(cells[2]))

# Amberline: "All white, Tier 1" style rows.
for cells in table(section("MP7 Amberline"))[1:]:
    v = cells[0]
    t = 1 if "best" in v else (tier_of(v.split(", ")[-1]) or 3)
    add("MP7 | Amberline", t, v.split(",")[0], nums(cells[1]))

# Kami, both skins.
for cells in table(section("Galil AR Kami and Five-SeveN Kami"))[1:]:
    skin = cells[0].replace("Galil AR Kami", "Galil AR | Kami").replace("Five-SeveN Kami", "Five-SeveN | Kami")
    for t in (1, 2, 3):
        if t < len(cells):
            seeds = nums(re.sub(r"\(.*?\)", "", cells[t]))
            if seeds:
                add(skin, t, "Kami face", seeds)

# Fun one-offs: Tier 1 each.
ONEOFF = {
    "P2000 Granite Marbleized": "P2000 | Granite Marbleized",
    "P2000 Acid Etched": "P2000 | Acid Etched",
    "Five-SeveN Nightshade": "Five-SeveN | Nightshade",
    "UMP-45 Minotaur's Labyrinth": "UMP-45 | Minotaur's Labyrinth",
    "MAC-10 Last Dive": "MAC-10 | Last Dive",
    "Glock-18 Grinder": "Glock-18 | Grinder",
}
for cells in table(section("Fun one-offs"))[1:]:
    add(ONEOFF[cells[0]], 1, cells[2], nums(cells[1]))

# --- Wear based: Blackiimov --------------------------------------------------------
wear_rows += [
    ("AWP | Asiimov", 1, "Blackiimov", 0.98, 1.0),
    ("AWP | Asiimov", 2, "Blackiimov", 0.95, 0.98),
    ("AWP | Asiimov", 3, "Blackiimov", 0.90, 0.95),
    ("AWP | Asiimov", 4, "Pseudo Blackiimov", 0.85, 0.90),
]

# --- write ---------------------------------------------------------------------------
by_group = {}
for (skin, seed), (tier, label) in rows.items():
    by_group.setdefault((skin, tier, label), []).append(seed)

lines = [
    "# CS:GO Project pattern tiers: the T1 to T4 badge on inventory cards.",
    "# Built from the doc \"Rare Skin Patterns and Tiers\" (7 Nov 2026) by",
    "# tools/make_pattern_tiers.py. Every tier is for that one skin only: Tier 1 is",
    "# the best placement that skin can get. A skin listed here takes its badge",
    "# from this file only; skins not listed keep the old price based badge.",
    "#",
    "# TAB separated, one group per line:",
    "#   seed   <skin>  <tier>  <label>  <pattern numbers, comma separated>",
    "#   phase  *       <tier>  <label>  <Doppler phases, comma separated>",
    "#   wear   <skin>  <tier>  <label>  <lowest wear>-<highest wear, not included>",
    "# <skin> is the name with no star, StatTrak, Souvenir or wear, e.g. \"Karambit | Case Hardened\".",
    "# A pattern number in two groups of one skin keeps the better tier.",
]
for skin, tier, label in sorted(by_group, key=lambda k: (k[0], k[1], k[2])):
    seeds = sorted(by_group[(skin, tier, label)])
    lines.append("\t".join(["seed", skin, str(tier), label, ",".join(map(str, seeds))]))
for tier, label, phases in phase_rows:
    lines.append("\t".join(["phase", "*", str(tier), label, phases]))
for skin, tier, label, lo, hi in wear_rows:
    lines.append("\t".join(["wear", skin, str(tier), label, f"{lo:.2f}-{hi:.2f}"]))

open(sys.argv[2], "w", encoding="utf-8", newline="\r\n").write("\n".join(lines) + "\n")
skins = sorted({s for s, _ in rows})
print(f"skins={len(skins)} seeds={len(rows)} groups={len(by_group)}")
for s in skins:
    print("  ", s, sum(1 for k in rows if k[0] == s))
for p in problems:
    print("PROBLEM:", p)
