#define _POSIX_C_SOURCE 200809L
/* wmdock - Dock helper: knows which registry app each running window belongs to.
 *
 *   wmdock list                 running windows: wid, class, app id, icon, title (tab separated)
 *   wmdock watch                same, as a stream of "open"/"close" lines (flushed per event)
 *   wmdock state ID...          WMState "Dock" Applications entries for the given app ids
 *   wmdock attrs [--always]     WMWindowAttributes snippet that gives every app an icon (theme icon, rendered
 *                               SVG, or a generated tile). Window Maker uses it when the window supplies none;
 *                               --always adds AlwaysUserIcon = Yes so it is used even then.
 *   wmdock apply-icons [--dry-run] [--always]
 *                               merge those icon entries into ~/GNUstep/Defaults/WMWindowAttributes: backup
 *                               first, existing entries never touched, refuses a file it cannot parse.
 *   wmdock adopt [--once] [--dry-run]
 *                               make windows Window Maker cannot launch dockable: a window without WM_COMMAND
 *                               gets its app's command (Flatpak sandboxes resolved through /proc), and one
 *                               without an icon of its own gets an icon entry for its exact instance.Class.
 *                               Stays running and handles new windows; --once does the current ones only.
 *
 * Needs only an EWMH window manager (Window Maker provides _NET_CLIENT_LIST). */
#include "../../core/applications/wmapps.h"
#include "../../core/applications/wmicons.h"
#include "../../core/applications/wmmenu.h"
#include "../../core/configuration/wmconfig.h"
#include "../../core/theme/wmtheme.h"
#include <ctype.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct { Window w; char instance[128], cls[128], title[256]; } Win;

static Display *dpy;
static int ignore_x_error(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }   /* windows vanish */

static char *prop_utf8(Window w, Atom prop) {
    Atom type, utf8 = XInternAtom(dpy, "UTF8_STRING", False); int fmt; unsigned long n, after; unsigned char *data = NULL;
    if (XGetWindowProperty(dpy, w, prop, 0, 256, False, utf8, &type, &fmt, &n, &after, &data) != Success || !data) return NULL;
    char *r = strdup((char *)data); XFree(data); return r;
}

static void fill(Win *x, Window w) {
    memset(x, 0, sizeof *x); x->w = w;
    XClassHint ch;
    if (XGetClassHint(dpy, w, &ch)) {
        if (ch.res_name) snprintf(x->instance, sizeof x->instance, "%s", ch.res_name);
        if (ch.res_class) snprintf(x->cls, sizeof x->cls, "%s", ch.res_class);
        XFree(ch.res_name); XFree(ch.res_class);
    }
    char *t = prop_utf8(w, XInternAtom(dpy, "_NET_WM_NAME", False));
    if (!t) { char *n = NULL; if (XFetchName(dpy, w, &n) && n) { t = strdup(n); XFree(n); } }
    if (t) { snprintf(x->title, sizeof x->title, "%s", t); free(t); }
    for (char *p = x->title; *p; p++) if (*p == '\t' || *p == '\n') *p = ' ';
}

static int clients(Win **out) {
    Atom a = XInternAtom(dpy, "_NET_CLIENT_LIST", False), type; int fmt; unsigned long n = 0, after; unsigned char *data = NULL;
    *out = NULL;
    if (XGetWindowProperty(dpy, DefaultRootWindow(dpy), a, 0, 4096, False, XA_WINDOW, &type, &fmt, &n, &after, &data) != Success || !data) return 0;
    Win *v = calloc(n ? n : 1, sizeof *v);
    for (unsigned long i = 0; i < n; i++) fill(&v[i], ((Window *)data)[i]);
    XFree(data); *out = v; return (int)n;
}

/* Window -> registry app: matching lives in WMApps so every component agrees. */
static const WMApp *match(const WMAppRegistry *r, const Win *w) { return wmapps_match_window(r, w->instance, w->cls); }

