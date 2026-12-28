/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * pci.c - PCI discovery and setup, interrupt (MSI or legacy), context hook,
 * timer and Resource Manager registration.  Adapted from psmedley/iwlwifi.
 */
#include "drv.h"
#include "ndis.h"

#define PCI_ADDR_PORT   0x0CF8
#define PCI_DATA_PORT   0x0CFC

#define PCI_CMD_IO      0x0001
#define PCI_CMD_MEM     0x0002
#define PCI_CMD_MASTER  0x0004
#define PCI_CMD_INTXDIS 0x0400

struct pci_dev g_pcidev;
USHORT g_pci_bdf = 0xFFFF;
UCHAR  g_pci_irq, g_pci_pin, g_irq_force;
UCHAR  g_msi, g_msi_irq, g_nomsi, g_norm;
USHORT g_psd_attach_rc = 0xFFFF;
ULONG  g_psd_tbl;
ULONG  g_bar_phys, g_bar_len;

static USHORT g_irq_hooked, g_tmr_hooked;
ULONG  g_irq_count, g_irq_other, g_tmr_ticks;

/* ---- PCI configuration mechanism #1 ------------------------------------------------- */
static ULONG cfg_addr(USHORT bdf, UCHAR reg)
{
   return 0x80000000UL | ((ULONG)bdf << 8) | ((ULONG)(reg & 0xFC));
}

static ULONG cfg_rd(USHORT bdf, UCHAR reg)
{
   USHORT fl;
   ULONG  v;

   fl = rt_irq_save();
   dd_outpd(PCI_ADDR_PORT, cfg_addr(bdf, reg));
   v = dd_inpd(PCI_DATA_PORT);
   rt_irq_restore(fl);
   return v;
}

static void cfg_wr(USHORT bdf, UCHAR reg, ULONG v)
{
   USHORT fl;

   fl = rt_irq_save();
   dd_outpd(PCI_ADDR_PORT, cfg_addr(bdf, reg));
   dd_outpd(PCI_DATA_PORT, v);
   rt_irq_restore(fl);
}

/* Config space of our adapter, for rtl/ (size 1, 2 or 4; 256 bytes only). */
u32 osl_pci_read(u32 off, u32 size)
{
   ULONG v;

   if (off > 0xFF)
      return 0xFFFFFFFFU;
   v = cfg_rd(g_pci_bdf, (UCHAR)off) >> ((off & 3) * 8);
   return size == 1 ? (v & 0xFF) : size == 2 ? (v & 0xFFFF) : v;
}

void osl_pci_write(u32 off, u32 size, u32 val)
{
   ULONG v, mask;
   u32   shift = (off & 3) * 8;

   if (off > 0xFF)
      return;
   if (size == 4) {
      cfg_wr(g_pci_bdf, (UCHAR)off, val);
      return;
   }
   mask = size == 1 ? 0xFFUL : 0xFFFFUL;
   v = cfg_rd(g_pci_bdf, (UCHAR)off);
   v = (v & ~(mask << shift)) | ((val & mask) << shift);
   /* the status register (06h) is write-one-to-clear: never write it back */
   if ((off & ~3UL) == 0x04)
      v &= 0x0000FFFFUL;
   cfg_wr(g_pci_bdf, (UCHAR)off, v);
}

/* First supported adapter wins; this driver runs one adapter. */
int pci_find(void)
{
   USHORT bus, dev, fn, bdf;
   ULONG  id, sub, hdr;

   for (bus = 0; bus < 256; bus++)
      for (dev = 0; dev < 32; dev++)
         for (fn = 0; fn < 8; fn++) {
            bdf = (USHORT)((bus << 8) | (dev << 3) | fn);
            id = cfg_rd(bdf, 0x00);
            if ((id & 0xFFFF) == 0xFFFF) {
               if (fn == 0) break;
               continue;
            }
            sub = cfg_rd(bdf, 0x2C);
            if (r8169_match((u16)id, (u16)(id >> 16), (u16)sub, (u16)(sub >> 16))) {
               g_pci_bdf                 = bdf;
               g_pcidev.devfn            = bdf & 0xFF;
               g_pcidev.cfg_size         = 256;
               g_pcidev.vendor           = (u16)id;
               g_pcidev.device           = (u16)(id >> 16);
               g_pcidev.subsystem_vendor = (u16)sub;
               g_pcidev.subsystem_device = (u16)(sub >> 16);
               g_pcidev.revision         = (u8)cfg_rd(bdf, 0x08);
               g_pci_irq                 = (UCHAR)cfg_rd(bdf, 0x3C);
               g_pci_pin                 = (UCHAR)(cfg_rd(bdf, 0x3C) >> 8);
               return 0;
            }
            if (fn == 0) {
               hdr = cfg_rd(bdf, 0x0C);
               if (!(hdr & 0x00800000UL)) break;
            }
         }
   return -1;
}

