#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

JOBS=2
ISO=""
BUNDLE_DISC=1
SKIP_MODULE=0

while (($#)); do
  case "$1" in
    --iso) ISO="${2:?--iso requires a path}"; shift 2 ;;
    --jobs) JOBS="${2:?--jobs requires a positive integer}"; shift 2 ;;
    --external-disc) BUNDLE_DISC=0; shift ;;
    --skip-module) SKIP_MODULE=1; shift ;;
    -h|--help)
      echo "Usage: $0 [--iso GSNE8P.iso] [--jobs 2] [--external-disc] [--skip-module]"
      exit 0
      ;;
    *) echo "Unknown argument: $1" >&2; exit 2 ;;
  esac
done

[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || { echo "Invalid --jobs" >&2; exit 2; }
export ANDROID_HOME="${ANDROID_HOME:-/opt/android-sdk}"
export ANDROID_NDK_HOME="${ANDROID_NDK_HOME:-$ANDROID_HOME/ndk/27.2.12479018}"
[[ -f "$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" ]] || { echo "NDK 27.2.12479018 is required" >&2; exit 1; }

if [[ -n "$ISO" ]]; then
  [[ -f "$ISO" ]] || { echo "ISO not found: $ISO" >&2; exit 1; }
fi

# 1. Host recompiler
if [[ ! -x build/host-recompiler/sa2recompile ]]; then
  cmake -S . -B build/host-recompiler -G Ninja -DCMAKE_BUILD_TYPE=Release -DSA2B_HOST_RECOMPILER_ONLY=ON
  cmake --build build/host-recompiler --target sa2recompile --parallel 3
fi

# 2. Extract + recompile if build/gen missing
if [[ ! -d build/gen ]] || [[ -z "$(ls -A build/gen/*.cpp 2>/dev/null || true)" ]]; then
  if [[ -z "$ISO" ]]; then
    echo "build/gen is missing; pass --iso <path>" >&2
    exit 1
  fi
  if [[ ! -f orig/main.dol ]]; then
    python3 tools/extract.py "$ISO" orig
  fi
  ./build/host-recompiler/sa2recompile \
    --dol orig/main.dol \
    --rels orig/rel \
    --names config/GSNE8P/names.txt \
    --patches config/GSNE8P/patchpoints.txt \
    --out build/gen
fi

# 3. Configure and build libmain.so (Android runtime + Aurora + Dawn Vulkan + SDL3)
if [[ -f build/android-native/CMakeCache.txt ]] && grep -q "pkgcfg_lib_sqlite3_sqlite3:FILEPATH=.*NOTFOUND" build/android-native/CMakeCache.txt; then
  rm -f build/android-native/CMakeCache.txt
fi
cmake -Wno-deprecated -S . -B build/android-native -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-28 \
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
  -DANDROID_STL=c++_shared \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON \
  -DAURORA_DAWN_PROVIDER=package \
  -DAURORA_DAWN_LINKAGE=static \
  -DAURORA_SDL3_PROVIDER=vendor \
  -DAURORA_SDL3_LINKAGE=static

COMPILER_MEMORY_MB=2048
if ((JOBS >= 3)); then COMPILER_MEMORY_MB=1536; fi
SA2B_COMPILER_MEMORY_MB="$COMPILER_MEMORY_MB" python3 scripts/limited-compiler.py \
  cmake --build build/android-native --target main --parallel "$JOBS"

# 4. Stage SDL3 Java sources from the exact SDL release fetched by CMake
SDL_JAVA_SRC="$(find build/android-native/_deps -path '*/android-project/app/src/main/java/org/libsdl/app' -type d | head -n 1)"
if [[ -z "$SDL_JAVA_SRC" ]]; then
  echo "ERROR: Could not locate SDL3 Java sources under build/android-native/_deps" >&2
  exit 1
fi
rm -rf android/app/src/main/java/org/libsdl/app
mkdir -p android/app/src/main/java/org/libsdl/app
cp -a "$SDL_JAVA_SRC"/*.java android/app/src/main/java/org/libsdl/app/
echo "[build] staged SDL3 Java from $SDL_JAVA_SRC"

# 5. Cross-compile libsa2b_game.so
if ((SKIP_MODULE == 0)); then
  python3 scripts/build-android-module.py \
    --gen build/gen \
    --main-lib build/android-native/libmain.so \
    --ndk "$ANDROID_NDK_HOME" \
    --out build/android-game/libsa2b_game.so \
    --jobs "$JOBS" \
    --memory-mb "$COMPILER_MEMORY_MB"
fi

# 6. Copy native libraries into Gradle jniLibs
mkdir -p android/app/build/generated/jniLibs/arm64-v8a
cp build/android-native/libmain.so android/app/build/generated/jniLibs/arm64-v8a/
cp build/android-game/libsa2b_game.so android/app/build/generated/jniLibs/arm64-v8a/
cp "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" \
   android/app/build/generated/jniLibs/arm64-v8a/

# 7. Bundle verified disc as uncompressed APK asset unless --external-disc
mkdir -p android/app/build/generated/assets
if ((BUNDLE_DISC == 1)) && [[ -n "$ISO" ]]; then
  rm -f android/app/build/generated/assets/game.iso android/app/build/generated/assets/game.iso.sha256
  ln "$ISO" android/app/build/generated/assets/game.iso 2>/dev/null || cp "$ISO" android/app/build/generated/assets/game.iso
  sha256sum "$ISO" | awk '{print $1}' > android/app/build/generated/assets/game.iso.sha256
  echo "[build] bundled $ISO (SHA-256: $(cat android/app/build/generated/assets/game.iso.sha256))"
elif ((BUNDLE_DISC == 0)); then
  rm -f android/app/build/generated/assets/game.iso android/app/build/generated/assets/game.iso.sha256
  echo "[build] --external-disc: no disc bundled in APK"
fi

# 8. Build APK with Gradle
printf 'sdk.dir=%s\n' "$ANDROID_HOME" > android/local.properties
(cd android && ./gradlew --no-daemon :app:assembleDebug -Dorg.gradle.jvmargs="-Xmx1536m -Dfile.encoding=UTF-8")

# 9. Publish APK
mkdir -p artifacts
cp android/app/build/outputs/apk/debug/app-debug.apk artifacts/sa2b-recomp-android-arm64.apk.partial
mv artifacts/sa2b-recomp-android-arm64.apk.partial artifacts/sa2b-recomp-android-arm64.apk
sha256sum artifacts/sa2b-recomp-android-arm64.apk > artifacts/sa2b-recomp-android-arm64.apk.sha256
ls -lh artifacts/sa2b-recomp-android-arm64.apk
echo "APK ready: $ROOT/artifacts/sa2b-recomp-android-arm64.apk"
