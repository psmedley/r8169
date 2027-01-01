/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mac32_test.c - runs src/mac32/mac32.c on a Linux host: a mock PROTMAN
 * (struct mac32_svc) on one side, the mock NIC on the other.  Built as a
 * 32-bit program with Open Watcom; see run_mac32.sh.
 *
 * It checks the glue's logic on one CPU: not hardware, not concurrency.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "../src/mac32/mac32.c"
#include "mock_nic.h"

static int failures, checks;

#define CHECK(c) do { checks++; if (!(c)) { failures++; \
	printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- KEE ------------------------------------------------------------------- */
volatile unsigned long _KernSISData[2];
static int spin_held;

void KernAllocSpinLock(spinlock_kee *l)   { (void)l; }
void KernAcquireSpinLock(spinlock_kee *l) { (void)l; CHECK(!spin_held); spin_held = 1; }
void KernReleaseSpinLock(spinlock_kee *l) { (void)l; CHECK(spin_held); spin_held = 0; }

/* ---- mock PROTMAN ---------------------------------------------------------- */
#define M (&mac32_card)
#define RING 256

static u8 cfg[256];
static const char *fwdir;
static struct { char name[64]; u8 *data; uint32_t len; } files[16];
static int nfiles, dma_live, dma_fail_at, dma_count, mapped;
static int deferred, delivers, tx_readies, links, link_up, queued, no_rxbuf;
static unsigned long long link_bps;
static unsigned long rx_total;
static u8 rxbuf[2048];
static unsigned stack_filter = MAC32_F_DIRECTED | MAC32_F_BROADCAST;
static int (MAC32_CALL *isr)(struct mac32 *);
static void (MAC32_CALL *defer_fn)(struct mac32 *);
static void (MAC32_CALL *timer_fn)(struct mac32 *);
static int send_in_deliver;
static const char *ini_key, *ini_val;
static int have_card = 1;

/* the stack may only be called with nothing of the MAC's held */
static void unheld(void)
{
	CHECK(!spin_held);
}

static void * MAC32_CALL s_rx_get(struct mac32 *m, void **h)
{
	(void)m; unheld();
	if (no_rxbuf)
		return NULL;
	*h = rxbuf;
	return rxbuf;
}

static void MAC32_CALL s_rx_put(struct mac32 *m, void *h, unsigned len)
{
	(void)m; (void)h; (void)len; unheld();
	queued++;
	rx_total++;
}

static void MAC32_CALL s_rx_free(struct mac32 *m, void *h) { (void)m; (void)h; }

static void send_one(void)
{
	static u8 frame[100] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

	CHECK(M->ops->transmit(M, frame, sizeof(frame)) == MAC32_OK);
}

static void MAC32_CALL s_rx_deliver(struct mac32 *m)
{
	unheld();
	CHECK(g_busy == 0);
	delivers++;
	queued = 0;
	if (send_in_deliver) {                  /* what the stack may do */
		send_one();
		m->ops->set_rx_mode(m);
	}
}

static void MAC32_CALL s_tx_ready(struct mac32 *m)
{
	(void)m; unheld(); CHECK(g_busy == 0); tx_readies++;
}

static void MAC32_CALL s_link(struct mac32 *m, int up, uint64_t bps)
{
	(void)m; unheld(); CHECK(g_busy == 0);
	links++;
	link_up = up;
	link_bps = bps;
}

static unsigned MAC32_CALL s_get_filter(struct mac32 *m) { (void)m; return stack_filter; }

static unsigned MAC32_CALL s_get_mclist(struct mac32 *m, uint8_t (*out)[6], unsigned max)
{
	static const u8 mc[6] = { 1, 0, 0x5e, 0, 0, 1 };

	(void)m; (void)max;
	memcpy(out[0], mc, 6);
	return 1;
}

static int MAC32_CALL s_ini_get(struct mac32 *m, const char *key, char *val, unsigned len)
{
	(void)m;
	if (!ini_key || strcmp(key, ini_key))
		return -1;
	strncpy(val, ini_val, len - 1);
	val[len - 1] = 0;
	return (int)strlen(ini_val);
}

static char lastlog[512];

static void MAC32_CALL s_log(struct mac32 *m, const char *fmt, ...)
{
	va_list ap;

	(void)m;
	va_start(ap, fmt);
	vsnprintf(lastlog, sizeof(lastlog), fmt, ap);
	va_end(ap);
	printf("  log: %s\n", lastlog);
}

static void MAC32_CALL s_unregister(struct mac32 *m) { (void)m; }

static uint32_t last_loc;

static int MAC32_CALL s_pci_find(struct mac32 *m, unsigned v, unsigned d, unsigned index,
				 uint32_t *loc)
{
	(void)m;
	if (v != 0x10ec || d != 0x8168 || index >= (unsigned)have_card)
		return -1;
	*loc = 0x0300 + index * 0x100;
	return 0;
}

