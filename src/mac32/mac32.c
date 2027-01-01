/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mac32.c - R8169M32.OS2: the Realtek driver as a MAC32 MAC, the 32-bit
 * network driver interface of the OS2TCPIP stack (mac32.h, draft 0.9).
 *
 * The chip code (../rtl/) is the same as in the NDIS 2 build.  The only
 * 16-bit code is the unchanged template mac32hdr.asm.
 *
 * Locking, two CPUs:
 *   - g_txlock (KEE spinlock, interrupts off) guards the transmit ring;
 *   - g_busy is taken by whoever works on the chip or the receive ring (the
 *     defer, poll, the ops).  A defer or poll that finds it taken is run
 *     again by card_leave();
 *   - the interrupt handler only calls r8169_irq() (mask and acknowledge) and
 *     arms the defer;
 *   - the stack's rx_deliver, tx_ready and link are called with neither held,
 *     because the stack may call transmit or set_rx_mode from inside them.
 *
 * More than one card: one DEVICE= line each.  The loads after the first are
 * named R81692$ to R81699$ by PROTMAN and take the card of that number; the
 * INSTANCE keyword overrides it.  Each load has its own data.
 *
 * Nothing here blocks: delays spin, so the kernel's driver lock is not let go
 * in the middle of a chip sequence.
 */
#include <stdint.h>
#include <stddef.h>
#include "mac32.h"
#include "r8169_net.h"

#define DRV_VERSION   "0.1.1"
#define FW_DIR        "R8169\\"
#define RING_BYTES    8192UL
#define MCMAX         32
#define PASSES        4                 /* x 64 frames per defer */

/* ---- KEE ------------------------------------------------------------------- */
typedef struct { char sl[4]; } spinlock_kee;
void KernAllocSpinLock(spinlock_kee *l);        /* KEE 10 */
void KernAcquireSpinLock(spinlock_kee *l);      /* KEE 12 */
void KernReleaseSpinLock(spinlock_kee *l);      /* KEE 13 */
extern volatile unsigned long _KernSISData[];   /* KEE 90 */

#ifdef R8169_HOSTTEST                  /* privileged: stubbed in the host test */
#define cli_save()       0UL
#define flags_restore(f) ((void)(f))
#define port80()         ((void)0)
#else
unsigned long cli_save(void);
#pragma aux cli_save = "pushfd" "pop eax" "cli" value [eax] modify exact [eax];
void flags_restore(unsigned long f);
#pragma aux flags_restore = "push eax" "popfd" parm [eax] modify exact [];
void port80(void);
#pragma aux port80 = "out 80h,al" modify exact [];
#endif
unsigned long xchg32(volatile unsigned long *p, unsigned long v);
#pragma aux xchg32 = "xchg [edx],eax" parm [edx] [eax] value [eax] modify exact [eax];
void or32(volatile unsigned long *p, unsigned long v);
#pragma aux or32 = "lock or [edx],eax" parm [edx] [eax] modify exact [];
void copy_bytes(void *d, const void *s, unsigned n);
#pragma aux copy_bytes = "cld" "rep movsb" parm [edi] [esi] [ecx] modify exact [edi esi ecx];
unsigned __int64 mul64(unsigned long a, unsigned long b);
#pragma aux mul64 = "mul edx" parm [eax] [edx] value [eax edx];

/* ---- the card -------------------------------------------------------------- */
static int  MAC32_CALL op_open(struct mac32 *m);
static void MAC32_CALL op_close(struct mac32 *m);
static int  MAC32_CALL op_transmit(struct mac32 *m, const void *frame, unsigned len);
static void MAC32_CALL op_set_rx_mode(struct mac32 *m);
static int  MAC32_CALL op_set_station_addr(struct mac32 *m, const uint8_t addr[6]);
static void MAC32_CALL op_poll(struct mac32 *m);
static int  MAC32_CALL fw_name(struct mac32 *m, unsigned i, char *name, unsigned len);

static const struct mac32_ops g_ops = {
   op_open, op_close, NULL /* reset */, op_transmit, op_set_rx_mode,
   op_set_station_addr, op_poll
};

