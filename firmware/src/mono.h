/* SPDX-License-Identifier: GPL-3.0-only */
/* Bang Mono: the MonoSynth voice of the browser prototype, in integers (the chip has no FPU).
 *
 *   two wavetable oscillators (8 shapes, morphed by Position; osc 2 = the same table, Same / OctUp / Sub, detune),
 *   noise, FM (Mult 1..10 or a fixed frequency) on the pitch and on the table position, drive,
 *   a state-variable filter that blends LP / HP / BP / Notch on a 2D field, a filter envelope,
 *   an amp envelope (ADSR with a gate length), a pitch envelope (kicks), glide.
 *
 * Fixed point: parameters 0..1023 (Q10); audio Q15; phases 2^32 a cycle; envelopes Q30.
 * Rates: the filter coefficients, the pitch and the envelopes' block steps once every 32 frames (MONO_BLK);
 * the oscillators, the filter and the amp envelope every frame. No 64-bit division (udiv64_32 below). */
#ifndef MONO_H
#define MONO_H
#include <stdint.h>
#include "mono_tables.h"

#define MONO_BLK 32u

typedef struct {                                /* written by the main loop, read by the audio ISR (16-bit stores: atomic) */
    uint16_t osc1, wtpos, osc2, detune, noise;
    uint16_t fmamt, fmenv, fmfix, posfm;
    uint16_t cutoff, reso, fx, fy, drive, fenv, fenvdec;
    uint16_t att, dec, sus, rel, gate, glide, penv, pdec, level;
    uint8_t o2mode, fmmode, fmratio;            /* o2mode 0 Same 1 OctUp 2 Sub; fmmode 0 Mult 1 Fixed; fmratio 0..9 = x1..x10 */
    int8_t octave;
} mono_par_t;

typedef struct {
    uint32_t ph1, ph2, phm, rnd;
    int32_t pitch, tpitch;                      /* 1/256 semitone (MIDI note << 8) */
    uint32_t amp;                               /* Q30 */
    uint32_t fe, pe;                            /* filter and pitch envelope, Q30, decaying from 1 */
    int32_t z1, z2;                             /* the filter's two states */
    int32_t gl;                                 /* frames until the gate closes */
    uint8_t ast;                                /* 0 off 1 attack 2 decay/sustain 3 release */
    int32_t detune_q8;                          /* an extra offset (the load test spreads its copies) */
} mono_voice_t;

/* ---- helpers */
static uint32_t udiv64_32(uint64_t n, uint32_t d)   /* n / d without __udivdi3 (result must fit 32 bits) */
{
    uint64_t r = 0;
    uint32_t q = 0;
    int i;
    if (!d) return 0xFFFFFFFFu;
    for (i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        q <<= 1;
        if (r >= d) { r -= d; q |= 1u; }
    }
    return q;
}
static uint32_t tab129(const uint32_t *t, uint32_t v)   /* a 129-point table over a Q10 parameter, interpolated */
{
    uint32_t i, f;
    if (v > 1023u) v = 1023u;
    i = v >> 3; f = v & 7u;
    return t[i] + (uint32_t)(((int32_t)(t[i + 1u] - t[i]) * (int32_t)f) >> 3);
}
static int32_t mono_sat(int32_t v)              /* tanh of a Q15 value (any size) -> Q15 */
{
    int32_t i = (v >> 8) + 1024, f = v & 255;
    if (i < 0) return MT_TANH[0];
    if (i >= 2048) return MT_TANH[2048];
    return MT_TANH[i] + (((MT_TANH[i + 1] - MT_TANH[i]) * f) >> 8);
}
static int32_t mono_sine(uint32_t ph)           /* as dinghy.c: a refined parabola, -32767..32767 */
{
    int32_t x = (int32_t)ph >> 16, ax = x < 0 ? -x : x, y, ay;
    y = (x * (32768 - ax)) >> 13;
    ay = y < 0 ? -y : y;
    y += ((((y * ay) >> 15) - y) * 7373) >> 15;
    return y > 32767 ? 32767 : y < -32767 ? -32767 : y;
}
static uint32_t mono_inc(int32_t p)             /* pitch (1/256 semitone) -> phase step */
{
    int32_t n;
    if (p < 0) p = 0;
    if (p > (127 << 8)) p = 127 << 8;
    n = p >> 8;
    return (uint32_t)(((uint64_t)MT_INC[n] * MT_FINE[p & 255]) >> 16);
}
static uint32_t pow_blk(uint32_t c)             /* c^32 for a Q30 coefficient: the decay over one block */
{
    int i;
    for (i = 0; i < 5; i++) c = (uint32_t)(((uint64_t)c * c) >> 30);
    return c;
}
static int32_t wave_rd(const int16_t *a, const int16_t *b, int32_t fr, uint32_t ph)   /* two tables, morphed (fr Q10) */
{
    uint32_t i = ph >> 24, j = (i + 1u) & 255u;
    int32_t f = (int32_t)((ph >> 9) & 0x7FFFu);  /* Q15: (a difference of two samples) * f stays in 32 bits */
    int32_t sa = a[i] + (((a[j] - a[i]) * f) >> 15);
    int32_t sb = b[i] + (((b[j] - b[i]) * f) >> 15);
    return sa + (((sb - sa) * fr) >> 10);
}

