/* port/wasm/host_frame/xr.c -- the game in the headset (OpenXR, SteamVR on the Steam Frame).
 *
 * Two threads: the module's makes pictures at its own pace, the one here answers the headset at every refresh with
 * the newest of them, so a slow game tick never holds the view up. A level (vr.c) is all around the player, its 2D
 * a panel that comes along; a cutscene is a screen with depth; the rest is a flat screen in the room. The right
 * controller points at the screen or the panel, its grip is the stylus. */
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gx_vk.h"
#include "host.h"
#include "vr.h"
#include "vr_view.h"
#include "keys.h"
#include "xr.h"

#define XR_USE_GRAPHICS_API_VULKAN
#define XR_NO_PROTOTYPES
#ifdef __ANDROID__
#include <jni.h>
#define XR_USE_PLATFORM_ANDROID
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define SCREEN_W 1440              /* the module's window, 4:3 like a DS screen */
#define SCREEN_H 1080
#define SCREEN_FAR 3.0f            /* metres */
#define SCREEN_WIDE 3.6f
#define PANEL_FAR 2.0f             /* the panel with a level's 2D */
#define PANEL_WIDE 2.2f
#define HOLD_RECENTRE 1.0          /* seconds on the View button */
#define EYES_OVER_GROUND 0.6f      /* metres: softly up to there */
#define EYES_AT_LEAST 0.3f         /* at once */

#define FUNCTIONS(X) X(xrEnumerateInstanceExtensionProperties) X(xrCreateInstance)
#define INSTANCE_FUNCTIONS(X) X(xrDestroyInstance) X(xrGetInstanceProperties) X(xrPollEvent) X(xrResultToString) X(xrStringToPath) X(xrGetSystem) \
    X(xrGetSystemProperties) X(xrEnumerateEnvironmentBlendModes) X(xrCreateSession) X(xrDestroySession) X(xrBeginSession) X(xrEndSession) X(xrRequestExitSession) \
    X(xrCreateReferenceSpace) X(xrEnumerateViewConfigurationViews) X(xrLocateViews) X(xrCreateActionSpace) X(xrLocateSpace) X(xrWaitFrame) X(xrBeginFrame) X(xrEndFrame) \
    X(xrEnumerateSwapchainFormats) X(xrCreateSwapchain) X(xrDestroySwapchain) X(xrEnumerateSwapchainImages) \
    X(xrAcquireSwapchainImage) X(xrWaitSwapchainImage) X(xrReleaseSwapchainImage) X(xrCreateActionSet) X(xrCreateAction) \
    X(xrSuggestInteractionProfileBindings) X(xrGetCurrentInteractionProfile) X(xrPathToString) X(xrAttachSessionActionSets) X(xrSyncActions) X(xrGetActionStateBoolean) \
    X(xrGetActionStateFloat) X(xrGetActionStateVector2f) X(xrGetActionStatePose) X(xrApplyHapticFeedback) \
    X(xrGetVulkanGraphicsRequirements2KHR) X(xrCreateVulkanInstanceKHR) X(xrGetVulkanGraphicsDevice2KHR) X(xrCreateVulkanDeviceKHR)
#define OPTIONAL_FUNCTIONS(X) X(xrEnumerateDisplayRefreshRatesFB) X(xrRequestDisplayRefreshRateFB) X(xrGetDisplayRefreshRateFB) \
    X(xrCreateFoveationProfileFB) X(xrUpdateSwapchainFB) X(xrGetFoveationEyeTrackedStateMETA)
#define DECLARE(f) static PFN_##f f;
FUNCTIONS(DECLARE) INSTANCE_FUNCTIONS(DECLARE) OPTIONAL_FUNCTIONS(DECLARE)
static PFN_xrGetInstanceProcAddr get_proc;

static XrInstance g_inst_xr;
static XrSystemId g_sys;
static XrSession g_session;
static XrSpace g_local, g_head;
static int g_state;                /* 0 not tried, 1 on, -1 none */
static pthread_t g_thread;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;     /* everything the two threads share, below */

static int g_quit, g_running, g_focused, g_was_focused;
static struct { uint32_t m, w, l; } g_ev[64];
static unsigned g_ev_in, g_ev_out;
static int g_pen;
static CoopPad g_pad;

static const char *name_of(XrResult r)
{
    static __thread char b[XR_MAX_RESULT_STRING_SIZE];
    if (!g_inst_xr || !xrResultToString || XR_FAILED(xrResultToString(g_inst_xr, r, b))) snprintf(b, sizeof b, "%d", (int)r);
    return b;
}
static int ok_(XrResult r, const char *what)
{
    if (XR_SUCCEEDED(r)) return 1;
    host_log("[xr] %s: %s\n", what, name_of(r));
    return 0;
}
#define OK(x) ok_(x, #x)
static double now_s(void) { return (double)host_clock_ns(0) * 1e-9; }

