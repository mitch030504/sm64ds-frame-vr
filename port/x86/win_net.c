/* port/x86/win_net.c -- the network for win.c: ws2_32 as Linux' sockets, winhttp as libcurl, bcrypt's hashes as OpenSSL's.
   A socket's number is the file's plus SOCK. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <openssl/evp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>
#include "run.h"

/* ---------------------------------------------------------------- ws2_32 */
#define SOCK 0x20000u
#define FD(s) ((s) >= SOCK && (s) < SOCK + 65536u ? (int)((s) - SOCK) : -1)
static u32 failed(void)
{
    static const int map[][2] = {{EAGAIN, 10035}, {EINPROGRESS, 10035}, {EALREADY, 10037}, {EINTR, 10004}, {EBADF, 10038}, {ENOTSOCK, 10038}, {EACCES, 10013}, {EPERM, 10013}, {EFAULT, 10014}, {EINVAL, 10022},
        {EMFILE, 10024}, {EMSGSIZE, 10040}, {EADDRINUSE, 10048}, {EADDRNOTAVAIL, 10049}, {ENETDOWN, 10050}, {ENETUNREACH, 10051}, {ECONNABORTED, 10053}, {ECONNRESET, 10054}, {EPIPE, 10054},
        {ENOBUFS, 10055}, {EISCONN, 10056}, {ENOTCONN, 10057}, {ETIMEDOUT, 10060}, {ECONNREFUSED, 10061}, {EHOSTUNREACH, 10065}};
    u32 e = 10022;
    for (u32 k = 0; k < sizeof map / sizeof *map; ++k) if (map[k][0] == errno) { e = (u32)map[k][1]; break; }
    win_error(e);
    return ~0u;
}
static u32 answer(ssize_t r) { return r < 0 ? failed() : (u32)r; }
#define APART(r, call) do { win_leave(); r = (call); const int e_ = errno; win_enter(); errno = e_; } while (0)
/* only IPv4 has the same address on both; that is all the program knows */
static socklen_t address(struct sockaddr_storage *to, u32 at, u32 n) { memset(to, 0, sizeof *to); if (at) memcpy(to, AT(at), n < sizeof *to ? n : sizeof *to); return at ? (socklen_t)(n < sizeof *to ? n : sizeof *to) : 0; }
static void address_back(u32 at, u32 n, const struct sockaddr_storage *from, socklen_t len) { if (at && n) { memcpy(AT(at), from, L32(n) < len ? L32(n) : len); S32(n, len); } }

