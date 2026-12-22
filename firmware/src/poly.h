/* SPDX-License-Identifier: GPL-3.0-only */
/* Bang Poly: the PolySynth of the browser prototype, in integers (the chip has no FPU).
 *
 *   3..6 voices: a wavetable (Sinus > Dreieck > Rechteck > Saege > Sinus, morphed by Position), a detuned
 *   second oscillator on the same table, wavetable FM (the modulator reads the tables at FM Pos, ratio 1/2..5),
 *   drive, a state-variable filter that blends LP / HP / BP / Notch, a filter envelope, ADSR, stereo spread;
 *   an LFO (sync or free, 6 shapes, with a chance per cycle) on cutoff, position and pitch; random cutoff and
 *   position per note.
 *   The sequencer: a chord progression (up to 8 chords, changed every 1/2..4 bars with a chance), a 16-step
 *   rhythm whose values are velocity and probability at once, and 4 ways to play a chord: Block, Strum, Arp,
 *   Zufall. The keys play the voices too.
 *   Effects: a ping-pong delay (Normal / Wild) and a plate with three tuned resonators (Normal / Wild).
 *
 * Fixed point: parameters 0..1023 (Q10); audio Q15; phases 2^32 a cycle; envelopes Q30. The coefficients, the
 * LFO and the sequencer run once every 32 frames (PBLK). The main loop writes pp (16-bit stores) and the song
 * (double-buffered: it fills the other copy, then flips ps_cur); the audio ISR reads them. */
#ifndef POLY_H
#define POLY_H
#include <stdint.h>
#include "mono.h"                               /* (the helpers: mono_sat, mono_sine, mono_inc, wave_rd, udiv64_32) */
#include "poly_tables.h"

#define PV_MAX 6u
#define PBLK 32u
#define PCH_MAX 8u                              /* chords in a progression */
#define PCH_NOTES 8u                            /* notes in a chord (9th + bass) */

enum { P_WTPOS, P_OSC2, P_DETUNE, P_FMAMT, P_FMWT, P_CUTOFF, P_RESO, P_FX, P_FY, P_DRIVE, P_FENV, P_FENVDEC,
       P_ATT, P_DEC, P_SUS, P_REL, P_LEVEL, P_WIDTH, P_GATE, P_STRUM, P_NOTECH, P_CHORDCH, P_LFOCH, P_LFOHZ,
       P_LFOCUT, P_LFOPOS, P_LFOVIB, P_RNDCUT, P_RNDPOS, P_DSEND, P_DFB, P_DTONE, P_DMOD, P_RSEND, P_RSIZE,
       P_RDAMP, P_RRESO, P_RMOD, P_RFB, NP };
enum { D_MODE, D_CHRATE, D_TRATE, D_TYPE, D_VOICING, D_BASS, D_OCTAVE, D_ARPPAT, D_ARPOCT, D_STRUMDIR, D_VOICES,
       D_FMRATIO, D_LFOFREE, D_LFORATE, D_LFOSHAPE, D_DLYTIME, D_DLYPING, D_DLYMODE, D_REVMODE, ND };

typedef struct { uint16_t p[NP]; uint8_t d[ND]; } poly_par_t;
typedef struct {
    uint8_t ch[PCH_MAX][PCH_NOTES], chn[PCH_MAX], nch;   /* the progression, voiced (MIDI notes) */
    uint8_t trig[16], tlen;                     /* step values 0..100 */
    uint8_t bpm, res[3];                        /* the resonators' notes */
} poly_song_t;

static const uint8_t RATE_T[6] = {1, 2, 4, 8, 16, 32};          /* 1/32 ticks: 1/32 .. 1 bar */
static const uint8_t CH_LEN[4] = {16, 32, 64, 128};             /* a chord: 1/2, 1, 2, 4 bars */
static const uint16_t LFO_STEPS[9] = {1, 2, 4, 8, 16, 32, 64, 128, 256};   /* 1/16 .. 16 bars */
static const uint8_t DLY_STEPS[6] = {1, 2, 3, 4, 6, 8};         /* 1/16 .. 1/2 */

static poly_par_t pp;
static poly_song_t ps[2];
static volatile uint32_t ps_cur;

/* ---- voices */
typedef struct {
    uint32_t ph1, ph2, phm, amp, fe, age;
    int32_t z1, z2, gl;
    int16_t rc, rp, pan, vel;                   /* random cutoff / position (Q10, +-), pan and velocity (Q15) */
    uint8_t ast, note, live;
} poly_voice_t;

typedef struct { uint32_t t; uint8_t n, used; int16_t vel; int32_t gl; } strum_ev_t;

