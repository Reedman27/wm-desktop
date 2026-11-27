#define _POSIX_C_SOURCE 200809L
/* wmnotify - org.freedesktop.Notifications server that looks like a Window Maker menu.
 *
 * Every pop-up is drawn from the active Window Maker theme (core/theme/wmtheme.h): title bar = MenuTitleBack
 * (solid or any gradient) with MenuTitleColor/Font, body = MenuTextBack with MenuTextColor/Font, buttons and
 * critical pop-ups = HighlightColor, frame = FrameBorderColor. Text is Xft (antialiased, UTF-8). The theme file
 * is watched, so a theme switch restyles open pop-ups. Supports icons (PNG/XPM through libwraster), action
 * buttons, the "urgency", "value" (progress bar), "image-path" and "desktop-entry" hints, and replacing a
 * notification by id. Markup tags in bodies are stripped, not rendered.
 * Settings (wmsettings): notify_corner, notify_timeout. */
#include "../../core/applications/wmapps.h"
#include "../../core/applications/wmicons.h"
#include "../../core/configuration/wmconfig.h"
#include "../../core/theme/wmthemex.h"
#include <X11/Xutil.h>
#include <dbus/dbus.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAXN 8
#define MAXACT 4
#define MAXLINE 10
#define BUS_NAME "org.freedesktop.Notifications"
#define OBJ_PATH "/org/freedesktop/Notifications"

typedef struct { char key[64], label[96]; int x, y, w, h; } Action;
typedef struct {
    unsigned id; Window win; int w, h; long long expire, born;
    char app[64], summary[256], body[2048], icon[1024], entry[128];
    int urgency, value, nact, hover, inside;
    Action act[MAXACT];
    Pixmap icon_pm; int icon_w, icon_h;
    char line[MAXLINE][256]; int line_st[MAXLINE]; int nline;                 /* wrapped body */
    int title_h, text_x, text_y, bar_y;
} Note;

static Display *dpy;
static WMThemeX th;
static Note notes[MAXN]; static int nn; static unsigned next_id = 1;
static DBusConnection *conn;
static WMAppRegistry reg; static time_t reg_time;

static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
static int x_error(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }

/* ---------- theme ---------- */
static int load_theme(void) { return wmthemex_load(dpy, &th, NULL, NULL); }
#define TW(f, s, n) wmx_text_width(dpy, (f), (s), (n))
#define BW 1

/* ---------- text helpers (UTF-8 aware) ---------- */
static int char_len(const char *s) { unsigned char c = (unsigned char)*s; return c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1; }

/* Markup: <b>/<strong>, <i>/<em>, <u> and <a> become zero-width control bytes 1..6 inside the text
 * (bold on/off, italic on/off, underline on/off); every other tag is dropped, &entities; are decoded. */
enum { ST_BOLD = 1, ST_ITALIC = 2, ST_UNDERLINE = 4 };
static int st_apply(int st, unsigned char c) {
    switch (c) { case 1: return st | ST_BOLD; case 2: return st & ~ST_BOLD; case 3: return st | ST_ITALIC; case 4: return st & ~ST_ITALIC;
                 case 5: return st | ST_UNDERLINE; case 6: return st & ~ST_UNDERLINE; }
    return st;
}
static void strip_markup(char *s, int styled) {
    char *w = s;
    for (char *r = s; *r;) {
        if ((unsigned char)*r < 7) { r++; continue; }                            /* sender-supplied control bytes are never ours */
        if (*r == '<') {
            char *e = strchr(r, '>'); if (!e) { *w++ = *r++; continue; }
            const char *t = r + 1; int close = *t == '/'; if (close) t++;
            char name[8]; size_t k = 0; while (k < sizeof name - 1 && isalpha((unsigned char)t[k])) { name[k] = (char)tolower((unsigned char)t[k]); k++; } name[k] = 0;
            if (!strcmp(name, "br")) *w++ = '\n';
            else if (styled && (!strcmp(name, "b") || !strcmp(name, "strong"))) *w++ = close ? 2 : 1;
            else if (styled && (!strcmp(name, "i") || !strcmp(name, "em"))) *w++ = close ? 4 : 3;
            else if (styled && (!strcmp(name, "u") || !strcmp(name, "a"))) *w++ = close ? 6 : 5;
            r = e + 1;
        } else if (*r == '&') {
            static const struct { const char *ent; char ch; } E[] = { {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''} };
            int hit = 0;
            for (unsigned i = 0; i < sizeof E / sizeof *E; i++) { size_t n = strlen(E[i].ent); if (!strncmp(r, E[i].ent, n)) { *w++ = E[i].ch; r += n; hit = 1; break; } }
            if (!hit) *w++ = *r++;
        } else *w++ = *r++;
    }
    *w = 0;
}

