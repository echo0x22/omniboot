// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room test harness (host only): MUSB host register model plus an
 * emulated Bulk-Only mass-storage device.  Written from the public MUSB
 * programming model, USB 2.0 ch. 9, USB MSC BOT 1.0 and SCSI SPC/SBC.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sim.h"
#include "cr_io.h"
#include "cr_musb_regs.h"

#define EP0_MPS		64
#define DEV_EP_IN	1	/* 0x81 */
#define DEV_EP_OUT	2	/* 0x02 */
#define MAX_DATA	(1024 * 512 + 512)
#define SPARSE_BYTES	(64u << 20)

enum tok { ACK, NAK, STALL, NORESP };

static struct sim_dev_cfg cfg;
static struct sim_stats st;
static struct sim_faults flt;
static uint8_t *disk;		/* NULL: sparse (pattern + sector 0) */
static uint8_t sector0[4096];
static uint32_t ss = 512;	/* sector size */
static int read_fails;

#define CBW_LOG_MAX	4096
static uint8_t cbw_log[CBW_LOG_MAX][31];
static size_t cbw_n;
#define SETUP_LOG_MAX	1024
static uint8_t setup_log[SETUP_LOG_MAX][8];
static size_t setup_n;

static uint8_t pattern(uint64_t byte)
{
	return (uint8_t)(byte / 512 * 7 + byte % 512 * 3 + (byte >> 16));
}

static void disk_rd(uint64_t lba, uint8_t *dst, uint32_t cnt)
{
	uint64_t i, off = lba * ss, n = (uint64_t)cnt * ss;

	if (disk) {
		memcpy(dst, disk + off, n);
		return;
	}
	for (i = 0; i < n; i++)
		dst[i] = off + i < ss ? sector0[off + i] : pattern(off + i);
}

static void disk_wr(uint64_t off, const uint8_t *src, uint32_t n)
{
	uint32_t i;

	if (disk) {
		memcpy(disk + off, src, n);
		return;
	}
	for (i = 0; i < n; i++)
		if (off + i < ss)
			sector0[off + i] = src[i];
}

void sim_cfg_read_fail(int n)
{
	read_fails = n;
}

uint8_t *sim_sector0(void)
{
	return sector0;
}

size_t sim_cbw_count(void)
{
	return cbw_n;
}

const uint8_t *sim_cbw(size_t i)
{
	return i < cbw_n ? cbw_log[i] : NULL;
}

size_t sim_setup_count(void)
{
	return setup_n;
}

const uint8_t *sim_setup(size_t i)
{
	return i < setup_n ? setup_log[i] : NULL;
}

void sim_logs_clear(void)
{
	cbw_n = setup_n = 0;
}

uint8_t sim_read_byte(uint64_t lba, uint32_t off)
{
	uint8_t b[4096];

	disk_rd(lba, b, 1);
	return b[off];
}
static uint64_t clk_us;

/* ---- controller state ---- */
static uint8_t regs[0x400];	/* plain byte registers */
static uint8_t intrusb;
static int attached;
static int in_reset;

struct hwep {
	uint16_t txcsr, rxcsr;
	uint16_t txmaxp, rxmaxp;
	uint8_t txtype, rxtype;
	uint8_t tx[1024];
	uint32_t txlen;
	uint8_t rx[1024];
	uint32_t rxlen, rxpos;
	int htog_tx, htog_rx;	/* host-side toggles */
	int rx_pending;		/* REQPKT outstanding (device NAKing) */
	int tx_pending;		/* TXPKTRDY outstanding */
};
static struct hwep ep[2];
static uint16_t csr0;
static int ep0_in_pending;

/* ---- device topology ---- */
#define SD_MAX		8
#define SD_MSC		1
#define SD_HUB		2
#define HUB_PORTS_MAX	8
#define PS_CONNECTION	0x0001
#define PS_ENABLE	0x0002
#define PS_RESET	0x0010
#define PS_POWER	0x0100
#define PS_LOW		0x0200
#define PS_HIGH		0x0400

struct sdev {
	int kind;
	int addr, pending_addr, config;
	int speed;		/* 1 low, 2 full, 3 high */
	int present;		/* physically plugged in */
	int parent;		/* hub index, -1 = root port */
	int port;
	uint16_t vid, pid;
	/* hub */
	int nports;
	uint16_t pst[HUB_PORTS_MAX + 1], pch[HUB_PORTS_MAX + 1];
	int child[HUB_PORTS_MAX + 1];
	uint32_t appear_ms[HUB_PORTS_MAX + 1];
	uint32_t reset_ms[HUB_PORTS_MAX + 1];
	uint32_t reset_done[HUB_PORTS_MAX + 1];
	uint32_t conn_at[HUB_PORTS_MAX + 1];	/* when CONNECTION rose */
};

static struct sdev sd[SD_MAX];
static int nsd, root_dev = -1, msc_idx = -1, ctl_target = -1;
#define MSCD (sd[msc_idx])

static int hs_neg;
static int root_mute;		/* root device present but silent */
static uint32_t detach_at_ms;	/* timed root detach, 0 = none */
static uint64_t rx_due_us;	/* bulk IN packet ready at */
static int tog_in, tog_out, halt_in, halt_out;
static uint8_t setup_pkt[8];
static uint8_t ctl_buf[256];
static int ctl_len, ctl_pos, ctl_stall;

enum bstate { B_CBW, B_DIN, B_DOUT, B_CSW };
static enum bstate bs;
static uint8_t data[MAX_DATA];
static uint32_t din_len, din_pos, host_len, tag, residue;
static int need_zlp;
static uint8_t status;
static uint32_t dout_lba, dout_len, dout_got;
static int naks_left;
static uint8_t sk, asc, ascq;
static int tur_fails;

/* ---- write log ---- */
#define LOG_MAX 4096
static struct sim_wr wlog[LOG_MAX];
static size_t wlog_n;
static int wlog_on;

