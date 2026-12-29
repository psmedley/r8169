/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * strat.c - INIT, strategy routine, context hook body and OS services for
 * R8169.OS2 (mixed 16/32-bit LX PHYSDEVICE).  Framework of psmedley/iwlwifi
 * and psmedley/r8151.
 *
 * Boot flow:
 *   1. R816HLP$ CMD_INIT (Ring 3, startup16.asm) saves the DevHlp entry point.
 *   2. R8169$ CMD_INIT (Ring 3) opens R816HLP$ -> Ring 0 -> rt_init32(): lock
 *      the 32-bit segments, parse switches, find and identify the adapter,
 *      allocate ring and buffer memory, the context hook and the IDC links.
 *   3. Ring 3 registers with \DEV\PROTMAN$, feeds PROTOCOL.INI and the chip
 *      firmware file to Ring 0, then closes R816HLP$ -> rt_init32_done().
 *   4. The adapter is started at SYSTEM_REQUEST_BIND (task time).
 */
#include "drv.h"
#include "ndis.h"

/* Must match init16_base in os2/startup16.asm */
typedef char chk_init16_sz[(sizeof(INIT16_SHARED) == 5588) ? 1 : -1];

INIT16_SHARED *g_init16;
USHORT         g_data16_sel;

static const char *g_chip_name = "?";
static UCHAR    *g_fw_buf;
static ULONG     g_fw_len;
static USHORT    g_rd_pending, g_opt_v, g_opt_q, g_opt_w, g_opt_nofw, g_opt_bad;
static USHORT    g_in_hook;
ULONG            g_hook_runs;
static USHORT    g_up_lock, g_svc_lock;
static ULONG     g_up_failed;
static USHORT    g_txlock, g_txflags;
static ULONG     g_tick_ms;
static KEEVMLock g_lock_code32, g_lock_data32;

static void say(const char *s)
{
   const char *p;

   if (g_opt_q || !g_init16)
      return;
   for (p = s; *p && g_init16->msg_len < INIT16_MBUF_SZ - 3; p++)
      g_init16->msg_buf[g_init16->msg_len++] = *p;
   if (g_init16->msg_len < INIT16_MBUF_SZ - 2) {
      g_init16->msg_buf[g_init16->msg_len++] = '\r';
      g_init16->msg_buf[g_init16->msg_len++] = '\n';
   }
}

static void append(char *d, USHORT *n, USHORT max, const char *s)
{
   while (*s && *n + 1 < max)
      d[(*n)++] = *s++;
   d[*n] = 0;
}

static void say3(const char *a, const char *b, const char *c)
{
   static char line[160];
   USHORT n = 0;

   append(line, &n, sizeof(line), a);
   append(line, &n, sizeof(line), b);
   append(line, &n, sizeof(line), c);
   say(line);
}

const char *drv_chip_name(void)
{
   return g_chip_name;
}

/* ---- services used by rtl/ ------------------------------------------------ */
ULONG dd_ms(void)
{
   volatile ULONG *sis = (volatile ULONG *)_KernSISData;
   return sis[1];                               /* SIS_MsCount */
}

u32 osl_ms(void)
{
   return dd_ms();
}

void osl_udelay(u32 us)
{
   while (us > 30000U) {
      dd_iodelay(30000);
      us -= 30000U;
   }
   dd_iodelay((USHORT)us);
}

/* Sleeps at task time, spins in the context hook (and at INIT and shutdown). */
void osl_msleep(u32 ms)
{
   if (g_in_hook) {
      while (ms--)
         dd_iodelay(1000);
   } else {
      static UCHAR event;

      KernBlock((ULONG)&event, ms ? ms : 1, KEE_BLOCK_NOSIGNALS, NULL, NULL);
   }
}

void osl_tx_lock(void)
{
   USHORT fl = rt_irq_save();

   rt_lock_acquire(&g_txlock, (USHORT)(rt_cpu_id() + 1));
   g_txflags = fl;
}

void osl_tx_unlock(void)
{
   USHORT fl = g_txflags;

   rt_lock_release(&g_txlock);
   rt_irq_restore(fl);
}

u32 osl_take_events(volatile u32 *p)
{
   return rt_xchg32((ULONG *)p, 0);
}

void osl_or_events(volatile u32 *p, u32 v)
{
   rt_or32((ULONG *)p, v);
}

/* ---- adapter start and periodic work -------------------------------------- */
int drv_adapter_up(void)
{
   int rc = 0;

   if (r8169_running())
      return 0;
   if (rt_lock_try(&g_up_lock, (USHORT)(rt_cpu_id() + 1)))
      return -1;
   if (irq_hook()) {
      /* no interrupt line: keep going, the timer polls the adapter */
      g_up_failed |= 1;
      KernSerialize16BitDD();
      dd_dh_settimer(dd_timer_offset());
      KernUnserialize16BitDD();
   }
   rc = r8169_start(g_cfg_mac_set ? g_cfg_mac : NULL, g_cfg_speed);
   if (rc)
      g_up_failed |= 2;
   rt_lock_release(&g_up_lock);
   return rc;
}