static UCHAR find_cap(UCHAR id)
{
   UCHAR  cap;
   USHORT guard = 0;

   if (!(osl_pci_read(0x06, 2) & 0x0010))
      return 0;
   cap = (UCHAR)(osl_pci_read(0x34, 1) & 0xFC);
   while (cap && guard++ < 48) {
      if (osl_pci_read(cap, 1) == id)
         return cap;
      cap = (UCHAR)(osl_pci_read(cap + 1, 1) & 0xFC);
   }
   return 0;
}

int pci_setup(void)
{
   ULONG  cmd, bar, size, i;
   UCHAR  cap;

   /* Power state D0 */
   cap = find_cap(0x01);
   if (cap) {
      ULONG pmcsr = osl_pci_read(cap + 4, 2);

      if (pmcsr & 3) {
         osl_pci_write(cap + 4, 2, pmcsr & ~3UL);
         dd_iodelay(20000);
      }
   }

   /* The first memory BAR holds the registers (BAR 0 of most PCIe chips is I/O). */
   for (i = 0; i < 6; i++) {
      bar = osl_pci_read(0x10 + i * 4, 4);
      if (bar && !(bar & 1))
         break;
      if (!(bar & 1) && (bar & 6) == 4)
         i++;
   }
   if (i == 6)
      return -1;
   if ((bar & 6) == 4 && (i == 5 || osl_pci_read(0x14 + i * 4, 4) != 0))
      return -2;                                /* above 4 GB */

   /* Size the BAR with decoding off. */
   cmd = osl_pci_read(0x04, 2);
   osl_pci_write(0x04, 2, cmd & ~(ULONG)(PCI_CMD_MEM | PCI_CMD_IO));
   osl_pci_write(0x10 + i * 4, 4, 0xFFFFFFFFU);
   size = osl_pci_read(0x10 + i * 4, 4) & 0xFFFFFFF0UL;
   osl_pci_write(0x10 + i * 4, 4, bar);
   size = ~size + 1;

   g_bar_phys = bar & 0xFFFFFFF0UL;
   g_bar_len  = (size >= 256 && size <= 0x10000UL) ? size : 0x10000UL;

   cmd |= PCI_CMD_MEM | PCI_CMD_MASTER;
   cmd &= ~(ULONG)PCI_CMD_INTXDIS;
   osl_pci_write(0x04, 2, cmd);

   /* ASPM stays off: the OS cannot manage it. */
   cap = find_cap(0x10);
   g_pcidev.pcie_cap = cap;
   if (cap)
      osl_pci_write(cap + PCI_EXP_LNKCTL, 2,
                    osl_pci_read(cap + PCI_EXP_LNKCTL, 2) & ~(ULONG)PCI_EXP_LNKCTL_ASPMC);
   return 0;
}

void *pci_map_bar(void)
{
   return phys_ioremap(g_bar_phys, g_bar_len);
}

/* ---- KEE context hook ---------------------------------------------------- */
static ULONG  g_hook;
static USHORT g_hook_ok;

int hook_init(void)
{
   USHORT rc;

   if (g_hook_ok)
      return 0;
   KernSerialize16BitDD();
   rc = dd_dh_alloc_ctxhook(dd_ctxhook_offset(), &g_hook);
   KernUnserialize16BitDD();
   if (rc != 0)
      return -1;
   g_hook_ok = 1;
   return 0;
}

void hook_arm(void)
{
   if (g_hook_ok)
      dd_dh_arm_ctxhook(0UL, g_hook);
}

/* Interrupt time (startup16.asm:irq_entry_16 -> rt32.asm:IRQ32_). */
USHORT __cdecl dd_irq_c(void)
{
   if (!r8169_irq()) {
      g_irq_other++;
      if (g_msi) {                               /* an MSI vector is ours alone */
         dd_dh_eoi(g_pci_irq);
         return 1;
      }
      return 0;
   }
   g_irq_count++;
   dd_dh_eoi(g_pci_irq);
   hook_arm();
   return 1;
}

