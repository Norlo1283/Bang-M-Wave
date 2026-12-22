/* SPDX-License-Identifier: GPL-3.0-only */
/* Bang Poly for the M-Vave FM-1. Based on Dinghy (zvenson/dinghy, GPL-3.0).
 *
 * The PolySynth of the browser prototype (Bang Poly): chord progressions in a scale, a rhythm, four ways to play
 * the chords, a wavetable/FM voice, delay and hall, and Bang, which rolls everything at once and stays musical.
 * The engine is firmware/src/poly.h.
 *
 *   PLAY        start / stop
 *   GLO         BANG first (K1 turned right: roll a new progression, rhythm, way of playing, sound and
 *               effects; left: back), pressed again: GLOBAL
 *   REC         record (lit): a key sets the chord: running, the chord playing now; stopped, the chord under
 *               the cursor, and the cursor moves on. The key's note becomes the chord's root (in the scale).
 *   SEL         back: the state before the last Bang (8 deep)
 *   HOME ARP SEQ EDIT ENV LFO FX GLO   the pages; pressed again: the page's next part
 *   K1..K4      the four values on the screen
 *   SELECT      AKKORDE / RHYTHMUS: the cursor; elsewhere: Cutoff
 *   ALGORITHM   AKKORDE: the chord under the cursor; RHYTHMUS: the step under the cursor; elsewhere: Position
 *   PRESETS     the presets (6 factory, 8 of your own): turning loads
 *   SAVE        save into the preset shown (a factory one: into the first free slot of your own)
 *   keys        play the voices; OCT- OCT+ their octave. The keys glow where the current chord's notes are.
 *   MASTER      the volume (platform.c)
 *
 * Integers only: the chip has no FPU. The screen shows CPU: the share of the audio interrupt in use. */
#define APP_NAME "BANG POLY"
#include "platform.c"
#include "poly.h"

#if defined(DINGHY_HOST) || defined(DINGHY_WEB)  /* (no tick counter there: the meter shows 0) */
static uint32_t fm1_ticks(void) { return 0; }
#endif

/* ---- the state the UI edits (a preset) */
typedef struct {
    uint32_t magic;
    poly_par_t par;
    uint8_t root, scale, bpm, nprog, prog[8], tlen, trig[16];
    char name[14];
} preset_t;
#define PRESET_MAGIC 0x59505042u                /* "BPPY" */
#define NUSER 8u
#define NHIST 8u

static preset_t cur;                            /* what plays */
static preset_t hist[NHIST];                    /* before the last Bangs */
static uint32_t nhist, hist_w;
static uint8_t user_ok[NUSER];
static int32_t psel;                            /* the preset shown: 0..5 factory, 6..13 your own */
static uint32_t mutation = 819, bang_scale;     /* Bang: how much (Q10), the scale too */
static uint32_t bang_flash, msg_until, rec_on;
static char msg[32];

/* ---- scales and chords (the prototype's) */
typedef struct { const char *name; uint8_t n, iv[8]; } scale_t;
static const scale_t SCALES[12] = {
    {"Moll", 7, {0, 2, 3, 5, 7, 8, 10}}, {"Dur", 7, {0, 2, 4, 5, 7, 9, 11}}, {"Dorisch", 7, {0, 2, 3, 5, 7, 9, 10}},
    {"Phrygisch", 7, {0, 1, 3, 5, 7, 8, 10}}, {"Lydisch", 7, {0, 2, 4, 6, 7, 9, 11}}, {"Mixolyd.", 7, {0, 2, 4, 5, 7, 9, 10}},
    {"Lokrisch", 7, {0, 1, 3, 5, 6, 8, 10}}, {"Harm.Moll", 7, {0, 2, 3, 5, 7, 8, 11}}, {"Oktaton.", 8, {0, 2, 3, 5, 6, 8, 9, 11}},
    {"Pent.Moll", 5, {0, 3, 5, 7, 10}}, {"Pent.Dur", 5, {0, 2, 4, 7, 9}}, {"Hirajoshi", 5, {0, 2, 3, 7, 8}}};
static const char *const NOTE_N[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "B", "H"};
static const uint16_t STEPW[12] = {154, 154, 461, 717, 717, 1024, 205, 1024, 717, 819, 461, 154};   /* root movement */

static int32_t imod(int32_t a, int32_t n) { a %= n; return a < 0 ? a + n : a; }
static int32_t pit(int32_t d)                   /* a scale degree -> semitones above the root */
{
    const scale_t *s = &SCALES[cur.scale % 12u];
    int32_t n = s->n, o = d >= 0 ? d / n : -((-d + n - 1) / n);
    return 12 * o + s->iv[imod(d, n)];
}
static uint32_t chord_rel(int32_t deg, uint32_t type, int32_t *r)
{
    static const int8_t ST[4][5] = {{0, 2, 4}, {0, 2, 4, 6}, {0, 2, 4, 6, 8}, {0, 3, 4}};
    static const uint8_t NS[4] = {3, 4, 5, 3};
    uint32_t i, n = NS[type & 3u];
    for (i = 0; i < n; i++) r[i] = pit(deg + ST[type & 3u][i]);
    return n;
}
static int s_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static char *put(char *p, const char *a) { while (*a) *p++ = *a++; *p = 0; return p; }
static char *num(char *p, int32_t v) { char t[12]; int i = 0; if (v < 0) { *p++ = '-'; v = -v; } do t[i++] = (char)('0' + v % 10); while (v /= 10); while (i) *p++ = t[--i]; *p = 0; return p; }

static void chord_name(int32_t deg, uint32_t type, char *out)
{
    int32_t r[5] = {0}, iv[5], k;
    uint32_t n = chord_rel(deg, type, r), i;
    char q[10] = "", *p;
    int has[12] = {0};
    for (i = 0; i < n; i++) { iv[i] = imod(r[i] - r[0], 12); has[iv[i]] = 1; }
    if (type == 3u) put(q, "sus4");
    else {
        const char *third = has[3] ? "m" : has[4] ? "" : has[2] ? "sus2" : "";
        int dim = has[6] && !has[7], aug = has[8] && !has[7] && has[4];
        p = put(q, dim ? (third[0] == 'm' ? "dim" : "b5") : aug ? "+" : third);
        if (type >= 1u) {
            if (has[11]) p = put(p, q[0] ? "(maj7)" : "maj7");
            else if (has[10]) { if (dim) p = put(q, "m7b5"); else p = put(p, "7"); }
            else if (has[9] && dim) p = put(q, "dim7");
        }
        if (q[0] == 's' && q[4] == '7') put(q, "7sus2");   /* (not "sus27") */
        if (type == 2u) {                       /* the 9th: "7" -> "9", else add9 */
            char *s7 = 0, *t;
            for (t = q; *t; t++) if (*t == '7') s7 = t;
            if (s7) *s7 = '9'; else put(p, "add9");
        }
    }
    k = imod((int32_t)cur.root + r[0], 12);
    p = put(out, NOTE_N[k]);
    put(p, q);
}

static void sort8(int32_t *a, uint32_t n) { uint32_t i, j; for (i = 1; i < n; i++) { int32_t x = a[i]; for (j = i; j && a[j - 1u] > x; j--) a[j] = a[j - 1u]; a[j] = x; } }
static int32_t iabs(int32_t v) { return v < 0 ? -v : v; }