/* Body of the 16-bit context hook (rt32.asm:CTXHOOK32_). */
void __cdecl dd_hook_c(void)
{
   int   more = 0;
   ULONG now;

   if (rt_lock_try(&g_svc_lock, (USHORT)(rt_cpu_id() + 1)))
      return;                                   /* the timer arms it again */
   g_in_hook = 1;
   g_hook_runs++;
   now = dd_ms();
   if (now - g_tick_ms >= 500UL) {
      g_tick_ms = now;
      r8169_tick();
      ndis_set_link_speed(r8169_link_speed());
   }
   more = r8169_service();
   g_in_hook = 0;
   rt_lock_release(&g_svc_lock);
   ndis_hook_done();
   if (more)
      hook_arm();
}

/* Register snapshot, kept apart from the hook's own register accesses. */
int drv_diag(struct r8169_diag *d)
{
   if (!r8169_running() || rt_lock_try(&g_svc_lock, (USHORT)(rt_cpu_id() + 1)))
      return -1;
   r8169_get_diag(d);
   rt_lock_release(&g_svc_lock);
   return 0;
}

void drv_update_statistics(void)
{
   ndis_set_link_speed(r8169_link_speed());
}

/* ---- Lock the 32-bit code and data ---------------------------------------- */
static int lock_segments32(void)
{
   ULONG b, e;

   b = ((ULONG)_OffBeginDS32) & ~0xFFFUL;
   e = ((ULONG)_OffFinalDS32 + 0xFFFUL) & ~0xFFFUL;
   if (KernVMLock(KEE_VML_LONGLOCK, (void *)b, e > b ? e - b : 4096UL, &g_lock_data32,
                  (KEEVMPageList *)-1, NULL))
      return -1;
   b = ((ULONG)_OffBeginCS32) & ~0xFFFUL;
   e = ((ULONG)_OffFinalCS32 + 0xFFFUL) & ~0xFFFUL;
   if (KernVMLock(KEE_VML_LONGLOCK, (void *)b, e > b ? e - b : 4096UL, &g_lock_code32,
                  (KEEVMPageList *)-1, NULL))
      return -2;
   return 0;
}

/* ---- switches -------------------------------------------------------------- */
static void parse_args(const char *p)
{
   if (!p)
      return;
   for (; *p; p++) {
      char c;

      if (*p != '/')
         continue;
      c = (char)(p[1] & 0xDF);
      if (c == 'V')
         g_opt_v = 1;
      else if (c == 'Q')
         g_opt_q = 1;
      else if (c == 'W')
         g_opt_w = 1;
      else if (c == 'N' && (p[2] & 0xDF) == 'O' && (p[3] & 0xDF) == 'F' && (p[4] & 0xDF) == 'W')
         g_opt_nofw = 1;
      else
         g_opt_bad = 1;
   }
}

/* "rtl_nic/x.fw" -> \IBMCOM\MACS\R8169\x.fw (boot drive), and C: as fallback */
static void set_fw_paths(const char *name)
{
   const char *base = name, *p;
   USHORT n = 0;

   for (p = name; *p; p++)
      if (*p == '/')
         base = p + 1;
   append(g_init16->fw_path, &n, INIT16_PATH_SZ, FW_DIR);
   append(g_init16->fw_path, &n, INIT16_PATH_SZ, base);
   n = 0;
   append(g_init16->fw_path_c, &n, INIT16_PATH_SZ, "C:");
   append(g_init16->fw_path_c, &n, INIT16_PATH_SZ, g_init16->fw_path);
}

static void init_fail(const char *why)
{
   say3(DRV_NAME ": not loaded: ", why, ".");
   if (g_init16)
      g_init16->init_rc = STDON | STERR | ERROR_I24_GEN_FAILURE;
}

/* ---- Ring-0 INIT phase 1 (startup16.asm -> rt32.asm:INIT32_) --------------- */
void __cdecl rt_init32(FARPTR16 rp_fp16, USHORT data16_sel, USHORT off_init16, USHORT off_ndis16)
{
   RP_INIT *rp;
   void    *mmio;

   g_data16_sel = data16_sel;
   g_init16 = (INIT16_SHARED *)rt_virt16_to_lin(MAKE_FP16(data16_sel, off_init16));
   ndis_setup_16(data16_sel, off_ndis16);

   if (lock_segments32()) {
      init_fail("KernVMLock failed");
      return;
   }

   rp = (RP_INIT *)rt_virt16_to_lin(rp_fp16);
   if (rp && FP16_VALID(rp->Args))
      parse_args((const char *)rt_virt16_to_lin(rp->Args));
   if (rp)
      rp->Data1 = 0;

   if (pci_find()) {
      init_fail("no supported Realtek PCI/PCIe Ethernet adapter found");
      return;
   }
   if (pci_setup()) {
      init_fail("the adapter has no usable memory BAR");
      return;
   }
   mmio = pci_map_bar();
   if (!mmio) {
      init_fail("cannot map the adapter registers");
      return;
   }
   g_in_hook = 1;                               /* no KernBlock during INIT */
   g_chip_name = r8169_identify(&g_pcidev, mmio);
   g_in_hook = 0;
   if (!g_chip_name) {
      g_chip_name = "?";
      init_fail(r8169_last_log());
      return;
   }
   if (mem_init()) {
      init_fail("not enough contiguous memory or GDT selectors");
      return;
   }
   {
      struct r8169_mem m;

      mem_get(&m);
      r8169_set_memory(&m);
   }
   if (hook_init()) {
      init_fail("cannot allocate a context hook");
      return;
   }
   if (r8169_fw_name() && !g_opt_nofw) {
      g_fw_buf = (UCHAR *)mem_alloc_fixed(FW_MAX);
      if (g_fw_buf) {
         set_fw_paths(r8169_fw_name());
         g_init16->fw_want = 1;
      }
   }
   msi_init();
}

