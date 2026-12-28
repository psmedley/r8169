/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ndis.c - 32-bit NDIS 2.0.1 Ethernet MAC front end (from psmedley/r8151),
 * driving rtl/r8169_net.c.
 *
 *   - SYSTEM_REQUEST_BIND, OPEN/CLOSE_ADAPTER, RESET_MAC, SET_PACKET_FILTER,
 *     SET_STATION_ADDRESS, ADD/DELETE_MULTICAST_ADDRESS, UPDATE/CLEAR_STATISTICS,
 *     SET_LOOK_AHEAD.
 *   - Received frames are copied into one of 128 buffers below 64 KB selectors
 *     and indicated with ReceiveChain from the context hook.
 *   - Parses \IBMCOM\PROTOCOL.INI for the TCPIP_NIF binding and the optional
 *     [R8169_NIF] keys NETADDRESS, SPEED, MSI, IRQ and RM.
 */
#include "drv.h"
#include "ndis.h"

/* Compile-time layout assertions guaranteeing byte-for-byte agreement with ndis16.asm and OS/2 ABI */
#define NDIS_SIZE_IS(t, n)  typedef char ndis_chk_##t[(sizeof(t) == (n)) ? 1 : -1]
NDIS_SIZE_IS(RPH, 13);
NDIS_SIZE_IS(RP_INIT, 23);
NDIS_SIZE_IS(RP_GENIOCTL, 29);
NDIS_SIZE_IS(RP_RW, 26);
NDIS_SIZE_IS(RP_OPENCLOSE, 15);
typedef struct CommonChars   _t_cct;
typedef struct MACSpecChars  _t_sct;
typedef struct MACSpecStatus _t_sst;
typedef struct MACUpperDisp  _t_udt;
typedef struct MCAddrList    _t_mcal;
typedef struct ProtLowerDisp _t_ldt;
typedef struct RCBufferD     _t_rcb;
NDIS_SIZE_IS(_t_cct,  64);
NDIS_SIZE_IS(_t_sct,  96);
NDIS_SIZE_IS(_t_sst,  103);
NDIS_SIZE_IS(_t_udt,  28);
NDIS_SIZE_IS(_t_mcal, 260);
NDIS_SIZE_IS(_t_ldt,  32);
NDIS_SIZE_IS(_t_rcb,  8);

static struct ndis16_shared *g_ndis16;
static FARPTR16              g_ndis16_fp16;
static struct CommonChars    gProtCCT;
static struct ProtLowerDisp  gProtLDT;
static USHORT                g_ndis_reg;

/* Optional PROTOCOL.INI [R8169_NIF] settings */
UCHAR  g_cfg_mac_set;
UCHAR  g_cfg_mac[6];
ULONG  g_cfg_speed;

/* NDIS RX pool: 4 x 48640-byte fixed blocks mapped to g_ndis_rx_sel[0..3] */
static UCHAR   *g_rxp_va[RXP_N];
static FARPTR16 g_rxp_fp16[RXP_N];
static UCHAR    g_rxp_busy[RXP_N];
static USHORT   g_bufs_done;

void ndis_setup_16(USHORT data16_sel, USHORT off_ndis16)
{
   USHORT i;

   g_ndis16_fp16 = MAKE_FP16(data16_sel, off_ndis16);
   g_ndis16      = (struct ndis16_shared *)rt_virt16_to_lin(g_ndis16_fp16);
   if (g_ndis16)
      g_ndis16->cct.moduleDS = data16_sel;
   for (i = 0; i < RXP_N; i++)
      g_rxp_busy[i] = 2;
}

void ndis_set_registered(USHORT ok)
{
   g_ndis_reg = ok ? 1 : 0;
}

ULONG ndis_get_status(void)
{
   return g_ndis16 ? g_ndis16->sst.status : 0UL;
}

static void ndis_bufs(void)
{
   USHORT b, j, idx;

   if (g_bufs_done)
      return;
   g_bufs_done = 1;

   for (b = 0; b < 4; b++) {
      void *va = NULL;
      short sel = 0;
      ULONG sz = (ULONG)32 * RXP_SIZE;          /* 48640 = 0xBE00 bytes (< 64 KB) */
      ULONG alloc_sz = (sz + 4095UL) & ~4095UL;
      APIRET rc;

      if (!g_ndis_rx_sel[b])
         continue;
      rc = KernVMAlloc(alloc_sz, KEE_VMA_FIXED, &va, (void **)-1, &sel);
      if (rc != 0 || !va)
         continue;
      if (rt_dh_lin_to_gdt(g_ndis_rx_sel[b], (ULONG)va, sz) != 0) {
         KernVMFree(va);
         continue;
      }
      for (j = 0; j < 32; j++) {
         idx = (USHORT)(b * 32 + j);
         g_rxp_va[idx]   = (UCHAR *)va + (ULONG)j * RXP_SIZE;
         g_rxp_fp16[idx] = MAKE_FP16(g_ndis_rx_sel[b], (USHORT)(j * RXP_SIZE));
         g_rxp_busy[idx] = 0;
      }
   }
}

