# Makes the pictures and the sound the clip maker adds to every clip:
#   outro_curtain.png  the dark panel with a bright slanted edge that sweeps in at the end
#   outro_logo.png     the CS:GO Project mark, name and website
#   intro_wipe.png     the blue panel that wipes the title card away at the start
#   intro_whoosh.wav   the short rush of air and soft thump that goes with that wipe
# Run again only if the branding changes. Needs Python with Pillow and numpy.
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ASSETS, OUT = sys.argv[1], sys.argv[2]
W, H = 1920, 1080
BG_TOP, BG_BOTTOM = (11, 14, 19), (15, 23, 42)
ACCENT = (78, 130, 255)
SLANT = 290          # how far the edge leans over the height of the picture
BAND = 96            # the bright band on the leading edge
CW = W + SLANT + BAND + 230   # curtain width

# Draws the end card of a clip.
def curtain():
    yy, xx = np.mgrid[0:H, 0:CW].astype(np.float32)
    edge = W + SLANT * (1 - yy / H)            # the leading edge at each row
    img = np.zeros((H, CW, 4), np.float32)
    t = (yy / H)[..., None]
    panel = np.array(BG_TOP, np.float32) * (1 - t) + np.array(BG_BOTTOM, np.float32) * t
    # a soft blue glow low in the middle of the panel, like the launcher's sign-in page
    glow = np.exp(-(((xx - W / 2) / 900) ** 2 + ((yy - H * 0.62) / 520) ** 2))[..., None]
    panel = panel + glow * np.array((10, 22, 60), np.float32)
    def cover(lo, hi):  # anti-aliased coverage of the strip lo <= x-edge < hi
        d = xx - edge
        return np.clip(d - lo + 0.5, 0, 1) * np.clip(hi - d + 0.5, 0, 1)
    solid = np.clip(edge - xx + 0.5, 0, 1)
    img[..., :3] = panel
    img[..., 3] = solid * 255
    for lo, hi, colour, alpha in ((0, BAND, ACCENT, 1.0), (BAND + 26, BAND + 40, (255, 255, 255), 0.92),
                                  (BAND + 70, BAND + 76, ACCENT, 0.8)):
        c = cover(lo, hi)[..., None] * alpha
        img[..., :3] = img[..., :3] * (1 - c) + np.array(colour, np.float32) * c
        img[..., 3] = np.maximum(img[..., 3], c[..., 0] * 255)
    # the band is brighter towards its front
    front = (cover(BAND * 0.55, BAND) * 0.35)[..., None]
    img[..., :3] = img[..., :3] * (1 - front) + 255 * front
    out = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), "RGBA")
    # a glow thrown back onto the panel by the band
    halo = Image.new("RGBA", (CW, H), (0, 0, 0, 0))
    ImageDraw.Draw(halo).polygon([(W + SLANT - 40, 0), (W + SLANT + 10, 0), (W + 10, H), (W - 40, H)], fill=ACCENT + (150,))
    halo = halo.filter(ImageFilter.GaussianBlur(38))
    base = Image.alpha_composite(Image.new("RGBA", (CW, H), (0, 0, 0, 0)), halo)
    mask = Image.fromarray((np.clip(img[..., 3], 0, 255)).astype(np.uint8))
    lit = Image.alpha_composite(out, Image.composite(halo, Image.new("RGBA", (CW, H), (0, 0, 0, 0)), mask))
    lit.putalpha(mask)
    lit.save(f"{OUT}/outro_curtain.png", optimize=True)

