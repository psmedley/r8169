# SPDX-License-Identifier: GPL-2.0-only
# Open Watcom wmake makefile for R8169.OS2 (native OS/2 or Linux cross-build).
# Usage:  wmake -f r8169.mak

CFLAGS = -bt=os2v2 -5r -omlinear -s -wx -wcd=111 -wcd=202 -wcd=303 -ze -za99 -zl -zq -zdp -zff -zgf -mf -zp1 -j -nt=CODE32 -i=os2 -i=rtl -i=rtl/compat
AFLAGS = -5p -bt=os2 -zq -i=os2

HDRS = os2/kee.h os2/os2dd.h os2/ndis.h os2/drv.h rtl/r8169.h rtl/r8169_priv.h &
       rtl/r8169_net.h rtl/r8169_firmware.h rtl/compat/linux_compat.h

OBJS = obj/startup16.obj obj/ndis16.obj obj/rt32.obj obj/pci.obj obj/mem.obj &
       obj/strat.obj obj/ndis.obj obj/dbg.obj obj/r8169_net.obj &
       obj/r8169_phy_config.obj obj/r8169_firmware.obj obj/end16.obj

all: R8169.OS2

obj: .SYMBOLIC
	@if not exist obj mkdir obj

R8169.OS2: obj $(OBJS) r8169.lnk
	wlink @r8169.lnk

obj/startup16.obj: os2/startup16.asm os2/segments.inc
	wasm $(AFLAGS) -fo=$@ $[@

obj/ndis16.obj: os2/ndis16.asm os2/segments.inc
	wasm $(AFLAGS) -fo=$@ $[@

obj/rt32.obj: os2/rt32.asm os2/segments.inc
	wasm $(AFLAGS) -fo=$@ $[@

obj/end16.obj: os2/end16.asm os2/segments.inc
	wasm $(AFLAGS) -fo=$@ $[@

obj/pci.obj: os2/pci.c $(HDRS)
	wcc386 $(CFLAGS) -fo=$@ $[@

obj/mem.obj: os2/mem.c $(HDRS)
	wcc386 $(CFLAGS) -fo=$@ $[@

obj/strat.obj: os2/strat.c $(HDRS)
	wcc386 $(CFLAGS) -fo=$@ $[@

obj/ndis.obj: os2/ndis.c $(HDRS)
	wcc386 $(CFLAGS) -fo=$@ $[@

obj/dbg.obj: os2/dbg.c $(HDRS)
	wcc386 $(CFLAGS) -fo=$@ $[@

obj/r8169_net.obj: rtl/r8169_net.c $(HDRS) rtl/r8169_hw.inc
	wcc386 $(CFLAGS) -fo=$@ $[@

obj/r8169_phy_config.obj: rtl/r8169_phy_config.c $(HDRS)
	wcc386 $(CFLAGS) -fo=$@ $[@

obj/r8169_firmware.obj: rtl/r8169_firmware.c $(HDRS)
	wcc386 $(CFLAGS) -fo=$@ $[@

clean: .SYMBOLIC
	@rm -f obj/*.obj R8169.OS2 R8169.map
