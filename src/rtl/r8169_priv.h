/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * r8169_priv.h - the private state of one adapter, reduced from
 * struct rtl8169_private in upstream r8169_main.c to what this port uses.
 */
#ifndef R8169_PRIV_H
#define R8169_PRIV_H

#include "r8169.h"
#include "r8169_firmware.h"

#define RTL_W8(tp, reg, val8)	writeb((val8), tp->mmio_addr + (reg))
#define RTL_W16(tp, reg, val16)	writew((val16), tp->mmio_addr + (reg))
#define RTL_W32(tp, reg, val32)	writel((val32), tp->mmio_addr + (reg))
#define RTL_R8(tp, reg)		readb(tp->mmio_addr + (reg))
#define RTL_R16(tp, reg)	readw(tp->mmio_addr + (reg))
#define RTL_R32(tp, reg)	readl(tp->mmio_addr + (reg))

enum rtl_dash_type {
	RTL_DASH_NONE,
	RTL_DASH_DP,
	RTL_DASH_EP,
	RTL_DASH_25_BP,
};

struct rtl8169_private {
	u8 *mmio_addr;
	struct pci_dev *pci_dev;
	struct net_device *dev;
	struct phy_device *phydev;
	enum mac_version mac_version;
	enum rtl_dash_type dash_type;
	u16 cp_cmd;
	u16 tx_lpi_timer;
	u32 irq_mask;
	unsigned int num_rx_rings;          /* always 1 (no RSS)  */
	unsigned int irq_nvecs;             /* always 1 (no MSI-X) */
	raw_spinlock_t mac_ocp_lock;
	unsigned supports_gmii:1;
	unsigned aspm_manageable:1;         /* always 0: ASPM stays off */
	unsigned dash_enabled:1;
	const char *fw_name;
	struct rtl_fw *rtl_fw;
	u32 ocp_base;
};

#endif