static int icon_size(void) { int n = atoi(wmconfig_get("icon_size", "64")); return n >= 16 && n <= 256 ? n : 64; }

static void print_win(const char *prefix, const WMAppRegistry *r, const Win *w) {
    const WMApp *a = match(r, w); char icon[4096] = "";
    if (a) wmicons_for_app(a, icon_size(), icon, sizeof icon, NULL);
    printf("%s0x%lx\t%s\t%s\t%s\t%s\n", prefix, w->w, w->cls, a ? a->id : "-", icon[0] ? icon : "-", w->title);
}

static void pq(const char *s) { putchar('"'); for (; *s; s++) { if (*s == '"' || *s == '\\') putchar('\\'); putchar(*s); } putchar('"'); }

static char *cap_class(const char *s) {     /* "gnome-calculator" -> "Gnome-calculator": WM's usual instance.Class shape */
    char *r = strdup(s); if (r && r[0] >= 'a' && r[0] <= 'z') r[0] -= 32; return r;
}

static char *slurp_file(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    size_t cap = 4096, n = 0; char *b = malloc(cap);
    for (size_t k; b && (k = fread(b + n, 1, cap - n - 1, f)) > 0;) { n += k; if (n + 1 >= cap) { cap *= 2; b = realloc(b, cap); } }
    fclose(f); if (!b) return NULL;
    b[n] = 0; return b;
}

static void pqf(FILE *o, const char *s) { fputc('"', o); for (; *s; s++) { if (*s == '"' || *s == '\\') fputc('\\', o); fputc(*s, o); } fputc('"', o); }

/* Window Maker window name "instance.Class" for an app (same guess `state` and `attrs` use). */
static void app_key(const WMApp *a, char *name, size_t n) {
    char b[256]; const char *inst = a->wm_class[0] ? a->wm_class : wmapps_bin(a, b, sizeof b);
    char *cls = cap_class(a->wm_class[0] ? a->wm_class : inst);
    snprintf(name, n, "%s.%s", inst, cls); free(cls);
}

static int attrs_path(char *path, size_t n) {
    const char *over = getenv("WMDOCK_ATTRS_FILE");
    if (over && *over) { snprintf(path, n, "%s", over); return 1; }
    if (wmtheme_defaults_path("WMWindowAttributes", path, n)) return 1;
    fputs("wmdock: no HOME; set WMAKER_USER_ROOT\n", stderr); return 0;
}

/* Check that 'old' (the file's text, may be NULL) is a plist dict we can append to. Sets *tail (end of the
 * last entry) and *close (the final '}'), or both NULL for a missing/blank file. 0 ok, 1 refused (message printed). */
static int attrs_check(const char *path, const char *old, const char **tail, const char **close) {
    *tail = *close = NULL;
    int blank = 1;
    for (const char *p = old; p && *p; p++) if (!isspace((unsigned char)*p)) { blank = 0; break; }
    if (!old || blank) return 0;
    const char *p = old; while (isspace((unsigned char)*p)) p++;
    const char *c = strrchr(old, '}');
    if (*p != '{' || !c) { fprintf(stderr, "wmdock: %s is not a { ... } dictionary; not touching it\n", path); return 1; }
    const char *t = c; while (t > old && isspace((unsigned char)t[-1])) t--;
    if (t == old || (t[-1] != ';' && t[-1] != '{')) {
        fprintf(stderr, "wmdock: %s does not end in an entry I understand; not touching it\n", path); return 1;
    }
    *tail = t; *close = c; return 0;
}

/* Write old + 'ent' (lines of entries) to 'path' atomically. With 'backup' the old file is first copied to
 * <path>.bak-<time>, whose name goes to 'bak'. 0 ok, 1 failed (message printed, nothing changed). */
