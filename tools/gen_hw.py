#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Generate src/rtl/r8169_hw.inc from the upstream Linux r8169_main.c.

usage: gen_hw.py /path/to/linux/drivers/net/ethernet/realtek/r8169_main.c

The hardware layer (register definitions, chip table, MAC/PHY access and the
per-chip hw_start sequences) is copied from upstream by name, so that it can be
resynced with a newer kernel.  The only changes made to the text are:
  * GNU case ranges ("case A ... B:") are written out (wcc386 lacks them);
  * R8169_RX_BUF_SIZE is 2047, so RxMaxSize is 2048 and the chip itself drops
    frames that do not fit one 2 KB receive buffer.
r8169.h, r8169_phy_config.c and r8169_firmware.[ch] are copied unmodified.
"""
import os
import re
import sys

# Sections copied whole: from the first line to the line before the second.
RANGES = [
    ('#define FIRMWARE_8168D_1', 'static const struct pci_device_id'),
    ('enum rtl_registers {', 'struct ring_info {'),
]

# Definitions copied by name, in upstream order.
NAMES = """
rtl_lock_config_regs rtl_unlock_config_regs rtl_pci_commit rtl_mod_config2
rtl_mod_config5 r8169_mod_reg8_cond rtl_is_8125 rtl_is_8168evl_up
rtl_supports_eee rtl_read_mac_from_reg struct:rtl_cond rtl_loop_wait
rtl_loop_wait_high rtl_loop_wait_low macro:DECLARE_RTL_COND
r8168fp_adjust_ocp_cmd cond:rtl_eriar_cond _rtl_eri_write rtl_eri_write
_rtl_eri_read rtl_eri_read rtl_w0w1_eri rtl_eri_set_bits rtl_eri_clear_bits
rtl_ocp_reg_failure cond:rtl_ocp_gphy_cond r8168_phy_ocp_write
r8168_phy_ocp_read __r8168_mac_ocp_write r8168_mac_ocp_write
__r8168_mac_ocp_read r8168_mac_ocp_read r8168_mac_ocp_modify
rtl8168g_phy_suspend_quirk r8168g_mdio_write r8168g_mdio_read mac_mcu_write
rtl_is_8116af mac_mcu_read cond:rtl_phyar_cond r8169_mdio_write
r8169_mdio_read cond:rtl_ocpar_cond define:R8168DP_1_MDIO_ACCESS_BIT define:OOB_CMD_RESET define:OOB_CMD_DRIVER_START
define:OOB_CMD_DRIVER_STOP
r8168dp_2_mdio_start r8168dp_2_mdio_stop r8168dp_2_mdio_write
r8168dp_2_mdio_read rtl_writephy rtl_readphy cond:rtl_ephyar_cond
rtl_ephy_write rtl_ephy_read r8168dp_ocp_read r8168ep_ocp_read
r8168dp_ocp_write r8168ep_ocp_write r8168dp_oob_notify rtl8168_get_ocp_reg
cond:rtl_dp_ocp_read_cond cond:rtl_ep_ocp_read_cond cond:rtl_ocp_tx_cond
rtl8168ep_stop_cmac rtl8168dp_driver_start rtl8168ep_driver_start
rtl8125bp_driver_start rtl8168_driver_start rtl8168dp_driver_stop
rtl8168ep_driver_stop rtl8125bp_driver_stop rtl8168_driver_stop
r8168dp_check_dash r8168ep_check_dash rtl_dash_is_enabled rtl_get_dash_type
rtl_set_d3_pll_down rtl_reset_packet_filter cond:rtl_efusear_cond
rtl8168d_efuse_read rtl_get_events rtl_ack_events rtl_irq_disable
rtl_irq_enable rtl8169_irq_mask_and_ack rtl_link_chg_patch
rtl8169_get_chip_version rtl8169_get_extended_chip_version
rtl_rar_exgmac_set rtl8168h_2_get_adc_bias_ioffset rtl_rar_set rtl_init_rxcfg
rtl_jumbo_config cond:rtl_chipcmd_cond rtl_hw_reset
rtl_rx_close cond:rtl_npq_cond cond:rtl_txcfg_empty_cond
cond:rtl_rxtx_empty_cond cond:rtl_rxtx_empty_cond_2 rtl_wait_txrx_fifo_empty
rtl_disable_rxdvgate rtl_enable_rxdvgate rtl_set_tx_config_registers
rtl_set_rx_max_size rtl8169_set_magic_reg cond:rtl_csiar_cond rtl_csi_write
rtl_csi_read rtl_csi_mod rtl_disable_zrxdc_timeout rtl_set_aspm_entry_latency
rtl_set_def_aspm_entry_latency struct:ephy_info __rtl_ephy_init
define:rtl_ephy_init rtl_disable_clock_request rtl_enable_clock_request
rtl_pcie_state_l2l3_disable rtl_enable_exit_l1 rtl_disable_exit_l1
rtl_enable_ltr rtl_hw_aspm_clkreq_enable rtl_set_fifo_size
rtl8168g_set_pause_thresholds rtl_hw_start_8168b __rtl_hw_start_8168cp
rtl_hw_start_8168cp_1 rtl_hw_start_8168cp_2 rtl_hw_start_8168cp_3
rtl_hw_start_8168c_1 rtl_hw_start_8168c_2 rtl_hw_start_8168c_4
rtl_hw_start_8168d rtl_hw_start_8168d_4 rtl_hw_start_8168e_1
rtl_hw_start_8168e_2 rtl_hw_start_8168f rtl_hw_start_8168f_1
rtl_hw_start_8411 rtl_hw_start_8168g rtl_hw_start_8168g_1
rtl_hw_start_8168g_2 rtl8411b_fix_phy_down rtl_hw_start_8411_2
rtl_hw_start_8168h_1 rtl_hw_start_8168ep rtl_hw_start_8168ep_3
rtl_hw_start_8117 rtl_hw_start_8102e_1 rtl_hw_start_8102e_2
rtl_hw_start_8102e_3 rtl_hw_start_8401 rtl_hw_start_8105e_1
rtl_hw_start_8105e_2 rtl_hw_start_8402 rtl_hw_start_8106
cond:rtl_mac_ocp_e00e_cond rtl8125_set_rx_q_num
rtl8169_hw_enable_vec_mapping rtl_hw_start_8125_common rtl_hw_start_8125a_2
rtl_hw_start_8125b rtl_hw_start_8125d rtl_hw_start_8126a rtl_hw_start_8127a
rtl_hw_config rtl_hw_start_8125 rtl_hw_start_8168 rtl_hw_start_8169
rtl_set_eee_txidle_timer rtl_read_mac_address cond:rtl_link_list_ready_cond
r8168g_wait_ll_share_fifo_ready rtl_enable_tx_lpi rtl_hw_init_8168g
rtl_hw_init_8125 rtl_hw_initialize
""".split()


def block_to_brace(lines, i):
    """Lines from i to the closing brace in column 0."""
    j = i
    while not (lines[j].startswith('}')):
        j += 1
    return lines[i:j + 1]


def find(lines, name):
    kind, _, ident = name.rpartition(':')
    for i, line in enumerate(lines):
        if kind == 'struct':
            if line == 'struct %s {' % ident:
                return i, block_to_brace(lines, i)
        elif kind == 'cond':
            if line == 'DECLARE_RTL_COND(%s)' % ident:
                return i, block_to_brace(lines, i)
        elif kind == 'define':
            if re.match(r'#define %s\b' % ident, line):
                return i, [line]
        elif kind == 'macro':
            if line.startswith('#define %s(' % ident):
                j = i
                while lines[j].endswith('\\'):
                    j += 1
                return i, lines[i:j + 1]
        else:
            if line[:1].isspace() or line.startswith((' ', '#', '/', 'DECLARE')):
                continue
            if not re.search(r'(^|[\s*])%s\(' % ident, line):
                continue
            # a definition, not a prototype
            j = i
            while j < len(lines) and '{' not in lines[j] and not lines[j].endswith(';'):
                j += 1
            if lines[j].endswith(';'):
                continue
            start = i
            # return type on its own line(s)
            while start and lines[start - 1] and lines[start - 1].startswith(('static', 'u8', 'u16', 'u32')) \
                    and not lines[start - 1].endswith((';', ')', '}')):
                start -= 1
            return start, lines[start:i] + block_to_brace(lines, i)
    raise SystemExit('gen_hw.py: %s not found in upstream source' % name)


def enum_order(header):
    names = re.findall(r'^\t(RTL_GIGA_MAC_(?:VER_\d+|NONE))\b', header, re.M)
    return [n for n in names if n != 'RTL_GIGA_MAC_NONE']


def expand_ranges(text, order):
    def sub(m):
        lead, a, b = m.group(1), m.group(2), m.group(3)
        hi = order[-1] if b == 'RTL_GIGA_MAC_VER_LAST' else b
        sel = order[order.index(a):order.index(hi) + 1]
        return '\n'.join('%scase %s:' % (lead, n) for n in sel)
    text = re.sub(r'^(\t*)case (\w+) \.\.\. (\w+):', sub, text, flags=re.M)
    if ' ... ' in re.sub(r'/\*.*?\*/', '', text, flags=re.S).replace('(const char *fmt, ...)', ''):
        for n, line in enumerate(text.split('\n'), 1):
            if ' ... ' in line:
                raise SystemExit('gen_hw.py: unexpanded range: %s' % line)
    return text


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    src = sys.argv[1]
    lines = open(src, encoding='utf-8').read().split('\n')
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'rtl')
    header = open(os.path.join(os.path.dirname(os.path.abspath(src)), 'r8169.h')).read()
    order = enum_order(header)

    out = ['/* SPDX-License-Identifier: GPL-2.0-only */',
           '/* GENERATED by tools/gen_hw.py from the Linux r8169_main.c - do not edit. */',
           '/*',
           ' * Copyright (c) 2002 ShuChen <shuchen@realtek.com.tw>',
           ' * Copyright (c) 2003 - 2007 Francois Romieu <romieu@fr.zoreil.com>',
           ' * Copyright (c) a lot of people too. Please respect their work.',
           ' */', '']
    for first, last in RANGES:
        a = next(i for i, s in enumerate(lines) if s.startswith(first))
        b = next(i for i, s in enumerate(lines) if s.startswith(last))
        out += lines[a:b]
    out += ['typedef void (*rtl_generic_fct)(struct rtl8169_private *tp);', '',
            'static inline struct device *tp_to_dev(struct rtl8169_private *tp)', '{',
            '\treturn &tp->pci_dev->dev;', '}', '']
    found = [find(lines, n) for n in NAMES]
    for _, blk in sorted(found, key=lambda f: f[0]):
        out += blk + ['']

    text = expand_ranges('\n'.join(out), order)
    text, n = re.subn(r'^(#define R8169_RX_BUF_SIZE)\s+.*$', r'\1\t2047', text, flags=re.M)
    if n != 1:
        raise SystemExit('gen_hw.py: R8169_RX_BUF_SIZE not found')
    with open(os.path.join(root, 'r8169_hw.inc'), 'w', newline='\n') as f:
        f.write(text)
    print('r8169_hw.inc: %d lines, %d definitions' % (text.count('\n'), len(found)))


if __name__ == '__main__':
    main()
