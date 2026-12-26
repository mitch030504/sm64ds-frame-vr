/* port/x86/win_file.c -- files, folders, the environment and text for win.c. Z:\ is the whole of Linux' file tree, as under
   Wine; names are found whatever their capitals. The program's text is UTF-8. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include "run.h"
int win_close(u32 h); int win_dup(u32 h); u32 win_process(pid_t pid); void win_set_named(const char *start);
extern char **environ;

/* ---- text */
u32 to_guest(u32 at, u32 room, const char *s) { const u32 n = (u32)strlen(s); if (at && room) { const u32 k = n < room ? n : room - 1; memcpy(AT(at), s, k); S8(at + k, 0); } return n; }
static u32 wlen(u32 at) { u32 n = 0; while (L16(at + 2 * n)) ++n; return n; }
/* UTF-8 to UTF-16 and back; n: units to read. Without room only counted. */
static u32 widen(u32 out, u32 room, const char *s, u32 n)
{
    u32 k = 0;
    for (u32 i = 0; i < n; ) {
        const u8 b = (u8)s[i]; u32 v = b, more = b >= 0xF0 && b < 0xF8 ? 3 : b >= 0xE0 && b < 0xF0 ? 2 : b >= 0xC2 && b < 0xE0 ? 1 : 0;
        ++i;
        if (more) { v = b & (0x3Fu >> more); for (; more && i < n && ((u8)s[i] & 0xC0) == 0x80; --more) v = v << 6 | ((u8)s[i++] & 0x3F); if (more) v = 0xFFFD; }
        else if (b >= 0x80) v = 0xFFFD;
        if (v >= 0x10000) { if (room) { if (k + 2 > room) return 0; S16(out + 2 * k, 0xD800 + ((v - 0x10000) >> 10)); S16(out + 2 * k + 2, 0xDC00 + ((v - 0x10000) & 0x3FF)); } k += 2; }
        else { if (room) { if (k + 1 > room) return 0; S16(out + 2 * k, v); } ++k; }
    }
    return k;
}
static u32 narrow_to(char *out, u32 room, u32 at, u32 n)
{
    u32 k = 0;
    for (u32 i = 0; i < n; ++i) {
        u32 v = L16(at + 2 * i); char b[4]; u32 l;
        if (v >= 0xD800 && v < 0xDC00 && i + 1 < n && (L16(at + 2 * i + 2) & 0xFC00) == 0xDC00) v = 0x10000 + ((v - 0xD800) << 10) + (L16(at + 2 * ++i) - 0xDC00u);
        if (v < 0x80) { b[0] = (char)v; l = 1; } else if (v < 0x800) { b[0] = (char)(0xC0 | v >> 6); b[1] = (char)(0x80 | (v & 63)); l = 2; }
        else if (v < 0x10000) { b[0] = (char)(0xE0 | v >> 12); b[1] = (char)(0x80 | (v >> 6 & 63)); b[2] = (char)(0x80 | (v & 63)); l = 3; }
        else { b[0] = (char)(0xF0 | v >> 18); b[1] = (char)(0x80 | (v >> 12 & 63)); b[2] = (char)(0x80 | (v >> 6 & 63)); b[3] = (char)(0x80 | (v & 63)); l = 4; }
        if (room) { if (k + l > room) return 0; memcpy(out + k, b, l); }
        k += l;
    }
    return k;
}
static char *wide(char out[4096], u32 at) { const u32 k = narrow_to(out, 4095, at, wlen(at)); out[k] = 0; return out; }
W(MultiByteToWideChar, 6) { const u32 n = a[3] == ~0u ? (u32)strlen(STR(a[2])) + 1 : a[3], r = widen(a[4], a[5], STR(a[2]), n); return r || !n ? r : win_error(122); }
W(WideCharToMultiByte, 8) { const u32 n = a[3] == ~0u ? wlen(a[2]) + 1 : a[3], r = narrow_to(STR(a[4]), a[5], a[2], n); if (a[7]) S32(a[7], 0); return r || !n ? r : win_error(122); }
W(IsDBCSLeadByte, 1) { return 0; }
W(GetACP, 0) { return 65001; }
W(GetOEMCP, 0) { return 65001; }
W(IsValidCodePage, 1) { return a[0] == 65001 || a[0] == 1252 || a[0] == 437; }
W(GetCPInfo, 2) { memset(AT(a[1]), 0, 18); S32(a[1], a[0] == 65001 ? 4 : 1); S8(a[1] + 4, '?'); return 1; }
W(GetConsoleOutputCP, 0) { return 65001; }
W(SetConsoleOutputCP, 1) { return 1; }
W(GetUserDefaultLCID, 0) { return 0x409; }
W(IsValidLocale, 2) { return a[0] == 0x409; }
W(EnumSystemLocalesW, 2) { return 1; }
W(GetUserDefaultLocaleName, 2) { return widen(a[0], a[1], "en-US", 6); }
W(IsValidLocaleName, 1) { return 1; }
W(GetStringTypeW, 4)
{
    const u32 n = a[2] == ~0u ? wlen(a[1]) + 1 : a[2];
    for (u32 k = 0; k < n; ++k) {
        const u32 v = L16(a[1] + 2 * k); u32 t = 0;
        if (a[0] == 1 && v < 128) t = (isupper((int)v) ? 1u : 0) | (islower((int)v) ? 2u : 0) | (isdigit((int)v) ? 4u : 0) | (isspace((int)v) ? 8u : 0) | (ispunct((int)v) ? 16u : 0) | (iscntrl((int)v) ? 32u : 0) | (v == ' ' || v == 9 ? 64u : 0) | (isxdigit((int)v) ? 128u : 0) | (isalpha((int)v) ? 256u : 0) | 512u;
        else if (a[0] == 1) t = 0x300;
        S16(a[3] + 2 * k, t);
    }
    return 1;
}
static u32 mapped(u32 how, u32 from, u32 n, u32 to, u32 room)
{
    if (n == ~0u) n = wlen(from) + 1;
    if (!room) return n;
    if (room < n) return win_error(122);
    for (u32 k = 0; k < n; ++k) { u32 v = L16(from + 2 * k); if (how & 0x100 && ((v >= 'A' && v <= 'Z') || (v >= 0xC0 && v <= 0xDE && v != 0xD7))) v += 32; else if (how & 0x200 && ((v >= 'a' && v <= 'z') || (v >= 0xE0 && v <= 0xFE && v != 0xF7))) v -= 32; S16(to + 2 * k, v); }
    return n;
}
W(LCMapStringW, 6) { return mapped(a[1], a[2], a[3], a[4], a[5]); }
W(LCMapStringEx, 9) { return mapped(a[1], a[2], a[3], a[4], a[5]); }
W(CompareStringW, 6)
{
    const u32 n = a[3] == ~0u ? wlen(a[2]) : a[3], m = a[5] == ~0u ? wlen(a[4]) : a[5];
    for (u32 k = 0; k < n && k < m; ++k) { int x = L16(a[2] + 2 * k), y = L16(a[4] + 2 * k); if (a[1] & 1) { x = x < 128 ? tolower(x) : x; y = y < 128 ? tolower(y) : y; } if (x != y) return x < y ? 1 : 3; }
    return n < m ? 1 : n > m ? 3 : 2;
}
W(GetDateFormatW, 6) { return 0; }
W(GetTimeFormatW, 6) { return 0; }
W(lstrlenA, 1) { return a[0] ? (u32)strlen(STR(a[0])) : 0; }
W(lstrcpyA, 2) { strcpy(STR(a[0]), STR(a[1])); return a[0]; }
W(lstrcatA, 2) { strcat(STR(a[0]), STR(a[1])); return a[0]; }
W(lstrcpynA, 3) { to_guest(a[0], a[2], STR(a[1])); return a[0]; }

