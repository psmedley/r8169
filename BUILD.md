# Building R8169.OS2

Needs Open Watcom 2.0. No OS/2 toolkit or DDK is required.

## Linux (cross build)

```
WATCOM=/path/to/open-watcom make -C src
```

The result is `src/R8169.OS2`, also copied to `bin/`.

## OS/2 / ArcaOS

```
cd src
build.cmd
```

or `wmake -f r8169.mak`.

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
