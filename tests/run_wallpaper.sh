#!/bin/sh
# Tests for wmwallpaper and wmpalette. A fake Steam tree holds the wallpapers; fake linux-wallpaperengine, xrandr,
# ffmpeg, wdwrite and wdread scripts log what they are asked, so nothing on this machine is read or changed.
# The picker is checked on a private Xvfb against the colours of a fixture theme. SKIPs parts whose program
# was not built or whose tools (Xvfb) are missing.
cd "$(dirname "$0")/.."
fail() { echo "FAIL: $1"; [ -f "$T/err" ] && sed 's/^/  stderr: /' "$T/err"; exit 1; }
T=$(mktemp -d); PIDS=""
cleanup() { for p in $PIDS; do kill $p 2>/dev/null; done; [ -f "$T/state/lwe.pid" ] && kill "$(cat "$T/state/lwe.pid")" 2>/dev/null
            pkill -f "$T/bin/linux-wallpaperengine" 2>/dev/null; rm -rf "$T"; }
trap cleanup EXIT
# alive PID: running and not a zombie (containers may have no init to reap detached processes)
alive() { s=$(cat /proc/$1/stat 2>/dev/null) || return 1; case ${s##*) } in Z*|X*) return 1;; esac; return 0; }
W=build/wmwallpaper; PAL=build/wmpalette; S=build/wmsettings

export HOME="$T/home" WMAKER_USER_ROOT="$T/gs" WMTHEME_GLOBAL=/nonexistent WMCONFIG_FILE="$T/wm.conf"
export XDG_CONFIG_HOME="$T/config" XDG_CACHE_HOME="$T/cache" XDG_STATE_HOME="$T/statehome" XDG_RUNTIME_DIR="$T/run" LANG=C
export FAKE="$T/state" WMWALLPAPER_STEAM="$T/steam" WMWALLPAPER_CHECK_MS=600
mkdir -p "$HOME" "$T/gs/Defaults" "$T/bin" "$FAKE/wm" "$T/run"
unset DISPLAY
PATH="$T/bin:$PWD/build:/usr/bin:/bin"; export PATH

# solid-colour binary PPM: ppm FILE W H '\rr\gg\bb'   (octal escapes; never \012)
ppm() { { printf 'P6\n%s %s\n255\n' "$2" "$3"; i=0; while [ $i -lt $(($2 * $3)) ]; do printf "$4"; i=$((i + 1)); done; } > "$1"; }

# ---- fakes
cat > "$T/bin/wdwrite" <<'EOF'
#!/bin/sh
[ "$1" = WindowMaker ] || exit 1
echo "wdwrite $2 $3" >> "$FAKE/log"; printf '%s\n' "$3" > "$FAKE/wm/$2"
EOF
cat > "$T/bin/wdread" <<'EOF'
#!/bin/sh
[ -f "$FAKE/wm/$2" ] && cat "$FAKE/wm/$2" || exit 1
EOF
cat > "$T/bin/xrandr" <<'EOF'
#!/bin/sh
[ -f "$FAKE/nomonitors" ] && exit 1
printf 'Monitors: 2\n 0: +*eDP-1 1920/344x1080/194+0+0  eDP-1\n 1: +HDMI-1 1920/527x1080/296+1920+0  HDMI-1\n'
EOF
cat > "$T/bin/ffmpeg" <<'EOF'
#!/bin/sh
echo "ffmpeg $*" >> "$FAKE/log"
for a; do out=$a; done
[ -f "$FAKE/noffmpeg" ] && exit 1
if [ "$out" = - ]; then cat "$FAKE/frame.ppm"; else cp "$FAKE/frame.ppm" "$out"; fi
EOF
cat > "$T/bin/linux-wallpaperengine" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" > "$FAKE/lwe.args"; echo $$ > "$FAKE/lwe.pid"
[ -f "$FAKE/crash" ] && { echo "Cannot find a valid assets folder"; exit 1; }
echo "rendering"
trap 'echo stopped >> "$FAKE/lwe.events"; exit 0' TERM
while :; do sleep 1; done
EOF
chmod +x "$T/bin"/*
ppm "$FAKE/frame.ppm" 16 16 '\040\100\340'        # what the fake ffmpeg "grabs": a blue frame

# ---- a Steam library with Wallpaper Engine content
WS="$T/steam/steamapps/workshop/content/431960"
mkdir -p "$WS/111" "$WS/222" "$WS/333" "$WS/555" "$T/steam/steamapps/common/wallpaper_engine/assets" "$T/pics"
printf '{"title":"Ocean Waves","type":"video","file":"waves.mp4","preview":"preview.jpg","contentrating":"Everyone"}' > "$WS/111/project.json"
: > "$WS/111/waves.mp4"; ppm "$WS/111/preview.jpg" 32 32 '\040\100\340'
printf '{"title":"Red Planet","type":"scene","file":"scene.json","preview":"preview.jpg"}' > "$WS/222/project.json"
: > "$WS/222/scene.json"; ppm "$WS/222/preview.jpg" 32 32 '\320\040\040'
printf '{"title":"Aurora Web","type":"web","file":"index.html","preview":"preview.gif"}' > "$WS/333/project.json"
: > "$WS/333/index.html"; printf 'GIF89a' > "$WS/333/preview.gif"
printf '{"title":"Some Game","type":"application","file":"game.exe","preview":"preview.jpg"}' > "$WS/555/project.json"
ppm "$WS/555/preview.jpg" 8 8 '\040\300\100'
ppm "$T/pics/my \"pic\".ppm" 8 8 '\200\200\040'

if [ -x $W ]; then
# ------------------------------------------------------------------ wmwallpaper on the command line
$W list > "$T/out" 2>"$T/err" || fail "list"
[ "$(wc -l < "$T/out")" = 4 ] || fail "list should show 4 wallpapers: $(cat "$T/out")"
head -1 "$T/out" | grep -q '^333 *web *Aurora Web$' || fail "list sorted by title, id/type/title: $(head -1 "$T/out")"
grep -q '^111 *video *Ocean Waves$' "$T/out" || fail "list line for 111"
$W dirs > "$T/out" || fail "dirs"
grep -q "library: *$T/steam" "$T/out" && grep -q 'assets: .*wallpaper_engine/assets' "$T/out" && grep -q 'monitors: *eDP-1 HDMI-1' "$T/out" \
  && grep -q 'renderer: *linux-wallpaperengine (found)' "$T/out" && grep -q '4 workshop, 0 bundled' "$T/out" || fail "dirs: $(cat "$T/out")"

# a video wallpaper: a frame becomes WorkspaceBack, linux-wallpaperengine plays it on both monitors
$W set 111 > "$T/out" 2>"$T/err" || fail "set 111"
grep -q 'Ocean Waves (video)' "$T/out" || fail "set prints what it set: $(cat "$T/out")"
grep -q '^(fpixmap, ".*/cache/wm-desktop/wallpapers/[0-9a-f]*\.jpg", "black")$' "$FAKE/wm/WorkspaceBack" || fail "WorkspaceBack: $(cat "$FAKE/wm/WorkspaceBack")"
grep -q 'ffmpeg .*-ss 1 -i .*111/waves.mp4' "$FAKE/log" || fail "video still should be grabbed with ffmpeg"
A=$(cat "$FAKE/lwe.args")
case "$A" in "--fps 30 --silent --assets-dir $T/steam/steamapps/common/wallpaper_engine/assets --scaling fill --screen-root eDP-1 --bg $WS/111 --scaling fill --screen-root HDMI-1 --bg $WS/111") ;;
  *) fail "linux-wallpaperengine arguments: $A";; esac
