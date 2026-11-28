/* WMWorkshop - find Wallpaper Engine wallpapers on disk, without Steam running.
 *
 * Wallpaper Engine (Steam app 431960) keeps every subscribed workshop item in
 *     <library>/steamapps/workshop/content/431960/<id>/project.json
 * and its bundled ones in <library>/steamapps/common/wallpaper_engine/projects/{defaultprojects,myprojects}/<name>/.
 * Libraries are the Steam root itself plus every "path" in steamapps/libraryfolders.vdf. Steam roots looked at:
 * ~/.local/share/Steam, ~/.steam/steam, ~/.steam/root, the Flatpak and Snap locations, or $WMWALLPAPER_STEAM
 * (colon separated) instead. project.json gives the title, type (scene, video, web, application), the main file
 * and the preview image. No Xlib here. */
#ifndef WMWORKSHOP_H
#define WMWORKSHOP_H
#include <limits.h>
#include <stddef.h>

typedef enum { WE_SCENE, WE_VIDEO, WE_WEB, WE_APP, WE_IMAGE, WE_UNKNOWN } WEType;

typedef struct {
    char id[64];               /* workshop id, or the folder name for bundled ones */
    char dir[PATH_MAX];        /* the wallpaper's folder (or the file itself for a plain image/video) */
    char title[256];
    WEType type;
    char file[PATH_MAX];       /* main file, absolute ("" when unknown) */
    char preview[PATH_MAX];    /* preview image, absolute ("" when none) */
    char rating[32];           /* contentrating: Everyone, Questionable, Mature */
    int bundled;               /* 1 = ships with Wallpaper Engine, 0 = workshop subscription */
} WEItem;

typedef struct {
    WEItem *v; int n, cap;
    char libs[16][PATH_MAX]; int nlibs;   /* Steam libraries that have Wallpaper Engine content */
    char assets[PATH_MAX];                /* wallpaper_engine/assets, needed by linux-wallpaperengine ("" if not found) */
} WEList;

/* Scan every library; items sorted by title. Returns the number found (0 is not an error). */
int we_scan(WEList *l);
void we_free(WEList *l);
/* By workshop id, by folder, by title (case-insensitive, exact), or NULL. */
const WEItem *we_find(const WEList *l, const char *key);
/* Read one wallpaper folder (with project.json), or describe a plain image or video file. 0 on success. */
int we_load(const char *path, WEItem *out);
const char *we_type_name(WEType t);
/* Parse a top-level string member of a JSON object (handles escapes and \u sequences). 1 if found. */
int we_json_string(const char *json, const char *key, char *out, size_t n);
#endif
