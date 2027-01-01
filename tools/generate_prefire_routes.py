#!/usr/bin/env python3
"""the owner's own prefire routes (22 Dec 2026).

  1. Save his file as assets/game_routine/prefire_spots/<map>.json (data only,
     exactly as the picker made it).
  2. Optional: assets/game_routine/prefire_spots/<map>.changes.json for our own
     changes, kept apart from his file:
       { "names": { "Route 1": "Long to A" },
         "moves": { "Route 1 spot 3": { "x": 1, "y": 2, "why": "inside the wall" } },
         "leaveOut": { "Route 1 spot 5": "inside the map, no place near it is seen" } }
     A spot left out stays in his file and is listed every time this runs.
     A route with no name here gets one from the places it goes through.
  3. python tools/generate_prefire_routes.py "C:/CSGO Project/csgo"
     It says what is wrong with each file, and writes cs_prefire_<map>.nut
     next to cs_map_<map>.nut. Nothing is written for a map with a problem.
     --check-only says what is wrong and writes nothing.
  4. The sight check in the stand-in rig (tools/warmup_rig/prefire_check.nut,
     see the READ ME there): every enemy spot has room to stand and is seen
     from somewhere along its route. Moves it suggests go in the changes file.
  5. python tools/generate_game_routine_files.py

The marks were made with a finger on the radar picture, so each point is put on
the walkable floor of the nav file (the floor list): the area under the mark
whose floor height is closest to the height the picker guessed. A mark off the
floor is moved to the nearest floor, and anything moved more than a little is
listed.

The game adds each cs_prefire file to the end of its map's data (the
cs_map file), as ::WU_MAPS[map].prefire. Prefires plays these routes first.
"""
import glob
import json
import math
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nav_reader  # noqa: E402
from generate_warmup_maps import astar, centre, fmt, portal, readable, thin  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPOTS = os.path.join(ROOT, 'assets', 'game_routine', 'prefire_spots')
OUTPUT = os.path.join(ROOT, 'assets', 'game_routine')
FORMAT = 'CS:GO Project prefire spots'
# A route has at most this many enemies (the most bots a drill adds).
MOST_SPOTS = 10
# Moved further than this to reach the floor, and the mark is listed.
SMALL_MOVE = 48.0
# Further than this from any floor: off the map.
OFF_MAP = 200.0
# Floor height this far from the picker's guess: maybe the wrong floor.
OTHER_FLOOR = 90.0
# Kept inside an area's edge, so a point is not on the lip of a wall.
EDGE = 12.0

# Player words for the nav file's place names, where they differ.
WORDS = {
    'de_dust2': {'OutsideLong': 'Outside Long', 'LongDoors': 'Long Doors', 'LongA': 'Long', 'ARamp': 'A Ramp',
                 'BombsiteA': 'A', 'BombsiteB': 'B', 'UpperTunnel': 'Upper Tunnel', 'LowerTunnel': 'Lower Tunnel',
                 'OutsideTunnel': 'Outside Tunnel', 'TopofMid': 'Top Mid', 'Middle': 'Mid', 'MidDoors': 'Mid Doors',
                 'Catwalk': 'Short', 'ShortStairs': 'Short', 'ExtendedA': 'Short', 'BDoors': 'B Doors',
                 'TSpawn': 'T Spawn', 'CTSpawn': 'CT Spawn', 'TunnelStairs': 'Tunnel Stairs'},
    'de_ancient': {'BombsiteA': 'A', 'BombsiteB': 'B', 'MainHall': 'A Main', 'Middle': 'Mid', 'TopofMid': 'Top Mid',
                   'TSpawn': 'T Spawn', 'CTSpawn': 'CT Spawn', 'Ramp': 'B Ramp', 'TSideLower': 'T Side Lower',
                   'TSideUpper': 'T Side Upper', 'SideEntrance': 'Side Entrance', 'SideHall': 'Side Hall',
                   'BackHall': 'Back Hall'},
}


