/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mem.c - GDT selectors, descriptor rings, DMA buffers and physical mapping.
 *
 * Five GDT selectors are allocated at INIT: four for the NDIS ReceiveChain
 * buffer blocks and one scratch selector for TransmitChain blocks that are
 * given as physical addresses.  The NIC sees 16 buffers of 64 KB (8 transmit,
 * 8 receive), each physically contiguous, and one 8 KB block for the rings.
 */
#include "drv.h"

#define RINGS_SIZE  (2UL * 4096UL)

USHORT g_ndis_rx_sel[4];
USHORT g_scr_tx_sel;

static struct r8169_mem g_rmem;

/* Fixed, physically contiguous memory below 4 GB; *phys gets its address. */
static void *alloc_dma(ULONG size, u32 *phys)
{
   void *va = NULL;
   short sel = 0;
   KEEVMPageList pl[20];
   ULONG nrpages = 0;

   if (KernVMAlloc(size, KEE_VMA_FIXED | KEE_VMA_CONTIG, &va, (void **)-1, &sel) != 0 || !va)
      return NULL;
   if (KernLinToPageList(va, size, pl, &nrpages) != 0 || nrpages < 1 || pl[0].size < size) {
      KernVMFree(va);
      return NULL;
   }
   *phys = (u32)pl[0].addr;
   return va;
}

void *mem_alloc_fixed(ULONG size)
{
   void *va = NULL;
   short sel = 0;

   if (KernVMAlloc(size, KEE_VMA_FIXED, &va, (void **)-1, &sel) != 0)
      return NULL;
   return va;
}

int mem_init(void)
{
   UCHAR *rings;
   u32    phys;
   USHORT i;

   if (!g_init16 || rt_dh_alloc_gdt16(5))
      return -1;
   for (i = 0; i < 4; i++)
      g_ndis_rx_sel[i] = g_init16->gdt_sels[i];
   g_scr_tx_sel = g_init16->gdt_sels[4];

   rings = (UCHAR *)alloc_dma(RINGS_SIZE, &phys);
   if (!rings)
      return -2;
   rt_setmem(rings, 0, (USHORT)RINGS_SIZE);
   g_rmem.tx_ring = rings;
   g_rmem.tx_ring_phys = phys;
   g_rmem.rx_ring = rings + 4096;
   g_rmem.rx_ring_phys = phys + 4096;

   /* Nothing is freed on failure: the driver is then not installed. */
   for (i = 0; i < R8169_NUM_CHUNKS; i++) {
      g_rmem.tx_chunk[i] = (u8 *)alloc_dma(R8169_CHUNK_SIZE, &g_rmem.tx_chunk_phys[i]);
      g_rmem.rx_chunk[i] = (u8 *)alloc_dma(R8169_CHUNK_SIZE, &g_rmem.rx_chunk_phys[i]);
      if (!g_rmem.tx_chunk[i] || !g_rmem.rx_chunk[i])
         return -3;
   }
   return 0;
}

void mem_get(struct r8169_mem *m)
{
   rt_movmem(m, &g_rmem, (USHORT)sizeof(g_rmem));
}

void *phys_ioremap(ULONG phys, ULONG size)
{
   ULONG off  = phys & 0xFFFUL;
   ULONG base = phys & ~0xFFFUL;
   ULONG len  = (size + off + 0xFFFUL) & ~0xFFFUL;
   void *va   = NULL;
   short sel  = 0;

   if (!len)
      len = 4096UL;
   if (KernVMAlloc(len, KEE_VMA_PHYS, &va, (void **)&base, &sel) != 0 || !va)
      return NULL;
   return (void *)((UCHAR *)va + off);
}

void phys_iounmap(void *va)
{
   if (va)
      KernVMFree((void *)(((ULONG)va) & ~0xFFFUL));
}
