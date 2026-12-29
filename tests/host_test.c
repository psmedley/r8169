/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * host_test.c - runs rtl/ on a Linux host against a mock NIC: every chip in
 * the table is identified, started and stopped, the TX and RX rings are cycled
 * and the chip firmware files are parsed and applied.
 *
 * It checks the logic of the port, not the hardware: the mock only completes
 * the handshakes the driver waits for.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/rtl/r8169_net.c"

/* ---- mock registers -------------------------------------------------------- */
static u8  regs[0x10000];
static u16 mac_ocp[0x10000], phy_ocp[0x10000], phy_pages[0x10000][32];
static u32 mock_xid_reg, mock_ms;
static unsigned long phy_writes, doorbells;
static char failed[4096];
static int failures;

#define CHECK(c) do { if (!(c)) { failures++; \
	printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static u32 off(const volatile void *a) { return (u32)((const u8 *)a - regs); }
static u32 rd32(u32 o) { u32 v; memcpy(&v, regs + o, 4); return v; }
static void wr32(u32 o, u32 v) { memcpy(regs + o, &v, 4); }

u8 mock_readb(const volatile void *a)
{
	u32 o = off(a);

	if (o == 0xd3)                          /* MCU: list ready, FIFOs empty */
		return regs[o] | 0x32;
	return regs[o];
}

u16 mock_readw(const volatile void *a)
{
	u32 o = off(a);
	u16 v;

	memcpy(&v, regs + o, 2);
	if (o == 0xe2)
		v |= 0x0103;
	return v;
}

u32 mock_readl(const volatile void *a)
{
	u32 o = off(a);

	if (o == 0x40)                          /* TxConfig: XID and "TX empty" */
		return mock_xid_reg | (1U << 11);
	return rd32(o);
}

void mock_writeb(u8 v, volatile void *a)
{
	u32 o = off(a);

	if (o == 0x37)
		v &= ~0x10;                     /* reset completes at once */
	if (o == 0x38 && (v & 0x40)) {
		doorbells++;
		v &= ~0x40;
	}
	regs[o] = v;
}

void mock_writew(u16 v, volatile void *a)
{
	u32 o = off(a);

	if (o == 0x90)
		doorbells++;
	memcpy(regs + o, &v, 2);
}

static u32 handshake(u32 v)             /* write: flag clears; read: flag sets */
{
	return (v & 0x80000000U) ? v & 0x7fffffffU : v | 0x80000000U;
}

void mock_writel(u32 v, volatile void *a)
{
	u32 o = off(a);
	static u32 page;

	switch (o) {
	case 0x60: {                            /* PHYAR */
		u32 reg = (v >> 16) & 0x1f;

		if (v & 0x80000000U) {
			phy_writes++;
			if (reg == 0x1f)
				page = v & 0xffff;
			else
				phy_pages[page][reg] = reg == 0 ? (v & ~0x8000U) : v;
			wr32(o, v & 0x7fffffffU);
		} else {
			wr32(o, 0x80000000U | (v & 0x001f0000U) | phy_pages[page][reg]);
		}
		return;
	}
	case 0xb0: {                            /* MAC OCP */
		u32 reg = (v & 0x7fff0000U) >> 15;

		if (v & 0x80000000U)
			mac_ocp[reg] = (u16)v;
		else
			wr32(o, mac_ocp[reg]);
		return;
	}
	case 0xb8: {                            /* PHY OCP */
		u32 reg = (v & 0x7fff0000U) >> 15;

		if (v & 0x80000000U) {
			phy_writes++;
			phy_ocp[reg] = reg == 0xa400 ? (u16)(v & ~0x8000U) : (u16)v;
			wr32(o, v & 0x7fffffffU);
		} else {
			wr32(o, 0x80000000U | phy_ocp[reg]);
		}
		return;
	}
	case 0x68: case 0x74: case 0x80: case 0xb4: case 0xdc:
		wr32(o, handshake(v));
		return;
	default:
		wr32(o, v);
	}
}

