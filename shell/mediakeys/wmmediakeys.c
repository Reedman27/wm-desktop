#define _POSIX_C_SOURCE 200809L
/* wmmediakeys - multimedia keys for Window Maker, with an on-screen display in the active Window Maker theme.
 *
 *   wmmediakeys [--replace] [-v]     grab the keys and run (start it from Window Maker's autostart)
 *   wmmediakeys ACTION               do one action, e.g. volume-up; goes through the running daemon (so the
 *                                    on-screen display appears) or, with no daemon, is done directly
 *   wmmediakeys status | keys        current levels / which keys exist on this keyboard
 *
 * Window Maker itself ignores XF86Audio*, XF86MonBrightness* and the launcher keys. This program grabs them on the
 * root window (like sxhkd would) and acts on them without any library beyond Xlib and Xft:
 *   volume      wpctl (PipeWire), pactl (PulseAudio or pipewire-pulse) or amixer (ALSA), whichever works
 *   media       playerctl (any MPRIS player: browsers, mpv, Spotify, ...) or mpc (MPD), as the wmmedia dockapp does
 *   brightness  /sys/class/backlight directly; brightnessctl when the file is not writable
 *   launchers   the default app from xdg-mime / xdg-settings, a known app, or what `wmsettings` says
 * No systemd, no logind, no D-Bus library. Settings live in wmsettings (mediakeys_*).
 * The display is drawn like a Window Maker menu: title bar = MenuTitleBack, body = MenuTextBack, level bar =
 * HighlightColor (MenuDisabledColor while muted), restyled when the theme file changes. */
#include "../../core/applications/wmapps.h"
#include "../../core/configuration/wmconfig.h"
#include "../../core/theme/wmthemex.h"
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#ifdef HAVE_XINERAMA
#include <X11/extensions/Xinerama.h>
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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

/* ---------------------------------------------------------------- actions and keys */
enum { A_VOLUP, A_VOLDOWN, A_MUTE, A_MICMUTE, A_PLAYPAUSE, A_PAUSE, A_STOP, A_NEXT, A_PREV,
       A_BRUP, A_BRDOWN, A_CALC, A_BROWSER, A_MAIL, A_FILES, A_MUSIC, NACT };
static const char *const ACT[NACT] = { "volume-up", "volume-down", "mute", "mic-mute", "play-pause", "pause", "stop",
    "next", "previous", "brightness-up", "brightness-down", "calculator", "browser", "mail", "files", "music" };

enum { G_AUDIO = 1, G_MEDIA = 2, G_BRIGHT = 4, G_LAUNCH = 8, G_ALL = 15 };
static const char *const GROUP[] = { "audio", "media", "brightness", "launch" };
static const struct { const char *sym; int act, group; } KEYS[] = {
    { "XF86AudioRaiseVolume", A_VOLUP, G_AUDIO },   { "XF86AudioLowerVolume", A_VOLDOWN, G_AUDIO },
    { "XF86AudioMute", A_MUTE, G_AUDIO },           { "XF86AudioMicMute", A_MICMUTE, G_AUDIO },
    { "XF86AudioPlay", A_PLAYPAUSE, G_MEDIA },      { "XF86AudioPause", A_PAUSE, G_MEDIA },
    { "XF86AudioStop", A_STOP, G_MEDIA },           { "XF86AudioNext", A_NEXT, G_MEDIA },
    { "XF86AudioPrev", A_PREV, G_MEDIA },
    { "XF86MonBrightnessUp", A_BRUP, G_BRIGHT },    { "XF86MonBrightnessDown", A_BRDOWN, G_BRIGHT },
    { "XF86Calculator", A_CALC, G_LAUNCH },         { "XF86WWW", A_BROWSER, G_LAUNCH },
    { "XF86HomePage", A_BROWSER, G_LAUNCH },        { "XF86Mail", A_MAIL, G_LAUNCH },
    { "XF86Explorer", A_FILES, G_LAUNCH },          { "XF86MyComputer", A_FILES, G_LAUNCH },
    { "XF86AudioMedia", A_MUSIC, G_LAUNCH },        { "XF86Music", A_MUSIC, G_LAUNCH },
};
#define NKEYS (int)(sizeof KEYS / sizeof *KEYS)

static int verbose;
static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }

/* settings: copied, because wmconfig_get's buffer only lives until the next call */
static void cfg(const char *key, const char *def, char *out, size_t n) { snprintf(out, n, "%s", wmconfig_get(key, def)); }
static int cfg_int(const char *key, int def, int lo, int hi) {
    char b[32], *end; cfg(key, "", b, sizeof b);
    long v = strtol(b, &end, 10);
    if (!*b || *end || v < lo || v > hi) return def;
    return (int)v;
}
static int key_groups(void) {
    char b[256]; cfg("mediakeys_keys", "all", b, sizeof b);
    int g = 0;
    for (char *t = strtok(b, ", "); t; t = strtok(NULL, ", ")) {
        if (!strcmp(t, "all")) g |= G_ALL;
        for (int i = 0; i < 4; i++) if (!strcmp(t, GROUP[i])) g |= 1 << i;
    }
    return g ? g : G_ALL;
}

/* ---------------------------------------------------------------- running helper programs (no shell) */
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

/* Run argv, collect up to n-1 bytes of stdout into out (may be NULL). Gives up after 2 s.
 * Returns the exit status, 127 when the program is missing, -1 on other failures. */
static int run(char *const argv[], char *out, size_t n) {
    if (verbose) { fputs("wmmediakeys: run", stderr); for (int i = 0; argv[i]; i++) fprintf(stderr, " %s", argv[i]); fputc('\n', stderr); }
    if (out && n) out[0] = 0;
    if (!in_path(argv[0])) return 127;
    int pfd[2]; if (pipe(pfd)) return -1;
    pid_t p = fork();
    if (p < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (p == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 2); }
        dup2(pfd[1], 1); close(pfd[0]); close(pfd[1]);
        execvp(argv[0], argv); _exit(127);
    }
    close(pfd[1]);
    size_t len = 0; long long end = now_ms() + 2000; int killed = 0;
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
#define RUN(out, n, ...) run((char *const[]){ __VA_ARGS__, NULL }, (out), (n))

static void trim(char *s) { size_t l = strlen(s); while (l && isspace((unsigned char)s[l - 1])) s[--l] = 0; }

