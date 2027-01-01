#!/usr/bin/env python3
"""Add the map's clip boxes to every cs_walk_<map>.nut (20 Dec 2026).

Clip walls are invisible: they keep players off roofs and edges, but you see
straight through them. A script's line trace stops at them, so the warm-ups
took a bot behind one for hidden (code review, 20 Dec 2026: most of the bots
that came up in view on Train and Vertigo). The script passes through these
boxes when it checks what you can see (WU.SeeLine in 125_walking_deathmatch.nut).

Thick glass and fences are added the same way. Each box carries the parts of
solid walls that reach into it, so
the script never passes through a wall hidden inside a clip box. A slanted
clip brush is made a box around it. Read straight from the map file (.bsp).

Only parts that stay put are read (21 Dec 2026): the map's own walls, and walls
made of fixed map parts (Train's parked carriages, breakable glass), moved to
where they stand. Moving parts such as doors and the moving train are left out.

    python tools/generate_clip_boxes.py "C:/CSGO Project/csgo"

Run it after tools/generate_walk_spots.py (which calls it too), then
tools/generate_game_routine_files.py.
"""
import glob
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.join(HERE, '..', 'assets', 'game_routine')
SOLID, WINDOW, GRATE, MONSTERCLIP = 0x1, 0x2, 0x8, 0x20000
BIGGEST = 3000      # bigger clip boxes are the edges of the map: left out
MOST_INSIDE = 24    # a box with more walls inside it is left out
START = '// Clip boxes, made by tools/generate_clip_boxes.py'


def _lump(data, i):
    ofs, size, _, _ = struct.unpack_from('<iiii', data, 8 + 16 * i)
    return data[ofs:ofs + size]


# Map parts made of brushes that never move. Their brushes are stored round the
# map's centre and the game puts them at the part's "origin". Before 21 Dec 2026
# they were read where they are stored: in the real game test, 52 of the 94
# Train boxes tested were in the wrong place.
FIXED_PARTS = ('func_brush', 'func_wall', 'func_wall_toggle', 'func_breakable', 'func_breakable_surf')


def _tree_brushes(data, head):
    """The brushes in the leaves under one node of the map's tree."""
    nodes, leafs, leaf_brushes = _lump(data, 5), _lump(data, 10), _lump(data, 17)
    leaf_size = 32 if struct.unpack_from('<i', data, 8 + 16 * 10 + 8)[0] >= 1 else 56
    found, todo, done = set(), [head], set()
    while todo:
        n = todo.pop()
        if n < 0:
            first, count = struct.unpack_from('<HH', leafs, (-1 - n) * leaf_size + 24)
            for k in range(first, first + count):
                found.add(struct.unpack_from('<H', leaf_brushes, k * 2)[0])
            continue
        if n not in done:
            done.add(n)
            todo.extend(struct.unpack_from('<ii', nodes, n * 32 + 4))
    return found


def fixed_brushes(data):
    """{brush: (x, y, z) to move it by} for the map's walls (model 0, not
    moved) and the fixed parts that are not turned. Moving parts (doors, the
    moving train, buttons), parts never solid, and anything turned are left out."""
    models = _lump(data, 14)
    out = {b: (0.0, 0.0, 0.0) for b in _tree_brushes(data, struct.unpack_from('<i', models, 36)[0])}
    text = _lump(data, 0).decode('latin-1')
    for block in re.findall(r'\{([^{}]*)\}', text):
        kv = dict(re.findall(r'"([^"]*)"\s+"([^"]*)"', block))
        model = kv.get('model', '')
        if kv.get('classname') not in FIXED_PARTS or not model.startswith('*'):
            continue
        if kv.get('Solidity') == '1' or kv.get('StartDisabled') == '1':
            continue
        try:
            angles = [float(v) for v in kv.get('angles', '0 0 0').split()]
            origin = tuple(float(v) for v in kv.get('origin', '0 0 0').split())
        except ValueError:
            continue
        if len(origin) != 3 or any(abs(a) > 0.01 for a in angles):
            continue
        i = int(model[1:])
        if 0 < i < len(models) // 48:
            for b in _tree_brushes(data, struct.unpack_from('<i', models, i * 48 + 36)[0]):
                out.setdefault(b, origin)
    return out


