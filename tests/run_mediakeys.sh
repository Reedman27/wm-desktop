#!/bin/sh
# Tests for wmmediakeys. Fake wpctl / pactl / amixer / playerctl / brightnessctl scripts and a fake sysfs backlight
# stand in for the real system, so nothing on this machine is read or changed. The X part runs on a private Xvfb
# and checks that the on-screen display is drawn in the colours of a fixture theme; real key presses (the grab
# path) are sent with xdotool when it is installed. SKIPs when wmmediakeys is not built or Xvfb is missing.
cd "$(dirname "$0")/.."
fail() { echo "FAIL: $1"; [ -f "$T/derr" ] && sed 's/^/  daemon: /' "$T/derr"; exit 1; }
[ -x build/wmmediakeys ] || { echo "SKIP: wmmediakeys tests (not built: needs Xft headers)"; exit 0; }
T=$(mktemp -d); PIDS=""
cleanup() { for p in $PIDS; do kill $p 2>/dev/null; done; rm -rf "$T"; }
trap cleanup EXIT
M=build/wmmediakeys

export HOME="$T/home" WMAKER_USER_ROOT="$T/gs" WMTHEME_GLOBAL=/nonexistent WMCONFIG_FILE="$T/wm.conf"
export XDG_DATA_HOME="$T/data" XDG_DATA_DIRS="$T/nodata" XDG_CONFIG_HOME="$T/config" WMMEDIAKEYS_BACKLIGHT="$T/bl" LANG=C
export FAKE="$T/state"; mkdir -p "$HOME" "$T/gs/Defaults" "$T/bin" "$FAKE" "$T/bl"
unset DISPLAY
PATH="$T/bin:/usr/bin:/bin"; export PATH
S=build/wmsettings