void ndis_set_link_speed(ULONG mbit)
{
   if (g_ndis16 && mbit)
      g_ndis16->sct.linkSpeed = mbit > 4000UL ? 4000000000UL : mbit * 1000000UL;
}

void ndis_set_irq(USHORT irq)
{
   if (g_ndis16)
      g_ndis16->sct.irq = irq;
}

/* ---- receive: buffer pool + ReceiveChain indication --------------------------------- */
static USHORT g_ind_off;
static USHORT g_ind_owner;
#define IND_WAIT_ROUNDS 16
static UCHAR  g_ind_pending;

/*
 * Called by rtl/r8169_net.c from the context hook for every good frame.
 * Returns non-zero when the frame cannot be taken now (indications off or all
 * buffers held by the protocol); it then stays in the hardware ring until
 * IndicationOn or ReceiveRelease arms the hook again.
 */
int osl_rx(const u8 *frame, u32 len)
{
   WORD     rc;
   USHORT   h;
   FARPTR16 rcb16, ind16;

   if (!g_ndis16 || !(g_ndis16->sst.status & SSTATUS_BOUND) ||
       !(g_ndis16->sst.status & SSTATUS_OPEN) || g_ndis16->sst.filter == 0)
      return 0;                                 /* nobody listening: drop */
   if (rt_lock_try(&g_ind_owner, (USHORT)(rt_cpu_id() + 1)))
      return 1;
   if (g_ind_off != 0) {
      rt_lock_release(&g_ind_owner);
      return 1;
   }
   for (h = 0; h < RXP_N; h++)
      if (g_rxp_busy[h] == 0)
         break;
   if (h == RXP_N) {
      g_ndis16->sst.recFrNoBuff++;
      rt_lock_release(&g_ind_owner);
      return 1;
   }
   g_rxp_busy[h] = 1;
   rt_movmem(g_rxp_va[h], frame, (USHORT)len);

   g_ndis16->sst.recFrames++;
   g_ndis16->sst.recBytes += len;
   if (frame[0] & STATION_ADDR_MC) {
      if (frame[0] == 0xFF && frame[1] == 0xFF && frame[2] == 0xFF &&
          frame[3] == 0xFF && frame[4] == 0xFF && frame[5] == 0xFF)
         g_ndis16->sst.recBCFrames++;
      else
         g_ndis16->sst.recMCFrames++;
   }
   g_ndis16->rcb[h].dbCount       = 1;
   g_ndis16->rcb[h].db[0].dataLen = (WORD)len;
   g_ndis16->rcb[h].db[0].pData   = g_rxp_fp16[h];
   g_ndis16->indicate             = 0xFF;

   rcb16 = g_ndis16_fp16 + (ULONG)((UCHAR *)&g_ndis16->rcb[h] - (UCHAR *)g_ndis16);
   ind16 = g_ndis16_fp16 + (ULONG)((UCHAR *)&g_ndis16->indicate - (UCHAR *)g_ndis16);

   rt_atomic_inc(&g_ind_off);
   rc = ndis16_call_rxchain(gProtLDT.pReceiveChain, g_ndis16->cct.moduleID, (WORD)len,
                            (WORD)(h + 1), rcb16, ind16, gProtCCT.moduleDS);
   if (g_ndis16->indicate)
      rt_atomic_dec_nz(&g_ind_off);
   if (rc != NDIS_WAIT_FOR_RELEASE)
      g_rxp_busy[h] = 0;
   g_ind_pending = 1;
   rt_lock_release(&g_ind_owner);
   return 0;
}

void ndis_hook_done(void)
{
   if (!g_ind_pending || !g_ndis16)
      return;
   g_ind_pending = 0;
   if (rt_lock_try(&g_ind_owner, (USHORT)(rt_cpu_id() + 1)))
      return;
   ndis16_call_indcomplete(gProtLDT.pIndicationComplete, g_ndis16->cct.moduleID, gProtCCT.moduleDS);
   rt_lock_release(&g_ind_owner);
}

