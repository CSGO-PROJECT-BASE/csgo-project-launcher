#!/usr/bin/env python3
"""Make the map data the warm-up modes use (30 Nov 2026).

WARNING (23 Dec 2026): a full run rewrites every cs_map_<map>.nut. Without the
pro demo results folder ("pro demos/results") it prints "pro kills 0" and the
hold spots built from those kills are lost, so most maps' holds shrink. If the
folder is not there, change the map files by hand (as was done for the route
names on 23 Dec 2026) and keep RENAMES, DROPPED and REPLACED below in step,
or run it on a scratch copy and take only what you need.

For every normal map in the game folder that has a bot nav file, this reads:
  - the nav file (csgo/maps/<map>.nav): the walkable areas, how they join,
    their place names (TSpawn, BombsiteA ...), the hiding spots and the jump
    spots;
  - the Paris Major matches in "pro demos/results" (when the map was played
    there): where kills were made from and where the victims stood.

and writes assets/game_routine/cs_map_<map>.nut with:
  routes  walked paths between the spawns and the bomb sites (the blue line)
  holds   spots a player holds, each with the spots enemies come from
  spots   where each side stands (for bots in Prefire, Angle Trainer ...)
  hides   the nav file's hiding spots
  jumps   jump spots (Momentum)

    python tools/generate_warmup_maps.py "C:/CSGO Project/csgo"
    python tools/generate_warmup_maps.py --awp-only   (only the AWP spots)

Run tools/generate_game_routine_files.py afterwards.
"""
import glob
import heapq
import re
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nav_reader  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RESULTS = os.environ.get('WU_RESULTS') or os.path.join(os.path.dirname(ROOT), 'pro demos', 'results')
OUTPUT = os.environ.get('WU_MAPS_OUT') or os.path.join(ROOT, 'assets', 'game_routine')
# Up to this many different ways from each spawn to each site (1 Dec 2026).
ROUTES_PER_SITE = 3
# Route names players know better than the one the tool picks (23 Dec 2026,
# agreed with the game designer). Saved warm-ups store only the site, never
# a route name, so a rename never breaks one.
RENAMES = {
    'de_vertigo': {
        'T spawn to A site via Side': 'T spawn to A site via A Ramp and Side',
        'T spawn to A site via A Platform': 'T spawn to A site via A Ramp and A Platform',
    },
    'de_dust2': {
        'T spawn to A site via Extended A': 'T spawn to A site via Short',
        'T spawn to A site via A Ramp': 'T spawn to A site via Long',
        'T spawn to A site via Ramp': 'T spawn to A site via Long and Ramp',
        'T spawn to B site via Outside Tunnel': 'T spawn to B site via Upper Tunnel',
        'T spawn to B site via Tunnel Stairs': 'T spawn to B site via Lower Tunnel',
    },
    'de_mirage': {
        'T spawn to A site via Scaffolding': 'T spawn to A site via Palace',
    },
    'de_inferno': {
        'T spawn to A site via T Ramp': 'T spawn to A site via Mid',
    },
    'de_canals': {
        'CT spawn to A site via route 2': 'CT spawn to A site via CT Side Lower',
        'CT spawn to A site via CT Side Lower': 'CT spawn to A site via Library and CT Side Lower',
    },
    'de_train': {
        'T spawn to A site via Tunnel 1': 'T spawn to A site via Ivy',
    },
}
# Routes no one would walk (23 Dec 2026, agreed with the game designer).
# Each map keeps another route for the same side and site.
DROPPED = {
    'de_train': ('T spawn to A site via Electrical Box', 'CT spawn to A site via Connector'),
    'de_nuke': ('CT spawn to A site via Hut',),
}
# Routes from a side whose spawn has no place name in the floor list (23 Dec
# 2026): Overpass's CT spawns stand on pieces named BombsiteA, Shortnuke has no
# spawn names. Made from the floor piece under the middle of the map's real
# spawn spots, agreed with the game designer. CT to A on Overpass is left out
# on purpose: the CT spawn is on A.
ADDED = {
    "de_overpass": [
        {
            "name": "CT spawn to B site via Water",
            "side": "ct",
            "site": "B",
            "via": "CTSpawn > BackofA > Stairs > UnderA > Walkway > Water > BombsiteB",
            "pts": [
                [
                    -2112,
                    762,
                    472
                ],
                [
                    -2014,
                    782,
                    476
                ],
                [
                    -1962,
                    879,
                    478
                ],
                [
                    -1897,
                    966,
                    479
                ],
                [
                    -1862,
                    1029,
                    414
                ],
                [
                    -1853,
                    1117,
                    349
                ],
                [
                    -1820,
                    1102,
                    284
                ],
                [
                    -1788,
                    1019,
                    226
                ],
                [
                    -1788,
                    920,
                    178
                ],
                [
                    -1788,
                    828,
                    128
                ],
                [
                    -1802,
                    721,
                    126
                ],
                [
                    -1847,
                    630,
                    105
                ],
                [
                    -1898,
                    532,
                    104
                ],
                [
                    -1966,
                    447,
                    104
                ],
                [
                    -2050,
                    379,
                    106
                ],
                [
                    -2062,
                    282,
                    126
                ],
                [
                    -2035,
                    179,
                    128
                ],
                [
                    -1954,
                    116,
                    128
                ],
                [
                    -1876,
                    38,
                    128
                ],
                [
                    -1797,
                    -38,
                    128
                ],
                [
                    -1687,
                    -38,
                    127
                ],
                [
                    -1577,
                    -38,
                    126
                ],
                [
                    -1508,
                    42,
                    99
                ],
                [
                    -1429,
                    92,
                    45
                ],
                [
                    -1347,
                    143,
                    6
                ],
                [
                    -1285,
                    232,
                    11
                ],
                [
                    -1217,
                    311,
                    32
                ],
                [
                    -1133,
                    288,
                    57
                ],
                [
                    -1035,
                    247,
                    81
                ],
                [
                    -962,
                    188,
                    96
                ]
            ]
        },
        {
            "name": "CT spawn to B site via Bridge",
            "side": "ct",
            "site": "B",
            "via": "CTSpawn > Lobby > StorageRoom > SnipersNest > UnderA > Walkway > Bridge > BombsiteB",
            "pts": [
                [
                    -2112,
                    762,
                    472
                ],
                [
                    -2197,
                    823,
                    474
                ],
                [
                    -2252,
                    900,
                    476
                ],
                [
                    -2337,
                    962,
                    476
                ],
                [
                    -2441,
                    975,
                    475
                ],
                [
                    -2495,
                    1066,
                    478
                ],
                [
                    -2476,
                    1172,
                    479
                ],
                [
                    -2478,
                    1277,
                    480
                ],
                [
                    -2572,
                    1331,
                    479
                ],
                [
                    -2613,
                    1401,
                    446
                ],
                [
                    -2635,
                    1503,
                    413
                ],
                [
                    -2624,
                    1588,
                    375
                ],
                [
                    -2531,
                    1561,
                    356
                ],
                [
                    -2442,
                    1496,
                    356
                ],
                [
                    -2423,
                    1403,
                    356
                ],
                [
                    -2414,
                    1293,
                    356
                ],
                [
                    -2406,
                    1184,
                    354
                ],
                [
                    -2391,
                    1075,
                    352
                ],
                [
                    -2323,
                    1011,
                    327
                ],
                [
                    -2248,
                    961,
                    273
                ],
                [
                    -2161,
                    908,
                    256
                ],
                [
                    -2105,
                    839,
                    256
                ],
                [
                    -2021,
                    812,
                    207
                ],
                [
                    -1916,
                    812,
                    173
                ],
                [
                    -1820,
                    807,
                    128
                ],
                [
                    -1805,
                    715,
                    126
                ],
                [
                    -1851,
                    623,
                    105
                ],
                [
                    -1902,
                    526,
                    104
                ],
                [
                    -1971,
                    441,
                    104
                ],
                [
                    -2057,
                    377,
                    107
                ],
                [
                    -2062,
                    274,
                    127
                ],
                [
                    -2031,
                    173,
                    128
                ],
                [
                    -1956,
                    105,
                    128
                ],
                [
                    -1899,
                    11,
                    128
                ],
                [
                    -1826,
                    -65,
                    128
                ],
                [
                    -1763,
                    -148,
                    128
                ],
                [
                    -1714,
                    -247,
                    128
                ],
                [
                    -1614,
                    -288,
                    128
                ],
                [
                    -1516,
                    -248,
                    128
                ],
                [
                    -1414,
                    -244,
                    118
                ],
                [
                    -1306,
                    -226,
                    108
                ],
                [
                    -1198,
                    -206,
                    103
                ],
                [
                    -1090,
                    -185,
                    99
                ],
                [
                    -1037,
                    -119,
                    97
                ],
                [
                    -1033,
                    -9,
                    97
                ],
                [
                    -1029,
                    101,
                    97
                ],
                [
                    -1014,
                    200,
                    97
                ],
                [
                    -962,
                    188,
                    96
                ]
            ]
        },
        {
            "name": "CT spawn to B site via Connector",
            "side": "ct",
            "site": "B",
            "via": "CTSpawn > LowerPark > Connector > Water > Construction > BombsiteB",
            "pts": [
                [
                    -2112,
                    762,
                    472
                ],
                [
                    -2198,
                    713,
                    472
                ],
                [
                    -2272,
                    647,
                    472
                ],
                [
                    -2338,
                    574,
                    477
                ],
                [
                    -2407,
                    488,
                    478
                ],
                [
                    -2457,
                    392,
                    474
                ],
                [
                    -2462,
                    284,
                    459
                ],
                [
                    -2462,
                    178,
                    431
                ],
                [
                    -2436,
                    72,
                    424
                ],
                [
                    -2387,
                    -26,
                    414
                ],
                [
                    -2370,
                    -133,
                    402
                ],
                [
                    -2307,
                    -212,
                    389
                ],
                [
                    -2248,
                    -298,
                    387
                ],
                [
                    -2237,
                    -407,
                    386
                ],
                [
                    -2225,
                    -516,
                    386
                ],
                [
                    -2225,
                    -626,
                    386
                ],
                [
                    -2225,
                    -736,
                    385
                ],
                [
                    -2225,
                    -846,
                    386
                ],
                [
                    -2274,
                    -940,
                    392
                ],
                [
                    -2338,
                    -1029,
                    398
                ],
                [
                    -2338,
                    -1136,
                    417
                ],
                [
                    -2348,
                    -1244,
                    432
                ],
                [
                    -2278,
                    -1300,
                    430
                ],
                [
                    -2185,
                    -1296,
                    379
                ],
                [
                    -2088,
                    -1288,
                    328
                ],
                [
                    -1988,
                    -1288,
                    282
                ],
                [
                    -1917,
                    -1232,
                    243
                ],
                [
                    -1912,
                    -1140,
                    196
                ],
                [
                    -1912,
                    -1036,
                    159
                ],
                [
                    -1866,
                    -946,
                    125
                ],
                [
                    -1765,
                    -922,
                    101
                ],
                [
                    -1687,
                    -862,
                    96
                ],
                [
                    -1592,
                    -862,
                    99
                ],
                [
                    -1523,
                    -800,
                    43
                ],
                [
                    -1416,
                    -783,
                    27
                ],
                [
                    -1332,
                    -719,
                    7
                ],
                [
                    -1268,
                    -632,
                    24
                ],
                [
                    -1183,
                    -571,
                    50
                ],
                [
                    -1081,
                    -551,
                    85
                ],
                [
                    -1013,
                    -485,
                    96
                ],
                [
                    -988,
                    -379,
                    96
                ],
                [
                    -978,
                    -271,
                    96
                ],
                [
                    -981,
                    -166,
                    97
                ],
                [
                    -1025,
                    -70,
                    98
                ],
                [
                    -1025,
                    40,
                    98
                ],
                [
                    -1016,
                    147,
                    97
                ],
                [
                    -962,
                    188,
                    96
                ]
            ]
        }
    ],
    "de_shortnuke": [
        {
            "name": "T spawn to B site",
            "side": "t",
            "site": "B",
            "via": "TSpawn > Secret > Tunnels > BombsiteB",
            "pts": [
                [
                    1512,
                    -2125,
                    -640
                ],
                [
                    1500,
                    -2016,
                    -640
                ],
                [
                    1409,
                    -1975,
                    -640
                ],
                [
                    1303,
                    -1946,
                    -640
                ],
                [
                    1206,
                    -1903,
                    -639
                ],
                [
                    1138,
                    -1819,
                    -638
                ],
                [
                    1138,
                    -1709,
                    -639
                ],
                [
                    1137,
                    -1599,
                    -639
                ],
                [
                    1132,
                    -1489,
                    -639
                ],
                [
                    1126,
                    -1379,
                    -640
                ],
                [
                    1150,
                    -1285,
                    -662
                ],
                [
                    1138,
                    -1188,
                    -706
                ],
                [
                    1131,
                    -1087,
                    -744
                ],
                [
                    1130,
                    -990,
                    -767
                ],
                [
                    1033,
                    -964,
                    -768
                ],
                [
                    937,
                    -919,
                    -768
                ],
                [
                    868,
                    -833,
                    -769
                ],
                [
                    768,
                    -812,
                    -769
                ],
                [
                    700,
                    -812,
                    -769
                ]
            ]
        },
        {
            "name": "CT spawn to B site",
            "side": "ct",
            "site": "B",
            "via": "CTSpawn > Ramp > BombsiteB",
            "pts": [
                [
                    850,
                    100,
                    -415
                ],
                [
                    851,
                    210,
                    -417
                ],
                [
                    862,
                    319,
                    -429
                ],
                [
                    868,
                    428,
                    -442
                ],
                [
                    874,
                    537,
                    -456
                ],
                [
                    821,
                    628,
                    -477
                ],
                [
                    729,
                    643,
                    -492
                ],
                [
                    677,
                    563,
                    -515
                ],
                [
                    659,
                    457,
                    -537
                ],
                [
                    642,
                    351,
                    -559
                ],
                [
                    604,
                    251,
                    -584
                ],
                [
                    561,
                    153,
                    -609
                ],
                [
                    507,
                    60,
                    -629
                ],
                [
                    452,
                    -33,
                    -640
                ],
                [
                    450,
                    -134,
                    -640
                ],
                [
                    540,
                    -196,
                    -644
                ],
                [
                    633,
                    -248,
                    -671
                ],
                [
                    638,
                    -353,
                    -694
                ],
                [
                    638,
                    -461,
                    -717
                ],
                [
                    649,
                    -564,
                    -742
                ],
                [
                    700,
                    -651,
                    -768
                ],
                [
                    700,
                    -761,
                    -768
                ],
                [
                    700,
                    -812,
                    -769
                ]
            ]
        }
    ]
}