/*
 * Timer tick (about every 32 ms), interrupt time.  Link and TX watchdog work
 * needs a few passes a second; on a machine whose interrupt never arrives the
 * hook is armed on every tick so that the adapter is polled.
 */
void __cdecl dd_timer_c(void)
{
   g_tmr_ticks++;
   if (!r8169_running())
      return;
   if (!g_irq_count || (g_tmr_ticks & 7) == 0)
      hook_arm();
}

/* Find a device driver's IDC entry by walking the driver chain, like Drv32's Dev32Help_FindDD (DevHlp AttachDD faults inside
 * the kernel on this system when it meets a header whose selector is not valid yet). att = { ofs, cs, idcofs, idccs, 0, ds } */
static UCHAR *rb_lin;
static ULONG  rb_far;

/* The access rights (LAR) and the limit (LSL) of a selector, 0 when it is not valid: a far call through a bad IDC selector from a
 * driver header traps (000d, seen on a Centrino 6205 machine in rm_idc_16), so every IDC entry is checked before it is used. */
extern ULONG sel_rights(USHORT sel);
#pragma aux sel_rights = "movzx edx,dx" "xor eax,eax" "lar eax,edx" parm [dx] value [eax] modify [edx];
extern ULONG sel_limit(USHORT sel);
#pragma aux sel_limit = "movzx edx,dx" "xor eax,eax" "lsl eax,edx" parm [dx] value [eax] modify [edx];

static int idc_valid(USHORT sel, USHORT ofs, USHORT dsel)
{
   if (!sel || !(sel & 0xFFF8U) || (sel & 7))              /* null, LDT, or non-Ring-0 RPL selector */
      return 0;
   if ((sel_rights(sel) & 0xF800UL) != 0x9800UL)           /* present, DPL=0, code */
      return 0;
   if (ofs > sel_limit(sel))
      return 0;
   if (dsel && ((sel_rights(dsel) & 0x9000UL) != 0x9000UL))
      return 0;
   return 1;
}

static int idc_setup(void)
{
   if (rb_lin)
      return 0;
   rb_far = dd_rm16_far();
   rb_lin = (UCHAR *)rt_virt16_to_lin(rb_far);
   return rb_lin ? 0 : -1;
}

static int drv_find(const char *name8, USHORT *att)
{
   UCHAR *base, *h;
   ULONG  nx;
   USHORT n, i;

   base = (UCHAR *)KernSelToFlat(0x700000UL);
   if (!base)
      return -1;
   h = base + *(USHORT *)(base + *(USHORT *)(base + 0x0A));
   for (n = 0; n < 64 && h; n++) {
      for (i = 0; i < 8 && h[0x0A + i] == (UCHAR)name8[i]; i++) ;
      if (i == 8) {
         att[0] = *(USHORT *)(h + 6);
         att[1] = *(USHORT *)(h + 0x12);
         att[2] = *(USHORT *)(h + 8);
         att[3] = *(USHORT *)(h + 0x12);
         att[4] = 0;
         att[5] = *(USHORT *)(h + 0x14);
         if (!idc_valid(att[3], att[2], att[5]))
            return -3;                                  /* the header has no usable IDC entry (never call it) */
         return 0;
      }
      nx = *(ULONG *)h;
      if (nx == 0xFFFFFFFFUL)
         break;
      h = (UCHAR *)KernSelToFlat(nx);
   }
   return -2;
}

/* ---- Resource Manager registration (RESMGR$), the same calls Drv32's Rm1* wrappers make --------------------------------
 * The structures live in the DATA16 block rm_blk (the RM wants 16:16 pointers). Layout of that 384-byte block: */