/* ---- OS services ----------------------------------------------------------- */
void osl_udelay(u32 us) { (void)us; }
void osl_msleep(u32 ms) { mock_ms += ms; }
u32 osl_ms(void) { return mock_ms; }
void osl_tx_lock(void) { }
void osl_tx_unlock(void) { }
u32 osl_take_events(volatile u32 *p) { u32 v = *p; *p = 0; return v; }
void osl_or_events(volatile u32 *p, u32 v) { *p |= v; }

static u8 cfg[256];

u32 osl_pci_read(u32 o, u32 size)
{
	u32 v = 0;

	memcpy(&v, cfg + o, size);
	return v;
}

void osl_pci_write(u32 o, u32 size, u32 val) { memcpy(cfg + o, &val, size); }

/* rtl_loop_wait() reports the name of a condition that timed out */
static void note_log(void)
{
	const char *s = r8169_last_log();

	if (strstr(s, "_cond") && !strstr(failed, s)) {
		strcat(failed, s);
		strcat(failed, " ");
	}
}

static int rx_off;
static u32 rx_count, rx_len;
static u8 rx_frame[2048];

int osl_rx(const u8 *frame, u32 len)
{
	if (rx_off)
		return 1;
	rx_count++;
	rx_len = len;
	memcpy(rx_frame, frame, len);
	return 0;
}

/* ---- the NIC side of the rings --------------------------------------------- */
static struct r8169_mem mem;

static void alloc_mem(void)
{
	int i;

	mem.tx_ring = (void *)(((size_t)malloc(4096 + 256) + 255) & ~(size_t)255);
	mem.rx_ring = (void *)(((size_t)malloc(4096 + 256) + 255) & ~(size_t)255);
	mem.tx_ring_phys = 0x100000;
	mem.rx_ring_phys = 0x101000;
	for (i = 0; i < R8169_NUM_CHUNKS; i++) {
		mem.tx_chunk[i] = malloc(R8169_CHUNK_SIZE);
		mem.rx_chunk[i] = malloc(R8169_CHUNK_SIZE);
		mem.tx_chunk_phys[i] = 0x1000000 + i * R8169_CHUNK_SIZE;
		mem.rx_chunk_phys[i] = 0x2000000 + i * R8169_CHUNK_SIZE;
	}
}

static void nic_receive(u32 *nic_next, u32 len, u32 flags)
{
	struct r8169_desc *d = (struct r8169_desc *)mem.rx_ring + *nic_next % 256;
	u32 i = *nic_next % 256;
	u8 *b = mem.rx_chunk[i / 32] + (i % 32) * 2048;
	u32 k;

	CHECK(d->opts1 & (u32)DescOwn);
	CHECK((d->opts1 & 0x3fff) == 2048 - 1);
	CHECK(d->addr_lo == mem.rx_chunk_phys[i / 32] + (i % 32) * 2048);
	CHECK(!!(d->opts1 & (u32)RingEnd) == (i == 255));
	for (k = 0; k < len && k < 2048; k++)
		b[k] = (u8)(k + *nic_next);
	d->opts2 = 0;
	d->opts1 = (d->opts1 & (u32)RingEnd) | flags | (len + 4);
	(*nic_next)++;
}

