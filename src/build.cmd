@echo off
rem SPDX-License-Identifier: GPL-2.0-only
rem Native OS/2 / ArcaOS build script for R8169M32.OS2 (Open Watcom 2.0 + JWasm).
setlocal
if "%JWASM%"=="" set JWASM=jwasm
if "%JWLINK%"=="" set JWLINK=wlink
if not "%WATCOM%"=="" set INCLUDE=
mkdir mac32\obj 2>nul

set CFLAGS=-q -zq -5r -omlinear -s -wx -wcd=111 -wcd=202 -wcd=303 -ze -za99 -bt=os2 -zl -ecs -zff -zgf -mf -nd=D32 -nt=CODE32 -i=mac32 -i=rtl -i=rtl\compat
if not "%WATCOM%"=="" set CFLAGS=%CFLAGS% -i="%WATCOM%\h"

%JWASM% -q -Cp -Imac32 -Fomac32\obj\mac32hdr.obj mac32\mac32hdr.asm
if errorlevel 1 goto fail
wcc386 %CFLAGS% -fo=mac32\obj\mac32.obj mac32\mac32.c
if errorlevel 1 goto fail
wcc386 %CFLAGS% -fo=mac32\obj\r8169_net.obj rtl\r8169_net.c
if errorlevel 1 goto fail
wcc386 %CFLAGS% -fo=mac32\obj\r8169_phy_config.obj rtl\r8169_phy_config.c
if errorlevel 1 goto fail
wcc386 %CFLAGS% -fo=mac32\obj\r8169_firmware.obj rtl\r8169_firmware.c
if errorlevel 1 goto fail

%JWLINK% name R8169M32.OS2 option map=mac32\obj\r8169m32.map file mac32\obj\mac32hdr.obj file mac32\obj\mac32.obj file mac32\obj\r8169_net.obj file mac32\obj\r8169_phy_config.obj file mac32\obj\r8169_firmware.obj @mac32\r8169m32.lnk
if errorlevel 1 goto fail
echo Built R8169M32.OS2 successfully.
goto done

:fail
echo Build failed!

:done
endlocal
