#!/bin/sh
# Tests that need a display: wmdock list/watch against a fake EWMH window manager, plus headless icon/state/attrs checks.
# The X part is skipped (not failed) when Xvfb is missing.
cd "$(dirname "$0")/.."
fail() { echo "FAIL: $1"; exit 1; }
FIX="$PWD/tests/fixtures"
T=$(mktemp -d); PIDS=""
cleanup() { for p in $PIDS; do kill "$p" 2>/dev/null; done; rm -rf "$T"; }
trap cleanup EXIT

# ---- no display needed ----
export XDG_CACHE_HOME="$T/cache"
export HOME=/nonexistent XDG_DATA_HOME=/nonexistent XDG_DATA_DIRS="$FIX/share" WMDOCK_APPDIR="$FIX/share" LANG=C
build/wmdock state org.gnome.Calculator | grep -q 'Name = "gnome-calculator.Gnome-calculator"' || fail "dock state name"
build/wmdock state org.gnome.Calculator | grep -q 'Command = "gnome-calculator"'              || fail "dock state command"
build/wmdock attrs | grep -q 'icons/hicolor/128x128/apps/org.gnome.Calculator.png'            || fail "icon: should prefer larger raster over smaller"
build/wmdock attrs | grep -q 'vtool.Vtool.* = { Icon = ".*\.xpm"' || fail "icon: app whose only icon is an unusable SVG must get a generated tile, not nothing"

export WMCONFIG_FILE="$T/settings.conf"
build/wmsettings set focus sloppy && build/wmsettings set animations off || fail "settings set"
build/wmsettings set icon_size 500 2>/dev/null && fail "settings accepted out-of-range value"
build/wmsettings set focus bogus 2>/dev/null && fail "settings accepted bad choice"
[ "$(build/wmsettings get focus)" = "sloppy" ]                    || fail "settings get"
build/wmsettings set notify_corner bottom-left && [ "$(build/wmsettings get notify_corner)" = "bottom-left" ] || fail "notify_corner setting"
build/wmsettings set notify_corner middle 2>/dev/null && fail "notify_corner accepted a bad value"
# wmnotifyctl (shell front end for the notify settings)
if [ -x build/wmnotify-send ]; then
  CT="env PATH=$PWD/build:$PATH WMCONFIG_FILE=$T/ctl.conf WMNOTIFY_HISTORY=$T/ctl-history sh tools/wmnotifyctl"
  [ "$($CT dnd status)" = "do not disturb: off" ]                          || fail "wmnotifyctl dnd default"
  [ "$($CT dnd toggle)" = "do not disturb: on" ] && [ "$($CT dnd status)" = "do not disturb: on" ] || fail "wmnotifyctl dnd toggle"
  $CT dnd off >/dev/null; [ "$($CT dnd status)" = "do not disturb: off" ] || fail "wmnotifyctl dnd off"
  $CT mute Slack >/dev/null; $CT mute discord >/dev/null; $CT mute slack >/dev/null
  [ "$($CT muted | paste -sd, -)" = "discord,slack" ] || fail "wmnotifyctl mute list (re-muting must not duplicate): $($CT muted | paste -sd, -)"
  $CT unmute SLACK >/dev/null; [ "$($CT muted)" = "discord" ]              || fail "wmnotifyctl unmute is case-insensitive"
  $CT unmute discord >/dev/null; [ -z "$($CT muted)" ]                     || fail "wmnotifyctl unmute last one"
  $CT mute "a b" 2>/dev/null && fail "wmnotifyctl accepted a name with a space"
  $CT bogus >/dev/null 2>&1 && fail "wmnotifyctl accepted an unknown command"
  printf '1\t1\tshown\t1\tapp\tsum\tbody\n' > "$T/ctl-history"; $CT history 5 | grep -q "app: sum" || fail "wmnotifyctl history"
  $CT clear-history >/dev/null; [ ! -s "$T/ctl-history" ] || fail "wmnotifyctl clear-history"
