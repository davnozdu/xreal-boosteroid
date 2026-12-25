#!/bin/sh
set -eu
cd "$(dirname "$0")"

SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-}}"
: "${SDK:?Set ANDROID_SDK_ROOT or ANDROID_HOME}"
API="${ANDROID_COMPILE_API:-35}"
BT="$SDK/build-tools/${API}.0.0"
PLATFORM="$SDK/platforms/android-${API}/android.jar"

# 1.2.3 -> name 1.2.3, code 10203
VERSION="${APK_VERSION:-1.0.0}"
CODE=$(echo "$VERSION" | awk -F '[.-]' '{ print $1 * 10000 + $2 * 100 + $3 }')

mkdir -p build/classes build/dex build/gen ../dist

"$BT/aapt2" link \
    -o build/unaligned.apk \
    -I "$PLATFORM" \
    --manifest AndroidManifest.xml \
    --replace-version --version-name "$VERSION" --version-code "$CODE" \
    --java build/gen

javac -source 11 -target 11 -Xlint:all \
    -classpath "$PLATFORM" \
    -d build/classes \
    src/org/xrealboosteroid/*.java

"$BT/d8" --min-api 26 --lib "$PLATFORM" --output build/dex build/classes/org/xrealboosteroid/*.class

(cd build/dex && zip -q ../unaligned.apk classes.dex)
"$BT/zipalign" -f 4 build/unaligned.apk build/aligned.apk

KEYSTORE="build/debug.keystore"
if [ ! -f "$KEYSTORE" ]; then
    keytool -genkeypair -keystore "$KEYSTORE" -storepass android -keypass android \
        -alias androiddebugkey -dname "CN=XREAL Boosteroid,O=XREAL,C=US" \
        -keyalg RSA -keysize 2048 -validity 10000
fi

"$BT/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android \
    --out ../dist/xreal-boosteroid-phone.apk build/aligned.apk
"$BT/apksigner" verify ../dist/xreal-boosteroid-phone.apk
ls -lh ../dist/xreal-boosteroid-phone.apk
