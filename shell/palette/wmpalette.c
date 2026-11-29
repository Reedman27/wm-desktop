/* wmpalette - colours from a picture, applied to Window Maker (and Alacritty, if you want).
 *
 *   wmpalette [apply] [IMAGE]        restyle Window Maker; then asks whether Alacritty should match
 *   wmpalette print|show [IMAGE]     the palette as text / as colour swatches in the terminal
 *   wmpalette export json|xresources|css|alacritty [IMAGE]
 *   wmpalette undo                   put back the style that was there before the first apply
 * Options: --dark --light (else palette_mode), --terminal --no-terminal -y (else palette_terminal),
 *          --name STYLE (default Wallpaper), -n (print the wdwrite commands instead of running them), -q (quiet).
 *
 * The result is a theme, not a colour dump: the roles are toned (calm accent, shading gradients, neutral
 * unfocused titles, a near-grey menu body), saved as Styles/NAME.style so it sits in Window Maker's Styles menu
 * like any other theme, and applied with setstyle.
 *
 * IMAGE defaults to the picture in Window Maker's WorkspaceBack, i.e. the current wallpaper (wmwallpaper puts
 * a still of every wallpaper there). Every style key Window Maker draws with is written through its own wdwrite:
 * title bars (focused, owner, unfocused), menu title and body, highlight, icon tiles and their titles, resize
 * bars, frame borders, Clip titles and the colour around the workspace picture. The first apply saves the old
 * values to $XDG_STATE_HOME/wm-desktop/palette-undo; keys that were not set come back as Window Maker's defaults.
 *
 * Pictures are read as binary PPM directly, otherwise with libwraster (Window Maker's image library, needs the X
 * display) or, failing that, through ffmpeg. */
#include "../../core/configuration/wmconfig.h"
#include "../../core/palette/wmpal.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef HAVE_WRASTER
#include <X11/Xlib.h>
#include <wraster.h>
#endif

static int quiet, dry;

