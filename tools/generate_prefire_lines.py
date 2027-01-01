"""Writes assets/game_routine/cs_lines_<map>.nut: every made Prefires route's spots,
and the owner's own routes with their extra spots (route "own:<name>"), worked out once
before the update (23 Dec 2026), so the game only reads them.

Worked out IN THE GAME with tools/warmup_game/lines_game.nut (see tools/warmup_game/READ ME.txt),
its LINE rows saved as <out folder>/lines_<map>.txt. Not the rig: its spots differ from the game's.
then, from the launcher folder:
    python tools/generate_prefire_lines.py <out folder>
and then tools/generate_game_routine_files.py as usual.

Each file keeps a fingerprint of the files the spots come from. When any of them
changes, generate_game_routine_files.py refuses the old file: make them again in the game.
"""
import glob
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.path.join(HERE, '..', 'assets', 'game_routine')
SCRIPTS = ['020_helpers.nut', '050_floor_line.nut', '060_choosing_spots.nut']


def fingerprint(name):
    """The files a map's spots come from, in a fixed order."""
    h = hashlib.sha256()
    for path in [os.path.join(SOURCE, 'cs_map_%s.nut' % name), os.path.join(SOURCE, 'cs_walk_%s.nut' % name),
                 os.path.join(SOURCE, 'cs_prefire_%s.nut' % name)] + \
            [os.path.join(SOURCE, 'cs_routine', s) for s in SCRIPTS]:
        if os.path.exists(path):
            h.update(os.path.basename(path).encode('utf-8'))
            h.update(open(path, 'rb').read().replace(b'\r\n', b'\n'))
    return h.hexdigest()[:16]


def quote(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


# Works out where each prefire bot stands.
def main(folder):
    made = 0
    for path in sorted(glob.glob(os.path.join(folder, 'lines_*.txt'))):
        name = os.path.basename(path)[len('lines_'):-len('.txt')]
        rows = []
        total = None
        for line in open(path, encoding='utf-8', errors='replace'):
            line = line.strip()
            if line.startswith('lines '):
                total = int(line.split()[1])
            if not line.startswith('LINE|'):
                continue
            parts = line.split('|')
            if len(parts) not in (5, 6):
                print('%s: a line with %d parts, stopped' % (path, len(parts)))
                return 1
            route, side, check, spots = parts[1], parts[2], parts[3], parts[-1]
            # most: the most bots the soft limit can have out at once on this route (made routes).
            most = ', most = %d' % int(parts[4]) if len(parts) == 6 else ''
            out = []
            for s in spots.split(';'):
                if s:
                    x, y, z, at = s.split(',')
                    out.append('[%s,%s,%s,%d]' % (x, y, z, int(at)))
            rows.append('\t{ route = %s, side = %s, check = %s%s, spots = [ %s ] },' % (
                quote(route), quote(side), quote(check), most, ','.join(out)))
        if total is None or total != len(rows):
            print('%s: the tool did not finish (%s of %s routes), stopped' % (path, len(rows), total))
            return 1
        text = ['// Made by tools/generate_prefire_lines.py in the game (tools/warmup_game/lines_game.nut). Do not edit by hand.',
                '// Every made Prefires route\'s spots, and the owner\'s own routes with their extra spots, worked out before the update (23 Dec 2026).',
                '// fingerprint %s' % fingerprint(name),
                '::WU_MAPS[ %s ].lines <- [' % quote(name)] + rows + ['];', '']
        out_path = os.path.join(SOURCE, 'cs_lines_%s.nut' % name)
        open(out_path, 'w', encoding='utf-8', newline='\n').write('\n'.join(text))
        print('wrote %s (%d routes)' % (out_path, len(rows)))
        made += 1
    if made == 0:
        print('no lines_<map>.txt in %s' % folder)
        return 1
    return 0


if __name__ == '__main__':
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(main(sys.argv[1]))
