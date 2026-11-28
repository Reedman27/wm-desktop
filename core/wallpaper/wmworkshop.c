#define _POSIX_C_SOURCE 200809L
#include "wmworkshop.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define WE_APPID "431960"

const char *we_type_name(WEType t) {
    static const char *const n[] = { "scene", "video", "web", "application", "image", "unknown" };
    return t <= WE_UNKNOWN ? n[t] : "unknown";
}

/* ---------------------------------------------------------------- a small JSON reader: top-level strings only */
static const char *skip_ws(const char *p) { while (*p && isspace((unsigned char)*p)) p++; return p; }
static void put_utf8(char **o, char *end, unsigned cp) {
    char b[4]; int k;
    if (cp < 0x80) { b[0] = (char)cp; k = 1; }
    else if (cp < 0x800) { b[0] = (char)(0xC0 | cp >> 6); b[1] = (char)(0x80 | (cp & 63)); k = 2; }
    else if (cp < 0x10000) { b[0] = (char)(0xE0 | cp >> 12); b[1] = (char)(0x80 | (cp >> 6 & 63)); b[2] = (char)(0x80 | (cp & 63)); k = 3; }
    else { b[0] = (char)(0xF0 | cp >> 18); b[1] = (char)(0x80 | (cp >> 12 & 63)); b[2] = (char)(0x80 | (cp >> 6 & 63)); b[3] = (char)(0x80 | (cp & 63)); k = 4; }
    if (*o + k < end) { memcpy(*o, b, (size_t)k); *o += k; }
}
static unsigned hex4(const char *p) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) { char c = p[i]; v <<= 4; if (c >= '0' && c <= '9') v |= (unsigned)(c - '0'); else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10); else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10); else return 0xFFFFFFFF; }
    return v;
}
/* p at the opening quote; decodes into out (may be NULL) and returns the position after the closing quote */
static const char *read_string(const char *p, char *out, size_t n) {
    char *o = out, *end = out ? out + n - 1 : NULL;
    p++;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            char c = *p++;
            unsigned cp = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : (unsigned char)c;
            if (c == 'u') {
                cp = hex4(p); if (cp == 0xFFFFFFFF) { cp = '?'; } else p += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && p[0] == '\\' && p[1] == 'u') {
                    unsigned lo = hex4(p + 2);
                    if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
                }
                if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
            }
            if (out) put_utf8(&o, end + 1, cp);
        } else { if (out && o < end) *o++ = *p; p++; }
    }
    if (out) *o = 0;
    return *p ? p + 1 : p;
}
/* skip any value; returns the position after it */
static const char *skip_value(const char *p) {
    p = skip_ws(p);
    if (*p == '"') return read_string(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        while (*p) {
            if (*p == '"') { p = read_string(p, NULL, 0); continue; }
            if (*p == '{' || *p == '[') depth++;
            else if (*p == '}' || *p == ']') { if (--depth == 0) return p + 1; }
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']') p++;
    return p;
}
int we_json_string(const char *json, const char *key, char *out, size_t n) {
    const char *p = skip_ws(json);
    if (!strncmp(p, "\xEF\xBB\xBF", 3)) p = skip_ws(p + 3);       /* some project.json files start with a BOM */
    if (*p != '{') return 0;
    p++;
    for (;;) {
        p = skip_ws(p);
        if (*p != '"') return 0;
        char k[128]; p = read_string(p, k, sizeof k);
        p = skip_ws(p); if (*p != ':') return 0;
        p = skip_ws(p + 1);
        if (!strcasecmp(k, key) && *p == '"') { read_string(p, out, n); return 1; }
        p = skip_ws(skip_value(p));
        if (*p == ',') { p++; continue; }
        return 0;
    }
}

/* ---------------------------------------------------------------- one wallpaper */
static char *slurp(const char *path, size_t max) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    char *b = malloc(max + 1); if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, max, f); fclose(f); b[got] = 0;
    return b;
}
static int has_ext(const char *p, const char *const *exts) {
    const char *d = strrchr(p, '.'); if (!d) return 0;
    for (int i = 0; exts[i]; i++) if (!strcasecmp(d + 1, exts[i])) return 1;
    return 0;
}
static const char *const VIDEO_EXT[] = { "mp4", "webm", "mkv", "avi", "mov", "gif", NULL };
static const char *const IMAGE_EXT[] = { "jpg", "jpeg", "png", "bmp", "tga", "xpm", "tif", "tiff", "webp", "ppm", "pnm", NULL };
static int exists(const char *p) { struct stat st; return !stat(p, &st); }
/* copy, cut at a UTF-8 character boundary when it does not fit */
static void cpy(char *d, size_t n, const char *s) {
    size_t l = strlen(s);
    if (l >= n) { l = n - 1; while (l && ((unsigned char)s[l] & 0xC0) == 0x80) l--; }
    memcpy(d, s, l); d[l] = 0;
}
/* a "/" b; -1 (and "") when it does not fit */
static int join(char *d, size_t n, const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la + lb + 2 > n) { d[0] = 0; return -1; }
    memcpy(d, a, la); d[la] = '/'; memcpy(d + la + 1, b, lb + 1);
    return 0;
}