W(WSAStartup, 2) { memset(AT(a[1]), 0, 400); S16(a[1], a[0]); S16(a[1] + 2, 0x202); return 0; }
W(WSACleanup, 0) { return 0; }
W(WSAGetLastError, 0) { return L32(c->fs + 0x34); }
W(WSASetLastError, 1) { win_error(a[0]); return 0; }
W(socket, 3) { if (a[0] != 2) { win_error(10047); return ~0u; } const int f = socket(AF_INET, (int)a[1] | SOCK_CLOEXEC, (int)a[2]); return f < 0 ? failed() : SOCK + (u32)f; }
W(closesocket, 1) { return answer(close(FD(a[0]))); }
W(shutdown, 2) { return answer(shutdown(FD(a[0]), (int)a[1])); }
W(bind, 3) { struct sockaddr_storage s; const socklen_t n = address(&s, a[1], a[2]); return answer(bind(FD(a[0]), (void *)&s, n)); }
W(listen, 2) { return answer(listen(FD(a[0]), (int)(a[1] > 128 ? 128 : a[1]))); }
W(connect, 3) { struct sockaddr_storage s; const socklen_t n = address(&s, a[1], a[2]); int r; APART(r, connect(FD(a[0]), (void *)&s, n)); return answer(r); }
W(accept, 3) { struct sockaddr_storage s; socklen_t n = sizeof s; int r; APART(r, accept4(FD(a[0]), (void *)&s, &n, SOCK_CLOEXEC)); if (r < 0) return failed(); address_back(a[1], a[2], &s, n); return SOCK + (u32)r; }
W(send, 4) { ssize_t r; APART(r, send(FD(a[0]), AT(a[1]), a[2], MSG_NOSIGNAL)); return answer(r); }
W(sendto, 6) { struct sockaddr_storage s; const socklen_t n = address(&s, a[4], a[5]); ssize_t r; APART(r, sendto(FD(a[0]), AT(a[1]), a[2], MSG_NOSIGNAL, n ? (void *)&s : NULL, n)); return answer(r); }
static u32 receive(const u32 *a, u32 from, u32 n)
{
    struct sockaddr_storage s; struct iovec v = {AT(a[1]), a[2]}; struct msghdr m = {.msg_name = &s, .msg_namelen = sizeof s, .msg_iov = &v, .msg_iovlen = 1};
    ssize_t r; APART(r, recvmsg(FD(a[0]), &m, a[3] & 2 ? MSG_PEEK : 0));
    if (r < 0) return failed();
    address_back(from, n, &s, m.msg_namelen);
    if (m.msg_flags & MSG_TRUNC) { errno = EMSGSIZE; return failed(); }      /* a datagram larger than the room: Windows says so */
    return (u32)r;
}
W(recv, 4) { return receive(a, 0, 0); }
W(recvfrom, 6) { return receive(a, a[4], a[5]); }
W(getsockname, 3) { struct sockaddr_storage s; socklen_t n = sizeof s; if (getsockname(FD(a[0]), (void *)&s, &n)) return failed(); address_back(a[1], a[2], &s, n); return 0; }
W(getpeername, 3) { struct sockaddr_storage s; socklen_t n = sizeof s; if (getpeername(FD(a[0]), (void *)&s, &n)) return failed(); address_back(a[1], a[2], &s, n); return 0; }
W(ioctlsocket, 3)
{
    if (a[1] == 0x8004667Eu) { int on = L32(a[2]) != 0; return answer(ioctl(FD(a[0]), FIONBIO, &on)); }
    if (a[1] == 0x4004667Fu) { int n = 0; const int r = ioctl(FD(a[0]), FIONREAD, &n); S32(a[2], n); return answer(r); }
    errno = EINVAL; return failed();
}
W(WSAIoctl, 9) { if (a[6]) S32(a[6], 0); return 0; }       /* SIO_UDP_CONNRESET off: Linux never does that to an unconnected socket */
W(setsockopt, 5)
{
    int level = a[1] == 0xFFFFu ? SOL_SOCKET : (int)a[1], name = -1, v = a[4] >= 4 ? (i32)L32(a[3]) : L8(a[3]);
    if (a[1] == 0xFFFFu) switch (a[2]) {
        case 4: return 0;                     /* SO_REUSEADDR lets two programs share a port on Windows: not wanted here */
        case 0xFFFFFFFBu: return 0;           /* SO_EXCLUSIVEADDRUSE: as Linux does it anyway */
        case 8: name = SO_KEEPALIVE; break; case 0x20: name = SO_BROADCAST; break; case 0x1001: name = SO_SNDBUF; break; case 0x1002: name = SO_RCVBUF; break;
        case 0x80: { const struct linger l = {L16(a[3]), L16(a[3] + 2)}; return answer(setsockopt(FD(a[0]), SOL_SOCKET, SO_LINGER, &l, sizeof l)); }
        case 0x1005: case 0x1006: { const struct timeval t = {v / 1000, v % 1000 * 1000}; return answer(setsockopt(FD(a[0]), SOL_SOCKET, a[2] == 0x1005 ? SO_SNDTIMEO : SO_RCVTIMEO, &t, sizeof t)); }
    } else if (a[1] == IPPROTO_TCP && a[2] == 1) name = TCP_NODELAY;
    else if (!a[1] && a[2] == 3) name = IP_TOS;
    if (name < 0) { fprintf(stderr, "[win] setsockopt %x %x is not known\n", a[1], a[2]); errno = EINVAL; return failed(); }
    return answer(setsockopt(FD(a[0]), level, name, &v, sizeof v));
}
W(getsockopt, 5) { if (a[1] != 0xFFFFu || a[2] != 0x1007u) { errno = EINVAL; return failed(); } int v = 0; socklen_t n = sizeof v; if (getsockopt(FD(a[0]), SOL_SOCKET, SO_ERROR, &v, &n)) return failed(); if (v) { errno = v; failed(); v = (int)L32(c->fs + 0x34); } S32(a[3], v); S32(a[4], 4); return 0; }
W(select, 5)                                     /* (-, read, write, except, timeout); a set is a count and 64 sockets */
{
    struct pollfd p[192]; u32 n = 0;
    for (int s = 0; s < 3; ++s) if (a[1 + s]) for (u32 k = 0; k < L32(a[1 + s]) && k < 64; ++k) p[n++] = (struct pollfd){FD(L32(a[1 + s] + 4 + 4 * k)), (short)(s == 0 ? POLLIN : s == 1 ? POLLOUT : POLLPRI), 0};
    const int ms = a[4] ? (int)(L32(a[4]) * 1000 + (L32(a[4] + 4) + 999) / 1000) : -1;
    int r; if (ms) APART(r, poll(p, n, ms)); else r = poll(p, n, 0);
    if (r < 0) return failed();
    u32 at = 0, set = 0;
    for (int s = 0; s < 3; ++s) if (a[1 + s]) {
        const u32 f = a[1 + s], m = L32(f) < 64 ? L32(f) : 64; u32 out = 0;
        for (u32 k = 0; k < m; ++k, ++at) if (p[at].revents & (s == 0 ? POLLIN | POLLHUP | POLLERR : s == 1 ? POLLOUT : POLLPRI | POLLERR)) S32(f + 4 + 4 * out++, L32(f + 4 + 4 * k));
        S32(f, out); set += out;
    }
    return set;
}
W(inet_addr, 1) { return inet_addr(STR(a[0])); }
W(inet_ntoa, 1) { static u32 at; if (!at) at = heap_get(16); to_guest(at, 16, inet_ntoa((struct in_addr){a[0]})); return at; }
W(htons, 1) { return htons((u16)a[0]); }
W(ntohs, 1) { return ntohs((u16)a[0]); }
W(htonl, 1) { return htonl(a[0]); }
W(ntohl, 1) { return ntohl(a[0]); }
W(gethostname, 2) { to_guest(a[0], a[1], "sm64ds"); return 0; }
W(gethostbyname, 1)                              /* HOSTENT: name, aliases, type and length, addresses */
{
    static u32 at; if (!at) at = heap_get(512);
    struct addrinfo want = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *l = NULL; char name[256]; snprintf(name, sizeof name, "%s", STR(a[0]));
    int r; APART(r, getaddrinfo(name, NULL, &want, &l));
    if (r || !l) { win_error(r == EAI_AGAIN ? 11002 : 11001); return 0; }
    u32 n = 0;
    for (struct addrinfo *i = l; i && n < 16; i = i->ai_next, ++n) { memcpy(AT(at + 384 + 4 * n), &((struct sockaddr_in *)i->ai_addr)->sin_addr, 4); S32(at + 304 + 4 * n, at + 384 + 4 * n); }
    freeaddrinfo(l);
    S32(at + 304 + 4 * n, 0); S32(at + 300, 0); to_guest(at + 32, 256, name);
    S32(at, at + 32); S32(at + 4, at + 300); S16(at + 8, 2); S16(at + 10, 4); S32(at + 12, at + 304);
    return at;
}

