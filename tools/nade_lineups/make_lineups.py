#!/usr/bin/env python3
"""Make the NADR warm-up mode's ready-made grenade lineups (30 Nov 2026).

Reads the pro grenade throws that nade_throws.js pulled out of the Paris Major
recordings (pro demos/results/nade_throws.jsonl) and, since 30 Nov 2026, the
other Majors downloaded from HLTV (pro demos/results/hltv_nade_throws.jsonl,
made by hltv_step.js), and keeps the throws pros
used again and again: the same grenade, from the same spot, thrown the same
way, landing in the same place. Each becomes one lineup in
assets/game_routine/cs_nades_<map>.nut: where to stand, where to look, how to
throw (standing, crouching, a jump throw, or on the move: walking, running or
a running jump throw; left click, both buttons or right click) and where it
lands. A throw on the move also keeps where the run starts and which keys it
was, so the game can show where to start and where to let go.

Left out:
  - throws that hit anything on the way up (a ceiling or the sky). The game
    has no sky for grenades to bounce off, so those would not work;
  - throws on the move where the player never stood still first (thrown in
    the middle of a fight), because there is no start to copy;
  - grenades that land close to where they were thrown from.

Also left out: a lineup whose standing spot is not on our own version of the
map (checked against the map's nav file), in case a map changed since the
recording.

    python make_lineups.py "<csgo folder>" "<throws.jsonl>" ["<more throws.jsonl>" ...]
"""
import json
import math
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import nav_reader  # noqa: E402

OUTPUT = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'assets', 'game_routine')

KEEP_HOW = {'stand', 'crouch', 'jump', 'walk', 'run', 'runjump'}
MOVING = {'walk', 'run', 'runjump'}
LAND_CLOSE = {'smoke': 110, 'fire': 120, 'flash': 200, 'he': 150}
MOST = {'smoke': 80, 'fire': 45, 'flash': 50, 'he': 20}
WORDS = {'smoke': 'Smoke', 'fire': 'Molotov', 'flash': 'Flash', 'he': 'HE'}


def flat(a, b):
    return math.hypot(a[0] - b[0], a[1] - b[1])


def angle_gap(a, b):
    return abs((a - b + 540) % 360 - 180)


def hit_above(path):
    """True when the path turns from going up to coming down in one step while
    still going the same way across: it hit a ceiling or the sky."""
    for i in range(1, len(path) - 1):
        a, b, c = path[i - 1], path[i], path[i + 1]
        up = b[2] - a[2]
        down = c[2] - b[2]
        if up > 0.8 and down < -0.3:
            across = (b[0] - a[0]) * (c[0] - b[0]) + (b[1] - a[1]) * (c[1] - b[1])
            if across > 0:
                return True
    return False


def nice_place(name):
    if not name:
        return ''
    name = re.sub(r'of(?=[A-Z])', ' of ', name)
    name = re.sub(r'(?<=[a-z])(?=[A-Z0-9])', ' ', name)
    name = re.sub(r'(?<=[A-Z])(?=[A-Z][a-z])', ' ', name)
    return name.strip()


# Which places of a map can be stood on.
class Places:
    def __init__(self, navpath):
        _, self.names, self.areas, _, _, _ = nav_reader.parse(navpath)

    def walkable(self, p, up=40):
        """True when p is on (or, for a jump throw, just above) a nav area."""
        for a in self.areas:
            x0, x1 = sorted((a['nw'][0], a['se'][0]))
            y0, y1 = sorted((a['nw'][1], a['se'][1]))
            if x0 - 16 <= p[0] <= x1 + 16 and y0 - 16 <= p[1] <= y1 + 16:
                z = (a['nw'][2] + a['se'][2]) / 2
                if -40 <= p[2] - z <= up:
                    return True
        return False

    def at(self, p):
        best, best_d = '', 1e9
        for a in self.areas:
            if not a['place']:
                continue
            x0, x1 = sorted((a['nw'][0], a['se'][0]))
            y0, y1 = sorted((a['nw'][1], a['se'][1]))
            dx = max(x0 - p[0], 0, p[0] - x1)
            dy = max(y0 - p[1], 0, p[1] - y1)
            z = (a['nw'][2] + a['se'][2]) / 2
            d = math.hypot(dx, dy) + abs(z - p[2]) * 0.5
            if d < best_d:
                best, best_d = self.names[a['place'] - 1], d
        return nice_place(best) if best_d < 300 else ''