static void log_wr(unsigned int off, unsigned int w, uint32_t v)
{
	if (wlog_on && wlog_n < LOG_MAX) {
		wlog[wlog_n].off = off;
		wlog[wlog_n].width = w;
		wlog[wlog_n].val = v;
		wlog_n++;
	}
}

void sim_log_start(void)
{
	wlog_n = 0;
	wlog_on = 1;
}

size_t sim_log_count(void)
{
	return wlog_n;
}

const struct sim_wr *sim_log_get(size_t i)
{
	return i < wlog_n ? &wlog[i] : NULL;
}

struct sim_stats *sim_stats(void)
{
	return &st;
}

struct sim_faults *sim_faults(void)
{
	return &flt;
}

uint8_t *sim_disk(void)
{
	return disk;
}

uint32_t sim_clock_ms(void)
{
	return (uint32_t)(clk_us / 1000);
}

static uint16_t bulk_mps(void)
{
	return MSCD.speed == 3 ? 512 : 64;
}

static uint32_t now_ms(void)
{
	return (uint32_t)(clk_us / 1000);
}

static void dev_bus_reset(void)
{
	st.config = 0;
	tog_in = tog_out = 0;
	halt_in = halt_out = 0;
	bs = B_CBW;
	need_zlp = 0;
}

void sim_reset(const struct sim_dev_cfg *c)
{
	uint32_t i;

	cfg = *c;
	if (!cfg.nblocks)
		cfg.nblocks = 2048;
	memset(&st, 0, sizeof(st));
	memset(&flt, 0, sizeof(flt));
	memset(regs, 0, sizeof(regs));
	memset(ep, 0, sizeof(ep));
	csr0 = 0;
	ep0_in_pending = 0;
	intrusb = 0;
	attached = 0;
	in_reset = 0;
	hs_neg = 0;
	root_mute = 0;
	detach_at_ms = 0;
	rx_due_us = 0;
	free(disk);
	disk = NULL;
	ss = cfg.sector_size ? cfg.sector_size : 512;
	read_fails = cfg.read_fail;
	memset(sector0, 0, sizeof(sector0));
	cbw_n = setup_n = 0;
	if ((uint64_t)cfg.nblocks * ss <= SPARSE_BYTES) {
		disk = malloc((size_t)cfg.nblocks * ss);
		for (i = 0; i < cfg.nblocks * ss; i++)
			disk[i] = pattern(i);
	}
	sk = asc = ascq = 0;
	tur_fails = cfg.tur_not_ready;
	wlog_on = 0;
	memset(sd, 0, sizeof(sd));
	nsd = 0;
	msc_idx = sim_add_dev(SD_MSC, -1, 0, cfg.high_speed ? 3 : 2);
	dev_bus_reset();
	st.set_address = -1;
	st.min_debounce_ms = 0xffffffffu;
}

/* reset of device i (bus reset on its upstream port) */
static void dreset(int i)
{
	struct sdev *d = &sd[i];
	int p;

	d->addr = 0;
	d->pending_addr = -1;
	d->config = 0;
	if (d->kind == SD_MSC) {
		dev_bus_reset();
		return;
	}
	for (p = 1; p <= d->nports; p++) {
		d->pst[p] = 0;		/* ports lose power */
		d->pch[p] = 0;
		d->reset_done[p] = 0;
		if (d->child[p] >= 0)
			dreset(d->child[p]);
	}
}

int sim_add_dev(int kind, int parent, int port, int speed)
{
	struct sdev *d = &sd[nsd];
	int p;

	d->kind = kind;
	d->parent = parent;
	d->port = port;
	d->speed = speed;
	d->pending_addr = -1;
	d->present = 1;
	d->vid = kind == SD_HUB ? 0x1a40 : 0x1234;
	d->pid = kind == SD_HUB ? 0x0101 : 0x5678;
	for (p = 0; p <= HUB_PORTS_MAX; p++) {
		d->child[p] = -1;
		d->reset_ms[p] = 15;
	}
	if (parent < 0) {
		root_dev = nsd;
	} else {
		sd[parent].child[port] = nsd;
	}
	return nsd++;
}

int sim_add_hub(int parent, int port, int nports, int speed)
{
	int h;

	if (parent < 0) {		/* replaces the stick on the root */
		sd[msc_idx].parent = -2;
		root_dev = -1;
	}
	h = sim_add_dev(SD_HUB, parent, port, speed);
	sd[h].nports = nports;
	return h;
}

void sim_move_msc(int hub, int port, uint32_t appear_ms)
{
	struct sdev *m = &MSCD;

	if (m->parent >= 0)
		sd[m->parent].child[m->port] = -1;
	else if (root_dev == msc_idx)
		root_dev = -1;
	m->parent = hub;
	m->port = port;
	m->present = appear_ms == 0;
	sd[hub].child[port] = msc_idx;
	sd[hub].appear_ms[port] = appear_ms;
}

void sim_port_reset_time(int hub, int port, uint32_t ms)
{
	sd[hub].reset_ms[port] = ms;
}

void sim_hub_unplug(int hub, int port)
{
	struct sdev *h = &sd[hub];
	int c = h->child[port];

	if (c >= 0)
		sd[c].present = 0;
	if (h->pst[port] & PS_CONNECTION)
		h->pch[port] |= 0x0001;
	if (h->pst[port] & PS_ENABLE)
		h->pch[port] |= 0x0002;
	h->pst[port] &= (uint16_t)~(PS_CONNECTION | PS_ENABLE | PS_HIGH |
				    PS_LOW);
}

int sim_dev_addr(int i)
{
	return sd[i].addr;
}

int sim_msc_index(void)
{
	return msc_idx;
}