/* ---------------------------------------------------------------- winhttp, as the program uses it: one request at a time to a handle, waited for */
enum { Z_SESSION = 1, Z_CONNECT, Z_REQUEST };
typedef struct { int kind, secure, status, ms_connect, ms_all; u32 of, port; char *text, *verb; u8 *body, *head; size_t n, at, hn; } Web;
static Web g_web[256];
#define WEB(h) ((h) >= 0x60000u && (h) < 0x60000u + 256 && g_web[(h) - 0x60000u].kind ? &g_web[(h) - 0x60000u] : NULL)
static u32 web_new(int kind, u32 of)
{
    for (u32 k = 1; k < 256; ++k) if (!g_web[k].kind) {
        const Web *o = WEB(of); g_web[k] = (Web){.kind = kind, .of = of, .ms_connect = o ? o->ms_connect : 60000, .ms_all = o ? o->ms_all : 0};
        return 0x60000u + k;
    }
    return win_error(8);
}
static char *text(u32 at, u32 n) { char *o = malloc(4u * 2048); u32 k = 0; for (u32 i = 0; at && i < n && k < 8180; ++i) { u32 v = L16(at + 2 * i); if (!v) break; if (v < 128) o[k++] = (char)v; else if (v < 0x800) { o[k++] = (char)(0xC0 | v >> 6); o[k++] = (char)(0x80 | (v & 63)); } else { o[k++] = (char)(0xE0 | v >> 12); o[k++] = (char)(0x80 | (v >> 6 & 63)); o[k++] = (char)(0x80 | (v & 63)); } } o[k] = 0; return o; }
static size_t take(void *p, size_t s, size_t n, void *x) { Web *w = x; n *= s; if (w->n + n > 1u << 30) return 0; u8 *b = realloc(w->body, w->n + n + 1); if (!b) return 0; memcpy(b + w->n, p, n); w->body = b; w->n += n; return n; }
static size_t take_head(void *p, size_t s, size_t n, void *x) { Web *w = x; n *= s; if (n > 5 && !memcmp(p, "HTTP/", 5)) w->hn = 0; u8 *b = realloc(w->head, w->hn + n + 1); if (!b) return 0; memcpy(b + w->hn, p, n); w->head = b; w->hn += n; b[w->hn] = 0; return n; }