/* bold / italic variants of the theme's body font, opened on demand and dropped when the theme font changes */
static XftFont *vfont[4], *vbase;
static XftFont *font_for(int st) {
    int v = (st & ST_BOLD ? 1 : 0) | (st & ST_ITALIC ? 2 : 0);
    if (!v) return th.font;
    if (vbase != th.font) { for (int i = 1; i < 4; i++) vfont[i] = NULL; vbase = th.font; }   /* the old font (and its variants) were closed by the theme reload */
    if (!vfont[v]) {
        FcPattern *p = FcPatternDuplicate(th.font->pattern);
        if (p) {
            if (v & 1) { FcPatternDel(p, FC_WEIGHT); FcPatternAddInteger(p, FC_WEIGHT, FC_WEIGHT_BOLD); }
            if (v & 2) { FcPatternDel(p, FC_SLANT); FcPatternAddInteger(p, FC_SLANT, FC_SLANT_ITALIC); }
            FcResult res; FcPattern *m = XftFontMatch(dpy, DefaultScreen(dpy), p, &res);
            if (m) { vfont[v] = XftFontOpenPattern(dpy, m); if (!vfont[v]) FcPatternDestroy(m); }
            FcPatternDestroy(p);
        }
        if (!vfont[v]) vfont[v] = th.font;                                       /* no such face: draw it plain */
    }
    return vfont[v];
}

/* Pixel width of s[0..len) which starts in style st; control bytes are zero-width and switch fonts. */
static int swidth(const char *s, int len, int st) {
    int w = 0; const char *run = s;
    for (int i = 0; i < len; i++) if ((unsigned char)s[i] < 7) { w += TW(font_for(st), run, (int)(s + i - run)); st = st_apply(st, (unsigned char)s[i]); run = s + i + 1; }
    return w + TW(font_for(st), run, (int)(s + len - run));
}

/* Longest prefix of s[0..len) that fits in maxw pixels, cut at a character boundary (at least one char). */
static int sfit(const char *s, int len, int maxw, int st) {
    int i = 0, last = 0;
    while (i < len) {
        int cl = char_len(s + i); if (i + cl > len) cl = len - i;
        if (swidth(s, i + cl, st) > maxw) break;
        i += cl; last = i;
    }
    return last ? last : (len ? char_len(s) : 0);
}

static void wrap(Note *n, int maxw) {
    n->nline = 0; const char *p = n->body; int more = 0, st = 0;
    while (*p) {
        if (n->nline == MAXLINE) { more = 1; break; }
        while (*p == ' ') p++;
        const char *nl = strchr(p, '\n'); int seg = nl ? (int)(nl - p) : (int)strlen(p);
        if (seg == 0) { if (!nl) break; n->line_st[n->nline] = st; n->line[n->nline++][0] = 0; p = nl + 1; continue; }
        int take = sfit(p, seg, maxw, st);
        if (take < seg) {                                                        /* prefer a word boundary */
            int b = take; while (b > 0 && p[b] != ' ') b--;
            if (b > 0) take = b;
        }
        if (take < 1) take = 1;
        if (take > 250) take = 250;
        memcpy(n->line[n->nline], p, (size_t)take); n->line[n->nline][take] = 0; n->line_st[n->nline] = st; n->nline++;
        for (int i = 0; i < take; i++) st = st_apply(st, (unsigned char)p[i]);
        p += take; if (*p == '\n') p++;
    }
    if (more && n->nline) {                                                      /* ellipsis on the last kept line */
        char *l = n->line[n->nline - 1]; size_t len = strlen(l);
        while (len && swidth(l, (int)len, n->line_st[n->nline - 1]) > maxw - 14) { len--; while (len && ((unsigned char)l[len] & 0xC0) == 0x80) len--; }
        l[len] = 0; strncat(l, "\xE2\x80\xA6", 4);
    }
}

/* ---------- icons ---------- */
static const WMApp *registry_find(const char *key) {
    if (!key || !*key) return NULL;
    if (!reg_time || time(NULL) - reg_time > 60) { wmapps_free(&reg); wmapps_scan(&reg, "WindowMaker", NULL); reg_time = time(NULL); }
    return wmapps_find(&reg, key);
}

static void find_icon(Note *n, const char *icon_hint) {
    char path[4096] = "", tmp[4096]; const char *spec = icon_hint && *icon_hint ? icon_hint : n->icon;
    if (!strncmp(spec, "file://", 7)) spec += 7;
    if (spec[0] == '/') { if (!access(spec, R_OK)) snprintf(path, sizeof path, "%s", spec); }
    else if (spec[0]) {
        int r = wmicons_resolve(spec, 32, tmp, sizeof tmp);
        if (r == 1) snprintf(path, sizeof path, "%s", tmp);
        else if (r == 2 && wmicons_convert_svg(tmp, 32, path, sizeof path)) {}
    }
    if (!path[0]) {                                                              /* the app's own icon, via the registry */
        const WMApp *a = registry_find(n->entry); if (!a) a = registry_find(n->app);
        if (a && wmicons_for_app(a, 32, path, sizeof path, NULL) == WMICON_NONE) path[0] = 0;
    }
    if (path[0]) n->icon_pm = wmthemex_icon(dpy, &th, path, 32, th.face_rgb, &n->icon_w, &n->icon_h);
}