/* ---------------------------------------------------------------------- a little geometry */
static XrVector3f add(XrVector3f a, XrVector3f b) { return (XrVector3f){a.x + b.x, a.y + b.y, a.z + b.z}; }
static XrVector3f sub(XrVector3f a, XrVector3f b) { return (XrVector3f){a.x - b.x, a.y - b.y, a.z - b.z}; }
static XrVector3f turn(XrQuaternionf q, XrVector3f v)
{
    const XrVector3f t = {2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
    return (XrVector3f){v.x + q.w * t.x + q.y * t.z - q.z * t.y, v.y + q.w * t.y + q.z * t.x - q.x * t.z, v.z + q.w * t.z + q.x * t.y - q.y * t.x};
}
/* the turning that brings the first two axes there (both of length 1, square to each other) */
static XrQuaternionf vr_turn_of(const float x[3], const float y[3])
{
    const float z[3] = {x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    const XrQuaternionf q = {copysignf(sqrtf(fmaxf(0, 1 + x[0] - y[1] - z[2])) / 2, y[2] - z[1]), copysignf(sqrtf(fmaxf(0, 1 - x[0] + y[1] - z[2])) / 2, z[0] - x[2]),
                             copysignf(sqrtf(fmaxf(0, 1 - x[0] - y[1] + z[2])) / 2, x[1] - y[0]), sqrtf(fmaxf(0, 1 + x[0] + y[1] + z[2])) / 2};
    return q;
}
static XrQuaternionf inverse(XrQuaternionf q) { return (XrQuaternionf){-q.x, -q.y, -q.z, q.w}; }
#define NOWHERE ((XrPosef){{0, 0, 0, 1}, {0, 0, 0}})

static XrPosef g_base = {{0, 0, 0, 1}, {0, 0, 0}};     /* where the player sat down: the head's place and heading, level */
static int g_based;                /* 1: from a place the runtime only remembers, 2: it sees the turning, 3: the place too */
static XrTime g_moved;             /* the player recentred in SteamVR: from then on */
static XrPosef from_base(float x, float y, float z) { return (XrPosef){g_base.orientation, add(g_base.position, turn(g_base.orientation, (XrVector3f){x, y, z}))}; }

static int g_room;                 /* the headset can show the room behind the picture */
static double g_veil;              /* when the player was last put somewhere else: the picture comes up out of black */
static XrSpaceLocationFlags g_located;      /* the last one's */
/* SM64_HOST_HEAD="SECONDS:DEGREES ...", a test aid: the player's head turns like this from the start, to the left above 0, and all of it is seen (a dark room is not) */
static int head_played(XrPosef *p)
{
    static const char *at;
    static double from;
    if (!at) { at = getenv("SM64_HOST_HEAD"); if (!at) at = ""; from = now_s(); }
    float t0 = 0, a0 = 0, t1, a1, yaw = 0;
    const float now = (float)(now_s() - from);
    int n, any = 0;
    for (const char *c = at; sscanf(c, "%f:%f%n", &t1, &a1, &n) == 2; c += n, t0 = t1, a0 = a1, any = 1)
        if (!any || now >= t1) yaw = a1;
        else if (now > t0) yaw = a0 + (a1 - a0) * (now - t0) / (t1 - t0);
    yaw /= 57.29578f;
    if (any) *p = (XrPosef){{0, sinf(yaw / 2), 0, cosf(yaw / 2)}, {0, 0, 0}};
    return any;
}
static int located(XrSpace s, XrTime t, XrPosef *p)
{
    if (s == g_head && head_played(p)) { g_located = 15; return 1; }
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    XrSpaceLocation l = {XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(s, g_local, t, &l)) || (l.locationFlags & need) != need) return 0;
    *p = l.pose;
    g_located = l.locationFlags;
    return 1;
}

/* SM64_HOST_XR_AWAKE=1, a test aid: nobody wears the headset. The game goes on all the same, and what should be in
   front of the player is put in front of the headset however it lies, so that a capture shows it. */
static int unworn(void)
{
    static int is = -1;
    if (is < 0) { const char *e = getenv("SM64_HOST_XR_AWAKE"); is = e && *e == '1'; }
    return is;
}

static int laid(void) { XrPosef h; return unworn() && !head_played(&h); }      /* no head to go by, not even a played one */

static void recentre(XrTime t, int again)
{
    XrPosef h;
    if (!located(g_head, t, &h)) return;
    /* a headset that lay still says where it was last, as valid, for some seconds: that will do until it sees again */
    const int now = 1 + !!(g_located & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT) + !!(g_located & XR_SPACE_LOCATION_POSITION_TRACKED_BIT);
    if (now <= g_based && !again) return;
    const XrVector3f f = turn(h.orientation, (XrVector3f){0, 0, -1});
    /* looking straight up or down has no heading: the top of the head has one then */
    const XrVector3f u = turn(h.orientation, (XrVector3f){0, f.y > 0 ? -1.0f : 1.0f, 0});
    const int level = f.x * f.x + f.z * f.z > 0.05f;
    const float yaw = level ? atan2f(-f.x, -f.z) : atan2f(-u.x, -u.z);
    g_base.orientation = (XrQuaternionf){0, sinf(yaw / 2), 0, cosf(yaw / 2)};
    g_base.position = h.position;
    g_based = now;
    host_log("[xr] centre: head at %.2f %.2f %.2f looks %.0f degrees up, heading %.0f%s\n", h.position.x, h.position.y, h.position.z,
             asinf(fminf(fmaxf(f.y, -1), 1)) * 57.29578f, yaw * 57.29578f, now < 2 ? ", remembered" : now < 3 ? ", turning seen" : "");
    if (laid()) g_base = h;
}

/* The launcher's screen, the game and that screen again are one place to the player, but three programs: each leaves in SM64DS_SCREEN (screen.sh) where that was */
static const char *place_file(void)
{
    static char at[300];
    const char *d = getenv("SM64DS_SCREEN");
    if (!d || *d != '/') return NULL;
    snprintf(at, sizeof at, "%s/place", d);
    return at;
}
static void place_leave(void)
{
    const char *at = place_file();
    FILE *f = at && g_based == 3 ? fopen(at, "w") : NULL;
    if (!f) return;
    const XrVector3f a = turn(g_base.orientation, (XrVector3f){0, 0, -1});
    fprintf(f, "%f %f %f %f\n", g_base.position.x, g_base.position.y, g_base.position.z, atan2f(-a.x, -a.z));
    fclose(f);
}
static float heading_of(const XrPosef *h) { const XrVector3f f = turn(h->orientation, (XrVector3f){0, 0, -1}); return atan2f(-f.x, -f.z); }
/* The first seconds, instead of where the head happened to look at the start: the place that was left, if the player is still there; or ahead as they last set it
   in SteamVR (the origin of LOCAL), if that is about where they look; or where they look once they look somewhere */
static void settle(XrTime t, double now)
{
    static int done;
    static VrCalm calm;
    XrPosef h;
    if (done || !g_focused || g_based < 3 || !located(g_head, t, &h)) return;
    const char *at = calm.from ? NULL : place_file();
    FILE *f = at ? fopen(at, "r") : NULL;
    XrVector3f p; float yaw;
    const int left = f && fscanf(f, "%f %f %f %f", &p.x, &p.y, &p.z, &yaw) == 4;
    if (f) fclose(f);
    if (left && hypotf(h.position.x - p.x, h.position.z - p.z) < 0.6f && fabsf(h.position.y - p.y) < 0.3f && fabsf(remainderf(heading_of(&h) - yaw, 6.2831853f)) < 1.05f) {
        g_base = (XrPosef){{0, sinf(yaw / 2), 0, cosf(yaw / 2)}, p};
        host_log("[xr] centre: where the player was, %.2f %.2f %.2f heading %.0f; the head looks to %.0f\n", p.x, p.y, p.z, yaw * 57.29578f, heading_of(&h) * 57.29578f);
        done = 1;
    } else if (laid()) done = 1;
    else if (fabsf(heading_of(&h)) < 0.6f && hypotf(h.position.x, h.position.z) < 0.6f) {
        if (fabsf(heading_of(&g_base)) > 0.09f) g_veil = now;
        g_base.orientation = NOWHERE.orientation;
        host_log("[xr] centre: ahead as in SteamVR; the head looks to %.0f\n", heading_of(&h) * 57.29578f);
        done = 1;
    }
    else if (vr_calm(&calm, heading_of(&h), now)) {
        done = 1;
        if (fabsf(remainderf(heading_of(&h) - heading_of(&g_base), 6.2831853f)) > 0.09f) { recentre(t, 1); g_veil = now; }
    }
}

/* The player comes to sit where they are now: when a level starts, and when they have been well away from their place for a
   while (the headset was still in the hand at the start, or they stood up). Inside a level the heading stays theirs. */
static void centre_keep(XrTime t, int kind, double now)
{
    static int flat = 1;
    static double off_since;
    XrPosef h;
    if (kind == VR_FLAT) flat = 1;
    if (laid() || !g_focused || g_based < 3 || !located(g_head, t, &h)) { off_since = 0; return; }
    const XrVector3f d = sub(h.position, g_base.position), f = turn(inverse(g_base.orientation), turn(h.orientation, (XrVector3f){0, 0, -1}));
    const float turned = fabsf(atan2f(-f.x, -f.z));
    const int off = hypotf(d.x, d.z) > 0.6f || fabsf(d.y) > 0.3f || (kind == VR_FLAT && turned > 0.6f && fabsf(f.y) < 0.8f);
    if (!off) off_since = 0;
    else if (!off_since) off_since = now;
    if (!(kind == VR_PLAY && flat) && !(off && now - off_since > 1.5)) return;
    const XrQuaternionf was = g_base.orientation;
    recentre(t, 1);
    if (kind != VR_FLAT && (!flat || turned < 0.6f)) g_base.orientation = was;      /* a level opens where the screen stood, not where they glance */
    host_log("[xr] centre: ahead is %.0f\n", heading_of(&g_base) * 57.29578f);
    if (kind == VR_PLAY) flat = 0;
    off_since = 0;
    g_veil = now;
}

/* What the player sets by hand, in metres above the game's camera: View held and the right stick up or down. */
static float g_height;
/* and what is on the keyboard's last row; a press takes the next one */
static const struct { const char *is, *say[7]; int n, of[7]; } g_choice[4] = {
    {"View", {"game", "table", "Mario"}, 3, {VR_RIDE, VR_TABLE, VR_MARIO}}, {"Turn", {"smooth", "30", "45"}, 3, {0, 30, 45}},
    {"Edges", {"clear", "dark", "darker"}, 3, {0, 1, 2}}, {"World", {"100%", "125%", "150%", "200%", "50%", "75%"}, 6, {100, 125, 150, 200, 50, 75}}};
static int *wish_at(int i) { return i == 0 ? &vr_wish.view : i == 1 ? &vr_wish.turn : i == 2 ? &vr_wish.edges : &vr_wish.size; }
static void wish_say(void)                  /* what is not on the list becomes the first of it */
{
    for (int i = 0; i < 4; ++i) {
        int k = 0;
        while (k < g_choice[i].n && g_choice[i].of[k] != *wish_at(i)) ++k;
        if (k == g_choice[i].n) k = 0;
        *wish_at(i) = g_choice[i].of[k];
        snprintf(keys_say[i], sizeof keys_say[i], "%s: %s", g_choice[i].is, g_choice[i].say[k]);
    }
}
static void wish_next(int i)
{
    int k = 0;
    while (k < g_choice[i].n - 1 && g_choice[i].of[k] != *wish_at(i)) ++k;
    *wish_at(i) = g_choice[i].of[(k + 1) % g_choice[i].n];
    wish_say();
    host_log("[xr] %s\n", keys_say[i]);
}
static const char *height_file(void)
{
    static char p[512];
    const char *c = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    snprintf(p, sizeof p, "%s%s/sm64ds-vr.txt", c ? c : h ? h : ".", c ? "" : "/.config");
    return p;
}
static void height_load(void)
{
    FILE *f = fopen(height_file(), "r");
    float v = 0;
    VrWish w = vr_wish;
    if (f && fscanf(f, "height %f", &v) == 1 && v >= -1.5f && v <= 3) g_height = v;
    if (f && fscanf(f, " view %d turn %d edges %d size %d", &w.view, &w.turn, &w.edges, &w.size) == 4) vr_wish = w;
    const char *e = getenv("SM64_HOST_VR_WISH");       /* a test aid, as in vr.c */
    if (e) sscanf(e, "%d,%d,%d,%d", &vr_wish.view, &vr_wish.turn, &vr_wish.edges, &vr_wish.size);
    wish_say();
    if (f) fclose(f);
}
static void height_save(void)
{
    FILE *f = fopen(height_file(), "w");
    if (!f) { host_log("[xr] the height can't be kept: %s\n", height_file()); return; }
    fprintf(f, "height %.2f\nview %d turn %d edges %d size %d\n", g_height, vr_wish.view, vr_wish.turn, vr_wish.edges, vr_wish.size);
    fclose(f);
}

/* --------------------------------------------------------------------------- swapchains */
typedef struct {
    XrSwapchain sc;
    uint32_t w, h, n, layers, at;  /* at: the image taken last */
    XrSwapchainImageVulkanKHR *img;
} Chain;

static void chain_free(Chain *c)
{
    if (c->sc) { gx_vk_lock(); xrDestroySwapchain(c->sc); gx_vk_unlock(); }
    free(c->img);
    memset(c, 0, sizeof *c);
}

/* maps: room for one density map an image, or NULL */
static int g_rgba;                                      /* the runtime has no pictures with blue first, which is how the game's are */
static void order_pick(void)
{
    int64_t f[64];
    uint32_t n = 0;
    int bgra = 0, rgba = 0;
    if (!OK(xrEnumerateSwapchainFormats(g_session, 64, &n, f))) return;
    for (uint32_t i = 0; i < n; ++i) { bgra |= f[i] == VK_FORMAT_B8G8R8A8_SRGB; rgba |= f[i] == VK_FORMAT_R8G8B8A8_SRGB; }
    g_rgba = rgba && (!bgra || getenv("SM64_HOST_XR_TOUCH"));
    if (g_rgba) host_log("[xr] pictures with red first\n");
}
static int chain_make_maps(Chain *c, uint32_t w, uint32_t h, uint32_t layers, VkFormat f, XrSwapchainUsageFlags use, XrSwapchainImageFoveationVulkanFB *maps, uint32_t room)
{
    memset(c, 0, sizeof *c);
    XrSwapchainCreateInfo ci = {XR_TYPE_SWAPCHAIN_CREATE_INFO, .usageFlags = use, .format = g_rgba && f == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_R8G8B8A8_SRGB : f, .sampleCount = 1, .width = w, .height = h,
                                .faceCount = 1, .arraySize = layers, .mipCount = 1};
    XrSwapchainCreateInfoFoveationFB fi = {XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB, .flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB};
    if (maps) ci.next = &fi;
    gx_vk_lock();                                      /* the runtime uses the queue in all three */
    XrResult r = xrCreateSwapchain(g_session, &ci, &c->sc);
    if (XR_SUCCEEDED(r)) r = xrEnumerateSwapchainImages(c->sc, 0, &c->n, NULL);
    c->img = calloc(c->n + 1, sizeof *c->img);
    for (uint32_t i = 0; i < c->n; ++i) c->img[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
    for (uint32_t i = 0; maps && i < c->n && i < room; ++i) { maps[i] = (XrSwapchainImageFoveationVulkanFB){XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB}; c->img[i].next = &maps[i]; }
    if (XR_SUCCEEDED(r)) r = xrEnumerateSwapchainImages(c->sc, c->n, &c->n, (XrSwapchainImageBaseHeader *)c->img);
    gx_vk_unlock();
    if (!ok_(r, "xrCreateSwapchain")) { chain_free(c); return 0; }
    c->w = w; c->h = h; c->layers = layers;
    return 1;
}
static int chain_make(Chain *c, uint32_t w, uint32_t h, uint32_t layers, VkFormat f, XrSwapchainUsageFlags use) { return chain_make_maps(c, w, h, layers, f, use, NULL, 0); }

static VkImage chain_take(Chain *c)
{
    uint32_t i;
    XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, .timeout = XR_INFINITE_DURATION};
    gx_vk_lock();
    XrResult r = xrAcquireSwapchainImage(c->sc, NULL, &i);
    gx_vk_unlock();
    if (!ok_(r, "xrAcquireSwapchainImage") || !OK(xrWaitSwapchainImage(c->sc, &wi))) return VK_NULL_HANDLE;
    c->at = i;
    return c->img[i].image;
}
static void chain_give(Chain *c)
{
    gx_vk_lock();
    XrResult r = xrReleaseSwapchainImage(c->sc, NULL);
    gx_vk_unlock();
    ok_(r, "xrReleaseSwapchainImage");
}

/* --------------------------------------------------------------------- frames on the chip */
static VkCommandPool g_pool;
static VkCommandBuffer g_cb[GX_FRAMES];
static VkFence g_fence[GX_FRAMES];
static VkQueryPool g_ticks;         /* three times for every frame: start, pictures copied, eyes drawn */
static int g_ticked[GX_FRAMES];
static double g_gpu[2], g_gpu_top, g_tick_ms;
static int g_at;                   /* the frame being made */

static void ticked(int i)
{
    vkCmdWriteTimestamp(g_cb[g_at], i ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_ticks, 3 * (uint32_t)g_at + (uint32_t)i);
    g_ticked[g_at] = i;
}
/* what the chip needed for the frame whose fence has just been waited for, in ms; 0: not known */
static double ticks_read(void)
{
    uint64_t t[3];
    if (g_ticked[g_at] != 2 || vkGetQueryPoolResults(g_vk.dev, g_ticks, 3 * (uint32_t)g_at, 3, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT)) return 0;
    g_ticked[g_at] = 0;
    const double copy = (double)(t[1] - t[0]) * g_tick_ms, eyes = (double)(t[2] - t[1]) * g_tick_ms;
    g_gpu[0] += copy;
    g_gpu[1] += eyes;
    if (copy + eyes > g_gpu_top) g_gpu_top = copy + eyes;
    return copy + eyes;
}

static VkCommandBuffer frame_open(void)
{
    static VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkResetCommandBuffer(g_cb[g_at], 0);
    vkBeginCommandBuffer(g_cb[g_at], &bi);
    vkCmdResetQueryPool(g_cb[g_at], g_ticks, 3 * (uint32_t)g_at, 3);
    ticked(0);
    return g_cb[g_at];
}
static void frame_send(void)
{
    vkEndCommandBuffer(g_cb[g_at]);
    vkResetFences(g_vk.dev, 1, &g_fence[g_at]);
    gx_vk_submit(g_cb[g_at], VK_NULL_HANDLE, VK_NULL_HANDLE, g_fence[g_at]);
}

/* ------------------------------------------------------------------- the module's pictures */
typedef struct { GxBuffer buf; int w, h, dst[4], state, frame, over, bands, band[16][2]; unsigned serial; } Shot;   /* serial: the panel's goes up with this picture (vr.h); band: its rows with something in them */
enum { S_FREE, S_FILL, S_READY, S_GPU };
static Shot g_shot[2 * (GX_FRAMES + 3) + 6];       /* the panel has one for every picture that waits */
static Chain g_screen, g_over, g_dot, g_beam;
static int g_screen_dst[4], g_over_dst[4];           /* the second under g_lock */

static void px_copy(uint32_t *to, const uint32_t *from, size_t n)
{
    if (!g_rgba) { memcpy(to, from, 4 * n); return; }
    for (size_t i = 0; i < n; ++i) { const uint32_t v = from[i]; to[i] = (v & 0xFF00FF00u) | (v & 255) << 16 | (v >> 16 & 255); }
}
static int shot_put(const uint8_t *row0, int64_t stride, const uint32_t *const *row, int w, int h, const int *dst, unsigned serial)
{
    const int over = row != NULL;
    Shot *s = NULL;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < sizeof g_shot / sizeof *g_shot; ++i)
        if ((!over && g_shot[i].state == S_READY && !g_shot[i].over) || (!s && g_shot[i].state == S_FREE)) s = &g_shot[i];   /* one never shown is out of date */
    for (size_t i = 0; !s && i < sizeof g_shot / sizeof *g_shot; ++i) if (over && g_shot[i].state == S_READY && g_shot[i].over) s = &g_shot[i];
    if (s) s->state = S_FILL;
    pthread_mutex_unlock(&g_lock);
    if (!s) return 0;
    const VkDeviceSize need = 4ull * (uint32_t)w * (uint32_t)h;
    if (s->buf.size < need) {
        gx_buffer_free(&s->buf);
        gx_buffer(&s->buf, need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    }
    uint32_t *to = s->buf.at;
    s->bands = 0;
    for (int y = 0; y < h; ++y, to += w) {
        if (!over) { px_copy(to, (const uint32_t *)(row0 + y * stride), (size_t)w); continue; }
        if (!row[y]) continue;
        int *b = s->bands ? s->band[s->bands - 1] : NULL;
        if (b && (y - b[1] < 8 || s->bands == 16)) memset(to - (y - b[1]) * w, 0, 4u * (uint32_t)w * (uint32_t)(y - b[1]));
        else { b = s->band[s->bands++]; b[0] = y; }
        px_copy(to, row[y], (size_t)w);
        b[1] = y + 1;
    }
    s->w = w;
    s->h = h;
    s->over = over;
    s->serial = serial;
    if (dst) memcpy(s->dst, dst, sizeof s->dst);
    pthread_mutex_lock(&g_lock);
    s->state = S_READY;
    pthread_mutex_unlock(&g_lock);
    return 1;
}
void xr_picture(const uint8_t *row0, int64_t stride, int w, int h, const int dst[4]) { shot_put(row0, stride, NULL, w, h, dst, 0); }
int xr_overlay(const uint32_t *const *row, int w, int h, unsigned serial) { return shot_put(NULL, 0, row, w, h, NULL, serial); }
void xr_overlay_at(const int32_t dst[4])
{
    pthread_mutex_lock(&g_lock);
    memcpy(g_over_dst, dst, sizeof g_over_dst);
    pthread_mutex_unlock(&g_lock);
}

static void copy_to(VkCommandBuffer cb, VkBuffer from, VkImage to, uint32_t w, uint32_t h)
{
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    gx_barrier(cb, to, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(cb, from, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    gx_barrier(cb, to, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}

static void bands_to(VkCommandBuffer cb, const Shot *s, VkImage to)
{
    static const VkClearColorValue none;
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkBufferImageCopy c[16];
    for (int i = 0; i < s->bands; ++i)
        c[i] = (VkBufferImageCopy){.bufferOffset = 4ull * (uint32_t)s->w * (uint32_t)s->band[i][0], .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageOffset = {0, s->band[i][0], 0}, .imageExtent = {(uint32_t)s->w, (uint32_t)(s->band[i][1] - s->band[i][0]), 1}};
    gx_barrier(cb, to, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdClearColorImage(cb, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &none, 1, &all);
    gx_barrier(cb, to, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (s->bands) vkCmdCopyBufferToImage(cb, s->buf.buf, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)s->bands, c);
    gx_barrier(cb, to, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}

/* the newest picture onto the screen, or the 2D of picture `serial` onto the panel, if there is one it doesn't show yet */
static void shot_take(VkCommandBuffer cb, Chain *c, int over, unsigned serial, int *took)
{
    Shot *s = NULL;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < sizeof g_shot / sizeof *g_shot; ++i) {
        Shot *o = &g_shot[i];
        if (o->state != S_READY || o->over != over || (over && (int)(o->serial - serial) > 0)) continue;
        if (s && (int)(o->serial - s->serial) <= 0) { o->state = S_FREE; continue; }
        if (s) s->state = S_FREE;
        s = o;
    }
    if (s) { s->state = S_GPU; s->frame = g_at; }
    pthread_mutex_unlock(&g_lock);
    if (!s) return;
    if (c->w != (uint32_t)s->w || c->h != (uint32_t)s->h) {
        gx_vk_lock();
        vkQueueWaitIdle(g_vk.queue);
        gx_vk_unlock();
        chain_free(c);
        if (!chain_make(c, (uint32_t)s->w, (uint32_t)s->h, 1, VK_FORMAT_B8G8R8A8_SRGB, XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT)) return;
        host_log("[xr] %s: pictures of %dx%d\n", over ? "panel" : "screen", s->w, s->h);
    }
    if (!over) memcpy(g_screen_dst, s->dst, sizeof g_screen_dst);
    const VkImage to = chain_take(c);
    if (!to) return;
    if (over) bands_to(cb, s, to);
    else copy_to(cb, s->buf.buf, to, c->w, c->h);
    *took = 1;
}

/* ----------------------------------------------------------------------------- the eyes */
/* The game's colours are blended as they are, not as light: the chip draws through a view that knows of no sRGB. */
#define EYE_FORMAT (g_rgba ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM)
#define EYE_SAMPLES VK_SAMPLE_COUNT_4_BIT
typedef struct { Chain c; VkImageView view[8], map[8]; GxImage soft, depth; } Eyes;
static Eyes g_eyes, g_cinema;      /* what is around the player; the screen with depth */

/* Full sharpness where the player looks, less towards the edges. The runtime keeps the maps, from the headset's eye tracking if it may. */
static int g_can_fov, g_can_gaze, g_tight;
static XrFoveationProfileFB g_fov[2];                       /* the usual one, and with coarser edges: g_tight */
#define FOV_SIZE 1.25f                                      /* so the middle has more points than the display: it is spread there by the lenses */

/* A busy place gets fewer points instead of missed pictures: down at once, up again when there is plenty of time left. First at the edges;
   the whole picture last, as the maps are for its full size: the sharp part is off then. */
static float g_scale = 1;
static uint32_t eye_size(uint32_t full) { return (uint32_t)((float)full * g_scale) & ~7u; }
static void scale_keep(double ms, double period)
{
    static double mean;
    static int calm;
    if (ms <= 0) return;
    mean = mean ? mean + (ms - mean) * 0.2 : ms;
    if (g_fov[0] && mean > 0.72 * period && !g_tight) {
        g_tight = 1;
        mean = 0.4 * period;
        calm = 0;
    } else if (g_tight && g_scale == 1) {
        if (mean > 0.72 * period) { g_scale = 0.9f; mean = 0.6 * period; }
        calm = mean < 0.4 * period ? calm + 1 : 0;
        if (calm > 1200) g_tight = calm = 0;
    } else if (mean > 0.72 * period) {
        g_scale = fmaxf(0.6f, g_scale * (float)sqrt(0.62 * period / mean));
        mean = 0.62 * period;
        calm = 0;
    } else if (mean > 0.55 * period / (1 + 0.1 / g_scale)) calm = 0;
    else if (++calm > 120 && g_scale < 1) { g_scale = fminf(1, g_scale + 0.05f); calm = 60; }
}

static void fov_make(void)
{
    if (!g_can_fov || !g_vk.density || !xrCreateFoveationProfileFB || !xrUpdateSwapchainFB) return;
    XrSystemFoveationEyeTrackedPropertiesMETA gp = {XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META};
    XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES, .next = &gp};
    if (g_can_gaze && (XR_FAILED(xrGetSystemProperties(g_inst_xr, g_sys, &sp)) || !gp.supportsFoveationEyeTracked)) g_can_gaze = 0;
    const char *e = getenv("SM64_HOST_XR_FOV");         /* a test aid: 0 none */
    if (e && *e == '0') return;
    XrFoveationEyeTrackedProfileCreateInfoMETA gi = {XR_TYPE_FOVEATION_EYE_TRACKED_PROFILE_CREATE_INFO_META};
    XrFoveationLevelProfileCreateInfoFB li = {XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB, .next = g_can_gaze ? &gi : NULL};
    XrFoveationProfileCreateInfoFB pi = {XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB, .next = &li};
    for (int i = 1; i >= 0; --i) {
        li.level = i ? XR_FOVEATION_LEVEL_HIGH_FB : XR_FOVEATION_LEVEL_MEDIUM_FB;
        if (!OK(xrCreateFoveationProfileFB(g_session, &pi, &g_fov[i]))) { g_fov[0] = XR_NULL_HANDLE; return; }
    }
}

static const char *look_at(float *after);
static int eyes_make(Eyes *e, uint32_t w, uint32_t h)
{
    const XrSwapchainUsageFlags use = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
        (look_at(&(float){0}) ? XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT : 0);
    XrSwapchainImageFoveationVulkanFB maps[8] = {{XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB}};
    int sharp = 0;
    if (e == &g_eyes && g_fov[0]) {
        const uint32_t fw = (uint32_t)((float)w * FOV_SIZE) & ~7u, fh = (uint32_t)((float)h * FOV_SIZE) & ~7u;
        sharp = chain_make_maps(&e->c, fw, fh, 2, VK_FORMAT_B8G8R8A8_SRGB, use, maps, 8);
        for (uint32_t i = 0; sharp && i < e->c.n && i < 8; ++i) sharp = maps[i].image != VK_NULL_HANDLE;
        if (sharp) { w = fw; h = fh; } else { chain_free(&e->c); g_fov[0] = XR_NULL_HANDLE; }
    }
    if (!e->c.sc && !chain_make(&e->c, w, h, 2, VK_FORMAT_B8G8R8A8_SRGB, use)) return 0;
    if (e->c.n > sizeof e->view / sizeof *e->view) return 0;
    for (uint32_t i = 0; i < e->c.n; ++i) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = e->c.img[i].image, .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                    .format = EYE_FORMAT, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2}};
        if (vkCreateImageView(g_vk.dev, &vi, NULL, &e->view[i])) return 0;
        if (!sharp) continue;
        vi.image = maps[i].image;
        vi.format = VK_FORMAT_R8G8_UNORM;
        if (vkCreateImageView(g_vk.dev, &vi, NULL, &e->map[i])) return 0;
    }
    if (e == &g_eyes) {
        if (e->map[0]) host_log("[xr] sharpest where you look: maps of %ux%u, %s\n", maps[0].width, maps[0].height, g_can_gaze ? "with the eyes" : "always the middle");
        else host_log("[xr] sharp everywhere\n");
    }
    gx_image(&e->soft, w, h, 1, 2, EYE_FORMAT, EYE_SAMPLES, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    gx_image(&e->depth, w, h, 1, 2, GX_DEPTH, EYE_SAMPLES, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    host_log("[xr] eyes: %ux%u each\n", w, h);
    return 1;
}

/* SM64_HOST_XR_SHOT=SECONDS:FILE.ppm: what the eyes get so long after the first level picture, left and right, at half size. For tests and reports: not every headset lets others look */
static GxBuffer g_look;
static const char *look_at(float *after)
{
    static const char *e;
    static float t;
    if (!e) { const char *v = getenv("SM64_HOST_XR_SHOT"), *c = v ? strchr(v, ':') : NULL; e = c ? c + 1 : ""; t = c ? strtof(v, NULL) : 0; }
    *after = t;
    return *e ? e : NULL;
}
static void look_take(VkCommandBuffer cb, VkImage img, uint32_t w, uint32_t h)
{
    static double from;
    float after;
    if (!look_at(&after) || g_look.at) return;
    if (!from) from = now_s();
    if (now_s() - from < after) return;
    gx_buffer(&g_look, 8ull * w * h, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 2}, .imageExtent = {w, h, 1}};
    gx_barrier(cb, img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_look.buf, 1, &c);
    gx_barrier(cb, img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}
static void look_save(uint32_t w, uint32_t h)
{
    static int done;
    float after;
    if (!g_look.at || done) return;
    done = 1;
    vkWaitForFences(g_vk.dev, 1, &g_fence[g_at], VK_TRUE, UINT64_MAX);
    FILE *f = fopen(look_at(&after), "wb");
    if (!f) { host_log("[xr] the picture cannot be saved\n"); return; }
    fprintf(f, "P6 %u %u 255\n", w / 2 * 2, h / 2);
    for (uint32_t y = 0; y < h / 2; ++y) for (uint32_t x = 0; x < w / 2 * 2; ++x) {
        const uint32_t v = ((const uint32_t *)g_look.at)[(x >= w / 2 ? w * h : 0) + 2 * y * w + 2 * (x % (w / 2))], a = v & 255, g = v >> 8 & 255, b = v >> 16 & 255;
        fputc((int)(g_rgba ? a : b), f); fputc((int)g, f); fputc((int)(g_rgba ? b : a), f);
    }
    fclose(f);
    host_log("[xr] picture saved\n");
}

/* one picture for both eyes: the game's, or without a scene the room around the screen */
static int eyes_draw(VkCommandBuffer cb, Eyes *e, GxScene *scene, const float *clip)
{
    const VkImage img = chain_take(&e->c);
    if (!img) return 0;
    const VkImageView to = e->view[e->c.at];
    if (e->map[e->c.at]) {
        XrSwapchainStateFoveationFB sf = {XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB, .profile = g_fov[g_tight]};
        gx_vk_lock();
        const XrResult r = xrUpdateSwapchainFB(e->c.sc, (XrSwapchainStateBaseHeaderFB *)&sf);
        gx_vk_unlock();
        ok_(r, "xrUpdateSwapchainFB");
        static int seen;
        XrFoveationEyeTrackedStateMETA st = {XR_TYPE_FOVEATION_EYE_TRACKED_STATE_META};
        if (g_can_gaze && !seen && xrGetFoveationEyeTrackedStateMETA && XR_SUCCEEDED(xrGetFoveationEyeTrackedStateMETA(g_session, &st)) &&
            st.flags & XR_FOVEATION_EYE_TRACKED_STATE_VALID_BIT_META) { seen = 1; host_log("[xr] it follows the eyes\n"); }
    }
    gx_barrier(cb, img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (scene) {
        gx_barrier(cb, e->soft.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        gx_barrier(cb, e->depth.img, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        const GxTarget t = {.colour = e->soft.view, .resolve = to, .depth = e->depth.view, .format = EYE_FORMAT, .samples = EYE_SAMPLES,
                            .w = e == &g_eyes ? eye_size(e->c.w) : e->c.w, .h = e == &g_eyes ? eye_size(e->c.h) : e->c.h, .views = 2, .clip = clip, .frame = g_at, .density = e->map[e->c.at]};
        gx_scene_draw(scene, cb, &t);
        if (e == &g_eyes) look_take(cb, img, t.w, t.h);
        return 1;
    }
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = to, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = {0.05f, 0.06f, 0.09f, 1}};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {e->c.w, e->c.h}}, .layerCount = 1, .viewMask = 3, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    vkCmdEndRendering(cb);
    return 1;
}

/* a small picture that never changes, of premultiplied white and black */
static void still_make(Chain *c, uint32_t w, uint32_t h, void (*look)(float x, float y, float *a, float *white))
{
    GxBuffer b;
    if (!chain_make(c, w, h, 1, VK_FORMAT_B8G8R8A8_SRGB, XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT)) return;
    gx_buffer(&b, w * h * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    for (uint32_t i = 0; i < w * h; ++i) {
        float a = 0, white = 0;
        look((float)(i % w) - (float)(w - 1) / 2, (float)(i / w) - (float)(h - 1) / 2, &a, &white);
        const uint32_t v = (uint32_t)(255 * white * a);
        ((uint32_t *)b.at)[i] = (uint32_t)(255 * a) << 24 | v << 16 | v << 8 | v;
    }
    const VkImage to = chain_take(c);
    copy_to(frame_open(), b.buf, to, w, h);
    frame_send();
    vkWaitForFences(g_vk.dev, 1, &g_fence[g_at], VK_TRUE, UINT64_MAX);
    chain_give(c);
    gx_buffer_free(&b);
}
/* where the controller points: a white dot with a dark rim; and the way there from the hand, which fades out before it */
static void dot_look(float x, float y, float *a, float *white) { const float r = hypotf(x, y); *a = fminf(fmaxf(31 - r, 0), 1); *white = fminf(fmaxf(22 - r, 0), 1); }
static void beam_look(float x, float y, float *a, float *white) { *a = (0.35f + 0.5f * (y + 32) / 64) * fmaxf(0, 1 - fabsf(x) / 8) * fminf(1, (32 - y) / 3); *white = 1; }
static void dot_make(void) { still_make(&g_dot, 64, 64, dot_look); still_make(&g_beam, 16, 64, beam_look); }

/* ------------------------------------------------------------------------ the controllers */
enum { B_A, B_B, B_X, B_Y, B_UP, B_DOWN, B_LEFT, B_RIGHT, B_MENU, B_VIEW, B_LS, B_RS, B_LSTICK, B_RSTICK, B_N };
enum { F_LT, F_RT, F_LG, F_RG, F_N };
static const struct { const char *name, *path; uint32_t x; } g_btn[B_N] = {
    {"a", "/user/hand/right/input/a/click", 0x1000}, {"b", "/user/hand/right/input/b/click", 0x2000},
    {"x", "/user/hand/right/input/x/click", 0x4000}, {"y", "/user/hand/right/input/y/click", 0x8000},
    {"dpad_up", "/user/hand/left/input/dpad_up/click", 1}, {"dpad_down", "/user/hand/left/input/dpad_down/click", 2},
    {"dpad_left", "/user/hand/left/input/dpad_left/click", 4}, {"dpad_right", "/user/hand/left/input/dpad_right/click", 8},
    {"menu", "/user/hand/right/input/menu/click", 0x10}, {"view", "/user/hand/left/input/view/click", 0},   /* on release: buttons_read */
    {"left_shoulder", "/user/hand/left/input/shoulder/click", 0x100}, {"right_shoulder", "/user/hand/right/input/shoulder/click", 0x200},
    {"left_stick_click", "/user/hand/left/input/thumbstick/click", 0x40}, {"right_stick_click", "/user/hand/right/input/thumbstick/click", 0x80}};
static const struct { const char *name, *path; } g_flt[F_N] = {
    {"left_trigger", "/user/hand/left/input/trigger/value"}, {"right_trigger", "/user/hand/right/input/trigger/value"},
    {"left_grip", "/user/hand/left/input/squeeze/value"}, {"right_grip", "/user/hand/right/input/squeeze/value"}};
static XrActionSet g_set;
static XrAction g_abtn[B_N], g_aflt[F_N], g_astick[2], g_aaim[2], g_ahaptic[2], g_ashake, g_amenu;      /* g_amenu: Touch's only menu button, Menu and View in one */
static int g_frame_pads;                /* the runtime knows the Frame's controllers */
static XrSpace g_aim[2];
static int g_hand = 1;               /* the one that points: 0 left, 1 right */

static XrPath path_of(const char *s) { XrPath p = XR_NULL_PATH; xrStringToPath(g_inst_xr, s, &p); return p; }
static XrAction action(const char *name, XrActionType type)
{
    XrActionCreateInfo ci = {XR_TYPE_ACTION_CREATE_INFO, .actionType = type};
    XrAction a = XR_NULL_HANDLE;
    snprintf(ci.actionName, sizeof ci.actionName, "%s", name);
    snprintf(ci.localizedActionName, sizeof ci.localizedActionName, "%s", name);
    OK(xrCreateAction(g_set, &ci, &a));
    return a;
}

static int actions_make(void)
{
    XrActionSetCreateInfo si = {XR_TYPE_ACTION_SET_CREATE_INFO, .actionSetName = "game", .localizedActionSetName = "Game"};
    if (!OK(xrCreateActionSet(g_inst_xr, &si, &g_set))) return 0;
    XrActionSuggestedBinding b[B_N + F_N + 8];
    uint32_t n = 0;
#define BIND(a, p) (b[n++] = (XrActionSuggestedBinding){a, path_of(p)})
    for (int i = 0; i < B_N; ++i) BIND(g_abtn[i] = action(g_btn[i].name, XR_ACTION_TYPE_BOOLEAN_INPUT), g_btn[i].path);
    for (int i = 0; i < F_N; ++i) BIND(g_aflt[i] = action(g_flt[i].name, XR_ACTION_TYPE_FLOAT_INPUT), g_flt[i].path);
    BIND(g_astick[0] = action("left_stick", XR_ACTION_TYPE_VECTOR2F_INPUT), "/user/hand/left/input/thumbstick");
    BIND(g_astick[1] = action("right_stick", XR_ACTION_TYPE_VECTOR2F_INPUT), "/user/hand/right/input/thumbstick");
    BIND(g_aaim[0] = action("left_pointer", XR_ACTION_TYPE_POSE_INPUT), "/user/hand/left/input/aim/pose");
    BIND(g_aaim[1] = action("pointer", XR_ACTION_TYPE_POSE_INPUT), "/user/hand/right/input/aim/pose");
    BIND(g_ahaptic[0] = action("left_rumble", XR_ACTION_TYPE_VIBRATION_OUTPUT), "/user/hand/left/output/haptic");
    BIND(g_ahaptic[1] = action("rumble", XR_ACTION_TYPE_VIBRATION_OUTPUT), "/user/hand/right/output/haptic");
    BIND(g_ashake = action("shake", XR_ACTION_TYPE_VIBRATION_OUTPUT), "/user/hand/right/output/haptic");
    BIND(g_ashake, "/user/hand/left/output/haptic");
    XrInteractionProfileSuggestedBinding sb = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING,
        .interactionProfile = path_of("/interaction_profiles/valve/frame_controller_valve"), .countSuggestedBindings = n, .suggestedBindings = b};
    int known = g_frame_pads && OK(xrSuggestInteractionProfileBindings(g_inst_xr, &sb));
    /* Touch (Quest): the same, but x and y are on the left, there is no d-pad and there are no shoulders */
    XrActionSuggestedBinding q[B_N + F_N + 8];
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i) {
        int k = 0;
        while (k < B_N && g_abtn[k] != b[i].action) ++k;
        if (k == B_X || k == B_Y) q[m++] = (XrActionSuggestedBinding){b[i].action, path_of(k == B_X ? "/user/hand/left/input/x/click" : "/user/hand/left/input/y/click")};
        else if (k == B_N || k == B_A || k == B_B || k == B_LSTICK || k == B_RSTICK) q[m++] = b[i];
    }
    q[m++] = (XrActionSuggestedBinding){g_amenu = action("menu_or_view", XR_ACTION_TYPE_BOOLEAN_INPUT), path_of("/user/hand/left/input/menu/click")};
    sb.interactionProfile = path_of("/interaction_profiles/oculus/touch_controller"); sb.countSuggestedBindings = m; sb.suggestedBindings = q;
    known |= OK(xrSuggestInteractionProfileBindings(g_inst_xr, &sb));
    if (!known) return 0;
    XrActionSpaceCreateInfo pi = {XR_TYPE_ACTION_SPACE_CREATE_INFO, .poseInActionSpace = NOWHERE};
    for (int i = 0; i < 2; ++i) { pi.action = g_aaim[i]; if (!OK(xrCreateActionSpace(g_session, &pi, &g_aim[i]))) return 0; }
    XrSessionActionSetsAttachInfo ai = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, .countActionSets = 1, .actionSets = &g_set};
    return OK(xrAttachSessionActionSets(g_session, &ai));
}

/* which kind of controller the runtime says each hand holds */
static void kind_log(void)
{
    for (int i = 0; i < 2; ++i) {
        XrInteractionProfileState ps = {XR_TYPE_INTERACTION_PROFILE_STATE};
        char kind[XR_MAX_PATH_LENGTH] = "none";
        uint32_t len;
        const XrResult r = xrGetCurrentInteractionProfile(g_session, path_of(i ? "/user/hand/right" : "/user/hand/left"), &ps);
        if (XR_SUCCEEDED(r) && ps.interactionProfile) xrPathToString(g_inst_xr, ps.interactionProfile, sizeof kind, &len, kind);
        host_log("[xr] %s hand: %s (%d)\n", i ? "right" : "left", kind, r);
    }
}

static float flt(XrAction a, int *on)
{
    XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO, .action = a};
    XrActionStateFloat s = {XR_TYPE_ACTION_STATE_FLOAT};
    if (XR_FAILED(xrGetActionStateFloat(g_session, &gi, &s)) || !s.isActive) return 0;
    *on = 1;
    return s.currentState;
}
static int btn(XrAction a, int *on)
{
    XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO, .action = a};
    XrActionStateBoolean s = {XR_TYPE_ACTION_STATE_BOOLEAN};
    if (XR_FAILED(xrGetActionStateBoolean(g_session, &gi, &s)) || !s.isActive) return 0;
    *on = 1;
    return s.currentState != 0;
}
static XrVector2f stick(XrAction a, int *on)
{
    XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO, .action = a};
    XrActionStateVector2f s = {XR_TYPE_ACTION_STATE_VECTOR2F};
    if (XR_FAILED(xrGetActionStateVector2f(g_session, &gi, &s)) || !s.isActive) return (XrVector2f){0, 0};
    *on = 1;
    return s.currentState;
}
static void vibrate(XrAction a, float strength, double seconds)
{
    XrHapticVibration v = {XR_TYPE_HAPTIC_VIBRATION, .duration = (XrDuration)(seconds * 1e9), .frequency = XR_FREQUENCY_UNSPECIFIED, .amplitude = strength};
    XrHapticActionInfo hi = {XR_TYPE_HAPTIC_ACTION_INFO, .action = a};
    xrApplyHapticFeedback(g_session, &hi, (const XrHapticBaseHeader *)&v);
}
static void rumble(float strength, double seconds) { vibrate(g_ahaptic[g_hand], strength, seconds); }
static float g_shake[2];               /* g_lock */
void xr_shake(float strength, float seconds)
{
    pthread_mutex_lock(&g_lock);
    if (strength > g_shake[0]) { g_shake[0] = fminf(strength, 1); g_shake[1] = seconds; }
    pthread_mutex_unlock(&g_lock);
}