/* time-driven hub events: late plug-ins, reset completion */
static void hub_update(int hi)
{
	struct sdev *h = &sd[hi];
	int p, c;

	for (p = 1; p <= h->nports; p++) {
		c = h->child[p];
		if (c >= 0 && !sd[c].present && h->appear_ms[p] &&
		    now_ms() >= h->appear_ms[p]) {
			sd[c].present = 1;
			h->appear_ms[p] = 0;
			if (h->pst[p] & PS_POWER) {
				h->pst[p] |= PS_CONNECTION;
				h->pch[p] |= 0x0001;
				h->conn_at[p] = now_ms();
			}
		}
		if ((h->pst[p] & PS_RESET) && now_ms() >= h->reset_done[p]) {
			h->pst[p] &= (uint16_t)~PS_RESET;
			h->pch[p] |= 0x0010;
			if (c >= 0 && sd[c].present) {
				h->pst[p] |= PS_ENABLE;
				if (sd[c].speed == 3 && h->speed == 3)
					h->pst[p] |= PS_HIGH;
				else if (sd[c].speed == 1)
					h->pst[p] |= PS_LOW;
				dreset(c);
			}
		}
	}
}

static void update_all(void)
{
	int i;

	for (i = 0; i < nsd; i++)
		if (sd[i].kind == SD_HUB)
			hub_update(i);
}

static int reachable(int i)
{
	struct sdev *d = &sd[i];

	if (!d->present)
		return 0;
	if (d->parent == -1)
		return attached && root_dev == i && !root_mute &&
		       (regs[MUSB_DEVCTL] & MUSB_DEVCTL_SESSION);
	if (d->parent < 0)
		return 0;
	return reachable(d->parent) &&
	       (sd[d->parent].pst[d->port] & PS_ENABLE);
}

/* the link speed a device runs at: capped by its hub chain */
static int link_speed(int i)
{
	int s = sd[i].speed, p;

	for (p = sd[i].parent; p >= 0; p = sd[p].parent)
		if (sd[p].speed == 2 && s == 3)
			s = 2;
	if (sd[i].parent == -1 && s == 3 && !hs_neg)
		s = 2;
	return s;
}

static int find_dev(int addr)
{
	int i, f = -1, n = 0;

	update_all();
	for (i = 0; i < nsd; i++)
		if (reachable(i) && sd[i].addr == addr) {
			f = i;
			n++;
		}
	if (n > 1)
		st.addr0_collisions++;
	return f;
}

static void unplug_msc(void)
{
	if (MSCD.parent >= 0)
		sim_hub_unplug(MSCD.parent, MSCD.port);
	else
		sim_attach(0);
}

void sim_root_mute(int mute)
{
	root_mute = mute;
}

void sim_detach_at(uint32_t ms)
{
	detach_at_ms = ms;
}

static void timed_events(void)
{
	if (detach_at_ms && now_ms() >= detach_at_ms) {
		detach_at_ms = 0;
		sim_attach(0);
	}
}

void sim_attach(int a)
{
	if (a && !attached)
		intrusb |= MUSB_INTR_CONNECT;
	if (!a && attached)
		intrusb |= MUSB_INTR_DISCONNECT;
	attached = a;
	if (!a)
		hs_neg = 0;
}

uint8_t sim_reg8(unsigned int off)
{
	return regs[off & 0x3ff];
}

/* ---- descriptors ---- */
static int build_config(uint8_t *b)
{
	static const uint8_t c[32] = {
		9, 2, 32, 0, 1, 1, 0, 0x80, 50,
		9, 4, 0, 0, 2, 8, 6, 0x50, 0,
		7, 5, 0x81, 2, 0, 0, 0,
		7, 5, 0x02, 2, 0, 0, 0,
	};
	memcpy(b, c, sizeof(c));
	b[22] = b[29] = (uint8_t)bulk_mps();
	b[23] = b[30] = (uint8_t)(bulk_mps() >> 8);
	return 32;
}