/* ---------------------------------------------------------------- processes */
static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static int in_path(const char *prog) {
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
/* run argv; stdout into out (binary safe, *got = bytes); 127 = missing */
static int run(char *const argv[], char *out, size_t n, size_t *got, int timeout_ms) {
    if (got) *got = 0;
    if (out && n) out[0] = 0;
    if (!in_path(argv[0])) return 127;
    int pfd[2]; if (pipe(pfd)) return -1;
    pid_t p = fork();
    if (p < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (p == 0) {
        int nul = open("/dev/null", O_RDWR); if (nul >= 0) { dup2(nul, 0); dup2(nul, 2); }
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
        char buf[8192]; ssize_t g = read(pfd[0], buf, sizeof buf);
        if (g < 0 && errno == EINTR) continue;
        if (g <= 0) break;
        if (out && len + 1 < n) { size_t c = (size_t)g < n - 1 - len ? (size_t)g : n - 1 - len; memcpy(out + len, buf, c); len += c; }
    }
    close(pfd[0]);
    if (out && n) out[len] = 0;
    if (got) *got = len;
    int st; while (waitpid(p, &st, 0) < 0) if (errno != EINTR) return -1;
    if (killed) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
#define RUN(out, n, ...) run((char *const[]){ __VA_ARGS__, NULL }, (out), (n), NULL, 5000)

/* ---------------------------------------------------------------- property lists */
static int pl_split(const char *s, char out[][PATH_MAX], int max) {      /* "(a, \"b\", c)" -> items */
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
static void pl_quote(const char *s, char *out, size_t n) {
    size_t k = 0; if (n < 3) { if (n) *out = 0; return; }
    out[k++] = '"';
    for (; *s && k + 3 < n; s++) { if (*s == '"' || *s == '\\') out[k++] = '\\'; out[k++] = *s; }
    out[k++] = '"'; out[k] = 0;
}

/* ---------------------------------------------------------------- reading a picture */
typedef struct { unsigned char *px; int w, h, bpp; } Img;

/* binary PPM (P6, maxval 255) */
static int ppm_parse(const unsigned char *b, size_t n, Img *im) {
    if (n < 3 || b[0] != 'P' || b[1] != '6') return -1;
    size_t i = 2; long v[3]; int k = 0;
    while (k < 3 && i < n) {
        if (b[i] == '#') { while (i < n && b[i] != '\n') i++; continue; }
        if (isspace(b[i])) { i++; continue; }
        if (!isdigit(b[i])) return -1;
        long x = 0; while (i < n && isdigit(b[i])) x = x * 10 + (b[i++] - '0');
        v[k++] = x;
    }
    if (k < 3 || i >= n || v[0] <= 0 || v[1] <= 0 || v[2] != 255 || v[0] > 30000 || v[1] > 30000) return -1;
    i++;
    size_t need = (size_t)v[0] * (size_t)v[1] * 3;
    if (n - i < need) return -1;
    im->px = malloc(need); if (!im->px) return -1;
    memcpy(im->px, b + i, need); im->w = (int)v[0]; im->h = (int)v[1]; im->bpp = 3;
    return 0;
}
static int load_ppm_file(const char *path, Img *im) {
    FILE *f = fopen(path, "rb"); if (!f) return -1;
    unsigned char hdr[2]; if (fread(hdr, 1, 2, f) != 2 || hdr[0] != 'P' || hdr[1] != '6') { fclose(f); return -1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 400L * 1024 * 1024) { fclose(f); return -1; }
    unsigned char *b = malloc((size_t)n); if (!b) { fclose(f); return -1; }
    size_t got = fread(b, 1, (size_t)n, f); fclose(f);
    int r = ppm_parse(b, got, im); free(b);
    return r;
}
static int load_image(const char *path, Img *im) {
    memset(im, 0, sizeof *im);
    if (access(path, R_OK)) { fprintf(stderr, "wmpalette: cannot read %s: %s\n", path, strerror(errno)); return -1; }
    if (!load_ppm_file(path, im)) return 0;
#ifdef HAVE_WRASTER
    if (getenv("DISPLAY")) {
        Display *d = XOpenDisplay(NULL);
        if (d) {
            RContext *rc = RCreateContext(d, DefaultScreen(d), NULL);
            RImage *ri = rc ? RLoadImage(rc, path, 0) : NULL;
            if (ri) {
                im->bpp = ri->format == RRGBAFormat ? 4 : 3; im->w = ri->width; im->h = ri->height;
                size_t sz = (size_t)im->w * (size_t)im->h * (size_t)im->bpp;
                im->px = malloc(sz); if (im->px) memcpy(im->px, ri->data, sz);
                RReleaseImage(ri);
            }
            if (rc) RDestroyContext(rc);
            XCloseDisplay(d);
            if (im->px) return 0;
        }
    }
#endif
    /* ffmpeg: scaled down (the palette needs no more), as PPM on a pipe */
    size_t cap = 320 * 320 * 3 + 64, got = 0; char *b = malloc(cap); if (!b) return -1;
    int r = run((char *const[]){ "ffmpeg", "-loglevel", "error", "-i", (char *)path, "-frames:v", "1", "-vf", "scale=256:256:force_original_aspect_ratio=decrease",
                                 "-f", "image2pipe", "-vcodec", "ppm", "-", NULL }, b, cap, &got, 20000);
    if (!r && !ppm_parse((unsigned char *)b, got, im)) { free(b); return 0; }
    free(b);
    fprintf(stderr, "wmpalette: cannot load %s (%s)\n", path, r == 127 ?
#ifdef HAVE_WRASTER
            "not PPM, no X display for libwraster, and ffmpeg is not installed"
#else
            "not PPM, and ffmpeg is not installed"
#endif
            : "unknown format");
    return -1;
}

/* the picture in WorkspaceBack, when it is a pixmap texture */
static int wallpaper_image(char *out, size_t n) {
    char v[PATH_MAX * 2], it[3][PATH_MAX];
    if (RUN(v, sizeof v, "wdread", "WindowMaker", "WorkspaceBack") || pl_split(v, it, 3) < 2 || !strstr(it[0], "pixmap")) return -1;
    if (it[1][0] == '/') { snprintf(out, n, "%s", it[1]); return 0; }
    if (it[1][0] == '~') { const char *h = getenv("HOME"); snprintf(out, n, "%.2000s%.2000s", h ? h : "", it[1] + 1); return 0; }
    /* relative: Window Maker looks in its PixmapPath; try the usual user folders */
    const char *h = getenv("HOME"), *r = getenv("WMAKER_USER_ROOT");
    char root[PATH_MAX]; if (r && *r) snprintf(root, sizeof root, "%s", r); else snprintf(root, sizeof root, "%s/GNUstep", h ? h : "");
    static const char *const sub[] = { "Library/WindowMaker/Backgrounds", "Library/WindowMaker/Pixmaps", NULL };
    for (int i = 0; sub[i]; i++) { snprintf(out, n, "%.2000s/%s/%.1000s", root, sub[i], it[1]); if (!access(out, R_OK)) return 0; }
    return -1;
}

/* ---------------------------------------------------------------- the style keys */
static const char *const KEYS[] = {
    "FTitleBack", "FTitleColor", "PTitleBack", "PTitleColor", "UTitleBack", "UTitleColor",
    "MenuTitleBack", "MenuTitleColor", "MenuTextBack", "MenuTextColor", "MenuDisabledColor",
    "HighlightColor", "HighlightTextColor", "IconBack", "IconTitleBack", "IconTitleColor", "ResizebarBack",
    "FrameBorderColor", "FrameFocusedBorderColor", "FrameSelectedBorderColor", "ClipTitleColor", "CClipTitleColor",
    "WorkspaceBack", NULL };
/* Window Maker's own defaults (src/defaults.c), used by undo for keys the user file did not have */
static const char *const DEFAULTS[] = {
    "(solid, black)", "white", "(solid, \"#616161\")", "white", "(solid, gray)", "black",
    "(solid, black)", "white", "(solid, gray)", "black", "\"#616161\"",
    "white", "black", "(solid, gray)", "black", "white", "(solid, gray)",
    "black", "black", "white", "black", "\"#454045\"",
    "(solid, black)", NULL };

typedef struct { char key[40]; char val[PATH_MAX + 128]; } KV;

static void mix_hex(unsigned c, char out[16]) { char h[8]; wmpal_hex(c, h); snprintf(out, 16, "\"%s\"", h); }
static void tex2(const char *kind, unsigned a, unsigned b, char *out, size_t n) { char x[8], y[8]; wmpal_hex(a, x); wmpal_hex(b, y); snprintf(out, n, "(%s, \"%s\", \"%s\")", kind, x, y); }
static void tex1(unsigned a, char *out, size_t n) { char x[8]; wmpal_hex(a, x); snprintf(out, n, "(solid, \"%s\")", x); }

/* ---- turning the palette into a theme
 * The palette's roles are picked for contrast; a window manager theme also needs restraint: a calm accent,
 * gradients that only shade, neutral unfocused title bars and a menu body that is nearly grey. So the roles are
 * toned here (saturation capped, lightness kept in a band) and the text colours computed again for the toned ones. */
static void to_hsl(unsigned c, double *h, double *s, double *l) {
    double r = (c >> 16 & 255) / 255.0, g = (c >> 8 & 255) / 255.0, b = (c & 255) / 255.0;
    double mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b), d = mx - mn;
    *l = (mx + mn) / 2; *h = 0; *s = 0;
    if (d < 1e-9) return;
    *s = *l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
    *h = mx == r ? (g - b) / d + (g < b ? 6 : 0) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
    *h /= 6;
}
static double hue2(double p, double q, double t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0 / 6) return p + (q - p) * 6 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
    return p;
}
static unsigned from_hsl(double h, double s, double l) {
    l = l < 0 ? 0 : l > 1 ? 1 : l; s = s < 0 ? 0 : s > 1 ? 1 : s;
    double r = l, g = l, b = l;
    if (s > 1e-9) { double q = l < 0.5 ? l * (1 + s) : l + s - l * s, pp = 2 * l - q; r = hue2(pp, q, h + 1.0 / 3); g = hue2(pp, q, h); b = hue2(pp, q, h - 1.0 / 3); }
    return (unsigned)(r * 255 + 0.5) << 16 | (unsigned)(g * 255 + 0.5) << 8 | (unsigned)(b * 255 + 0.5);
}
static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
/* the colour with its saturation capped and its lightness moved into [lo, hi] */
static unsigned tone(unsigned c, double smax, double lo, double hi) { double h, s, l; to_hsl(c, &h, &s, &l); return from_hsl(h, s > smax ? smax : s, clampd(l, lo, hi)); }
static unsigned shade(unsigned c, double dl) { double h, s, l; to_hsl(c, &h, &s, &l); return from_hsl(h, s, l + dl); }
/* white-ish or black-ish text, whichever reads better on both ends of a gradient */
static unsigned text_on(unsigned a, unsigned b) {
    const unsigned W = 0xf4f4f4, K = 0x161616;
    double w = wmpal_contrast(W, a) < wmpal_contrast(W, b) ? wmpal_contrast(W, a) : wmpal_contrast(W, b);
    double k = wmpal_contrast(K, a) < wmpal_contrast(K, b) ? wmpal_contrast(K, a) : wmpal_contrast(K, b);
    return w >= k ? W : K;
}
/* move c's lightness away from bg until the ratio is met */
static unsigned readable(unsigned c, unsigned bg, double ratio) {
    double h, s, l; to_hsl(c, &h, &s, &l);
    int up = wmpal_luminance(bg) < 0.18;
    for (int i = 0; i < 60 && wmpal_contrast(c, bg) < ratio; i++) { l += up ? 0.015 : -0.015; c = from_hsl(h, s, l); }
    return c;
}

typedef struct {
    unsigned ftop, fbot, ftext;          /* focused title, menu title */
    unsigned ptop, pbot;                 /* owner of the focused window */
    unsigned utop, ubot, utext;          /* unfocused title, resize bar */
    unsigned menu, mtext, mdis;          /* menu body */
    unsigned hi, hitext;                 /* selection */
    unsigned itop, ibot, ititle, ititext;/* icon tiles and their titles */
    unsigned border;
} Theme;

static void make_theme(const WMPalette *p, Theme *t) {
    int d = p->dark;
    unsigned acc = d ? tone(p->accent, 0.45, 0.30, 0.42) : tone(p->accent, 0.45, 0.38, 0.50);
    t->ftop = shade(acc, 0.05); t->fbot = shade(acc, -0.05);
    t->ftext = text_on(t->ftop, t->fbot);
    /* mid-tone accents read poorly with both: move the bar away from the text until it does */
    for (int i = 0; i < 40 && (wmpal_contrast(t->ftext, t->ftop) < 4.5 || wmpal_contrast(t->ftext, t->fbot) < 4.5); i++) {
        double dl = wmpal_luminance(t->ftext) > 0.5 ? -0.015 : 0.015;
        acc = shade(acc, dl); t->ftop = shade(acc, 0.05); t->fbot = shade(acc, -0.05);
    }
    t->ptop = tone(shade(acc, -0.05), 0.28, 0, 1); t->pbot = shade(t->ptop, -0.05);
    unsigned base = d ? tone(p->bg2, 0.10, 0.17, 0.22) : tone(p->bg2, 0.10, 0.84, 0.89);
    t->menu = base;
    t->mtext = readable(d ? 0xe6e6e6 : 0x1e1e1e, base, 7.0);
    t->mdis = readable(d ? tone(base, 0.08, 0.45, 0.45) : tone(base, 0.08, 0.55, 0.55), base, 3.0);
    t->utop = d ? shade(base, 0.10) : shade(base, -0.08); t->ubot = d ? shade(base, 0.05) : shade(base, -0.13);
    t->utext = readable(d ? 0xb4b4b4 : 0x3c3c3c, t->utop, 4.5); t->utext = readable(t->utext, t->ubot, 4.5);
    t->hi = d ? tone(p->accent2, 0.50, 0.42, 0.50) : tone(p->accent2, 0.50, 0.48, 0.58);
    t->hitext = text_on(t->hi, t->hi);
    for (int i = 0; i < 40 && wmpal_contrast(t->hitext, t->hi) < 4.5; i++) t->hi = shade(t->hi, wmpal_luminance(t->hitext) > 0.5 ? -0.015 : 0.015);
    t->itop = shade(base, d ? 0.07 : 0.04); t->ibot = shade(base, d ? -0.05 : -0.08);
    t->ititle = t->fbot; t->ititext = t->ftext;
    t->border = d ? tone(base, 0.10, 0.05, 0.05) : tone(base, 0.10, 0.30, 0.30);
}

/* the key = value pairs; 'wall' is the picture when it is the wallpaper ("" otherwise) */
static int style_for(const WMPalette *p, const char *wall, KV *kv) {
    int n = 0;
    Theme t; make_theme(p, &t);
#define SET(k, ...) do { snprintf(kv[n].key, sizeof kv[n].key, "%s", k); __VA_ARGS__; n++; } while (0)
    SET("FTitleBack", tex2("vgradient", t.ftop, t.fbot, kv[n].val, sizeof kv[n].val));
    SET("FTitleColor", mix_hex(t.ftext, kv[n].val));
    SET("PTitleBack", tex2("vgradient", t.ptop, t.pbot, kv[n].val, sizeof kv[n].val));
    SET("PTitleColor", mix_hex(text_on(t.ptop, t.pbot), kv[n].val));
    SET("UTitleBack", tex2("vgradient", t.utop, t.ubot, kv[n].val, sizeof kv[n].val));
    SET("UTitleColor", mix_hex(t.utext, kv[n].val));
    SET("MenuTitleBack", tex2("vgradient", t.ftop, t.fbot, kv[n].val, sizeof kv[n].val));
    SET("MenuTitleColor", mix_hex(t.ftext, kv[n].val));
    SET("MenuTextBack", tex1(t.menu, kv[n].val, sizeof kv[n].val));
    SET("MenuTextColor", mix_hex(t.mtext, kv[n].val));
    SET("MenuDisabledColor", mix_hex(t.mdis, kv[n].val));
    SET("HighlightColor", mix_hex(t.hi, kv[n].val));
    SET("HighlightTextColor", mix_hex(t.hitext, kv[n].val));
    SET("IconBack", tex2("dgradient", t.itop, t.ibot, kv[n].val, sizeof kv[n].val));
    SET("IconTitleBack", mix_hex(t.ititle, kv[n].val));
    SET("IconTitleColor", mix_hex(t.ititext, kv[n].val));
    SET("ResizebarBack", tex1(t.ubot, kv[n].val, sizeof kv[n].val));
    SET("FrameBorderColor", mix_hex(t.border, kv[n].val));
    SET("FrameFocusedBorderColor", mix_hex(t.border, kv[n].val));
    SET("FrameSelectedBorderColor", mix_hex(t.hi, kv[n].val));
    SET("ClipTitleColor", mix_hex(readable(t.mtext, t.itop, 4.5), kv[n].val));
    SET("CClipTitleColor", mix_hex(readable(t.mdis, t.itop, 3.0), kv[n].val));
    /* the workspace: keep the picture and its mode, the palette's background shows around it; no picture = a gradient */
    {
        char cur[PATH_MAX * 2], it[3][PATH_MAX], bg[8]; wmpal_hex(p->bg, bg);
        int ni = RUN(cur, sizeof cur, "wdread", "WindowMaker", "WorkspaceBack") ? 0 : pl_split(cur, it, 3);
        if (ni >= 2 && strstr(it[0], "pixmap")) {
            char q[PATH_MAX + 8]; pl_quote(it[1], q, sizeof q);
            SET("WorkspaceBack", snprintf(kv[n].val, sizeof kv[n].val, "(%.30s, %.4000s, \"%s\")", it[0], q, bg));
        } else if (*wall) {
            char q[PATH_MAX + 8]; pl_quote(wall, q, sizeof q);
            SET("WorkspaceBack", snprintf(kv[n].val, sizeof kv[n].val, "(fpixmap, %s, \"%s\")", q, bg));
        } else SET("WorkspaceBack", tex2("vgradient", t.menu, p->bg, kv[n].val, sizeof kv[n].val));
    }
#undef SET
    return n;
}

static int wdwrite(const char *key, const char *val) {
    if (dry) { printf("wdwrite WindowMaker %s '%s'\n", key, val); return 0; }
    int r = RUN(NULL, 0, "wdwrite", "WindowMaker", (char *)key, (char *)val);
    if (r == 127) { fputs("wmpalette: wdwrite not found (it comes with Window Maker)\n", stderr); return -1; }
    if (r) { fprintf(stderr, "wmpalette: wdwrite failed for %s\n", key); return -1; }
    return 0;
}

/* $WMAKER_USER_ROOT (or ~/GNUstep)/Library/WindowMaker/Styles/NAME.style */
static void style_path(const char *name, char *out, size_t n) {
    const char *r = getenv("WMAKER_USER_ROOT"), *h = getenv("HOME");
    char root[PATH_MAX]; if (r && *r) snprintf(root, sizeof root, "%s", r); else snprintf(root, sizeof root, "%s/GNUstep", h ? h : "");
    snprintf(out, n, "%.3000s/Library/WindowMaker/Styles/%.200s.style", root, name);
}
static int mkdir_p(const char *path);
/* Write the theme as a Window Maker style (it then shows up in the Styles menu like any theme) and apply it with
 * setstyle, all keys in one change. Without setstyle, or when it fails, every key goes through wdwrite.
 * WorkspaceBack is not part of the style (the picture belongs to the wallpaper, not the theme). */
static int apply_style(const KV *kv, int n, const char *name, const char *src, char *path, size_t pn) {
    style_path(name, path, pn);
    int rc = 0;
    if (dry) { for (int i = 0; i < n; i++) printf("wdwrite WindowMaker %s '%s'\n", kv[i].key, kv[i].val); printf("style: %s\n", path); return 0; }
    char dir[PATH_MAX]; snprintf(dir, sizeof dir, "%s", path); char *sl = strrchr(dir, '/'); if (sl) *sl = 0;
    int have_file = 0;
    if (!mkdir_p(dir)) {
        char tmp[PATH_MAX + 8]; snprintf(tmp, sizeof tmp, "%s.new", path);
        FILE *f = fopen(tmp, "w");
        if (f) {
            fprintf(f, "/* Window Maker style made by wmpalette from %s */\n{\n", src);
            for (int i = 0; i < n; i++) if (strcmp(kv[i].key, "WorkspaceBack")) fprintf(f, "  %s = %s;\n", kv[i].key, kv[i].val);
            fputs("}\n", f);
            have_file = !fclose(f) && !rename(tmp, path);
            if (!have_file) unlink(tmp);
        }
    }
    if (!have_file) fprintf(stderr, "wmpalette: could not save %s; applying the keys one by one\n", path);
    int done = have_file && !RUN(NULL, 0, "setstyle", "--no-fonts", path);
    for (int i = 0; i < n; i++)
        if (!done || !strcmp(kv[i].key, "WorkspaceBack")) if (wdwrite(kv[i].key, kv[i].val)) { rc = 1; if (i == 0) break; }
    return rc;
}

static void state_dir(char *out, size_t n) {
    const char *x = getenv("XDG_STATE_HOME"), *h = getenv("HOME");
    if (x && *x == '/') snprintf(out, n, "%s/wm-desktop", x); else snprintf(out, n, "%s/.local/state/wm-desktop", h ? h : "/tmp");
}
static int mkdir_p(const char *path) {
    char b[PATH_MAX]; snprintf(b, sizeof b, "%s", path);
    for (char *p = b + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(b, 0755); *p = '/'; }
    return mkdir(b, 0755) && errno != EEXIST ? -1 : 0;
}
static void undo_path(char *out, size_t n) { char d[PATH_MAX]; state_dir(d, sizeof d); snprintf(out, n, "%.*s/palette-undo", (int)(n > 16 ? n - 16 : 0), d); }

/* save the current values once; later applies keep the first backup (the style from before any palette) */
static int backup(void) {
    char up[PATH_MAX], d[PATH_MAX]; undo_path(up, sizeof up);
    if (!access(up, F_OK) || dry) return 0;
    state_dir(d, sizeof d); mkdir_p(d);
    char tmp[PATH_MAX + 8]; snprintf(tmp, sizeof tmp, "%s.new", up);
    FILE *f = fopen(tmp, "w"); if (!f) { fprintf(stderr, "wmpalette: cannot write %s: %s\n", tmp, strerror(errno)); return -1; }
    fputs("# Window Maker style before wmpalette; `wmpalette undo` restores it. Empty = was not set.\n", f);
    for (int i = 0; KEYS[i]; i++) {
        char v[PATH_MAX * 2];
        int r = RUN(v, sizeof v, "wdread", "WindowMaker", (char *)KEYS[i]);
        if (r == 127) { fclose(f); unlink(tmp); fputs("wmpalette: wdread not found (it comes with Window Maker)\n", stderr); return -1; }
        if (r) v[0] = 0;
        for (char *c = v; *c; c++) if (*c == '\n' || *c == '\t') *c = ' ';
        size_t l = strlen(v); while (l && v[l - 1] == ' ') v[--l] = 0;
        fprintf(f, "%s\t%s\n", KEYS[i], v);
    }
    if (fclose(f) || rename(tmp, up)) { unlink(tmp); return -1; }
    return 0;
}

/* ---------------------------------------------------------------- Alacritty */
static void alacritty_dir(char *out, size_t n) {
    const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    if (x && *x == '/') snprintf(out, n, "%s/alacritty", x); else snprintf(out, n, "%s/.config/alacritty", h ? h : "");
}
static void alacritty_toml(const WMPalette *p, const char *src, FILE *f) {
    static const char *const nm[8] = { "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white" };
    char a[8], b[8];
    fprintf(f, "# Written by wmpalette%s%s. `wmpalette undo` removes it; edits are lost on the next apply.\n", *src ? " from " : "", src);
    wmpal_hex(p->bg, a); wmpal_hex(p->fg, b);
    fprintf(f, "[colors.primary]\nbackground = \"%s\"\nforeground = \"%s\"\n\n", a, b);
    wmpal_hex(p->bg, a); wmpal_hex(p->accent, b);
    fprintf(f, "[colors.cursor]\ntext = \"%s\"\ncursor = \"%s\"\n\n", a, b);
    wmpal_hex(p->accent2_text, a); wmpal_hex(p->accent2, b);
    fprintf(f, "[colors.selection]\ntext = \"%s\"\nbackground = \"%s\"\n\n", a, b);
    for (int set = 0; set < 2; set++) {
        fprintf(f, "[colors.%s]\n", set ? "bright" : "normal");
        for (int i = 0; i < 8; i++) { wmpal_hex(p->ansi[set * 8 + i], a); fprintf(f, "%s = \"%s\"\n", nm[i], a); }
        if (!set) fputc('\n', f);
    }
}
static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 0 || n > 4 << 20) { fclose(f); return NULL; }
    char *b = malloc((size_t)n + 1); if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)n, f); fclose(f); b[got] = 0;
    return b;
}
static int write_file(const char *path, const char *data) {
    char tmp[PATH_MAX + 8]; snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "w"); if (!f) return -1;
    fputs(data, f);
    if (fclose(f) || rename(tmp, path)) { unlink(tmp); return -1; }
    return 0;
}
/* "\n[general]" style table header at the start of a line */
static char *find_table(char *s, const char *name) {
    size_t nl = strlen(name);
    for (char *p = s; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        char *q = p; while (*q == ' ' || *q == '\t') q++;
        if (*q == '[' && q[1] != '[') { q++; while (*q == ' ') q++; if (!strncmp(q, name, nl)) { char *e = q + nl; while (*e == ' ') e++; if (*e == ']') return p; } }
    }
    return NULL;
}
/* the start of a line "import = [" (top level or in [general]), or NULL */
static char *find_import(char *s) {
    for (char *p = s; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        char *q = p; while (*q == ' ' || *q == '\t') q++;
        if (!strncmp(q, "import", 6)) { q += 6; while (*q == ' ') q++; if (*q == '=') { q++; while (*q == ' ') q++; if (*q == '[') return q; } }
    }
    return NULL;
}
/* write wm-palette.toml and make alacritty.toml import it (once). 0 on success. */
static int apply_alacritty(const WMPalette *p, const char *src) {
    char dir[PATH_MAX], pal[PATH_MAX + 32], cfgf[PATH_MAX + 32], yml[PATH_MAX + 32];
    alacritty_dir(dir, sizeof dir);
    snprintf(pal, sizeof pal, "%s/wm-palette.toml", dir); snprintf(cfgf, sizeof cfgf, "%s/alacritty.toml", dir); snprintf(yml, sizeof yml, "%s/alacritty.yml", dir);
    if (access(cfgf, F_OK) && !access(yml, F_OK)) {
        fprintf(stderr, "wmpalette: Alacritty uses %s here; run `alacritty migrate` first (imports need alacritty.toml). Not changed.\n", yml);
        return -1;
    }
    if (dry) { printf("would write %s and import it from %s\n", pal, cfgf); return 0; }
    if (mkdir_p(dir)) { fprintf(stderr, "wmpalette: cannot create %s\n", dir); return -1; }
    char tmp[PATH_MAX + 40]; snprintf(tmp, sizeof tmp, "%s.new", pal);
    FILE *f = fopen(tmp, "w"); if (!f) { fprintf(stderr, "wmpalette: cannot write %s: %s\n", tmp, strerror(errno)); return -1; }
    alacritty_toml(p, src, f);
    if (fclose(f) || rename(tmp, pal)) { unlink(tmp); return -1; }

    char *s = slurp(cfgf); if (!s) s = strdup("");
    if (!s) return -1;
    if (strstr(s, pal)) { free(s); goto done; }                   /* already imported */
    char bak[PATH_MAX + 48]; snprintf(bak, sizeof bak, "%s.wm-palette.bak", cfgf);
    if (*s && access(bak, F_OK)) write_file(bak, s);
    size_t need = strlen(s) + strlen(pal) * 2 + 128; char *o = malloc(need); if (!o) { free(s); return -1; }
    char *imp = find_import(s), *gen = find_table(s, "general");
    if (imp) {                                                     /* an import list already: ours goes first, theirs win */
        size_t at = (size_t)(imp - s) + 1;
        snprintf(o, need, "%.*s\"%s\", %s", (int)at, s, pal, s + at);
    } else if (gen) {                                              /* right under [general] */
        char *eol = strchr(gen, '\n'); size_t at = eol ? (size_t)(eol - s) + 1 : strlen(s);
        snprintf(o, need, "%.*s%simport = [\"%s\"]  # wmpalette\n%s", (int)at, s, eol ? "" : "\n", pal, s + at);
    } else {                                                       /* a new table at the end is valid TOML anywhere */
        size_t l = strlen(s);
        snprintf(o, need, "%s%s[general]\nimport = [\"%s\"]  # wmpalette\n", s, l && s[l - 1] != '\n' ? "\n\n" : l ? "\n" : "", pal);
    }
    int r = write_file(cfgf, o);
    if (r) fprintf(stderr, "wmpalette: cannot write %s\n", cfgf);
    /* colours in alacritty.toml itself override imported ones */
    if (!r && (find_table(s, "colors") || strstr(s, "[colors.")))
        fprintf(stderr, "wmpalette: note: %s sets its own [colors], which win over the palette; remove them to see it\n", cfgf);
    free(o); free(s);
    if (r) return -1;
done:
    if (!quiet) printf("Alacritty: %s (open terminals update by themselves)\n", pal);
    return 0;
}
static void undo_alacritty(void) {
    char dir[PATH_MAX], pal[PATH_MAX + 32], cfgf[PATH_MAX + 32];
    alacritty_dir(dir, sizeof dir);
    snprintf(pal, sizeof pal, "%s/wm-palette.toml", dir); snprintf(cfgf, sizeof cfgf, "%s/alacritty.toml", dir);
    char *s = slurp(cfgf);
    if (s && strstr(s, pal)) {
        size_t need = strlen(s) + 1; char *o = malloc(need); size_t k = 0;
        if (o) {
            for (char *line = s; *line; ) {
                char *eol = strchr(line, '\n'); size_t len = eol ? (size_t)(eol - line) + 1 : strlen(line);
                char tmp[PATH_MAX * 2]; snprintf(tmp, sizeof tmp, "%.*s", (int)len, line);
                if (strstr(tmp, pal) && strstr(tmp, "# wmpalette")) { line += len; continue; }   /* a line we added */
                char pat[PATH_MAX + 48]; snprintf(pat, sizeof pat, "\"%s\", ", pal);
                char *hit = strstr(tmp, pat);
                if (hit) { memmove(hit, hit + strlen(pat), strlen(hit + strlen(pat)) + 1); }      /* ours in their list */
                memcpy(o + k, tmp, strlen(tmp)); k += strlen(tmp);
                line += len;
            }
            o[k] = 0;
            if (write_file(cfgf, o)) fprintf(stderr, "wmpalette: cannot write %s\n", cfgf);
            free(o);
        }
    }
    free(s);
    unlink(pal);
}

