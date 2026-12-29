#!/usr/bin/env bash
# The part of try-linux.sh that runs in the container.
set -euo pipefail
distro=$1
quiet() { "$@" >/tmp/install.log 2>&1 || { tail -30 /tmp/install.log; return 1; }; }
export DEBIAN_FRONTEND=noninteractive
case $(uname -m) in x86_64) arch=x64 ;; *) arch=arm64 ;; esac
package=$(ls /dist/Sakuya-*-linux-$arch.tar.gz); package=${package%.tar.gz}
case $distro in
  debian | ubuntu) quiet apt-get update && quiet apt-get install -y --no-install-recommends xvfb xdotool imagemagick dbus curl openbox "$package.deb" ;;
  archive)
    quiet apt-get update && quiet apt-get install -y --no-install-recommends xvfb xdotool imagemagick dbus curl openbox libwebkit2gtk-4.1-0 libgtk-3-0t64
    tar -C /tmp -xzf "$package.tar.gz"
    "/tmp/$(basename "$package")/install.sh"
    export PATH=$HOME/.local/bin:$PATH ;;
  fedora) quiet dnf install -y xorg-x11-server-Xvfb xdotool ImageMagick dbus-x11 curl openbox "$package.rpm" ;;
  opensuse) quiet zypper --non-interactive --no-gpg-checks install --no-recommends xorg-x11-server-Xvfb xdotool ImageMagick dbus-1 curl openbox gawk "$package.rpm" ;;
  arch) quiet pacman -Sy --noconfirm && quiet pacman -S --noconfirm xorg-server-xvfb xdotool imagemagick dbus curl openbox && quiet pacman -U --noconfirm "$package.pkg.tar.zst" ;;
esac

# A container has no way to nest WebKit's sandbox, and no graphics card.
export DISPLAY=:9 WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1 LIBGL_ALWAYS_SOFTWARE=1
Xvfb :9 -screen 0 1500x1000x24 >/dev/null 2>&1 &
sleep 1
openbox >/dev/null 2>&1 &
sakuya >/tmp/app.log 2>&1 & app=$!
for _ in $(seq 60); do curl --silent --fail http://127.0.0.1:3777/api/health >/dev/null && break; sleep 0.5; done
curl --silent --fail -X PATCH -H 'content-type: application/json' -d '{"ui_style_chosen":"1"}' http://127.0.0.1:3777/api/settings >/dev/null
for _ in $(seq 40); do xdotool search --onlyvisible --name '^Sakuya$' >/dev/null 2>&1 && break; sleep 0.5; done
xdotool search --onlyvisible --name '^Sakuya$' >/dev/null || { echo "No window"; cat "$HOME/.sakuya/desktop.log" /tmp/app.log; exit 1; }
sleep 12
import -window root "/out/window-$distro.png"
# The page draws the window's buttons, in its top right corner: the picture has light pixels there.
eval "$(xdotool getwindowgeometry --shell "$(xdotool search --onlyvisible --name '^Sakuya$' | tail -n 1)")"
light=$(convert "/out/window-$distro.png" -crop "145x34+$((X + WIDTH - 150))+$((Y + 14))" +repage -colorspace Gray -threshold 45% -format '%[fx:mean*w*h]' info: 2>/dev/null)
echo "window buttons: $light light pixels"
[ "${light%.*}" -gt 20 ] || { echo "The page did not draw its title bar"; exit 1; }
kill "$app"; wait "$app" 2>/dev/null || true
[ "$distro" != archive ] || { "$HOME/.local/share/sakuya/install.sh" --uninstall; [ ! -e "$HOME/.local/bin/sakuya" ] && [ -f "$HOME/.sakuya/tbge.db" ]; }
echo "ok   $distro"