[ -f "$T/run/wm-desktop-wallpaper.pid" ] || fail "no pid file"
$W current > "$T/out"; grep -q '^Ocean Waves$' "$T/out" && grep -q '^animated (pid [0-9]*)$' "$T/out" || fail "current: $(cat "$T/out")"
[ "$($S get wallpaper_current)" = "$WS/111" ] || fail "wallpaper_current"
grep -q rendering "$T/cache/wm-desktop/wallpaper.log" || fail "renderer output goes to the log"
P1=$(cat "$FAKE/lwe.pid")
: > "$FAKE/log"; $W set 111 >/dev/null 2>&1; grep -q ffmpeg "$FAKE/log" && fail "the grabbed frame should be cached"

# settings reach linux-wallpaperengine; the old renderer is stopped first; a colour already in WorkspaceBack is kept
$S set wallpaper_audio on >/dev/null && $S set wallpaper_volume 40 >/dev/null && $S set wallpaper_scaling fit >/dev/null && $S set wallpaper_fps 60 >/dev/null
printf '%s\n' '(cpixmap, "/old.png", "#123456")' > "$FAKE/wm/WorkspaceBack"
P2=$(cat "$FAKE/lwe.pid")
$W set "red planet" >/dev/null 2>"$T/err" || fail "set by title"
alive "$P2" && fail "previous renderer still running"
grep -q stopped "$FAKE/lwe.events" || fail "previous renderer did not get SIGTERM"
A=$(cat "$FAKE/lwe.args")
case "$A" in "--fps 60 --volume 40 --assets-dir "*"--scaling fit --screen-root eDP-1 --bg $WS/222 --scaling fit --screen-root HDMI-1 --bg $WS/222") ;; *) fail "settings not passed: $A";; esac
grep -q "^(fpixmap, \"$WS/222/preview.jpg\", \"#123456\")$" "$FAKE/wm/WorkspaceBack" || fail "colour not kept / preview not used: $(cat "$FAKE/wm/WorkspaceBack")"