def z_at(a, x, y):
    """The floor height of a nav area at x, y (its four corners)."""
    x0, y0, x1, y1 = a['nw'][0], a['nw'][1], a['se'][0], a['se'][1]
    u = min(1.0, max(0.0, (x - x0) / (x1 - x0))) if x1 != x0 else 0.0
    v = min(1.0, max(0.0, (y - y0) / (y1 - y0))) if y1 != y0 else 0.0
    top = a['nw'][2] + (a['neZ'] - a['nw'][2]) * u
    bottom = a['swZ'] + (a['se'][2] - a['swZ']) * u
    return top + (bottom - top) * v


def box(a):
    x0, x1 = sorted((a['nw'][0], a['se'][0]))
    y0, y1 = sorted((a['nw'][1], a['se'][1]))
    return x0, y0, x1, y1


def settle(areas, x, y, z):
    """Put a mark on the floor: (point, area, how far it moved flat, height change)."""
    best = None
    for a in areas:
        x0, y0, x1, y1 = box(a)
        e = min(EDGE, (x1 - x0) / 2, (y1 - y0) / 2)
        px = min(max(x, x0 + e), x1 - e)
        py = min(max(y, y0 + e), y1 - e)
        fz = z_at(a, px, py)
        off = math.hypot(px - x, py - y)
        # Close on the flat first, then the floor height nearest the guess.
        score = off + abs(fz - z) * 0.5
        if best is None or score < best[0]:
            best = (score, (px, py, fz), a, off, fz - z)
    return best[1], best[2], best[3], best[4]


def place(places, a):
    return places[a['place'] - 1] if 0 < a['place'] <= len(places) else ''


def word(mapname, name):
    return WORDS.get(mapname, {}).get(name) or readable(name)


def auto_name(mapname, places, by_id, path):
    """'Long to A' from the first and last places a route goes through."""
    seen = []
    for aid in path:
        n = place(places, by_id[aid])
        if n and (not seen or seen[-1] != n):
            seen.append(n)
    if not seen:
        return ''
    words = []
    for n in seen:
        w = word(mapname, n)
        if not words or words[-1] != w:
            words.append(w)
    if len(words) == 1:
        return words[0]
    return '%s to %s' % (words[0], words[-1])


def number(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)


def check_point(p, what, problems):
    if not isinstance(p, dict):
        problems.append('%s is not a point' % what)
        return False
    for k in ('x', 'y'):
        if not number(p.get(k)):
            problems.append('%s has no %s' % (what, k))
            return False
    if p.get('z') is not None and not number(p.get('z')):
        problems.append('%s has a height that is not a number' % what)
        return False
    return True