static void msc_setup(void)
{
	uint8_t rt = setup_pkt[0], rq = setup_pkt[1];
	uint16_t val = (uint16_t)(setup_pkt[2] | setup_pkt[3] << 8);
	uint16_t idx = (uint16_t)(setup_pkt[4] | setup_pkt[5] << 8);
	uint16_t wlen = (uint16_t)(setup_pkt[6] | setup_pkt[7] << 8);
	static const uint8_t ddesc[18] = {
		18, 1, 0x00, 0x02, 0, 0, 0, EP0_MPS, 0x34, 0x12, 0x78, 0x56,
		0x00, 0x01, 1, 2, 3, 1,
	};

	ctl_len = 0;
	ctl_pos = 0;
	ctl_stall = 0;
	if (rt == 0x80 && rq == 6 && (val >> 8) == 1) {
		memcpy(ctl_buf, ddesc, 18);
		ctl_len = 18;
	} else if (rt == 0x80 && rq == 6 && (val >> 8) == 2) {
		ctl_len = build_config(ctl_buf);
	} else if (rt == 0x00 && rq == 9) {
		st.config = val;
		tog_in = tog_out = 0;
	} else if (rt == 0xa1 && rq == 0xfe) {
		if (cfg.stall_get_max_lun) {
			ctl_stall = 1;
		} else {
			ctl_buf[0] = cfg.max_lun;
			ctl_len = 1;
		}
	} else if (rt == 0x21 && rq == 0xff) {
		st.bot_resets++;
		bs = B_CBW;
		need_zlp = 0;
	} else if (rt == 0x02 && rq == 1 && val == 0) {
		st.clear_halts++;
		if (idx == 0x81) {
			halt_in = 0;
			tog_in = 0;
		} else if (idx == 0x02) {
			halt_out = 0;
			tog_out = 0;
		} else {
			ctl_stall = 1;
		}
	} else {
		ctl_stall = 1;
	}
	if (ctl_len > wlen)
		ctl_len = wlen;
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void hub_setup(int hi)
{
	struct sdev *h = &sd[hi];
	uint8_t rt = setup_pkt[0], rq = setup_pkt[1];
	uint16_t val = (uint16_t)(setup_pkt[2] | setup_pkt[3] << 8);
	uint16_t idx = (uint16_t)(setup_pkt[4] | setup_pkt[5] << 8);
	uint16_t wlen = (uint16_t)(setup_pkt[6] | setup_pkt[7] << 8);
	static const uint8_t cfgd[25] = {
		9, 2, 25, 0, 1, 1, 0, 0xe0, 0,
		9, 4, 0, 0, 1, 9, 0, 0, 0,
		7, 5, 0x81, 3, 1, 0, 12,
	};
	int c;

	ctl_len = ctl_pos = ctl_stall = 0;
	hub_update(hi);
	if (rt == 0x80 && rq == 6 && (val >> 8) == 1) {
		static const uint8_t dd[18] = { 18, 1, 0, 2, 9, 0, 1, EP0_MPS,
			0, 0, 0, 0, 0, 1, 0, 0, 0, 1 };
		memcpy(ctl_buf, dd, 18);
		put_le16(ctl_buf + 8, h->vid);
		put_le16(ctl_buf + 10, h->pid);
		ctl_len = 18;
	} else if (rt == 0x80 && rq == 6 && (val >> 8) == 2) {
		memcpy(ctl_buf, cfgd, sizeof(cfgd));
		ctl_len = sizeof(cfgd);
	} else if (rt == 0xa0 && rq == 6 && (val >> 8) == 0x29) {
		static const uint8_t hd[9] = { 9, 0x29, 0, 0xe0, 0, 50, 100,
					       0, 0xff };
		memcpy(ctl_buf, hd, 9);
		ctl_buf[2] = (uint8_t)h->nports;
		ctl_len = 9;
	} else if (rt == 0x00 && rq == 9) {
		h->config = val;
	} else if (rt == 0xa0 && rq == 0) {
		memset(ctl_buf, 0, 4);
		ctl_len = 4;
	} else if ((rt == 0xa3 || rt == 0x23) && idx >= 1 &&
		   idx <= h->nports) {
		c = h->child[idx];
		if (rt == 0xa3 && rq == 0) {
			put_le16(ctl_buf, h->pst[idx]);
			put_le16(ctl_buf + 2, h->pch[idx]);
			ctl_len = 4;
			st.hub_status_reads++;
		} else if (rq == 3 && val == 8) {	/* PORT_POWER */
			h->pst[idx] |= PS_POWER;
			if (c >= 0 && sd[c].present &&
			    !(h->pst[idx] & PS_CONNECTION)) {
				h->pst[idx] |= PS_CONNECTION;
				h->pch[idx] |= 0x0001;
				h->conn_at[idx] = now_ms();
			}
		} else if (rq == 3 && val == 4) {	/* PORT_RESET */
			st.hub_port_resets++;
			if (h->pst[idx] & PS_CONNECTION &&
			    now_ms() - h->conn_at[idx] < st.min_debounce_ms)
				st.min_debounce_ms = now_ms() - h->conn_at[idx];
			if (h->pst[idx] & PS_CONNECTION) {
				h->pst[idx] |= PS_RESET;
				h->pst[idx] &= (uint16_t)~(PS_ENABLE |
							   PS_HIGH | PS_LOW);
				h->reset_done[idx] = now_ms() +
						     h->reset_ms[idx];
			}
		} else if (rq == 1 && val == 1) {	/* PORT_ENABLE off */
			h->pst[idx] &= (uint16_t)~PS_ENABLE;
		} else if (rq == 1 && val == 8) {	/* PORT_POWER off */
			h->pst[idx] = 0;
		} else if (rq == 1 && val >= 16 && val <= 20) {
			h->pch[idx] &= (uint16_t)~(1u << (val - 16));
		} else {
			ctl_stall = 1;
		}
	} else {
		ctl_stall = 1;
	}
	if (ctl_len > wlen)
		ctl_len = wlen;
}

static void setup_dispatch(int i)
{
	uint8_t rt = setup_pkt[0], rq = setup_pkt[1];

	ctl_target = i;
	if (rt == 0x00 && rq == 5) {		/* SET_ADDRESS, any device */
		ctl_len = ctl_pos = ctl_stall = 0;
		sd[i].pending_addr = setup_pkt[2] & 0x7f;
		return;
	}
	if (sd[i].kind == SD_HUB)
		hub_setup(i);
	else
		msc_setup();
}

/* ---- BOT / SCSI ---- */
static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	       (uint32_t)p[3] << 24;
}

static void set_sense(uint8_t k, uint8_t a, uint8_t q)
{
	sk = k;
	asc = a;
	ascq = q;
}

static void cmd_fail(int dir_in, uint8_t k, uint8_t a, uint8_t q)
{
	set_sense(k, a, q);
	status = 1;
	residue = host_len;
	if (host_len) {
		if (dir_in)
			halt_in = 1;
		else
			halt_out = 1;
	}
	bs = B_CSW;
}

static void cmd_data_in(uint32_t n, int dir_in)
{
	if (!dir_in && host_len) {
		st.proto_errors++;
		cmd_fail(0, 5, 0x24, 0);
		return;
	}
	if (n > host_len)
		n = host_len;
	din_len = n;
	din_pos = 0;
	residue = host_len - n;
	status = 0;
	need_zlp = 0;
	if (flt.stall_next_data_in && host_len) {
		flt.stall_next_data_in = 0;
		cmd_fail(1, 3, 0x11, 0);	/* medium error */
		return;
	}
	bs = n ? B_DIN : B_CSW;
	if (!n && host_len)
		halt_in = 1;	/* nothing to send: stall the pipe */
}