struct mac32 MAC32_CALL mac32_card = {
   sizeof(struct mac32), MAC32_VERSION, "R8169$", &g_ops,
   { 0 }, { 0 }, 0, 0, 0, NULL, NULL, NULL, fw_name
};

static struct pci_dev   g_pci;
static uint32_t         g_loc;
static void            *g_mmio;
static unsigned         g_mmio_len;
static struct r8169_mem g_mem;
static void            *g_rings;
static const char      *g_chip = "?";
static unsigned         g_defid, g_irq, g_msi, g_attached;
static uint32_t         g_speed_limit;
static int              g_inited;
static volatile int     g_open, g_txwait, g_again;
static volatile unsigned long g_busy, g_irqs;
static int              g_rx_pending, g_told_up;
static uint32_t         g_told_speed, g_rx_err_seen, g_tx_reset_seen;
static spinlock_kee     g_txlock;
static unsigned long    g_txflags;
static uint32_t         g_rd_pending;

/* ---- services used by rtl/ ------------------------------------------------- */
u32 osl_ms(void)
{
   return _KernSISData[1];                      /* SIS_MsCount */
}

/* A write to port 80h takes about a microsecond. */
void osl_udelay(u32 us)
{
   while (us--)
      port80();
}

void osl_msleep(u32 ms)
{
   while (ms--)
      osl_udelay(1000);
}

u32 osl_pci_read(u32 off, u32 size)
{
   uint32_t v;

   if (off > 0xFF ||
       mac32_card.svc->pci_read(&mac32_card, g_loc, off, size, &v) != 0)
      return 0xFFFFFFFFU;
   return v;
}

void osl_pci_write(u32 off, u32 size, u32 val)
{
   if (off <= 0xFF)
      mac32_card.svc->pci_write(&mac32_card, g_loc, off, size, val);
}

void osl_tx_lock(void)
{
   unsigned long f = cli_save();

   KernAcquireSpinLock(&g_txlock);
   g_txflags = f;
}

void osl_tx_unlock(void)
{
   unsigned long f = g_txflags;

   KernReleaseSpinLock(&g_txlock);
   flags_restore(f);
}

u32 osl_take_events(volatile u32 *p)
{
   return xchg32((volatile unsigned long *)p, 0);
}

void osl_or_events(volatile u32 *p, u32 v)
{
   or32((volatile unsigned long *)p, v);
}

/* A received frame, from r8169_service() with g_busy taken. */
int osl_rx(const u8 *frame, u32 len)
{
   struct mac32 *m = &mac32_card;
   void *h, *p;

   if (!g_open)
      return 0;
   if (len > R8169_MAX_FRAME) {
      m->stats.rx_err++;
      return 0;
   }
   p = m->svc->rx_get(m, &h);
   if (!p) {
      m->stats.rx_nobuf++;
      return 0;
   }
   copy_bytes(p, frame, len);
   m->svc->rx_put(m, h, len);
   m->stats.rx_frames++;
   m->stats.rx_bytes += len;
   if (frame[0] & 1) {
      if (frame[0] == 0xFF && frame[1] == 0xFF && frame[2] == 0xFF &&
          frame[3] == 0xFF && frame[4] == 0xFF && frame[5] == 0xFF)
         m->stats.rx_bcast++;
      else
         m->stats.rx_mcast++;
   }
   g_rx_pending = 1;
   return 0;
}

/* ---- ownership of the chip ------------------------------------------------- */
static int card_try(void)
{
   return xchg32(&g_busy, 1) == 0;
}

static void card_wait(void)
{
   while (!card_try())
      osl_udelay(1);
}

static void card_leave(struct mac32 *m)
{
   xchg32(&g_busy, 0);
   if (g_again) {
      g_again = 0;
      m->svc->defer(m, g_defid);
   }
}

static void report_link(struct mac32 *m, int force)
{
   uint32_t speed = r8169_link_speed();
   int      up = speed != 0;

   if (!g_open || (!force && up == g_told_up && speed == g_told_speed))
      return;
   g_told_up = up;
   g_told_speed = speed;
   m->svc->link(m, up, mul64(speed, 1000000UL));
}