/* ---- names of files */
void windows_path(char out[4096], const char *host) { snprintf(out, 4096, "Z:%s", host); for (char *p = out; *p; ++p) if (*p == '/') *p = '\\'; }
/* walks down the name; a part that isn't there is looked for with other capitals; what is new stays as written */
void host_path(char out[4096], const char *w)
{
    char s[4096]; size_t n = 0;
    if (!strncmp(w, "\\\\?\\", 4) || !strncmp(w, "\\\\.\\", 4)) w += 4;
    snprintf(s, sizeof s, "%s", w);
    for (char *p = s; *p; ++p) if (*p == '\\') *p = '/';
    char *p = s;
    if (isalpha((u8)p[0]) && p[1] == ':') { const int z = tolower(p[0]) == 'z'; p += 2; if (!z) { n = (size_t)snprintf(out, 4096, "%s/drive_%c", win_dir, tolower(s[0])); } else if (*p != '/') { p = s; n = 0; memmove(p, p + 2, strlen(p + 2) + 1); } }
    if (!n && *p == '/') out[n] = 0;
    else if (!n) { if (!getcwd(out, 4096)) strcpy(out, "."); n = strlen(out); if (n == 1 && out[0] == '/') n = 0; }
    for (char *save, *q = strtok_r(p, "/", &save); q; q = strtok_r(NULL, "/", &save)) {
        if (!strcmp(q, ".")) continue;
        if (!strcmp(q, "..")) { while (n && out[--n] != '/') ; out[n] = 0; continue; }
        const size_t was = n;
        n += (size_t)snprintf(out + n, 4096 - n, "/%s", q);
        if (n >= 4096) { errno = ENAMETOOLONG; out[0] = 0; return; }
        struct stat st;
        if (lstat(out, &st)) {
            out[was] = 0;
            DIR *d = opendir(was ? out : "/"); struct dirent *e; const char *real = q;
            while (d && (e = readdir(d))) if (!strcasecmp(e->d_name, q)) { real = e->d_name; break; }
            n = was + (size_t)snprintf(out + was, 4096 - was, "/%s", real);
            if (d) closedir(d);
        }
    }
    if (!n) strcpy(out, "/");
}
static u32 host_error(void)
{
    switch (errno) { case ENOENT: return win_error(2); case ENOTDIR: return win_error(3); case EACCES: case EPERM: case EISDIR: return win_error(5); case EEXIST: return win_error(183); case ENOTEMPTY: return win_error(145); case ENOSPC: return win_error(112); case EMFILE: return win_error(4); default: return win_error(87); }
}