/* ---- firmware chunks (startup16.asm -> rt32.asm:FW_FEED32_) ---------------- */
void __cdecl boot_fw_feed(void)
{
   USHORT n;

   if (!g_init16 || !g_fw_buf)
      return;
   n = g_init16->fw_len;
   if (n == 0xFFFF) {
      g_fw_len = 0;
   } else if (n == 0) {
      r8169_set_fw(g_fw_buf, g_fw_len);
   } else if (n > INIT16_FBUF_SZ || g_fw_len + n > FW_MAX) {
      g_init16->fw_rc = 1;
      g_fw_len = 0;
   } else {
      rt_movmem(g_fw_buf + g_fw_len, g_init16->fw_buf, n);
      g_fw_len += n;
   }
}

/* ---- Ring-0 INIT phase 2 (R816HLP$ CMD_CLOSE) ------------------------------ */
void __cdecl rt_init32_done(void)
{
   if (!g_init16 || g_init16->init_rc)
      return;

   ndis_set_registered((USHORT)(g_init16->ndis_reg_rc == 0));
   ndis_pi_flush();
   if (!g_norm)
      rm_register(g_chip_name);

   if (g_opt_bad)
      say(DRV_NAME ": warning - unknown option ignored (valid: /V /Q /W /NOFW).");
   if (g_init16->ndis_reg_rc)
      say(DRV_NAME ": NDIS MAC not registered (is [" DRV_NIF "] in PROTOCOL.INI?).");
   if (g_init16->fw_want && (g_init16->fw_open_rc || g_init16->fw_err || g_init16->fw_rc))
      say3(DRV_NAME ": warning - firmware not loaded: ", g_init16->fw_path, "");
   say3(DRV_NAME " " DRV_VERSION ": Realtek ", g_chip_name, " Ethernet adapter.");
   if (g_opt_v) {
      say(DRV_NAME ": built " __DATE__ " " __TIME__ " from " UPSTREAM_VER ".");
      if (r8169_fw_name())
         say3(DRV_NAME ": firmware file: ", g_opt_nofw ? "(disabled by /NOFW)" : g_init16->fw_path, "");
      say(DRV_NAME ": status device: \\DEV\\R8169$.");
   }
}

/* ---- INIT COMPLETE --------------------------------------------------------- */
static void rt_initdone(RPH *rp)
{
   if (g_opt_w) {
      static UCHAR event;
      USHORT i;

      for (i = 0; i < 600; i++)                 /* 30 s to read the messages */
         KernBlock((ULONG)&event, 50UL, KEE_BLOCK_NOSIGNALS, NULL, NULL);
   }
   rp->Status |= STDON;
}

/* ---- post-INIT strategy routine (startup16.asm -> STRATEGY32_) ------------- */
USHORT __cdecl rt_strategy32(FARPTR16 rp_fp16)
{
   USHORT sel = FP16_SEL(rp_fp16);
   USHORT off = FP16_OFF(rp_fp16);
   RPH    rph;
   RP_RW  rw;

   if (!FP16_VALID(rp_fp16))
      return STDON | STERR | ERROR_I24_GEN_FAILURE;

   copy_from_sel16(&rph, sel, off, (USHORT)sizeof(RPH));
   rph.Status = 0;

   switch (rph.Cmd) {
   case CMD_INITCOMPLETE:
      rt_initdone(&rph);
      break;

   case CMD_OPEN:
      g_rd_pending = 1;
      rph.Status |= STDON;
      break;

   case CMD_READ: {
      USHORT n = 0;

      copy_from_sel16(&rw, sel, off, (USHORT)sizeof(RP_RW));
      n = dbg_read(rw.Xfer, rw.Count, g_rd_pending);
      g_rd_pending = 0;
      copy_to_sel16(sel, (USHORT)(off + 18), &n, (USHORT)sizeof(n));
      rph.Status |= STDON;
      break;
   }

   case CMD_SHUTDOWN:
      g_in_hook = 1;
      r8169_stop();
      irq_unhook();
      rph.Status |= STDON;
      break;

   case CMD_CLOSE:
      rph.Status |= STDON;
      break;

   default:
      rph.Status |= STDON | STERR | ERROR_I24_BAD_COMMAND;
      break;
   }
   return rph.Status;
}
