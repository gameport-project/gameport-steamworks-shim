#!/usr/bin/env bash
# Tries the handling of texts (dll/gp_text.h) on this computer.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
"${CXX:-c++}" -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$out/t" "$root/android/test/text_test.cpp"
"$out/t"
