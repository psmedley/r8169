# SPDX-License-Identifier: GPL-2.0-only
# GNU make wrapper for the Linux cross-build.  WATCOM must point at Open Watcom 2.0.
export PATH := $(WATCOM)/binl64:$(PATH)
export INCLUDE :=

all:
	mkdir -p obj
	wmake -h -f r8169.mak
	mkdir -p ../bin
	cp R8169.OS2 ../bin/R8169.OS2

clean:
	rm -rf obj R8169.OS2 R8169.map *.err ../bin/R8169.OS2