/* with g_lock held; a movement replaces the one that still waits */
static void event_put(uint32_t m, uint32_t w, uint32_t l)
{
    const unsigned n = sizeof g_ev / sizeof *g_ev;
    if (m == 0x200 && g_ev_in != g_ev_out && g_ev[(g_ev_in - 1) % n].m == m) --g_ev_in;
    else if (g_ev_in - g_ev_out == n) return;
    g_ev[g_ev_in % n].m = m;
    g_ev[g_ev_in % n].w = w;
    g_ev[g_ev_in++ % n].l = l;
}

/* What the window is on: the screen, or a level's panel. Its middle, and metres to a window pixel. */
static struct { XrPosef at; float m; int level; } g_board = {{{0, 0, 0, 1}, {0, 0, 0}}, SCREEN_WIDE / SCREEN_W, 0};
static XrPosef on_board(float x, float y, float z) { return (XrPosef){g_board.at.orientation, add(g_board.at.position, turn(g_board.at.orientation, (XrVector3f){x, y, z}))}; }

/* The panel comes along with the head, but not at once: small looks around leave it where it is, to be read and pointed at. */
static void board_place(XrTime t, int kind, int busy)
{
    static float yaw, pitch;
    static int moving, was;
    g_board.level = kind == VR_PLAY;
    XrPosef h;
    if (kind != VR_PLAY) {
        g_board.at = from_base(0, 0, -SCREEN_FAR);
        g_board.m = SCREEN_WIDE / SCREEN_W;
        was = 0;
        return;
    }
    g_board.m = PANEL_WIDE / SCREEN_W;
    if (!located(g_head, t, &h)) return;
    const XrVector3f f = turn(h.orientation, (XrVector3f){0, 0, -1});
    const float to_pitch = asinf(fminf(fmaxf(f.y, -0.98f), 0.98f)), to_yaw = f.x * f.x + f.z * f.z > 0.05f ? atan2f(-f.x, -f.z) : yaw;
    const float dy = remainderf(to_yaw - yaw, 6.2831853f), dp = to_pitch - pitch, off = hypotf(dy * cosf(pitch), dp);
    if (!was) { yaw = to_yaw; pitch = to_pitch; moving = 0; }
    else if (!busy && (off > 0.21f || (moving && off > 0.02f))) { moving = 1; yaw += dy * 0.05f; pitch += dp * 0.05f; }
    else moving = 0;
    was = 1;
    const XrQuaternionf q = {cosf(yaw / 2) * sinf(pitch / 2), sinf(yaw / 2) * cosf(pitch / 2), -sinf(yaw / 2) * sinf(pitch / 2), cosf(yaw / 2) * cosf(pitch / 2)};
    g_board.at = (XrPosef){q, add(h.position, turn(q, (XrVector3f){0, 0, -PANEL_FAR}))};
}