static int attrs_write(const char *path, const char *old, const char *tail, const char *close, const char *ent,
                       int backup, char *bak, size_t baklen) {
    char tmp[4200]; snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    if (bak) bak[0] = 0;
    if (old && backup && bak) {
        char ts[32]; time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm); strftime(ts, sizeof ts, "%Y%m%d%H%M%S", &tm);
        snprintf(bak, baklen, "%s.bak-%s", path, ts);
        FILE *b = fopen(bak, "wb");
        if (!b || fputs(old, b) == EOF || fclose(b)) { fprintf(stderr, "wmdock: cannot write backup %s; nothing changed\n", bak); return 1; }
    }
    FILE *o = fopen(tmp, "wb"); int ok = o != NULL;
    if (ok && !tail) ok = fputs("{\n", o) != EOF && fputs(ent, o) != EOF && fputs("}\n", o) != EOF;
    else if (ok) ok = fwrite(old, 1, (size_t)(tail - old), o) == (size_t)(tail - old) && fputc('\n', o) != EOF && fputs(ent, o) != EOF && fputs(close, o) != EOF;
    if (!ok || (o && fclose(o)) || rename(tmp, path)) {
        fprintf(stderr, "wmdock: cannot write %s (does its directory exist?); nothing changed\n", path);
        unlink(tmp); return 1;
    }
    return 0;
}

/* Is there already an entry named 'key' (quoted or bare) in the attributes text? Window Maker compares
 * entry names without regard to case: "thunar.Thunar" and "Thunar.Thunar" are one entry to it, and a
 * second spelling silently replaces the first. So any entry whose name differs only in case counts. */
static int key_present(const char *text, const char *key) {
    size_t kl = strlen(key);
    if (!text || !kl) return 0;
    for (const char *p = text; *p; p++) {
        if (strncasecmp(p, key, kl)) continue;
        const char *b = p, *e = p + kl;
        if (b > text && b[-1] == '"' && *e == '"') { b--; e++; }
        else if (b > text && !isspace((unsigned char)b[-1]) && b[-1] != '{' && b[-1] != ';') continue;
        while (isspace((unsigned char)*e)) e++;
        if (*e == '=' && (b == text || isspace((unsigned char)b[-1]) || b[-1] == '{' || b[-1] == ';')) return 1;
    }
    return 0;
}

/* Merge an Icon entry for every app into WMWindowAttributes. Existing entries (whatever their case) are
 * never touched or replaced; the old file is copied to WMWindowAttributes.bak-<time> first. Returns 0 on success.
 * (Design and file-safety checks adapted from the user's parallel implementation.) */
static int apply_icons(const WMAppRegistry *r, int dry, int always) {
    char path[4096];
    if (!attrs_path(path, sizeof path)) return 1;
    char *old = slurp_file(path); const char *tail, *close;
    if (attrs_check(path, old, &tail, &close)) { free(old); return 1; }
    char *ent = NULL; size_t entlen = 0; FILE *m = open_memstream(&ent, &entlen);
    int added = 0, kept = 0, noicon = 0;
    for (size_t i = 0; i < r->count; i++) {
        const WMApp *a = &r->apps[i]; char name[600], icon[4096];
        app_key(a, name, sizeof name);
        fflush(m);
        if (key_present(old, name) || key_present(ent, name)) { kept++; continue; }   /* any spelling of it, any case */
        if (wmicons_for_app(a, icon_size(), icon, sizeof icon, NULL) == WMICON_NONE) { noicon++; continue; }
        fputs("  ", m); pqf(m, name); fputs(" = { Icon = ", m); pqf(m, icon); fputs(always ? "; AlwaysUserIcon = Yes; };\n" : "; };\n", m); added++;
    }
    fclose(m);
    if (noicon) fprintf(stderr, "wmdock: %d app(s) had no icon at all (is the icon cache writable?)\n", noicon);
    if (dry) { fputs(ent ? ent : "", stdout); fprintf(stderr, "wmdock: would add %d, keep %d existing (%s)\n", added, kept, path); free(ent); free(old); return 0; }
    if (!added) { fprintf(stderr, "wmdock: nothing to add (%d already in %s)\n", kept, path); free(ent); free(old); return 0; }
    char bak[4200];
    if (attrs_write(path, old, tail, close, ent, 1, bak, sizeof bak)) { free(ent); free(old); return 1; }
    fprintf(stderr, "wmdock: added %d icon entries, kept %d you already had -> %s%s%s\nRestart Window Maker to see them.\n",
            added, kept, path, bak[0] ? "\n  backup: " : "", bak);
    free(ent); free(old); return 0;
}