# GIF previews go through ffmpeg to PNG
$W set 333 >/dev/null 2>&1; grep -q 'wallpapers/[0-9a-f]*\.png", ' "$FAKE/wm/WorkspaceBack" || fail "gif preview not converted: $(cat "$FAKE/wm/WorkspaceBack")"

# still-only kinds stop the animation
$S set wallpaper_still center >/dev/null
$W set 555 > "$T/out" 2>"$T/err"; grep -q 'Windows application' "$T/err" || fail "application wallpaper should be explained"
[ -z "$($W current | grep animated)" ] || fail "application wallpaper must not animate"
$W set "$T/pics/my \"pic\".ppm" > "$T/out" 2>"$T/err" || fail "set a picture"
grep -q 'still picture' "$T/out" || fail "picture is a still"
grep -qF '(cpixmap, "'"$T"'/pics/my \"pic\".ppm", ' "$FAKE/wm/WorkspaceBack" || fail "quotes in the path not escaped: $(cat "$FAKE/wm/WorkspaceBack")"
$S set wallpaper_still fill >/dev/null

# no renderer / no monitors / a renderer that dies: the still stays and the reason is told
$S set wallpaper_renderer nothing-like-this >/dev/null
$W set 222 >/dev/null 2>"$T/err"; grep -q 'nothing-like-this is not installed' "$T/err" || fail "missing renderer message"
grep -q "222/preview.jpg" "$FAKE/wm/WorkspaceBack" || fail "still must be set without the renderer"
$S set wallpaper_renderer "" >/dev/null
touch "$FAKE/nomonitors"; $W set 222 >/dev/null 2>"$T/err"; grep -q 'xrandr reports no monitors' "$T/err" || fail "no-monitor message"; rm "$FAKE/nomonitors"
touch "$FAKE/crash"; $W set 222 >/dev/null 2>"$T/err"; grep -q 'stopped at once: Cannot find a valid assets folder' "$T/err" || fail "crash not reported: $(cat "$T/err")"; rm "$FAKE/crash"

# stop, restore, random
$W set 111 >/dev/null 2>&1; P=$(cat "$FAKE/lwe.pid")
$W stop; sleep 0.2; alive "$P" && fail "stop left the renderer running"
$W current | grep -q '^still picture$' || fail "current after stop"
$W stop | grep -q 'no animation running' || fail "second stop"
$W restore >/dev/null 2>&1; grep -q -- "--bg $WS/111" "$FAKE/lwe.args" && $W current | grep -q animated || fail "restore"
$W random >/dev/null 2>&1; [ "$($S get wallpaper_current)" != "$WS/111" ] || fail "random picked the current one"
# random never lands on one that cannot be shown (no preview, not animated) nor on an application wallpaper
R2="$T/steam2/steamapps/workshop/content/431960"; mkdir -p "$R2/801" "$R2/802" "$R2/803"
printf '{"title":"Odd","type":"weird"}' > "$R2/801/project.json"
printf '{"title":"Some App","type":"application","preview":"preview.jpg"}' > "$R2/802/project.json"; ppm "$R2/802/preview.jpg" 8 8 '\040\300\100'
printf '{"title":"Fine","type":"scene","file":"scene.json","preview":"preview.jpg"}' > "$R2/803/project.json"; : > "$R2/803/scene.json"; ppm "$R2/803/preview.jpg" 8 8 '\320\040\040'
for n in 1 2 3 4 5 6 7 8; do
  $S set wallpaper_current "" >/dev/null
  WMWALLPAPER_STEAM="$T/steam2" $W random >/dev/null 2>"$T/err" || fail "random #$n failed on a library with unusable items: $(cat "$T/err")"
  [ "$($S get wallpaper_current)" = "$R2/803" ] || fail "random #$n picked something that cannot be shown: $($S get wallpaper_current)"