/* SM64_HOST_HAND="5:1,720,500,0 6:1,720,500,1", a test aid: from the 5th second the right hand (0: the left) points at that pixel of the window, from the 6th it
   pulls the trigger (-1: pushes the stick down) */
static struct { int on, hand; float x, y, pull; } g_aid;
static void hand_aid(double now)
{
    static const char *at; static double from;
    if (!at) { at = getenv("SM64_HOST_HAND"); if (!at) at = ""; from = now; }
    float when; int n = 0, hand; float x, y, pull;
    if (sscanf(at, " %f:%d,%f,%f,%f%n", &when, &hand, &x, &y, &pull, &n) != 5 || now - from < when) return;
    at += n; g_aid.on = 1; g_aid.hand = !!hand; g_aid.x = x; g_aid.y = y; g_aid.pull = pull;
}
static int hand_at(int hand, XrTime t, XrPosef *p)
{
    if (!g_aid.on) return located(g_aim[hand], t, p);
    XrPosef h;
    if (hand != g_aid.hand || !located(g_head, t, &h)) return 0;
    p->position = add(h.position, turn(h.orientation, (XrVector3f){hand ? 0.2f : -0.2f, -0.3f, -0.3f}));
    const XrVector3f d = sub(on_board((g_aid.x - SCREEN_W / 2.0f) * g_board.m, (SCREEN_H / 2.0f - g_aid.y) * g_board.m, 0).position, p->position);
    const float yaw = atan2f(-d.x, -d.z), pitch = atan2f(d.y, hypotf(d.x, d.z));
    p->orientation = (XrQuaternionf){cosf(yaw / 2) * sinf(pitch / 2), sinf(yaw / 2) * cosf(pitch / 2), -sinf(yaw / 2) * sinf(pitch / 2), cosf(yaw / 2) * cosf(pitch / 2)};
    return 1;
}