W(WinHttpOpen, 5) { static int up; if (!up++) curl_global_init(CURL_GLOBAL_DEFAULT); const u32 h = web_new(Z_SESSION, 0); if (h) WEB(h)->text = text(a[0], ~0u); return h; }
W(WinHttpConnect, 4) { if (!WEB(a[0])) return win_error(6); const u32 h = web_new(Z_CONNECT, a[0]); if (h) { WEB(h)->text = text(a[1], ~0u); WEB(h)->port = a[2] & 0xFFFF; } return h; }
W(WinHttpOpenRequest, 7) { if (!WEB(a[0])) return win_error(6); const u32 h = web_new(Z_REQUEST, a[0]); if (h) { Web *w = WEB(h); w->verb = text(a[1], ~0u); w->text = text(a[2], ~0u); w->secure = (a[6] & 0x800000u) != 0; } return h; }
W(WinHttpSetTimeouts, 5) { Web *w = WEB(a[0]); if (!w) return win_error(6); w->ms_connect = (i32)a[2]; w->ms_all = (i32)a[4]; return 1; }
W(WinHttpSetOption, 4) { return 1; }
W(WinHttpAddRequestHeaders, 4) { return win_error(87); }
W(WinHttpCloseHandle, 1) { Web *w = WEB(a[0]); if (!w) return win_error(6); free(w->text); free(w->verb); free(w->body); free(w->head); w->kind = 0; return 1; }
W(WinHttpSendRequest, 7)                         /* (request, headers, their length, body, its length, all, -) */
{
    Web *w = WEB(a[0]), *to = w ? WEB(w->of) : NULL, *s = to ? WEB(to->of) : NULL; if (!s || w->kind != Z_REQUEST) return win_error(6);
    CURL *u = curl_easy_init(); if (!u) return win_error(8);
    char url[12000]; snprintf(url, sizeof url, "http%s://%s:%u%s", w->secure ? "s" : "", to->text, to->port ? to->port : w->secure ? 443 : 80, *w->text ? w->text : "/");
    const char *here = getenv("X86_NET_TO"); if (here) snprintf(url, sizeof url, "http://%s%s", here, *w->text ? w->text : "/");      /* tests: every request goes to a private server, HOST:PORT */
    struct curl_slist *l = curl_slist_append(NULL, "Expect:");
    char *h = a[1] ? text(a[1], a[2] == ~0u ? ~0u : a[2]) : NULL, *q = NULL;
    for (char *t = h ? strtok_r(h, "\r\n", &q) : NULL; t; t = strtok_r(NULL, "\r\n", &q)) l = curl_slist_append(l, t);
    void *body = NULL; if (a[4]) { body = malloc(a[4]); memcpy(body, AT(a[3]), a[4]); }
    const char *ca = getenv("CURL_CA_BUNDLE"); if (ca) curl_easy_setopt(u, CURLOPT_CAINFO, ca);      /* Android: port/x86/quest/main.c; the library itself does not look there */
    curl_easy_setopt(u, CURLOPT_URL, url); curl_easy_setopt(u, CURLOPT_USERAGENT, s->text); curl_easy_setopt(u, CURLOPT_NOSIGNAL, 1L);
    if (strcmp(w->verb, "GET") && *w->verb) {
        if (!strcmp(w->verb, "HEAD")) curl_easy_setopt(u, CURLOPT_NOBODY, 1L);
        else { curl_easy_setopt(u, CURLOPT_POST, 1L); curl_easy_setopt(u, CURLOPT_POSTFIELDS, body ? body : ""); curl_easy_setopt(u, CURLOPT_POSTFIELDSIZE, (long)a[4]); if (strcmp(w->verb, "POST")) curl_easy_setopt(u, CURLOPT_CUSTOMREQUEST, w->verb); }
    }
    curl_easy_setopt(u, CURLOPT_HTTPHEADER, l); curl_easy_setopt(u, CURLOPT_FOLLOWLOCATION, 1L); curl_easy_setopt(u, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(u, CURLOPT_REDIR_PROTOCOLS_STR, w->secure ? "https" : "http,https");
    if (w->ms_connect > 0) curl_easy_setopt(u, CURLOPT_CONNECTTIMEOUT_MS, (long)w->ms_connect);
    if (w->ms_all > 0) { curl_easy_setopt(u, CURLOPT_LOW_SPEED_LIMIT, 1L); curl_easy_setopt(u, CURLOPT_LOW_SPEED_TIME, (long)(w->ms_all + 999) / 1000); }      /* Windows' limit is for each piece, not for all of it */
    curl_easy_setopt(u, CURLOPT_WRITEFUNCTION, take); curl_easy_setopt(u, CURLOPT_WRITEDATA, w); curl_easy_setopt(u, CURLOPT_HEADERFUNCTION, take_head); curl_easy_setopt(u, CURLOPT_HEADERDATA, w);
    free(w->body); w->body = NULL; w->n = w->at = 0;
    win_leave(); const CURLcode r = curl_easy_perform(u); win_enter();
    long st = 0; curl_easy_getinfo(u, CURLINFO_RESPONSE_CODE, &st); w->status = (int)st;
    curl_easy_cleanup(u); curl_slist_free_all(l); free(h); free(body);
    if (r == CURLE_OK) return 1;
    fprintf(stderr, "[win] %s %.*s: %s\n", w->verb, (int)strcspn(url, "?"), url, curl_easy_strerror(r));      /* without what follows the ?: that can be private */
    return win_error(r == CURLE_OPERATION_TIMEDOUT ? 12002 : r == CURLE_COULDNT_RESOLVE_HOST ? 12007 : r == CURLE_PEER_FAILED_VERIFICATION ? 12175 : r == CURLE_COULDNT_CONNECT ? 12029 : 12030);
}
W(WinHttpReceiveResponse, 2) { const Web *w = WEB(a[0]); return w && w->status ? 1 : win_error(12019); }
W(WinHttpQueryDataAvailable, 2) { const Web *w = WEB(a[0]); if (!w) return win_error(6); S32(a[1], w->n - w->at); return 1; }
W(WinHttpReadData, 4) { Web *w = WEB(a[0]); if (!w) return win_error(6); const size_t n = w->n - w->at < a[2] ? w->n - w->at : a[2]; memcpy(AT(a[1]), w->body + w->at, n); w->at += n; if (a[3]) S32(a[3], n); return 1; }
W(WinHttpQueryHeaders, 6)                        /* (request, what, name, room, its length, -) */
{
    const Web *w = WEB(a[0]); if (!w) return win_error(6);
    const u32 what = a[1] & 0xFFFF; char v[1024] = "", *name = what == 65535 ? text(a[2], ~0u) : strdup(what == 5 ? "Content-Length" : what == 1 ? "Content-Type" : what == 11 ? "Last-Modified" : what == 54 ? "ETag" : what == 33 ? "Location" : "");
    int found = 0;
    if (what == 19) { found = 1; snprintf(v, sizeof v, "%d", w->status); }
    else if (*name && w->head) for (const char *p = (const char *)w->head, *e; (e = strchr(p, '\n')); p = e + 1) { const size_t l = strlen(name); if (!strncasecmp(p, name, l) && p[l] == ':') { p += l + 1; while (*p == ' ') ++p; size_t n = (size_t)(e - p); while (n && (p[n - 1] == '\r' || p[n - 1] == ' ')) --n; if (n > sizeof v - 1) n = sizeof v - 1; memcpy(v, p, n); v[n] = 0; found = 1; break; } }
    free(name);
    if (!found) return win_error(12150);
    if (a[1] & 0x20000000u) { S32(a[3], strtoul(v, NULL, 10)); if (a[4]) S32(a[4], 4); return 1; }
    const u32 n = (u32)strlen(v), had = L32(a[4]); S32(a[4], 2 * n + (had < 2 * n + 2 ? 2 : 0));
    if (had < 2 * n + 2 || !a[3]) return win_error(122);
    for (u32 k = 0; k <= n; ++k) S16(a[3] + 2 * k, (u8)v[k]);
    return 1;
}
W(WinHttpCrackUrl, 4)                            /* (url, length, -, URL_COMPONENTS): the parts point into the url, or are copied where there is room for them */
{
    const u32 u = a[0], o = a[3]; u32 n = 0, k = 0; const u32 end = a[1] ? a[1] : ~0u;
#define CH(i) L16(u + 2 * (i))
    while (n < end && CH(n)) ++n;
    while (k < n && CH(k) != ':') ++k;
    if (k + 2 >= n || CH(k + 1) != '/' || CH(k + 2) != '/') return win_error(12006);
    const int tls = k == 5; if ((k != 4 && k != 5) || (CH(0) | 32) != 'h' || (tls && (CH(4) | 32) != 's')) return win_error(12006);
    const u32 host = k + 3; u32 he = host; while (he < n && CH(he) != ':' && CH(he) != '/' && CH(he) != '?' && CH(he) != '#') ++he;
    u32 port = tls ? 443 : 80, p = he; if (p < n && CH(p) == ':') { port = 0; for (++p; p < n && CH(p) >= '0' && CH(p) <= '9'; ++p) port = port * 10 + CH(p) - '0'; }
    if (he == host || port > 65535) return win_error(12005);
    u32 x = p; while (x < n && CH(x) != '?' && CH(x) != '#') ++x;
    const struct { u32 at, from, to; } part[] = {{4, 0, k}, {16, host, he}, {28, he, he}, {36, he, he}, {44, p, L32(o + 52) || L32(o + 56) ? x : n}, {52, x, n}};
    S32(o + 12, tls ? 2 : 1); S16(o + 24, port);
    for (u32 i = 0; i < 6; ++i) {
        const u32 at = L32(o + part[i].at), room = L32(o + part[i].at + 4), l = part[i].to - part[i].from;
        if (at) { if (room <= l) { S32(o + part[i].at + 4, l + 1); return win_error(122); } memcpy(AT(at), AT(u + 2 * part[i].from), 2 * l); S16(at + 2 * l, 0); S32(o + part[i].at + 4, l); }
        else if (room) { S32(o + part[i].at, u + 2 * part[i].from); S32(o + part[i].at + 4, l); }
    }
    return 1;
}

/* ---------------------------------------------------------------- bcrypt: SHA-2 and its HMAC */
#define BAD 0xC0000008u
typedef struct { int kind, mac; const EVP_MD *md; EVP_MD_CTX *in; u8 key[144]; } Hash;
static Hash g_hash[64];
#define HASH(h) ((h) >= 0x61000u && (h) < 0x61000u + 64 && g_hash[(h) - 0x61000u].kind ? &g_hash[(h) - 0x61000u] : NULL)
static u32 hash_new(void) { for (u32 k = 1; k < 64; ++k) if (!g_hash[k].kind) { memset(&g_hash[k], 0, sizeof g_hash[k]); return k; } return 0; }
static void hash_key(Hash *h, u32 key, u32 n)
{
    const u32 b = (u32)EVP_MD_get_block_size(h->md); unsigned l = 0;
    memset(h->key, 0, sizeof h->key);
    if (n > b) EVP_Digest(AT(key), n, h->key, &l, h->md, NULL); else memcpy(h->key, AT(key), n);
    u8 p[144]; for (u32 k = 0; k < b; ++k) p[k] = h->key[k] ^ 0x36;
    EVP_DigestUpdate(h->in, p, b);
}
static void hash_end(Hash *h, u8 *out, unsigned *n)
{
    EVP_DigestFinal_ex(h->in, out, n);
    if (!h->mac) return;
    const u32 b = (u32)EVP_MD_get_block_size(h->md); u8 p[144 + 64]; for (u32 k = 0; k < b; ++k) p[k] = h->key[k] ^ 0x5C;
    memcpy(p + b, out, *n); EVP_Digest(p, b + *n, out, n, h->md, NULL);
}
static int hash_open(Hash *h, const Hash *al, u32 key, u32 n) { *h = (Hash){.kind = 2, .mac = al->mac, .md = al->md, .in = EVP_MD_CTX_new()}; EVP_DigestInit_ex(h->in, h->md, NULL); if (h->mac) hash_key(h, key, n); return 1; }
W(BCryptOpenAlgorithmProvider, 4)
{
    char *n = text(a[1], ~0u); const EVP_MD *md = EVP_get_digestbyname(n); const u32 k = md ? hash_new() : 0;
    if (!md && strcmp(n, "RNG")) fprintf(stderr, "[win] BCrypt: %s is not known\n", n);
    free(n); if (!k) return 0xC0000225u;
    g_hash[k].kind = 1; g_hash[k].md = md; g_hash[k].mac = (a[3] & 8) != 0; S32(a[0], 0x61000u + k); return 0;
}
W(BCryptCloseAlgorithmProvider, 2) { Hash *h = HASH(a[0]); if (!h) return BAD; h->kind = 0; return 0; }
W(BCryptCreateHash, 7) { const Hash *al = HASH(a[0]); const u32 k = al ? hash_new() : 0; if (!k) return BAD; hash_open(&g_hash[k], al, a[4], a[5]); S32(a[1], 0x61000u + k); return 0; }
W(BCryptHashData, 4) { Hash *h = HASH(a[0]); if (!h || h->kind != 2) return BAD; EVP_DigestUpdate(h->in, AT(a[1]), a[2]); return 0; }
W(BCryptFinishHash, 4) { Hash *h = HASH(a[0]); if (!h || h->kind != 2) return BAD; u8 o[64]; unsigned n = 0; hash_end(h, o, &n); if (a[2] != n) return 0xC000000Du; memcpy(AT(a[1]), o, n); return 0; }
W(BCryptDestroyHash, 1) { Hash *h = HASH(a[0]); if (!h || h->kind != 2) return BAD; EVP_MD_CTX_free(h->in); memset(h, 0, sizeof *h); return 0; }
W(BCryptHash, 7) { const Hash *al = HASH(a[0]); if (!al) return BAD; Hash h; u8 o[64]; unsigned n = 0; hash_open(&h, al, a[1], a[2]); EVP_DigestUpdate(h.in, AT(a[3]), a[4]); hash_end(&h, o, &n); EVP_MD_CTX_free(h.in); if (a[6] != n) return 0xC000000Du; memcpy(AT(a[5]), o, n); return 0; }
W(BCryptGenRandom, 4) { for (u32 k = 0; k < a[2]; k += 256) if (getrandom(AT(a[1] + k), a[2] - k < 256 ? a[2] - k : 256, 0) < 0) return 0xC0000001u; return 0; }
W(SystemFunction036, 2) { const u32 b[4] = {0, a[0], a[1], 0}; return !w_BCryptGenRandom(c, b); }       /* RtlGenRandom, for rand_s: without it the C library stops the game */

#ifdef NET_TEST
/* cc -DNET_TEST: known answers, a round trip over UDP and the parts of an address (build-lib.sh: net_test) */
#include <assert.h>
u32 net_test(Cpu *c)
{
    const u32 at = heap_get(4096), k = at + 1024; u32 a[9] = {0};
#define DO(f, ...) (memcpy(a, (u32[9]){__VA_ARGS__}, sizeof a), w_##f(c, a))
    for (u32 i = 0; i < 7; ++i) S16(k + 2 * i, (u8)"SHA256"[i]);
    assert(!DO(BCryptOpenAlgorithmProvider, at, k, 0, 8)); to_guest(k + 64, 16, "key"); to_guest(k + 80, 64, "The quick brown fox jumps over the lazy dog");
    const u32 al = L32(at); assert(!DO(BCryptHash, al, k + 64, 3, k + 80, 43, at + 64, 32));
    assert(!memcmp(AT(at + 64), "\xf7\xbc\x83\xf4\x30\x53\x84\x24\xb1\x32\x98\xe6\xaa\x6f\xb1\x43\xef\x4d\x59\xa1\x49\x46\x17\x59\x97\x47\x9d\xbc\x2d\x1a\x3c\xd8", 32));
    const char *u = "https://a.example:8443/port/x?q=1"; for (u32 i = 0; i <= strlen(u); ++i) S16(k + 2 * i, (u8)u[i]);
    memset(AT(at), 0, 60); S32(at, 60); S32(at + 20, 1); S32(at + 48, 1); assert(DO(WinHttpCrackUrl, k, 0, 0, at) == 1);
    assert(L32(at + 16) == k + 16 && L32(at + 20) == 9 && L16(at + 24) == 8443 && L32(at + 12) == 2 && L32(at + 48) == 11);
    const u32 s = DO(socket, 2, 2, 17); memset(AT(at), 0, 16); S16(at, 2); S32(at + 4, 0x0100007Fu); assert(!DO(bind, s, at, 16)); S32(at + 32, 16); assert(!DO(getsockname, s, at, at + 32)); assert(L16(at + 2));
    S32(at + 36, 1); assert(!DO(ioctlsocket, s, 0x8004667Eu, at + 36)); assert(DO(recvfrom, s, k, 10, 0, 0, 0) == ~0u && L32(c->fs + 0x34) == 10035);
    assert(DO(sendto, s, k, 20, 0, at, 16) == 20); S32(at + 200, 1); S32(at + 204, s); S32(at + 600, 1); S32(at + 604, 0); assert(DO(select, 0, at + 200, 0, 0, at + 600) == 1);
    S32(at + 32, 16); assert(DO(recvfrom, s, k + 512, 10, 0, at + 64, at + 32) == ~0u && L32(c->fs + 0x34) == 10040); assert(!DO(closesocket, s));
    fprintf(stderr, "[win] net test: all right\n");
    return 0;
}
#endif