/* every chord of the progression as MIDI notes, each close to the one before it, into the song */
static void voice_all(poly_song_t *s)
{
    int32_t base = 48 + cur.root + 12 * ((int32_t)cur.par.d[D_OCTAVE] - 2), prev[PCH_NOTES], np = 0, pass;
    uint32_t c, type = cur.par.d[D_TYPE];
    for (pass = 0; pass < 2; pass++) {
        for (c = 0; c < cur.nprog; c++) {
            int32_t r[5], best[PCH_NOTES], bs = 0x7FFFFFFF, nb = 0, inv, sh, i, cc[PCH_NOTES];
            uint32_t n = chord_rel(cur.prog[c], type, r);
            for (inv = 0; inv < (int32_t)n; inv++)
                for (sh = -12; sh <= 12; sh += 12) {
                    int32_t sc = 0;
                    for (i = 0; i < (int32_t)n; i++) cc[i] = r[i] + (i < inv ? 12 : 0) + sh + base;
                    sort8(cc, n);
                    if (np) {
                        for (i = 0; i < (int32_t)n; i++) {
                            int32_t m = 999, j;
                            for (j = 0; j < np; j++) if (iabs(prev[j] - cc[i]) < m) m = iabs(prev[j] - cc[i]);
                            sc += m;
                        }
                    } else sc = iabs(cc[0] + cc[n - 1u] - 2 * (base + 7));
                    if (cc[0] >= 40 && cc[n - 1u] <= 88 && sc < bs) { bs = sc; for (i = 0; i < (int32_t)n; i++) best[i] = cc[i]; nb = (int32_t)n; }
                }
            if (!nb) { for (i = 0; i < (int32_t)n; i++) best[i] = r[i] + base; nb = (int32_t)n; }
            if (cur.par.d[D_VOICING] == 1u && nb >= 3) { best[nb - 2] -= 12; sort8(best, (uint32_t)nb); }
            else if (cur.par.d[D_VOICING] == 2u && nb >= 3) { best[0] -= 12; best[nb - 1] += 12; sort8(best, (uint32_t)nb); }
            for (i = 0; i < nb; i++) prev[i] = best[i];
            np = nb;
            if (cur.par.d[D_BASS]) {
                int32_t bn = base + r[0] - 12 - (r[0] >= 12 ? 12 : 0);
                if (bn < best[0] - 2) { for (i = nb; i > 0; i--) best[i] = best[i - 1]; best[0] = bn; nb++; }
            }
            if (pass) {
                for (i = 0; i < nb && i < (int32_t)PCH_NOTES; i++) s->ch[c][i] = (uint8_t)(best[i] < 0 ? 0 : best[i] > 127 ? 127 : best[i]);
                s->chn[c] = (uint8_t)(nb > (int32_t)PCH_NOTES ? (int32_t)PCH_NOTES : nb);
            }
        }
    }
    s->nch = cur.nprog;
}

/* the song for the ISR: into the other copy, then flip */
static void sync_song(void)
{
    poly_song_t *s = &ps[(ps_cur & 1u) ^ 1u];
    uint32_t i, k;
    voice_all(s);
    for (i = 0; i < 16u; i++) s->trig[i] = cur.trig[i];
    s->tlen = cur.tlen;
    s->bpm = cur.bpm;
    k = 48u + cur.root;
    s->res[0] = (uint8_t)k; s->res[1] = (uint8_t)(k + 7u); s->res[2] = (uint8_t)(k + 12u + (uint32_t)pit(2) % 12u);
    ps_cur ^= 1u;
}
static void sync_par(void)                      /* 16-bit stores: the ISR sees each value whole */
{
    uint32_t i;
    for (i = 0; i < NP; i++) pp.p[i] = cur.par.p[i];
    for (i = 0; i < ND; i++) pp.d[i] = cur.par.d[i];
}

/* ---- Bang (the prototype's rolls; m = how much, Q10) */
static int32_t ri(int32_t a, int32_t b) { return a + (int32_t)(rnd() % (uint32_t)(b - a + 1)); }
static uint32_t wpick(const uint16_t *w, uint32_t n)
{
    uint32_t t = 0, i, r;
    for (i = 0; i < n; i++) t += w[i];
    if (!t) return 0;
    r = rnd() % t;
    for (i = 0; i < n; i++) { if (r < w[i]) return i; r -= w[i]; }
    return n - 1u;
}
static int32_t next_deg(int32_t from)
{
    const scale_t *s = &SCALES[cur.scale % 12u];
    uint16_t w[8];
    int32_t n = s->n, d, f;
    if (from < 0) return rnd_q10() < 717 ? 0 : ri(0, n - 1);
    f = imod(from, n);
    for (d = 0; d < n; d++) {
        int32_t st = imod(s->iv[d] - s->iv[f], 12), r[5];
        uint32_t ww = STEPW[st];
        if (d == f) ww = 102;
        chord_rel(d, 0, r);
        if (r[2] - r[0] != 7 && n == 7) ww = ww * 358 >> 10;
        if (d == 0) ww = ww * 1331 >> 10;
        w[d] = (uint16_t)ww;
    }
    return (int32_t)wpick(w, (uint32_t)n);
}
static void gen_prog(uint8_t *out, uint32_t len)
{
    uint32_t i;
    out[0] = (uint8_t)next_deg(-1);
    for (i = 1; i < len; i++) out[i] = (uint8_t)next_deg(out[i - 1u]);
    if (len > 2u && rnd_q10() < 614) {          /* the last chord leads home */
        const scale_t *s = &SCALES[cur.scale % 12u];
        uint16_t w[8];
        int32_t d;
        for (d = 0; d < s->n; d++) w[d] = (uint16_t)(STEPW[imod(s->iv[0] - s->iv[d], 12)] * (d == out[len - 2u] ? 102u : 1024u) >> 10);
        out[len - 1u] = (uint8_t)wpick(w, s->n);
    }
}
static void gen_trig(uint8_t *t, uint32_t mode)
{
    uint8_t idx[16];
    uint16_t ws[16];
    uint32_t i, n = 16, dense = mode >= 2u, left = dense ? (uint32_t)ri(8, 14) : (uint32_t)ri(1, 5);
    for (i = 0; i < 16u; i++) { t[i] = 0; idx[i] = (uint8_t)i; ws[i] = i % 8u == 0u ? 1434 : i % 4u == 0u ? 1024 : i % 2u == 0u ? 512 : 307; }
    if (rnd_q10() < 870) { t[0] = (uint8_t)ri(80, 100); left--; for (i = 1; i < 16u; i++) { idx[i - 1u] = idx[i]; ws[i - 1u] = ws[i]; } n--; }
    while (left && n) {
        uint32_t j = wpick(ws, n);
        t[idx[j]] = (uint8_t)(ri(dense ? 3 : 5, 10) * 10);
        for (i = j + 1u; i < n; i++) { idx[i - 1u] = idx[i]; ws[i - 1u] = ws[i]; }
        n--; left--;
    }
}
/* where Bang may roll each value: min, max (Q10), the chance of 0 (Q10); 1 = an effect */
static const uint16_t BR[NP][4] = {
    {0, 1023, 0, 0}, {205, 921, 307, 0}, {51, 512, 0, 0}, {51, 512, 563, 0}, {0, 1023, 0, 0}, {307, 767, 0, 0},
    {0, 614, 0, 0}, {0, 614, 614, 0}, {0, 716, 614, 0}, {0, 512, 0, 0}, {0, 614, 0, 0}, {153, 716, 0, 0},
    {0, 512, 409, 0}, {153, 716, 0, 0}, {102, 818, 0, 0}, {153, 665, 0, 0}, {0xFFFF, 0, 0, 0}, {0, 614, 0, 0},
    {256, 870, 0, 0}, {153, 716, 0, 0}, {665, 1023, 0, 0}, {614, 1023, 0, 0}, {307, 1023, 0, 0}, {51, 614, 0, 0},
    {0, 614, 307, 0}, {0, 614, 409, 0}, {0, 205, 716, 0}, {0, 512, 0, 0}, {0, 512, 409, 0},
    {51, 409, 307, 1}, {102, 665, 0, 1}, {205, 818, 0, 1}, {0, 614, 0, 1}, {102, 512, 0, 1}, {307, 921, 0, 1},
    {205, 716, 0, 1}, {205, 614, 767, 1}, {51, 716, 0, 1}, {102, 614, 0, 1}};