/* where the ray from a controller meets a board that stands there, in metres from its middle */
static int ray(const XrPosef *board, int hand, XrTime t, float *mx, float *my)
{
    XrPosef a;
    if (!hand_at(hand, t, &a)) return 0;
    const XrQuaternionf back = inverse(board->orientation);
    const XrVector3f o = turn(back, sub(a.position, board->position)), d = turn(back, turn(a.orientation, (XrVector3f){0, 0, -1}));
    if (d.z > -0.05f || o.z < 0) return 0;
    const float k = -o.z / d.z;
    *mx = o.x + d.x * k;
    *my = o.y + d.y * k;
    return 1;
}

/* the same in window pixels; 0: beside it */
static int pointed(int hand, XrTime t, int *x, int *y, float *mx, float *my)
{
    if (!ray(&g_board.at, hand, t, mx, my)) return 0;
    *x = (int)floorf(*mx / g_board.m + SCREEN_W / 2.0f);
    *y = (int)floorf(SCREEN_H / 2.0f - *my / g_board.m);
    return *x >= 0 && *y >= 0 && *x < SCREEN_W && *y < SCREEN_H;
}

static int g_dot_on, g_dot_keys;
static XrPosef g_dot_pose;

/* the board on which the beam is seen: from the hand to the dot, turned about itself to face the eyes; its length, or 0 */
static float beam_at(XrTime t, XrPosef *at)
{
    XrPosef hand, h;
    if (!hand_at(g_hand, t, &hand) || !located(g_head, t, &h)) return 0;
    const XrVector3f d = sub(g_dot_pose.position, hand.position);
    const float l = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (l < 0.05f) return 0;
    const XrVector3f y = {d.x / l, d.y / l, d.z / l}, e = sub(h.position, hand.position);
    XrVector3f x = {y.y * e.z - y.z * e.y, y.z * e.x - y.x * e.z, y.x * e.y - y.y * e.x};
    const float n = sqrtf(x.x * x.x + x.y * x.y + x.z * x.z);
    if (n < 0.01f) return 0;                                /* looked at along itself */
    x = (XrVector3f){x.x / n, x.y / n, x.z / n};
    at->orientation = vr_turn_of((const float[3]){x.x, x.y, x.z}, (const float[3]){y.x, y.y, y.z});
    at->position = add(hand.position, (XrVector3f){d.x / 2, d.y / 2, d.z / 2});
    return l;
}

/* THE KEYBOARD: the left hand's grip brings it and takes it away. It stands where it came up, low before the player and tilted towards the eyes. */
#define KEYS_WIDE 0.8f                                     /* metres */
static Chain g_keys;
static GxBuffer g_keys_px[GX_FRAMES];
static struct { int on, down, shift, fresh; XrPosef at; double again; } g_kb = {.down = -1};
int xr_menu;                                               /* a menu with things to click is open over the level */
static int keys_hit(int hand, XrTime t, float *x, float *y)
{
    return g_kb.on && ray(&g_kb.at, hand, t, x, y) && fabsf(*x) < KEYS_WIDE / 2 && fabsf(*y) < KEYS_WIDE * KEYS_H / KEYS_W / 2;
}
static void keys_show(XrTime t)
{
    XrPosef h;
    if (g_kb.on) { g_kb.on = 0; return; }
    if (!located(g_head, t, &h)) return;
    const XrVector3f f = turn(h.orientation, (XrVector3f){0, 0, -1});
    const float yaw = atan2f(-f.x, -f.z), pitch = -0.55f;
    const XrQuaternionf level = {0, sinf(yaw / 2), 0, cosf(yaw / 2)};
    g_kb.at.orientation = (XrQuaternionf){cosf(yaw / 2) * sinf(pitch / 2), sinf(yaw / 2) * cosf(pitch / 2), -sinf(yaw / 2) * sinf(pitch / 2), cosf(yaw / 2) * cosf(pitch / 2)};
    g_kb.at.position = add(h.position, turn(level, (XrVector3f){0, -0.36f, -0.62f}));
    g_kb.on = g_kb.fresh = 1;
}
static void keys_down(int key, double now)                  /* with g_lock held, as below */
{
    const int vk = keys_vk(key);
    if (!vk) return;
    rumble(0.3f, 0.02);
    g_kb.fresh = 1;
    if (vk == KEYS_CLOSE) { g_kb.on = 0; return; }
    if (vk & KEYS_VIEW) { wish_next(vk & 3); height_save(); g_veil = now; return; }
    if (vk == KEYS_SHIFT) { g_kb.shift = !g_kb.shift; event_put(g_kb.shift ? 0x100 : 0x101, KEYS_SHIFT, 1); return; }
    g_kb.down = key;
    g_kb.again = now + 0.5;
    if (vk & KEYS_CTRL) event_put(0x100, 0x11, 1);
    event_put(0x100, (uint32_t)vk & 0xFF, 1);
}
static void keys_up(void)
{
    if (g_kb.down < 0) return;
    const int vk = keys_vk(g_kb.down);
    event_put(0x101, (uint32_t)vk & 0xFF, 1);
    if (vk & KEYS_CTRL) event_put(0x101, 0x11, 1);
    g_kb.down = -1;
    g_kb.fresh = 1;
    if (g_kb.shift) { g_kb.shift = 0; event_put(0x101, KEYS_SHIFT, 1); }        /* for one letter */
}
static void keys_held(double now)                           /* as a key that is held: once more, and again */
{
    if (g_kb.down < 0 || now < g_kb.again) return;
    g_kb.again = now + 0.06;
    event_put(0x100, (uint32_t)keys_vk(g_kb.down) & 0xFF, 0x40000001u);
}
/* SM64_HOST_KEYS="3:Chat 5:h 6:i 7:Enter", a test aid: presses these at so many seconds, without a hand */
static void keys_aid(XrTime t, double now)
{
    static const char *at; static double from;
    if (!at) { at = getenv("SM64_HOST_KEYS"); if (!at) at = ""; from = now; }
    char name[16]; float when; int n = 0;
    if (g_kb.down >= 0 && *at) { static int held; if (++held % 8 == 0) keys_up(); return; }
    if (sscanf(at, " %f:%15s%n", &when, name, &n) != 2 || now - from < when) return;
    at += n;
    if (!g_kb.on) keys_show(t);
    const int key = keys_named(name);
    host_log("[xr] key %s: %d\n", name, key);
    keys_down(key, now);
    if (!*at) keys_up();
}

/* the first time anything on a controller is used, a line in the log: whether a button arrives at all */
static void used(int i, const char *name, int is)
{
    static uint32_t before;
    if (!is || before >> i & 1) return;
    before |= 1u << i;
    host_log("[xr] used: %s\n", name);
}