# A route the tool cannot find by itself: its 60-unit climb rule refuses the
# wide stairs up to B on Canals, so the tool went through A site instead.
REPLACED = {
    'de_canals': {
        'CT spawn to B site': {
            'via': 'CTSpawn > CTSideLower > FrontEntrance > Stairs > BombsiteB',
            'pts': [[-1475, -1925, 66],[-1366, -1938, 65],[-1256, -1938, 65],[-1146, -1938, 65],[-1036, -1938, 64],[-926, -1938, 64],[-824, -1916, 64],[-732, -1863, 64],[-642, -1799, 64],[-553, -1736, 64],[-463, -1672, 65],[-330, -1610, 65],[-325, -1524, 67],[-306, -1418, 72],[-233, -1350, 97],[-138, -1350, 153],[-39, -1350, 200],[45, -1317, 249],[123, -1240, 254],[197, -1158, 256],[238, -1125, 257]],
        },
    },
}
# The places every route shares, never used to tell routes apart.
END_PLACES = ('TSpawn', 'CTSpawn', 'BombsiteA', 'BombsiteB')
NOT_GUNS = ('grenade', 'molotov', 'incendiary', 'knife', 'bayonet', 'world', 'c4', 'zeus', 'flash', 'smoke',
            'decoy', 'bomb')