static int MAC32_CALL s_pci_read(struct mac32 *m, uint32_t loc, unsigned reg, unsigned size,
				 uint32_t *val)
{
	(void)m;
	last_loc = loc;
	*val = 0;
	memcpy(val, cfg + reg, size);
	return 0;
}

static int MAC32_CALL s_pci_write(struct mac32 *m, uint32_t loc, unsigned reg, unsigned size,
				  uint32_t val)
{
	(void)m; (void)loc;
	if (reg == 0x18 && val == 0xffffffffUL)
		val = 0xfffff004UL;             /* a 4 KB 64-bit memory BAR */
	memcpy(cfg + reg, &val, size);
	return 0;
}

static int MAC32_CALL s_irq_attach(struct mac32 *m, unsigned irq,
				   int (MAC32_CALL *h)(struct mac32 *))
{
	(void)m;
	CHECK(irq == 11);
	isr = h;
	return 0;
}

static void MAC32_CALL s_irq_detach(struct mac32 *m) { (void)m; isr = NULL; }

static int MAC32_CALL s_defer_add(struct mac32 *m, void (MAC32_CALL *fn)(struct mac32 *),
				  unsigned *id)
{
	(void)m;
	defer_fn = fn;
	*id = 1;
	return 0;
}

static void MAC32_CALL s_defer(struct mac32 *m, unsigned id) { (void)m; CHECK(id == 1); deferred = 1; }

static int MAC32_CALL s_timer(struct mac32 *m, unsigned ms, void (MAC32_CALL *fn)(struct mac32 *))
{
	(void)m;
	timer_fn = ms ? fn : NULL;
	return 0;
}

static void * MAC32_CALL s_dma_alloc(struct mac32 *m, unsigned size, unsigned flags, uint32_t *phys)
{
	(void)m; (void)flags;
	if (++dma_count == dma_fail_at)
		return NULL;
	dma_live++;
	*phys = (uint32_t)dma_count << 20;
	return calloc(1, size);
}

static void MAC32_CALL s_dma_free(struct mac32 *m, void *p, unsigned size)
{
	(void)m; (void)size;
	dma_live--;
	free(p);
}

static void * MAC32_CALL s_mmio_map(struct mac32 *m, uint32_t phys, unsigned size)
{
	(void)m;
	CHECK(phys == 0xf7c00000UL && size == 0x1000);
	mapped++;
	return regs;
}

static void MAC32_CALL s_mmio_unmap(struct mac32 *m, void *p, unsigned size)
{
	(void)m; (void)p; (void)size;
	mapped--;
}

static const void * MAC32_CALL s_file_get(struct mac32 *m, const char *name, uint32_t *len)
{
	int i;

	(void)m;
	for (i = 0; i < nfiles; i++)
		if (files[i].data && !strcmp(files[i].name, name)) {
			if (len)
				*len = files[i].len;
			return files[i].data;
		}
	return NULL;
}

static void MAC32_CALL s_file_free(struct mac32 *m, const char *name)
{
	int i;

	(void)m;
	for (i = 0; i < nfiles; i++)
		if (files[i].data && !strcmp(files[i].name, name)) {
			free(files[i].data);
			files[i].data = NULL;
		}
}

/* a system without an MSI vector: the line is used */
static int MAC32_CALL s_irq_attach_msi(struct mac32 *m, uint32_t loc,
				       int (MAC32_CALL *h)(struct mac32 *))
{
	(void)m; (void)loc; (void)h;
	return -1;
}

static struct mac32_svc svc = {
	sizeof(struct mac32_svc), MAC32_VERSION,
	s_rx_get, s_rx_put, s_rx_free, s_rx_deliver, s_tx_ready, s_link,
	s_get_filter, s_get_mclist, s_ini_get, s_log, s_unregister,
	s_pci_find, s_pci_read, s_pci_write, s_irq_attach, s_irq_detach,
	s_defer_add, s_defer, s_timer, s_dma_alloc, s_dma_free, s_mmio_map,
	s_mmio_unmap, NULL, s_irq_attach_msi, s_file_get, s_file_free
};

/* what the template does at INIT for MAC32_FIRMWARE */
static int load_files(void)
{
	unsigned i;

	for (i = 0; i < 17; i++) {
		char name[128], path[512];
		FILE *f;

		if (M->fw_name(M, i, name, sizeof(name)))
			break;
		CHECK(i < 16);
		CHECK(!strncmp(name, "R8169\\", 6));
		snprintf(path, sizeof(path), "%s/%s", fwdir, name + 6);
		f = fopen(path, "rb");
		CHECK(f != NULL);
		if (!f)
			continue;
		strcpy(files[nfiles].name, name);
		files[nfiles].data = malloc(0x10000);
		files[nfiles].len = (uint32_t)fread(files[nfiles].data, 1, 0x10000, f);
		fclose(f);
		nfiles++;
	}
	return nfiles;
}

