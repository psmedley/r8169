// SPDX-License-Identifier: GPL-2.0-only
/*
 * r8169_net.c - the OS independent part of the port that is written by hand:
 * PHY access for r8169_phy_config.c (in place of phylib), firmware hand-over,
 * descriptor rings, link handling and the up/down sequences.  It follows
 * r8169_main.c; the register level code it calls is in r8169_hw.inc, generated
 * from that file by tools/gen_hw.py.
 */
#include "r8169_priv.h"
#include "r8169_net.h"
#include "r8169_hw.inc"

static struct rtl8169_private g_tp;
static struct net_device      g_dev;
static struct pci_dev         g_pdev;
static struct phy_device      g_phy;
static struct rtl_fw          g_rtl_fw;
static struct firmware        g_fw_blob;

static struct r8169_mem    g_mem;
static struct r8169_stats  g_stats;
static const struct rtl_chip_info *g_chip;
static u32  g_xid;

static volatile u32 g_events;
static u32  g_cur_tx, g_dirty_tx, g_cur_rx;
static u32  g_running, g_link_speed, g_link_duplex, g_max_speed;
static u32  g_tx_stuck_since, g_tx_stuck_at;
static u32  g_need_reset;
static u32  g_rx_filter;
static u32  g_mc_filter[2];
static u32  g_mc_count;
static u8   g_mac[ETH_ALEN], g_perm_mac[ETH_ALEN];
static u8   g_vlan_frame[R8169_BUF_SIZE];
static const char *g_log = "";
static const char *g_first_log = "";
static u32 g_timeouts;

void osl_log(const char *s)
{
	const char *p;

	for (p = s; p[0] && p[1] && p[2] && p[3] && p[4]; p++)
		if (p[0] == '_' && p[1] == 'c' && p[2] == 'o' && p[3] == 'n' && p[4] == 'd') {
			g_timeouts++;
			if (!g_first_log[0])
				g_first_log = s;
			break;
		}
	g_log = s;
}

const char *r8169_last_log(void)
{
	return g_log;
}

/* ---- PHY access (the subset of phylib that r8169_phy_config.c uses) ------- */
int __phy_read(struct phy_device *p, u32 reg)
{
	return rtl_readphy(p->tp, reg);
}

int __phy_write(struct phy_device *p, u32 reg, u16 val)
{
	rtl_writephy(p->tp, reg, val);
	return 0;
}

int __phy_modify(struct phy_device *p, u32 reg, u16 mask, u16 set)
{
	int old = rtl_readphy(p->tp, reg);
	u16 val;

	if (old < 0)
		return old;
	val = (u16)((old & ~mask) | set);
	if (val != old)
		rtl_writephy(p->tp, reg, val);
	return 0;
}

int __phy_write_mmd(struct phy_device *p, int dev, u32 reg, u16 val)
{
	struct rtl8169_private *tp = p->tp;

	if (dev == MDIO_MMD_VEND2) {
		r8168_phy_ocp_write(tp, reg, val);
		return 0;
	}
	/* Clause 22 indirect access; on the OCP PHYs the EEE advertisement
	 * lives in vendor registers instead (see the realtek PHY driver).
	 */
	if (tp->mac_version >= RTL_GIGA_MAC_VER_40) {
		if (dev == MDIO_MMD_AN && reg == MDIO_AN_EEE_ADV)
			r8168_phy_ocp_write(tp, 0xa5d0, val);
		return 0;
	}
	rtl_writephy(tp, 0x1f, 0);
	rtl_writephy(tp, 0x0d, dev);
	rtl_writephy(tp, 0x0e, reg);
	rtl_writephy(tp, 0x0d, 0x4000 | dev);
	rtl_writephy(tp, 0x0e, val);
	return 0;
}

int __phy_modify_mmd(struct phy_device *p, int dev, u32 reg, u16 mask, u16 set)
{
	int old;

	if (dev != MDIO_MMD_VEND2)
		return -EINVAL;
	old = r8168_phy_ocp_read(p->tp, reg);
	if (old < 0)
		return old;
	r8168_phy_ocp_write(p->tp, reg, (u16)((old & ~mask) | set));
	return 0;
}

int phy_select_page(struct phy_device *p, int page)
{
	int old = rtl_readphy(p->tp, 0x1f);

	if (old >= 0)
		rtl_writephy(p->tp, 0x1f, page);
	return old;
}

int phy_restore_page(struct phy_device *p, int oldpage, int ret)
{
	if (oldpage >= 0)
		rtl_writephy(p->tp, 0x1f, oldpage);
	return ret < 0 ? ret : (oldpage < 0 ? oldpage : ret);
}