/* ---- notes */
static void mono_trigger(mono_voice_t *v, const mono_par_t *p, int32_t note, int32_t gate_frames)
{
    v->tpitch = note << 8;
    if (!p->glide || !v->ast) v->pitch = v->tpitch;
    v->fe = 1u << 30;
    v->pe = 1u << 30;
    v->gl = gate_frames > 0 ? gate_frames : 1;
    v->ast = 1;                                 /* last: the ISR may run between these stores */
}
static void mono_release(mono_voice_t *v) { if (v->ast == 1u || v->ast == 2u) v->ast = 3; }

/* ---- the render: adds n frames (a multiple of MONO_BLK) to out (stereo, interleaved), scaled by gain (Q15) */
static void mono_render(mono_voice_t *v, const mono_par_t *p, int32_t *out, uint32_t n, int32_t gain)
{
    uint32_t b, i;
    if (!v->ast) return;
    for (b = 0; b < n; b += MONO_BLK) {
        /* -- once a block */
        int32_t ptgt, p0, p1, wt0, pfm, fmiq, o1 = p->osc1, o2 = p->osc2, nz = p->noise, kq, c, dg, comp, gp;
        uint32_t inc0, inc1, i2a, i2b, mf, lvl = 0, hi, cd, cr, ainc, sus, a1, a2, a3, den;
        int32_t g, wlp, whp, wbp, wn, fxa = p->fx, fya = p->fy, d1, d2;
        const int16_t *ta, *tb;
        int32_t fa, fr, o2off = p->o2mode == 1u ? 12 << 8 : p->o2mode == 2u ? -(12 << 8) : 0;
        uint32_t cp32 = pow_blk(tab129(MT_PDEC, p->pdec)), cf32 = pow_blk(tab129(MT_FDEC, p->fenvdec));
        uint32_t pe1, fe0 = v->fe;

        /* pitch: glide, octave, the pitch envelope (interpolated over the block) */
        v->pitch += (int32_t)(((int64_t)(v->tpitch - v->pitch) * (int64_t)tab129(MT_GLIDE, p->glide)) >> 16);
        ptgt = v->pitch + p->octave * (12 << 8) + v->detune_q8;
        gp = (p->penv * 48 * 256) >> 10;        /* the pitch envelope's depth, 0..48 semitones */
        pe1 = (uint32_t)(((uint64_t)v->pe * cp32) >> 30);
        p0 = ptgt + (int32_t)(((int64_t)gp * v->pe) >> 30);
        p1 = ptgt + (int32_t)(((int64_t)gp * pe1) >> 30);
        v->pe = pe1;
        inc0 = mono_inc(p0); inc1 = mono_inc(p1);
        i2a = mono_inc(p0 + o2off + (p->detune >> 3)); i2b = mono_inc(p1 + o2off + (p->detune >> 3));
        d1 = ((int32_t)(inc1 - inc0)) >> 5;
        d2 = ((int32_t)(i2b - i2a)) >> 5;

        /* the band-limited level for the highest oscillator */
        hi = inc0 > i2a ? inc0 : i2a;
        while (lvl < 7u && (uint64_t)(128u >> lvl) * hi > 1932735283ull) lvl++;   /* 0.45 * 2^32 */
        wt0 = p->wtpos * 7;                     /* 0..7161: table a = wt >> 10, the morph = wt & 1023 */
        pfm = (p->posfm * 7) >> 1;              /* Pos-FM: up to 3.5 tables */

        /* FM: the modulator's step and depth (in 1/4096 cycle) */
        mf = p->fmmode ? tab129(MT_FIXINC, p->fmfix) : inc0 * (p->fmratio + 1u);
        {
            int32_t ef = 32768 - p->fmenv * 32 + (((p->fmenv * 32) * (int32_t)(fe0 >> 15)) >> 15);
            fmiq = (((p->fmamt * p->fmamt) >> 6) * ef) >> 15;    /* up to 16384 = 4 cycles */
        }

        /* the filter: cutoff + envelope, resonance -> TPT SVF coefficients (Q30) */
        c = p->cutoff + (((((int32_t)p->fenv * 717) >> 10) * (int32_t)(fe0 >> 15)) >> 15);
        if (c > 1023) c = 1023;
        g = MT_CUTG[c >> 1] + (c & 1 ? (MT_CUTG[(c >> 1) + 1] - MT_CUTG[c >> 1]) >> 1 : 0);   /* Q24 */
        kq = 65536 - ((p->reso * 63570) >> 10);                          /* k = 2 - 1.94 res, Q15 */
        den = (1u << 24) + (uint32_t)(((int64_t)g * (g + (kq << 9))) >> 24);
        a1 = udiv64_32(1ull << 54, den);
        a2 = (uint32_t)(((int64_t)g * a1) >> 24);
        a3 = (uint32_t)(((int64_t)g * a2) >> 24);
        wlp = ((1024 - fxa) * (1024 - fya)) >> 5;
        whp = (fxa * (1024 - fya)) >> 5;
        wbp = ((((1024 - fxa) * fya) >> 5) * (kq >> 1)) >> 14;
        wn = (fxa * fya) >> 5;

        /* level: the browser's comp = level 0.9 / (1 + 0.6 res + 0.4 drive), times 1.4 */
        comp = ((p->level * 29491) >> 10) * 1024 / (1024 + ((p->reso * 614) >> 10) + ((p->drive * 410) >> 10));
        comp = (comp * 45875) >> 15;
        dg = 614 + ((p->drive * 3686) >> 10);   /* drive gain 0.6 (1 + 6 d), Q10 */

        /* the amp envelope's rates */
        ainc = tab129(MT_ATT, p->att);
        cd = tab129(MT_DEC, p->dec);
        cr = tab129(MT_REL, p->rel);
        sus = (uint32_t)p->sus << 20;           /* Q30 */
        v->fe = (uint32_t)(((uint64_t)fe0 * cf32) >> 30);

        /* -- every frame */
        for (i = 0; i < MONO_BLK; i++) {
            int32_t x, s = 0, ms = 0, y, wt;
            uint32_t ph;
            if (fmiq || pfm) { v->phm += mf; ms = mono_sine(v->phm); }
            wt = wt0 + (pfm ? (pfm * ms) >> 15 : 0);
            if (wt < 0) wt = 0;
            if (wt > 7167) wt = 7167;
            fa = wt >> 10; fr = wt & 1023;
            if (fa > 6) { fa = 6; fr = 1023; }
            ta = MT_WAVE + (lvl * MT_SHAPES + (uint32_t)fa) * MT_N;
            tb = ta + MT_N;
            ph = (uint32_t)(fmiq * ms) << 5;    /* the FM, as a phase offset */
            v->ph1 += inc0; inc0 += (uint32_t)d1;
            if (o1) s += (wave_rd(ta, tb, fr, v->ph1 + ph) * o1) >> 10;
            v->ph2 += i2a; i2a += (uint32_t)d2;
            if (o2) s += (wave_rd(ta, tb, fr, v->ph2 + ph) * o2) >> 10;
            if (nz) { v->rnd = v->rnd * 1664525u + 1013904223u; s += (((int32_t)v->rnd >> 16) * nz) >> 10; }
            x = mono_sat((s * dg) >> 10);

            {   /* the filter */
                int32_t v3 = x - v->z2, v1, v2, hp;
                v1 = (int32_t)(((int64_t)a1 * v->z1 + (int64_t)a2 * v3) >> 30);
                v2 = v->z2 + (int32_t)(((int64_t)a2 * v->z1 + (int64_t)a3 * v3) >> 30);
                v->z1 = 2 * v1 - v->z1;
                v->z2 = 2 * v2 - v->z2;
                hp = x - (int32_t)(((int64_t)kq * v1) >> 15) - v2;
                y = (int32_t)(((int64_t)wlp * v2 + (int64_t)whp * hp + (int64_t)wbp * v1 + (int64_t)wn * (v2 + hp)) >> 15);
            }

            /* the amp envelope */
            if (v->ast == 1u) { v->amp += ainc; if (v->amp >= (1u << 30)) { v->amp = 1u << 30; v->ast = 2; } }
            else if (v->ast == 2u) v->amp = sus + (uint32_t)(((int64_t)((int32_t)v->amp - (int32_t)sus) * cd) >> 30);
            else if (v->ast == 3u) { v->amp = (uint32_t)(((uint64_t)v->amp * cr) >> 30); if (v->amp < 1024u) { v->amp = 0; v->ast = 0; } }
            if (v->gl > 0 && --v->gl == 0) mono_release(v);

            y = (int32_t)(((int64_t)y * (int32_t)(v->amp >> 15)) >> 15);
            y = mono_sat((int32_t)(((int64_t)y * comp) >> 15));
            y = (y * 26214) >> 15;              /* 0.8 */
            y = (y * gain) >> 15;
            out[2u * (b + i)] += y;
            out[2u * (b + i) + 1u] += y;
        }
        if (!v->ast) { v->z1 = v->z2 = 0; return; }
    }
}
#endif
