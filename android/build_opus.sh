#!/usr/bin/env bash
# Builds Opus 1.5.2 (BSD-3-Clause), the codec of Steam's voice packets, for Android arm64 into $GP_OPUS_BUILD (default /tmp/opus-android-build),
# which android/build_shim.sh links the shim against. build_shim.sh runs this itself when that folder has no library.
# The sources are downloaded once from xiph.org, checked against the SHA-256 published there, and kept in the cache.
#
# Usage: ANDROID_NDK=<ndk> android/build_opus.sh          (HOST=1 builds for this computer instead, for android/test_voice.sh)
set -euo pipefail
version=1.5.2
sha=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
cache="${XDG_CACHE_HOME:-$HOME/.cache}/gameport"
src="$cache/opus-$version"

if [[ ! -f "$src/CMakeLists.txt" ]]; then
  mkdir -p "$cache"
  archive="$cache/opus-$version.tar.gz"
  curl -fsSL "https://downloads.xiph.org/releases/opus/opus-$version.tar.gz" -o "$archive"
  echo "$sha  $archive" | shasum -a 256 -c - >/dev/null || { echo "the Opus archive is not the published one" >&2; rm -f "$archive"; exit 1; }
  tar xzf "$archive" -C "$cache"
fi

options=(-DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF -DOPUS_BUILD_PROGRAMS=OFF -DOPUS_BUILD_TESTING=OFF
  -DOPUS_INSTALL_PKG_CONFIG_MODULE=OFF -DOPUS_INSTALL_CMAKE_CONFIG_MODULE=OFF)
if [[ "${HOST:-}" == 1 ]]; then
  out="${GP_OPUS_HOST_BUILD:-/tmp/opus-host-build}"
else
  ndk="${ANDROID_NDK:?set ANDROID_NDK to an Android NDK folder}"
  out="${GP_OPUS_BUILD:-/tmp/opus-android-build}"
  options+=(-DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29
    -DCMAKE_C_FLAGS="-g0 -fvisibility=hidden -ffile-prefix-map=$src=opus")
fi
if ! command -v cmake >/dev/null; then
  sdk_bin="$(ls -d "$(dirname "$(dirname "${ANDROID_NDK:?}")")"/cmake/*/bin 2>/dev/null | tail -1 || true)"
  [[ -n "$sdk_bin" ]] && export PATH="$sdk_bin:$PATH"
fi
cmake -S "$src" -B "$out" "${options[@]}" >/dev/null
cmake --build "$out" --target opus -j 8 >/dev/null
echo "Opus built in $out"
