#!/usr/bin/env python3
"""skin.py - draws MooPhon's panel and writes the hand-written touch skin into skins/.

    py skin.py        needs Pillow, numpy, the MPC Plugin SDK and build/params.json (build once first);
                      then build again: build.py copies skins/ as it is and adds the MPE page.

Look: the user's own panel design (art-src/panel_concept.webp) - an asphalt-grey panel with the yellow striped
logo, turquoise and yellow scale rings, silver knobs (art-src/knob_main.webp), a black OLED with a white pixel
font, five small white buttons (type buttons; POLY SYNC KEY on every tab) and ten faders (art-src/fader_*.png).

Every MPC tab is the whole panel. The left part (eight knobs) is the same on every tab; the OLED,
the buttons and the ten faders follow the tab. The reference hardware shows five values per screen page; here two
such fives sit side by side, each fader under its OLED column, each half of the OLED one subject (LAYOUT):
SPACE / IMPACT (the first), M1 / M2, M3 / MOD, FX1 / FX2, FILTER / AMP, VOICE / PLAY, MPE (every MPE control and
a live pad) with MIDI, the CC map as a document, as its second sub-page. The MPC cannot load fonts, so every piece of OLED text is a picture: static text is
drawn into the tab's background, and values are film strips with one frame per value, chosen by the parameter.

Q-Links come from ui.json through the SDK generator, four banks of four: Q1 CUTOFF TUNE 2 WAVE SPACE MIX, Q2 the left
five faders less one, Q3 the right five less one, Q4 M1..M3 DEPTH and ENV LEVEL (other favourites on M3 MOD).
Each tab outlines its banks' areas.
"""
import collections
import json
import math
import re
import os
import shutil
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(ROOT, "art-src")
ASSETS = os.path.join(ROOT, "assets")


def find_sdk():
    for c in (os.environ.get("MPC_SDK"), os.path.join(ROOT, "sdk", "mpcsdk"), os.path.join(ROOT, "..", "sdk", "mpcsdk")):
        if c and os.path.isfile(os.path.join(c, "tools", "gen_ui.py")):
            return os.path.abspath(c)
    sys.exit("skin.py: MPC Plugin SDK not found (set MPC_SDK)")


SDK = find_sdk()
FONT_BLACK = os.path.join(SDK, "tools", "fonts", "TitilliumWeb-Black.ttf")
FONT_BOLD = os.path.join(SDK, "tools", "fonts", "TitilliumWeb-Bold.ttf")

W, H = 1280, 628
SS = 2                                     # panel supersampling
PANEL = (46, 51, 57)
TEAL = (99, 207, 208)
TEAL_LBL = (128, 222, 222)
YELLOW = (232, 212, 40)
WHITE = (236, 240, 240)