static void dev_cbw(const uint8_t *p, uint32_t n)
{
	const uint8_t *cdb = p + 15;
	int dir_in = p[12] & 0x80;
	uint32_t lba, cnt;

	if (n != 31 || le32(p) != 0x43425355u) {
		st.proto_errors++;
		halt_in = halt_out = 1;
		return;
	}
	st.cbws++;
	if (cbw_n < CBW_LOG_MAX)
		memcpy(cbw_log[cbw_n++], p, 31);
	if (flt.unplug_after_cbws && st.cbws >= flt.unplug_after_cbws) {
		flt.unplug_after_cbws = 0;
		unplug_msc();
		return;
	}
	if (flt.vbus_error_after_cbws && st.cbws >= flt.vbus_error_after_cbws) {
		flt.vbus_error_after_cbws = 0;
		intrusb |= MUSB_INTR_VBUSERROR;	/* spurious: nothing else */
	}
	if (flt.babble_after_cbws && st.cbws >= flt.babble_after_cbws) {
		flt.babble_after_cbws = 0;
		intrusb |= MUSB_INTR_BABBLE;
		/* the core ends the session; the command is lost */
		regs[MUSB_DEVCTL] &= (uint8_t)~MUSB_DEVCTL_SESSION;
		return;
	}
	tag = le32(p + 4);
	host_len = le32(p + 8);
	status = 0;
	residue = 0;
	if (p[13] > cfg.max_lun) {
		cmd_fail(dir_in, 5, 0x25, 0);
		return;
	}
	switch (cdb[0]) {
	case 0x00:	/* TEST UNIT READY */
		residue = host_len;
		if (cfg.tur_key) {
			set_sense(cfg.tur_key, cfg.tur_asc, cfg.tur_ascq);
			status = 1;
		} else if (tur_fails > 0) {
			tur_fails--;
			set_sense(2, 0x04, 0x01);
			status = 1;
		}
		bs = B_CSW;
		break;
	case 0x03:	/* REQUEST SENSE */
		memset(data, 0, 18);
		data[0] = 0x70;
		data[2] = sk;
		data[7] = 10;
		data[12] = asc;
		data[13] = ascq;
		set_sense(0, 0, 0);
		cmd_data_in(cdb[4] < 18 ? cdb[4] : 18, dir_in);
		break;
	case 0x12:	/* INQUIRY */
		memset(data, 0, 36);
		data[1] = 0x80;
		data[2] = 4;
		data[4] = 31;
		memcpy(data + 8, "CRTEST  ", 8);
		memcpy(data + 16, "RAMDISK         ", 16);
		memcpy(data + 32, "1.00", 4);
		cmd_data_in(cdb[4] < 36 ? cdb[4] : 36, dir_in);
		break;
	case 0x1a:	/* MODE SENSE(6) */
		memset(data, 0, 4);
		data[0] = 3;
		data[2] = cfg.write_protect ? 0x80 : 0;
		cmd_data_in(cdb[4] < 4 ? cdb[4] : 4, dir_in);
		break;
	case 0x25:	/* READ CAPACITY(10) */
		if (cfg.rc_unit_attention) {
			cmd_fail(dir_in, 6, 0x29, 0);
			break;
		}
		put_be32(data, cfg.nblocks - 1);
		put_be32(data + 4, ss);
		cmd_data_in(8, dir_in);
		break;
	case 0x28:	/* READ(10) */
		lba = be32(cdb + 2);
		cnt = (uint32_t)(cdb[7] << 8 | cdb[8]);
		if (lba + cnt > cfg.nblocks || cnt * ss > sizeof(data) ||
		    cnt * ss != host_len) {
			st.proto_errors += cnt * ss != host_len;
			cmd_fail(dir_in, 5, 0x21, 0);
			break;
		}
		if (read_fails > 0) {
			read_fails--;
			cmd_fail(dir_in, 3, 0x11, 0);	/* medium error */
			break;
		}
		disk_rd(lba, data, cnt);
		if (flt.short_read_next) {
			int lie = flt.short_read_next == 2;

			flt.short_read_next = 0;
			cmd_data_in(cnt * ss / 2, dir_in);
			if (lie)
				residue = 0;
			break;
		}
		cmd_data_in(cnt * ss, dir_in);
		break;
	case 0x2a:	/* WRITE(10) */
		lba = be32(cdb + 2);
		cnt = (uint32_t)(cdb[7] << 8 | cdb[8]);
		if (dir_in || cnt * ss != host_len) {
			st.proto_errors++;
			cmd_fail(dir_in, 5, 0x24, 0);
			break;
		}
		if (cfg.write_protect || lba + cnt > cfg.nblocks) {
			cmd_fail(0, cfg.write_protect ? 7 : 5,
				 cfg.write_protect ? 0x27 : 0x21, 0);
			break;
		}
		dout_lba = lba;
		dout_len = host_len;
		dout_got = 0;
		bs = dout_len ? B_DOUT : B_CSW;
		break;
	default:
		cmd_fail(dir_in, 5, 0x20, 0);
		break;
	}
	if (bs == B_CSW)
		naks_left = cfg.nak_before_csw;
}

/* device answers an IN token on bulk endpoint 'epn' */
static enum tok dev_bulk_in(int epn, uint8_t *pkt, uint32_t *n, int *tog)
{
	uint32_t chunk;

