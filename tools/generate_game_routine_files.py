#!/usr/bin/env python3
"""Make include/csgo_project/game_routine_files.hpp: the warm-up routine
script and the map data its modes use, built into the launcher so it can put
them into the game whenever a routine is started (src/warmup_routines.cpp).

    python tools/generate_game_routine_files.py           write the header
    python tools/generate_game_routine_files.py --check   fail if it is stale
    python tools/generate_game_routine_files.py --joined cs_routine.nut
                                                          write the routine script
                                                          as the game gets it, for
                                                          check_warmup_scripts.py

The routine script is one file in the game, cs_routine.nut, but is kept here as
one file per feature in assets/game_routine/cs_routine (split up on 19 Dec 2026).
They are joined in name order, with nothing added between them, so the numbers in
front of the names matter: all of it sits inside one "if" that opens in the first
part and closes in the last. A line number the game reports is a line of the
joined script.

The files live in assets/game_routine. The map files there (cs_map_<map>.nut:
routes, holds and spots) are made by tools/generate_warmup_maps.py, and the
NADR grenade lineups (cs_nades_<map>.nut) by tools/nade_lineups/make_lineups.py,
and the places people play (cs_walk_<map>.nut) by tools/generate_walk_spots.py.
the owner's own prefire routes (cs_prefire_<map>.nut, by tools/generate_prefire_routes.py)
are added to the end of their map's data.
"""
import glob
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, 'assets', 'game_routine')
OUTPUT = os.path.join(ROOT, 'include', 'csgo_project', 'game_routine_files.hpp')


def saved_lines_fingerprint(name):
    """The same fingerprint tools/generate_prefire_lines.py writes."""
    import importlib.util
    spec = importlib.util.spec_from_file_location('generate_prefire_lines',
                                                  os.path.join(os.path.dirname(os.path.abspath(__file__)), 'generate_prefire_lines.py'))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.fingerprint(name)


def as_array(name, data):
    lines = []
    for i in range(0, len(data), 24):
        lines.append('    ' + ','.join(str(b) for b in data[i:i + 24]) + ',')
    return 'inline const unsigned char %s[] = {\n%s\n};' % (name, '\n'.join(lines))


def routine_script():
    parts = sorted(glob.glob(os.path.join(SOURCE, 'cs_routine', '*.nut')))
    if not parts:
        sys.exit('no parts found in assets/game_routine/cs_routine')
    return b''.join(open(path, 'rb').read() for path in parts)


