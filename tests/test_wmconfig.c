#define _POSIX_C_SOURCE 200809L
#include "wmconfig.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static char path[64];
static void put(const char *text) { FILE *f = fopen(path, "w"); if (!f) exit(1); fputs(text, f); fclose(f); }
static int file_is(const char *want) {
    char b[1024]; FILE *f = fopen(path, "r"); if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0;
    if (!strcmp(b, want)) return 1;
    printf("got:\n%s", b); return 0;
}

int main(void) {
    char dir[] = "/tmp/wmconfig-test-XXXXXX"; if (!mkdtemp(dir)) return 1;
    snprintf(path, sizeof path, "%s/settings.conf", dir); setenv("WMCONFIG_FILE", path, 1);

    CHECK(!strcmp(wmconfig_get("terminal", "xterm"), "xterm"));      /* no file: the default */
    CHECK(wmconfig_set("terminal", "alacritty") == 0 && file_is("terminal = alacritty\n"));

    put("# mine\ntheme = dark\nvolume = 1\nvolume = 2\n");           /* replaced in place, duplicates dropped */
    CHECK(!strcmp(wmconfig_get("volume", "?"), "2"));
    CHECK(wmconfig_set("volume", "5") == 0 && file_is("# mine\ntheme = dark\nvolume = 5\n"));

    put("theme = dark");                                             /* no newline at the end of the file */
    CHECK(wmconfig_set("volume", "5") == 0 && file_is("theme = dark\nvolume = 5\n"));
    put("theme = dark");
    CHECK(wmconfig_set("theme", "light") == 0 && file_is("theme = light\n"));
    put("volume = 1\ntheme = dark");
    CHECK(wmconfig_set("volume", "5") == 0 && file_is("volume = 5\ntheme = dark"));

    unlink(path); rmdir(dir);
    puts(fails ? "wmconfig tests FAILED" : "all wmconfig tests passed");
    return fails != 0;
}
