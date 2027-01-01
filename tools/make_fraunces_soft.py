#!/usr/bin/env python3
"""Makes every CS:GO Project font file from Google's Fraunces.

Fraunces has four settings built in. We fix two of them for good:
  SOFT = 100  the soft, rounded look picked on 29 Sep 2026
  WONK = 0    no leaning "wonky" letters
and keep the other two where we can:
  wght        the weight, 100 (thin) to 900 (black)
  opsz        the optical size: letters open up and get sturdier when small

What it writes, into assets/fonts next to this tools folder:
  FrauncesSoft-Variable.ttf     the launcher and website font (weight and size
                                still adjustable, every letter Fraunces has,
                                plus equal-width figures for tabular-nums)
  static/FrauncesSoft-*.ttf      fixed weights for things that cannot use an
                                adjustable font: the installer (Windows GDI),
                                the Discord bot's picture cards (Pillow) and
                                the in-game watermark (the game's own renderer)

The source file is assets/fonts/source/Fraunces[SOFT,WONK,opsz,wght].ttf,
straight from github.com/google/fonts (ofl/fraunces). The licence is the SIL
Open Font Licence 1.1 with no reserved font name, so the renamed copies are
allowed; its text is assets/fonts/OFL-Fraunces.txt.

    python tools/make_fraunces_soft.py
Needs: pip install fonttools
"""
import os
import sys
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS = os.path.join(ROOT, 'assets', 'fonts')
SOURCE = os.path.join(FONTS, 'source', 'Fraunces[SOFT,WONK,opsz,wght].ttf')
VARIABLE = 'FrauncesSoft-Variable.ttf'
FAMILY = 'Fraunces Soft'

# name, weight, optical size, GDI family, GDI style.
# Windows GDI groups Regular and Bold under one family name and gives every
# other weight a family of its own ("Fraunces Soft Medium"), which is how the
# installer asks for them. The optical size is the size the file is mostly
# drawn at: 14 for small text, 28 for the big wordmarks.
STATICS = [
    ('Regular',   400, 14, FAMILY,              'Regular'),
    ('Medium',    500, 14, FAMILY + ' Medium',  'Regular'),
    ('SemiBold',  600, 14, FAMILY + ' SemiBold', 'Regular'),
    ('Bold',      700, 14, FAMILY,              'Bold'),
    ('ExtraBold', 800, 14, FAMILY + ' ExtraBold', 'Regular'),
    ('Black',     900, 28, FAMILY + ' Black',   'Regular'),
    ('Display-Bold', 700, 28, FAMILY + ' Display', 'Bold'),
]


def set_name(font, name_id, value):
    table = font['name']
    table.removeNames(nameID=name_id)
    if value is not None:
        table.setName(value, name_id, 3, 1, 0x409)
        table.setName(value, name_id, 1, 0, 0)


def rename(font, family, style, typo_family=None, typo_style=None):
    set_name(font, 1, family)
    set_name(font, 2, style)
    set_name(font, 4, family if style == 'Regular' else '%s %s' % (family, style))
    set_name(font, 6, ('%s-%s' % (family, style)).replace(' ', ''))
    set_name(font, 16, typo_family)
    set_name(font, 17, typo_style)
    set_name(font, 3, '%s;%s;CS:GO Project' % (family, style))
    # The variations name prefix would still say "Fraunces".
    font['name'].removeNames(nameID=25)


DIGITS = '0123456789'


