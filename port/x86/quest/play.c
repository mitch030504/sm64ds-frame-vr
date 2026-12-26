/* port/x86/quest/play.c -- the programs Tango's launcher starts on a Quest. As sm64ds-vr, "the game": it asks the app (main.c) for the game's own activity, passes on what
   the game says, and ends when the game does; when the launcher ends this, the game ends too. As xdg-open: the app opens the address in the headset's browser. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
extern char **environ;

/* a file that is there whole or not at all */
static FILE *ask(const char *dir, const char *name, char part[700]) { snprintf(part, 700, "%s/%s.part", dir, name); return fopen(part, "w"); }
static int asked(FILE *f, const char *part) { char to[700]; snprintf(to, sizeof to, "%.*s", (int)strlen(part) - 5, part); return fclose(f) || rename(part, to); }

int main(int argc, char **argv)
{
    const char *dir = getenv("SM64DS_SCREEN"), *me = strrchr(argv[0], '/');
    char p[700], part[700], b[1 << 14];
    if (!dir) { fprintf(stderr, "%s: only from the app\n", argv[0]); return 2; }
    if (!strcmp(me ? me + 1 : argv[0], "xdg-open")) {
        if (argc < 2 || (strncmp(argv[1], "https://", 8) && strncmp(argv[1], "http://", 7))) return 2;
        FILE *f = ask(dir, "open", part);
        return !f || fputs(argv[1], f) < 0 || asked(f, part);
    }
    snprintf(p, sizeof p, "%s/out", dir); unlink(p);
    if (mkfifo(p, 0600)) { perror(p); return 1; }
    FILE *f = ask(dir, "play", part);
    if (!f) { perror(part); return 1; }
    for (char **e = environ; *e; ++e) if (!strncmp(*e, "SM64", 4) || !strncmp(*e, "X86_", 4)) { fputs(*e, f); fputc(0, f); }
    if (asked(f, part)) { perror(part); return 1; }
    const int in = open(p, O_RDONLY);                       /* waits for the game */
    const char *l = getenv("SM64DS_LOG");
    const int log = l ? open(l, O_WRONLY | O_CREAT | O_TRUNC, 0600) : -1;
    for (ssize_t n; (n = read(in, b, sizeof b)) > 0 || (n < 0 && errno == EINTR);) {
        if (n > 0 && log >= 0 && write(log, b, (size_t)n) < 0) {}
        if (n > 0 && write(1, b, (size_t)n) < 0) {}
    }
    unlink(p);
    return 0;
}