/* start a program detached (double fork), so it outlives us and leaves no zombie */
static int spawn(char *const argv[]) {
    if (!in_path(argv[0])) return -1;
    pid_t p = fork();
    if (p < 0) return -1;
    if (p == 0) {
        if (fork() == 0) { setsid(); int nul = open("/dev/null", O_RDWR); if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); } execvp(argv[0], argv); _exit(127); }
        _exit(0);
    }
    int st; while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
    return 0;
}

/* ---------------------------------------------------------------- what the display shows */
typedef struct { char title[160], text[256], num[16]; int pct, dim, show; } Osd;   /* pct < 0: no bar; num: shown beside the bar instead of "pct%" */
static void osd_set(Osd *o, const char *title, const char *text, int pct, int dim) {
    snprintf(o->title, sizeof o->title, "%.159s", title); snprintf(o->text, sizeof o->text, "%.255s", text ? text : "");   /* long ones are cut, as drawn */
    o->pct = pct; o->dim = dim; o->show = 1; o->num[0] = 0;
}

/* ---------------------------------------------------------------- volume */
typedef enum { AU_NONE, AU_WPCTL, AU_PACTL, AU_AMIXER } Audio;
static const char *const AUDIO_NAME[] = { "none", "wpctl", "pactl", "amixer" };
static Audio audio_cached = (Audio)-1;

static Audio audio_detect(void) {
    char want[32]; cfg("mediakeys_audio", "auto", want, sizeof want);
    if (!strcmp(want, "wpctl")) return AU_WPCTL;
    if (!strcmp(want, "pactl")) return AU_PACTL;
    if (!strcmp(want, "amixer")) return AU_AMIXER;
    char out[256];
    if (RUN(out, sizeof out, "wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@") == 0 && strstr(out, "Volume:")) return AU_WPCTL;
    if (RUN(out, sizeof out, "pactl", "get-sink-volume", "@DEFAULT_SINK@") == 0 && strchr(out, '%')) return AU_PACTL;
    if (RUN(out, sizeof out, "amixer", "get", "Master") == 0 && strchr(out, '%')) return AU_AMIXER;
    return AU_NONE;
}
static Audio audio(void) { if ((int)audio_cached < 0) audio_cached = audio_detect(); return audio_cached; }

/* first "NN%" in s, -1 if none */
static int first_pct(const char *s) {
    for (const char *p = strchr(s, '%'); p; p = strchr(p + 1, '%')) {
        const char *b = p; while (b > s && isdigit((unsigned char)b[-1])) b--;
        if (b < p) return atoi(b);
    }
    return -1;
}

static int volume_read(Audio a, int mic, int *pct, int *muted) {
    char out[2048];
    *pct = -1; *muted = 0;
    switch (a) {
    case AU_WPCTL: {
        if (RUN(out, sizeof out, "wpctl", "get-volume", mic ? "@DEFAULT_AUDIO_SOURCE@" : "@DEFAULT_AUDIO_SINK@")) return -1;
        char *v = strstr(out, "Volume:"); if (!v) return -1;
        double d = strtod(v + 7, NULL); *pct = (int)(d * 100 + 0.5);
        *muted = strstr(out, "[MUTED]") != NULL;
        return 0; }
    case AU_PACTL:
        if (RUN(out, sizeof out, "pactl", mic ? "get-source-volume" : "get-sink-volume", mic ? "@DEFAULT_SOURCE@" : "@DEFAULT_SINK@")) return -1;
        *pct = first_pct(out); if (*pct < 0) return -1;
        if (RUN(out, sizeof out, "pactl", mic ? "get-source-mute" : "get-sink-mute", mic ? "@DEFAULT_SOURCE@" : "@DEFAULT_SINK@") == 0)
            *muted = strstr(out, "yes") != NULL;
        return 0;
    case AU_AMIXER:
        if (RUN(out, sizeof out, "amixer", "get", mic ? "Capture" : "Master")) return -1;
        *pct = first_pct(out); if (*pct < 0) return -1;
        *muted = strstr(out, "[off]") != NULL;
        return 0;
    default: return -1;
    }
}

static int volume_set(Audio a, int pct) {
    char v[16]; snprintf(v, sizeof v, "%d%%", pct);
    switch (a) {
    case AU_WPCTL:  return RUN(NULL, 0, "wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", v);
    case AU_PACTL:  return RUN(NULL, 0, "pactl", "set-sink-volume", "@DEFAULT_SINK@", v);
    case AU_AMIXER: return RUN(NULL, 0, "amixer", "-q", "sset", "Master", v);
    default: return -1;
    }
}
static int mute_set(Audio a, int mic, const char *how) {   /* how: "toggle" or "0" (unmute) */
    int unmute = !strcmp(how, "0");
    switch (a) {
    case AU_WPCTL:  return RUN(NULL, 0, "wpctl", "set-mute", mic ? "@DEFAULT_AUDIO_SOURCE@" : "@DEFAULT_AUDIO_SINK@", (char *)how);
    case AU_PACTL:  return RUN(NULL, 0, "pactl", mic ? "set-source-mute" : "set-sink-mute", mic ? "@DEFAULT_SOURCE@" : "@DEFAULT_SINK@", (char *)how);
    case AU_AMIXER: return RUN(NULL, 0, "amixer", "-q", "sset", mic ? "Capture" : "Master", unmute ? "unmute" : "toggle");
    default: return -1;
    }
}

static void do_volume(int act, Osd *o) {
    int pct, muted, mic = act == A_MICMUTE;
    Audio a = audio();
    if (a == AU_NONE || volume_read(a, mic, &pct, &muted)) {
        audio_cached = (Audio)-1; a = audio();                 /* the sound server may have (re)started: look again */
        if (a == AU_NONE || volume_read(a, mic, &pct, &muted)) {
            osd_set(o, mic ? "Microphone" : "Volume", "No audio control found (needs wpctl, pactl or amixer)", -1, 0);
            return;
        }
    }
    if (act == A_VOLUP || act == A_VOLDOWN) {
        int step = cfg_int("mediakeys_volume_step", 5, 1, 25), max = cfg_int("mediakeys_max_volume", 100, 100, 150);
        int want = pct + (act == A_VOLUP ? step : -step);
        if (want > max) want = pct > max ? pct : max;           /* never push past the limit, never jump down to it */
        if (want < 0) want = 0;
        if (want != pct) volume_set(a, want);
        if (act == A_VOLUP && muted) mute_set(a, 0, "0");      /* turning it up means you want to hear it */
    } else mute_set(a, mic, "toggle");
    volume_read(a, mic, &pct, &muted);
    if (mic) osd_set(o, muted ? "Microphone muted" : "Microphone on", NULL, pct, muted);
    else osd_set(o, muted ? "Volume (muted)" : "Volume", NULL, pct, muted);
}

