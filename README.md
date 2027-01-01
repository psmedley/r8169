# R8169.OS2 - Realtek PCI/PCIe Ethernet for OS/2 and ArcaOS

This branch, `mac32`, holds the source of two drivers that share the chip code.
Only the 32-bit one is in `bin/`:

| Driver | Interface | For |
|--------|-----------|-----|
| `R8169.OS2`, built from `src/` | NDIS 2.0.1 | IBM's and Arca Noae's TCP/IP stacks |
| `bin/R8169M32.OS2` | MAC32 (32-bit) | the OS2TCPIP stack only; see [below](#the-32-bit-driver-r8169m32os2) |

A port of the Linux `r8169` driver (from Linux 7.4) to OS/2, as an NDIS 2.0.1 MAC
driver. It uses the same framework as
[psmedley/r8151](https://github.com/psmedley/r8151): a mixed 16/32-bit LX
PHYSDEVICE built with Open Watcom 2.0.

**Status: untested on OS/2 and on hardware.** It builds, and the chip code passes
a host test against a mock NIC (see [Testing](#testing)). Nothing in the OS/2
layer has been run.

## Supported chips

The chip table is the one from the Linux driver: RTL8169/8110, RTL8101/8102/
8105/8106/8401/8402, RTL8168/8111 (b to h, M, ep, fp/8117), RTL8411, RTL8125
(A, B, BP, CP, D, K), RTL8126A, RTL8127A and RTL9151A.

The NDIS 2 driver supports one adapter, the first one found on the PCI bus.
For the MAC32 driver, see below for a second one.

## Installation

These steps are for the NDIS 2 driver. Build it first (see [BUILD.md](BUILD.md)),
or take the binary and NIF file from the `main` branch.

1. Copy `R8169.OS2` and `R8169.NIF` to `\IBMCOM\MACS\`.
2. Create `\IBMCOM\MACS\R8169\` and copy the files from `bin/firmware/` into it.
3. Add the adapter with MPTS (Network Adapters and Protocol Services), or edit
   `CONFIG.SYS` and `\IBMCOM\PROTOCOL.INI` by hand; see
   [install/PROTOCOL.INI.example](install/PROTOCOL.INI.example).
4. Reboot.

```
DEVICE=C:\IBMCOM\MACS\R8169.OS2 /V
```

| Switch  | Effect                                      |
|---------|---------------------------------------------|
| `/V`    | verbose banner                              |
| `/Q`    | no messages                                 |
| `/W`    | wait 30 s at the end of boot to read them   |
| `/NOFW` | do not load the chip firmware               |

The chip firmware is optional to the driver, but some chips need it to link
reliably or at full speed.

## The 32-bit driver (R8169M32.OS2)

A MAC for **MAC32**, the 32-bit driver interface of the
[OS2TCPIP project](https://gitlab.com/ai_ported_projects/os2tcpip-project),
written to its draft 0.9 (interface 1.2). The stack calls the driver with flat
32-bit pointers; the only 16-bit code is the project's template. The interface
is still a draft.

**It does not run with IBM's or Arca Noae's stack.** It needs `PROTMAN.OS2` and
`AFINETK.SYS` of OS2TCPIP 1.0.0.15 or later, and 1.0.0.18 or later to load the
chip firmware. Before you go back to another stack, restore your old driver's
lines in `CONFIG.SYS` and `PROTOCOL.INI`, or you will have no network.

**Status: untested on OS/2 and on hardware.**

1. Copy `bin/R8169M32.OS2` and `bin/R8169M32.NIF` to `\IBMCOM\MACS\`, and the
   files of `bin/firmware/` to `\IBMCOM\MACS\R8169\`.
2. In `CONFIG.SYS`, **replace** any `R8169.OS2` line with
   `DEVICE=C:\IBMCOM\MACS\R8169M32.OS2`, after OS2TCPIP's `PROTMAN.OS2`.
3. The `PROTOCOL.INI` section is the same, `[R8169_NIF]` with
   `DriverName = R8169$`.
4. Reboot.

`PROTOCOL.INI` keywords: `NETADDRESS`, `SPEED`, `MSI = 0`, `IRQ`, and
`FIRMWARE = 0` to load none. It takes no `DEVICE=` switches and does not
register with the Resource Manager.

For a second adapter, add the same `DEVICE=` line again. It loads as
`R81692$` and needs its own `PROTOCOL.INI` section with that `DriverName`.
This needs an OS2TCPIP `PROTMAN.OS2` newer than 1.0.0.19. The keyword
`INSTANCE = 1` to `9` picks a particular adapter.

Messages go to the stack's log: run `M32LOG`, and `echo x > R8169$` first to
add the driver's state and counters. (`type` prints nothing for this driver.)

Differences from the NDIS 2 driver: frames longer than 1514 bytes are dropped,
so full-size VLAN-tagged frames do not pass; delays spin and do not sleep, so
opening the adapter holds a CPU for a moment.

## Status and diagnostics

```
type \dev\r8169$
```

prints the chip and XID, interrupt mode, MAC address, link, firmware version,
frame and interrupt counters and the last driver message. Include it in any
report.

If the adapter does not work, try `MSI = 0` in the `[R8169_NIF]` section first.

## Limitations

- One adapter with the NDIS 2 driver.
- No checksum offload, TSO, RSS, jumbo frames, wake-on-LAN or LED control.
- Energy Efficient Ethernet is not advertised.
- PCIe ASPM is disabled.
- The SFP fibre variants (RTL8127ATF, RTL8116AF) are not supported.
- The extra PHY set-up done by the Linux `realtek` PHY driver is not replicated,
  nor is the RTL8125 short-PTP-frame padding quirk.

## Testing

```
tests/run.sh
```

compiles `src/rtl/` with gcc (address and undefined-behaviour sanitizers) and,
for every entry in the chip table, identifies, starts, exercises the TX and RX
rings and the TX watchdog, and stops against a mock register file, loading the
real firmware files. On the RTL8168ep/fp entries the DASH management handshake
times out because the mock has no management processor. The test shows nothing
about timing, DMA, interrupts or PHY behaviour.

The MAC32 glue has its own test, with a mock stack beside the mock NIC:

```
WATCOM=/path/to/open-watcom tests/run_mac32.sh
```

## Layout

| Path                       | Contents                                        |
|----------------------------|-------------------------------------------------|
| `src/rtl/`                 | chip code from Linux, and the portable driver   |
| `src/os2/`                 | NDIS 2 driver: init, NDIS, PCI/IRQ, memory      |
| `src/mac32/`               | MAC32 driver: glue, and the stack's template    |
| `tools/gen_hw.py`          | regenerates `src/rtl/r8169_hw.inc`              |
| `tests/`                   | host test                                       |
| `bin/`                     | built driver, NIF file and firmware             |

See [BUILD.md](BUILD.md) to build and [PROVENANCE.md](PROVENANCE.md) for where
each file comes from. License: GPL-2.0-only ([COPYING](COPYING)); the firmware
has its own licence, `bin/firmware/LICENSE.r8169`.
