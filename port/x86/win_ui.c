/* port/x86/win_ui.c -- USER32 and GDI32 without a screen: one window that has the focus, is X86_SIZE large (1280x720), and
   whose picture is what StretchDIBits brings; X86_SHOT=FILE.bmp keeps the last one. Without X86_SIZE the window is the headset's (host.c). */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include "run.h"
#include "host_x86.h"
#include "hooks.h"
#include "clip.h"
static int g_host; static u32 g_mouse;
static u32 g_proc, g_quit, g_style = 0x10CF0000u, g_w = 1280, g_h = 720, g_shots;
static struct { u32 msg, w, l; } g_q[256]; static u32 g_in, g_out;
#define HWND 0x00050001u
static u8 g_keys[256];                                       /* the ones held down */
static void post(u32 m, u32 w, u32 l) { if (g_in - g_out < 256) { g_q[g_in & 255].msg = m; g_q[g_in & 255].w = w; g_q[g_in++ & 255].l = l; } }
W(RegisterClassA, 1) { g_proc = L32(a[0] + 4); return 0xC001; }
W(RegisterClassExA, 1) { g_proc = L32(a[0] + 8); return 0xC001; }
W(CreateWindowExA, 12)
{
    const char *s = getenv("X86_SIZE"); if (s) sscanf(s, "%ux%u", &g_w, &g_h); else g_host = host_open(a[2], &g_w, &g_h);
    if (!g_proc) return win_error(1407);
    const u32 at = heap_get(48);
    for (u32 k = 0; k < 12; ++k) S32(at + 4 * k, a[11 - k]);
    CALL(c, g_proc, HWND, 0x81, 0, at); CALL(c, g_proc, HWND, 1, 0, at);
    g_style = a[3];
    post(0x18, 1, 0); post(6, 1, 0); post(7, 0, 0); post(5, 0, g_h << 16 | g_w); post(15, 0, 0);
    return HWND;
}
W(DefWindowProcA, 4) { switch (a[1]) { case 0x81: return 1; case 0x10: post(0x12, 0, 0); return 0; default: return 0; } }
W(CallWindowProcA, 5) { return CALL(c, a[0], a[1], a[2], a[3], a[4]); }
/* F6, "report a problem": on Windows the launcher has this key for itself while the game runs. hook/StartupHook.cs waits for this signal */
static void report_key(u32 l)
{
    const char *who = getenv("SM64DS_F6_PID");
    const int pid = who ? atoi(who) : 0;
    if (pid > 1 && !(l & 0x40000000u)) kill(pid, SIGUSR1);
}
static u32 peek(u32 at, int take)
{
    u32 m, w, l;
    while (g_host && g_in - g_out < 200 && host_event(&m, &w, &l)) { if (m >= 0x200 && m <= 0x209) g_mouse = l; if (m == 5 && l) { g_w = l & 0xFFFF; g_h = l >> 16; } if ((m == 0x100 || m == 0x101) && w < 256) g_keys[w] = m == 0x100; if ((m == 0x100 || m == 0x101) && w == 0x75) { if (m == 0x100) report_key(l); continue; } post(m, w, l); }
    if (g_in == g_out) { if (!g_quit) return 0; S32(at, 0); S32(at + 4, 0x12); S32(at + 8, 0); return 1; }
    const u32 k = g_out & 255; S32(at, HWND); S32(at + 4, g_q[k].msg); S32(at + 8, g_q[k].w); S32(at + 12, g_q[k].l); S32(at + 16, (u32)(win_now() / 10000)); S64(at + 20, 0);
    if (take) ++g_out;
    return 1;
}
W(PeekMessageA, 5)
{
    const u32 r = peek(a[0], (int)a[4] & 1);
    if (!r && g_host) host_stay(CALL(c, AT_online_why) || CALL(c, AT_lobby_open));      /* others play along: the game goes on without the headset */
    if (!r && g_host) host_menu(L32(AT_menu_on) || CALL(c, AT_pause_on) || CALL(c, AT_lobby_open));
    return r;
}
/* a key's letter, as Windows makes it of a US keyboard. shortcut: other layouts write the letter that a US one has there */
static u32 letter(u32 vk, int shift)
{
    static const char digits[] = ")!@#$%^&*(", plain[] = ";=,-./`[\\]'", high[] = ":+<_>?~{|}\"";
    if (vk >= 'A' && vk <= 'Z') return shift ? vk : vk + 32;
    if (vk >= '0' && vk <= '9') return shift ? (u32)digits[vk - '0'] : vk;
    if (vk >= 0x60 && vk <= 0x69) return vk - 0x30;
    if (vk >= 0xBA && vk <= 0xC0) return (u32)(shift ? high : plain)[vk - 0xBA];
    if (vk >= 0xDB && vk <= 0xDE) return (u32)(shift ? high : plain)[vk - 0xDB + 7];
    return vk == 8 || vk == 9 || vk == 13 || vk == 27 || vk == 32 ? vk : 0;
}
W(TranslateMessage, 1)
{
    const u32 m = L32(a[0] + 4), vk = L32(a[0] + 8) & 255;
    if (m != 0x100) return 0;
    const u32 ch = g_keys[0x11] ? 0 : letter(vk, g_keys[0x10]);
    if (ch) post(0x102, ch, L32(a[0] + 12));
    return 1;
}
W(DispatchMessageA, 1) { return g_proc && L32(a[0]) ? CALL(c, g_proc, L32(a[0]), L32(a[0] + 4), L32(a[0] + 8), L32(a[0] + 12)) : 0; }
W(PostMessageA, 4) { post(a[1], a[2], a[3]); return 1; }
W(SendMessageA, 4) { return CALL(c, g_proc, a[0], a[1], a[2], a[3]); }
W(PostQuitMessage, 1) { g_quit = 1; return 0; }
W(DestroyWindow, 1) { CALL(c, g_proc, HWND, 2, 0, 0); return 1; }
W(ShowWindow, 2) { return 1; }
W(UpdateWindow, 1) { return 1; }
W(IsWindow, 1) { return a[0] == HWND; }
W(IsWindowVisible, 1) { return 1; }
W(IsIconic, 1) { return 0; }
W(IsZoomed, 1) { return 0; }
W(GetForegroundWindow, 0) { return HWND; }
W(SetForegroundWindow, 1) { return 1; }
W(GetActiveWindow, 0) { return HWND; }
W(GetFocus, 0) { return HWND; }
W(SetFocus, 1) { return HWND; }
W(GetWindowThreadProcessId, 2) { if (a[1]) S32(a[1], CALL(c, win_function("GetCurrentProcessId"))); return L32(c->fs + 0x24); }
W(GetClassNameA, 3) { return to_guest(a[1], a[2], "SM64DS"); }
W(GetWindowTextA, 3) { return to_guest(a[1], a[2], "SM64DS"); }
W(SetWindowTextA, 2) { return 1; }
W(EnumWindows, 2) { return 1; }
W(FindWindowA, 2) { return 0; }
W(GetWindowLongA, 2) { return a[1] == (u32)-16 ? g_style : a[1] == (u32)-4 ? g_proc : 0; }
W(SetWindowLongA, 3) { u32 was = 0; if (a[1] == (u32)-16) { was = g_style; g_style = a[2]; } else if (a[1] == (u32)-4) { was = g_proc; g_proc = a[2]; } return was; }
W(SetWindowPos, 7) { return 1; }
W(MoveWindow, 6) { return 1; }
static u32 rect(u32 at, u32 l, u32 t, u32 r, u32 b) { S32(at, l); S32(at + 4, t); S32(at + 8, r); S32(at + 12, b); return 1; }
W(GetClientRect, 2) { return rect(a[1], 0, 0, g_w, g_h); }
W(GetWindowRect, 2) { return rect(a[1], 0, 0, g_w, g_h); }
W(AdjustWindowRect, 3) { return 1; }
W(AdjustWindowRectEx, 4) { return 1; }
W(ClientToScreen, 2) { return 1; }
W(ScreenToClient, 2) { return 1; }
W(ValidateRect, 2) { return 1; }
W(InvalidateRect, 3) { return 1; }
W(BeginPaint, 2) { memset(AT(a[1]), 0, 64); S32(a[1], 0x60001); return 0x60001; }
W(EndPaint, 2) { return 1; }
W(GetWindowPlacement, 2) { memset(AT(a[1]), 0, 44); S32(a[1], 44); S32(a[1] + 8, 1); return rect(a[1] + 28, 0, 0, g_w, g_h); }
W(SetWindowPlacement, 2) { return 1; }
W(MonitorFromWindow, 2) { return 0x70001; }
W(MonitorFromPoint, 3) { return 0x70001; }
W(GetMonitorInfoA, 2) { rect(a[1] + 4, 0, 0, g_w, g_h); rect(a[1] + 20, 0, 0, g_w, g_h); S32(a[1] + 36, 1); if (L32(a[1]) >= 72) to_guest(a[1] + 40, 32, "\\\\.\\DISPLAY1"); return 1; }
W(EnumDisplaySettingsA, 3) { memset(AT(a[2]), 0, 156); S16(a[2] + 36, 156); S32(a[2] + 40, 0x5C0000); S32(a[2] + 104, 32); S32(a[2] + 108, g_w); S32(a[2] + 112, g_h); S32(a[2] + 120, 120); return a[1] == ~0u || a[1] == 0; }
W(GetSystemMetrics, 1) { switch (a[0]) { case 0: case 16: case 78: return g_w; case 1: case 17: case 79: return g_h; case 80: return 1; default: return 0; } }
W(SetProcessDPIAware, 0) { return 1; }
W(GetDpiForWindow, 1) { return 96; }
W(GetSystemPowerStatus, 1) { S64(a[0], 0); S8(a[0], 1); S8(a[0] + 1, 128); S32(a[0] + 4, ~0u); S32(a[0] + 8, ~0u); return 1; }
W(LoadCursorA, 2) { return 0x80001; }
W(LoadIconA, 2) { return 0x80002; }
W(SetCursor, 1) { return 0x80001; }
W(ShowCursor, 1) { return a[0] ? 0 : ~0u; }
W(ClipCursor, 1) { return 1; }
W(SetCapture, 1) { return 0; }
W(ReleaseCapture, 0) { return 1; }
W(GetCursorPos, 1) { S32(a[0], (i16)g_mouse); S32(a[0] + 4, (i32)g_mouse >> 16); return 1; }
W(SetCursorPos, 2) { return 1; }
static u32 key(u32 vk) { return !g_host ? 0 : vk < 256 && g_keys[vk] ? 0x8000 : host_key(vk); }
W(GetAsyncKeyState, 1) { return key(a[0]); }
W(GetKeyState, 1) { return key(a[0]); }
W(MapVirtualKeyA, 2) { return 0; }
W(SetTimer, 4) { return 1; }
W(KillTimer, 2) { return 1; }
W(MessageBoxA, 4) { fprintf(stderr, "[win] message: %s: %s\n", a[2] ? STR(a[2]) : "", a[1] ? STR(a[1]) : ""); return a[3] & 4 ? 6 : 1; }
W(OpenClipboard, 1) { return 1; }
W(CloseClipboard, 0) { return 1; }
W(EmptyClipboard, 0) { return 1; }
W(SetClipboardData, 2) { if (a[0] != 1 || !a[1]) return 0; clip_put(STR(a[1])); heap_put(a[1]); return a[1]; }        /* CF_TEXT; the memory is ours from here on */
W(GetClipboardData, 1) { static u32 at; char s[512]; if (a[0] != 1 || !clip_get(s, sizeof s)) return 0; if (!at) at = heap_get(sizeof s); to_guest(at, sizeof s, s); return at; }
W(GetDC, 1) { return 0x60001; }
W(ReleaseDC, 2) { return 1; }
W(PatBlt, 6) { return 1; }
W(SetStretchBltMode, 2) { return 1; }
W(SetBrushOrgEx, 4) { return 1; }
W(GetDeviceCaps, 2) { return a[1] == 116 ? 120 : a[1] == 88 || a[1] == 90 ? 96 : a[1] == 12 ? 32 : 0; }
W(StretchDIBits, 13)
{
    const char *const to = getenv("X86_SHOT"); const u32 bi = a[10], w = L32(bi + 4), h = L32(bi + 8), n = (u32)abs((int)h), bpp = L16(bi + 14);
    ++g_shots;
    if (g_host) {                       /* rows from the bottom up unless the height is negative */
        const i32 line = (i32)w * 4, step = (i32)h < 0 ? line : -line, dst[4] = {(i32)a[1], (i32)a[2], (i32)a[3], (i32)a[4]};
        if (bpp != 32 || a[5] + a[7] > w || a[6] + a[8] > n) return 0;
        host_show(a[9] + (step < 0 ? (n - 1) * (u32)line : 0) + a[6] * (u32)step + 4 * a[5], a[7], a[8], step, dst);
        return a[8];
    }
    if (to && bpp == 32 && w * n < 1u << 24) {
        FILE *f = fopen(to, "wb");
        const u32 head[] = {54 + w * n * 4, 0, 54, 40, w, h, 1u | 32u << 16, 0, w * n * 4, 0, 0, 0, 0};
        if (f) { fwrite("BM", 1, 2, f); fwrite(head, 1, 52, f); fwrite(AT(a[9]), 4, w * n, f); fclose(f); }
    }
    if (win_verbose && g_shots % 100 == 1) fprintf(stderr, "[win] picture %u: %ux%d\n", g_shots, w, (int)h);
    return n;
}
