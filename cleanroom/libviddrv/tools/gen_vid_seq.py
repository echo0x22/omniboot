#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
#
# clean-room implementation from specs/libviddrv/boot-path.md (section 7)
#
# Generates src/vid_seq_data.c from the normative register-sequence vectors
# of specs/libviddrv/vectors/*.tsv (the spec's data, which "win" over its
# prose).  Rows become table entries:
#
#   R  addr width            read (performed, value ignored)
#   W  addr width value      exact write
#   WM addr mask value width read-modify-write (any block, the width of the
#                            original's access): the bits outside the
#                            vector's `keep` column are set to the recorded
#                            value, the kept bits come from the register
#                            (older vectors without `keep`: a write that
#                            directly follows a read changes only the bits
#                            the original visibly changed, read ^ written)
#   RCHIP addr               the first read of the chip word: the sequence
#                            stops before its first write unless it is an
#                            HC16xx (upper half 0x1600), the chip the vectors
#                            were recorded for (boot-path.md 3)
#   WP addr slot             write of the physical address of allocation slot
#   WB addr count data ports run of byte writes cycling over a port pattern
#   CALL id args             SDK service (clock gate, sleep, allocation,
#                            cache write-back, ISR install, register_driver,
#                            printf)
#
# Usage: gen_vid_seq.py VECTOR_DIR > src/vid_seq_data.c
import os
import sys

VEC = sys.argv[1]

CALLS = ['printf', 'hc_clk_enable', 'usleep', 'msleep', 'udelay', 'malloc',
         'memalign', 'mmz_memalign', 'vPortCacheFlush',
         'xPortInterruptInstallISR', 'register_driver']
SYS_LO, SYS_HI = 0x18800000, 0x18801000


def load(name):
    rows = []
    with open(os.path.join(VEC, name + '.tsv')) as f:
        for line in f:
            if line.startswith('#') or line.startswith('step') or not line.strip():
                continue
            c = line.rstrip('\n').split('\t')
            rows.append(c)
    return rows


strings = []


def sid(s):
    if s not in strings:
        strings.append(s)
    return strings.index(s)


class Gen:
    def __init__(self):
        self.ops = []
        self.bytes = []
        self.chip_checked = False

    def table(self, name, rows):
        ops = []
        allocs = []          # [phys or None] per allocation slot
        last = {}            # addr -> ('R'|'W', value)
        i = 0
        while i < len(rows):
            r = rows[i]
            op = r[1]
            if op == 'CALL':
                svc, arg = r[2], r[3]
                if svc not in CALLS:
                    raise SystemExit('unknown service %s' % svc)
                a = arg.split()
                if svc == 'printf':
                    ops.append(('CALL', 'VC_PRINTF', sid(arg.strip('"')), 0))
                elif svc in ('hc_clk_enable', 'usleep', 'msleep', 'udelay'):
                    ops.append(('CALL', 'VC_' + svc.upper(), int(a[0], 0), 0))
                elif svc == 'malloc':
                    pass     # internal data structures: not reproduced 1:1
                elif svc == 'memalign':
                    allocs.append(None)
                    ops.append(('CALL', 'VC_MEMALIGN', len(allocs) - 1,
                                int(a[1], 0) | (int(a[0], 0).bit_length() - 1) << 24))
                elif svc == 'mmz_memalign':
                    allocs.append(None)
                    ops.append(('CALL', 'VC_MMZ', len(allocs) - 1,
                                int(a[2], 0) | (int(a[1], 0).bit_length() - 1) << 24))
                elif svc == 'vPortCacheFlush':
                    va = int(a[0], 0)
                    # the most recent allocation without a known address
                    k = max(j for j, v in enumerate(allocs) if v is None)
                    allocs[k] = va & 0x1fffffff
                    ops.append(('CALL', 'VC_FLUSH', k, int(a[1], 0)))
                elif svc == 'xPortInterruptInstallISR':
                    ops.append(('CALL', 'VC_ISR', int(a[0], 0), 0))
                elif svc == 'register_driver':
                    ops.append(('CALL', 'VC_REGISTER', sid(a[0].strip('"')), 0))
                i += 1
                continue
            addr, width = int(r[2], 16), int(r[3])
            val = int(r[4], 16)
            keep = int(r[7], 16) if len(r) > 7 and r[7] else None
            if op == 'R':
                if addr == SYS_LO and not self.chip_checked and name == 'dis_init':
                    if (val >> 16) != 0x1600:
                        raise SystemExit('vectors not recorded on an HC16xx (chip word %#x)' % val)
                    ops.append(('RCHIP', addr, width, 0))
                    self.chip_checked = True
                    last[addr] = ('R', val)
                    i += 1
                    continue
                ops.append(('R', addr, width, 0))
                last[addr] = ('R', val)
                i += 1
                continue
            # W
            if width == 1:
                # periodic byte-port run?  (e.g. TV encoder table ports)
                run = self.byte_run(rows, i)
                if run:
                    n, ports = run
                    base = int(rows[i][2], 16)
                    off = len(self.bytes)
                    for k in range(n):
                        self.bytes.append(int(rows[i + k][4], 16))
                    packed = 0
                    for k, p in enumerate(ports):
                        packed |= (p - base) << (8 * k)
                    ops.append(('WB', base, off, n | len(ports) << 24, packed))
                    for k in range(n):
                        last[int(rows[i + k][2], 16)] = ('W', int(rows[i + k][4], 16))
                    i += n
                    continue
            prev = ops[-1] if ops else None
            phys = [k for k, v in enumerate(allocs) if v is not None and v == val]
            if phys and val >= 0x00100000:
                ops.append(('WP', addr, width, phys[0]))
            elif keep is not None and (width == 4 or not SYS_LO <= addr < SYS_HI):
                ops.append(('WM', addr, ~keep & ((1 << (8 * width)) - 1), val, width))
            elif (SYS_LO <= addr < SYS_HI and prev and prev[0] == 'R'
                  and prev[1] == addr and last.get(addr, ('', 0))[0] == 'R'):
                ops.append(('WM', addr, last[addr][1] ^ val, val, 4))
            else:
                ops.append(('W', addr, width, val))
            last[addr] = ('W', val)
            i += 1
        return ops

    @staticmethod
    def byte_run(rows, i):
        """At least 64 byte writes whose addresses repeat with period 2..4."""
        for p in (3, 2, 4):
            ports = []
            for k in range(p):
                if (i + k >= len(rows) or rows[i + k][1] != 'W' or rows[i + k][3] != '1'
                        or (len(rows[i + k]) > 7 and rows[i + k][7])):
                    break
                ports.append(int(rows[i + k][2], 16))
            if len(ports) != p or len(set(ports)) != p:
                continue
            n = 0
            while (i + n < len(rows) and rows[i + n][1] == 'W' and rows[i + n][3] == '1'
                   and int(rows[i + n][2], 16) == ports[n % p]
                   and not (len(rows[i + n]) > 7 and rows[i + n][7])):
                n += 1
            n -= n % p
            if n >= 64:
                return n, ports
        return None