def centre(a):
    return ((a['nw'][0] + a['se'][0]) / 2, (a['nw'][1] + a['se'][1]) / 2,
            (a['nw'][2] + a['se'][2] + a['neZ'] + a['swZ']) / 4)


def dist(p, q):
    return math.sqrt((p[0] - q[0]) ** 2 + (p[1] - q[1]) ** 2 + (p[2] - q[2]) ** 2)


def flat(p, q):
    return math.hypot(p[0] - q[0], p[1] - q[1])


def portal(a, b):
    """The middle of the edge two touching areas share."""
    ax0, ax1 = sorted((a['nw'][0], a['se'][0]))
    ay0, ay1 = sorted((a['nw'][1], a['se'][1]))
    bx0, bx1 = sorted((b['nw'][0], b['se'][0]))
    by0, by1 = sorted((b['nw'][1], b['se'][1]))
    ox0, ox1 = max(ax0, bx0), min(ax1, bx1)
    oy0, oy1 = max(ay0, by0), min(ay1, by1)
    x = (ox0 + ox1) / 2 if ox0 <= ox1 else (ax1 if abs(ax1 - bx0) < abs(bx1 - ax0) else ax0)
    y = (oy0 + oy1) / 2 if oy0 <= oy1 else (ay1 if abs(ay1 - by0) < abs(by1 - ay0) else ay0)
    z = (centre(a)[2] + centre(b)[2]) / 2
    return (x, y, z)