/* ---------------------------------------------------------------- brightness */
static int read_long(const char *dir, const char *file, long *v) {
    char p[4096]; snprintf(p, sizeof p, "%s/%s", dir, file);
    FILE *f = fopen(p, "r"); if (!f) return -1;
    int ok = fscanf(f, "%ld", v) == 1; fclose(f);
    return ok ? 0 : -1;
}
/* the backlight to use: $WMMEDIAKEYS_BACKLIGHT, else firmware > platform > raw interfaces, as the kernel docs advise */
static int backlight_dir(char *out, size_t n) {
    const char *env = getenv("WMMEDIAKEYS_BACKLIGHT");
    if (env && *env) { snprintf(out, n, "%s", env); return 0; }
    const char *base = "/sys/class/backlight";
    struct dirent **ents; int ne = scandir(base, &ents, NULL, alphasort), best = -1;
    if (ne < 0) return -1;
    out[0] = 0;
    for (int i = 0; i < ne; i++) {
        if (ents[i]->d_name[0] != '.') {
            char d[1024], type[32] = "", tp[1100];
            snprintf(d, sizeof d, "%s/%s", base, ents[i]->d_name); snprintf(tp, sizeof tp, "%s/type", d);
            FILE *f = fopen(tp, "r"); if (f) { if (!fgets(type, sizeof type, f)) type[0] = 0; fclose(f); }
            int rank = !strncmp(type, "firmware", 8) ? 3 : !strncmp(type, "platform", 8) ? 2 : 1;
            if (rank > best) { best = rank; snprintf(out, n, "%s", d); }
        }
        free(ents[i]);
    }
    free(ents);
    return out[0] ? 0 : -1;
}

static void do_brightness(int act, Osd *o) {
    char dir[1024]; long cur, max;
    if (backlight_dir(dir, sizeof dir) || read_long(dir, "brightness", &cur) || read_long(dir, "max_brightness", &max) || max <= 0) {
        osd_set(o, "Brightness", "No backlight found (external monitors are not supported)", -1, 0);
        return;
    }
    int step = cfg_int("mediakeys_brightness_step", 5, 1, 50);
    long pct = (cur * 100 + max / 2) / max, want_pct = pct + (act == A_BRUP ? step : -step);
    if (want_pct > 100) want_pct = 100;
    if (want_pct < 1) want_pct = 1;                         /* never all the way to black */
    long want = (want_pct * max + 50) / 100;
    if (want == cur) want = cur + (act == A_BRUP ? 1 : -1);  /* coarse panels: still move one notch */
    if (want > max) want = max;
    if (want < 1) want = 1;
    if (want != cur) {
        char p[1100]; snprintf(p, sizeof p, "%s/brightness", dir);
        FILE *f = fopen(p, "w"); int ok = 0;
        if (f) { ok = fprintf(f, "%ld\n", want) > 0; ok = (fclose(f) == 0) && ok; }
        if (!ok) {                                           /* not writable for us: let brightnessctl (setuid or udev) do it */
            const char *name = strrchr(dir, '/'); name = name ? name + 1 : dir;
            char v[32]; snprintf(v, sizeof v, "%ld", want);
            if (RUN(NULL, 0, "brightnessctl", "-q", "-d", (char *)name, "set", v) != 0) {
                osd_set(o, "Brightness", "Not allowed to change it: install brightnessctl or add a udev rule (see man wmmediakeys)", -1, 0);
                return;
            }
        }
    }
    if (read_long(dir, "brightness", &cur)) cur = want;
    osd_set(o, "Brightness", NULL, (int)((cur * 100 + max / 2) / max), 0);
}

/* ---------------------------------------------------------------- media players
 * Two backends, as in the wmmedia dockapp (dockapps-collection), whose query formats and parsers this follows:
 * playerctl for MPRIS players (optionally one named player, playerctl -p) and mpc for MPD. */
typedef struct { char status[32], artist[128], title[256]; int pos, len; } Track;   /* pos/len in seconds, -1 unknown */
typedef enum { MB_NONE, MB_PLAYERCTL, MB_MPC } MediaBackend;