def build():
    parts = [
        '#pragma once',
        '',
        '// Made by tools/generate_game_routine_files.py from assets/game_routine.',
        '// Do not edit by hand: change the files there and run the script again.',
        '',
        '#include <cstddef>',
        '',
        'namespace cs {',
        'namespace game_routine_files {',
        '',
    ]
    engine = routine_script()
    parts.append('// cs_routine.nut (%d bytes)' % len(engine))
    parts.append(as_array('kEngine', engine))
    parts.append('')
    kick = open(os.path.join(SOURCE, 'cs_routine_kick.nut'), 'rb').read()
    parts.append('// cs_routine_kick.nut (%d bytes)' % len(kick))
    parts.append(as_array('kKick', kick))
    parts.append('')
    table = []
    for path in sorted(glob.glob(os.path.join(SOURCE, 'cs_map_*.nut'))):
        name = os.path.basename(path)[len('cs_map_'):-len('.nut')]
        data = open(path, 'rb').read()
        text = data.decode('utf-8')
        routes = text[text.find('routes = ['):text.find('holds = [')].count('pts = [')
        # the owner's own prefire routes (22 Dec 2026, tools/generate_prefire_routes.py)
        # go on the end of the map's data, as ::WU_MAPS[map].prefire.
        extra = os.path.join(SOURCE, 'cs_prefire_%s.nut' % name)
        if os.path.exists(extra):
            data = data + open(extra, 'rb').read()
        # The made routes' Prefires spots, worked out on the rig (23 Dec 2026,
        # tools/generate_prefire_lines.py), as ::WU_MAPS[map].lines. A file made
        # from older map, walk or spot-picking files is refused: the game would
        # still play (it works the spots out itself), but slower to start.
        lines = os.path.join(SOURCE, 'cs_lines_%s.nut' % name)
        if os.path.exists(lines):
            body = open(lines, 'rb').read()
            have = [l for l in body.decode('utf-8').splitlines() if l.startswith('// fingerprint ')]
            want = saved_lines_fingerprint(name)
            if not have or have[0].split()[-1] != want:
                sys.exit('cs_lines_%s.nut is out of date (made from older map, walk or spot files). '
                         'Make them again in the game: tools/warmup_game/READ ME.txt.' % name)
            data = data + body
        holds = text[text.find('holds = ['):text.find('spots = {')].count('enemies = [')
        ident = 'kMap_' + name
        parts.append('// cs_map_%s.nut (%d bytes, %d routes, %d holds)' % (name, len(data), routes, holds))
        parts.append(as_array(ident, data))
        parts.append('')
        table.append('    {"%s", %s, sizeof(%s), %d, %d},' % (name, ident, ident, routes, holds))
    parts.append('struct MapFile {')
    parts.append('    const char* map;')
    parts.append('    const unsigned char* data;')
    parts.append('    std::size_t size;')
    parts.append('    int routes; // routes for the route modes (Prefire, Angle Trainer ...)')
    parts.append('    int holds;  // spots to hold for the hold modes (Quickfire, AWP Hold ...)')
    parts.append('};')
    parts.append('')
    parts.append('// The maps the training modes have data for.')
    parts.append('inline const MapFile kMapFiles[] = {')
    parts.extend(table)
    parts.append('};')
    parts.append('')
    table = []
    for path in sorted(glob.glob(os.path.join(SOURCE, 'cs_nades_*.nut'))):
        name = os.path.basename(path)[len('cs_nades_'):-len('.nut')]
        data = open(path, 'rb').read()
        count = data.decode('utf-8').count('stand = [')
        ident = 'kNades_' + name
        parts.append('// cs_nades_%s.nut (%d bytes, %d lineups)' % (name, len(data), count))
        parts.append(as_array(ident, data))
        parts.append('')
        table.append('    {"%s", %s, sizeof(%s), %d},' % (name, ident, ident, count))
    parts.append('struct NadeFile {')
    parts.append('    const char* map;')
    parts.append('    const unsigned char* data;')
    parts.append('    std::size_t size;')
    parts.append('    int lineups; // ready-made grenade lineups for NADR')
    parts.append('};')
    parts.append('')
    parts.append('// The maps NADR has ready-made lineups for.')
    parts.append('inline const NadeFile kNadeFiles[] = {')
    parts.extend(table)
    parts.append('};')
    parts.append('')
    table = []
    for path in sorted(glob.glob(os.path.join(SOURCE, 'cs_walk_*.nut'))):
        name = os.path.basename(path)[len('cs_walk_'):-len('.nut')]
        data = open(path, 'rb').read()
        ident = 'kWalk_' + name
        parts.append('// cs_walk_%s.nut (%d bytes)' % (name, len(data)))
        parts.append(as_array(ident, data))
        parts.append('')
        table.append('    {"%s", %s, sizeof(%s)},' % (name, ident, ident))
    parts.append('struct WalkFile {')
    parts.append('    const char* map;')
    parts.append('    const unsigned char* data;')
    parts.append('    std::size_t size;')
    parts.append('};')
    parts.append('')
    parts.append('// Where bots come up in Walking Deathmatch, and where you come back after a death.')
    parts.append('inline const WalkFile kWalkFiles[] = {')
    parts.extend(table)
    parts.append('};')
    parts += ['', '} // namespace game_routine_files', '} // namespace cs', '']
    return '\n'.join(parts)


def main():
    if '--joined' in sys.argv[1:]:
        target = sys.argv[sys.argv.index('--joined') + 1]
        with open(target, 'wb') as out:
            out.write(routine_script())
        print('wrote ' + target)
        return 0
    text = build()
    if '--check' in sys.argv[1:]:
        current = open(OUTPUT, encoding='utf-8').read() if os.path.exists(OUTPUT) else ''
        if current != text:
            print('%s is out of date; run tools/generate_game_routine_files.py' % OUTPUT)
            return 1
        print('game_routine_files.hpp is up to date')
        return 0
    with open(OUTPUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    print('wrote %s' % OUTPUT)
    return 0


if __name__ == '__main__':
    sys.exit(main())
