#!/bin/bash
# The Android app, without Gradle, on Linux or WSL: libmain.so with the NDK, SDL's Java and ours, one signed APK.
#   scripts/build_android.sh [output.apk]
# Wants a desktop build's generated/game (Android builds do not recompile the game), ANDROID_NDK, ANDROID_SDK with
# platforms/android-34 and build-tools/34.0.0, a JDK, cmake 3.25+ and ninja. HR_BUILD is the build folder,
# HR_CMAKE_ARGS goes to cmake (FETCHCONTENT_SOURCE_DIR_*), HR_KEYSTORE signs (made when it is missing; phones update
# the app only from the same one: keep it), with its password in HR_KEYSTORE_PASS. ABIS lists the processors.
# HR_PROFILE: android/game.profdata, or "record" for a build that records one (docs/LINUX_ANDROID.md), or empty.
set -e
SRC=$(cd "$(dirname "$0")/.." && pwd)
NDK=${ANDROID_NDK:-/opt/android-ndk-r27c}
SDK=${ANDROID_SDK:-/opt/android-sdk}
O=${HR_BUILD:-$SRC/out/build/android}
OUT=${1:-$O/HunterRedeemer.apk}
KEY=${HR_KEYSTORE:-$O/debug.keystore}
export HR_KEYSTORE_PASS=${HR_KEYSTORE_PASS:-android}
BT=$SDK/build-tools/34.0.0
JAR=$SDK/platforms/android-34/android.jar
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
mkdir -p "$O"
rm -rf "$O/stage" "$O/classes" "$O/gen"
mkdir -p "$O/stage" "$O/classes" "$O/gen"

for abi in ${ABIS:-arm64-v8a}; do
    cmake -S "$SRC" -B "$O/$abi" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=$abi \
        -DANDROID_PLATFORM=android-30 -DANDROID_STL=c++_static \
        -DXBE_PROFILE="${HR_PROFILE-$SRC/android/game.profdata}" $HR_CMAKE_ARGS > "$O/$abi.configure.txt" \
        || { tail -30 "$O/$abi.configure.txt"; exit 1; }
    cmake --build "$O/$abi" --target HunterRedeemer --parallel ${JOBS:-$(nproc)}
    mkdir -p "$O/stage/lib/$abi"
    "$BIN/llvm-strip" --strip-debug -o "$O/stage/lib/$abi/libmain.so" "$O/$abi/libmain.so"
done
SDL=$(grep -h '^SDL3_SOURCE_DIR' "$O/$abi/CMakeCache.txt" | cut -d= -f2)

"$BT/aapt2" compile --dir "$SRC/android/res" -o "$O/res.zip"
"$BT/aapt2" link ${HR_DEBUGGABLE:+--debug-mode} -I "$JAR" --manifest "$SRC/android/AndroidManifest.xml" \
    -o "$O/base.apk" --java "$O/gen" "$O/res.zip" --auto-add-overlay
find "$SDL/android-project/app/src/main/java" "$SRC/android/java" "$O/gen" -name '*.java' > "$O/java.txt"
sed -i 's/.*/"&"/' "$O/java.txt"
javac -nowarn --release 11 -cp "$JAR" -d "$O/classes" @"$O/java.txt" 2> "$O/javac.log" || { cat "$O/javac.log"; exit 1; }
find "$O/classes" -name '*.class' -print0 | xargs -0 "$BT/d8" --release --min-api 30 --lib "$JAR" --output "$O/stage"
mkdir -p "$O/stage/assets"
cp "$SRC/installer/shader_keys.bin" "$SRC/installer/pipelines.bin" "$SRC/sdk/THIRD_PARTY.txt" "$O/stage/assets/"
python3 - "$O" <<'PY'
import os, shutil, sys, zipfile
o = sys.argv[1]
shutil.copy(o + "/base.apk", o + "/unsigned.apk")
with zipfile.ZipFile(o + "/unsigned.apk", "a", zipfile.ZIP_DEFLATED) as z:
    for d, _, files in os.walk(o + "/stage"):
        for f in sorted(files):
            z.write(os.path.join(d, f), os.path.relpath(os.path.join(d, f), o + "/stage"))
PY
"$BT/zipalign" -p -f 4 "$O/unsigned.apk" "$O/aligned.apk"
[ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storepass:env HR_KEYSTORE_PASS -alias hunter -keyalg RSA \
    -keysize 2048 -validity 10000 -dname "CN=Hunter Redeemer Recomp" > /dev/null 2>&1
"$BT/apksigner" sign --ks "$KEY" --ks-pass env:HR_KEYSTORE_PASS --out "$OUT" "$O/aligned.apk"
"$BT/apksigner" verify "$OUT"
ls -la "$OUT"
