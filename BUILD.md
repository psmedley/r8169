# Building R8169.OS2

Needs Open Watcom 2.0. No OS/2 toolkit or DDK is required.

## Linux (cross build)

```
WATCOM=/path/to/open-watcom make -C src
```

The result is `src/R8169.OS2`.

## OS/2 / ArcaOS

```
cd src
wmake -f r8169.mak
```

## The MAC32 driver

Needs Open Watcom 2.0, [JWasm](https://github.com/Baron-von-Riedesel/JWasm) (the
template does not assemble with `wasm`) and
[JWlink](https://github.com/Baron-von-Riedesel/JWlink) (or Open Watcom's
`wlink`), in the `PATH`.

```
cd src/mac32
wmake
```

This makes `r8169m32.os2`; copy it to `bin/R8169M32.OS2`. `wmake JWLINK=wlink`
also links, and gave an identical file here.

On OS/2 / ArcaOS, `src\build.cmd` builds `src\R8169M32.OS2` directly using
`jwasm`, `wcc386`, and `wlink` (or `%JWLINK%` if set).

## Taking a newer r8169 from Linux

Replace `r8169.h`, `r8169_phy_config.c` and `r8169_firmware.[ch]` in `src/rtl/`
with the new upstream files, then regenerate the hardware code:

```
python3 tools/gen_hw.py /path/to/linux/drivers/net/ethernet/realtek/r8169_main.c
```

Check `r8169_net.c` against the new `r8169_main.c` by hand (ID table,
identification, start/stop sequences, PHY set-up), rebuild and run
`tests/run.sh`.

Open Watcom drops a `volatile` read whose value is not used, so MMIO reads must
go through `readb`/`readw`/`readl` in `compat/linux_compat.h`.
