#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"

if [[ ! -d "$SDK/build-tools" ]]; then
  echo "Erro: Android SDK build-tools não encontrado em $SDK" >&2
  exit 1
fi

if [[ -x "$SDK/build-tools/35.0.0/aapt2" ]]; then
  BUILD_TOOLS="$SDK/build-tools/35.0.0"
else
  LATEST_BT=$(ls -1 "$SDK/build-tools" | sort -V | tail -n 1)
  BUILD_TOOLS="$SDK/build-tools/$LATEST_BT"
fi

if [[ -f "$SDK/platforms/android-36/android.jar" ]]; then
  PLATFORM_JAR="$SDK/platforms/android-36/android.jar"
elif [[ -f "$SDK/platforms/android-35/android.jar" ]]; then
  PLATFORM_JAR="$SDK/platforms/android-35/android.jar"
else
  LATEST_PLAT=$(ls -1 "$SDK/platforms" | grep -E '^android-[0-9]+' | sort -V | tail -n 1)
  PLATFORM_JAR="$SDK/platforms/$LATEST_PLAT/android.jar"
fi

if [[ ! -x "$BUILD_TOOLS/aapt2" ]]; then
  echo "Erro: aapt2 não encontrado em $BUILD_TOOLS" >&2
  exit 1
fi
if [[ ! -f "$PLATFORM_JAR" ]]; then
  echo "Erro: android.jar não encontrado em $PLATFORM_JAR" >&2
  exit 1
fi

OUT="$DIR/build"
rm -rf "$OUT"
mkdir -p "$OUT/compiled" "$OUT/gen" "$OUT/classes" "$OUT/dex"

echo "[1/6] Compilando recursos com aapt2 ($BUILD_TOOLS)..."
"$BUILD_TOOLS/aapt2" compile --dir "$DIR/res" -o "$OUT/res.zip"

echo "[2/6] Linkando AndroidManifest + recursos ($PLATFORM_JAR)..."
"$BUILD_TOOLS/aapt2" link \
  -I "$PLATFORM_JAR" \
  --manifest "$DIR/AndroidManifest.xml" \
  --java "$OUT/gen" \
  -o "$OUT/unsigned.apk" \
  "$OUT/res.zip"

echo "[3/6] Compilando Java..."
javac \
  --release 11 \
  -classpath "$PLATFORM_JAR" \
  -d "$OUT/classes" \
  "$OUT/gen/com/phonemic/app/R.java" \
  "$DIR"/src/com/phonemic/app/*.java

echo "[4/6] Gerando classes.dex com d8..."
"$BUILD_TOOLS/d8" \
  --lib "$PLATFORM_JAR" \
  --min-api 26 \
  --output "$OUT/dex" \
  $(find "$OUT/classes" -name '*.class')

echo "[5/6] Empacotando e alinhando APK..."
(cd "$OUT/dex" && zip -q -j "$OUT/unsigned.apk" classes.dex)
"$BUILD_TOOLS/zipalign" -f 4 "$OUT/unsigned.apk" "$OUT/aligned.apk"

KEYSTORE="$OUT/debug.keystore"
if [[ ! -f "$KEYSTORE" ]]; then
  keytool -genkeypair -v -keystore "$KEYSTORE" \
    -storepass android -alias androiddebugkey -keypass android \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=PhoneMic Debug,O=PhoneMic,C=BR" >/dev/null 2>&1
fi

echo "[6/6] Assinando APK..."
"$BUILD_TOOLS/apksigner" sign \
  --ks "$KEYSTORE" \
  --ks-pass pass:android \
  --key-pass pass:android \
  --out "$DIR/phonemic-debug.apk" \
  "$OUT/aligned.apk"

echo "APK gerado com sucesso em: $DIR/phonemic-debug.apk"