done
$W stop >/dev/null
$S set wallpaper_current "$T/gone" >/dev/null; $W restore 2>"$T/err"; [ $? = 1 ] || fail "restore of a missing wallpaper must fail"
$S set wallpaper_current "" >/dev/null; : > "$FAKE/log"; $W restore || fail "restore with nothing chosen"; [ -s "$FAKE/log" ] && fail "restore with nothing chosen must not touch Window Maker"
$W set nope 2>"$T/err"; [ $? = 1 ] && grep -q 'no wallpaper "nope"' "$T/err" || fail "unknown wallpaper"
$W bogus 2>/dev/null; [ $? = 2 ] || fail "usage exit code"
$W stop >/dev/null
echo "ok: wmwallpaper command line"
else echo "SKIP: wmwallpaper (not built: needs Xft headers)"; fi

# ------------------------------------------------------------------ wmpalette
[ -x $PAL ] || { echo "SKIP: wmpalette (not built)"; exit 0; }
rm -rf "$FAKE/wm"; mkdir -p "$FAKE/wm"; : > "$FAKE/log"
# a dark night picture: navy sky, orange lights
{ printf 'P6\n64 64\n255\n'; y=0; while [ $y -lt 64 ]; do x=0; while [ $x -lt 64 ]; do
    if [ $y -lt 48 ]; then printf '\013\032\072'; elif [ $((x % 7)) = 0 ]; then printf '\360\212\044'; else printf '\024\044\077'; fi; x=$((x + 1)); done; y=$((y + 1)); done; } > "$T/night.ppm"
$PAL print "$T/night.ppm" > "$T/p1" || fail "print"
$PAL print "$T/night.ppm" > "$T/p2"; cmp -s "$T/p1" "$T/p2" || fail "palette must be deterministic"
grep -q '^mode *dark$' "$T/p1" && grep -q '^dominant0 *#0b1a3a' "$T/p1" && [ "$(grep -c '^color' "$T/p1")" = 16 ] || fail "print: $(cat "$T/p1")"
$PAL print --light "$T/night.ppm" | grep -q '^mode *light$' || fail "--light"
$S set palette_mode light >/dev/null; $PAL print "$T/night.ppm" | grep -q '^mode *light$' || fail "palette_mode"; $S set palette_mode auto >/dev/null
$PAL show "$T/night.ppm" | grep -q "$(printf '\033\\[48;2;')" || fail "show must print colour swatches"
$PAL export xresources "$T/night.ppm" | grep -q '^\*color15: #' || fail "export xresources"
$PAL export css "$T/night.ppm" | grep -q -- '--wm-accent2-text: #' || fail "export css"
$PAL export alacritty "$T/night.ppm" | grep -q '^\[colors.bright\]' || fail "export alacritty"
if command -v python3 >/dev/null; then $PAL export json "$T/night.ppm" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert len(d["ansi"])==16 and d["mode"]=="dark"' || fail "export json is not valid"; fi
$PAL export yaml "$T/night.ppm" 2>/dev/null; [ $? = 2 ] || fail "unknown export format"
$PAL print "$T/nothing.ppm" 2>"$T/err"; [ $? = 1 ] && grep -q 'cannot read' "$T/err" || fail "missing image"

# apply: every style key, through wdwrite; the old values are saved once
printf '%s\n' '(solid, "#445566")' > "$FAKE/wm/MenuTextBack"; printf '%s\n' '"#abcdef"' > "$FAKE/wm/HighlightColor"
printf '%s\n' "(spixmap, \"$T/night.ppm\", black)" > "$FAKE/wm/WorkspaceBack"
$PAL -n apply > "$T/out" || fail "dry run"; [ "$(grep -c '^wdwrite WindowMaker' "$T/out")" = 23 ] && ! grep -q wdwrite "$FAKE/log" || fail "dry run must only print: $(cat "$T/out")"
$PAL apply --no-terminal > "$T/out" 2>"$T/err" || fail "apply"
grep -q "restyled from $T/night.ppm (dark, 23 keys)" "$T/out" || fail "apply message: $(cat "$T/out")"
for k in FTitleBack FTitleColor PTitleBack UTitleBack UTitleColor MenuTitleBack MenuTitleColor MenuTextBack MenuTextColor MenuDisabledColor \
         HighlightColor HighlightTextColor IconBack IconTitleBack IconTitleColor ResizebarBack FrameBorderColor FrameFocusedBorderColor \
         FrameSelectedBorderColor ClipTitleColor CClipTitleColor WorkspaceBack; do [ -s "$FAKE/wm/$k" ] || fail "$k not written"; done
