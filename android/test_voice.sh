#!/usr/bin/env bash
# Tries the packets and the sound of Steam Voice (dll/gp_voice.cpp) on this computer, with the memory checks of the compiler.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
opus="${GP_OPUS_HOST_BUILD:-/tmp/opus-host-build}"
[[ -f "$opus/libopus.a" ]] || HOST=1 "$root/android/build_opus.sh"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
"${CXX:-c++}" -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -DGP_VOICE -I"${XDG_CACHE_HOME:-$HOME/.cache}/gameport/opus-1.5.2/include" \
  -o "$out/voice_test" "$root/android/test/voice_test.cpp" "$root/dll/gp_voice.cpp" "$opus/libopus.a"
"$out/voice_test"