int phy_read_paged(struct phy_device *p, int page, u32 reg)
{
	int old = phy_select_page(p, page);
	int ret = old < 0 ? old : rtl_readphy(p->tp, reg);

	return phy_restore_page(p, old, ret);
}

int phy_write_paged(struct phy_device *p, int page, u32 reg, u16 val)
{
	int old = phy_select_page(p, page);

	if (old >= 0)
		rtl_writephy(p->tp, reg, val);
	return phy_restore_page(p, old, 0);
}

int phy_modify_paged(struct phy_device *p, int page, u32 reg, u16 mask, u16 set)
{
	int old = phy_select_page(p, page);
	int ret = old < 0 ? old : __phy_modify(p, reg, mask, set);

	return phy_restore_page(p, old, ret);
}

/* ---- firmware -------------------------------------------------------------- */
void r8169_set_fw(const u8 *data, u32 len)
{
	g_fw_blob.data = data;
	g_fw_blob.size = len;
}

int firmware_request_nowarn(const struct firmware **fw, const char *name, struct device *dev)
{
	(void)name; (void)dev;
	if (!g_fw_blob.size)
		return -ENODEV;
	*fw = &g_fw_blob;
	return 0;
}

void release_firmware(const struct firmware *fw)
{
	(void)fw;
}

static void rtl_request_firmware(struct rtl8169_private *tp)
{
	if (tp->rtl_fw || !tp->fw_name || !g_fw_blob.size)
		return;

	g_rtl_fw.phy_write = rtl_writephy;
	g_rtl_fw.phy_read = rtl_readphy;
	g_rtl_fw.mac_mcu_write = mac_mcu_write;
	g_rtl_fw.mac_mcu_read = mac_mcu_read;
	g_rtl_fw.fw_name = tp->fw_name;
	g_rtl_fw.dev = tp_to_dev(tp);

	if (!rtl_fw_request_firmware(&g_rtl_fw))
		tp->rtl_fw = &g_rtl_fw;
}

static void rtl_phy_wait_reset(struct rtl8169_private *tp)
{
	int i, val;

	for (i = 0; i < 12; i++) {
		val = rtl_readphy(tp, MII_BMCR);
		if (val >= 0 && !(val & BMCR_RESET))
			break;
		msleep(50);
	}
}

void r8169_apply_firmware(struct rtl8169_private *tp)
{
	if (tp->rtl_fw) {
		rtl_fw_write_firmware(tp, tp->rtl_fw);
		/* At least one firmware doesn't reset tp->ocp_base. */
		tp->ocp_base = OCP_STD_PHY_BASE;
		/* PHY soft reset may still be in progress */
		rtl_phy_wait_reset(tp);
	}
}

int r8169_fw_loaded(void)
{
	return g_tp.rtl_fw != NULL;
}

const char *r8169_fw_version(void)
{
	return g_tp.rtl_fw ? g_rtl_fw.version : "";
}

/* ---- MAC address and receive filter ---------------------------------------- */
static int mac_valid(const u8 *m)
{
	return !(m[0] & 1) && (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) != 0;
}

static void mac_copy(u8 *d, const u8 *s)
{
	int i;

	for (i = 0; i < ETH_ALEN; i++)
		d[i] = s[i];
}

static void rtl_init_mac_address(struct rtl8169_private *tp)
{
	u8 mac_addr[ETH_ALEN];
	int i;

	for (i = 0; i < ETH_ALEN; i++)
		mac_addr[i] = 0;
	rtl_read_mac_address(tp, mac_addr);
	if (!mac_valid(mac_addr))
		rtl_read_mac_from_reg(tp, mac_addr, MAC0);
	if (!mac_valid(mac_addr)) {
		u32 t = osl_ms();

		osl_log("no MAC address in the chip, using a local one");
		mac_addr[0] = 0x02;
		mac_addr[1] = 0xe0;
		mac_addr[2] = 0x4c;
		put_unaligned_le16(t, mac_addr + 3);
		mac_addr[5] = (u8)(t >> 16);
	}
	mac_copy(g_perm_mac, mac_addr);
}

