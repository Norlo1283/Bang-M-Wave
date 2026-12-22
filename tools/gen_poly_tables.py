#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Writes firmware/gen/poly_tables.h: the constant tables of the Bang Poly engine (firmware/src/poly.h).
The chip has no FPU, so everything that needs exp, pow or sin is computed here. The maps are the browser
prototype's (Bang Poly, E.map).

  python3 tools/gen_poly_tables.py
"""
import math
from pathlib import Path

SR = 44100
BLK = 32
OUT = Path(__file__).resolve().parent.parent / "firmware" / "gen" / "poly_tables.h"
N = 256          # samples per wave
LEVELS = 8       # band-limited copies: level l holds harmonics up to 128 >> l
FRAMES = 5       # Ned's order: Sinus, Dreieck, Rechteck, Saege, Sinus


def amp(f, h):
    if f in (0, 4): return 1.0 if h == 1 else 0.0
    if f == 1: return ((-1) ** ((h - 1) // 2)) / (h * h) if h % 2 else 0.0
    if f == 2: return 1.0 / h if h % 2 else 0.0
    return 1.0 / h


def wave(f, hmax):
    t = [0.0] * N
    for h in range(1, hmax + 1):
        a = amp(f, h)
        if a:
            for i in range(N):
                t[i] += a * math.sin(2 * math.pi * h * i / N)
    dc = sum(t) / N
    t = [x - dc for x in t]
    m = max(abs(x) for x in t) or 1.0
    return [round(x / m * 32000) for x in t]


def arr(name, ctype, vals, per=12):
    lines = []
    for i in range(0, len(vals), per):
        lines.append("    " + ", ".join(str(v) for v in vals[i:i + per]) + ",")
    return f"static const {ctype} {name}[{len(vals)}] = {{\n" + "\n".join(lines) + "\n};\n"


def q(v): return [v(i / 128) for i in range(129)]


# ---- the factory presets: the prototype's (Bang Poly, factory()), in the order of poly.h's enums
P_ORDER = ["wtPos", "osc2", "detune", "fmAmt", "fmWt", "cutoff", "reso", "fX", "fY", "drive", "fEnvAmt", "fEnvDec",
           "att", "dec", "sus", "rel", "level", "width", "gate", "strum", "noteChance", "chordChance", "lfoChance",
           "lfoHz", "lfoCut", "lfoPos", "lfoVib", "rndCut", "rndPos", "dlySend", "dlyFb", "dlyTone", "dlyMod",
           "revSend", "revSize", "revDamp", "revReso", "revMod", "revFb"]
P_DEF = dict(wtPos=.5, osc2=.5, detune=.2, fmAmt=0, fmWt=0, cutoff=.55, reso=.2, fX=0, fY=0, drive=.15, fEnvAmt=.3,
             fEnvDec=.35, att=.05, dec=.4, sus=.5, rel=.35, level=.7, width=.3, gate=.5, strum=.35, noteChance=1,
             chordChance=1, lfoChance=1, lfoHz=.3, lfoCut=.2, lfoPos=0, lfoVib=0, rndCut=.1, rndPos=0, dlySend=.15,
             dlyFb=.4, dlyTone=.5, dlyMod=.1, revSend=.25, revSize=.6, revDamp=.4, revReso=0, revMod=.15, revFb=.3)
D_ORDER = ["mode", "chordRate", "trigRate", "type", "voicing", "bass", "octave", "arpPat", "arpOct", "strumDir",
           "voices", "fmRatio", "lfoFree", "lfoRate", "lfoShape", "dlyTime", "dlyPing", "dlyMode", "revMode"]
D_DEF = dict(mode=0, chordRate=1, trigRate=1, type=1, voicing=0, bass=1, octave=0, arpPat=0, arpOct=1, strumDir=2,
             voices=4, fmRatio=1, lfoFree=0, lfoRate=5, lfoShape=0, dlyTime=3, dlyPing=1, dlyMode=0, revMode=0)
SCALES = ["Moll", "Dur", "Dorisch", "Phrygisch", "Lydisch", "Mixolydisch", "Lokrisch", "Harm. Moll", "Oktatonisch",
          "Pent. Moll", "Pent. Dur", "Hirajoshi"]
FACTORY = [
    dict(name="Pad Moll", root=9, scale="Moll", prog=[0, 5, 2, 6], trig="x...............", p=dict(wtPos=.62, osc2=.6, detune=.3, cutoff=.42, reso=.15, att=.55, dec=.6, sus=.7, rel=.6, gate=.85, fEnvAmt=.1, lfoCut=.3, revSend=.45, revSize=.8, width=.5), d=dict(mode=0, chordRate=2, type=1, voicing=1, lfoRate=6)),
    dict(name="Strum Dorisch", root=2, scale="Dorisch", prog=[0, 3, 0, 6], trig="x.....o...x.....", p=dict(wtPos=.4, osc2=.35, detune=.1, cutoff=.6, reso=.25, att=0, dec=.45, sus=.15, rel=.45, gate=.6, strum=.5, fEnvAmt=.35, fEnvDec=.25, revSend=.3, dlySend=.15), d=dict(mode=1, chordRate=1, type=1, voicing=1, strumDir=2)),
    dict(name="Arp Glas", root=4, scale="Lydisch", prog=[0, 1, 4, 3], trig="xoxoxoxoxoxoxoxo", p=dict(wtPos=.1, osc2=.2, fmAmt=.3, fmWt=.25, cutoff=.7, reso=.2, att=0, dec=.3, sus=0, rel=.35, gate=.35, dlySend=.3, dlyFb=.5, revSend=.3), d=dict(mode=2, arpPat=2, arpOct=2, trigRate=1, type=2, chordRate=1, fmRatio=3, dlyTime=2)),
    dict(name="Zufall Wolken", root=7, scale="Pent. Dur", prog=[0, 2, 4, 1], trig="x-o-x--ox-o--x-o", p=dict(wtPos=.25, osc2=.5, detune=.25, cutoff=.5, att=.3, dec=.6, sus=.4, rel=.7, gate=.7, noteChance=.7, revSend=.45, revMod=.6, revFb=.5, rndCut=.4, rndPos=.3), d=dict(mode=3, arpOct=2, revMode=1, chordRate=2)),
    dict(name="Stabs", root=0, scale="Moll", prog=[0, 0, 5, 4], trig="x..x..x...x..x..", p=dict(wtPos=.75, osc2=.5, detune=.15, cutoff=.35, reso=.45, fEnvAmt=.6, fEnvDec=.2, att=0, dec=.25, sus=0, rel=.2, gate=.3, drive=.35, dlySend=.3, dlyFb=.6, dlyTone=.35, dlyMod=.3), d=dict(mode=0, type=1, voicing=0, dlyMode=1, dlyTime=4, chordRate=1)),
    dict(name="Oktatonisch", root=5, scale="Oktatonisch", prog=[0, 2, 4, 6, 1, 5], trig="xo-xo-xo-xo-xo-x", p=dict(wtPos=.5, osc2=.3, fmAmt=.2, fmWt=.5, cutoff=.55, reso=.35, fX=.3, fY=.4, att=0, dec=.25, sus=.1, rel=.3, gate=.4, dlySend=.25, revSend=.25, revReso=.5), d=dict(mode=2, arpPat=3, arpOct=2, type=0, chordRate=0, fmRatio=2)),
]


def presets():
    o = [f"#define PT_NFACT {len(FACTORY)}"]
    rows_p, rows_d, misc, names = [], [], [], []
    for f in FACTORY:
        p = dict(P_DEF); p.update(f["p"])
        d = dict(D_DEF); d.update(f["d"])
        d["octave"] += 2                        # (stored 0..4, 2 = no shift)
        rows_p.append("{" + ", ".join(str(min(1023, round(p[k] * 1023))) for k in P_ORDER) + "}")
        rows_d.append("{" + ", ".join(str(d[k]) for k in D_ORDER) + "}")
        t = [{"x": 100, "o": 60, "-": 35}.get(c, 0) for c in f["trig"]]
        prog = f["prog"] + [0] * (8 - len(f["prog"]))
        misc.append("{%d, %d, %d, {%s}, %d, {%s}}" % (f["root"], SCALES.index(f["scale"]), len(f["prog"]),
                    ", ".join(map(str, prog)), len(t), ", ".join(map(str, t + [0] * (16 - len(t))))))
        names.append('"%s"' % f["name"])
    o.append("static const uint16_t PT_FP[%d][%d] = {\n    %s\n};" % (len(FACTORY), len(P_ORDER), ",\n    ".join(rows_p)))
    o.append("static const uint8_t PT_FD[%d][%d] = {\n    %s\n};" % (len(FACTORY), len(D_ORDER), ",\n    ".join(rows_d)))
    o.append("typedef struct { uint8_t root, scale, nprog, prog[8], tlen, trig[16]; } pt_song_t;")
    o.append("static const pt_song_t PT_FS[%d] = {\n    %s\n};" % (len(FACTORY), ",\n    ".join(misc)))
    o.append("static const char *const PT_FNAME[%d] = {%s};" % (len(FACTORY), ", ".join(names)))
    p = dict(P_DEF); d = dict(D_DEF); d["octave"] += 2
    o.append("static const uint16_t PT_DEFP[%d] = {%s};" % (len(P_ORDER), ", ".join(str(min(1023, round(p[k] * 1023))) for k in P_ORDER)))
    o.append("static const uint8_t PT_DEFD[%d] = {%s};" % (len(D_ORDER), ", ".join(str(d[k]) for k in D_ORDER)))
    return o


def main():
    o = ["/* SPDX-License-Identifier: GPL-3.0-only */",
         "/* Generated by tools/gen_poly_tables.py: do not edit. */",
         "#ifndef POLY_TABLES_H", "#define POLY_TABLES_H", "#include <stdint.h>", ""]
    wt = []
    for lvl in range(LEVELS):
        for f in range(FRAMES):
            wt += wave(f, 128 >> lvl)
    o.append(f"#define PT_N {N}\n#define PT_LEVELS {LEVELS}\n#define PT_FRAMES {FRAMES}")
    o.append(arr("PT_WAVE", "int16_t", wt, 16))

    # envelopes over a parameter 0..1 (129 points)
    o.append(arr("PT_ATT", "uint32_t", q(lambda v: round((1 << 30) / ((0.001 + v * v * 2) * SR))), 6))
    o.append(arr("PT_DEC", "uint32_t", q(lambda v: round(math.exp(-1 / ((0.02 + v * v * 3) * SR)) * (1 << 30))), 6))
    o.append(arr("PT_REL", "uint32_t", q(lambda v: round(math.exp(-1 / ((0.01 + v * v * 4) * SR)) * (1 << 30))), 6))
    o.append(arr("PT_FDEC", "uint32_t", q(lambda v: round(math.exp(-BLK / ((0.01 + v * v * 2) * SR)) * (1 << 30))), 6))
    # LFO free rate: 0.02 * 1000^v Hz, the phase step of a block (2^32 a cycle)
    o.append(arr("PT_LHZ", "uint32_t", q(lambda v: round(0.02 * 1000 ** v * BLK / SR * 2 ** 32)), 6))
    # gate: x 0.1 * 40^v of a step, Q8
    o.append(arr("PT_GATE", "uint32_t", q(lambda v: round(0.1 * 40 ** v * 256)), 8))
    # strum: v^2 * 0.12 s between the notes, in frames
    o.append(arr("PT_STRUM", "uint32_t", q(lambda v: round(v * v * 0.12 * SR)), 8))
    # delay tone: a one-pole low pass at 500 * 2^(5 v) Hz, Q15
    o.append(arr("PT_DTONE", "uint32_t", q(lambda v: round((1 - math.exp(-2 * math.pi * 500 * 2 ** (v * 5) / SR)) * 32768)), 8))
    # MIDI note -> a period in frames at the hall's rate (22.05 kHz), Q8 (the resonators)
    o.append(arr("PT_PER", "uint32_t", [round(SR / 2 / (440 * 2 ** ((n - 69) / 12)) * 256) for n in range(128)], 8))
    # a sine for the effect modulators: 256 points + 1, Q15
    o.append(arr("PT_SIN", "int16_t", [round(math.sin(2 * math.pi * i / 256) * 32767) for i in range(257)], 16))

    # the plate (Dattorro) runs at half the rate (22.05 kHz): its lengths there
    sc = SR / 2 / 29761
    L = lambda n: max(2, round(n * sc))
    names = ["IA0", "IA1", "IA2", "IA3", "LA1", "LD1", "LA2", "LD2", "RA1", "RD1", "RA2", "RD2"]
    lens = [142, 107, 379, 277, 672, 4453, 1800, 3720, 908, 4217, 2656, 3163]
    tot = 0
    for nm, n in zip(names, lens):
        o.append(f"#define RV_{nm} {L(n)}u")
        tot += L(n)
    o.append(f"#define RV_TOTAL {tot}u")
    taps = [266, 2974, 1913, 1996, 1990, 187, 1066, 353, 3627, 1228, 2673, 2111, 335, 121]
    o.append(arr("RV_TAP", "uint16_t", [round(k * sc) for k in taps], 14))


    # for the screen: the values in units (129 points each)
    o.append(arr("PT_CUTHZ", "uint16_t", q(lambda v: round(min(20 * 900 ** v, SR * 0.45))), 12))
    o.append(arr("PT_ATTMS", "uint16_t", q(lambda v: round((0.001 + v * v * 2) * 1000)), 12))
    o.append(arr("PT_DECMS", "uint16_t", q(lambda v: round((0.02 + v * v * 3) * 1000)), 12))
    o.append(arr("PT_RELMS", "uint16_t", q(lambda v: round((0.01 + v * v * 4) * 1000)), 12))
    o.append(arr("PT_FDECMS", "uint16_t", q(lambda v: round((0.01 + v * v * 2) * 1000)), 12))
    o.append(arr("PT_STRMS", "uint16_t", q(lambda v: round(v * v * 0.12 * 1000)), 12))
    o.append(arr("PT_LMHZ", "uint32_t", q(lambda v: round(0.02 * 1000 ** v * 1000)), 12))
    o.append(arr("PT_DTONEHZ", "uint16_t", q(lambda v: round(500 * 2 ** (v * 5))), 12))
    o.extend(presets())
    o.append("#endif\n")
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text("\n".join(o))
    print(f"{OUT}: {len(wt) * 2 / 1024:.1f} KB of waves, plate {tot} frames")


if __name__ == "__main__":
    main()
