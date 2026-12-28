/* SPDX-License-Identifier: GPL-2.0-only */
/* mock_nic.h - a register file that completes the handshakes rtl/ waits for. */
/* ---- mock registers -------------------------------------------------------- */
static u8  regs[0x10000];
static u16 mac_ocp[0x10000], phy_ocp[0x10000], phy_pages[0x10000][32];
static u32 mock_xid_reg;
static unsigned long phy_writes, doorbells;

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
	if (o == 0x3e) {                        /* IntrStatus: write 1 to clear */
		u16 cur;

		memcpy(&cur, regs + o, 2);
		v = cur & ~v;
	}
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