/* ---- identification -------------------------------------------------------- */
static const struct {
	u16 vendor, device, subdevice;          /* subdevice 0xffff: any */
} g_ids[] = {
	{ 0x10ec, 0x2502, 0xffff }, { 0x10ec, 0x2600, 0xffff },
	{ 0x10ec, 0x8129, 0xffff }, { 0x10ec, 0x8136, 0xffff },
	{ 0x10ec, 0x8161, 0xffff }, { 0x10ec, 0x8162, 0xffff },
	{ 0x10ec, 0x8167, 0xffff }, { 0x10ec, 0x8168, 0xffff },
	{ 0x10ff, 0x8168, 0xffff }, { 0x10ec, 0x8169, 0xffff },
	{ 0x1186, 0x4300, 0xffff }, { 0x1186, 0x4302, 0xffff },
	{ 0x1259, 0xc107, 0xffff }, { 0x16ec, 0x0116, 0xffff },
	{ 0x1737, 0x1032, 0x0024 }, { 0x0001, 0x8168, 0x2410 },
	{ 0x10ec, 0x8125, 0xffff }, { 0x10ec, 0x8126, 0xffff },
	{ 0x10ec, 0x8127, 0xffff }, { 0x10ec, 0x3000, 0xffff },
	{ 0x10ec, 0x5000, 0xffff }, { 0x10ec, 0x0e10, 0xffff },
};

int r8169_match(u16 vendor, u16 device, u16 subvendor, u16 subdevice)
{
	size_t i;

	(void)subvendor;
	for (i = 0; i < ARRAY_SIZE(g_ids); i++)
		if (g_ids[i].vendor == vendor && g_ids[i].device == device &&
		    (g_ids[i].subdevice == 0xffff || g_ids[i].subdevice == subdevice))
			return 1;
	return 0;
}

const char *r8169_identify(const struct pci_dev *pdev, void *mmio)
{
	struct rtl8169_private *tp = &g_tp;
	u32 txconfig;

	g_pdev = *pdev;
	g_dev.mtu = ETH_DATA_LEN;
	g_phy.tp = tp;
	tp->mmio_addr = (u8 *)mmio;
	tp->pci_dev = &g_pdev;
	tp->dev = &g_dev;
	tp->phydev = &g_phy;
	tp->supports_gmii = g_pdev.device == 0x8136 ? 0 : 1;
	tp->ocp_base = OCP_STD_PHY_BASE;
	tp->num_rx_rings = 1;
	tp->irq_nvecs = 1;
	tp->aspm_manageable = 0;
	g_first_log = "";
	g_timeouts = 0;

	txconfig = RTL_R32(tp, TxConfig);
	if (txconfig == ~0U) {
		osl_log("PCI read failed (chip not answering)");
		return NULL;
	}
	g_xid = (txconfig >> 20) & 0xfcf;
	g_chip = rtl8169_get_chip_version(g_xid, tp->supports_gmii);
	if (g_chip->mac_version == RTL_GIGA_MAC_VER_EXTENDED) {
		g_xid = RTL_R32(tp, TX_CONFIG_V2);
		g_chip = rtl8169_get_extended_chip_version(g_xid);
	}
	if (g_chip->mac_version == RTL_GIGA_MAC_NONE) {
		osl_log("unknown chip XID");
		return NULL;
	}
	tp->mac_version = g_chip->mac_version;
	tp->fw_name = g_chip->fw_name;

	/* As at probe time upstream: quiet the chip left running by the BIOS
	 * or a boot ROM, before an interrupt handler is installed.
	 */
	rtl_init_rxcfg(tp);
	rtl8169_irq_mask_and_ack(tp);
	rtl_hw_initialize(tp);
	rtl_hw_reset(tp);
	rtl_init_mac_address(tp);
	mac_copy(g_mac, g_perm_mac);
	return g_chip->name;
}

u32 r8169_xid(void)
{
	return g_xid;
}

const char *r8169_fw_name(void)
{
	return g_tp.fw_name;
}

const u8 *r8169_perm_mac(void)
{
	return g_perm_mac;
}

const u8 *r8169_mac(void)
{
	return g_mac;
}

void r8169_set_mac(const u8 *mac)
{
	mac_copy(g_mac, mac);
	if (g_running)
		rtl_rar_set(&g_tp, g_mac);
}

static u32 ether_crc(const u8 *data)
{
	u32 crc = ~0U;
	int i, b;

	for (i = 0; i < ETH_ALEN; i++) {
		u8 c = data[i];

		for (b = 0; b < 8; b++, c >>= 1)
			crc = (crc << 1) ^ ((((crc >> 31) ^ c) & 1) ? 0x04c11db7U : 0U);
	}
	return crc;
}