def view(t):
    """The angles to copy: from how the grenade left the hand when that agrees
    with the recording's (rougher) eye angles, otherwise the eye angles."""
    if 'yawV' in t and angle_gap(t['yaw'], t['yawV']) < 0.8 and abs(t['pitch'] - t['pitchV']) < 0.8:
        return t['pitchV'], t['yawV']
    return t['pitch'], t['yaw']


def keys_for(vx, vy, yaw):
    """Which keys a move was: the way the player moved against the way they looked."""
    move = math.degrees(math.atan2(vy, vx))
    off = ((move - yaw + 540) % 360) - 180  # + is to the left
    a = abs(off)
    if a < 25:
        return 'W'
    if a < 65:
        return 'W+A' if off > 0 else 'W+D'
    if a < 115:
        return 'A' if off > 0 else 'D'
    if a < 155:
        return 'S+A' if off > 0 else 'S+D'
    return 'S'


def same(a, b):
    if (a['type'] != b['type'] or a['side'] != b['side'] or a['how'] != b['how'] or a['click'] != b['click']
            or flat(a['land'], b['land']) >= 120 or angle_gap(view(a)[1], view(b)[1]) >= 2.0
            or abs(view(a)[0] - view(b)[0]) >= 2.0):
        return False
    if a['how'] in MOVING:
        # On the move: the same start, about the same place to let go, the same keys.
        return (a.get('keys') == b.get('keys') and flat(a['run']['start'], b['run']['start']) < 40
                and flat(a['feet'], b['feet']) < 64 and abs(a['feet'][2] - b['feet'][2]) < 40)
    return flat(a['feet'], b['feet']) < 24 and abs(a['feet'][2] - b['feet'][2]) < 24