#define RB_HDRV     0x000     /* ULONG driver handle                    */
#define RB_HADP     0x004     /* ULONG adapter handle                   */
#define RB_AHRES    0x008     /* AHRESOURCE: ULONG count, handles       */
#define RB_DRV      0x020     /* DRIVERSTRUCT (28 bytes)                */
#define RB_ADS      0x040     /* ADAPTERSTRUCT (24 bytes)               */
#define RB_ADJ      0x058     /* ADJUNCT (10 bytes)                     */
#define RB_RES      0x068     /* RESOURCESTRUCT (20 bytes)              */
#define RB_HRES     0x080     /* ULONG resource handle (out)            */
#define RB_NAME     0x090     /* 16 bytes                               */
#define RB_DESC     0x0A0     /* 32 bytes                               */
#define RB_VEND     0x0C0     /* 16 bytes                               */
#define RB_ADESC    0x0D0     /* 176 bytes (up to RB_RM_ATT)            */
#define RB_RM_ATT   384       /* rm_att (6 USHORTs, immediately after rm_blk) */
#define RB_PSD_ATT  396       /* psd_att (6 USHORTs, immediately after rm_att) */
static USHORT g_rm_stage;
static long   g_rm_rc = -1, g_rm_irq_rc = -1;
static void rb_str(USHORT off, USHORT max, const char *s)
{
   UCHAR *d = rb_lin + off;
   USHORT n = 0;
   if (!max)
      return;
   while (n + 1 < max && s[n]) {
      d[n] = (UCHAR)s[n];
      n++;
   }
   d[n] = 0;
}

static ULONG rb_rd(UCHAR off) { return *(ULONG *)(rb_lin + off); }
static void  rb_wr16(USHORT off, USHORT v) { *(USHORT *)(rb_lin + off) = v; }
static void  rb_wr32(USHORT off, ULONG v) { *(ULONG *)(rb_lin + off) = v; }

/* RM calls take C-ordered argument bytes (first argument first) */
static long rm_call2(ULONG fn, ULONG a, ULONG b)
{
   ULONG buf[2];
   long  rc;
   buf[0] = a; buf[1] = b;
   KernSerialize16BitDD();
   rc = (long)dd_rm_call(fn, buf, 8);
   KernUnserialize16BitDD();
   return rc;
}

static long rm_call2x(ULONG fn, ULONG a, ULONG b, ULONG c)
{
   ULONG buf[3];
   long  rc;
   buf[0] = a; buf[1] = b; buf[2] = c;
   KernSerialize16BitDD();
   rc = (long)dd_rm_call(fn, buf, 12);
   KernUnserialize16BitDD();
   return rc;
}

/* Register the driver and the adapter (PCI network controller) with the Resource Manager. INIT time. */
void rm_register(const char *adapter_name)
{
   ULONG buf[5];
   long  rc;

   g_rm_stage = 1;
   if (idc_setup() || drv_find("RESMGR$ ", (USHORT *)(rb_lin + RB_RM_ATT)))
      return;
   g_rm_stage = 2;
   rb_str(RB_NAME,  RB_DESC   - RB_NAME,  "R8169.OS2");
   rb_str(RB_DESC,  RB_VEND   - RB_DESC,  "Realtek Ethernet NDIS driver");
   rb_str(RB_VEND,  RB_ADESC  - RB_VEND,  "psmedley");
   rb_str(RB_ADESC, RB_RM_ATT - RB_ADESC, adapter_name);
   rb_wr32(RB_DRV + 0, rb_far + RB_NAME);             /* DrvrName     */
   rb_wr32(RB_DRV + 4, rb_far + RB_DESC);             /* DrvrDescript */
   rb_wr32(RB_DRV + 8, rb_far + RB_VEND);             /* VendorName   */
   rb_lin[RB_DRV + 12] = 1;                           /* MajorVer     */
   rb_lin[RB_DRV + 13] = 0;                           /* MinorVer     */
   rb_wr16(RB_DRV + 14, 2026);                        /* Date: year, month, day */
   rb_lin[RB_DRV + 16] = 12;
   rb_lin[RB_DRV + 17] = 1;
   rb_wr16(RB_DRV + 18, 0);                           /* DrvrFlags  DRF_STATIC  */
   rb_wr16(RB_DRV + 20, 4);                           /* DrvrType   DRT_NETWORK */
   rb_wr16(RB_DRV + 22, 0);                           /* DrvrSubType            */
   rb_wr32(RB_DRV + 24, 0);                           /* DrvrCallback           */
   rc = rm_call2(2, rb_far + RB_DRV, rb_far + RB_HDRV);          /* RMCreateDriver(pDriver, &hDriver) */
   g_rm_rc = rc;
   if (rc)
      return;
   g_rm_stage = 3;
   rb_wr32(RB_ADJ + 0, 0);                            /* ADJUNCT: pNextAdj, AdjLength, AdjType, Adapter_Number */
   rb_wr16(RB_ADJ + 4, 10);
   rb_wr16(RB_ADJ + 6, 2);                            /* ADJ_ADAPTER_NUMBER */
   rb_wr16(RB_ADJ + 8, 0);
   rb_wr32(RB_ADS + 0, rb_far + RB_ADESC);            /* AdaptDescriptName */
   rb_wr16(RB_ADS + 4, 0);                            /* AdaptFlags: AS_NO16MB_ADDRESS_LIMIT */
   rb_wr16(RB_ADS + 6, 2);                            /* BaseType AS_BASE_NETWORK */
   rb_wr16(RB_ADS + 8, 1);                            /* SubType  AS_SUB_ETHERNET */
   rb_wr16(RB_ADS + 10, 0);                           /* InterfaceType */
   rb_wr16(RB_ADS + 12, 4);                           /* HostBusType AS_HOSTBUS_PCI */
   rb_wr16(RB_ADS + 14, 0x30);                        /* HostBusWidth 32 bit */
   rb_wr32(RB_ADS + 16, rb_far + RB_ADJ);             /* pAdjunctList */
   rb_wr32(RB_ADS + 20, 0);
   rb_wr32(RB_AHRES, 0);                              /* no resources yet: the interrupt is added once it is hooked */
   /* RMCreateAdapter(hDriver, &hAdapter, pAdapter, hDevice, pAhResources) */
   buf[0] = rb_rd(RB_HDRV);
   buf[1] = rb_far + RB_HADP;
   buf[2] = rb_far + RB_ADS;
   buf[3] = 0;
   buf[4] = rb_far + RB_AHRES;
   KernSerialize16BitDD();
   rc = (long)dd_rm_call(4, buf, 20);
   KernUnserialize16BitDD();
   g_rm_rc = rc;
   if (rc)
      return;
   g_rm_stage = 4;
}