/* ---------- layout and drawing ---------- */
static void layout(Note *n) {
    int bw = BW, W = 340, pad = 8, fh = wmx_font_height(th.font);
    n->title_h = wmx_font_height(th.title_font) + 8;
    int inner = W - 2 * bw, tx = pad + (n->icon_pm ? n->icon_w + pad : 0), maxw = inner - tx - pad;
    wrap(n, maxw);
    int y = bw + n->title_h + pad; n->text_x = bw + tx; n->text_y = y;
    int text_h = n->nline * (fh + 2), icon_h = n->icon_pm ? n->icon_h : 0;
    y += text_h > icon_h ? text_h : icon_h;
    n->bar_y = -1;
    if (n->value >= 0) { y += (text_h ? 6 : 0); n->bar_y = y; y += 10; }
    if (n->nact) {
        y += 8; int x = bw + pad, row_h = fh + 8;
        for (int i = 0; i < n->nact; i++) {
            Action *a = &n->act[i]; a->w = TW(th.font, a->label, (int)strlen(a->label)) + 16; a->h = row_h;
            if (x + a->w > bw + inner - pad && x > bw + pad) { x = bw + pad; y += row_h + 4; }
            a->x = x; a->y = y; x += a->w + 6;
        }
        y += row_h;
    }
    int has_body = n->nline || n->icon_pm || n->value >= 0 || n->nact;
    n->w = W; n->h = has_body ? y + pad + bw : bw + n->title_h + bw;
}