static void rtl_set_rx_mode(struct rtl8169_private *tp)
{
	u32 rx_mode = 0;
	u32 mc_filter[2];
	u32 tmp;

	mc_filter[0] = g_mc_filter[0];
	mc_filter[1] = g_mc_filter[1];
	if (g_rx_filter & R8169_RX_DIRECTED) {
		rx_mode |= AcceptMyPhys;
		if (g_mc_count)
			rx_mode |= AcceptMulticast;
	}
	if (g_rx_filter & R8169_RX_BROADCAST)
		rx_mode |= AcceptBroadcast;

	if (g_rx_filter & R8169_RX_PROMISC) {
		rx_mode |= AcceptAllPhys | AcceptMyPhys | AcceptMulticast | AcceptBroadcast;
		mc_filter[0] = mc_filter[1] = 0xffffffff;
	} else if (tp->mac_version == RTL_GIGA_MAC_VER_35) {
		mc_filter[0] = mc_filter[1] = 0xffffffff;
	} else if (tp->mac_version > RTL_GIGA_MAC_VER_06) {
		tmp = mc_filter[0];
		mc_filter[0] = swab32(mc_filter[1]);
		mc_filter[1] = swab32(tmp);
	}

	RTL_W32(tp, MAR0 + 4, mc_filter[1]);
	RTL_W32(tp, MAR0 + 0, mc_filter[0]);

	tmp = RTL_R32(tp, RxConfig);
	RTL_W32(tp, RxConfig, (tmp & ~RX_CONFIG_ACCEPT_OK_MASK) | rx_mode);
}

void r8169_set_rx_filter(u32 filter, const u8 (*mc)[6], u32 mc_count)
{
	u32 i;

	g_rx_filter = filter;
	g_mc_count = mc_count;
	g_mc_filter[0] = g_mc_filter[1] = 0;
	for (i = 0; i < mc_count; i++) {
		u32 bit_nr = ether_crc(mc[i]) >> 26;

		g_mc_filter[bit_nr >> 5] |= BIT(bit_nr & 31);
	}
	if (g_running)
		rtl_set_rx_mode(&g_tp);
}

/* ---- descriptor rings ------------------------------------------------------ */
struct r8169_desc {                             /* TxDesc and RxDesc */
	volatile u32 opts1;
	volatile u32 opts2;
	volatile u32 addr_lo;
	volatile u32 addr_hi;
};

static struct r8169_desc *tx_desc(u32 i)
{
	return (struct r8169_desc *)g_mem.tx_ring + i;
}

static struct r8169_desc *rx_desc(u32 i)
{
	return (struct r8169_desc *)g_mem.rx_ring + i;
}

static u8 *tx_buf(u32 i)
{
	return g_mem.tx_chunk[i / R8169_BUFS_PER_CHUNK] + (i % R8169_BUFS_PER_CHUNK) * R8169_BUF_SIZE;
}

static u8 *rx_buf(u32 i)
{
	return g_mem.rx_chunk[i / R8169_BUFS_PER_CHUNK] + (i % R8169_BUFS_PER_CHUNK) * R8169_BUF_SIZE;
}

static void rx_give_back(u32 i)
{
	struct r8169_desc *d = rx_desc(i);
	u32 eor = i == R8169_NUM_RX - 1 ? (u32)RingEnd : 0;

	d->opts2 = 0;
	d->opts1 = (u32)DescOwn | eor | R8169_RX_BUF_SIZE;
}

static void rings_init(void)
{
	u32 i;

	for (i = 0; i < R8169_NUM_TX; i++) {
		struct r8169_desc *d = tx_desc(i);

		d->opts1 = 0;
		d->opts2 = 0;
		d->addr_lo = g_mem.tx_chunk_phys[i / R8169_BUFS_PER_CHUNK] +
			     (i % R8169_BUFS_PER_CHUNK) * R8169_BUF_SIZE;
		d->addr_hi = 0;
	}
	for (i = 0; i < R8169_NUM_RX; i++) {
		struct r8169_desc *d = rx_desc(i);

		d->addr_lo = g_mem.rx_chunk_phys[i / R8169_BUFS_PER_CHUNK] +
			     (i % R8169_BUFS_PER_CHUNK) * R8169_BUF_SIZE;
		d->addr_hi = 0;
		rx_give_back(i);
	}
	g_cur_tx = g_dirty_tx = g_cur_rx = 0;
	g_tx_stuck_since = 0;
}

void r8169_set_memory(const struct r8169_mem *m)
{
	g_mem = *m;
}

static void rtl8169_doorbell(struct rtl8169_private *tp)
{
	if (rtl_is_8125(tp))
		RTL_W16(tp, TxPoll_8125, BIT(0));
	else
		RTL_W8(tp, TxPoll, NPQ);
}

u8 *r8169_tx_reserve(void)
{
	if (!g_running || g_cur_tx - g_dirty_tx >= R8169_NUM_TX - 1) {
		if (g_running)
			g_stats.tx_full++;
		return NULL;
	}
	return tx_buf(g_cur_tx % R8169_NUM_TX);
}