/* ---------------------------------------------------------------- adopt
 * Window Maker docks an app icon with the command it reads from the window's WM_COMMAND, or else from
 * /proc/<_NET_WM_PID>/cmdline. Flatpak (and many Electron/GTK4) windows set no WM_COMMAND, and a Flatpak
 * window's _NET_WM_PID is its PID inside the sandbox, so Window Maker finds no command, or a wrong one.
 * `adopt` identifies the app behind each such window and sets WM_COMMAND for it; when the window brings no
 * icon of its own it also adds an icon entry for its exact instance.Class to WMWindowAttributes. */

typedef struct { const WMApp *app; char flatpak[128]; long pid; } Owner;

static long net_wm_pid(Window w) {
    Atom type; int fmt; unsigned long n = 0, after; unsigned char *d = NULL; long pid = 0;
    if (XGetWindowProperty(dpy, w, XInternAtom(dpy, "_NET_WM_PID", False), 0, 1, False, XA_CARDINAL,
                           &type, &fmt, &n, &after, &d) == Success && d) { if (n && fmt == 32) pid = (long)*(unsigned long *)d; XFree(d); }
    return pid;
}

/* WM_CLIENT_MACHINE names this host (or is unset): only then do its PIDs mean anything here. */
static int local_client(Window w) {
    XTextProperty tp; char host[256] = "";
    if (!XGetWMClientMachine(dpy, w, &tp) || !tp.value) return 1;
    gethostname(host, sizeof host - 1);
    int same = !strncmp((char *)tp.value, host, tp.nitems) && strlen(host) == tp.nitems;
    XFree(tp.value); return same;
}

static int has_command(Window w) {
    char **v = NULL; int n = 0;
    if (!XGetCommand(dpy, w, &v, &n)) return 0;
    if (v) XFreeStringList(v);
    return n > 0;
}

static int has_own_icon(Window w) {
    Atom type; int fmt; unsigned long n = 0, after; unsigned char *d = NULL; int r = 0;
    if (XGetWindowProperty(dpy, w, XInternAtom(dpy, "_NET_WM_ICON", False), 0, 2, False, XA_CARDINAL,
                           &type, &fmt, &n, &after, &d) == Success && d) { r = n > 0; XFree(d); }
    XWMHints *h = XGetWMHints(dpy, w);
    if (h) { if (h->flags & (IconPixmapHint | IconWindowHint)) r = 1; XFree(h); }
    return r;
}

static Window group_leader(Window w) {
    XWMHints *h = XGetWMHints(dpy, w); Window g = 0;
    if (h) { if ((h->flags & WindowGroupHint) && h->window_group != w) g = h->window_group; XFree(h); }
    return g;
}

static const char *proc_root(void) { const char *p = getenv("WMDOCK_PROC"); return p && *p ? p : "/proc"; }

/* argv of a host process from /proc/PID/cmdline (NULL terminated), or NULL. */
static char **proc_cmdline(long pid) {
    char path[600]; snprintf(path, sizeof path, "%s/%ld/cmdline", proc_root(), pid);
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    char buf[8192]; size_t k = fread(buf, 1, sizeof buf - 1, f); fclose(f);
    if (!k) return NULL;
    buf[k] = 0;
    size_t n = 0; for (size_t i = 0; i < k; i++) if (!buf[i]) n++;
    if (buf[k - 1]) n++;
    char **v = calloc(n + 1, sizeof *v); size_t j = 0;
    for (size_t i = 0; v && i < k && j < n; i += strlen(buf + i) + 1) v[j++] = strdup(buf + i);
    return v;
}