grep -q '^(vgradient, "#[0-9a-f]\{6\}", "#[0-9a-f]\{6\}")$' "$FAKE/wm/FTitleBack" || fail "FTitleBack: $(cat "$FAKE/wm/FTitleBack")"
grep -q '^(dgradient, ' "$FAKE/wm/IconBack" || fail "IconBack"
BG=$(sed -n 's/^background  *//p' "$T/p1")
[ "$(cat "$FAKE/wm/WorkspaceBack")" = "(spixmap, \"$T/night.ppm\", \"$BG\")" ] || fail "WorkspaceBack keeps the picture and mode: $(cat "$FAKE/wm/WorkspaceBack")"
U="$T/statehome/wm-desktop/palette-undo"
grep -q '^MenuTextBack	(solid, "#445566")$' "$U" && grep -q '^FTitleBack	$' "$U" || fail "undo file: $(cat "$U")"
cp "$U" "$T/undo1"; $PAL apply --no-terminal -q "$T/night.ppm" > "$T/out"; cmp -s "$U" "$T/undo1" || fail "a second apply must keep the first backup"; [ -s "$T/out" ] && fail "-q"
$PAL undo > "$T/out" || fail "undo"
[ "$(cat "$FAKE/wm/MenuTextBack")" = '(solid, "#445566")' ] && [ "$(cat "$FAKE/wm/HighlightColor")" = '"#abcdef"' ] || fail "undo did not restore"
[ "$(cat "$FAKE/wm/FTitleBack")" = '(solid, black)' ] || fail "unset keys come back as Window Maker defaults"
[ -f "$U" ] && fail "undo file should be gone"; $PAL undo | grep -q 'nothing to undo' || fail "second undo"
# no setstyle above, so every key went through wdwrite; the style file was saved anyway
STY="$T/gs/Library/WindowMaker/Styles/Wallpaper.style"
grep -q '^  FTitleBack = (vgradient, ' "$STY" && ! grep -q WorkspaceBack "$STY" && head -1 "$STY" | grep -q '^/\*' || fail "style file: $(cat "$STY")"
# with setstyle: the theme goes in through the style file in one go, only WorkspaceBack through wdwrite
cat > "$T/bin/setstyle" <<'SEOF'
#!/bin/sh
[ "$1" = --no-fonts ] && [ -f "$2" ] || exit 1
echo "setstyle $2" >> "$FAKE/log"
sed -n 's/^  \([A-Za-z]*\) = \(.*\);$/\1 \2/p' "$2" | while read -r k v; do printf '%s\n' "$v" > "$FAKE/wm/$k"; done
SEOF
chmod +x "$T/bin/setstyle"; : > "$FAKE/log"
$PAL apply --no-terminal --name "Night Sky" "$T/night.ppm" > "$T/out" || fail "apply with setstyle"
grep -q "setstyle $T/gs/Library/WindowMaker/Styles/Night Sky.style" "$FAKE/log" && [ "$(grep -c '^wdwrite' "$FAKE/log")" = 1 ] && grep -q '^wdwrite WorkspaceBack' "$FAKE/log" || fail "setstyle path: $(cat "$FAKE/log")"
grep -q "theme saved as .*Night Sky.style" "$T/out" || fail "message names the style: $(cat "$T/out")"
grep -q '^(vgradient, "#' "$FAKE/wm/UTitleBack" || fail "UTitleBack via setstyle"
$PAL apply --name ../x "$T/night.ppm" 2>/dev/null; [ $? = 2 ] || fail "--name must be a plain name"
# a theme, not a colour dump: calm accent, neutral unfocused titles, readable text everywhere
if command -v python3 >/dev/null; then python3 - "$FAKE/wm" <<'PEOF' || fail "theme tones"
import sys, re, colorsys
d = sys.argv[1]
def cols(k): return [tuple(int(h[i:i+2], 16) / 255 for i in (0, 2, 4)) for h in re.findall(r'#([0-9a-f]{6})', open(d + '/' + k).read())]
def lum(c): return sum(w * (v / 12.92 if v <= 0.03928 else ((v + 0.055) / 1.055) ** 2.4) for w, v in zip((0.2126, 0.7152, 0.0722), c))
def cr(a, b): x, y = sorted((lum(a), lum(b))); return (y + 0.05) / (x + 0.05)
sat = lambda c: colorsys.rgb_to_hls(*c)[2]
for c in cols('FTitleBack'): assert sat(c) <= 0.47, ('accent too loud', c)
for c in cols('UTitleBack') + cols('MenuTextBack'): assert sat(c) <= 0.12, ('not neutral', c)
for back, text, r in (('FTitleBack', 'FTitleColor', 4.5), ('UTitleBack', 'UTitleColor', 4.5), ('MenuTitleBack', 'MenuTitleColor', 4.5),
                      ('MenuTextBack', 'MenuTextColor', 7), ('MenuTextBack', 'MenuDisabledColor', 3), ('HighlightColor', 'HighlightTextColor', 4.5)):
    for b in cols(back): assert cr(b, cols(text)[0]) >= r, (back, text, cr(b, cols(text)[0]))