static float g_beside;                     /* radians: what is shown, to the left of where the game's camera looks */
static void input_read(XrTime t)
{
    static double view_since;
    static int view_done, was_x = -1, was_y = -1;
    CoopPad p = {0};
    int on = 0, x = 0, y = 0;
    float mx = 0, my = 0;
    XrActiveActionSet as = {g_set, XR_NULL_PATH};
    XrActionsSyncInfo si = {XR_TYPE_ACTIONS_SYNC_INFO, .countActiveActionSets = 1, .activeActionSets = &as};
    const XrResult r = xrSyncActions(g_session, &si);
    hand_aid(now_s());
    const int live = r == XR_SUCCESS || g_aid.on;      /* not focused: nothing is pressed */
    pthread_mutex_lock(&g_lock);
    const float shake[2] = {g_shake[0], g_shake[1]};
    g_shake[0] = 0;
    pthread_mutex_unlock(&g_lock);
    if (live && shake[0] > 0) vibrate(g_ashake, shake[0], shake[1]);
    if (live) {
        for (int i = 0; i < B_N; ++i) if (btn(g_abtn[i], &on)) { p.buttons |= g_btn[i].x; used(i, g_btn[i].name, 1); }
        for (int i = 0; i < F_N; ++i) used(B_N + i, g_flt[i].name, flt(g_aflt[i], &on) > 0.6f);
        /* View: a tap is Back, given when it is let go; a hold puts the screen in front of the player */
        static int touch;                                       /* Touch's menu button: a tap is Menu, a hold is View's */
        const int one = btn(g_amenu, &on), view = btn(g_abtn[B_VIEW], &on) || one;
        if (one) { touch = 1; used(B_N + F_N + 2, "menu_or_view", 1); } else if (view) touch = 0;
        const double now = now_s();
        if (view && !view_since) { view_since = now; view_done = 0; }
        const float up = view ? stick(g_astick[1], &on).y : 0;
        static int moved;
        if (fabsf(up) > 0.3f) { g_height = fminf(fmaxf(g_height + up * 0.01f, -1.5f), 3); view_done = moved = 1; }
        if (!view && moved) { height_save(); moved = 0; }
        if (view && !view_done && now - view_since > HOLD_RECENTRE) { recentre(t, 1); rumble(0.6f, 0.05); view_done = 1; }
        static double back_until;
        if (!view && view_since) { if (!view_done) back_until = now + 0.1; view_since = 0; }
        if (now < back_until) p.buttons |= touch ? 0x10 : 0x20;
        p.lt = (uint8_t)(255 * flt(g_aflt[F_LT], &on));
        p.rt = (uint8_t)(255 * flt(g_aflt[F_RT], &on));
        const XrVector2f l = stick(g_astick[0], &on), rs = view ? (XrVector2f){0, 0} : stick(g_astick[1], &on);
        used(B_N + F_N, "left_stick", l.x * l.x + l.y * l.y > 0.5f);
        used(B_N + F_N + 1, "right_stick", rs.x * rs.x + rs.y * rs.y > 0.5f);
        /* forward is where the player sees it, also while the game's camera looks a little beside that */
        const float c = cosf(g_beside), s = sinf(g_beside), lx = fminf(fmaxf(l.x * c - l.y * s, -1), 1), ly = fminf(fmaxf(l.x * s + l.y * c, -1), 1);
        p.lx = (int16_t)(32767 * lx); p.ly = (int16_t)(32767 * ly);
        p.rx = (int16_t)(32767 * rs.x); p.ry = (int16_t)(32767 * rs.y);
    }
    if (g_aid.on) { *(g_aid.hand ? &p.rt : &p.lt) = g_aid.pull > 0 ? 255 : 0; p.ry = g_aid.pull < 0 ? -32767 : 0; }
    /* the keyboard: while the hand points at it, what would press a button presses a key */
    static int was_left, was_press;
    const int left = live && flt(g_aflt[F_LG], &on) > (was_left ? 0.4f : 0.6f);
    if (left && !was_left) keys_show(t);
    was_left = left;
    float kx = 0, ky = 0;
    /* a hand points, the other one takes over by pulling its trigger at something. A trigger clicks where there is something to click: on a flat screen,
       in a menu, on the keyboard. In a level it is the game's */
    const int menu = !g_board.level || xr_menu;
    static uint8_t was_pull[2];
    const uint8_t pull[2] = {p.lt, p.rt};
    for (int i = 0; i < 2; ++i) {
        if (i != g_hand && pull[i] > 150 && was_pull[i] <= 150 && !g_pen && (keys_hit(i, t, &kx, &ky) || (menu && pointed(i, t, &x, &y, &mx, &my)))) g_hand = i;
        was_pull[i] = pull[i];
    }
    const int keys = live && keys_hit(g_hand, t, &kx, &ky);
    const int hit = live && !keys && pointed(g_hand, t, &x, &y, &mx, &my);
    const float grip = live && g_hand ? flt(g_aflt[F_RG], &on) : 0, pinch = fmaxf(grip, menu ? (float)pull[g_hand] / 255 : 0);
    const int press = live && (grip > 0.6f || pull[g_hand] > 150 || p.buttons & 0x1000);
    static int clicks[2];                                   /* a trigger that clicked stays away from the game until it is let go, or closing a menu would also do something there */
    for (int i = 0; i < 2; ++i) if (pull[i] < 40) clicks[i] = 0;
    if (keys || (hit && menu)) clicks[g_hand] = 1;
    if (clicks[0]) p.lt = 0;
    if (clicks[1]) p.rt = 0;
    if (keys) p.buttons &= ~0x1000u;
    pthread_mutex_lock(&g_lock);
    if (keys && press && !was_press) keys_down(keys_at((int)((kx / KEYS_WIDE + 0.5f) * KEYS_W), (int)(KEYS_H / 2.0f - ky / KEYS_WIDE * KEYS_W)), now_s());
    if (!press && was_press) keys_up();
    keys_held(now_s());
    keys_aid(t, now_s());
    pthread_mutex_unlock(&g_lock);
    was_press = press;
    p.connected = on;
    static int was_on;
    if (on != was_on) host_log("[xr] controllers %s\n", on ? "there" : "away");
    was_on = on;
    /* the right stick turns the wheel where it points */
    static double wheel;
    if (hit && menu && abs(p.ry) > 12000 && now_s() - wheel > 0.35 - 0.25 * abs(p.ry) / 32768) {
        wheel = now_s();
        pthread_mutex_lock(&g_lock);
        event_put(0x20A, (p.ry > 0 ? 120u : (uint32_t)-120) << 16, (uint32_t)(uint16_t)x | (uint32_t)y << 16);
        pthread_mutex_unlock(&g_lock);
    }
    pthread_mutex_lock(&g_lock);
    const int was = g_pen;
    if (hit && (x != was_x || y != was_y)) {
        event_put(0x200, was ? 1 : 0, (uint32_t)(uint16_t)x | (uint32_t)y << 16);          /* WM_MOUSEMOVE */
        was_x = x;
        was_y = y;
    }
    if (!was && hit && pinch > 0.6f) { g_pen = 1; event_put(0x201, 1, (uint32_t)(uint16_t)x | (uint32_t)y << 16); }
    if (was && pinch < 0.4f) { g_pen = 0; event_put(0x202, 0, (uint32_t)(uint16_t)(was_x < 0 ? 0 : was_x) | (uint32_t)(was_y < 0 ? 0 : was_y) << 16); }
    const int pressed = g_pen && !was;
    g_pad = p;
    pthread_mutex_unlock(&g_lock);
    if (pressed) rumble(0.3f, 0.02);
    g_dot_on = hit && (menu || grip > 0.1f);                /* in a level a hand hangs about: only when it takes hold */
    g_dot_pose = on_board(mx, my, 0.01f);
    if (keys) { g_dot_on = 1; g_dot_pose = (XrPosef){g_kb.at.orientation, add(g_kb.at.position, turn(g_kb.at.orientation, (XrVector3f){kx, ky, 0.005f}))}; }
    g_dot_keys = keys;
}

