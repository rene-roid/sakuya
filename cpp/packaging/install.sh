#!/bin/sh
# Installs Sakuya for this user, with an entry in the applications menu and a `sakuya` command:
#
#   ./install.sh               install, or update the copy there is
#   ./install.sh --uninstall   remove the app; the library in ~/.sakuya stays
#
# Without installing, ./sakuya-desktop starts it from this folder too.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
data=${XDG_DATA_HOME:-$HOME/.local/share}
app=$data/sakuya
entry=$data/applications/sakuya.desktop
icon=$data/icons/hicolor/512x512/apps/sakuya.png
command=$HOME/.local/bin/sakuya

if [ "${1:-}" = --uninstall ]; then
  rm -rf "$app"
  rm -f "$entry" "$icon" "$command" "${XDG_CONFIG_HOME:-$HOME/.config}/autostart/sakuya.desktop"
  echo "Sakuya is removed. Your library is still in ~/.sakuya"
  exit 0
fi
[ "$here" != "$app" ] || { echo "This is the installed copy. Run install.sh from a new download to update it." >&2; exit 1; }

mkdir -p "$app.new" "$(dirname "$entry")" "$(dirname "$icon")" "$(dirname "$command")"
cp -R "$here/." "$app.new/"
rm -rf "$app"
mv "$app.new" "$app"
cp "$app/icon.png" "$icon"
sed "s|^Exec=sakuya|Exec=\"$app/sakuya-desktop\"|" "$app/sakuya.desktop" > "$entry"
ln -sf "$app/sakuya-desktop" "$command"
update-desktop-database "$(dirname "$entry")" 2>/dev/null || true

echo "Sakuya is installed. Start it from the applications menu, or with $command"
libraries=$(PATH=$PATH:/sbin:/usr/sbin ldconfig -p 2>/dev/null || true)
case $libraries in
  '' | *libwebkit2gtk-4.[01].so*) ;;
  *)
    echo
    echo "Its window needs WebKitGTK, which this system lacks; without it Sakuya opens in the browser:"
    echo "  Debian, Ubuntu   sudo apt install libwebkit2gtk-4.1-0"
    echo "  Fedora           sudo dnf install webkit2gtk4.1"
    echo "  Arch             sudo pacman -S webkit2gtk-4.1"
    echo "  openSUSE         sudo zypper install libwebkit2gtk-4_1-0"
    ;;
esac