	if (epn != DEV_EP_IN)
		return NORESP;
	if (halt_in)
		return STALL;
	*tog = tog_in;
	switch (bs) {
	case B_DIN:
		if (need_zlp) {
			*n = 0;
			need_zlp = 0;
			bs = B_CSW;
			naks_left = cfg.nak_before_csw;
			break;
		}
		chunk = din_len - din_pos;
		if (chunk > bulk_mps())
			chunk = bulk_mps();
		memcpy(pkt, data + din_pos, chunk);
		din_pos += chunk;
		*n = chunk;
		if (din_pos == din_len) {
			if (din_len == host_len || chunk < bulk_mps()) {
				bs = B_CSW;
				naks_left = cfg.nak_before_csw;
			} else {
				need_zlp = 1;
			}
		}
		break;
	case B_CSW:
		if (naks_left > 0) {
			naks_left--;
			return NAK;
		}
		pkt[0] = 'U'; pkt[1] = 'S'; pkt[2] = 'B'; pkt[3] = 'S';
		if (flt.bad_csw_sig) {
			flt.bad_csw_sig = 0;
			pkt[3] = 'X';
		}
		pkt[4] = (uint8_t)tag;
		pkt[5] = (uint8_t)(tag >> 8);
		pkt[6] = (uint8_t)(tag >> 16);
		pkt[7] = (uint8_t)(tag >> 24);
		pkt[8] = (uint8_t)residue;
		pkt[9] = (uint8_t)(residue >> 8);
		pkt[10] = (uint8_t)(residue >> 16);
		pkt[11] = (uint8_t)(residue >> 24);
		pkt[12] = status;
		*n = 13;
		bs = B_CBW;
		break;
	default:
		return NAK;	/* nothing to say: host is out of phase */
	}
	tog_in ^= 1;
	return ACK;
}

static enum tok dev_bulk_out(int epn, const uint8_t *pkt, uint32_t n,
			     int tog)
{
	if (epn != DEV_EP_OUT)
		return NORESP;
	if (halt_out)
		return STALL;
	if (tog != tog_out) {
		st.toggle_errors++;
		return ACK;	/* duplicate: acknowledged and dropped */
	}
	tog_out ^= 1;
	switch (bs) {
	case B_CBW:
		dev_cbw(pkt, n);
		break;
	case B_DOUT:
		if (dout_got + n > dout_len) {
			st.proto_errors++;
			n = dout_len - dout_got;
		}
		disk_wr((uint64_t)dout_lba * ss + dout_got, pkt, n);
		dout_got += n;
		if (dout_got == dout_len) {
			bs = B_CSW;
			residue = 0;
			status = 0;
			naks_left = cfg.nak_before_csw;
		}
		break;
	default:
		st.proto_errors++;
		break;
	}
	return ACK;
}

/* ---- controller behaviour ---- */
/* expected transaction-translator target of a device (USB 2.0 11.14) */
static void expect_tt(int i, int *hub, int *port)
{
	int d = i, p;

	*hub = *port = 0;
	if (link_speed(i) == 3)
		return;
	for (p = sd[i].parent; p >= 0; d = p, p = sd[p].parent) {
		if (link_speed(p) == 3) {
			*hub = sd[p].addr;
			*port = sd[d].port;
			return;
		}
	}
}

/* device addressed by the target registers of hardware ep 'hw', with
 * speed and split-transaction checks; -1 if nobody answers */
static int target_dev(int hw, int rx, uint8_t type)
{
	unsigned int fa = rx ? MUSB_RXFUNCADDR(hw) : MUSB_TXFUNCADDR(hw);
	int i, hub, port, sp;

	i = find_dev(regs[fa]);
	if (i < 0) {
		st.addr_errors++;
		return -1;
	}
	sp = link_speed(i);
	if ((type & 0xc0) != (sp == 3 ? 0x40 : sp == 2 ? 0x80 : 0xc0))
		st.speed_errors++;
	expect_tt(i, &hub, &port);
	if ((regs[fa + 2] & 0x7f) != hub || regs[fa + 3] != port)
		st.tt_errors++;
	return i;
}

static void ep0_do_in(void)
{
	struct hwep *e = &ep[0];
	uint32_t chunk;

	if (target_dev(0, 1, regs[MUSB_TYPE0]) != ctl_target) {
		csr0 |= MUSB_CSR0_H_ERROR;
		return;
	}
	if (csr0 & MUSB_CSR0_H_STATUSPKT) {	/* status IN */
		if (ctl_stall) {
			csr0 |= MUSB_CSR0_H_RXSTALL;
			return;
		}
		e->rxlen = 0;
		e->rxpos = 0;
		csr0 |= MUSB_CSR0_RXPKTRDY;
		if (sd[ctl_target].pending_addr >= 0) {
			sd[ctl_target].addr = sd[ctl_target].pending_addr;
			if (ctl_target == msc_idx)
				st.set_address = sd[ctl_target].addr;
			sd[ctl_target].pending_addr = -1;
		}
		return;
	}
	if (ctl_stall) {
		csr0 |= MUSB_CSR0_H_RXSTALL;
		return;
	}
	chunk = (uint32_t)(ctl_len - ctl_pos);
	if (chunk > EP0_MPS)
		chunk = EP0_MPS;
	memcpy(e->rx, ctl_buf + ctl_pos, chunk);
	ctl_pos += (int)chunk;
	e->rxlen = chunk;
	e->rxpos = 0;
	csr0 |= MUSB_CSR0_RXPKTRDY;
}

static void csr0_write(uint16_t v)
{
	struct hwep *e = &ep[0];
	const uint16_t wzc = MUSB_CSR0_RXPKTRDY | MUSB_CSR0_H_RXSTALL |
			     MUSB_CSR0_H_ERROR | MUSB_CSR0_H_NAKTIMEOUT;

	if (v & MUSB_CSR0_FLUSHFIFO) {
		e->txlen = 0;
		e->rxlen = e->rxpos = 0;
		csr0 &= ~(MUSB_CSR0_RXPKTRDY | MUSB_CSR0_TXPKTRDY);
		return;
	}
	/* status bits: keep only if set and written as 1 */
	csr0 = (uint16_t)((csr0 & wzc & v) |
			  (v & (MUSB_CSR0_H_STATUSPKT)));
	if (!(csr0 & MUSB_CSR0_RXPKTRDY))
		e->rxlen = e->rxpos = 0;

	if ((v & MUSB_CSR0_TXPKTRDY) && (v & MUSB_CSR0_H_SETUPPKT)) {
		int t = target_dev(0, 0, regs[MUSB_TYPE0]);

		if (e->txlen != 8) {
			st.proto_errors++;
		} else if (t >= 0) {
			memcpy(setup_pkt, e->tx, 8);
			if (setup_n < SETUP_LOG_MAX)
				memcpy(setup_log[setup_n++], e->tx, 8);
			setup_dispatch(t);
		} else {
			csr0 |= MUSB_CSR0_H_ERROR;
		}
		e->txlen = 0;
	} else if (v & MUSB_CSR0_TXPKTRDY) {
		/* OUT data or status-OUT (zero length) */
		if (target_dev(0, 0, regs[MUSB_TYPE0]) != ctl_target)
			csr0 |= MUSB_CSR0_H_ERROR;
		else if (ctl_stall)
			csr0 |= MUSB_CSR0_H_RXSTALL;
		e->txlen = 0;
	} else if (v & MUSB_CSR0_H_REQPKT) {
		ep0_do_in();
	}
}

