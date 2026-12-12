#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build-win}"
OUT_DIR="${OUT_DIR:-$ROOT_DIR/dist}"
STAGE_DIR="$ROOT_DIR/dist/PhoneMic-windows-x86_64"
APP_DIR="$STAGE_DIR/PhoneMic"
MINGW_PREFIX="${MINGW_PREFIX:-/ucrt64}"
MINGW_WIN_PREFIX="$(cygpath -m "$MINGW_PREFIX")"
OUT_ZIP="$OUT_DIR/PhoneMic-windows-x86_64.zip"

if [[ ! -f "$BUILD_DIR/phonemic.exe" ]]; then
  meson setup "$BUILD_DIR" "$ROOT_DIR" --buildtype=release
  ninja -C "$BUILD_DIR"
fi

rm -rf "$STAGE_DIR" "$OUT_ZIP"
mkdir -p \
  "$APP_DIR" \
  "$APP_DIR/share/glib-2.0/schemas" \
  "$APP_DIR/share/icons" \
  "$APP_DIR/lib/gdk-pixbuf-2.0/2.10.0/loaders" \
  "$OUT_DIR"

cp -f "$BUILD_DIR/phonemic.exe" "$APP_DIR/phonemic.exe"

for helper in gspawn-win64-helper.exe gspawn-win64-helper-console.exe; do
  if [[ -f "$MINGW_PREFIX/bin/$helper" ]]; then
    cp -f "$MINGW_PREFIX/bin/$helper" "$APP_DIR/$helper"
  fi
done

copy_mingw_deps() {
  local target="$1"
  ntldd -R "$target" 2>/dev/null \
    | awk '/=>/ {print $3}' \
    | tr '\\' '/' \
    | grep -iE "^(${MINGW_WIN_PREFIX}|${MINGW_PREFIX})/bin/.*\.dll$" \
    | sort -u \
    | while read -r dll; do
        if [[ -f "$dll" ]]; then
          cp -u "$dll" "$APP_DIR/"
        fi
      done || true
}

copy_mingw_deps "$APP_DIR/phonemic.exe"

# Copy GLib compiled schemas (required by GTK4)
if [[ -f "$MINGW_PREFIX/share/glib-2.0/schemas/gschemas.compiled" ]]; then
  cp -f "$MINGW_PREFIX/share/glib-2.0/schemas/gschemas.compiled" \
        "$APP_DIR/share/glib-2.0/schemas/gschemas.compiled"
fi

# Copy GDK-Pixbuf loaders + their DLL dependencies
PIXBUF_LOADERS_SRC="$MINGW_PREFIX/lib/gdk-pixbuf-2.0/2.10.0/loaders"
if [[ -d "$PIXBUF_LOADERS_SRC" ]]; then
  for loader in "$PIXBUF_LOADERS_SRC"/*.dll; do
    [[ -f "$loader" ]] || continue
    cp -f "$loader" "$APP_DIR/lib/gdk-pixbuf-2.0/2.10.0/loaders/"
    copy_mingw_deps "$loader"
  done
  if [[ -f "$MINGW_PREFIX/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache" ]]; then
    sed "s|${MINGW_PREFIX}/||g" \
      "$MINGW_PREFIX/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache" \
      > "$APP_DIR/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache"
  fi
fi

# Copy Adwaita & hicolor icons used by GTK4 controls
for theme in Adwaita hicolor; do
  if [[ -d "$MINGW_PREFIX/share/icons/$theme" ]]; then
    cp -r "$MINGW_PREFIX/share/icons/$theme" "$APP_DIR/share/icons/"
  fi
done
mkdir -p "$APP_DIR/share/icons/hicolor/scalable/apps"
cp -f "$ROOT_DIR/data/phonemic.svg" \
      "$APP_DIR/share/icons/hicolor/scalable/apps/phonemic.svg"

cat > "$APP_DIR/README-Windows.txt" <<'EOF'
PhoneMic for Windows
====================

1. Virtual Microphone Setup (Required for Discord, OBS, Zoom, etc.):
   Install VB-CABLE (free virtual audio cable) from:
   https://vb-audio.com/Cable/
   Then restart/refresh PhoneMic. PhoneMic automatically routes phone audio
   into "CABLE Input", making "CABLE Output" available as your PC microphone.

2. Firewall:
   Allow PhoneMic through Windows Defender Firewall on Private networks so
   your phone can connect over Wi-Fi (ports 8443/tcp, 8080/tcp, 5555/tcp+udp).

3. Connect:
   - Browser (Wi-Fi): Scan the QR code or open https://<PC_IP>:8443
   - Browser (USB): Enable USB Debugging, click "USB Tunnel (ADB)", open http://localhost:8080
   - Android App: Connect to <PC_IP>:5555 (Wi-Fi) or 127.0.0.1:5555 (USB)
EOF

(
  cd "$STAGE_DIR"
  zip -r -9 "$OUT_ZIP" "PhoneMic" >/dev/null
)

echo "Generated: $OUT_ZIP"