/* ---- open files */
enum { F_NONE, F_FILE, F_CONSOLE, F_FIND };
static struct File { int kind, fd; DIR *dir; char name[4096], mask[256]; } *g_file[2048];
#define FILES_AT 0x20000u
static struct File *file(u32 h) { const u32 k = (h - FILES_AT) / 4; return h >= FILES_AT && k < 2048 && !(h & 3) ? g_file[k] : NULL; }
static u32 file_new(int kind, int fd)
{
    for (u32 k = 0; k < 2048; ++k) if (!g_file[k]) { g_file[k] = calloc(1, sizeof **g_file); g_file[k]->kind = kind; g_file[k]->fd = fd; return FILES_AT + 4 * k; }
    win_error(4); return ~0u;
}
static u32 g_std[3];
W(GetStdHandle, 1) { const u32 k = ~a[0] - 9u; return k < 3 ? g_std[k] : ~0u; }      /* -10, -11, -12 */
W(SetStdHandle, 2) { const u32 k = ~a[0] - 9u; if (k < 3) g_std[k] = a[1]; return 1; }
W(CloseHandle, 1)
{
    struct File *f = file(a[0]);
    if (!f) return win_close(a[0]) ? 1 : win_error(6);
    if (f->dir) closedir(f->dir);
    if (f->fd > 2) close(f->fd);
    free(f); g_file[(a[0] - FILES_AT) / 4] = NULL;
    return 1;
}
W(FindClose, 1) { return w_CloseHandle(c, a); }
W(DuplicateHandle, 7)
{
    struct File *f = file(a[1]);
    if (f) { const u32 h = file_new(f->kind, dup(f->fd)); if (h == ~0u) return 0; strcpy(file(h)->name, f->name); S32(a[3], h); return 1; }
    S32(a[3], a[1]); if (a[1] < 0xFFFFFFF0u && !(a[6] & 1)) win_dup(a[1]);
    return 1;
}
/* \\.\pipe\discord-ipc-N, for "what I'm playing" on one's profile: on Linux a socket in the user's own folder, for a Flatpak or a Snap further in.
   Tests (X86_NET_TO) never reach the real one, only one in the folder X86_DISCORD. */