void r8169_tx_commit(u32 len)
{
	u32 entry = g_cur_tx % R8169_NUM_TX;
	struct r8169_desc *d = tx_desc(entry);
	u32 opts1;

	if (!len || len > R8169_MAX_FRAME)
		return;
	if (len < ETH_ZLEN) {
		u8 *b = tx_buf(entry);

		while (len < ETH_ZLEN)
			b[len++] = 0;
	}
	opts1 = (u32)DescOwn | FirstFrag | LastFrag | len;
	if (entry == R8169_NUM_TX - 1)
		opts1 |= (u32)RingEnd;
	d->opts2 = 0;
	d->opts1 = opts1;
	g_cur_tx++;
	g_stats.tx_frames++;
	rtl8169_doorbell(&g_tp);
}

static void tx_reclaim(void)
{
	u32 before;

	osl_tx_lock();
	before = g_dirty_tx;
	while (g_dirty_tx != g_cur_tx) {
		if (tx_desc(g_dirty_tx % R8169_NUM_TX)->opts1 & (u32)DescOwn)
			break;
		g_dirty_tx++;
	}
	/* 8168 quirk: a TxPoll request may get lost, kick it again */
	if (before != g_dirty_tx && g_dirty_tx != g_cur_tx)
		rtl8169_doorbell(&g_tp);
	osl_tx_unlock();
}

/* Returns 1 if frames are left over that are worth another pass. */
static int rx_process(void)
{
	u32 budget;

	for (budget = 0; budget < 64; budget++) {
		u32 entry = g_cur_rx % R8169_NUM_RX;
		struct r8169_desc *d = rx_desc(entry);
		u32 status = d->opts1;
		u32 len;
		const u8 *frame;

		if (status & (u32)DescOwn)
			return 0;

		if (status & RxRES) {
			g_stats.rx_errors++;
			goto release;
		}
		len = status & GENMASK(13, 0);
		/* Fragments only happen for frames longer than a buffer. */
		if ((status & (FirstFrag | LastFrag)) != (FirstFrag | LastFrag) ||
		    len < ETH_HLEN + ETH_FCS_LEN || len > R8169_MAX_FRAME + 4 + ETH_FCS_LEN) {
			g_stats.rx_dropped++;
			goto release;
		}
		len -= ETH_FCS_LEN;
		frame = rx_buf(entry);

		if (d->opts2 & RxVlanTag) {             /* only RTL8110SC strips tags */
			u32 tci = d->opts2 & 0xffff;
			u32 i;

			for (i = 0; i < 12; i++)
				g_vlan_frame[i] = frame[i];
			g_vlan_frame[12] = 0x81;
			g_vlan_frame[13] = 0x00;
			g_vlan_frame[14] = (u8)tci;     /* the chip swaps the bytes */
			g_vlan_frame[15] = (u8)(tci >> 8);
			for (i = 12; i < len; i++)
				g_vlan_frame[i + 4] = frame[i];
			frame = g_vlan_frame;
			len += 4;
		}
		if (osl_rx(frame, len))
			return 0;                       /* indications off */
		g_stats.rx_frames++;
release:
		rx_give_back(entry);
		g_cur_rx++;
	}
	return 1;
}

/* ---- link ------------------------------------------------------------------ */
static void link_update(struct rtl8169_private *tp)
{
	u32 speed = 0, duplex = 0;
	u8 st = RTL_R8(tp, PHYstatus);

	if (st != 0xff && (st & LinkStatus)) {
		if (rtl_is_8125(tp)) {
			/* PHYSR: the PHYstatus bits cannot express more than 1G */
			int v = r8168_phy_ocp_read(tp, 0xa434);

			duplex = (v & BIT(3)) != 0;
			switch (v & 0x0630) {
			case 0x0000: speed = SPEED_10; break;
			case 0x0010: speed = SPEED_100; break;
			case 0x0020: speed = SPEED_1000; break;
			case 0x0200: speed = SPEED_10000; break;
			case 0x0210: speed = SPEED_2500; break;
			case 0x0220: speed = SPEED_5000; break;
			default: speed = SPEED_1000; break;
			}
		} else {
			duplex = (st & (_1000bpsF | FullDup)) != 0;
			speed = (st & _1000bpsF) ? SPEED_1000 :
				(st & _100bps) ? SPEED_100 : SPEED_10;
		}
	}
	if (speed == g_link_speed && duplex == g_link_duplex)
		return;
	g_link_speed = speed;
	g_link_duplex = duplex;
	if (speed) {
		rtl_link_chg_patch(tp, speed);
		rtl_enable_tx_lpi(tp, false);           /* EEE is not offered */
	}
}

u32 r8169_link_speed(void)
{
	return g_link_speed;
}

int r8169_full_duplex(void)
{
	return g_link_duplex;
}