int we_load(const char *path, WEItem *out) {
    memset(out, 0, sizeof *out);
    char real[PATH_MAX]; if (!realpath(path, real)) return -1;
    struct stat st; if (stat(real, &st)) return -1;
    const char *base = strrchr(real, '/'); base = base ? base + 1 : real;
    if (!S_ISDIR(st.st_mode)) {                                    /* a plain file the user pointed at */
        int vid = has_ext(real, VIDEO_EXT) && strcasecmp(strrchr(real, '.'), ".gif");
        if (!vid && !has_ext(real, IMAGE_EXT) && !has_ext(real, VIDEO_EXT)) return -1;
        out->type = vid ? WE_VIDEO : WE_IMAGE;
        cpy(out->dir, sizeof out->dir, real); cpy(out->file, sizeof out->file, real);
        if (!vid) cpy(out->preview, sizeof out->preview, real);
        cpy(out->id, sizeof out->id, base); cpy(out->title, sizeof out->title, base);
        return 0;
    }
    char pj[PATH_MAX + 16]; if (join(pj, sizeof pj, real, "project.json")) return -1;
    char *json = slurp(pj, 1 << 20); if (!json) return -1;
    char type[64] = "", file[PATH_MAX] = "", prev[PATH_MAX] = "";
    if (!we_json_string(json, "title", out->title, sizeof out->title) || !out->title[0]) cpy(out->title, sizeof out->title, base);
    we_json_string(json, "type", type, sizeof type);
    we_json_string(json, "file", file, sizeof file);
    we_json_string(json, "preview", prev, sizeof prev);
    we_json_string(json, "contentrating", out->rating, sizeof out->rating);
    free(json);
    for (char *c = type; *c; c++) *c = (char)tolower((unsigned char)*c);
    out->type = !strcmp(type, "scene") ? WE_SCENE : !strcmp(type, "video") ? WE_VIDEO : !strcmp(type, "web") ? WE_WEB
              : !strcmp(type, "application") ? WE_APP : WE_UNKNOWN;
    if (out->type == WE_UNKNOWN && file[0]) out->type = has_ext(file, VIDEO_EXT) ? WE_VIDEO : !strcasecmp(file, "scene.json") ? WE_SCENE : has_ext(file, (const char *const[]){ "html", "htm", NULL }) ? WE_WEB : WE_UNKNOWN;
    cpy(out->dir, sizeof out->dir, real);
    cpy(out->id, sizeof out->id, base);
    if (file[0] && file[0] != '/' && !strstr(file, "..") && (join(out->file, sizeof out->file, real, file) || !exists(out->file))) out->file[0] = 0;
    if (prev[0] && prev[0] != '/' && !strstr(prev, "..") && (join(out->preview, sizeof out->preview, real, prev) || !exists(out->preview))) out->preview[0] = 0;
    if (!out->preview[0]) {                                        /* most folders have one even when project.json forgets it */
        static const char *const p[] = { "preview.jpg", "preview.gif", "preview.png", "preview.jpeg", NULL };
        for (int i = 0; p[i]; i++) { if (!join(out->preview, sizeof out->preview, real, p[i]) && exists(out->preview)) break; out->preview[0] = 0; }
    }
    return 0;
}