static void tx_try(void)
{
	struct hwep *e = &ep[1];
	enum tok t;

	if (target_dev(1, 0, e->txtype) != msc_idx) {
		e->txcsr |= MUSB_TXCSR_H_ERROR;
		e->tx_pending = 0;
		e->txcsr &= ~MUSB_TXCSR_TXPKTRDY;
		return;
	}
	if ((e->txtype & 0x30) != MUSB_TYPE_PROTO_BULK ||
	    e->txlen > e->txmaxp)
		st.proto_errors++;
	t = dev_bulk_out(e->txtype & 0x0f, e->tx, e->txlen, e->htog_tx);
	if (t == NAK)
		return;
	e->tx_pending = 0;
	e->txcsr &= ~MUSB_TXCSR_TXPKTRDY;
	if (t == STALL) {
		e->txcsr |= MUSB_TXCSR_H_RXSTALL;
	} else if (t == NORESP) {
		e->txcsr |= MUSB_TXCSR_H_ERROR;
	} else {
		e->htog_tx ^= 1;
		e->txlen = 0;
	}
}

static void rx_try(void)
{
	struct hwep *e = &ep[1];
	uint8_t pkt[1024];
	uint32_t n = 0;
	int tog = 0;
	enum tok t;

	if (target_dev(1, 1, e->rxtype) != msc_idx) {
		e->rxcsr |= MUSB_RXCSR_H_ERROR;
		e->rxcsr &= ~MUSB_RXCSR_H_REQPKT;
		e->rx_pending = 0;
		return;
	}
	t = dev_bulk_in(e->rxtype & 0x0f, pkt, &n, &tog);
	if (t == NAK) {
		st.max_nak_streak++;
		rx_due_us = clk_us + cfg.bulk_latency_us;
		return;
	}
	e->rx_pending = 0;
	e->rxcsr &= ~MUSB_RXCSR_H_REQPKT;
	if (t == STALL) {
		e->rxcsr |= MUSB_RXCSR_H_RXSTALL;
		return;
	}
	if (t == NORESP) {
		e->rxcsr |= MUSB_RXCSR_H_ERROR;
		return;
	}
	if (tog != e->htog_rx)
		st.toggle_errors++;
	e->htog_rx = tog ^ 1;
	if (n > e->rxmaxp)
		st.proto_errors++;
	memcpy(e->rx, pkt, n);
	e->rxlen = n;
	e->rxpos = 0;
	e->rxcsr |= MUSB_RXCSR_RXPKTRDY;
}

static void txcsr_write(uint16_t v)
{
	struct hwep *e = &ep[1];
	const uint16_t wzc = MUSB_TXCSR_H_NAKTIMEOUT | MUSB_TXCSR_H_RXSTALL |
			     MUSB_TXCSR_H_ERROR;

	if (v & MUSB_TXCSR_FLUSHFIFO) {
		e->txlen = 0;
		e->tx_pending = 0;
	}
	if (v & MUSB_TXCSR_CLRDATATOG)
		e->htog_tx = 0;
	if (v & MUSB_TXCSR_H_WR_DATATOGGLE)
		e->htog_tx = (v & MUSB_TXCSR_H_DATATOGGLE) ? 1 : 0;
	e->txcsr = (uint16_t)((e->txcsr & wzc & v) | (v & MUSB_TXCSR_MODE));
	if ((v & MUSB_TXCSR_TXPKTRDY) && !(v & MUSB_TXCSR_FLUSHFIFO)) {
		if (!(v & MUSB_TXCSR_MODE))
			st.proto_errors++;
		e->txcsr |= MUSB_TXCSR_TXPKTRDY;
		e->tx_pending = 1;
		tx_try();
	}
}

static void rxcsr_write(uint16_t v)
{
	struct hwep *e = &ep[1];
	const uint16_t wzc = MUSB_RXCSR_H_RXSTALL | MUSB_RXCSR_H_ERROR |
			     MUSB_RXCSR_DATAERROR | MUSB_RXCSR_RXPKTRDY;

	if (v & MUSB_RXCSR_FLUSHFIFO) {
		e->rxlen = e->rxpos = 0;
		e->rxcsr &= ~MUSB_RXCSR_RXPKTRDY;
	}
	if (v & MUSB_RXCSR_CLRDATATOG)
		e->htog_rx = 0;
	if (v & MUSB_RXCSR_H_WR_DATATOGGLE)
		e->htog_rx = (v & MUSB_RXCSR_H_DATATOGGLE) ? 1 : 0;
	e->rxcsr = (uint16_t)(e->rxcsr & wzc & v);
	if (!(e->rxcsr & MUSB_RXCSR_RXPKTRDY))
		e->rxlen = e->rxpos = 0;
	if (v & MUSB_RXCSR_H_REQPKT) {
		if (e->rxcsr & MUSB_RXCSR_RXPKTRDY)
			st.proto_errors++;
		e->rxcsr |= MUSB_RXCSR_H_REQPKT;
		e->rx_pending = 1;
		rx_due_us = clk_us + cfg.bulk_latency_us;
		if (!cfg.bulk_latency_us)
			rx_try();
	} else {
		e->rx_pending = 0;	/* request withdrawn */
	}
}