/* Which app is behind window w. A sandbox PID is resolved through /proc; when several sandboxes share
 * that inner PID the window's class decides, and with no agreement nothing is guessed. */
static void identify(const WMAppRegistry *r, const Win *w, Owner *o) {
    memset(o, 0, sizeof *o);
    const WMApp *byclass = match(r, w);
    long pid = local_client(w->w) ? net_wm_pid(w->w) : 0;
    int native = 0; char ids[8][128]; size_t k = pid > 0 ? wmapps_pid_owners(proc_root(), pid, (unsigned)getuid(), &native, ids, 8) : 0;
    if (byclass && byclass->flatpak_id[0])
        for (size_t i = 0; i < k; i++) if (!strcmp(ids[i], byclass->flatpak_id)) {
            o->app = byclass; snprintf(o->flatpak, sizeof o->flatpak, "%s", ids[i]); return;
        }
    if (k == 1 && !native) {
        snprintf(o->flatpak, sizeof o->flatpak, "%s", ids[0]);
        o->app = wmapps_find(r, ids[0]); return;
    }
    if (byclass) {
        o->app = byclass;
        if (byclass->flatpak_id[0]) snprintf(o->flatpak, sizeof o->flatpak, "%s", byclass->flatpak_id);
        return;
    }
    if (native && !k) o->pid = pid;
}

/* Command for an owner, NULL terminated (free with wmapps_argv_free), or NULL. */
static char **owner_command(const Owner *o) {
    size_t n;
    if (o->app) {
        char **v = wmapps_expand(o->app, NULL, 0, &n);
        for (size_t i = 0; v && v[i] && v[i + 1]; i++)     /* drop flatpak's now-empty "@@u @@" / "@@ @@" file-forwarding pair */
            if ((!strcmp(v[i], "@@u") || !strcmp(v[i], "@@")) && !strcmp(v[i + 1], "@@")) {
                free(v[i]); free(v[i + 1]);
                memmove(&v[i], &v[i + 2], (n - i - 1) * sizeof *v); n -= 2; i--;
            }
        return v;
    }
    if (o->flatpak[0]) {
        char **v = calloc(4, sizeof *v);
        if (v) { v[0] = strdup("flatpak"); v[1] = strdup("run"); v[2] = strdup(o->flatpak); }
        return v;
    }
    return o->pid > 0 ? proc_cmdline(o->pid) : NULL;
}

static int owner_icon(const Owner *o, char *icon, size_t n) {
    if (o->app) return wmicons_for_app(o->app, icon_size(), icon, n, NULL) != WMICON_NONE;
    if (!o->flatpak[0]) return 0;
    int k = wmicons_resolve(o->flatpak, icon_size(), icon, n);
    if (k == 2) { char svg[4096]; snprintf(svg, sizeof svg, "%s", icon); return wmicons_convert_svg(svg, icon_size(), icon, n); }
    return k == 1;
}

static void set_command(Window w, char **argv) {
    int n = 0; while (argv[n]) n++;
    XSetCommand(dpy, w, argv, n);
}

static int attrs_backed_up;     /* one backup per run, not one per window */