/* playerctl [-p PLAYER] ARGS... : argv with the player option put in front */
static int playerctl(char *out, size_t n, const char *a1, const char *a2, const char *a3) {
    char player[128]; cfg("mediakeys_player", "", player, sizeof player); trim(player);
    char *av[8]; int k = 0;
    av[k++] = "playerctl";
    if (player[0]) { av[k++] = "-p"; av[k++] = player; }
    av[k++] = (char *)a1; if (a2) av[k++] = (char *)a2; if (a3) av[k++] = (char *)a3;
    av[k] = NULL;
    return run(av, out, n);
}
static int usec_to_sec(const char *s, const char *end) {
    if (s == end) return -1;
    for (const char *p = s; p < end; p++) if (!isdigit((unsigned char)*p)) return -1;
    return (int)(strtoll(s, NULL, 10) / 1000000);
}
/* "status<TAB>artist<TAB>title<TAB>position<TAB>length" (microseconds); a title holding tabs survives */
static int parse_playerctl(const char *out, Track *t) {
    char line[1024]; const char *nl = strchr(out, '\n');
    snprintf(line, sizeof line, "%.*s", (int)(nl ? nl - out : (long)strlen(out)), out);
    char *f1 = strchr(line, '\t'); if (!f1) return 0;
    char *f2 = strchr(f1 + 1, '\t'); if (!f2) return 0;
    char *l2 = strrchr(line, '\t'), *l1 = l2; while (l1 > f2 && l1[-1] != '\t') l1--;
    char *f3 = l1 > f2 ? l1 - 1 : NULL;                      /* tab before position */
    *f1 = 0; snprintf(t->status, sizeof t->status, "%.31s", line);
    *f2 = 0; snprintf(t->artist, sizeof t->artist, "%.127s", f1 + 1);
    t->pos = t->len = -1;
    if (f3 && f3 > f2) { t->pos = usec_to_sec(l1, l2); t->len = usec_to_sec(l2 + 1, l2 + 1 + strlen(l2 + 1)); *f3 = 0; }
    snprintf(t->title, sizeof t->title, "%.255s", f2 + 1);
    return t->status[0] != 0;
}
static int parse_clock(const char *s) {                      /* "1:02:03" or "3:44" -> seconds */
    int v = 0, cur = 0, any = 0;
    for (; *s && (isdigit((unsigned char)*s) || *s == ':'); s++) { if (*s == ':') { v = (v + cur) * 60; cur = 0; } else { cur = cur * 10 + (*s - '0'); any = 1; } }
    return any ? v + cur : -1;
}
/* mpc -f '[%artist%]<US>[%title%|%file%]' status:   Artist<US>Title / [playing] #3/12   0:14/3:44 (6%) / volume: ... */
static int parse_mpc(const char *out, Track *t) {
    snprintf(t->status, sizeof t->status, "Stopped"); t->artist[0] = t->title[0] = 0; t->pos = t->len = -1;
    int no = 0, seen = 0;
    for (const char *p = out; *p; no++) {
        const char *e = strchr(p, '\n'); size_t l = e ? (size_t)(e - p) : strlen(p);
        char line[512]; snprintf(line, sizeof line, "%.*s", (int)l, p); p += l; if (*p) p++;
        int playing = !strncmp(line, "[playing]", 9), paused = !strncmp(line, "[paused]", 8);
        if (playing || paused) {
            snprintf(t->status, sizeof t->status, "%s", playing ? "Playing" : "Paused"); seen = 1;
            char *sv;                                         /* the "0:14/3:44" field */
            for (char *w = strtok_r(line + 8, " ", &sv); w; w = strtok_r(NULL, " ", &sv)) {
                char *sl = strchr(w, '/');
                if (sl && strchr(w, ':') && strchr(w, ':') < sl && isdigit((unsigned char)*w)) { t->pos = parse_clock(w); t->len = parse_clock(sl + 1); break; }
            }
        } else if (!strncmp(line, "volume:", 7)) seen = 1;
        else if (no == 0 && line[0] && strncmp(line, "ERROR", 5)) {
            char *sep = strchr(line, '\x1f');
            if (sep) { *sep = 0; snprintf(t->artist, sizeof t->artist, "%.127s", line); snprintf(t->title, sizeof t->title, "%.255s", sep + 1); }
            else snprintf(t->title, sizeof t->title, "%.255s", line);
            seen = 1;
        }
    }
    return seen;
}
static int media_query(MediaBackend b, Track *t) {
    char out[2048];
    memset(t, 0, sizeof *t); t->pos = t->len = -1;
    if (b == MB_PLAYERCTL)
        return !playerctl(out, sizeof out, "metadata", "--format", "{{status}}\t{{artist}}\t{{title}}\t{{position}}\t{{mpris:length}}") && parse_playerctl(out, t);
    if (b == MB_MPC) return !RUN(out, sizeof out, "mpc", "-f", "[%artist%]\x1f[%title%|%file%]", "status") && parse_mpc(out, t);
    return 0;
}
/* mediakeys_media: playerctl, mpc, or auto = a running MPRIS player first, else MPD */
static MediaBackend media_backend(int *installed) {
    char want[32]; cfg("mediakeys_media", "auto", want, sizeof want);
    int pc = in_path("playerctl"), mpc = in_path("mpc");
    *installed = !strcmp(want, "playerctl") ? pc : !strcmp(want, "mpc") ? mpc : pc || mpc;
    if (!strcmp(want, "playerctl")) return MB_PLAYERCTL;
    if (!strcmp(want, "mpc")) return MB_MPC;
    char out[64];
    if (pc && !playerctl(out, sizeof out, "status", NULL, NULL)) return MB_PLAYERCTL;
    if (mpc && !RUN(out, sizeof out, "mpc", "status")) return MB_MPC;
    return MB_NONE;
}
static void track_osd(const Track *t, const char *what, Osd *o) {
    char title[160], text[400];
    if (what) snprintf(title, sizeof title, "%s (%s)", what, t->status[0] ? t->status : "Media");
    else snprintf(title, sizeof title, "%s", t->status[0] ? t->status : "Media");
    snprintf(text, sizeof text, "%s%s%s", t->artist, t->artist[0] && t->title[0] ? " - " : "", t->title);
    int pct = t->len > 0 && t->pos >= 0 ? (int)((long long)t->pos * 100 / t->len) : -1;
    osd_set(o, title, text, pct > 100 ? 100 : pct, 0);
    if (pct >= 0) snprintf(o->num, sizeof o->num, "%d:%02d", t->pos / 60, t->pos % 60);
}
static void do_media(int act, Osd *o) {
    static const char *const pc[] = { [A_PLAYPAUSE] = "play-pause", [A_PAUSE] = "pause", [A_STOP] = "stop", [A_NEXT] = "next", [A_PREV] = "previous" };
    static const char *const mp[] = { [A_PLAYPAUSE] = "toggle", [A_PAUSE] = "pause", [A_STOP] = "stop", [A_NEXT] = "next", [A_PREV] = "prev" };
    int installed; MediaBackend b = media_backend(&installed);
    if (!installed) { osd_set(o, "Media", "Needs playerctl (MPRIS players) or mpc (MPD)", -1, 0); return; }
    int rc = b == MB_PLAYERCTL ? playerctl(NULL, 0, pc[act], NULL, NULL) : b == MB_MPC ? RUN(NULL, 0, "mpc", "-q", (char *)mp[act]) : 1;
    if (rc != 0) { osd_set(o, "Media", "No media player is running", -1, 0); return; }
    struct timespec ts = { 0, 250 * 1000000L }; nanosleep(&ts, NULL);   /* players report their new state a moment later */
    Track t;
    if (!media_query(b, &t)) { osd_set(o, "Media", NULL, -1, 0); return; }
    track_osd(&t, act == A_NEXT ? "Next" : act == A_PREV ? "Previous" : NULL, o);
}