/* NDIS packet filter and multicast list -> chip */
static void apply_rx_filter(void)
{
   u8     mc[MAX_MC_ADDRS][6];
   u32    filter = 0;
   USHORT i, n;
   WORD   f;

   if (!g_ndis16)
      return;
   f = (g_ndis16->sst.status & SSTATUS_OPEN) ? g_ndis16->sst.filter : 0;
   if (f & PACK_FILTER_DIRECT_MC)
      filter |= R8169_RX_DIRECTED;
   if (f & PACK_FILTER_BROADCAST)
      filter |= R8169_RX_BROADCAST;
   if (f & PACK_FILTER_PROMISCS)
      filter |= R8169_RX_PROMISC;
   n = g_ndis16->mcal.currMCAddrs;
   if (n > MAX_MC_ADDRS)
      n = MAX_MC_ADDRS;
   for (i = 0; i < n; i++)
      rt_movmem(mc[i], g_ndis16->mcal.mcAddr[i], 6);
   r8169_set_rx_filter(filter, (const u8 (*)[6])mc, n);
}

/* Start the adapter (task time) and publish its address and interrupt. */
static void adapter_up(void)
{
   USHORT i;

   if (!g_ndis16)
      return;
   if (drv_adapter_up()) {                      /* publish the chip's address anyway */
      for (i = 0; i < 6; i++)
         g_ndis16->sct.permStnAddr[i] = g_ndis16->sct.currStnAddr[i] = r8169_perm_mac()[i];
      return;
   }
   for (i = 0; i < 6; i++) {
      g_ndis16->sct.permStnAddr[i] = r8169_perm_mac()[i];
      g_ndis16->sct.currStnAddr[i] = r8169_mac()[i];
   }
   apply_rx_filter();
}

/* ---- NDIS 2.0.1 entry points (called from rt32.asm 16->32 thunks) ------------------- */
WORD __cdecl ndis_c_sysreq(DWORD param1, DWORD param2, WORD param3, WORD opcode)
{
   if (!g_ndis_reg || !g_ndis16)
      return NDIS_DRIVER_NOT_INIT;
   if (opcode != SYSTEM_REQUEST_BIND)
      return NDIS_INVALID_FUNCTION;
   if (!FP16_VALID(param1) || !FP16_VALID(param2) || param3 != 0)
      return NDIS_INVALID_PARAMETER;
   if (g_ndis16->sst.status & SSTATUS_BOUND)
      return NDIS_ALREADY_STARTED;

   ndis_bufs();
   adapter_up();

   copy_from_sel16(&gProtCCT, FP16_SEL(param1), FP16_OFF(param1), (USHORT)sizeof(gProtCCT));
   if (!FP16_VALID(gProtCCT.pLowDisp))
      return NDIS_INVALID_PARAMETER;
   copy_from_sel16(&gProtLDT, FP16_SEL(gProtCCT.pLowDisp), FP16_OFF(gProtCCT.pLowDisp), (USHORT)sizeof(gProtLDT));
   copy_to_sel16(FP16_SEL(param2), FP16_OFF(param2), &g_ndis16_fp16, (USHORT)sizeof(g_ndis16_fp16));
   g_ndis16->sst.status |= SSTATUS_BOUND | SSTATUS_HW_OK | SSTATUS_OPEN;
   return NDIS_SUCCESS;
}

static int mc_match(const UCHAR *a, const UCHAR *b)
{
   USHORT i;
   for (i = 0; i < STATION_ADDR_LEN; i++)
      if (a[i] != b[i])
         return 0;
   return 1;
}