static int discord(const char *pipe)
{
    static const char *const in[] = {"", "app/com.discordapp.Discord/", ".flatpak/com.discordapp.Discord/xdg-run/", "app/dev.vencord.Vesktop/", ".flatpak/dev.vencord.Vesktop/xdg-run/", "snap.discord/"};
    const char *at = getenv("X86_DISCORD"); if (!at) at = getenv("X86_NET_TO") ? NULL : getenv("XDG_RUNTIME_DIR");
    for (size_t k = 0; at && !strchr(pipe, '/') && k < sizeof in / sizeof *in; ++k) {
        struct sockaddr_un to = {.sun_family = AF_UNIX};
        if (snprintf(to.sun_path, sizeof to.sun_path, "%s/%s%s", at, in[k], pipe) >= (int)sizeof to.sun_path) continue;
        const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0 && !connect(fd, (struct sockaddr *)&to, sizeof to)) return fd;
        if (fd >= 0) close(fd);
    }
    return -1;
}
static u32 create(const char *name, u32 access, u32 how, u32 attr)
{
    if (!strncasecmp(name, "\\\\.\\pipe\\", 9)) {
        const int fd = !strncasecmp(name + 9, "discord-ipc-", 12) ? discord(name + 9) : -1;
        if (fd < 0) { win_error(2); return ~0u; }
        const u32 h = file_new(F_FILE, fd); if (h == ~0u) close(fd);
        return h;
    }
    char p[4096]; struct stat st;
    if (!strcasecmp(name, "NUL")) strcpy(p, "/dev/null");
    else if (!strcasecmp(name, "CONOUT$") || !strcasecmp(name, "CONIN$")) { win_error(2); return ~0u; }
    else host_path(p, name);
    const int there = !stat(p, &st);
    if (there && S_ISDIR(st.st_mode) && !(attr & 0x02000000u)) { win_error(5); return ~0u; }
    int fl = O_CLOEXEC | (access & 0x50000002u ? (access & 0x80000001u ? O_RDWR : O_WRONLY) : O_RDONLY);
    if ((access & 0x40000000u) == 0 && (access & 4) && !(access & 2)) fl = O_WRONLY | O_APPEND | O_CLOEXEC;
    switch (how) { case 1: fl |= O_CREAT | O_EXCL; break; case 2: fl |= O_CREAT | O_TRUNC; break; case 4: fl |= O_CREAT; break; case 5: fl |= O_TRUNC; break; default: break; }
    const int fd = open(p, fl, 0644);
    if (win_verbose) fprintf(stderr, "[win] open %s -> %d\n", p, fd);
    if (fd < 0) { host_error(); if (how == 1 && errno == EEXIST) win_error(80); return ~0u; }
    const u32 h = file_new(F_FILE, fd);
    if (h == ~0u) { close(fd); return h; }
    strcpy(file(h)->name, p);
    win_error(there && (how == 2 || how == 4) ? 183 : 0);
    return h;
}
W(CreateFileA, 7) { return create(STR(a[0]), a[1], a[4], a[5]); }
W(CreateFileW, 7) { char n[4096]; return create(wide(n, a[0]), a[1], a[4], a[5]); }
static int is_wait(int fd) { struct stat s; return !fstat(fd, &s) && !S_ISREG(s.st_mode); }
W(ReadFile, 5)
{
    struct File *f = file(a[0]);
    if (a[3]) S32(a[3], 0);
    if (!f) return win_error(6);
    ssize_t n;
    if (is_wait(f->fd)) { win_leave(); n = read(f->fd, AT(a[1]), a[2]); win_enter(); }
    else {                                                     /* into pages the kernel may find read-only: those of GetWriteWatch */
        for (u32 p = a[1]; p < a[1] + a[2]; p = (p & ~4095u) + 4096) { volatile u8 *b = AT(p); *b = *b; }
        size_t done = 0; n = 0;
        while (done < a[2] && (n = read(f->fd, AT(a[1] + (u32)done), a[2] - done)) > 0) done += (size_t)n;
        if (n >= 0) n = (ssize_t)done;
    }
    if (n < 0) return host_error();
    if (!n && is_wait(f->fd)) return win_error(109);
    if (a[3]) S32(a[3], (u32)n);
    return 1;
}
W(WriteFile, 5)
{
    struct File *f = file(a[0]); u32 done = 0;
    if (a[3]) S32(a[3], 0);
    if (!f) return win_error(6);
    const int slow = is_wait(f->fd);
    while (done < a[2]) { if (slow) win_leave(); const ssize_t n = write(f->fd, AT(a[1] + done), a[2] - done); if (slow) win_enter(); if (n < 0) { if (errno == EINTR) continue; return host_error(); } done += (u32)n; }
    if (a[3]) S32(a[3], done);
    return 1;
}
W(FlushFileBuffers, 1) { struct File *f = file(a[0]); if (!f) return win_error(6); win_leave(); fsync(f->fd); win_enter(); return 1; }
W(GetFileSizeEx, 2) { struct File *f = file(a[0]); struct stat s; if (!f || fstat(f->fd, &s)) return win_error(6); S64(a[1], (u64)s.st_size); return 1; }
W(GetFileSize, 2) { struct File *f = file(a[0]); struct stat s; if (!f || fstat(f->fd, &s)) { win_error(6); return ~0u; } if (a[1]) S32(a[1], (u32)((u64)s.st_size >> 32)); return (u32)s.st_size; }
W(SetFilePointerEx, 5) { struct File *f = file(a[0]); if (!f) return win_error(6); const off_t o = lseek(f->fd, (off_t)((u64)a[2] << 32 | a[1]), (int)a[4]); if (o < 0) return win_error(131); if (a[3]) S64(a[3], (u64)o); return 1; }
W(SetFilePointer, 4) { struct File *f = file(a[0]); if (!f) { win_error(6); return ~0u; } const i64 d = a[2] ? (i64)((u64)L32(a[2]) << 32 | a[1]) : (i32)a[1]; const off_t o = lseek(f->fd, d, (int)a[3]); if (o < 0) { win_error(131); return ~0u; } win_error(0); if (a[2]) S32(a[2], (u32)((u64)o >> 32)); return (u32)o; }
W(SetEndOfFile, 1) { struct File *f = file(a[0]); return f && !ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR)) ? 1 : win_error(6); }
W(GetFileType, 1) { struct File *f = file(a[0]); struct stat s; if (!f || fstat(f->fd, &s)) return win_error(6); win_error(0); return S_ISREG(s.st_mode) || S_ISDIR(s.st_mode) ? 1 : S_ISCHR(s.st_mode) ? 2 : 3; }
W(LockFileEx, 6) { return 1; }
W(UnlockFileEx, 5) { return 1; }
W(CreatePipe, 4) { int p[2]; if (pipe2(p, O_CLOEXEC)) return host_error(); S32(a[0], file_new(F_FILE, p[0])); S32(a[1], file_new(F_FILE, p[1])); return 1; }
W(PeekNamedPipe, 6) { struct File *f = file(a[0]); int n = 0; if (!f) return win_error(6); if (ioctl(f->fd, FIONREAD, &n)) return win_error(109); if (!n) { struct pollfd q = {f->fd, POLLIN, 0}; if (poll(&q, 1, 0) > 0 && q.revents & POLLHUP) return win_error(109); } if (a[3]) S32(a[3], 0); if (a[4]) S32(a[4], (u32)n); if (a[5]) S32(a[5], 0); return 1; }
W(GetConsoleMode, 2) { return win_error(6); }
W(SetConsoleMode, 2) { return win_error(6); }
W(WriteConsoleW, 5) { char b[4096]; const u32 n = narrow_to(b, sizeof b, a[1], a[2]); fwrite(b, 1, n, stderr); if (a[3]) S32(a[3], a[2]); return 1; }
W(ReadConsoleW, 5) { return 0; }
W(SetConsoleCtrlHandler, 2) { return 1; }
W(SetConsoleTitleA, 1) { return 1; }

