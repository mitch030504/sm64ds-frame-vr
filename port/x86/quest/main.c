/* port/x86/quest/main.c -- the app on a Quest. Two activities: Tango's launcher on a panel (panel.c, launcher/Screen.cs), and the game, in a process of its own (Game.java). Both are made
   on the headset out of Tango's files (fit.py, translate.py), never in the app's package. Outside, in Android/data/ID/files: kit/ = the game's folder as on a PC, taken over at the first start;
   app.log, translate.log, launcher.log, run.log; env.txt = NAME=VALUE lines for tests. Inside: kit, dev (the tools), launcher, game, run (between the processes: link.h, play.c). */
#define _GNU_SOURCE
#include <android/asset_manager.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define ID "io.github.mitch030504.sm64dsvr"
#define SAY(...) __android_log_print(ANDROID_LOG_INFO, "sm64ds", __VA_ARGS__)
static ANativeActivity *g_activity;
static char g_out[512], g_in[512];           /* the app's folder outside, which a PC can fill, and the one inside, from which code may be run */

/* a program may not be run from the outer folder */
static int bring(const char *from, const char *to)
{
    struct stat a, b;
    if (stat(from, &a)) return -1;
    if (!stat(to, &b) && a.st_size == b.st_size && a.st_mtime <= b.st_mtime) return 0;
    char part[600];
    snprintf(part, sizeof part, "%s.part", to);
    const int i = open(from, O_RDONLY), o = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0700);
    if (o >= 0) fchmod(o, 0755);                              /* past Android's umask: .NET looks at the owner itself, and in Lepton that is somebody else */
    off_t at = 0;
    while (i >= 0 && o >= 0 && at < a.st_size && sendfile(o, i, &at, (size_t)(a.st_size - at)) > 0) {}
    if (i >= 0) close(i);
    const int ok = o >= 0 && !close(o) && at == a.st_size;
    return ok ? rename(part, to) : -1;
}

/* the certificates this Android trusts, in one file as curl wants them */
static void trust(const char *to)
{
    static const char *const at[] = {"/apex/com.android.conscrypt/cacerts", "/system/etc/security/cacerts"};
    DIR *d = NULL;
    size_t k = 0;
    for (; k < 2 && !d; ++k) d = opendir(at[k]);
    FILE *o = d ? fopen(to, "w") : NULL;
    for (struct dirent *e; o && (e = readdir(d));) {
        char p[700], b[4096];
        snprintf(p, sizeof p, "%s/%s", at[k - 1], e->d_name);
        FILE *f = *e->d_name == '.' ? NULL : fopen(p, "r");
        for (size_t n; f && (n = fread(b, 1, sizeof b, f)) > 0;) fwrite(b, 1, n, o);
        if (f) { fputc('\n', o); fclose(f); }
    }
    if (o && !fclose(o)) setenv("CURL_CA_BUNDLE", to, 1);
    if (d) closedir(d);
}