/* Add the interrupt we hooked (legacy line with its PCI pin, or the MSI vector) to the adapter's RM resources. */
void rm_irq_register(UCHAR level, UCHAR shared)
{
   USHORT i;
   long   rc;

   if (g_rm_stage < 4)
      return;
   for (i = 0; i < 20; i += 4)
      rb_wr32(RB_RES + i, 0);
   rb_wr32(RB_RES + 0, 2);                            /* RS_TYPE_IRQ */
   rb_wr16(RB_RES + 4, level);                        /* IRQLevel    */
   rb_wr16(RB_RES + 6, g_msi ? 0 : g_pci_pin);        /* PCIIrqPin (1 = INTA ...), 0 for MSI */
   rb_wr16(RB_RES + 8, shared ? 4 : 1);               /* RS_IRQ_SHARED / RS_IRQ_EXCLUSIVE */
   rb_wr32(RB_HRES, 0);
   rc = rm_call2x(8, rb_rd(RB_HDRV), rb_far + RB_HRES, rb_far + RB_RES);   /* RMAllocResource(hDriver, &hRes, pRes) */
   g_rm_irq_rc = rc;
   if (rc)
      return;
   {                                                   /* RMModifyResources(hDriver, hAdapter, RM_MODIFY_ADD, hRes) */
      UCHAR a[16];
      ULONG v;
      USHORT k;

      for (k = 0; k < 16; k++)
         a[k] = 0;
      v = rb_rd(RB_HDRV);   for (k = 0; k < 4; k++) a[k]     = (UCHAR)(v >> (8 * k));
      v = rb_rd(RB_HADP);   for (k = 0; k < 4; k++) a[4 + k] = (UCHAR)(v >> (8 * k));
      v = rb_rd(RB_HRES);   for (k = 0; k < 4; k++) a[10 + k] = (UCHAR)(v >> (8 * k));
      KernSerialize16BitDD();
      rc = (long)dd_rm_call(0x1B, a, 14);
      KernUnserialize16BitDD();
      g_rm_irq_rc = rc;
   }
}

/* The PSD is cdecl but does not preserve ebx/esi/edi (and its stack handling is not trusted): save every register and the stack pointer
 * in globals around the call and restore them after it. Serialised by KernSerialize16BitDD / single bring-up thread. */