def add_tabular_figures(font):
    """Adds equal-width copies of the figures 0-9, switched on by the
    tabular-nums setting (the OpenType "tnum" feature).

    Fraunces only has figures of different widths, so a count-down such as
    0:12 -> 0:11 wobbles and columns of numbers do not line up. The launcher
    asks for tabular-nums wherever numbers change or stack. Each copy is the
    original figure centred in the width of the 0, at every weight and size:
    the centring offset and the width follow the same variation data as the
    originals, so nothing is guessed.
    """
    from fontTools.ttLib.tables import _g_l_y_f, otTables
    from fontTools.ttLib.tables.TupleVariation import TupleVariation
    from fontTools.otlLib.builder import buildSingleSubstSubtable

    glyf = font['glyf']
    hmtx = font['hmtx']
    gvar = font['gvar'].variations
    cmap = font.getBestCmap()
    names = [cmap[ord(d)] for d in DIGITS]

    def phantom_deltas(name):
        # {region: (left dx, advance change)} for a glyph's own variations
        glyph = glyf[name]
        n = len(glyph.getCoordinates(glyf)[0])
        out = {}
        for tv in gvar.get(name, []):
            ph = tv.coordinates[n:n + 2]
            left = ph[0][0] if ph[0] is not None else 0
            right = ph[1][0] if ph[1] is not None else 0
            key = tuple(sorted(tv.axes.items()))
            l0, a0 = out.get(key, (0, 0))
            out[key] = (l0 + left, a0 + right - left)
        return out

    zero_adv = hmtx[names[0]][0]
    zero_var = phantom_deltas(names[0])
    order = list(font.getGlyphOrder())
    mapping = {}
    for name in names:
        new = name + '.tf'
        adv, lsb = hmtx[name]
        offset = round((zero_adv - adv) / 2)
        comp = _g_l_y_f.GlyphComponent()
        comp.glyphName = name
        comp.x, comp.y = offset, 0
        comp.flags = 0
        glyph = _g_l_y_f.Glyph()
        glyph.numberOfContours = -1
        glyph.components = [comp]
        glyf.glyphs[new] = glyph
        order.append(new)
        hmtx.metrics[new] = (zero_adv, lsb + offset)

        own = phantom_deltas(name)
        variations = []
        for key in sorted(set(zero_var) | set(own)):
            z_left, z_adv = zero_var.get(key, (0, 0))
            g_left, g_adv = own.get(key, (0, 0))
            dx = (z_adv - g_adv) / 2 - g_left
            coords = [(round(dx), 0), (0, 0), (round(z_adv), 0), (0, 0), (0, 0)]
            variations.append(TupleVariation(dict(key), coords))
        gvar[new] = variations
        mapping[name] = new

    font.setGlyphOrder(order)
    glyf.glyphOrder = order
    # Widths now come from the glyph data itself (HVAR would need rebuilding
    # for the new glyphs, and every renderer falls back to the glyph data).
    if 'HVAR' in font:
        del font['HVAR']
    if 'post' in font and hasattr(font['post'], 'extraNames'):
        font['post'].formatType = 2.0

    gsub = font['GSUB'].table
    lookup = otTables.Lookup()
    lookup.LookupType = 1
    lookup.LookupFlag = 0
    lookup.SubTable = [buildSingleSubstSubtable(mapping)]
    lookup.SubTableCount = 1
    gsub.LookupList.Lookup.append(lookup)
    gsub.LookupList.LookupCount = len(gsub.LookupList.Lookup)
    feature = otTables.Feature()
    feature.FeatureParams = None
    feature.LookupListIndex = [len(gsub.LookupList.Lookup) - 1]
    feature.LookupCount = 1
    record = otTables.FeatureRecord()
    record.FeatureTag = 'tnum'
    record.Feature = feature
    # "tnum" sorts after every tag Fraunces already has, so adding it at the
    # end keeps the list in order and no existing index moves.
    assert all(r.FeatureTag < 'tnum' for r in gsub.FeatureList.FeatureRecord)
    gsub.FeatureList.FeatureRecord.append(record)
    gsub.FeatureList.FeatureCount = len(gsub.FeatureList.FeatureRecord)
    index = gsub.FeatureList.FeatureCount - 1
    for script in gsub.ScriptList.ScriptRecord:
        systems = [script.Script.DefaultLangSys] + [r.LangSys for r in script.Script.LangSysRecord]
        for ls in systems:
            if ls is not None:
                ls.FeatureIndex.append(index)
                ls.FeatureCount = len(ls.FeatureIndex)


def soft(font):
    return instancer.instantiateVariableFont(font, {'SOFT': 100, 'WONK': 0}, updateFontNames=False)


# Makes the round version of the Fraunces font.
def main():
    if not os.path.exists(SOURCE):
        sys.exit('Missing %s' % SOURCE)
    os.makedirs(os.path.join(FONTS, 'static'), exist_ok=True)

    # The adjustable file: weight and optical size kept.
    var = soft(TTFont(SOURCE))
    add_tabular_figures(var)
    rename(var, FAMILY, 'Regular')
    out = os.path.join(FONTS, VARIABLE)
    var.save(out)
    print('wrote', os.path.relpath(out, ROOT), os.path.getsize(out), 'bytes')
    out_variable = out

    for name, weight, opsz, gdi_family, gdi_style in STATICS:
        font = instancer.instantiateVariableFont(
            TTFont(out_variable), {'wght': weight, 'opsz': opsz}, updateFontNames=False)
        typo_style = name.replace('Display-', '')
        rename(font, gdi_family, gdi_style,
               typo_family=FAMILY + (' Display' if name.startswith('Display') else ''),
               typo_style=typo_style)
        os2 = font['OS/2']
        os2.usWeightClass = weight
        bold = gdi_style == 'Bold'
        # fsSelection: bit 0 italic, bit 5 bold, bit 6 regular
        os2.fsSelection = (os2.fsSelection & ~0x61) | (0x20 if bold else 0x40)
        font['head'].macStyle = 1 if bold else 0
        for table in ('STAT', 'fvar', 'avar', 'gvar', 'HVAR', 'MVAR'):
            if table in font:
                del font[table]
        out = os.path.join(FONTS, 'static', 'FrauncesSoft-%s.ttf' % name)
        font.save(out)
        print('wrote', os.path.relpath(out, ROOT), os.path.getsize(out), 'bytes')


if __name__ == '__main__':
    main()
