#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Host test of the MAC32 glue.  Needs Open Watcom: WATCOM=... tests/run_mac32.sh
set -e
: "${WATCOM:?set WATCOM to the Open Watcom directory}"
cd "$(dirname "$0")/.."
root=$(pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
export PATH="$WATCOM/binl64:$PATH" INCLUDE="$WATCOM/lh"
cd "$out"
wcl386 -q -bt=linux -l=linux -5r -omlinear -s -za99 -wcd=111 -wcd=202 -wcd=303 \
	-DR8169_HOSTTEST -i="$root/src/rtl" -i="$root/src/rtl/compat" -i="$root/src/mac32" \
	-fe=mac32_test "$root/tests/mac32_test.c" "$root/src/rtl/r8169_net.c" \
	"$root/src/rtl/r8169_phy_config.c" "$root/src/rtl/r8169_firmware.c"
./mac32_test "${1:-$root/bin/firmware}"