static int cur_index(void)
{
	return regs[MUSB_INDEX] & 0x0f;
}

static void power_write(uint8_t v)
{
	if (v & MUSB_POWER_RESET) {
		in_reset = 1;
	} else if (in_reset) {
		in_reset = 0;
		st.port_resets++;
		hs_neg = attached && root_dev >= 0 && sd[root_dev].speed == 3 &&
			 (v & MUSB_POWER_HSENAB);
		if (root_dev >= 0)
			dreset(root_dev);
	}
	regs[MUSB_POWER] = v & ~MUSB_POWER_HSMODE;
}

/* ---- cr_io.h implementation ---- */

static uint32_t rd(unsigned int off, unsigned int w)
{
	struct hwep *e;
	uint32_t v = 0;
	unsigned int i;
	int x = cur_index();

	timed_events();
	if (off >= MUSB_FIFO(0) && off < MUSB_FIFO(2)) {
		e = &ep[(off - MUSB_FIFO(0)) / 4];
		for (i = 0; i < w; i++)
			if (e->rxpos < e->rxlen)
				v |= (uint32_t)e->rx[e->rxpos++] << (8 * i);
			else
				st.proto_errors++;	/* FIFO underrun */
		return v;
	}
	switch (off) {
	case MUSB_INTRUSB:
		v = intrusb;
		intrusb = 0;
		return v;
	case MUSB_DEVCTL:
		v = regs[MUSB_DEVCTL] & MUSB_DEVCTL_SESSION;
		if (v)
			v |= MUSB_DEVCTL_HM;
		if (attached && root_dev >= 0 && v)	/* host session on */
			v |= sd[root_dev].speed == 1 ? MUSB_DEVCTL_LSDEV
						      : MUSB_DEVCTL_FSDEV;
		return v;
	case MUSB_POWER:
		return regs[MUSB_POWER] | (hs_neg ? MUSB_POWER_HSMODE : 0);
	case MUSB_CSR0:		/* == TXCSR */
		if (x == 0)
			return csr0;
		e = &ep[1];
		if (e->tx_pending)
			tx_try();
		return e->txcsr | (e->htog_tx ? MUSB_TXCSR_H_DATATOGGLE : 0);
	case MUSB_RXCSR:
		e = &ep[1];
		if (x == 1 && e->rx_pending && clk_us >= rx_due_us)
			rx_try();
		return e->rxcsr | (e->htog_rx ? MUSB_RXCSR_H_DATATOGGLE : 0);
	case MUSB_COUNT0:	/* == RXCOUNT */
		e = &ep[x ? 1 : 0];
		return e->rxlen - e->rxpos;
	case MUSB_TXMAXP:
		return ep[1].txmaxp;
	case MUSB_RXMAXP:
		return ep[1].rxmaxp;
	default:
		v = regs[off];
		if (w > 1)
			v |= (uint32_t)regs[off + 1] << 8;
		return v;
	}
}

static void wr(unsigned int off, unsigned int w, uint32_t v)
{
	struct hwep *e;
	unsigned int i;
	int x = cur_index();

	log_wr(off, w, v);
	if (off >= MUSB_FIFO(0) && off < MUSB_FIFO(2)) {
		e = &ep[(off - MUSB_FIFO(0)) / 4];
		for (i = 0; i < w; i++)
			if (e->txlen < sizeof(e->tx))
				e->tx[e->txlen++] = (uint8_t)(v >> (8 * i));
		return;
	}
	switch (off) {
	case MUSB_POWER:
		power_write((uint8_t)v);
		return;
	case MUSB_CSR0:
		if (x == 0)
			csr0_write((uint16_t)v);
		else
			txcsr_write((uint16_t)v);
		return;
	case MUSB_RXCSR:
		if (x == 1)
			rxcsr_write((uint16_t)v);
		return;
	case MUSB_TXMAXP:
		ep[1].txmaxp = (uint16_t)v;
		return;
	case MUSB_RXMAXP:
		ep[1].rxmaxp = (uint16_t)v;
		return;
	case MUSB_TXTYPE:
		if (x == 1)
			ep[1].txtype = (uint8_t)v;
		regs[off] = (uint8_t)v;
		return;
	case MUSB_RXTYPE:
		ep[1].rxtype = (uint8_t)v;
		return;
	default:
		regs[off] = (uint8_t)v;
		if (w > 1)
			regs[off + 1] = (uint8_t)(v >> 8);
		return;
	}
}

static unsigned int reg_off(uintptr_t a)
{
	if (a < SIM_BASE || a >= SIM_BASE + 0x400) {
		fprintf(stderr, "sim: access outside MUSB window %#lx\n",
			(unsigned long)a);
		abort();
	}
	return (unsigned int)(a - SIM_BASE);
}

uint8_t cr_rd8(uintptr_t a)
{
	return (uint8_t)rd(reg_off(a), 1);
}

uint16_t cr_rd16(uintptr_t a)
{
	return (uint16_t)rd(reg_off(a), 2);
}

uint32_t cr_rd32(uintptr_t a)
{
	return rd(reg_off(a), 4);
}

void cr_wr8(uintptr_t a, uint8_t v)
{
	wr(reg_off(a), 1, v);
}

void cr_wr16(uintptr_t a, uint16_t v)
{
	wr(reg_off(a), 2, v);
}

void cr_wr32(uintptr_t a, uint32_t v)
{
	wr(reg_off(a), 4, v);
}

void cr_udelay(unsigned int us)
{
	clk_us += us;
}

void cr_msleep(unsigned int ms)
{
	clk_us += (uint64_t)ms * 1000;
}

uint32_t cr_now_ms(void)
{
	return (uint32_t)(clk_us / 1000);
}

int cr_log_quiet = 1;

void cr_log(const char *fmt, ...)
{
	va_list ap;

	if (cr_log_quiet)
		return;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}
