#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Host test of the chip code.  usage: tests/run.sh [firmware-dir]
set -e
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
${CC:-gcc} -std=gnu11 -g -Wall -Wno-unused-function -Wno-unused-variable \
	-fno-strict-aliasing -fsanitize=address,undefined -DR8169_HOSTTEST \
	-Isrc/rtl -Isrc/rtl/compat \
	tests/host_test.c src/rtl/r8169_phy_config.c src/rtl/r8169_firmware.c \
	-o "$out/host_test"
ASAN_OPTIONS=detect_leaks=0 "$out/host_test" "${1:-bin/firmware}"
