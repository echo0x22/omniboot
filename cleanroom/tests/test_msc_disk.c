// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for the libusbdrv_msc disk layer against
 * specs/libusbdrv_msc.md section 10 (vectors 1-14), on the host with the
 * MUSB + stick model.  The OS hooks are mocked here; the mock partition
 * parser reads the MBR straight from the model (the spec's vectors show no
 * CBW for the partition-table read; see QUESTIONS.md).  Where this
 * implementation fixes a defect the spec marks "may fix", the fixed
 * behaviour is asserted and labelled.
 */
#include <stdlib.h>
#include <string.h>
#include "harness/test.h"
#include "harness/sim.h"
#include "cr_io.h"
#include "cr_musb.h"
#include "msc_disk.h"

TEST_GLOBALS;

void cr_musb_lock(struct cr_musb *m) { (void)m; }
void cr_musb_unlock(struct cr_musb *m) { (void)m; }
void cr_usb_device_event(struct cr_usb_dev *d, int c) { (void)d; (void)c; }

/* ---- mocked OS hooks ---- */
#define EV_MAX 64
static struct { uint32_t ev; char name[16]; } evs[EV_MAX];
static int nev;
static char regs_log[32][16], unregs_log[32][16];
static int nreg, nunreg, deferred;
static struct msc_rec *recs[32];

void *msc_os_lock_create(void) { return (void *)1; }
void msc_os_lock(void *l) { (void)l; }
void msc_os_unlock(void *l) { (void)l; }

void msc_os_notify(uint32_t ev, const char *name)
{
	if (nev < EV_MAX) {
		evs[nev].ev = ev;
		strncpy(evs[nev].name, name, 15);
		nev++;
	}
}

int msc_os_register(struct msc_rec *r)
{
	strcpy(regs_log[nreg], r->name);
	recs[nreg++] = r;
	return 0;
}

int msc_os_unregister(struct msc_rec *r)
{
	strcpy(unregs_log[nunreg++], r->name);
	return r->opens ? -16 : 0;
}

void msc_os_defer_unregister(struct msc_disk *d)
{
	(void)d;
	deferred++;
}

static uint32_t rd32le(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	       (uint32_t)p[3] << 24;
}

/* stands in for the SDK's MBR parser */
void msc_os_parse_partitions(struct msc_disk *d)
{
	uint8_t s0[512];
	int i;

	for (i = 0; i < 512; i++)
		s0[i] = sim_read_byte(0, (uint32_t)i);
	if (s0[510] != 0x55 || s0[511] != 0xAA)
		return;
	for (i = 0; i < 4; i++) {
		const uint8_t *e = s0 + 446 + 16 * i;

		if (e[4])
			msc_disk_add_partition(d, rd32le(e + 8),
					       rd32le(e + 12));
	}
}

/* ---- class driver as the RTOS glue does it ---- */
static struct msc_unit unit;
static int unit_bound;

static int t_match(const struct cr_usb_dev *d, const struct cr_usb_intf *i)
{
	(void)d;
	return cr_msc_match(i) ? 0 : -1;
}

static int t_probe(struct cr_usb_dev *d, struct cr_usb_intf *i, void **p)
{
	if (msc_unit_init(&unit, d, i, "1-1:1.0", cr_now_ms()))
		return -1;
	*p = &unit;
	unit_bound = 1;
	return 0;
}

static void t_poll(struct cr_usb_dev *d, struct cr_usb_intf *i, void *p)
{
	(void)d; (void)i;
	if (msc_unit_scan_due(p, cr_now_ms()))
		msc_unit_scan(p);
}

static void t_disc(struct cr_usb_dev *d, struct cr_usb_intf *i, void *p)
{
	(void)d; (void)i;
	msc_unit_disconnect(p);
	unit_bound = 0;
}

static struct cr_usb_class_driver drv = {
	.name = "usb-storage", .match = t_match, .probe = t_probe,
	.disconnect = t_disc, .poll = t_poll,
};