WORD __cdecl ndis_c_genreq(WORD protID, WORD reqHandle, WORD param1, DWORD param2, WORD opcode)
{
   WORD   rc = NDIS_SUCCESS;
   USHORT i;

   (void)protID; (void)reqHandle;
   if (!g_ndis16)
      return NDIS_DRIVER_NOT_INIT;

   switch (opcode) {
   case OPEN_ADAPTER:
      g_ndis16->sst.status |= SSTATUS_OPEN | SSTATUS_HW_OK;
      adapter_up();
      apply_rx_filter();
      break;

   case CLOSE_ADAPTER:
      g_ndis16->sst.status &= ~SSTATUS_OPEN;
      apply_rx_filter();                        /* accept nothing */
      break;

   case SET_PACKET_FILTER:
      if (param2 != 0 || (param1 & PACK_FILTER_RESERVED)) {
         rc = NDIS_INVALID_PARAMETER;
      } else {
         g_ndis16->sst.filter = param1;
         if (param1 != 0)
            adapter_up();
         apply_rx_filter();
      }
      break;

   case SET_STATION_ADDRESS: {
      UCHAR mac[STATION_ADDR_LEN];

      if (param1 != 0 || !FP16_VALID(param2)) {
         rc = NDIS_INVALID_PARAMETER;
         break;
      }
      copy_from_sel16(mac, FP16_SEL(param2), FP16_OFF(param2), STATION_ADDR_LEN);
      if (mac[0] & STATION_ADDR_MC) {
         rc = NDIS_INVALID_PARAMETER;
      } else {
         for (i = 0; i < STATION_ADDR_LEN; i++)
            g_ndis16->sct.currStnAddr[i] = mac[i];
         r8169_set_mac(mac);
      }
      break;
   }

   case ADD_MULTICAST_ADDRESS: {
      UCHAR mac[STATION_ADDR_LEN];
      USHORT cnt;

      if (!FP16_VALID(param2)) {
         rc = NDIS_INVALID_PARAMETER;
         break;
      }
      copy_from_sel16(mac, FP16_SEL(param2), FP16_OFF(param2), STATION_ADDR_LEN);
      cnt = g_ndis16->mcal.currMCAddrs;
      for (i = 0; i < cnt && i < MAX_MC_ADDRS; i++)
         if (mc_match(g_ndis16->mcal.mcAddr[i], mac))
            break;
      if (i == cnt) {
         if (cnt >= MAX_MC_ADDRS) {
            rc = NDIS_OUT_OF_RESOURCE;
            break;
         }
         rt_setmem(g_ndis16->mcal.mcAddr[cnt], 0, 16);
         rt_movmem(g_ndis16->mcal.mcAddr[cnt], mac, STATION_ADDR_LEN);
         g_ndis16->mcal.currMCAddrs = (WORD)(cnt + 1);
      }
      apply_rx_filter();
      break;
   }

   case DELETE_MULTICAST_ADDRESS: {
      UCHAR mac[STATION_ADDR_LEN];
      USHORT cnt;

      if (!FP16_VALID(param2)) {
         rc = NDIS_INVALID_PARAMETER;
         break;
      }
      copy_from_sel16(mac, FP16_SEL(param2), FP16_OFF(param2), STATION_ADDR_LEN);
      cnt = g_ndis16->mcal.currMCAddrs;
      for (i = 0; i < cnt && i < MAX_MC_ADDRS; i++) {
         if (mc_match(g_ndis16->mcal.mcAddr[i], mac)) {
            if (i + 1 < cnt)
               rt_movmem(g_ndis16->mcal.mcAddr[i], g_ndis16->mcal.mcAddr[cnt - 1], 16);
            rt_setmem(g_ndis16->mcal.mcAddr[cnt - 1], 0, 16);
            g_ndis16->mcal.currMCAddrs = (WORD)(cnt - 1);
            apply_rx_filter();
            break;
         }
      }
      break;
   }

   case UPDATE_STATISTICS:
      drv_update_statistics();
      break;

   case SET_LOOK_AHEAD:
      break;

   case RESET_MAC:
      apply_rx_filter();
      break;

   case CLEAR_STATISTICS:
      g_ndis16->sst.recFrames = g_ndis16->sst.recBCFrames = g_ndis16->sst.recMCFrames = 0;
      g_ndis16->sst.recBytes  = g_ndis16->sst.recFrCRC = g_ndis16->sst.recFrNoBuff = 0;
      g_ndis16->sst.trFrames  = g_ndis16->sst.trBCFrames = g_ndis16->sst.trMCFrames = 0;
      g_ndis16->sst.trBytes   = g_ndis16->sst.trFrHW = 0;
      break;

   default:
      rc = NDIS_NOT_SUPPORTED;
   }
   return rc;
}