# ---- fakes: each keeps its state in $FAKE and logs its arguments
cat > "$T/bin/wpctl" <<'EOF'
#!/bin/sh
echo "wpctl $*" >> "$FAKE/log"
case "$*" in *SOURCE*) v=micvol m=micmute;; *) v=vol m=mute;; esac
case $1 in
get-volume) printf 'Volume: %s%s\n' "$(cat "$FAKE/$v")" "$( [ "$(cat "$FAKE/$m")" = 1 ] && echo ' [MUTED]')";;
set-volume) p=${3%\%}; awk -v p="$p" 'BEGIN{printf "%.2f\n", p/100}' > "$FAKE/vol";;
set-mute) if [ "$3" = toggle ]; then echo $((1 - $(cat "$FAKE/$m"))) > "$FAKE/$m"; else echo "$3" > "$FAKE/$m"; fi;;
*) exit 1;;
esac
EOF
cat > "$T/bin/pactl" <<'EOF'
#!/bin/sh
echo "pactl $*" >> "$FAKE/log"
p=$(awk '{printf "%d", $1*100+0.5}' "$FAKE/vol")
case $1 in
get-sink-volume) echo "Volume: front-left: 26214 /  $p% / -23.88 dB,   front-right: 26214 /  $p% / -23.88 dB";;
get-sink-mute) [ "$(cat "$FAKE/mute")" = 1 ] && echo "Mute: yes" || echo "Mute: no";;
set-sink-volume) awk -v p="${3%\%}" 'BEGIN{printf "%.2f\n", p/100}' > "$FAKE/vol";;
set-sink-mute) if [ "$3" = toggle ]; then echo $((1 - $(cat "$FAKE/mute"))) > "$FAKE/mute"; else echo "$3" > "$FAKE/mute"; fi;;
*) exit 1;;
esac
EOF
cat > "$T/bin/playerctl" <<'EOF'
#!/bin/sh
echo "playerctl $*" >> "$FAKE/log"
[ -f "$FAKE/noplayer" ] && { echo "No players found" >&2; exit 1; }
[ "$1" = -p ] && { [ "$2" = mpv ] || { echo "No players found" >&2; exit 1; }; shift 2; }
case $1 in
status) cat "$FAKE/pstatus";;
metadata) printf '%s\tSome Artist\tSome Song\t83000000\t240000000\n' "$(cat "$FAKE/pstatus")";;
play-pause) [ "$(cat "$FAKE/pstatus")" = Playing ] && echo Paused > "$FAKE/pstatus" || echo Playing > "$FAKE/pstatus";;
pause|stop) echo Paused > "$FAKE/pstatus";;
esac
EOF
cat > "$T/mpc" <<'EOF'
#!/bin/sh
echo "mpc $*" >> "$FAKE/log"
case "$*" in
*status*) printf 'MPD Artist\037MPD Song\n[%s] #3/12   1:05:00/1:30:00 (72%%)\nvolume: 80%%   repeat: off\n' "$(cat "$FAKE/mstatus")";;
"-q toggle") [ "$(cat "$FAKE/mstatus")" = playing ] && echo paused > "$FAKE/mstatus" || echo playing > "$FAKE/mstatus";;
esac
EOF
chmod +x "$T/mpc"
cat > "$T/bin/brightnessctl" <<'EOF'
#!/bin/sh
echo "brightnessctl $*" >> "$FAKE/log"
echo "$5" > "$FAKE/brightnessctl-value"
EOF
cat > "$T/bin/fakecalc" <<'EOF'
#!/bin/sh
echo "calc $*" >> "$FAKE/log"
EOF
chmod +x "$T/bin"/*
reset() { echo 0.40 > "$FAKE/vol"; echo 0 > "$FAKE/mute"; echo 0.70 > "$FAKE/micvol"; echo 0 > "$FAKE/micmute"; echo Paused > "$FAKE/pstatus"; echo paused > "$FAKE/mstatus"; : > "$FAKE/log"
          chmod 644 "$T/bl/brightness" 2>/dev/null; echo 120 > "$T/bl/brightness"; echo 240 > "$T/bl/max_brightness"; echo raw > "$T/bl/type"; }
vol() { cat "$FAKE/vol"; }

# ------------------------------------------------------------------ direct actions (no X display, no daemon)
reset
$M status > "$T/st" || fail "status exited non-zero"
grep -q '^volume *40% (wpctl)' "$T/st"     || fail "status: volume via wpctl: $(cat "$T/st")"
grep -q '^microphone *70%' "$T/st"         || fail "status: microphone"
grep -q '^brightness *50%' "$T/st"         || fail "status: brightness from sysfs"
grep -q '^player *Paused: Some Artist - Some Song \[1:23/4:00\] (playerctl)' "$T/st" || fail "status: player: $(grep player "$T/st")"
[ "$($M volume-up)" = "Volume 45%" ]       || fail "volume-up output"
[ "$(vol)" = 0.45 ]                         || fail "volume-up did not set 45% (got $(vol))"
$M volume-down >/dev/null; $M volume-down >/dev/null; [ "$(vol)" = 0.35 ] || fail "volume-down (got $(vol))"
echo 0.98 > "$FAKE/vol"; $M volume-up >/dev/null; [ "$(vol)" = 1.00 ] || fail "volume-up must stop at 100% (got $(vol))"
$M volume-up >/dev/null; [ "$(vol)" = 1.00 ] || fail "volume-up went past 100%"
$S set mediakeys_max_volume 120 >/dev/null; $M volume-up >/dev/null; [ "$(vol)" = 1.05 ] || fail "mediakeys_max_volume 120 (got $(vol))"
echo 1.30 > "$FAKE/vol"; $M volume-up >/dev/null; [ "$(vol)" = 1.30 ] || fail "volume above the limit must not jump down"
$S set mediakeys_max_volume 100 >/dev/null
reset; $S set mediakeys_volume_step 10 >/dev/null; $M volume-up >/dev/null; [ "$(vol)" = 0.50 ] || fail "mediakeys_volume_step 10 (got $(vol))"
$S set mediakeys_volume_step 5 >/dev/null
reset; [ "$($M mute)" = "Volume (muted) 40%" ] || fail "mute output"; [ "$(cat "$FAKE/mute")" = 1 ] || fail "mute did not toggle"
$M volume-down >/dev/null; [ "$(cat "$FAKE/mute")" = 1 ] || fail "volume-down must keep mute"
$M volume-up >/dev/null; [ "$(cat "$FAKE/mute")" = 0 ] || fail "volume-up must unmute"
[ "$($M mic-mute)" = "Microphone muted 70%" ] || fail "mic-mute: $($M status)"
grep -q 'set-mute @DEFAULT_AUDIO_SOURCE@ toggle' "$FAKE/log" || fail "mic-mute must toggle the default source"
# pactl backend, chosen explicitly and by auto-detection when wpctl is gone
reset; $S set mediakeys_audio pactl >/dev/null
[ "$($M volume-up)" = "Volume 45%" ] || fail "pactl volume-up: $(cat "$FAKE/log")"
grep -q '^pactl set-sink-volume @DEFAULT_SINK@ 45%' "$FAKE/log" || fail "pactl set-sink-volume call"
# "Gone" tools are shadowed by stubs that fail like a missing command, not moved away: PATH still has /usr/bin,
# and a real wpctl, pactl or amixer there would otherwise be found and the test would depend on this machine.
mkdir "$T/off"
gone() { for t; do if [ -e "$T/bin/$t" ]; then mv "$T/bin/$t" "$T/off/$t"; fi; printf '#!/bin/sh\nexit 127\n' > "$T/bin/$t"; chmod +x "$T/bin/$t"; done; }
back() { for t; do rm -f "$T/bin/$t"; if [ -e "$T/off/$t" ]; then mv "$T/off/$t" "$T/bin/$t"; fi; done; }
$S set mediakeys_audio auto >/dev/null; gone wpctl amixer
reset; $M status | grep -q '(pactl)' || fail "auto must fall back to pactl"; back wpctl amixer
# no sound tool at all
gone wpctl pactl amixer
$M volume-up | grep -q 'No audio control found' || fail "missing sound tools must be reported"
back wpctl pactl amixer
# media keys
reset; [ "$($M play-pause)" = "Playing 1:23: Some Artist - Some Song" ] || fail "play-pause output: $($M play-pause)"
grep -q '^playerctl play-pause' "$FAKE/log" || fail "play-pause must call playerctl"
$M next | grep -q '^Next (Playing)' || fail "next output"; grep -q '^playerctl next' "$FAKE/log" || fail "next"
$M previous >/dev/null; grep -q '^playerctl previous' "$FAKE/log" || fail "previous"
touch "$FAKE/noplayer"; $M play-pause | grep -q 'No media player' || fail "no player must be reported"
# MPD through mpc: chosen automatically when no MPRIS player answers (as the wmmedia dockapp supports both)
cp "$T/mpc" "$T/bin/mpc"; reset; touch "$FAKE/noplayer"
[ "$($M play-pause)" = "Playing 65:00: MPD Artist - MPD Song" ] || fail "mpc fallback: $($M play-pause; cat "$FAKE/log")"
grep -q '^mpc -q toggle' "$FAKE/log" || fail "mpc toggle"
$M previous >/dev/null; grep -q '^mpc -q prev' "$FAKE/log" || fail "mpc prev"
$M status | grep -q '^player .*MPD Song \[65:00/90:00\] (mpc)' || fail "status via mpc: $($M status | grep player)"
rm "$FAKE/noplayer"; $S set mediakeys_media mpc >/dev/null; reset; $M next >/dev/null; grep -q '^mpc -q next' "$FAKE/log" || fail "mediakeys_media mpc"
$S set mediakeys_media auto >/dev/null; rm "$T/bin/mpc"
# one named player (playerctl -p)
$S set mediakeys_player mpv >/dev/null; reset; $M play-pause >/dev/null; grep -q '^playerctl -p mpv play-pause' "$FAKE/log" || fail "mediakeys_player must pass -p"
$S set mediakeys_player spotify >/dev/null; $M play-pause | grep -q 'No media player' || fail "absent named player"
$S set mediakeys_player "" >/dev/null
# brightness: sysfs directly, never below 1%, brightnessctl when the file is read-only
reset; [ "$($M brightness-up)" = "Brightness 55%" ] || fail "brightness-up output"; [ "$(cat "$T/bl/brightness")" = 132 ] || fail "brightness-up value $(cat "$T/bl/brightness")"
$M brightness-down >/dev/null; [ "$(cat "$T/bl/brightness")" = 120 ] || fail "brightness-down value"
echo 3 > "$T/bl/brightness"; $M brightness-down >/dev/null; [ "$(cat "$T/bl/brightness")" = 2 ] || fail "brightness must stay above zero ($(cat "$T/bl/brightness"))"
$M brightness-down >/dev/null; [ "$(cat "$T/bl/brightness")" -ge 1 ] || fail "brightness reached 0"
if [ "$(id -u)" != 0 ]; then   # root can write a read-only file, so this check needs a normal user
  reset; chmod 444 "$T/bl/brightness"; $M brightness-up >/dev/null
  grep -q '^brightnessctl -q -d bl set 132' "$FAKE/log" || fail "read-only sysfs must fall back to brightnessctl: $(cat "$FAKE/log")"
fi
# launcher keys: an explicit command, and a helpful message when nothing is found
reset; $S set mediakeys_calculator "$T/bin/fakecalc --x" >/dev/null; $M calculator; sleep 0.3
grep -q '^calc --x' "$FAKE/log" || fail "mediakeys_calculator command was not started"
$S set mediakeys_calculator "" >/dev/null
$M calculator | grep -q 'wmsettings set mediakeys_calculator' || fail "missing calculator must explain the setting"
$M bogus 2>/dev/null; [ $? = 2 ] || fail "unknown action must exit 2"
# settings validation
$S set mediakeys_volume_step 0 2>/dev/null && fail "volume step 0 accepted"
$S set mediakeys_keys audio,nonsense 2>/dev/null && fail "bad key group accepted"
$S set mediakeys_audio jack 2>/dev/null && fail "unknown audio tool accepted"
$S set mediakeys_media vlc 2>/dev/null && fail "unknown media backend accepted"
echo "ok: wmmediakeys actions"

# ------------------------------------------------------------------ the daemon and its display
command -v Xvfb >/dev/null || { echo "SKIP: wmmediakeys display tests (need Xvfb)"; exit 0; }
D=:$((50 + $$ % 20))
Xvfb $D -screen 0 1024x600x24 >/dev/null 2>&1 & PIDS="$PIDS $!"; sleep 1
export DISPLAY=$D
cat > "$T/gs/Defaults/WindowMaker" <<EOT
{
  MenuTextBack = (solid, "#336699");
  MenuTitleBack = (solid, "rgb:aa/00/00");
  MenuTextColor = "#ffffff";
  MenuTitleColor = "#00ff00";
  HighlightColor = "#ffcc00";
  MenuDisabledColor = "#808080";
  MenuTextFont = "Sans:pixelsize=13";
  MenuTitleFont = "Sans:bold:pixelsize=13";
}
EOT
P=build/xprobe
reset; $S set mediakeys_osd_timeout 800 >/dev/null
$M -v 2>"$T/derr" >"$T/dout" & DP=$!; PIDS="$PIDS $DP"
for i in 1 2 3 4 5 6 7 8 9 10; do grep -q 'grabbed' "$T/derr" 2>/dev/null && break; sleep 0.3; done
grep -q 'theme from 1 Window Maker defaults file' "$T/derr" || fail "daemon did not read the theme"
N=$(sed -n 's/.*grabbed \([0-9]*\) keys.*/\1/p' "$T/derr"); [ "${N:-0}" -ge 15 ] || fail "expected the media keys to be grabbed, got: $(cat "$T/derr")"
$M 2>"$T/second"; [ $? = 1 ] && grep -q 'already running' "$T/second" || fail "a second instance must refuse to start"
$M status | grep -q '^daemon *running' || fail "status must see the daemon"
$M keys | grep -q '^XF86AudioRaiseVolume *volume-up *audio *on' || fail "keys listing"