static void report_tx_room(struct mac32 *m)
{
   int ready = 0;

   osl_tx_lock();
   if (g_txwait && r8169_tx_room()) {
      g_txwait = 0;
      ready = 1;
   }
   osl_tx_unlock();
   if (ready)
      m->svc->tx_ready(m);
}

/* ---- interrupt, defer, timer ----------------------------------------------- */
static int MAC32_CALL card_isr(struct mac32 *m)
{
   if (!r8169_irq())                            /* masks and acknowledges */
      return 0;
   g_irqs++;
   m->svc->defer(m, g_defid);
   return 1;
}

static void MAC32_CALL card_defer(struct mac32 *m)
{
   int more = 0, deliver, i;

   if (!card_try()) {
      g_again = 1;
      return;
   }
   for (i = 0; i < PASSES; i++) {
      more = r8169_service();                   /* unmasks when done */
      if (!more)
         break;
   }
   deliver = g_rx_pending;
   g_rx_pending = 0;
   card_leave(m);

   if (deliver)                                 /* the ring has its buffers back */
      m->svc->rx_deliver(m);
   report_tx_room(m);
   report_link(m, 0);
   if (more)
      m->svc->defer(m, g_defid);
}

/* Interrupt time.  Polls a card whose interrupt never arrives. */
static void MAC32_CALL card_timer(struct mac32 *m)
{
   if (g_open && !g_irqs)
      m->svc->defer(m, g_defid);
}

/* ---- struct mac32_ops ------------------------------------------------------ */
static void MAC32_CALL op_set_rx_mode(struct mac32 *m)
{
   static uint8_t mc[MCMAX][6];
   unsigned flt, n = 0;
   u32 filter = 0;

   flt = m->svc->get_filter(m);
   if (!flt)
      flt = MAC32_F_DIRECTED | MAC32_F_BROADCAST;
   if (flt & MAC32_F_MULTICAST)
      n = m->svc->get_mclist(m, mc, MCMAX);
   if (n > MCMAX) {
      flt |= MAC32_F_ALLMULTI;
      n = 0;
   }
   if (flt & (MAC32_F_DIRECTED | MAC32_F_MULTICAST))
      filter |= R8169_RX_DIRECTED;
   if (flt & MAC32_F_BROADCAST)
      filter |= R8169_RX_BROADCAST;
   if (flt & MAC32_F_ALLMULTI)
      filter |= R8169_RX_ALLMULTI;
   if (flt & MAC32_F_PROMISC)
      filter |= R8169_RX_PROMISC;
   card_wait();
   r8169_set_rx_filter(filter, (const u8 (*)[6])mc, n);
   card_leave(m);
}

static int MAC32_CALL op_open(struct mac32 *m)
{
   int rc = 0;

   if (!g_inited)
      return -1;
   card_wait();
   if (!r8169_running())
      rc = r8169_start(m->cur_addr, g_speed_limit);
   if (!rc)
      r8169_tick();                             /* the link may be up already */
   card_leave(m);
   if (rc) {
      m->svc->log(m, "R8169: the adapter did not start: %s", r8169_last_log());
      return -1;
   }
   g_open = 1;
   op_set_rx_mode(m);
   m->svc->timer(m, 32, card_timer);
   report_link(m, 1);
   if (r8169_fw_name() && !r8169_fw_loaded())
      m->svc->log(m, "R8169: running without chip firmware");
   return 0;
}

static void MAC32_CALL op_close(struct mac32 *m)
{
   g_open = 0;
   m->svc->timer(m, 0, card_timer);
   card_wait();
   r8169_stop();
   card_leave(m);
}