static int files_held(void)
{
	int i, n = 0;

	for (i = 0; i < nfiles; i++)
		n += files[i].data != NULL;
	return n;
}

static void reset_files(void)
{
	int i;

	for (i = 0; i < nfiles; i++) {
		free(files[i].data);
		files[i].data = NULL;
	}
	nfiles = 0;
}

/* ---- the machine ----------------------------------------------------------- */
static void put_cfg(unsigned reg, uint32_t v) { memcpy(cfg + reg, &v, 4); }

static void machine(void)
{
	memset(regs, 0, sizeof(regs));
	memcpy(regs, "\x00\xe0\x4c\x11\x22\x33", 6);
	mock_xid_reg = 0x541UL << 20;           /* RTL8168h */
	memset(cfg, 0, sizeof(cfg));
	put_cfg(0x00, 0x816810ecUL);
	put_cfg(0x04, 0x00100007UL);
	put_cfg(0x10, 0x0000e001UL);            /* I/O BAR first, as on PCIe chips */
	put_cfg(0x18, 0xf7c00004UL);
	put_cfg(0x34, 0x70);
	cfg[0x70] = 0x10;                       /* PCIe capability */
	cfg[0x3c] = 11;
}

/* ---- the NIC side of the rings --------------------------------------------- */
struct desc { u32 opts1, opts2, addr_lo, addr_hi; };

static unsigned nic_rx, nic_tx;

static void event(u16 bits)
{
	u16 v;

	memcpy(&v, regs + 0x3e, 2);
	v |= bits;
	memcpy(regs + 0x3e, &v, 2);
}

static void nic_receive(unsigned len)
{
	unsigned i = nic_rx++ % RING;
	struct desc *d = (struct desc *)g_mem.rx_ring + i;
	u8 *b = g_mem.rx_chunk[i / 32] + (i % 32) * 2048;

	CHECK(d->opts1 & 0x80000000UL);
	memset(b, 0, len);
	d->opts2 = 0;
	d->opts1 = (d->opts1 & 0x40000000UL) | 0x30000000UL | (len + 4);
}

static unsigned nic_complete_tx(void)
{
	unsigned n = 0;

	for (;;) {
		struct desc *d = (struct desc *)g_mem.tx_ring + nic_tx % RING;

		if (!(d->opts1 & 0x80000000UL))
			return n;
		d->opts1 &= ~0x80000000UL;
		nic_tx++;
		n++;
	}
}

static void nic_irq(void)
{
	CHECK(isr && isr(M) == 1);
}

static int run_defers(void)
{
	int n = 0;

	while (deferred && n < 100) {
		deferred = 0;
		defer_fn(M);
		n++;
	}
	return n;
}