def read_file(path):
    """The spot file and our changes file, with every problem found."""
    problems = []
    try:
        with open(path, encoding='utf-8') as f:
            data = json.load(f)
    except (OSError, ValueError) as e:
        return None, {}, ['cannot be read: %s' % e]
    if not isinstance(data, dict) or data.get('format') != FORMAT:
        return None, {}, ['is not a prefire spots file from the spot picker']
    mapname = data.get('map')
    if not isinstance(mapname, str) or not re.fullmatch(r'[a-z0-9_]{3,40}', mapname or ''):
        problems.append('has no map name')
    stem = os.path.basename(path)[:-len('.json')]
    if isinstance(mapname, str) and stem != mapname:
        problems.append('is named %s.json but holds %s: name it %s.json' % (stem, mapname, mapname))
    routes = data.get('routes')
    if not isinstance(routes, list) or not routes:
        problems.append('has no routes')
        routes = []
    names = set()
    for i, r in enumerate(routes):
        label = 'route %d' % (i + 1)
        if not isinstance(r, dict):
            problems.append('%s is not a route' % label)
            continue
        name = r.get('name')
        if not isinstance(name, str) or not name.strip():
            problems.append('%s has no name' % label)
        elif name in names:
            problems.append('two routes are called %s' % name)
        else:
            names.add(name)
            label = name
        if r.get('side') not in ('t', 'ct'):
            problems.append('%s has no side (t or ct)' % label)
        for kind, one in (('starts', 'start'), ('finishes', 'finish')):
            pts = r.get(kind)
            if not isinstance(pts, list) or not pts:
                problems.append('%s has no %s' % (label, one))
            else:
                if len(pts) > 1:
                    problems.append('%s has %d %ss: mark one' % (label, len(pts), one))
                check_point(pts[0], '%s %s' % (label, one), problems)
        spots = r.get('spots')
        if not isinstance(spots, list) or not spots:
            problems.append('%s has no enemy spots' % label)
        else:
            if len(spots) > MOST_SPOTS:
                problems.append('%s has %d enemy spots, the most is %d' % (label, len(spots), MOST_SPOTS))
            for j, p in enumerate(spots):
                check_point(p, '%s spot %d' % (label, j + 1), problems)
    changes = {}
    side_path = path[:-len('.json')] + '.changes.json'
    if os.path.exists(side_path):
        try:
            with open(side_path, encoding='utf-8') as f:
                changes = json.load(f)
        except (OSError, ValueError) as e:
            problems.append('its changes file cannot be read: %s' % e)
            changes = {}
        for key in (changes.get('names') or {}):
            if key not in names:
                problems.append('its changes file names %s, which is not a route' % key)
        for key, mv in (changes.get('moves') or {}).items():
            m = re.fullmatch(r'(.+) (start|finish|spot (\d+))', key)
            if not m or m.group(1) not in names:
                problems.append('its changes file moves "%s", which is not a mark' % key)
            elif not isinstance(mv, dict) or not number(mv.get('x')) or not number(mv.get('y')) \
                    or not isinstance(mv.get('why'), str) or not mv.get('why').strip():
                problems.append('its changes file move for "%s" needs x, y and why' % key)
        for key, why in (changes.get('leaveOut') or {}).items():
            m = re.fullmatch(r'(.+) spot (\d+)', key)
            if not m or m.group(1) not in names:
                problems.append('its changes file leaves out "%s", which is not a spot' % key)
            elif not isinstance(why, str) or not why.strip():
                problems.append('its changes file leaves out "%s" without saying why' % key)
    return data, changes, problems