/* --------------------------------------------------------------------------- the session */
static void events(void)
{
    XrEventDataBuffer e = {XR_TYPE_EVENT_DATA_BUFFER};
    for (; xrPollEvent(g_inst_xr, &e) == XR_SUCCESS; e = (XrEventDataBuffer){XR_TYPE_EVENT_DATA_BUFFER}) {
        if (e.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            pthread_mutex_lock(&g_lock);
            g_quit = 1;
            event_put(0x10, 0, 0);
            pthread_mutex_unlock(&g_lock);
        }
        if (e.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) kind_log();
        if (e.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) g_moved = ((const XrEventDataReferenceSpaceChangePending *)(const void *)&e)->changeTime;
        if (e.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
        const XrSessionState s = ((const XrEventDataSessionStateChanged *)(const void *)&e)->state;
        static const char *const names[] = {"unknown", "idle", "ready", "synchronized", "visible", "focused", "stopping", "loss pending", "exiting"};
        host_log("[xr] session %s\n", (unsigned)s < 9 ? names[s] : "?");
        int run = g_running;
        if (s == XR_SESSION_STATE_READY) {
            XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO, .primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
            gx_vk_lock();
            const XrResult r = xrBeginSession(g_session, &bi);
            gx_vk_unlock();
            run = ok_(r, "xrBeginSession");
        } else if (s == XR_SESSION_STATE_STOPPING) {
            gx_vk_lock();
            xrEndSession(g_session);
            gx_vk_unlock();
            run = 0;
        }
        pthread_mutex_lock(&g_lock);
        g_running = run;
        g_focused = s == XR_SESSION_STATE_FOCUSED;
        g_was_focused |= g_focused;
        if (s == XR_SESSION_STATE_EXITING || s == XR_SESSION_STATE_LOSS_PENDING) {
            g_quit = 1;
            event_put(0x10, 0, 0);                                                      /* WM_CLOSE */
        }
        pthread_mutex_unlock(&g_lock);
    }
}

/* The game puts its pictures up between two of the moments at which they are taken here (hal/pace_lock.cpp). The runtime wakes
   this thread a little early or late; how long before the picture is seen, on average, is steady. */
static struct { int64_t last, period; int sure; } g_refresh;      /* g_lock; sure: last is averaged over enough of them */
static void refresh_note(XrTime shown, XrDuration period)
{
    static double lead;
    static int n;
    const double is = (double)shown - (double)host_clock_ns(0);
    lead = n++ && fabs(is - lead) < 5e7 ? lead + (is - lead) / 64 : is;
    pthread_mutex_lock(&g_lock);
    g_refresh.last = shown - (int64_t)lead;
    g_refresh.period = period;
    g_refresh.sure = n > 240;
    pthread_mutex_unlock(&g_lock);
}
int xr_refresh(int64_t *last, int64_t *period, int *waiting)
{
    if (!xr_on()) return 0;
    *waiting = vr_waiting();
    pthread_mutex_lock(&g_lock);
    *last = g_refresh.last;
    *period = g_refresh.period;
    const int sure = g_refresh.sure;
    pthread_mutex_unlock(&g_lock);
    return sure;
}

/* one line every ten seconds: how the refreshes went */
static unsigned g_again, g_missed_pic;   /* the same picture as at the refresh before (not while all is black), pictures of the game never shown */
static void report(XrTime shown, XrDuration period, double work)
{
    static XrTime last;
    static int n, late;
    static double sum, top, since;
    if (last && shown - last > period * 3 / 2) late += (int)((shown - last + period / 2) / period) - 1;
    last = shown;
    ++n;
    sum += work;
    if (work > top) top = work;
    const double now = now_s();
    if (!since) since = now;
    if (now - since < 10) return;
    host_log("[xr] %.1f pictures/s at %.1f Hz, %d missed, work %.2f ms (worst %.2f)\n", n / (now - since), 1e9 / (double)period, late, 1000 * sum / n, 1000 * top);
    host_log("[xr] chip %.2f ms (copies %.2f, worst %.2f), eyes at %.0f%%%s; level pictures: %u shown twice, %u skipped\n", (g_gpu[0] + g_gpu[1]) / n, g_gpu[0] / n, g_gpu_top, 100 * g_scale, g_tight ? ", coarser edges" : "", g_again, g_missed_pic);
    g_gpu[0] = g_gpu[1] = g_gpu_top = 0;
    g_again = g_missed_pic = 0;
    vr_report();
    n = late = 0;
    sum = top = 0;
    since = now;
}

/* 0..1: how fast the picture turns and moves, for those whom that makes ill. Shown in steps it does not turn. */
static float rush(const VrPicture *p, double now)
{
    static float yaw, at[3], is;
    static double since;
    static unsigned serial;
    if (p->kind != VR_PLAY) { serial = 0; return is = 0; }
    if (p->serial == serial) return is;
    const float a = vr_heading(p->view), dt = (float)(now - since);
    float x[3], d = 0, want = 0;
    for (int i = 0; i < 3; ++i) {
        x[i] = 0;
        for (int k = 0; k < 3; ++k) x[i] -= (float)p->view[3 * i + k] / 4096 * ((float)p->view[9 + k] / 4096) / VR_UNITS;
        d += (x[i] - at[i]) * (x[i] - at[i]);
    }
    if (serial && dt > 0.001f && dt < 0.2f && d < 4) want = fmaxf(vr_wish.turn ? 0 : (fabsf(vr_wrap(a - yaw)) / dt - 0.3f) / 1.2f, (sqrtf(d) / dt - 3) / 9);
    is += (fminf(fmaxf(want, 0), 1) - is) * fminf(dt / 0.15f, 1);
    memcpy(at, x, sizeof at);
    yaw = a; since = now; serial = p->serial;
    return is;
}

static void frame(void)
{
    XrFrameState fs = {XR_TYPE_FRAME_STATE};
    if (!OK(xrWaitFrame(g_session, NULL, &fs))) { host_sleep_ns(10000000); return; }
    gx_vk_lock();
    XrResult r = xrBeginFrame(g_session, NULL);
    gx_vk_unlock();
    if (!ok_(r, "xrBeginFrame")) return;
    const double t0 = now_s();
    refresh_note(fs.predictedDisplayTime, fs.predictedDisplayPeriod);
    g_at = (g_at + 1) % GX_FRAMES;
    vkWaitForFences(g_vk.dev, 1, &g_fence[g_at], VK_TRUE, UINT64_MAX);
    scale_keep(ticks_read(), (double)fs.predictedDisplayPeriod * 1e-6);
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < sizeof g_shot / sizeof *g_shot; ++i)
        if (g_shot[i].state == S_GPU && g_shot[i].frame == g_at) g_shot[i].state = S_FREE;
    pthread_mutex_unlock(&g_lock);
    if (g_moved && fs.predictedDisplayTime >= g_moved) { g_moved = 0; g_based = 0; if (place_file()) remove(place_file()); }
    /* in the dark it may not see for long: later than this the world does not turn any more, it only comes to where the player is */
    static double from;
    if (!g_focused || !from) from = t0;
    const XrQuaternionf was_ahead = g_base.orientation;
    const int was_based = g_based;
    if (g_based < 3) recentre(fs.predictedDisplayTime, 0);
    if (was_based && g_based > was_based && t0 - from > 10) { g_base.orientation = was_ahead; g_veil = t0; }
    settle(fs.predictedDisplayTime, t0);
    static uint64_t count;
    VrPicture pic;
    ++count;
    vr_take(&pic, count, count > GX_FRAMES ? count - GX_FRAMES : 0, t0 < g_veil);
    centre_keep(fs.predictedDisplayTime, pic.kind, t0);
    static unsigned was_serial;
    if (pic.kind == VR_PLAY && was_serial) { if (pic.serial == was_serial) g_again += t0 > g_veil; else g_missed_pic += pic.serial - was_serial - 1; }
    was_serial = pic.kind == VR_PLAY ? pic.serial : 0;
    static int was_kind;
    if (pic.kind != was_kind) {
        host_log("[xr] now %s\n", pic.kind == VR_PLAY ? "in the level" : pic.kind == VR_CUTSCENE ? "a cutscene" : "a flat screen");
        was_kind = pic.kind;
        g_veil = t0 + (pic.kind == VR_PLAY ? 0.2 : 0);           /* a level's first pictures come unevenly: black until those are over */
    }
    board_place(fs.predictedDisplayTime, pic.kind, g_dot_on);
    input_read(fs.predictedDisplayTime);

    const XrCompositionLayerBaseHeader *layer[7];
    const float m = g_board.m;
    XrCompositionLayerQuad quad[3], dot = {XR_TYPE_COMPOSITION_LAYER_QUAD, .space = g_local, .eyeVisibility = XR_EYE_VISIBILITY_BOTH};
    XrCompositionLayerQuad keyb = dot, beam;
    quad[0] = quad[1] = quad[2] = dot;
    XrView view[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    XrCompositionLayerProjectionView pv[2];
    XrCompositionLayerProjection world = {XR_TYPE_COMPOSITION_LAYER_PROJECTION, .space = g_local, .viewCount = 2, .views = pv};
    uint32_t n = 0;
    int room = 0;                          /* the player's own room is seen where the picture has nothing */
    if (fs.shouldRender) {
        int took = 0, took_over = 0, cinema = 0;
        float clip[GX_CLIP] = {0}, dst[4];
        const VkCommandBuffer cb = frame_open();
        shot_take(cb, &g_screen, 0, 0, &took);
        if (pic.kind != VR_FLAT) shot_take(cb, &g_over, 1, pic.serial, &took_over);
        int took_keys = 0;
        if (g_kb.on && g_kb.fresh && (g_keys.sc || chain_make(&g_keys, KEYS_W, KEYS_H, 1, VK_FORMAT_B8G8R8A8_SRGB, XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT))) {
            if (!g_keys_px[g_at].at) gx_buffer(&g_keys_px[g_at], KEYS_W * KEYS_H * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            keys_draw(g_keys_px[g_at].at, g_kb.shift, g_kb.down);
            if (g_rgba) px_copy(g_keys_px[g_at].at, g_keys_px[g_at].at, KEYS_W * KEYS_H);
            copy_to(cb, g_keys_px[g_at].buf, chain_take(&g_keys), KEYS_W, KEYS_H);
            g_kb.fresh = 0;
            took_keys = 1;
        }
        ticked(1);
        XrViewLocateInfo li = {XR_TYPE_VIEW_LOCATE_INFO, .viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, .displayTime = fs.predictedDisplayTime, .space = g_local};
        XrViewState vs = {XR_TYPE_VIEW_STATE};
        uint32_t nv = 2;
        int eyes = OK(xrLocateViews(g_session, &li, &vs, 2, &nv, view));
        /* from one kind of picture to another through black */
        const float veil = fminf(1, fmaxf(0, 1 - (float)(t0 - g_veil) / 0.25f));
        vr_fade(clip + 32, pic.fade, pic.white, 1 - (1 - pic.dark) * (1 - veil));
        if (pic.kind == VR_CUTSCENE) {
            const float ipd = hypotf(hypotf(view[1].pose.position.x - view[0].pose.position.x, view[1].pose.position.y - view[0].pose.position.y), view[1].pose.position.z - view[0].pose.position.z);
            for (int i = 0; i < 2; ++i) vr_screen_clip(clip + 16 * i, pic.proj, i ? 1 : -1, ipd, SCREEN_WIDE, VR_SCREEN);
            cinema = (g_cinema.c.sc || eyes_make(&g_cinema, SCREEN_W, SCREEN_H)) && eyes_draw(cb, &g_cinema, pic.scene, clip);
        }
        /* over the ground, however the player bends down or the land rises: lifted softly, so that it is not felt as a step */
        static float lift;
        VrRig rig = {0, 1, {0, 0, 0}};
        room = vr_eyes(clip, &rig, &pic, rush(&pic, t0), eye_size(g_eyes.c.w), eye_size(g_eyes.c.h)) && g_room;
        g_beside = rig.yaw;
        if (eyes && pic.kind == VR_PLAY) {
            const XrVector3f at = {(view[0].pose.position.x + view[1].pose.position.x) / 2, (view[0].pose.position.y + view[1].pose.position.y) / 2, (view[0].pose.position.z + view[1].pose.position.z) / 2};
            const XrVector3f p = turn(inverse(g_base.orientation), sub(at, g_base.position));
            VrEye head = {{0, 0, 0, 1}, {p.x, p.y + g_height, p.z}, 0, 0, 0, 0};
            vr_rig_eye(&head, &rig);
            vr_head(head.pos);
            const float under = vr_wish.view == VR_RIDE ? pic.ground - head.pos[1] : -1e6f;
            lift = fmaxf(lift + (fmaxf(0, under + EYES_OVER_GROUND) - lift) * 0.08f, under + EYES_AT_LEAST);
        } else lift = 0;
        if (eyes) {
            for (int i = 0; i < 2 && pic.kind == VR_PLAY; ++i) {
                const XrQuaternionf back = inverse(g_base.orientation), q = view[i].pose.orientation;
                const XrVector3f p = turn(back, sub(view[i].pose.position, g_base.position));
                const XrQuaternionf e = {back.w * q.x + back.x * q.w + back.y * q.z - back.z * q.y, back.w * q.y - back.x * q.z + back.y * q.w + back.z * q.x,
                                         back.w * q.z + back.x * q.y - back.y * q.x + back.z * q.w, back.w * q.w - back.x * q.x - back.y * q.y - back.z * q.z};
                const XrFovf fov = view[i].fov;
                VrEye eye = {{e.x, e.y, e.z, e.w}, {p.x, p.y + g_height, p.z}, tanf(fov.angleLeft), tanf(fov.angleRight), tanf(fov.angleUp), tanf(fov.angleDown)};
                vr_rig_eye(&eye, &rig);
                eye.pos[1] += lift;
                vr_eye_clip(clip + 16 * i, pic.view, &eye, VR_UNITS);
            }
            eyes = eyes_draw(cb, &g_eyes, pic.kind == VR_PLAY ? pic.scene : NULL, clip);
        }
        ticked(2);
        frame_send();
        look_save(eye_size(g_eyes.c.w), eye_size(g_eyes.c.h));
        if (took) chain_give(&g_screen);
        if (took_over) chain_give(&g_over);
        if (took_keys) chain_give(&g_keys);
        if (cinema) chain_give(&g_cinema.c);
        if (eyes) {
            chain_give(&g_eyes.c);
            for (uint32_t i = 0; i < 2; ++i)
                pv[i] = (XrCompositionLayerProjectionView){XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, .pose = view[i].pose, .fov = view[i].fov,
                    .subImage = {g_eyes.c.sc, {{0, 0}, {(int32_t)eye_size(g_eyes.c.w), (int32_t)eye_size(g_eyes.c.h)}}, i}};
            if (room) world.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            layer[n++] = (const XrCompositionLayerBaseHeader *)&world;
        }
        const Chain *flat = pic.kind == VR_FLAT ? &g_screen : &g_over;
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < 4; ++i) dst[i] = (float)(pic.kind == VR_FLAT ? g_screen_dst : g_over_dst)[i];
        pthread_mutex_unlock(&g_lock);
        const float x = (dst[0] + dst[2] / 2 - SCREEN_W / 2.0f) * m, y = (SCREEN_H / 2.0f - dst[1] - dst[3] / 2) * m;
        const XrExtent2Df size = {dst[2] * m, dst[3] * m};
        for (uint32_t i = 0; cinema && i < 2; ++i) {
            quad[i].eyeVisibility = i ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT;
            quad[i].subImage = (XrSwapchainSubImage){g_cinema.c.sc, {{0, 0}, {(int32_t)g_cinema.c.w, (int32_t)g_cinema.c.h}}, i};
            quad[i].pose = on_board(x, y, 0);
            quad[i].size = size;
            layer[n++] = (const XrCompositionLayerBaseHeader *)&quad[i];
        }
        if (flat->sc && dst[2] > 0) {
            if (pic.kind != VR_FLAT) quad[2].layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            quad[2].subImage = (XrSwapchainSubImage){flat->sc, {{0, 0}, {(int32_t)flat->w, (int32_t)flat->h}}, 0};
            quad[2].pose = on_board(x, y, 0.001f);
            quad[2].size = size;
            layer[n++] = (const XrCompositionLayerBaseHeader *)&quad[2];
        }
        if (g_kb.on && g_keys.sc) {
            keyb.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            keyb.subImage = (XrSwapchainSubImage){g_keys.sc, {{0, 0}, {KEYS_W, KEYS_H}}, 0};
            keyb.pose = g_kb.at;
            keyb.size = (XrExtent2Df){KEYS_WIDE, KEYS_WIDE * KEYS_H / KEYS_W};
            layer[n++] = (const XrCompositionLayerBaseHeader *)&keyb;
        }
        if (g_dot_on && g_dot.sc) {
            dot.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            dot.subImage = (XrSwapchainSubImage){g_dot.sc, {{0, 0}, {(int32_t)g_dot.w, (int32_t)g_dot.h}}, 0};
            dot.pose = g_dot_pose;
            dot.size = g_dot_keys ? (XrExtent2Df){0.015f, 0.015f} : (XrExtent2Df){0.05f, 0.05f};
            beam = dot;
            if (g_beam.sc && (beam.size.height = beam_at(fs.predictedDisplayTime, &beam.pose)) > 0) {
                beam.subImage = (XrSwapchainSubImage){g_beam.sc, {{0, 0}, {(int32_t)g_beam.w, (int32_t)g_beam.h}}, 0};
                beam.size.width = 0.006f;
                layer[n++] = (const XrCompositionLayerBaseHeader *)&beam;
            }
            layer[n++] = (const XrCompositionLayerBaseHeader *)&dot;
        }
    }
    XrFrameEndInfo ei = {XR_TYPE_FRAME_END_INFO, .displayTime = fs.predictedDisplayTime, .environmentBlendMode = room ? XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND : XR_ENVIRONMENT_BLEND_MODE_OPAQUE,
                         .layerCount = n, .layers = layer};
    gx_vk_lock();
    r = xrEndFrame(g_session, &ei);
    gx_vk_unlock();
    ok_(r, "xrEndFrame");
    report(fs.predictedDisplayTime, fs.predictedDisplayPeriod, now_s() - t0);
}

static void *headset(void *arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "headset");
    dot_make();
    fov_make();
    XrViewConfigurationView v[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t nv = 2;
    if (!OK(xrEnumerateViewConfigurationViews(g_inst_xr, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &nv, v)) ||
        !eyes_make(&g_eyes, v[0].recommendedImageRectWidth, v[0].recommendedImageRectHeight)) host_fatal("no picture for the eyes");
    for (;;) {
        events();
        pthread_mutex_lock(&g_lock);
        const int quit = g_quit, run = g_running;
        pthread_mutex_unlock(&g_lock);
        if (quit) return NULL;
        if (run) frame();
        else host_sleep_ns(20000000);
    }
}

/* ------------------------------------------------------------------------------- start */
static VkResult make_instance(const VkInstanceCreateInfo *ci, VkInstance *out)
{
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;
    XrGraphicsRequirementsVulkan2KHR need = {XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    XrVulkanInstanceCreateInfoKHR xi = {XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR, .systemId = g_sys, .pfnGetInstanceProcAddr = gx_vk_proc, .vulkanCreateInfo = ci};
    if (!OK(xrGetVulkanGraphicsRequirements2KHR(g_inst_xr, g_sys, &need)) || !OK(xrCreateVulkanInstanceKHR(g_inst_xr, &xi, out, &r))) return VK_ERROR_INITIALIZATION_FAILED;
    return r;
}
static VkResult pick_device(VkInstance i, VkPhysicalDevice *out)
{
    XrVulkanGraphicsDeviceGetInfoKHR gi = {XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR, .systemId = g_sys, .vulkanInstance = i};
    return OK(xrGetVulkanGraphicsDevice2KHR(g_inst_xr, &gi, out)) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}
static VkResult make_device(VkPhysicalDevice p, const VkDeviceCreateInfo *ci, VkDevice *out)
{
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;
    XrVulkanDeviceCreateInfoKHR xi = {XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR, .systemId = g_sys, .pfnGetInstanceProcAddr = gx_vk_proc, .vulkanPhysicalDevice = p, .vulkanCreateInfo = ci};
    return OK(xrCreateVulkanDeviceKHR(g_inst_xr, &xi, out, &r)) ? r : VK_ERROR_INITIALIZATION_FAILED;
}

#ifdef __ANDROID__
static JavaVM *g_vm;
static jobject g_activity;
void SDL_SetMainReady(void);
void xr_android(void *vm, void *activity) { g_vm = vm; g_activity = activity; SDL_SetMainReady(); }        /* port/x86/quest/main.c, before the game starts */
/* may the app hear the player? ask: Android puts the question, and the answer is there some time later (port/x86/quest/sound.c) */
int xr_may_hear(int ask)
{
    JNIEnv *e;
    if (!g_vm) return 0;
    const int mine = (*g_vm)->GetEnv(g_vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK;
    if (mine && (*g_vm)->AttachCurrentThread(g_vm, &e, NULL)) return 0;
    const jclass c = (*e)->GetObjectClass(e, g_activity);
    const jstring what = (*e)->NewStringUTF(e, "android.permission.RECORD_AUDIO");
    const int may = !(*e)->CallIntMethod(e, g_activity, (*e)->GetMethodID(e, c, "checkSelfPermission", "(Ljava/lang/String;)I"), what);
    if (!may && ask) (*e)->CallVoidMethod(e, g_activity, (*e)->GetMethodID(e, c, "requestPermissions", "([Ljava/lang/String;I)V"), (*e)->NewObjectArray(e, 1, (*e)->GetObjectClass(e, what), what), 1);
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionDescribe(e); (*e)->ExceptionClear(e); }
    if (mine) (*g_vm)->DetachCurrentThread(g_vm);
    return may;
}
/* Android's loader asks the system for the headset's runtime: it wants the app for that */
static int loader_tell(void)
{
    PFN_xrInitializeLoaderKHR init = NULL;
    JNIEnv *env;
    if (!g_vm || (*g_vm)->AttachCurrentThread(g_vm, &env, NULL) || XR_FAILED(get_proc(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction *)&init))) return 0;
    const XrLoaderInitInfoAndroidKHR li = {XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, .applicationVM = g_vm, .applicationContext = g_activity};
    return OK(init((const XrLoaderInitInfoBaseHeaderKHR *)&li));
}
#endif

static int loader_open(void)
{
    const char *const at[] = {getenv("SM64_HOST_OPENXR"), "libopenxr_loader.so.1", "/opt/steamvr/bin/linuxarm64/libopenxr_loader.so"};
    void *so = NULL;
    for (size_t i = 0; i < 3 && !so; ++i) if (at[i]) so = dlopen(at[i], RTLD_NOW | RTLD_LOCAL);
    if (so) *(void **)&get_proc = dlsym(so, "xrGetInstanceProcAddr");
    if (!get_proc) { host_log("[xr] no OpenXR loader\n"); return 0; }
#ifdef __ANDROID__
    if (!loader_tell()) return 0;
#endif
#define LOAD(f) if (XR_FAILED(get_proc(XR_NULL_HANDLE, #f, (PFN_xrVoidFunction *)&f))) return 0;
    FUNCTIONS(LOAD)
    return 1;
}

static int instance_make(void)
{
    static const char *const want[] = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, "XR_VALVE_frame_controller_interaction", XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME,
        XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME, XR_FB_FOVEATION_EXTENSION_NAME, XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME, XR_FB_FOVEATION_VULKAN_EXTENSION_NAME,
        XR_META_FOVEATION_EYE_TRACKED_EXTENSION_NAME,
#ifdef __ANDROID__
        XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
#endif
    };
    enum { WANT = sizeof want / sizeof *want };
    const char *have[WANT];
    int fov = 0;
    uint32_t n = 0, k = 0;
    xrEnumerateInstanceExtensionProperties(NULL, 0, &n, NULL);
    XrExtensionProperties *p = calloc(n ? n : 1, sizeof *p);
    for (uint32_t i = 0; i < n; ++i) p[i].type = XR_TYPE_EXTENSION_PROPERTIES;
    xrEnumerateInstanceExtensionProperties(NULL, n, &n, p);
    for (size_t w = 0; w < WANT; ++w)
        for (uint32_t i = 0; i < n; ++i) if (!strcmp(p[i].extensionName, want[w])) {
            if ((w == 1 || w == 7) && getenv("SM64_HOST_XR_TOUCH")) break;        /* tests, as on a Quest 3: its controllers, no eye tracking, and red first (order_pick) */
            have[k++] = want[w]; fov += w >= 3 && w < 7; g_can_gaze |= w == 7; g_frame_pads |= w == 1;
            break;
        }
    g_can_fov = fov == 4;
    free(p);
    XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO, .applicationInfo = {"Super Mario 64 DS VR", 1, "", 0, XR_API_VERSION_1_0},
                               .enabledExtensionCount = k, .enabledExtensionNames = have};
