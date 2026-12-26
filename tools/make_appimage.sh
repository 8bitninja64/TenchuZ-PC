#!/bin/sh
# Packs the Linux release folder (tools/package_linux.sh's dist/TenchuZ) as an AppImage: the same
# files as the tarball, plus AppRun, a .desktop file and the icon. RecompLauncher unpacks it and
# starts AppRun from a plain folder; players can also run the file itself (then TenchuZ.ini, mods
# and the built game code go to ~/.local/share/TenchuZRecomp, as the image is read-only).
# The in-game updater replaces the AppImage file itself with the release's new one.
#   tools/make_appimage.sh <release folder> <out.AppImage> <appimagetool AppImage> <runtime-x86_64>
# CI pins appimagetool 1.9.1 and the type2-runtime 20251108 (.github/workflows/build.yml).
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
src=$1 out=$2 tool=$3 runtime=$4
[ -x "$src/TenchuZ" ] || { echo "no release folder at $src (run tools/package_linux.sh first)" >&2; exit 1; }
tmp=$(mktemp -d)
appdir="$tmp/TenchuZ.AppDir"
cp -a "$src" "$appdir"
# Recomp Hub ships in the tar.xz beside the game; inside a sealed AppImage nothing could start it.
rm -f "$appdir/recomp-hub" "$appdir/LICENSE-recomp-hub.txt" "$appdir/THIRD_PARTY_NOTICES-recomp-hub.txt"
cat > "$appdir/AppRun" <<'EOF'
#!/bin/sh
# Starts the game from wherever this folder is: a mounted AppImage, or a folder it was unpacked to.
here=$(dirname "$(readlink -f "$0")")
exec "$here/TenchuZ" "$@"
EOF
chmod +x "$appdir/AppRun"
cp "$root/assets/TenchuZ.png" "$appdir/TenchuZ.png"
cat > "$appdir/TenchuZ.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Tenchu Z Recomp
Comment=Tenchu Z (Xbox 360), recompiled for PC. Needs your own disc.
Exec=TenchuZ
Icon=TenchuZ
Categories=Game;
Terminal=false
EOF
rm -f "$out"
ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$tool" --no-appstream --runtime-file "$runtime" "$appdir" "$out"
rm -rf "$tmp"
echo "made $out ($(du -h "$out" | cut -f1))"
