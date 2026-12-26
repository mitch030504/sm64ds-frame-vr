/* dn.c -- what the program `dotnet` is elsewhere, which .NET's package for Android lacks: dn DOTNET_ROOT PROGRAM.dll [ARGS] */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glob.h>
struct init { size_t size; const char *host_path, *dotnet_root; };
int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    char p[1000]; glob_t g;
    snprintf(p, sizeof p, "%s/host/fxr/*/libhostfxr.so", argv[1]);
    if (glob(p, 0, NULL, &g)) { fprintf(stderr, "no %s\n", p); return 1; }
    void *so = dlopen(g.gl_pathv[g.gl_pathc - 1], RTLD_NOW);
    if (!so) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    int (*init)(int, const char **, const struct init *, void **) = (int (*)(int, const char **, const struct init *, void **))dlsym(so, "hostfxr_initialize_for_dotnet_command_line");
    int (*run)(void *) = (int (*)(void *))dlsym(so, "hostfxr_run_app");
    void *h = NULL; const struct init in = {sizeof in, argv[0], argv[1]};
    const int r = init && run ? init(argc - 2, (const char **)argv + 2, &in, &h) : -1;
    if (r < 0 || !h) { fprintf(stderr, "hostfxr: %x\n", r); return 1; }
    return run(h);
}