fi
build/wmsettings apply --dry-run | grep -q 'FocusMode Sloppy'     || fail "settings -> FocusMode"
build/wmsettings apply --dry-run | grep -q 'DisableAnimations YES' || fail "settings inverted bool"
[ -z "$(build/wmsettings apply --dry-run | grep 'DisableDock\|IconSize')" ]            || fail "settings apply wrote a key nobody set"
printf '# keep me\nterminal = foot -e\n' > "$WMCONFIG_FILE"; build/wmsettings set focus click
grep -q '^# keep me' "$WMCONFIG_FILE"                              || fail "settings dropped comments"
build/wmmenud --once -o "$T/m" --dir "$FIX/share" 2>/dev/null; grep -q 'foot -e htop' "$T/m" || fail "wmmenud ignores shared terminal setting"
build/wmmenud --once --apps-only -o "$T/apps.menu" --dir "$FIX/share" 2>/dev/null
head -n1 "$T/apps.menu" | grep -q '^("Applications",'              || fail "wmmenud --apps-only: not an Applications submenu"
grep -q 'foot -e htop' "$T/apps.menu"                              || fail "wmmenud --apps-only: lost the terminal setting"
! grep -q 'Window Maker\|EXIT\|RESTART' "$T/apps.menu"             || fail "wmmenud --apps-only: contains root-menu entries"
( export HOME="$T/h-apps" XDG_CONFIG_HOME=; build/wmmenud --once --apps-only --dir "$FIX/share" 2>/dev/null; [ -s "$HOME/.config/wm-desktop/applications.menu" ] ) \
                                                                   || fail "wmmenud --apps-only: wrong default output path"
unset WMCONFIG_FILE

echo "all headless tests passed"

# ---- need X (Xvfb only; wmnotify and wmfiles are covered by run_gui.sh) ----
command -v Xvfb >/dev/null || { echo "SKIP: X tests (need Xvfb)"; exit 0; }
# let Xvfb pick a free display itself (no guessing from the PID); wait up to ~10 s for it to report one
Xvfb -displayfd 3 -screen 0 800x400x24 3>"$T/display" >/dev/null 2>&1 & XPID=$!; PIDS="$PIDS $XPID"
for i in $(seq 100); do
  [ -s "$T/display" ] && break
  kill -0 "$XPID" 2>/dev/null || fail "Xvfb failed to start (needs Xvfb with -displayfd, X.Org server 1.13 or newer)"
  sleep 0.1
done
[ -s "$T/display" ] || fail "Xvfb did not report a display"
export DISPLAY=":$(head -n1 "$T/display")"

