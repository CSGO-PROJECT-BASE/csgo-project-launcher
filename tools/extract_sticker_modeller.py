#!/usr/bin/env python3
"""Copies the sticker model generator out of csgo_gc's client_stickers.cpp
into src/sticker_modeller_core.inc, so the launcher builds a placed sticker's
model with the game's very code (22 Oct 2026).

    python tools/extract_sticker_modeller.py <csgo_gc folder> src/sticker_modeller_core.inc

(the folder with client_stickers.cpp and sticker_placement.h)

    python tools/extract_sticker_modeller.py --check <csgo_gc folder> src/sticker_modeller_core.inc

changes nothing: it says whether the launcher's copy still matches the game's
code (answer 0), or has fallen behind (answer 1). build.bat runs it.

The game's code is taken function by function: everything the generator
reaches from ROOTS below, in the order the game file has it, word for word,
except the few calls into the game's model cache, which are pointed at the
launcher's files (sticker_modeller.cpp provides Shim*). Run it again whenever
client_stickers.cpp changes how a sticker is wrapped, and rebuild both.
"""
import json, re, sys

ROOTS = [
    # the gun and the slot's patch, from files, in the gun's bind pose
    'BindPoseOf', 'MenuBone', 'MenuBoneIndex', 'StockFrameOf', 'PlacedHalf', 'kSizeOverLargest',
    'LoadGunMeshUncached', 'GunTriangles', 'ModelPathOf',
    # where the sticker meets the gun (WrapFor's sums), the normals under it
    'SurfaceUnder', 'TightOffset', 'SmoothedNormalsUnder', 'ComputeSmoothedNormals',
    # the model (RunGenJob)
    'BuildPatchMesh', 'FinishPatch', 'ModelBoneOf', 'WritePatchMdl', 'WritePatchVvd', 'WritePatchVtx',
    'BakePatchAo', 'WriteDxt1Vtf', 'kBakeSize', 'kGenLiftPerSlot', 's_genLift', 'ModelHashFor',
    'kGeneratorVersion', 'GenJob', 'RunGenJob', 'AoCacheKey',
    # the settings WrapFor reads, as the game has them by default
    'kSlots', 's_snap', 's_tight', 'Cross', 'Add', 'Scale', 'Dot', 'Normalize', 'Read',
]
# provided by sticker_modeller.cpp instead
PROVIDED = {'WritePack', 'Readable', 'Writable', 'ReadGameFile', 'VFunc', 's_mdlCache', 'kMdlFind', 'kMdlRelease',
            'kMdlStudioHdr', 'kMdlVertexData', 'kMdlHardwareData',
            # charms (19 Dec 2026): the launcher makes stickers only, so the game's
            # charm code stays out. The few words of it inside the sticker code need
            # these names, and sticker_modeller.cpp has empty ones.
            'RunCharmJob', 'CharmMesh'}
CACHE_CALLS = [
    (r'VFunc<uint16_t\(__thiscall \*\)\(void \*, const char \*\)>\(s_mdlCache, kMdlFind\)\(s_mdlCache,\s*', 'ShimMdlFind('),
    (r'VFunc<const uint8_t \*\(__thiscall \*\)\(void \*, int\)>\(s_mdlCache, kMdlStudioHdr\)\(s_mdlCache,\s*', 'ShimMdlStudioHdr('),
    (r'VFunc<const uint8_t \*\(__thiscall \*\)\(void \*, int\)>\(s_mdlCache, kMdlVertexData\)\(s_mdlCache,\s*', 'ShimMdlVertexData('),
    (r'VFunc<void\(__thiscall \*\)\(void \*, int\)>\(s_mdlCache, kMdlRelease\)\(s_mdlCache,\s*', 'ShimMdlRelease('),
]


# Takes the words and comments out of a line of code.
def strip_code(line, state):
    out = ''
    j = 0
    while j < len(line):
        if state['c']:
            k = line.find('*/', j)
            if k < 0:
                return out
            state['c'] = False
            j = k + 2
            continue
        ch = line[j]
        if line.startswith('//', j):
            break
        if line.startswith('/*', j):
            state['c'] = True
            j += 2
            continue
        if ch in '"\'':
            q = ch
            j += 1
            while j < len(line) and line[j] != q:
                if line[j] == '\\':
                    j += 1
                j += 1
            j += 1
            out += ' '
            continue
        out += ch
        j += 1
    return out


def no_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    text = re.sub(r'"(\\.|[^"\\])*"', '""', text)
    return re.sub(r"'(\\.|[^'\\])*'", "''", text)


def split(src):
    start = next(i for i, l in enumerate(src) if l.startswith('namespace') and i > 100) + 2
    end = next(i for i, l in enumerate(src) if l.startswith('} // namespace'))
    items, cur, depth, seen, state = [], [], 0, False, {'c': False}
    for n in range(start, end):
        line = src[n]
        cur.append(n)
        code = strip_code(line, state)
        if line.lstrip().startswith('#'):
            continue
        if code.strip():
            seen = True
        depth += code.count('{') - code.count('}')
        if depth == 0 and seen and code.rstrip().endswith((';', '}')):
            items.append((cur[0], cur[-1]))
            cur, seen = [], False
    return items