static void roll(uint32_t k, int32_t m)
{
    int32_t tg, v = cur.par.p[k];
    if (BR[k][0] == 0xFFFFu) return;
    tg = (BR[k][2] && rnd_q10() < BR[k][2]) ? 0 : BR[k][0] + (int32_t)(rnd() % (uint32_t)(BR[k][1] - BR[k][0] + 1u));
    v += ((tg - v) * m) >> 10;
    cur.par.p[k] = (uint16_t)(v < 0 ? 0 : v > 1023 ? 1023 : v);
}
static void hist_push(void) { hist[hist_w % NHIST] = cur; hist_w++; if (nhist < NHIST) nhist++; }
static void bang(void)
{
    int32_t m = (int32_t)mutation;
    uint8_t *D = cur.par.d;
    uint32_t i, k;
    hist_push();
    if (bang_scale && rnd_q10() < m) {
        static const uint8_t POOL[5] = {0, 2, 1, 4, 9};   /* Moll Dorisch Dur Lydisch Pent.Moll */
        cur.scale = POOL[rnd() % 5u];
        for (i = 0; i < cur.nprog; i++) cur.prog[i] = (uint8_t)imod(cur.prog[i], SCALES[cur.scale].n);
    }
    {   /* the progression */
        static const uint8_t LENS[8] = {2, 3, 4, 4, 4, 4, 6, 8};
        static const uint16_t WT[4] = {410, 358, 154, 102}, WV[3] = {512, 307, 205}, WC[4] = {154, 461, 307, 102};
        uint8_t g[8];
        if (rnd_q10() < (m * 614 >> 10)) cur.nprog = LENS[rnd() % 8u];
        gen_prog(g, cur.nprog);
        for (i = 0; i < cur.nprog; i++) if (rnd_q10() < m) cur.prog[i] = g[i];
        for (i = 0; i < cur.nprog; i++) cur.prog[i] = (uint8_t)imod(cur.prog[i], SCALES[cur.scale].n);
        if (rnd_q10() < m) D[D_TYPE] = (uint8_t)wpick(WT, 4);
        if (rnd_q10() < m) D[D_VOICING] = (uint8_t)wpick(WV, 3);
        if (rnd_q10() < m) D[D_CHRATE] = (uint8_t)wpick(WC, 4);
        if (rnd_q10() < m / 2) D[D_BASS] = (uint8_t)(rnd() & 1u);
    }
    {   /* the way of playing */
        static const uint16_t WM[4] = {307, 205, 307, 205};
        if (rnd_q10() < m) D[D_MODE] = (uint8_t)wpick(WM, 4);
        if (rnd_q10() < m) D[D_ARPPAT] = (uint8_t)ri(0, 3);
        if (rnd_q10() < m) D[D_ARPOCT] = (uint8_t)ri(1, 2);
        if (rnd_q10() < m) D[D_STRUMDIR] = (uint8_t)ri(0, 2);
        roll(P_GATE, m); roll(P_STRUM, m); roll(P_NOTECH, m); roll(P_CHORDCH, m);
    }
    {   /* the rhythm */
        static const uint8_t TL[4] = {12, 16, 16, 16};
        static const uint16_t WD[3] = {154, 614, 256}, WS[4] = {0, 512, 410, 102};
        uint8_t g[16];
        if (rnd_q10() < (m * 410 >> 10)) cur.tlen = TL[rnd() % 4u];
        gen_trig(g, D[D_MODE]);
        for (i = 0; i < 16u; i++) if (rnd_q10() < m) cur.trig[i] = g[i];
        if (rnd_q10() < m / 2) D[D_TRATE] = (uint8_t)(D[D_MODE] >= 2u ? wpick(WD, 3) : wpick(WS, 4));
    }
    {   /* the sound */
        static const uint8_t FR[7] = {1, 1, 2, 2, 3, 4, 0};
        uint16_t *p = cur.par.p;
        for (k = 0; k < NP; k++)
            if (!BR[k][3] && k != P_GATE && k != P_STRUM && k != P_NOTECH && k != P_CHORDCH) roll(k, m);
        if (rnd_q10() < m) D[D_FMRATIO] = FR[rnd() % 7u];
        if (rnd_q10() < m) D[D_LFOSHAPE] = (uint8_t)ri(0, 5);
        if (rnd_q10() < m) D[D_LFORATE] = (uint8_t)ri(3, 8);
        if (p[P_RESO] > 512 && p[P_DRIVE] > 358) p[P_DRIVE] = 358;
        if (D[D_MODE] == 0u && p[P_ATT] > 409 && p[P_GATE] < 614) p[P_GATE] = 614;
        if (p[P_FY] > 614 && p[P_RESO] > 512) p[P_RESO] = 512;
    }
    for (k = 0; k < NP; k++) if (BR[k][3]) roll(k, m);    /* the effects */
    if (rnd_q10() < m / 2) D[D_DLYTIME] = (uint8_t)ri(1, 5);
    put(cur.name, "Bang");
    bang_flash = fm1_ms + 250u;
    sync_par();
    sync_song();
}
static void undo(void)
{
    uint8_t bpm = cur.bpm;
    if (!nhist) return;
    hist_w--; nhist--;
    cur = hist[hist_w % NHIST];
    cur.bpm = bpm;
    sync_par();
    sync_song();
}

