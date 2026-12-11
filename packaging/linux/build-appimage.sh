#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build}"
OUT_DIR="${OUT_DIR:-$ROOT_DIR/dist}"
VERSION="${VERSION:-0.1.0}"
APP_NAME="PhoneMic"
ARCH="${ARCH:-x86_64}"
APPDIR="$ROOT_DIR/AppDir"
UPDATE_INFO="gh-releases-zsync|desenrolado-s|phonemic|latest|${APP_NAME}-linux-${ARCH}.AppImage.zsync"

if [[ ! -x "$BUILD_DIR/phonemic" ]]; then
  meson setup "$BUILD_DIR" "$ROOT_DIR" --buildtype=release
  ninja -C "$BUILD_DIR"
fi

if ! command -v appimagetool >/dev/null 2>&1; then
  echo "Error: appimagetool not found in PATH." >&2
  exit 1
fi

rm -rf "$APPDIR"
mkdir -p \
  "$APPDIR/usr/bin" \
  "$APPDIR/usr/lib" \
  "$APPDIR/usr/share/applications" \
  "$APPDIR/usr/share/icons/hicolor/scalable/apps" \
  "$OUT_DIR"

cp -f "$BUILD_DIR/phonemic" "$APPDIR/usr/bin/phonemic"
chmod 755 "$APPDIR/usr/bin/phonemic"

# Bundle non-core libs so the AppImage works across distros (e.g., OpenSSL 3 vs 4, qrencode, dbusmenu)
# Keep core host-bound libs (glibc, gtk4, pipewire, wayland, X11, GL) on the host.
bundle_lib() {
  local pattern="$1"
  local lib_path
  lib_path=$(ldd "$APPDIR/usr/bin/phonemic" | awk -v pat="$pattern" '$1 ~ pat && $3 != "" {print $3; exit}')
  if [[ -n "$lib_path" && -f "$lib_path" ]]; then
    cp -Lv "$lib_path" "$APPDIR/usr/lib/"
    local base
    base="$(basename "$lib_path")"
    local soname
    soname=$(ldd "$APPDIR/usr/bin/phonemic" | awk -v pat="$pattern" '$1 ~ pat {print $1; exit}')
    if [[ -n "$soname" && "$soname" != "$base" ]]; then
      ln -sf "$base" "$APPDIR/usr/lib/$soname"
    fi
  fi
}

bundle_lib '^libqrencode\.so'
bundle_lib '^libdbusmenu-glib\.so'
bundle_lib '^libssl\.so'
bundle_lib '^libcrypto\.so'

sed "s/^X-AppImage-Version=.*/X-AppImage-Version=${VERSION}/" \
  "$ROOT_DIR/data/phonemic.desktop" > "$APPDIR/phonemic.desktop"
cp -f "$APPDIR/phonemic.desktop" "$APPDIR/usr/share/applications/phonemic.desktop"
cp -f "$ROOT_DIR/data/phonemic.svg" "$APPDIR/phonemic.svg"
cp -f "$ROOT_DIR/data/phonemic.svg" "$APPDIR/usr/share/icons/hicolor/scalable/apps/phonemic.svg"
if command -v rsvg-convert >/dev/null 2>&1; then
  rsvg-convert -w 256 -h 256 "$ROOT_DIR/data/phonemic.svg" -o "$APPDIR/phonemic.png"
  ln -sf "phonemic.png" "$APPDIR/.DirIcon"
else
  ln -sf "phonemic.svg" "$APPDIR/.DirIcon"
fi

cat > "$APPDIR/AppRun" <<'EOF'
#!/usr/bin/env bash
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export XDG_DATA_DIRS="$HERE/usr/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
exec "$HERE/usr/bin/phonemic" "$@"
EOF
chmod 755 "$APPDIR/AppRun"

OUT_APPIMAGE="$OUT_DIR/${APP_NAME}-linux-${ARCH}.AppImage"
rm -f "$OUT_APPIMAGE" "${OUT_APPIMAGE}.zsync"

(
  cd "$OUT_DIR"
  ARCH="$ARCH" APPIMAGE_EXTRACT_AND_RUN=1 appimagetool \
    --comp zstd \
    -u "$UPDATE_INFO" \
    "$APPDIR" \
    "$OUT_APPIMAGE"
)

if [[ ! -f "${OUT_APPIMAGE}.zsync" ]] && command -v zsyncmake >/dev/null 2>&1; then
  (cd "$OUT_DIR" && zsyncmake -u "$(basename "$OUT_APPIMAGE")" "$(basename "$OUT_APPIMAGE")")
fi

chmod +x "$OUT_APPIMAGE"
echo "Generated: $OUT_APPIMAGE"
if [[ -f "${OUT_APPIMAGE}.zsync" ]]; then
  echo "Generated: ${OUT_APPIMAGE}.zsync"
fi
