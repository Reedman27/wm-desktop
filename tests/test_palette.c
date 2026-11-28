/* Unit tests for WMPal: dominant colours, dark/light choice, contrast guarantees of every text role,
 * determinism, odd inputs (grey, one colour, transparent, tiny, huge stride). */
#include "../core/palette/wmpal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static unsigned char *img(int w, int h, unsigned (*f)(int, int, int, int)) {
    unsigned char *p = malloc((size_t)w * h * 3);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { unsigned c = f(x, y, w, h); unsigned char *q = p + ((size_t)y * w + x) * 3; q[0] = c >> 16; q[1] = c >> 8 & 255; q[2] = c & 255; }
    return p;
}
static unsigned night(int x, int y, int w, int h) { (void)x; (void)w; return y < h * 3 / 4 ? 0x0b1a3a : (x % 7 ? 0x14243f : 0xf08a24); }  /* dark blue sky, orange lights */
static unsigned beach(int x, int y, int w, int h) { (void)x; (void)w; return y < h / 2 ? 0xbfe3f5 : y < h * 9 / 10 ? 0xf2e2b8 : 0x1f8a9e; } /* pale sky, sand, a strip of sea */
static unsigned grey(int x, int y, int w, int h) { (void)w; (void)h; return ((x + y) & 1) ? 0x404040 : 0x606060; }
static unsigned flat(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; return 0x7a2fb0; }
static unsigned rainbow(int x, int y, int w, int h) { (void)y; (void)h; int s = x * 6 / w; static const unsigned c[6] = { 0xe02020, 0xe0a020, 0x20c040, 0x2080e0, 0x8030d0, 0x20c0c0 }; return c[s]; }

static double hue_of(unsigned c) {
    double r = (c >> 16 & 255) / 255.0, g = (c >> 8 & 255) / 255.0, b = (c & 255) / 255.0, mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b)), d = mx - mn;
    if (d < 1e-9) return -1;
    double h = mx == r ? fmod((g - b) / d + 6, 6) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
    return h * 60;
}

static void roles_ok(const WMPalette *p) {
    CHECK(wmpal_contrast(p->fg, p->bg2) >= 7.0);
    CHECK(wmpal_contrast(p->fg, p->surface) >= 4.5);
    CHECK(wmpal_contrast(p->muted, p->bg2) >= 3.0);
    CHECK(wmpal_contrast(p->accent_text, p->accent) >= 4.5);
    CHECK(wmpal_contrast(p->accent_text, p->accent_dark) >= 4.5);
    CHECK(wmpal_contrast(p->accent2_text, p->accent2) >= 4.5);
    for (int i = 1; i < 7; i++) { CHECK(wmpal_contrast(p->ansi[i], p->bg) >= 4.5); CHECK(wmpal_contrast(p->ansi[i + 8], p->bg) >= 4.5); }
    CHECK(wmpal_contrast(p->ansi[7], p->bg) >= 4.5 || !p->dark);
    double sum = 0; for (int i = 0; i < p->ndom; i++) { sum += p->share[i]; if (i) CHECK(p->share[i] <= p->share[i - 1]); }
    CHECK(fabs(sum - 1.0) < 1e-6);
    CHECK(p->dark ? wmpal_luminance(p->bg) < 0.05 : wmpal_luminance(p->bg) > 0.7);
}

