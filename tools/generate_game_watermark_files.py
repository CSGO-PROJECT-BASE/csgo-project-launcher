#!/usr/bin/env python3
"""Make include/csgo_project/game_watermark_files.hpp: the in-game
watermark's files (script, style sheet, layout panel and two fonts), built
into the launcher so it can put them into the game before every start
(src/game_watermark.cpp).

    python tools/generate_game_watermark_files.py           write the header
    python tools/generate_game_watermark_files.py --check   fail if it is stale

The files live in assets/game_watermark. The fonts there are made by
assets/game_watermark/make_fonts.py from assets/fonts.

Stored as byte arrays rather than strings: MSVC cannot hold a string literal
over about 64 KB, but an array of numbers has no such limit.
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, 'assets', 'game_watermark')
OUTPUT = os.path.join(ROOT, 'include', 'csgo_project', 'game_watermark_files.hpp')

FILES = [
    ('kScript', 'cs_watermark.js'),
    ('kStyle', 'cs_watermark.css'),
    ('kPanel', 'watermark_panel.xml'),
    ('kFontWordmark', 'csgoproject-brand.ttf'),
    ('kFontName', 'csgoproject-text.ttf'),
]


def as_array(name, data):
    lines = []
    for i in range(0, len(data), 24):
        lines.append('    ' + ','.join(str(b) for b in data[i:i + 24]) + ',')
    return 'inline const unsigned char %s[] = {\n%s\n};' % (name, '\n'.join(lines))


def build():
    parts = [
        '#pragma once',
        '',
        '// Made by tools/generate_game_watermark_files.py from assets/game_watermark.',
        '// Do not edit by hand: change the files there and run the script again.',
        '',
        'namespace cs {',
        'namespace game_watermark_files {',
        '',
    ]
    for name, filename in FILES:
        data = open(os.path.join(SOURCE, filename), 'rb').read()
        if not data:
            raise SystemExit('%s is empty' % filename)
        parts.append('// %s (%d bytes)' % (filename, len(data)))
        parts.append(as_array(name, data))
        parts.append('')
    parts += ['} // namespace game_watermark_files', '} // namespace cs', '']
    return '\n'.join(parts)


def main():
    text = build()
    if '--check' in sys.argv[1:]:
        current = open(OUTPUT, encoding='utf-8').read() if os.path.exists(OUTPUT) else ''
        if current != text:
            print('%s is out of date; run tools/generate_game_watermark_files.py' % OUTPUT)
            return 1
        print('game_watermark_files.hpp is up to date')
        return 0
    with open(OUTPUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    print('wrote %s' % OUTPUT)
    return 0


if __name__ == '__main__':
    sys.exit(main())
