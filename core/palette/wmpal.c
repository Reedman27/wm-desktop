#include "wmpal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- colour spaces */
static double lin(double c) { c /= 255.0; return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
double wmpal_luminance(unsigned rgb) { return 0.2126 * lin(rgb >> 16 & 255) + 0.7152 * lin(rgb >> 8 & 255) + 0.0722 * lin(rgb & 255); }
double wmpal_contrast(unsigned a, unsigned b) {
    double x = wmpal_luminance(a) + 0.05, y = wmpal_luminance(b) + 0.05;
    return x > y ? x / y : y / x;
}
void wmpal_hex(unsigned rgb, char out[8]) { snprintf(out, 8, "#%06x", rgb & 0xFFFFFF); }

typedef struct { double l, a, b; } Lab;
static double f_lab(double t) { return t > 0.008856 ? cbrt(t) : 7.787 * t + 16.0 / 116.0; }
static Lab to_lab(unsigned r, unsigned g, unsigned b) {
    double R = lin(r), G = lin(g), B = lin(b);
    double X = (0.4124 * R + 0.3576 * G + 0.1805 * B) / 0.95047, Y = 0.2126 * R + 0.7152 * G + 0.0722 * B, Z = (0.0193 * R + 0.1192 * G + 0.9505 * B) / 1.08883;
    double fx = f_lab(X), fy = f_lab(Y), fz = f_lab(Z);
    return (Lab){ 116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz) };
}

/* HSL in 0..1 */
typedef struct { double h, s, l; } Hsl;
static Hsl to_hsl(unsigned rgb) {
    double r = (rgb >> 16 & 255) / 255.0, g = (rgb >> 8 & 255) / 255.0, b = (rgb & 255) / 255.0;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b)), d = mx - mn;
    Hsl o = { 0, 0, (mx + mn) / 2 };
    if (d > 1e-9) {
        o.s = o.l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
        o.h = mx == r ? fmod((g - b) / d + 6, 6) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
        o.h /= 6;
    }
    return o;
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
    h = fmod(fmod(h, 1) + 1, 1); s = fmin(fmax(s, 0), 1); l = fmin(fmax(l, 0), 1);
    double r, g, b;
    if (s < 1e-9) r = g = b = l;
    else { double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q; r = hue2(p, q, h + 1.0 / 3); g = hue2(p, q, h); b = hue2(p, q, h - 1.0 / 3); }
    return (unsigned)lround(r * 255) << 16 | (unsigned)lround(g * 255) << 8 | (unsigned)lround(b * 255);
}

/* move the lightness of 'c' away from 'against' until the contrast is reached (or the end of the scale) */
static unsigned ensure(unsigned c, unsigned against, double ratio) {
    Hsl h = to_hsl(c);
    int up = wmpal_luminance(against) < 0.18;                   /* dark background: get lighter */
    for (int i = 0; i < 100 && wmpal_contrast(c, against) < ratio; i++) {
        h.l += up ? 0.01 : -0.01;
        if (h.l > 1 || h.l < 0) { h.l = up ? 1 : 0; c = from_hsl(h.h, h.s, h.l); break; }
        c = from_hsl(h.h, h.s, h.l);
    }
    return c;
}
static unsigned best_text(unsigned bg, unsigned light, unsigned dark) { return wmpal_contrast(light, bg) >= wmpal_contrast(dark, bg) ? light : dark; }

