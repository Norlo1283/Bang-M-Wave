/* SPDX-License-Identifier: GPL-3.0-only */
/* Bang Mono for the M-Vave FM-1, step 1: the measuring build. Based on Dinghy (zvenson/dinghy, GPL-3.0).
 *
 * One MonoSynth voice (firmware/src/mono.h, the browser prototype in integers), a built-in 16-step pattern,
 * and a meter: how much of the audio interrupt the voice takes. Turn PRESETS to run 1..8 copies of the voice at
 * once, and read off how many fit.
 *
 *   PLAY       the pattern on / off (the "Acid" preset of the prototype)
 *   keys       play the voice (mono, the last key wins)
 *   OCT- OCT+  the octave of the keys
 *   K1..K4     Cutoff, Resonance, Wavetable position, FM amount
 *   SELECT     Decay      ALGORITHM  Drive
 *   PRESETS    copies of the voice running at once (1..8): the load test
 *   MASTER     the volume (platform.c)
 *
 * The screen: CPU = the share of the 5.8 ms audio interrupt in use (average and peak). Under 50 % leaves room
 * (docs/RULES.md). Integers only: the chip has no FPU. */
#define APP_NAME "BANG MONO"
static void app_idle(void);
#define LCD_IDLE app_idle
#include "platform.c"
#include "mono.h"

#ifdef DINGHY_HOST                              /* (the computer has no tick counter: the meter shows 0 there) */
static uint32_t fm1_ticks(void) { return 0; }
#endif
#ifndef FM1_TICKS_PER_US
#define FM1_TICKS_PER_US 24u
#endif

/* ---- the sound */
#define NCOPY 8u
static mono_par_t par = {
    .osc1 = 1023, .wtpos = 293, .osc2 = 0, .detune = 123, .noise = 0,
    .fmamt = 0, .fmenv = 512, .fmfix = 410, .posfm = 0,
    .cutoff = 307, .reso = 768, .fx = 0, .fy = 0, .drive = 358, .fenv = 635, .fenvdec = 205,
    .att = 0, .dec = 256, .sus = 51, .rel = 205, .gate = 563, .glide = 225, .penv = 0, .pdec = 205, .level = 717,
    .o2mode = 0, .fmmode = 0, .fmratio = 1, .octave = 0};
static mono_voice_t vc[NCOPY];
static volatile uint32_t copies = 1, seq_on, seq_step = 0xFF;
static volatile int32_t pend_on = -1;           /* a key: the note to play (main loop -> ISR) */
static volatile uint32_t pend_off;              /* a key let go */
static volatile uint32_t cpu_avg, cpu_peak;     /* per mille of the interrupt's time */

/* the pattern: the prototype's "Acid" (A minor, an octave down) */
static const int8_t SEQ_DEG[16] = {0, 0, 7, 0, 2, 0, -1, 0, 0, 4, 0, 2, 7, 0, 9, 0};
static const uint8_t SEQ_TRIG[16] = {1, 0, 1, 1, 1, 0, 1, 1, 0, 1, 1, 0, 1, 0, 1, 1};
static const int8_t MINOR[7] = {0, 2, 3, 5, 7, 8, 10};
#define SEQ_ROOT 45                             /* A2 */
#define BPM 120u
static uint32_t seq_acc, seq_i;

static int32_t deg_note(int32_t d)
{
    int32_t o = 0;
    while (d < 0) { d += 7; o--; }
    while (d >= 7) { d -= 7; o++; }
    return SEQ_ROOT + 12 * o + MINOR[d];
}
static void play_all(int32_t note, int32_t gate)
{
    uint32_t k, n = copies;
    for (k = 0; k < n; k++) mono_trigger(&vc[k], &par, note, gate);
}