static int MAC32_CALL op_transmit(struct mac32 *m, const void *frame, unsigned len)
{
   const uint8_t *s = frame;
   u8 *d;
   int rc = MAC32_OK;

   if (!g_open)
      return MAC32_NOLINK;
   osl_tx_lock();
   if (len < 14 || len > R8169_MAX_FRAME) {
      m->stats.tx_err++;                        /* dropped */
   } else if (r8169_running() && !r8169_link_speed()) {
      m->stats.tx_err++;
      rc = MAC32_NOLINK;
   } else if ((d = r8169_tx_reserve()) == NULL) {
      g_txwait = 1;                             /* full, or being reset */
      rc = MAC32_BUSY;
   } else {
      copy_bytes(d, s, len);
      r8169_tx_commit(len);
      m->stats.tx_frames++;
      m->stats.tx_bytes += len;
      if (s[0] & 1) {
         if (s[0] == 0xFF && s[1] == 0xFF && s[2] == 0xFF &&
             s[3] == 0xFF && s[4] == 0xFF && s[5] == 0xFF)
            m->stats.tx_bcast++;
         else
            m->stats.tx_mcast++;
      }
   }
   osl_tx_unlock();
   return rc;
}

static int MAC32_CALL op_set_station_addr(struct mac32 *m, const uint8_t addr[6])
{
   int i;

   if (addr[0] & 1)
      return -1;
   card_wait();
   for (i = 0; i < 6; i++)
      m->cur_addr[i] = addr[i];
   r8169_set_mac(m->cur_addr);
   card_leave(m);
   return 0;
}

/* About once a second: link, transmit watchdog, counters, missed interrupts. */
static void MAC32_CALL op_poll(struct mac32 *m)
{
   const struct r8169_stats *st;
   uint32_t err;

   if (!g_open || !card_try())
      return;
   r8169_tick();
   st = r8169_get_stats();
   err = st->rx_errors + st->rx_dropped;
   m->stats.rx_err += err - g_rx_err_seen;
   g_rx_err_seen = err;
   m->stats.tx_err += st->tx_resets - g_tx_reset_seen;
   g_tx_reset_seen = st->tx_resets;
   card_leave(m);
   report_link(m, 0);
   report_tx_room(m);
   m->svc->defer(m, g_defid);
}

/* ---- firmware files -------------------------------------------------------- */
/*
 * Draft 0.8 allows fw_name() to map the memory BAR and read identification
 * registers (no writes) to name the exact firmware file.  If the BAR is not
 * yet decoded at INIT (or reads all-ones), fall back to naming every candidate
 * for the PCI device ID (16 at most) and freeing the unused ones in mac32_init.
 */
static const char *const fw_giga[] = {
   "rtl8168d-1", "rtl8168d-2", "rtl8168e-1", "rtl8168e-2", "rtl8168e-3",
   "rtl8168f-1", "rtl8168f-2", "rtl8168g-2", "rtl8168g-3", "rtl8168h-2",
   "rtl8168fp-3", "rtl8411-1", "rtl8411-2", "rtl8107e-2", NULL
};
static const char *const fw_fast[] = {
   "rtl8105e-1", "rtl8106e-1", "rtl8106e-2", "rtl8402-1", "rtl8107e-2", NULL
};
static const char *const fw_multi[] = {          /* 2.5G, 5G, 10G */
   "rtl8125a-3", "rtl8125b-2", "rtl8125bp-2", "rtl8125cp-1", "rtl8125d-1",
   "rtl8125d-2", "rtl8125k-1", "rtl9151a-1", "rtl8126a-2", "rtl8126a-3",
   "rtl8127a-1", NULL
};
static int g_fw_exact;

/* First memory BAR below 4 GB (read-only PCI config reads); 0 if none. */
static uint32_t find_mmio_bar(void)
{
   uint32_t bar;
   unsigned i;

   for (i = 0; i < 6; i++) {
      bar = osl_pci_read(0x10 + i * 4, 4);
      if (bar && !(bar & 1)) {
         if ((bar & 6) == 4 && (i == 5 || osl_pci_read(0x14 + i * 4, 4) != 0))
            return 0;                           /* above 4 GB */
         return bar & 0xFFFFFFF0UL;
      }
      if (!(bar & 1) && (bar & 6) == 4)
         i++;
   }
   return 0;
}