static void add_icon_entry(const char *key, const char *icon, int dry) {
    char path[4096]; if (!attrs_path(path, sizeof path)) return;
    char *old = slurp_file(path); const char *tail, *close;
    if (key_present(old, key) || attrs_check(path, old, &tail, &close)) { free(old); return; }   /* yours wins */
    char *ent = NULL; size_t len = 0; FILE *m = open_memstream(&ent, &len);
    fputs("  ", m); pqf(m, key); fputs(" = { Icon = ", m); pqf(m, icon); fputs("; };\n", m); fclose(m);
    char bak[4200] = "";
    if (dry) printf("icon\t%s\t%s\n", key, icon);
    else if (!attrs_write(path, old, tail, close, ent, !attrs_backed_up, bak, sizeof bak)) {
        if (bak[0]) attrs_backed_up = 1;
        printf("icon\t%s\t%s\n", key, icon);
    }
    free(ent); free(old);
}

static void adopt(const WMAppRegistry *r, const Win *w, int dry) {
    if (!w->instance[0] && !w->cls[0]) return;
    Window leader = group_leader(w->w);
    int need_cmd = !has_command(w->w) && !(leader && has_command(leader));
    int need_icon = !has_own_icon(w->w);
    if (!need_cmd && !need_icon) return;
    Owner o; identify(r, w, &o);
    if (need_cmd) {
        char **argv = owner_command(&o);
        if (argv && argv[0]) {
            if (!dry) { set_command(w->w, argv); if (leader && !has_command(leader)) set_command(leader, argv); }
            printf("command\t0x%lx\t%s.%s\t", w->w, w->instance, w->cls);
            for (int i = 0; argv[i]; i++) printf("%s%s", i ? " " : "", argv[i]);
            putchar('\n');
        }
        wmapps_argv_free(argv);
    }
    char icon[4096], key[300];
    if (need_icon && owner_icon(&o, icon, sizeof icon)) {
        snprintf(key, sizeof key, "%s.%s", w->instance, w->cls);
        add_icon_entry(key, icon, dry);
    }
}