PEOF
fi
rm "$T/bin/setstyle"; $PAL undo -q >/dev/null
# no picture in WorkspaceBack: a gradient from the palette instead, and no image means an error
printf '%s\n' '(solid, black)' > "$FAKE/wm/WorkspaceBack"
$PAL apply 2>"$T/err"; [ $? = 1 ] && grep -q 'has no picture' "$T/err" || fail "no image and no wallpaper"
$PAL apply --no-terminal -q "$T/night.ppm"; grep -q '^(vgradient, ' "$FAKE/wm/WorkspaceBack" || fail "no-picture WorkspaceBack: $(cat "$FAKE/wm/WorkspaceBack")"
$PAL undo -q >/dev/null
[ "$(cat "$FAKE/wm/WorkspaceBack")" = '(solid, black)' ] || fail "undo without a picture gives back the saved background: $(cat "$FAKE/wm/WorkspaceBack")"
# undo gives back the theme and the colour around the picture, never an older picture: the wallpaper now showing stays
rm -f "$U"
printf '%s\n' '(spixmap, "/old/first.png", "#123456")' > "$FAKE/wm/WorkspaceBack"
$PAL apply --no-terminal -q "$T/night.ppm" || fail "apply before the picture-keeping undo"
printf '%s\n' '(fpixmap, "/new/second pic.png", "#abcdef")' > "$FAKE/wm/WorkspaceBack"           # the wallpaper changed since the backup
$PAL undo -q || fail "undo with a newer picture"
[ "$(cat "$FAKE/wm/WorkspaceBack")" = '(fpixmap, "/new/second pic.png", "#123456")' ] || fail "undo must keep the picture showing now and restore only the colour: $(cat "$FAKE/wm/WorkspaceBack")"
printf '%s\n' '(solid, "#222222")' > "$FAKE/wm/WorkspaceBack"                                  # no picture at the first apply, one later
$PAL apply --no-terminal -q "$T/night.ppm" || fail "apply before the second picture-keeping undo"
printf '%s\n' '(cpixmap, "/later.png", "#010101")' > "$FAKE/wm/WorkspaceBack"
$PAL undo -q || fail "undo with a picture set after a solid background"
[ "$(cat "$FAKE/wm/WorkspaceBack")" = '(cpixmap, "/later.png", "#222222")' ] || fail "undo: solid colour back around a later picture: $(cat "$FAKE/wm/WorkspaceBack")"