static struct cr_musb hc;
static int drv_registered;

#define CAP	0x3C0000u
#define P1	0x800u
#define P1N	0x3BF800u

static void mbr(void)
{
	uint8_t *s0 = sim_sector0();
	uint8_t *e = s0 + 446;

	memset(s0, 0, 512);
	e[4] = 0x0C;
	e[8] = (uint8_t)P1;
	e[9] = (uint8_t)(P1 >> 8);
	e[10] = (uint8_t)(P1 >> 16);
	e[12] = (uint8_t)P1N;
	e[13] = (uint8_t)(P1N >> 8);
	e[14] = (uint8_t)(P1N >> 16);
	s0[510] = 0x55;
	s0[511] = 0xAA;
}

/* enumerate, let the 1000 ms scan delay pass, run the scan */
static void bring_up(struct sim_dev_cfg *c, int with_mbr)
{
	int i;

	sim_reset(c);
	if (with_mbr)
		mbr();
	memset(&hc, 0, sizeof(hc));
	hc.base = SIM_BASE;
	cr_usb_add_hc(&hc);
	if (!drv_registered) {
		cr_usb_hub_init();
		cr_usb_register_class(&drv);
		drv_registered = 1;
	}
	nev = nreg = nunreg = deferred = 0;
	unit_bound = 0;
	cr_musb_hw_init(&hc);
	sim_attach(1);
	(void)cr_musb_take_events(&hc);
	cr_musb_port_reset(&hc);
	sim_logs_clear();
	cr_usb_enumerate(&hc);
	for (i = 0; i < 30 && unit_bound && !unit.scanned; i++) {
		cr_usb_service(&hc);
		cr_msleep(100);
	}
}

static void shut_down(void)
{
	if (hc.dev)
		cr_usb_disconnect(&hc);
}

static void check_cdb(size_t idx, const uint8_t *cdb, size_t n)
{
	const uint8_t *c = sim_cbw(idx);

	CHECK(c != NULL);
	if (c)
		CHECK(!memcmp(c + 15, cdb, n));
}

static uint32_t cbw_le32(size_t idx, int off)
{
	const uint8_t *c = sim_cbw(idx);

	return c ? rd32le(c + off) : 0xdeadbeef;
}

static struct msc_rec *rec_named(const char *n)
{
	int i;

	for (i = 0; i < nreg; i++)
		if (!strcmp(recs[i]->name, n))
			return recs[i];
	return NULL;
}

static struct sim_dev_cfg stick(void)
{
	struct sim_dev_cfg c;

	memset(&c, 0, sizeof(c));
	c.high_speed = 1;
	c.nblocks = CAP;
	return c;
}