/* ---------------------------------------------------------------- scanning */
static void add(WEList *l, const WEItem *it) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].dir, it->dir)) return;   /* the same folder through two roots */
    if (l->n == l->cap) { int c = l->cap ? l->cap * 2 : 64; WEItem *v = realloc(l->v, (size_t)c * sizeof *v); if (!v) return; l->v = v; l->cap = c; }
    l->v[l->n++] = *it;
}
static void scan_dir(WEList *l, const char *dir, int bundled) {
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[PATH_MAX]; if (join(p, sizeof p, dir, e->d_name)) continue;
        WEItem it;
        if (!we_load(p, &it) && it.type != WE_IMAGE) { it.bundled = bundled; add(l, &it); }   /* only real wallpaper folders */
    }
    closedir(d);
}
static void add_lib(WEList *l, const char *path) {
    char real[PATH_MAX]; if (!realpath(path, real)) return;
    for (int i = 0; i < l->nlibs; i++) if (!strcmp(l->libs[i], real)) return;
    if (l->nlibs < 16) cpy(l->libs[l->nlibs++], PATH_MAX, real);
}
/* every "path" "..." in libraryfolders.vdf */
static void read_vdf(WEList *l, const char *vdf) {
    char *s = slurp(vdf, 1 << 20); if (!s) return;
    for (char *p = s; (p = strstr(p, "\"path\"")); ) {
        p += 6; while (*p && *p != '"' && *p != '\n') p++;
        if (*p != '"') continue;
        char val[PATH_MAX]; size_t k = 0; p++;
        while (*p && *p != '"' && k + 1 < sizeof val) { if (*p == '\\' && p[1]) p++; val[k++] = *p++; }
        val[k] = 0;
        if (k) add_lib(l, val);
    }
    free(s);
}

static int by_title(const void *a, const void *b) {
    const WEItem *x = a, *y = b;
    int c = strcasecmp(x->title, y->title);
    return c ? c : strcmp(x->id, y->id);
}

int we_scan(WEList *l) {
    memset(l, 0, sizeof *l);
    const char *home = getenv("HOME"); if (!home) home = "";
    char roots[8][PATH_MAX]; int nr = 0;
    const char *env = getenv("WMWALLPAPER_STEAM");
    if (env && *env) {
        char buf[8192]; cpy(buf, sizeof buf, env);
        for (char *sv, *t = strtok_r(buf, ":", &sv); t && nr < 8; t = strtok_r(NULL, ":", &sv)) cpy(roots[nr++], PATH_MAX, t);
    } else {
        static const char *const rel[] = { ".local/share/Steam", ".steam/steam", ".steam/root", ".var/app/com.valvesoftware.Steam/.local/share/Steam",
                                           "snap/steam/common/.local/share/Steam", NULL };
        for (int i = 0; rel[i] && nr < 8; i++) if (!join(roots[nr], PATH_MAX, home, rel[i])) nr++;
    }
    for (int i = 0; i < nr; i++) {
        char p[PATH_MAX + 64];
        if (join(p, sizeof p, roots[i], "steamapps") || !exists(p)) continue;
        add_lib(l, roots[i]);
        if (!join(p, sizeof p, roots[i], "steamapps/libraryfolders.vdf")) read_vdf(l, p);
        if (!join(p, sizeof p, roots[i], "config/libraryfolders.vdf")) read_vdf(l, p);
    }
    int keep = 0;
    for (int i = 0; i < l->nlibs; i++) {
        char p[PATH_MAX + 96]; int before = l->n, had = 0;
        if (!join(p, sizeof p, l->libs[i], "steamapps/workshop/content/" WE_APPID)) { had |= exists(p); scan_dir(l, p, 0); }
        if (!join(p, sizeof p, l->libs[i], "steamapps/common/wallpaper_engine/projects/defaultprojects")) { had |= exists(p); scan_dir(l, p, 1); }
        if (!join(p, sizeof p, l->libs[i], "steamapps/common/wallpaper_engine/projects/myprojects")) scan_dir(l, p, 1);
        if (!join(p, sizeof p, l->libs[i], "steamapps/common/wallpaper_engine/assets") && exists(p)) { had = 1; if (!l->assets[0]) cpy(l->assets, sizeof l->assets, p); }
        if (had || l->n > before) { if (keep != i) memcpy(l->libs[keep], l->libs[i], PATH_MAX); keep++; }
    }
    l->nlibs = keep;
    if (l->n > 1) qsort(l->v, (size_t)l->n, sizeof *l->v, by_title);
    return l->n;
}

void we_free(WEList *l) { free(l->v); memset(l, 0, sizeof *l); }

const WEItem *we_find(const WEList *l, const char *key) {
    if (!key || !*key) return NULL;
    char real[PATH_MAX]; int isp = realpath(key, real) != NULL;
    for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].id, key) || (isp && !strcmp(l->v[i].dir, real))) return &l->v[i];
    for (int i = 0; i < l->n; i++) if (!strcasecmp(l->v[i].title, key)) return &l->v[i];
    return NULL;
}