static void app_audio(int32_t *out, uint32_t n)
{
    uint32_t t0 = fm1_ticks(), k, nc = copies, b;
    int32_t gain = 32768 / (int32_t)nc;
    for (b = 0; b < n; b += MONO_BLK) {
        int32_t pn = pend_on;
        if (pn >= 0) { pend_on = -1; play_all(pn, 0x7FFFFFFF); }
        if (pend_off) { pend_off = 0; for (k = 0; k < NCOPY; k++) mono_release(&vc[k]); }
        if (seq_on) {                           /* a 16th = 44100 * 15 / BPM frames (counted in 1/16 frame) */
            seq_acc += MONO_BLK * 16u;
            if (seq_acc >= 44100u * 15u * 16u / BPM) {
                seq_acc -= 44100u * 15u * 16u / BPM;
                seq_step = seq_i;
                if (SEQ_TRIG[seq_i]) play_all(deg_note(SEQ_DEG[seq_i]), (int32_t)(44100u * 15u / BPM * (51u + 973u * par.gate / 1024u) / 1024u));
                seq_i = (seq_i + 1u) & 15u;
            }
        }
        for (k = 0; k < nc; k++) mono_render(&vc[k], &par, out + 2u * b, MONO_BLK, gain);
    }
    {
        uint32_t dt = fm1_ticks() - t0, pm = dt * 1000u / (n * 544u);   /* 544 ticks a frame = 24 MHz / 44.1 kHz */
        cpu_avg += (pm - cpu_avg) / 16u;
        if (pm > cpu_peak) cpu_peak = pm;
    }
}

/* ---- the screen */
#define C_ACC RGB(232, 85, 91)                  /* the prototype's red */
#define C_GREY RGB(120, 120, 128)

static void pct(char *s, uint32_t pm)           /* per mille -> "12.3%" */
{
    uint32_t i = 0, w = pm / 10u;
    if (w >= 100u) s[i++] = (char)('0' + w / 100u);
    if (w >= 10u) s[i++] = (char)('0' + w / 10u % 10u);
    s[i++] = (char)('0' + w % 10u);
    s[i++] = '.';
    s[i++] = (char)('0' + pm % 10u);
    s[i++] = '%';
    s[i] = 0;
}
static char *put(char *p, const char *a) { while (*a) *p++ = *a++; *p = 0; return p; }
static char *num(char *p, uint32_t v) { char t[12]; int i = 0; do t[i++] = (char)('0' + v % 10u); while (v /= 10u); while (i) *p++ = t[--i]; *p = 0; return p; }

static void draw_cpu(uint32_t avg, uint32_t peak, uint32_t nc)
{
    char s[32], *p;
    p = put(s, "CPU ");
    pct(p, avg);
    draw_text_box(0, 84, 240, &FONT_L, s, avg > 500u ? C_ACC : C_WHITE, 1);
    p = put(s, "Spitze ");
    pct(p, peak);
    while (*p) p++;
    p = put(p, "   Kopien ");
    num(p, nc);
    draw_text_box(0, 122, 240, &FONT_S, s, C_GREY, 1);
}
static void draw_par(void)
{
    char s[40], *p;
    p = put(s, "CUT "); p = num(p, par.cutoff * 100u / 1023u);
    p = put(p, "  RES "); p = num(p, par.reso * 100u / 1023u);
    p = put(p, "  POS "); num(p, par.wtpos * 100u / 1023u);
    draw_text_box(0, 160, 240, &FONT_S, s, C_WHITE, 1);
    p = put(s, "FM "); p = num(p, par.fmamt * 100u / 1023u);
    p = put(p, "  DEC "); p = num(p, par.dec * 100u / 1023u);
    p = put(p, "  DRV "); num(p, par.drive * 100u / 1023u);
    draw_text_box(0, 182, 240, &FONT_S, s, C_WHITE, 1);
}
static void draw_seq(uint32_t on, int32_t oct)
{
    char s[40], *p = put(s, on ? "PATTERN LAEUFT" : "PLAY: Pattern");
    p = put(p, "   OKT ");
    *p++ = oct < 0 ? '-' : '+';
    *p++ = (char)('0' + (oct < 0 ? -oct : oct));
    *p = 0;
    draw_text_box(0, 212, 240, &FONT_S, s, on ? C_ACC : C_GREY, 1);
}

/* ---- the main loop */
static uint32_t idle_ok;
static void app_idle(void) { (void)idle_ok; }