static void v1_to_3_probe_and_scan(void)
{
	static const uint8_t inq[6] = { 0x12, 0, 0, 0, 0x24, 0 };
	static const uint8_t tur[6] = { 0 };
	static const uint8_t rc[10] = { 0x25 };
	static const uint8_t ms[6] = { 0x1a, 0, 0x3f, 0, 0xc0, 0 };
	static const uint8_t gml[8] = { 0xa1, 0xfe, 0, 0, 0, 0, 1, 0 };
	struct sim_dev_cfg c = stick();
	const uint8_t *su;
	size_t i, first_class = 99;

	bring_up(&c, 1);
	/* vector 1: events */
	CHECK_EQ(nev, 2);
	CHECK_EQ(evs[0].ev, 0x40042274u);
	CHECK(!strcmp(evs[0].name, "udisk"));
	CHECK_EQ(evs[1].ev, 0x40202264u);
	CHECK(!strcmp(evs[1].name, "sda1"));
	CHECK(unit.scanned);
	CHECK(!strcmp(unit.port_name, "usb-storage 1-1:1.0"));
	/* vector 2: first class request of the driver is GET MAX LUN */
	for (i = 0; i < sim_setup_count(); i++) {
		su = sim_setup(i);
		if ((su[0] & 0x60) == 0x20) {
			first_class = i;
			break;
		}
	}
	CHECK(first_class != 99);
	if (first_class != 99)
		CHECK(!memcmp(sim_setup(first_class), gml, 8));
	/* vector 3: CBWs and tags */
	CHECK_EQ(sim_cbw_count(), 5);
	check_cdb(0, inq, 6);
	CHECK_EQ(cbw_le32(0, 4), 1);
	CHECK_EQ(cbw_le32(0, 8), 0x24);
	CHECK_EQ(sim_cbw(0)[12], 0x80);
	CHECK_EQ(sim_cbw(0)[14], 6);
	check_cdb(1, tur, 6);
	CHECK_EQ(cbw_le32(1, 4), 2);
	CHECK_EQ(cbw_le32(1, 8), 0);
	CHECK_EQ(sim_cbw(1)[12], 0);
	check_cdb(2, rc, 10);
	CHECK_EQ(cbw_le32(2, 4), 3);
	CHECK_EQ(sim_cbw(2)[14], 10);
	check_cdb(3, ms, 6);
	CHECK_EQ(cbw_le32(3, 4), 4);
	CHECK_EQ(cbw_le32(3, 8), 0xc0);
	check_cdb(4, ms, 6);
	CHECK_EQ(cbw_le32(4, 4), 5);
	CHECK_EQ(nreg, 2);
	CHECK(!strcmp(regs_log[0], "sda"));
	CHECK(!strcmp(regs_log[1], "sda1"));
	CHECK_EQ(sim_stats()->proto_errors, 0);
	CHECK_EQ(sim_stats()->toggle_errors, 0);
}

static uint8_t *abuf;	/* 32-byte aligned */

static uint32_t cdb_count(size_t i)
{
	const uint8_t *c = sim_cbw(i);

	return c ? (uint32_t)(c[15 + 7] << 8 | c[15 + 8]) : 0;
}

static void counts_are(size_t from, const uint32_t *want, size_t n)
{
	size_t i;

	CHECK_EQ(sim_cbw_count() - from, n);
	for (i = 0; i < n; i++)
		CHECK_EQ(cdb_count(from + i), want[i]);
}

static void v4_to_7_block_io(void)
{
	static const uint8_t rd[10] = { 0x28, 0, 0, 0, 0x08, 0, 0, 0, 0x08, 0 };
	static const uint32_t s100[] = { 64, 32, 4 };
	static const uint32_t s1500[] = { 1024, 256, 128, 64, 16, 8, 4 };
	static const uint32_t s300[] = { 256, 32, 8, 4 };
	static const uint32_t s9[] = { 8, 1 };
	static const uint32_t w1030[] = { 256, 256, 256, 256, 6 };
	static const uint32_t last16[] = { 8, 1 };
	struct msc_rec *p1 = rec_named("sda1");
	size_t n;

	CHECK(p1 != NULL);
	if (!p1)
		return;
	/* vector 4 */
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf, 0, 8), 8);
	CHECK_EQ(sim_cbw_count() - n, 1);
	check_cdb(n, rd, 10);
	CHECK_EQ(cbw_le32(n, 4), 6);
	CHECK_EQ(cbw_le32(n, 8), 0x1000);
	CHECK_EQ(abuf[0], sim_read_byte(P1, 0));
	CHECK_EQ(abuf[4095], sim_read_byte(P1 + 7, 511));
	/* vector 5 */
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf, 5, 100), 100);
	counts_are(n, s100, 3);
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf, 9, 1500), 1500);
	counts_are(n, s1500, 7);
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf + 4, 3, 300), 300);
	counts_are(n, s300, 4);
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf, 0, 9), 9);
	counts_are(n, s9, 2);
	/* vector 6 */
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_write(p1, abuf + 4, 20, 1030), 1030);
	counts_are(n, w1030, 5);
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_write(p1, abuf, 20, 3), 3);
	CHECK_EQ(cdb_count(n), 3);
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf, P1N, 1), 0);
	CHECK_EQ(msc_rec_read(p1, abuf, P1N - 1, 2), 0);
	CHECK_EQ(msc_rec_write(p1, abuf, P1N, 1), 0);
	CHECK_EQ(sim_cbw_count(), n);
	/* vector 7: last-sector rule */
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf, 0x3BF7F0, 16), 16);
	counts_are(n, last16, 2);
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf, 0x3BF7F8, 8), 8);
	CHECK_EQ(sim_cbw_count() - n, 1);
	CHECK_EQ(cdb_count(n), 1);
}