#ifdef __ANDROID__
    const XrInstanceCreateInfoAndroidKHR ai = {XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, .applicationVM = g_vm, .applicationActivity = g_activity};
    ci.next = &ai;
#endif
    if (!OK(xrCreateInstance(&ci, &g_inst_xr))) return 0;
#define LOAD_I(f) if (XR_FAILED(get_proc(g_inst_xr, #f, (PFN_xrVoidFunction *)&f))) { host_log("[xr] no " #f "\n"); return 0; }
#define LOAD_O(f) if (XR_FAILED(get_proc(g_inst_xr, #f, (PFN_xrVoidFunction *)&f))) f = NULL;
    INSTANCE_FUNCTIONS(LOAD_I)
    OPTIONAL_FUNCTIONS(LOAD_O)
    XrSystemGetInfo si = {XR_TYPE_SYSTEM_GET_INFO, .formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    return OK(xrGetSystem(g_inst_xr, &si, &g_sys));
}

static void refresh_pick(void)
{
    float r[16], best = 0, is = 0;
    uint32_t n = 0;
    if (!xrEnumerateDisplayRefreshRatesFB || XR_FAILED(xrEnumerateDisplayRefreshRatesFB(g_session, 16, &n, r))) return;
#ifdef __ANDROID__
    const float most = 91;                                                   /* a Quest 3 has a slower chip than the Frame; and three pictures for each of the game's */
#else
    const float most = 121;
#endif
    for (uint32_t i = 0; i < n; ++i) if (r[i] > best && r[i] < most) best = r[i];
    if (best > 0) OK(xrRequestDisplayRefreshRateFB(g_session, best));
    xrGetDisplayRefreshRateFB(g_session, &is);
    host_log("[xr] %u refresh rates, the highest %.0f Hz, now %.0f Hz\n", n, best, is);
}

static int start(void)
{
    const char *e = getenv("SM64_HOST_XR"), *v = getenv("SDL_VIDEODRIVER");
    if ((e && *e == '0') || (v && !strcmp(v, "dummy"))) return 0;
#ifndef __ANDROID__                                                         /* there the system does it, and a Quest has other cores */
    /* SteamOS keeps a user's programs on the slow cores: ask for the fast ones, for every thread from here on */
    cpu_set_t fast;
    CPU_ZERO(&fast);
    for (int i = 5; i < 8; ++i) CPU_SET(i, &fast);
    if (sched_setaffinity(0, sizeof fast, &fast)) host_log("[xr] the fast cores are not to be had\n");
#endif
    if (!loader_open() || !instance_make()) return 0;
    static const GxMaker how = {make_instance, pick_device, make_device};
    if (!gx_vk_open(&how)) return 0;
    XrGraphicsBindingVulkanKHR gb = {XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR, .instance = g_vk.inst, .physicalDevice = g_vk.phys, .device = g_vk.dev, .queueFamilyIndex = g_vk.family};
    XrSessionCreateInfo si = {XR_TYPE_SESSION_CREATE_INFO, .next = &gb, .systemId = g_sys};
    XrReferenceSpaceCreateInfo ri = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO, .referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL, .poseInReferenceSpace = NOWHERE};
    if (!OK(xrCreateSession(g_inst_xr, &si, &g_session)) || !OK(xrCreateReferenceSpace(g_session, &ri, &g_local))) return 0;
    ri.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!OK(xrCreateReferenceSpace(g_session, &ri, &g_head)) || !actions_make()) return 0;
    refresh_pick();
    order_pick();
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.family};
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    if (vkCreateCommandPool(g_vk.dev, &pi, NULL, &g_pool)) return 0;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_pool, .commandBufferCount = GX_FRAMES};
    if (vkAllocateCommandBuffers(g_vk.dev, &ai, g_cb)) return 0;
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 3 * GX_FRAMES};
    VkPhysicalDeviceProperties pr;
    vkGetPhysicalDeviceProperties(g_vk.phys, &pr);
    g_tick_ms = pr.limits.timestampPeriod * 1e-6;
    if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &g_ticks)) return 0;
    height_load();
    XrEnvironmentBlendMode modes[8];
    uint32_t nm = 0;
    if (OK(xrEnumerateEnvironmentBlendModes(g_inst_xr, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &nm, modes)))
        for (uint32_t i = 0; i < nm; ++i) g_room |= modes[i] == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
    host_log("[xr] %s, %s, %s, %s; the room behind the picture: %s\n", keys_say[0], keys_say[1], keys_say[2], keys_say[3], g_room ? "yes" : "no");
    for (int i = 0; i < GX_FRAMES; ++i) if (vkCreateFence(g_vk.dev, &fi, NULL, &g_fence[i])) return 0;
    setenv("SDL_VIDEODRIVER", "dummy", 1);     /* the headset is the window; SDL still does the sound */
    return pthread_create(&g_thread, NULL, headset, NULL) == 0;
}

int xr_start(void)
{
    if (!g_state) {
        g_state = -1;                          /* asked again from inside: no */
        g_state = start() ? 1 : -1;
    }
    return g_state > 0;
}
int xr_on(void) { return g_state > 0; }

void xr_stop(void)
{
    if (g_state <= 0) return;
    g_state = -1;
    pthread_mutex_lock(&g_lock);
    g_quit = 1;
    pthread_mutex_unlock(&g_lock);
    pthread_join(g_thread, NULL);
    place_leave();
    vkDeviceWaitIdle(g_vk.dev);
    xrDestroySession(g_session);
    xrDestroyInstance(g_inst_xr);
}

/* ------------------------------------------------------------------- for the module's thread */
void xr_window(int *w, int *h) { *w = SCREEN_W; *h = SCREEN_H; }

int xr_stay;
int xr_away(void)
{
    pthread_mutex_lock(&g_lock);
    const int r = g_was_focused && !g_focused && !g_quit;
    pthread_mutex_unlock(&g_lock);
    static double t0; static float from, to;                        /* SM64_HOST_AWAY=20-30, a test aid: nobody looks from the 20th to the 30th second */
    if (!t0) { const char *e = getenv("SM64_HOST_AWAY"); t0 = now_s(); if (e) sscanf(e, "%f-%f", &from, &to); }
    const double t = now_s() - t0;
    return !xr_stay && ((r && !unworn()) || (t >= from && t < to));
}

int xr_event(uint32_t *m, uint32_t *w, uint32_t *l)
{
    const unsigned n = sizeof g_ev / sizeof *g_ev;
    pthread_mutex_lock(&g_lock);
    const int some = g_ev_in != g_ev_out;
    if (some) { *m = g_ev[g_ev_out % n].m; *w = g_ev[g_ev_out % n].w; *l = g_ev[g_ev_out++ % n].l; }
    pthread_mutex_unlock(&g_lock);
    return some;
}
int xr_pen(void) { pthread_mutex_lock(&g_lock); const int r = g_pen; pthread_mutex_unlock(&g_lock); return r; }
int xr_pad(CoopPad *out)
{
    pthread_mutex_lock(&g_lock);
    const int r = g_pad.connected;
    if (r) *out = g_pad;
    pthread_mutex_unlock(&g_lock);
    return r;
}