# Alacritty: asked only on a terminal; --terminal writes the colours and imports them once; undo takes it out
AC="$T/config/alacritty"; mkdir -p "$AC"
$PAL apply -q "$T/night.ppm" > "$T/out" </dev/null; [ -f "$AC/wm-palette.toml" ] && fail "palette_terminal=ask must not touch Alacritty without a terminal"
$PAL apply --terminal -q "$T/night.ppm" || fail "apply --terminal"
grep -q '^\[colors.primary\]' "$AC/wm-palette.toml" && grep -q "^background = \"$BG\"" "$AC/wm-palette.toml" || fail "wm-palette.toml: $(cat "$AC/wm-palette.toml")"
[ "$(cat "$AC/alacritty.toml")" = "$(printf '[general]\nimport = ["%s"]  # wmpalette' "$AC/wm-palette.toml")" ] || fail "new alacritty.toml: $(cat "$AC/alacritty.toml")"
$PAL apply --terminal -q "$T/night.ppm"; [ "$(grep -c wm-palette "$AC/alacritty.toml")" = 1 ] || fail "import added twice"
$PAL undo -q; [ -f "$AC/wm-palette.toml" ] && fail "undo leaves wm-palette.toml"; grep -q wm-palette "$AC/alacritty.toml" && fail "undo leaves the import"
printf '[window]\nopacity = 0.9\n\n[general]\nlive_config_reload = true\n\n[colors.primary]\nbackground = "#000000"\n' > "$AC/alacritty.toml"; cp "$AC/alacritty.toml" "$T/mine.toml"
$S set palette_terminal always >/dev/null
$PAL apply -q "$T/night.ppm" 2>"$T/err" || fail "palette_terminal always"
sed -n '/^\[general\]/{n;p}' "$AC/alacritty.toml" | grep -q "^import = \[\"$AC/wm-palette.toml\"\]  # wmpalette$" || fail "import under [general]: $(cat "$AC/alacritty.toml")"
grep -q 'sets its own \[colors\]' "$T/err" || fail "own colours should be pointed out"
cmp -s "$AC/alacritty.toml.wm-palette.bak" "$T/mine.toml" || fail "alacritty.toml backup"
$PAL undo -q; cmp -s "$AC/alacritty.toml" "$T/mine.toml" || fail "undo must give back the user's alacritty.toml exactly: $(cat "$AC/alacritty.toml")"
printf 'import = ["~/x.toml"]\n' > "$AC/alacritty.toml"
$PAL apply -q "$T/night.ppm"; [ "$(cat "$AC/alacritty.toml")" = "import = [\"$AC/wm-palette.toml\", \"~/x.toml\"]" ] || fail "existing import list: $(cat "$AC/alacritty.toml")"
$PAL undo -q; [ "$(cat "$AC/alacritty.toml")" = 'import = ["~/x.toml"]' ] || fail "undo in an import list"
$S set palette_terminal never >/dev/null; rm "$AC/alacritty.toml"; $PAL apply --terminal -q "$T/night.ppm"; [ -f "$AC/alacritty.toml" ] || fail "--terminal beats palette_terminal never"
$PAL undo -q; rm -f "$AC/alacritty.toml"; printf 'colors: {}\n' > "$AC/alacritty.yml"
$PAL apply --terminal -q "$T/night.ppm" 2>"$T/err"; grep -q 'alacritty migrate' "$T/err" && [ ! -f "$AC/alacritty.toml" ] || fail "yml config must be left alone"
rm "$AC/alacritty.yml"; $PAL undo -q
echo "ok: wmpalette"

# wmwallpaper runs wmpalette with wallpaper_palette on
if [ -x $W ]; then
  $S set wallpaper_palette on >/dev/null; $S set palette_terminal never >/dev/null; rm -rf "$FAKE/wm"; mkdir -p "$FAKE/wm"
  $W set 222 > "$T/out" 2>&1; grep -q 'restyled from' "$T/out" && [ -s "$FAKE/wm/FTitleBack" ] || fail "wallpaper_palette on: $(cat "$T/out")"
  grep -q "^(fpixmap, \"$WS/222/preview.jpg\", \"#" "$FAKE/wm/WorkspaceBack" || fail "palette background around the wallpaper"
  $W stop >/dev/null; $PAL undo -q; $S set wallpaper_palette off >/dev/null
  echo "ok: wmwallpaper + wmpalette"
fi