def pq_vblank_rows(rows):
    """The part of the PQ vblank interrupt between the status acknowledge
    and the next status read: the PQ callback."""
    start = next(i for i, r in enumerate(rows)
                 if r[1] == 'W' and r[2] == '0x18808004') + 1
    end = next(i for i in range(start, len(rows))
               if rows[i][1] == 'R' and rows[i][2] == '0x18808004')
    return rows[start:end]


g = Gen()
tables = [
    ('vid_seq_dis_init', g.table('dis_init', load('init_llav_dis_init'))),
    ('vid_seq_tvsys_15p', g.table('tvsys', load('ioctl_DIS_SET_TVSYS_15p'))),
    ('vid_seq_pq_vblank', g.table('pq', pq_vblank_rows(load('ioctl_PQ_START+vblank_isr')))),
]

out = sys.stdout
out.write('''// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/boot-path.md (section 7)
 *
 * GENERATED by tools/gen_vid_seq.py from the spec's normative vectors
 * (init_llav_dis_init, ioctl_DIS_SET_TVSYS_15p, ioctl_PQ_START+vblank_isr).
 * Do not edit; regenerate.
 */
#include "vid_seq.h"

''')
out.write('const char *const vid_seq_str[] = {\n')
for s in strings:
    out.write('\t"%s",\n' % s.replace('"', '\\"'))
out.write('};\n\n')
out.write('const uint8_t vid_seq_bytes[%d] = {\n' % len(g.bytes))
for k in range(0, len(g.bytes), 12):
    out.write('\t' + ' '.join('0x%02x,' % b for b in g.bytes[k:k + 12]) + '\n')
out.write('};\n\n')
for name, ops in tables:
    out.write('const struct vid_op %s[%d] = {\n' % (name, len(ops)))
    for o in ops:
        if o[0] == 'R':
            out.write('\t{ VS_R, %d, 0, 0x%08x, 0, 0, 0 },\n' % (o[2], o[1]))
        elif o[0] == 'RCHIP':
            out.write('\t{ VS_RCHIP, %d, 0, 0x%08x, 0, 0, 0 },\n' % (o[2], o[1]))
        elif o[0] == 'W':
            out.write('\t{ VS_W, %d, 0, 0x%08x, 0x%x, 0, 0 },\n' % (o[2], o[1], o[3]))
        elif o[0] == 'WM':
            out.write('\t{ VS_WM, %d, 0, 0x%08x, 0x%x, 0x%x, 0 },\n' % (o[4], o[1], o[3], o[2]))
        elif o[0] == 'WP':
            out.write('\t{ VS_WP, %d, %d, 0x%08x, 0, 0, 0 },\n' % (o[2], o[3], o[1]))
        elif o[0] == 'WB':
            out.write('\t{ VS_WB, 1, 0, 0x%08x, %d, 0x%x, 0x%x },\n' % (o[1], o[2], o[3], o[4]))
        else:
            out.write('\t{ VS_CALL, 0, %s, 0x%x, 0x%x, 0, 0 },\n' % (o[1], o[2], o[3]))
    out.write('};\nconst unsigned int %s_len = %d;\n\n' % (name, len(ops)))