/* ---------------------------------------------------------------- output */
static void print_palette(const WMPalette *p) {
    struct { const char *name; unsigned c; } r[] = {
        { "background", p->bg }, { "background2", p->bg2 }, { "surface", p->surface }, { "foreground", p->fg }, { "muted", p->muted },
        { "accent", p->accent }, { "accent_dark", p->accent_dark }, { "accent_text", p->accent_text }, { "accent2", p->accent2 }, { "accent2_text", p->accent2_text } };
    char h[8];
    printf("mode         %s\n", p->dark ? "dark" : "light");
    for (size_t i = 0; i < sizeof r / sizeof *r; i++) { wmpal_hex(r[i].c, h); printf("%-12s %s\n", r[i].name, h); }
    for (int i = 0; i < 16; i++) { wmpal_hex(p->ansi[i], h); printf("color%-7d %s\n", i, h); }
    for (int i = 0; i < p->ndom; i++) { wmpal_hex(p->dom[i], h); printf("dominant%-4d %s %4.1f%%\n", i, h, p->share[i] * 100); }
}
static void swatch(unsigned c, const char *label, unsigned text) {
    printf("\x1b[48;2;%u;%u;%um\x1b[38;2;%u;%u;%um %-14s\x1b[0m", c >> 16 & 255, c >> 8 & 255, c & 255, text >> 16 & 255, text >> 8 & 255, text & 255, label);
}
static void show_palette(const WMPalette *p) {
    char h[8];
    swatch(p->accent, "title", p->accent_text); swatch(p->accent_dark, "title end", p->accent_text); swatch(p->accent2, "highlight", p->accent2_text); putchar('\n');
    swatch(p->bg2, "menu", p->fg); swatch(p->bg2, "disabled", p->muted); swatch(p->surface, "unfocused", p->fg); putchar('\n');
    swatch(p->bg, "background", p->fg); wmpal_hex(p->bg, h); printf("  %s %s\n", p->dark ? "dark" : "light", h);
    for (int set = 0; set < 2; set++) {
        for (int i = 0; i < 8; i++) { char l[8]; snprintf(l, sizeof l, "%d", set * 8 + i); printf("\x1b[48;2;%u;%u;%um\x1b[38;2;%u;%u;%um %-4s\x1b[0m", p->bg >> 16 & 255, p->bg >> 8 & 255, p->bg & 255,
                                                                                         p->ansi[set * 8 + i] >> 16 & 255, p->ansi[set * 8 + i] >> 8 & 255, p->ansi[set * 8 + i] & 255, l); }
        putchar('\n');
    }
    printf("picture:"); for (int i = 0; i < p->ndom; i++) printf(" \x1b[48;2;%u;%u;%um    \x1b[0m", p->dom[i] >> 16 & 255, p->dom[i] >> 8 & 255, p->dom[i] & 255); putchar('\n');
}
static int export_palette(const WMPalette *p, const char *fmt, const char *src) {
    char h[8];
    struct { const char *name; unsigned c; } r[] = {
        { "background", p->bg }, { "background2", p->bg2 }, { "surface", p->surface }, { "foreground", p->fg }, { "muted", p->muted },
        { "accent", p->accent }, { "accent_dark", p->accent_dark }, { "accent_text", p->accent_text }, { "accent2", p->accent2 }, { "accent2_text", p->accent2_text } };
    size_t nr = sizeof r / sizeof *r;
    if (!strcmp(fmt, "json")) {
        printf("{\n  \"mode\": \"%s\",\n", p->dark ? "dark" : "light");
        for (size_t i = 0; i < nr; i++) { wmpal_hex(r[i].c, h); printf("  \"%s\": \"%s\",\n", r[i].name, h); }
        printf("  \"ansi\": ["); for (int i = 0; i < 16; i++) { wmpal_hex(p->ansi[i], h); printf("%s\"%s\"", i ? ", " : "", h); } printf("],\n");
        printf("  \"dominant\": ["); for (int i = 0; i < p->ndom; i++) { wmpal_hex(p->dom[i], h); printf("%s{\"color\": \"%s\", \"share\": %.4f}", i ? ", " : "", h, p->share[i]); } printf("]\n}\n");
    } else if (!strcmp(fmt, "xresources")) {
        wmpal_hex(p->bg, h); printf("*background: %s\n", h); wmpal_hex(p->fg, h); printf("*foreground: %s\n", h);
        wmpal_hex(p->accent, h); printf("*cursorColor: %s\n", h);
        for (int i = 0; i < 16; i++) { wmpal_hex(p->ansi[i], h); printf("*color%d: %s\n", i, h); }
    } else if (!strcmp(fmt, "css")) {
        printf(":root {\n");
        for (size_t i = 0; i < nr; i++) { wmpal_hex(r[i].c, h); char n[32]; snprintf(n, sizeof n, "%s", r[i].name); for (char *c = n; *c; c++) if (*c == '_') *c = '-'; printf("  --wm-%s: %s;\n", n, h); }
        for (int i = 0; i < 16; i++) { wmpal_hex(p->ansi[i], h); printf("  --wm-color%d: %s;\n", i, h); }
        printf("}\n");
    } else if (!strcmp(fmt, "alacritty")) alacritty_toml(p, src, stdout);
    else { fprintf(stderr, "wmpalette: unknown format %s (json, xresources, css, alacritty)\n", fmt); return 2; }
    return 0;
}