# Finds the shortest way over the floor of a map.
def astar(areas, by_id, start, goal, pen=None):
    open_ = [(0.0, start)]
    came = {start: None}
    cost = {start: 0.0}
    goal_c = centre(by_id[goal])
    while open_:
        _, cur = heapq.heappop(open_)
        if cur == goal:
            break
        ca = by_id[cur]
        cc = centre(ca)
        for d in ca['conn']:
            for nxt in d:
                if nxt not in by_id:
                    continue
                na = by_id[nxt]
                nc = centre(na)
                step = dist(cc, nc)
                # Climbing more than a step is a jump; drops are fine.
                if nc[2] - cc[2] > 60:
                    continue
                if na['flags'] & 0x2:   # a jump area: allowed but costs more
                    step *= 1.5
                if na['flags'] & 0x1:   # crouch
                    step *= 2.0
                if pen:                 # used by an earlier route: costs more
                    step *= pen.get(nxt, 1.0)
                new = cost[cur] + step
                if nxt not in cost or new < cost[nxt]:
                    cost[nxt] = new
                    came[nxt] = cur
                    heapq.heappush(open_, (new + dist(nc, goal_c), nxt))
    if goal not in came:
        return None
    path = []
    cur = goal
    while cur is not None:
        path.append(cur)
        cur = came[cur]
    return list(reversed(path))