/* a program, its output into LOG, until it ends; FEED: what it reads */
static int run(char *const *argv, const char *log, AAsset *feed)
{
    int in[2] = {-1, -1}, st = -1;
    if (feed && pipe(in)) return -1;
    const pid_t p = fork();
    if (!p) {
        const int o = open(log, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (feed) { dup2(in[0], 0); close(in[0]); close(in[1]); }
        dup2(o, 1); dup2(o, 2);
        execv(argv[0], argv);
        perror(argv[0]); _exit(127);
    }
    if (feed) {
        static char b[1 << 16];
        close(in[0]);
        for (int n; p > 0 && (n = AAsset_read(feed, b, sizeof b)) > 0;) if (write(in[1], b, (size_t)n) != n) break;
        close(in[1]);
    }
    return p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* the tools out of the package (assets/dev.tgz, dev.id says which): the translator, the compiler, .NET */
static char g_id[40];
static int unpack_dev(void)
{
    char dev[600], had[40] = "", p[700], log[600];
    snprintf(dev, sizeof dev, "%s/dev", g_in); snprintf(log, sizeof log, "%s/translate.log", g_out);
    snprintf(p, sizeof p, "%s/id", dev);
    AAsset *a = AAssetManager_open(g_activity->assetManager, "dev.id", AASSET_MODE_BUFFER);
    if (!a) { fprintf(stderr, "[app] this package has no tools\n"); return -1; }
    memset(g_id, 0, sizeof g_id); AAsset_read(a, g_id, sizeof g_id - 1); AAsset_close(a);
    FILE *f = fopen(p, "r");
    if (f) { if (!fgets(had, sizeof had, f)) *had = 0; fclose(f); }
    if (!strcmp(g_id, had)) return 0;
    run((char *[]){"/system/bin/rm", "-rf", dev, NULL}, log, NULL);
    mkdir(dev, 0700);
    a = AAssetManager_open(g_activity->assetManager, "dev.tgz", AASSET_MODE_STREAMING);
    const int bad = !a || run((char *[]){"/system/bin/tar", "-xzf", "-", "-C", dev, NULL}, log, a);
    if (a) AAsset_close(a);
    if (bad || !(f = fopen(p, "w"))) { fprintf(stderr, "[app] the tools do not unpack: see translate.log\n"); return -1; }
    fputs(g_id, f);
    return fclose(f);
}
/* one of our Python programs: translate.py makes the game, fetch.py fetches it, fit.py makes the launcher, for what stands in KIT; both know when there is nothing to do */
static int make(const char *program, const char *kit, const char *to)
{
    char dev[600], p[700], log[600], py[700], env[5][800];
    if (unpack_dev()) return -1;
    snprintf(dev, sizeof dev, "%s/dev", g_in); snprintf(log, sizeof log, "%s/translate.log", g_out);
    snprintf(py, sizeof py, "%s/usr/bin/python3", dev); snprintf(p, sizeof p, "%s/src/port/x86/quest/%s", dev, program);
    snprintf(env[0], 800, "LD_LIBRARY_PATH=%s/usr/lib:%s/ssl", dev, dev); snprintf(env[1], 800, "PYTHONHOME=%s/usr", dev); snprintf(env[2], 800, "LIBCAPSTONE_PATH=%s/usr/lib", dev); snprintf(env[3], 800, "PYTHONDONTWRITEBYTECODE=1");
    snprintf(env[4], 800, "SSL_CERT_FILE=%s/trusted.pem", g_in);
    char *argv[] = {"/system/bin/env", env[0], env[1], env[2], env[3], env[4], py, p, NULL, NULL, NULL, NULL, NULL};
    char **a = argv + 8;
    if (!strcmp(program, "fetch.py")) { *a++ = (char *)kit; *a = (char *)to; }
    else if (to) { *a++ = dev; *a++ = (char *)kit; *a++ = (char *)to; *a = g_id; }
    else *a = (char *)kit;
    return run(argv, log, NULL);
}

/* what both activities need of the surroundings */
static void common(void)
{
    char p[700];
    setenv("HOME", g_in, 1); setenv("TMPDIR", g_in, 1);
    setenv("SDL_AUDIODRIVER", "dummy", 1);                        /* the sound is sound.c's, not SDL's */
    snprintf(p, sizeof p, "%s/trusted.pem", g_in);
    trust(p);
    setenv("SM64_HOST_OPENXR", "libopenxr_loader.so", 1);
    snprintf(p, sizeof p, "%s/run", g_in);
    mkdir(p, 0700);
    setenv("SM64DS_SCREEN", p, 1);                                /* where the panel and the game tell each other what is ahead: xr.c */
    snprintf(p, sizeof p, "%s/env.txt", g_out);                   /* tests */
    char line[4096];
    FILE *f = fopen(p, "r");
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '=');
        if (v) { *v = 0; setenv(line, v + 1, 1); }
    }
    if (f) fclose(f);
}