# ---- layout (tab coordinates) -----------------------------------------------------------------------------------
# name: (param, cx, cy, knob radius, ring colour, ring outer radius, ring width, label y, scale labels)
KNOBS = {
    "ENV LEVEL":   ("Env Level",     86, 150, 34, TEAL,   48, 13, 218, None),
    "VOLUME":      ("Volume",      438, 150, 34, TEAL,   48, 13, 218, None),
    "RESON":       ("Reson",        86, 330, 34, TEAL,   48, 13, 398, None),
    "AMP TIME":    ("Amp Time",    438, 330, 34, TEAL,   48, 13, 398, ("-", None, "+")),
    "WAVE":        ("Wave",        262, 250, 48, YELLOW, 78, 18, 364, "wave"),
    "CUTOFF":      ("Cutoff",       98, 506, 52, TEAL,   66, 17, 606, ("20", "750", "20K")),
    "TUNE 2":      ("Tune 2",      262, 494, 36, YELLOW, 50, 14, 580, ("0", "+1", "+2")),
    "FILTER TIME": ("Filter Time", 420, 506, 52, TEAL,   66, 17, 606, ("-", None, "+")),
}
OLED_X, OLED_Y, PX = 542, 42, 3            # OW x OLED_H OLED drawn at 3x
NCOL = 10                                  # two fives of the reference's screen columns
COLW = 22                                  # OLED pixels per column
GAP = 3                                    # OLED pixels between the two fives (and their faders)
OW, OLED_H = NCOL * COLW + GAP, 50
CX = 1250                                  # centre of the narrow right column (the tempo LED)
COLS = [(c * COLW + (GAP if c >= 5 else 0), COLW) for c in range(NCOL)]
FADER_X = [OLED_X + (COLS[c][0] + COLW // 2) * PX for c in range(NCOL)]   # each under its OLED column
PLATE_W = COLW * PX - 6
FADER_W = COLW * PX - 4                    # touch width
# six white buttons, three per five, each over a third of it. SLOTS: (left OLED x of the button's name, its width)
_Q = 5 * COLW / 3.0
SLOTS = [(int(round(COLS[5 * (k // 3)][0] + (k % 3) * _Q)) + 1, int(_Q) - 2) for k in range(6)]
BTN_X = [OLED_X + int(round((x + w / 2.0) * PX)) for x, w in SLOTS]
BTN_Y, BTN_R = 239, 15                     # midway between the yellow bar under the OLED (y 210) and the fader plates (268)
PLATE_Y, PLATE_H = 268, 344

# each tab: two fives of the reference's screen; the first is the one a new instance opens on. MPE holds every MPE
# control, so the SDK's own MPE settings page is not made (ui.json "mpe": false, and the build adds none to a skin
# with its own "MPE" tab); MIDI, a read-only document of the CC map, is MPE's second sub-page on the same function
# key: the MPE | MIDI switch at the top left of both (SUBSW) or the function key again moves between them.
PAGES = ["SPACE / IMPACT", "M1 / M2", "M3 / MOD", "FX1 / FX2", "FILTER / AMP", "VOICE / PLAY"]
MPEV = "MPE"                          # the newest held note on one big pad, and where its expression goes
MIDI = "MIDI"                         # a sub-page of MPE's function key
TABS = PAGES + [MPEV, MIDI]


# ---- helpers -----------------------------------------------------------------------------------------------------
FOCUS_GAP = 5                              # a knob's focus ring: this far outside its scale


def knob_r(R, rw):
    return R - rw - 3


def font(size, path=FONT_BLACK):
    return ImageFont.truetype(path, int(round(size)))


def save(im, name):
    im.save(os.path.join(ASSETS, name), optimize=True)
    return name


def arc_pts(cx, cy, r, a0, a1, n=64):
    """Points on a circle; angles in degrees, 0 = up, clockwise."""
    return [(cx + r * math.sin(math.radians(a0 + (a1 - a0) * i / n)), cy - r * math.cos(math.radians(a0 + (a1 - a0) * i / n)))
            for i in range(n + 1)]


def thick_arc(d, cx, cy, r_out, width, a0, a1, fill):
    outer = arc_pts(cx, cy, r_out, a0, a1)
    inner = arc_pts(cx, cy, r_out - width, a1, a0)
    d.polygon(outer + inner, fill=fill)


def spaced_text(d, xy, text, size, fill, anchor="mm", spacing=0.08, path=FONT_BLACK):
    f = font(size, path)
    widths = [d.textlength(ch, font=f) for ch in text]
    total = sum(widths) + spacing * size * (len(text) - 1)
    x, y = xy
    if anchor[0] == "m":
        x -= total / 2
    elif anchor[0] == "r":
        x -= total
    for ch, w in zip(text, widths):
        d.text((x, y), ch, font=f, fill=fill, anchor="l" + anchor[1])
        x += w + spacing * size


# ---- pixel fonts (drawn here, our own) ---------------------------------------------------------------------------
F35 = {  # 3 x 5
    "A": "010101111101101", "B": "110101110101110", "C": "011100100100011", "D": "110101101101110",
    "E": "111100110100111", "F": "111100110100100", "G": "011100101101011", "H": "101101111101101",
    "I": "111010010010111", "J": "001001001101010", "K": "101101110101101", "L": "100100100100111",
    "M": "101111111101101", "N": "110101101101101", "O": "010101101101010", "P": "110101110100100",
    "Q": "010101101110011", "R": "110101110101101", "S": "011100010001110", "T": "111010010010010",
    "U": "101101101101111", "V": "101101101101010", "W": "101101111111101", "X": "101101010101101",
    "Y": "101101010010010", "Z": "111001010100111",
    "0": "111101101101111", "1": "010110010010111", "2": "110001010100111", "3": "110001010001110",
    "4": "101101111001001", "5": "111100110001110", "6": "011100111101111", "7": "111001010010010",
    "8": "111101111101111", "9": "111101111001110",
    "-": "000000111000000", "+": "000010111010000", "%": "101001010100101", "/": "001001010100100",
    ".": "000000000000010", ">": "100010001010100", "<": "001010100010001", "|": "010010010010010",
    "#": "101111101111101", "(": "010100100100010", ")": "010001001001010", ",": "000000000010100", "^": "010111111111010", ":": "000010000010000", " ": "000000000000000",
}
F57 = {  # 5 x 7, digits and signs for values
    "0": ["01110", "10001", "10011", "10101", "11001", "10001", "01110"],
    "1": ["00100", "01100", "00100", "00100", "00100", "00100", "01110"],
    "2": ["01110", "10001", "00001", "00010", "00100", "01000", "11111"],
    "3": ["11111", "00010", "00100", "00010", "00001", "10001", "01110"],
    "4": ["00010", "00110", "01010", "10010", "11111", "00010", "00010"],
    "5": ["11111", "10000", "11110", "00001", "00001", "10001", "01110"],
    "6": ["00110", "01000", "10000", "11110", "10001", "10001", "01110"],
    "7": ["11111", "00001", "00010", "00100", "01000", "01000", "01000"],
    "8": ["01110", "10001", "10001", "01110", "10001", "10001", "01110"],
    "9": ["01110", "10001", "10001", "01111", "00001", "00010", "01100"],
    "-": ["00000", "00000", "00000", "11111", "00000", "00000", "00000"],
    "+": ["00000", "00100", "00100", "11111", "00100", "00100", "00000"],
}


class Oled:
    """A 1-bit canvas in OLED pixels; render() scales it to screen pixels with a faint pixel grid."""

    def __init__(self, w, h):
        self.w, self.h = w, h
        self.a = np.zeros((h, w), dtype=np.uint8)

    def px(self, x, y, v=1):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.a[y, x] = v

    def rect(self, x0, y0, x1, y1, v=1):          # inclusive
        self.a[max(0, y0):min(self.h, y1 + 1), max(0, x0):min(self.w, x1 + 1)] = v

    def hline(self, x0, x1, y, v=1, dotted=False):
        for x in range(x0, x1 + 1):
            if not dotted or x % 2 == 0:
                self.px(x, y, v)

    @staticmethod
    def width(text, big=False, sx=1):
        if big and all(c in F57 for c in text):
            return (6 * len(text) - 1) * sx
        return (4 * len(text) - 1) * sx

    @staticmethod
    def height(text, big=False, sy=1):
        return (7 if big and all(c in F57 for c in text) else 5) * sy

    def dot(self, x, y, v, sx, sy):
        for a in range(sx):
            for b in range(sy):
                self.px(x + a, y + b, v)

    def text(self, x, y, text, v=1, big=False, sx=1, sy=1):
        if big and all(c in F57 for c in text):
            for i, c in enumerate(text):
                for r, row in enumerate(F57[c]):
                    for k, b in enumerate(row):
                        if b == "1":
                            self.dot(x + (6 * i + k) * sx, y + r * sy, v, sx, sy)
            return
        for i, c in enumerate(text.upper()):
            g = F35.get(c, F35[" "])
            for r in range(5):
                for k in range(3):
                    if g[r * 3 + k] == "1":
                        self.dot(x + (4 * i + k) * sx, y + r * sy, v, sx, sy)

    def ctext(self, cx, y, text, v=1, big=False, sx=1, sy=1):
        self.text(int(round(cx - self.width(text, big, sx) / 2.0)), y, text, v, big, sx, sy)

    def render(self, px=PX):
        on = np.array([236, 244, 246, 255], np.uint8)
        off = np.array([6, 7, 8, 255], np.uint8)
        big = np.repeat(np.repeat(self.a, px, 0), px, 1)
        img = np.where(big[..., None] > 0, on, off).copy()
        # faint pixel grid: the last row and column of every lit dot a little darker
        grid = np.zeros_like(big, dtype=bool)
        grid[px - 1::px, :] = True
        grid[:, px - 1::px] = True
        img[(big > 0) & grid] = [178, 188, 192, 255]
        return Image.fromarray(img, "RGBA")


def strip(cell_w, cell_h, texts, big=True, invert=False, align="c", sx=1, sy=1):
    """A vertical film strip, one OLED-text frame per entry of texts."""
    frames = []
    for t in texts:
        o = Oled(cell_w, cell_h)
        if invert:
            o.rect(0, 0, cell_w - 1, cell_h - 1)
        b = big and Oled.width(t, True, sx) <= cell_w - 1     # too wide for the big digits: the small font
        y = (cell_h - Oled.height(t, b, sy)) // 2
        if align == "c":
            o.ctext(cell_w / 2.0, y, t, 0 if invert else 1, b, sx, sy)
        else:
            o.text(1, y, t, 0 if invert else 1, b, sx, sy)
        frames.append(o.render())
    out = Image.new("RGBA", (cell_w * PX, cell_h * PX * len(frames)))
    for i, f in enumerate(frames):
        out.paste(f, (0, i * cell_h * PX))
    return out


# ---- the OLED pages ----------------------------------------------------------------------------------------------
HDR_Y, HDR_H, NAMES_Y, VAL_Y, VAL_H, STAT_Y = 1, 10, 15, 23, 14, 40


def _hz(v):
    return "%d HZ" % round(v) if v < 999.5 else "%.1f KHZ" % (v / 1000.0)


def _time_scale(t):                                            # FILTER / AMP TIME (MooPhon.cpp timeScale)
    b = 2.0 * t - 1.0
    s = 10.0 ** -b if b < 0 else 6.0 ** -b
    return "X%.1f SLOW" % s if s >= 1.0 else "X%.1f FAST" % (1.0 / s)


WAVE_NAMES = ["FM", "TRI 2", "SQR+TRI", "SQR", "SQR+SAW", "SAW 2", "SAW+SAW"]   # kWaveNames (MooPhon.cpp)
# the panel knobs an OLED header shows while they turn, in the plugin's kPopKnobs order (Pop value k = entry k - 1):
# the label, the parameter, frames, the value text for a 0..1 knob position
POP_KNOBS = [
    ("CUTOFF", "Cutoff", 241, lambda t: _hz(20.0 * 1000.0 ** t)),
    ("TUNE 2", "Tune 2", 241, lambda t: "%+.1f ST" % (24.0 * t) if t > 0 else "0 ST"),
    ("WAVE", "Wave", 101, lambda t: "%d %s" % (round(100 * t), WAVE_NAMES[min(6, int(round(t * 6)))])),
    ("RESON", "Reson", 101, lambda t: "%d%%" % round(100 * t)),
    ("ENV LEVEL", "Env Level", 101, lambda t: "%d%%" % round(100 * t)),
    ("VOLUME", "Volume", 231, lambda t: "%.1f DB" % (-40.0 + 46.0 * t)),
    ("FILTER TIME", "Filter Time", 201, _time_scale),
    ("AMP TIME", "Amp Time", 201, _time_scale),
]

FX_HDR = {
    "FX1": ("DISTORTION", ["HARDCLIP", "FOLDBACK", "S-CURVE", "TRI CLIP", "SHRED", "BITCRUSH"]),
    "FX2": ("ENHANCER", ["CHORUS", "ENSEMBLE", "FLANGER", "PHASER", "PITCH"]),
    "FX3": ("REFLECTIONS", ["DELAY", "PING PONG", "BIG REVERB", "SOFT REVERB", "CLOUD REVERB"]),
}
FX_NAMES = {
    "FX1": [["HPF", "HPF R", "GAIN", "LVL", "MIX"]] * 5 + [["HPF", "HPF R", "RATE", "BITS", "MIX"]],
    "FX2": [["DEPTH", "SPD", "WIDTH", "FEED", "MIX"]] * 3 + [["-", "SPD", "WIDTH", "FEED", "MIX"],
                                                             ["ST L", "ST R", "DAMP", "FEED", "MIX"]],
    "FX3": [["L", "R", "FEED", "DAMP", "MIX"], ["TIME", "-", "FEED", "DAMP", "MIX"], ["PRE", "SIZE", "FEED", "DAMP", "MIX"],
            ["PRE", "SIZE", "FEED", "DAMP", "MIX"], ["TUNE", "SIZE", "FEED", "GRAIN", "MIX"]],
}
M_SOURCES = ["LFO", "ENV", "RANDOM", "STEP"]
M_NAMES = [["RATE", "WAVE", "FADE", "DEST", "LVL"], ["A", "D/R", "S", "DEST", "LVL"],
           ["RATE", "LAG", "PROB", "DEST", "LVL"], ["STEPS", "EDIT", "VALUE", "DEST", "LVL"]]
# STEP with DEST on pitch (CV, CV1, CV2): the edited step is a NOTE inside a RANGE, both in whole semitones
M_NAMES_PITCH = M_NAMES[:3] + [["STEPS", "EDIT", "NOTE", "DEST", "RANGE"]]
DESTS = ["CV", "CV1", "CV2", "WAVE", "CUT", "VCA", "FX1", "FFM", "FX2", "SPACE", "C1", "C2", "C3"]
DEST_IDS = ["CV", "CV1", "CV2", "WAVE", "CUT", "VCA", "FX1", "FFM", "FX2", "SPACE", "1", "2", "3"]
FX_SHOWN = {"FX1": "FX1", "FX2": "FX2", "FX3": ""}             # SPACE's header is the effect's name alone
FX_PARAM = {"FX1": "FX1", "FX2": "FX2", "FX3": "Space"}        # its parameters' names
HALF = 5 * COLW                            # one five of columns

# Each tab is two fives: a modulator ("mod", n), an effect ("fx", n) or a fixed five (its title).
LAYOUT = {
    "M1 / M2":   [("mod", 1), ("mod", 2)],
    "M3 / MOD":  [("mod", 3), ("fixed", "MOD")],
    "FX1 / FX2": [("fx", 1), ("fx", 2)],
    "SPACE / IMPACT": [("fx", 3), ("fixed", "IMPACT")],
    "VOICE / PLAY":  [("fixed", "VOICE"), ("fixed", "PLAY")],
    "FILTER / AMP": [("fixed", "FILTER ENV"), ("fixed", "VOLUME ENV")],
}
# fixed fives: (column name, parameter, value strip); None leaves a column empty
FIXED = {
    "MOD": [("M1", "M1 Depth", "plain"), ("M2", "M2 Depth", "plain"), ("M3", "M3 Depth", "plain"),
            ("WHL>W", "Wheel>Wave", "plain"), ("AT>C", "AT>Cut", "plain")],
    "IMPACT": [("FX1", "FX1 Mix", "plain"), ("FX2", "FX2 Mix", "plain"), ("WHEEL", "Mod Wheel", "plain"),
            ("HPF", "HPF Cut", "plain"), ("VCA", "VCA Lvl", "plain")],
    "VOICE": [("GLIDE", "Glide", "plain"), ("VCO", "VCO Lvl", "plain"), ("TRACK", "VCF Track", "plain"),
                 ("FFM", "VCF FFM", "plain"), ("VCA", "VCA Lvl", "plain")],
    "PLAY": [("VEL>C", "Vel>Cut", "plain"), ("VEL>A", "Vel>VCA", "plain"), ("WHL>C", "Wheel>Cut", "plain"),
                   ("BEND", "Bend Range", "bend"), ("WHL>V", "Wheel>Vib", "plain")],
    "FILTER ENV": [("A", "Filt Attack", "env"), ("D", "Filt Decay", "env"), ("S", "Filt Sustain", "plain"),
                  ("R", "Filt Release", "env"), ("TIME", "Filter Time", "bip")],
    "VOLUME ENV": [("A", "Amp Attack", "env"), ("D", "Amp Decay", "env"), ("S", "Amp Sustain", "plain"),
               ("R", "Amp Release", "env"), ("TIME", "Amp Time", "bip")],
}
# The white buttons under the OLED, three per five, each half's own under it: a modulator's half has its type
# button (steps the source; a double tap opens a knob to pick one), SYNC (rates as note values) and KEY (restart with each
# note); an effect's half its type button (SPACE also SYNC, its delay times as note values); VOICE / PLAY has LEGATO.
# Halves with nothing to switch have no buttons. POLY is its own button, right of the OLED.
# A slot is None or (kind, parameter, label[, [(parameter, first, last, count), ...]: shown only while that
# parameter's choice is in first..last, for any of the ranges]); kind "cycle" (parameter: M1/FX1...: a choice of several, a coloured
# lamp and a small triangle on its name) or "toggle" (on / off: a red lamp, its name inverted while on).
CYCLE = {   # the type a "cycle" button steps, its "Next" press parameter, the names on its label
    "M1": ("M1 Source", "M1 Next", ["LFO", "ENV", "RAND", "STEP"]),
    "M2": ("M2 Source", "M2 Next", ["LFO", "ENV", "RAND", "STEP"]),
    "M3": ("M3 Source", "M3 Next", ["LFO", "ENV", "RAND", "STEP"]),
    "FX1": ("FX1 Type", "FX1 Next", ["CLIP", "FOLD", "SCRV", "TCLP", "SHRD", "BITS"]),
    "FX2": ("FX2 Type", "FX2 Next", ["CHOR", "ENSM", "FLNG", "PHSR", "PTCH"]),
    "FX3": ("Space Type", "Space Next", ["DLY", "PING", "BIG", "SOFT", "CLD"]),
}


def mod_buttons(m):
    # SYNC only where the source has a free rate: LFO (0) and RANDOM (2). ENV has no rate; STEP always runs in 1/16s.
    src = "M%d Source" % m
    # KEY everywhere but a STEP that plays notes (any CV, CV1, CV2 level: the plugin's M1..M3 Notes): that one is
    # always KEY, so the button is not there
    return [("cycle", "M%d" % m, None), ("toggle", "M%d BPM Sync" % m, "SYNC", [(src, 0, 0, 4), (src, 2, 2, 4)]),
            ("toggle", "M%d Key Sync" % m, "KEY", [(src, 0, 2, 4), [(src, 3, 3, 4), ("M%d Notes" % m, 0, 0, 2)]])]


NONE3 = [None, None, None]
BUTTONS = {
    # SPACE's SYNC sets the delay times as note values: only DELAY and PING PONG (types 0..1) have times
    "SPACE / IMPACT": [("cycle", "FX3", None), ("toggle", "Space Sync", "SYNC", [("Space Type", 0, 1, 5)]), None] + NONE3,
    "M1 / M2":   mod_buttons(1) + mod_buttons(2),
    "M3 / MOD":  mod_buttons(3) + NONE3,
    "FX1 / FX2": [("cycle", "FX1", None), None, None, ("cycle", "FX2", None), None, None],
    "FILTER / AMP": NONE3 + NONE3,             # no buttons: the envelopes' pictures sit there
    "VOICE / PLAY":  [("toggle", "Legato", "LEGATO"), None, None] + NONE3,
    MPEV:        NONE3 + NONE3,
    MIDI:        NONE3 + NONE3,
}
# a choice button's lamp: one colour per choice, from the panel's yellow, blues and orange-reds
LAMP_COLOURS = {   # the panel's own hues only: yellow, teal (the knobs' rings), orange, a deep red (not the toggles' red)
    4: [(240, 214, 40), (99, 207, 208), (250, 140, 34), (205, 30, 58)],
    5: [(240, 214, 40), (99, 207, 208), (250, 178, 38), (250, 128, 34), (205, 30, 58)],
    6: [(240, 214, 40), (250, 178, 38), (99, 207, 208), (46, 150, 168), (250, 128, 34), (205, 30, 58)],
}
# POLY: a white button right of the OLED, level with its middle; red while POLY, and its name under it
POLY_BTN = (CX, OLED_Y + OLED_H * PX // 2)
POLY_LABEL = (56, 20)


def dump_tui(tui, overlay_versions):
    """TUI.json text with each overlay widget's two "version" keys restored (docs/ui-reference.md 1.8)."""
    sys.path.insert(0, os.path.join(SDK, "tools"))
    from gen_ui import Obj, dump_json

    def fix(v):
        if isinstance(v, dict):
            out = {k: fix(x) for k, x in v.items()}
            t = str(v.get("type", ""))
            if t.endswith("Overlay") and isinstance(v.get("data"), dict):
                d = out["data"]
                if t not in overlay_versions:
                    raise SystemExit("skin.py: no widget version known for %s" % t)
                out["data"] = Obj([("version", overlay_versions[t]), ("version", 1)] +
                                  [(k, x) for k, x in d.items() if k != "version"])
            return out
        if isinstance(v, list):
            return [fix(x) for x in v]
        return v
    return dump_json(fix(tui))


def slug(page):
    return re.sub(r"[^a-z0-9]+", "_", page.lower()).strip("_")


def oled_static(page):
    """What does not change on a tab: the rule, and the fixed fives' titles and column names."""
    o = Oled(OW, OLED_H)
    o.hline(0, HALF - 1, HDR_Y + HDR_H + 2, dotted=True)
    o.hline(COLS[5][0], OW - 1, HDR_Y + HDR_H + 2, dotted=True)
    for half, (kind, arg) in enumerate(LAYOUT.get(page, [])):
        if kind != "fixed":
            continue
        o.text(COLS[5 * half][0] + 1, HDR_Y, arg, sx=2, sy=2)
        for c, item in enumerate(FIXED[arg]):
            if item:
                o.ctext(COLS[5 * half + c][0] + COLW / 2.0, NAMES_Y, item[0])
    return o


def build_oled_assets():
    """Strips shared by all pages; returns {key: (file, frames)}."""
    a = {}

    def add(key, img, n):
        a[key] = (save(img, "oled_%s.png" % key), n)

    cw, ch = COLW, VAL_H
    plain = [str(i) for i in range(101)]
    tall = dict(sy=2)
    add("plain", strip(cw, ch, plain, **tall), 101)
    add("bip", strip(cw, ch, [str(2 * i - 100) for i in range(101)], **tall), 101)
    add("semi", strip(cw, ch, [("%+d" % v if v else "0") for v in [int(math.floor(i / 100.0 * 24 - 12 + 0.5)) for i in range(101)]], **tall), 101)
    add("dash", strip(cw, ch, ["-"], **tall), 1)
    add("bits", strip(cw, ch, [str(int(round(1 + 15 * i / 100.0))) for i in range(101)], **tall), 101)
    add("sixteen", strip(cw, ch, [str(1 + min(15, max(0, int(math.floor(i / 100.0 * 15 + 0.5))))) for i in range(101)], **tall), 101)
    add("wave", strip(cw, ch, [["TRI", "SQR", "25%", "TRAP", "CHAOS"][min(4, int(i / 100.0 * 4.999))] for i in range(101)], big=False, **tall), 101)
    add("dest", strip(cw, ch, DESTS, big=False, **tall), 13)
    add("lvl", strip(cw, ch, [str(i - 100) for i in range(201)], **tall), 201)
    # a STEP modulator going to pitch plays notes: its LVL reads as RANGE, the whole semitones of a full step (at
    # DEPTH 100), its VALUE as NOTE (below), the semitones the edited step plays; rounded as the engine
    # rounds them (half away from zero)
    semis = lambda x: ("%+d" % x) if x else "0"
    rnd = lambda x: int(math.floor(abs(x) + 0.5)) * (1 if x >= 0 else -1)
    add("lvlsemi", strip(cw, ch, [semis(rnd((i - 100) * 0.24)) for i in range(201)], **tall), 201)
    # NOTE: one strip per RANGE r (-24..+24), bound to VALUE: |r| + 2 frames, frame k = round(VALUE / 100 x (|r| + 1)):
    # frame 0 a rest ("--", no note), frame k the note k - 1 semitones away, as the engine plays it (at DEPTH 100);
    # bound to VALUE, so the MPC's knob overlay reads VALUE
    for r in range(-24, 25):
        add("note%d" % (r + 24), strip(cw, ch, ["--"] + [semis(k if r >= 0 else -k) for k in range(abs(r) + 1)], **tall),
            abs(r) + 2)
    # a STEP modulator's playing step, a small dim number on the bottom line where SYNC would be (STEP has no SYNC)
    add("steppos", pos_strip(SLOTS[1][1]), 16)
    # with DEST on pitch: the step on the left of the middle, the semitones it plays on the right ("6 +7")
    sw = SLOTS[1][1]
    add("stepposl", pos_strip(sw // 2 - 2, align="r"), 16)
    # between them, in the middle of a 3-pixel gap: one dim dot at the digits' mid height, so "6 +2" reads as two
    _d = Oled(1, 9)
    _d.px(0, 4)
    add("stepdot", _dim(_d.render()), 1)
    add("playnote", pos_strip(sw - sw // 2 - 1, texts=[semis(i - 24) for i in range(49)] + ["--"], align="l"), 50)
    add("bend", strip(cw, ch, [str(i) for i in range(1, 13)], **tall), 12)
    # rates and times that follow a SYNC button: the same control, shown free (Hz, ms) or as a note value
    def hz(t):
        v = 0.05 * 600.0 ** t                                  # moophon::Modulator::freeHz
        return "%.2f" % v if v < 1 else "%.1f" % v if v < 10 else "%d" % round(v)
    divs = ["8 BAR", "4 BAR", "2 BAR", "1/1.", "1/1", "1/2.", "1/2", "1/4.", "1/4", "1/8.", "1/4T", "1/8", "1/16.",
            "1/8T", "1/16", "1/16T", "1/32"]                   # moophon::Modulator::divisionName
    sdivs = ["1/32", "1/16T", "1/32.", "1/16", "1/8T", "1/16.", "1/8", "1/4T", "1/8.", "1/4", "1/2T", "1/4.", "1/2",
             "1/2.", "1/1"]                                     # the SPACE delay's beats[] (fx.h)
    ts = [i / 100.0 for i in range(101)]
    add("hz", strip(cw, ch, [hz(t) for t in ts], big=False, **tall), 101)
    add("div", strip(cw, ch, [divs[min(16, max(0, int(t * 16.999)))] for t in ts], big=False, **tall), 101)
    add("ms", strip(cw, ch, [("%d" % round(1000.0 ** t)) if 1000.0 ** t < 999.5 else "1S" for t in ts], big=False, **tall), 101)
    add("sdiv", strip(cw, ch, [sdivs[min(14, max(0, int(t * 14.999)))] for t in ts], big=False, **tall), 101)

    def env_time(t):                                           # envMs (MooPhon.cpp): 1 ms .. 10 s, log
        v = 10000.0 ** t
        return "%dMS" % round(v) if v < 999.5 else "%.1fS" % (v / 1000.0) if v < 9950 else "10S"
    add("env", strip(cw, ch, [env_time(t) for t in ts], big=False, **tall), 101)
    # a panel knob while it turns, over either half's header (the plugin's Pop Left / Pop Right say which knob): its
    # name and value, one frame per step of the knob's own parameter, worked out as the plugin's display text does
    for i, (label, pname, n, text) in enumerate(POP_KNOBS):
        texts = ["%s: %s" % (label, text(k / (n - 1.0))) for k in range(n)]
        sx = 2 if max(Oled.width(t, False, 2) for t in texts) <= HALF - 2 else 1
        add("pop%d" % i, strip(HALF, HDR_H, texts, big=False, align="l", sx=sx, sy=2), n)
    # the FILTER / AMP tab's envelope pictures, three strips per envelope (see ENV_ZONES)
    for key, n in (("env_a", ENV_STEPS), ("env_ds", ENV_STEPS * 11), ("env_r", ENV_STEPS * 11)):
        add(key, env_strip(key), n)
    # five headers ("SPACE CLOUD", "M2 RANDOM") and column names, half the OLED wide
    for page, (head, types) in FX_HDR.items():
        add("hdr_" + page, strip(HALF, HDR_H, [(FX_SHOWN[page] + " " + t).strip() for t in types], big=False, align="l", sx=2, sy=2), len(types))
        add("names_" + page, names_strip(FX_NAMES[page], HALF), len(FX_NAMES[page]))
    for m in (1, 2, 3):
        add("hdr_M%d" % m, strip(HALF, HDR_H, ["M%d %s" % (m, t) for t in M_SOURCES], big=False, align="l", sx=2, sy=2), 4)
    add("names_M", names_strip(M_NAMES, HALF), 4)
    add("names_Mp", names_strip(M_NAMES_PITCH, HALF), 4)
    # the bottom line: one name per white button: a toggle's name in an inverted box while it is on, a choice
    # button's current choice in an outline box with a small triangle (it opens a list)
    for row in BUTTONS.values():
        for i, slot in enumerate(row):
            if not slot:
                continue
            w = SLOTS[i][1]
            kind, param, label = slot[:3]
            if kind == "toggle":
                add("on_%s_%d" % (label, w), on_strip(label, w), 2)
            else:
                names = CYCLE[param][2]
                add("cyc_%s_%d" % (param, w), cycle_strip(names, w), len(names))
    return a


# The FILTER / AMP tab draws each envelope in the free bottom rows of its half of the OLED. The plugin publishes
# each stage's time as the engine runs it (log scale, 1 ms .. 10 s, ENV_STEPS steps) and the sustain level (11 steps,
# one per row): "Env A" (attack), "Env DS" (decay * 11 + sustain), "Env R" (release * 11 + sustain). Each stage has
# a zone of its own, (x in the half, width, the curve's longest run): the curve runs across its zone as far as the
# stage is long, then holds its level.
ENV_STEPS = 8
ENV_Y, ENV_H = 38, 11
ENV_ZONES = {"env_a": (2, 28, 26), "env_ds": (30, 46, 30), "env_r": (76, 32, 30)}


def env_strip(key):
    x0, w, span = ENV_ZONES[key]
    frames = []
    n = ENV_STEPS if key == "env_a" else ENV_STEPS * 11
    for f in range(n):
        q, sl = (f, 0) if key == "env_a" else divmod(f, 11)
        S = sl / 10.0
        run = 2 + q / float(ENV_STEPS - 1) * (span - 2)       # pixels the stage takes

        def level(x):
            u = min(1.0, x / run)
            if key == "env_a":                                 # an RC charge: quick at first, easing into the top
                return (1 - math.exp(-2.5 * u)) / (1 - math.exp(-2.5))
            fall = (math.exp(-4 * u) - math.exp(-4)) / (1 - math.exp(-4))
            return S + (1 - S) * fall if key == "env_ds" else S * fall
        o = Oled(w, ENV_H)
        prev = None
        for x in range(w):
            row = ENV_H - 1 - int(round(level(x) * (ENV_H - 1)))
            if prev is None:
                o.px(x, row)
            else:
                o.rect(x, min(prev, row), x, max(prev, row))    # joined, so steep parts stay a line
            prev = row
        frames.append(o.render())
    out = Image.new("RGBA", (w * PX, ENV_H * PX * n))
    for i, fr in enumerate(frames):
        out.paste(fr, (0, i * ENV_H * PX))
    return out


def _dim(im, dim=0.45):
    """An OLED picture at half light, as the step read-outs are drawn."""
    a = np.array(im)
    lit = a[..., :3].max(axis=2) > 40
    a[lit, :3] = (a[lit, :3].astype(np.float32) * dim).astype(np.uint8)
    return Image.fromarray(a, "RGBA")


def pos_strip(w, dim=0.45, texts=None, align="c"):
    """Small digits at half light on a white button's name line: by default the running step, 1..16, centred;
    align "r" / "l" puts them against the right / left edge."""
    texts = texts or [str(k + 1) for k in range(16)]
    out = Image.new("RGBA", (w * PX, 9 * len(texts) * PX))
    for k, t in enumerate(texts):
        d = Oled(w, 9)
        tw = Oled.width(t)
        d.text({"c": int(round((w - tw) / 2.0)), "r": w - tw, "l": 0}[align], 2, t)
        f = np.array(d.render())
        lit = f[..., :3].max(axis=2) > 40
        f[lit, :3] = (f[lit, :3].astype(np.float32) * dim).astype(np.uint8)
        out.paste(Image.fromarray(f, "RGBA"), (0, k * 9 * PX))
    return out


def on_strip(name, w, dim=0.30, frames=2):
    """Frame 0 (off): the name barely lit, so the button's job is readable; frame 1 (on): an inverted box."""
    d = Oled(w, 9)
    d.ctext(w / 2.0, 2, name)
    off = np.array(d.render())
    lit = off[..., :3].max(axis=2) > 40
    off[lit, :3] = (off[lit, :3].astype(np.float32) * dim).astype(np.uint8)
    off = Image.fromarray(off, "RGBA")
    o = Oled(w, 9)
    o.rect(0, 0, w - 1, 8)
    o.ctext(w / 2.0, 2, name, 0)
    out = Image.new("RGBA", (w * PX, 9 * frames * PX))
    out.paste(off, (0, 0))
    if frames > 1:
        out.paste(o.render(), (0, 9 * PX))
    return out


def cycle_strip(texts, w):
    """A choice button's label, one frame per choice: the choice in an outline box, and a small triangle pointing
    down at the right (a list, not an on / off)."""
    out = Image.new("RGBA", (w * PX, 9 * PX * len(texts)))
    for i, t in enumerate(texts):
        o = Oled(w, 9)
        o.rect(0, 0, w - 1, 0); o.rect(0, 8, w - 1, 8); o.rect(0, 0, 0, 8); o.rect(w - 1, 0, w - 1, 8)
        tx = w - 7                                         # the triangle: 5, 3 and 1 pixels wide
        o.rect(tx, 3, tx + 4, 3); o.rect(tx + 1, 4, tx + 3, 4); o.px(tx + 2, 5)
        o.ctext((w - 7) / 2.0 + 1, 2, t)
        out.paste(o.render(), (0, i * 9 * PX))
    return out


def names_strip(rows, width=OW):
    frames = []
    for names in rows:
        o = Oled(width, 7)
        for c, n in enumerate(names):
            o.ctext(COLS[c][0] + COLW / 2.0, 1, n)
        frames.append(o.render())
    img = Image.new("RGBA", (width * PX, 7 * PX * len(frames)))
    for i, f in enumerate(frames):
        img.paste(f, (0, i * 7 * PX))
    return img


# ---- the MIDI MAP tab: the CC map as a document, the parts that shape the sound most first ---------------------
MAP_PX = 3                                 # the panel's own OLED scale, over the whole tab
MAP_W, MAP_H = 408, 194
MAP_BOX = (28, 26, 28 + MAP_W * MAP_PX, 26 + MAP_H * MAP_PX)


def pair(a, na, b=None, nb=""):
    return ("L", "%3d %-18s" % (a, na) + ("%3d %s" % (b, nb) if b is not None else ""), [a] + ([b] if b is not None else []))


def mod_rows(m, base):
    """A modulator's CCs, as src/MooPhon.cpp's buildCcMap lays them out (M2's list skips 32, M3's customs 64)."""
    two = m == 2
    p = [base, base + 1, base + (3 if two else 2)]
    src = base + (4 if two else 3)
    lv = base + (5 if two else 4)
    cu = {1: (27, 28, 29), 2: (45, 46, 47), 3: (62, 63, 65)}[m]
    lv5 = lambda k: "  ".join("%d %s" % (lv + d, n) for d, n in
                              enumerate(["CV", "CV1", "CV2", "WAVE", "CUT", "VCA", "FX1", "FFM", "FX2", "SPACE"]) if d // 5 == k)
    return [("L", "M%d  %d P1  %d P2  %d P3  %d SOURCE" % (m, p[0], p[1], p[2], src), p + [src]),
            ("L", "M%d> " % m + lv5(0), list(range(lv, lv + 5))),
            ("L", "    " + lv5(1), list(range(lv + 5, lv + 10))),
            ("L", "    %d %d %d  CUSTOM 1 2 3" % cu, list(cu))]


EXPRESSION = [
    ("L", "  1 MOD WHEEL  > WHEEL FADER (SPACE / IMPACT)", [1]),
    ("L", "    WHEEL > WAVE, VIBRATO, CUTOFF: VOICE / PLAY", []),
    ("L", "  2 BREATH     > CUTOFF (BY AT>CUT)", [2]),
    ("L", " 64 SUSTAIN PEDAL", [64]),
    ("L", " AT AFTERTOUCH > CUTOFF (AT>CUT), PER PAD TOO", []),
    ("L", " PB PITCH BEND > +-BEND RANGE (VOICE / PLAY)", []),
    ("L", "VEL VELOCITY   > CUTOFF, VCA (VEL>CUT, VEL>VCA)", []),
    ("L", "MPE NOTE CHANNELS: BEND, PRESSURE, CC74 SLIDE", []),
    ("L", "    PRESS / SLIDE GO WHERE THE MPE TAB SAYS", []),
]
# two columns of ("H", title) / ("L", text, [CCs]) / None (a gap); the CCs are checked against src/MooPhon.cpp
MAP_COLS = [
    [("H", "FILTER"), pair(74, "CUTOFF", 71, "RESONANCE"), pair(6, "ENV LEVEL", 75, "KEY TRACK"),
     pair(4, "FILTER FM", 12, "FILTER TIME"), None,
     ("H", "OSCILLATORS"), pair(70, "WAVE", 77, "TUNE 2"), pair(76, "VCO LEVEL", 5, "GLIDE"), pair(68, "LEGATO"), None,
     ("H", "EFFECTS"), pair(85, "FX1 MIX", 83, "FX1 GAIN"), pair(84, "FX1 LEVEL", 86, "FX1 TYPE"),
     pair(81, "HPF CUT", 82, "HPF RES"), pair(91, "FX2 MIX", 92, "FX2 TYPE"), pair(87, "FX2 P1", 88, "FX2 P2"),
     pair(89, "FX2 P3", 90, "FX2 P4 FEED"), pair(93, "SPACE P1"), None,
     ("H", "ENVELOPES AND LEVEL"), pair(8, "FILT ATTACK", 9, "FILT DECAY"), pair(10, "FILT SUSTAIN", 11, "FILT RELEASE"),
     pair(73, "AMP ATTACK", 80, "AMP DECAY"), pair(79, "AMP SUSTAIN", 72, "AMP RELEASE"), pair(78, "AMP TIME", 7, "VOLUME")],
    [("H", "MODULATORS")] + mod_rows(1, 13) + mod_rows(2, 30) + mod_rows(3, 48) + [None,
     ("H", "EXPRESSION")] + EXPRESSION,
]


def check_midi_map():
    src = open(os.path.join(ROOT, "src", "MooPhon.cpp"), encoding="utf-8").read()
    mapped = {int(c) for c in re.findall(r"map\((\d+), k\w+\)", src)}
    ours = [cc for col in MAP_COLS for ln in col if ln and ln[0] == "L" for cc in ln[2]]
    mods = {cc for m, b in ((1, 13), (2, 30), (3, 48)) for ln in mod_rows(m, b) for cc in ln[2]}
    missing = mapped - set(ours)
    if missing or len(mods) != 51 or (mapped & mods) or len(ours) != len(set(ours)):
        sys.exit("skin.py: MIDI MAP out of step with src/MooPhon.cpp (missing CCs %s)" % sorted(missing))


# the MPE | MIDI switch, the same at the top left of both sub-pages: x, y, one segment's width, height
SUBSW = (36, 20, 122, 48)


def subtab_switch():
    """Two radio Buttons on the MPC's CurrentSubTab handle (0 MPE, 1 MIDI): the lit one is the page shown."""
    x, y, w, h = SUBSW
    for name, text in (("mpe", "MPE"), ("midi", "MIDI")):
        for lit in (True, False):
            im = Image.new("RGBA", (w * SS, h * SS), (0, 0, 0, 0))
            d = ImageDraw.Draw(im)
            d.rounded_rectangle([0, 0, w * SS - 1, h * SS - 1], radius=10 * SS,
                                fill=(YELLOW if lit else (14, 15, 17)) + (255,), outline=(76, 82, 88, 255), width=2 * SS)
            d.text((w * SS / 2.0, h * SS / 2.0), text, font=font(26 * SS),
                   fill=((20, 20, 22) if lit else GREY) + (255,), anchor="mm")
            save(im.resize((w, h), Image.LANCZOS), "sub_%s_%s.png" % (name, "on" if lit else "off"))
    out = []
    for k, name in enumerate(("mpe", "midi")):
        data = {"version": 2, "onImage": "sub_%s_on.png" % name, "offImage": "sub_%s_off.png" % name, "buttonId": k,
                "numButtonsInGroup": 2, "handleName": "Data", "gestureBehaviour": "Instant"}
        b = bounds(x + k * (w + 4), y, w, h)
        b["showWhenDataModelInvalid"] = "Show"
        out.append(entry("page " + name, "Button", data, "CurrentSubTab", b))
    return out


def midi_doc():
    """Two columns of CC lines, each section under an inverted title bar."""
    check_midi_map()
    o = Oled(MAP_W, MAP_H)
    # no title: the MPE | MIDI switch (SUBSW) sits over the top left
    note = "CC > PARAMETER.  MPE ON: CCS ON THE MASTER CHANNEL ONLY"
    o.text(MAP_W - Oled.width(note) - 2, 7, note)
    o.hline(0, MAP_W - 1, 15, dotted=True)
    top, lh = 19, 7
    cw = MAP_W // 2
    for c, col in enumerate(MAP_COLS):
        x = c * cw + 4
        if top + len(col) * lh > MAP_H:
            sys.exit("skin.py: MIDI MAP column %d is too long" % (c + 1))
        for r, ln in enumerate(col):
            y = top + r * lh
            if ln is None:
                continue
            if Oled.width(ln[1]) > cw - 8:
                sys.exit("skin.py: MIDI MAP line too wide: %s" % ln[1])
            if ln[0] == "H":
                o.rect(x - 1, y - 1, x + cw - 10, y + 5)
                o.text(x + 1, y, ln[1], 0)
            else:
                o.text(x, y, ln[1])
    return o


# ---- knobs, faders, buttons -----------------------------------------------------------------------------
def rotation_strip(src, diameter, frames, a_min, a_max, pointer_deg=0.0):
    """Rotate the user's knob picture through the value range: frame 0 = a_min, last = a_max (0 = up, clockwise)."""
    im = Image.open(os.path.join(SRC, src)).convert("RGBA")
    bbox = im.getchannel("A").point(lambda v: 255 if v > 40 else 0).getbbox()
    side = max(bbox[2] - bbox[0], bbox[3] - bbox[1])
    cx, cy = (bbox[0] + bbox[2]) / 2.0, (bbox[1] + bbox[3]) / 2.0
    half = side / 2.0 + 4
    im = im.crop((int(cx - half), int(cy - half), int(cx + half), int(cy + half)))
    work = 2 * diameter
    im = im.resize((work, work), Image.LANCZOS)
    out = Image.new("RGBA", (diameter, diameter * frames))
    for i in range(frames):
        ang = a_min + (a_max - a_min) * i / (frames - 1.0) - pointer_deg
        r = im.rotate(-ang, resample=Image.BICUBIC, center=(work / 2.0, work / 2.0))
        out.paste(r.resize((diameter, diameter), Image.LANCZOS), (0, i * diameter))
    return out


def trimmed(src, width):
    im = Image.open(os.path.join(SRC, src)).convert("RGBA")
    im = im.crop(im.getchannel("A").point(lambda v: 255 if v > 30 else 0).getbbox())
    h = int(round(im.height * width / float(im.width)))
    return im.resize((width, h), Image.LANCZOS)


LAMP_PAD = 10                              # a lamp picture reaches this far past the button: room for its glow


def lamp(r, colour=None, unlit=False):
    """A white button's lamp, (r + LAMP_PAD) * 2 square, like the reference's flat panel lamps: a dark bezel, a
    flat lens with only a slight curve (an even face, a thin darker chamfer at its edge, a crescent of light along
    its top rim and a broad soft sheen), and, when lit (a colour), a soft glow that fades out inside the picture.
    unlit: a dark lens, for a lamp that is plainly off (MPE ON), not a white button's white."""
    S = 4
    R = (r + LAMP_PAD) * S
    y, x = np.mgrid[0:2 * R, 0:2 * R].astype(np.float32)
    x, y = (x + 0.5 - R) / S, (y + 0.5 - R) / S             # in screen pixels from the centre
    d = np.sqrt(x * x + y * y)
    out = np.zeros((2 * R, 2 * R, 4), np.float32)
    base = np.array(colour if colour else (58, 62, 68) if unlit else (200, 204, 208), np.float32)
    if colour:                                              # glow: from the bezel out to the picture's edge
        g = np.clip(1.0 - (d - (r + 2)) / (LAMP_PAD - 2), 0.0, 1.0) ** 2.4 * 0.6
        out[..., :3] = base
        out[..., 3] = np.where(d > r + 2, g, 0.0)
    bez = d <= r + 3                                        # the bezel ring
    shade = np.clip(0.5 + y / (2.0 * (r + 3)), 0, 1)
    out[bez, :3] = (np.array([16, 18, 21], np.float32) + (np.array([44, 48, 54], np.float32) * shade[bez, None]))
    out[bez, 3] = 1.0
    lens = d <= r
    t = np.clip(d / r, 0, 1)
    up = np.clip(-y / r, 0, 1)                              # 0 at the middle, 1 at the top
    face = 0.9 + 0.1 * (1.0 - t ** 4)                       # nearly even: a flat face
    face = face * np.where(t > 0.86, 1.0 - 0.35 * np.clip((t - 0.86) / 0.14, 0, 1), 1.0)   # the edge chamfer
    if not colour:
        face = face * 0.94
    col = base[None, None, :] * face[..., None]
    col = col + (255.0 - col) * (0.16 * up)[..., None]      # a broad sheen, lighter towards the top
    rim = np.clip(1.0 - np.abs(t - 0.8) / 0.08, 0, 1) * np.clip(-y / r - 0.25, 0, 1) ** 0.8
    col = col + (255.0 - col) * (0.55 * rim)[..., None]     # a thin crescent of light along the top rim
    edge = np.clip(r - d, 0, 1)[..., None]                  # anti-aliased lens edge over the bezel
    out[lens, :3] = (col * edge + out[..., :3] * (1 - edge))[lens]
    im = Image.fromarray(np.clip(out * [1, 1, 1, 255], 0, 255).astype(np.uint8), "RGBA")
    return im.resize((2 * R // S, 2 * R // S), Image.LANCZOS)


def white_button(r, lit, colour=None):
    S = 4
    D = 2 * r * S + 8 * S
    im = Image.new("RGBA", (D, D), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    c = D / 2.0
    d.ellipse([c - r * S - 3 * S, c - r * S - 3 * S, c + r * S + 3 * S, c + r * S + 3 * S], fill=(20, 22, 25, 255))
    top, bot = ((255, 110, 96), (196, 26, 20)) if lit else ((214, 218, 220), (150, 156, 160))
    if colour:
        top = tuple(min(255, int(c * 0.55 + 255 * 0.45)) for c in colour)
        bot = tuple(int(c * 0.72) for c in colour)
        lit = True
    for i in range(r * S, 0, -1):
        t = 1 - i / float(r * S)
        col = tuple(int(bot[k] + (top[k] - bot[k]) * min(1, t * 1.6)) for k in range(3))
        d.ellipse([c - i, c - i - 0.6 * S * t, c + i, c + i - 0.6 * S * t], fill=col + (255,))
    if lit:
        glow = Image.new("RGBA", (D, D), (0, 0, 0, 0))
        ImageDraw.Draw(glow).ellipse([c - r * S - 4 * S, c - r * S - 4 * S, c + r * S + 4 * S, c + r * S + 4 * S],
                                     outline=(colour or (255, 40, 30)) + (255,), width=3 * S)
        im = Image.alpha_composite(glow.filter(ImageFilter.GaussianBlur(2 * S)), im)
    return im.resize((D // S, D // S), Image.LANCZOS)


MIDI_LED = (CX, 400, 9)                    # red: lit for a moment by any MIDI the plugin receives


def beat_led_strip(on_col=(235, 32, 24), off_col=(70, 14, 12), hi_on=(255, 190, 170), hi_off=(140, 60, 55)):
    """Two frames: off (a dark lens) and on (bright, with a glow)."""
    S = 4
    r = MIDI_LED[2]
    D = 2 * (r + 6)
    frames = []
    for on in (False, True):
        im = Image.new("RGBA", (D * S, D * S), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        c = D * S / 2.0
        if on:
            glow = Image.new("RGBA", im.size, (0, 0, 0, 0))
            ImageDraw.Draw(glow).ellipse([c - (r + 4) * S, c - (r + 4) * S, c + (r + 4) * S, c + (r + 4) * S], fill=on_col + (150,))
            im = Image.alpha_composite(im, glow.filter(ImageFilter.GaussianBlur(3 * S)))
            d = ImageDraw.Draw(im)
        body = (on_col if on else off_col) + (255,)
        d.ellipse([c - r * S, c - r * S, c + r * S, c + r * S], fill=body)
        hi = hi_on + (230,) if on else hi_off + (140,)
        d.ellipse([c - 0.55 * r * S, c - 0.65 * r * S, c - 0.05 * r * S, c - 0.2 * r * S], fill=hi)
        frames.append(im.resize((D, D), Image.LANCZOS))
    out = Image.new("RGBA", (D, 2 * D))
    out.paste(frames[0], (0, 0)); out.paste(frames[1], (0, D))
    return out


def led(on):
    S = 4
    D = 16 * S
    im = Image.new("RGBA", (D, D), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    if on:
        d.ellipse([S, S, D - S, D - S], fill=TEAL + (255,))
        d.ellipse([4 * S, 3 * S, 9 * S, 7 * S], fill=(220, 255, 255, 200))
    else:
        d.ellipse([2 * S, 2 * S, D - 2 * S, D - 2 * S], outline=WHITE + (255,), width=2 * S)
    return im.resize((16, 16), Image.LANCZOS)


# ---- the panel ---------------------------------------------------------------------------------------------------
WAVE_GLYPHS = ["FM", "tri2", "sqtri", "sq1", "sqsaw", "saw2", "sawsaw"]


def draw_glyph(d, kind, cx, cy, s, col):
    w = max(2, int(s * 0.16))
    h = s * 0.5

    def pl(pts):
        d.line([(cx + x * s, cy + y * s) for x, y in pts], fill=col, width=w, joint="curve")

    def sub(t):
        d.text((cx + 0.55 * s, cy + 0.32 * s), t, font=font(s * 0.55), fill=col, anchor="mm")

    if kind == "FM":
        d.text((cx, cy), "FM", font=font(s * 0.8), fill=col, anchor="mm")
    elif kind == "tri2":
        pl([(-0.5, 0.25), (-0.2, -0.25), (0.1, 0.25)]); sub("2")
    elif kind == "sqtri":
        pl([(-0.7, 0.25), (-0.7, -0.25), (-0.35, -0.25), (-0.35, 0.25), (-0.05, 0.25), (0.2, -0.25), (0.45, 0.25)])
    elif kind == "sq1":
        pl([(-0.5, 0.25), (-0.5, -0.25), (-0.15, -0.25), (-0.15, 0.25), (0.2, 0.25), (0.2, -0.25)]); sub("1")
    elif kind == "sqsaw":
        pl([(-0.7, 0.25), (-0.7, -0.25), (-0.35, -0.25), (-0.35, 0.25), (-0.05, 0.25), (0.4, -0.25), (0.4, 0.25)])
    elif kind == "saw2":
        pl([(-0.5, 0.25), (0.0, -0.25), (0.0, 0.25)]); sub("2")
    elif kind == "sawsaw":
        pl([(-0.6, 0.25), (-0.15, -0.25), (-0.15, 0.25), (0.3, -0.25), (0.3, 0.25)])


# ---- the WAVE scope: the oscillator mix WAVE makes, drawn under the WAVE knob -------------------------------------
# One film strip per TUNE 2 value in TUNE_VIEW, each bound to WAVE (WAVE_FRAMES frames: the seven morph points and five
# steps between each pair) and shown by IndexedEnabling on the plugin's read-only Tune View, the TUNE_VIEW entry
# nearest TUNE 2 (MooPhon.cpp updateTuneView, the same list). A frame is two cycles of
# VCO1 and what VCO2 does in that time, summed as the engine sums them (kWavePoints in MooPhon.cpp), so whole-
# semitone tunings show VCO2 running faster. Under a semitone the two waves drift apart slowly (they beat); the
# picture shows that drift as VCO2's phase lag, one cycle per semitone, so a small detune still changes the shape.
WAVE_VIEW = (182, 344, 160, 52)            # x, y, w, h on the panel, in place of the WAVE label
WAVE_FRAMES = 37
WAVE_POINTS = [(1.0, 0.0, 0.30, 0.0, 0.0, 1.0), (0.0, 0.0, 0.50, 1.0, 0.0, 0.0), (0.8, 0.0, 0.50, 0.8, 0.0, 0.0),
               (1.0, 0.0, 0.50, 0.0, 0.0, 0.0), (0.8, 0.0, 0.50, 0.0, 0.8, 0.0), (0.0, 0.0, 0.50, 0.0, 1.0, 0.0),
               (0.0, 0.75, 0.50, 0.0, 0.75, 0.0)]   # == kWavePoints: sq1, saw1, pw, tri2, saw2, fm
TUNE_VIEW = [0.0, 0.05, 0.1, 0.15, 0.25, 0.4, 0.6, 0.8] + [float(k) for k in range(1, 25)]   # == kTuneViewSt


def wave_mix(w01, tune, n=2400):
    """The summed oscillator signal over two VCO1 cycles, n samples (MooPhon.cpp wavePoint and the voice's mix)."""
    pos = min(max(w01, 0.0), 1.0) * (len(WAVE_POINTS) - 1)
    i = min(int(pos), len(WAVE_POINTS) - 2)
    t = pos - i
    sq1, saw1, pw, tri2, saw2, fm = [a + (b - a) * t for a, b in zip(WAVE_POINTS[i], WAVE_POINTS[i + 1])]
    u = np.arange(n) * (2.0 / n)                                     # time in VCO1 cycles
    r = 2.0 ** (tune / 12.0)
    lag = tune if tune < 1.0 else 0.0                                # the beat under a semitone: VCO2 lags
    p2 = r * u - lag
    tri = 4.0 * np.abs((p2 + 0.25) % 1.0 - 0.5) - 1.0                # VCO2 triangle
    s2 = 2.0 * (p2 % 1.0) - 1.0
    # VCO1: exponential FM from VCO2's triangle, up to +-2 octaves (fastExp2(fmDepth * 2 * t2))
    p1 = np.cumsum(2.0 ** (fm * 2.0 * tri)) * (2.0 / n)
    f1 = p1 % 1.0
    sq = np.where(f1 < pw, 1.0, -1.0)
    s1 = 2.0 * f1 - 1.0
    return sq * sq1 + s1 * saw1 + tri * tri2 + s2 * saw2


def wave_view_strip(tune):
    """WAVE_FRAMES frames of the WAVE scope at one TUNE 2 value: a yellow trace with a soft glow."""
    w, h = WAVE_VIEW[2:]
    Q = 4
    out = Image.new("RGBA", (w, h * WAVE_FRAMES), (0, 0, 0, 0))
    for f in range(WAVE_FRAMES):
        y = wave_mix(f / (WAVE_FRAMES - 1.0), tune)
        lo, hi = float(y.min()), float(y.max())
        mid, half = (hi + lo) / 2.0, max((hi - lo) / 2.0, 1e-3)
        y = (y - mid) / half                                         # each frame fills the scope, as a scope would
        mx, my = 6, 8
        xs = mx + np.linspace(0, w - 2 * mx, len(y))
        ys = h / 2.0 - y * (h / 2.0 - my)
        pts = [(float(a) * Q, float(b) * Q) for a, b in zip(xs, ys)]
        tr = Image.new("RGBA", (w * Q, h * Q), (0, 0, 0, 0))
        ImageDraw.Draw(tr).line(pts, fill=YELLOW + (255,), width=int(2.2 * Q), joint="curve")
        glow = Image.new("RGBA", (w * Q, h * Q), (0, 0, 0, 0))
        ImageDraw.Draw(glow).line(pts, fill=YELLOW + (110,), width=int(6 * Q), joint="curve")
        fr = Image.alpha_composite(glow.filter(ImageFilter.GaussianBlur(3 * Q)), tr)
        out.paste(fr.resize((w, h), Image.LANCZOS), (0, f * h))
    return out


def draw_panel(midi=False, bare=False):
    """The panel. midi: the MIDI MAP tab's: one big OLED over the whole right part instead of the screen, faders
    and LED column."""
    S = SS
    im = Image.new("RGBA", (W * S, H * S), PANEL + (255,))
    # subtle vertical brushed grain and a soft vignette
    rng = np.random.default_rng(7)
    grain = rng.normal(0, 3.0, (H * S, 1)).repeat(W * S, 1) + rng.normal(0, 1.6, (H * S, W * S))
    base = np.array(im).astype(np.float32)
    yy, xx = np.mgrid[0:H * S, 0:W * S]
    vig = 1.0 - 0.10 * (((xx / (W * S) - 0.5) ** 2 + (yy / (H * S) - 0.45) ** 2) * 2.2)
    base[..., :3] = np.clip(base[..., :3] * vig[..., None] + grain[..., None], 0, 255)
    im = Image.fromarray(base.astype(np.uint8), "RGBA")
    d = ImageDraw.Draw(im)
    s = lambda v: v * S

    # screws
    for x, y in [(16, 16), (W - 16, 16), (16, H - 16), (W - 16, H - 16)]:
        d.ellipse([s(x - 9), s(y - 9), s(x + 9), s(y + 9)], fill=(24, 26, 29, 255))
        d.ellipse([s(x - 7), s(y - 7), s(x + 7), s(y + 7)], fill=(70, 74, 80, 255))
        d.line([s(x - 4), s(y - 4), s(x + 4), s(y + 4)], fill=(24, 26, 29, 255), width=s(2))
        d.line([s(x - 4), s(y + 4), s(x + 4), s(y - 4)], fill=(24, 26, 29, 255), width=s(2))

    if bare:                               # the MPE VIEW tab: the panel and its screws only
        return im.resize((W, H), Image.LANCZOS)
    if midi:
        x0, y0, x1, y1 = MAP_BOX
        d.rectangle([s(x0 - 4), s(y0 - 18), s(x1 + 4), s(y0 - 12)], fill=YELLOW + (255,))
        d.rectangle([s(x0 - 8), s(y0 - 8), s(x1 + 8), s(y1 + 8)], fill=(12, 13, 15, 255), outline=(70, 74, 80, 255), width=s(2))
        return im.resize((W, H), Image.LANCZOS)

    # logo: wide black letters, yellow, with horizontal stripes
    logo = Image.new("L", (s(560), s(80)), 0)
    ld = ImageDraw.Draw(logo)
    ld.text((0, s(40)), "MooPhon", font=font(s(84)), fill=255, anchor="lm")
    bb = logo.getbbox()
    logo = logo.crop(bb).resize((s(430), s(56)), Image.LANCZOS)
    arr = np.array(logo)
    for y in range(arr.shape[0]):
        if (y // S) % 7 in (2, 5):
            arr[y, :] = 0
    logo = Image.fromarray(arr, "L")
    im.paste(Image.new("RGBA", logo.size, YELLOW + (255,)), (s(66), s(30)), logo)
    d.polygon([(s(66), s(96)), (s(470), s(96)), (s(482), s(90)), (s(496), s(90)), (s(496), s(93)), (s(484), s(93)),
               (s(472), s(99)), (s(66), s(99))], fill=TEAL + (255,))

    # knob scales
    for label, (_, cx, cy, _kr, col, R, rw, ly, scale) in KNOBS.items():
        kr = knob_r(R, rw)
        if scale == "wave":
            n = len(WAVE_GLYPHS)
            span = 270.0 / n
            for i in range(n):
                a0 = -135 + i * span + 1.6
                thick_arc(d, s(cx), s(cy), s(R), s(rw), a0, a0 + span - 3.2, col + (255,))
                ac = math.radians(-135 + (i + 0.5) * span)
                draw_glyph(d, WAVE_GLYPHS[i], s(cx + (R + 20) * math.sin(ac)), s(cy - (R + 20) * math.cos(ac)), s(22), col + (255,))
        else:
            thick_arc(d, s(cx), s(cy), s(R), s(rw), -135, 135, col + (255,))
            if scale:
                Ro = R + 9
                pts = arc_pts(s(cx), s(cy), s(Ro), -135, 135, 96)
                d.line(pts, fill=col + (255,), width=s(2))
                lo, mid, hi = scale
                f = s(15)
                for txt, ang, rr in [(lo, -140, Ro + 12), (mid, 0, Ro + 11), (hi, 140, Ro + 12)]:
                    if txt:
                        a = math.radians(ang)
                        spaced_text(d, (s(cx) + s(rr) * math.sin(a), s(cy) - s(rr) * math.cos(a)), txt, f, WHITE + (255,), spacing=0.02)
        # centre mark: a gap in the ring, panel colour (as in the panel design)
        d.line([s(cx), s(cy - R - 2), s(cx), s(cy - R + rw + 2)], fill=PANEL + (255,), width=s(3))
        # a dark well under the knob
        d.ellipse([s(cx - kr - 3), s(cy - kr - 3), s(cx + kr + 3), s(cy + kr + 3)], fill=(22, 24, 27, 255))
        if label == "WAVE":                # the WAVE scope's window takes the label's place
            x, y, w, h = WAVE_VIEW
            d.rounded_rectangle([s(x), s(y), s(x + w), s(y + h)], radius=s(7), fill=(22, 24, 27, 255),
                                outline=(64, 68, 74, 255), width=s(1))
            d.line([s(x + 6), s(y + h / 2.0), s(x + w - 6), s(y + h / 2.0)], fill=(70, 66, 30, 255), width=s(1))
        else:
            spaced_text(d, (s(cx), s(ly)), label, s(17), TEAL_LBL + (255,))

    # OLED bezel and the yellow bars
    ox0, oy0, ox1, oy1 = OLED_X, OLED_Y, OLED_X + OW * PX, OLED_Y + OLED_H * PX
    d.rectangle([s(ox0 - 4), s(oy0 - 26), s(ox1 + 4), s(oy0 - 14)], fill=YELLOW + (255,))
    d.rectangle([s(ox0 - 8), s(oy0 - 8), s(ox1 + 8), s(oy1 + 8)], fill=(12, 13, 15, 255), outline=(70, 74, 80, 255), width=s(2))
    d.rectangle([s(ox0 - 4), s(oy1 + 11), s(ox1 + 4), s(oy1 + 18)], fill=YELLOW + (255,))

    # fader plates
    plate = trimmed("fader_plate.png", PLATE_W)
    plate = plate.resize((plate.width * S, PLATE_H * S), Image.LANCZOS)
    for x in FADER_X:
        im.alpha_composite(plate, (s(x) - plate.width // 2, s(PLATE_Y)))

    # the well under the POLY button
    bx, by = POLY_BTN
    d.ellipse([s(bx - BTN_R - 4), s(by - BTN_R - 4), s(bx + BTN_R + 4), s(by + BTN_R + 4)], fill=(22, 24, 27, 255))

    # the MIDI LED in a hatched round, its name, the meter glyph and stripes
    for (hx, hy, _), ring in ((MIDI_LED, YELLOW),):
        hr = 19
        d.ellipse([s(hx - hr), s(hy - hr), s(hx + hr), s(hy + hr)], fill=ring + (255,))
        for k in range(-hr, hr, 6):
            d.line([s(hx - hr), s(hy + k), s(hx + hr), s(hy + k)], fill=PANEL + (255,), width=s(2))
        d.ellipse([s(hx - 11), s(hy - 11), s(hx + 11), s(hy + 11)], fill=(18, 19, 21, 255))   # the LED's socket
    spaced_text(d, (s(CX), s(MIDI_LED[1] + 31)), "MIDI", s(14), TEAL_LBL + (255,), spacing=0.06)
    for i, hgt in enumerate([2, 3, 4, 3, 5]):
        x0 = CX - 19 + i * 8
        for j in range(hgt):
            d.rectangle([s(x0), s(540 - j * 6), s(x0 + 5), s(540 - j * 6 + 3)], fill=YELLOW + (255,))
    d.line([s(CX - 22), s(600), s(CX + 22), s(600)], fill=TEAL + (255,), width=s(3))
    d.line([s(CX - 22), s(600), s(CX - 13), s(589)], fill=TEAL + (255,), width=s(3))
    for i in range(4):
        x0 = CX - 10 + i * 8
        d.polygon([(s(x0), s(596)), (s(x0 + 6), s(588)), (s(x0 + 10), s(588)), (s(x0 + 4), s(596))], fill=YELLOW + (255,))
    return im.resize((W, H), Image.LANCZOS)


def page_background(panel, page, oled_img):
    im = panel.copy()
    d = ImageDraw.Draw(im)
    for x, slot in zip(BTN_X, BUTTONS[page]):
        if slot and len(slot) == 3:            # a button that comes and goes brings its own bezel (the lamp)
            # no caption: the OLED's bottom line names each button (dim while off, inverted while on)
            d.ellipse([x - BTN_R - 4, BTN_Y - BTN_R - 4, x + BTN_R + 4, BTN_Y + BTN_R + 4], fill=(22, 24, 27, 255))
    im.alpha_composite(oled_img, (OLED_X, OLED_Y))
    return im


# ---- the MPE page's pads: one per voice, live -------------------------------------------------------------------
# The plugin's read-only "Viz Pad k" picks a frame: 0 idle, else 1 + (z * 3 + y) * 7 + x, with x 0..6 the note's
# pitch bend (left to right), y 0..2 its slide (bottom to top) and z 0..3 its pressure; "Viz Note k" names the note.
# The blob grows, thickens and turns from teal to yellow with pressure, so a harder press shows at a glance.
NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]

# ---- the MPE VIEW tab -------------------------------------------------------------------------------------------
# Every MPE control on one page, round one big live pad. The pad shows the newest held note: where it is pressed
# (left to right its pitch bend, bottom to top its slide) and how hard (a soft round heat mark, no outline, that grows
# to half the pad's height and turns from teal to yellow). The header holds MPE on / off, the zone, the channels and the two parameter locks; PRESS, SLIDE and BEND
# each have a row: on / off and the live amount on the left, an arrow, then where it goes (a menu), how much (DEPTH)
# and the destination's value as set (a white tick, SET) and as played now (the teal fill, NOW). BEND goes to pitch,
# over its BEND RANGE. The plugin publishes the live values as read-only "Viz ..." parameters (MooPhon.cpp
# updateViz()); the settings are the generated "MPE ..." parameters, which the controls here only show and set.
VIZ_CELLS = 9
MV_PAD = (40, 104, 456, 456)               # x, y, w, h
MV_PAD_IN = 52                             # the spot's centre stays this far inside the pad
MV_MASK = (0, 14, 576, 628)                # around the pad (x0, y0, x1, y1): drawn over the spots (mv_padmask.png)
MV_BLOB, MV_BLOB_N = 240, 21               # the spot's picture and its pressure steps
MV_BLOB_R = (22, 120)                      # the spot's radius, lightest to hardest press: at its hardest it spans half
                                           # the pad's height (456), its soft edge fading out by this radius
MV_X0, MV_X1 = 528, 1248                   # the expression rows
MV_ROWS = {"PRESS": 104, "SLIDE": 264, "BEND": 424}
MV_ROW_TITLE = {"PRESS": "PRESS", "SLIDE": "Y AXIS", "BEND": "X AXIS"}   # the pad's axes; the MPE name under it
MV_ROW_H = 144
MV_R = 320                                 # in a row: where the destination's side starts
MV_BAR = (MV_R, 78, 388, 22)               # in a row: the destination's bar
MV_METER = (24, 108, 220, 14)              # in a row: the live amount
MV_CELL_H = 60                             # a menu or depth cell: its caption above, its value below
# header (y 22..82): (name, x, w, kind, parameter, caption or lamp text)
MV_HEAD_Y = 22
MV_HEAD = [("on", 548, 116, "lamp", "MPE On", ("ON", None)),
           ("zone", 676, 184, "menu", "MPE Zone", "ZONE"),
           ("channels", 872, 156, "menu", "MPE Channels", "CHANNELS"),
           ("lock midi", 1040, 104, "lamp", "MPE Parameter Lock", ("LOCK", "MIDI")),
           ("lock expr", 1146, 104, "lamp", "MPE Perf Param Lock", ("LOCK", "EXPR"))]
MV_DESTS = ["CUTOFF", "WAVE", "RESO", "VCA", "PITCH", "SPACE MIX"]   # == MooPhon.cpp MpeDest
GREY = (120, 128, 134)
WHITE_TXT = (240, 242, 244)
# a row's cells, x from MV_X0, y from the row's top: (x, y, w)
MV_DEST = (MV_R, 8, 194)
MV_DEPTH = (MV_R + 204, 8, 184)
MV_RANGE = (MV_R + 194, 40, 194)


def mv_cell_centre(i, j):
    x0, y0, w, h = MV_PAD
    return (x0 + MV_PAD_IN + i * (w - 2 * MV_PAD_IN) / (VIZ_CELLS - 1.0),
            y0 + h - MV_PAD_IN - j * (h - 2 * MV_PAD_IN) / (VIZ_CELLS - 1.0))


def text_strip(texts, w, h, size, colour, path=FONT_BOLD, align="l"):
    out = Image.new("RGBA", (w, h * len(texts)))
    d = ImageDraw.Draw(out)
    f = font(size, path)
    for k, t in enumerate(texts):
        if align == "l":
            d.text((2, k * h + h / 2.0), t, font=f, fill=colour + (255,), anchor="lm")
        elif align == "r":
            d.text((w - 2, k * h + h / 2.0), t, font=f, fill=colour + (255,), anchor="rm")
        else:
            d.text((w / 2.0, k * h + h / 2.0), t, font=f, fill=colour + (255,), anchor="mm")
    return out


def bar_strip(w, h, n, kind):
    """kind "fill": a teal fill from the left, frame k to k / (n - 1) of the width; "tick": a white tick there;
    "meter": a thin yellow fill."""
    S = 3
    out = Image.new("RGBA", (w, h * n))
    for k in range(n):
        im = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        x = 3 * S + (w - 6) * S * k / (n - 1.0)
        if kind == "fill":
            d.rounded_rectangle([3 * S, 3 * S, max(3 * S + 1, x), (h - 3) * S], radius=3 * S, fill=TEAL + (230,))
        elif kind == "tick":
            d.rectangle([x - 1.5 * S, 0, x + 1.5 * S, h * S], fill=(250, 250, 250, 255))
            d.polygon([(x - 5 * S, 0), (x + 5 * S, 0), (x, 5 * S)], fill=(250, 250, 250, 255))
        else:
            d.rounded_rectangle([2 * S, 2 * S, max(2 * S + 1, x), (h - 2) * S], radius=2 * S, fill=YELLOW + (255,))
        out.paste(im.resize((w, h), Image.LANCZOS), (0, k * h))
    return out


def depth_strip(w, h):
    """DEPTH -100..100 % over a whole cell: its caption, a bar from the centre (yellow up, teal down) and the value."""
    S = 3
    out = Image.new("RGBA", (w, h * 201))
    f = font(22 * S, FONT_BLACK)
    fc = font(13 * S, FONT_BOLD)
    for k in range(201):
        v = k - 100
        im = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0))
        d = ImageDraw.Draw(im)
        d.text((12 * S, 13 * S), "DEPTH", font=fc, fill=GREY + (255,), anchor="lm")
        bx0, bx1, cy = 12 * S, 102 * S, 40 * S
        d.rounded_rectangle([bx0, cy - 5 * S, bx1, cy + 5 * S], radius=4 * S, fill=(40, 44, 48, 255))
        mid = (bx0 + bx1) / 2.0
        end = mid + (bx1 - bx0) / 2.0 * v / 100.0
        if v:
            d.rounded_rectangle([min(mid, end), cy - 5 * S, max(mid, end), cy + 5 * S], radius=3 * S,
                                fill=(YELLOW if v > 0 else TEAL) + (255,))
        d.rectangle([mid - S, cy - 9 * S, mid + S, cy + 9 * S], fill=(200, 204, 208, 255))
        d.text((w * S - 12 * S, cy), "%+d%%" % v if v else "0%", font=f, fill=WHITE_TXT + (255,), anchor="rm")
        out.paste(im.resize((w, h), Image.LANCZOS), (0, k * h))
    return out


def mv_local(children, w, h, actions):
    """A local component of the MPE VIEW tab: a focus ring, then its children (all bound to Data)."""
    clear = {"version": 1, "colour": "00000000", "image": ""}
    focus = {"version": 2, "componentData": {"version": 1, "name": "focus", "type": "Focus",
                                             "data": {"version": 1, "backgroundColour": "14ffffff", "outlineColour": "ff63cfd0",
                                                      "backgroundInset": 2.0, "outlineThickness": 2.0}},
             "handle remapping": {"version": 1, "map": []},
             "bounds": {"version": 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show", "whenVisible": "WhenFocussed",
                        "boundsType": "Absolute", "bounds": "0 0 %d %d" % (w, h)}}
    kids = [focus]
    for name, ctype, data, (x, y, cw, ch) in children:
        kids.append({"version": 2, "componentData": {"version": 1, "name": name, "type": ctype, "data": data},
                     "handle remapping": {"version": 1, "map": []},
                     "bounds": {"version": 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show", "whenVisible": "Always",
                                "boundsType": "Absolute", "bounds": "%d %d %d %d" % (x, y, cw, ch)}})
    return {"version": 2, "actions": actions, "backgroundData": {"version": 1, "focussed": clear, "unfocussed": clear},
            "ignoreMousePresses": False, "disableCoarseDataWheel": False, "componentsData": kids}


def mv_act(on, handler, overlay=""):
    return {"version": 1, "onAction": on, "handler": handler, "handleName": "Data", "additionalData": overlay}


def save_mpe_view(P):
    """The MPE VIEW tab's background and pictures; returns its components and the local definitions they use."""
    S = SS
    bg = draw_panel(bare=True).resize((W * S, H * S), Image.LANCZOS)
    d = ImageDraw.Draw(bg)
    s = lambda v: v * S

    def cell(x, y, w, caption):             # a menu or depth cell: a dark box, its caption at the top left
        d.rounded_rectangle([s(x), s(y), s(x + w), s(y + MV_CELL_H)], radius=s(9), fill=(14, 15, 17, 255),
                            outline=(76, 82, 88, 255), width=s(2))
        d.text((s(x + 12), s(y + 13)), caption, font=font(s(13), FONT_BOLD), fill=GREY + (255,), anchor="lm")

    def chevron(x, y):
        d.polygon([(s(x - 8), s(y - 4)), (s(x + 8), s(y - 4)), (s(x), s(y + 5))], fill=YELLOW + (255,))

    # title, rule
    d.rectangle([s(28), s(8), s(1252), s(13)], fill=YELLOW + (255,))
    # no title: the MPE | MIDI switch (SUBSW) names the page
    d.line([s(28), s(92), s(1252), s(92)], fill=(70, 76, 82, 255), width=s(2))
    # the header's controls
    for name, x, w, kind, param, cap in MV_HEAD:
        if kind == "menu":
            cell(x, MV_HEAD_Y, w, cap)
            chevron(x + w - 20, MV_HEAD_Y + 40)
        else:
            t1, t2 = cap
            tx = x + 8 + 2 * (BTN_R + 2) + 10
            if t2:
                d.text((s(tx), s(MV_HEAD_Y + 20)), t1, font=font(s(18)), fill=TEAL_LBL + (255,), anchor="lm")
                d.text((s(tx), s(MV_HEAD_Y + 42)), t2, font=font(s(14), FONT_BOLD), fill=GREY + (255,), anchor="lm")
            elif param != "MPE On":            # MPE ON's caption follows it (mv_onoff.png)
                d.text((s(tx), s(MV_HEAD_Y + 30)), t1, font=font(s(24)), fill=TEAL_LBL + (255,), anchor="lm")
    # the pad: a dark rubber square with a faint grid of the spots it can show
    x0, y0, w, h = MV_PAD
    d.rounded_rectangle([s(x0 - 6), s(y0 - 6), s(x0 + w + 6), s(y0 + h + 6)], radius=s(26), fill=(16, 17, 19, 255))
    d.rounded_rectangle([s(x0), s(y0), s(x0 + w), s(y0 + h)], radius=s(22), fill=(36, 39, 43, 255),
                        outline=(84, 90, 96, 255), width=s(2))
    for i in range(VIZ_CELLS):
        for j in range(VIZ_CELLS):
            cx, cy = mv_cell_centre(i, j)
            r = 2.2 if (i, j) == (VIZ_CELLS // 2, VIZ_CELLS // 2) else 1.4
            d.ellipse([s(cx - r), s(cy - r), s(cx + r), s(cy + r)], fill=(80, 88, 94, 255))

    def tri(cx, cy, dx, dy):                # a small arrowhead pointing (dx, dy)
        px, py = -dy, dx
        d.polygon([(s(cx + 6 * dx), s(cy + 6 * dy)), (s(cx - 4 * dx + 5 * px), s(cy - 4 * dy + 5 * py)),
                   (s(cx - 4 * dx - 5 * px), s(cy - 4 * dy - 5 * py))], fill=GREY + (255,))
    # the axes by what they show (X: the note's bend, Y: its slide), so it is plain which way to move a finger
    d.text((s(x0 + w / 2), s(y0 + h - 18)), "X AXIS", font=font(s(14), FONT_BOLD), fill=GREY + (255,), anchor="mm")
    tri(x0 + w / 2 - 46, y0 + h - 18, -1, 0); tri(x0 + w / 2 + 46, y0 + h - 18, 1, 0)
    d.text((s(x0 + 18), s(y0 + 22)), "Y AXIS", font=font(s(14), FONT_BOLD), fill=GREY + (255,), anchor="lm")
    tri(x0 + 86, y0 + 22, 0, -1)
    # the rows
    for name, y in MV_ROWS.items():
        d.rounded_rectangle([s(MV_X0), s(y), s(MV_X1), s(y + MV_ROW_H - 8)], radius=s(14), fill=(30, 33, 37, 255),
                            outline=(62, 68, 74, 255), width=s(2))
        nx = MV_X0 + 24 if name == "BEND" else MV_X0 + 56      # PRESS and SLIDE have their on / off lamp first
        title = MV_ROW_TITLE[name]
        d.text((s(nx), s(y + 28)), title, font=font(s(24)), fill=TEAL_LBL + (255,), anchor="lm")
        sub = {"PRESS": "PRESSURE", "SLIDE": "SLIDE  UP / DOWN", "BEND": "BEND  LEFT / RIGHT"}[name]
        sx = max(nx + 100, nx + font(24).getlength(title) + 14)
        d.text((s(sx), s(y + 30)), sub, font=font(s(13), FONT_BOLD), fill=GREY + (255,), anchor="lm")
        ax = MV_X0 + 262                    # the arrow: the expression goes to the destination
        d.line([s(ax), s(y + 66), s(ax + 36), s(y + 66)], fill=YELLOW + (255,), width=s(3))
        d.polygon([(s(ax + 36), s(y + 58)), (s(ax + 50), s(y + 66)), (s(ax + 36), s(y + 74))], fill=YELLOW + (255,))
        if name != "BEND":
            cx_, cy_, cw_ = MV_DEST
            cell(MV_X0 + cx_, y + cy_, cw_, "DESTINATION")
            chevron(MV_X0 + cx_ + cw_ - 20, y + cy_ + 40)
            cx_, cy_, cw_ = MV_DEPTH
            cell(MV_X0 + cx_, y + cy_, cw_, "")          # its caption is in the depth picture
            bx, by, bw, bh = MV_BAR
            d.rounded_rectangle([s(MV_X0 + bx), s(y + by), s(MV_X0 + bx + bw), s(y + by + bh)], radius=s(5),
                                fill=(14, 15, 17, 255), outline=(70, 76, 82, 255), width=s(1))
            d.text((s(MV_X0 + bx), s(y + by + bh + 16)), "NOW", font=font(s(13), FONT_BOLD), fill=TEAL_LBL + (255,), anchor="lm")
            d.text((s(MV_X0 + bx + bw - 66), s(y + by + bh + 16)), "SET", font=font(s(13), FONT_BOLD), fill=(230, 232, 234, 255), anchor="lm")
            mx, my, mw, mh = MV_METER
            d.rounded_rectangle([s(MV_X0 + mx), s(y + my), s(MV_X0 + mx + mw), s(y + my + mh)], radius=s(4),
                                fill=(14, 15, 17, 255), outline=(62, 68, 74, 255), width=s(1))
        else:
            d.text((s(MV_X0 + MV_R), s(y + 70)), "PITCH", font=font(s(30)), fill=WHITE_TXT + (255,), anchor="lm")
            cx_, cy_, cw_ = MV_RANGE
            cell(MV_X0 + cx_, y + cy_, cw_, "BEND RANGE")
            chevron(MV_X0 + cx_ + cw_ - 20, y + cy_ + 40)
    save(bg.resize((W, H), Image.LANCZOS), "bg_%s.png" % slug(MPEV))

    # what lies around the pad, drawn again over the spots: a hard press near an edge is cut off by the pad's rim, as
    # a real press is, instead of spilling over the panel and the rows beside it
    x0, y0, w, h = MV_PAD
    mk = bg.resize((W, H), Image.LANCZOS).crop(MV_MASK)
    hole = Image.new("L", (mk.width * S, mk.height * S), 255)
    ImageDraw.Draw(hole).rounded_rectangle([s(x0 + 3 - MV_MASK[0]), s(y0 + 3 - MV_MASK[1]), s(x0 + w - 3 - MV_MASK[0]),
                                            s(y0 + h - 3 - MV_MASK[1])], radius=s(19), fill=0)
    mk.putalpha(hole.resize(mk.size, Image.LANCZOS))
    save(mk, "mv_padmask.png")

    # pictures
    # the spot: a soft heat mark, densest and lightest at its centre, fading to nothing at its edge (no outline); it
    # grows with pressure and turns from teal to yellow
    blob = Image.new("RGBA", (MV_BLOB, MV_BLOB * MV_BLOB_N))
    yy, xx = np.mgrid[0:MV_BLOB, 0:MV_BLOB].astype(np.float32) + 0.5
    rr = np.hypot(xx - MV_BLOB / 2.0, yy - MV_BLOB / 2.0)
    for k in range(MV_BLOB_N):
        t = k / (MV_BLOB_N - 1.0)
        col = np.array([TEAL[c] + (YELLOW[c] - TEAL[c]) * t for c in range(3)], np.float32)
        R = MV_BLOB_R[0] + (MV_BLOB_R[1] - MV_BLOB_R[0]) * t
        u = np.clip(rr / R, 0.0, 1.0)
        a = np.exp(-0.6 * u * u) * (1.0 - u * u) ** 1.2            # a wide soft dome, brought to exactly 0 at R
        hot = np.exp(-6.0 * u * u)[..., None]                       # the core runs lighter, like the warmest spot
        rgb = col * (1.0 - 0.45 * hot) + np.array([255.0, 250.0, 230.0], np.float32) * 0.45 * hot
        frame = np.dstack([rgb, (240.0 * a)[..., None]]).clip(0, 255).astype(np.uint8)
        blob.paste(Image.fromarray(frame, "RGBA"), (0, k * MV_BLOB))
    save(blob, "mv_blob.png")
    # the left column's spot would start left of the screen: the same strip with that part cut off
    cut = int(math.ceil(MV_BLOB / 2.0 - mv_cell_centre(0, 0)[0]))
    if cut > 0:
        save(blob.crop((cut, 0, MV_BLOB, blob.height)), "mv_blob_l.png")
    notes = ["-"] + ["%s%d" % (NOTE_NAMES[n % 12], n // 12 - 2) for n in range(128)]
    save(text_strip(notes, 110, 40, 30, WHITE_TXT, FONT_BLACK, "r"), "mv_note.png")
    save(text_strip(["%d%%" % v for v in range(101)], 130, 44, 36, WHITE_TXT, FONT_BLACK), "mv_pct.png")
    save(text_strip(["%+d ST" % v if v else "0 ST" for v in range(-96, 97)], 150, 44, 36, WHITE_TXT, FONT_BLACK), "mv_semis.png")
    VAL_W, VAL_H2 = 150, 32                             # a cell's value: under its caption, left of its chevron
    save(text_strip(MV_DESTS, VAL_W, VAL_H2, 24, WHITE_TXT, FONT_BLACK), "mv_dest.png")
    save(text_strip(["\u00b1%d ST" % v for v in range(97)], VAL_W, VAL_H2, 24, WHITE_TXT, FONT_BLACK), "mv_range.png")
    save(text_strip(["LOWER", "UPPER"], VAL_W, VAL_H2, 24, WHITE_TXT, FONT_BLACK), "mv_zone.png")
    save(text_strip(["%d" % v for v in range(1, 16)], 110, VAL_H2, 24, WHITE_TXT, FONT_BLACK), "mv_channels.png")
    save(depth_strip(MV_DEPTH[2], MV_CELL_H), "mv_depthbar.png")
    save(text_strip(["%d" % v for v in range(101)], 46, 22, 15, TEAL_LBL, FONT_BOLD), "mv_now.png")
    save(text_strip(["%d" % v for v in range(101)], 46, 22, 15, (230, 232, 234), FONT_BOLD), "mv_set.png")
    bx, by, bw, bh = MV_BAR
    save(bar_strip(bw, bh, 51, "fill"), "mv_fill.png")
    save(bar_strip(bw, bh, 51, "tick"), "mv_tick.png")
    mx, my, mw, mh = MV_METER
    save(bar_strip(mw, mh, 41, "meter"), "mv_meter.png")
    OFF_X = MV_X0 + MV_R - 8                            # a row whose expression is off: its destination side greyed
    for name in ("PRESS", "SLIDE"):
        im = Image.new("RGBA", (MV_X1 - OFF_X, MV_ROW_H - 8), (0, 0, 0, 0))
        ImageDraw.Draw(im).rounded_rectangle([0, 0, im.width - 1, im.height - 1], radius=14, fill=(24, 26, 30, 236))
        ImageDraw.Draw(im).text((im.width / 2, im.height / 2), MV_ROW_TITLE[name] + " IS OFF", font=font(22, FONT_BOLD), fill=GREY + (255,), anchor="mm")
        save(im, "mv_off_%s.png" % name.lower())
    COVER = (MV_X0, MV_ROWS["PRESS"] - 4, MV_X1 - MV_X0, MV_ROWS["BEND"] + MV_ROW_H - MV_ROWS["PRESS"])
    im = Image.new("RGBA", COVER[2:], (0, 0, 0, 0))
    ImageDraw.Draw(im).rounded_rectangle([0, 0, im.width - 1, im.height - 1], radius=16, fill=(24, 26, 30, 242))
    ImageDraw.Draw(im).text((im.width / 2, im.height / 2 - 18), "MPE IS OFF", font=font(34), fill=YELLOW + (255,), anchor="mm")
    ImageDraw.Draw(im).text((im.width / 2, im.height / 2 + 22), "TAP HERE TO TURN IT ON.  WHILE OFF, THE PAD SHOWS AFTERTOUCH AND THE BEND WHEEL",
                            font=font(15, FONT_BOLD), fill=GREY + (255,), anchor="mm")
    save(im, "mv_mpe_off.png")

    # local definitions: a choice cell and the depth cell. The MPC's menu overlay lists no names for an external
    # plugin (SDK issue 14: blank rows), so a tap on a choice cell opens the knob overlay, which shows the chosen
    # name and steps through the list; ZONE has two choices, so a tap flips it. The wheel and Q-Link step them too.
    defs = []
    menu_acts = [mv_act("Mouse Down", "Q-Link"), mv_act("Mouse Down", "Show Overlay", "knob overlay"),
                 mv_act("Enter Pressed", "Show Overlay", "knob overlay")]
    flip_acts = [mv_act("Mouse Down", "Q-Link"), mv_act("Mouse Down", "Toggle Switch")]

    def strip_child(f, n, x, y, w_, h_):
        return ("value", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": f, "numFrames": n,
                                   "handleName": "Data"}, (x, y, w_, h_))
    for key, f, n, w_ in (("Zone", "mv_zone.png", 2, 184), ("Channels", "mv_channels.png", 15, 156),
                          ("Dest", "mv_dest.png", 6, MV_DEST[2]), ("Range", "mv_range.png", 97, MV_RANGE[2])):
        vw = 110 if key == "Channels" else VAL_W
        defs.append(("mooMv%s" % key, mv_local([strip_child(f, n, 12, 24, vw, VAL_H2)], w_, MV_CELL_H,
                                               flip_acts if key == "Zone" else menu_acts)))
    defs.append(("mooMvDepth", mv_local([("depth", "Knob", {"version": 3, "knobType": "FilmStrip", "filmStrip": "mv_depthbar.png",
                                                              "numFrames": 201, "invert": False, "dragOrientation": "Horizontal",
                                                              "handleName": "Data"}, (0, 0, MV_DEPTH[2], MV_CELL_H))],
                                         MV_DEPTH[2], MV_CELL_H,
                                         [mv_act("Mouse Down", "Q-Link"), mv_act("Double Click", "Show Overlay", "knob overlay bipolar"),
                                          mv_act("Enter Pressed", "Show Overlay", "knob overlay bipolar")])))

    def pic(name, f, n, handle, x, y, w, h, cond=None):
        data = ({"version": 2, "imageType": "FilmStrip", "colour": "0", "image": f, "numFrames": n, "handleName": "Data"}
                if n > 1 else {"version": 2, "imageType": "Regular", "colour": "0", "image": f})
        return entry(name, "Image", data, handle if n > 1 else None, bounds(x, y, w, h, "No", cond))

    def use(name, key, handle, x, y, w_, cond=None):
        return entry(name, key, {"version": 1, "handleName": "Data"}, handle, bounds(x, y, w_, MV_CELL_H, "Yes", cond))

    clears = set()

    def switch(name, param, lx, ly, zone, cond=None, img="lamp.png"):
        """A white button's lamp at (lx, ly) and a clear button over its zone (x, y, w, h), bound to param."""
        r = BTN_R + LAMP_PAD
        zx, zy, zw, zh = zone
        if (zw, zh) not in clears:
            clears.add((zw, zh))
            save(Image.new("RGBA", (zw, zh), (0, 0, 0, 0)), "clear_mv_%dx%d.png" % (zw, zh))
        f = "clear_mv_%dx%d.png" % (zw, zh)
        return [entry(name + " lamp", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": img,
                                                "numFrames": 2, "handleName": "Data"}, P[param],
                      bounds(lx - r, ly - r, 2 * r, 2 * r, "No", cond)),
                entry(name + " switch", "Button", {"version": 2, "onImage": f, "offImage": f, "buttonId": 1, "numButtonsInGroup": 1,
                                                   "handleName": "Data", "gestureBehaviour": "Instant"},
                      P[param], bounds(zx, zy, zw, zh, "Yes", cond))]

    e = []
    ON = "IndexedEnabling/1/2/%s" % P["MPE On"]       # the rows' controls work only while MPE is on; the cover takes their place
    # MPE on / off: one tap flips MPE On and MPE Parameter Lock together (two Toggle Switch actions), as the MPC
    # does when it turns MPE on, so browsing programs keeps the MIDI settings while MPE is on. ON in the header, and
    # with MPE off the cover over the rows (a tap there turns MPE on).
    def mpe_on_control(name, child, b):
        c = entry(name, "mooMvOn_%s" % name.replace(" ", "_"), {"version": 1, "handleName": "Data"}, P["MPE On"], b)
        c["handle remapping"]["map"].append({"key": "Lock", "value": P["MPE Parameter Lock"]})
        w_, h_ = (int(v) for v in b["bounds"].split()[2:])
        acts = [{"version": 1, "onAction": "Mouse Down", "handler": "Toggle Switch", "handleName": h, "additionalData": ""}
                for h in ("Data", "Lock")]
        defs.append(("mooMvOn_%s" % name.replace(" ", "_"), mv_local([child + ((0, 0, w_, h_),)], w_, h_, acts)))
        return c
    pos = P["Viz Pos"]
    for i in range(VIZ_CELLS):
        for j in range(VIZ_CELLS):
            cx, cy = mv_cell_centre(i, j)
            bx = int(round(cx - MV_BLOB / 2.0))
            f, bw = ("mv_blob_l.png", MV_BLOB + bx) if bx < 0 else ("mv_blob.png", MV_BLOB)
            e.append(pic("spot %d %d" % (i, j), f, MV_BLOB_N, P["Viz Press"], max(bx, 0),
                         int(round(cy - MV_BLOB / 2.0)), bw, MV_BLOB,
                         "IndexedEnabling/%d/%d/%s" % (1 + i * VIZ_CELLS + j, VIZ_CELLS * VIZ_CELLS + 1, pos)))
    e.append(pic("pad rim", "mv_padmask.png", 1, None, MV_MASK[0], MV_MASK[1], MV_MASK[2] - MV_MASK[0], MV_MASK[3] - MV_MASK[1]))
    # the cover over the rows with MPE off: above the pad's rim, which reaches into the rows' left edge
    e.append(mpe_on_control("mpe off cover", ("cover", "Image", {"version": 2, "imageType": "Regular", "colour": "0",
                                                                 "image": "mv_mpe_off.png"}),
                            bounds(*COVER, focus="No", cond="IndexedEnabling/0/2/%s" % P["MPE On"])))
    x0, y0, w, h = MV_PAD
    e.append(pic("note", "mv_note.png", 129, P["Viz Note"], x0 + w - 126, y0 + 10, 110, 40))
    for name, y in MV_ROWS.items():
        live = P["Viz Press"] if name == "PRESS" else P["Viz Slide"] if name == "SLIDE" else P["Viz Bend"]
        mx, my, mw, mh = MV_METER
        if name == "BEND":
            e.append(pic("bend value", "mv_semis.png", 193, live, MV_X0 + 24, y + 52, 150, 44))
            cx_, cy_, cw_ = MV_RANGE
            e.append(use("bend range", "mooMvRange", P["MPE Bend Range"], MV_X0 + cx_, y + cy_, cw_, ON))
            continue
        pre = "Press" if name == "PRESS" else "Slide"
        e.append(pic(name + " value", "mv_pct.png", 101, live, MV_X0 + 24, y + 52, 130, 44))
        e.append(pic(name + " meter", "mv_meter.png", 41, live, MV_X0 + mx, y + my, mw, mh))
        bx, by, bw, bh = MV_BAR
        e.append(pic(name + " now", "mv_fill.png", 51, P["Viz %s Now" % pre], MV_X0 + bx, y + by, bw, bh))
        e.append(pic(name + " set", "mv_tick.png", 51, P["Viz %s Base" % pre], MV_X0 + bx, y + by, bw, bh))
        e.append(pic(name + " now value", "mv_now.png", 101, P["Viz %s Now" % pre], MV_X0 + bx + 40, y + by + bh + 5, 46, 22))
        e.append(pic(name + " set value", "mv_set.png", 101, P["Viz %s Base" % pre], MV_X0 + bx + bw - 30, y + by + bh + 5, 46, 22))
        cx_, cy_, cw_ = MV_DEST
        e.append(use(name + " dest", "mooMvDest", P["MPE %s Dest" % pre], MV_X0 + cx_, y + cy_, cw_, ON))
        cx_, cy_, cw_ = MV_DEPTH
        e.append(use(name + " depth", "mooMvDepth", P["MPE %s Depth" % pre], MV_X0 + cx_, y + cy_, cw_, ON))
        e.append(pic(name + " off", "mv_off_%s.png" % name.lower(), 1, None, OFF_X, y, MV_X1 - OFF_X, MV_ROW_H - 8,
                     "IndexedEnabling/0/2/%s" % P["MPE %s On" % pre]))
        e += switch(name.lower(), "MPE %s On" % pre, MV_X0 + 30, y + 28, (MV_X0 + 2, y + 2, 240, 52), ON)
    # the header's lamps (MPE ON, LOCK MIDI, LOCK EXPR): dark and unlit while off, red while on
    D = 2 * (BTN_R + LAMP_PAD)
    lp = Image.new("RGBA", (D, 2 * D))
    lp.paste(lamp(BTN_R, unlit=True), (0, 0)); lp.paste(lamp(BTN_R, (236, 42, 30)), (0, D))
    save(lp, "lamp_onoff.png")
    for name, x, w_, kind, param, cap in MV_HEAD:
        if kind == "menu":
            e.append(use(name, "mooMvZone" if name == "zone" else "mooMvChannels", P[param], x, MV_HEAD_Y, w_))
        elif param == "MPE On":
            r = BTN_R + LAMP_PAD
            lx, ly = x + 8 + BTN_R + 2, MV_HEAD_Y + 30
            # off: a dark, unlit lamp and OFF in grey; on: the red lamp and ON in teal
            e.append(entry(name + " lamp", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "lamp_onoff.png",
                                                     "numFrames": 2, "handleName": "Data"}, P[param], bounds(lx - r, ly - r, 2 * r, 2 * r)))
            tx = x + 8 + 2 * (BTN_R + 2) + 10
            tw, th = x + w_ - tx, 40
            cap_im = Image.new("RGBA", (tw, 2 * th), (0, 0, 0, 0))
            cd = ImageDraw.Draw(cap_im)
            cd.text((0, th / 2.0), "OFF", font=font(24), fill=GREY + (255,), anchor="lm")
            cd.text((0, th + th / 2.0), "ON", font=font(24), fill=TEAL_LBL + (255,), anchor="lm")
            save(cap_im, "mv_onoff.png")
            e.append(pic(name + " caption", "mv_onoff.png", 2, P[param], tx, MV_HEAD_Y + 30 - th // 2, tw, th))
            save(Image.new("RGBA", (w_, MV_CELL_H), (0, 0, 0, 0)), "clear_mv_on.png")
            e.append(mpe_on_control(name, ("zone", "Image", {"version": 2, "imageType": "Regular", "colour": "0", "image": "clear_mv_on.png"}),
                                    bounds(x, MV_HEAD_Y, w_, MV_CELL_H, "Yes")))
        else:
            e += switch(name, param, x + 8 + BTN_R + 2, MV_HEAD_Y + 30, (x, MV_HEAD_Y, w_, MV_CELL_H), img="lamp_onoff.png")
    return e, defs


# ---- TUI ---------------------------------------------------------------------------------------------------------
def bounds(x, y, w, h, focus="No", cond=None):
    b = {"version": 2 if cond else 1, "acceptsHWFocus": focus, "showWhenDataModelInvalid": "Hide",
         "whenVisible": "Always", "boundsType": "Absolute", "bounds": "%d %d %d %d" % (x, y, w, h)}
    if cond:
        b["additionalInvalidatingHandles"] = cond if isinstance(cond, list) else [cond]
    return b


def entry(name, ctype, data, handle, b):
    return {"version": 2,
            "componentData": {"version": 1, "name": name, "type": ctype, "data": data},
            "handle remapping": {"version": 1, "map": [{"key": "Data", "value": handle}] if handle else []},
            "bounds": b}


def local_def(child_type, child_data, w, h, overlay):
    acts = [{"version": 1, "onAction": "Mouse Down", "handler": "Q-Link", "handleName": "Data", "additionalData": ""}]
    if overlay:
        acts += [{"version": 1, "onAction": "Double Click", "handler": "Show Overlay", "handleName": "Data", "additionalData": overlay},
                 {"version": 1, "onAction": "Enter Pressed", "handler": "Show Overlay", "handleName": "Data", "additionalData": overlay}]
    clear = {"version": 1, "colour": "00000000", "image": ""}
    return {"version": 2, "actions": acts, "backgroundData": {"version": 1, "focussed": clear, "unfocussed": clear},
            "ignoreMousePresses": False, "disableCoarseDataWheel": False,
            "componentsData": [
                {"version": 2, "componentData": {"version": 1, "name": "focus", "type": "Focus",
                                                 "data": {"version": 1, "backgroundColour": "14ffffff", "outlineColour": "ff63cfd0",
                                                          "backgroundInset": 2.0, "outlineThickness": 1.0}},
                 "handle remapping": {"version": 1, "map": []},
                 "bounds": {"version": 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show", "whenVisible": "WhenFocussed",
                            "boundsType": "Absolute", "bounds": "0 0 %d %d" % (w, h)}},
                {"version": 2, "componentData": {"version": 1, "name": "control", "type": child_type, "data": child_data},
                 "handle remapping": {"version": 1, "map": []},
                 "bounds": {"version": 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show", "whenVisible": "Always",
                            "boundsType": "Absolute", "bounds": "0 0 %d %d" % (w, h)}}]}


def main():
    params_json = os.path.join(ROOT, "build", "params.json")
    if not os.path.isfile(params_json):
        sys.exit("skin.py: build/params.json is missing: build once first")
    plist = json.load(open(params_json, encoding="utf-8"))
    plist = plist["params"] if isinstance(plist, dict) else plist
    P = {p["name"]: "Parameter %d" % p["index"] for p in plist}
    kinds = {p["name"]: p for p in plist}

    if os.path.isdir(ASSETS):
        shutil.rmtree(ASSETS)
    os.makedirs(ASSETS)

    # pictures
    oled = build_oled_assets()
    sizes = sorted({knob_r(v[5], v[6]) for v in KNOBS.values()})
    for kr in sizes:
        save(rotation_strip("knob_main.webp", 2 * kr, 101, -135, 135), "knob_%d.png" % (2 * kr))
    cap = trimmed("fader_cap.png", 34)
    save(cap, "fader_cap.png")
    save(white_button(BTN_R, False), "btn_off.png")
    save(white_button(BTN_R, True), "btn_on.png")
    save(beat_led_strip(), "midi_led.png")
    panel = draw_panel()
    for b, t in enumerate(TUNE_VIEW):
        save(wave_view_strip(t), "wave_view_%02d.png" % b)
    D = 2 * (BTN_R + LAMP_PAD)
    lp = Image.new("RGBA", (D, 2 * D))                         # on / off: white, then red
    lp.paste(lamp(BTN_R), (0, 0)); lp.paste(lamp(BTN_R, (236, 42, 30)), (0, D))
    save(lp, "lamp.png")
    for n, cols in LAMP_COLOURS.items():                       # a choice button: one colour per choice
        lc = Image.new("RGBA", (D, n * D))
        for k, c in enumerate(cols):
            lc.paste(lamp(BTN_R, c), (0, k * D))
        save(lc, "lamp_c%d.png" % n)
    # POLY's name: frame 0 MONO in yellow (off), frame 1 POLY in red (on)
    pl = Image.new("RGBA", (POLY_LABEL[0], 2 * POLY_LABEL[1]))
    d = ImageDraw.Draw(pl)
    for k, (t, c) in enumerate((("MONO", YELLOW), ("POLY", (255, 70, 56)))):
        spaced_text(d, (POLY_LABEL[0] / 2.0, k * POLY_LABEL[1] + POLY_LABEL[1] / 2.0), t, 15, c + (255,), spacing=0.06)
    save(pl, "poly_label.png")
    midi_bg = draw_panel(midi=True)
    midi_bg.alpha_composite(midi_doc().render(MAP_PX), MAP_BOX[:2])
    save(midi_bg, "bg_%s.png" % slug(MIDI))
    mpe_view, mpe_view_defs = save_mpe_view(P)
    for page in TABS:
        if page in (MIDI, MPEV):
            continue
        bg = page_background(panel, page, oled_static(page).render())
        save(bg, "bg_%s.png" % slug(page))

    # generator output (tab list, overlays, MPE page, Q-Links)
    tmp = tempfile.mkdtemp(prefix="skin-")
    try:
        out = os.path.join(tmp, "skins")
        subprocess.check_call([sys.executable, os.path.join(SDK, "tools", "gen_ui.py"), "--params", params_json,
                               "--ui", os.path.join(ROOT, "ui.json"), "--out", out, "--kit-cache", os.path.join(ROOT, "build"),
                               "--quiet"])
        tui_path = os.path.join(out, "TUI.json")
        tui = json.load(open(tui_path, encoding="utf-8"))
        # Overlay widgets carry two "version" keys (their own, then the overlay base's); json.load keeps only the
        # last, and an overlay without both shows an empty list. Note the widget's own version per type here and
        # write both back with the generator's ordered-pairs writer.
        overlay_versions = {}

        def _pairs(pairs):
            d = dict(pairs)
            keys = [k for k, _ in pairs]
            if keys[:2] == ["version", "version"] and str(d.get("type", "")) == "":
                d["__first_version"] = pairs[0][1]
            return d
        raw = json.load(open(tui_path, encoding="utf-8"), object_pairs_hook=_pairs)

        def _scan(v):
            if isinstance(v, dict):
                if str(v.get("type", "")).endswith("Overlay") and "__first_version" in v.get("data", {}):
                    overlay_versions[v["type"]] = v["data"]["__first_version"]
                for x in v.values():
                    _scan(x)
            elif isinstance(v, list):
                for x in v:
                    _scan(x)
        _scan(raw)
        pd = tui["pageData"]
        defs = pd["componentDefinitions"]["localComponentDefinitions"]

        def add_def(key, value):
            defs.append({"key": key, "value": value})

        # A knob's focus ring sits outside its coloured scale, on the panel (FOCUS_GAP beyond the scale's outer edge),
        # so it never crosses the knob; WAVE and TUNE 2, the yellow knobs, get a yellow ring.
        for label, (_, _cx, _cy, _kr, colr, R, rw) in ((k, v[:7]) for k, v in KNOBS.items()):
            kr, fr = knob_r(R, rw), R + FOCUS_GAP
            d = local_def("Knob", {"version": 3, "knobType": "FilmStrip", "filmStrip": "knob_%d.png" % (2 * kr),
                                   "numFrames": 101, "invert": False, "dragOrientation": "Vertical",
                                   "handleName": "Data"}, 2 * fr, 2 * fr, "knob overlay")
            d["componentsData"][0]["componentData"]["data"].update(
                {"outlineColour": "ff%02x%02x%02x" % colr, "outlineThickness": 2.0, "backgroundColour": "00000000"})
            d["componentsData"][1]["bounds"]["bounds"] = "%d %d %d %d" % (fr - kr, fr - kr, 2 * kr, 2 * kr)
            add_def("mooKnob_%s" % slug(label), d)
        # A white button's touch zone takes in its name on the OLED as well as the lamp, so a tap on either works.
        # ZONE(i): the zone of slot i; LABEL_AT: where the name sits inside it.
        LABEL_AT = (3, 4)

        def zone(i):
            sx, sw = SLOTS[i]
            x0, y0 = OLED_X + sx * PX - LABEL_AT[0], OLED_Y + STAT_Y * PX - LABEL_AT[1]
            return x0, y0, sw * PX + 2 * LABEL_AT[0], BTN_Y + BTN_R + 8 - y0     # down to just below the bezel

        clears = set()
        for i in range(len(SLOTS)):
            _, _, zw, zh = zone(i)
            if (zw, zh) not in clears:
                clears.add((zw, zh))
                save(Image.new("RGBA", (zw, zh), (0, 0, 0, 0)), "clear_%dx%d.png" % (zw, zh))
        # a type button: a press sets its "Next" parameter (the plugin steps the type and clears it); a double tap
        # opens the knob overlay on Data, the type itself (the MPC's menu overlay shows external plugins' lists
        # blank, SDK issue 14), which names the type and steps through them
        used = sorted({(sl[1], i) for row in BUTTONS.values() for i, sl in enumerate(row) if sl and sl[0] == "cycle"})
        for name, i in used:
            if True:
                _, _, zw, zh = zone(i)
                sw = SLOTS[i][1]
                f, n = oled["cyc_%s_%d" % (name, sw)]
                d = local_def("Button", {"version": 2, "onImage": "clear_%dx%d.png" % (zw, zh), "offImage": "clear_%dx%d.png" % (zw, zh),
                                         "buttonId": 1, "numButtonsInGroup": 1, "handleName": "Next", "gestureBehaviour": "Instant"},
                              zw, zh, "knob overlay")
                label = {"version": 2, "componentData": {"version": 1, "name": "label", "type": "Image",
                                                         "data": {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": f,
                                                                  "numFrames": n, "handleName": "Data"}},
                         "handle remapping": {"version": 1, "map": []},
                         "bounds": {"version": 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show", "whenVisible": "Always",
                                    "boundsType": "Absolute", "bounds": "%d %d %d %d" % (LABEL_AT[0], LABEL_AT[1], sw * PX, 9 * PX)}}
                d["componentsData"] = [label, d["componentsData"][1]]      # the name, then the press zone (no focus ring)
                add_def("mooCycle%s_%d" % (name, i), d)
        slot_top, slot_bot = PLATE_Y + int(PLATE_H * 0.105), PLATE_Y + int(PLATE_H * 0.895)
        fw, fh = FADER_W, slot_bot - slot_top
        add_def("mooFader", local_def("Slider", {"version": 3, "sliderType": "TrackAndThumb", "direction": "Vertical",
                                                 "thumbImage": "fader_cap.png", "thumbTrackVisible": False, "revealedImage": "",
                                                 "handleName": "Data"}, fw, fh, "knob overlay"))

        # A tap on a value (its name and number on the OLED) hands the Q-Link and the data wheel to its fader's
        # parameter and opens the MPC's knob overlay on it (bipolar for a value centred on 0); it draws nothing itself.
        TAP_Y, TAP_H = OLED_Y + (NAMES_Y - 1) * PX, (VAL_Y + VAL_H - NAMES_Y + 1) * PX
        save(Image.new("RGBA", (COLW * PX, TAP_H), (0, 0, 0, 0)), "clear_val.png")
        for key, ov in (("mooValTap", "knob overlay"), ("mooValTapBi", "knob overlay bipolar")):
            vt = local_def("Image", {"version": 2, "imageType": "Regular", "colour": "0", "image": "clear_val.png"},
                           COLW * PX, TAP_H, ov)
            vt["componentsData"] = vt["componentsData"][1:]      # no focus ring on the OLED
            vt["actions"].insert(1, {"version": 1, "onAction": "Mouse Down", "handler": "Show Overlay", "handleName": "Data",
                                     "additionalData": ov})
            vt["actions"] = [a for a in vt["actions"] if a["onAction"] != "Double Click"]
            add_def(key, vt)
        for key, value in mpe_view_defs:
            add_def(key, value)

        def value_tap(c, handle, cond=None, bi=False):
            return entry("tap%d" % c, "mooValTapBi" if bi else "mooValTap", {"version": 1, "handleName": "Data"}, handle,
                         bounds(ox(COLS[c][0]), TAP_Y, COLW * PX, TAP_H, "No", cond))

        def knob(label):
            pname, cx, cy = KNOBS[label][:3]
            fr = KNOBS[label][5] + FOCUS_GAP
            return entry(label, "mooKnob_%s" % slug(label), {"version": 1, "handleName": "Data"}, P[pname],
                         bounds(cx - fr, cy - fr, 2 * fr, 2 * fr, "Yes"))

        def img(name, key, x, y, w, h, handle=None, cond=None):
            f, n = oled[key]
            if n > 1:
                data = {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": f, "numFrames": n, "handleName": "Data"}
            else:
                data = {"version": 2, "imageType": "Regular", "colour": "0", "image": f}
            return entry(name, "Image", data, handle if n > 1 else None, bounds(x, y, w, h, "No", cond))

        def ox(v):
            return OLED_X + v * PX

        def oy(v):
            return OLED_Y + v * PX

        shown = []                 # the values a page shows: (column, picture, parameter, condition), for their taps

        def column(c, vkey, handle, cond=None):
            x = ox(COLS[c][0])
            shown.append((c, vkey, handle, cond))
            return [img("val%d" % c, vkey, x, oy(VAL_Y), COLW * PX, VAL_H * PX, handle, cond)]

        def fader(c, handle, cond=None):
            x = FADER_X[c] - fw // 2
            return entry("fader%d" % c, "mooFader", {"version": 1, "handleName": "Data"}, handle,
                         bounds(x, slot_top, fw, fh, "Yes", cond))

        def slot_entries(i, slot):
            """A white button: its lamp, its name on the OLED's bottom line, one touch zone over both."""
            if not slot:
                return []
            kind, param, label = slot[:3]
            cond = None
            if len(slot) > 3:
                if len(slot[3]) > 1:           # shown for any of several ranges: one copy per range
                    return [c for rg in slot[3] for c in slot_entries(i, slot[:3] + ([rg],))]
                rg = slot[3][0]                # one range, or a list of them that must all hold
                cond = ["RangedEnabling/%d/%d/%d/%s" % (c0, c1, cn, P[cp]) for cp, c0, c1, cn in (rg if isinstance(rg, list) else [rg])]
            sx, sw = SLOTS[i]
            zx, zy, zw, zh = zone(i)
            r = BTN_R + LAMP_PAD
            lamp_b = bounds(BTN_X[i] - r, BTN_Y - r, 2 * r, 2 * r, "No", cond)
            if kind == "toggle":
                data = {"version": 2, "onImage": "clear_%dx%d.png" % (zw, zh), "offImage": "clear_%dx%d.png" % (zw, zh),
                        "buttonId": 1, "numButtonsInGroup": 1, "handleName": "Data", "gestureBehaviour": "Instant"}
                return [entry("lamp%d" % i, "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "lamp.png",
                                                      "numFrames": 2, "handleName": "Data"}, P[param], lamp_b),
                        img("name%d" % i, "on_%s_%d" % (label, sw), ox(sx), oy(STAT_Y), sw * PX, 9 * PX, P[param], cond),
                        entry("button%d" % i, "Button", data, P[param], bounds(zx, zy, zw, zh, "Yes", cond))]
            tparam, nparam, names = CYCLE[param]
            n = len(names)
            c = entry("button%d" % i, "mooCycle%s_%d" % (param, i), {"version": 1, "handleName": "Data"}, P[tparam],
                      bounds(zx, zy, zw, zh, "Yes"))
            c["handle remapping"]["map"].append({"key": "Next", "value": P[nparam]})
            return [entry("lamp%d" % i, "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0",
                                                  "image": "lamp_c%d.png" % n, "numFrames": n, "handleName": "Data"},
                          P[tparam], lamp_b), c]

        def ie(i, n, h):
            return "IndexedEnabling/%d/%d/%s" % (i, n, h)

        def page_entries(page):
            if page == MIDI:
                return []
            e = [knob(k) for k in KNOBS]
            for name, (lx, ly, lr), f, h in (("midi led", MIDI_LED, "midi_led.png", P["MIDI LED"]),):
                e.append(entry(name, "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": f,
                                               "numFrames": 2, "handleName": "Data"}, h,
                               bounds(lx - lr - 6, ly - lr - 6, 2 * (lr + 6), 2 * (lr + 6))))

            del shown[:]

            def col(c, vkey, handle, cond=None):                 # value and fader together
                return column(c, vkey, handle, cond) + [fader(c, handle, cond)]

            for half, (kind, arg) in enumerate(LAYOUT.get(page, [])):
                o = 5 * half
                if kind == "mod":
                    m = "M%d" % arg
                    src, dest = P[m + " Source"], P[m + " Dest"]
                    e.append(img("hdr" + m, "hdr_" + m, ox(COLS[o][0]), oy(HDR_Y), HALF * PX, HDR_H * PX, src))
                    pitchd = "RangedEnabling/0/2/13/" + dest
                    e.append(img("names" + m, "names_M", ox(COLS[o][0]), oy(NAMES_Y), HALF * PX, 7 * PX, src,
                                 "RangedEnabling/0/2/4/" + src))
                    e.append(img("names" + m, "names_M", ox(COLS[o][0]), oy(NAMES_Y), HALF * PX, 7 * PX, src,
                                 [ie(3, 4, src), "RangedEnabling/3/12/13/" + dest]))
                    e.append(img("names" + m, "names_Mp", ox(COLS[o][0]), oy(NAMES_Y), HALF * PX, 7 * PX, src, [ie(3, 4, src), pitchd]))
                    p1, p2, p3 = P[m + " P1"], P[m + " P2"], P[m + " P3"]
                    # RATE / A / RATE / # (steps) ...: the columns follow the source
                    # RATE (LFO, RANDOM): Hz free, a note value with SYNC; A (ENV): plain
                    bpm = P[m + " BPM Sync"]
                    for k in (0, 2):
                        e += column(o, "hz", p1, [ie(k, 4, src), ie(0, 2, bpm)])
                        e += column(o, "div", p1, [ie(k, 4, src), ie(1, 2, bpm)])
                    e += column(o, "plain", p1, ie(1, 4, src))
                    e += column(o, "sixteen", p1, ie(3, 4, src))
                    e += column(o + 1, "wave", p2, ie(0, 4, src))
                    e += column(o + 1, "plain", p2, "RangedEnabling/1/2/4/" + src)
                    e += column(o + 1, "sixteen", p2, ie(3, 4, src))
                    e += column(o + 2, "bip", p3, ie(0, 4, src))
                    e += column(o + 2, "plain", p3, "RangedEnabling/1/2/4/" + src)
                    # STEP: VALUE is the edited step; with DEST on CV, CV1 or CV2 it reads as a NOTE (+7)
                    e += column(o + 2, "plain", p3, [ie(3, 4, src), "RangedEnabling/3/12/13/" + dest])
                    for r in range(49):                           # NOTE: the picture for this RANGE, bound to VALUE
                        e += column(o + 2, "note%d" % r, p3, [ie(3, 4, src), "RangedEnabling/0/2/13/" + dest,
                                                              ie(r, 49, P[m + " Range"])])
                    e += [fader(o, p1), fader(o + 1, p2), fader(o + 2, p3)]
                    e += [img("val%d" % (o + 3), "dest", ox(COLS[o + 3][0]), oy(VAL_Y), COLW * PX, VAL_H * PX, dest), fader(o + 3, dest),
                          value_tap(o + 3, dest)]
                    # STEP: the playing step runs on the bottom line, in SYNC's place (no lamp there under STEP)
                    sx, sw = SLOTS[3 * half + 1]
                    pitch = "RangedEnabling/0/2/13/" + dest           # DEST on CV, CV1, CV2: the step and its semitones
                    e.append(img("pos" + m, "steppos", ox(sx), oy(STAT_Y), sw * PX, 9 * PX, P[m + " Pos"],
                                 [ie(3, 4, src), "RangedEnabling/3/12/13/" + dest]))
                    e.append(img("posl" + m, "stepposl", ox(sx), oy(STAT_Y), (sw // 2 - 2) * PX, 9 * PX, P[m + " Pos"],
                                 [ie(3, 4, src), pitch]))
                    e.append(img("dot" + m, "stepdot", ox(sx + sw // 2 - 1), oy(STAT_Y), PX, 9 * PX, None, [ie(3, 4, src), pitch]))
                    e.append(img("play" + m, "playnote", ox(sx + sw // 2 + 1), oy(STAT_Y), (sw - sw // 2 - 1) * PX, 9 * PX,
                                 P[m + " Play Note"], [ie(3, 4, src), pitch]))
                    for k, did in enumerate(DEST_IDS):            # LVL: the level of the chosen DEST
                        if k <= 2:                                # pitch: in semitones under STEP
                            e += col(o + 4, "lvl", P["%s>%s" % (m, did)], [ie(k, 13, dest), "RangedEnabling/0/2/4/" + src])
                            e += col(o + 4, "lvlsemi", P["%s>%s" % (m, did)], [ie(k, 13, dest), ie(3, 4, src)])
                        else:
                            e += col(o + 4, "lvl", P["%s>%s" % (m, did)], ie(k, 13, dest))
                elif kind == "fx":
                    fx = "FX%d" % arg
                    t = P[FX_PARAM[fx] + " Type"]
                    e.append(img("hdr" + fx, "hdr_" + fx, ox(COLS[o][0]), oy(HDR_Y), HALF * PX, HDR_H * PX, t))
                    e.append(img("names" + fx, "names_" + fx, ox(COLS[o][0]), oy(NAMES_Y), HALF * PX, 7 * PX, t))
                    if arg == 1:
                        hs = [P["HPF Cut"], P["HPF Res"], P["FX1 Gain"], P["FX1 Lvl"], P["FX1 Mix"]]
                        e += column(o, "plain", hs[0]) + column(o + 1, "plain", hs[1]) + column(o + 2, "plain", hs[2])
                        e += column(o + 3, "plain", hs[3], "RangedEnabling/0/4/6/" + t) + column(o + 3, "bits", hs[3], ie(5, 6, t))
                        e += column(o + 4, "plain", hs[4])
                    elif arg == 2:
                        hs = [P["FX2 P%d" % k] for k in (1, 2, 3, 4)] + [P["FX2 Mix"]]
                        e += column(o, "plain", hs[0], "RangedEnabling/0/2/5/" + t) + column(o, "semi", hs[0], ie(4, 5, t))
                        e += [img("val%d" % o, "dash", ox(COLS[o][0]), oy(VAL_Y), COLW * PX, VAL_H * PX, None, ie(3, 5, t))]
                        e += column(o + 1, "plain", hs[1], "RangedEnabling/0/2/5/" + t) + column(o + 1, "bip", hs[1], ie(3, 5, t))
                        e += column(o + 1, "semi", hs[1], ie(4, 5, t))
                        e += column(o + 2, "plain", hs[2], "RangedEnabling/0/3/5/" + t) + column(o + 2, "bip", hs[2], ie(4, 5, t))
                        e += column(o + 3, "plain", hs[3]) + column(o + 4, "plain", hs[4])
                    else:
                        hs = [P["Space P%d" % k] for k in (1, 2, 3, 4)] + [P["Space Mix"]]
                        sy = P["Space Sync"]           # DELAY / PING PONG times: ms free, a note value with SYNC
                        for k in (0, 1):
                            e += column(o, "ms", hs[0], [ie(k, 5, t), ie(0, 2, sy)]) + column(o, "sdiv", hs[0], [ie(k, 5, t), ie(1, 2, sy)])
                        e += column(o, "plain", hs[0], "RangedEnabling/2/4/5/" + t)
                        e += column(o + 1, "plain", hs[1], "RangedEnabling/2/4/5/" + t)
                        e += column(o + 1, "ms", hs[1], [ie(0, 5, t), ie(0, 2, sy)]) + column(o + 1, "sdiv", hs[1], [ie(0, 5, t), ie(1, 2, sy)])
                        e += [img("val%d" % (o + 1), "dash", ox(COLS[o + 1][0]), oy(VAL_Y), COLW * PX, VAL_H * PX, None, ie(1, 5, t))]
                        e += column(o + 2, "plain", hs[2])
                        e += column(o + 3, "bip", hs[3], "RangedEnabling/0/3/5/" + t) + column(o + 3, "semi", hs[3], ie(4, 5, t))
                        e += column(o + 4, "plain", hs[4])
                    for c, h in enumerate(hs):
                        e += [fader(o + c, h)]
                else:
                    for c, item in enumerate(FIXED[arg]):
                        if item:
                            e += col(o + c, item[2], P[item[1]])
            # each value shown gets its tap, under the same condition (bipolar values open the bipolar knob)
            e += [value_tap(c, h, cond, vkey in ("bip", "semi", "lvl")) for c, vkey, h, cond in shown]
            for i, slot in enumerate(BUTTONS[page]):
                e += slot_entries(i, slot)
            for half, pop in ((0, P["Pop Left"]), (1, P["Pop Right"])):      # a turning knob over the header
                for i, (_label, pname, _n, _t) in enumerate(POP_KNOBS):
                    e.append(img("pop%d %d" % (half, i), "pop%d" % i, ox(COLS[5 * half][0]), oy(HDR_Y), HALF * PX, HDR_H * PX,
                                 P[pname], ie(i + 1, len(POP_KNOBS) + 1, pop)))
            for b in range(len(TUNE_VIEW)):                     # the WAVE scope: one strip per TUNE 2 range
                e.append(entry("wave view %d" % b, "Image",
                               {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "wave_view_%02d.png" % b,
                                "numFrames": WAVE_FRAMES, "handleName": "Data"}, P["Wave"],
                               bounds(*WAVE_VIEW, "No", ie(b, len(TUNE_VIEW), P["Tune View"]))))
            if page == "FILTER / AMP":                          # the two envelopes, drawn from the plugin's read-outs
                for half, pre in ((0, "Filt"), (1, "Amp")):
                    for key, suffix in (("env_a", "A"), ("env_ds", "DS"), ("env_r", "R")):
                        zx, zw, _ = ENV_ZONES[key]
                        e.append(img("%s %s" % (pre, key), key, ox(COLS[5 * half][0] + zx), oy(ENV_Y), zw * PX, ENV_H * PX,
                                     P["%s Env %s" % (pre, suffix)]))
            # POLY, right of the OLED: lamp, name, and one touch zone over both
            bx, by = POLY_BTN
            r = BTN_R + LAMP_PAD
            poly = P["Poly"]
            e.append(entry("poly lamp", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "lamp.png",
                                                  "numFrames": 2, "handleName": "Data"}, poly, bounds(bx - r, by - r, 2 * r, 2 * r)))
            r = BTN_R + 4                      # the name and the touch zone go by the button, not its glow
            lw, lh = POLY_LABEL
            e.append(entry("poly name", "Image", {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": "poly_label.png",
                                                  "numFrames": 2, "handleName": "Data"}, poly, bounds(bx - lw // 2, by + r + 2, lw, lh)))
            pz = (bx - lw // 2, by - r - 6, lw, 2 * r + lh + 12)
            data = {"version": 2, "onImage": "clear_poly.png", "offImage": "clear_poly.png", "buttonId": 1,
                    "numButtonsInGroup": 1, "handleName": "Data", "gestureBehaviour": "Instant"}
            e.append(entry("poly", "Button", data, poly, bounds(*pz, "Yes")))
            # pictures first, touch targets last: a picture drawn after a button would take its taps
            return [c for c in e if c["componentData"]["type"] == "Image"] + \
                   [c for c in e if c["componentData"]["type"] != "Image"]

        save(Image.new("RGBA", (POLY_LABEL[0], 2 * (BTN_R + 4) + POLY_LABEL[1] + 12), (0, 0, 0, 0)), "clear_poly.png")

        # Q-Link bank areas: the MPC outlines the bank its knobs control. Each area is the box around the bank's
        # controls on that tab (knobs and faders; OLED values and tap zones do not count), with an even margin.
        ui = json.load(open(os.path.join(ROOT, "ui.json"), encoding="utf-8"))
        banks = {pg["name"]: [[P[c["param"]] for c in pg["controls"][4 * b:4 * b + 4]] for b in range(4)] for pg in ui["pages"]}

        def qlink_areas(page, comps):
            areas = []
            for k, bank in enumerate(banks[page]):
                if k == 3 or page in (MIDI, MPEV):   # Q4: favourites, not a block; MIDI MAP, MPE show no controls
                    areas.append("0 0 0 0")
                    continue
                boxes = []
                for c in comps:
                    if c["componentData"]["type"] in ("Image", "Button") or c["componentData"]["type"].startswith(("mooCycle", "mooValTap")):
                        continue
                    if k == 0 and not c["componentData"]["type"].startswith("mooKnob"):
                        continue               # Q1 outlines its knobs; SPACE MIX is a favourite wherever it sits
                    hm = c["handle remapping"]["map"]
                    if hm and hm[0]["value"] in bank:
                        x, y, w, h = (float(v) for v in c["bounds"]["bounds"].split())
                        boxes.append((x, y, x + w, y + h))
                if not boxes:
                    areas.append("0 0 0 0")
                    continue
                if k == 0:                     # a knob whose focus room the outline would cut is taken in whole
                    others = [tuple(float(v) for v in c["bounds"]["bounds"].split()) for c in comps
                              if c["componentData"]["type"].startswith("mooKnob")]
                    grown = True
                    while grown:
                        grown = False
                        ux0, uy0 = min(b[0] for b in boxes), min(b[1] for b in boxes)
                        ux1, uy1 = max(b[2] for b in boxes), max(b[3] for b in boxes)
                        for (ox_, oy_, ow, oh) in others:
                            b = (ox_, oy_, ox_ + ow, oy_ + oh)
                            if b not in boxes and b[0] < ux1 and b[2] > ux0 and b[1] < uy1 and b[3] > uy0:
                                boxes.append(b)
                                grown = True
                m = 2                          # faders sit 4 px apart: the outline stays between neighbours
                x0, y0 = min(b[0] for b in boxes) - m, min(b[1] for b in boxes) - m
                x1, y1 = max(b[2] for b in boxes) + m, max(b[3] for b in boxes) + m
                areas.append("%d %d %d %d" % (x0, y0, x1 - x0, y1 - y0))
            return areas

        have = {r["key"] for r in pd["replacementStrings"]}
        for p in plist:
            h = "Parameter %d" % p["index"]
            if p.get("choices") and h not in have:
                pd["replacementStrings"].append({"key": h, "value": list(p["choices"])})
        # A rate or time that follows SYNC shows note values only while synced; the parameter dump may catch it
        # synced and take it for a list of note values. Those stay continuous, and the plugin's own text (Hz, ms
        # or a note value, as the sync says) is what the MPC shows.
        cont = {P[n] for n in P if re.match(r"^(M\d|FX\d|Space) P\d$", n)}
        pd["replacementStrings"] = [r for r in pd["replacementStrings"] if r["key"] not in cont]
        # MPE Channels and Bend Range step one by one, as on the SDK's own MPE page (ui.json "mpe": false: our MPE
        # tab replaces that page, so the generator writes neither)
        for name in ("MPE Channels", "MPE Bend Range"):
            p = kinds[name]
            pd["replacementStrings"].append({"key": P[name], "value": [str(v) for v in range(int(p["min"]), int(p["max"]) + 1)]})
        # our tabs are each a function key's first page
        for tab in pd["tabs"]:
            if tab["tabName"] not in TABS or tab.get("fnKeySubIndex", 0) != 0:
                continue
            cd = tab["componentDefinition"]
            bg = {"version": 1, "colour": "ff2e3339", "image": "bg_%s.png" % slug(tab["tabName"])}
            cd["backgroundData"] = {"version": 1, "focussed": bg, "unfocussed": bg}
            if tab["tabName"] == MPEV:
                cd["componentsData"] = mpe_view + subtab_switch()
            elif tab["tabName"] == MIDI:
                cd["componentsData"] = subtab_switch()
            else:
                cd["componentsData"] = page_entries(tab["tabName"])
            tab["qlinkBoundsData"] = qlink_areas(tab["tabName"], cd["componentsData"])

        # Q-Links on the MPE tab, as the SDK's MPE page has them: a column each for the MIDI settings (bend range,
        # channels, zone, MPE on, bottom up), PRESS (depth, dest, on) and SLIDE above an empty bottom row; the fourth column is unused
        ql_path = os.path.join(out, "Q-Links.json")
        ql = json.load(open(ql_path, encoding="utf-8"), object_pairs_hook=collections.OrderedDict)
        # MIDI becomes MPE's second sub-page (the generator gave it a function key of its own, the last)
        mpe_tab = next(t for t in pd["tabs"] if t["tabName"] == MPEV)
        midi_tab = next(t for t in pd["tabs"] if t["tabName"] == MIDI)
        old_fn = midi_tab["fnKeyIndex"]
        if any(t["fnKeyIndex"] > old_fn for t in pd["tabs"]):
            sys.exit("skin.py: MIDI must be the last page in ui.json")
        midi_tab["fnKeyIndex"], midi_tab["fnKeySubIndex"] = mpe_tab["fnKeyIndex"], 1
        for m in ql["Screen Mode Q-Links"]["map"]:
            if m["Tab"] == old_fn + 1 and m["SubTab"] == 1:
                m["Tab"], m["SubTab"] = mpe_tab["fnKeyIndex"] + 1, 2
        fn = {(t["tabName"], t.get("fnKeySubIndex", 0)): t["fnKeyIndex"] for t in pd["tabs"]}
        qmap = ql["Screen Mode Q-Links"]["map"]
        ours = next(m for m in qmap if m["Tab"] == fn[(MPEV, 0)] + 1 and m["SubTab"] == 1)
        cols = [["MPE Bend Range", "MPE Channels", "MPE Zone", "MPE On"],
                [None, "MPE Press Depth", "MPE Press Dest", "MPE Press On"],
                [None, "MPE Slide Depth", "MPE Slide Dest", "MPE Slide On"], [None] * 4]
        q = collections.OrderedDict()
        for k in range(16):
            name = cols[k % 4][k // 4]
            q["Q-Link %d" % (k + 1)] = kinds[name]["index"] if name else -1
        ours["Q-Links"] = q
        ours["Bank Direction"] = "Column"
        with open(ql_path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(ql, f, indent=2)
        with open(tui_path, "w", encoding="utf-8", newline="\n") as f:
            f.write(dump_tui(tui, overlay_versions))
            f.write("\n")
        for fn in os.listdir(ASSETS):
            shutil.copy(os.path.join(ASSETS, fn), out)
        dest = os.path.join(ROOT, "skins")
        if os.path.isdir(dest):
            shutil.rmtree(dest)
        shutil.copytree(out, dest)
        print("skin.py: skins/ written (%d pictures)" % len(os.listdir(ASSETS)))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