/* ---- what is there */
#define FT(t) ((u64)(t).tv_sec * 10000000u + (u64)(t).tv_nsec / 100 + 116444736000000000ull)
static u32 attributes(const struct stat *s) { return S_ISDIR(s->st_mode) ? 16 : 128 | (s->st_mode & 0200 ? 0 : 1); }
static void details(u32 at, const struct stat *s) { S32(at, attributes(s)); S64(at + 4, FT(s->st_mtim)); S64(at + 12, FT(s->st_atim)); S64(at + 20, FT(s->st_mtim)); S32(at + 28, (u32)((u64)s->st_size >> 32)); S32(at + 32, (u32)s->st_size); }
static int look(const char *name, struct stat *s) { char p[4096]; host_path(p, name); if (stat(p, s)) { host_error(); return 0; } return 1; }
W(GetFileAttributesA, 1) { struct stat s; return look(STR(a[0]), &s) ? attributes(&s) : ~0u; }
W(GetFileAttributesW, 1) { char n[4096]; struct stat s; return look(wide(n, a[0]), &s) ? attributes(&s) : ~0u; }
W(GetFileAttributesExA, 3) { struct stat s; if (!look(STR(a[0]), &s)) return 0; details(a[2], &s); return 1; }
W(GetFileAttributesExW, 3) { char n[4096]; struct stat s; if (!look(wide(n, a[0]), &s)) return 0; details(a[2], &s); return 1; }
W(SetFileAttributesA, 2) { return 1; }
W(SetFileTime, 4) { return 1; }
W(GetFileTime, 4) { struct File *f = file(a[0]); struct stat s; if (!f || fstat(f->fd, &s)) return win_error(6); for (int k = 1; k < 4; ++k) if (a[k]) S64(a[k], FT(s.st_mtim)); return 1; }
W(GetFileInformationByHandle, 2)
{
    struct File *f = file(a[0]); struct stat s;
    if (!f || fstat(f->fd, &s)) return win_error(6);
    S32(a[1], attributes(&s)); S64(a[1] + 4, FT(s.st_mtim)); S64(a[1] + 12, FT(s.st_atim)); S64(a[1] + 20, FT(s.st_mtim)); S32(a[1] + 28, (u32)s.st_dev);
    S32(a[1] + 32, (u32)((u64)s.st_size >> 32)); S32(a[1] + 36, (u32)s.st_size); S32(a[1] + 40, (u32)s.st_nlink); S64(a[1] + 44, 0); S32(a[1] + 44, (u32)((u64)s.st_ino >> 32)); S32(a[1] + 48, (u32)s.st_ino);
    return 1;
}
W(GetDriveTypeA, 1) { return 3; }
W(GetDriveTypeW, 1) { return 3; }
W(GetDiskFreeSpaceExA, 4) { for (int k = 1; k < 4; ++k) if (a[k]) S64(a[k], 20000000000ull); return 1; }
/* the next entry that fits, as WIN32_FIND_DATA; w: with a wide name */
static int found(struct File *f, u32 at, int w)
{
    struct dirent *e; struct stat s; char p[4400];
    while ((e = readdir(f->dir))) {
        if (fnmatch(f->mask, e->d_name, FNM_CASEFOLD | FNM_NOESCAPE)) continue;
        snprintf(p, sizeof p, "%s/%s", f->name, e->d_name);
        if (stat(p, &s)) continue;
        memset(AT(at), 0, w ? 592 : 320);
        S32(at, attributes(&s)); S64(at + 4, FT(s.st_mtim)); S64(at + 12, FT(s.st_atim)); S64(at + 20, FT(s.st_mtim)); S32(at + 28, (u32)((u64)s.st_size >> 32)); S32(at + 32, (u32)s.st_size);
        if (w) widen(at + 44, 259, e->d_name, (u32)strlen(e->d_name)); else to_guest(at + 44, 260, e->d_name);
        return 1;
    }
    return (int)win_error(18);
}
static u32 find(const char *name, u32 at, int w)
{
    char d[4096], p[4096]; snprintf(d, sizeof d, "%s", name);
    char *cut = NULL; for (char *q = d; *q; ++q) if (*q == '\\' || *q == '/') cut = q;
    const char *mask = cut ? cut + 1 : d;
    char dir[4096]; if (cut) { snprintf(dir, sizeof dir, "%.*s", (int)(cut - d) + 1, d); } else strcpy(dir, ".");
    host_path(p, dir);
    DIR *o = opendir(p);
    if (!o) { host_error(); if (errno == ENOENT) win_error(3); return ~0u; }
    const u32 h = file_new(F_FIND, -1);
    if (h == ~0u) { closedir(o); return h; }
    struct File *f = file(h); f->dir = o; strcpy(f->name, p); snprintf(f->mask, sizeof f->mask, "%s", !strcmp(mask, "*.*") ? "*" : mask);
    if (!found(f, at, w)) { w_CloseHandle(NULL, &h); win_error(2); return ~0u; }
    return h;
}
W(FindFirstFileA, 2) { return find(STR(a[0]), a[1], 0); }
W(FindFirstFileW, 2) { char n[4096]; return find(wide(n, a[0]), a[1], 1); }
W(FindFirstFileExW, 6) { char n[4096]; return find(wide(n, a[0]), a[2], 1); }
W(FindNextFileA, 2) { struct File *f = file(a[0]); return f && f->dir ? (u32)found(f, a[1], 0) : win_error(6); }
W(FindNextFileW, 2) { struct File *f = file(a[0]); return f && f->dir ? (u32)found(f, a[1], 1) : win_error(6); }
static u32 make_dir(const char *n) { char p[4096]; host_path(p, n); return mkdir(p, 0755) ? host_error() : 1; }
W(CreateDirectoryA, 2) { return make_dir(STR(a[0])); }
W(CreateDirectoryW, 2) { char n[4096]; return make_dir(wide(n, a[0])); }
W(RemoveDirectoryA, 1) { char p[4096]; host_path(p, STR(a[0])); return rmdir(p) ? host_error() : 1; }
W(RemoveDirectoryW, 1) { char n[4096], p[4096]; host_path(p, wide(n, a[0])); return rmdir(p) ? host_error() : 1; }
W(DeleteFileA, 1) { char p[4096]; host_path(p, STR(a[0])); return unlink(p) ? host_error() : 1; }
W(DeleteFileW, 1) { char n[4096], p[4096]; host_path(p, wide(n, a[0])); return unlink(p) ? host_error() : 1; }
static u32 move(const char *x, const char *y, u32 how) { char p[4096], q[4096]; struct stat s; host_path(p, x); host_path(q, y); if (!(how & 1) && !stat(q, &s)) return win_error(183); return rename(p, q) ? host_error() : 1; }
W(MoveFileExA, 3) { return move(STR(a[0]), STR(a[1]), a[2]); }
W(MoveFileExW, 3) { char x[4096], y[4096]; return move(wide(x, a[0]), wide(y, a[1]), a[2]); }
W(CopyFileA, 3)
{
    char p[4096], q[4096], b[65536]; host_path(p, STR(a[0])); host_path(q, STR(a[1]));
    const int i = open(p, O_RDONLY | O_CLOEXEC); if (i < 0) return host_error();
    const int o = open(q, O_WRONLY | O_CREAT | O_CLOEXEC | (a[2] ? O_EXCL : O_TRUNC), 0644); if (o < 0) { host_error(); close(i); return 0; }
    ssize_t n; int ok = 1; while ((n = read(i, b, sizeof b)) > 0) if (write(o, b, (size_t)n) != n) ok = 0;
    close(i); return close(o) || !ok || n < 0 ? host_error() : 1;
}
/* a full name without a look at the disk */
static void full(char out[4096], const char *n)
{
    char s[8192], cwd[4096] = "/", *part[256]; int k = 0; const char *drive = "Z:";
    char d[3] = {0};
    if (isalpha((u8)n[0]) && n[1] == ':') { d[0] = n[0]; d[1] = ':'; drive = d; n += 2; if (*n != '\\' && *n != '/') { if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "/"); snprintf(s, sizeof s, "%s/%s", cwd, n); } else snprintf(s, sizeof s, "%s", n); }
    else if (*n == '\\' || *n == '/') snprintf(s, sizeof s, "%s", n);
    else { if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "/"); snprintf(s, sizeof s, "%s/%s", cwd, n); }
    const size_t l = strlen(s); const int tail = l && (s[l - 1] == '/' || s[l - 1] == '\\');
    for (char *save, *q = strtok_r(s, "/\\", &save); q && k < 256; q = strtok_r(NULL, "/\\", &save)) { if (!strcmp(q, ".")) continue; if (!strcmp(q, "..")) { if (k) --k; continue; } part[k++] = q; }
    size_t o = (size_t)snprintf(out, 4096, "%s", drive);
    for (int i = 0; i < k && o < 4096; ++i) o += (size_t)snprintf(out + o, 4096 - o, "\\%s", part[i]);
    if ((!k || tail) && o < 4095) strcpy(out + o, "\\");
}
W(GetFullPathNameA, 4) { char o[4096]; full(o, STR(a[0])); const u32 n = (u32)strlen(o); if (n + 1 > a[1]) return n + 1; to_guest(a[2], a[1], o); if (a[3]) S32(a[3], a[2] + (u32)(strrchr(o, '\\') + 1 - o)); return n; }
W(GetFullPathNameW, 4) { char n[4096], o[4096]; full(o, wide(n, a[0])); const u32 l = widen(0, 0, o, (u32)strlen(o)); if (l + 1 > a[1]) return l + 1; widen(a[2], a[1], o, (u32)strlen(o) + 1); if (a[3]) S32(a[3], a[2] + 2 * (u32)(strrchr(o, '\\') + 1 - o)); return l; }
W(GetLongPathNameA, 3) { char h[4096]; host_path(h, STR(a[0])); if (access(h, F_OK)) return host_error(); const u32 n = (u32)strlen(STR(a[0])); if (n + 1 > a[2]) return n + 1; memmove(AT(a[1]), AT(a[0]), n + 1); return n; }       /* no short names here */
W(GetFinalPathNameByHandleA, 4) { struct File *f = file(a[0]); char o[4096], r[4200]; if (!f) return win_error(6); windows_path(o, f->name); snprintf(r, sizeof r, "\\\\?\\%s", o); return to_guest(a[1], a[2], r); }
W(GetCurrentDirectoryA, 2) { char d[4096], o[4096]; if (!getcwd(d, sizeof d)) return host_error(); windows_path(o, d); const u32 n = (u32)strlen(o); if (n + 1 > a[0]) return n + 1; return to_guest(a[1], a[0], o); }
W(GetCurrentDirectoryW, 2) { char d[4096], o[4096]; if (!getcwd(d, sizeof d)) return host_error(); windows_path(o, d); const u32 n = (u32)strlen(o); if (n + 1 > a[0]) return n + 1; widen(a[1], a[0], o, n + 1); return n; }
W(SetCurrentDirectoryA, 1) { char p[4096]; host_path(p, STR(a[0])); return chdir(p) ? host_error() : 1; }
static void module_name(char out[4096], u32 h) { char p[4200]; snprintf(p, sizeof p, "%s/walk_window.exe", win_dir); windows_path(out, mod_path(h) ? mod_path(h) : p); }
W(GetModuleFileNameA, 3) { char o[4096]; module_name(o, a[0]); return to_guest(a[1], a[2], o); }
W(GetModuleFileNameW, 3) { char o[4096]; module_name(o, a[0]); return widen(a[1], a[2], o, (u32)strlen(o) + 1) - 1; }
W(GetSystemDirectoryA, 2) { return to_guest(a[0], a[1], "C:\\windows\\system32"); }

