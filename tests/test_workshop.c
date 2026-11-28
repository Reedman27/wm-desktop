#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Unit tests for WMWorkshop: the project.json reader, finding wallpapers in a fake Steam tree (a second library
 * from libraryfolders.vdf, bundled projects, duplicates through two roots), lookups, plain files, path safety. */
#include "../core/wallpaper/wmworkshop.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define STR(a, b) do { checks++; if (strcmp((a), (b))) { failures++; fprintf(stderr, "FAIL %s:%d: %s = \"%s\", want \"%s\"\n", __FILE__, __LINE__, #a, (a), (b)); } } while (0)

static char dir[256];
static void mkp(const char *rel) {
    char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, rel);
    for (char *s = p + strlen(dir) + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}
static void wr(const char *rel, const char *text) {
    char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, rel);
    char d[1024]; snprintf(d, sizeof d, "%s", rel); char *sl = strrchr(d, '/'); if (sl) { *sl = 0; mkp(d); }
    FILE *f = fopen(p, "w"); if (!f) { perror(p); exit(2); } fputs(text, f); fclose(f);
}

int main(void) {
    snprintf(dir, sizeof dir, "/tmp/wmworkshop-test-XXXXXX"); if (!mkdtemp(dir)) return 2;
    char out[256];

    /* ---- JSON */
    CHECK(we_json_string("{\"title\": \"Hello\"}", "title", out, sizeof out)); STR(out, "Hello");
    CHECK(we_json_string("\xEF\xBB\xBF{\"a\":1,\"Title\":\"BOM\"}", "title", out, sizeof out)); STR(out, "BOM");
    CHECK(we_json_string("{\"general\":{\"title\":\"inner\",\"x\":[1,\"]\",{\"y\":\"}\"}]},\"title\":\"outer\"}", "title", out, sizeof out)); STR(out, "outer");
    CHECK(we_json_string("{\"t\":\"a\\\"b\\\\c\\n\\u00e9\\ud83c\\udf0a\"}", "t", out, sizeof out)); STR(out, "a\"b\\c\n\xC3\xA9\xF0\x9F\x8C\x8A");
    CHECK(!we_json_string("{\"title\": 5}", "title", out, sizeof out));
    CHECK(!we_json_string("{\"other\": \"x\"}", "title", out, sizeof out));
    CHECK(!we_json_string("not json", "title", out, sizeof out));
    char small[4]; CHECK(we_json_string("{\"t\":\"abcdef\"}", "t", small, sizeof small)); STR(small, "abc");

    /* ---- a Steam root with one more library listed in libraryfolders.vdf */
    char root[512], lib2[512]; snprintf(root, sizeof root, "%s/steam", dir); snprintf(lib2, sizeof lib2, "%s/games", dir);
    mkp("steam/steamapps");
    char vdf[4096]; snprintf(vdf, sizeof vdf, "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"%s\"\n\t}\n\t\"1\"\n\t{\n\t\t\"path\"\t\t\"%s\"\n\t\t\"apps\" { \"431960\" \"1\" }\n\t}\n}\n", root, lib2);
    wr("steam/steamapps/libraryfolders.vdf", vdf);
    const char *ws = "games/steamapps/workshop/content/431960";
    char p[512];
    snprintf(p, sizeof p, "%s/111/project.json", ws); wr(p, "{\"title\":\"Ocean Waves\",\"type\":\"Video\",\"file\":\"waves.mp4\",\"preview\":\"preview.jpg\",\"contentrating\":\"Everyone\"}");
    snprintf(p, sizeof p, "%s/111/waves.mp4", ws); wr(p, "x");
    snprintf(p, sizeof p, "%s/111/preview.jpg", ws); wr(p, "x");
    snprintf(p, sizeof p, "%s/222/project.json", ws); wr(p, "{\"file\":\"scene.json\",\"title\":\"\",\"preview\":\"../../../etc/passwd\"}");   /* no title, no type */
    snprintf(p, sizeof p, "%s/222/scene.json", ws); wr(p, "{}");
    snprintf(p, sizeof p, "%s/222/preview.gif", ws); wr(p, "x");
    snprintf(p, sizeof p, "%s/333/project.json", ws); wr(p, "{\"title\":\"aurora\",\"type\":\"web\",\"file\":\"index.html\",\"preview\":\"/etc/hostname\"}");
    snprintf(p, sizeof p, "%s/444/readme.txt", ws); wr(p, "no project.json: skipped");
    snprintf(p, sizeof p, "%s/555/project.json", ws); wr(p, "{\"title\":\"Game\",\"type\":\"application\",\"file\":\"x.exe\"}");
    wr("games/steamapps/common/wallpaper_engine/projects/defaultprojects/default_a/project.json", "{\"title\":\"Bundled\",\"type\":\"scene\",\"file\":\"scene.json\"}");
    mkp("games/steamapps/common/wallpaper_engine/assets");
    /* the same root a second time through a symlink must not double anything */
    char link[512]; snprintf(link, sizeof link, "%s/steamlink", dir); if (symlink(root, link)) return 2;
    char env[2048]; snprintf(env, sizeof env, "%s:%s:%s/nonexistent", root, link, dir);
    setenv("WMWALLPAPER_STEAM", env, 1);

    WEList l;
    CHECK(we_scan(&l) == 5);
    CHECK(l.nlibs == 1);                                    /* only the library that has Wallpaper Engine content */
    if (l.nlibs) CHECK(strstr(l.libs[0], "/games") != NULL);
    CHECK(strstr(l.assets, "wallpaper_engine/assets") != NULL);
    /* sorted by title, case-insensitive: "222" (folder name as title), aurora, Bundled, Game, Ocean Waves */
    if (l.n == 5) {
        STR(l.v[0].title, "222"); STR(l.v[1].title, "aurora"); STR(l.v[2].title, "Bundled"); STR(l.v[3].title, "Game"); STR(l.v[4].title, "Ocean Waves");
        CHECK(l.v[0].type == WE_SCENE);                     /* inferred from scene.json */
        CHECK(strstr(l.v[0].preview, "222/preview.gif") != NULL);   /* "../" refused, fell back to the preview.* found in the folder */
        CHECK(l.v[1].type == WE_WEB); STR(l.v[1].preview, ""); STR(l.v[1].file, "");   /* absolute preview refused, index.html missing */
        CHECK(l.v[2].bundled == 1 && l.v[4].bundled == 0);
        CHECK(l.v[3].type == WE_APP);
        CHECK(l.v[4].type == WE_VIDEO); STR(l.v[4].id, "111"); STR(l.v[4].rating, "Everyone");
        CHECK(strstr(l.v[4].file, "111/waves.mp4") != NULL && l.v[4].file[0] == '/');
    }
    const WEItem *it = we_find(&l, "111"); CHECK(it && !strcmp(it->title, "Ocean Waves"));
    it = we_find(&l, "ocean waves"); CHECK(it && !strcmp(it->id, "111"));
    snprintf(p, sizeof p, "%s/%s/333", dir, ws); it = we_find(&l, p); CHECK(it && !strcmp(it->id, "333"));
    CHECK(we_find(&l, "nope") == NULL); CHECK(we_find(&l, "") == NULL);
    STR(we_type_name(WE_SCENE), "scene"); STR(we_type_name(WE_APP), "application");
    we_free(&l); CHECK(l.n == 0 && l.v == NULL);

    /* ---- plain files */
    WEItem one;
    wr("pic.PNG", "x"); wr("clip.webm", "x"); wr("anim.gif", "x"); wr("notes.txt", "x");
    snprintf(p, sizeof p, "%s/pic.PNG", dir); CHECK(!we_load(p, &one) && one.type == WE_IMAGE && !strcmp(one.preview, one.file) && !strcmp(one.title, "pic.PNG"));
    snprintf(p, sizeof p, "%s/clip.webm", dir); CHECK(!we_load(p, &one) && one.type == WE_VIDEO && one.preview[0] == 0);
    snprintf(p, sizeof p, "%s/anim.gif", dir); CHECK(!we_load(p, &one) && one.type == WE_IMAGE);
    snprintf(p, sizeof p, "%s/notes.txt", dir); CHECK(we_load(p, &one) == -1);
    snprintf(p, sizeof p, "%s/missing", dir); CHECK(we_load(p, &one) == -1);

    /* nothing at all */
    snprintf(env, sizeof env, "%s/empty", dir); setenv("WMWALLPAPER_STEAM", env, 1);
    CHECK(we_scan(&l) == 0 && l.nlibs == 0 && !l.assets[0]); we_free(&l);

    char cmd[600]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir); if (system(cmd)) {}
    printf("test_workshop: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