static void v9_geometry(void)
{
	struct msc_rec *p1 = rec_named("sda1");
	struct msc_geo g;

	CHECK(p1 != NULL);
	if (!p1)
		return;
	CHECK_EQ(msc_rec_geometry(p1, &g), 0);
	CHECK_EQ(g.available, 1);
	CHECK_EQ(g.changed, 0);
	CHECK_EQ(g.writeenabled, 1);
	CHECK_EQ(g.nsectors, P1N);
	CHECK_EQ(g.sectorsize, 512);
	CHECK_EQ(msc_rec_geometry(p1, NULL), -22);
	/* BIOCG_PORT_INFO text (the ioctl itself is RTOS glue) */
	CHECK(!strcmp(p1->disk->unit->port_name, "usb-storage 1-1:1.0"));
}

static void v10_disconnect(void)
{
	size_t n = sim_cbw_count();
	int i;

	nev = 0;
	shut_down();
	CHECK_EQ(nev, 3);
	CHECK_EQ(evs[0].ev, 0x40042275u);
	CHECK(!strcmp(evs[0].name, "udisk"));
	CHECK_EQ(evs[1].ev, 0x40202265u);
	CHECK(!strcmp(evs[1].name, "sda"));
	CHECK_EQ(evs[2].ev, 0x40202265u);
	CHECK(!strcmp(evs[2].name, "sda1"));
	CHECK_EQ(nunreg, 2);
	CHECK(!strcmp(unregs_log[0], "sda"));
	CHECK(!strcmp(unregs_log[1], "sda1"));
	for (i = 0; i < (int)(sim_cbw_count() - n); i++)
		CHECK(sim_cbw(n + (size_t)i)[15] != 0x35);	/* no SYNC */
	CHECK_EQ(deferred, 0);
}

static void spec_vectors_1_to_10(void)
{
	v1_to_3_probe_and_scan();
	v4_to_7_block_io();
	v9_geometry();
	v10_disconnect();
}

static void v8_read_error(void)
{
	struct sim_dev_cfg c = stick();
	struct msc_rec *p1;
	size_t n;

	bring_up(&c, 1);
	p1 = rec_named("sda1");
	CHECK(p1 != NULL);
	if (!p1)
		return;
	sim_cfg_read_fail(2);
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(p1, abuf, 0, 8), 0);
	CHECK_EQ(sim_cbw_count() - n, 4);
	CHECK_EQ(sim_cbw(n)[15], 0x28);
	CHECK_EQ(sim_cbw(n + 1)[15], 0x03);
	CHECK_EQ(sim_cbw(n + 2)[15], 0x28);
	CHECK_EQ(sim_cbw(n + 3)[15], 0x03);
	shut_down();
}

/* vector 11, fixed ("may fix"): READ CAPACITY failing -> no disk */
static void v11_read_capacity_check_condition(void)
{
	struct sim_dev_cfg c = stick();
	size_t i, rc = 0;

	c.rc_unit_attention = 1;
	bring_up(&c, 1);
	for (i = 0; i < sim_cbw_count(); i++)
		rc += sim_cbw(i)[15] == 0x25;
	CHECK(rc >= 3);			/* original: exactly 1 (quirk) */
	CHECK_EQ(nreg, 0);		/* original registered 1 sector */
	shut_down();
}

static void v12_no_medium(void)
{
	struct sim_dev_cfg c = stick();

	c.tur_key = 2;
	c.tur_asc = 0x3a;
	bring_up(&c, 1);
	CHECK_EQ(nreg, 0);
	CHECK_EQ(nev, 1);		/* only "udisk" */
	shut_down();
}