static int probe_fw_in_init(struct mac32 *m, const char **out)
{
   uint32_t cmd, bar;
   void *p;
   int rc;

   *out = NULL;
   cmd = osl_pci_read(0x04, 2);
   if (cmd == 0xFFFFFFFFU || !(cmd & 2))        /* memory decoding off */
      return -1;
   bar = find_mmio_bar();
   if (!bar)
      return -1;
   p = m->svc->mmio_map(m, bar, 0x1000);
   if (!p)
      return -1;
   rc = r8169_probe_fw(g_pci.device, p, 0x1000, out);
   m->svc->mmio_unmap(m, p, 0x1000);
   if (rc == -2) {                              /* extended XID at 0x60b0 */
      p = m->svc->mmio_map(m, bar, 0x7000);
      if (!p)
         return -1;
      rc = r8169_probe_fw(g_pci.device, p, 0x7000, out);
      m->svc->mmio_unmap(m, p, 0x7000);
   }
   return rc == 0 ? 0 : -1;
}

static int keyword(struct mac32 *m, const char *key, uint32_t *val);

/* Which card this load drives: the digit of its name (R81692$), or INSTANCE. */
static unsigned instance(struct mac32 *m)
{
   unsigned n = m->name[5] >= '2' && m->name[5] <= '9' ? m->name[5] - '0' : 1;
   uint32_t v;

   if (keyword(m, "INSTANCE", &v) && v >= 1 && v <= 9)
      n = v;
   return n;
}

/* Adapter number instance() of the ID table; fills g_loc and g_pci.  0 = found. */
static int find_card(struct mac32 *m)
{
   uint32_t loc, sub;
   unsigned i, k, want = instance(m), seen = 0;
   u16 vendor, device;

   for (i = 0; r8169_id(i, &vendor, &device); i++)
      for (k = 0; k < 8; k++) {
         if (m->svc->pci_find(m, vendor, device, k, &loc) != 0)
            break;
         g_loc = loc;
         sub = osl_pci_read(0x2C, 4);
         if (!r8169_match(vendor, device, (u16)sub, (u16)(sub >> 16)) ||
             ++seen != want)
            continue;
         g_pci.devfn            = loc & 0xFF;
         g_pci.cfg_size         = 256;
         g_pci.vendor           = vendor;
         g_pci.device           = device;
         g_pci.subsystem_vendor = (u16)sub;
         g_pci.subsystem_device = (u16)(sub >> 16);
         g_pci.revision         = (u8)osl_pci_read(0x08, 1);
         return 0;
      }
   return -1;
}

static const char *const *fw_list(u16 device)
{
   switch (device) {
   case 0x8129: case 0x8136:
      return fw_fast;
   case 0x8125: case 0x8126: case 0x8127: case 0x8162:
   case 0x3000: case 0x5000: case 0x0e10:
      return fw_multi;
   case 0x8169: case 0x4300: case 0x4302: case 0xc107: case 0x0116: case 0x1032:
      return NULL;                              /* RTL8169: no firmware */
   default:
      return fw_giga;
   }
}

/* "R8169\<base>.fw" into d[len] */
static void fw_path(char *d, unsigned len, const char *base, const char *ext)
{
   const char *part[3];
   unsigned n = 0, i;

   part[0] = FW_DIR;
   part[1] = base;
   part[2] = ext;
   for (i = 0; i < 3; i++) {
      const char *p = part[i];

      while (*p && n + 1 < len)
         d[n++] = *p++;
   }
   d[n] = 0;
}

static int keyword(struct mac32 *m, const char *key, uint32_t *val)
{
   char s[16];
   uint32_t v = 0;
   int i, len;

   len = m->svc->ini_get(m, key, s, sizeof(s));
   if (len <= 0 || len >= (int)sizeof(s))
      return 0;
   for (i = 0; i < len; i++) {
      if (s[i] < '0' || s[i] > '9' || v > 100000000UL)
         return 0;
      v = v * 10 + (s[i] - '0');
   }
   *val = v;
   return 1;
}