static poly_voice_t pv[PV_MAX];
static strum_ev_t sq[16];
static uint32_t prng = 0x9E3779B9u, p_age, p_n;   /* p_n: frames since boot */
static uint32_t tick_acc, tick_len, lfo_ph, lfo_inc_sync, lfo_key;
static int32_t p_tk, p_ci, p_ai, p_cnt;
static int32_t lfo_rz0, lfo_rz1, lfo_on = 1, lfo_v;
static volatile uint32_t p_play, p_cmd;         /* p_cmd: 1 start, 2 stop (main loop -> ISR) */
static volatile int32_t ui_ci = -1, ui_si = -1;
static volatile uint32_t ui_ticks, ui_chord_ev;
static volatile uint8_t kq[32][2];              /* the keys: note, 1 on / 0 off (main loop -> ISR, a ring) */
static volatile uint32_t kq_w, kq_r;

static uint32_t rnd(void) { prng ^= prng << 13; prng ^= prng >> 17; prng ^= prng << 5; return prng; }
static int32_t rnd_q10(void) { return (int32_t)(rnd() >> 22); }              /* 0..1023 */
static int32_t rnd_s15(void) { return (int32_t)(rnd() >> 16) - 32768; }       /* -32768..32767 */
static uint32_t lerp129(const uint32_t *t, uint32_t v)                        /* (tab129 for any table) */
{
    uint32_t i, f;
    if (v > 1023u) v = 1023u;
    i = v >> 3; f = v & 7u;
    return t[i] + (uint32_t)(((int32_t)(t[i + 1u] - t[i]) * (int32_t)f) >> 3);
}

static void poly_note_on(uint32_t note, int32_t vel, int32_t gl, uint32_t live)
{
    uint32_t i, nv = pp.d[D_VOICES];
    poly_voice_t *v = 0;
    if (nv < 1u || nv > PV_MAX) nv = 4;
    for (i = 0; i < nv && !v; i++) if (pv[i].ast && pv[i].note == note) v = &pv[i];
    for (i = 0; i < nv && !v; i++) if (!pv[i].ast) v = &pv[i];
    if (!v) { v = &pv[0]; for (i = 1; i < nv; i++) if (pv[i].age < v->age) v = &pv[i]; }
    v->note = (uint8_t)note;
    v->vel = (int16_t)(vel > 32767 ? 32767 : vel);
    v->gl = gl > 0 ? gl : 1;
    v->live = (uint8_t)live;
    v->age = ++p_age;
    v->fe = 1u << 30;
    v->rc = (int16_t)((rnd_s15() * pp.p[P_RNDCUT]) >> 15);
    v->rp = (int16_t)((rnd_s15() * pp.p[P_RNDPOS]) >> 15);
    {   /* pan: the golden ratio spreads the notes, times the width */
        int32_t fr = (int32_t)((p_age * 40503u) & 65535u) - 32768;
        v->pan = (int16_t)((fr * pp.p[P_WIDTH]) >> 10);
    }
    v->ast = 1;
}
static void poly_release(poly_voice_t *v) { if (v->ast == 1u || v->ast == 2u) v->ast = 3; }