static void test_rings(void)
{
	u32 i, nic = 0, sent = 0, done = 0;
	const u32 whole = (u32)FirstFrag | (u32)LastFrag;

	rx_count = 0;
	for (i = 0; i < 1000; i++) {
		nic_receive(&nic, 60 + i % 1455, whole);
		r8169_service();
		CHECK(rx_count == i + 1);
		CHECK(rx_len == 60 + i % 1455);
		CHECK(rx_frame[1] == (u8)(1 + i));
	}
	/* error, fragment and oversized frames are dropped */
	nic_receive(&nic, 100, whole | RxRES);
	nic_receive(&nic, 100, (u32)FirstFrag);
	nic_receive(&nic, 1600, whole);
	r8169_service();
	CHECK(rx_count == 1000);
	/* indications off: frames stay in the ring and arrive later, in order */
	rx_off = 1;
	for (i = 0; i < 200; i++)
		nic_receive(&nic, 64, whole);
	while (r8169_service())
		;
	CHECK(rx_count == 1000);
	rx_off = 0;
	while (r8169_service())
		;
	CHECK(rx_count == 1200);

	/* transmit: fill the ring, complete it, repeat */
	doorbells = 0;
	for (i = 0; i < 5; i++) {
		u32 n = 0;
		u8 *b;

		while ((b = r8169_tx_reserve()) != NULL) {
			memset(b, 0xaa, 30);
			r8169_tx_commit(30);
			n++;
			sent++;
		}
		CHECK(n == R8169_NUM_TX - 1);
		while (done != sent) {
			struct r8169_desc *d = (struct r8169_desc *)mem.tx_ring + done % 256;
			u32 e = done % 256;
			u8 *p = mem.tx_chunk[e / 32] + (e % 32) * 2048;

			CHECK(d->opts1 & (u32)DescOwn);
			CHECK((d->opts1 & whole) == whole);
			CHECK((d->opts1 & 0xffff) == 60);       /* padded */
			CHECK(p[29] == 0xaa && p[30] == 0 && p[59] == 0);
			CHECK(!!(d->opts1 & (u32)RingEnd) == (e == 255));
			d->opts1 &= ~(u32)DescOwn;
			done++;
		}
		r8169_service();
	}
	CHECK(doorbells >= sent);
}

static void test_watchdog(void)
{
	u32 resets = r8169_get_stats()->tx_resets;
	int i;

	regs[0x6c] = 0x02 | 0x10;               /* link up, 1000 */
	phy_ocp[0xa434] = 0x0020 | 0x08;
	if (r8169_tx_reserve())
		r8169_tx_commit(100);
	for (i = 0; i < 12; i++) {
		mock_ms += 1000;
		r8169_tick();
	}
	r8169_service();
	CHECK(r8169_get_stats()->tx_resets == resets + 1);
	CHECK(r8169_running());
	CHECK(r8169_link_speed() == 1000);
}

/* ---- one chip --------------------------------------------------------------- */
static u8 *fw_data;
static u32 fw_len;

static void load_fw_file(const char *dir, const char *name)
{
	char path[512];
	FILE *f;

	free(fw_data);
	fw_data = NULL;
	fw_len = 0;
	if (!name || !dir)
		return;
	snprintf(path, sizeof(path), "%s/%s", dir, strrchr(name, '/') + 1);
	f = fopen(path, "rb");
	if (!f) {
		printf("FAIL missing firmware %s\n", path);
		failures++;
		return;
	}
	fw_data = malloc(0x10000);
	fw_len = (u32)fread(fw_data, 1, 0x10000, f);
	fclose(f);
}

static void reset_world(u32 xid, u16 device)
{
	struct pci_dev pdev;

	memset(regs, 0, sizeof(regs));
	memset(mac_ocp, 0, sizeof(mac_ocp));
	memset(phy_ocp, 0, sizeof(phy_ocp));
	memset(phy_pages, 0, sizeof(phy_pages));
	memset(cfg, 0, sizeof(cfg));
	memcpy(regs, "\x00\xe0\x4c\x11\x22\x33", 6);
	memcpy(regs + 0x19e0, "\x00\xe0\x4c\x11\x22\x33", 6);
	mock_xid_reg = xid << 20;
	g_running = 0;
	g_tp.rtl_fw = NULL;
	r8169_set_fw(NULL, 0);

	memset(&pdev, 0, sizeof(pdev));
	pdev.vendor = 0x10ec;
	pdev.device = device;
	pdev.cfg_size = 256;
	pdev.pcie_cap = 0x70;
	CHECK(r8169_identify(&pdev, regs) != NULL);
}

