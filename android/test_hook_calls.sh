#!/usr/bin/env bash
# Tries the files shared with the hook (dll/gp_hook_calls.h) on this computer.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
"${CXX:-c++}" -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$out/t" "$root/android/test/hook_calls_test.cpp"
mkdir "$out/calls"
"$out/t" "$out/calls"