static void v13_becoming_ready(void)
{
	struct sim_dev_cfg c = stick();
	size_t i, tur = 0, ssu = 0;
	uint32_t t0 = sim_clock_ms();

	c.tur_key = 2;
	c.tur_asc = 0x04;
	c.tur_ascq = 0x01;
	bring_up(&c, 1);
	for (i = 0; i < sim_cbw_count(); i++) {
		tur += sim_cbw(i)[15] == 0x00;
		ssu += sim_cbw(i)[15] == 0x1b;
	}
	CHECK_EQ(tur, 1);
	CHECK_EQ(ssu, 0);
	CHECK_EQ(nreg, 2);
	CHECK(sim_clock_ms() - t0 < 2000);	/* no spin-up sleeps */
	shut_down();
}

/* vector 14, fixed ("may fix"): device-sector addressing */
static void v14_4k_sectors(void)
{
	struct sim_dev_cfg c = stick();
	struct msc_rec *sda;
	size_t n;

	c.nblocks = 0x10000;
	c.sector_size = 4096;
	bring_up(&c, 0);
	sda = rec_named("sda");
	CHECK(sda != NULL);
	if (!sda)
		return;
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(sda, abuf, 0, 1), 1);	/* original: -14 */
	CHECK_EQ(cdb_count(n), 1);
	CHECK_EQ(abuf[100], sim_read_byte(0, 100));
	n = sim_cbw_count();
	CHECK_EQ(msc_rec_read(sda, abuf, 8, 8), 8);
	CHECK_EQ(cbw_le32(n, 8), 8 * 4096);
	CHECK_EQ(sim_cbw(n)[15 + 5], 8);		/* LBA 8, not 1 */
	CHECK_EQ(abuf[0], sim_read_byte(8, 0));
	shut_down();
}

/* the 1000 ms scan delay of section 5 step 10 */
static void scan_delay(void)
{
	struct sim_dev_cfg c = stick();
	uint32_t t;

	sim_reset(&c);
	mbr();
	memset(&hc, 0, sizeof(hc));
	hc.base = SIM_BASE;
	cr_musb_hw_init(&hc);
	sim_attach(1);
	(void)cr_musb_take_events(&hc);
	cr_musb_port_reset(&hc);
	nev = nreg = 0;
	cr_usb_enumerate(&hc);
	t = cr_now_ms();
	CHECK(!msc_unit_scan_due(&unit, t + 999));
	CHECK(msc_unit_scan_due(&unit, t + 1000));
	shut_down();
}

/* ---- audit 2026-11-27 ---- */

static int buf_matches(const uint8_t *b, uint64_t lba, uint32_t n)
{
	uint32_t i;

	for (i = 0; i < n * 512; i++)
		if (b[i] != sim_read_byte(lba + i / 512, i % 512))
			return 0;
	return 1;
}

/*
 * The busy-poll budget before 1 ms sleeps belongs to each packet wait, not
 * to the whole transfer: with a realistic 20 us per high-speed packet, a
 * 1024-sector segment (512 KiB) must not fall back to one tick per packet
 * (the loader reads a ~7 MB kernel this way).
 */
static void bulk_read_throughput(void)
{
	struct sim_dev_cfg c = stick();
	struct msc_rec *p1;
	uint32_t t0, dt;

	c.bulk_latency_us = 20;
	bring_up(&c, 1);
	p1 = rec_named("sda1");
	CHECK(p1 != NULL);
	if (!p1)
		return;
	hc.poll_spins = 200;		/* as the RTOS glue sets it */
	t0 = sim_clock_ms();
	CHECK_EQ(msc_rec_read(p1, abuf, 0, 1024), 1024);
	dt = sim_clock_ms() - t0;
	printf("  1024 sectors in %u ms of model time\n", (unsigned int)dt);
	CHECK(dt < 100);
	CHECK(buf_matches(abuf, P1, 1024));
	shut_down();
}