static void draw(Note *n) {
    int bw = BW, inner = n->w - 2 * bw, fh = wmx_font_height(th.font), crit = n->urgency == 2;
    GC gc = XCreateGC(dpy, n->win, 0, NULL);
    int sc = DefaultScreen(dpy); XftDraw *d = XftDrawCreate(dpy, n->win, DefaultVisual(dpy, sc), DefaultColormap(dpy, sc));
    /* title bar and body: the theme's textures (any gradient), critical = the highlight colours */
    if (crit) { XSetForeground(dpy, gc, th.hi); XFillRectangle(dpy, n->win, gc, bw, bw, (unsigned)inner, (unsigned)n->title_h); }
    else { Pixmap pm = wmthemex_texture(dpy, &th, &th.title_tex, inner, n->title_h);
           if (pm) { XCopyArea(dpy, pm, n->win, gc, 0, 0, (unsigned)inner, (unsigned)n->title_h, bw, bw); XFreePixmap(dpy, pm); } }
    int bh = n->h - 2 * bw - n->title_h;
    if (bh > 0) { Pixmap pm = wmthemex_texture(dpy, &th, &th.text_tex, inner, bh);
        if (pm) { XCopyArea(dpy, pm, n->win, gc, 0, 0, (unsigned)inner, (unsigned)bh, bw, bw + n->title_h); XFreePixmap(dpy, pm); } }
    /* bevels derived from the face colours, as Window Maker draws its menus */
    XSetForeground(dpy, gc, th.title_light); XDrawLine(dpy, n->win, gc, bw, bw, n->w - 1 - bw, bw);
    XSetForeground(dpy, gc, th.title_dark);  XDrawLine(dpy, n->win, gc, bw, bw + n->title_h - 1, n->w - 1 - bw, bw + n->title_h - 1);
    if (bh > 0) {
        XSetForeground(dpy, gc, th.light); XDrawLine(dpy, n->win, gc, bw, bw + n->title_h, bw, n->h - 1 - bw);
        XSetForeground(dpy, gc, th.dark);  XDrawLine(dpy, n->win, gc, bw, n->h - 1 - bw, n->w - 1 - bw, n->h - 1 - bw);
        XDrawLine(dpy, n->win, gc, n->w - 1 - bw, bw + n->title_h, n->w - 1 - bw, n->h - 1 - bw);
    }
    /* title: summary, ellipsized */
    char t[300]; snprintf(t, sizeof t, "%s", n->summary[0] ? n->summary : n->app);
    int len = (int)strlen(t), maxw = inner - 16;
    if (TW(th.title_font, t, len) > maxw) { while (len > 0 && TW(th.title_font, t, len) > maxw - 12) { len--; while (len && ((unsigned char)t[len] & 0xC0) == 0x80) len--; } t[len] = 0; strncat(t, "\xE2\x80\xA6", 4); len = (int)strlen(t); }
    XftDrawStringUtf8(d, crit ? &th.xhi_text : &th.xtitle_text, th.title_font, bw + 8, bw + (n->title_h - wmx_font_height(th.title_font)) / 2 + th.title_font->ascent, (const FcChar8 *)t, len);
    if (n->icon_pm) XCopyArea(dpy, n->icon_pm, n->win, gc, 0, 0, (unsigned)n->icon_w, (unsigned)n->icon_h, bw + 8, n->text_y);
    for (int i = 0; i < n->nline; i++) {                    /* a line is a series of runs, each in its own bold/italic font */
        const char *l = n->line[i]; int len = (int)strlen(l), st = n->line_st[i], x = n->text_x, y = n->text_y + i * (fh + 2);
        const char *run = l;
        for (int k = 0; k <= len; k++) {
            if (k < len && (unsigned char)l[k] >= 7) continue;
            int rl = (int)(l + k - run);
            if (rl > 0) {
                XftFont *f = font_for(st); int rw = TW(f, run, rl);
                XftDrawStringUtf8(d, &th.xtext, f, x, y + th.font->ascent, (const FcChar8 *)run, rl);
                if (st & ST_UNDERLINE) { XSetForeground(dpy, gc, th.text); XDrawLine(dpy, n->win, gc, x, y + th.font->ascent + 1, x + rw - 1, y + th.font->ascent + 1); }
                x += rw;
            }
            if (k < len) st = st_apply(st, (unsigned char)l[k]);
            run = l + k + 1;
        }
    }
    if (n->bar_y >= 0) {                                    /* progress: outline + fill in the text colour, always legible */
        int x = bw + 8, w = inner - 16, fill = (w - 4) * n->value / 100;
        XSetForeground(dpy, gc, th.text); XDrawRectangle(dpy, n->win, gc, x, n->bar_y, (unsigned)w - 1, 9);
        if (fill > 0) XFillRectangle(dpy, n->win, gc, x + 2, n->bar_y + 2, (unsigned)fill, 6);
    }
    for (int i = 0; i < n->nact; i++) {
        Action *a = &n->act[i]; int hot = n->hover == i;
        if (hot) { XSetForeground(dpy, gc, th.hi); XFillRectangle(dpy, n->win, gc, a->x, a->y, (unsigned)a->w, (unsigned)a->h); }
        else { XSetForeground(dpy, gc, th.text); XDrawRectangle(dpy, n->win, gc, a->x, a->y, (unsigned)a->w - 1, (unsigned)a->h - 1); }
        XftDrawStringUtf8(d, hot ? &th.xhi_text : &th.xtext, th.font, a->x + 8, a->y + 4 + th.font->ascent, (const FcChar8 *)a->label, (int)strlen(a->label));
    }
    XSetForeground(dpy, gc, th.border);
    for (int i = 0; i < bw; i++) XDrawRectangle(dpy, n->win, gc, i, i, (unsigned)(n->w - 1 - 2 * i), (unsigned)(n->h - 1 - 2 * i));
    XftDrawDestroy(d); XFreeGC(dpy, gc);
}

static void place_all(void) {
    int sw = DisplayWidth(dpy, DefaultScreen(dpy)), sh = DisplayHeight(dpy, DefaultScreen(dpy)), margin = 12;
    const char *c = wmconfig_get("notify_corner", "top-right");
    int right = !strstr(c, "left"), bottom = !!strstr(c, "bottom"), y = bottom ? sh - margin : margin;
    for (int i = 0; i < nn; i++) {
        Note *n = &notes[i]; int x = right ? sw - n->w - margin : margin;
        if (bottom) y -= n->h;
        XMoveResizeWindow(dpy, n->win, x, y, (unsigned)n->w, (unsigned)n->h);
        y = bottom ? y - 6 : y + n->h + 6;
    }
    XFlush(dpy);
}

static void relayout_all(void) {
    for (int i = 0; i < nn; i++) { layout(&notes[i]); }
    place_all(); for (int i = 0; i < nn; i++) draw(&notes[i]); XFlush(dpy);
}

/* ---------- D-Bus signals / lifecycle ---------- */
static void emit(const char *name, unsigned id, const char *key, unsigned reason) {
    DBusMessage *s = dbus_message_new_signal(OBJ_PATH, BUS_NAME, name); if (!s) return;
    if (key) dbus_message_append_args(s, DBUS_TYPE_UINT32, &id, DBUS_TYPE_STRING, &key, DBUS_TYPE_INVALID);
    else dbus_message_append_args(s, DBUS_TYPE_UINT32, &id, DBUS_TYPE_UINT32, &reason, DBUS_TYPE_INVALID);
    dbus_connection_send(conn, s, NULL); dbus_message_unref(s); dbus_connection_flush(conn);
}