def place_areas(areas, places, name):
    if name not in places:
        return []
    idx = places.index(name) + 1
    return [a for a in areas if a['place'] == idx]


def middle_area(group):
    if not group:
        return None
    cx = sum(centre(a)[0] for a in group) / len(group)
    cy = sum(centre(a)[1] for a in group) / len(group)
    return min(group, key=lambda a: math.hypot(centre(a)[0] - cx, centre(a)[1] - cy))


def thin(points, step=110.0):
    """Points along the path every `step` units, so the line on the floor is even."""
    out = [points[0]]
    carry = 0.0
    for i in range(1, len(points)):
        p, q = points[i - 1], points[i]
        seg = dist(p, q)
        if seg <= 0:
            continue
        t = step - carry
        while t <= seg:
            f = t / seg
            out.append((p[0] + (q[0] - p[0]) * f, p[1] + (q[1] - p[1]) * f, p[2] + (q[2] - p[2]) * f))
            t += step
        carry = seg - (t - step)
    if dist(out[-1], points[-1]) > 30:
        out.append(points[-1])
    return out


def cluster(points, radius):
    groups = []
    for p in points:
        for g in groups:
            if flat(g['c'], p['k']) < radius and abs(g['c'][2] - p['k'][2]) < 80:
                g['m'].append(p)
                n = len(g['m'])
                g['c'] = tuple((g['c'][i] * (n - 1) + p['k'][i]) / n for i in range(3))
                break
        else:
            groups.append({'c': p['k'], 'm': [p]})
    return groups


def spread(points, gap, limit):
    keep = []
    for p in points:
        if all(flat(p, q) >= gap or abs(p[2] - q[2]) > 100 for q in keep):
            keep.append(p)
        if len(keep) >= limit:
            break
    return keep


# Reads where kills happen on a map.
def kills_for(mapname):
    out = []
    for path in sorted(glob.glob(os.path.join(RESULTS, '*.json'))):
        match = json.load(open(path, encoding='utf-8'))
        if str(match.get('map', '')).lower() != mapname:
            continue
        for rnd in match.get('rounds', []):
            for kill in rnd.get('kills', []):
                weapon = str(kill.get('weapon', '')).lower()
                if not weapon or any(w in weapon for w in NOT_GUNS):
                    continue
                try:
                    k = (float(kill['kx']), float(kill['ky']), float(kill['kz']))
                    v = (float(kill['vx']), float(kill['vy']), float(kill['vz']))
                except (KeyError, TypeError, ValueError):
                    continue
                if k == (0, 0, 0) or v == (0, 0, 0):
                    continue
                d = flat(k, v)
                if d < 250 or d > 2600 or abs(v[2] - k[2]) > 350:
                    continue
                side = 't' if str(kill.get('killerSide', '')).upper() == 'T' else 'ct'
                out.append({'k': k, 'v': v, 'side': side, 'kp': kill.get('kp', ''), 'vp': kill.get('vp', ''), 'w': weapon})
    return out


