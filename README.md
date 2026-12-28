# R8169.OS2 - Realtek PCI/PCIe Ethernet for OS/2 and ArcaOS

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

One adapter is supported: the first one found on the PCI bus.

## Installation

1. Copy `bin/R8169.OS2` to `\IBMCOM\MACS\` and `install/R8169.NIF` to
   `\IBMCOM\MACS\`.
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

## Status and diagnostics

```
type \dev\r8169$
```

prints the chip and XID, interrupt mode, MAC address, link, firmware version,
frame and interrupt counters and the last driver message. Include it in any
report.

If the adapter does not work, try `MSI = 0` in the `[R8169_NIF]` section first.

## Limitations

- One adapter.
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

## Layout

| Path                       | Contents                                        |
|----------------------------|-------------------------------------------------|
| `src/rtl/`                 | chip code from Linux, and the portable driver   |
| `src/os2/`                 | OS/2 layer: init, NDIS, PCI/IRQ, memory, status |
| `tools/gen_hw.py`          | regenerates `src/rtl/r8169_hw.inc`              |
| `tests/`                   | host test                                       |
| `bin/`                     | built driver and firmware                       |

See [BUILD.md](BUILD.md) to build and [PROVENANCE.md](PROVENANCE.md) for where
each file comes from. License: GPL-2.0-only ([COPYING](COPYING)); the firmware
has its own licence, `bin/firmware/LICENSE.r8169`.
