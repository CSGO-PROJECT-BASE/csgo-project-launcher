"""Makes the two watermark fonts for the game's interface folder.

The game's interface (Panorama) finds fonts through its own fontconfig, which
only loads files whose names contain one of the <fontpattern> entries in
csgo/panorama/fonts/fonts.conf. Both files are named csgoproject-*.ttf and
fonts.conf gets <fontpattern>csgoproject</fontpattern>.

Both come from Fraunces Soft, the launcher's font (29 Sep 2026), made by
tools/make_fraunces_soft.py. The game cannot use an adjustable font, so each
is fixed at one weight and one optical size:

- csgoproject-brand.ttf, family "CSBrand": weight 700 drawn for about
  24px, cut down to the letters of CS:GO PROJECT.
- csgoproject-text.ttf, family "CSText": weight 700 drawn for about 14px,
  every letter kept (any player name).

One-word family names, because the interface's style sheets do not match a
family name written in quotes (29 Sep 2026: 'CS Wordmark' fell back to the
game's own font even though the font had loaded). New file names too (the
old ones were csgoproject-wordmark.ttf and csgoproject-creato-bold.ttf)
so the game's font cache cannot keep the old letters under a known name; the
launcher and GC/tools/pbin_watermark.py delete the old files.

Fraunces uses the SIL Open Font Licence with no reserved name, so renamed,
cut-down copies are allowed. Copyright lines are kept.

    python make_fonts.py <launcher assets/fonts folder>
Needs: pip install fonttools
"""
import sys
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer
from fontTools import subset


def rename(font, family):
    for r in font['name'].names:
        if r.nameID in (1, 4, 16): r.string = family
        elif r.nameID in (2, 17): r.string = 'Regular'
        elif r.nameID == 6: r.string = family.replace(' ', '')
    font['name'].removeNames(nameID=25)


def fixed(src, weight, opsz, family):
    font = instancer.instantiateVariableFont(TTFont(src + '/FrauncesSoft-Variable.ttf'),
                                             {'wght': weight, 'opsz': opsz}, updateFontNames=False)
    for table in ('STAT', 'fvar', 'avar', 'gvar', 'HVAR', 'MVAR'):
        if table in font:
            del font[table]
    rename(font, family)
    # The only style of its family, so it is marked as the family's normal
    # weight and the style sheet asks for normal. Asking for bold from a family
    # with no bold makes the renderer thicken it a second time.
    font['OS/2'].usWeightClass = 400
    font['OS/2'].fsSelection = (font['OS/2'].fsSelection & ~0x21) | 0x40
    font['head'].macStyle = 0
    return font


src = sys.argv[1]
brand = fixed(src, 700, 24, 'CSBrand')
opts = subset.Options(); opts.name_IDs = ['*']; opts.name_languages = ['*']; opts.notdef_outline = True
opts.layout_features = ['kern', 'liga']
sub = subset.Subsetter(opts); sub.populate(text='CS:GO PROJECT'); sub.subset(brand)
brand.save('csgoproject-brand.ttf')

text = fixed(src, 700, 14, 'CSText')
text.save('csgoproject-text.ttf')

for f in ('csgoproject-brand.ttf', 'csgoproject-text.ttf'):
    t = TTFont(f)
    print(f, len(t.getGlyphOrder()), 'glyphs', [r.toUnicode() for r in t['name'].names if r.nameID == 1 and r.platformID == 3])