/* ---- presets */
static void preset_factory(uint32_t i)
{
    const pt_song_t *f = &PT_FS[i];
    uint32_t k;
    uint8_t bpm = cur.bpm ? cur.bpm : 100;
    for (k = 0; k < NP; k++) cur.par.p[k] = PT_FP[i][k];
    for (k = 0; k < ND; k++) cur.par.d[k] = PT_FD[i][k];
    cur.root = f->root; cur.scale = f->scale; cur.nprog = f->nprog; cur.tlen = f->tlen;
    for (k = 0; k < 8u; k++) cur.prog[k] = f->prog[k];
    for (k = 0; k < 16u; k++) cur.trig[k] = f->trig[k];
    cur.bpm = bpm;
    put(cur.name, PT_FNAME[i]);
    cur.magic = PRESET_MAGIC;
}
static int preset_load(int32_t i)
{
    if (i < PT_NFACT) preset_factory((uint32_t)i);
    else {
        preset_t t;
        uint8_t bpm = cur.bpm;
        if (blob_load((uint32_t)(i - PT_NFACT), &t, sizeof t) || t.magic != PRESET_MAGIC) return -1;
        cur = t;
        cur.bpm = bpm;
    }
    sync_par();
    sync_song();
    return 0;
}
static void say(const char *a, const char *b)
{
    char *p = put(msg, a);
    if (b) put(p, b);
    msg_until = fm1_ms + 1800u;
}
static void preset_save(void)
{
    int32_t slot = psel - PT_NFACT;
    uint32_t i;
    char nm[4] = {'U', 0, 0, 0};
    if (slot < 0) { slot = 0; for (i = 0; i < NUSER; i++) if (!user_ok[i]) { slot = (int32_t)i; break; } }
    nm[1] = (char)('1' + slot);
    if (s_eq(cur.name, "Bang")) put(cur.name, "Mein Wurf");
    cur.magic = PRESET_MAGIC;
    if (blob_save((uint32_t)slot, &cur, sizeof cur) == 0) { user_ok[slot] = 1; psel = PT_NFACT + slot; say("Gespeichert in ", nm); }
    else say("Speichern ging nicht", 0);
}

/* ---- the pages */
enum { S_BPM = 128, S_ROOT, S_SCALE, S_PLEN, S_TLEN, S_MUT, S_BSCALE, S_LFORATE, S_BANG, S_NONE };
#define DK(x) (64 + (x))
typedef struct { const char *title; uint8_t k[4]; const char *lab[4]; } sub_t;
typedef struct { const char *name; uint8_t btn, nsub; sub_t sub[4]; } page_t;
enum { PG_HOME, PG_ARP, PG_SEQ, PG_EDIT, PG_ENV, PG_LFO, PG_FX, PG_GLO, NPAGE };
static const page_t PAGES[NPAGE] = {
    {"AKKORDE", BTN_HOME, 2, {{"AKKORDE", {DK(D_TYPE), DK(D_VOICING), DK(D_CHRATE), P_CHORDCH}, {"Typ", "Lage", "Wechsel", "Chance"}},
                              {"AKKORDE 2", {S_PLEN, DK(D_BASS), DK(D_OCTAVE), S_SCALE}, {"Anzahl", "Bass", "Oktave", "Skala"}}}},
    {"SPIELART", BTN_ARP, 2, {{"SPIELART", {DK(D_MODE), P_GATE, P_NOTECH, P_STRUM}, {"Modus", "Gate", "Chance", "Strum"}},
                              {"SPIELART 2", {DK(D_STRUMDIR), DK(D_ARPPAT), DK(D_ARPOCT), DK(D_VOICES)}, {"Richtg", "Arp", "Okt", "Stimmen"}}}},
    {"RHYTHMUS", BTN_SEQ, 1, {{"RHYTHMUS", {S_TLEN, DK(D_TRATE), P_NOTECH, P_GATE}, {"Laenge", "Rate", "Chance", "Gate"}}}},
    {"KLANG", BTN_EDIT, 4, {{"OSZILLATOR", {P_WTPOS, P_OSC2, P_DETUNE, P_DRIVE}, {"Pos", "Osc 2", "Detune", "Drive"}},
                            {"FM", {P_FMAMT, P_FMWT, DK(D_FMRATIO), P_LEVEL}, {"FM", "FM Pos", "Ratio", "Pegel"}},
                            {"FILTER", {P_CUTOFF, P_RESO, P_FX, P_FY}, {"Cutoff", "Reso", "LP/HP", "BP/Ntc"}},
                            {"FILTER-ENV", {P_FENV, P_FENVDEC, P_WIDTH, S_NONE}, {"Env", "Decay", "Breite", ""}}}},
    {"HUELLKURVE", BTN_ENV, 1, {{"HUELLKURVE", {P_ATT, P_DEC, P_SUS, P_REL}, {"Attack", "Decay", "Sustain", "Release"}}}},
    {"LFO", BTN_LFO, 3, {{"LFO", {S_LFORATE, DK(D_LFOSHAPE), P_LFOCUT, P_LFOPOS}, {"Rate", "Form", ">Cutoff", ">Pos"}},
                         {"LFO 2", {P_LFOVIB, P_LFOCH, DK(D_LFOFREE), S_NONE}, {">Vibr.", "Chance", "Takt", ""}},
                         {"ZUFALL/NOTE", {P_RNDCUT, P_RNDPOS, S_NONE, S_NONE}, {"Cutoff", "Pos", "", ""}}}},
    {"EFFEKTE", BTN_FX, 4, {{"DELAY", {P_DSEND, P_DFB, DK(D_DLYTIME), P_DTONE}, {"Send", "Feedbk", "Zeit", "Ton"}},
                            {"DELAY 2", {P_DMOD, DK(D_DLYMODE), DK(D_DLYPING), S_NONE}, {"Mod", "Modus", "Ping", ""}},
                            {"HALL", {P_RSEND, P_RSIZE, P_RDAMP, P_RRESO}, {"Send", "Groesse", "Daempf", "Pl/Res"}},
                            {"HALL 2", {P_RMOD, P_RFB, DK(D_REVMODE), S_NONE}, {"Mod", "Eigenr", "Modus", ""}}}},
    {"BANG", BTN_GLO, 2, {{"BANG", {S_BANG, S_MUT, S_BSCALE, S_NONE}, {"Wurf", "Mutat.", "Skala", ""}},
                          {"GLOBAL", {S_BPM, S_ROOT, S_SCALE, DK(D_VOICES)}, {"Tempo", "Grundt", "Skala", "Stimmen"}}}},
};
static const uint8_t DMIN[ND] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t DMAX[ND] = {3, 3, 5, 3, 2, 1, 4, 3, 3, 2, 6, 5, 1, 8, 5, 5, 1, 1, 1};
static const char *const N_MODE[4] = {"Block", "Strum", "Arp", "Zufall"};
static const char *const N_CHR[4] = {"1/2 T", "1 T", "2 T", "4 T"};
static const char *const N_TR[6] = {"1/32", "1/16", "1/8", "1/4", "1/2", "1 T"};
static const char *const N_TYPE[4] = {"3-Kl.", "7", "9", "Sus"};
static const char *const N_VOIC[3] = {"Eng", "Offen", "Weit"};
static const char *const N_ARP[4] = {"Auf", "Ab", "AufAb", "Zufall"};
static const char *const N_SDIR[3] = {"Auf", "Ab", "Wechs."};
static const char *const N_RAT[6] = {"x1/2", "x1", "x2", "x3", "x4", "x5"};
static const char *const N_LRATE[9] = {"1/16", "1/8", "1/4", "1/2", "1 T", "2 T", "4 T", "8 T", "16 T"};
static const char *const N_LSH[6] = {"Sinus", "Dreieck", "Saege", "Rechtk", "Zufall", "Zuf.w."};
static const char *const N_DLY[6] = {"1/16", "1/8", "3/16", "1/4", "3/8", "1/2"};
static const char *const N_WT[5] = {"Sin", "Dre", "Rec", "Sae", "Sin"};
static int32_t page = PG_HOME, sub, cursor;