/* ---------------------------------------------------------------- launcher keys */
static WMAppRegistry reg; static time_t reg_time;
static const WMApp *app_find(const char *id) {
    if (!id || !*id) return NULL;
    if (!reg_time || time(NULL) - reg_time > 60) { wmapps_free(&reg); wmapps_scan(&reg, NULL, NULL); reg_time = time(NULL); }
    char b[256]; snprintf(b, sizeof b, "%s", id); trim(b);
    size_t l = strlen(b); if (l > 8 && !strcmp(b + l - 8, ".desktop")) b[l - 8] = 0;
    return wmapps_find(&reg, b);
}
/* an app ID from the registry, or else a command line */
static int launch(const char *what, char *name, size_t nn) {
    char term[256], err[256]; cfg("terminal", "xterm -e", term, sizeof term);
    const WMApp *a = app_find(what);
    if (a) { snprintf(name, nn, "%s", a->name); return wmapps_launch(a, NULL, 0, term, err, sizeof err); }
    char **av; size_t ac;
    if (wmapps_tokenize(what, &av, &ac) || !ac) return -1;
    int rc = spawn(av);
    if (!rc) snprintf(name, nn, "%s", av[0]);
    wmapps_argv_free(av);
    return rc;
}

static void do_launch(int act, Osd *o) {
    static const char *const key[] = { [A_CALC] = "mediakeys_calculator", [A_BROWSER] = "mediakeys_browser", [A_MAIL] = "mediakeys_mail", [A_FILES] = "mediakeys_files", [A_MUSIC] = "mediakeys_music" };
    static const char *const label[] = { [A_CALC] = "Calculator", [A_BROWSER] = "Web browser", [A_MAIL] = "Mail", [A_FILES] = "Files", [A_MUSIC] = "Music" };
    /* the freedesktop default handler first; known programs when there is none */
    static const char *const mime[] = { [A_BROWSER] = "x-scheme-handler/https", [A_MAIL] = "x-scheme-handler/mailto", [A_FILES] = "inode/directory", [A_MUSIC] = "audio/mpeg" };
    static const char *const known[][12] = {
        [A_CALC] = { "org.gnome.Calculator", "gnome-calculator", "galculator", "qalculate-gtk", "io.github.Qalculate", "org.kde.kcalc", "kcalc", "mate-calc", "xcalc" },
        [A_BROWSER] = { "firefox", "org.mozilla.firefox", "chromium", "org.chromium.Chromium", "google-chrome", "brave-browser", "librewolf", "falkon", "epiphany" },
        [A_MAIL] = { "thunderbird", "org.mozilla.Thunderbird", "net.thunderbird.Thunderbird", "claws-mail", "sylpheed", "evolution", "geary" },
        [A_FILES] = { "wmfiles", "pcmanfm", "thunar", "nautilus", "spacefm", "rox" },
        [A_MUSIC] = { "audacious", "deadbeef", "strawberry", "rhythmbox", "lollypop", "clementine", "vlc" },
    };
    char want[512], name[256], def[256]; cfg(key[act], "", want, sizeof want); trim(want);
    if (want[0]) {
        if (!launch(want, name, sizeof name)) return;
        char t[600]; snprintf(t, sizeof t, "Cannot start \"%s\"", want); osd_set(o, label[act], t, -1, 0); return;
    }
    def[0] = 0;
    if (act == A_BROWSER && RUN(def, sizeof def, "xdg-settings", "get", "default-web-browser") == 0) trim(def);
    if (!def[0] && act != A_CALC && RUN(def, sizeof def, "xdg-mime", "query", "default", (char *)mime[act]) == 0) trim(def);
    if (def[0] && app_find(def) && !launch(def, name, sizeof name)) return;
    for (int i = 0; known[act][i]; i++)
        if ((app_find(known[act][i]) || in_path(known[act][i])) && !launch(known[act][i], name, sizeof name)) return;
    char t[256]; snprintf(t, sizeof t, "None found: wmsettings set %s APP", key[act]);
    osd_set(o, label[act], t, -1, 0);
}

static void do_action(int act, Osd *o) {
    memset(o, 0, sizeof *o); o->pct = -1;
    if (act <= A_MICMUTE) do_volume(act, o);
    else if (act <= A_PREV) do_media(act, o);
    else if (act <= A_BRDOWN) do_brightness(act, o);
    else do_launch(act, o);
}

static void print_osd(const Osd *o) {
    if (!o->show) return;
    printf("%s", o->title);
    if (o->pct >= 0 && o->num[0]) printf(" %s", o->num);
    else if (o->pct >= 0) printf(" %d%%", o->pct);
    if (o->text[0]) printf(": %s", o->text);
    putchar('\n');
}

/* ---------------------------------------------------------------- X: on-screen display */
static Display *dpy;
static WMThemeX th; static int have_theme;
static Window osd, ctl;
static Osd shown; static long long osd_until;
static int osd_w, osd_h, title_h;
static Atom a_sel, a_msg;
#define OSD_W 300
#define PAD 10
#define BAR_H 12

static void osd_layout(void) {
    title_h = wmx_font_height(th.title_font) + 8;
    int body = 0, fh = wmx_font_height(th.font);
    if (shown.pct >= 0) body += (BAR_H > fh ? BAR_H : fh);
    if (shown.text[0]) body += (body ? 6 : 0) + fh;
    osd_w = OSD_W; osd_h = title_h + (body ? body + 2 * PAD : 0);
}

/* centre horizontally on the monitor holding the pointer, low on the screen, like a TV volume bar */
static void osd_place(int *x, int *y) {
    int sc = DefaultScreen(dpy), mx = 0, my = 0, mw = DisplayWidth(dpy, sc), mh = DisplayHeight(dpy, sc);
#ifdef HAVE_XINERAMA
    Window r, c; int px, py, wx, wy; unsigned m;
    if (XineramaIsActive(dpy) && XQueryPointer(dpy, DefaultRootWindow(dpy), &r, &c, &px, &py, &wx, &wy, &m)) {
        int n; XineramaScreenInfo *s = XineramaQueryScreens(dpy, &n);
        for (int i = 0; s && i < n; i++)
            if (px >= s[i].x_org && px < s[i].x_org + s[i].width && py >= s[i].y_org && py < s[i].y_org + s[i].height) {
                mx = s[i].x_org; my = s[i].y_org; mw = s[i].width; mh = s[i].height; break;
            }
        if (s) XFree(s);
    }
#endif
    *x = mx + (mw - osd_w) / 2; *y = my + mh - osd_h - mh / 8;
}