static void close_note(unsigned id, unsigned reason) {
    for (int i = 0; i < nn; i++) if (notes[i].id == id) {
        if (notes[i].icon_pm) XFreePixmap(dpy, notes[i].icon_pm);
        XDestroyWindow(dpy, notes[i].win); memmove(&notes[i], &notes[i + 1], (size_t)(nn - i - 1) * sizeof *notes); nn--;
        place_all(); emit("NotificationClosed", id, NULL, reason); return;
    }
}

typedef struct Req_ { const char *app, *icon, *summary, *body, *image_path, *entry; unsigned replaces; int timeout, urgency, value, nact; char act[MAXACT][2][96]; } Req;
static unsigned add_or_replace_shown(const Req *q);

/* ---------- history, do-not-disturb, per-app rules ---------- */
/* Every notification is appended to a small log (so a missed one can be read with `wmnotify-send -H`). */
static void history_path(char *out, size_t n) {
    const char *e = getenv("WMNOTIFY_HISTORY"), *x = getenv("XDG_STATE_HOME"), *h = getenv("HOME");
    if (e && *e) snprintf(out, n, "%s", e);
    else if (x && *x) snprintf(out, n, "%.3000s/wm-desktop/notify-history", x);
    else snprintf(out, n, "%.3000s/.local/state/wm-desktop/notify-history", h ? h : "");
}
static void flat(char *dst, size_t n, const char *src) {         /* one TSV field: no tabs or newlines */
    size_t j = 0; for (; *src && j + 1 < n; src++) dst[j++] = (*src == '\t' || *src == '\n' || *src == '\r') ? ' ' : *src; dst[j] = 0;
}
static void history_log(const Req *q, unsigned id, const char *state) {
    char p[4096]; history_path(p, sizeof p); if (!p[0]) return;
    char dir[4096]; snprintf(dir, sizeof dir, "%s", p); char *sl = strrchr(dir, '/');
    if (sl) { *sl = 0; for (char *c = dir + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(dir, 0700); *c = '/'; } mkdir(dir, 0700); }
    struct stat st; if (!stat(p, &st) && st.st_size > 256 * 1024) {      /* keep the newest half */
        FILE *f = fopen(p, "rb"); if (f) {
            long keep = 128 * 1024; fseek(f, -keep, SEEK_END); char *buf = malloc((size_t)keep + 1);
            if (buf) { size_t got = fread(buf, 1, (size_t)keep, f); buf[got] = 0; char *nl = memchr(buf, '\n', got);
                fclose(f); f = fopen(p, "wb"); if (f) { if (nl) fwrite(nl + 1, 1, got - (size_t)(nl + 1 - buf), f); fclose(f); } free(buf); }
            else fclose(f);
        }
    }
    FILE *f = fopen(p, "ab"); if (!f) return;
    char a[128], su[300], bo[1200]; flat(a, sizeof a, q->app); flat(su, sizeof su, q->summary); flat(bo, sizeof bo, q->body);
    fprintf(f, "%lld\t%u\t%s\t%d\t%s\t%s\t%s\n", (long long)time(NULL), id, state, q->urgency, a, su, bo); fclose(f);
}
/* "a,b" list lookup, case-insensitive; with a ':' separator returns the number after "app:" */
static int in_list(const char *list, const char *app, long *val) {
    char buf[1024]; snprintf(buf, sizeof buf, "%s", list);
    for (char *t = strtok(buf, ", "); t; t = strtok(NULL, ", ")) {
        char *c = strchr(t, ':'); if (c) *c = 0;
        if (!strcasecmp(t, app)) { if (val) *val = c ? atol(c + 1) : 0; return 1; }
    }
    return 0;
}
static int is_dnd(void) { const char *v = wmconfig_get("notify_dnd", "off"); return !strcmp(v, "on") || !strcmp(v, "1") || !strcmp(v, "yes"); }

/* A popup already showing the same app, summary and body that arrived within the last few seconds.
 * Some clients send one event twice (directly and through xdg-desktop-portal, or once per open window);
 * the copy refreshes the existing popup instead of stacking a second, identical one. */
#define DUP_MS 3000
static Note *duplicate_of(const Req *q) {
    if (q->replaces) return NULL;
    char su[256], bo[2048];
    snprintf(su, sizeof su, "%s", q->summary); snprintf(bo, sizeof bo, "%s", q->body);
    strip_markup(su, 0); strip_markup(bo, 1);
    long long t = now_ms();
    for (int i = nn - 1; i >= 0; i--)
        if (t - notes[i].born < DUP_MS && !strcmp(notes[i].app, q->app) && !strcmp(notes[i].summary, su) && !strcmp(notes[i].body, bo)) return &notes[i];
    return NULL;
}

