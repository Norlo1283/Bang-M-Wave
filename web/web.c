/* SPDX-License-Identifier: GPL-3.0-only */
/* A fake FM-1 in a browser: the app (firmware/src/dinghy.c) runs unchanged as WebAssembly. platform.c includes this
 * file instead of the hardware when DINGHY_WEB is set; web/build.sh compiles it (clang --target=wasm32, no libc).
 *
 * The page (web/emulator.html) calls, from its audio thread:
 *   web_init()               the app's setup
 *   web_step(ms)             ms passes of the main loop (one each a millisecond, as on the FM-1)
 *   web_audio()              256 frames of the audio interrupt -> web_out() (L R L R, Q15)
 *   web_keys(mask)           the 27 keys held (bit 0 = F3)
 *   web_btn(id, down)        a button pressed (1) / let go (0)
 *   web_turn(enc, n)         an encoder turned n detents (+ = clockwise)
 *   web_fb(), web_fb_dirty() the screen (240 x 240 RGB565) and whether it changed since the last call
 *   web_leds(), web_glow()   the LEDs: buttons in bits 0..13, keys in 14..40 (two 32-bit halves: web_leds_hi)
 *   web_store(), web_store_size()   the storage (settings, blobs, slots): the page keeps it in localStorage
 * The app's app_main is not used: the page drives the loop (app_setup / app_loop, see dinghy.c). */
#include <stdint.h>

#define FS 44100u
#define HALF_FRAMES 256u
#define POOL_ATTR                               /* (the pool: plain zeroed memory, not a data segment) */
#define WEB_EXPORT(n) __attribute__((export_name(n)))

typedef unsigned long size_t;
void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
void *memmove(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; if (p < q) while (n--) *p++ = *q++; else { p += n; q += n; while (n--) *--p = *--q; } return d; }
int memcmp(const void *a, const void *b, size_t n) { const unsigned char *p = a, *q = b; for (; n; n--, p++, q++) if (*p != *q) return *p - *q; return 0; }

static volatile uint32_t fm1_ms;
static struct { uint32_t notes, buttons; } fm1_in;
static uint32_t web_edges, web_rel;
static uint32_t fm1_input_edges(uint32_t *released) { uint32_t b = web_edges; web_edges = 0; *released = web_rel; web_rel = 0; return b; }
static uint32_t fm1_input_note_edges(void) { return 0; }
static int32_t web_enc[7];
static int32_t fm1_enc_take(uint32_t e) { int32_t v = web_enc[e % 7u]; web_enc[e % 7u] = 0; return v; }
static uint64_t web_led_bits, web_glow_bits;
static void fm1_irq_off(void) {}
static void fm1_irq_on(void) {}
static void fm1_led_key(uint32_t id, int on) { if (on) web_led_bits |= (uint64_t)1 << id; else web_led_bits &= ~((uint64_t)1 << id); }
static void fm1_led_key_glow(uint32_t id, int on) { if (on) web_glow_bits |= (uint64_t)1 << id; else web_glow_bits &= ~((uint64_t)1 << id); }

/* the screen: 240 x 240 RGB565 (gfx.c sends the bytes swapped, as the ST7789 wants them) */
static uint16_t fb[240 * 240];
static uint32_t fb_dirty = 1;
static void lcd_sync(void) {}
static void lcd_fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t c)
{
    uint32_t i, j;
    for (j = y; j < y + h && j < 240u; j++)
        for (i = x; i < x + w && i < 240u; i++)
            fb[j * 240u + i] = c;
    fb_dirty = 1;
}
static void lcd_blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint16_t *px)
{
    uint32_t i, j;
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++)
            if (x + i < 240u && y + j < 240u) {
                uint16_t c = px[j * w + i];
                fb[(y + j) * 240u + x + i] = (uint16_t)(c >> 8 | c << 8);
            }
    fb_dirty = 1;
}
#include "gfx.c"