static void osd_draw(void) {
    if (!osd || !have_theme) return;
    int sc = DefaultScreen(dpy);
    GC gc = XCreateGC(dpy, osd, 0, NULL);
    XftDraw *d = XftDrawCreate(dpy, osd, DefaultVisual(dpy, sc), DefaultColormap(dpy, sc));
    Pixmap pm = wmthemex_texture(dpy, &th, &th.title_tex, osd_w, title_h);
    if (pm) { XCopyArea(dpy, pm, osd, gc, 0, 0, (unsigned)osd_w, (unsigned)title_h, 0, 0); XFreePixmap(dpy, pm); }
    else { XSetForeground(dpy, gc, th.title_face); XFillRectangle(dpy, osd, gc, 0, 0, (unsigned)osd_w, (unsigned)title_h); }
    int bh = osd_h - title_h;
    if (bh > 0) {
        pm = wmthemex_texture(dpy, &th, &th.text_tex, osd_w, bh);
        if (pm) { XCopyArea(dpy, pm, osd, gc, 0, 0, (unsigned)osd_w, (unsigned)bh, 0, title_h); XFreePixmap(dpy, pm); }
        else { XSetForeground(dpy, gc, th.face); XFillRectangle(dpy, osd, gc, 0, title_h, (unsigned)osd_w, (unsigned)bh); }
    }
    /* bevels as on a Window Maker menu */
    XSetForeground(dpy, gc, th.title_light); XDrawLine(dpy, osd, gc, 0, 0, osd_w - 1, 0);
    XSetForeground(dpy, gc, th.title_dark);  XDrawLine(dpy, osd, gc, 0, title_h - 1, osd_w - 1, title_h - 1);
    if (bh > 0) {
        XSetForeground(dpy, gc, th.light); XDrawLine(dpy, osd, gc, 0, title_h, 0, osd_h - 1);
        XSetForeground(dpy, gc, th.dark);  XDrawLine(dpy, osd, gc, 0, osd_h - 1, osd_w - 1, osd_h - 1); XDrawLine(dpy, osd, gc, osd_w - 1, title_h, osd_w - 1, osd_h - 1);
    }
    /* title, ellipsized */
    char t[200]; snprintf(t, sizeof t, "%s", shown.title);
    int len = (int)strlen(t), maxw = osd_w - 2 * PAD;
    if (wmx_text_width(dpy, th.title_font, t, len) > maxw) {
        while (len > 0 && wmx_text_width(dpy, th.title_font, t, len) > maxw - 12) { len--; while (len && ((unsigned char)t[len] & 0xC0) == 0x80) len--; }
        t[len] = 0; strncat(t, "\xE2\x80\xA6", 4); len = (int)strlen(t);
    }
    XftDrawStringUtf8(d, &th.xtitle_text, th.title_font, PAD, (title_h - wmx_font_height(th.title_font)) / 2 + th.title_font->ascent, (const FcChar8 *)t, len);
    int fh = wmx_font_height(th.font), y = title_h + PAD;
    if (shown.pct >= 0) {
        char num[16]; if (shown.num[0]) snprintf(num, sizeof num, "%s", shown.num); else snprintf(num, sizeof num, "%d%%", shown.pct);
        int nw = wmx_text_width(dpy, th.font, "100%", 4), nw2 = wmx_text_width(dpy, th.font, num, (int)strlen(num)), row = BAR_H > fh ? BAR_H : fh;
        if (nw2 > nw) nw = nw2;
        int bx = PAD, by = y + (row - BAR_H) / 2, bw = osd_w - 3 * PAD - nw;
        /* sunken trough, filled in the highlight colour (the disabled colour while muted) */
        XSetForeground(dpy, gc, th.dark);  XDrawLine(dpy, osd, gc, bx, by, bx + bw - 1, by); XDrawLine(dpy, osd, gc, bx, by, bx, by + BAR_H - 1);
        XSetForeground(dpy, gc, th.light); XDrawLine(dpy, osd, gc, bx, by + BAR_H - 1, bx + bw - 1, by + BAR_H - 1); XDrawLine(dpy, osd, gc, bx + bw - 1, by, bx + bw - 1, by + BAR_H - 1);
        int p = shown.pct > 100 ? 100 : shown.pct, fill = (bw - 4) * p / 100;
        if (fill > 0) { XSetForeground(dpy, gc, shown.dim ? th.disabled : th.hi); XFillRectangle(dpy, osd, gc, bx + 2, by + 2, (unsigned)fill, BAR_H - 4); }
        XftDrawStringUtf8(d, shown.dim ? &th.xdisabled : &th.xtext, th.font, osd_w - PAD - wmx_text_width(dpy, th.font, num, (int)strlen(num)),
                          y + (row - fh) / 2 + th.font->ascent, (const FcChar8 *)num, (int)strlen(num));
        y += row + 6;
    }
    if (shown.text[0]) {
        char b[300]; snprintf(b, sizeof b, "%s", shown.text);
        int l = (int)strlen(b);
        if (wmx_text_width(dpy, th.font, b, l) > maxw) {
            while (l > 0 && wmx_text_width(dpy, th.font, b, l) > maxw - 12) { l--; while (l && ((unsigned char)b[l] & 0xC0) == 0x80) l--; }
            b[l] = 0; strncat(b, "\xE2\x80\xA6", 4); l = (int)strlen(b);
        }
        XftDrawStringUtf8(d, &th.xtext, th.font, PAD, y + th.font->ascent, (const FcChar8 *)b, l);
    }
    XftDrawDestroy(d); XFreeGC(dpy, gc); XFlush(dpy);
}

static void osd_show(const Osd *o) {
    if (!o->show) return;
    char on[8]; cfg("mediakeys_osd", "on", on, sizeof on);
    if (!strcmp(on, "off") || !have_theme) return;
    if (wmthemex_changed(&th)) wmthemex_load(dpy, &th, NULL, NULL);
    shown = *o;
    osd_layout();
    int x, y; osd_place(&x, &y);
    if (!osd) {
        XSetWindowAttributes a; a.override_redirect = True; a.event_mask = ExposureMask | ButtonPressMask;
        a.border_pixel = th.border; a.background_pixmap = None;
        osd = XCreateWindow(dpy, DefaultRootWindow(dpy), x, y, (unsigned)osd_w, (unsigned)osd_h, 1, CopyFromParent, InputOutput, CopyFromParent,
                            CWOverrideRedirect | CWEventMask | CWBorderPixel | CWBackPixmap, &a);
        XClassHint ch = { "wmmediakeys", "WMMediaKeys" }; XSetClassHint(dpy, osd, &ch); XStoreName(dpy, osd, "wmmediakeys");
        Atom type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False), notif = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_NOTIFICATION", False);
        XChangeProperty(dpy, osd, type, XA_ATOM, 32, PropModeReplace, (unsigned char *)&notif, 1);
    } else {
        XSetWindowBorder(dpy, osd, th.border);
        XMoveResizeWindow(dpy, osd, x, y, (unsigned)osd_w, (unsigned)osd_h);
    }
    XMapRaised(dpy, osd);
    osd_draw();
    osd_until = now_ms() + cfg_int("mediakeys_osd_timeout", 1500, 300, 10000);
}
static void osd_hide(void) { if (osd) { XUnmapWindow(dpy, osd); XFlush(dpy); } osd_until = 0; }