static unsigned add_or_replace(const Req *q) {
    Note *dup = duplicate_of(q);
    if (dup) {                                                              /* same id back, so the client's own replace/close still work */
        Req r = *q; r.replaces = dup->id;
        unsigned id = add_or_replace_shown(&r); history_log(q, id, "duplicate"); return id;
    }
    int replacing = 0; for (int i = 0; i < nn; i++) if (q->replaces && notes[i].id == q->replaces) replacing = 1;
    if (!replacing && q->urgency != 2 && (is_dnd() || (q->app[0] && in_list(wmconfig_get("notify_mute", ""), q->app, NULL)))) {
        unsigned id = q->replaces ? q->replaces : next_id++;                  /* kept quiet: history only, critical ones always show */
        history_log(q, id, is_dnd() ? "dnd" : "muted"); emit("NotificationClosed", id, NULL, 4); return id;
    }
    unsigned id = add_or_replace_shown(q); history_log(q, id, "shown"); return id;
}

static unsigned add_or_replace_shown(const Req *q) {
    if (wmthemex_changed(&th)) { load_theme(); relayout_all(); }
    Note *n = NULL;
    for (int i = 0; i < nn; i++) if (q->replaces && notes[i].id == q->replaces) n = &notes[i];
    if (!n) {
        if (nn == MAXN) close_note(notes[0].id, 4);
        n = &notes[nn++]; memset(n, 0, sizeof *n); n->id = next_id++; n->born = now_ms();
        XSetWindowAttributes a; a.override_redirect = True; a.event_mask = ButtonPressMask | ExposureMask | PointerMotionMask | LeaveWindowMask | EnterWindowMask; a.background_pixel = th.face;
        n->win = XCreateWindow(dpy, DefaultRootWindow(dpy), 0, 0, 340, 40, 0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWEventMask | CWBackPixel, &a);
        XClassHint ch = { "wmnotify", "WMNotify" }; XSetClassHint(dpy, n->win, &ch); XStoreName(dpy, n->win, "wmnotify");
        XMapRaised(dpy, n->win);
    }
    if (n->icon_pm) { XFreePixmap(dpy, n->icon_pm); n->icon_pm = 0; }
    snprintf(n->app, sizeof n->app, "%s", q->app); snprintf(n->summary, sizeof n->summary, "%s", q->summary);
    snprintf(n->body, sizeof n->body, "%s", q->body); snprintf(n->icon, sizeof n->icon, "%s", q->icon);
    snprintf(n->entry, sizeof n->entry, "%s", q->entry ? q->entry : "");
    strip_markup(n->summary, 0); strip_markup(n->body, 1);
    n->urgency = q->urgency; n->value = q->value; n->hover = -1; n->nact = q->nact;
    for (int i = 0; i < q->nact; i++) { snprintf(n->act[i].key, 64, "%s", q->act[i][0]); snprintf(n->act[i].label, 96, "%s", q->act[i][1]); }
    find_icon(n, q->image_path);
    int to = q->timeout, def = atoi(wmconfig_get("notify_timeout", "5000")); long app_to;
    if (q->app[0] && in_list(wmconfig_get("notify_app_timeout", ""), q->app, &app_to)) { if (to < 0 && app_to >= 0) to = (int)app_to; }   /* per-app rule: only when the client sent -1 */
    n->expire = (to == 0 || n->urgency == 2) ? 0 : now_ms() + (to < 0 ? (def > 0 ? def : 5000) : to);   /* critical stays until clicked */
    layout(n); place_all(); draw(n); XFlush(dpy);
    return n->id;
}

/* ---------- message parsing ---------- */
static int is(DBusMessageIter *it, int type) { return dbus_message_iter_get_arg_type(it) == type; }

