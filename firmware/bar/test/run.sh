#!/usr/bin/env bash
# Run the bar's link tests on a PC: the REAL link.h (pairing, ID, alias, reply queue,
# which packets are taken) against a fake radio and fake saved settings. Needs only a
# C++ compiler; no board, and nothing is sent anywhere.
#
# Passing does NOT prove it works on a board: timing, the WiFi task, real flash and
# bar.ino itself (it needs FastLED) are not tested here. Compile it too
# (firmware/README.md).
set -euo pipefail
cd "$(dirname "$0")"
dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
g++ -std=c++17 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined -g -I stubs -x c++ -o "$dir/test" test_link.cpp
"$dir/test"
