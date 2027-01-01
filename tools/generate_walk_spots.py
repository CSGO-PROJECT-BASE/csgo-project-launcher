#!/usr/bin/env python3
"""Make the places bots come up in Walking Deathmatch (20 Dec 2026).

Where players really stood, from two sources:
  - our own players' match recordings: every place a real player stood still for
    0.75 seconds or more with a gun in hand once the round was going, and every
    place one died. The 2D replay of each recording is read; make those first:
        cs-clip.exe replay "<recording>.dem" > "<folder>/<recording>.json"
  - the Paris Major matches in "pro demos/results": where kills were made from
    and where the victims stood. They fill up maps we have few recordings of.

Each visit counts once per player and round, so one player sitting still all
round does not make a place popular. Visits are grouped into places 110 units
or more apart. Heights come from the map's nav file; a place with two floors
above each other is only used when the recording says which floor it was.

    python tools/generate_walk_spots.py <replay folder> "C:/CSGO Project/csgo"

Writes assets/game_routine/cs_walk_<map>.nut for every map that has a
cs_map_<map>.nut, empty when there are too few places (the mode then uses the
spots in the map file). Run tools/generate_game_routine_files.py afterwards.
"""
import collections
import glob
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import generate_warmup_maps as maps  # noqa: E402
import nav_reader  # noqa: E402
import generate_clip_boxes as clips  # noqa: E402

GAP = 110.0          # places are at least this far apart
MOST = 260           # places kept per map
FEWEST = 40          # a map with fewer is left to the map file's own spots
EARLY = 6            # seconds of each round left out: everybody is at spawn
NAV_CROUCH, NAV_JUMP, NAV_NO_HOSTAGES = 0x1, 0x2, 0x800
NOT_HELD = ('knife', 'bayonet', 'grenade', 'flash', 'smoke', 'molotov', 'incendiary', 'decoy', 'c4', 'zeus', '')


def holding_gun(name):
    low = str(name).lower()
    return bool(low) and not any(w and w in low for w in NOT_HELD)