/* ---------------------------------------------------------------- X: grabbing the keys */
static int grab_failed;
static int (*old_handler)(Display *, XErrorEvent *);
static int on_xerror(Display *d, XErrorEvent *e) {
    if (e->error_code == BadAccess && e->request_code == 33 /* X_GrabKey */) { grab_failed = 1; return 0; }
    if (e->error_code == BadWindow || e->error_code == BadDrawable) return 0;   /* a window that went away meanwhile */
    return old_handler(d, e);
}
static unsigned numlock_mask(void) {
    XModifierKeymap *m = XGetModifierMapping(dpy); unsigned mask = 0;
    KeyCode nl = XKeysymToKeycode(dpy, XStringToKeysym("Num_Lock"));
    for (int i = 0; m && nl && i < 8 * m->max_keypermod; i++) if (m->modifiermap[i] == nl) mask = 1u << (i / m->max_keypermod);
    if (m) XFreeModifiermap(m);
    return mask;
}

typedef struct { KeyCode code; int state; } Grab;            /* state: 0 not on keyboard / not wanted, 1 grabbed, -1 taken by someone else */
static Grab grabs[NKEYS];
static unsigned nl_mask;

static void grab_keys(int quiet) {
    Window root = DefaultRootWindow(dpy);
    int groups = key_groups(), ok = 0, taken = 0;
    char taken_names[512] = "";
    nl_mask = numlock_mask();
    unsigned mods[] = { 0, LockMask, nl_mask, LockMask | nl_mask };
    XSync(dpy, False);
    for (int i = 0; i < NKEYS; i++) {
        if (grabs[i].state == 1) { ok++; continue; }
        KeySym ks = XStringToKeysym(KEYS[i].sym);
        grabs[i].code = ks == NoSymbol ? 0 : XKeysymToKeycode(dpy, ks);
        grabs[i].state = 0;
        if (!grabs[i].code || !(groups & KEYS[i].group)) continue;
        int dup = 0; for (int j = 0; j < i; j++) if (grabs[j].state == 1 && grabs[j].code == grabs[i].code) dup = 1;
        if (dup) continue;
        grab_failed = 0;
        for (int m = 0; m < 4; m++) XGrabKey(dpy, grabs[i].code, mods[m], root, False, GrabModeAsync, GrabModeAsync);
        XSync(dpy, False);
        if (grab_failed) {
            for (int m = 0; m < 4; m++) XUngrabKey(dpy, grabs[i].code, mods[m], root);
            grabs[i].state = -1; taken++;
            if (strlen(taken_names) + strlen(KEYS[i].sym) + 2 < sizeof taken_names) { strcat(taken_names, " "); strcat(taken_names, KEYS[i].sym); }
        } else { grabs[i].state = 1; ok++; }
    }
    XSync(dpy, False);
    if (!quiet) {
        fprintf(stderr, "wmmediakeys: grabbed %d keys", ok);
        if (taken) fprintf(stderr, "; %d already taken by another program (sxhkd, xbindkeys, a dockapp?):%s", taken, taken_names);
        fputc('\n', stderr);
    }
}
static void ungrab_keys(void) {
    for (int i = 0; i < NKEYS; i++) if (grabs[i].state == 1) XUngrabKey(dpy, grabs[i].code, AnyModifier, DefaultRootWindow(dpy));
    memset(grabs, 0, sizeof grabs);
}
static int key_action(KeyCode code) {
    for (int i = 0; i < NKEYS; i++) if (grabs[i].state == 1 && grabs[i].code == code) return KEYS[i].act;
    return -1;
}

static int action_index(const char *s) { for (int i = 0; i < NACT; i++) if (!strcmp(ACT[i], s)) return i; return -1; }

static void open_display(void) {
    if (!dpy) dpy = XOpenDisplay(NULL);
    if (!dpy) return;
    char sel[64]; snprintf(sel, sizeof sel, "_WM_DESKTOP_MEDIAKEYS_S%d", DefaultScreen(dpy));
    a_sel = XInternAtom(dpy, sel, False); a_msg = XInternAtom(dpy, "_WM_DESKTOP_MEDIAKEYS", False);
}

/* ---------------------------------------------------------------- commands */
static void usage(FILE *f) {
    fputs("usage: wmmediakeys [--replace] [-v]        grab the multimedia keys and run\n"
          "       wmmediakeys ACTION                  one action (through the running wmmediakeys, else directly)\n"
          "       wmmediakeys status | keys | --help\n"
          "actions:", f);
    for (int i = 0; i < NACT; i++) fprintf(f, " %s", ACT[i]);
    fputc('\n', f);
}

static int cmd_status(void) {
    int pct, muted; Audio a = audio();
    if (a != AU_NONE && !volume_read(a, 0, &pct, &muted)) printf("volume      %d%%%s (%s)\n", pct, muted ? " muted" : "", AUDIO_NAME[a]);
    else printf("volume      unavailable (needs wpctl, pactl or amixer)\n");
    if (a != AU_NONE && !volume_read(a, 1, &pct, &muted)) printf("microphone  %d%%%s\n", pct, muted ? " muted" : "");
    char dir[1024]; long cur, max;
    if (!backlight_dir(dir, sizeof dir) && !read_long(dir, "brightness", &cur) && !read_long(dir, "max_brightness", &max) && max > 0)
        printf("brightness  %ld%% (%s)\n", (cur * 100 + max / 2) / max, dir);
    else printf("brightness  unavailable (no backlight)\n");
    int installed; MediaBackend mb = media_backend(&installed); Track t;
    if (!installed) printf("player      unavailable (needs playerctl or mpc)\n");
    else if (mb == MB_NONE || !media_query(mb, &t)) printf("player      none running\n");
    else {
        printf("player      %s%s%s%s%s", t.status, t.artist[0] || t.title[0] ? ": " : "", t.artist, t.artist[0] && t.title[0] ? " - " : "", t.title);
        if (t.len > 0 && t.pos >= 0) printf(" [%d:%02d/%d:%02d]", t.pos / 60, t.pos % 60, t.len / 60, t.len % 60);
        printf(" (%s)\n", mb == MB_MPC ? "mpc" : "playerctl");
    }
    open_display();
    if (dpy) printf("daemon      %s\n", XGetSelectionOwner(dpy, a_sel) != None ? "running" : "not running");
    return 0;
}