/* the game, in this process, which ends with it */
static void start(const char *so, const char *game, const char *kit)
{
    void *l = dlopen(so, RTLD_NOW | RTLD_GLOBAL);
    int (*const run_game)(int, char **) = l ? (int (*)(int, char **))dlsym(l, "main") : NULL;
    void (*const android)(void *, void *) = l ? (void (*)(void *, void *))dlsym(l, "xr_android") : NULL;
    if (!run_game || !android) { fprintf(stderr, "[app] %s\n", dlerror()); SAY("no game: see run.log"); exit(1); }
    android(g_activity->vm, g_activity->clazz);
    char root[620];
    snprintf(root, sizeof root, "Z:%s", kit);
    char mod[620];
    snprintf(mod, sizeof mod, "%s/dev/bin/mod", g_in);
    setenv("X86_MOD_SH", mod, 1);
    setenv("X86_DIR", game, 1); setenv("SM64DS_ASSET_ROOT", root, 1);
    if (chdir(kit)) {}
    SAY("the game starts");
    exit(run_game(3, (char *[]){(char *)so, (char *)game, (char *)kit, NULL}));
}

/* tests (SM64DS_LEVEL in env.txt): a level at once, without the launcher */
static void straight(void)
{
    char p[700], q[700], game[600], kit[600];
    snprintf(kit, sizeof kit, "%s/kit", g_out);
    if (access(kit, R_OK)) snprintf(kit, sizeof kit, "%s/kit", g_in);
    snprintf(game, sizeof game, "%s/game", g_out);                /* a game made elsewhere */
    snprintf(p, sizeof p, "%s/game.so", game);
    snprintf(q, sizeof q, "%s/game.so", g_in);
    if (access(p, R_OK)) {
        snprintf(game, sizeof game, "%s/game", g_in);
        snprintf(q, sizeof q, "%s/game.so", game);
        if (make("translate.py", kit, game)) fprintf(stderr, "[app] the game was not translated: see translate.log\n");
    } else if (bring(p, q)) fprintf(stderr, "[app] %s: %s\n", p, strerror(errno));
    start(q, game, kit);
}

/* ---------------------------------------------------------------- the game's own activity (Game.java), in a process of its own: what play.c asked for */
static void *leave(void *x)                                       /* the launcher ended "the game" (play.c): so does this */
{
    struct pollfd p = {.fd = 1};
    (void)x;
    while (poll(&p, 1, 500) >= 0 && !(p.revents & (POLLERR | POLLHUP))) usleep(200000);
    _exit(0);
}
static void *game_run(void *x)
{
    (void)x;
    char p[700], q[700], game[600], kit[600];
    static char env[1 << 16];
    snprintf(p, sizeof p, "%s/run/play", g_in);
    const int f = open(p, O_RDONLY);
    const ssize_t n = f >= 0 ? read(f, env, sizeof env - 1) : -1;
    if (n < 0) { ANativeActivity_finish(g_activity); return NULL; }     /* nobody asked: Android brought it back by itself */
    close(f); unlink(p);
    for (char *e = env; e < env + n; e += strlen(e) + 1) if (strchr(e, '=')) putenv(e);
    common();
    snprintf(p, sizeof p, "%s/run/out", g_in);
    signal(SIGPIPE, SIG_IGN);
    const int o = open(p, O_WRONLY);
    if (o >= 0) { dup2(o, 1); dup2(o, 2); close(o); }
    setvbuf(stdout, NULL, _IOLBF, 0);
    pthread_t t;
    pthread_create(&t, NULL, leave, NULL);
    snprintf(kit, sizeof kit, "%s/kit", g_in); snprintf(game, sizeof game, "%s/game", g_in); snprintf(q, sizeof q, "%s/game.so", game);
    start(q, game, kit);
    return NULL;
}

