#!/usr/bin/env bash
# Tries the filters of a lobby search (dll/gp_lobby_filter.h) on this computer.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
"${CXX:-c++}" -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$out/t" "$root/android/test/lobby_filter_test.cpp"
"$out/t"