/* ---------------------------------------------------------------- k-means */
#define MAXS 16384
int wmpal_from_rgb(const unsigned char *px, int w, int h, int bpp, int stride, WMPalMode mode, WMPalette *p) {
    memset(p, 0, sizeof *p);
    if (!px || w <= 0 || h <= 0 || (bpp != 3 && bpp != 4)) return -1;
    /* the sampling grid must hold at most MAXS points: count the grid itself (rounded up per axis), not w*h/step^2,
     * or sizes like 2560x1440 overshoot and the loop below stops early, never looking at the bottom rows */
    int step = 1; while ((long long)((w + step - 1) / step) * ((h + step - 1) / step) > MAXS) step++;
    Lab *s = malloc(sizeof *s * MAXS); unsigned *srgb = malloc(sizeof *srgb * MAXS);
    if (!s || !srgb) { free(s); free(srgb); return -1; }
    int n = 0;
    for (int y = 0; y < h && n < MAXS; y += step)
        for (int x = 0; x < w && n < MAXS; x += step) {
            const unsigned char *q = px + (size_t)y * (size_t)stride + (size_t)x * (size_t)bpp;
            if (bpp == 4 && q[3] < 128) continue;
            s[n] = to_lab(q[0], q[1], q[2]); srgb[n] = (unsigned)q[0] << 16 | (unsigned)q[1] << 8 | q[2]; n++;
        }
    if (!n) { free(s); free(srgb); return -1; }

    /* deterministic farthest-point start: the mean, then each next centre is the sample farthest from all chosen */
    int k = WMPAL_MAXDOM; Lab c[WMPAL_MAXDOM]; double *dmin = malloc(sizeof *dmin * (size_t)n);
    int *asg = malloc(sizeof *asg * (size_t)n);
    if (!dmin || !asg) { free(s); free(srgb); free(dmin); free(asg); return -1; }
    Lab mean = { 0, 0, 0 }; for (int i = 0; i < n; i++) { mean.l += s[i].l; mean.a += s[i].a; mean.b += s[i].b; }
    mean.l /= n; mean.a /= n; mean.b /= n;
    int first = 0; double bd = 1e300;
    for (int i = 0; i < n; i++) { double d = (s[i].l - mean.l) * (s[i].l - mean.l) + (s[i].a - mean.a) * (s[i].a - mean.a) + (s[i].b - mean.b) * (s[i].b - mean.b); if (d < bd) { bd = d; first = i; } }
    c[0] = s[first];
    for (int i = 0; i < n; i++) dmin[i] = 1e300;
    int kk = 1;
    for (; kk < k; kk++) {
        int far = -1; double fd = 0;
        for (int i = 0; i < n; i++) {
            double d = (s[i].l - c[kk - 1].l) * (s[i].l - c[kk - 1].l) + (s[i].a - c[kk - 1].a) * (s[i].a - c[kk - 1].a) + (s[i].b - c[kk - 1].b) * (s[i].b - c[kk - 1].b);
            if (d < dmin[i]) dmin[i] = d;
            if (dmin[i] > fd) { fd = dmin[i]; far = i; }
        }
        if (far < 0 || fd < 4.0) break;                          /* fewer distinct colours than k */
        c[kk] = s[far];
    }
    k = kk;
    long cnt[WMPAL_MAXDOM];
    for (int it = 0; it < 12; it++) {
        double sl[WMPAL_MAXDOM] = { 0 }, sa[WMPAL_MAXDOM] = { 0 }, sb[WMPAL_MAXDOM] = { 0 };
        memset(cnt, 0, sizeof cnt);
        for (int i = 0; i < n; i++) {
            int best = 0; double bdist = 1e300;
            for (int j = 0; j < k; j++) { double d = (s[i].l - c[j].l) * (s[i].l - c[j].l) + (s[i].a - c[j].a) * (s[i].a - c[j].a) + (s[i].b - c[j].b) * (s[i].b - c[j].b); if (d < bdist) { bdist = d; best = j; } }
            asg[i] = best; cnt[best]++; sl[best] += s[i].l; sa[best] += s[i].a; sb[best] += s[i].b;
        }
        for (int j = 0; j < k; j++) if (cnt[j]) c[j] = (Lab){ sl[j] / cnt[j], sa[j] / cnt[j], sb[j] / cnt[j] };
    }
    /* each cluster's colour: the average of its real pixels (stays in gamut, no Lab->RGB round trip) */
    double ar[WMPAL_MAXDOM] = { 0 }, ag[WMPAL_MAXDOM] = { 0 }, ab[WMPAL_MAXDOM] = { 0 };
    for (int i = 0; i < n; i++) { ar[asg[i]] += srgb[i] >> 16 & 255; ag[asg[i]] += srgb[i] >> 8 & 255; ab[asg[i]] += srgb[i] & 255; }
    int order[WMPAL_MAXDOM]; for (int j = 0; j < k; j++) order[j] = j;
    for (int a = 0; a < k; a++) for (int b = a + 1; b < k; b++) if (cnt[order[b]] > cnt[order[a]]) { int t = order[a]; order[a] = order[b]; order[b] = t; }
    double meanL = 0;
    for (int a = 0; a < k; a++) {
        int j = order[a]; if (!cnt[j]) continue;
        p->dom[p->ndom] = (unsigned)lround(ar[j] / cnt[j]) << 16 | (unsigned)lround(ag[j] / cnt[j]) << 8 | (unsigned)lround(ab[j] / cnt[j]);
        p->share[p->ndom] = (double)cnt[j] / n;
        meanL += c[j].l * p->share[p->ndom];
        p->ndom++;
    }
    free(s); free(srgb); free(dmin); free(asg);

    /* ---------------------------------------------------------------- roles */
    p->dark = mode == WMPAL_DARK ? 1 : mode == WMPAL_LIGHT ? 0 : meanL < 62;
    Hsl base = to_hsl(p->dom[0]);
    double bs = fmin(base.s, 0.35);
    if (base.s < 0.06) {                                         /* grey picture: borrow the hue of the most colourful cluster */
        for (int i = 0; i < p->ndom; i++) { Hsl t = to_hsl(p->dom[i]); if (t.s > 0.15) { base.h = t.h; bs = fmin(t.s, 0.25) * 0.6; break; } }
    }
    if (p->dark) { p->bg = from_hsl(base.h, bs, 0.10); p->bg2 = from_hsl(base.h, bs, 0.17); p->surface = from_hsl(base.h, bs * 0.9, 0.25); }
    else         { p->bg = from_hsl(base.h, bs * 0.8, 0.93); p->bg2 = from_hsl(base.h, bs * 0.8, 0.86); p->surface = from_hsl(base.h, bs * 0.7, 0.76); }

    /* accent: vivid and present; a tiny speck of colour does not count */
    int ai = -1; double best = -1;
    for (int i = 0; i < p->ndom; i++) {
        Hsl t = to_hsl(p->dom[i]);
        double light_ok = 1 - fabs(t.l - 0.5) * 1.2; if (light_ok < 0.1) light_ok = 0.1;
        /* vividness counts far more than area: a city's orange lights beat its large dull night sky */
        double score = t.s * light_ok * light_ok * sqrt(sqrt(p->share[i] < 0.01 ? p->share[i] * 0.1 : p->share[i]));
        if (score > best) { best = score; ai = i; }
    }
    Hsl ac = ai >= 0 ? to_hsl(p->dom[ai]) : base;
    if (ac.s < 0.18) { ac.h = base.h; ac.s = 0.40; }             /* the picture has no real colour: a calm tint of its hue */
    ac.s = fmin(fmax(ac.s, 0.40), 0.85);
    ac.l = p->dark ? fmin(fmax(ac.l, 0.40), 0.55) : fmin(fmax(ac.l, 0.38), 0.50);
    p->accent = from_hsl(ac.h, ac.s, ac.l);
    p->accent_dark = from_hsl(ac.h, ac.s, ac.l - 0.14);

    /* second accent: another vivid hue at least 30 degrees away, else a lighter shade of the first */
    Hsl a2 = { ac.h, ac.s, p->dark ? ac.l + 0.12 : ac.l + 0.10 }; best = -1;
    for (int i = 0; i < p->ndom; i++) {
        if (i == ai) continue;
        Hsl t = to_hsl(p->dom[i]);
        double dh = fabs(t.h - ac.h); if (dh > 0.5) dh = 1 - dh;
        if (dh < 30.0 / 360 || t.s < 0.25 || p->share[i] < 0.02) continue;
        double score = t.s * sqrt(p->share[i]);
        if (score > best) { best = score; a2 = t; }
    }
    a2.s = fmin(fmax(a2.s, 0.40), 0.85); a2.l = fmin(fmax(a2.l, 0.42), 0.62);
    p->accent2 = from_hsl(a2.h, a2.s, a2.l);

    unsigned white = from_hsl(base.h, 0.12, 0.95), black = from_hsl(base.h, 0.20, 0.08);
    p->accent_text = best_text(p->accent_dark, white, black);
    /* the title gradient runs accent -> accent_dark; its text must read on both ends */
    if (wmpal_contrast(p->accent_text, p->accent) < 4.5 || wmpal_contrast(p->accent_text, p->accent_dark) < 4.5) {
        Hsl t = to_hsl(p->accent_text == white ? p->accent : p->accent_dark);
        for (int i = 0; i < 40 && (wmpal_contrast(p->accent_text, p->accent) < 4.5 || wmpal_contrast(p->accent_text, p->accent_dark) < 4.5); i++) {
            ac.l += p->accent_text == white ? -0.01 : 0.01;
            p->accent = from_hsl(ac.h, ac.s, ac.l); p->accent_dark = from_hsl(ac.h, ac.s, ac.l - 0.14);
        }
        (void)t;
    }
    p->accent2_text = best_text(p->accent2, white, black);
    if (wmpal_contrast(p->accent2_text, p->accent2) < 4.5) p->accent2 = ensure(p->accent2, p->accent2_text, 4.5);

    p->fg = ensure(p->dark ? from_hsl(base.h, 0.10, 0.88) : from_hsl(base.h, 0.15, 0.13), p->bg2, 7.0);
    p->fg = ensure(p->fg, p->surface, 4.5);
    p->muted = ensure(p->dark ? from_hsl(base.h, 0.08, 0.58) : from_hsl(base.h, 0.10, 0.40), p->bg2, 3.0);

    /* terminal: the usual hues nudged 15% toward the accent so they belong together, readable on bg */
    static const double hue[6] = { 0, 120, 52, 218, 300, 185 };  /* red green yellow blue magenta cyan */
    double ts = fmin(fmax(ac.s, 0.45), 0.70);
    for (int i = 0; i < 6; i++) {
        double hh = hue[i] / 360, d = ac.h - hh; if (d > 0.5) d -= 1; if (d < -0.5) d += 1;
        hh += d * 0.15;
        unsigned nrm = from_hsl(hh, ts, p->dark ? 0.60 : 0.38), brt = from_hsl(hh, ts + 0.08, p->dark ? 0.72 : 0.30);
        p->ansi[1 + i] = ensure(nrm, p->bg, 4.5); p->ansi[9 + i] = ensure(brt, p->bg, 4.5);
    }
    if (p->dark) {
        p->ansi[0] = from_hsl(base.h, bs, 0.22); p->ansi[8] = ensure(from_hsl(base.h, bs * 0.6, 0.42), p->bg, 3.0);
        p->ansi[7] = ensure(from_hsl(base.h, 0.08, 0.75), p->bg, 7.0); p->ansi[15] = ensure(from_hsl(base.h, 0.05, 0.94), p->bg, 9.0);
    } else {
        p->ansi[0] = ensure(from_hsl(base.h, 0.15, 0.15), p->bg, 9.0); p->ansi[8] = ensure(from_hsl(base.h, 0.10, 0.40), p->bg, 4.5);
        p->ansi[7] = from_hsl(base.h, bs, 0.78); p->ansi[15] = from_hsl(base.h, bs * 0.5, 0.97);
    }
    return 0;
}
