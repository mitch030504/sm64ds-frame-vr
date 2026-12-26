/* port/x86/quest/panel.c -- libpanel.so: Tango's launcher on a big screen in the headset, as launcher/screen.c on the Frame, but its picture comes through memory (link.h) and not from
   an X server; and words, while there is no launcher yet. main.c loads this anew each time: xr.c can only be started once. */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../launcher/nogame.h"
#include "keys.h"
#include "link.h"

void xr_android(void *vm, void *activity);
void SDL_SetMainReady(void) { }                             /* xr.c calls it for the game; there is no SDL here */
static Link *g_link;
static int g_pads = -1, g_said;

__attribute__((visibility("default"))) int panel_open(void *vm, void *activity, const char *dir)
{
    char p[700];
    snprintf(p, sizeof p, "%s/screen", dir);
    const int f = open(p, O_RDWR | O_CREAT, 0600);
    if (f < 0 || ftruncate(f, LINK_SIZE)) return 0;
    g_link = mmap(NULL, LINK_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    close(f);
    if (g_link == MAP_FAILED) return 0;
    snprintf(p, sizeof p, "%s/pad", dir);
    g_pads = open(p, O_WRONLY | O_CREAT, 0600);              /* the controllers, for the page where buttons are chosen: winlibs.c */
    unsetenv("SDL_VIDEODRIVER");                              /* set by the last time; to xr.c it means: no headset */
    xr_android(vm, activity);
    return xr_start();
}
__attribute__((visibility("default"))) void panel_close(void)
{
    xr_stop();
    munmap(g_link, LINK_SIZE); close(g_pads);
}

/* lines of words, and how far it is: 0 to 100, or -1 */
static void words(const char *say, int percent)
{
    static uint32_t px[LINK_W * LINK_H];
    char line[80];
    int y = 380;
    for (int i = 0; i < LINK_W * LINK_H; ++i) px[i] = 0xFF1B2340u;
    for (const char *e; *say; say = *e ? e + 1 : e, y += 60) {
        e = say + strcspn(say, "\n");
        snprintf(line, sizeof line, "%.*s", (int)(e - say), say);
        keys_text(px, LINK_W, (LINK_W - (int)strlen(line) * 24) / 2 > 0 ? (LINK_W - (int)strlen(line) * 24) / 2 : 0, y, 4, line, 0xFFFFFFFFu);
        if (y > LINK_H - 200) break;
    }
    if (percent >= 0) for (int j = y + 20; j < y + 56; ++j) for (int x = 320; x < 1120; ++x) px[j * LINK_W + x] = x < 320 + 8 * percent ? 0xFFF0B020u : 0xFF39456Bu;
    xr_picture((const uint8_t *)px, LINK_W * 4, LINK_W, LINK_H, (const int[]){0, 0, LINK_W, LINK_H});
}

/* one round, some milliseconds. say: these words instead of the launcher. 1: the headset wants the app gone */
__attribute__((visibility("default"))) int panel_step(const char *say, int percent)
{
    static char said[600];
    static int was = -2;
    int end = 0;
    if (say) {
        if (!g_said || percent != was || strcmp(said, say)) { snprintf(said, sizeof said, "%s", say); was = percent; words(say, percent); }
    } else {
        const uint32_t n = atomic_load(&g_link->serial);
        if (n && (g_said || n != atomic_load(&g_link->taken))) {
            xr_picture((const uint8_t *)g_link + LINK_PICTURES + (size_t)(atomic_load(&g_link->front) & 1) * LINK_W * LINK_H * 4, LINK_W * 4, LINK_W, LINK_H, (const int[]){0, 0, LINK_W, LINK_H});
            atomic_store(&g_link->taken, n);
        }
    }
    g_said = say != NULL;
    for (uint32_t m, a, l; xr_event(&m, &a, &l);) {
        if (m == 0x10) end = 1;
        const uint32_t i = atomic_load(&g_link->in);
        if (say || i - atomic_load(&g_link->out) >= LINK_EVENTS) continue;
        g_link->event[i % LINK_EVENTS].message = m; g_link->event[i % LINK_EVENTS].w = a; g_link->event[i % LINK_EVENTS].l = l;
        atomic_store(&g_link->in, i + 1);
    }
    static struct { uint32_t packet; uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } pad, old;     /* winlibs.c, XState */
    CoopPad p = {0};
    const int on = xr_pad(&p);
    pad.buttons = (uint16_t)p.buttons; pad.lt = p.lt; pad.rt = p.rt; pad.lx = p.lx; pad.ly = p.ly; pad.rx = p.rx; pad.ry = p.ry;
    if (on && (!pad.packet || memcmp(&pad, &old, sizeof pad))) { ++pad.packet; if (pwrite(g_pads, &pad, sizeof pad, 0) < 0) {} old = pad; }
    host_sleep_ns(5000000);
    return end;
}
