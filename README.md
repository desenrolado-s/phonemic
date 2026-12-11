# PhoneMic

Transmissor de microfone do celular para PC Linux (PipeWire) escrito em **C + GTK4 + Blueprint + CSS**, com suporte simultâneo a:
1. **Web App (HTTPS/WSS + HTTP/WS USB)** embutido no próprio binário.
2. **App Android Nativo (`android/phonemic-debug.apk`)** com Foreground Service (continua transmitindo com a tela desligada) via **UDP** ou **TCP**.

## Estrutura

- `src/`: Motor de áudio PipeWire (`Audio/Source`), servidor HTTPS/WSS + HTTP/WS + UDP/TCP nativo em C (`OpenSSL`), QR Code (`libqrencode`) e janela GTK4.
- `data/ui/window.blp` e `data/style.css`: Interface GTK4 declarada em Blueprint + CSS.
- `data/web/`: Cliente Web (`AudioWorklet` + `WebSocket`) embutido via `GResource`.
- `android/`: App Android nativo + script offline `android/build.sh`.

## Compilar e rodar no PC

```bash
meson setup build
ninja -C build
./build/phonemic
```

Ao iniciar o servidor no app, o dispositivo virtual **`PhoneMic (Virtual Microphone)`** aparece automaticamente no PipeWire / PulseAudio (Discord, OBS, navegador, Meet, etc.).

## Conectar pelo celular

- **Sem instalar nada (Navegador / Wi-Fi):** Escaneie o QR Code na janela do PhoneMic ou abra `https://<IP_DO_PC>:8443` e aceite o certificado local autoassinado.
- **Sem instalar nada (Navegador / USB):** Conecte o cabo USB com Depuração USB ativa, clique em **Túnel USB (ADB)** no app e abra `http://localhost:8080` no Chrome do celular.
- **App Android Nativo (recomendado para tela desligada):**
  ```bash
  cd android && ./build.sh
  adb install -r phonemic-debug.apk
  ```
  Use `<IP_DO_PC>:5555` (UDP no Wi-Fi) ou `127.0.0.1:5555` (TCP após clicar em **Túnel USB (ADB)**).