/* ---------------------------------------------------------------- the launcher's activity */
static volatile int g_shown;                                       /* Android has this activity in front */
static struct { pthread_mutex_t lock; char say[600]; int percent, done; } g_work = {.lock = PTHREAD_MUTEX_INITIALIZER, .percent = -1};
static void tell(const char *say, int percent, int done)
{
    pthread_mutex_lock(&g_work.lock);
    if (say) snprintf(g_work.say, sizeof g_work.say, "%s", say);
    g_work.percent = percent; g_work.done = done;
    pthread_mutex_unlock(&g_work.lock);
}

static int have(const char *dir, const char *name) { char p[700]; snprintf(p, sizeof p, "%s/%s", dir, name); return !access(p, R_OK); }

/* everything the launcher needs, step by step; what is there already costs nothing */
static void *prepare(void *x)
{
    (void)x;
    char from[600], kit[600], part[620], p[700], q[700], log[600];
    snprintf(from, sizeof from, "%s/kit", g_out); snprintf(kit, sizeof kit, "%s/kit", g_in); snprintf(part, sizeof part, "%s.part", kit); snprintf(log, sizeof log, "%s/translate.log", g_out);
    unlink(log);
    if (!have(kit, "walk_window.exe") && have(from, "walk_window.exe")) {
        tell("Copying the game", -1, 0);
        run((char *[]){"/system/bin/rm", "-rf", part, NULL}, log, NULL);
        if (run((char *[]){"/system/bin/cp", "-r", from, part, NULL}, log, NULL) || rename(part, kit)) { tell("The game could not be copied. Is there room?", -1, -1); return NULL; }
    }
    tell("Unpacking", -1, 0);
    if (unpack_dev()) { tell("The app's tools could not be unpacked. Is there room?", -1, -1); return NULL; }
    tell(have(kit, "walk_window.exe") ? "Looking at the game" : "Fetching Tango's release from tangos.dev", have(kit, "walk_window.exe") ? -1 : 0, 0);
    for (int r; (r = make("fetch.py", kit, g_out));) {
        if (r != 3) { tell("Tango's release could not be fetched.\nIs there a connection? See translate.log\nTrying again soon.", -1, 0); sleep(20); }
        else tell("Your own copy of the game is missing: the cartridge dump\n(.nds, European). Connect the headset to a PC and put it into\nAndroid/data/io.github.mitch030504.sm64dsvr/files", -1, 0), sleep(3);
    }
    unlink(log);
    tell("Getting the launcher ready", -1, 0);
    snprintf(p, sizeof p, "%s/launcher", g_in);
    if (make("fit.py", kit, p)) { tell("Tango's launcher could not be fitted.\nSee translate.log", -1, -1); return NULL; }
    tell("Getting the game ready for the headset.\nOnce per version, some minutes.", 0, 0);
    snprintf(p, sizeof p, "%s/game", g_in);
    if (make("translate.py", kit, p)) { tell("The game could not be translated.\nSee translate.log", -1, -1); return NULL; }
    snprintf(p, sizeof p, "%s/dev/bin/play", g_in);
    snprintf(q, sizeof q, "%s/sm64ds-vr", kit); unlink(q); if (bring(p, q)) fprintf(stderr, "[app] %s: %s\n", q, strerror(errno));
    snprintf(q, sizeof q, "%s/bin", g_in); mkdir(q, 0700);
    snprintf(q, sizeof q, "%s/bin/xdg-open", g_in); unlink(q); if (bring(p, q)) fprintf(stderr, "[app] %s: %s\n", q, strerror(errno));
    make("../launcher/settings.py", kit, NULL);
    tell(NULL, -1, 1);
    return NULL;
}
/* how far the compiler is: the log's last line "at N of M" */
static int percent(void)
{
    char p[600], b[200] = "";
    int at, of, r = 0;
    snprintf(p, sizeof p, "%s/translate.log", g_out);
    const int f = open(p, O_RDONLY);
    if (f < 0) return 0;
    const off_t n = lseek(f, 0, SEEK_END);
    if (pread(f, b, sizeof b - 1, n > 199 ? n - 199 : 0) > 0) for (char *s = b; (s = strstr(s, "at ")); s += 3) if (sscanf(s, "at %d of %d", &at, &of) == 2 && of > 0) r = 100 * at / of;
    close(f);
    return r;
}