/* ---- the environment: ours, and the names a Windows program looks for */
static char *g_env[2048]; static int g_envs;
static int env_find(const char *n, size_t l) { for (int k = 0; k < g_envs; ++k) if (!strncasecmp(g_env[k], n, l) && g_env[k][l] == '=') return k; return -1; }
static void env_set(const char *n, const char *v)
{
    const size_t l = strlen(n); const int k = env_find(n, l); char *s = NULL;
    if (v && asprintf(&s, "%s=%s", n, v) < 0) return;
    if (k >= 0) { free(g_env[k]); if (s) g_env[k] = s; else g_env[k] = g_env[--g_envs]; }
    else if (s && g_envs < 2047) g_env[g_envs++] = s;
}
static u32 g_cmd, g_cmdw; static int g_argc; static char **g_argv;
void win_files_init(int argc, char **argv)
{
    char p[4200], w[4096];
    g_argc = argc; g_argv = argv;
    for (int k = 0; k < 3; ++k) g_std[k] = file_new(F_FILE, k);
    for (char **e = environ; *e; ++e) if (!strncmp(*e, "SM64DS_", 7) || !strncmp(*e, "PORT_", 5)) { char *q = strchr(*e, '='); *q = 0; env_set(*e, q + 1); *q = '='; }
    static const char *const at[][2] = {{"TEMP", "user/temp"}, {"TMP", "user/temp"}, {"USERPROFILE", "user"}, {"APPDATA", "user/roaming"}, {"LOCALAPPDATA", "user/local"}};
    for (u32 k = 0; k < sizeof at / sizeof *at; ++k) { snprintf(p, sizeof p, "%s/user", win_dir); mkdir(p, 0755); snprintf(p, sizeof p, "%s/%s", win_dir, at[k][1]); mkdir(p, 0755); windows_path(w, p); env_set(at[k][0], w); }
    env_set("SystemRoot", "C:\\windows"); env_set("COMPUTERNAME", "FRAME"); env_set("USERNAME", "player"); env_set("NUMBER_OF_PROCESSORS", "1");
}
W(GetEnvironmentVariableA, 3) { const char *n = STR(a[0]); const int k = env_find(n, strlen(n)); if (k < 0) return win_error(203); const char *v = strchr(g_env[k], '=') + 1; const u32 l = (u32)strlen(v); if (l + 1 > a[2]) return l + 1; to_guest(a[1], a[2], v); return l; }
W(SetEnvironmentVariableA, 2) { env_set(STR(a[0]), a[1] ? STR(a[1]) : NULL); return 1; }
W(SetEnvironmentVariableW, 2) { char n[4096], v[4096]; env_set(wide(n, a[0]), a[1] ? wide(v, a[1]) : NULL); return 1; }
W(GetEnvironmentStringsW, 0)
{
    u32 n = 1; for (int k = 0; k < g_envs; ++k) n += (u32)strlen(g_env[k]) + 1;
    const u32 at = heap_get(2 * n + 2); u32 o = at;
    for (int k = 0; k < g_envs; ++k) o += 2 * widen(o, 1 << 20, g_env[k], (u32)strlen(g_env[k]) + 1);
    return at;
}
W(FreeEnvironmentStringsW, 1) { heap_put(a[0]); return 1; }
W(GetEnvironmentStrings, 0) { u32 n = 1; for (int k = 0; k < g_envs; ++k) n += (u32)strlen(g_env[k]) + 1; const u32 at = heap_get(n + 1); u32 o = at; for (int k = 0; k < g_envs; ++k) o += to_guest(o, 1 << 20, g_env[k]) + 1; return at; }
W(FreeEnvironmentStringsA, 1) { heap_put(a[0]); return 1; }
static void command_line(void)
{
    char l[32768], m[4096]; module_name(m, 0); size_t n = (size_t)snprintf(l, sizeof l, "\"%s\"", m);
    for (int k = 1; k < g_argc && n < sizeof l; ++k) n += (size_t)snprintf(l + n, sizeof l - n, strchr(g_argv[k], ' ') || !*g_argv[k] ? " \"%s\"" : " %s", g_argv[k]);
    g_cmd = heap_get((u32)strlen(l) + 1); to_guest(g_cmd, 32768, l);
    g_cmdw = heap_get(2 * (u32)strlen(l) + 2); widen(g_cmdw, 32768, l, (u32)strlen(l) + 1);
}
W(GetCommandLineA, 0) { if (!g_cmd) command_line(); return g_cmd; }
W(GetCommandLineW, 0) { if (!g_cmd) command_line(); return g_cmdw; }
W(GetStartupInfoW, 1) { memset(AT(a[0]), 0, 68); S32(a[0], 68); return 0; }
W(GetStartupInfoA, 1) { memset(AT(a[0]), 0, 68); S32(a[0], 68); return 0; }
W(GetTempPathA, 2) { const int k = env_find("TEMP", 4); char p[4200]; snprintf(p, sizeof p, "%s\\", strchr(g_env[k], '=') + 1); return to_guest(a[1], a[0], p); }
/* The program starts itself again for some menus and for online worlds: the same translation, with the new arguments. In Windows the old one then waits until
   the new one draws, and leaves. Here the old one is told so at once, and becomes the new one when it has left (win_next): the headset takes one program at a time,
   and Steam and the launcher keep the process they know. shortcut: a program that stays after this never starts the other; none of the four callers in 1.3.9 stays. */