/* ---------------------------------------------------------------- commands */
/* The picture belongs to the wallpaper, not to the theme: undo must not bring back an older wallpaper (the one that
 * was set when the first apply saved its backup) while a newer one is showing. When a picture is in WorkspaceBack now,
 * keep it and its mode and take only the colour around it from the saved value. 1 and 'out' filled, or 0 (restore as saved). */
static int keep_picture(const char *saved, char *out, size_t n) {
    char cur[PATH_MAX * 2], it[3][PATH_MAX], old[3][PATH_MAX];
    if (RUN(cur, sizeof cur, "wdread", "WindowMaker", "WorkspaceBack") || pl_split(cur, it, 3) < 2 || !strstr(it[0], "pixmap")) return 0;
    int no = pl_split(saved, old, 3);
    const char *color = "black";
    if (no >= 3 && strstr(old[0], "pixmap") && old[2][0]) color = old[2];             /* (xpixmap, "file", colour) */
    else if (no >= 2 && !strstr(old[0], "pixmap") && old[1][0]) color = old[1];       /* (solid, colour), or a gradient's first colour */
    char qp[PATH_MAX + 8], qc[PATH_MAX + 8];
    pl_quote(it[1], qp, sizeof qp); pl_quote(color, qc, sizeof qc);
    snprintf(out, n, "(%.30s, %s, %s)", it[0], qp, qc);
    return 1;
}

