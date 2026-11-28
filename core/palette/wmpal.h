/* WMPal - a colour palette from a picture, and the roles a desktop needs from it.
 *
 * The dominant colours come from k-means in CIELAB (so "different" means different to the eye) over a sample of
 * the pixels. From them the roles are derived: dark or light backgrounds tinted with the picture's main hue,
 * an accent (the most vivid colour that covers a real part of the picture), a second accent for selections,
 * readable text, and 16 terminal colours. Text roles are adjusted until they meet WCAG contrast ratios
 * (fg 7:1 on the menu body, muted 3:1, accent text 4.5:1, terminal colours 4.5:1 on the background).
 * No Xlib here: it works on a plain RGB(A) buffer. */
#ifndef WMPAL_H
#define WMPAL_H

#define WMPAL_MAXDOM 8
typedef enum { WMPAL_AUTO, WMPAL_DARK, WMPAL_LIGHT } WMPalMode;

typedef struct {
    unsigned dom[WMPAL_MAXDOM]; double share[WMPAL_MAXDOM]; int ndom;   /* dominant colours, biggest first */
    int dark;                     /* 1 = dark backgrounds, light text */
    unsigned bg;                  /* desktop / terminal background, window borders */
    unsigned bg2;                 /* menu body, icon tiles */
    unsigned surface;             /* unfocused title bars, resize bars */
    unsigned fg, muted;           /* text, secondary text */
    unsigned accent, accent_dark, accent_text;   /* focused title bars and menu titles, and their text */
    unsigned accent2, accent2_text;              /* selection highlight and its text */
    unsigned ansi[16];            /* terminal: black red green yellow blue magenta cyan white, then the bright set */
} WMPalette;

/* pixels: 'bpp' bytes per pixel (3 = RGB, 4 = RGBA; alpha < 128 ignored), rows 'stride' bytes apart.
 * Returns 0, or -1 when there are no usable pixels. Deterministic for the same input. */
int wmpal_from_rgb(const unsigned char *pixels, int w, int h, int bpp, int stride, WMPalMode mode, WMPalette *p);
double wmpal_contrast(unsigned a, unsigned b);       /* WCAG contrast ratio, 1..21 */
double wmpal_luminance(unsigned rgb);                /* WCAG relative luminance, 0..1 */
void wmpal_hex(unsigned rgb, char out[8]);           /* "#rrggbb" */
#endif