/*
 * A data phase that ends short is a failed block I/O command, as in the
 * original (Linux v4.4 usb_stor_invoke_transport underflow check with
 * underflow = count x 512, spec 6.3 / 8.3): the read segment is attempted
 * again instead of returning a partly filled buffer.  Both a CSW with the
 * true residue and one claiming 0 are covered.
 */
static void short_data_phase_is_an_error(void)
{
	struct sim_dev_cfg c = stick();
	struct msc_rec *p1;
	size_t n0;
	int variant;

	bring_up(&c, 1);
	p1 = rec_named("sda1");
	CHECK(p1 != NULL);
	if (!p1)
		return;
	for (variant = 1; variant <= 2; variant++) {
		memset(abuf, 0xEE, 8 * 512);
		n0 = sim_cbw_count();
		sim_faults()->short_read_next = variant;
		CHECK_EQ(msc_rec_read(p1, abuf, 16, 8), 8);
		CHECK(buf_matches(abuf, P1 + 16, 8));
		CHECK_EQ(sim_cbw_count() - n0, 2);	/* READ, READ again */
	}
	CHECK_EQ(sim_stats()->proto_errors, 0);
	shut_down();
}

/*
 * Boot window: VF320 layout (hub 1a40:0101 on the root port, stick on its
 * port 3, a second hub on port 4) driven by the real monitor pass every
 * 100 ms, from the first pass to the "sda1" CONNECT event the automounter
 * reacts to.  The loader polls for the kernel files for 5 s; the first
 * pass also pays for the Wi-Fi dongle on the other root port (modelled as
 * 200 ms).  Reported, and required to leave at least 2 s for the mount.
 */
static void vf320_boot_window(void)
{
	struct sim_dev_cfg c = stick();
	uint32_t t0, dt = 0;
	int hub1, hub2, pass, i, seen = 0;

	sim_reset(&c);
	mbr();
	memset(&hc, 0, sizeof(hc));
	hc.base = SIM_BASE;
	hc.poll_spins = 200;
	cr_usb_add_hc(&hc);
	nev = nreg = nunreg = deferred = 0;
	unit_bound = 0;
	hub1 = sim_add_hub(-1, 0, 4, SIM_HIGH);
	hub2 = sim_add_hub(hub1, 4, 4, SIM_HIGH);
	(void)hub2;
	sim_move_msc(hub1, 3, 0);
	cr_musb_hw_init(&hc);
	sim_attach(1);
	t0 = sim_clock_ms();
	for (pass = 0; pass < 60 && !seen; pass++) {
		cr_usb_port_service(&hc);
		if (!pass)
			cr_msleep(200);		/* usb1: Wi-Fi enumeration */
		for (i = 0; i < nev; i++)
			if (evs[i].ev == MSC_EV_CONNECT &&
			    !strcmp(evs[i].name, "sda1"))
				seen = 1;
		if (!seen)
			cr_msleep(CR_USB_MONITOR_PERIOD_MS);
	}
	dt = sim_clock_ms() - t0;
	printf("  sda1 published %u ms after the first monitor pass\n",
	       (unsigned int)dt);
	CHECK(seen);
	CHECK(dt <= 3000);
	CHECK_EQ(sim_stats()->proto_errors, 0);
	CHECK_EQ(sim_stats()->toggle_errors, 0);
	shut_down();
}

int main(void)
{
	abuf = aligned_alloc(32, 2048 * 512);
	RUN(spec_vectors_1_to_10);
	RUN(v8_read_error);
	RUN(v11_read_capacity_check_condition);
	RUN(v12_no_medium);
	RUN(v13_becoming_ready);
	RUN(v14_4k_sectors);
	RUN(scan_delay);
	RUN(bulk_read_throughput);
	RUN(short_data_phase_is_an_error);
	RUN(vf320_boot_window);
	free(abuf);
	TEST_MAIN_END();
}