static pid_t launcher_start(void)
{
    char d[600], kit[600], dll[700], env[13][800];
    snprintf(kit, sizeof kit, "%s/kit", g_in); snprintf(d, sizeof d, "%s/dev", g_in); snprintf(dll, sizeof dll, "%s/launcher/SM64DSLauncher.Ava.dll", g_in);
    const char *path = getenv("PATH");
    snprintf(env[0], 800, "LD_LIBRARY_PATH=%s/ssl:%s/launcher", d, g_in); snprintf(env[1], 800, "HOME=%s/home", g_in);
    snprintf(env[2], 800, "SM64DS_KIT=%s", kit); snprintf(env[3], 800, "SM64DS_LOG=%s/run.log", g_out);
    snprintf(env[4], 800, "PATH=%s/bin:%s", g_in, path ? path : "/system/bin"); snprintf(env[5], 800, "DOTNET_STARTUP_HOOKS=%s/launcher/hook.dll", d);
    snprintf(env[6], 800, "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1"); snprintf(env[7], 800, "DOTNET_OPENSSL_VERSION_OVERRIDE=3"); snprintf(env[8], 800, "SSL_CERT_FILE=%s/trusted.pem", g_in);
    snprintf(env[9], 800, "%s/bin/dn", d); snprintf(env[10], 800, "%s/dotnet", d); snprintf(env[11], 800, "%s/launcher.log", g_out);
    snprintf(env[12], 800, "SM64DS_VR_ROOT=%s", g_out);            /* where F6 leaves its reports: StartupHook.cs */
    mkdir(env[1] + 5, 0700);
    char pc[900]; snprintf(pc, sizeof pc, "%s/from the PC", env[1] + 5);
    if (symlink(g_out, pc) && errno != EEXIST) SAY("%s: %s", pc, strerror(errno));      /* "Add a mod file": the folder a PC can reach */
    const pid_t p = fork();
    if (p) return p;
    sigset_t none; sigemptyset(&none); sigprocmask(SIG_SETMASK, &none, NULL);          /* Android blocks SIGUSR1 in an app: that is F6 (win_ui.c, report_key) */
    umask(077);                                                    /* the sign-in it keeps is for this app only: winlibs.c */
    const int o = open(env[11], O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(o, 1); dup2(o, 2);
    if (chdir(g_out)) _exit(126);                                  /* "Add a mod file" starts looking here */
    execv("/system/bin/env", (char *[]){"/system/bin/env", env[0], env[1], env[2], env[3], env[4], env[5], env[6], env[7], env[8], env[12], env[9], env[10], dll, NULL});
    _exit(127);
}

/* Java, for what there is no other way to: one of our activities, or an address in the browser */
static void intent(const char *class, const char *url)
{
    JNIEnv *e;
    JavaVM *vm = g_activity->vm;
    if ((*vm)->AttachCurrentThread(vm, &e, NULL)) return;           /* for good: the headset's runtime remembers this thread's JNIEnv */
    if ((*e)->PushLocalFrame(e, 32)) return;
    const jobject a = g_activity->clazz;
    const jclass ic = (*e)->FindClass(e, "android/content/Intent"), ac = (*e)->GetObjectClass(e, a);
    jobject i;
    if (!class) {
        const jclass uc = (*e)->FindClass(e, "android/net/Uri");
        const jobject u = (*e)->CallStaticObjectMethod(e, uc, (*e)->GetStaticMethodID(e, uc, "parse", "(Ljava/lang/String;)Landroid/net/Uri;"), (*e)->NewStringUTF(e, url));
        i = (*e)->NewObject(e, ic, (*e)->GetMethodID(e, ic, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V"), (*e)->NewStringUTF(e, "android.intent.action.VIEW"), u);
    } else {
        i = (*e)->NewObject(e, ic, (*e)->GetMethodID(e, ic, "<init>", "()V"));
        (*e)->CallObjectMethod(e, i, (*e)->GetMethodID(e, ic, "setClassName", "(Landroid/content/Context;Ljava/lang/String;)Landroid/content/Intent;"), a, (*e)->NewStringUTF(e, class));
        (*e)->CallObjectMethod(e, i, (*e)->GetMethodID(e, ic, "addFlags", "(I)Landroid/content/Intent;"), 0x00020000);     /* REORDER_TO_FRONT: the one that is there */
    }
    (*e)->CallVoidMethod(e, a, (*e)->GetMethodID(e, ac, "startActivity", "(Landroid/content/Intent;)V"), i);
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionDescribe(e); (*e)->ExceptionClear(e); fprintf(stderr, "[app] Android does not open %s\n", url ? url : class); }
    (*e)->PopLocalFrame(e, NULL);
}

static void intent_front(void) { g_shown = 1; }                    /* the game's activity never came: this one is still in front */

static struct { void *so; int (*open)(void *, void *, const char *), (*step)(const char *, int); void (*close)(void); } g_panel;
static int panel(int on)
{
    if (!on) { if (g_panel.so) { g_panel.close(); dlclose(g_panel.so); g_panel.so = NULL; } return 1; }
    if (!(g_panel.so = dlopen("libpanel.so", RTLD_NOW))) { fprintf(stderr, "[app] %s\n", dlerror()); return 0; }
    *(void **)&g_panel.open = dlsym(g_panel.so, "panel_open"); *(void **)&g_panel.step = dlsym(g_panel.so, "panel_step"); *(void **)&g_panel.close = dlsym(g_panel.so, "panel_close");
    return g_panel.open(g_activity->vm, g_activity->clazz, getenv("SM64DS_SCREEN"));
}

static long long changed(void)                                    /* the launcher brings its updates itself */
{
    char p[700];
    struct stat a = {0}, b = {0};
    snprintf(p, sizeof p, "%s/kit/SM64DSLauncher.exe", g_in); stat(p, &a);
    snprintf(p, sizeof p, "%s/kit/walk_window.exe", g_in); stat(p, &b);
    return (long long)a.st_mtime * 31 + a.st_size + (long long)b.st_mtime * 37 + b.st_size;
}

static int drawn(const char *link)                                 /* the launcher's first picture is there: Link.serial */
{
    uint32_t n[2] = {0, 0};
    const int f = open(link, O_RDONLY);
    if (f >= 0) { if (pread(f, n, sizeof n, 0) != sizeof n) n[1] = 0; close(f); }
    return n[1] != 0;
}

static void *launcher_run(void *x)
{
    (void)x;
    char p[700], out[700], url[2048], log[600];
    snprintf(log, sizeof log, "%s/app.log", g_out);
    const int l = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (l >= 0) { dup2(l, 1); dup2(l, 2); }
    setvbuf(stdout, NULL, _IOLBF, 0);
    common();
    if (getenv("SM64DS_LEVEL")) {
        snprintf(p, sizeof p, "%s/run.log", g_out);
        const int f = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (f >= 0) { dup2(f, 1); dup2(f, 2); }
        straight();
    }
    const char *dir = getenv("SM64DS_SCREEN");
    for (const char **n = (const char *[]){"play", "open", "out", "screen", "place", NULL}; *n; ++n) { snprintf(p, sizeof p, "%s/%s", dir, *n); unlink(p); }
    if (!panel(1)) { fprintf(stderr, "[app] no headset\n"); ANativeActivity_finish(g_activity); return NULL; }
    for (;;) {
        pthread_t t;
        tell("", -1, 0);
        pthread_create(&t, NULL, prepare, NULL); pthread_detach(t);
        char say[600];
        for (int done = 0, i = 0, far = 0; done != 1; ++i) {
            pthread_mutex_lock(&g_work.lock);
            snprintf(say, sizeof say, "%s", g_work.say); done = g_work.done;
            const int bar = g_work.percent >= 0;
            pthread_mutex_unlock(&g_work.lock);
            if (bar && i % 100 == 0) far = percent();
            if (g_panel.step(say, bar ? far : -1)) _exit(0);
        }
        const long long was = changed();
        const pid_t child = launcher_start();
        int st = 0, first = 1;
        SAY("the launcher starts");
        while (waitpid(child, &st, WNOHANG) == 0) {
            snprintf(p, sizeof p, "%s/screen", dir);
            if (g_panel.step(first && !drawn(p) ? "Tango's launcher starts" : (first = 0, NULL), -1)) { kill(child, SIGTERM); usleep(300000); _exit(0); }
            snprintf(p, sizeof p, "%s/open", dir);
            FILE *f = fopen(p, "r");
            if (f) { if (fgets(url, sizeof url, f)) intent(NULL, url); fclose(f); unlink(p); }
            snprintf(p, sizeof p, "%s/play", dir);
            if (access(p, F_OK)) continue;
            /* the game: it gets the headset, and this waits */
            panel(0);
            g_shown = 0;
            intent(ID ".Game", NULL);
            snprintf(out, sizeof out, "%s/out", dir);
            for (int i = 0; !access(out, F_OK); ++i) {
                usleep(100000);
                if (i == 200 && !access(p, F_OK)) { unlink(p); const int o = open(out, O_WRONLY | O_NONBLOCK); if (o >= 0) close(o); intent_front(); fprintf(stderr, "[app] the game did not start\n"); break; }
            }
            for (int i = 1; !g_shown; ++i) { usleep(50000); if (i % 60 == 0) intent("android.app.NativeActivity", NULL); }     /* Android did not come back by itself */
            if (!panel(1)) { kill(child, SIGTERM); _exit(1); }
        }
        fprintf(stderr, "[app] the launcher ended: %x\n", st);
        if (changed() != was) continue;                             /* an update: all of it again with the new version */
        while (st && !g_panel.step("Tango's launcher stopped by itself.\nStart the app again. launcher.log says more.", -1)) {}
        _exit(0);
    }
}

/* Android ends an app that leaves its input lying: the game has its own, from OpenXR */
static int drain(int fd, int events, void *q)
{
    (void)fd; (void)events;
    AInputEvent *e;
    while (AInputQueue_getEvent(q, &e) >= 0) if (!AInputQueue_preDispatchEvent(q, e)) AInputQueue_finishEvent(q, e, 0);
    return 1;
}
static void queue_on(ANativeActivity *a, AInputQueue *q) { (void)a; AInputQueue_attachLooper(q, ALooper_forThread(), ALOOPER_POLL_CALLBACK, drain, q); }
static void queue_off(ANativeActivity *a, AInputQueue *q) { (void)a; AInputQueue_detachLooper(q); }
static void gone(ANativeActivity *a) { (void)a; _exit(0); }          /* the game holds the process' state: a new start is a new process */

static void shown(ANativeActivity *a) { (void)a; g_shown = 1; }
static void begin(ANativeActivity *a, void *(*what)(void *))
{
    g_activity = a;
    snprintf(g_out, sizeof g_out, "%s", a->externalDataPath ? a->externalDataPath : a->internalDataPath);
    snprintf(g_in, sizeof g_in, "%s", a->internalDataPath);
    mkdir(g_in, 0700);
    a->callbacks->onInputQueueCreated = queue_on;
    a->callbacks->onInputQueueDestroyed = queue_off;
    a->callbacks->onResume = shown;
    a->callbacks->onDestroy = gone;
    pthread_t t;
    if (pthread_create(&t, NULL, what, NULL)) SAY("no thread");
}
__attribute__((visibility("default"))) void ANativeActivity_onCreate(ANativeActivity *a, void *state, size_t n) { (void)state; (void)n; begin(a, launcher_run); }
__attribute__((visibility("default"))) void game_onCreate(ANativeActivity *a, void *state, size_t n) { (void)state; (void)n; begin(a, game_run); }