/* ---- tests ----------------------------------------------------------------- */
int main(int argc, char **argv)
{
	u8 frame[1600], mac2[6] = { 2, 1, 2, 3, 4, 5 };
	unsigned i, sent;
	uint8_t rp[32];

	setvbuf(stdout, NULL, _IONBF, 0);
	fwdir = argc > 1 ? argv[1] : "bin/firmware";
	mac32_card.svc = &svc;
	memset(frame, 0, sizeof(frame));

	/* no card: nothing is left behind */
	have_card = 0;
	machine();
	CHECK(load_files() == 0);
	CHECK(mac32_init(M, "") != 0);
	CHECK(dma_live == 0 && mapped == 0);
	have_card = 1;

	/* a second DEVICE= line takes the second card, or none */
	machine();
	memcpy(M->name, "R81692$", 8);
	CHECK(load_files() == 0);               /* one card only: nothing to do */
	CHECK(mac32_init(M, "") != 0);
	CHECK(dma_live == 0 && mapped == 0);
	have_card = 2;
	last_loc = 0;
	CHECK(load_files() == 1 && last_loc == 0x0400);
	reset_files();
	memcpy(M->name, "R8169$", 7);
	CHECK(load_files() == 1 && last_loc == 0x0300);
	reset_files();
	have_card = 1;

	/* out of memory half way: everything is given back */
	machine();
	dma_fail_at = 7;
	CHECK(mac32_init(M, "") != 0);
	CHECK(dma_live == 0 && mapped == 0);
	dma_fail_at = 0;
	memset(&g_mem, 0, sizeof(g_mem));
	g_rings = NULL;
	g_mmio = NULL;

	/* BAR decoding disabled at INIT: falls back to PCI-ID candidate list */
	machine();
	put_cfg(0x04, 0x00100005UL);
	CHECK(load_files() == 14 && mapped == 0);
	reset_files();

	/* chip that needs no firmware (RTL8168c): loads nothing */
	machine();
	mock_xid_reg = 0x3c0UL << 20;
	CHECK(load_files() == 0 && mapped == 0);

	/* draft 0.8: reads TxConfig via mmio_map and loads only rtl8168h-2 */
	machine();
	CHECK(load_files() == 1 && mapped == 0);
	CHECK(!strcmp(files[0].name, "R8169\\rtl8168h-2.fw"));
	CHECK(mac32_init(M, "") == 0);
	CHECK(files_held() == 1);               /* only rtl8168h-2 is kept */
	CHECK(M->max_frame == 1514 && M->media == MAC32_MEDIA_ETHER);
	CHECK(!memcmp(M->perm_addr, regs, 6) && !memcmp(M->cur_addr, regs, 6));
	CHECK(isr != NULL && dma_live == 17);
	CHECK(M->ops->transmit(M, frame, 60) == MAC32_NOLINK);

	regs[0x6c] = 0x02 | 0x10 | 0x01;        /* link up, 1000 full */
	CHECK(M->ops->open(M) == 0);
	CHECK(r8169_fw_loaded());
	CHECK(links == 1 && link_up && link_bps == 1000000000ULL);
	CHECK(timer_fn != NULL);
	run_defers();

	/* not our interrupt */
	CHECK(isr(M) == 0 && !deferred);

	/* receive: batches, then the defer again while the ring is full */
	for (i = 0; i < 255; i++)
		nic_receive(60);
	event(0x0001);
	nic_irq();
	CHECK(deferred);
	run_defers();
	CHECK(rx_total == 255 && delivers >= 1 && queued == 0);
	CHECK(M->stats.rx_frames == 255 && M->stats.rx_bytes == 255 * 60);

	/* the stack sends and changes the filter from inside rx_deliver */
	send_in_deliver = 1;
	for (i = 0; i < 3; i++)
		nic_receive(100);
	event(0x0001);
	nic_irq();
	run_defers();
	send_in_deliver = 0;
	CHECK(rx_total == 258 && nic_complete_tx() == 1);

	/* no buffer, and a frame that is too long */
	no_rxbuf = 1;
	nic_receive(60);
	event(0x0001);
	nic_irq();
	run_defers();
	no_rxbuf = 0;
	nic_receive(1516);
	event(0x0001);
	nic_irq();
	run_defers();
	CHECK(M->stats.rx_nobuf == 1 && M->stats.rx_err == 1 && rx_total == 258);

	/* transmit until busy, complete, tx_ready once */
	event(0x0004);
	nic_irq();
	run_defers();
	for (sent = 0; M->ops->transmit(M, frame, 60) == MAC32_OK && sent < 1000; sent++)
		;
	CHECK(sent == 255 && tx_readies == 0);
	CHECK(nic_complete_tx() == 255);
	event(0x0004);
	nic_irq();
	run_defers();
	CHECK(tx_readies == 1);
	CHECK(M->stats.tx_frames == 256);
	CHECK(M->ops->transmit(M, frame, 1515) == MAC32_OK && M->stats.tx_err >= 1);

	/* a defer that finds the chip taken runs again afterwards */
	card_wait();
	deferred = 0;
	defer_fn(M);
	CHECK(!deferred);
	card_leave(M);
	CHECK(deferred);
	run_defers();

	/* filter, station address, poll, link loss */
	stack_filter = MAC32_F_DIRECTED | MAC32_F_BROADCAST | MAC32_F_MULTICAST;
	M->ops->set_rx_mode(M);
	CHECK(regs[0x44] & 0x04);
	stack_filter = MAC32_F_ALLMULTI | MAC32_F_DIRECTED;
	M->ops->set_rx_mode(M);
	CHECK(*(uint32_t *)(regs + 8) == 0xffffffffUL && (regs[0x44] & 0x0c) == 0x04);
	CHECK(M->ops->set_station_addr(M, mac2) == 0);
	CHECK(!memcmp(M->cur_addr, mac2, 6) && !memcmp(regs, mac2, 6));
	mac2[0] = 1;
	CHECK(M->ops->set_station_addr(M, mac2) == -1);
	regs[0x6c] = 0;
	M->ops->poll(M);
	CHECK(links == 2 && !link_up);
	CHECK(M->ops->transmit(M, frame, 60) == MAC32_NOLINK);
	run_defers();

	/* the status into the log, then SHUTDOWN */
	memset(rp, 0, sizeof(rp));
	rp[2] = 0x08;
	CHECK(mac32_strategy(M, rp) == 0x0100);
	rp[2] = 0x55;
	CHECK(mac32_strategy(M, rp) == 0x8103);
	rp[2] = 0x1c;
	CHECK(mac32_strategy(M, rp) == 0x0100);
	CHECK(!r8169_running() && isr == NULL && timer_fn == NULL);

	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