static char *g_next[67], g_next_text[32768], g_self[4096];
W(CreateProcessA, 10)
{
    const char *l = a[1] ? STR(a[1]) : STR(a[0]); int n = 0; size_t o = 0;
    if (!strcasestr(l, "walk_window")) { fprintf(stderr, "[win] not started: %s\n", l); return win_error(2); }
    const ssize_t r = readlink("/proc/self/exe", g_self, sizeof g_self - 1); if (r < 0) return host_error();
    g_self[r] = 0;
    if (!getenv("X86_DIR")) { fprintf(stderr, "[win] X86_DIR is not set: can't start again\n"); return win_error(2); }
    g_next[n++] = g_self; g_next[n++] = getenv("X86_DIR"); g_next[n++] = win_dir;
    for (int first = 1; *l; first = 0) {
        while (*l == ' ' || *l == '\t') ++l;
        if (!*l) break;
        char *const s = g_next_text + o; int q = 0;
        for (; *l && (q || (*l != ' ' && *l != '\t')) && o < sizeof g_next_text - 2; ++l) { if (*l == '"') q = !q; else if (*l == '\\' && l[1] == '"') g_next_text[o++] = *++l; else g_next_text[o++] = *l; }
        g_next_text[o++] = 0;
        if (!first && n < 66) g_next[n++] = s;
    }
    g_next[n] = NULL;
    win_set_named("Local\\sm64ds_handoff_");
    S32(a[9], win_process(getpid())); S32(a[9] + 4, win_process(getpid())); S32(a[9] + 8, (u32)getpid()); S32(a[9] + 12, (u32)getpid());
    return 1;
}
void win_next(void)                                            /* the last thing before the end */
{
    extern char **environ;
    if (!g_next[0]) return;
    int n = 0, k = 0; while (environ[n]) ++n;
    char **const e = calloc((size_t)(n + g_envs + 1), sizeof *e); if (!e) return;     /* Linux' own names stay; the program's are as it has them now, also the ones it took away */
    #define ITS(s) (!strncmp(s, "SM64DS_", 7) || !strncmp(s, "PORT_", 5))
    for (int i = 0; i < n; ++i) if (!ITS(environ[i])) e[k++] = environ[i];
    for (int i = 0; i < g_envs; ++i) if (ITS(g_env[i])) e[k++] = g_env[i];
    #undef ITS
    syscall(SYS_close_range, 3, ~0u, 4u /* CLOEXEC */);
    execve(g_self, g_next, e);
    perror("[win] starting again");
}