/* storage: in memory, one block the page saves and restores (localStorage) */
#include "store.h"
static struct {
    uint8_t set[SECTOR_MAX + 4], blob[NBLOB][SECTOR_MAX + 4], slot[NSLOT][SLOT_MAX + 4];
} web_mem;
static uint32_t web_mem_gen;                    /* counts the saves: the page stores the block when it changes */
static int web_load(uint8_t *a, uint32_t max, void *p, uint32_t n)
{
    if (!a[0] || n > max || (uint32_t)(a[1] | a[2] << 8 | a[3] << 16) != n) return -1;
    memcpy(p, a + 4, n);
    return 0;
}
static int web_save(uint8_t *a, uint32_t max, const void *p, uint32_t n)
{
    if (n > max) return -1;
    a[0] = 1; a[1] = (uint8_t)n; a[2] = (uint8_t)(n >> 8); a[3] = (uint8_t)(n >> 16);
    memcpy(a + 4, p, n);
    web_mem_gen++;
    return 0;
}
static int settings_load(void *p, uint32_t n) { return web_load(web_mem.set, SECTOR_MAX, p, n); }
static int settings_save(const void *p, uint32_t n) { return web_save(web_mem.set, SECTOR_MAX, p, n); }
static int blob_load(uint32_t i, void *p, uint32_t n) { return i < NBLOB ? web_load(web_mem.blob[i], SECTOR_MAX, p, n) : -1; }
static int blob_save(uint32_t i, const void *p, uint32_t n) { return i < NBLOB ? web_save(web_mem.blob[i], SECTOR_MAX, p, n) : -1; }
static int slot_load(uint32_t i, void *p, uint32_t n) { return i < NSLOT ? web_load(web_mem.slot[i], SLOT_MAX, p, n) : -1; }
static int slot_save(uint32_t i, const void *p, uint32_t n) { return i < NSLOT ? web_save(web_mem.slot[i], SLOT_MAX, p, n) : -1; }

static int midi_get(uint8_t *st, uint8_t *d1, uint8_t *d2) { (void)st; (void)d1; (void)d2; return 0; }
static void midi_send(uint32_t st, uint32_t d1, uint32_t d2) { (void)st; (void)d1; (void)d2; }

static void app_audio(int32_t *out, uint32_t n);
static void app_setup(void);
static void app_loop(void);

static int32_t web_buf[2u * HALF_FRAMES];
WEB_EXPORT("web_init") void web_init(void) { app_setup(); }
WEB_EXPORT("web_step") void web_step(uint32_t ms) { while (ms--) { fm1_ms++; app_loop(); } }
WEB_EXPORT("web_audio") void web_audio(void) { uint32_t i; for (i = 0; i < 2u * HALF_FRAMES; i++) web_buf[i] = 0; app_audio(web_buf, HALF_FRAMES); }
WEB_EXPORT("web_out") int32_t *web_out(void) { return web_buf; }
WEB_EXPORT("web_keys") void web_keys(uint32_t mask) { fm1_in.notes = mask & 0x7FFFFFFu; }
WEB_EXPORT("web_btn") void web_btn(uint32_t id, uint32_t down)
{
    if (id > 31u) return;
    if (down) { web_edges |= 1u << id; fm1_in.buttons |= 1u << id; }
    else { web_rel |= 1u << id; fm1_in.buttons &= ~(1u << id); }
}
WEB_EXPORT("web_turn") void web_turn(uint32_t e, int32_t n) { web_enc[e % 7u] += n; }
WEB_EXPORT("web_fb") uint16_t *web_fb(void) { return fb; }
WEB_EXPORT("web_fb_dirty") uint32_t web_fb_dirty(void) { uint32_t d = fb_dirty; fb_dirty = 0; return d; }
WEB_EXPORT("web_leds") uint32_t web_leds(void) { return (uint32_t)web_led_bits; }
WEB_EXPORT("web_leds_hi") uint32_t web_leds_hi(void) { return (uint32_t)(web_led_bits >> 32); }
WEB_EXPORT("web_glow") uint32_t web_glow(void) { return (uint32_t)web_glow_bits; }
WEB_EXPORT("web_glow_hi") uint32_t web_glow_hi(void) { return (uint32_t)(web_glow_bits >> 32); }
WEB_EXPORT("web_store") uint8_t *web_store(void) { return (uint8_t *)&web_mem; }
WEB_EXPORT("web_store_size") uint32_t web_store_size(void) { return sizeof web_mem; }
WEB_EXPORT("web_store_gen") uint32_t web_store_gen(void) { return web_mem_gen; }
