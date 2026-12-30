#!/usr/bin/env bash
# Checks android/thread_keys on the device or emulator that adb sees.
#
# Usage: ANDROID_NDK=<ndk> android/test_thread_keys.sh
set -euo pipefail
ndk="${ANDROID_NDK:?set ANDROID_NDK to an Android NDK folder}"
here="$(cd "$(dirname "$0")" && pwd)"
cxx="$(ls -d "$ndk"/toolchains/llvm/prebuilt/*/bin | head -1)/aarch64-linux-android29-clang++"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
"$cxx" -shared -fPIC -O2 -static-libstdc++ -std=c++17 -Wl,-z,global -Wl,--exclude-libs,ALL -o "$out/libgameport_keys.so" "$here/thread_keys/gp_thread_keys.cpp" -ldl
# No tail calls: the caller of a key function is how a client is told apart.
"$cxx" -shared -fPIC -O2 -fno-optimize-sibling-calls -static-libstdc++ -std=c++17 -o "$out/libclient.so" "$here/test/thread_keys_client.cpp"
"$cxx" -static-libstdc++ -std=c++17 -o "$out/test" "$here/test/thread_keys_test.cpp" -ldl
there=/data/local/tmp/gp-thread-keys
adb shell "rm -rf $there; mkdir -p $there/steam-client"
adb push "$out/test" "$out/libgameport_keys.so" "$there/" >/dev/null
adb push "$out/libclient.so" "$there/steam-client/" >/dev/null
adb shell "cd $there && chmod 755 test && ./test $there/libgameport_keys.so $there/steam-client/libclient.so; code=\$?; rm -rf $there; exit \$code"
