#!/usr/bin/env bash
# Asks a built library what a game asks, on an arm64 emulator or device: android/test/client_calls_test.cpp. No account, no game.
# Usage: ANDROID_NDK=<ndk> GP_PROTOBUF_SRC=<protobuf v35.1 sources> android/test_client_calls.sh <libsteamclient.so> [topic...]
# (GP_ADB_SERIAL picks the device; GP_PROTOBUF_BUILD is as in android/build_shim.sh.)
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
library="${1:?give the built libsteamclient.so}"
shift
topics=("$@")
[[ ${#topics[@]} -gt 0 ]] || topics=(exports tables answers sockets texts screenshots server restart)
cxx="$(ls -d "${ANDROID_NDK:?set ANDROID_NDK to an Android NDK folder}"/toolchains/llvm/prebuilt/*/bin | head -1)/aarch64-linux-android29-clang++"
: "${GP_PROTOBUF_SRC:?set GP_PROTOBUF_SRC to a protobuf v35.1 source checkout}"
adb=(adb ${GP_ADB_SERIAL:+-s "$GP_ADB_SERIAL"})
there=/data/local/tmp/gp-client-calls
out="$(mktemp -d)"
trap 'rm -rf "$out"; "${adb[@]}" shell rm -rf "$there" </dev/null' EXIT
cd "$root"
"$cxx" -std=c++17 -w -O1 -static-libstdc++ -DEMU_RELEASE_BUILD -DSTEAMCLIENT_DLL -o "$out/t" android/test/client_calls_test.cpp \
  -Idll -Isdk_includes -I"$GP_PROTOBUF_SRC/src" -I"${GP_PROTOBUF_BUILD:-/tmp/pb-android-build}/_deps/absl-src" -I"$GP_PROTOBUF_SRC/third_party/utf8_range" -ldl
"${adb[@]}" shell mkdir -p "$there" </dev/null
"${adb[@]}" push "$out/t" "$library" "$there/" >/dev/null
# One run each: a topic that crashes says so, and does not hide the others.
failed=0
for topic in "${topics[@]}"; do
  "${adb[@]}" shell "cd $there && HOME=$there ./t ./$(basename "$library") $topic" </dev/null || { echo "FAILED topic $topic"; failed=1; }
done
exit "$failed"
