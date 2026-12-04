#!/usr/bin/env bash
# Builds Mystics-arm64.apk in the repo root, from the game code ./build.sh already translated (ps2-native-recomp/generated/legaia2).
# No Gradle: the SDK's own tools (javac, d8, aapt2, zipalign, apksigner) put the APK together, so nothing else is downloaded.
#
# Needs: ANDROID_HOME (an SDK with platforms;android-34, build-tools;34.0.0, ndk;27.2.12479018) and a JDK 17 (JAVA_HOME or on PATH).
# The APK holds code translated from the game's own program: like the PC build, it is for the owner of the disc only (README.md).
# The disc image itself is not in it: the player copies it to Android/data/com.wearetommybruh.mystics/files/disc/ on the phone.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
R="$ROOT/ps2-native-recomp"
: "${ANDROID_HOME:?set ANDROID_HOME to the Android SDK}"
NDK="${ANDROID_NDK_HOME:-$ANDROID_HOME/ndk/27.2.12479018}"
BT="$ANDROID_HOME/build-tools/34.0.0"
JAR="$ANDROID_HOME/platforms/android-34/android.jar"
[ -n "${JAVA_HOME:-}" ] && export PATH="$JAVA_HOME/bin:$PATH"
for f in "$NDK/build/cmake/android.toolchain.cmake" "$BT/aapt2" "$JAR"; do [ -e "$f" ] || { echo "missing: $f" >&2; exit 1; }; done
[ -f "$R/generated/legaia2/table.cpp" ] || { echo "no translated game code: run ./build.sh first" >&2; exit 1; }
JOBS="${PS2_JOBS:-6}"
SDL_VER=2.32.10
SDL_SRC="$ROOT/deps/src/SDL2-$SDL_VER"
SDL_OUT="$ROOT/deps/sdl2-android-arm64"
OUT="$R/build/android-arm64"
WORK="$R/build/android-apk"
WGPU="$R/third_party/wgpu-native-android-aarch64"

# SDL2 for Android, from the same source release as the PC build
if [ ! -f "$SDL_OUT/lib/cmake/SDL2/SDL2Config.cmake" ]; then
  mkdir -p "$ROOT/deps/src"
  ( cd "$ROOT/deps/src"
    [ -f "SDL2-$SDL_VER.tar.gz" ] || curl -fsSL -o "SDL2-$SDL_VER.tar.gz" "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VER/SDL2-$SDL_VER.tar.gz"
    [ -d "SDL2-$SDL_VER" ] || tar xzf "SDL2-$SDL_VER.tar.gz" )
  cmake -S "$SDL_SRC" -B "$ROOT/deps/src/sdl-android" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$SDL_OUT" \
    -DSDL_STATIC=OFF -DSDL_TEST=OFF > "$ROOT/deps/src/sdl-android.cfg.log"
  ninja -C "$ROOT/deps/src/sdl-android" install > "$ROOT/deps/src/sdl-android.log"
fi

# wgpu-native's Android build (Vulkan), the same release as the PC build's
if [ ! -f "$WGPU/lib/libwgpu_native.a" ]; then
  mkdir -p "$WGPU"
  ( cd "$WGPU" && curl -fsSL -o wgpu.zip "https://github.com/gfx-rs/wgpu-native/releases/download/v29.0.1.1/wgpu-android-aarch64-release.zip" \
    && unzip -o -q wgpu.zip && rm wgpu.zip )
fi

# the runtime, the game and the host as libmain.so. -march: ARMv8.0 with nothing more, so the oldest 64-bit phones run it.
if [ ! -f "$OUT/build.ninja" ]; then
  cmake -S "$R" -B "$OUT" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a \
    -DANDROID_PLATFORM=android-28 -DANDROID_STL=c++_shared -DCMAKE_BUILD_TYPE=Release "-DCMAKE_CXX_FLAGS=-ffp-contract=off" \
    -DPS2_GENERATED="$R/generated/legaia2" -DPS2_WGPU_DIR="$WGPU" -DCMAKE_PREFIX_PATH="$SDL_OUT" -DCMAKE_FIND_ROOT_PATH="$SDL_OUT" \
    > "$OUT.cmake.log" 2>&1 || { tail -20 "$OUT.cmake.log"; exit 1; }
fi
ninja -C "$OUT" -j"$JOBS" main > "$OUT.ninja.log" 2>&1 || { tail -30 "$OUT.ninja.log"; echo "the Android build failed (log: $OUT.ninja.log)" >&2; exit 1; }

# the APK's parts
rm -rf "$WORK" && mkdir -p "$WORK/lib/arm64-v8a" "$WORK/assets" "$WORK/classes" "$WORK/dex"
STRIP="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
"$STRIP" -o "$WORK/lib/arm64-v8a/libmain.so" "$OUT/libmain.so"
"$STRIP" -o "$WORK/lib/arm64-v8a/libSDL2.so" "$SDL_OUT/lib/libSDL2.so"
cp "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$WORK/lib/arm64-v8a/"
cp "$ROOT/port/standalone.ini" "$WORK/assets/"

javac -source 8 -target 8 -nowarn -Xlint:-options -classpath "$JAR" -d "$WORK/classes" \
  "$SDL_SRC"/android-project/app/src/main/java/org/libsdl/app/*.java "$HERE"/java/com/wearetommybruh/mystics/*.java
mapfile -d '' classes < <(find "$WORK/classes" -name '*.class' -print0)  # the repo's folder name has spaces
"$BT/d8" --min-api 28 --lib "$JAR" --output "$WORK/dex" "${classes[@]}"

"$BT/aapt2" compile --dir "$HERE/res" -o "$WORK/res.zip"
"$BT/aapt2" link -o "$WORK/base.apk" -I "$JAR" --manifest "$HERE/AndroidManifest.xml" --min-sdk-version 28 --target-sdk-version 34 \
  -A "$WORK/assets" "$WORK/res.zip"
# the libraries go in uncompressed (extractNativeLibs is false: Android maps them straight from the APK, no second copy on the phone)
( cd "$WORK" && cp base.apk unaligned.apk && zip -q -j unaligned.apk dex/classes.dex && zip -q -0 -r unaligned.apk lib )
"$BT/zipalign" -f -p 16384 "$WORK/unaligned.apk" "$WORK/aligned.apk"

# signed with a key of this PC's own (made once, kept outside the repo); Android only installs signed APKs
KEY="${MYSTICS_KEYSTORE:-$ROOT/userdata/android-debug.keystore}"
[ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storepass android -keypass android -alias mystics -keyalg RSA -keysize 2048 \
  -validity 10000 -dname "CN=Mystics local build" > /dev/null 2>&1
"$BT/apksigner" sign --ks "$KEY" --ks-pass pass:android --key-pass pass:android --out "$ROOT/Mystics-arm64.apk" "$WORK/aligned.apk"
rm -f "$ROOT/Mystics-arm64.apk.idsig"
echo "APK: $ROOT/Mystics-arm64.apk ($(du -h "$ROOT/Mystics-arm64.apk" | cut -f1))"