static int MAC32_CALL fw_name(struct mac32 *m, unsigned i, char *name, unsigned len)
{
   static const char *const *list;
   static const char *exact;
   uint32_t v;

   if (i == 0) {
      list = NULL;
      exact = NULL;
      g_fw_exact = 0;
      if (!(keyword(m, "FIRMWARE", &v) && !v) && find_card(m) == 0) {
         if (probe_fw_in_init(m, &exact) == 0)
            g_fw_exact = 1;
         else
            list = fw_list(g_pci.device);
      }
   }
   if (g_fw_exact) {
      const char *base, *p;

      if (i > 0 || !exact)
         return -1;
      for (base = p = exact; *p; p++)           /* "rtl_nic/x.fw" */
         if (*p == '/')
            base = p + 1;
      fw_path(name, len, base, "");
      return 0;
   }
   if (!list || !list[i])
      return -1;
   fw_path(name, len, list[i], ".fw");
   return 0;
}

/* Hands the chip's file to rtl/ and gives any unused candidates back. */
static void take_firmware(struct mac32 *m)
{
   const char *const *list = fw_list(g_pci.device);
   const char *want = r8169_fw_name(), *base, *p;
   const void *data;
   uint32_t size;
   char name[64], used[64];
   unsigned i, k;

   used[0] = 0;
   if (!MAC32_HAS(m, file_free)) {
      if (want)
         m->svc->log(m, "R8169: this PROTMAN cannot load firmware (needs 1.0.0.18)");
      return;
   }
   if (want) {
      for (base = p = want; *p; p++)            /* "rtl_nic/x.fw" */
         if (*p == '/')
            base = p + 1;
      fw_path(used, sizeof(used), base, "");
      data = m->svc->file_get(m, used, &size);
      if (data)
         r8169_set_fw((const u8 *)data, size);
      else
         m->svc->log(m, "R8169: warning - firmware %s not loaded", used);
   }
   if (!g_fw_exact) {
      for (i = 0; list && list[i]; i++) {
         fw_path(name, sizeof(name), list[i], ".fw");
         for (k = 0; name[k] && name[k] == used[k]; k++)
            ;
         if (name[k] != used[k])
            m->svc->file_free(m, name);
      }
   }
}

/* ---- initialisation -------------------------------------------------------- */
static uint8_t cap_find(uint8_t id)
{
   uint8_t cap;
   unsigned guard = 0;

   if (!(osl_pci_read(0x06, 2) & 0x10))
      return 0;
   cap = (uint8_t)(osl_pci_read(0x34, 1) & 0xFC);
   while (cap && guard++ < 48) {
      if (osl_pci_read(cap, 1) == id)
         return cap;
      cap = (uint8_t)(osl_pci_read(cap + 1, 1) & 0xFC);
   }
   return 0;
}

/* D0, size and map the first memory BAR, decoding and bus mastering on. */
static int card_map(struct mac32 *m)
{
   uint32_t cmd, bar = 0, size;
   unsigned i;
   uint8_t cap;

   cap = cap_find(0x01);
   if (cap) {
      uint32_t pmcsr = osl_pci_read(cap + 4, 2);

      if (pmcsr & 3) {
         osl_pci_write(cap + 4, 2, pmcsr & ~3UL);
         osl_msleep(20);
      }
   }
   for (i = 0; i < 6; i++) {
      bar = osl_pci_read(0x10 + i * 4, 4);
      if (bar && !(bar & 1))
         break;
      if (!(bar & 1) && (bar & 6) == 4)
         i++;
   }
   if (i >= 6 || ((bar & 6) == 4 && (i == 5 || osl_pci_read(0x14 + i * 4, 4) != 0)))
      return -1;                                /* none below 4 GB */

   cmd = osl_pci_read(0x04, 2);
   osl_pci_write(0x04, 2, cmd & ~3UL);
   osl_pci_write(0x10 + i * 4, 4, 0xFFFFFFFFUL);
   size = osl_pci_read(0x10 + i * 4, 4) & 0xFFFFFFF0UL;
   osl_pci_write(0x10 + i * 4, 4, bar);
   size = ~size + 1;
   g_mmio_len = (size >= 256 && size <= 0x10000UL) ? size : 0x10000UL;
   osl_pci_write(0x04, 2, (cmd | 6UL) & ~0x400UL);

   /* ASPM stays off: the OS cannot manage it. */
   cap = cap_find(0x10);
   g_pci.pcie_cap = cap;
   if (cap)
      osl_pci_write(cap + PCI_EXP_LNKCTL, 2,
                    osl_pci_read(cap + PCI_EXP_LNKCTL, 2) & ~(uint32_t)PCI_EXP_LNKCTL_ASPMC);

   g_mmio = m->svc->mmio_map(m, bar & 0xFFFFFFF0UL, g_mmio_len);
   return g_mmio ? 0 : -1;
}