build/wmdock watch > "$T/watch" & PIDS="$PIDS $!"; sleep 0.5
build/fakewm gnome-calculator Gnome-calculator Calculator 1500 & sleep 0.5
ok=0; for i in 1 2 3 4 5 6 7 8 9 10; do build/wmdock list | grep -q 'Gnome-calculator.org.gnome.Calculator.*Calculator' && { ok=1; break; }; sleep 0.5; done
[ $ok = 1 ] || fail "dock list match"
sleep 2
grep -q '^open.*org.gnome.Calculator' "$T/watch"  || fail "dock watch: open event"
grep -q '^close.*org.gnome.Calculator' "$T/watch" || fail "dock watch: close event"
# wmdock adopt: windows Window Maker cannot launch get a command, iconless ones an icon entry
AT="$T/adopt-attrs"; export WMDOCK_ATTRS_FILE="$AT" WMDOCK_PROC="$T/proc";   # fake /proc: the real one has real sandboxes
printf '{\n  "mine.Mine" = { Icon = "/my/own.png"; };\n}\n' > "$AT"
build/fakewm gnome-calculator Gnome-calculator Calc 9000 & sleep 0.3                      # known app, no command, no icon
build/fakewm keep Keep Keep 9000 cmd=keep-me & sleep 0.3                                 # already has a command
build/fakewm htop Htop Htop 9000 icon & sleep 0.3                                         # app with its own icon
build/fakewm stray Stray Stray 9000 pid & SPID=$!; sleep 0.3                             # unknown app, native PID
mkdir -p "$T/proc/$SPID"; printf 'Name:\tstray\nUid:\t%s\t0\t0\t0\nNSpid:\t%s\n' "$(id -u)" "$SPID" > "$T/proc/$SPID/status"
printf 'stray-bin\0--flag\0' > "$T/proc/$SPID/cmdline"; echo '0::/app.slice/app-stray-1.scope' > "$T/proc/$SPID/cgroup"
build/fakewm ghost Ghost Ghost 9000 & sleep 0.3                                           # unknown, nothing to go on
mkdir -p "$T/proc/9100"; printf 'Name:\tfake\nUid:\t%s\t0\t0\t0\nNSpid:\t9100\t2\n' "$(id -u)" > "$T/proc/9100/status"
echo '0::/app.slice/app-flatpak-org.example.Sandboxed-77.scope' > "$T/proc/9100/cgroup"
build/fakewm boxed Boxed Boxed 9000 pid=2 & sleep 0.3                                     # Flatpak: sandbox PID 2
build/wmdock adopt --once > "$T/adopt.out" 2>&1 || fail "adopt --once failed: $(cat "$T/adopt.out")"
[ "$(build/xprobe command Gnome-calculator)" = "gnome-calculator" ]   || fail "adopt: known app command: $(build/xprobe command Gnome-calculator)"
[ "$(build/xprobe command Keep)" = "keep-me" ]                        || fail "adopt: replaced a window's own WM_COMMAND"
[ "$(build/xprobe command Stray)" = 'stray-bin|--flag' ]           || fail "adopt: native window should get its /proc cmdline: $(build/xprobe command Stray)"
[ -z "$(build/xprobe command Ghost)" ]                                || fail "adopt: guessed a command for an unidentifiable window"
grep -q '"gnome-calculator.Gnome-calculator" = { Icon = ".*org.gnome.Calculator.png"; };' "$AT" || fail "adopt: no icon entry for the iconless known app"
grep -q 'htop.Htop' "$AT"                                             && fail "adopt: added an icon for a window that has its own"
grep -q '"mine.Mine" = { Icon = "/my/own.png"; };' "$AT"              || fail "adopt: lost an existing entry"
ls "$AT".bak-* >/dev/null 2>&1                                        || fail "adopt: no backup before the first change"
[ "$(build/xprobe command Boxed)" = "flatpak|run|org.example.Sandboxed" ] || fail "adopt: sandbox PID not resolved to its Flatpak: $(build/xprobe command Boxed)"
cp "$AT" "$T/adopt-before"; build/wmdock adopt --once >/dev/null 2>&1; cmp -s "$AT" "$T/adopt-before" || fail "adopt: second run changed the attributes"
build/wmdock adopt --dry-run --once | grep -q . && fail "adopt --dry-run: windows already handled must report nothing"
mkdir -p "$T/proc/9200"                                                    # an entry for the same name, other case
build/fakewm boxed2 Boxed2 Boxed2 3000 pid=7 & sleep 0.3
printf 'Name:\tfake\nUid:\t%s\t0\t0\t0\nNSpid:\t9200\t7\n' "$(id -u)" > "$T/proc/9200/status"
echo '0::/app.slice/app-flatpak-org.gnome.Calculator-5.scope' > "$T/proc/9200/cgroup"
printf '{\n  "BOXED2.boxed2" = { Icon = "/mine.png"; };\n}\n' > "$T/adopt-case"
WMDOCK_ATTRS_FILE="$T/adopt-case" build/wmdock adopt --once >/dev/null 2>&1
[ "$(grep -ci 'boxed2\.boxed2' "$T/adopt-case")" -eq 1 ]             || fail "adopt: added a case-only duplicate entry: $(cat "$T/adopt-case")"
build/wmdock adopt > "$T/adopt-live" 2>&1 & APID=$!; PIDS="$PIDS $APID"; sleep 0.5      # live: a window opened later
build/fakewm gnome-calculator Gnome-calculator Late 1500 & sleep 0.8
grep -q '^command.*gnome-calculator' "$T/adopt-live"                 || fail "adopt (live): new window not handled: $(cat "$T/adopt-live")"
kill "$APID" 2>/dev/null; wait "$APID" 2>/dev/null; unset WMDOCK_ATTRS_FILE WMDOCK_PROC
# wmtheme show: reports what the theme layer resolved
WT=$(WMAKER_USER_ROOT="$T/wtgs" WMTHEME_GLOBAL=/nonexistent build/wmtheme show); echo "$WT" | grep -q "built-in defaults" || fail "wmtheme show without a theme file"
mkdir -p "$T/wtgs/Defaults"; printf '{ MenuTextBack = (dgradient, "#112233", "#445566"); MenuTitleColor = "#abcdef"; }\n' > "$T/wtgs/Defaults/WindowMaker"
WT=$(WMAKER_USER_ROOT="$T/wtgs" WMTHEME_GLOBAL=/nonexistent build/wmtheme show)
echo "$WT" | grep -q "MenuTextBack *dgradient #112233 #445566" && echo "$WT" | grep -q "MenuTitleColor *#abcdef" || fail "wmtheme show: $WT"
[ "$(WMAKER_USER_ROOT="$T/wtgs" build/wmtheme path)" = "$T/wtgs/Defaults/WindowMaker" ] || fail "wmtheme path"

echo "all X tests passed"
