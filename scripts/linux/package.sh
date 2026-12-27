#!/bin/bash
# The Linux packages, from a finished build:
#   scripts/linux/package.sh <version> <build folder> [out folder]
#     HunterRedeemer-Recomp-<version>-x86_64.AppImage (+ .zsync): no "Linux" in it, for the AppImage catalog
#     (appimage.github.io), which also wants the names in the .desktop file and the README to agree with it
#     HunterRedeemer-Recomp-v<version>-Linux-x64.tar.gz: the same folder, for Recomp Launcher or unpacking
# Build on the oldest system it should run on (Ubuntu 22.04, glibc 2.35: also SteamOS 3), with SDL3's own source
# (XBE_SYSTEM_SDL3 off). Needs appimagetool and its runtime (APPIMAGETOOL, APPIMAGE_RUNTIME), zsyncmake and python3.
set -e
VER=$1 B=$2 OUT=${3:-$PWD}
[ -n "$VER" ] && [ -x "$B/HunterRedeemer" ] || { sed -n 2,8p "$0"; exit 1; }
SRC=$(cd "$(dirname "$0")/../.." && pwd)
TOOL=${APPIMAGETOOL:-appimagetool}
NAME=HunterRedeemer-Recomp-$VER-x86_64.AppImage
TGZ=HunterRedeemer-Recomp-v$VER-Linux-x64.tar.gz
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
A=$T/HunterRedeemer.AppDir
ID=hunter-redeemer-recomp
APP=io.github.dalves408.hunter_redeemer_recomp
ICONS=$A/usr/share/icons/hicolor/192x192/apps
mkdir -p "$A/usr/share/applications" "$A/usr/share/metainfo" "$ICONS" "$A/usr/bin" "$A/usr/share/doc/$ID" "$OUT"

strip -o "$A/usr/bin/HunterRedeemer" "$B/HunterRedeemer"
cp "$SRC/installer/shader_keys.bin" "$SRC/installer/pipelines.bin" "$A/usr/bin/"
tr -d '\r' < "$SRC/scripts/linux/AppRun" > "$A/AppRun"
tr -d '\r' < "$SRC/sdk/THIRD_PARTY.txt" > "$A/usr/share/doc/$ID/THIRD_PARTY.txt"
cp "$SRC/android/res/mipmap-xxxhdpi/ic_launcher.png" "$A/$ID.png"
cat > "$A/$ID.desktop" <<DESK
[Desktop Entry]
Type=Application
Name=Hunter Redeemer Recomp
Comment=The Xbox game Hunter: The Reckoning - Redeemer, recompiled to run natively. Bring your own disc
Exec=AppRun
Icon=$ID
StartupWMClass=$ID
Terminal=false
Categories=Game;ActionGame;
DESK
cp "$A/$ID.desktop" "$A/usr/share/applications/"
cp "$A/$ID.png" "$ICONS/"
cat > "$A/usr/share/metainfo/$APP.appdata.xml" <<META
<?xml version="1.0" encoding="UTF-8"?>
<component type="desktop-application">
  <id>$APP</id>
  <metadata_license>CC0-1.0</metadata_license>
  <name>Hunter Redeemer Recomp</name>
  <summary>Unofficial native port of an Xbox action game</summary>
  <description>
    <p>Hunter: The Reckoning - Redeemer (Xbox, 2003), statically recompiled to run natively, with widescreen, higher resolutions, controller support, online play and an optional hi-res texture pack.</p>
    <p>No game content is included: Setup copies the files from your own USA disc image.</p>
  </description>
  <launchable type="desktop-id">$ID.desktop</launchable>
  <developer id="io.github.dalves408"><name>dalves408</name></developer>
  <url type="homepage">https://github.com/dalves408/hunter-redeemer-recomp</url>
  <url type="bugtracker">https://github.com/dalves408/hunter-redeemer-recomp/issues</url>
  <content_rating type="oars-1.1">
    <content_attribute id="violence-fantasy">intense</content_attribute>
    <content_attribute id="violence-bloodshed">intense</content_attribute>
  </content_rating>
  <releases>
    <release version="$VER" date="$(date -u +%F)"/>
  </releases>
</component>
META
if command -v appstreamcli > /dev/null; then appstreamcli validate-tree --no-net "$A"; fi
python3 -I "$SRC/scripts/recomplauncher_manifest.py" --json-only --linux > "$A/recomplauncher.json"
find "$A" -type f -exec chmod 644 {} +
find "$A" -type d -exec chmod 755 {} +
chmod 755 "$A/AppRun" "$A/usr/bin/HunterRedeemer"

new=$(readelf --version-info -W "$A/usr/bin/HunterRedeemer" | grep -o 'GLIBC_2\.[0-9]*' | sort -t. -k2 -n -u | tail -1)
[ "${new#GLIBC_2.}" -le 35 ] || { echo "it needs $new: build on Ubuntu 22.04"; exit 1; }
readelf -d "$A/usr/bin/HunterRedeemer" | grep NEEDED

rm -f "$OUT/$NAME"* "$OUT/$TGZ"*
(cd "$OUT" && ARCH=x86_64 "$TOOL" --appimage-extract-and-run --no-appstream \
    ${APPIMAGE_RUNTIME:+--runtime-file "$APPIMAGE_RUNTIME"} \
    -u "gh-releases-zsync|dalves408|hunter-redeemer-recomp|latest|HunterRedeemer-Recomp-*-x86_64.AppImage.zsync" \
    "$A" "$OUT/$NAME")
[ -f "$OUT/$NAME.zsync" ] || { echo "$NAME.zsync was not made"; exit 1; }
tar -C "$A" --owner=0 --group=0 --numeric-owner -czf "$OUT/$TGZ" $(ls -A "$A")
cd "$OUT"
for f in "$NAME" "$TGZ"; do sha256sum "$f" > "$f.sha256"; done
ls -la "$NAME"* "$TGZ"*