def awp_holds(kills):
    """Spots the pros held with an AWP at the Major (3 Dec 2026): AWP kills
    grouped by where the killer stood, each with the spots the victims stood.
    A spot needs at least two AWP kills from two different enemy spots, and
    enemies on average 700 units or more away (a long angle). Used by AWP Hold,
    AWP Flick and Jiggle Trainer instead of the spots held with any gun."""
    out = []
    for side in ('ct', 't'):
        mine = [k for k in kills if k['side'] == side and 'awp' in k['w']]
        n = 0
        for g in sorted(cluster(mine, 170), key=lambda g: -len(g['m'])):
            if len(g['m']) < 2:
                continue
            c = g['c']
            enemies = spread(sorted([m['v'] for m in g['m']], key=lambda q: -flat(c, q)), 120, 10)
            if len(enemies) < 2:
                continue
            if sum(flat(c, e) for e in enemies) / len(enemies) < 700:
                continue
            ex = sum(e[0] for e in enemies) / len(enemies)
            ey = sum(e[1] for e in enemies) / len(enemies)
            places = {}
            for m in g['m']:
                places[m['kp'] or ''] = places.get(m['kp'] or '', 0) + 1
            out.append({'side': side, 'p': c, 'yaw': math.degrees(math.atan2(ey - c[1], ex - c[0])),
                        'enemies': enemies, 'place': max(places, key=places.get)})
            n += 1
            if n >= 12:
                break
    return out


def hold_lines(name, holds):
    lines = ['\t%s = [' % name]
    for h in holds:
        lines.append('\t\t{ side = "%s", place = "%s", p = %s, yaw = %d, enemies = [ %s ] },' % (
            h['side'], h['place'], fmt(h['p']), round(h['yaw']), ','.join(fmt(e) for e in h['enemies'])))
    lines.append('\t],')
    return lines


def fmt(p):
    return '[%d,%d,%d]' % (round(p[0]), round(p[1]), round(p[2]))


def readable(place):
    """PalaceAlley -> Palace Alley, TRamp -> T Ramp."""
    out = ''
    for i, ch in enumerate(place):
        if i and ch.isupper() and (not place[i - 1].isupper() or (i + 1 < len(place) and place[i + 1].islower())):
            out += ' '
        out += ch
    out = out.replace('_', ' ')
    # Tunnel1 -> Tunnel 1, TopofMid -> Top of Mid
    out = re.sub(r'(?<=[A-Za-z])(?=[0-9])', ' ', out)
    return re.sub(r'(?<=[a-z])(of|to|the)(?= [A-Z])', r' \1', out)


def route_of(path, by_id, places):
    pts = [centre(by_id[path[0]])]
    for i in range(1, len(path)):
        pts.append(portal(by_id[path[i - 1]], by_id[path[i]]))
    pts.append(centre(by_id[path[-1]]))
    pts = thin(pts, 110.0)
    seen = []
    for aid in path:
        pl = by_id[aid]['place']
        name = places[pl - 1] if 0 < pl <= len(places) else ''
        if name and (not seen or seen[-1] != name):
            seen.append(name)
    return pts, seen


def path_len(pts):
    return sum(dist(pts[i - 1], pts[i]) for i in range(1, len(pts)))


def other_routes(areas, places, by_id, start, goal):
    """The shortest way, then other real ways through: each time, the places
    the earlier routes went through cost more, so the next search finds a
    different corridor (for example Palace, A Ramp and Connector on Mirage).
    A way is kept when it is not much longer than the shortest and mostly
    goes through ground the others do not."""
    out = []
    pen = {}
    used_areas = []
    used_places = []
    shortest = None
    goal_place = places[goal['place'] - 1] if 0 < goal['place'] <= len(places) else ''
    for attempt in range(ROUTES_PER_SITE + 3):
        path = astar(areas, by_id, start['id'], goal['id'], pen)
        if not path or len(path) < 3:
            break
        pts, seen = route_of(path, by_id, places)
        length = path_len(pts)
        ids = set(path)
        fresh = True
        if shortest is None:
            shortest = length
        elif length > shortest * 1.7:
            fresh = False
        else:
            for old in used_areas:
                if len(ids & old) > 0.6 * len(ids):
                    fresh = False
        mid_set = frozenset(n for n in seen if n not in END_PLACES)
        # The shortest way is always kept, as before. The others must be ways
        # someone would really walk: never through the other site or a
        # spawn, into the site only once at the very end, no place visited
        # twice, and through places the routes so far do not use.
        if out:
            if any(n in END_PLACES and n != goal_place for n in seen[1:]):
                fresh = False
            if not seen or seen[-1] != goal_place or seen.count(goal_place) != 1:
                fresh = False
            if len(set(seen)) != len(seen):
                fresh = False
            if mid_set in used_places:
                fresh = False
        # Make every place this route went through cost more next time.
        middle = set(n for n in seen if n not in END_PLACES)
        for a in areas:
            pl = a['place']
            name = places[pl - 1] if 0 < pl <= len(places) else ''
            if name in middle or a['id'] in ids:
                pen[a['id']] = pen.get(a['id'], 1.0) * 2.5
        if not fresh:
            continue
        used_areas.append(ids)
        used_places.append(mid_set)
        out.append((pts, seen))
        if len(out) >= ROUTES_PER_SITE:
            break
    # Name each by the place that sets it apart from the others.
    named = []
    taken = set()
    for i, (pts, seen) in enumerate(out):
        others = set()
        for j, (_, s2) in enumerate(out):
            if j != i:
                others |= set(s2)
        mine = [n for n in seen if n not in END_PLACES]
        own = [n for n in mine if n not in others]
        pick = ''
        for n in list(reversed(own)) + list(reversed(mine)):
            if readable(n) not in taken:
                pick = readable(n)
                break
        if len(out) > 1 and not pick and mine:
            pick = 'route %d' % (i + 1)
        if len(out) > 1:
            taken.add(pick)
        named.append((pts, seen, pick if len(out) > 1 else ''))
    return named


