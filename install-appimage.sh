#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN="$DIR/build/phonemic"
ICON_SRC="$DIR/data/phonemic.svg"

if [[ ! -x "$BIN" ]]; then
  echo "Compilando phonemic..."
  ninja -C "$DIR/build"
fi

APP_DIR="$HOME/.local/share/appimages/phonemic"
META_DIR="$APP_DIR/com.hezkore.appimage"
APPLICATIONS_DIR="$HOME/.local/share/applications"
ICON_DIR="$HOME/.local/share/icons/hicolor/scalable/apps"
ICON_NAME="com.hezkore.appimage.phonemic"
DESKTOP_FILE="$META_DIR/phonemic.desktop"
DESKTOP_SYMLINK="$APPLICATIONS_DIR/com.hezkore.appimage.phonemic.desktop"

mkdir -p "$APP_DIR" "$META_DIR" "$APPLICATIONS_DIR" "$ICON_DIR"

cp -f "$BIN" "$APP_DIR/phonemic"
chmod 755 "$APP_DIR/phonemic"

cat > "$APP_DIR/AppRun" <<'EOF'
#!/usr/bin/env bash
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "$HERE/phonemic" "$@"
EOF
chmod 755 "$APP_DIR/AppRun"

cp -f "$ICON_SRC" "$ICON_DIR/$ICON_NAME.svg"

cat > "$DESKTOP_FILE" <<EOF
[Desktop Entry]
Type=Application
Name=PhoneMic
GenericName=Phone Microphone Transmitter
GenericName[pt_BR]=Transmissor de Microfone do Celular
Comment=Use your phone as a PipeWire microphone over Wi-Fi or USB
Comment[pt_BR]=Use o celular como microfone no PipeWire via Wi-Fi ou USB
Exec=$APP_DIR/AppRun
Icon=$ICON_NAME
Terminal=false
Categories=AudioVideo;Audio;Network;
StartupWMClass=org.phonemic.app
X-AppImage-Name=PhoneMic
X-AppImage-Version=0.1.0
X-AppImage-Arch=x86_64
Actions=Uninstall;

[Desktop Action Uninstall]
Name=Uninstall
Name[pt_BR]=Desinstalar
Exec=$HOME/.local/bin/appimage-installer --uninstall $DESKTOP_FILE
EOF

ln -sf "$DESKTOP_FILE" "$DESKTOP_SYMLINK"

SIZE_BYTES=$(stat -c '%s' "$APP_DIR/phonemic")
MTIME=$(stat -c '%Y' "$APP_DIR/phonemic")
NOW_ISO=$(date -Iseconds)
NOW_MOD=$(date -u '+%Y-%m-%d %H:%M:%S')
SIZE_KB=$(awk "BEGIN {printf \"%.1f KB\", $SIZE_BYTES / 1024}")

cat > "$META_DIR/manifest.json" <<EOF
{
    "appComment": "Use o celular como microfone no PipeWire via Wi-Fi ou USB",
    "appDirectory": "$APP_DIR",
    "appGenericName": "Transmissor de Microfone",
    "appImageType": 2,
    "appName": "PhoneMic",
    "architecture": "x86_64",
    "commentIsCustom": false,
    "desktopSymlink": "$DESKTOP_SYMLINK",
    "iconCheckedVersion": "",
    "installMethod": "extracted",
    "installedAt": "$NOW_ISO",
    "installedFileStamp": "$SIZE_BYTES:$MTIME",
    "installedIconName": "$ICON_NAME",
    "installerVersion": "0.2.9",
    "lastCheckedAt": "",
    "nameIsCustom": false,
    "originalSourceFile": "$BIN",
    "portableConfig": false,
    "portableHome": false,
    "releaseVersion": "0.1.0",
    "sanitizedName": "phonemic",
    "sourceFileHash": "00000000",
    "sourceFileModified": "$NOW_MOD",
    "sourceFileName": "phonemic",
    "sourceFileSize": "$SIZE_KB",
    "updateAvailable": false,
    "updateInfo": "",
    "zsyncSha1": ""
}
EOF

command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -f -t "$HOME/.local/share/icons/hicolor" >/dev/null 2>&1 || true
command -v update-desktop-database >/dev/null && update-desktop-database "$APPLICATIONS_DIR" >/dev/null 2>&1 || true

echo "PhoneMic instalado em: $APP_DIR"
echo "Atalho criado em: $DESKTOP_SYMLINK"