/* Copy a TxBufDescriptor into one ring buffer; returns its length, 0 = bad. */
static USHORT gather(UCHAR *g, FARPTR16 pTCBufferD_fp16)
{
   struct TCBufferD tcb;
   USHORT n = 0, i, k;

   if (!FP16_VALID(pTCBufferD_fp16))
      return 0;
   copy_from_sel16(&tcb, FP16_SEL(pTCBufferD_fp16), FP16_OFF(pTCBufferD_fp16), (USHORT)sizeof(tcb));
   if (tcb.immedLen) {
      if (tcb.immedLen > MAX_FRAME_SIZE || !FP16_VALID(tcb.pImmed))
         return 0;
      copy_from_sel16(g, FP16_SEL(tcb.pImmed), FP16_OFF(tcb.pImmed), tcb.immedLen);
      n = tcb.immedLen;
   }
   for (i = 0; i < tcb.dbCount && i < MAX_DATA_BLOCK_COUNT; i++) {
      k = tcb.db[i].dataLen;
      if (!k)
         continue;
      if ((ULONG)n + k > MAX_FRAME_SIZE)
         return 0;
      if (tcb.db[i].ptrType == 0) {             /* physical address */
         if (rt_dh_phys_to_gdt(tcb.db[i].pData, k, g_scr_tx_sel) != 0)
            return 0;
         copy_from_sel16(g + n, g_scr_tx_sel, 0, k);
      } else {
         if (!FP16_VALID(tcb.db[i].pData))
            return 0;
         copy_from_sel16(g + n, FP16_SEL(tcb.db[i].pData), FP16_OFF(tcb.db[i].pData), k);
      }
      n = (USHORT)(n + k);
   }
   return n < 14 ? 0 : n;
}

WORD __cdecl ndis_c_transmit(WORD protID, WORD reqHandle, FARPTR16 pTCBufferD_fp16)
{
   WORD   rc = NDIS_SUCCESS;
   USHORT n;
   UCHAR *g;

   (void)protID; (void)reqHandle;
   if (!g_ndis16 || !(g_ndis16->sst.status & SSTATUS_OPEN))
      return NDIS_INVALID_FUNCTION;

   /* The TX lock also covers g_scr_tx_sel. */
   osl_tx_lock();
   g = r8169_tx_reserve();
   if (!g) {
      if (r8169_running())
         rc = NDIS_OUT_OF_RESOURCE;
      else
         g_ndis16->sst.trFrHW++;                /* adapter down: discard */
   } else {
      n = gather(g, pTCBufferD_fp16);
      if (!n) {
         g_ndis16->sst.trFrHW++;
      } else {
         g_ndis16->sst.trFrames++;
         g_ndis16->sst.trBytes += n;
         if (g[0] == 0xFF && g[1] == 0xFF && g[2] == 0xFF &&
             g[3] == 0xFF && g[4] == 0xFF && g[5] == 0xFF)
            g_ndis16->sst.trBCFrames++;
         else if (g[0] & STATION_ADDR_MC)
            g_ndis16->sst.trMCFrames++;
         r8169_tx_commit(n);
      }
   }
   osl_tx_unlock();
   return rc;
}

WORD __cdecl ndis_c_transfer(FARPTR16 pBytesCopied, WORD frameOffset, FARPTR16 pTDBufferD)
{
   WORD zero = 0;

   (void)frameOffset; (void)pTDBufferD;
   if (FP16_VALID(pBytesCopied))
      copy_to_sel16(FP16_SEL(pBytesCopied), FP16_OFF(pBytesCopied), &zero, (USHORT)sizeof(zero));
   return NDIS_INVALID_FUNCTION;
}

WORD __cdecl ndis_c_release(WORD reqHandle)
{
   if (reqHandle >= 1 && reqHandle <= RXP_N) {
      g_rxp_busy[reqHandle - 1] = 0;
      if (g_ind_off == 0)
         hook_arm();
      return NDIS_SUCCESS;
   }
   return NDIS_INVALID_PARAMETER;
}

WORD __cdecl ndis_c_indoff(void)
{
   USHORT own;

   rt_cli();
   rt_atomic_inc(&g_ind_off);
   own = g_ind_owner;
   if (own != 0 && own != (USHORT)(rt_cpu_id() + 1))
      rt_wait_zero(&g_ind_owner, IND_WAIT_ROUNDS);
   return NDIS_SUCCESS;
}

WORD __cdecl ndis_c_indon(void)
{
   rt_atomic_dec_nz(&g_ind_off);
   if (g_ind_off == 0)
      hook_arm();
   rt_cli();
   return NDIS_SUCCESS;
}

/* ===== \IBMCOM\PROTOCOL.INI parser (fed from startup16.asm) ========================== */
USHORT g_lannum = 0;

#define PL_MAX 600
static char   g_pl[PL_MAX + 1];
static USHORT g_pln;
static UCHAR  g_sec;            /* 0 = other, 1 = [TCPIP_NIF], 2 = [R8169_NIF] */