static char *fmt_ms(char *p, uint32_t ms) { if (ms < 1000u) { p = num(p, (int32_t)ms); return put(p, "ms"); } p = num(p, (int32_t)(ms / 1000u)); *p++ = '.'; *p++ = (char)('0' + ms / 100u % 10u); if (ms < 10000u) *p++ = (char)('0' + ms / 10u % 10u); *p = 0; return put(p, "s"); }
static char *fmt_hz(char *p, uint32_t hz) { if (hz < 1000u) { p = num(p, (int32_t)hz); return put(p, "Hz"); } p = num(p, (int32_t)(hz / 1000u)); *p++ = '.'; *p++ = (char)('0' + hz / 100u % 10u); *p = 0; return put(p, "k"); }
static char *fmt_pct(char *p, uint32_t v) { p = num(p, (int32_t)((v * 100u + 511u) / 1023u)); return put(p, "%"); }
static uint32_t t129(const uint16_t *t, uint32_t v) { uint32_t i = v >> 3, f = v & 7u; if (i >= 128u) return t[128]; return t[i] + (uint32_t)(((int32_t)t[i + 1u] - (int32_t)t[i]) * (int32_t)f / 8); }

/* the value of a slot as text, and as 0..1023 for the bar */
static uint32_t slot_val(uint32_t k, char *s)
{
    char *p = s;
    s[0] = 0;
    if (k == S_NONE) return 0;
    if (k == S_LFORATE) k = cur.par.d[D_LFOFREE] ? P_LFOHZ : DK(D_LFORATE);
    if (k < NP) {
        uint32_t v = cur.par.p[k];
        switch (k) {
        case P_WTPOS: case P_FMWT: { uint32_t w = v * 4u, a = w >> 10, f = w & 1023u; if (a > 3u) { a = 3; f = 1023; }
            if (f < 82u) put(p, N_WT[a]); else if (f > 941u) put(p, N_WT[a + 1u]); else { p = put(p, N_WT[a]); p = put(p, ">"); put(p, N_WT[a + 1u]); } break; }
        case P_DETUNE: p = num(p, (int32_t)(v * 40u / 1023u)); put(p, "ct"); break;
        case P_CUTOFF: fmt_hz(p, t129(PT_CUTHZ, v)); break;
        case P_ATT: fmt_ms(p, t129(PT_ATTMS, v)); break;
        case P_DEC: fmt_ms(p, t129(PT_DECMS, v)); break;
        case P_REL: fmt_ms(p, t129(PT_RELMS, v)); break;
        case P_FENVDEC: fmt_ms(p, t129(PT_FDECMS, v)); break;
        case P_STRUM: fmt_ms(p, t129(PT_STRMS, v)); break;
        case P_DTONE: fmt_hz(p, t129(PT_DTONEHZ, v)); break;
        case P_GATE: { uint32_t g = lerp129(PT_GATE, v) * 100u / 256u; p = put(p, "x"); p = num(p, (int32_t)(g / 100u)); *p++ = '.'; *p++ = (char)('0' + g / 10u % 10u); *p++ = (char)('0' + g % 10u); *p = 0; break; }
        case P_LFOHZ: { uint32_t mhz = lerp129(PT_LMHZ, v); if (mhz < 1000u) { fmt_ms(p, 1000000u / (mhz ? mhz : 1u)); } else { p = num(p, (int32_t)(mhz / 1000u)); *p++ = '.'; *p++ = (char)('0' + mhz / 100u % 10u); *p = 0; put(p, "Hz"); } break; }
        case P_LFOVIB: p = num(p, (int32_t)(v * 50u / 1023u)); put(p, "ct"); break;
        case P_RRESO: if (v < 20u) put(p, "Plate"); else if (v > 1003u) put(p, "Reso"); else { p = num(p, (int32_t)((1023u - v) * 100u / 1023u)); p = put(p, "/"); num(p, (int32_t)(v * 100u / 1023u)); } break;
        default: fmt_pct(p, v);
        }
        return v;
    }
    if (k >= 64u && k < 64u + ND) {
        uint32_t i = k - 64u, v = cur.par.d[i], r = DMAX[i] - DMIN[i];
        switch (i) {
        case D_MODE: put(p, N_MODE[v & 3u]); break;
        case D_CHRATE: put(p, N_CHR[v & 3u]); break;
        case D_TRATE: put(p, N_TR[v % 6u]); break;
        case D_TYPE: put(p, N_TYPE[v & 3u]); break;
        case D_VOICING: put(p, N_VOIC[v % 3u]); break;
        case D_BASS: case D_DLYPING: put(p, v ? "an" : "aus"); break;
        case D_OCTAVE: { int32_t o = (int32_t)v - 2; if (o > 0) *p++ = '+'; num(p, o); break; }
        case D_ARPPAT: put(p, N_ARP[v & 3u]); break;
        case D_STRUMDIR: put(p, N_SDIR[v % 3u]); break;
        case D_FMRATIO: put(p, N_RAT[v % 6u]); break;
        case D_LFOFREE: put(p, v ? "Frei" : "Sync"); break;
        case D_LFORATE: put(p, N_LRATE[v % 9u]); break;
        case D_LFOSHAPE: put(p, N_LSH[v % 6u]); break;
        case D_DLYTIME: put(p, N_DLY[v % 6u]); break;
        case D_DLYMODE: case D_REVMODE: put(p, v ? "Wild" : "Normal"); break;
        default: num(p, (int32_t)v);
        }
        return r ? (v - DMIN[i]) * 1023u / r : 0;
    }
    switch (k) {
    case S_BPM: num(p, cur.bpm); return ((uint32_t)cur.bpm - 40u) * 1023u / 180u;
    case S_ROOT: put(p, NOTE_N[cur.root % 12u]); return cur.root * 1023u / 11u;
    case S_SCALE: put(p, SCALES[cur.scale % 12u].name); return cur.scale * 1023u / 11u;
    case S_PLEN: num(p, cur.nprog); return ((uint32_t)cur.nprog - 1u) * 1023u / 7u;
    case S_TLEN: num(p, cur.tlen); return ((uint32_t)cur.tlen - 1u) * 1023u / 15u;
    case S_MUT: fmt_pct(p, mutation); return mutation;
    case S_BSCALE: put(p, bang_scale ? "an" : "aus"); return bang_scale ? 1023u : 0u;
    case S_BANG: put(p, "<  >"); return 0;
    }
    return 0;
}

static void knob(uint16_t *v, int32_t e)        /* a detent = 1.2 %; faster turns go faster */
{
    int32_t x = (int32_t)*v + e * (e > 2 || e < -2 ? 36 : 12);
    *v = (uint16_t)(x < 0 ? 0 : x > 1023 ? 1023 : x);
}
static int32_t clampi(int32_t v, int32_t a, int32_t b) { return v < a ? a : v > b ? b : v; }