/* 16 buffers of 64 KB, then the two rings: the largest blocks first. */
static int alloc_dma(struct mac32 *m)
{
   uint32_t phys;
   unsigned i;

   for (i = 0; i < R8169_NUM_CHUNKS; i++) {
      g_mem.tx_chunk[i] = m->svc->dma_alloc(m, R8169_CHUNK_SIZE, 0, &phys);
      g_mem.tx_chunk_phys[i] = phys;
      g_mem.rx_chunk[i] = m->svc->dma_alloc(m, R8169_CHUNK_SIZE, 0, &phys);
      g_mem.rx_chunk_phys[i] = phys;
      if (!g_mem.tx_chunk[i] || !g_mem.rx_chunk[i])
         return -1;
   }
   g_rings = m->svc->dma_alloc(m, RING_BYTES, 0, &phys);
   if (!g_rings)
      return -1;
   g_mem.tx_ring = g_rings;
   g_mem.tx_ring_phys = phys;
   g_mem.rx_ring = (uint8_t *)g_rings + 4096;
   g_mem.rx_ring_phys = phys + 4096;
   return 0;
}

static void release(struct mac32 *m)
{
   unsigned i;

   for (i = 0; i < R8169_NUM_CHUNKS; i++) {
      if (g_mem.tx_chunk[i])
         m->svc->dma_free(m, g_mem.tx_chunk[i], R8169_CHUNK_SIZE);
      if (g_mem.rx_chunk[i])
         m->svc->dma_free(m, g_mem.rx_chunk[i], R8169_CHUNK_SIZE);
   }
   if (g_rings)
      m->svc->dma_free(m, g_rings, RING_BYTES);
   if (g_mmio)
      m->svc->mmio_unmap(m, g_mmio, g_mmio_len);
}

static void interrupt_attach(struct mac32 *m)
{
   uint32_t v, forced = 0;

   if (keyword(m, "IRQ", &v) && v > 0 && v < 255)
      forced = v;
   if (!forced && !(keyword(m, "MSI", &v) && !v) && MAC32_HAS(m, irq_attach_msi) &&
       m->svc->irq_attach_msi(m, g_loc, card_isr) == 0) {
      g_msi = g_attached = 1;
      return;
   }
   g_irq = forced ? forced : osl_pci_read(0x3C, 1);
   if (g_irq != 0 && g_irq != 0xFF && m->svc->irq_attach(m, g_irq, card_isr) == 0)
      g_attached = 1;
   else
      m->svc->log(m, "R8169: no interrupt (IRQ %u): the adapter is polled", g_irq);
}