static char lc(char c)
{
   return (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
}

static int eqn(const char *s, USHORT n, const char *t)
{
   USHORT i;

   for (i = 0; i < n; i++)
      if (t[i] == 0 || lc(s[i]) != t[i])
         return 0;
   return t[n] == 0;
}

static int hex_nib(char c)
{
   if (c >= '0' && c <= '9') return c - '0';
   if (c >= 'a' && c <= 'f') return c - 'a' + 10;
   if (c >= 'A' && c <= 'F') return c - 'A' + 10;
   return -1;
}

static ULONG parse_dec(const char *s)
{
   ULONG v = 0;

   while (*s == ' ' || *s == '\t' || *s == '"') s++;
   while (*s >= '0' && *s <= '9') {
      v = v * 10 + (ULONG)(*s - '0');
      s++;
   }
   return v;
}

static void parse_mac_str(const char *s)
{
   UCHAR mac[6];
   USHORT i = 0;

   while (*s == ' ' || *s == '\t' || *s == '"') s++;
   while (i < 6) {
      int hi, lo;
      while (*s == ':' || *s == '-' || *s == ' ') s++;
      hi = hex_nib(s[0]);
      lo = s[0] ? hex_nib(s[1]) : -1;
      if (hi < 0 || lo < 0)
         return;
      mac[i++] = (UCHAR)((hi << 4) | lo);
      s += 2;
   }
   if (!(mac[0] & 1)) {
      rt_movmem(g_cfg_mac, mac, 6);
      g_cfg_mac_set = 1;
   }
}

static void pi_line(char *l)
{
   char  *e, *k, *p, *v;
   USHORT idx;

   while (*l == ' ' || *l == '\t') l++;
   if (*l == 0 || *l == ';')
      return;
   if (*l == '[') {
      l++;
      e = l;
      while (*e && *e != ']') e++;
      while (e > l && (e[-1] == ' ' || e[-1] == '\t')) e--;
      if (eqn(l, (USHORT)(e - l), "tcpip_nif"))
         g_sec = 1;
      else if (eqn(l, (USHORT)(e - l), "r8169_nif"))
         g_sec = 2;
      else
         g_sec = 0;
      return;
   }
   if (!g_sec)
      return;
   k = l;
   p = l;
   while (*p && *p != '=') p++;
   if (*p != '=')
      return;
   e = p;
   while (e > k && (e[-1] == ' ' || e[-1] == '\t')) e--;
   v = p + 1;
   while (*v == ' ' || *v == '\t') v++;

   if (g_sec == 1 && eqn(k, (USHORT)(e - k), "bindings")) {
      idx = 0;
      for (;;) {
         char *a, *b;

         while (*v == ' ' || *v == '\t') v++;
         a = v;
         while (*v && *v != ',') v++;
         b = v;
         while (b > a && (b[-1] == ' ' || b[-1] == '\t')) b--;
         if (eqn(a, (USHORT)(b - a), "r8169_nif")) {
            g_lannum = idx;
            return;
         }
         if (*v == 0)
            return;
         v++;
         idx++;
      }
   } else if (g_sec == 2) {
      USHORT klen = (USHORT)(e - k);
      if (eqn(k, klen, "netaddress"))
         parse_mac_str(v);
      else if (eqn(k, klen, "speed"))
         g_cfg_speed = parse_dec(v);
      else if (eqn(k, klen, "msi"))
         g_nomsi = (UCHAR)(parse_dec(v) ? 0 : 1);
      else if (eqn(k, klen, "irq"))
         g_irq_force = (UCHAR)parse_dec(v);
      else if (eqn(k, klen, "rm"))
         g_norm = (UCHAR)(parse_dec(v) ? 0 : 1);
   }
}

void __cdecl ndis_pi_feed(void)
{
   USHORT i, n;
   char   c;

   if (!g_init16)
      return;
   n = g_init16->proto_len;
   if (n > INIT16_PBUF_SZ)
      n = INIT16_PBUF_SZ;
   for (i = 0; i < n; i++) {
      c = g_init16->proto_buf[i];
      if (c == '\n') {
         g_pl[g_pln] = 0;
         pi_line(g_pl);
         g_pln = 0;
      } else if (c != '\r' && c != 0x1A && g_pln < PL_MAX) {
         g_pl[g_pln++] = c;
      }
   }
}

void ndis_pi_flush(void)
{
   if (g_pln) {
      g_pl[g_pln] = 0;
      pi_line(g_pl);
      g_pln = 0;
   }
}