/* ---- PHY bring-up (in place of phylib's init, resume, reset and autoneg) --- */
static void rtl8169_init_phy(struct rtl8169_private *tp)
{
	struct phy_device *phy = &g_phy;
	u16 adv, gig;

	/* The BIOS of some RTL8168d boards leaves another PHY page selected. */
	rtl_writephy(tp, 0x1f, 0);
	__phy_modify(phy, MII_BMCR, BMCR_PDOWN, 0);
	msleep(20);

	r8169_hw_phy_config(tp, phy, tp->mac_version);

	if (tp->mac_version <= RTL_GIGA_MAC_VER_06) {
		pci_write_config_byte(tp->pci_dev, PCI_LATENCY_TIMER, 0x40);
		pci_write_config_byte(tp->pci_dev, PCI_CACHE_LINE_SIZE, 0x08);
		/* set undocumented MAC Reg C+CR Offset 0x82h */
		RTL_W8(tp, 0x82, 0x01);
	}
	if (tp->mac_version == RTL_GIGA_MAC_VER_05 &&
	    tp->pci_dev->subsystem_vendor == PCI_VENDOR_ID_GIGABYTE &&
	    tp->pci_dev->subsystem_device == 0xe000)
		phy_write_paged(phy, 0x0001, 0x10, 0xf01b);

	rtl_writephy(tp, 0x1f, 0);
	__phy_modify(phy, MII_BMCR, 0, BMCR_RESET);
	rtl_phy_wait_reset(tp);

	/* Energy Efficient Ethernet: advertise nothing. */
	if (tp->mac_version >= RTL_GIGA_MAC_VER_40) {
		r8168_phy_ocp_write(tp, 0xa5d0, 0);
		if (rtl_is_8125(tp))
			r8168_phy_ocp_write(tp, 0xa6d4, 0);
	} else if (rtl_supports_eee(tp)) {
		__phy_write_mmd(phy, MDIO_MMD_AN, MDIO_AN_EEE_ADV, 0);
	}

	rtl_writephy(tp, 0x1f, 0);
	adv = ADVERTISE_CSMA | ADVERTISE_10HALF | ADVERTISE_10FULL |
	      ADVERTISE_PAUSE_CAP | ADVERTISE_PAUSE_ASYM;
	if (g_max_speed >= SPEED_100)
		adv |= ADVERTISE_100HALF | ADVERTISE_100FULL;
	__phy_write(phy, MII_ADVERTISE, adv);
	if (tp->supports_gmii) {
		gig = g_max_speed >= SPEED_1000 ? ADVERTISE_1000FULL : 0;
		__phy_modify(phy, MII_CTRL1000,
			     ADVERTISE_1000FULL | ADVERTISE_1000HALF, gig);
	}
	if (rtl_is_8125(tp)) {
		u16 multi = 0;

		if (g_max_speed >= SPEED_2500)
			multi |= 0x0080;
		if (g_max_speed >= SPEED_5000 && tp->mac_version >= RTL_GIGA_MAC_VER_70)
			multi |= 0x0100;
		if (g_max_speed >= SPEED_10000 && tp->mac_version >= RTL_GIGA_MAC_VER_80)
			multi |= 0x1000;
		__phy_modify_mmd(phy, MDIO_MMD_VEND2, 0xa5d4, 0x1180, multi);
	}
	__phy_modify(phy, MII_BMCR, BMCR_PDOWN, BMCR_ANENABLE | BMCR_ANRESTART);
}

/* ---- up and down ----------------------------------------------------------- */
static void rtl_hw_start(struct rtl8169_private *tp)
{
	u32 rx_config;

	rtl_unlock_config_regs(tp);
	/* disable aspm and clock request before ephy access */
	rtl_hw_aspm_clkreq_enable(tp, false);
	RTL_W16(tp, CPlusCmd, tp->cp_cmd);

	rtl_set_eee_txidle_timer(tp);

	if (tp->mac_version <= RTL_GIGA_MAC_VER_06)
		rtl_hw_start_8169(tp);
	else if (rtl_is_8125(tp))
		rtl_hw_start_8125(tp);
	else
		rtl_hw_start_8168(tp);

	rtl_enable_exit_l1(tp);
	rtl_hw_aspm_clkreq_enable(tp, true);
	rtl_set_rx_max_size(tp);

	/* High before low: see the comment in upstream r8169_main.c */
	RTL_W32(tp, TxDescStartAddrHigh, 0);
	RTL_W32(tp, TxDescStartAddrLow, g_mem.tx_ring_phys);
	RTL_W32(tp, RxDescAddrHigh, 0);
	RTL_W32(tp, RxDescAddrLow, g_mem.rx_ring_phys);
	if (rtl_is_8125(tp))
		RTL_W32(tp, RSS_CTRL_8125, 0x00);
	rtl_lock_config_regs(tp);

	rtl_jumbo_config(tp);

	/* Initially a 10 us delay. Turned it into a PCI commit. - FR */
	rtl_pci_commit(tp);

	RTL_W8(tp, ChipCmd, CmdTxEnb | CmdRxEnb);
	rtl_init_rxcfg(tp);
	rtl_set_tx_config_registers(tp);

	/* no error frames; VLAN tags stay in the frame */
	rx_config = RTL_R32(tp, RxConfig) & ~RX_CONFIG_ACCEPT_ERR_MASK;
	if (rtl_is_8125(tp))
		rx_config &= ~RX_VLAN_8125;
	RTL_W32(tp, RxConfig, rx_config);

	rtl_set_rx_mode(tp);
	rtl_irq_enable(tp);
}