static int netaddress(struct mac32 *m, uint8_t a[6])
{
   char s[20];
   int i, d;

   if (m->svc->ini_get(m, "NETADDRESS", s, sizeof(s)) != 12)
      return 0;
   for (i = 0; i < 12; i++) {
      char c = s[i];

      d = c >= '0' && c <= '9' ? c - '0' :
          (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1;
      if (d < 0)
         return 0;
      a[i / 2] = (uint8_t)((i & 1) ? a[i / 2] | d : d << 4);
   }
   return !(a[0] & 1);
}

int MAC32_CALL mac32_init(struct mac32 *m, const char *args)
{
   uint8_t na[6];
   uint32_t v;
   int i, hasna;

   (void)args;
   KernAllocSpinLock(&g_txlock);
   if (keyword(m, "SPEED", &v))
      g_speed_limit = v;
   hasna = netaddress(m, na);

   if (find_card(m)) {
      m->svc->log(m, "R8169: no supported Realtek adapter %u found", instance(m));
      return 1;
   }
   if (card_map(m)) {
      m->svc->log(m, "R8169: cannot map the adapter's registers");
      return 1;
   }
   g_chip = r8169_identify(&g_pci, g_mmio);     /* leaves the card masked */
   if (!g_chip) {
      m->svc->log(m, "R8169: %s", r8169_last_log());
      release(m);
      return 1;
   }
   if (alloc_dma(m)) {
      m->svc->log(m, "R8169: not enough contiguous memory");
      release(m);
      return 1;
   }
   r8169_set_memory(&g_mem);
   take_firmware(m);
   if (m->svc->defer_add(m, card_defer, &g_defid) != 0) {
      m->svc->log(m, "R8169: no defer");
      release(m);
      return 1;
   }
   interrupt_attach(m);

   for (i = 0; i < 6; i++) {
      m->perm_addr[i] = r8169_perm_mac()[i];
      m->cur_addr[i] = hasna ? na[i] : m->perm_addr[i];
   }
   m->max_frame = R8169_MAX_FRAME;
   m->media = MAC32_MEDIA_ETHER;
   g_inited = 1;
   m->svc->log(m, "R8169: " DRV_VERSION ", %s at PCI %02x:%02x.%u, %s %u, %02x-%02x-%02x-%02x-%02x-%02x",
               g_chip, (unsigned)(g_loc >> 8), (unsigned)((g_loc >> 3) & 31),
               (unsigned)(g_loc & 7), g_msi ? "MSI" : "IRQ", g_irq,
               m->cur_addr[0], m->cur_addr[1], m->cur_addr[2], m->cur_addr[3],
               m->cur_addr[4], m->cur_addr[5]);
   return 0;
}

/* ---- the other request packets --------------------------------------------- */
static void log_status(struct mac32 *m)
{
   const struct r8169_stats *st = r8169_get_stats();

   m->svc->log(m, "R8169: %s, XID %03x, %s, link %u Mbit/s %s, firmware %s",
               g_chip, r8169_xid(), r8169_running() ? "running" : "not started",
               r8169_link_speed(), r8169_full_duplex() ? "full duplex" : "",
               r8169_fw_loaded() ? r8169_fw_version() : r8169_fw_name() ? "not loaded" : "none needed");
   m->svc->log(m, "R8169: rx %u, errors %u, dropped %u; tx %u, full %u, resets %u",
               st->rx_frames, st->rx_errors, st->rx_dropped,
               st->tx_frames, st->tx_full, st->tx_resets);
   m->svc->log(m, "R8169: interrupts %u; %s", (unsigned)g_irqs, r8169_last_log());
}

unsigned MAC32_CALL mac32_strategy(struct mac32 *m, void *rp)
{
   unsigned cmd = ((uint8_t *)rp)[2];

   switch (cmd) {
   case 0x1C:                                   /* SHUTDOWN: stop the DMA */
      g_open = 0;
      m->svc->timer(m, 0, card_timer);
      card_wait();
      r8169_stop();
      card_leave(m);
      if (g_attached) {
         m->svc->irq_detach(m);
         g_attached = 0;
      }
      return 0x0100;
   case 0x08: case 0x09:                        /* write: status to the log */
      log_status(m);
      return 0x0100;
   case 0x0D:                                   /* open */
      g_rd_pending = 1;
      return 0x0100;
   case 0x04:                                   /* read: only logs, no data */
      *(uint16_t *)((uint8_t *)rp + 18) = 0;
      if (g_rd_pending) {
         g_rd_pending = 0;
         log_status(m);
      }
      return 0x0100;
   case 0x07: case 0x0B: case 0x0E: case 0x0F:
      return 0x0100;
   default:
      return 0x8103;
   }
}
