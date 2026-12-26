#!/usr/bin/env bash
# Tries the networking options and the functions a game registers with them (dll/gp_net_config.h) on this computer.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
"${CXX:-c++}" -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$out/t" "$root/android/test/net_config_test.cpp"
"$out/t"