/* sync -> free: the free rate that matches the synced one (the closest point of PT_LHZ) */
static void lfo_to_free(void)
{
    uint32_t tl = 84672000u / cur.bpm, want = udiv64_32(1ull << 44, LFO_STEPS[cur.par.d[D_LFORATE] % 9u] * tl), lo = 0, hi = 1023;
    while (lo < hi) { uint32_t mid = (lo + hi) >> 1; if (lerp129(PT_LHZ, mid) < want) lo = mid + 1u; else hi = mid; }
    cur.par.p[P_LFOHZ] = (uint16_t)lo;
}

static uint32_t song_dirty, par_dirty;
static void turn(uint32_t k, int32_t e)
{
    if (k == S_NONE || !e) return;
    if (k == S_LFORATE) k = cur.par.d[D_LFOFREE] ? P_LFOHZ : DK(D_LFORATE);
    if (k < NP) { knob(&cur.par.p[k], e); par_dirty = 1; return; }
    if (k >= 64u && k < 64u + ND) {
        uint32_t i = k - 64u;
        int32_t v = clampi((int32_t)cur.par.d[i] + e, DMIN[i], DMAX[i]);
        if (i == D_LFOFREE && v && !cur.par.d[i]) lfo_to_free();
        cur.par.d[i] = (uint8_t)v;
        par_dirty = 1;
        if (i == D_TYPE || i == D_VOICING || i == D_BASS || i == D_OCTAVE) song_dirty = 1;
        return;
    }
    switch (k) {
    case S_BPM: cur.bpm = (uint8_t)clampi(cur.bpm + e * (e > 2 || e < -2 ? 5 : 1), 40, 220); break;
    case S_ROOT: cur.root = (uint8_t)imod(cur.root + (e > 0 ? 1 : -1), 12); break;
    case S_SCALE: { uint32_t i; cur.scale = (uint8_t)imod(cur.scale + (e > 0 ? 1 : -1), 12); for (i = 0; i < cur.nprog; i++) cur.prog[i] = (uint8_t)imod(cur.prog[i], SCALES[cur.scale].n); break; }
    case S_PLEN: {
        int32_t n = clampi(cur.nprog + (e > 0 ? 1 : -1), 1, 8);
        while ((int32_t)cur.nprog < n) { cur.prog[cur.nprog] = (uint8_t)next_deg(cur.prog[cur.nprog - 1u]); cur.nprog++; }
        cur.nprog = (uint8_t)n; if (cursor >= n) cursor = n - 1;
        break;
    }
    case S_TLEN: cur.tlen = (uint8_t)clampi(cur.tlen + (e > 0 ? 1 : -1), 1, 16); break;
    case S_MUT: mutation = (uint32_t)clampi((int32_t)mutation + e * 51, 0, 1023); return;
    case S_BSCALE: bang_scale = e > 0; return;
    case S_BANG: {                              /* right: Bang, left: back; one per turn (300 ms) */
        static uint32_t t_last;
        if (fm1_ms - t_last < 300u) { t_last = fm1_ms; return; }
        t_last = fm1_ms;
        if (e > 0) bang(); else if (nhist) { undo(); say("Zurueck", 0); } else say("Nichts zum Zurueckholen", 0);
        return;
    }
    }
    song_dirty = 1;
}

/* ---- the screen */
#define C_ACC RGB(64, 200, 178)                 /* the prototype's teal */
#define C_ACCD RGB(22, 72, 64)
#define C_GREY RGB(120, 124, 130)
#define C_DGREY RGB(46, 48, 54)
#define C_RED RGB(232, 85, 91)
static volatile uint32_t cpu_avg, cpu_peak;

