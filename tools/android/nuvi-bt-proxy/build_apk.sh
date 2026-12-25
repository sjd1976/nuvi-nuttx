#!/usr/bin/env bash
set -euo pipefail

# Build a signed debug APK for nuvi-bt-proxy using Android SDK CLI tools only
# (no Gradle / Maven / Android Studio required).

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"

if [ -z "${JAVA_HOME:-}" ] && [ -d /usr/lib/jvm/java-21-openjdk-amd64 ]; then
    export JAVA_HOME=/usr/lib/jvm/java-21-openjdk-amd64
fi
if [ -n "${JAVA_HOME:-}" ]; then
    export PATH="$JAVA_HOME/bin:$PATH"
fi

ANDROID_JAR=""
for v in 34 35 33; do
    if [ -f "$SDK/platforms/android-$v/android.jar" ]; then
        ANDROID_JAR="$SDK/platforms/android-$v/android.jar"
        break
    fi
done
if [ -z "$ANDROID_JAR" ]; then
    echo "error: android.jar not found under $SDK/platforms (install platforms;android-34)" >&2
    exit 1
fi

BT_DIR=""
if [ -d "$SDK/build-tools" ]; then
    BT_DIR="$(find "$SDK/build-tools" -mindepth 1 -maxdepth 1 -type d | sort -V | tail -n 1)"
fi
if [ -z "$BT_DIR" ] || [ ! -x "$BT_DIR/aapt2" ]; then
    echo "error: Android build-tools not found under $SDK/build-tools (install build-tools;34.0.0)" >&2
    exit 1
fi

OUT="$HERE/build"
rm -rf "$OUT"
mkdir -p "$OUT/gen" "$OUT/classes"

echo "[1/5] aapt2 link..."
"$BT_DIR/aapt2" link \
    -I "$ANDROID_JAR" \
    --manifest "$HERE/app/src/main/AndroidManifest.xml" \
    -o "$OUT/res.apk" \
    --java "$OUT/gen" \
    --auto-add-overlay

echo "[2/5] javac..."
mapfile -t SRCS < <(find "$HERE/app/src/main/java" "$OUT/gen" -name '*.java' | sort)
javac --release 11 -Xlint:deprecation -cp "$ANDROID_JAR" -d "$OUT/classes" "${SRCS[@]}"

echo "[3/5] d8..."
mapfile -t CLASSES < <(find "$OUT/classes" -name '*.class' | sort)
"$BT_DIR/d8" --min-api 26 --lib "$ANDROID_JAR" --output "$OUT" "${CLASSES[@]}"

echo "[4/5] package + zipalign..."
cp "$OUT/res.apk" "$OUT/unaligned.apk"
python3 - "$OUT/unaligned.apk" "$OUT/classes.dex" <<'PY'
import sys, zipfile
apk_path, dex_path = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(apk_path, "a", compression=zipfile.ZIP_DEFLATED) as zf:
    zf.write(dex_path, "classes.dex")
PY
"$BT_DIR/zipalign" -f -p 4 "$OUT/unaligned.apk" "$OUT/aligned.apk"

KEYSTORE="$HOME/.android/debug.keystore"
if [ ! -f "$KEYSTORE" ]; then
    echo "Generating debug keystore at $KEYSTORE..."
    mkdir -p "$HOME/.android"
    keytool -genkeypair -v -keystore "$KEYSTORE" \
        -storepass android -alias androiddebugkey -keypass android \
        -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
fi

echo "[5/5] apksigner..."
FINAL_APK="$OUT/nuvi-bt-proxy-debug.apk"
"$BT_DIR/apksigner" sign \
    --ks "$KEYSTORE" \
    --ks-pass pass:android \
    --ks-key-alias androiddebugkey \
    --key-pass pass:android \
    --out "$FINAL_APK" \
    "$OUT/aligned.apk"

"$BT_DIR/apksigner" verify "$FINAL_APK"
ls -lh "$FINAL_APK"
echo "OK: $FINAL_APK"