/* rtl8169_cleanup() of upstream: stop DMA and reset the MAC. */
static void rtl_hw_stop(struct rtl8169_private *tp)
{
	rtl8169_irq_mask_and_ack(tp);
	rtl_rx_close(tp);

	switch (tp->mac_version) {
	case RTL_GIGA_MAC_VER_28:
	case RTL_GIGA_MAC_VER_31:
		rtl_loop_wait_low(tp, &rtl_npq_cond, 20, 2000);
		break;
	case RTL_GIGA_MAC_VER_34:
	case RTL_GIGA_MAC_VER_35:
	case RTL_GIGA_MAC_VER_36:
	case RTL_GIGA_MAC_VER_37:
	case RTL_GIGA_MAC_VER_38:
		RTL_W8(tp, ChipCmd, RTL_R8(tp, ChipCmd) | StopReq);
		rtl_loop_wait_high(tp, &rtl_txcfg_empty_cond, 100, 666);
		break;
	default:
		if (tp->mac_version >= RTL_GIGA_MAC_VER_40) {
			rtl_enable_rxdvgate(tp);
			fsleep(2000);
		} else {
			RTL_W8(tp, ChipCmd, RTL_R8(tp, ChipCmd) | StopReq);
			fsleep(100);
		}
		break;
	}
	rtl_hw_reset(tp);
}

int r8169_start(const u8 *mac_override, u32 max_speed)
{
	struct rtl8169_private *tp = &g_tp;

	if (g_running)
		return 0;
	if (!g_chip || g_chip->mac_version == RTL_GIGA_MAC_NONE || !g_mem.tx_ring)
		return -ENODEV;
	g_max_speed = max_speed ? max_speed : SPEED_10000;

	tp->dash_type = rtl_get_dash_type(tp);
	tp->dash_enabled = rtl_dash_is_enabled(tp);

	/* RTL8110SC needs VLAN stripping on (interrupts stall otherwise). */
	tp->cp_cmd = RTL_R16(tp, CPlusCmd) & CPCMD_MASK;
	tp->cp_cmd &= ~(RxChkSum | RxVlan);
	if (tp->mac_version == RTL_GIGA_MAC_VER_05)
		tp->cp_cmd |= RxVlan;

	rtl_init_rxcfg(tp);
	rtl8169_irq_mask_and_ack(tp);
	rtl_hw_initialize(tp);
	rtl_hw_reset(tp);

	mac_copy(g_mac, mac_override ? mac_override : g_perm_mac);
	rtl_rar_set(tp, g_mac);

	rtl_set_d3_pll_down(tp, !tp->dash_enabled);

	tp->irq_mask = RxOK | RxErr | TxOK | TxErr | LinkChg;
	if (tp->mac_version <= RTL_GIGA_MAC_VER_06)
		tp->irq_mask |= SYSErr | RxFIFOOver;

	rtl_request_firmware(tp);
	if (tp->dash_type != RTL_DASH_NONE)
		rtl8168_driver_start(tp);

	rtl8169_init_phy(tp);

	g_link_speed = 0;
	g_link_duplex = 0;
	g_events = 0;
	g_need_reset = 0;
	rings_init();
	g_running = 1;
	rtl_hw_start(tp);
	return 0;
}

void r8169_stop(void)
{
	struct rtl8169_private *tp = &g_tp;

	if (!g_running)
		return;
	g_running = 0;
	rtl_hw_stop(tp);
	rtl_disable_exit_l1(tp);
	if (tp->dash_type != RTL_DASH_NONE)
		rtl8168_driver_stop(tp);
	g_link_speed = 0;
}

int r8169_running(void)
{
	return g_running;
}

static void r8169_restart(struct rtl8169_private *tp)
{
	g_stats.tx_resets++;
	osl_tx_lock();
	g_running = 0;                  /* keeps r8169_tx_reserve() away */
	osl_tx_unlock();
	rtl_hw_stop(tp);
	rings_init();
	g_running = 1;
	rtl_hw_start(tp);
}