static int parse_notify(DBusMessage *m, Req *q) {
    DBusMessageIter it, arr, dict, ent, var; dbus_int32_t to = -1; dbus_uint32_t rep = 0;
    memset(q, 0, sizeof *q); q->app = q->icon = q->summary = q->body = ""; q->value = -1; q->timeout = -1;
    if (!dbus_message_iter_init(m, &it)) return 0;
    #define STR(field) do { if (!is(&it, DBUS_TYPE_STRING)) return 0; dbus_message_iter_get_basic(&it, &q->field); dbus_message_iter_next(&it); } while (0)
    STR(app);
    if (!is(&it, DBUS_TYPE_UINT32)) return 0;
    dbus_message_iter_get_basic(&it, &rep); dbus_message_iter_next(&it); q->replaces = rep;
    STR(icon); STR(summary); STR(body);
    if (!is(&it, DBUS_TYPE_ARRAY)) return 0;                                    /* actions: key, label, key, label ... */
    dbus_message_iter_recurse(&it, &arr);
    while (is(&arr, DBUS_TYPE_STRING)) {
        const char *k, *l; dbus_message_iter_get_basic(&arr, &k); dbus_message_iter_next(&arr);
        if (!is(&arr, DBUS_TYPE_STRING)) break;
        dbus_message_iter_get_basic(&arr, &l); dbus_message_iter_next(&arr);
        if (!strcmp(k, "default")) { snprintf(q->act[MAXACT - 1][0], 96, "default"); continue; }   /* default = click on the body, no button */
        if (q->nact < MAXACT - 1) { snprintf(q->act[q->nact][0], 96, "%s", k); snprintf(q->act[q->nact][1], 96, "%s", l); q->nact++; }
    }
    dbus_message_iter_next(&it);
    if (!is(&it, DBUS_TYPE_ARRAY)) return 0;                                    /* hints a{sv} */
    dbus_message_iter_recurse(&it, &dict);
    while (is(&dict, DBUS_TYPE_DICT_ENTRY)) {
        const char *key; dbus_message_iter_recurse(&dict, &ent);
        if (is(&ent, DBUS_TYPE_STRING)) {
            dbus_message_iter_get_basic(&ent, &key); dbus_message_iter_next(&ent);
            if (is(&ent, DBUS_TYPE_VARIANT)) {
                dbus_message_iter_recurse(&ent, &var); int t = dbus_message_iter_get_arg_type(&var);
                if (!strcmp(key, "urgency") && t == DBUS_TYPE_BYTE) { unsigned char b; dbus_message_iter_get_basic(&var, &b); q->urgency = b > 2 ? 1 : b; }
                else if (!strcmp(key, "value") && t == DBUS_TYPE_INT32) { dbus_int32_t v; dbus_message_iter_get_basic(&var, &v); q->value = v < 0 ? 0 : v > 100 ? 100 : v; }
                else if (!strcmp(key, "value") && t == DBUS_TYPE_UINT32) { dbus_uint32_t v; dbus_message_iter_get_basic(&var, &v); q->value = v > 100 ? 100 : (int)v; }
                else if ((!strcmp(key, "image-path") || !strcmp(key, "image_path")) && t == DBUS_TYPE_STRING) dbus_message_iter_get_basic(&var, &q->image_path);
                else if (!strcmp(key, "desktop-entry") && t == DBUS_TYPE_STRING) dbus_message_iter_get_basic(&var, &q->entry);
            }
        }
        dbus_message_iter_next(&dict);
    }
    dbus_message_iter_next(&it);
    if (is(&it, DBUS_TYPE_INT32)) { dbus_message_iter_get_basic(&it, &to); q->timeout = to; }
    return 1;
}

static void reply(DBusMessage *m, DBusMessage *r) { if (r) { dbus_connection_send(conn, r, NULL); dbus_message_unref(r); } (void)m; }

static void handle(DBusMessage *m) {
    const char *member = dbus_message_get_member(m);
    if (dbus_message_get_type(m) != DBUS_MESSAGE_TYPE_METHOD_CALL || !member) return;
    if (!strcmp(member, "GetCapabilities")) {
        DBusMessage *r = dbus_message_new_method_return(m); DBusMessageIter it, arr;
        static const char *caps[] = { "body", "actions", "icon-static" };
        dbus_message_iter_init_append(r, &it); dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);
        for (int i = 0; i < 3; i++) dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &caps[i]);
        dbus_message_iter_close_container(&it, &arr); reply(m, r);
    } else if (!strcmp(member, "GetServerInformation")) {
        const char *a = "wmnotify", *b = "wm-desktop", *c = "0.2", *d = "1.2"; DBusMessage *r = dbus_message_new_method_return(m);
        dbus_message_append_args(r, DBUS_TYPE_STRING, &a, DBUS_TYPE_STRING, &b, DBUS_TYPE_STRING, &c, DBUS_TYPE_STRING, &d, DBUS_TYPE_INVALID); reply(m, r);
    } else if (!strcmp(member, "Notify")) {
        Req q;
        if (!parse_notify(m, &q)) { reply(m, dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, "malformed Notify call")); }
        else { dbus_uint32_t id = add_or_replace(&q); DBusMessage *r = dbus_message_new_method_return(m); dbus_message_append_args(r, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID); reply(m, r); }
    } else if (!strcmp(member, "CloseNotification")) {
        dbus_uint32_t id = 0;
        if (!dbus_message_get_args(m, NULL, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID)) reply(m, dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, "CloseNotification takes one uint32"));
        else { close_note(id, 3); reply(m, dbus_message_new_method_return(m)); }
    }
    dbus_connection_flush(conn);
}

/* ---------- X events ---------- */
static Note *note_of(Window w) { for (int i = 0; i < nn; i++) if (notes[i].win == w) return &notes[i]; return NULL; }

