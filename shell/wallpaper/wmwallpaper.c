/* wmwallpaper - Wallpaper Engine wallpapers on Window Maker.
 *
 *   wmwallpaper [pick]          themed picker window (thumbnails, type to search)
 *   wmwallpaper list            every wallpaper found: id, type, title
 *   wmwallpaper set ID|TITLE|PATH
 *   wmwallpaper random | restore | stop | current | dirs
 *
 * Wallpapers are read straight from Steam's folders (see core/wallpaper/wmworkshop.h); Steam and Wallpaper
 * Engine do not need to run. Setting one does three things:
 *   1. a still image (the wallpaper's preview, or a frame of a video) becomes Window Maker's WorkspaceBack,
 *      so there is always a picture, also without the renderer and before it has started;
 *   2. scene, video and web wallpapers are animated by linux-wallpaperengine, the same wallpaper on every monitor
 *      (--screen-root for each output xrandr reports), detached so it outlives this program;
 *   3. with wallpaper_palette = on, wmpalette restyles Window Maker from the new picture.
 * The choice is kept in wallpaper_current; `wmwallpaper restore` (run by wm-autostart) brings it back at login. */
#include "../../core/configuration/wmconfig.h"
#include "../../core/theme/wmthemex.h"
#include "../../core/wallpaper/wmworkshop.h"
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int verbose, gui, started;   /* started: the last apply launched the renderer */
static WEList L;
static char status_msg[512];
static long long status_until;

static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }

/* a message for the user: stderr on the command line, the status line in the picker */
static void say(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    if (gui) { vsnprintf(status_msg, sizeof status_msg, fmt, ap); status_until = now_ms() + 6000; }
    else { fputs("wmwallpaper: ", stderr); vfprintf(stderr, fmt, ap); fputc('\n', stderr); }
    va_end(ap);
}

static void cfg(const char *key, const char *def, char *out, size_t n) { snprintf(out, n, "%s", wmconfig_get(key, def)); }
static int cfg_int(const char *key, int def, int lo, int hi) {
    char b[32]; cfg(key, "", b, sizeof b); char *e; long v = strtol(b, &e, 10);
    if (!*b || *e) return def;
    return v < lo ? lo : v > hi ? hi : (int)v;
}
static int cfg_on(const char *key) { char b[16]; cfg(key, "off", b, sizeof b); return !strcmp(b, "on"); }

/* ---------------------------------------------------------------- processes */
static int in_path(const char *prog) {
    if (!*prog) return 0;
    if (strchr(prog, '/')) return access(prog, X_OK) == 0;
    const char *p = getenv("PATH"); if (!p) p = "/usr/bin:/bin";
    char buf[4096];
    while (*p) {
        const char *c = strchr(p, ':'); size_t l = c ? (size_t)(c - p) : strlen(p);
        if (l && l < 2048) { snprintf(buf, sizeof buf, "%.*s/%s", (int)l, p, prog); if (!access(buf, X_OK)) return 1; }
        p += l; if (*p) p++;
    }
    return 0;
}
/* Run argv, collect stdout into out (may be NULL), stdin and stderr on /dev/null. Killed after timeout_ms.
 * Returns the exit status, 127 when the program is missing, -1 on other failures. */