# Makes the warm-up file of one map.
def build(csgo, mapname):
    navpath = os.path.join(csgo, 'maps', mapname + '.nav')
    ver, places, areas, _, _, _ = nav_reader.parse(navpath)
    by_id = {a['id']: a for a in areas}
    site_names = [n for n in ('BombsiteA', 'BombsiteB') if n in places]
    ends = {'t': middle_area(place_areas(areas, places, 'TSpawn')),
            'ct': middle_area(place_areas(areas, places, 'CTSpawn'))}
    routes = []
    for side, label in (('t', 'T spawn'), ('ct', 'CT spawn')):
        start = ends[side]
        if start is None:
            continue
        for site in site_names:
            goal = middle_area(place_areas(areas, places, site))
            if goal is None:
                continue
            for r in other_routes(areas, places, by_id, start, goal):
                pts, seen, via = r
                name = '%s to %s' % (label, site.replace('Bombsite', '') + ' site')
                if via:
                    name += ' via ' + via
                # One look-up from the name the tool made, never applied twice
                # (Canals: "CT Side Lower" is one route's old name and the
                # other's new one).
                name = RENAMES.get(mapname, {}).get(name, name)
                if name in DROPPED.get(mapname, ()):
                    continue
                fix = REPLACED.get(mapname, {}).get(name)
                if fix:
                    pts, seen = [tuple(q) for q in fix['pts']], fix['via'].split(' > ')
                routes.append({'name': name, 'side': side, 'site': site[-1], 'pts': pts, 'via': seen})

    have = set(r['name'] for r in routes)
    for extra in ADDED.get(mapname, []):
        if extra['name'] not in have:
            routes.append({'name': extra['name'], 'side': extra['side'], 'site': extra['site'],
                           'pts': [tuple(q) for q in extra['pts']], 'via': extra['via'].split(' > ')})
    # Two routes with one name on a map would confuse players (review, 23 Dec 2026).
    names = [r['name'] for r in routes]
    twice = sorted(set(n for n in names if names.count(n) > 1))
    if twice:
        raise SystemExit('%s: two routes share a name: %s' % (mapname, ', '.join(twice)))
    kills = kills_for(mapname)
    holds = []
    for side in ('ct', 't'):
        mine = [k for k in kills if k['side'] == side]
        for g in sorted(cluster(mine, 170), key=lambda g: -len(g['m'])):
            enemies = spread([m['v'] for m in g['m']], 120, 10)
            if len(enemies) < 3:
                continue
            c = g['c']
            ex = sum(e[0] for e in enemies) / len(enemies)
            ey = sum(e[1] for e in enemies) / len(enemies)
            yaw = math.degrees(math.atan2(ey - c[1], ex - c[0]))
            holds.append({'side': side, 'p': c, 'yaw': yaw, 'enemies': enemies,
                          'place': g['m'][0]['kp'] or ''})
            if sum(1 for h in holds if h['side'] == side) >= 24:
                break
    # Maps the Major did not play: holds from hiding spots in the bomb sites,
    # with the enemies coming from the hiding spots of the places around them.
    hides = [h[0] for a in areas for h in a['hide']]
    if not holds:
        for site in site_names:
            idx = places.index(site) + 1
            site_hides = [h[0] for a in areas if a['place'] == idx for h in a['hide']]
            other = [h[0] for a in areas if a['place'] != idx for h in a['hide']]
            for p in spread(site_hides, 250, 6):
                enemies = [q for q in other if 450 < flat(p, q) < 1600 and abs(q[2] - p[2]) < 250]
                enemies = spread(sorted(enemies, key=lambda q: flat(p, q)), 150, 10)
                if len(enemies) < 3:
                    continue
                ex = sum(e[0] for e in enemies) / len(enemies)
                ey = sum(e[1] for e in enemies) / len(enemies)
                holds.append({'side': 'ct', 'p': p, 'yaw': math.degrees(math.atan2(ey - p[1], ex - p[0])),
                              'enemies': enemies, 'place': site})
    spots = {'t': [], 'ct': []}
    for k in kills:
        spots[k['side']].append(k['k'])
        spots['ct' if k['side'] == 't' else 't'].append(k['v'])
    for side in spots:
        spots[side] = spread(spots[side], 90, 220)
    jumps = []
    for a in areas:
        if not (a['flags'] & 0x2):
            continue
        ac = centre(a)
        for d in a['conn']:
            for nxt in d:
                n = by_id.get(nxt)
                if n is None:
                    continue
                nc = centre(n)
                if 40 < nc[2] - ac[2] < 70 and flat(ac, nc) < 260:
                    jumps.append((ac, nc))
    jumps = spread_pairs(jumps, 300, 40)

    # A map with no routes and no spots to hold is left out of warm-ups
    # altogether (30 Nov 2026): deathmatch and grenades alone are not worth it.
    if not routes and not holds:
        return 0, 0, 0, 0, len(kills)

    lines = ['// Made by tools/generate_warmup_maps.py from the nav file and the Paris Major matches.',
             '// Do not edit by hand.',
             '::WU_MAPS[ "%s" ] <- {' % mapname,
             '\troutes = [']
    for r in routes:
        lines.append('\t\t{ name = "%s", side = "%s", site = "%s", via = "%s", pts = [ %s ] },' % (
            r['name'], r['side'], r['site'], ' > '.join(r['via'][:8]), ','.join(fmt(p) for p in r['pts'])))
    lines.append('\t],')
    lines += hold_lines('holds', holds)
    lines += hold_lines('awpholds', awp_holds(kills))
    lines.append('\tspots = { t = [ %s ], ct = [ %s ] },' % (
        ','.join(fmt(p) for p in spots['t']), ','.join(fmt(p) for p in spots['ct'])))
    lines.append('\thides = [ %s ],' % ','.join(fmt(p) for p in spread(hides, 70, 400)))
    lines.append('\tjumps = [ %s ]' % ','.join('[%s,%s]' % (fmt(a), fmt(b)) for a, b in jumps))
    lines.append('};')
    out = os.path.join(OUTPUT, 'cs_map_%s.nut' % mapname)
    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    return len(routes), len(holds), len(spots['t']) + len(spots['ct']), len(jumps), len(kills)