/* ---- interrupt, service and watchdog --------------------------------------- */
int r8169_irq(void)
{
	struct rtl8169_private *tp = &g_tp;
	u32 status;

	if (!g_running)
		return 0;
	status = rtl_get_events(tp);
	if ((status & 0xffff) == 0xffff || !(status & tp->irq_mask))
		return 0;
	rtl_irq_disable(tp);
	rtl_ack_events(tp, status);
	osl_or_events(&g_events, status);
	return 1;
}

int r8169_service(void)
{
	struct rtl8169_private *tp = &g_tp;
	u32 status;
	int more;

	if (!g_running)
		return 0;
	/* also pick up events when called without an interrupt (polling) */
	status = rtl_get_events(tp);
	if ((status & 0xffff) != 0xffff && status) {
		rtl_ack_events(tp, status);
	} else {
		status = 0;
	}
	status |= osl_take_events(&g_events);

	if ((status & SYSErr) && tp->mac_version <= RTL_GIGA_MAC_VER_06) {
		g_stats.sys_errors++;
		g_need_reset = 1;
	}
	if (g_need_reset) {
		g_need_reset = 0;
		r8169_restart(tp);
		return 0;
	}
	if (status & LinkChg)
		link_update(tp);
	tx_reclaim();
	more = rx_process();
	if (!more)
		rtl_irq_enable(tp);
	return more;
}

void r8169_tick(void)
{
	struct rtl8169_private *tp = &g_tp;
	u32 now;

	if (!g_running)
		return;
	link_update(tp);
	tx_reclaim();

	now = osl_ms();
	if (g_link_speed && g_cur_tx != g_dirty_tx) {
		if (!g_tx_stuck_since || g_tx_stuck_at != g_dirty_tx) {
			g_tx_stuck_since = now | 1;
			g_tx_stuck_at = g_dirty_tx;
		} else if (now - g_tx_stuck_since > 5000) {
			g_tx_stuck_since = 0;
			g_need_reset = 1;
		}
	} else {
		g_tx_stuck_since = 0;
	}
}

const struct r8169_stats *r8169_get_stats(void)
{
	return &g_stats;
}

void r8169_get_diag(struct r8169_diag *d)
{
	struct rtl8169_private *tp = &g_tp;
	u32 i, cur, dirty;

	d->pci_id = osl_pci_read(0x00, 4);
	d->pci_cmd = osl_pci_read(0x04, 2);
	d->pci_pm = d->pci_lnksta = d->pci_devsta = 0;
	if (osl_pci_read(0x06, 2) & 0x10) {
		u32 cap = osl_pci_read(0x34, 1) & 0xfc;

		for (i = 0; cap && i < 48; i++) {
			if (osl_pci_read(cap, 1) == 0x01)
				d->pci_pm = osl_pci_read(cap + 4, 2);
			cap = osl_pci_read(cap + 1, 1) & 0xfc;
		}
	}
	if (tp->pci_dev->pcie_cap) {
		d->pci_devsta = osl_pci_read(tp->pci_dev->pcie_cap + 0x0a, 2);
		d->pci_lnksta = osl_pci_read(tp->pci_dev->pcie_cap + 0x12, 2);
	}
	d->timeouts = g_timeouts;
	d->first_log = g_first_log;
	dirty = g_dirty_tx;
	cur = g_cur_tx;
	d->tx_queued = cur - dirty;
	d->tx_owned = 0;
	for (i = dirty; i != cur; i++)
		if (tx_desc(i % R8169_NUM_TX)->opts1 & (u32)DescOwn)
			d->tx_owned++;
	d->phystatus = RTL_R8(tp, PHYstatus);
	d->chipcmd = RTL_R8(tp, ChipCmd);
	d->intr_mask = rtl_is_8125(tp) ? RTL_R32(tp, IntrMask_8125) : RTL_R16(tp, IntrMask);
	d->intr_status = rtl_get_events(tp);
	rtl_writephy(tp, 0x1f, 0);
	d->bmcr = rtl_readphy(tp, MII_BMCR) & 0xffff;
	(void)rtl_readphy(tp, MII_BMSR);                 /* link bit is latched */
	d->bmsr = rtl_readphy(tp, MII_BMSR) & 0xffff;
	d->advertise = rtl_readphy(tp, MII_ADVERTISE) & 0xffff;
	d->lpa = rtl_readphy(tp, MII_LPA) & 0xffff;
	d->ctrl1000 = rtl_readphy(tp, MII_CTRL1000) & 0xffff;
	d->stat1000 = rtl_readphy(tp, 0x0a) & 0xffff;
}