# Draws the logo for the clips.
def logo():
    card = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    mark = Image.open(f"{ASSETS}/MINIMALIST LOGO.png").convert("RGBA")
    size = 400
    mark = mark.resize((size, size), Image.LANCZOS)
    # the ink sits right of centre in the file (129 px clear on the left, 25 on the right, of 1024)
    shift = int((129 - 25) / 2 / 1024 * size)
    card.alpha_composite(mark, ((W - size) // 2 - shift, 190))
    d = ImageDraw.Draw(card)
    black = ImageFont.truetype(f"{ASSETS}/fonts/static/FrauncesSoft-Black.ttf", 118)
    a, b, gap = "CS:GO", "PROJECT", 34
    wa, wb = d.textlength(a, font=black), d.textlength(b, font=black)
    x = (W - (wa + gap + wb)) / 2
    y = 620
    d.text((x, y), a, font=black, fill=(245, 247, 252, 255))
    d.text((x + wa + gap, y), b, font=black, fill=ACCENT + (255,))
    d.rounded_rectangle([(W / 2 - 60, 792), (W / 2 + 60, 798)], 3, fill=ACCENT + (255,))
    small = ImageFont.truetype(f"{ASSETS}/fonts/static/FrauncesSoft-SemiBold.ttf", 44)
    site = "example.com"
    d.text(((W - d.textlength(site, font=small)) / 2, 830), site, font=small, fill=(170, 182, 205, 255))
    card.save(f"{OUT}/outro_logo.png", optimize=True)

# The wipe: a long blue panel with slanted ends that crosses the whole picture.
# For a moment in the middle it covers everything, and that is when the clip
# cuts from the title card to the highlight. The clip maker counts on these
# sizes (kWipeWidth and kWipeCoverAt in clip_maker.cpp).
WIPE_TRAIL, WIPE_CORE = 420, 2800
WIPE_W = WIPE_TRAIL + WIPE_CORE + 420

# Draws the wipe between two shots.
def wipe():
    yy, xx = np.mgrid[0:H, 0:WIPE_W].astype(np.float32)
    lean = SLANT * (1 - yy / H)
    left, right = WIPE_TRAIL + lean, WIPE_TRAIL + WIPE_CORE + lean
    img = np.zeros((H, WIPE_W, 4), np.float32)
    def strip(lo, hi):
        return np.clip(xx - lo + 0.5, 0, 1) * np.clip(hi - xx + 0.5, 0, 1)
    def paint(cover, colour, alpha=1.0):
        c = (cover * alpha)[..., None]
        img[..., :3] = img[..., :3] * (1 - c) + np.array(colour, np.float32) * c
        img[..., 3] = np.maximum(img[..., 3], c[..., 0] * 255)
    # the body: deep blue at the back, the project's blue at the front
    t = np.clip((xx - left) / WIPE_CORE, 0, 1)[..., None]
    body = np.array((20, 44, 130), np.float32) * (1 - t) + np.array(ACCENT, np.float32) * t
    core = strip(left, right)
    img[..., :3] = body
    img[..., 3] = core * 255
    # the front edge (right): a white band, then two thin stripes ahead of it
    paint(strip(right - 70, right), (255, 255, 255), 0.95)
    paint(strip(right + 28, right + 46), (255, 255, 255), 0.92)
    paint(strip(right + 78, right + 86), ACCENT, 0.9)
    # the back edge (left): a dark band and two thin stripes trailing behind
    paint(strip(left, left + 90), BG_BOTTOM, 1.0)
    paint(strip(left - 44, left - 26), ACCENT, 0.95)
    paint(strip(left - 86, left - 78), (255, 255, 255), 0.85)
    out = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), "RGBA")
    # the mark, in the part of the panel that is on screen when everything is covered
    cover_at = -((1920 - WIPE_TRAIL - WIPE_CORE) + (-WIPE_TRAIL - SLANT)) / 2   # how far left the panel sits then
    mark = Image.open(f"{ASSETS}/MINIMALIST LOGO.png").convert("RGBA").resize((520, 520), Image.LANCZOS)
    white = Image.new("RGBA", mark.size, (255, 255, 255, 255)); white.putalpha(mark.split()[-1])
    out.alpha_composite(white, (int(cover_at + 960 - 260 - 26), 280))
    out.save(f"{OUT}/intro_wipe.png", optimize=True)
    print("wipe width", WIPE_W, "covers everything when its left edge is at", -cover_at)

# Makes the sound that goes with it.
def whoosh():
    import wave
    rate, length, peak = 48000, 1.3, 0.62
    n = int(rate * length); t = np.arange(n) / rate
    rng = np.random.default_rng(7)
    out = np.zeros((n, 2))
    env = np.where(t < peak, np.exp((t - peak) * 7.0), np.exp(-(t - peak) * 9.0))
    cutoff = 300 + 5200 * np.where(t < peak, (t / peak) ** 2, np.exp(-(t - peak) * 5.0))
    for ch in range(2):
        noise = rng.standard_normal(n); y = np.zeros(n); lp = 0.0; hp = 0.0
        for i in range(n):   # a low-pass that opens up as the rush builds, then a gentle high-pass
            a = 1 - np.exp(-2 * np.pi * cutoff[i] / rate)
            lp += a * (noise[i] - lp); hp += 0.02 * (lp - hp); y[i] = lp - hp
        out[:, ch] = y * env
    out /= np.abs(out).max()
    tt = np.clip(t - peak, 0, None)
    thump = np.sin(2 * np.pi * (48 * tt + 30 * (1 - np.exp(-tt * 18)) / 18)) * np.exp(-tt * 11) * (t >= peak)
    mix = 0.62 * out + 0.75 * thump[:, None]
    mix *= 0.5 / np.abs(mix).max()          # peaks at half of full scale
    mix *= np.minimum(1, (length - t) / 0.05)[:, None]
    with wave.open(f"{OUT}/intro_whoosh.wav", "wb") as f:
        f.setnchannels(2); f.setsampwidth(2); f.setframerate(rate)
        f.writeframes((mix * 32767).astype("<i2").tobytes())

curtain()
logo()
wipe()
whoosh()