static int hit(const Note *n, int x, int y) {
    for (int i = 0; i < n->nact; i++) if (x >= n->act[i].x && x < n->act[i].x + n->act[i].w && y >= n->act[i].y && y < n->act[i].y + n->act[i].h) return i;
    return -1;
}

static void x_event(XEvent *ev) {
    Note *n = note_of(ev->xany.window); if (!n) return;
    if (ev->type == Expose) { if (ev->xexpose.count == 0) draw(n); }
    else if (ev->type == EnterNotify) n->inside = 1;                 /* hovering pauses the timeout */
    else if (ev->type == MotionNotify || ev->type == LeaveNotify) {
        if (ev->type == LeaveNotify) { n->inside = 0; if (n->expire) n->expire = now_ms() + 2000; }   /* a short grace period after leaving */
        int h = ev->type == LeaveNotify ? -1 : hit(n, ev->xmotion.x, ev->xmotion.y);
        if (h != n->hover) { n->hover = h; draw(n); }
    } else if (ev->type == ButtonPress) {
        unsigned id = n->id; int h = hit(n, ev->xbutton.x, ev->xbutton.y);
        if (h >= 0) { char key[64]; snprintf(key, sizeof key, "%s", n->act[h].key); emit("ActionInvoked", id, key, 0); }
        else if (!strcmp(n->act[MAXACT - 1].key, "default")) emit("ActionInvoked", id, "default", 0);
        close_note(id, 2);
    }
}

/* say which process already owns org.freedesktop.Notifications, so a second daemon is easy to find */
static void report_owner(void) {
    char name[64] = "", comm[64] = "";
    unsigned pid = 0;
    DBusMessage *m = dbus_message_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixProcessID");
    const char *bn = BUS_NAME;
    if (m && dbus_message_append_args(m, DBUS_TYPE_STRING, &bn, DBUS_TYPE_INVALID)) {
        DBusMessage *r = dbus_connection_send_with_reply_and_block(conn, m, 1000, NULL);
        dbus_uint32_t p = 0;
        if (r && dbus_message_get_args(r, NULL, DBUS_TYPE_UINT32, &p, DBUS_TYPE_INVALID)) pid = p;
        if (r) dbus_message_unref(r);
    }
    if (m) dbus_message_unref(m);
    if (pid) {
        snprintf(name, sizeof name, "/proc/%u/comm", pid);
        FILE *f = fopen(name, "r"); if (f) { if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0; fclose(f); }
        fprintf(stderr, "wmnotify: another notification daemon is running: %s (pid %u)\n", comm[0] ? comm : "?", pid);
    } else fputs("wmnotify: another notification daemon is running\n", stderr);
}

int main(void) {
    dpy = XOpenDisplay(NULL); if (!dpy) { fputs("wmnotify: cannot open display\n", stderr); return 1; }
    XSetErrorHandler(x_error);
    int files = load_theme();
    if (files < 0) { fputs("wmnotify: no usable fonts (is fontconfig set up?)\n", stderr); return 1; }
    fprintf(stderr, "wmnotify: theme from %d Window Maker defaults file%s\n", files, files == 1 ? "" : "s");
    DBusError err; dbus_error_init(&err);
    conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (!conn) { fprintf(stderr, "wmnotify: no session bus: %s\n", err.message); return 1; }
    int r = dbus_bus_request_name(conn, BUS_NAME, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (r != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) { report_owner(); return 1; }
    int dfd; if (!dbus_connection_get_unix_fd(conn, &dfd)) { fputs("wmnotify: no bus fd\n", stderr); return 1; }
    for (;;) {
        long long next = 0;
        for (int i = 0; i < nn; i++) if (notes[i].expire && (!next || notes[i].expire < next)) next = notes[i].expire;
        int timeout = next ? (int)(next - now_ms()) : -1; if (next && timeout < 0) timeout = 0;
        if (nn && (timeout < 0 || timeout > 1000)) timeout = 1000;                   /* also wakes to notice a theme switch */
        if (XPending(dpy) == 0 && dbus_connection_get_dispatch_status(conn) != DBUS_DISPATCH_DATA_REMAINS) {
            struct pollfd p[2] = { { dfd, POLLIN, 0 }, { ConnectionNumber(dpy), POLLIN, 0 } };
            poll(p, 2, timeout);
        }
        dbus_connection_read_write(conn, 0);
        DBusMessage *m; while ((m = dbus_connection_pop_message(conn))) { handle(m); dbus_message_unref(m); }
        while (XPending(dpy)) { XEvent ev; XNextEvent(dpy, &ev); x_event(&ev); }
        if (nn && wmthemex_changed(&th)) { load_theme(); relayout_all(); }
        long long t = now_ms();
        for (int i = 0; i < nn;) { if (notes[i].expire && !notes[i].inside && notes[i].expire <= t) close_note(notes[i].id, 1); else i++; }
    }
}
