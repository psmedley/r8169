/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * linux_compat.h - the few Linux kernel names that the upstream r8169 sources
 * use, mapped onto the OS/2 driver (Open Watcom wcc386 -za99, no C runtime).
 * With -DR8169_HOSTTEST the same header builds with a host compiler against the
 * mock MMIO/PHY in tests/.
 */
#ifndef R8169_LINUX_COMPAT_H
#define R8169_LINUX_COMPAT_H

typedef unsigned char       u8;
typedef unsigned short      u16;
typedef unsigned int        u32;
typedef unsigned long long  u64;
typedef u16                 __le16;
typedef u32                 __le32;
typedef u64                 __le64;
typedef u32                 dma_addr_t;

#ifdef R8169_HOSTTEST
#include <stddef.h>
#include <stdbool.h>
#else
typedef unsigned int        size_t;
#define bool  _Bool
#define true  1
#define false 0
#ifndef NULL
#define NULL  0
#endif
#ifndef offsetof
#define offsetof(t, m)      ((size_t)&((t *)0)->m)
#endif
#endif
typedef char r8169_chk_bool_[((bool)0x80000000U == 1 && (bool)2 == 1) ? 1 : -1];

#define __iomem
#define __packed                    /* the build uses -zp1 */
#define __aligned(x)
#define fallthrough         do {} while (0)

#define BIT(n)              (1U << (n))
#define GENMASK(h, l)       ((0xFFFFFFFFU >> (31 - (h))) & (0xFFFFFFFFU << (l)))
#define FIELD_PREP(m, v)    (((u32)(v) * ((m) & (0U - (m)))) & (m))
#define ARRAY_SIZE(a)       (sizeof(a) / sizeof((a)[0]))
#define sizeof_field(t, f)  sizeof(((t *)0)->f)
#define SZ_1K               1024U
#define SZ_4K               4096U
#define SZ_16K              16384U

#define le32_to_cpu(x)      (x)
#define le16_to_cpu(x)      (x)
#define cpu_to_le32(x)      (x)

#define ENODEV              19
#define EINVAL              22
#define ETIMEDOUT           110

/* -- provided by the OS layer (os2/osl.c, or tests/ on the host) ------------ */
void   osl_udelay(u32 us);
void   osl_msleep(u32 ms);
u32    osl_pci_read(u32 off, u32 size);            /* config space, size 1/2/4 */
void   osl_pci_write(u32 off, u32 size, u32 val);

#define udelay(us)          osl_udelay(us)
#define msleep(ms)          osl_msleep(ms)
#define mdelay(ms)          osl_udelay((u32)(ms) * 1000U)
#define fsleep(us)          do { u32 us_ = (us); if (us_ > 1000U) osl_msleep((us_ + 999U) / 1000U); \
                                 else osl_udelay(us_); } while (0)

/* -- MMIO -------------------------------------------------------------------- */
#ifdef R8169_HOSTTEST
u8     mock_readb(const volatile void *a);
u16    mock_readw(const volatile void *a);
u32    mock_readl(const volatile void *a);
void   mock_writeb(u8 v, volatile void *a);
void   mock_writew(u16 v, volatile void *a);
void   mock_writel(u32 v, volatile void *a);
#define readb(a)            mock_readb(a)
#define readw(a)            mock_readw(a)
#define readl(a)            mock_readl(a)
#define writeb(v, a)        mock_writeb((u8)(v), (a))
#define writew(v, a)        mock_writew((u16)(v), (a))
#define writel(v, a)        mock_writel((u32)(v), (a))
#else
/*
 * Reads are pragma aux because Open Watcom drops a volatile access whose value
 * is unused, and the driver depends on such reads to flush posted PCI writes.
 */
extern u8  osl_readb(const volatile void *a);
extern u16 osl_readw(const volatile void *a);
extern u32 osl_readl(const volatile void *a);
#pragma aux osl_readb = "mov al,[edx]"  parm [edx] value [al];
#pragma aux osl_readw = "mov ax,[edx]"  parm [edx] value [ax];
#pragma aux osl_readl = "mov eax,[edx]" parm [edx] value [eax];
#define readb(a)            osl_readb(a)
#define readw(a)            osl_readw(a)
#define readl(a)            osl_readl(a)
#define writeb(v, a)        (*(volatile u8 *)(a) = (u8)(v))
#define writew(v, a)        (*(volatile u16 *)(a) = (u16)(v))
#define writel(v, a)        (*(volatile u32 *)(a) = (u32)(v))
#endif

