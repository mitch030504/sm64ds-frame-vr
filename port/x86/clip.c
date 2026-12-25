/* port/x86/clip.c -- the clipboard: the one the other windows on this screen have (X11), or one of our own where there is no screen.
   Test: cc -DTEST clip.c -lX11 -lpthread -o /var/tmp/clip && xvfb-run /var/tmp/clip */
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include "clip.h"

static char g_clip[512];
static Display *g_dpy; static Window g_owner;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static Bool of_type(Display *d, XEvent *e, XPointer t) { (void)d; return e->type == *(int *)(void *)t; }

static void *serve(void *x)                                                 /* whoever pastes asks the one who copied */
{
    Display *const d = g_dpy; const Atom utf8 = XInternAtom(d, "UTF8_STRING", 0), targets = XInternAtom(d, "TARGETS", 0);
    for (XEvent e;;) {
        XNextEvent(d, &e);
        if (e.type != SelectionRequest) continue;
        const XSelectionRequestEvent *q = &e.xselectionrequest;
        XSelectionEvent a = {.type = SelectionNotify, .requestor = q->requestor, .selection = q->selection, .target = q->target, .property = q->property ? q->property : q->target, .time = q->time};
        if (q->target == targets) {
            const Atom l[] = {targets, utf8, XA_STRING};
            XChangeProperty(d, q->requestor, a.property, XA_ATOM, 32, PropModeReplace, (const unsigned char *)l, 3);
        } else if (q->target == utf8 || q->target == XA_STRING) {
            pthread_mutex_lock(&g_mu); XChangeProperty(d, q->requestor, a.property, q->target, 8, PropModeReplace, (const unsigned char *)g_clip, (int)strlen(g_clip)); pthread_mutex_unlock(&g_mu);
        } else a.property = None;
        XSendEvent(d, q->requestor, 0, 0, (XEvent *)&a); XFlush(d);
    }
    return x;
}
static int quiet(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }        /* the one who asked may be gone: no reason to end the game */

void clip_put(const char *s)
{
    pthread_mutex_lock(&g_mu); snprintf(g_clip, sizeof g_clip, "%s", s); pthread_mutex_unlock(&g_mu);
    if (!g_dpy) {
        XInitThreads();
        if (!(g_dpy = XOpenDisplay(NULL))) return;
        XSetErrorHandler(quiet);
        g_owner = XCreateSimpleWindow(g_dpy, DefaultRootWindow(g_dpy), 0, 0, 1, 1, 0, 0, 0);
        pthread_t t; if (!pthread_create(&t, NULL, serve, NULL)) pthread_detach(t);
    }
    XSetSelectionOwner(g_dpy, XInternAtom(g_dpy, "CLIPBOARD", 0), g_owner, CurrentTime); XFlush(g_dpy);
}

int clip_get(char *to, int room)
{
    Display *const d = XOpenDisplay(NULL);
    if (!d) { pthread_mutex_lock(&g_mu); snprintf(to, (size_t)room, "%s", g_clip); pthread_mutex_unlock(&g_mu); return *to != 0; }
    XSetErrorHandler(quiet); *to = 0;
    const Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 1, 1, 0, 0, 0); const Atom into = XInternAtom(d, "SM64DS_CLIP", 0);
    XConvertSelection(d, XInternAtom(d, "CLIPBOARD", 0), XInternAtom(d, "UTF8_STRING", 0), into, w, CurrentTime); XFlush(d);
    int kind = SelectionNotify; XEvent e;
    for (int i = 0; i < 50; ++i) {                                          /* half a second at most: the other program may hang */
        if (!XCheckIfEvent(d, &e, of_type, (XPointer)&kind)) { struct pollfd p = {ConnectionNumber(d), POLLIN, 0}; poll(&p, 1, 10); continue; }
        Atom type; int bits; unsigned long n = 0, more; unsigned char *got = NULL;
        if (e.xselection.property && !XGetWindowProperty(d, w, into, 0, room / 4, 1, AnyPropertyType, &type, &bits, &n, &more, &got) && got && bits == 8)
            snprintf(to, (size_t)room, "%.*s", (int)n, got);
        if (got) XFree(got);
        break;
    }
    XCloseDisplay(d);
    return *to != 0;
}

#ifdef TEST
#undef NDEBUG
#include <assert.h>
#include <stdlib.h>
int main(void)
{
    char s[64];
    assert(!clip_get(s, sizeof s));
    clip_put("ABC-123"); assert(clip_get(s, sizeof s) && !strcmp(s, "ABC-123"));
    clip_put("second"); assert(clip_get(s, sizeof s) && !strcmp(s, "second"));
    char t[8]; clip_put("longer than the room"); assert(clip_get(t, sizeof t) && strlen(t) < 8);
    unsetenv("DISPLAY"); assert(clip_get(s, sizeof s) && !strcmp(s, "longer than the room"));
    puts("clip: good");
}
#endif