static void draw_header(int32_t playing, uint32_t flash)
{
    const page_t *pg = &PAGES[page];
    char s[24], *p;
    cv_begin(240, 18, flash ? C_ACCD : C_BLACK);
    p = put(s, pg->sub[sub].title);
    if (pg->nsub > 1u) { p = put(p, " "); p = num(p, sub + 1); p = put(p, "/"); num(p, pg->nsub); }
    cv_text(4, 1, &FONT_S, s, C_WHITE);
    p = num(s, cur.bpm); put(p, playing ? " >" : " .");
    cv_text(236 - text_w(&FONT_S, s), 1, &FONT_S, s, playing ? C_ACC : C_GREY);
    cv_blit(0, 0);
}
static void draw_chords(int32_t ci)
{
    uint32_t i;
    cv_begin(240, 50, C_BLACK);
    for (i = 0; i < 8u; i++) {
        int32_t x = (int32_t)(i % 4u) * 60, y = (int32_t)(i / 4u) * 25;
        char nm[12];
        if (i >= cur.nprog) { cv_rect(x + 2, y + 2, 56, 21, C_BLACK); cv_line(x + 24, y + 12, x + 34, y + 12, C_DGREY); continue; }
        chord_name(cur.prog[i], cur.par.d[D_TYPE], nm);
        if ((int32_t)i == ci) cv_rect(x + 2, y + 2, 56, 21, C_ACC);
        else cv_rect(x + 2, y + 2, 56, 21, C_DGREY);
        if ((page == PG_HOME || (rec_on && !p_play)) && (int32_t)i == cursor) { cv_line(x + 2, y + 2, x + 57, y + 2, C_WHITE); cv_line(x + 2, y + 22, x + 57, y + 22, C_WHITE); cv_line(x + 2, y + 2, x + 2, y + 22, C_WHITE); cv_line(x + 57, y + 2, x + 57, y + 22, C_WHITE); }
        cv_text(x + 30 - text_w(&FONT_S, nm) / 2, y + 5, &FONT_S, nm, (int32_t)i == ci ? C_BLACK : C_WHITE);
    }
    cv_blit(0, 20);
}
/* the keyboard: C3..H5, the chord's notes dim, the sounding ones bright */
static void draw_keys(const uint8_t *chord, uint32_t nch, uint64_t snd)
{
    static const int8_t WK[7] = {0, 2, 4, 5, 7, 9, 11}, BK[5] = {1, 3, 6, 8, 10}, BX[5] = {1, 2, 4, 5, 6};
    uint64_t inch = 0;
    uint32_t o, i;
    for (i = 0; i < nch; i++) if (chord[i] >= 48u && chord[i] < 84u) inch |= 1ull << (chord[i] - 48u);
    cv_begin(240, 80, C_BLACK);
    for (o = 0; o < 3u; o++)
        for (i = 0; i < 7u; i++) {
            uint32_t n = o * 12u + (uint32_t)WK[i];
            int32_t x = 4 + (int32_t)(o * 7u + i) * 11;
            uint16_t c = snd >> n & 1u ? C_ACC : inch >> n & 1u ? RGB(150, 196, 188) : RGB(190, 190, 196);
            cv_rect(x, 4, 10, 72, c);
        }
    for (o = 0; o < 3u; o++)
        for (i = 0; i < 5u; i++) {
            uint32_t n = o * 12u + (uint32_t)BK[i];
            int32_t x = 4 + (int32_t)(o * 7u + BX[i]) * 11 - 4;
            uint16_t c = snd >> n & 1u ? C_ACC : inch >> n & 1u ? RGB(40, 110, 100) : RGB(20, 20, 24);
            cv_rect(x, 4, 7, 44, c);
        }
    cv_blit(0, 70);
}
static void draw_steps(int32_t si)
{
    uint32_t i;
    cv_begin(240, 80, C_BLACK);
    for (i = 0; i < 16u; i++) {
        int32_t x = 2 + (int32_t)i * 15, h = cur.trig[i] * 62 / 100, on = i < cur.tlen;
        cv_rect(x, 6, 13, 64, (int32_t)i == si ? RGB(40, 60, 58) : C_DGREY);
        if (h && on) cv_rect(x, 70 - h, 13, h, (int32_t)i == si ? C_WHITE : C_ACC);
        if (!on) cv_rect(x, 6, 13, 64, RGB(18, 18, 20));
        if ((int32_t)i == cursor) cv_rect(x, 73, 13, 4, C_WHITE);
        else if (i % 4u == 0u) cv_rect(x + 5, 74, 3, 2, C_GREY);
    }
    cv_blit(0, 70);
}
static void draw_knobs(void)
{
    const sub_t *sb = &PAGES[page].sub[sub];
    uint32_t i;
    cv_begin(240, 46, C_BLACK);
    for (i = 0; i < 4u; i++) {
        char s[16];
        int32_t x = (int32_t)i * 60;
        uint32_t v;
        if (sb->k[i] == S_NONE) continue;
        v = slot_val(sb->k[i], s);
        cv_text(x + 30 - text_w(&FONT_S, sb->lab[i]) / 2, 0, &FONT_S, sb->lab[i], C_GREY);
        cv_text(x + 30 - text_w(&FONT_S, s) / 2, 18, &FONT_S, s, C_WHITE);
        cv_rect(x + 6, 39, 48, 4, C_DGREY);
        cv_rect(x + 6, 39, (int32_t)(v * 48u / 1023u), 4, C_ACC);
    }
    cv_blit(0, 156);
}
static void pct1(char *s, uint32_t pm) { s = num(s, (int32_t)(pm / 10u)); *s++ = '.'; *s++ = (char)('0' + pm % 10u); *s++ = '%'; *s = 0; }
static void draw_status(void)
{
    char s[40], *p;
    cv_begin(240, 36, C_BLACK);
    cv_line(0, 0, 239, 0, C_DGREY);
    if (fm1_ms < msg_until) cv_text(4, 4, &FONT_S, msg, C_ACC);
    else if (s_eq(cur.name, "Bang")) cv_text(4, 4, &FONT_S, "Bang! SAVE behaelt", C_ACC);
    else {
        p = put(s, psel < PT_NFACT ? "F" : "U");
        p = num(p, psel < PT_NFACT ? psel + 1 : psel - PT_NFACT + 1);
        p = put(p, " ");
        put(p, psel >= PT_NFACT && !user_ok[psel - PT_NFACT] ? "(leer)" : cur.name);
        cv_text(4, 4, &FONT_S, s, C_WHITE);
    }
    put(s, page == PG_GLO && sub == 0 ? "K1 > Bang   K1 < zurueck" : page == PG_HOME ? "SELECT Cursor  ALGO Akkord" : page == PG_SEQ ? "SELECT Schritt ALGO Wert" : "SELECT Cutoff  ALGO Pos");
    cv_text(4, 20, &FONT_S, s, C_GREY);
    cv_blit(0, 204);
}
static void draw_cpu(void)                      /* (the status line's right end) */
{
    char s[16], *p = put(s, "CPU ");
    p = num(p, (int32_t)((cpu_avg + 5u) / 10u));
    put(p, "%");
    cv_begin(64, 16, C_BLACK);
    cv_text(60 - text_w(&FONT_S, s), 0, &FONT_S, s, cpu_avg > 500u ? C_RED : C_GREY);
    cv_blit(176, 208);
}

/* ---- audio */
static void app_audio(int32_t *out, uint32_t n)
{
    uint32_t t0 = fm1_ticks();
    poly_audio(out, n);
    {
        uint32_t dt = fm1_ticks() - t0, pm = dt * 1000u / (n * 544u);   /* 544 ticks a frame = 24 MHz / 44.1 kHz */
        cpu_avg += (pm - cpu_avg) / 16u;
        if (pm > cpu_peak) cpu_peak = pm;
    }
}

/* ---- the main loop */
static uint32_t prev_keys, drawn_hdr = ~0u, drawn_ch = ~0u, drawn_mid = ~0u, drawn_kn = ~0u, drawn_st = ~0u, drawn_cpu = ~0u, t_mid;
static int32_t oct;
static uint64_t snd_mask;
static uint32_t hash_str(uint32_t h, const char *s) { while (*s) h = h * 31u + (uint8_t)*s++; return h; }

static void set_page(int32_t pg)
{
    if (pg == page) sub = (sub + 1) % PAGES[pg].nsub;
    else { page = pg; sub = 0; cursor = 0; }
}

static void app_setup(void)
{
    uint32_t i;
    poly_init();
    cur.bpm = 100;
    preset_factory(0);
    for (i = 0; i < NUSER; i++) { preset_t t; user_ok[i] = blob_load(i, &t, sizeof t) == 0 && t.magic == PRESET_MAGIC; }
    sync_par();
    sync_song();
    sync_song();
    prng ^= 0x51ED270Bu;
    lcd_fill(0, 0, 240, 240, C_BLACK);
}

