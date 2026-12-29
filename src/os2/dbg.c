/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * dbg.c - status readout: "type \dev\r8169$".
 */
#include "drv.h"
#include "ndis.h"

static char   g_out[1536];
static USHORT g_len, g_pos;

static void puts_out(const char *s)
{
   while (*s && g_len < sizeof(g_out) - 1)
      g_out[g_len++] = *s++;
}

static void putnum(ULONG v, ULONG base, USHORT min)
{
   char   buf[12];
   char   out[13];
   USHORT n = 0, i = 0;

   do {
      buf[n++] = "0123456789ABCDEF"[v % base];
      v /= base;
   } while ((v || n < min) && n < sizeof(buf));
   while (n)
      out[i++] = buf[--n];
   out[i] = 0;
   puts_out(out);
}

static void field(const char *name, ULONG v)
{
   puts_out(name);
   putnum(v, 10, 1);
}

static void hex(const char *name, ULONG v)
{
   puts_out(name);
   putnum(v, 16, 4);
}

static void build(void)
{
   const struct r8169_stats *st = r8169_get_stats();
   const u8 *mac = r8169_running() ? r8169_mac() : r8169_perm_mac();
   struct r8169_diag d;
   USHORT i;

   g_len = 0;
   puts_out(DRV_NAME " " DRV_VERSION " (" UPSTREAM_VER ")\r\nchip:     ");
   puts_out(drv_chip_name());
   puts_out("  XID ");
   putnum(r8169_xid(), 16, 3);
   puts_out("  PCI ");
   putnum(g_pci_bdf >> 8, 16, 2);
   puts_out(":");
   putnum((g_pci_bdf >> 3) & 31, 16, 2);
   puts_out(".");
   putnum(g_pci_bdf & 7, 16, 1);
   puts_out("\r\nstate:    ");
   puts_out(r8169_running() ? "running" : "not started");
   puts_out(g_msi ? "  MSI " : "  IRQ ");
   putnum(g_pci_irq, 10, 1);
   puts_out("\r\nMAC:      ");
   for (i = 0; i < 6; i++) {
      if (i)
         puts_out(":");
      putnum(mac[i], 16, 2);
   }
   puts_out("\r\nlink:     ");
   if (r8169_link_speed()) {
      putnum(r8169_link_speed(), 10, 1);
      puts_out(r8169_full_duplex() ? " Mbit/s full duplex" : " Mbit/s half duplex");
   } else {
      puts_out("down");
   }
   puts_out("\r\nfirmware: ");
   puts_out(r8169_fw_loaded() ? r8169_fw_version() : r8169_fw_name() ? "not loaded" : "none needed");
   field("\r\nrx:       ", st->rx_frames);
   field(" frames, errors ", st->rx_errors);
   field(", dropped ", st->rx_dropped);
   field("\r\ntx:       ", st->tx_frames);
   field(" frames, ring full ", st->tx_full);
   field(", resets ", st->tx_resets);
   field("\r\nirq:      ", g_irq_count);
   field(" ours, other ", g_irq_other);
   field(", timer ticks ", g_tmr_ticks);
   field("\r\nNDIS:     status ", ndis_get_status());
   field("\r\nhook:     ", g_hook_runs);
   puts_out(" runs");
   if (drv_diag(&d) == 0) {
      field("; timeouts ", d.timeouts);
      puts_out(", first: ");
      puts_out(d.first_log);
      hex("\r\nchip reg: PHYstatus ", d.phystatus);
      hex(" ChipCmd ", d.chipcmd);
      hex(" IntrMask ", d.intr_mask);
      hex(" IntrStatus ", d.intr_status);
      hex("\r\nphy:      BMCR ", d.bmcr);
      hex(" BMSR ", d.bmsr);
      hex(" ADV ", d.advertise);
      hex(" LPA ", d.lpa);
      hex(" CTRL1000 ", d.ctrl1000);
      hex(" STAT1000 ", d.stat1000);
      hex("\r\npci:      ID ", d.pci_id);
      hex(" CMD ", d.pci_cmd);
      hex(" BAR ", g_bar_phys);
      hex(" PM ", d.pci_pm);
      hex(" LNKSTA ", d.pci_lnksta);
      hex(" DEVSTA ", d.pci_devsta);
      field("\r\ntx ring:  queued ", d.tx_queued);
      field(", not sent by the chip ", d.tx_owned);
   }
   puts_out("\r\nlast msg: ");
   puts_out(r8169_last_log());
   puts_out("\r\n");
}

/* The text is built at the first read and handed out in as many as it takes. */
USHORT dbg_read(ULONG phys, USHORT max_len, USHORT first)
{
   USHORT n;
   void  *dst;

   if (first) {
      build();
      g_pos = 0;
   }
   n = (USHORT)(g_len - g_pos);
   if (n > max_len)
      n = max_len;
   if (!n)
      return 0;
   dst = phys_ioremap(phys, (ULONG)max_len);
   if (!dst)
      return 0;
   rt_movmem(dst, g_out + g_pos, n);
   phys_iounmap(dst);
   g_pos = (USHORT)(g_pos + n);
   return n;
}
