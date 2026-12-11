# PhoneMic

A phone-to-PC microphone transmitter for Linux (**PipeWire**) written in **C + GTK4 + Blueprint + CSS**, with system tray support (`StatusNotifierItem`) and two mobile client options:

1. **Embedded Web App (HTTPS/WSS + USB HTTP/WS)** served directly by the desktop binary (no mobile install required).
2. **Native Android App (`android/`)** with a `ForegroundService` (keeps streaming with the screen off) over **UDP** or **TCP**.

## Architecture

- `src/`: PipeWire virtual microphone (`Audio/Source`), OpenSSL HTTPS/WSS + HTTP/WS + native UDP/TCP server, QR code generator (`libqrencode`), StatusNotifierItem tray (`libdbusmenu-glib`), and GTK4 window controller.
- `data/ui/window.blp` & `data/style.css`: GTK4 interface built with Blueprint + custom CSS.
- `data/web/`: Embedded `AudioWorklet` + `WebSocket` browser client compiled into `GResource`.
- `android/`: Zero-dependency Java Android app + offline SDK build script (`android/build.sh`).
- `packaging/linux/build-appimage.sh`: Builds `PhoneMic-linux-x86_64.AppImage` and `.AppImage.zsync`.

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

## Connect From Your Phone

- **Browser (Wi-Fi):** Scan the QR code shown in PhoneMic or open `https://<PC_IP>:8443` and accept the local self-signed certificate.
- **Browser (USB):** Plug in via USB with USB Debugging enabled, click **USB Tunnel (ADB)** in PhoneMic, and open `http://localhost:8080`.
- **Native Android App (screen-off background streaming):**
  ```bash
  cd android && ./build.sh
  adb install -r phonemic-debug.apk
  ```
  Connect to `<PC_IP>:5555` (Wi-Fi UDP) or tap **Use USB Cable (127.0.0.1)** after enabling the ADB tunnel.