static void app_loop(void)
{
    uint32_t keys, down, up, b, rel, k, h;
    int32_t e, ci = ui_ci;
    const sub_t *sb;

    /* the keys play the voices */
    keys = fm1_in.notes;
    down = keys & ~prev_keys;
    up = prev_keys & ~keys;
    prev_keys = keys;
    for (k = 0; k < 27u; k++) {
        uint32_t note = (uint32_t)(53 + 12 * oct + (int32_t)k);
        if ((down | up) >> k & 1u) { kq[kq_w & 31u][0] = (uint8_t)note; kq[kq_w & 31u][1] = (uint8_t)(down >> k & 1u); kq_w++; }
    }
    if (rec_on && down) {                       /* record: the lowest new key -> a chord root in the scale */
        const scale_t *sc = &SCALES[cur.scale % 12u];
        int32_t note = 0, semi, dg = 0, j, at;
        char nm[12];
        for (k = 0; k < 27u; k++) if (down >> k & 1u) { note = 53 + 12 * oct + (int32_t)k; break; }
        semi = imod(note - (int32_t)cur.root, 12);
        for (j = 0; j < sc->n; j++) if (sc->iv[j] <= semi) dg = j;   /* (not in the scale: the degree below) */
        at = p_play && ui_ci >= 0 ? ui_ci : cursor;
        if (at >= (int32_t)cur.nprog) at = 0;
        cur.prog[at] = (uint8_t)dg;
        song_dirty = 1;
        if (!p_play) cursor = (cursor + 1) % (int32_t)cur.nprog;
        chord_name(dg, cur.par.d[D_TYPE], nm);
        say("Aufnahme: ", nm);
    }

    /* the buttons */
    b = fm1_input_edges(&rel);
    if (b & (1u << BTN_PLAY)) p_cmd = p_play ? 2u : 1u;
    if (b & (1u << BTN_REC)) { rec_on = !rec_on; say(rec_on ? "Aufnahme an" : "Aufnahme aus", 0); }
    if (b & (1u << BTN_SEL)) { if (nhist) { undo(); say("Zurueck", 0); } else say("Nichts zum Zurueckholen", 0); }
    if (b & (1u << BTN_SAVE)) preset_save();
    if (b & (1u << BTN_OCT_DOWN) && oct > -2) oct--;
    if (b & (1u << BTN_OCT_UP) && oct < 2) oct++;
    for (k = 0; k < NPAGE; k++) if (b & (1u << PAGES[k].btn)) set_page((int32_t)k);

    /* the knobs */
    sb = &PAGES[page].sub[sub];
    if ((e = fm1_enc_take(ENC_KNOB1)) != 0) turn(sb->k[0], e);
    if ((e = fm1_enc_take(ENC_KNOB2)) != 0) turn(sb->k[1], e);
    if ((e = fm1_enc_take(ENC_KNOB3)) != 0) turn(sb->k[2], e);
    if ((e = fm1_enc_take(ENC_KNOB4)) != 0) turn(sb->k[3], e);
    if ((e = fm1_enc_take(ENC_SELECT)) != 0) {
        if (page == PG_HOME) cursor = clampi(cursor + (e > 0 ? 1 : -1), 0, cur.nprog - 1);
        else if (page == PG_SEQ) cursor = clampi(cursor + (e > 0 ? 1 : -1), 0, 15);
        else turn(P_CUTOFF, e);
    }
    if ((e = fm1_enc_take(ENC_ALGORITHM)) != 0) {
        if (page == PG_HOME) { cur.prog[cursor] = (uint8_t)imod(cur.prog[cursor] + (e > 0 ? 1 : -1), SCALES[cur.scale].n); song_dirty = 1; }
        else if (page == PG_SEQ) { cur.trig[cursor] = (uint8_t)clampi(cur.trig[cursor] + 10 * e, 0, 100); song_dirty = 1; }
        else turn(P_WTPOS, e);
    }
    if ((e = fm1_enc_take(ENC_PRESETS)) != 0) {
        psel = clampi(psel + (e > 0 ? 1 : -1), 0, PT_NFACT + (int32_t)NUSER - 1);
        if (psel < PT_NFACT || user_ok[psel - PT_NFACT]) preset_load(psel);
        drawn_st = ~0u;
    }
    if (par_dirty) { par_dirty = 0; sync_par(); }
    if (song_dirty) { song_dirty = 0; sync_song(); }

    /* the LEDs */
    fm1_led_key(BTN_PLAY, p_play && (ui_ticks & 3u) < 2u);
    fm1_led_key(BTN_REC, rec_on);
    fm1_led_key(BTN_SEL, nhist > 0u);
    for (k = 0; k < NPAGE; k++) fm1_led_key(PAGES[k].btn, (int32_t)k == page);
    fm1_led_key(BTN_OCT_DOWN, oct < 0);
    fm1_led_key(BTN_OCT_UP, oct > 0);

    /* the screen: only what changed */
    h = (uint32_t)page << 8 ^ (uint32_t)sub << 4 ^ (uint32_t)cur.bpm << 12 ^ p_play << 20 ^ (fm1_ms < bang_flash) << 21;
    if (h != drawn_hdr) { drawn_hdr = h; draw_header((int32_t)p_play, fm1_ms < bang_flash); }
    h = hash_str((uint32_t)ci * 7u ^ (uint32_t)cursor << 8 ^ (uint32_t)(page == PG_HOME || (rec_on && !p_play)) << 12 ^ cur.nprog << 16 ^ cur.par.d[D_TYPE] << 20 ^ cur.root << 24 ^ cur.scale << 28, (const char *)cur.prog);
    for (k = 0; k < 8u; k++) h = h * 13u + cur.prog[k];
    if (h != drawn_ch) { drawn_ch = h; draw_chords(ci); }
    if (fm1_ms - t_mid >= 30u) {                /* the keyboard / the steps: at most ~30 a second */
        const poly_song_t *s = &ps[ps_cur & 1u];
        int32_t c = ci < 0 ? 0 : ci;
        uint64_t m = 0;
        uint32_t lit = 0, glow = 0;
        t_mid = fm1_ms;
        for (k = 0; k < PV_MAX; k++) if (pv[k].ast && pv[k].ast != 3u && pv[k].note >= 48u && pv[k].note < 84u) m |= 1ull << (pv[k].note - 48u);
        snd_mask = m;
        if (page == PG_SEQ) {
            h = (uint32_t)ui_si << 1 ^ (uint32_t)cursor << 6 ^ cur.tlen << 11 ^ 0x80000000u;
            for (k = 0; k < 16u; k++) h = h * 31u + cur.trig[k];
            if (h != drawn_mid) { drawn_mid = h; draw_steps(p_play ? ui_si : -1); }
        } else {
            h = (uint32_t)m ^ (uint32_t)(m >> 32) * 977u ^ (uint32_t)c << 24 ^ s->chn[c] << 28;
            for (k = 0; k < s->chn[c]; k++) h = h * 31u + s->ch[c][k];
            if (h != drawn_mid) { drawn_mid = h; draw_keys(s->ch[c], s->chn[c], m); }
        }
        /* the keys' LEDs: the chord's pitch classes glow, the held keys are lit */
        for (k = 0; k < s->chn[c]; k++) glow |= 1u << (s->ch[c][k] % 12u);
        for (k = 0; k < 27u; k++) {
            uint32_t note = (uint32_t)(53 + 12 * oct + (int32_t)k);
            if (keys >> k & 1u) lit |= 1u << k;
            fm1_led_key(KEY_LED(k), (int)(lit >> k & 1u));
            fm1_led_key_glow(KEY_LED(k), (int)(glow >> (note % 12u) & 1u));
        }
    }
    h = 0;
    for (k = 0; k < 4u; k++) { char s[16]; h = hash_str(h * 7u + slot_val(sb->k[k], s), s); }
    h ^= (uint32_t)page << 24 ^ (uint32_t)sub << 28;
    if (h != drawn_kn) { drawn_kn = h; draw_knobs(); }
    h = hash_str((uint32_t)psel ^ (fm1_ms < msg_until) << 8 ^ (uint32_t)page << 12 ^ (uint32_t)sub << 20, fm1_ms < msg_until ? msg : cur.name);
    if (h != drawn_st) { drawn_st = h; draw_status(); drawn_cpu = ~0u; }
    {
        static uint32_t t_peak;
        if (fm1_ms - t_peak > 3000u) { t_peak = fm1_ms; cpu_peak = cpu_avg; }
        h = cpu_avg / 5u;
        if (h != drawn_cpu) { drawn_cpu = h; draw_cpu(); }
    }
}

#ifndef DINGHY_WEB
static void app_main(void)
{
    app_setup();
    for (;;) {
        platform_poll();
        app_loop();
    }
}
#endif