def build_map(csgo, path):
    """(lines of the .nut, notes, problems) for one spot file."""
    data, changes, problems = read_file(path)
    if data is None or problems:
        return None, [], problems
    mapname = data['map']
    navpath = os.path.join(csgo, 'maps', mapname + '.nav')
    if not os.path.exists(navpath):
        return None, [], ['the game has no nav file for %s' % mapname]
    if not os.path.exists(os.path.join(OUTPUT, 'cs_map_%s.nut' % mapname)):
        return None, [], ['the warm-ups have no map file for %s (cs_map_%s.nut)' % (mapname, mapname)]
    _, places, areas, _, _, _ = nav_reader.parse(navpath)
    by_id = {a['id']: a for a in areas}
    names = changes.get('names') or {}
    moves = changes.get('moves') or {}
    leave = changes.get('leaveOut') or {}
    notes = []
    out = []
    for r in data['routes']:
        rname = r['name']

        # Marks a place as checked on the real map.
        def mark(p, key):
            x, y = p['x'], p['y']
            z = p['z'] if p.get('z') is not None else None
            mv = moves.get('%s %s' % (rname, key))
            if mv:
                x, y = mv['x'], mv['y']
                if number(mv.get('z')):
                    z = mv['z']
                notes.append('%s %s moved by us: %s' % (rname, key, mv['why']))
            guess = z if z is not None else 0.0
            pt, area, off, dz = settle(areas, x, y, guess)
            if mv and number(mv.get('z')):
                # Our move was checked on the real map (the rig): used exactly.
                return (x, y, z), area
            if off > OFF_MAP:
                problems.append('%s %s is off the map (%.0f units from any floor)' % (rname, key, off))
            elif off > SMALL_MOVE:
                notes.append('%s %s was %.0f units off the floor: put on the nearest floor (%s)'
                             % (rname, key, off, readable(place(places, area)) or 'no place name'))
            if z is not None and abs(dz) > OTHER_FLOOR:
                notes.append('%s %s: the floor there is %.0f units %s the guessed height, check the floor'
                             % (rname, key, abs(dz), 'above' if dz > 0 else 'below'))
            return pt, area

        start, sa = mark(r['starts'][0], 'start')
        finish, fa = mark(r['finishes'][0], 'finish')
        spots = []
        for j, p in enumerate(r['spots']):
            key = 'spot %d' % (j + 1)
            if '%s %s' % (rname, key) in leave:
                notes.append('%s %s LEFT OUT by us: %s' % (rname, key, leave['%s %s' % (rname, key)]))
                continue
            spots.append(mark(p, key)[0])
        if not spots:
            problems.append('%s has no spots left' % rname)
            continue
        way = astar(areas, by_id, sa['id'], fa['id'])
        if not way:
            problems.append('%s: no walkable way from the start to the finish' % rname)
            continue
        pts = [start]
        for i in range(1, len(way)):
            pts.append(portal(by_id[way[i - 1]], by_id[way[i]]))
        pts.append(finish)
        pts = thin(pts, 110.0)
        pts[-1] = finish
        name = names.get(rname)
        if not name:
            name = rname
            if re.fullmatch(r'Route \d+', rname):
                name = auto_name(mapname, places, by_id, way) or rname
        fplace = place(places, fa)
        site = fplace[-1] if fplace in ('BombsiteA', 'BombsiteB') else ''
        out.append({'name': name, 'side': r['side'], 'site': site, 'pts': pts, 'bots': spots, 'from': rname})
    taken = {}
    for o in out:
        taken[o['name']] = taken.get(o['name'], 0) + 1
    for n, c in taken.items():
        if c > 1:
            problems.append('%d routes would be called "%s": give them names in the changes file' % (c, n))
    if problems:
        return None, notes, problems
    lines = ['// Made by tools/generate_prefire_routes.py from prefire_spots/%s.json' % mapname,
             '// (the owner\'s own prefire routes, version %s saved %s). Do not edit by hand.'
             % (data.get('version', '?'), data.get('saved', '?')),
             '// Added to the end of cs_map_%s.nut: Prefires plays these first.' % mapname,
             '::WU_MAPS[ "%s" ].prefire <- [' % mapname]
    for o in out:
        lines.append('\t{ name = "%s", side = "%s", site = "%s", own = "%s", pts = [ %s ], bots = [ %s ] },' % (
            o['name'], o['side'], o['site'], o['from'], ','.join(fmt(p) for p in o['pts']),
            ','.join(fmt(p) for p in o['bots'])))
    lines.append('];')
    for o in out:
        notes.insert(0, '%s -> "%s" (%s side%s, %d spots, %d points)'
                     % (o['from'], o['name'], o['side'].upper(), ', site ' + o['site'] if o['site'] else '',
                        len(o['bots']), len(o['pts'])))
    return lines, notes, []


# Makes the prefire routes from the map files and the places people hold.
def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    only_check = '--check-only' in sys.argv[1:]
    csgo = args[0] if args else 'C:/CSGO Project/csgo'
    files = sorted(p for p in glob.glob(os.path.join(SPOTS, '*.json')) if not p.endswith('.changes.json'))
    if not files:
        print('no spot files in %s' % SPOTS)
        return 1
    bad = 0
    for path in files:
        lines, notes, problems = build_map(csgo, path)
        print('== %s' % os.path.basename(path))
        for n in notes:
            print('   ' + n)
        if problems:
            bad += 1
            for p in problems:
                print('   PROBLEM: ' + p)
            print('   nothing written for this map')
            continue
        if only_check:
            print('   fine (nothing written: --check-only)')
            continue
        mapname = os.path.basename(path)[:-len('.json')]
        target = os.path.join(OUTPUT, 'cs_prefire_%s.nut' % mapname)
        with open(target, 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(lines) + '\n')
        print('   wrote %s' % os.path.relpath(target, ROOT))
    # A cs_prefire file whose spot file has gone is stale.
    for target in glob.glob(os.path.join(OUTPUT, 'cs_prefire_*.nut')):
        mapname = os.path.basename(target)[len('cs_prefire_'):-len('.nut')]
        if not os.path.exists(os.path.join(SPOTS, mapname + '.json')):
            print('PROBLEM: %s has no spot file any more: delete it or put the spot file back'
                  % os.path.basename(target))
            bad += 1
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
