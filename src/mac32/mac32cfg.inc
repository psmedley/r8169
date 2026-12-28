; SPDX-License-Identifier: GPL-2.0-only
; R8169M32.OS2's settings for mac32hdr.asm: the device name is the one of the
; NDIS 2 build (DriverName = R8169$), and the chip firmware is read at INIT.
MAC32_DEVNAME   equ     <'R8169$  '>
MAC32_BANNER    equ     <'Realtek RTL8169/8168/8125 32-bit driver (MAC32)'>
MAC32_FIRMWARE  equ     1