int main(int argc, char **argv) {
    if (argc < 2) { fputs("usage: wmdock list|watch|state ID...|attrs [--always]|apply-icons [--dry-run] [--always]|adopt [--once] [--dry-run]\n", stderr); return 2; }
    wmicons_set_extra_dir(getenv("WMDOCK_APPDIR"));
    WMAppRegistry r; wmapps_scan(&r, NULL, getenv("WMDOCK_APPDIR"));
    const char *mode = argv[1];

    if (!strcmp(mode, "apply-icons")) {
        int dry = 0, always = 0;
        for (int i = 2; i < argc; i++) { if (!strcmp(argv[i], "--dry-run")) dry = 1; else if (!strcmp(argv[i], "--always")) always = 1; }
        int rc = apply_icons(&r, dry, always); wmapps_free(&r); return rc;
    }

    if (!strcmp(mode, "state") || !strcmp(mode, "attrs")) {          /* no X connection needed */
        int st = !strcmp(mode, "state"), pos = 0, always = 0, printed = 0;
        for (int i = 2; !st && i < argc; i++) if (!strcmp(argv[i], "--always")) always = 1;
        if (st) puts("// Paste into the \"Dock\" dictionary of ~/GNUstep/Defaults/WMState (Window Maker rewrites it on exit)\nApplications = (");
        else puts("{");
        for (int i = st ? 2 : 0; st ? i < argc : (size_t)i < r.count; i++) {
            const WMApp *a = st ? wmapps_find(&r, argv[i]) : &r.apps[i];
            if (!a) { fprintf(stderr, "wmdock: no such app: %s\n", argv[i]); continue; }
            char icon[4096] = "", b[256], name[600];
            WMIconSource k = st ? WMICON_NONE : wmicons_for_app(a, icon_size(), icon, sizeof icon, NULL);
            const char *inst = a->wm_class[0] ? a->wm_class : wmapps_bin(a, b, sizeof b);
            char *cls = cap_class(a->wm_class[0] ? a->wm_class : inst);
            snprintf(name, sizeof name, "%s.%s", inst, cls); free(cls);
            if (st) {
                printf("%s  {\n    Name = ", printed++ ? ",\n" : ""); pq(name); char *c0 = wmapps_shell_command(a, NULL, 0, wmconfig_get("terminal", "xterm -e")), *c1 = wmmenu_wm_escape(c0);
                printf(";\n    Command = "); pq(c1); free(c0); free(c1);
                printf(";\n    AutoLaunch = No;\n    Lock = No;\n    Forced = No;\n    BuggyApplication = No;\n    Position = \"0,%d\";\n  }",
                       ++pos);
            } else if (k != WMICON_NONE) { printf("  "); pq(name); printf(" = { Icon = "); pq(icon); printf(";%s };\n", always ? " AlwaysUserIcon = Yes;" : ""); }
        }
        puts(st ? "\n);" : "}");
        wmapps_free(&r); return 0;
    }

    dpy = XOpenDisplay(NULL);
    if (!dpy) { fputs("wmdock: cannot open display\n", stderr); return 1; }
    XSetErrorHandler(ignore_x_error);
    setvbuf(stdout, NULL, _IOLBF, 0);
    Win *cur; int n = clients(&cur);
    if (!strcmp(mode, "list")) {
        for (int i = 0; i < n; i++) print_win("", &r, &cur[i]);
    } else if (!strcmp(mode, "watch")) {
        Window root = DefaultRootWindow(dpy); Atom list = XInternAtom(dpy, "_NET_CLIENT_LIST", False);
        XSelectInput(dpy, root, PropertyChangeMask);
        for (int i = 0; i < n; i++) print_win("open\t", &r, &cur[i]);
        for (;;) {
            XEvent ev; XNextEvent(dpy, &ev);
            if (ev.type != PropertyNotify || ev.xproperty.atom != list) continue;
            Win *nw; int nn = clients(&nw);
            for (int i = 0; i < nn; i++) {            /* opened */
                int seen = 0; for (int j = 0; j < n; j++) if (cur[j].w == nw[i].w) seen = 1;
                if (!seen) print_win("open\t", &r, &nw[i]);
            }
            for (int j = 0; j < n; j++) {             /* closed: use the info saved while it was alive */
                int seen = 0; for (int i = 0; i < nn; i++) if (nw[i].w == cur[j].w) seen = 1;
                if (!seen) print_win("close\t", &r, &cur[j]);
            }
            free(cur); cur = nw; n = nn;
        }
    } else if (!strcmp(mode, "adopt")) {
        int once = 0, dry = 0;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "--once")) once = 1;
            else if (!strcmp(argv[i], "--dry-run")) dry = 1;
            else { fprintf(stderr, "wmdock adopt: unknown option %s\n", argv[i]); return 2; }
        }
        Window root = DefaultRootWindow(dpy); Atom list = XInternAtom(dpy, "_NET_CLIENT_LIST", False);
        if (!once) XSelectInput(dpy, root, PropertyChangeMask);
        for (int i = 0; i < n; i++) adopt(&r, &cur[i], dry);
        XSync(dpy, False);
        time_t scanned = time(NULL);
        while (!once) {
            XEvent ev; XNextEvent(dpy, &ev);
            if (ev.type != PropertyNotify || ev.xproperty.atom != list) continue;
            Win *nw; int nn = clients(&nw);
            for (int i = 0; i < nn; i++) {
                int seen = 0; for (int j = 0; j < n; j++) if (cur[j].w == nw[i].w) seen = 1;
                if (seen) continue;
                if (!match(&r, &nw[i]) && time(NULL) - scanned > 30) {   /* maybe installed since we started */
                    wmapps_free(&r); wmapps_scan(&r, NULL, getenv("WMDOCK_APPDIR")); scanned = time(NULL);
                }
                adopt(&r, &nw[i], dry);
            }
            XSync(dpy, False);
            free(cur); cur = nw; n = nn;
        }
    } else { fprintf(stderr, "unknown command %s\n", mode); return 2; }
    free(cur); wmapps_free(&r); XCloseDisplay(dpy);
    return 0;
}
