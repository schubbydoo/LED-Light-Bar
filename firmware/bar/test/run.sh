#!/usr/bin/env bash
# Test the bar's packet rules without a board. Needs only a C++ compiler.
# This does not test the sketch's radio callback or the real radio.
set -euo pipefail
cd "$(dirname "$0")"
out="$(mktemp)"
trap 'rm -f "$out"' EXIT
g++ -std=c++11 -Wall -Wextra -Werror -o "$out" test_link.cpp
"$out"
