# PhoneMic

A phone-to-PC microphone transmitter for **Linux (PipeWire)** and **Windows (WASAPI + Virtual Cable)** written in **C + GTK4 + Blueprint + CSS**, with native system tray support (`StatusNotifierItem` on Linux, `Shell_NotifyIcon` on Windows) and two mobile client options:

1. **Embedded Web App (HTTPS/WSS + USB HTTP/WS)** served directly by the desktop binary (no mobile install required).
2. **Native Android App (`android/`)** with a `ForegroundService` (keeps streaming with the screen off) over **UDP** or **TCP**.

## Architecture

- `src/`: Cross-platform audio engine (PipeWire `Audio/Source` on Linux, WASAPI render on Windows), Winsock2/POSIX OpenSSL HTTPS/WSS + HTTP/WS + native UDP/TCP server, QR code generator (`libqrencode`), native tray icon (StatusNotifierItem on Linux, Notification Area on Windows), and GTK4 window controller.
- `data/ui/window.blp` & `data/style.css`: GTK4 interface built with Blueprint + custom CSS.
- `data/web/`: Embedded `AudioWorklet` + `WebSocket` browser client compiled into `GResource`.
- `android/`: Zero-dependency Java Android app + offline SDK build script (`android/build.sh`).
- `packaging/linux/build-appimage.sh`: Builds `PhoneMic-linux-x86_64.AppImage` and `.AppImage.zsync`.
- `packaging/windows/build-zip.sh`: Builds standalone portable `PhoneMic-windows-x86_64.zip` (MSYS2 UCRT64).

## Build & Run (Linux Desktop)

```bash
meson setup build
ninja -C build
meson test -C build -v
./build/phonemic
```

To install the `.desktop` entry and icon locally:

```bash
./install-desktop.sh
```

When the server starts, **`PhoneMic (Virtual Microphone)`** appears automatically in PipeWire / PulseAudio (Discord, OBS, browsers, etc.). Closing the window minimizes it to the system tray.

## Build & Run (Windows Desktop)

### Prerequisites

1. **Virtual Audio Cable (for virtual microphone input in Discord, OBS, browsers, etc.):**
   Install [VB-CABLE](https://vb-audio.com/Cable/) (or VoiceMeeter / Virtual Audio Cable). PhoneMic automatically detects `CABLE Input` and streams into it so `CABLE Output` acts as your Windows microphone.
2. **Build Toolchain (MSYS2 UCRT64):**
   ```bash
   pacman -S --needed \
     mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-meson \
     mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-pkgconf \
     mingw-w64-ucrt-x86_64-gtk4 mingw-w64-ucrt-x86_64-openssl \
     mingw-w64-ucrt-x86_64-qrencode mingw-w64-ucrt-x86_64-blueprint-compiler \
     mingw-w64-ucrt-x86_64-python mingw-w64-ucrt-x86_64-ntldd zip
   ```

### Build & Test (from MSYS2 UCRT64 shell)

```bash
meson setup build-win
ninja -C build-win
meson test -C build-win -v
./build-win/phonemic.exe
```

To create a standalone portable ZIP (all DLLs & GTK4 assets bundled):

```bash
./packaging/windows/build-zip.sh
```

> **Windows Firewall:** Allow `phonemic.exe` on Private networks so your phone can reach ports `8443` (HTTPS/WSS), `8080` (USB HTTP/WS), and `5555` (Android UDP/TCP).

## Connect From Your Phone

- **Browser (Wi-Fi):** Scan the QR code shown in PhoneMic or open `https://<PC_IP>:8443` and accept the local self-signed certificate.
- **Browser (USB):** Plug in via USB with USB Debugging enabled, click **USB Tunnel (ADB)** in PhoneMic, and open `http://localhost:8080`.
- **Native Android App (screen-off background streaming):**
  ```bash
  cd android && ./build.sh
  adb install -r phonemic-debug.apk
  ```
  Connect to `<PC_IP>:5555` (Wi-Fi UDP) or tap **Use USB Cable (127.0.0.1)** after enabling the ADB tunnel.
