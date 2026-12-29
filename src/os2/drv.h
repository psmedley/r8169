/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * drv.h - interface between the files of the OS/2 layer.
 */
#ifndef R8169_DRV_H
#define R8169_DRV_H

#include "os2dd.h"
#include "r8169_net.h"

#define DRV_NAME      "R8169"
#define DRV_NIF       "R8169_NIF"
#define DRV_VERSION   "0.1.0"
#define UPSTREAM_VER  "Linux 7.4 r8169"
#define FW_DIR        "\\IBMCOM\\MACS\\R8169\\"
#define FW_MAX        0x10000UL

/* ---- os2/pci.c ---- */
extern struct pci_dev g_pcidev;
extern USHORT g_pci_bdf;
extern ULONG  g_bar_phys, g_bar_len;
extern UCHAR  g_pci_irq, g_msi, g_nomsi, g_norm, g_irq_force;
extern ULONG  g_irq_count, g_irq_other, g_tmr_ticks;

int    pci_find(void);
int    pci_setup(void);                   /* enable the device, locate BAR     */
void  *pci_map_bar(void);
void   rm_register(const char *adapter_name);
void   msi_init(void);
int    hook_init(void);
void   hook_arm(void);
int    irq_hook(void);
void   irq_unhook(void);

/* ---- os2/mem.c ---- */
extern USHORT g_ndis_rx_sel[4];
extern USHORT g_scr_tx_sel;

int    mem_init(void);                    /* selectors, rings and buffers      */
void   mem_get(struct r8169_mem *m);
void  *mem_alloc_fixed(ULONG size);
void  *phys_ioremap(ULONG phys, ULONG size);
void   phys_iounmap(void *va);

/* ---- os2/strat.c ---- */
ULONG  dd_ms(void);
int    drv_adapter_up(void);              /* task time; 0 = running            */
void   drv_update_statistics(void);
int    drv_diag(struct r8169_diag *d);
extern ULONG g_hook_runs;

/* ---- os2/dbg.c ---- */
USHORT dbg_read(ULONG phys, USHORT max_len, USHORT first);
const char *drv_chip_name(void);

#endif