def build(mapname, throws, places):
    # Throws are only compared with others standing within a step or two, by
    # sorting them into squares of the map first.
    groups, squares = [], {}
    for t in throws:
        where = t['run']['start'] if t['how'] in MOVING else t['feet']
        gx, gy = int(where[0] // 64), int(where[1] // 64)
        home = None
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for g in squares.get((t['type'], gx + dx, gy + dy), []):
                    if same(g[0], t):
                        home = g
                        break
                if home:
                    break
            if home:
                break
        if home:
            home.append(t)
        else:
            groups.append([t])
            squares.setdefault((t['type'], gx, gy), []).append(groups[-1])
    lineups = []
    for g in groups:
        demos = {t['demo'] for t in g}
        if len(g) < 2:
            continue
        # The throw nearest the middle of the group stands for it.
        mx = sum(t['feet'][0] for t in g) / len(g)
        my = sum(t['feet'][1] for t in g) / len(g)
        lx = sum(t['land'][0] for t in g) / len(g)
        ly = sum(t['land'][1] for t in g) / len(g)
        best = min(g, key=lambda t: math.hypot(t['feet'][0] - mx, t['feet'][1] - my) + 0.2 * math.hypot(t['land'][0] - lx, t['land'][1] - ly))
        if not places.walkable(best['feet'], 120 if best['air'] else 40):
            continue
        if best['how'] in MOVING and not places.walkable(best['run']['start'], 40):
            continue
        pitch, yaw = view(best)
        to = places.at(best['land'])
        frm = places.at(best['feet'])
        name = WORDS[best['type']] + (' ' + to if to else '') + (' from ' + frm if frm and frm != to else '')
        l = {'type': best['type'], 'side': best['side'], 'name': name, 'stand': best['feet'],
             'pitch': round(pitch, 2), 'yaw': round(yaw, 2), 'how': best['how'],
             'click': best['click'], 'land': best['land'], 'n': len(g), 'matches': len(demos)}
        # A jump throw with a key held (1 Dec 2026). Pros often press W (or a
        # strafe key) and jump throw from standing still. They hardly move, so
        # it was listed as a plain jump throw, but the little speed they have
        # is passed on to the grenade and changes where it lands: thrown
        # without the key it falls short. These keep the key and the speed,
        # and the spot is where the player stood before pressing it.
        if best['how'] == 'jump' and math.hypot(best['vel'][0], best['vel'][1]) > 12:
            l['keys'] = keys_for(best['vel'][0], best['vel'][1], yaw)
            l['push'] = [round(best['vel'][0], 1), round(best['vel'][1], 1)]
            run = best.get('run')
            if run and run.get('still') and run['dist'] < 30:
                l['stand'] = [run['start'][0], run['start'][1], best['feet'][2]]
        if best['how'] in MOVING:
            l['start'] = best['run']['start']
            l['keys'] = best.get('keys', 'W')
            l['secs'] = round(sorted(t['run']['secs'] for t in g)[len(g) // 2], 2)
        lineups.append(l)
    lineups.sort(key=lambda l: (-l['matches'], -l['n']))
    kept, per = [], {}
    for l in lineups:
        if per.get(l['type'], 0) >= MOST[l['type']]:
            continue
        per[l['type']] = per.get(l['type'], 0) + 1
        kept.append(l)
    # The same name twice gets a number.
    seen = {}
    for l in kept:
        seen[l['name']] = seen.get(l['name'], 0) + 1
        if seen[l['name']] > 1:
            l['name'] += ' %d' % seen[l['name']]
    return kept


def fmt(p):
    # To a tenth of a unit (1 Dec 2026): rounding to whole units moved the
    # spot by up to half a unit, which shows at the far end of a long smoke.
    return '[%s,%s,%s]' % tuple(('%.1f' % v).rstrip('0').rstrip('.') for v in p[:3])


# Makes the grenade lineups from the throws found in recordings.
def main():
    csgo = sys.argv[1] if len(sys.argv) > 1 else 'C:/CSGO Project/csgo'
    results = os.path.join(HERE, '..', '..', '..', 'pro demos', 'results')
    sources = sys.argv[2:] or [os.path.join(results, 'nade_throws.jsonl'), os.path.join(results, 'hltv_nade_throws.jsonl')]
    by_map, seen = {}, set()
    dropped = {'ceiling': 0, 'moving': 0, 'close': 0, 'copy': 0}
    for line in (l for source in sources if os.path.exists(source) for l in open(source, encoding='utf-8')):
        line = line.strip()
        if not line:
            continue
        t = json.loads(line)
        key = (t['demo'], tuple(t['feet']), tuple(t['land']), t['pitch'], t['yaw'])
        if key in seen:
            dropped['copy'] += 1
            continue
        seen.add(key)
        if t.get('how') not in KEEP_HOW or 'click' not in t:
            dropped['moving'] += 1
            continue
        if t['how'] in MOVING and not (t.get('run') and t['run'].get('still') and t['run']['dist'] > 20):
            dropped['moving'] += 1
            continue
        if hit_above(t['path']):
            dropped['ceiling'] += 1
            continue
        if flat(t['feet'], t['land']) < 300:
            dropped['close'] += 1
            continue
        del t['path']  # not needed past this point, and it is most of the memory
        by_map.setdefault(t['map'], []).append(t)
    print('left out: %d hit a ceiling or the sky, %d with no start to copy, %d landed close, %d read twice' % (
        dropped['ceiling'], dropped['moving'], dropped['close'], dropped['copy']))
    for mapname, throws in sorted(by_map.items()):
        navpath = os.path.join(csgo, 'maps', mapname + '.nav')
        if not os.path.exists(navpath):
            print('%-14s no nav file, skipped' % mapname)
            continue
        lineups = build(mapname, throws, Places(navpath))
        lines = ['// Made by tools/nade_lineups/make_lineups.py from grenades pros threw at the Paris Major.',
                 '// Do not edit by hand. Throws that hit a ceiling or the sky are left out.',
                 '::WU_NADES[ "%s" ] <- [' % mapname]
        for l in lineups:
            run = ''
            if 'start' in l:
                run = ', start = %s, keys = "%s", secs = %.2f' % (fmt(l['start']), l['keys'], l['secs'])
            elif 'push' in l:
                run = ', keys = "%s", push = [%s,%s]' % (l['keys'], ('%.1f' % l['push'][0]).rstrip('0').rstrip('.'),
                                                        ('%.1f' % l['push'][1]).rstrip('0').rstrip('.'))
            lines.append('\t{ type = "%s", side = "%s", name = "%s", stand = %s, pitch = %.2f, yaw = %.2f, how = "%s", '
                         'click = "%s", land = %s, n = %d%s },' % (l['type'], l['side'], l['name'].replace('"', ''),
                                                                   fmt(l['stand']), l['pitch'], l['yaw'], l['how'],
                                                                   l['click'], fmt(l['land']), l['n'], run))
        lines.append('];')
        with open(os.path.join(OUTPUT, 'cs_nades_%s.nut' % mapname), 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(lines) + '\n')
        count, moving = {}, 0
        for l in lineups:
            count[l['type']] = count.get(l['type'], 0) + 1
            moving += 1 if 'start' in l else 0
        pushed = sum(1 for l in lineups if 'push' in l)
        print('%-14s %d lineups (%d on the move, %d jump throws with a key held) %s' % (mapname, len(lineups), moving, pushed, count))


if __name__ == '__main__':
    main()
