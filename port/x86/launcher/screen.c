/* port/x86/launcher/screen.c -- a desktop of its own on a big screen in the headset, for Tango's launcher: a hand points at it, its trigger clicks, the right stick
   scrolls, the left grip brings the keyboard. screen.sh starts it beside an X server nobody else sees. The headset's side is the game's own
   (wasm/host_frame/xr.c); this only brings that server's picture there and what the hands do back. Ends on SIGTERM, for the game; 3: there is no headset. */
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xdamage.h>
#include "hostmem.h"
#include "host.h"
#include "testaid.h"
#include "xr.h"

/* what xr.c, vr.c and gx_vk.c want of a host; there is no game here */
w2c_sm64 g_inst;
void host_log(const char *f, ...) { va_list v; va_start(v, f); vfprintf(stderr, f, v); va_end(v); }
void host_fatal(const char *f, ...) { va_list v; va_start(v, f); vfprintf(stderr, f, v); va_end(v); fputc('\n', stderr); _exit(71); }
uint64_t host_clock_ns(int real) { struct timespec t; clock_gettime(real ? CLOCK_REALTIME : CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
void host_sleep_ns(uint64_t ns) { nanosleep(&(struct timespec){(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)}, NULL); }
uint32_t host_presented(void) { return 0; }
int aid_wants(void) { return 0; }
uint32_t aid_present(const uint32_t *px, int w, int h, int pitch) { (void)px; (void)w; (void)h; (void)pitch; return 0; }

static volatile sig_atomic_t g_end;
static void end(int s) { (void)s; g_end = 1; }
static int gone(Display *d) { (void)d; xr_stop(); _exit(0); }              /* the X server went first: Xlib would call exit() under the thread that draws */

/* a Windows key number (keys.c) as one of X */
static KeySym key_of(uint32_t vk)
{
    static const struct { uint32_t vk; KeySym x; } some[] = {{8, XK_BackSpace}, {9, XK_Tab}, {13, XK_Return}, {0x10, XK_Shift_L}, {0x11, XK_Control_L}, {0x12, XK_Alt_L}, {0x1B, XK_Escape},
        {0x20, XK_space}, {0x21, XK_Page_Up}, {0x22, XK_Page_Down}, {0x23, XK_End}, {0x24, XK_Home}, {0x25, XK_Left}, {0x26, XK_Up}, {0x27, XK_Right}, {0x28, XK_Down}, {0x2E, XK_Delete},
        {0xBA, XK_semicolon}, {0xBB, XK_equal}, {0xBC, XK_comma}, {0xBD, XK_minus}, {0xBE, XK_period}, {0xBF, XK_slash}, {0xC0, XK_grave}, {0xDB, XK_bracketleft}, {0xDC, XK_backslash},
        {0xDD, XK_bracketright}, {0xDE, XK_apostrophe}};
    if (vk >= 'A' && vk <= 'Z') return vk + 32;
    if (vk >= '0' && vk <= '9') return vk;
    if (vk >= 0x70 && vk <= 0x7B) return XK_F1 + vk - 0x70;
    for (size_t i = 0; i < sizeof some / sizeof *some; ++i) if (some[i].vk == vk) return some[i].x;
    return 0;
}

/* A real keyboard and mouse: Steam gives them to a window on its own display (SM64DS_DISPLAY), so there is one, and what comes in there goes on to ours.
   Only that way round: nothing is ever sent to Steam's display, where it could end up in any program. */
static Display *g_real; static int g_real_w, g_real_h, g_mouse_x = -1, g_mouse_y;
static void real_open(int w, int h)
{
    const char *at = getenv("SM64DS_DISPLAY");
    if (!at || !*at || !(g_real = XOpenDisplay(at))) return;
    const Window win = XCreateSimpleWindow(g_real, DefaultRootWindow(g_real), 0, 0, (unsigned)w, (unsigned)h, 0, 0, 0);
    g_real_w = w; g_real_h = h;
    XStoreName(g_real, win, "Super Mario 64 DS VR");
    Atom close = XInternAtom(g_real, "WM_DELETE_WINDOW", 0);
    XSetWMProtocols(g_real, win, &close, 1);
    XkbSetDetectableAutoRepeat(g_real, 1, NULL);
    XSelectInput(g_real, win, KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | StructureNotifyMask);
    XMapWindow(g_real, win); XFlush(g_real);
}
static int real_events(Display *d, int w, int h)            /* 1: the mouse moved */
{
    static uint8_t down[256];
    int moved = 0;
    while (g_real && XPending(g_real)) {
        XEvent e; XNextEvent(g_real, &e);
        if (e.type == ConfigureNotify && e.xconfigure.width > 0 && e.xconfigure.height > 0) { g_real_w = e.xconfigure.width; g_real_h = e.xconfigure.height; }
        if (e.type == ClientMessage) g_end = 1;
        if (e.type == KeyPress || e.type == KeyRelease) {   /* shortcut: letters that a US keyboard lacks are not passed on; copy the keyboard map over if someone misses them */
            const KeyCode k = XKeysymToKeycode(d, XLookupKeysym(&e.xkey, 0));
            const uint8_t on = e.type == KeyPress;
            if (k && down[k] != on) { down[k] = on; XTestFakeKeyEvent(d, k, on, 0); }                        /* our server repeats by itself */
        }
        if (e.type == MotionNotify || e.type == ButtonPress || e.type == ButtonRelease) {
            const int x = e.type == MotionNotify ? e.xmotion.x : e.xbutton.x, y = e.type == MotionNotify ? e.xmotion.y : e.xbutton.y;
            g_mouse_x = x * w / g_real_w; g_mouse_y = y * h / g_real_h; moved = 1;
            XTestFakeMotionEvent(d, -1, g_mouse_x, g_mouse_y, 0);
            if (e.type != MotionNotify && e.xbutton.button <= 7) XTestFakeButtonEvent(d, e.xbutton.button, e.type == ButtonPress, 0);
        }
    }
    return moved;
}
static void arrow(uint32_t *px, int pitch, int w, int h)    /* the picture of a screen comes without its mouse */
{
    for (int y = 0; g_mouse_x >= 0 && y < 30; ++y) for (int x = 0; x <= y * 2 / 3; ++x)
        if (g_mouse_x + x < w && g_mouse_y + y < h && g_mouse_y + y >= 0) px[(g_mouse_y + y) * pitch + g_mouse_x + x] = x < 2 || x > y * 2 / 3 - 2 || y > 27 ? 0xFF000000u : 0xFFFFFFFFu;
}

int main(int argc, char **argv)
{
    signal(SIGTERM, end); signal(SIGINT, end);
    Display *d = XOpenDisplay(NULL);
    const int pads = open(argc > 1 ? argv[1] : "/dev/null", O_WRONLY | O_CREAT | O_TRUNC, 0600);       /* the controllers, for the page where buttons are chosen */
    int w, h, base, error;
    if (!d) { fprintf(stderr, "[screen] no display\n"); return 1; }
    XSetIOErrorHandler(gone);
    xr_window(&w, &h);
    if (!XShmQueryExtension(d) || !XDamageQueryExtension(d, &base, &error) || DisplayWidth(d, DefaultScreen(d)) != w || DisplayHeight(d, DefaultScreen(d)) != h) { fprintf(stderr, "[screen] not our X server\n"); return 1; }
    const Window root = DefaultRootWindow(d);
    XShmSegmentInfo si = {0};
    XImage *im = XShmCreateImage(d, DefaultVisual(d, DefaultScreen(d)), (unsigned)DefaultDepth(d, DefaultScreen(d)), ZPixmap, NULL, &si, (unsigned)w, (unsigned)h);
    if (!im || im->bits_per_pixel != 32 || (si.shmid = shmget(IPC_PRIVATE, (size_t)im->bytes_per_line * (size_t)h, IPC_CREAT | 0600)) < 0) return 1;
    si.shmaddr = im->data = shmat(si.shmid, NULL, 0);
    XShmAttach(d, &si); XSync(d, 0); shmctl(si.shmid, IPC_RMID, NULL);
    if (!xr_start()) return 3;
    real_open(w, h);
    puts("ready"); fflush(stdout);                                          /* screen.sh waits for it */
    const Atom hide = XInternAtom(d, "WM_CHANGE_STATE", 0), back = XInternAtom(d, "_NET_ACTIVE_WINDOW", 0);
    XSelectInput(d, root, SubstructureNotifyMask);
    const Damage all = XDamageCreate(d, root, XDamageReportNonEmpty);
    const int dst[4] = {0, 0, w, h};
    for (int fresh = 1; !g_end;) {
        while (XPending(d)) {
            XEvent e; XNextEvent(d, &e);
            if (e.type == base + XDamageNotify) fresh = 1;
            if (e.type == ClientMessage && e.xclient.message_type == hide) {   /* minimised: there is nothing here to bring it back with */
                e.xclient.message_type = back; e.xclient.data.l[0] = 2; e.xclient.data.l[1] = CurrentTime; e.xclient.data.l[2] = 0;
                XSendEvent(d, root, 0, SubstructureNotifyMask | SubstructureRedirectMask, &e);
            }
        }
        if (real_events(d, w, h)) fresh = 1;
        if (fresh) {
            XDamageSubtract(d, all, None, None);
            const int got = XShmGetImage(d, root, im, 0, 0, AllPlanes);
            uint32_t *px = (uint32_t *)(void *)im->data;
            for (int i = 0; got && i < im->bytes_per_line / 4 * h; ++i) px[i] |= 0xFF000000u;      /* X leaves it 0, and the headset would show nothing */
            if (got) arrow(px, im->bytes_per_line / 4, w, h);
            if (got) xr_picture((const uint8_t *)im->data, im->bytes_per_line, w, h, dst);
            fresh = 0;
        }
        for (uint32_t m, a, l; xr_event(&m, &a, &l);) {
            if (m == 0x10) { g_end = 1; break; }                             /* the headset wants us gone */
            if (m >= 0x200 && m <= 0x202) { if (g_mouse_x >= 0) fresh = 1; g_mouse_x = -1; }                    /* a hand points: no arrow */
            if (m >= 0x200 && m <= 0x202) XTestFakeMotionEvent(d, -1, (int)(l & 0xFFFF), (int)(l >> 16), 0);
            if (m == 0x201 || m == 0x202) XTestFakeButtonEvent(d, 1, m == 0x201, 0);
            if (m == 0x20A) { const unsigned b = (int32_t)a > 0 ? 4 : 5; XTestFakeButtonEvent(d, b, 1, 0); XTestFakeButtonEvent(d, b, 0, 0); }
            if (m == 0x100 || m == 0x101) { const KeyCode k = XKeysymToKeycode(d, key_of(a)); if (k) XTestFakeKeyEvent(d, k, m == 0x100, 0); }
        }
        static struct { uint32_t packet; uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } pad, was;     /* winlibs.c, XState */
        CoopPad p = {0};
        const int on = xr_pad(&p);
        pad.buttons = (uint16_t)p.buttons; pad.lt = p.lt; pad.rt = p.rt; pad.lx = p.lx; pad.ly = p.ly; pad.rx = p.rx; pad.ry = p.ry;
        if (on && (!pad.packet || memcmp(&pad, &was, sizeof pad))) { ++pad.packet; if (pwrite(pads, &pad, sizeof pad, 0) < 0) break; was = pad; }
        XFlush(d);
        host_sleep_ns(8000000);
    }
    XTestFakeButtonEvent(d, 1, 0, 0); XFlush(d);
    xr_stop();
    return 0;
}