def spread_pairs(pairs, gap, limit):
    keep = []
    for a, b in pairs:
        if all(flat(a, k[0]) >= gap for k in keep):
            keep.append((a, b))
        if len(keep) >= limit:
            break
    return keep


def awp_only():
    """Puts the AWP spots into the map files already made, without the game
    folder (the nav files are only needed for the rest)."""
    for path in sorted(glob.glob(os.path.join(OUTPUT, 'cs_map_*.nut'))):
        name = os.path.basename(path)[7:-4]
        text = open(path, encoding='utf-8').read()
        text = re.sub(r'\tawpholds = \[\n(?:\t\t.*\n)*\t\],\n', '', text)
        holds = awp_holds(kills_for(name))
        block = '\n'.join(hold_lines('awpholds', holds)) + '\n'
        at = text.index('\tspots = ')
        text = text[:at] + block + text[at:]
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
        print('%-16s awp holds %d' % (name, len(holds)))


def main():
    if len(sys.argv) > 1 and sys.argv[1] == '--awp-only':
        awp_only()
        return
    csgo = sys.argv[1] if len(sys.argv) > 1 else 'C:/CSGO Project/csgo'
    os.makedirs(OUTPUT, exist_ok=True)
    for navpath in sorted(glob.glob(os.path.join(csgo, 'maps', 'de_*.nav'))):
        name = os.path.basename(navpath)[:-4]
        if not os.path.exists(os.path.join(csgo, 'maps', name + '.bsp')):
            continue
        try:
            r, h, s, j, k = build(csgo, name)
            print('%-16s routes %d  holds %d  spots %d  jumps %d  (pro kills %d)' % (name, r, h, s, j, k))
        except Exception as e:  # a nav file this reader does not understand
            print('%-16s skipped: %s' % (name, e))


if __name__ == '__main__':
    main()
