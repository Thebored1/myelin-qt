"""Fonts for drawing: Jost, League Spartan and Outfit (all OFL) set to extra bold, plus copies whose j is
Futura's (a straight stem that only drops lower), which is what mid-century books use for bold vectors.
Needs fonttools. Usage: fonts.py <folder with the variable fonts from github.com/google/fonts>"""
import copy, os, sys
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables._g_l_y_f import GlyphCoordinates
from fontTools.varLib.instancer import instantiateVariableFont
L = os.path.expanduser(os.environ.get("FORMULA_LAB", "~/formula-lab")) + "/fonts/"
def rename(font, name):
    for r in font["name"].names:
        if r.nameID in (1, 4, 6, 16): r.string = name
for source, weight, name in (("Jost[wght].ttf", 800, "VecA"), ("LeagueSpartan[wght].ttf", 800, "VecB"), ("Outfit[wght].ttf", 800, "VecC"), ("Jost[wght].ttf", 400, "SansA")):
    font = instantiateVariableFont(TTFont(os.path.join(sys.argv[1], source)), {"wght": weight}); rename(font, name); font.save(L + name + ".ttf")
for source, name, drop in (("VecA", "FutA", .20), ("VecB", "FutB", .21), ("VecC", "FutC", .17), ("VecA", "FutD", .14)):
    font = TTFont(L + source + ".ttf"); glyphs, cmap, unit = font["glyf"], font.getBestCmap(), font["head"].unitsPerEm
    i, j = cmap[ord("i")], cmap[ord("j")]; g = copy.deepcopy(glyphs[i])
    g.coordinates = GlyphCoordinates([(x, y - int(drop * unit) if y == 0 else y) for x, y in g.coordinates]); g.program.fromBytecode(b"")
    glyphs[j] = g; g.recalcBounds(glyphs); font["hmtx"][j] = font["hmtx"][i]
    for t in ("GSUB", "GPOS", "kern", "fpgm", "prep", "cvt "):
        if t in font: del font[t]
    rename(font, name); font.save(L + name + ".ttf")