static void knob(uint16_t *v, int32_t e)        /* a detent = 2 %; faster turns go faster */
{
    int32_t x = (int32_t)*v + e * (e > 2 || e < -2 ? 40 : 20);
    *v = (uint16_t)(x < 0 ? 0 : x > 1023 ? 1023 : x);
}

static void app_main(void)
{
    uint32_t prev = 0, k, held = 0, cpu_drawn = ~0u, par_drawn = ~0u, seq_drawn = ~0u, t_peak = 0;
    int32_t oct = 0, e, cur = -1;
    for (k = 0; k < NCOPY; k++) { vc[k].detune_q8 = (int32_t)k * 3; vc[k].rnd = 0x1234567u * (k + 1u); }

    lcd_fill(0, 0, 240, 240, C_BLACK);
    draw_text_box(0, 14, 240, &FONT_L, "BANG MONO", C_ACC, 1);
    draw_text_box(0, 50, 240, &FONT_S, "Mess-Build  v" APP_VER, C_GREY, 1);

    for (;;) {
        uint32_t keys, down, up, b, rel, st;
        platform_poll();

        keys = fm1_in.notes;                    /* mono, the last key wins; letting go falls back to a held one */
        down = keys & ~prev;
        up = prev & ~keys;
        prev = keys;
        for (k = 0; k < 27u; k++)
            if (down >> k & 1u) { cur = 53 + 12 * oct + (int32_t)k; held = k; pend_on = cur; }
        if (up && !(keys >> held & 1u)) {
            if (keys) { for (k = 27u; k-- > 0u;) if (keys >> k & 1u) break; held = k; cur = 53 + 12 * oct + (int32_t)k; pend_on = cur; }
            else pend_off = 1;
        }

        b = fm1_input_edges(&rel);
        if (b & (1u << BTN_OCT_DOWN) && oct > -2) oct--;
        if (b & (1u << BTN_OCT_UP) && oct < 2) oct++;
        if (b & (1u << BTN_PLAY)) { seq_on = !seq_on; if (!seq_on) pend_off = 1; }

        if ((e = fm1_enc_take(ENC_KNOB1)) != 0) knob(&par.cutoff, e);
        if ((e = fm1_enc_take(ENC_KNOB2)) != 0) knob(&par.reso, e);
        if ((e = fm1_enc_take(ENC_KNOB3)) != 0) knob(&par.wtpos, e);
        if ((e = fm1_enc_take(ENC_KNOB4)) != 0) knob(&par.fmamt, e);
        if ((e = fm1_enc_take(ENC_SELECT)) != 0) knob(&par.dec, e);
        if ((e = fm1_enc_take(ENC_ALGORITHM)) != 0) knob(&par.drive, e);
        if ((e = fm1_enc_take(ENC_PRESETS)) != 0) {
            int32_t c = (int32_t)copies + e;
            copies = (uint32_t)(c < 1 ? 1 : c > (int32_t)NCOPY ? (int32_t)NCOPY : c);
            cpu_peak = 0;
        }
        if (fm1_ms - t_peak > 3000u) { t_peak = fm1_ms; cpu_peak = cpu_avg; }   /* the peak: the highest of the last 3 s */

        fm1_led_key(BTN_PLAY, seq_on && seq_step % 4u == 0u);
        fm1_led_key(BTN_OCT_DOWN, oct < 0);
        fm1_led_key(BTN_OCT_UP, oct > 0);
        for (k = 0; k < 27u; k++) fm1_led_key(KEY_LED(k), cur >= 0 && (keys >> k & 1u));

        idle_ok = 1;
        if ((st = cpu_avg | cpu_peak << 11 | copies << 22) != cpu_drawn) { cpu_drawn = st; draw_cpu(cpu_avg, cpu_peak, copies); }
        if ((st = (uint32_t)par.cutoff ^ (uint32_t)par.reso << 5 ^ (uint32_t)par.wtpos << 10 ^ (uint32_t)par.fmamt << 15 ^ (uint32_t)par.dec << 20 ^ (uint32_t)par.drive << 22) != par_drawn) { par_drawn = st; draw_par(); }
        if ((st = seq_on | (uint32_t)(oct + 2) << 1) != seq_drawn) { seq_drawn = st; draw_seq(seq_on, oct); }
        idle_ok = 0;
    }
}
