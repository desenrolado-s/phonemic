#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"

if [[ ! -d "$SDK/build-tools" ]]; then
  echo "Error: Android SDK build-tools not found in $SDK" >&2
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
  echo "Error: aapt2 not found in $BUILD_TOOLS" >&2
  exit 1
fi
if [[ ! -f "$PLATFORM_JAR" ]]; then
  echo "Error: android.jar not found in $PLATFORM_JAR" >&2
  exit 1
fi

OUT="$DIR/build"
rm -rf "$OUT"
mkdir -p "$OUT/compiled" "$OUT/gen" "$OUT/classes" "$OUT/dex"

APK_OUT="${APK_OUT:-$DIR/phonemic.apk}"

echo "[1/6] Compiling resources with aapt2 ($BUILD_TOOLS)..."
"$BUILD_TOOLS/aapt2" compile --dir "$DIR/res" -o "$OUT/res.zip"

echo "[2/6] Linking AndroidManifest + resources ($PLATFORM_JAR)..."
LINK_ARGS=(
  -I "$PLATFORM_JAR"
  --manifest "$DIR/AndroidManifest.xml"
  --java "$OUT/gen"
  -o "$OUT/unsigned.apk"
)
if [[ -n "${ANDROID_VERSION_CODE:-}" ]]; then
  LINK_ARGS+=(--version-code "$ANDROID_VERSION_CODE")
fi
if [[ -n "${ANDROID_VERSION_NAME:-}" ]]; then
  LINK_ARGS+=(--version-name "$ANDROID_VERSION_NAME")
fi
"$BUILD_TOOLS/aapt2" link "${LINK_ARGS[@]}" "$OUT/res.zip"

echo "[3/6] Compiling Java sources..."
javac \
  --release 11 \
  -classpath "$PLATFORM_JAR" \
  -d "$OUT/classes" \
  "$OUT/gen/com/phonemic/app/R.java" \
  "$DIR"/src/com/phonemic/app/*.java

echo "[4/6] Generating classes.dex with d8..."
"$BUILD_TOOLS/d8" \
  --lib "$PLATFORM_JAR" \
  --min-api 26 \
  --output "$OUT/dex" \
  $(find "$OUT/classes" -name '*.class')

echo "[5/6] Packaging and aligning APK..."
(cd "$OUT/dex" && zip -q -j "$OUT/unsigned.apk" classes.dex)
"$BUILD_TOOLS/zipalign" -f 4 "$OUT/unsigned.apk" "$OUT/aligned.apk"

DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
LOCAL_ENV="$DATA_HOME/phonemic/keystore.env"
LOCAL_KS="$DATA_HOME/phonemic/phonemic-release.keystore"

if [[ -z "${ANDROID_KEYSTORE_PATH:-}" && -f "$LOCAL_ENV" ]]; then
  set -a
  # shellcheck source=/dev/null
  source "$LOCAL_ENV"
  set +a
elif [[ -z "${ANDROID_KEYSTORE_PATH:-}" && -f "$LOCAL_KS" ]]; then
  ANDROID_KEYSTORE_PATH="$LOCAL_KS"
fi

if [[ -n "${ANDROID_KEYSTORE_PATH:-}" ]]; then
  KEYSTORE="$ANDROID_KEYSTORE_PATH"
  KS_PASS="${ANDROID_KEYSTORE_PASSWORD:?ANDROID_KEYSTORE_PASSWORD must be set when ANDROID_KEYSTORE_PATH is used}"
  KS_ALIAS="${ANDROID_KEY_ALIAS:-phonemic}"
  KEY_PASS="${ANDROID_KEY_PASSWORD:-$KS_PASS}"
  SIGNING_MODE="release ($KEYSTORE)"
else
  ANDROID_USER_DIR="${ANDROID_USER_HOME:-$HOME/.android}"
  mkdir -p "$ANDROID_USER_DIR"
  KEYSTORE="$ANDROID_USER_DIR/debug.keystore"
  KS_PASS="android"
  KS_ALIAS="androiddebugkey"
  KEY_PASS="android"
  SIGNING_MODE="debug ($KEYSTORE)"
  if [[ ! -f "$KEYSTORE" ]]; then
    keytool -genkeypair -noprompt -keystore "$KEYSTORE" \
      -storepass "$KS_PASS" -alias "$KS_ALIAS" -keypass "$KEY_PASS" \
      -keyalg RSA -keysize 2048 -validity 10000 \
      -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
  fi
fi

echo "[6/6] Signing APK ($SIGNING_MODE)..."
rm -f "$APK_OUT" "$APK_OUT.idsig"
"$BUILD_TOOLS/apksigner" sign \
  --ks "$KEYSTORE" \
  --ks-key-alias "$KS_ALIAS" \
  --ks-pass "pass:$KS_PASS" \
  --key-pass "pass:$KEY_PASS" \
  --out "$APK_OUT" \
  "$OUT/aligned.apk"

"$BUILD_TOOLS/apksigner" verify --print-certs "$APK_OUT" | grep -E "Signer #1 certificate (DN|SHA-256 digest)"
echo "APK built successfully: $APK_OUT"