# ------------------------------------------------------------------ the picker
[ -x $W ] || exit 0
command -v Xvfb >/dev/null || { echo "SKIP: wmwallpaper picker (need Xvfb)"; exit 0; }
D=:$((70 + $$ % 20))
Xvfb $D -screen 0 1024x768x24 >/dev/null 2>&1 & PIDS="$PIDS $!"; sleep 1
export DISPLAY=$D
cat > "$T/gs/Defaults/WindowMaker" <<EOT
{
  MenuTextBack = (solid, "#336699");
  MenuTitleBack = (solid, "rgb:aa/00/00");
  MenuTextColor = "#ffffff";
  MenuTitleColor = "#00ff00";
  HighlightColor = "#ffcc00";
  HighlightTextColor = "#000000";
  MenuDisabledColor = "#808080";
  MenuTextFont = "Sans:pixelsize=13";
  MenuTitleFont = "Sans:bold:pixelsize=13";
}
EOT
rm -rf "$FAKE/wm"; mkdir -p "$FAKE/wm"; $S set wallpaper_current "$WS/222" >/dev/null
X=build/xprobe
$W 2>"$T/err" & WP=$!; PIDS="$PIDS $WP"
for i in 1 2 3 4 5 6 7 8 9 10; do set -- $($X find WMWallpaper); [ $# = 6 ] && break; sleep 0.3; done
[ $# = 6 ] || fail "no picker window"
WIN=$1; WW=$5; WH=$6; sleep 0.5
[ "$($X pixel $WIN $((WW / 2)) $((WH - 3)))" = "aa0000" ] || fail "status line is not MenuTitleBack: $($X pixel $WIN $((WW / 2)) $((WH - 3)))"
[ "$($X pixel $WIN 3 $((WH / 2)))" = "336699" ] || fail "body is not MenuTextBack"
[ "$($X count $WIN ffcc00)" -gt 1000 ] || fail "selected tile not in HighlightColor"
THUMBS=0; ldd $W 2>/dev/null | grep -q libwraster && THUMBS=1     # thumbnails need libwraster
[ $THUMBS = 0 ] || { [ "$($X count $WIN 2040e0 6)" -gt 500 ] && [ "$($X count $WIN d02020 6)" -gt 500 ]; } || fail "thumbnails not drawn: $($X count $WIN 2040e0 6) $($X count $WIN d02020 6)"
[ "$($X count $WIN 00ff00)" -gt 0 ] || fail "no status text in MenuTitleColor"
# the current wallpaper (222, Red Planet) is selected: its tile is the highlighted one
SEL=$($X count $WIN ffcc00)
# search narrows to one; Enter sets it
for k in o c e a n; do $X key $WIN $k; done; sleep 0.4
[ $THUMBS = 0 ] || { [ "$($X count $WIN d02020 6)" -eq 0 ] && [ "$($X count $WIN 2040e0 6)" -gt 500 ]; } || fail "search did not filter"
$X key $WIN Return; sleep 1
grep -q -- "--bg $WS/111" "$FAKE/lwe.args" && [ "$($S get wallpaper_current)" = "$WS/111" ] || fail "Enter did not set the wallpaper"
$X key $WIN ctrl+s; sleep 0.4; $W current | grep -q 'still picture' || fail "Ctrl+S did not stop the animation"
# Escape clears the search; Tab filters by type (Scene: only Red Planet)
$X key $WIN Escape; sleep 0.3; [ $THUMBS = 0 ] || [ "$($X count $WIN d02020 6)" -gt 500 ] || fail "Escape did not clear the search"
$X key $WIN Tab; sleep 0.3; [ $THUMBS = 0 ] || { [ "$($X count $WIN 2040e0 6)" -eq 0 ] && [ "$($X count $WIN d02020 6)" -gt 500 ]; } || fail "Tab: Scene filter"
$X key $WIN Return; sleep 1; [ "$($S get wallpaper_current)" = "$WS/222" ] || fail "Tab + Enter must set the only scene"; $X key $WIN ctrl+s; sleep 0.3
$X key $WIN Escape; sleep 0.3
# Ctrl+P with palette_terminal ask: the question in the status line, n keeps Alacritty as it is
$S set palette_terminal ask >/dev/null
printf '%s\n' "(fpixmap, \"$T/night.ppm\", black)" > "$FAKE/wm/WorkspaceBack"
$X key $WIN ctrl+p; sleep 0.4; $X key $WIN n; sleep 1.5
[ -s "$FAKE/wm/FTitleBack" ] && [ ! -f "$AC/wm-palette.toml" ] || fail "Ctrl+P / n"
# wmpalette changed the theme file? no: the fake wdwrite keeps keys elsewhere. A real theme change restyles the picker:
sed -i 's/rgb:aa\/00\/00/#222266/' "$T/gs/Defaults/WindowMaker"; touch -d '+5 seconds' "$T/gs/Defaults/WindowMaker"; sleep 1.6
[ "$($X pixel $WIN $((WW / 2)) $((WH - 3)))" = "222266" ] || fail "picker did not follow the theme change"
# double click on the first tile sets it (Aurora Web, sorted first)
$X click $WIN 60 90; $X click $WIN 60 90; sleep 1
[ "$($S get wallpaper_current)" = "$WS/333" ] || fail "double click did not set: $($S get wallpaper_current)"
$X key $WIN Escape; sleep 0.5; kill -0 $WP 2>/dev/null && fail "Escape did not close the picker"
$W stop >/dev/null
# empty: explains how to get wallpapers
WMWALLPAPER_STEAM="$T/empty" $W 2>"$T/err" & WP=$!; PIDS="$PIDS $WP"
for i in 1 2 3 4 5 6 7 8 9 10; do set -- $($X find WMWallpaper); [ $# = 6 ] && break; sleep 0.3; done
sleep 0.5; [ "$($X count $1 ffffff)" -gt 50 ] || fail "empty picker shows no text"
kill $WP
echo "ok: wmwallpaper picker"