ULONG g_psd_esp, g_psd_ret, g_msi_cnt, g_psd_req[2];
USHORT g_msi_addr[4];
UCHAR g_msi_v;
extern int psd_call3(ULONG fn, void *a, void *b, void *c);
#pragma aux psd_call3 = "pushad" "mov g_psd_esp,esp" "push ecx" "push ebx" "push edx" "call eax" "mov esp,g_psd_esp" "mov g_psd_ret,eax" "popad" "mov eax,g_psd_ret" parm [eax] [edx] [ebx] [ecx] value [eax] modify [eax ebx ecx edx esi edi];
extern int psd_call1(ULONG fn, void *a);
#pragma aux psd_call1 = "pushad" "mov g_psd_esp,esp" "push edx" "call eax" "mov esp,g_psd_esp" "mov g_psd_ret,eax" "popad" "mov eax,g_psd_ret" parm [eax] [edx] value [eax] modify [eax ebx ecx edx esi edi];
static UCHAR g_psd_ver[0x24];

/* msi_init (INIT time) attaches the ACPICA$ IDC; msi_alloc (bring-up) asks the
 * PSD for one MSI vector for our function. */
void msi_init(void)
{
   g_psd_attach_rc = (USHORT)(idc_setup() || drv_find("ACPICA$ ", (USHORT *)(rb_lin + RB_PSD_ATT)));
}

static int msi_alloc(UCHAR *irq)
{
   ULONG  tbl;
   int    rc;

   g_msi_cnt = 1; g_msi_v = 0;
   if (g_psd_attach_rc)
      return -1;
   if (!g_psd_tbl) {
      KernSerialize16BitDD();
      tbl = dd_psd_call();
      KernUnserialize16BitDD();
      if (!tbl || *(ULONG *)tbl != 0x8CUL)
         return -2;
      g_psd_req[0] = 0x8DUL;
      g_psd_req[1] = (ULONG)(void *)g_psd_ver;
      psd_call1(*(ULONG *)(tbl + 0x84), g_psd_req);
      g_psd_tbl = tbl;
   }
   g_msi_addr[0] = 0;
   g_msi_addr[1] = (USHORT)(g_pci_bdf >> 8);
   g_msi_addr[2] = (USHORT)((g_pci_bdf >> 3) & 0x1F);
   g_msi_addr[3] = (USHORT)(g_pci_bdf & 7);
   rc = psd_call3(*(ULONG *)(g_psd_tbl + 4), g_msi_addr, &g_msi_cnt, &g_msi_v);
   if (rc || !g_msi_v)
      return -3;
   *irq = g_msi_v;
   return 0;
}

int irq_hook(void)
{
   USHORT rc;
   UCHAR  mv = 0;

   if (g_irq_hooked)
      return 0;
   if (g_irq_force)                             /* PROTOCOL.INI IRQ = n */
      g_pci_irq = g_irq_force;

   if (!g_nomsi && !g_irq_force) {
      if (g_msi)
         mv = g_msi_irq;
      if (g_msi || msi_alloc(&mv) == 0) {
         g_msi_irq = mv;
         KernSerialize16BitDD();
         rc = dd_dh_setirq(dd_irq_offset(), mv, 0);
         KernUnserialize16BitDD();
         if (rc == 0) {
            g_msi = 1;
            g_pci_irq = mv;
            g_irq_hooked = 1;
            rm_irq_register(mv, 0);
            goto hooked;
         }
         /* vector allocated but SetIRQ refused: use the legacy line */
      }
   }
   if (g_pci_irq == 0 || g_pci_irq == 0xFF)
      return -1;
   KernSerialize16BitDD();
   rc = dd_dh_setirq(dd_irq_offset(), g_pci_irq, 1);
   KernUnserialize16BitDD();
   if (rc)
      return -2;
   g_irq_hooked = 1;
   rm_irq_register(g_pci_irq, 1);
hooked:
   ndis_set_irq(g_pci_irq);
   KernSerialize16BitDD();
   rc = dd_dh_settimer(dd_timer_offset());
   KernUnserialize16BitDD();
   g_tmr_hooked = (USHORT)(rc == 0);
   return 0;
}

void irq_unhook(void)
{
   if (g_irq_hooked) {
      KernSerialize16BitDD();
      if (g_tmr_hooked) {
         dd_dh_resettimer(dd_timer_offset());
         g_tmr_hooked = 0;
      }
      dd_dh_unsetirq(g_pci_irq);
      KernUnserialize16BitDD();
      g_irq_hooked = 0;
   }
}