static inline u32 get_unaligned_le16(const void *p)
{
	const u8 *b = (const u8 *)p;

	return b[0] | ((u32)b[1] << 8);
}

static inline u32 get_unaligned_le32(const void *p)
{
	return get_unaligned_le16(p) | (get_unaligned_le16((const u8 *)p + 2) << 16);
}

static inline void put_unaligned_le16(u32 v, void *p)
{
	u8 *b = (u8 *)p;

	b[0] = (u8)v;
	b[1] = (u8)(v >> 8);
}

static inline void put_unaligned_le32(u32 v, void *p)
{
	put_unaligned_le16(v, p);
	put_unaligned_le16(v >> 16, (u8 *)p + 2);
}

static inline u32 swab32(u32 v)
{
	return (v >> 24) | ((v >> 8) & 0xFF00U) | ((v << 8) & 0xFF0000U) | (v << 24);
}

static inline int ilog2(u32 v)
{
	int n = 0;

	while (v >>= 1)
		n++;
	return n;
}

/* -- locking: control paths are serialised by the caller --------------------- */
typedef struct { int unused; } raw_spinlock_t;
#define raw_spin_lock_irqsave(l, f)       ((void)(l), (f) = 0)
#define raw_spin_unlock_irqrestore(l, f)  ((void)(l), (void)(f))
#define raw_spin_lock_init(l)             ((void)(l))
#define READ_ONCE(x)        (x)

/* -- messages: no printf in the driver; the last one is kept for the status -- */
void   osl_log(const char *s);
#define netdev_err(dev, fmt, what, ...)   ((void)(dev), osl_log(what))
#define netdev_warn(dev, fmt, ...)        ((void)(dev), osl_log(fmt))
#define netdev_notice_once(dev, fmt, ...) ((void)(dev))
#define dev_err(dev, ...)                 ((void)(dev), osl_log("firmware: invalid contents"))
#define dev_warn(dev, ...)                ((void)(dev), osl_log("firmware: not loaded"))
#define net_ratelimit()     1
#define phydev_warn(dev, ...)             ((void)(dev), osl_log("PHY: unexpected value"))
#define WARN(c, ...)        (c)
#define WARN_ONCE(c, ...)   (c)

/* -- net_device / pci_dev: only the members the upstream code touches -------- */
struct device { int unused; };

struct net_device {
	u32 mtu;
};

struct pci_dev {
	u32 devfn;                  /* (device << 3) | function          */
	u32 cfg_size;               /* 256: only mechanism #1 is used    */
	u32 pcie_cap;               /* config offset of the PCIe cap, or 0 */
	u16 vendor, device;
	u16 subsystem_vendor, subsystem_device;
	u8  revision;
	struct device dev;
};

#define PCI_FUNC(devfn)                 ((devfn) & 7)
#define PCIBIOS_SUCCESSFUL              0
#define PCI_LATENCY_TIMER               0x0d
#define PCI_CACHE_LINE_SIZE             0x0c
#define PCI_EXP_DEVCTL                  0x08
#define PCI_EXP_DEVCTL_READRQ           0x7000
#define PCI_EXP_LNKCTL                  0x10
#define PCI_EXP_LNKCTL_ASPMC            0x0003
#define PCI_EXP_LNKCTL_CLKREQ_EN        0x0100
#define PCI_VENDOR_ID_REALTEK           0x10ec
#define PCI_VENDOR_ID_GIGABYTE          0x1458

static inline int pci_read_config_byte(struct pci_dev *d, int off, u8 *v)
{
	(void)d;
	*v = (u8)osl_pci_read((u32)off, 1);
	return PCIBIOS_SUCCESSFUL;
}

static inline int pci_write_config_byte(struct pci_dev *d, int off, u8 v)
{
	(void)d;
	osl_pci_write((u32)off, 1, v);
	return PCIBIOS_SUCCESSFUL;
}

static inline void pcie_capability_clear_and_set(struct pci_dev *d, int pos, u16 clear, u16 set)
{
	u32 v;

	if (!d->pcie_cap)
		return;
	v = osl_pci_read(d->pcie_cap + pos, 2);
	osl_pci_write(d->pcie_cap + pos, 2, (v & ~(u32)clear) | set);
}

#define pcie_capability_set_word(d, p, s)    pcie_capability_clear_and_set(d, p, 0, s)
#define pcie_capability_clear_word(d, p, c)  pcie_capability_clear_and_set(d, p, c, 0)
#define pci_is_pcie(d)                       ((d)->pcie_cap != 0)

