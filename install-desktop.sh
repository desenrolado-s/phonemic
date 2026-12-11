#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN="$DIR/build/phonemic"
ICON_SRC="$DIR/data/phonemic.svg"

if [[ ! -x "$BIN" ]]; then
  ninja -C "$DIR/build"
fi

BIN_DIR="$HOME/.local/bin"
APP_DIR="$HOME/.local/share/applications"
ICON_DIR="$HOME/.local/share/icons/hicolor/scalable/apps"

mkdir -p "$BIN_DIR" "$APP_DIR" "$ICON_DIR"

cp -f "$BIN" "$BIN_DIR/phonemic"
chmod 755 "$BIN_DIR/phonemic"

cp -f "$ICON_SRC" "$ICON_DIR/phonemic.svg"

cat > "$APP_DIR/phonemic.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=PhoneMic
GenericName=Phone Microphone Transmitter
Comment=Use your phone as a PipeWire microphone over Wi-Fi or USB
Exec=$BIN_DIR/phonemic
Icon=phonemic
Terminal=false
Categories=AudioVideo;Audio;Network;
StartupWMClass=org.phonemic.app
Keywords=microphone;mic;phone;audio;pipewire;
EOF

chmod 644 "$APP_DIR/phonemic.desktop"

command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -f -t "$HOME/.local/share/icons/hicolor" >/dev/null 2>&1 || true
command -v update-desktop-database >/dev/null && update-desktop-database "$APP_DIR" >/dev/null 2>&1 || true

echo "Binary installed to: $BIN_DIR/phonemic"
echo "Icon installed to: $ICON_DIR/phonemic.svg"
echo "Desktop entry created at: $APP_DIR/phonemic.desktop"