/* ---- the sequencer: a tick is a 1/32 note */
static int32_t arp_note(const uint8_t *ns, uint32_t n)
{
    uint32_t oc = pp.d[D_ARPOCT], L, i, pat = pp.d[D_ARPPAT];
    if (oc < 1u) oc = 1;
    L = n * oc;
    if (!L) return -1;
    if (pat == 3u) i = (uint32_t)rnd() % L;
    else if (pat == 2u) { if (L == 1u) i = 0; else { uint32_t per = 2u * L - 2u, k = (uint32_t)p_ai % per; i = k < L ? k : per - k; } }
    else { i = (uint32_t)p_ai % L; if (pat == 1u) i = L - 1u - i; }
    p_ai++;
    return ns[i % n] + 12 * (int32_t)(i / n);
}
static void strum_add(uint32_t t, uint32_t n, int32_t vel, int32_t gl)
{
    uint32_t i;
    for (i = 0; i < 16u; i++) if (!sq[i].used) { sq[i].t = t; sq[i].n = (uint8_t)n; sq[i].vel = (int16_t)vel; sq[i].gl = gl; sq[i].used = 1; return; }
}
static void poly_tick(const poly_song_t *s)
{
    uint32_t TR, si, n, k;
    int32_t val, vel, gl;
    const uint8_t *ns;
    p_tk++;
    if (p_tk % CH_LEN[pp.d[D_CHRATE] & 3u] == 0) {
        if (p_ci < 0 || p_tk == 0 || rnd_q10() < pp.p[P_CHORDCH]) {
            p_ci = s->nch ? (p_ci + 1) % s->nch : 0;
            p_ai = 0;
        }
        ui_ci = p_ci;
        ui_chord_ev++;
    }
    if (p_ci >= (int32_t)s->nch) p_ci = 0;
    TR = RATE_T[pp.d[D_TRATE] % 6u];
    if (p_tk % (int32_t)TR) return;
    si = (uint32_t)p_cnt % (s->tlen ? s->tlen : 16u);
    p_cnt++;
    ui_si = (int32_t)si;
    ui_ticks++;
    val = s->trig[si] * 1024 / 100;             /* Q10 */
    ns = s->ch[p_ci < 0 ? 0 : p_ci];
    n = s->chn[p_ci < 0 ? 0 : p_ci];
    if (val <= 0 || !n || rnd_q10() >= ((val * pp.p[P_NOTECH]) >> 10)) return;
    vel = 11469 + ((val * 21299) >> 10);        /* 0.35 + 0.65 val */
    gl = (int32_t)((((uint32_t)TR * tick_len) >> 8) * lerp129(PT_GATE, pp.p[P_GATE]) >> 8);
    switch (pp.d[D_MODE]) {
    case 0:                                     /* Block */
        for (k = 0; k < n; k++) poly_note_on(ns[k], vel, gl, 0);
        break;
    case 1: {                                   /* Strum */
        uint32_t dt = lerp129(PT_STRUM, pp.p[P_STRUM]), dir = pp.d[D_STRUMDIR], up = (p_cnt & 1) || dir == 0u, rev;
        rev = dir == 2u ? !up : dir == 1u;
        for (k = 0; k < n; k++) {
            uint32_t note = rev ? ns[n - 1u - k] : ns[k];
            int32_t vk = vel - (int32_t)k * vel * 6 / 100;
            if (k == 0u) poly_note_on(note, vk, gl, 0); else strum_add(p_n + k * dt, note, vk, gl);
        }
        break;
    }
    case 2: {                                   /* Arp */
        int32_t note = arp_note(ns, n);
        if (note >= 0) poly_note_on((uint32_t)note, vel, gl, 0);
        break;
    }
    default: {                                  /* Zufall: 1..3 chord tones */
        uint8_t pool[PCH_NOTES];
        uint32_t m = n, r = rnd_q10(), cnt = 1u + (r < 461 ? 0u : rnd_q10() < 614 ? 1u : 2u), j;
        for (j = 0; j < n; j++) pool[j] = ns[j];
        for (j = 0; j < cnt && m; j++) {
            uint32_t pick = (uint32_t)rnd() % m, note = pool[pick];
            pool[pick] = pool[--m];
            if (rnd_q10() < (int32_t)pp.d[D_ARPOCT] * 154 - 154) note += 12u;
            poly_note_on(note, vel, gl, 0);
        }
    }
    }
}

/* ---- effects: lines of int16 in the pool */
#define DLN 57344u                              /* the delay: 1.3 s a side */
#define CBN 886u                                /* a resonator: down to 25 Hz (at the hall's 22.05 kHz) */
typedef struct { int16_t *b; uint32_t n, i; } dl_t;
static int16_t dly_buf[2][DLN] POOL_ATTR;
static int16_t rv_buf[RV_TOTAL] POOL_ATTR;
static int16_t cb_buf[3][CBN] POOL_ATTR;
static dl_t rv_ia[4], rv_la1, rv_ld1, rv_la2, rv_ld2, rv_ra1, rv_rd1, rv_ra2, rv_rd2, rv_cb[3];
static uint32_t dly_w;
static int32_t dly_t = 13230 << 8, dly_pl, dly_pr, dly_hl, dly_hr, rv_lpl, rv_lpr, cb_lp[3];
static int32_t rv_hold, rv_yl, rv_yr;           /* the hall at half the rate: the input's other half, the last output */
static uint32_t dly_ph, rv_ph[4];

static int16_t s16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }
static void dl_init(dl_t *d, int16_t **at, uint32_t n) { d->b = *at; d->n = n; d->i = 0; *at += n; }
static void dl_push(dl_t *d, int32_t v) { d->b[d->i] = s16(v); if (++d->i >= d->n) d->i = 0; }
static int32_t dl_tap(const dl_t *d, uint32_t k) { int32_t j = (int32_t)d->i - (int32_t)k; if (j < 0) j += (int32_t)d->n; return d->b[j]; }
static int32_t dl_tapf(const dl_t *d, int32_t q8)   /* a fractional tap, Q8 frames back */
{
    uint32_t k = (uint32_t)q8 >> 8;
    int32_t f = q8 & 255, a = dl_tap(d, k), b = dl_tap(d, k + 1u);
    return a + (((b - a) * f) >> 8);
}
static int32_t ap_run(dl_t *d, int32_t x, int32_t g)   /* an all-pass, g Q15 */
{
    int32_t v = d->b[d->i], w = x + ((g * v) >> 15);
    dl_push(d, w);
    w = w > 32767 ? 32767 : w < -32767 ? -32767 : w;
    return v - ((g * w) >> 15);
}
static int32_t sin8(uint32_t ph) { return PT_SIN[ph >> 24]; }