static void test_chip(const char *name, u32 xid, u16 device, const char *fwdir)
{
	static const u8 mc[1][6] = { { 0x01, 0x00, 0x5e, 0x00, 0x00, 0x01 } };
	unsigned long writes;
	u32 rxcfg;

	failed[0] = 0;
	osl_log("");
	reset_world(xid, device);
	load_fw_file(fwdir, r8169_fw_name());
	if (fw_len)
		r8169_set_fw(fw_data, fw_len);
	r8169_set_memory(&mem);
	writes = phy_writes;
	CHECK(r8169_start(NULL, 0) == 0);
	note_log();
	CHECK(r8169_running());
	CHECK(mac_valid(r8169_mac()));
	CHECK(r8169_fw_loaded() == (fw_len != 0));
	CHECK(phy_writes > writes);
	CHECK(rd32(0x20) == mem.tx_ring_phys && rd32(0xe4) == mem.rx_ring_phys);
	CHECK((regs[0x37] & 0x0c) == 0x0c);
	CHECK(*(u16 *)(regs + 0xda) == 2048);

	r8169_set_rx_filter(R8169_RX_DIRECTED | R8169_RX_BROADCAST, mc, 1);
	rxcfg = rd32(0x44);
	CHECK((rxcfg & 0x3f) == (AcceptMyPhys | AcceptMulticast | AcceptBroadcast));
	CHECK(rd32(8) | rd32(12));
	r8169_set_rx_filter(0, mc, 0);
	CHECK((rd32(0x44) & 0x3f) == 0);

	test_rings();
	test_watchdog();
	{
		struct r8169_diag d;

		r8169_get_diag(&d);
		CHECK(d.phystatus == 0x12 && d.tx_queued == 0 && d.tx_owned == 0);
		if (r8169_tx_reserve())
			r8169_tx_commit(60);
		r8169_get_diag(&d);
		CHECK(d.tx_queued == 1 && d.tx_owned == 1);
		CHECK((d.timeouts != 0) == (d.first_log[0] != 0));
	}
	note_log();
	r8169_stop();
	CHECK(!r8169_running());
	note_log();

	printf("%-18s XID %03x fw %-22s %s%s\n", name, xid,
	       fw_len ? strrchr(r8169_fw_name(), '/') + 1 : "-",
	       failed[0] ? "timeouts: " : "ok", failed);
	/* only the DASH management handshake has nobody to answer it here */
	if (failed[0])
		CHECK(rtl_get_dash_type(&g_tp) != RTL_DASH_NONE);
}

static void test_bad_firmware(const char *fwdir)
{
	static u8 junk[64];

	reset_world(0x541, 0x8168);
	load_fw_file(fwdir, "rtl_nic/rtl8168h-2.fw");
	if (!fw_len)
		return;
	fw_data[fw_len / 2] ^= 1;               /* checksum */
	r8169_set_fw(fw_data, fw_len);
	r8169_set_memory(&mem);
	CHECK(r8169_start(NULL, 0) == 0);
	CHECK(!r8169_fw_loaded());
	r8169_stop();

	reset_world(0x541, 0x8168);
	memset(junk, 0xff, sizeof(junk));
	r8169_set_fw(junk, 63);
	r8169_set_memory(&mem);
	CHECK(r8169_start(NULL, 0) == 0);
	CHECK(!r8169_fw_loaded());
	r8169_stop();
}

int main(int argc, char **argv)
{
	const char *fwdir = argc > 1 ? argv[1] : NULL;
	const struct rtl_chip_info *p;
	int n = 0;

	alloc_mem();
	for (p = rtl_chip_infos; p->mask; p++) {
		if (p->mac_version == RTL_GIGA_MAC_VER_EXTENDED)
			continue;
		test_chip(p->name, p->val, 0x8168, fwdir);
		n++;
	}
	test_chip("RTL9151AS (ext)", 0x7c8, 0x8125, fwdir);
	test_chip("RTL8106eus", 0x509, 0x8136, fwdir);
	test_chip("RTL8107e", 0x541, 0x8136, fwdir);
	test_bad_firmware(fwdir);
	printf("%d chips, %d failures\n", n + 3, failures);
	return failures != 0;
}