def clip_boxes(bsp):
    """Every clip, glass and fence brush that stays put, as a box (its upright
    faces; a slanted one is made a little bigger), with the parts of solid
    walls inside it."""
    data = open(bsp, 'rb').read()
    planes_raw, brushes, sides = _lump(data, 1), _lump(data, 18), _lump(data, 19)
    planes = [struct.unpack_from('<4f', planes_raw, i * 20) for i in range(len(planes_raw) // 20)]
    fixed = fixed_brushes(data)
    clips, walls = [], []
    for i in range(len(brushes) // 12):
        if i not in fixed:
            continue
        first, count, contents = struct.unpack_from('<iii', brushes, i * 12)
        if not contents & (SOLID | WINDOW | GRATE | MONSTERCLIP):
            continue
        lo, hi = [None] * 3, [None] * 3
        for k in range(count):
            plane = struct.unpack_from('<H', sides, (first + k) * 8)[0]
            nx, ny, nz, dist = planes[plane]
            normal = (nx, ny, nz)
            for j in range(3):
                if abs(normal[j]) > 0.9999:
                    if normal[j] > 0:
                        hi[j] = dist if hi[j] is None else min(hi[j], dist)
                    else:
                        lo[j] = -dist if lo[j] is None else max(lo[j], -dist)
        if None in lo or None in hi:
            continue
        move = fixed[i]
        lo = [lo[j] + move[j] for j in range(3)]
        hi = [hi[j] + move[j] for j in range(3)]
        # Glass and fences are seen through too, however thick (Train's fences
        # are thicker than the 8 units the script measures itself).
        (walls if contents & SOLID else clips).append((lo, hi))
    keep = []
    for lo, hi in clips:
        if max(hi[j] - lo[j] for j in range(3)) > BIGGEST:
            continue
        inside = []
        for wl, wh in walls:
            a = [max(lo[j], wl[j]) for j in range(3)]
            b = [min(hi[j], wh[j]) for j in range(3)]
            if all(b[j] - a[j] > 1.0 for j in range(3)):
                inside.append((a, b))
        if len(inside) <= MOST_INSIDE:
            keep.append((lo, hi, inside))
    return keep


# Reads the invisible walls of a map from its map file.
def clip_block(name, csgo):
    bsp = os.path.join(csgo, 'maps', name + '.bsp')
    boxes = clip_boxes(bsp) if os.path.exists(bsp) else []
    rows = []
    for lo, hi, inside in boxes:
        nums = lo + hi + [len(inside)]
        for a, b in inside:
            nums += a + b
        rows.append(','.join(str(int(round(v))) for v in nums))
    lines = [START + ' from the map file: %d boxes. Each is the low corner' % len(rows),
             '// x, y, z, the high corner x, y, z, how many parts of walls are inside it,',
             '// then each of those the same way, low corner then high. Do not edit by hand.',
             'if ( !( "WU_CLIP" in getroottable() ) ) ::WU_CLIP <- {};',
             '::WU_CLIP[ "%s" ] <- [' % name]
    for i in range(0, len(rows), 4):
        lines.append('\t' + ', '.join(rows[i:i + 4]) + (',' if i + 4 < len(rows) else ''))
    lines.append('];')
    return '\n'.join(lines) + '\n', len(rows)


def main():
    csgo = sys.argv[1] if len(sys.argv) > 1 else 'C:/CSGO Project/csgo'
    for path in sorted(glob.glob(os.path.join(ASSETS, 'cs_walk_*.nut'))):
        name = os.path.basename(path)[len('cs_walk_'):-len('.nut')]
        text = open(path, encoding='utf-8', newline='').read()
        if START in text:
            text = text[:text.index(START)]
        block, count = clip_block(name, csgo)
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text + block)
        print('%-14s clip boxes %d' % (name, count))


if __name__ == '__main__':
    main()