static int cmd_keys(void) {
    open_display();
    int groups = key_groups();
    for (int i = 0; i < NKEYS; i++) {
        KeySym ks = XStringToKeysym(KEYS[i].sym);
        int code = dpy && ks != NoSymbol ? XKeysymToKeycode(dpy, ks) : 0;
        const char *g = GROUP[KEYS[i].group == G_AUDIO ? 0 : KEYS[i].group == G_MEDIA ? 1 : KEYS[i].group == G_BRIGHT ? 2 : 3];
        printf("%-22s %-16s %-11s %s\n", KEYS[i].sym, ACT[KEYS[i].act], g,
               !dpy ? "(no display)" : !code ? "not on this keyboard map" : !(groups & KEYS[i].group) ? "off (mediakeys_keys)" : "on");
    }
    return 0;
}

static int cmd_action(int act) {
    open_display();
    Window owner = dpy ? XGetSelectionOwner(dpy, a_sel) : None;
    if (owner != None) {                                       /* the daemon does it and shows the display */
        XEvent ev; memset(&ev, 0, sizeof ev);
        ev.xclient.type = ClientMessage; ev.xclient.window = owner; ev.xclient.message_type = a_msg; ev.xclient.format = 32;
        ev.xclient.data.l[0] = act;
        XSendEvent(dpy, owner, False, NoEventMask, &ev); XSync(dpy, False);
        return 0;
    }
    Osd o; do_action(act, &o); print_osd(&o);
    return 0;
}

static volatile sig_atomic_t quit;
static void on_signal(int s) { (void)s; quit = 1; }

static int cmd_daemon(int replace) {
    open_display();
    if (!dpy) { fputs("wmmediakeys: cannot open the X display\n", stderr); return 1; }
    old_handler = XSetErrorHandler(on_xerror);
    Window root = DefaultRootWindow(dpy);
    Window prev = XGetSelectionOwner(dpy, a_sel);
    if (prev != None && !replace) { fputs("wmmediakeys: already running (use --replace to take over)\n", stderr); return 1; }
    ctl = XCreateSimpleWindow(dpy, root, -10, -10, 1, 1, 0, 0, 0);
    XClassHint ch = { "wmmediakeys", "WMMediaKeysControl" }; XSetClassHint(dpy, ctl, &ch);
    XSetSelectionOwner(dpy, a_sel, ctl, CurrentTime);
    if (XGetSelectionOwner(dpy, a_sel) != ctl) { fputs("wmmediakeys: could not become the owner\n", stderr); return 1; }
    int r = wmthemex_load(dpy, &th, NULL, NULL);
    have_theme = r >= 0;
    if (have_theme) fprintf(stderr, "wmmediakeys: theme from %d Window Maker defaults file%s\n", r, r == 1 ? "" : "s");
    else fputs("wmmediakeys: no font could be loaded; the on-screen display is off\n", stderr);
    XSelectInput(dpy, root, KeyPressMask);
    grab_keys(prev != None);
    if (prev != None) {                                        /* the old instance lets go of its grabs as it exits */
        for (int tries = 0; tries < 20; tries++) {
            int missing = 0; for (int i = 0; i < NKEYS; i++) if (grabs[i].state == -1) { grabs[i].state = 0; missing = 1; }
            if (!missing) break;
            struct timespec ts = { 0, 100 * 1000000L }; nanosleep(&ts, NULL);
            grab_keys(1);
        }
        grab_keys(0);
    }
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
    signal(SIGCHLD, SIG_DFL);
    int xfd = ConnectionNumber(dpy);
    while (!quit) {
        while (XPending(dpy)) {
            XEvent ev; XNextEvent(dpy, &ev);
            int act = -1;
            if (ev.type == KeyPress) act = key_action((KeyCode)ev.xkey.keycode);
            else if (ev.type == ClientMessage && ev.xclient.message_type == a_msg) act = (int)ev.xclient.data.l[0];
            else if (ev.type == SelectionClear && ev.xselectionclear.selection == a_sel) { fputs("wmmediakeys: replaced by a new instance\n", stderr); quit = 1; break; }
            else if (ev.type == Expose && ev.xexpose.window == osd && !ev.xexpose.count) osd_draw();
            else if (ev.type == ButtonPress && ev.xbutton.window == osd) osd_hide();
            else if (ev.type == MappingNotify && ev.xmapping.request != MappingPointer) {
                XRefreshKeyboardMapping(&ev.xmapping); ungrab_keys(); grab_keys(0);   /* setxkbmap / xmodmap moved the keys */
            }
            if (act >= 0 && act < NACT) {
                Osd o; do_action(act, &o);
                if (verbose) print_osd(&o), fflush(stdout);
                osd_show(&o);
            }
        }
        if (quit) break;
        int timeout = -1;
        if (osd_until) { long long left = osd_until - now_ms(); if (left <= 0) { osd_hide(); continue; } timeout = (int)left; }
        struct pollfd p = { xfd, POLLIN, 0 };
        poll(&p, 1, timeout);
    }
    ungrab_keys();
    XCloseDisplay(dpy);
    return 0;
}

int main(int argc, char **argv) {
    int replace = 0; const char *cmd = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) verbose = 1;
        else if (!strcmp(argv[i], "--replace")) replace = 1;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(stdout); return 0; }
        else if (!cmd && argv[i][0] != '-') cmd = argv[i];
        else { usage(stderr); return 2; }
    }
    if (!cmd) return cmd_daemon(replace);
    if (!strcmp(cmd, "status")) return cmd_status();
    if (!strcmp(cmd, "keys")) return cmd_keys();
    int act = action_index(cmd);
    if (act < 0) { fprintf(stderr, "wmmediakeys: unknown action %s\n", cmd); usage(stderr); return 2; }
    return cmd_action(act);
}