# an action sent to the daemon is done there and shown
$M volume-up; sleep 0.4
[ "$(vol)" = 0.45 ] || fail "daemon did not do volume-up"
set -- $($P find WMMediaKeys); [ $# -eq 6 ] || fail "expected one display window, got: $*"
W=$1; [ "$2" = 1 ] || fail "display not mapped"; WW=$5; WH=$6
[ "$($P pixel $W $((WW / 2)) 4)" = "aa0000" ] || fail "title bar is not MenuTitleBack (got $($P pixel $W $((WW / 2)) 4))"
[ "$($P pixel $W $((WW - 3)) $((WH - 3)))" = "336699" ] || fail "body is not MenuTextBack"
[ "$($P count $W 00ff00)" -gt 0 ] || fail "no MenuTitleColor text"
HI45=$($P count $W ffcc00); [ "$HI45" -gt 0 ] || fail "no level bar in HighlightColor"
$M volume-up; $M volume-up; sleep 0.4; [ "$(vol)" = 0.55 ] || fail "two more volume-ups"
HI55=$($P count $W ffcc00); [ "$HI55" -gt "$HI45" ] || fail "bar did not grow with the volume ($HI45 -> $HI55)"
$M mute; sleep 0.4
[ "$($P count $W ffcc00)" -eq 0 ] || fail "muted bar must not use the highlight colour"
[ "$($P count $W 808080)" -gt 0 ] || fail "muted bar must use MenuDisabledColor"
sleep 1.2; set -- $($P find WMMediaKeys); [ "$2" = 0 ] || fail "display did not hide after mediakeys_osd_timeout"
# a theme change restyles the next display
sed -i 's/rgb:aa\/00\/00/#222266/' "$T/gs/Defaults/WindowMaker"; touch -d '+5 seconds' "$T/gs/Defaults/WindowMaker"
$M brightness-up; sleep 0.4
[ "$($P pixel $W $((WW / 2)) 4)" = "222266" ] || fail "display did not follow the theme change"
$S set mediakeys_osd off >/dev/null; $M volume-down; sleep 1.0; $M volume-down; sleep 0.3
set -- $($P find WMMediaKeys); [ "$2" = 0 ] || fail "mediakeys_osd off must keep the display hidden"
$S set mediakeys_osd on >/dev/null

# real key presses go through the passive grabs
if command -v xdotool >/dev/null; then
  reset; xdotool key XF86AudioRaiseVolume; sleep 0.4; [ "$(vol)" = 0.45 ] || fail "XF86AudioRaiseVolume key press (vol $(vol))"
  xdotool key XF86AudioPlay; sleep 0.6; grep -q '^playerctl play-pause' "$FAKE/log" || fail "XF86AudioPlay key press"
  xdotool key XF86MonBrightnessUp; sleep 0.3; [ "$(cat "$T/bl/brightness")" = 132 ] || fail "XF86MonBrightnessUp key press"
  xdotool keydown Num_Lock keyup Num_Lock; xdotool key XF86AudioLowerVolume; xdotool keydown Num_Lock keyup Num_Lock; sleep 0.4
  [ "$(vol)" = 0.40 ] || fail "keys must work with NumLock on (vol $(vol))"
  echo "ok: wmmediakeys key presses"
else echo "SKIP: wmmediakeys key presses (need xdotool)"; fi

# --replace hands over the keys; mediakeys_keys limits what is grabbed
$S set mediakeys_keys audio >/dev/null
$M --replace 2>"$T/derr2" & D2=$!; PIDS="$PIDS $D2"
for i in 1 2 3 4 5 6 7 8 9 10; do grep -q 'grabbed' "$T/derr2" 2>/dev/null && break; sleep 0.3; done
sleep 0.3; kill -0 $DP 2>/dev/null && fail "old instance did not exit on --replace"
grep -q 'grabbed 4 keys$' "$T/derr2" || fail "mediakeys_keys audio must grab exactly the 4 audio keys: $(cat "$T/derr2")"
if command -v xdotool >/dev/null; then
  reset; xdotool key XF86MonBrightnessUp; sleep 0.3; [ "$(cat "$T/bl/brightness")" = 120 ] || fail "brightness key must be left alone with mediakeys_keys audio"
  xdotool key XF86AudioRaiseVolume; sleep 0.4; [ "$(vol)" = 0.45 ] || fail "audio key after --replace"
fi
kill $D2; sleep 0.2; kill -0 $D2 2>/dev/null && fail "daemon ignored SIGTERM"
echo "ok: wmmediakeys daemon and display"
