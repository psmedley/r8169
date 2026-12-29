/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * r8169_net.h - interface between the OS/2 code (os2/) and the chip code (rtl/).
 */
#ifndef R8169_NET_H
#define R8169_NET_H

#include "compat/linux_compat.h"

#define R8169_NUM_TX            256
#define R8169_NUM_RX            256
#define R8169_BUF_SIZE          2048            /* per TX and RX buffer       */
#define R8169_BUFS_PER_CHUNK    32              /* 64 KB physically contiguous */
#define R8169_NUM_CHUNKS        (R8169_NUM_TX / R8169_BUFS_PER_CHUNK)
#define R8169_CHUNK_SIZE        (R8169_BUFS_PER_CHUNK * R8169_BUF_SIZE)
#define R8169_RING_BYTES        (R8169_NUM_TX * 16)
#define R8169_MAX_FRAME         1514

struct r8169_mem {
	void *tx_ring, *rx_ring;                /* 4 KB each, 256-byte aligned */
	u32   tx_ring_phys, rx_ring_phys;
	u8   *tx_chunk[R8169_NUM_CHUNKS], *rx_chunk[R8169_NUM_CHUNKS];
	u32   tx_chunk_phys[R8169_NUM_CHUNKS], rx_chunk_phys[R8169_NUM_CHUNKS];
};

struct r8169_stats {
	u32 rx_frames, rx_errors, rx_dropped;
	u32 tx_frames, tx_full, tx_resets, sys_errors;
};

/* register snapshot for the status readout */
struct r8169_diag {
	u32 phystatus, chipcmd, intr_mask, intr_status;
	u32 bmcr, bmsr, advertise, lpa, ctrl1000, stat1000;
	u32 tx_queued, tx_owned;        /* not reclaimed / still with the chip */
	u32 timeouts;                   /* register handshakes that timed out  */
	const char *first_log;
	u32 pci_id, pci_cmd, pci_pm, pci_lnksta, pci_devsta;
};

/* rx_filter bits */
#define R8169_RX_DIRECTED       0x01
#define R8169_RX_BROADCAST      0x02
#define R8169_RX_PROMISC        0x04

/* -- provided by the OS layer ------------------------------------------------ */
u32    osl_ms(void);
int    osl_rx(const u8 *frame, u32 len);  /* non-zero: not taken, keep it in the ring */
void   osl_tx_lock(void);
void   osl_tx_unlock(void);
u32    osl_take_events(volatile u32 *p);  /* atomic read-and-clear */
void   osl_or_events(volatile u32 *p, u32 v);

/* -- provided by rtl/r8169_net.c --------------------------------------------- */
int    r8169_match(u16 vendor, u16 device, u16 subvendor, u16 subdevice);
const char *r8169_identify(const struct pci_dev *pdev, void *mmio);  /* chip name or NULL */
u32    r8169_xid(void);
const char *r8169_fw_name(void);                  /* "rtl_nic/...fw" or NULL   */
void   r8169_set_fw(const u8 *data, u32 len);
int    r8169_fw_loaded(void);
const char *r8169_fw_version(void);

void   r8169_set_memory(const struct r8169_mem *m);
int    r8169_start(const u8 *mac_override, u32 max_speed);   /* init chip + PHY; 0 = ok */
void   r8169_stop(void);
int    r8169_running(void);
const u8 *r8169_perm_mac(void);
const u8 *r8169_mac(void);
void   r8169_set_mac(const u8 *mac);
void   r8169_set_rx_filter(u32 filter, const u8 (*mc)[6], u32 mc_count);

int    r8169_irq(void);                   /* interrupt time: 1 = it was ours     */
int    r8169_service(void);               /* hook: 1 = call again soon           */
void   r8169_tick(void);                  /* link and TX watchdog                */
u8    *r8169_tx_reserve(void);            /* with osl_tx_lock held; NULL = full  */
void   r8169_tx_commit(u32 len);          /* with osl_tx_lock held; 0 = discard  */

u32    r8169_link_speed(void);            /* Mbit/s, 0 = no link                 */
int    r8169_full_duplex(void);
const struct r8169_stats *r8169_get_stats(void);
const char *r8169_last_log(void);
void   r8169_get_diag(struct r8169_diag *d);  /* not beside service/tick */

#endif