int main(void) {
    WMPalette p, q;
    char h[8];
    wmpal_hex(0x0a0B0c, h); CHECK(!strcmp(h, "#0a0b0c"));
    CHECK(fabs(wmpal_contrast(0xffffff, 0x000000) - 21.0) < 0.01);
    CHECK(fabs(wmpal_contrast(0x777777, 0x777777) - 1.0) < 1e-9);
    CHECK(fabs(wmpal_luminance(0xffffff) - 1.0) < 1e-9);

    int w = 240, ht = 160;
    unsigned char *a = img(w, ht, night);
    CHECK(!wmpal_from_rgb(a, w, ht, 3, w * 3, WMPAL_AUTO, &p));
    CHECK(p.dark == 1);
    CHECK(p.ndom >= 2 && p.dom[0] == 0x0b1a3a);           /* the sky is the biggest cluster, exactly its colour */
    double ah = hue_of(p.accent); CHECK(ah > 15 && ah < 45);   /* the orange lights, not the dull blue, are the accent */
    double bh = hue_of(p.bg); CHECK(bh > 200 && bh < 240);   /* background tinted with the sky's hue */
    roles_ok(&p);
    CHECK(!wmpal_from_rgb(a, w, ht, 3, w * 3, WMPAL_AUTO, &q)); CHECK(!memcmp(&p, &q, sizeof p));   /* deterministic */
    CHECK(!wmpal_from_rgb(a, w, ht, 3, w * 3, WMPAL_LIGHT, &q)); CHECK(q.dark == 0); roles_ok(&q);
    free(a);

    a = img(w, ht, beach);
    CHECK(!wmpal_from_rgb(a, w, ht, 3, w * 3, WMPAL_AUTO, &p));
    CHECK(p.dark == 0); roles_ok(&p);
    ah = hue_of(p.accent); CHECK(ah > 170 && ah < 210);    /* the sea strip: the only vivid colour */
    CHECK(!wmpal_from_rgb(a, w, ht, 3, w * 3, WMPAL_DARK, &q)); CHECK(q.dark == 1); roles_ok(&q);
    free(a);

    a = img(w, ht, grey);
    CHECK(!wmpal_from_rgb(a, w, ht, 3, w * 3, WMPAL_AUTO, &p)); roles_ok(&p);
    free(a);
    a = img(w, ht, flat);
    CHECK(!wmpal_from_rgb(a, w, ht, 3, w * 3, WMPAL_AUTO, &p)); CHECK(p.ndom == 1 && p.dom[0] == 0x7a2fb0); roles_ok(&p);
    ah = hue_of(p.accent); CHECK(ah > 260 && ah < 290);
    free(a);
    a = img(w, ht, rainbow);
    CHECK(!wmpal_from_rgb(a, w, ht, 3, w * 3, WMPAL_AUTO, &p)); CHECK(p.ndom == 6); roles_ok(&p);
    CHECK(fabs(hue_of(p.accent2) - hue_of(p.accent)) >= 30);   /* a second, different hue for selections */
    free(a);

    /* RGBA with padding between rows; transparent pixels do not count */
    int stride = 3 * 4 + 5; unsigned char rgba[4 * 3 + 5 + 3 * 4 * 2] = { 0 };
    unsigned char *buf = calloc((size_t)stride * 3, 1);
    for (int y = 0; y < 3; y++) for (int x = 0; x < 3; x++) { unsigned char *px = buf + y * stride + x * 4; px[0] = 200; px[1] = 30; px[2] = 30; px[3] = x == 2 ? 0 : 255; if (x == 2) { px[0] = 0; px[1] = 255; px[2] = 0; } }
    CHECK(!wmpal_from_rgb(buf, 3, 3, 4, stride, WMPAL_AUTO, &p)); CHECK(p.ndom == 1 && p.dom[0] == 0xc81e1e);
    for (int y = 0; y < 3; y++) for (int x = 0; x < 3; x++) buf[y * stride + x * 4 + 3] = 0;
    CHECK(wmpal_from_rgb(buf, 3, 3, 4, stride, WMPAL_AUTO, &p) == -1);
    free(buf); (void)rgba;
    CHECK(wmpal_from_rgb(NULL, 3, 3, 3, 9, WMPAL_AUTO, &p) == -1);
    unsigned char one[3] = { 1, 2, 3 };
    CHECK(wmpal_from_rgb(one, 0, 1, 3, 3, WMPAL_AUTO, &p) == -1);
    CHECK(wmpal_from_rgb(one, 1, 1, 2, 3, WMPAL_AUTO, &p) == -1);
    CHECK(!wmpal_from_rgb(one, 1, 1, 3, 3, WMPAL_AUTO, &p)); CHECK(p.dark == 1); roles_ok(&p);

    /* a big picture is sampled, not read pixel by pixel into the clustering */
    int bw = 3000, bht = 2000; a = img(bw, bht, night);
    CHECK(!wmpal_from_rgb(a, bw, bht, 3, bw * 3, WMPAL_AUTO, &p)); CHECK(p.dom[0] == 0x0b1a3a); roles_ok(&p);
    free(a);

    printf("test_palette: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