def own_visits(folder):
    """map -> [(x, y, z or None, yaw or None, match, round, player, side)]"""
    out = collections.defaultdict(list)
    files = collections.Counter()
    for path in sorted(glob.glob(os.path.join(folder, '*.json'))):
        try:
            replay = json.load(open(path, encoding='utf-8'))
        except ValueError:
            continue
        rounds = replay.get('rounds') or []
        if not rounds:
            continue
        name = str(replay.get('map', '')).split('/')[-1].lower()
        rate = replay.get('perSecond') or 4
        files[name] += 1
        for rnd in rounds:
            for p in rnd.get('players') or []:
                # Bots have no Steam ID of their own.
                if not str(p.get('id', '')).startswith('7656119'):
                    continue
                side = 't' if str(p.get('side', '')).upper() == 'T' else 'ct'
                xs, ys, zs, yaws = [], [], [], p.get('yaw') or []
                for src, dst in ((p['x'], xs), (p['y'], ys), (p.get('z') or [], zs)):
                    total = 0
                    for step in src:
                        total += step
                        dst.append(total)
                first = p.get('first', 0)
                hp = p.get('hp') or []
                died = next((f for f, v in hp if v <= 0), None)
                weapons = p.get('weapon') or []

                def gun_at(frame):
                    held = ''
                    for f, w in weapons:
                        if f > frame:
                            break
                        held = w
                    return holding_gun(held)

                # The replay keeps going to the end of the round; the dead do not count.
                end = len(xs) if died is None else min(len(xs), died - first)
                who = (path, rnd.get('n'), p['id'])

                def visit(i):
                    out[name].append((xs[i], ys[i], zs[i] if i < len(zs) else None,
                                      yaws[i] * 3 if i < len(yaws) else None, who, side))

                i = max(0, EARLY * rate - first)
                need = max(2, int(round(0.75 * rate)))
                while i + need < end:
                    j = i
                    while j + 1 < end and math.hypot(xs[j + 1] - xs[i], ys[j + 1] - ys[i]) < 14:
                        j += 1
                    if j - i >= need and gun_at(first + i):
                        visit((i + j) // 2)
                    i = j + 1
                if died is not None and 0 < end < len(xs) + 1 and died - first > EARLY * rate:
                    visit(end - 1)
    return out, files


def pro_visits(name):
    out = []
    for n, k in enumerate(maps.kills_for(name)):
        to = math.degrees(math.atan2(k['v'][1] - k['k'][1], k['v'][0] - k['k'][0]))
        other = 'ct' if k['side'] == 't' else 't'
        out.append((k['k'][0], k['k'][1], k['k'][2], to, ('pro', n, 'k'), k['side']))
        out.append((k['v'][0], k['v'][1], k['v'][2], to + 180.0, ('pro', n, 'v'), other))
    return out


class Floor:
    """The height of the walkable floor under a point, from the nav file."""

    def __init__(self, areas):
        self.cells = collections.defaultdict(list)
        for a in areas:
            if a['flags'] & (NAV_CROUCH | NAV_JUMP):
                continue  # nobody is put under a low ceiling or on a jump
            x0, x1 = sorted((a['nw'][0], a['se'][0]))
            y0, y1 = sorted((a['nw'][1], a['se'][1]))
            for cx in range(int(x0 // 200), int(x1 // 200) + 1):
                for cy in range(int(y0 // 200), int(y1 // 200) + 1):
                    self.cells[cx, cy].append((x0, x1, y0, y1, a))

    def at(self, x, y):
        found = []
        for x0, x1, y0, y1, a in self.cells.get((int(x // 200), int(y // 200)), ()):
            if x0 <= x <= x1 and y0 <= y <= y1:
                u = (x - x0) / (x1 - x0) if x1 > x0 else 0.0
                v = (y - y0) / (y1 - y0) if y1 > y0 else 0.0
                top = a['nw'][2] + (a['neZ'] - a['nw'][2]) * u
                low = a['swZ'] + (a['se'][2] - a['swZ']) * u
                found.append((top + (low - top) * v, a['place']))
        return found

    def height(self, x, y, z):
        """(z, place) or None when it is off the walkable floor or could be either of two floors."""
        found = self.at(x, y)
        if not found:
            return None
        if z is not None:
            best = min(found, key=lambda f: abs(f[0] - z))
            return best if abs(best[0] - z) < 60 else None
        if max(f[0] for f in found) - min(f[0] for f in found) > 40:
            return None
        return found[0]


def facing(yaws):
    """The way most of them looked."""
    best, most = None, 0
    for y in yaws:
        near = [w for w in yaws if abs((w - y + 180) % 360 - 180) < 35]
        if len(near) > most:
            most, best = len(near), near
    if not best:
        return 0
    s = sum(math.sin(math.radians(w)) for w in best)
    c = sum(math.cos(math.radians(w)) for w in best)
    return int(round(math.degrees(math.atan2(s, c)))) % 360


def places_for(visits, floor, pro):
    """[(x, y, z, yaw, weight, from own recordings)] most used first."""
    cells = collections.defaultdict(list)
    for v in visits:
        h = floor.height(v[0], v[1], v[2])
        if h is None:
            continue
        cells[int(v[0] // 32), int(v[1] // 32), int(h[0] // 72)].append((v, h[0]))
    # The most visited bit of floor first; everything within 80 units joins it.
    score = {}
    for cell, items in cells.items():
        score[cell] = len({i[0][4] for i in items})
    taken, out = set(), []
    for cell in sorted(score, key=lambda c: (-score[c], c)):
        if cell in taken:
            continue
        x = sum(i[0][0] for i in cells[cell]) / len(cells[cell])
        y = sum(i[0][1] for i in cells[cell]) / len(cells[cell])
        z = cells[cell][0][1]
        group = []
        for dx in range(-3, 4):
            for dy in range(-3, 4):
                for dz in (-1, 0, 1):
                    c = (cell[0] + dx, cell[1] + dy, cell[2] + dz)
                    if c in taken or c not in cells:
                        continue
                    for item in cells[c]:
                        if math.hypot(item[0][0] - x, item[0][1] - y) < 80 and abs(item[1] - z) < 60:
                            group.append((c, item))
        for c, _ in group:
            taken.add(c)
        # The real place nearest the middle, never a made-up one in between.
        v, hz = min((i for _, i in group), key=lambda i: math.hypot(i[0][0] - x, i[0][1] - y))
        weight = len({i[0][4] for _, i in group})
        yaws = [i[0][3] for _, i in group if i[0][3] is not None]
        # Which side used it (20 Dec 2026): 0 only Ts, 9 only CTs. The hold
        # modes put you on a place your side really plays.
        sides = {}
        for _, i in group:
            sides[i[0][4]] = i[0][5]
        ct = int(round(9.0 * sum(1 for x in sides.values() if x == 'ct') / max(1, len(sides))))
        out.append((v[0], v[1], hz, facing(yaws), weight, not pro, ct))
    return out


# Works out where people really walk, from recordings.
def main():
    folder = sys.argv[1]
    csgo = sys.argv[2] if len(sys.argv) > 2 else 'C:/CSGO Project/csgo'
    own, files = own_visits(folder)
    for path in sorted(glob.glob(os.path.join(maps.OUTPUT, 'cs_map_*.nut'))):
        name = os.path.basename(path)[7:-4]
        _, _, areas, _, _, _ = nav_reader.parse(os.path.join(csgo, 'maps', name + '.nav'))
        floor = Floor(areas)
        mine = sorted(places_for(own.get(name, []), floor, False), key=lambda p: -p[4])
        # One visit can be anybody lost; two different ones is a place people use.
        mine = [p for p in mine if p[4] >= 2]
        pros = sorted(places_for(pro_visits(name), floor, True), key=lambda p: -p[4])
        keep = []
        for p in mine + pros:
            if len(keep) >= MOST:
                break
            if all(math.hypot(p[0] - k[0], p[1] - k[1]) >= GAP or abs(p[2] - k[2]) > 80 for k in keep):
                keep.append(p)
        ours = sum(1 for p in keep if p[5])
        target = os.path.join(maps.OUTPUT, 'cs_walk_%s.nut' % name)
        note = '%-14s recordings %3d  visits %5d  places: ours %3d, Major %3d' % (
            name, files.get(name, 0), len(own.get(name, [])), ours, len(keep) - ours)
        if len(keep) < FEWEST:
            print(note + '  too few, left empty')
            keep = []
        else:
            print(note)
        # Popular places come up more often, but never all the time.
        rows = ['[%d,%d,%d,%d,%d,%d]' % (round(p[0]), round(p[1]), round(p[2]), p[3], min(9, 1 + int(math.sqrt(p[4]))), p[6])
                for p in keep]
        made = '%d places from %d of our own recordings, %d from the Paris Major.' % (ours, files.get(name, 0), len(keep) - ours)
        if not keep:
            made = 'not enough recordings of this map yet, so the mode uses the map file.'
        lines = ['// Made by tools/generate_walk_spots.py: ' + made,
                 '// Do not edit by hand. x, y, z, the way people looked, how often it is used (1 to 9),',
                 '// which side used it (0 only Ts, 9 only CTs).',
                 '::WU_WALK[ "%s" ] <- [' % name]
        for i in range(0, len(rows), 8):
            lines.append('\t' + ','.join(rows[i:i + 8]) + (',' if i + 8 < len(rows) else ''))
        lines.append('];')
        with open(target, 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(lines) + '\n' + clips.clip_block(name, csgo)[0])


if __name__ == '__main__':
    main()