static int cmd_undo(void) {
    char up[PATH_MAX]; undo_path(up, sizeof up);
    FILE *f = fopen(up, "r");
    undo_alacritty();
    if (!f) { if (!quiet) puts("nothing to undo"); return 0; }
    char line[PATH_MAX * 2]; int rc = 0, n = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        line[strcspn(line, "\n")] = 0;
        char *tab = strchr(line, '\t'); if (!tab) continue;
        *tab = 0; const char *key = line, *val = tab + 1;
        if (!*val) for (int i = 0; KEYS[i]; i++) if (!strcmp(KEYS[i], key)) val = DEFAULTS[i];
        if (!*val) continue;
        char kept[PATH_MAX * 2 + 128];
        if (!strcmp(key, "WorkspaceBack") && keep_picture(val, kept, sizeof kept)) val = kept;
        if (wdwrite(key, val)) rc = 1; else n++;
    }
    fclose(f);
    if (!rc && !dry) unlink(up);
    if (!quiet) printf("Window Maker style restored (%d keys)\n", n);
    return rc;
}

static int want_terminal(int flag) {
    if (flag >= 0) return flag;
    char t[16]; snprintf(t, sizeof t, "%s", wmconfig_get("palette_terminal", "ask"));
    if (!strcmp(t, "always")) return 1;
    if (!strcmp(t, "never")) return 0;
    char dir[PATH_MAX]; alacritty_dir(dir, sizeof dir);
    if (!in_path("alacritty") && access(dir, F_OK)) return 0;     /* no Alacritty here: nothing to ask */
    if (!isatty(0) || !isatty(1)) { if (!quiet) puts("(run `wmpalette apply --terminal` to restyle Alacritty too)"); return 0; }
    printf("Make Alacritty match? [y/N] "); fflush(stdout);
    char a[16]; if (!fgets(a, sizeof a, stdin)) return 0;
    return a[0] == 'y' || a[0] == 'Y';
}

