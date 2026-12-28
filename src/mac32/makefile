# SPDX-License-Identifier: GPL-2.0-only
# R8169M32.OS2, the MAC32 (32-bit) build.  Open Watcom v2's wmake, with
# JWasm and JWlink (or Open Watcom's wlink as JWLINK=wlink) in the PATH.
#   wmake          builds r8169m32.os2
#   wmake clean

!ifndef JWASM
JWASM   = jwasm
!endif
!ifndef JWLINK
JWLINK  = jwlink
!endif
!ifdef __UNIX__
sep     = /
!else
sep     = \
!endif
rtl     = ..$(sep)rtl

cflags  = -q -zq -5r -omlinear -s -wx -wcd=111 -wcd=202 -wcd=303 -ze -za99 &
          -bt=os2 -zl -ecs -zff -zgf -mf -nd=D32 -nt=CODE32 &
          -i=. -i=$(rtl) -i=$(rtl)$(sep)compat -i="$(%WATCOM)$(sep)h"

objs    = obj$(sep)mac32hdr.obj obj$(sep)mac32.obj obj$(sep)r8169_net.obj &
          obj$(sep)r8169_phy_config.obj obj$(sep)r8169_firmware.obj

hdrs    = mac32.h $(rtl)$(sep)r8169_net.h $(rtl)$(sep)r8169_priv.h &
          $(rtl)$(sep)r8169.h $(rtl)$(sep)r8169_firmware.h &
          $(rtl)$(sep)compat$(sep)linux_compat.h

all: obj r8169m32.os2 .SYMBOLIC

obj: .SYMBOLIC
!ifdef __UNIX__
	@mkdir -p obj
!else
	@if not exist obj mkdir obj
!endif

obj$(sep)mac32hdr.obj: mac32hdr.asm mac32cfg.inc
	$(JWASM) -q -Cp -I. -Fo$@ mac32hdr.asm

obj$(sep)mac32.obj: mac32.c $(hdrs)
	wcc386 $(cflags) -fo=$@ mac32.c

obj$(sep)r8169_net.obj: $(rtl)$(sep)r8169_net.c $(hdrs) $(rtl)$(sep)r8169_hw.inc
	wcc386 $(cflags) -fo=$@ $(rtl)$(sep)r8169_net.c

obj$(sep)r8169_phy_config.obj: $(rtl)$(sep)r8169_phy_config.c $(hdrs)
	wcc386 $(cflags) -fo=$@ $(rtl)$(sep)r8169_phy_config.c

obj$(sep)r8169_firmware.obj: $(rtl)$(sep)r8169_firmware.c $(hdrs)
	wcc386 $(cflags) -fo=$@ $(rtl)$(sep)r8169_firmware.c

r8169m32.os2: $(objs) r8169m32.lnk
	$(JWLINK) name $@ option map=obj$(sep)r8169m32.map &
	file obj$(sep)mac32hdr.obj file obj$(sep)mac32.obj file obj$(sep)r8169_net.obj &
	file obj$(sep)r8169_phy_config.obj file obj$(sep)r8169_firmware.obj @r8169m32.lnk

clean: .SYMBOLIC
	@rm -rf obj r8169m32.os2