static int run(char *const argv[], char *out, size_t n, int timeout_ms) {
    if (verbose) { fputs("wmwallpaper: run", stderr); for (int i = 0; argv[i]; i++) fprintf(stderr, " %s", argv[i]); fputc('\n', stderr); }
    if (out && n) out[0] = 0;
    if (!in_path(argv[0])) return 127;
    int pfd[2]; if (pipe(pfd)) return -1;
    pid_t p = fork();
    if (p < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (p == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); if (!verbose) dup2(nul, 2); }
        dup2(pfd[1], 1); close(pfd[0]); close(pfd[1]);
        execvp(argv[0], argv); _exit(127);
    }
    close(pfd[1]);
    size_t len = 0; long long end = now_ms() + timeout_ms; int killed = 0;
    for (;;) {
        long long left = end - now_ms();
        if (left <= 0) { kill(p, SIGKILL); killed = 1; break; }
        struct pollfd q = { pfd[0], POLLIN, 0 };
        int r = poll(&q, 1, (int)left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { kill(p, SIGKILL); killed = 1; break; }
        char buf[512]; ssize_t got = read(pfd[0], buf, sizeof buf);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        if (out && len + 1 < n) { size_t c = (size_t)got < n - 1 - len ? (size_t)got : n - 1 - len; memcpy(out + len, buf, c); len += c; }
    }
    close(pfd[0]);
    if (out && n) out[len] = 0;
    int st; while (waitpid(p, &st, 0) < 0) if (errno != EINTR) return -1;
    if (killed) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
#define RUN(out, n, ms, ...) run((char *const[]){ __VA_ARGS__, NULL }, (out), (n), (ms))
/* run in the foreground with our own stdin/stdout/stderr (so a program can ask on the terminal) */
static int run_fg(char *const argv[], int no_stdin) {
    if (!in_path(argv[0])) return 127;
    pid_t p = fork();
    if (p < 0) return -1;
    if (p == 0) { if (no_stdin) { int nul = open("/dev/null", O_RDONLY); if (nul >= 0) dup2(nul, 0); } execvp(argv[0], argv); _exit(127); }
    int st; while (waitpid(p, &st, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* ---------------------------------------------------------------- places */
static int mkdir_p(const char *path) {
    char b[PATH_MAX]; snprintf(b, sizeof b, "%s", path);
    for (char *p = b + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(b, 0755); *p = '/'; }
    return mkdir(b, 0755) && errno != EEXIST ? -1 : 0;
}
static void cache_dir(char *out, size_t n) {          /* $XDG_CACHE_HOME/wm-desktop */
    const char *x = getenv("XDG_CACHE_HOME"), *h = getenv("HOME");
    if (x && *x == '/') snprintf(out, n, "%s/wm-desktop", x); else snprintf(out, n, "%s/.cache/wm-desktop", h ? h : "/tmp");
}
static void pid_path(char *out, size_t n) {
    const char *r = getenv("XDG_RUNTIME_DIR");
    if (r && *r == '/') { snprintf(out, n, "%s/wm-desktop-wallpaper.pid", r); return; }
    char c[PATH_MAX]; cache_dir(c, sizeof c); mkdir_p(c); snprintf(out, n, "%.*s/wallpaper.pid", (int)(n > 16 ? n - 16 : 0), c);
}
static void log_path(char *out, size_t n) { char c[PATH_MAX]; cache_dir(c, sizeof c); mkdir_p(c); snprintf(out, n, "%.*s/wallpaper.log", (int)(n > 16 ? n - 16 : 0), c); }
static const char *base_name(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }

/* ---------------------------------------------------------------- Window Maker's WorkspaceBack */
/* split a property-list array "(a, \"b c\", d)" into its items, quotes removed */
static int pl_split(const char *s, char out[][PATH_MAX], int max) {
    while (*s && *s != '(') s++;
    if (!*s) return 0;
    s++;
    int n = 0;
    while (*s && n < max) {
        while (*s && (isspace((unsigned char)*s) || *s == ',')) s++;
        if (!*s || *s == ')') break;
        size_t k = 0;
        if (*s == '"') { s++; while (*s && *s != '"') { if (*s == '\\' && s[1]) s++; if (k + 1 < PATH_MAX) out[n][k++] = *s; s++; } if (*s) s++; }
        else while (*s && *s != ',' && *s != ')' && !isspace((unsigned char)*s)) { if (k + 1 < PATH_MAX) out[n][k++] = *s; s++; }
        out[n++][k] = 0;
    }
    return n;
}
static void pl_quote(const char *s, char *out, size_t n) {     /* "..." with \ and " escaped */
    size_t k = 0; if (n < 3) { if (n) *out = 0; return; }
    out[k++] = '"';
    for (; *s && k + 3 < n; s++) { if (*s == '"' || *s == '\\') out[k++] = '\\'; out[k++] = *s; }
    out[k++] = '"'; out[k] = 0;
}
static const char *still_mode(void) {
    char m[16]; cfg("wallpaper_still", "fill", m, sizeof m);
    return !strcmp(m, "scale") ? "spixmap" : !strcmp(m, "maximize") ? "mpixmap" : !strcmp(m, "center") ? "cpixmap" : !strcmp(m, "tile") ? "tpixmap" : "fpixmap";
}
/* WorkspaceBack = (Xpixmap, "still", colour). The colour shows around centred/maximized pictures; keep the one
 * already there (wmpalette sets it to the palette's background) unless the old value was not a picture. */
static int set_workspace_back(const char *still) {
    char old[PATH_MAX * 2], items[3][PATH_MAX], color[64] = "black";
    if (!RUN(old, sizeof old, 3000, "wdread", "WindowMaker", "WorkspaceBack") && pl_split(old, items, 3) == 3 && strstr(items[0], "pixmap") && items[2][0])
        snprintf(color, sizeof color, "%.63s", items[2]);
    char qs[PATH_MAX + 64], qc[160], tex[PATH_MAX + 256];
    pl_quote(still, qs, sizeof qs); pl_quote(color, qc, sizeof qc);
    snprintf(tex, sizeof tex, "(%s, %s, %s)", still_mode(), qs, qc);
    int r = RUN(NULL, 0, 5000, "wdwrite", "WindowMaker", "WorkspaceBack", tex);
    if (r == 127) { say("wdwrite not found (it comes with Window Maker); the picture was not set"); return -1; }
    if (r) { say("wdwrite failed for WorkspaceBack"); return -1; }
    return 0;
}

/* ---------------------------------------------------------------- the still picture */
static unsigned long fnv(const char *s) { unsigned long h = 2166136261u; for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; } return h & 0xffffffffu; }
static long mtime_of(const char *p) { struct stat st; return stat(p, &st) ? -1 : (long)st.st_mtime; }
static int has_ext(const char *p, const char *e) { const char *d = strrchr(p, '.'); return d && !strcasecmp(d + 1, e); }

/* A picture Window Maker can show for this wallpaper: the image itself, the preview (GIF and WebP previews
 * converted to PNG, since libwraster may lack those), or a frame grabbed from a video with ffmpeg. */
static int make_still(const WEItem *it, char *out, size_t n) {
    char dir[PATH_MAX]; cache_dir(dir, sizeof dir);
    size_t dl = strlen(dir); if (dl + 32 >= sizeof dir) return -1;
    strcat(dir, "/wallpapers"); mkdir_p(dir);
    if (it->type == WE_IMAGE) { snprintf(out, n, "%s", it->file); return 0; }
    char frame[PATH_MAX];
    snprintf(frame, sizeof frame, "%.*s/%08lx.jpg", (int)(sizeof frame - 16), dir, fnv(it->dir));
    if (it->type == WE_VIDEO && it->file[0]) {
        if (mtime_of(frame) >= mtime_of(it->file) && mtime_of(frame) > 0) { snprintf(out, n, "%s", frame); return 0; }
        if (!RUN(NULL, 0, 20000, "ffmpeg", "-y", "-loglevel", "error", "-ss", "1", "-i", (char *)it->file, "-frames:v", "1", "-q:v", "3", frame) && mtime_of(frame) > 0) { snprintf(out, n, "%s", frame); return 0; }
        if (!RUN(NULL, 0, 20000, "ffmpeg", "-y", "-loglevel", "error", "-i", (char *)it->file, "-frames:v", "1", "-q:v", "3", frame) && mtime_of(frame) > 0) { snprintf(out, n, "%s", frame); return 0; }
    }
    if (!it->preview[0]) return -1;
    if (has_ext(it->preview, "gif") || has_ext(it->preview, "webp")) {
        char png[PATH_MAX]; snprintf(png, sizeof png, "%.*s/%08lx.png", (int)(sizeof png - 16), dir, fnv(it->dir));
        if (mtime_of(png) >= mtime_of(it->preview) && mtime_of(png) > 0) { snprintf(out, n, "%s", png); return 0; }
        if (!RUN(NULL, 0, 20000, "ffmpeg", "-y", "-loglevel", "error", "-i", (char *)it->preview, "-frames:v", "1", png) && mtime_of(png) > 0) { snprintf(out, n, "%s", png); return 0; }
    }
    snprintf(out, n, "%s", it->preview);
    return 0;
}

/* ---------------------------------------------------------------- the renderer (linux-wallpaperengine) */
static void renderer_name(char *out, size_t n) { cfg("wallpaper_renderer", "", out, n); if (!*out) snprintf(out, n, "linux-wallpaperengine"); }

/* /proc/PID: alive (not a zombie) and running 'name' (directly, or as the script an interpreter runs) */
static int is_renderer(pid_t pid, const char *name) {
    char p[64], st[512]; snprintf(p, sizeof p, "/proc/%d/stat", (int)pid);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    size_t got = fread(st, 1, sizeof st - 1, f); fclose(f); st[got] = 0;
    const char *rp = strrchr(st, ')'); if (!rp || rp[1] != ' ' || rp[2] == 'Z' || rp[2] == 'X') return 0;
    snprintf(p, sizeof p, "/proc/%d/cmdline", (int)pid);
    char cmd[4096]; f = fopen(p, "r"); if (!f) return 0;
    got = fread(cmd, 1, sizeof cmd - 1, f); fclose(f); cmd[got] = 0;
    const char *a0 = cmd, *a1 = cmd + strlen(cmd) + 1;
    const char *want = base_name(name);
    if (!strcmp(base_name(a0), want)) return 1;
    return a1 < cmd + got && !strcmp(base_name(a1), want);
}
/* the running renderer from the pid file, or 0 */
static pid_t renderer_pid(void) {
    char pf[PATH_MAX], name[PATH_MAX] = ""; pid_path(pf, sizeof pf);
    FILE *f = fopen(pf, "r"); if (!f) return 0;
    long pid = 0;
    if (fscanf(f, "%ld\n", &pid) != 1 || !fgets(name, sizeof name, f)) pid = 0;
    fclose(f);
    name[strcspn(name, "\n")] = 0;
    return pid > 1 && *name && is_renderer((pid_t)pid, name) ? (pid_t)pid : 0;
}
static int stop_renderer(void) {
    char pf[PATH_MAX]; pid_path(pf, sizeof pf);
    pid_t pid = renderer_pid();
    if (!pid) { unlink(pf); return 0; }
    char name[PATH_MAX]; renderer_name(name, sizeof name);
    if (kill(-pid, SIGTERM)) kill(pid, SIGTERM);          /* its own process group: helpers it started go too */
    char cmd[PATH_MAX]; FILE *f = fopen(pf, "r"); cmd[0] = 0;
    if (f) { long d; if (fscanf(f, "%ld\n", &d) == 1 && fgets(cmd, sizeof cmd, f)) cmd[strcspn(cmd, "\n")] = 0; fclose(f); }
    for (int i = 0; i < 30; i++) { if (!is_renderer(pid, *cmd ? cmd : name)) break; usleep(100000); }
    if (is_renderer(pid, *cmd ? cmd : name)) { if (kill(-pid, SIGKILL)) kill(pid, SIGKILL); usleep(100000); }
    unlink(pf);
    if (verbose) fprintf(stderr, "wmwallpaper: stopped renderer %d\n", (int)pid);
    return 1;
}
/* output names of the active monitors, from `xrandr --listactivemonitors` (the last word of each line) */
static int monitors(char names[][64], int max) {
    char out[8192]; if (RUN(out, sizeof out, 4000, "xrandr", "--listactivemonitors")) return 0;
    int n = 0;
    for (char *sv, *line = strtok_r(out, "\n", &sv); line && n < max; line = strtok_r(NULL, "\n", &sv)) {
        if (!strncmp(line, "Monitors:", 9)) continue;
        char *e = line + strlen(line); while (e > line && isspace((unsigned char)e[-1])) *--e = 0;
        char *w = strrchr(line, ' '); w = w ? w + 1 : line;
        if (*w) snprintf(names[n++], 64, "%.63s", w);
    }
    return n;
}
static int animated(const WEItem *it) {
    if (it->type == WE_SCENE || it->type == WE_WEB) return 1;
    if (it->type == WE_VIDEO) { struct stat st; return !stat(it->dir, &st) && S_ISDIR(st.st_mode); }   /* a Wallpaper Engine folder, not a bare file */
    return 0;
}
/* Can this one be shown at all: an animation, or a picture for WorkspaceBack? "random" must not land on one that
 * cannot (no preview and not animated, e.g. an unknown type), and leaves application wallpapers out (preview only). */
static int showable(const WEItem *it) {
    if (it->type == WE_APP) return 0;
    return animated(it) || it->preview[0] || (it->type == WE_VIDEO && it->file[0]);
}
/* start linux-wallpaperengine detached (double fork, own session), output to the log; 0 on success */
static int start_renderer(const WEItem *it) {
    char name[PATH_MAX]; renderer_name(name, sizeof name);
    if (!in_path(name)) { say("%s is not installed: showing the still picture only", name); return -1; }
    char mon[16][64]; int nm = monitors(mon, 16);
    if (!nm) { say("xrandr reports no monitors (linux-wallpaperengine needs XRandR): showing the still picture only"); return -1; }
    char fps[16], vol[16], scaling[16];
    snprintf(fps, sizeof fps, "%d", cfg_int("wallpaper_fps", 30, 5, 144));
    snprintf(vol, sizeof vol, "%d", cfg_int("wallpaper_volume", 15, 0, 100));
    cfg("wallpaper_scaling", "fill", scaling, sizeof scaling);
    char *av[16 + 16 * 6]; int a = 0;
    av[a++] = name; av[a++] = "--fps"; av[a++] = fps;
    if (cfg_on("wallpaper_audio")) { av[a++] = "--volume"; av[a++] = vol; } else av[a++] = "--silent";
    if (L.assets[0]) { av[a++] = "--assets-dir"; av[a++] = L.assets; }
    for (int i = 0; i < nm; i++) { av[a++] = "--scaling"; av[a++] = scaling; av[a++] = "--screen-root"; av[a++] = mon[i]; av[a++] = "--bg"; av[a++] = (char *)it->dir; }
    av[a] = NULL;
    if (verbose) { fputs("wmwallpaper: start", stderr); for (int i = 0; av[i]; i++) fprintf(stderr, " %s", av[i]); fputc('\n', stderr); }
    char lp[PATH_MAX]; log_path(lp, sizeof lp);
    int pfd[2]; if (pipe(pfd)) return -1;
    pid_t c = fork();
    if (c < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (c == 0) {
        close(pfd[0]);
        pid_t g = fork();
        if (g == 0) {
            close(pfd[1]); setsid();
            int nul = open("/dev/null", O_RDONLY); if (nul >= 0) dup2(nul, 0);
            int lf = open(lp, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); }
            for (int fd = 3; fd < 256; fd++) close(fd);
            execvp(av[0], av);
            fprintf(stderr, "wmwallpaper: cannot run %s: %s\n", av[0], strerror(errno)); _exit(127);
        }
        long gp = g; if (write(pfd[1], &gp, sizeof gp) != (ssize_t)sizeof gp) _exit(1);
        _exit(0);
    }
    close(pfd[1]);
    long gp = 0; ssize_t r; while ((r = read(pfd[0], &gp, sizeof gp)) < 0 && errno == EINTR) {}
    close(pfd[0]);
    int st; while (waitpid(c, &st, 0) < 0 && errno == EINTR) {}
    if (r != (ssize_t)sizeof gp || gp <= 0) return -1;
    char pf[PATH_MAX]; pid_path(pf, sizeof pf);
    FILE *f = fopen(pf, "w"); if (f) { fprintf(f, "%ld\n%s\n%s\n", gp, name, it->dir); fclose(f); }
    return 0;
}
/* the last line of the renderer's log, to say why it stopped */
static void log_tail(char *out, size_t n) {
    char lp[PATH_MAX]; log_path(lp, sizeof lp); out[0] = 0;
    FILE *f = fopen(lp, "r"); if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) { line[strcspn(line, "\n")] = 0; if (*line) { size_t l = strlen(line); if (l >= n) l = n - 1; memcpy(out, line, l); out[l] = 0; } }
    fclose(f);
}

/* ---------------------------------------------------------------- setting a wallpaper */
static int ensure_scan(void) { static int done; if (!done) { we_scan(&L); done = 1; } return L.n; }

static const WEItem *resolve(const char *key, WEItem *tmp) {
    ensure_scan();
    const WEItem *it = we_find(&L, key);
    if (it) return it;
    if (!we_load(key, tmp)) return tmp;
    return NULL;
}

/* still picture + renderer + wallpaper_current. 'still' gets the picture used ("" if none). 0 on success. */
static int apply(const WEItem *it, char *still, size_t sn) {
    still[0] = 0;
    stop_renderer();
    if (it->type == WE_APP) say("\"%s\" is a Windows application wallpaper; only its preview can be shown", it->title);
    int have = !make_still(it, still, sn);
    if (have) set_workspace_back(still); else { still[0] = 0; if (!animated(it)) { say("\"%s\" has no picture to show", it->title); return -1; } }
    int anim = animated(it), ok = 1;
    started = 0;
    if (anim) started = ok = !start_renderer(it);
    else if (it->type == WE_VIDEO) say("plain video files are shown as a still picture; animated video needs a Wallpaper Engine folder");
    wmconfig_set("wallpaper_current", it->dir);
    if (anim && ok && !gui) printf("%s (%s)\n", it->title, we_type_name(it->type));
    else if (!gui) printf("%s (%s, still picture)\n", it->title, we_type_name(it->type));
    if (gui && ok) say("%s: %s", anim ? "Playing" : "Set", it->title);
    return 0;
}
/* wmpalette on the new picture. term: 1 also restyle Alacritty, 0 not, -1 let wmpalette decide (it asks on a terminal) */
static int run_palette(const char *still, int term) {
    char *av[8]; int a = 0;
    av[a++] = "wmpalette"; av[a++] = "apply";
    if (term == 1) av[a++] = "--terminal"; else if (term == 0) av[a++] = "--no-terminal";
    if (gui) av[a++] = "-q";
    if (still && *still) av[a++] = (char *)still;
    av[a] = NULL;
    int r = run_fg(av, gui);
    if (r == 127) say("wmpalette is not installed");
    else if (r) say("wmpalette failed");
    else if (gui) say("Window Maker restyled from the wallpaper%s", term == 1 ? " (and Alacritty)" : "");
    return r;
}

/* ================================================================ the picker */
#define THUMB 128
#define TILE_W (THUMB + 28)
#define GAP 10
static Display *dpy;
static Window win;
static Pixmap buf;
static WMThemeX th;
static int W = GAP + 4 * TILE_W + 14, H = 560, fh, tile_h, head_h, foot_h;
static int *vis, nvis, sel, top;              /* visible items (indices into L.v), selection (index into vis), first row */
static char search[128];
static int filter;                            /* 0 all, 1 scene, 2 video, 3 web, 4 other */
static const char *const FILTERS[] = { "All", "Scene", "Video", "Web", "Other" };
static Pixmap *thumb; static int *thw, *thh; static char *tried;
static int asking;                            /* waiting for y/n: restyle Alacritty too? */
static char pending_still[PATH_MAX];
static char current[PATH_MAX];
static Atom wm_delete;
static long long last_click; static int last_idx = -1;
static long long watch_until;

static int matches(const WEItem *it) {
    if (filter == 1 && it->type != WE_SCENE) return 0;
    if (filter == 2 && it->type != WE_VIDEO) return 0;
    if (filter == 3 && it->type != WE_WEB) return 0;
    if (filter == 4 && (it->type == WE_SCENE || it->type == WE_VIDEO || it->type == WE_WEB)) return 0;
    if (!*search) return 1;
    return strcasestr(it->title, search) || strcasestr(it->id, search);
}
static void refilter(void) {
    int keep = nvis && sel < nvis ? vis[sel] : -1;
    nvis = 0;
    for (int i = 0; i < L.n; i++) if (matches(&L.v[i])) vis[nvis++] = i;
    sel = 0;
    for (int i = 0; i < nvis; i++) if (vis[i] == keep) sel = i;
}
static int cols(void) { int c = (W - GAP - 14) / TILE_W; return c < 1 ? 1 : c; }
static int rows_visible(void) { int r = (H - head_h - foot_h - GAP) / tile_h; return r < 1 ? 1 : r; }
static void scroll_to_sel(void) {
    int r = sel / cols(), rv = rows_visible();
    if (r < top) top = r;
    if (r >= top + rv) top = r - rv + 1;
    int maxtop = (nvis + cols() - 1) / cols() - rv; if (maxtop < 0) maxtop = 0;
    if (top > maxtop) top = maxtop;
    if (top < 0) top = 0;
}
static void free_thumbs(void) {
    for (int i = 0; i < L.n; i++) { if (thumb[i]) XFreePixmap(dpy, thumb[i]); thumb[i] = 0; tried[i] = 0; }
}
static void layout(void) {
    fh = wmx_font_height(th.font);
    head_h = fh + 2 * GAP + 6;
    foot_h = fh + 10;
    tile_h = THUMB + 12 + fh + 8;
}

static void text_fit(char *s, int maxw, XftFont *f) {     /* shorten with an ellipsis to fit maxw */
    int len = (int)strlen(s);
    if (wmx_text_width(dpy, f, s, len) <= maxw) return;
    while (len > 0 && wmx_text_width(dpy, f, s, len) > maxw - wmx_text_width(dpy, f, "\xE2\x80\xA6", 3)) { len--; while (len && ((unsigned char)s[len] & 0xC0) == 0x80) len--; }
    s[len] = 0; strcat(s, "\xE2\x80\xA6");
}
static void bevel(GC gc, int x, int y, int w, int h, int sunken) {
    XSetForeground(dpy, gc, sunken ? th.dark : th.light);
    XDrawLine(dpy, buf, gc, x, y, x + w - 1, y); XDrawLine(dpy, buf, gc, x, y, x, y + h - 1);
    XSetForeground(dpy, gc, sunken ? th.light : th.dark);
    XDrawLine(dpy, buf, gc, x, y + h - 1, x + w - 1, y + h - 1); XDrawLine(dpy, buf, gc, x + w - 1, y, x + w - 1, y + h - 1);
}
static void draw_str(XftDraw *d, XftColor *c, XftFont *f, int x, int y, const char *s) { XftDrawStringUtf8(d, c, f, x, y + f->ascent, (const FcChar8 *)s, (int)strlen(s)); }

static void draw(void) {
    if (!win) return;
    int sc = DefaultScreen(dpy);
    GC gc = XCreateGC(dpy, buf, 0, NULL);
    XftDraw *d = XftDrawCreate(dpy, buf, DefaultVisual(dpy, sc), DefaultColormap(dpy, sc));
    /* body: the menu body texture (MenuTextBack), as Window Maker draws its menus */
    Pixmap bg = wmthemex_texture(dpy, &th, &th.text_tex, W, H);
    if (bg) { XCopyArea(dpy, bg, buf, gc, 0, 0, (unsigned)W, (unsigned)H, 0, 0); XFreePixmap(dpy, bg); }
    else { XSetForeground(dpy, gc, th.face); XFillRectangle(dpy, buf, gc, 0, 0, (unsigned)W, (unsigned)H); }

    /* header: search field, type filter */
    char ft[64]; snprintf(ft, sizeof ft, "%s  \xE2\x87\xA5", FILTERS[filter]);   /* "All  ⇥" */
    int fw = wmx_text_width(dpy, th.font, ft, (int)strlen(ft)) + 16, fx = W - GAP - fw, sy = GAP, shh = fh + 6;
    int sw = fx - GAP - 8;
    XSetForeground(dpy, gc, th.face); XFillRectangle(dpy, buf, gc, GAP, sy, (unsigned)sw, (unsigned)shh);
    bevel(gc, GAP, sy, sw, shh, 1);
    if (*search) {
        char s[160]; snprintf(s, sizeof s, "%s", search);
        draw_str(d, &th.xtext, th.font, GAP + 6, sy + 3, s);
        int cx = GAP + 6 + wmx_text_width(dpy, th.font, s, (int)strlen(s)) + 1;
        XSetForeground(dpy, gc, th.text); XDrawLine(dpy, buf, gc, cx, sy + 3, cx, sy + 3 + fh - 1);
    } else {
        char ph[96]; snprintf(ph, sizeof ph, "Type to search %d wallpaper%s", L.n, L.n == 1 ? "" : "s");
        text_fit(ph, sw - 12, th.font);
        draw_str(d, &th.xdisabled, th.font, GAP + 6, sy + 3, ph);
    }
    /* filter button: raised, like a Window Maker button; highlighted when a filter is on */
    if (filter) { XSetForeground(dpy, gc, th.hi); XFillRectangle(dpy, buf, gc, fx, sy, (unsigned)fw, (unsigned)shh); }
    bevel(gc, fx, sy, fw, shh, 0);
    draw_str(d, filter ? &th.xhi_text : &th.xtext, th.font, fx + 8, sy + 3, ft);

    /* grid */
    int gy = head_h, gh = H - head_h - foot_h, c = cols();
    XRectangle clip = { 0, (short)gy, (unsigned short)W, (unsigned short)gh };
    XSetClipRectangles(dpy, gc, 0, 0, &clip, 1, Unsorted);
    XftDrawSetClipRectangles(d, 0, 0, &clip, 1);
    if (!nvis) {
        const char *lines[8]; int nl = 0; char l1[256], l2[256];
        if (L.n) { lines[nl++] = "No wallpaper matches."; snprintf(l1, sizeof l1, "Search: \"%s\", type: %s.  Esc clears, Tab changes the type.", search, FILTERS[filter]); lines[nl++] = l1; }
        else {
            lines[nl++] = "No Wallpaper Engine wallpapers found.";
            lines[nl++] = "Install Wallpaper Engine in Steam (Steam Play / Proton),";
            lines[nl++] = "then subscribe to wallpapers in its Workshop: Steam downloads";
            lines[nl++] = "them to steamapps/workshop/content/431960, where this looks.";
            snprintf(l2, sizeof l2, "Libraries checked: %d (see: wmwallpaper dirs).", L.nlibs); lines[nl++] = l2;
            lines[nl++] = "Pictures work too:  wmwallpaper set ~/Pictures/some.jpg";
        }
        int y = gy + (gh - nl * (fh + 4)) / 2;
        for (int i = 0; i < nl; i++) {
            char s[300]; snprintf(s, sizeof s, "%s", lines[i]); text_fit(s, W - 2 * GAP, th.font);
            int tw = wmx_text_width(dpy, th.font, s, (int)strlen(s));
            draw_str(d, i ? &th.xdisabled : &th.xtext, i ? th.font : th.title_font, (W - tw) / 2, y, s);
            y += fh + 4;
        }
    }
    int ox = (W - 14 - c * TILE_W) / 2; if (ox < GAP / 2) ox = GAP / 2;
    for (int r = top; r <= top + rows_visible(); r++)
        for (int k = 0; k < c; k++) {
            int vi = r * c + k; if (vi >= nvis) break;
            int idx = vis[vi]; const WEItem *it = &L.v[idx];
            int tx = ox + k * TILE_W, ty = gy + GAP / 2 + (r - top) * tile_h;
            if (vi == sel) { XSetForeground(dpy, gc, th.hi); XFillRectangle(dpy, buf, gc, tx + 2, ty, TILE_W - 4, (unsigned)tile_h - 4); }
            /* thumbnail, loaded the first time it is shown */
            if (!tried[idx]) { tried[idx] = 1; if (it->preview[0]) thumb[idx] = wmthemex_icon(dpy, &th, it->preview, THUMB, th.face_rgb, &thw[idx], &thh[idx]); }
            int bx = tx + (TILE_W - THUMB) / 2, by = ty + 6;
            XSetForeground(dpy, gc, th.dark); XFillRectangle(dpy, buf, gc, bx, by, THUMB, THUMB);
            if (thumb[idx]) {
                XCopyArea(dpy, thumb[idx], buf, gc, 0, 0, (unsigned)thw[idx], (unsigned)thh[idx], bx + (THUMB - thw[idx]) / 2, by + (THUMB - thh[idx]) / 2);
            } else {
                const char *tn = we_type_name(it->type);
                draw_str(d, &th.xdisabled, th.font, bx + (THUMB - wmx_text_width(dpy, th.font, tn, (int)strlen(tn))) / 2, by + (THUMB - fh) / 2, tn);
            }
            bevel(gc, bx - 1, by - 1, THUMB + 2, THUMB + 2, 1);
            if (!strcmp(it->dir, current)) {          /* the wallpaper in use: a small marker in the corner */
                XSetForeground(dpy, gc, th.hi); XFillRectangle(dpy, buf, gc, bx + 4, by + 4, 12, 12);
                XSetForeground(dpy, gc, th.hi_text); XDrawRectangle(dpy, buf, gc, bx + 4, by + 4, 11, 11);
            }
            char t[300]; snprintf(t, sizeof t, "%s", it->title); text_fit(t, TILE_W - 10, th.font);
            int tw = wmx_text_width(dpy, th.font, t, (int)strlen(t));
            draw_str(d, vi == sel ? &th.xhi_text : &th.xtext, th.font, tx + (TILE_W - tw) / 2, by + THUMB + 5, t);
        }
    XSetClipMask(dpy, gc, None); XftDrawSetClip(d, 0);
    /* scroll bar: a sunken trough with a raised knob */
    int rows_total = (nvis + c - 1) / c, rv = rows_visible();
    int trx = W - 12, trh = gh - 4;
    XSetForeground(dpy, gc, th.dark); XFillRectangle(dpy, buf, gc, trx, gy + 2, 9, (unsigned)trh);
    bevel(gc, trx, gy + 2, 9, trh, 1);
    if (rows_total > rv) {
        int kh = trh * rv / rows_total; if (kh < 16) kh = 16;
        int ky = gy + 2 + (trh - kh) * top / (rows_total - rv);
        XSetForeground(dpy, gc, th.face); XFillRectangle(dpy, buf, gc, trx + 1, ky, 7, (unsigned)kh);
        bevel(gc, trx + 1, ky, 7, kh, 0);
    }

    /* status line: a message, the y/n question, or what is selected */
    int fy = H - foot_h;
    Pixmap tp = wmthemex_texture(dpy, &th, &th.title_tex, W, foot_h);
    if (tp) { XCopyArea(dpy, tp, buf, gc, 0, 0, (unsigned)W, (unsigned)foot_h, 0, fy); XFreePixmap(dpy, tp); }
    else { XSetForeground(dpy, gc, th.title_face); XFillRectangle(dpy, buf, gc, 0, fy, (unsigned)W, (unsigned)foot_h); }
    XSetForeground(dpy, gc, th.title_light); XDrawLine(dpy, buf, gc, 0, fy, W - 1, fy);
    char st[600];
    if (asking) snprintf(st, sizeof st, "Make Alacritty match the new colours?  [y/N]");
    else if (status_until > now_ms()) snprintf(st, sizeof st, "%s", status_msg);
    else if (nvis) {
        const WEItem *it = &L.v[vis[sel]];
        snprintf(st, sizeof st, "%s  \xC2\xB7  %s  \xC2\xB7  %s%s%s%s", it->title, we_type_name(it->type), it->bundled ? "bundled " : "workshop ", it->id,
                 it->rating[0] ? "  \xC2\xB7  " : "", it->rating);
    } else snprintf(st, sizeof st, "Esc: close   ^R: random   ^S: stop animation   ^P: palette");
    text_fit(st, W - 2 * GAP, th.font);
    draw_str(d, &th.xtitle_text, th.font, GAP, fy + (foot_h - fh) / 2, st);

    XCopyArea(dpy, buf, win, gc, 0, 0, (unsigned)W, (unsigned)H, 0, 0);
    XftDrawDestroy(d); XFreeGC(dpy, gc); XFlush(dpy);
}

static void resize(int w, int h) {
    if (w == W && h == H && buf) return;
    W = w; H = h;
    if (buf) XFreePixmap(dpy, buf);
    buf = XCreatePixmap(dpy, win, (unsigned)W, (unsigned)H, (unsigned)DefaultDepth(dpy, DefaultScreen(dpy)));
    scroll_to_sel();
}

/* restyle from 'still' ("" = the current WorkspaceBack); palette_terminal decides about Alacritty, "ask" asks in the status line */
static void palette_now(const char *still) {
    char t[16]; cfg("palette_terminal", "ask", t, sizeof t);
    if (!strcmp(t, "always")) run_palette(still, 1);
    else if (!strcmp(t, "never")) run_palette(still, 0);
    else { asking = 1; snprintf(pending_still, sizeof pending_still, "%s", still); }
}
static void after_set(const char *still) { if (cfg_on("wallpaper_palette") && *still) palette_now(still); }
static void picker_set(int vi) {
    if (vi < 0 || vi >= nvis) return;
    const WEItem *it = &L.v[vis[vi]];
    snprintf(status_msg, sizeof status_msg, "Setting %s\xE2\x80\xA6", it->title); status_until = now_ms() + 30000; draw();
    char still[PATH_MAX];
    if (!apply(it, still, sizeof still)) {
        snprintf(current, sizeof current, "%s", it->dir);
        watch_until = started ? now_ms() + 2500 : 0;
        after_set(still);
    }
}
static void picker_random(void) {
    if (!nvis) return;
    int pick = -1;
    for (int tries = 0; pick < 0 && tries < 50; tries++) { int r = rand() % nvis; if (showable(&L.v[vis[r]]) && strcmp(L.v[vis[r]].dir, current)) pick = r; }
    for (int r = 0; pick < 0 && r < nvis; r++) if (showable(&L.v[vis[r]]) && strcmp(L.v[vis[r]].dir, current)) pick = r;
    if (pick < 0) pick = sel;                                  /* nothing else to choose from */
    sel = pick; scroll_to_sel(); picker_set(sel);
}

static int cmd_pick(void) {
    gui = 1;
    dpy = XOpenDisplay(NULL);
    if (!dpy) { fputs("wmwallpaper: cannot open the X display (use list/set/random on the command line)\n", stderr); return 1; }
    if (wmthemex_load(dpy, &th, NULL, NULL) < 0) { fputs("wmwallpaper: no font could be loaded\n", stderr); return 1; }
    ensure_scan();
    vis = calloc((size_t)L.n + 1, sizeof *vis); thumb = calloc((size_t)L.n + 1, sizeof *thumb);
    thw = calloc((size_t)L.n + 1, sizeof *thw); thh = calloc((size_t)L.n + 1, sizeof *thh); tried = calloc((size_t)L.n + 1, 1);
    if (!vis || !thumb || !thw || !thh || !tried) return 1;
    cfg("wallpaper_current", "", current, sizeof current);
    refilter();
    for (int i = 0; i < nvis; i++) if (!strcmp(L.v[vis[i]].dir, current)) sel = i;
    layout();
    H = head_h + foot_h + GAP + 3 * tile_h;
    int sc = DefaultScreen(dpy);
    XSetWindowAttributes a; a.background_pixmap = None; a.event_mask = ExposureMask | KeyPressMask | ButtonPressMask | StructureNotifyMask;
    win = XCreateWindow(dpy, RootWindow(dpy, sc), (DisplayWidth(dpy, sc) - W) / 2, (DisplayHeight(dpy, sc) - H) / 2, (unsigned)W, (unsigned)H, 0,
                        CopyFromParent, InputOutput, CopyFromParent, CWBackPixmap | CWEventMask, &a);
    XClassHint ch = { "wmwallpaper", "WMWallpaper" }; XSetClassHint(dpy, win, &ch);
    XStoreName(dpy, win, "Wallpapers");
    Atom un = XInternAtom(dpy, "_NET_WM_NAME", False), utf = XInternAtom(dpy, "UTF8_STRING", False);
    XChangeProperty(dpy, win, un, utf, 8, PropModeReplace, (const unsigned char *)"Wallpapers", 10);
    long pid = getpid(); XChangeProperty(dpy, win, XInternAtom(dpy, "_NET_WM_PID", False), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&pid, 1);
    XSizeHints *sh = XAllocSizeHints(); sh->flags = PMinSize | PPosition | PSize; sh->min_width = TILE_W * 2 + GAP + 14; sh->min_height = head_h + foot_h + tile_h + GAP;
    XSetWMNormalHints(dpy, win, sh); XFree(sh);
    XWMHints *wh = XAllocWMHints(); wh->flags = InputHint | StateHint; wh->input = True; wh->initial_state = NormalState; XSetWMHints(dpy, win, wh); XFree(wh);
    wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False); XSetWMProtocols(dpy, win, &wm_delete, 1);
    resize(W, H);
    XMapWindow(dpy, win);
    srand((unsigned)time(NULL) ^ (unsigned)getpid());
    int quit = 0;
    while (!quit) {
        if (!XPending(dpy)) {
            int timeout = status_until > now_ms() ? (int)(status_until - now_ms()) + 10 : -1;
            if (watch_until && (timeout < 0 || timeout > 300)) timeout = 300;
            if (timeout < 0 || timeout > 1000) timeout = 1000;     /* also notices theme changes (wmpalette) */
            struct pollfd q = { ConnectionNumber(dpy), POLLIN, 0 };
            int had_status = status_until > now_ms();
            poll(&q, 1, timeout);
            if (watch_until) {                                    /* did linux-wallpaperengine survive its start? */
                if (now_ms() > watch_until - 2200 && !renderer_pid()) { char t[400]; log_tail(t, sizeof t); say("the renderer stopped%s%s", *t ? ": " : " (see ~/.cache/wm-desktop/wallpaper.log)", t); watch_until = 0; draw(); }
                else if (now_ms() > watch_until) watch_until = 0;
            }
            if (wmthemex_changed(&th)) { wmthemex_load(dpy, &th, NULL, NULL); free_thumbs(); layout(); scroll_to_sel(); draw(); }
            else if (had_status && status_until <= now_ms()) draw();
            continue;
        }
        XEvent e; XNextEvent(dpy, &e);
        int redraw = 0;
        switch (e.type) {
        case Expose: if (!e.xexpose.count) redraw = 1; break;
        case ConfigureNotify: if (e.xconfigure.width != W || e.xconfigure.height != H) { resize(e.xconfigure.width, e.xconfigure.height); redraw = 1; } break;
        case ClientMessage: if ((Atom)e.xclient.data.l[0] == wm_delete) quit = 1; break;
        case ButtonPress: {
            int b = (int)e.xbutton.button, c = cols();
            if (b == Button4 || b == Button5) { int maxtop = (nvis + c - 1) / c - rows_visible(); top += b == Button4 ? -1 : 1; if (top > maxtop) top = maxtop; if (top < 0) top = 0; redraw = 1; break; }
            if (b != Button1) break;
            int fw = W - GAP;      /* the filter button: right part of the header */
            if (e.xbutton.y < head_h) {
                char ft[64]; snprintf(ft, sizeof ft, "%s  \xE2\x87\xA5", FILTERS[filter]);
                int bw = wmx_text_width(dpy, th.font, ft, (int)strlen(ft)) + 16;
                if (e.xbutton.x >= fw - bw) { filter = (filter + 1) % 5; refilter(); top = 0; scroll_to_sel(); redraw = 1; }
                break;
            }
            if (e.xbutton.y >= H - foot_h) break;
            int ox = (W - 14 - c * TILE_W) / 2; if (ox < GAP / 2) ox = GAP / 2;
            int k = (e.xbutton.x - ox) / TILE_W, r = (e.xbutton.y - head_h - GAP / 2) / tile_h + top;
            if (e.xbutton.x < ox || k >= c || r < 0) break;
            int vi = r * c + k; if (vi >= nvis) break;
            long long t = now_ms();
            sel = vi; redraw = 1;
            if (vi == last_idx && t - last_click < 400) { picker_set(sel); last_idx = -1; }
            else { last_idx = vi; last_click = t; }
            break;
        }
        case KeyPress: {
            char s[32] = ""; KeySym ks = NoSymbol;
            int n = XLookupString(&e.xkey, s, sizeof s - 1, &ks, NULL); s[n > 0 ? n : 0] = 0;
            int ctrl = e.xkey.state & ControlMask, c = cols();
            redraw = 1;
            if (asking) {
                asking = 0;
                run_palette(pending_still, ks == XK_y || ks == XK_Y);
                break;
            }
            if (ctrl) {
                if (ks == XK_q || ks == XK_w) quit = 1;
                else if (ks == XK_r) picker_random();
                else if (ks == XK_s) { if (stop_renderer()) say("Animation stopped; the still picture stays"); else say("No animation is running"); }
                else if (ks == XK_p) palette_now("");
                else if (ks == XK_u) { search[0] = 0; refilter(); top = 0; scroll_to_sel(); }
                break;
            }
            switch (ks) {
            case XK_Escape: if (*search || filter) { search[0] = 0; filter = 0; refilter(); scroll_to_sel(); } else quit = 1; break;
            case XK_Return: case XK_KP_Enter: picker_set(sel); break;
            case XK_Tab: case XK_ISO_Left_Tab: filter = (filter + ((e.xkey.state & ShiftMask) || ks == XK_ISO_Left_Tab ? 4 : 1)) % 5; refilter(); top = 0; scroll_to_sel(); break;
            case XK_Left: if (sel > 0) sel--; scroll_to_sel(); break;
            case XK_Right: if (sel + 1 < nvis) sel++; scroll_to_sel(); break;
            case XK_Up: if (sel - c >= 0) sel -= c; scroll_to_sel(); break;
            case XK_Down: if (sel + c < nvis) sel += c; else if (sel / c < (nvis - 1) / c) sel = nvis - 1; scroll_to_sel(); break;
            case XK_Page_Up: sel -= c * rows_visible(); if (sel < 0) sel = 0; scroll_to_sel(); break;
            case XK_Page_Down: sel += c * rows_visible(); if (sel >= nvis) sel = nvis ? nvis - 1 : 0; scroll_to_sel(); break;
            case XK_Home: sel = 0; scroll_to_sel(); break;
            case XK_End: sel = nvis ? nvis - 1 : 0; scroll_to_sel(); break;
            case XK_BackSpace: { size_t l = strlen(search); while (l && ((unsigned char)search[l - 1] & 0xC0) == 0x80) l--; if (l) l--; search[l] = 0; refilter(); top = 0; scroll_to_sel(); break; }
            default:
                if (n == 1 && (unsigned char)s[0] >= 32 && s[0] != 127 && strlen(search) + 2 < sizeof search) {
                    size_t l = strlen(search); search[l] = s[0]; search[l + 1] = 0; refilter(); top = 0; scroll_to_sel();
                } else redraw = 0;
            }
            break;
        }
        }
        if (redraw) { while (XCheckTypedWindowEvent(dpy, win, Expose, &e)) {} draw(); }
    }
    free_thumbs(); XFreePixmap(dpy, buf); XDestroyWindow(dpy, win); XCloseDisplay(dpy);
    return 0;
}

/* ================================================================ command line */
static void usage(FILE *f) {
    fputs("usage: wmwallpaper [-v] [pick]            picker window\n"
          "       wmwallpaper list                   wallpapers found in Steam's folders\n"
          "       wmwallpaper set ID|TITLE|PATH      a workshop id, a title, a wallpaper folder or a picture\n"
          "       wmwallpaper random                 any wallpaper but the current one\n"
          "       wmwallpaper restore                the saved wallpaper again (for login)\n"
          "       wmwallpaper stop                   stop the animation, keep the still picture\n"
          "       wmwallpaper current                what is set, and whether it is animated\n"
          "       wmwallpaper dirs                   where wallpapers were looked for\n", f);
}
static int cmd_list(void) {
    ensure_scan();
    for (int i = 0; i < L.n; i++) printf("%-12s %-11s %s\n", L.v[i].id, we_type_name(L.v[i].type), L.v[i].title);
    if (!L.n) fputs("wmwallpaper: no Wallpaper Engine wallpapers found (see: wmwallpaper dirs)\n", stderr);
    return 0;
}
static int cmd_dirs(void) {
    ensure_scan();
    const char *env = getenv("WMWALLPAPER_STEAM");
    printf("Steam roots:   %s\n", env && *env ? env : "~/.local/share/Steam ~/.steam/steam ~/.steam/root (+ Flatpak, Snap)");
    if (!L.nlibs) puts("libraries:     none with Wallpaper Engine content");
    for (int i = 0; i < L.nlibs; i++) printf("library:       %s\n", L.libs[i]);
    printf("assets:        %s\n", L.assets[0] ? L.assets : "not found (linux-wallpaperengine needs Wallpaper Engine installed for scenes)");
    int ws = 0, bu = 0; for (int i = 0; i < L.n; i++) { if (L.v[i].bundled) bu++; else ws++; }
    printf("wallpapers:    %d workshop, %d bundled\n", ws, bu);
    char name[PATH_MAX]; renderer_name(name, sizeof name);
    printf("renderer:      %s (%s)\n", name, in_path(name) ? "found" : "not installed: still pictures only");
    char mon[16][64]; int nm = monitors(mon, 16);
    printf("monitors:     "); for (int i = 0; i < nm; i++) printf(" %s", mon[i]); puts(nm ? "" : " none reported by xrandr");
    return 0;
}
static int cmd_current(void) {
    char cur[PATH_MAX]; cfg("wallpaper_current", "", cur, sizeof cur);
    if (!*cur) { puts("none"); return 1; }
    WEItem it; const WEItem *p = resolve(cur, &it);
    if (!p) { printf("%s (missing)\n", cur); return 1; }
    printf("%s\n%s\n%s\n", p->title, we_type_name(p->type), p->dir);
    pid_t pid = renderer_pid();
    if (pid) printf("animated (pid %d)\n", (int)pid); else puts("still picture");
    return 0;
}
static int cmd_set(const char *key, int palette) {
    WEItem tmp; const WEItem *it = resolve(key, &tmp);
    if (!it) { fprintf(stderr, "wmwallpaper: no wallpaper \"%s\" (not an id, title, wallpaper folder or picture)\n", key); return 1; }
    char still[PATH_MAX];
    if (apply(it, still, sizeof still)) return 1;
    if (started) {          /* catch a renderer that dies at once (missing assets, no GL) */
        const char *ev = getenv("WMWALLPAPER_CHECK_MS"); int ms = ev && *ev ? atoi(ev) : 800;   /* tests shorten it */
        for (int t = 0; t < ms; t += 100) { usleep(100000); if (t >= 200 && !renderer_pid()) break; }   /* not at once: before exec it is still us */
        if (!renderer_pid()) { char tl[400]; log_tail(tl, sizeof tl); say("the renderer stopped at once%s%s", *tl ? ": " : "", tl); }
    }
    if (palette && cfg_on("wallpaper_palette") && *still) {
        char t[16]; cfg("palette_terminal", "ask", t, sizeof t);
        run_palette(still, !strcmp(t, "always") ? 1 : !strcmp(t, "never") ? 0 : -1);
    }
    return 0;
}

int main(int argc, char **argv) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) verbose = 1;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(stdout); return 0; }
        else { usage(stderr); return 2; }
    }
    const char *cmd = i < argc ? argv[i++] : "pick";
    int rest = argc - i;
    signal(SIGPIPE, SIG_IGN);
    if (!strcmp(cmd, "pick") && !rest) return cmd_pick();
    if (!strcmp(cmd, "list") && !rest) return cmd_list();
    if (!strcmp(cmd, "dirs") && !rest) return cmd_dirs();
    if (!strcmp(cmd, "current") && !rest) return cmd_current();
    if (!strcmp(cmd, "set") && rest == 1) return cmd_set(argv[i], 1);
    if (!strcmp(cmd, "stop") && !rest) { if (!stop_renderer()) puts("no animation running"); return 0; }
    if (!strcmp(cmd, "restore") && !rest) {
        char cur[PATH_MAX]; cfg("wallpaper_current", "", cur, sizeof cur);
        if (!*cur) return 0;                                   /* nothing chosen yet: leave Window Maker's background alone */
        return cmd_set(cur, 0);
    }
    if (!strcmp(cmd, "random") && !rest) {
        ensure_scan();
        char cur[PATH_MAX]; cfg("wallpaper_current", "", cur, sizeof cur);
        int cand[4096], n = 0;
        for (int k = 0; k < L.n && n < 4096; k++) if (showable(&L.v[k]) && strcmp(L.v[k].dir, cur)) cand[n++] = k;
        if (!n) { fputs("wmwallpaper: nothing to choose from (see: wmwallpaper dirs)\n", stderr); return 1; }
        srand((unsigned)time(NULL) ^ (unsigned)getpid());
        return cmd_set(L.v[cand[rand() % n]].dir, 1);
    }
    usage(stderr);
    return 2;
}