static void usage(FILE *f) {
    fputs("usage: wmpalette [apply] [IMAGE]                 restyle Window Maker from IMAGE (default: the wallpaper)\n"
          "       wmpalette print|show [IMAGE]             the palette as text / as colour swatches\n"
          "       wmpalette export json|xresources|css|alacritty [IMAGE]\n"
          "       wmpalette undo                           the style from before the first apply\n"
          "options: --dark --light  --terminal --no-terminal -y  --name STYLE (default Wallpaper)  -n (dry run)  -q\n", f);
}

int main(int argc, char **argv) {
    WMPalMode mode = WMPAL_AUTO; int term = -1, mode_set = 0;
    const char *style_name = "Wallpaper";
    const char *pos[4]; int np = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--dark")) { mode = WMPAL_DARK; mode_set = 1; }
        else if (!strcmp(a, "--light")) { mode = WMPAL_LIGHT; mode_set = 1; }
        else if (!strcmp(a, "--terminal") || !strcmp(a, "-y") || !strcmp(a, "--yes")) term = 1;
        else if (!strcmp(a, "--no-terminal")) term = 0;
        else if (!strcmp(a, "-n") || !strcmp(a, "--dry-run")) dry = 1;
        else if (!strcmp(a, "--name") && i + 1 < argc) { style_name = argv[++i]; if (!*style_name || strchr(style_name, '/') || style_name[0] == '.') { fputs("wmpalette: --name takes a plain name\n", stderr); return 2; } }
        else if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(stdout); return 0; }
        else if (!strcmp(a, "--")) { while (++i < argc && np < 4) pos[np++] = argv[i]; }
        else if (a[0] == '-' && a[1]) { usage(stderr); return 2; }
        else if (np < 4) pos[np++] = a;
        else { usage(stderr); return 2; }
    }
    if (!mode_set) { const char *m = wmconfig_get("palette_mode", "auto"); mode = !strcmp(m, "dark") ? WMPAL_DARK : !strcmp(m, "light") ? WMPAL_LIGHT : WMPAL_AUTO; }
    const char *cmd = "apply"; int k = 0;
    if (np && (!strcmp(pos[0], "apply") || !strcmp(pos[0], "print") || !strcmp(pos[0], "show") || !strcmp(pos[0], "export") || !strcmp(pos[0], "undo"))) cmd = pos[k++];
    if (!strcmp(cmd, "undo")) { if (np - k) { usage(stderr); return 2; } return cmd_undo(); }
    const char *fmt = NULL;
    if (!strcmp(cmd, "export")) { if (k >= np) { usage(stderr); return 2; } fmt = pos[k++]; }
    if (np - k > 1) { usage(stderr); return 2; }

    char img[PATH_MAX]; int is_wall = 0;
    if (k < np) snprintf(img, sizeof img, "%s", pos[k]);
    else if (!wallpaper_image(img, sizeof img)) is_wall = 1;
    else { fputs("wmpalette: Window Maker's WorkspaceBack has no picture; name an image (wmpalette apply ~/Pictures/x.jpg)\n", stderr); return 1; }
    if (!is_wall) { char w[PATH_MAX], a[PATH_MAX], b[PATH_MAX]; if (!wallpaper_image(w, sizeof w) && realpath(w, a) && realpath(img, b) && !strcmp(a, b)) is_wall = 1; }

    Img im; if (load_image(img, &im)) return 1;
    WMPalette p; int r = wmpal_from_rgb(im.px, im.w, im.h, im.bpp, im.w * im.bpp, mode, &p);
    free(im.px);
    if (r) { fprintf(stderr, "wmpalette: %s has no usable pixels\n", img); return 1; }

    if (!strcmp(cmd, "print")) { print_palette(&p); return 0; }
    if (!strcmp(cmd, "show")) { show_palette(&p); return 0; }
    if (fmt) return export_palette(&p, fmt, img);

    /* apply */
    char abs[PATH_MAX]; if (!realpath(img, abs)) snprintf(abs, sizeof abs, "%s", img);
    if (backup()) return 1;
    KV kv[32]; int n = style_for(&p, is_wall ? abs : "", kv), rc = 0;
    char sp[PATH_MAX];
    if (apply_style(kv, n, style_name, img, sp, sizeof sp)) return 1;
    if (!quiet && !dry) printf("Window Maker restyled from %s (%s, %d keys); theme saved as %s. Undo: wmpalette undo\n", img, p.dark ? "dark" : "light", n, sp);
    if (want_terminal(term) && apply_alacritty(&p, abs)) rc = 1;
    return rc;
}