static void poly_init(void)
{
    int16_t *a = rv_buf;
    uint32_t i;
    static const uint16_t IA[4] = {RV_IA0, RV_IA1, RV_IA2, RV_IA3};
    for (i = 0; i < 4u; i++) dl_init(&rv_ia[i], &a, IA[i]);
    dl_init(&rv_la1, &a, RV_LA1); dl_init(&rv_ld1, &a, RV_LD1); dl_init(&rv_la2, &a, RV_LA2); dl_init(&rv_ld2, &a, RV_LD2);
    dl_init(&rv_ra1, &a, RV_RA1); dl_init(&rv_rd1, &a, RV_RD1); dl_init(&rv_ra2, &a, RV_RA2); dl_init(&rv_rd2, &a, RV_RD2);
    for (i = 0; i < 3u; i++) { rv_cb[i].b = cb_buf[i]; rv_cb[i].n = CBN; rv_cb[i].i = 0; }
}

/* ---- the render: n frames (a multiple of PBLK), stereo, written into out */
typedef struct {
    uint32_t inc, inc2, mi;
    const int16_t *ta, *tb, *ma, *mb;
    int32_t fr, a1, a2, a3, pl, pr, gv;
} vco_t;

static void poly_audio(int32_t *out, uint32_t n)
{
    const poly_song_t *s = &ps[ps_cur & 1u];
    const uint16_t *p = pp.p;
    const uint8_t *d = pp.d;
    uint32_t b, i, k, nv = d[D_VOICES], cmd = p_cmd;
    if (nv < 1u || nv > PV_MAX) nv = 4;
    if (cmd) {
        p_cmd = 0;
        if (cmd == 1u) { p_play = 1; p_tk = -1; p_cnt = 0; p_ci = -1; p_ai = 0; lfo_ph = 0; tick_acc = 0x7FFFFFFF; }
        else { p_play = 0; for (k = 0; k < 16u; k++) sq[k].used = 0; for (k = 0; k < PV_MAX; k++) if (!pv[k].live) poly_release(&pv[k]); ui_si = -1; }
    }
    while (kq_r != kq_w) {                      /* the keys */
        uint32_t note = kq[kq_r & 31u][0], on = kq[kq_r & 31u][1];
        kq_r++;
        if (on) poly_note_on(note, 26000, 0x7FFFFFFF, 1);
        else for (k = 0; k < PV_MAX; k++) if (pv[k].live && pv[k].note == note) { poly_release(&pv[k]); pv[k].live = 0; }
    }
    tick_len = 84672000u / (s->bpm ? s->bpm : 100u);   /* a 1/32 note in frames, Q8: 44100 * 7.5 * 256 / bpm */

    for (b = 0; b < n; b += PBLK) {
        vco_t C[PV_MAX];
        int32_t lv, kq15, wlp, whp, wbp, wn, lponly, gain, dg, fmq, o2 = p[P_OSC2], mfr, det, vib, sus, ma;
        uint32_t ainc, cd, cr, cf, ratio = d[D_FMRATIO], fwt;
        /* the clock */
        if (p_play) {
            if (tick_acc == 0x7FFFFFFFu) { tick_acc = 0; poly_tick(s); }
            tick_acc += PBLK << 8;
            while (tick_acc >= tick_len) { tick_acc -= tick_len; poly_tick(s); }
        }
        for (k = 0; k < 16u; k++)
            if (sq[k].used && (int32_t)(p_n - sq[k].t) >= 0) { sq[k].used = 0; poly_note_on(sq[k].n, sq[k].vel, sq[k].gl, 0); }
        p_n += PBLK;

        /* the LFO */
        {
            uint32_t inc, ph, key = (uint32_t)d[D_LFORATE] << 16 ^ tick_len;
            if (d[D_LFOFREE]) inc = lerp129(PT_LHZ, p[P_LFOHZ]);
            else {
                if (key != lfo_key) { lfo_key = key; lfo_inc_sync = udiv64_32(1ull << 44, LFO_STEPS[d[D_LFORATE] % 9u] * tick_len); }
                inc = lfo_inc_sync;
            }
            ph = lfo_ph + inc;
            if (ph < lfo_ph) { lfo_on = rnd_q10() < p[P_LFOCH] || p[P_LFOCH] >= 1023u; lfo_rz0 = lfo_rz1; lfo_rz1 = rnd_s15(); }
            lfo_ph = ph;
            switch (d[D_LFOSHAPE]) {
            case 0: lv = mono_sine(ph); break;
            case 1: { int32_t t = (int32_t)(ph >> 16) - 32768; lv = 32767 - 2 * (t < 0 ? -t : t); if (lv < -32767) lv = -32767; break; }
            case 2: lv = 32767 - (int32_t)(ph >> 16); break;
            case 3: lv = ph < 0x80000000u ? 32767 : -32767; break;
            case 4: lv = lfo_rz1; break;
            default: { int32_t c = (mono_sine((ph >> 1) + 0xC0000000u) + 32767) >> 1; lv = lfo_rz0 + (((lfo_rz1 - lfo_rz0) * c) >> 15); }
            }
            if (!lfo_on) lv = 0;
            lfo_v = lv;
        }

        /* shared coefficients */
        kq15 = 65536 - ((p[P_RESO] * 63570) >> 10);                 /* k = 2 - 1.94 res, Q15 */
        wlp = ((1024 - p[P_FX]) * (1024 - p[P_FY])) >> 10;          /* the blend, Q10 (32-bit products below) */
        whp = (p[P_FX] * (1024 - p[P_FY])) >> 10;
        wbp = ((((1024 - p[P_FX]) * p[P_FY]) >> 10) * (kq15 >> 1)) >> 14;
        wn = (p[P_FX] * p[P_FY]) >> 10;
        lponly = p[P_FX] == 0 && p[P_FY] == 0;
        gain = (p[P_LEVEL] * 52429) >> 10;                          /* level 1.6 / (1 + 0.35 nv) / (1 + 0.5 res) */
        gain = gain * 1024 / (1024 + (int32_t)nv * 358);
        gain = gain * 1024 / (1024 + (p[P_RESO] >> 1));
        dg = 512 + ((p[P_DRIVE] * 2560) >> 10);                     /* tanh(x 0.5 (1 + 5 drive)) */
        fmq = ((p[P_FMAMT] * p[P_FMAMT]) >> 8) * 3;                 /* fmAmt^2 3 cycles, in 1/4096 */
        fwt = (uint32_t)p[P_FMWT] * 4u;
        ma = (int32_t)(fwt >> 10); mfr = (int32_t)(fwt & 1023u);
        if (ma > 3) { ma = 3; mfr = 1023; }
        det = (p[P_DETUNE] * 102) >> 10;                            /* up to 40 cents, in 1/256 semitone */
        vib = (((lv * p[P_LFOVIB]) >> 10) * 128) >> 15;
        ainc = lerp129(PT_ATT, p[P_ATT]);
        cd = lerp129(PT_DEC, p[P_DEC]);
        cr = lerp129(PT_REL, p[P_REL]);
        cf = lerp129(PT_FDEC, p[P_FENVDEC]);
        sus = p[P_SUS] << 20;

        for (k = 0; k < nv; k++) {
            poly_voice_t *v = &pv[k];
            vco_t *c = &C[k];
            int32_t pitch, cu, g, den, wt, fa, pan;
            uint32_t lvl = 0, ml = 0, hi;
            if (!v->ast) continue;
            pitch = ((int32_t)v->note << 8) + vib;
            c->inc = mono_inc(pitch);
            c->inc2 = mono_inc(pitch + det);
            c->mi = ratio == 0u ? c->inc >> 1 : c->inc * (ratio > 5u ? 5u : ratio);
            hi = c->inc2;
            while (lvl < 7u && (uint64_t)(128u >> lvl) * hi > 1932735283ull) lvl++;     /* 0.45 * 2^32 */
            while (ml < 7u && (uint64_t)(128u >> ml) * c->mi > 1932735283ull) ml++;
            cu = p[P_CUTOFF] + (((((int32_t)p[P_FENV] * 717) >> 10) * (int32_t)(v->fe >> 15)) >> 15)
                 + ((((lv * p[P_LFOCUT]) >> 15) * 410) >> 10) + ((v->rc * 307) >> 10) + (((int32_t)v->note - 60) * 1024) / 120;
            cu = cu < 0 ? 0 : cu > 1023 ? 1023 : cu;
            g = MT_CUTG[cu >> 1] + (cu & 1 ? (MT_CUTG[(cu >> 1) + 1] - MT_CUTG[cu >> 1]) >> 1 : 0);   /* Q24 */
            den = (1 << 24) + (int32_t)(((int64_t)g * (g + (kq15 << 9))) >> 24);
            c->a1 = (int32_t)((0xFFFFFFFFu / ((uint32_t)den >> 10)) << 12);              /* 1 / den, Q30 */
            c->a2 = (int32_t)(((int64_t)g * c->a1) >> 24);
            c->a3 = (int32_t)(((int64_t)g * c->a2) >> 24);
            wt = p[P_WTPOS] + ((((lv * p[P_LFOPOS]) >> 15)) >> 1) + (v->rp >> 1);
            wt = (wt < 0 ? 0 : wt > 1023 ? 1023 : wt) * 4;
            fa = wt >> 10; c->fr = wt & 1023;
            if (fa > 3) { fa = 3; c->fr = 1023; }
            c->ta = PT_WAVE + (lvl * PT_FRAMES + (uint32_t)fa) * PT_N; c->tb = c->ta + PT_N;
            c->ma = PT_WAVE + (ml * PT_FRAMES + (uint32_t)ma) * PT_N; c->mb = c->ma + PT_N;
            pan = v->pan;
            c->pl = ((pan > 0 ? 32768 - pan : 32768) * 13926) >> 15;   /* min(1, 1 - pan) 0.85, Q14 */
            c->pr = ((pan < 0 ? 32768 + pan : 32768) * 13926) >> 15;
            c->gv = (v->vel * gain) >> 15;
            v->fe = (uint32_t)(((uint64_t)v->fe * cf) >> 30);
        }

        for (i = 0; i < PBLK; i++) {
            int32_t L = 0, R = 0;
            for (k = 0; k < nv; k++) {
                poly_voice_t *v = &pv[k];
                const vco_t *c = &C[k];
                int32_t x, y, v1, v2, v3, hp;
                uint32_t mph = 0;
                if (!v->ast) continue;
                if (fmq) { v->phm += c->mi; mph = (uint32_t)(fmq * wave_rd(c->ma, c->mb, mfr, v->phm)) << 5; }
                v->ph1 += c->inc;
                x = wave_rd(c->ta, c->tb, c->fr, v->ph1 + mph);
                if (o2) { v->ph2 += c->inc2; x += (wave_rd(c->ta, c->tb, c->fr, v->ph2 + mph) * o2) >> 10; }
                x = mono_sat((x * dg) >> 10);
                v3 = x - v->z2;
                v1 = (int32_t)(((int64_t)c->a1 * v->z1 + (int64_t)c->a2 * v3) >> 30);
                v2 = v->z2 + (int32_t)(((int64_t)c->a2 * v->z1 + (int64_t)c->a3 * v3) >> 30);
                v->z1 = 2 * v1 - v->z1;
                v->z2 = 2 * v2 - v->z2;
                if (lponly) y = v2;
                else {
                    hp = x - ((kq15 * (v1 >> 2)) >> 13) - v2;
                    y = (wlp * v2 + whp * hp + wbp * v1 + wn * (v2 + hp)) >> 10;
                }
                if (v->ast == 1u) { v->amp += ainc; if (v->amp >= (1u << 30)) { v->amp = 1u << 30; v->ast = 2; } }
                else if (v->ast == 2u) v->amp = (uint32_t)sus + (uint32_t)(((int64_t)((int32_t)v->amp - sus) * cd) >> 30);
                else if (v->ast == 3u) { v->amp = (uint32_t)(((uint64_t)v->amp * cr) >> 30); if (v->amp < 1024u) { v->amp = 0; v->ast = 0; v->z1 = v->z2 = 0; } }
                if (v->gl > 0 && --v->gl == 0) poly_release(v);
                y = ((y >> 2) * (((int32_t)(v->amp >> 15) * c->gv) >> 15)) >> 13;
                L += (y * c->pl) >> 14;
                R += (y * c->pr) >> 14;
            }
            out[2u * (b + i)] = mono_sat(L);
            out[2u * (b + i) + 1u] = mono_sat(R);
        }
    }

    /* ---- the effects, over the whole buffer (their settings once per call) */
    {
        uint32_t wild = d[D_DLYMODE] == 1u, rwild = d[D_REVMODE] == 1u, ping = d[D_DLYPING];
        int32_t dmod = p[P_DMOD], fb = (p[P_DFB] * (wild ? 44237 : 30147)) >> 10;
        int32_t dex = (((dmod * dmod) >> 10) * (wild ? 882 : 176)) >> 2;        /* mod^2 (0.02 | 0.004) SR, Q8 */
        int32_t tgt = (int32_t)(DLY_STEPS[d[D_DLYTIME] % 6u] * 2u * tick_len), tc = (int32_t)lerp129(PT_DTONE, p[P_DTONE]);
        int32_t dsend = p[P_DSEND], rsend = p[P_RSEND];
        int32_t rres = p[P_RRESO], rdamp = (p[P_RDAMP] * 27853) >> 10;           /* Q15 */
        int32_t rdec = 6554 + ((p[P_RSIZE] * 24576) >> 10) + (rwild ? (p[P_RFB] * 13107) >> 10 : 0);
        int32_t cfb = 30474 + ((p[P_RSIZE] * 1966) >> 10) + (rwild ? 655 + ((p[P_RFB] * 2621) >> 10) : 0);
        int32_t dif1 = rwild ? 11469 : 24576, dif2 = rwild ? 9830 : 20480, rsc = rwild ? 10486 : 32768;
        int32_t rmod = p[P_RMOD], rex = (2 + ((rmod * rmod) >> 10) * (rwild ? 1600 : 240) / 1024) * 118;   /* frames at 22.05 kHz, Q8 */
        int32_t e1, e2, e3, e4, dexl, dexr, cdl[3], wplate = (1024 - rres) * 19661 >> 10;   /* 0.6 (1 - reso), Q15 */
        if (rex > (int32_t)(RV_LD2 * 115u)) rex = (int32_t)(RV_LD2 * 115u);    /* (0.45 of the shortest line) */
        while (tgt > (int32_t)((DLN - 8u) << 8) - dex) tgt >>= 1;               /* too long for the line: half as long */
        {   /* the modulators: (0.35 + ...) Hz and (0.25 + ...) Hz, in 1/100 Hz (974 = 2^32 / 44100 / 100) */
            uint32_t ri = (uint32_t)(25 + (rmod * (rwild ? 320 : 120) >> 10)) * 974u * n;
            dly_ph += (uint32_t)(35 + (dmod * (wild ? 450 : 120) >> 10)) * 974u * n;
            rv_ph[0] += ri; rv_ph[1] += ri + (ri >> 2) + (ri >> 4); rv_ph[2] += ri - (ri >> 2); rv_ph[3] += ri + (ri >> 3);
        }
        dexl = (dex * (32768 + sin8(dly_ph))) >> 16;
        dexr = (dex * (32768 + sin8(dly_ph + 0x50000000u))) >> 16;
        e1 = (rex * (32768 + sin8(rv_ph[0]))) >> 16;
        e2 = (rex * (32768 + sin8(rv_ph[1] + 0x45000000u))) >> 16;
        e3 = (rex * (32768 + sin8(rv_ph[2] + 0x80000000u))) >> 16;
        e4 = (rex * (32768 + sin8(rv_ph[3] + 0xBB000000u))) >> 16;
        for (k = 0; k < 3u; k++) {
            int32_t per = (int32_t)PT_PER[s->res[k] & 127u];
            cdl[k] = per > (int32_t)((CBN - 3u) << 8) ? (int32_t)((CBN - 3u) << 8) : per;
        }
        for (i = 0; i < n; i++) {
            int32_t L = out[2u * i], R = out[2u * i + 1u], y = (L + R) >> 1, oL, oR, fL, fR, wL, wR, rs, rL = 0, rR = 0, dsv;
            uint32_t j0, j1;
            int32_t q, f;
            dly_t += (tgt - dly_t) >> 11;
            /* the delay's two reads */
            q = dly_t + dexl; if (q < 256) q = 256;
            j0 = dly_w - ((uint32_t)q >> 8); if ((int32_t)j0 < 0) j0 += DLN; j1 = j0 ? j0 - 1u : DLN - 1u; f = q & 255;
            oL = dly_buf[0][j0] + (((dly_buf[0][j1] - dly_buf[0][j0]) * f) >> 8);
            q = dly_t + dexr; if (q < 256) q = 256;
            j0 = dly_w - ((uint32_t)q >> 8); if ((int32_t)j0 < 0) j0 += DLN; j1 = j0 ? j0 - 1u : DLN - 1u; f = q & 255;
            oR = dly_buf[1][j0] + (((dly_buf[1][j1] - dly_buf[1][j0]) * f) >> 8);
            dly_pl += ((oL - dly_pl) * tc) >> 15; dly_pr += ((oR - dly_pr) * tc) >> 15;
            fL = dly_pl; fR = dly_pr;
            if (wild) { dly_hl += ((fL - dly_hl) * 557) >> 15; dly_hr += ((fR - dly_hr) * 557) >> 15; fL -= dly_hl; fR -= dly_hr; }
            dsv = (y * dsend) >> 10;
            if (ping) { wL = dsv + ((fR * fb) >> 15); wR = (fL * fb) >> 15; }
            else { wL = dsv + ((fL * fb) >> 15); wR = dsv + ((fR * fb) >> 15); }
            if (wild) { wL = mono_sat(wL); wR = mono_sat(wR); }
            dly_buf[0][dly_w] = s16(wL); dly_buf[1][dly_w] = s16(wR);
            if (++dly_w >= DLN) dly_w = 0;

            /* the hall: a plate and three resonators, at half the rate (every other frame; between: the mean) */
            rs = ((y + ((oL + oR) >> 2)) * rsend) >> 10;
            if (!(i & 1u)) { rv_hold = rs; rL = rv_yl; rR = rv_yr; }
            else {
                int32_t pl = rv_yl, pr = rv_yr;
                rs = (rs + rv_hold) >> 1;
                if (rres < 1023) {
                    int32_t z = ap_run(&rv_ia[0], rs, dif1), l, r, l1, r1;
                    z = ap_run(&rv_ia[1], z, dif1); z = ap_run(&rv_ia[2], z, dif2); z = ap_run(&rv_ia[3], z, dif2);
                    l = z + ((dl_tapf(&rv_rd2, (int32_t)((rv_rd2.n - 1u) << 8) - e3) * rdec) >> 15);
                    r = z + ((dl_tapf(&rv_ld2, (int32_t)((rv_ld2.n - 1u) << 8) - e4) * rdec) >> 15);
                    if (rwild) { l = mono_sat(l); r = mono_sat(r); }
                    l = ap_run(&rv_la1, l, -22938);
                    l1 = dl_tapf(&rv_ld1, (int32_t)((rv_ld1.n - 1u) << 8) - e1);
                    dl_push(&rv_ld1, l);
                    rv_lpl = ((l1 * (32768 - rdamp)) >> 15) + ((rv_lpl * rdamp) >> 15);
                    dl_push(&rv_ld2, ap_run(&rv_la2, (rv_lpl * rdec) >> 15, 16384));
                    r = ap_run(&rv_ra1, r, -22938);
                    r1 = dl_tapf(&rv_rd1, (int32_t)((rv_rd1.n - 1u) << 8) - e2);
                    dl_push(&rv_rd1, r);
                    rv_lpr = ((r1 * (32768 - rdamp)) >> 15) + ((rv_lpr * rdamp) >> 15);
                    dl_push(&rv_rd2, ap_run(&rv_ra2, (rv_lpr * rdec) >> 15, 16384));
                    rL = dl_tap(&rv_rd1, RV_TAP[0]) + dl_tap(&rv_rd1, RV_TAP[1]) - dl_tap(&rv_ra2, RV_TAP[2]) + dl_tap(&rv_rd2, RV_TAP[3])
                         - dl_tap(&rv_ld1, RV_TAP[4]) - dl_tap(&rv_la2, RV_TAP[5]) - dl_tap(&rv_ld2, RV_TAP[6]);
                    rR = dl_tap(&rv_ld1, RV_TAP[7]) + dl_tap(&rv_ld1, RV_TAP[8]) - dl_tap(&rv_la2, RV_TAP[9]) + dl_tap(&rv_ld2, RV_TAP[10])
                         - dl_tap(&rv_rd1, RV_TAP[11]) - dl_tap(&rv_ra2, RV_TAP[12]) - dl_tap(&rv_rd2, RV_TAP[13]);
                    rL = (((rL * wplate) >> 15) * rsc) >> 15;
                    rR = (((rR * wplate) >> 15) * rsc) >> 15;
                }
                if (rres > 0) {
                    int32_t cs = 0;
                    for (k = 0; k < 3u; k++) {
                        int32_t o = dl_tapf(&rv_cb[k], cdl[k]), cv;
                        cb_lp[k] += ((o - cb_lp[k]) * (32768 - ((rdamp * 26214) >> 15))) >> 15;
                        cv = ((rs * 9830) >> 15) + ((cb_lp[k] * cfb) >> 15);
                        dl_push(&rv_cb[k], rwild ? mono_sat(cv) : cv);
                        cs += o;
                    }
                    cs = (((cs * 9830) >> 15) * rres) >> 10;
                    rL += cs; rR += cs;
                }
                rv_yl = rL; rv_yr = rR;
                rL = (pl + rL) >> 1; rR = (pr + rR) >> 1;
            }
            out[2u * i] = mono_sat(L + ((oL * 26214) >> 15) + rL);
            out[2u * i + 1u] = mono_sat(R + ((oR * 26214) >> 15) + rR);
        }
    }
}
#endif