static inline void pcie_set_readrq(struct pci_dev *d, int rq)
{
	pcie_capability_clear_and_set(d, PCI_EXP_DEVCTL, PCI_EXP_DEVCTL_READRQ,
				      (u16)((ilog2((u32)rq) - 7) << 12));
}

/* -- firmware ---------------------------------------------------------------- */
struct firmware {
	size_t size;
	const u8 *data;
};

int    firmware_request_nowarn(const struct firmware **fw, const char *name, struct device *dev);
void   release_firmware(const struct firmware *fw);

/* strscpy(dst_array, src) and strscpy(dst, src, size) */
static inline void osl_strscpy(char *d, const char *s, size_t n)
{
	size_t i;

	for (i = 0; i + 1 < n && s[i]; i++)
		d[i] = s[i];
	if (n)
		d[i] = 0;
}
#define STRSCPY_PICK(a, b, c, name, ...)  name
#define STRSCPY2(d, s)                    osl_strscpy(d, s, sizeof(d))
#define STRSCPY3(d, s, n)                 osl_strscpy(d, s, n)
#define strscpy(...)        STRSCPY_PICK(__VA_ARGS__, STRSCPY3, STRSCPY2, 0)(__VA_ARGS__)

/* -- MII / MDIO registers (standard values) ---------------------------------- */
#define MII_BMCR                0x00
#define MII_BMSR                0x01
#define MII_PHYSID1             0x02
#define MII_PHYSID2             0x03
#define MII_ADVERTISE           0x04
#define MII_LPA                 0x05
#define MII_CTRL1000            0x09
#define BMCR_RESET              0x8000
#define BMCR_ANENABLE           0x1000
#define BMCR_PDOWN              0x0800
#define BMCR_ANRESTART          0x0200
#define BMSR_LSTATUS            0x0004
#define ADVERTISE_CSMA          0x0001
#define ADVERTISE_10HALF        0x0020
#define ADVERTISE_10FULL        0x0040
#define ADVERTISE_100HALF       0x0080
#define ADVERTISE_100FULL       0x0100
#define ADVERTISE_PAUSE_CAP     0x0400
#define ADVERTISE_PAUSE_ASYM    0x0800
#define ADVERTISE_1000FULL      0x0200
#define ADVERTISE_1000HALF      0x0100
#define MDIO_MMD_AN             7
#define MDIO_MMD_VEND2          31
#define MDIO_AN_EEE_ADV         60
#define MDIO_STAT2              8

#define SPEED_10                10
#define SPEED_100               100
#define SPEED_1000              1000
#define SPEED_2500              2500
#define SPEED_5000              5000
#define SPEED_10000             10000

#define ETH_ALEN                6
#define ETH_HLEN                14
#define ETH_ZLEN                60
#define ETH_FCS_LEN             4
#define ETH_DATA_LEN            1500
#define VLAN_ETH_HLEN           18

/* -- PHY access (implemented in r8169_net.c on top of rtl_readphy/writephy) -- */
struct rtl8169_private;
struct phy_device {
	struct rtl8169_private *tp;
};

int  __phy_read(struct phy_device *p, u32 reg);
int  __phy_write(struct phy_device *p, u32 reg, u16 val);
int  __phy_modify(struct phy_device *p, u32 reg, u16 mask, u16 set);
int  __phy_write_mmd(struct phy_device *p, int dev, u32 reg, u16 val);
int  __phy_modify_mmd(struct phy_device *p, int dev, u32 reg, u16 mask, u16 set);
int  phy_select_page(struct phy_device *p, int page);
int  phy_restore_page(struct phy_device *p, int oldpage, int ret);
int  phy_read_paged(struct phy_device *p, int page, u32 reg);
int  phy_write_paged(struct phy_device *p, int page, u32 reg, u16 val);
int  phy_modify_paged(struct phy_device *p, int page, u32 reg, u16 mask, u16 set);

#define phy_read(p, r)              __phy_read(p, r)
#define phy_write(p, r, v)          __phy_write(p, r, v)
#define phy_modify(p, r, m, s)      __phy_modify(p, r, m, s)
#define phy_set_bits(p, r, b)       __phy_modify(p, r, 0, b)
#define phy_clear_bits(p, r, b)     __phy_modify(p, r, b, 0)
#define phy_write_mmd(p, d, r, v)   __phy_write_mmd(p, d, r, v)
#define phy_lock_mdio_bus(p)        ((void)(p))
#define phy_unlock_mdio_bus(p)      ((void)(p))

#endif