def describe(src, a, b):
    code = no_comments('\n'.join(src[a:b + 1]))
    code = '\n'.join(l for l in code.split('\n') if not l.lstrip().startswith('#'))
    head = re.split(r'[{=;]', code, maxsplit=1)[0].strip()
    # "std::unordered_map<std::string, Map> x" is called x, not string
    if not head.startswith(('template', 'using')):
        while re.search(r'<[^<>()]*>', head):
            head = re.sub(r'<[^<>()]*>', ' ', head)
    names = []
    m = re.match(r'(template\s*<[^>]*>\s*)?(struct|class|enum class|enum|union)\s+(\w+)', head)
    if m:
        names = [m.group(3)]
    elif head.startswith('using'):
        m = re.match(r'using\s+(\w+)', head)
        names = [m.group(1)] if m else []
    elif '(' in head:
        ids = re.findall(r'[A-Za-z_]\w*', head.split('(')[0])
        names = ids[-1:]
    else:
        ids = re.findall(r'[A-Za-z_]\w*', head.split('[')[0])
        names = ids[-1:]
        if ',' in head:
            for part in head.split(',')[1:]:
                ids = re.findall(r'[A-Za-z_]\w*', part.split('[')[0])
                names += ids[-1:]
    return names, set(re.findall(r'[A-Za-z_]\w*', code))


# the placement limits the generator reads, from the game's sticker_placement.h
CONSTANTS = ['Slots', 'SizeMin', 'SizeMax']


def main():
    args = [a for a in sys.argv[1:] if a != '--check']
    folder, out_path = args
    # The game's file is kept in parts since 19 Dec 2026: the GC's own tool puts
    # it back together. (The line numbers written out are the joined file's.)
    sys.path.insert(0, folder + '/tools')
    import join_parts
    src = join_parts.joined('client_stickers', folder).decode('utf-8').replace('\r\n', '\n').split('\n')
    header = open(folder + '/sticker_placement.h', encoding='utf-8').read().replace('\r\n', '\n')
    items = split(src)
    described = [describe(src, a, b) for a, b in items]
    by_name = {}
    for index, (names, _) in enumerate(described):
        for name in names:
            by_name.setdefault(name, []).append(index)
    wanted, queue, done = set(), list(ROOTS), set()
    while queue:
        name = queue.pop()
        if name in done or name in PROVIDED:
            continue
        done.add(name)
        for index in by_name.get(name, []):
            if index not in wanted:
                wanted.add(index)
                queue.extend(t for t in described[index][1] if t in by_name and t not in done)
    missing = [r for r in ROOTS if r not in by_name]
    if missing:
        sys.exit('not found in the game file: ' + ', '.join(missing))
    out = ['// GENERATED by tools/extract_sticker_modeller.py from csgo_gc\'s client_stickers.cpp.',
           '// Do not edit: change the game\'s code and run the script again.',
           '// %d pieces of the game\'s code, in its order.' % len(wanted), '']
    out.append('namespace StickerPlacement // sticker_placement.h')
    out.append('{')
    for name in CONSTANTS:
        m = re.search(r'^constexpr [^\n]*\b%s = [^\n]*;' % name, header, flags=re.M)
        if not m:
            sys.exit('sticker_placement.h has no ' + name)
        out.append(m.group(0))
    out.append('} // namespace StickerPlacement')
    out.append('')
    for index in sorted(wanted):
        a, b = items[index]
        text = '\n'.join(src[a:b + 1])
        for pattern, repl in CACHE_CALLS:
            text = re.sub(pattern, repl, text)
        if re.search(r'\bVFunc\b', no_comments(text)):
            sys.exit('a game call left in %s (line %d)' % (','.join(described[index][0]), a + 1))
        out.append('// client_stickers.cpp:%d' % (a + 1))
        out.append(text)
    text = '\n'.join(out) + '\n'
    if '--check' in sys.argv:
        # where a piece sits in the game's file does not matter, only what it says
        plain = lambda t: re.sub(r'(?m)^// (client_stickers\.cpp:\d+|\d+ pieces .*)$', '', t)
        if plain(open(out_path, encoding='utf-8').read()) != plain(text):
            print("The launcher's sticker code is behind the game's. Stickers may sit differently in the launcher "
                  'than in the game. Run tools/extract_sticker_modeller.py to refresh it.')
            sys.exit(1)
        print("The launcher's sticker code matches the game's.")
        return
    open(out_path, 'w', encoding='utf-8', newline='\r\n').write(text)
    print('%s: %d pieces, %d lines' % (out_path, len(wanted), sum(b - a + 1 for i in wanted for a, b in [items[i]])))


if __name__ == '__main__':
    main()
