#!/usr/bin/env bash
# Builds the Steamworks shim for Android (arm64): recompiles the sources (with logcat tracing) and
# relinks libsteamclient.so into /tmp/gp-shim-build/lib. Then run ../gameport-app/scripts/stage_shim.sh
# to copy it into the GamePort app, where it is injected into the games it patches.
#
# Usage: ANDROID_NDK=<ndk> GP_PROTOBUF_SRC=<protobuf v35.1 sources> android/build_shim.sh
# (GP_PROTOBUF_BUILD, default /tmp/pb-android-build, is where protobuf and Abseil are built for Android:
# android/build_protobuf.sh does it, and this script runs it when that folder has no library. GP_OPUS_BUILD, default
# /tmp/opus-android-build, is the same for Opus, which Steam's voice packets need: android/build_opus.sh.)
set -euo pipefail
ndk="${ANDROID_NDK:?set ANDROID_NDK to an Android NDK folder}"
: "${GP_PROTOBUF_SRC:?set GP_PROTOBUF_SRC to a protobuf v35.1 source checkout (temporary until the shim has its own CMake build)}"

SRC="$(cd "$(dirname "$0")/.." && pwd)"

PB_BUILD="${GP_PROTOBUF_BUILD:-/tmp/pb-android-build}"
[[ -f "$PB_BUILD/libprotobuf-lite.a" ]] || "$SRC/android/build_protobuf.sh"
OPUS_BUILD="${GP_OPUS_BUILD:-/tmp/opus-android-build}"
OPUS_INC="${XDG_CACHE_HOME:-$HOME/.cache}/gameport/opus-1.5.2/include"
[[ -f "$OPUS_BUILD/libopus.a" && -f "$OPUS_INC/opus.h" ]] || "$SRC/android/build_opus.sh"
CXX="$(ls -d "$ndk"/toolchains/llvm/prebuilt/*/bin | head -1)/aarch64-linux-android29-clang++"
PB="${GP_PROTOBUF_BUILD:-/tmp/pb-android-build}"
PB_INC="$GP_PROTOBUF_SRC/src"
ABSL_INC="$PB/_deps/absl-src"
UTF8_INC="$GP_PROTOBUF_SRC/third_party/utf8_range"
OBJ="${GP_SHIM_OUT:-/tmp/gp-shim-build}/obj4"
OUT="${GP_SHIM_OUT:-/tmp/gp-shim-build}/lib"

mkdir -p "$OBJ" "$OUT"
rm -f "$OBJ"/*.o
cd "$SRC"
compile() {
  "$CXX" -c -fPIC -o "$OBJ/$(basename "$1" | sed 's/\.[^.]*$/.o/')" "$1" -Idll -I"$PB_INC" -I"$ABSL_INC" -I"$UTF8_INC" -I"$OPUS_INC" \
    -g0 -ffile-prefix-map="$SRC=gameport-steamworks-shim" -ffile-prefix-map="$GP_PROTOBUF_SRC=protobuf" -ffile-prefix-map="$HOME=~" -Wno-return-type -Wno-format -std=c++17 -DEMU_RELEASE_BUILD -DSTEAMCLIENT_DLL -DGP_LOGCAT -DGP_VOICE ${GP_SHIM_FLAGS:-}
}
export -f compile
export CXX SRC OBJ PB_INC ABSL_INC UTF8_INC OPUS_INC GP_PROTOBUF_SRC
# A few files at a time; one that does not compile stops the build.
ls dll/*.cpp dll/net.pb.cc | grep -v '^dll/wrap.cpp$' | xargs -P "${GP_JOBS:-4}" -I{} bash -c 'compile "$1" || exit 255' _ {}
echo "compiled $(ls "$OBJ"/*.o | wc -l) objects"

ABSL_LIBS=()
while IFS= read -r lib; do ABSL_LIBS+=("$lib"); done < <(find "$PB/_deps/absl-build" -iname "*.a")

# The name inside the file: a game's libsteam_api.so asks for "libsteamclient.so", and Valve's library, loaded next to this one for the duo (dll/gp_duo.cpp), carries that name. Without
# it here too, the game that starts Steam second would be given Valve's.
"$CXX" -shared -static-libstdc++ -Wl,--no-undefined -Wl,-soname,libsteamclient.so -o "$OUT/libsteamclient.so" \
  "$OBJ"/*.o \
  -Wl,--start-group \
  "$PB/libprotobuf-lite.a" \
  "$PB/third_party/utf8_range/libutf8_validity.a" \
  "$PB/third_party/utf8_range/libutf8_range.a" \
  "${ABSL_LIBS[@]}" \
  -Wl,--end-group \
  "$OPUS_BUILD/libopus.a" -Wl,--exclude-libs,libopus.a \
  -llog -landroid -lm -ldl

echo "shim linked OK"

# The keys of Valve's client, served from one of the system's (android/thread_keys): global, so that it answers for what is loaded after it.
"$CXX" -shared -static-libstdc++ -fPIC -O2 -std=c++17 -fvisibility=hidden -g0 -ffile-prefix-map="$SRC=gameport-steamworks-shim" \
  -Wl,--no-undefined -Wl,-z,global -Wl,--exclude-libs,ALL -Wl,-z,max-page-size=16384 -Wl,-soname,libgameport_keys.so -o "$OUT/libgameport_keys.so" \
  "$SRC/android/thread_keys/gp_thread_keys.cpp" -ldl
echo "keys library linked OK"
nm -D "$OUT/libsteamclient.so" | grep -w CreateInterface
