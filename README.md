# wm-desktop

> **If you are reading this on Forgejo, you cannot commit or do anything here, as these repositories are mirrors. Go to [https://github.com/Reedman27/wm-desktop](https://github.com/Reedman27/wm-desktop) instead.**

[![CI](https://github.com/Reedman27/wm-desktop/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Reedman27/wm-desktop/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![Language: C99](https://img.shields.io/badge/language-C99-555555)

**wm-desktop is a set of modern add-ons for Window Maker.** Small programs run
*beside* stock Window Maker and add features it lacks: an app menu that knows
Flatpak, safe launching, notifications, a file browser, multimedia keys,
Wallpaper Engine wallpapers, a theme taken from your wallpaper, and tear-free
graphics setup. They never patch or replace Window Maker, and there is no
session manager: start Window Maker the way you do now.

| | |
|---|---|
| **Use it** | [Build](#build), then follow [Using it](#using-it) (start with `wmmenud`) |
| **Install it** | Gentoo ebuilds and Chimera cports in [reedman-overlay](https://github.com/Reedman27/reedman-overlay) |
| **Build on it** | [Internals](#internals) · [Contributing](CONTRIBUTING.md) · [Verification status](#verification-status-honest) |

**Scope right now: Window Maker on X11 only.** Wayland/wlmaker and NEXTSPACE are
set aside (the Wayland menu backend is in git history, commit 1). Window Maker's
own source is the reference.

**Tech stack:** plain C99, no autotools. Needs libc and Xlib. `wmnotify`,
`wmfiles`, `wmmediakeys` and `wmwallpaper` also need Xft (as Window Maker does)
and `wmnotify` needs libdbus-1; libXinerama is optional (`wmmediakeys` then
shows its display on the monitor with the pointer); `make` skips what it cannot
build. libwraster (`wrlib`, shipped with Window Maker) is optional: with it
gradients are exact and notification icons load (PNG/XPM); without it gradients
degrade to two colours and icons are skipped. No systemd, no Flatpak
requirement, no GNOME/KDE libraries.

![wmnotify and wmfiles under three Window Maker themes](docs/screenshots/gallery.png)

<sub>The same programs under three themes (`docs/make-screenshots.sh`
regenerates the pictures; full size in `docs/screenshots/`).</sub>

---

## Build
    make                      # builds into ./build
    make check                # unit + shell tests (X tests need Xvfb, xdotool, dbus-run-session)
    make sanitize             # same tests under ASan + UBSan
    make install PREFIX=/usr/local      # honours CC, CFLAGS, LDFLAGS, PKG_CONFIG, DESTDIR; also installs man pages
    make uninstall PREFIX=/usr/local    # removes exactly what install put there
    make WITH_WRASTER=no WITH_NOTIFY=no WITH_FILES=no WITH_MEDIAKEYS=no WITH_XINERAMA=no WITH_WALLPAPER=no WITH_PALETTE=no   # each is auto (default), yes (fail if missing) or no

Gentoo: an ebuild overlay with USE flags is maintained separately; see `CONTRIBUTING.md` for the build switches it relies on.

Nothing is installed or written outside the project unless you run `make install` or the tools below.

---

## Using it

### 1. wmmenud — a root menu that follows your installed apps  (start here)
    wmmenud -o ~/.config/wm-desktop/root.menu &       # -o is the default path shown
Point Window Maker at the file once. Window Maker reads the menu location from its own `WMRootMenu`
defaults file, which holds just the path (`~` is expanded):

    printf '"~/.config/wm-desktop/root.menu"\n' > ~/GNUstep/Defaults/WMRootMenu

Then add `wmmenud &` to `~/GNUstep/Library/WindowMaker/autostart` (Window Maker runs that script at startup). Install or remove a program (native
or Flatpak) and the menu file is rewritten a moment later; Window Maker reloads it when the file's
mtime changes. Options: `-t "kitty -e"` (terminal for `Terminal=true` apps; default from `wmsettings`),
`-T template` (your own menu with a line `@APPLICATIONS@` where the generated "Applications" submenu goes),
`--dir D` (extra data dir), `--once` (write once and exit; good for cron or a package hook).

**Keeping your own root menu?** (for example one you edit with WPrefs.) Run `wmmenud --apps-only &`: it then keeps only the
generated "Applications" submenu in `~/.config/wm-desktop/applications.menu` (`-o` changes the path), and you include it from your own
menu as an external submenu:

    (Applications, OPEN_MENU, "~/.config/wm-desktop/applications.menu")

### 2. wmapps — the registry from the command line
    wmapps list                                  # category, native/flatpak, name, id
    wmapps json                                  # everything, for scripts
    wmapps menu -o apps.menu                     # just the Applications submenu
    wmapps launch org.gnome.Calculator           # start an app, no shell involved
    wmapps launch org.gnome.gedit ~/notes.txt    # with files (paths or URLs)
    wmapps exec htop -t "kitty -e"               # show the argv launch would run, one per line
    wmapps skipped                               # .desktop files that are broken, with the reason
    wmapps icons [--size 64]                     # the icon every app gets, and where it came from
`launch` takes an app ID (or a `StartupWMClass`). Use it for keybindings in WPrefs, e.g. `wmapps launch firefox`.
Every command also takes `--dir D` (an extra data directory to scan first, highest priority) and
`--desktop NAME` (the desktop name used for `OnlyShowIn`/`NotShowIn` filtering).

### 3. wmdock — help for Window Maker's own Dock
    wmdock list                       # running windows -> which app they belong to (tab separated)
    wmdock watch                      # same, as a live stream of open/close lines
    wmdock state firefox htop         # Dock entries to paste into ~/GNUstep/Defaults/WMState
    wmdock attrs [--always]           # WMWindowAttributes snippet giving EVERY app an icon (see Icons)
    wmdock apply-icons [--dry-run] [--always]   # merge those entries into WMWindowAttributes for you
    wmdock adopt [--once] [--dry-run] # make Flatpak and other "unlaunchable" windows dockable (wm-autostart starts it)
Window Maker rewrites `WMState` when it exits, so stop it (or edit before login) when pasting. The
generated `Name = "instance.Class"` is a best guess from `StartupWMClass`/`Exec`; if an icon docks but does
not match its window, run the app, check `wmdock list`, and correct the name by hand.

**Flatpaks and other windows Window Maker cannot launch.** To dock an app, Window Maker needs the command that
starts it. It reads the window's `WM_COMMAND`, or else the command line of the process `_NET_WM_PID` names. Flatpak
windows, and many Electron and GTK 4 ones, set no `WM_COMMAND`, and a Flatpak window reports its PID inside the
sandbox (often 2), so there is nothing to dock, or the wrong program. `wmdock adopt` fixes each such window as it
opens. It finds the app (a sandbox PID is traced back through `/proc`, then matched by Flatpak ID or window class)
and sets `WM_COMMAND` to the desktop entry's command, or `flatpak run <id>`. If the window has no icon of its own,
it also adds an `Icon` entry for its exact `instance.Class` to `WMWindowAttributes`. It backs the file up before the
first change, never touches entries you already have, and doesn't guess when it can't tell which app a window
belongs to. `wm-autostart install` starts it with Window Maker; `wmdock adopt --once --dry-run` shows what it would do.

**Icons.** Window Maker takes an app's own icon (from the window itself) first and only falls back to the
`Icon` that `attrs` assigns; `--always` adds `AlwaysUserIcon = Yes` so the assigned one is used even then
(consistent look). Paste the output into the `WMWindowAttributes` file (`~/GNUstep/Defaults/WMWindowAttributes`),
or let `wmdock apply-icons` do it: it writes a `WMWindowAttributes.bak-<time>` backup first, never touches or
replaces entries you already have (spelled with any capitals: Window Maker treats `thunar.Thunar` and
`Thunar.Thunar` as the same entry, so adding the other spelling would silently replace yours), refuses a file it cannot parse, and a second run changes nothing. Try
`--dry-run` first. (The file location follows `$WMAKER_USER_ROOT` like Window Maker itself.) Restart Window Maker afterwards.
`wmapps icons` shows what every app gets:

    file       org.gnome.Calculator            theme icon (PNG/XPM) used as is
    converted  org.inkscape.Inkscape           SVG-only app, rendered to a cached PNG
    generated  some-app                        no usable icon anywhere: coloured tile with the app's initial
and flags icons found under a guessed name. No app is left without one.

### 4. wmsettings — a few Window Maker options in one file
    wmsettings list                         # key, value, allowed values
    wmsettings set focus sloppy             # focus | placement | icon_size | animations | dock | terminal | icon_theme | notify_corner | notify_timeout | mediakeys_*
    wmsettings set icon_theme Papirus       # which icon theme wins (else GTK's theme, then hicolor)
    wmsettings apply [--dry-run]            # writes them into Window Maker via its own `wdwrite`
`apply` writes only the keys you have set yourself with `wmsettings set` (so choices you made in WPrefs are never overwritten
by our defaults), and needs Window Maker's `wdwrite` in your PATH. Restart Window Maker (or use WPrefs' Reload) to see
changes. `apply` only touches the five Window Maker keys (focus, placement, icon_size, animations, dock); the rest are read by
wm-desktop's own programs. WPrefs remains the full configuration tool.

### 5. wmnotify — desktop notifications
    wmnotify &            # needs a D-Bus session bus (dbus-launch or your login session provides one)
    notify-send "Hello" "from wmnotify"
    notify-send -u critical "Disk almost full" "stays until you click it"
Implements the freedesktop notification service (Notify, CloseNotification, replaces-id, expiry timeouts, the
`urgency`, `value`, `image-path` and `desktop-entry` hints, action buttons, `ActionInvoked` and `NotificationClosed`
signals). Pop-ups stack in a corner; click the body to dismiss (or invoke the `default` action), click a button to
invoke it. `critical` ones never expire. They are drawn like a Window Maker menu: a title bar with the summary, the
body underneath, with the app's icon, antialiased UTF-8 text (`<b>`, `<i>`, `<u>` and `<a>` in the body are rendered, other tags dropped) and a progress
bar for `value`; critical ones use the highlight colours. Icons come from the hint, else the app's registry icon.
Hovering a pop-up pauses its timeout; it closes 2 s after the pointer leaves. An identical notification that arrives
again within 3 s (some apps send each event twice, e.g. directly and through the portal) refreshes the pop-up already
showing instead of stacking a copy. Only one wmnotify runs per session bus; a second one exits and names the process
that owns the notification service (`wmnotify: another notification daemon is running: dunst (pid 1234)`).
Settings (`wmsettings set`, applied to the next notification): `notify_corner` (top-right, top-left, bottom-right,
bottom-left), `notify_timeout` (ms, default 5000), `notify_dnd on` (do not disturb: nothing pops up, critical ones
still do), `notify_mute "app1,app2"` (those apps never pop up; names are case-insensitive) and
`notify_app_timeout "app:ms,app:ms"` (default timeout for an app whose notifications don't set one).
Everything wmnotify receives, hidden or not, is appended to `~/.local/state/wm-desktop/notify-history`
(trimmed at 256 KB); read it with `wmnotify-send -H [count]`. At most 8 are shown; the oldest is closed. Only one notification daemon can own the bus name.
Wrongly typed calls get a D-Bus `InvalidArgs` error.

`wmnotify-send` is a small notify-send replacement for scripts: `-a app -i icon -u low|normal|critical -t ms
-r id -p -v 0..100 -A key=label -R key=command -e -w` (`-R` runs a shell command when that button is picked) (see its `--help`); `-w` waits for the close or action signal.

### 6. wmfiles — column file browser
    wmfiles [directory]
Ships `data/applications/wmfiles.desktop` and an icon (SVG + 48/64/128 px PNG), installed by `make install`, so it
appears in the generated menu and Dock like any other app. It follows the disk (inotify): files created or removed elsewhere show up on their own. Click a folder to open its next column; double-click a file to open it with `xdg-open` (or `$WMFILES_OPENER`).
Keys: Up/Down select, Right enter, Left back, `h` hidden files, `q` quit; wheel scrolls.
Several items at once: `Space` marks and moves down, `Ctrl+click` toggles, `Shift+click` marks a range, `Ctrl+A` marks the
column, `Esc` clears; Delete, copy, cut and drag then apply to every marked item, and one `Ctrl+Z` undoes the whole
operation. `Return` opens (or enters a folder), `o` opens with a command you type. Right-click shows a menu; drag rows onto
a folder or another column to move them, hold `Ctrl` when dropping to copy.
File operations (never overwrite, never follow symlinks; copies keep symlinks as links): `Delete` moves to the XDG
trash (with a `.trashinfo`, so file managers can restore it), `n` new folder, `F2` rename, `Ctrl+C` / `Ctrl+X` /
`Ctrl+V` copy / cut / paste into the active column's folder, `Ctrl+Z` undo (rename, new folder, copy, move, trash;
32 steps), `t` toggles the trash view where `r` restores the selected item to where it came from. Names are typed in a bar at the bottom (Return
accepts, Escape cancels); errors appear in the same bar. Wears your Window Maker theme (below): path bar = menu
title bar, columns = menu body, selected row = highlight colour.

### 7. wmmediakeys — volume, media, brightness and launcher keys
    wmmediakeys &               # grab the keys (wm-autostart install does this for you)
    wmmediakeys volume-up       # one action through the running daemon, e.g. from sxhkd or WPrefs; shows the display
    wmmediakeys status          # volume, microphone, brightness, current track, daemon running?
    wmmediakeys keys            # every key, its action, and whether your keyboard map has it
Window Maker does nothing with the extra keys on keyboards and laptops. `wmmediakeys` grabs them and shows a small
display drawn like a Window Maker menu (title bar, body texture, level bar in `HighlightColor`, `MenuDisabledColor`
while muted) on the monitor with the pointer:

![wmmediakeys volume and track displays](docs/screenshots/wmmediakeys.png)

| Keys | Action | Uses |
|---|---|---|
| XF86AudioRaiseVolume / LowerVolume / Mute / MicMute | volume-up, volume-down, mute, mic-mute | `wpctl` (PipeWire), else `pactl`, else `amixer` |
| XF86AudioPlay / Pause / Stop / Next / Prev | play-pause, pause, stop, next, previous | `playerctl` (MPRIS: browsers, mpv, VLC, Spotify) or `mpc` (MPD), like the wmmedia dockapp |
| XF86MonBrightnessUp / Down | brightness-up, brightness-down | `/sys/class/backlight` directly, `brightnessctl` when that file is not writable |
| XF86Calculator, WWW, HomePage, Mail, Explorer, MyComputer, AudioMedia | calculator, browser, mail, files, music | the default app from `xdg-mime`/`xdg-settings`, else a known installed one |

All of these are ordinary programs found at run time; none is needed to build, and a missing one is reported in the
display (`No audio control found`, `Needs playerctl ... or mpc`). No systemd, logind or D-Bus library is used.
Volume up unmutes and stops at `mediakeys_max_volume`; brightness never goes fully black. Keys keep working with Caps Lock
and Num Lock on, and a keyboard map change (setxkbmap) re-grabs them.

Settings (`wmsettings set`, read on every key press): `mediakeys_keys` (`all` or a comma list of `audio,media,brightness,launch`;
the groups to grab, takes effect with `wmmediakeys --replace`), `mediakeys_volume_step` / `mediakeys_brightness_step` (percent, default 5),
`mediakeys_max_volume` (100–150), `mediakeys_audio` (`auto|wpctl|pactl|amixer`), `mediakeys_media` (`auto|playerctl|mpc`),
`mediakeys_player` (only this MPRIS player, e.g. `spotify`), `mediakeys_osd` (`on|off`), `mediakeys_osd_timeout` (ms, default 1500),
and `mediakeys_calculator` / `_browser` / `_mail` / `_files` / `_music` (an app ID from `wmapps list` or a command; empty = automatic).

**Already using sxhkd or xbindkeys for these keys?** Only one program can grab a key. `wmmediakeys` reports the keys it found
taken and leaves them alone; delete those bindings to let it handle them, or keep your bindings and point them at
`wmmediakeys volume-up` etc. to get the display, or set `mediakeys_keys` to the groups you want it to own.
**Brightness permission:** the backlight file is root's. Install `brightnessctl`, or add the udev rule from `man wmmediakeys`
and join the `video` group. External monitors (HDMI/DisplayPort) are not dimmed. Only one instance runs per screen;
`wmmediakeys --replace` takes over from a running one.

### 8. wmwallpaper — Wallpaper Engine wallpapers, with a picker
    wmwallpaper                 # the picker: thumbnails, type to search, Tab for the type, Enter or double click to set
    wmwallpaper list            # id, type, title of every wallpaper found
    wmwallpaper set 2667198601  # by workshop id, by title, a wallpaper folder, or any picture
    wmwallpaper random | stop | current | dirs
    wmwallpaper restore         # at login (wm-autostart install does this for you)
Wallpaper Engine keeps the Workshop wallpapers you subscribe to in `steamapps/workshop/content/431960/` of your Steam
library, plus its bundled ones; `wmwallpaper` reads them straight from there, from every library listed in
`libraryfolders.vdf` (native, Flatpak and Snap Steam). Steam does not need to run. Install Wallpaper Engine through
Steam Play (Proton) and subscribe to wallpapers; Steam downloads them like any Workshop content.

Setting one puts a still picture into Window Maker's `WorkspaceBack` (the preview, or a frame of the video via `ffmpeg`),
so there is always a picture, and then starts [linux-wallpaperengine](https://github.com/Almamu/linux-wallpaperengine) for
scene, video and web wallpapers: the **same wallpaper on every monitor** `xrandr` reports, detached, logging to
`~/.cache/wm-desktop/wallpaper.log`. Without linux-wallpaperengine you still get the stills. The picker is drawn in your
Window Maker theme like the other tools:

![the wmwallpaper picker in Window Maker's stock style, and after wmpalette restyled everything from the selected wallpaper](docs/screenshots/wmwallpaper.png)

*Left: the picker in Window Maker's default style. Right: after `wmpalette` took the colours of "Neon City Night".
(Previews here are generated test pictures.)*

Picker keys: type to search, `Tab`/`Shift+Tab` type filter, arrows/`PgUp`/`PgDn`/wheel, `Enter` set, `Ctrl+R` random,
`Ctrl+S` stop the animation, `Ctrl+P` palette from the current wallpaper, `Esc` clear search / close.
Settings: `wallpaper_fps` (default 30), `wallpaper_audio` (`off|on`) and `wallpaper_volume` (default 15),
`wallpaper_scaling` (`fill|fit|stretch|default`), `wallpaper_still` (how WorkspaceBack shows the still:
`fill|scale|maximize|center|tile`), `wallpaper_palette` (`on`: run wmpalette on every new wallpaper),
`wallpaper_renderer` (empty = linux-wallpaperengine). Picker empty? `wmwallpaper dirs` shows where it looked.
**Note:** linux-wallpaperengine draws on the root window; a compositor or desktop program that paints the background
hides it (Window Maker's own background does not).

### 9. wmpalette — your theme from your wallpaper
    wmpalette                   # restyle Window Maker from the current wallpaper, then: "Make Alacritty match? [y/N]"
    wmpalette apply ~/Pictures/x.jpg --light
    wmpalette print             # the palette as plain text
    wmpalette show              # the palette as colour swatches in the terminal
    wmpalette export json|xresources|css|alacritty
    wmpalette --name Sakura     # keep this one as Styles/Sakura.style
    wmpalette undo              # the style from before the first apply
Takes the main colours of the picture (k-means in CIELAB, deterministic) and builds a real Window Maker **theme** from
them, not a colour dump: a calm accent (saturation capped, lightness kept in a band) with gradients that only shade
it, near-neutral unfocused title bars, resize bars and menu body, menu titles matching the focused title, and every
text colour recomputed to pass WCAG contrast (7:1 menu text, 4.5:1 titles and highlight). The theme is saved as
`~/GNUstep/Library/WindowMaker/Styles/Wallpaper.style` (`--name NAME` for another name), so it shows up in the
Styles menu next to your other themes, and applied with `setstyle --no-fonts` in one go (`wdwrite` key by key if
`setstyle` is missing). The colour around the wallpaper in `WorkspaceBack` follows the palette too. Window Maker
restyles at once, and so do wmnotify, wmfiles, wmmediakeys and the wmwallpaper picker.

It then asks whether Alacritty should match (`--terminal` / `--no-terminal` / `palette_terminal = ask|always|never`):
yes writes `~/.config/alacritty/wm-palette.toml` and adds one `import` line to `alacritty.toml` (backed up first; open
terminals update by themselves). `wmpalette undo` puts back the Window Maker values saved before the first apply (the
wallpaper picture that is showing stays; only the colour around it comes back) and takes the Alacritty import out
again. `palette_mode` (`auto|dark|light`) picks the style. `--dark` / `--light` override it for one run, `-y` (`--yes`) is short for
`--terminal`, `-n` (`--dry-run`) shows what would change without writing anything, and `-q` keeps it quiet.

### Themes — how wmnotify, wmfiles, wmmediakeys and wmwallpaper follow Window Maker
Applying a Window Maker theme merges its keys into the `WindowMaker` defaults file, so that file *is* the active
look. `wmnotify`, `wmfiles` and `wmmediakeys` read it (`$WMAKER_USER_ROOT/Defaults/WindowMaker`, default
`~/GNUstep/Defaults/WindowMaker`), layered over the global file (`/etc/WindowMaker/WindowMaker` or
`/usr/local/etc/WindowMaker/WindowMaker`, or `$WMTHEME_GLOBAL`), then Window Maker's built-in defaults. Keys used:

| Key | Used for |
|---|---|
| `MenuTitleBack`, `MenuTitleColor`, `MenuTitleFont` | notification summary bar, wmfiles path bar |
| `MenuTextBack`, `MenuTextColor`, `MenuTextFont` | notification body, wmfiles columns |
| `HighlightColor`, `HighlightTextColor` | wmfiles selection, notification buttons and critical pop-ups |
| `MenuDisabledColor`, `FrameBorderColor` | disabled text, window outline |

Switch themes (setstyle, WPrefs, or editing the file) and visible notifications and wmfiles restyle within a
second. Textures: `solid`, `hgradient`/`vgradient`/`dgradient` and the multi-colour `mh`/`mv`/`md` variants are
rendered exactly (needs libwraster; otherwise a two-colour approximation). Pixmap textures and `igradient` fall
back to their colour. Fonts are Xft, so fontconfig names such as `Sans:bold:pixelsize=12` are used as written.
Bevels are derived from the face colours rather than copied from Window Maker's own renderer, so it looks like a
Window Maker menu, not pixel-identical to one.

`wmnotifyctl dnd on|off|toggle`, `mute APP`, `unmute APP`, `history`, `test` wrap the settings above.

### Theme check
    wmtheme show      # the colours, textures and fonts the add-ons resolved from your Window Maker theme
    wmtheme path      # the defaults file that is watched
Run it first when something does not look like your theme.

### Autostart
    wm-autostart install [--no-menu] [--no-notify] [--no-mediakeys] [--no-adopt] [--no-wallpaper] [--dry-run]    # start wmmenud, wmnotify, wmmediakeys, wmdock adopt; wmwallpaper restore
    wm-autostart status | remove
Edits `~/GNUstep/Library/WindowMaker/autostart` (or under `$WMAKER_USER_ROOT`) between marker comments, backs the
file up first, and leaves every other line alone, so your own entries (dockapps, wmvol, pipewire) stay as they are.

### 10. wmgfx — tear-free X11 setup
    wmgfx detect                 # GPU drivers found in /sys/class/drm and the chosen primary
    wmgfx picom                  # print a picom.conf (glx + vsync) tuned for that driver
    wmgfx apply                  # write ~/.config/picom/picom.conf
    wmgfx apply --system         # also write /etc/X11/xorg.conf.d/20-wm-desktop-gpu.conf (run as root)
    wmgfx autostart              # prints: picom --daemon  (put it in your autostart)
Needs picom installed separately. Window Maker has no compositor of its own; this makes picom's vsync work with it.

---

## Development
GitHub Actions (`.github/workflows/ci.yml`) runs `make check` and `make sanitize`, plus variants built without
libwraster, without libdbus, without Xft and without libXinerama, to keep the optional-dependency paths compiling.

## Internals

### WMApps — the shared application registry (core/applications)
Everything else consumes this; nothing else scans application directories.

| Piece | What it does |
|---|---|
| `wmapps.c/.h` | Scans XDG + Flatpak `.desktop` files; tokenizes `Exec`, expands field codes, launches without a shell |
| `wmmenu.c/.h` | Registry → categorized Window Maker plist menu |
| `wmwatch.c/.h` | Recursive inotify watcher over every scanned `applications/` tree |
| `wmicons.c/.h` | Finds an icon for every app in a form Window Maker can load (below) |
| `core/configuration/wmconfig.c` | `~/.config/wm-desktop/settings.conf` (`key = value`) |

- **Identity:** desktop-file IDs per spec (`vendor/tool.desktop` → `vendor-tool`), any nesting depth (capped at 8, also bounding symlink loops).
- **Precedence:** earlier data dirs win. A `Hidden`/`NoDisplay`/filtered file in a higher dir still claims its ID, so users can mask system entries. Sorted scan order keeps results deterministic.
- **Filtering:** `Type=Application`, `Hidden`, `NoDisplay`, `OnlyShowIn`/`NotShowIn` (against `$XDG_CURRENT_DESKTOP`, default `WindowMaker`), `TryExec`.
- **Localization:** `Name`, `GenericName`, `Comment` in spec order `lang_COUNTRY@MODIFIER`, `lang_COUNTRY`, `lang@MODIFIER`, `lang`.
- **Exec:** string-unescaped, tokenized with double-quote rules (single quotes tolerated). Field codes `%f %F %u %U %i %c %k %%` expand per token; deprecated codes are dropped; files become paths or `file://` URIs as each code requires.
- **No shell:** `launch` double-forks and `execvp()`s the argv and reports exec failures. Where Window Maker only accepts a string (menu entries, Dock `Command`), every argv element is shell-quoted, so `Exec` text cannot inject commands.
- **Window Maker escaping:** menu and Dock commands pass through `ExpandOptions()` (`src/misc.c`), where `\` is an escape and `%w %W %a %A %s %d` are live options; WMMenu escapes `\` and `%` accordingly. Checked by reading the source, not by running Window Maker.
- **Flatpak:** origin by exports directory or `X-Flatpak=`; `@@`/`@@u` file-forwarding markers are passed through; user and system exports are scanned even when `XDG_DATA_DIRS` lacks them.
- **Window → app matching** (`wmapps_match_window`) lives here so the Dock helper and future components agree.

### WMIcons — how an app gets its icon
1. **Theme lookup** per the Icon Theme Specification: `WMICONS_THEME` env, the `icon_theme` setting, or GTK's `gtk-icon-theme-name` (`~/.config/gtk-3.0/settings.ini`, `~/.gtkrc-2.0`); each followed by its `Inherits` chain; then `hicolor`, any other installed theme, and `pixmaps/`. `index.theme` sizes/types/thresholds are honoured, symbolic (monochrome) and non-application directories are skipped, and a larger icon beats a smaller one (downscaling looks better than upscaling).
2. **SVG:** Window Maker cannot load SVG, so an SVG-only hit is rendered to `$XDG_CACHE_HOME/wm-desktop/icons` with `rsvg-convert`, ImageMagick (`magick`/`convert`) or `inkscape`, whichever is in `PATH`. None is required; re-rendered only when the SVG changes.
3. **Other names:** if `Icon=` is missing or wrong, the app is looked up as `X-Flatpak` ID, desktop-file ID, its last component, `StartupWMClass` and program name.
4. **Last resort:** a generated XPM tile (muted colour from the app ID, the app's initial in a 5x7 bitmap font, transparent rounded corners). Needs no tools; Window Maker loads XPM natively.

### Not implemented in WMApps (yet)
- `[Desktop Action …]` groups, `Keywords`, `DBusActivatable`, `StartupNotify`/startup-notification.
- `LANGUAGE` (gettext list); only `LC_ALL` → `LC_MESSAGES` → `LANG`.
- Duplicate detection beyond the desktop-file ID (a native and a Flatpak build have different IDs and both appear).
- Existence check of the `Exec` binary (only `TryExec` is checked).
- Data dirs that do not exist at daemon start are found by a 60-second timer, unless their parent is missing too.
- Icons: scaled (`@2x`) directories are ignored; the generated tile supports Latin letters and digits only (anything else shows `#`); SVG rendering needs one of the converters above, otherwise such apps get the generated tile.

---

## File safety and platform notes
- **Linux only.** wm-desktop uses inotify and Linux file-system calls. Other Unixes are not supported.
- **Nothing is ever overwritten.** Rename, move, trash and restore use `renameat2(RENAME_NOREPLACE)`, so a name that appears
  between our check and the rename is never replaced. Where the kernel or file system lacks it (`ENOSYS`, `EINVAL`,
  `ENOTSUP`), wmfiles falls back to `link()` + `unlink()` for files and links, and to plain `rename()` for folders (which can
  only replace an *empty* folder, so no data can be lost). Both paths run in the test suite.
- **Copies clean up only what they made.** A failed copy removes only the partial object this operation created, never a
  destination that appeared meanwhile. If a move or trash across file systems copies successfully but cannot remove the
  original, the complete copy is kept and the error is reported rather than deleting anything.
- **Trashing a dangling symlink works** (the link itself is trashed and restored, never followed). `.` and `..` as the last
  path component are refused.
- SVG icons are cached by path, device, modification time (to the nanosecond) and size, so editing an SVG always renders it again.

## Verification status (honest)
- `make check` passes, also under `make sanitize` (ASan + UBSan): 112 WMApps, 41 WMIcons, 83 WMTheme and 57 file-operation unit checks (the last suite runs twice, once with `renameat2` and once with the fallback), shell suites (including `wmdock apply-icons` on a scratch `WMAKER_USER_ROOT`), dock window matching and `wmdock adopt` (commands, icons, Flatpak sandbox PIDs on a fake `/proc`) against a fake EWMH window manager, GUI tests, the `wmmediakeys` suite, 47 WMWorkshop and 239 WMPal unit checks, and the `wmwallpaper`/`wmpalette` suite.
- **GUI tests** (`tests/run_gui.sh`) run `wmnotify` and `wmfiles` under Xvfb with a private D-Bus session bus (no window manager), send real notifications through `gdbus`, and read pixels back with `tests/xprobe.c` to prove the title bar, body, selection and text are drawn in the colours of a fixture theme file and that changing the file changes the next draw. They also cover gradient rendering, live restyling, replace-id, duplicate suppression, close, expiry, critical urgency, click-to-dismiss, the single-instance guard, `wmfiles` double-click opening and its trash/new folder/rename/copy/cut/paste keys. They SKIP when Xvfb, dbus-daemon, gdbus or a built `wmnotify` is missing.
- **wmmediakeys tests** (`tests/run_mediakeys.sh`) replace `wpctl`, `pactl`, `playerctl`, `mpc`, `brightnessctl` and `/sys/class/backlight`
  with fakes, then check every action (steps, the volume cap, unmute on volume-up, never-black brightness, backend fallback,
  named players, launcher settings, settings validation), and under Xvfb: the display's colours against a fixture theme, the
  level bar growing with the volume, the muted colour, the timeout, live restyling, `mediakeys_osd off`, the single-instance
  guard, `--replace`, `mediakeys_keys`, and real key presses through the grabs (with xdotool, also with Num Lock on).
- **wmwallpaper/wmpalette tests** (`tests/run_wallpaper.sh`) build a fake Steam tree (a library listed in libraryfolders.vdf,
  workshop items of every type) and replace `linux-wallpaperengine`, `xrandr`, `ffmpeg`, `wdwrite` and `wdread` with fakes. They
  check the exact linux-wallpaperengine arguments for two monitors, settings, stopping the old renderer, a renderer that dies at
  start, stills for every type, quoting in `WorkspaceBack`, restore/random/stop; all 23 style keys, the undo file, undo with
  Window Maker defaults, every Alacritty import case and its exact undo; and the picker under Xvfb (theme colours, thumbnails,
  search, type filter, Enter, double click, Ctrl+S, Ctrl+P with the y/n question, live restyling, the empty state).
- A screenshot of a themed notification and `wmfiles` was looked at (Window Maker's default grey-blue menu colours).
- Generated tiles and the `wmfiles` icon were rendered with ImageMagick/rsvg and looked at; I have **not** seen anything inside a running Window Maker (its XPM/PNG loaders and menu/defaults formats were checked by reading its source).
- **Not tested:** every tool against a *running* Window Maker, `wmwallpaper` with the real linux-wallpaperengine and a real
  Steam library (only fakes and Wallpaper Engine's documented layout), `wmpalette` with the real `wdwrite`/`setstyle`, `wmmediakeys` with real PipeWire/PulseAudio/ALSA, real players and a real
  laptop backlight (only fakes that print what those tools print), the real brightnessctl, `wmgfx` on real hardware (only fake `/sys` data), `wmsettings apply` (needs `wdwrite`), real application notification clients other than `gdbus`, non-Latin glyphs on a machine with CJK fonts, input methods (XIM) in wmfiles, and the wmfiles context menu and drag-and-drop with a real pointer under a real window manager (tests use synthetic events).
- License: MIT (see `LICENSE`). Reference projects keep their own terms (Window Maker is GPL-2.0-or-later).

---

## Development & AI Assistance

wm-desktop was developed with substantial assistance from Anthropic's Claude AI
models, Claude Opus (including Opus 5.6) and Claude Sonnet 5.5.

These models assisted with software architecture, implementation, debugging,
code reviews, testing, documentation, and ongoing development.

The project is maintained by Reedman27, who directs development, makes project
decisions, reviews changes, and tests the results.

AI-assisted development is an important part of the project's workflow, with
changes subject to testing and review.

*wm-desktop is an independent project. It is not affiliated with, sponsored by,
or endorsed by Anthropic.*

---

## Contributing

Bug reports, ideas and pull requests are welcome. Start with
[CONTRIBUTING.md](CONTRIBUTING.md); run `make check` (and `make sanitize`)
before sending a PR.

## Bugs and support

- **Found a bug or have an idea?** [Open an issue](https://github.com/Reedman27/wm-desktop/issues).
- wm-desktop is a personal project maintained in spare time. Help is best-effort
  and there's no support SLA.

## Project status

wm-desktop is actively developed and changes often. Read the
[verification status](#verification-status-honest) above for what has and
hasn't been tested on real hardware.

## License and credits

wm-desktop is released under the [MIT License](LICENSE). © 2026 Reedman27.
Window Maker itself is GPL-2.0-or-later and is used as a reference only; it is
never patched or replaced.
