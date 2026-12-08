// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for libusbdrv (portable MUSB host core and
 * enumeration) and libusbdrv_msc (BOT/SCSI core), run on the host against
 * the MUSB + mass-storage model in harness/musb_sim.c.
 *
 * No spec test vectors existed when these were written: they are
 * behaviour tests derived from the MUSB programming model, USB 2.0 ch. 9,
 * USB MSC BOT 1.0 and SCSI SBC (see STATUS.md).
 */
#include <stdlib.h>
#include <string.h>
#include "harness/test.h"
#include "harness/sim.h"
#include "cr_io.h"
#include "cr_musb_regs.h"
#include "cr_musb.h"
#include "cr_msc.h"

TEST_GLOBALS;

/* OS hooks the portable core expects */
void cr_musb_lock(struct cr_musb *m) { (void)m; }
void cr_musb_unlock(struct cr_musb *m) { (void)m; }
static int dev_events;
void cr_usb_device_event(struct cr_usb_dev *dev, int connected)
{
	(void)dev;
	dev_events += connected ? 1 : 100;
}

/* test class driver: binds the BOT core like the RTOS glue does */
static struct cr_msc tmsc;
static int bound, unbound;

static int t_match(const struct cr_usb_dev *d, const struct cr_usb_intf *i)
{
	(void)d;
	return cr_msc_match(i) ? 0 : -1;
}

static int t_probe(struct cr_usb_dev *d, struct cr_usb_intf *i, void **priv)
{
	if (cr_msc_bind(&tmsc, d, i) || cr_msc_get_max_lun(&tmsc))
		return -1;
	*priv = &tmsc;
	bound++;
	return 0;
}

static void t_disc(struct cr_usb_dev *d, struct cr_usb_intf *i, void *p)
{
	(void)d; (void)i; (void)p;
	unbound++;
}

static int t_bound_any(void)
{
	return bound;
}

static struct cr_usb_class_driver tdrv = {
	.name = "test-msc", .match = t_match, .probe = t_probe,
	.disconnect = t_disc,
};
static int tdrv_registered;

static struct cr_musb hc;

static void setup_bus(const struct sim_dev_cfg *c)
{
	sim_reset(c);
	memset(&hc, 0, sizeof(hc));
	hc.base = SIM_BASE;
	hc.port = 0;
	hc.poll_spins = 0;
	bound = unbound = dev_events = 0;
	cr_usb_add_hc(&hc);
	if (!tdrv_registered) {
		cr_usb_hub_init();
		cr_usb_register_class(&tdrv);
		tdrv_registered = 1;
	}
	cr_musb_hw_init(&hc);
	sim_attach(1);
}

static int bring_up(void)
{
	int ret;

	if (!cr_musb_attached(&hc))
		return -100;
	(void)cr_musb_take_events(&hc);
	ret = cr_musb_port_reset(&hc);
	if (ret)
		return ret;
	ret = cr_usb_enumerate(&hc);
	if (ret)
		return ret;
	tmsc.ready_timeout_ms = 3000;
	return cr_msc_init_lun(&tmsc, 0);
}

static void teardown(void)
{
	if (hc.dev)
		cr_usb_disconnect(&hc);
}

/* register sequence of cr_musb_hw_init: endpoint IRQs masked, bus IRQs
 * enabled, bulk FIFOs at 64 and 576 bytes (8-byte units), 512 B each,
 * HS enabled, session started */
static void test_hw_init_sequence(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };
	size_t i;
	int saw_txsz = 0, saw_rxsz = 0, saw_txadd = 0, saw_rxadd = 0;

	sim_reset(&c);
	memset(&hc, 0, sizeof(hc));
	hc.base = SIM_BASE;
	sim_log_start();
	cr_musb_hw_init(&hc);
	for (i = 0; i < sim_log_count(); i++) {
		const struct sim_wr *w = sim_log_get(i);

		if (w->off == MUSB_INTRTXE || w->off == MUSB_INTRRXE)
			CHECK_EQ(w->val, 0);
		if (w->off == MUSB_INTRUSBE)
			CHECK_EQ(w->val, MUSB_INTR_CONNECT |
				 MUSB_INTR_DISCONNECT | MUSB_INTR_BABBLE |
				 MUSB_INTR_VBUSERROR);
		if (w->off == MUSB_TXFIFOSZ) {
			CHECK_EQ(w->val, 6);
			saw_txsz = 1;
		}
		if (w->off == MUSB_RXFIFOSZ) {
			CHECK_EQ(w->val, 6);
			saw_rxsz = 1;
		}
		if (w->off == MUSB_TXFIFOADD) {
			CHECK_EQ(w->val, 8);
			saw_txadd = 1;
		}
		if (w->off == MUSB_RXFIFOADD) {
			CHECK_EQ(w->val, 72);
			saw_rxadd = 1;
		}
	}
	CHECK(saw_txsz && saw_rxsz && saw_txadd && saw_rxadd);
	CHECK(sim_reg8(MUSB_POWER) & MUSB_POWER_HSENAB);
	CHECK(sim_reg8(MUSB_DEVCTL) & MUSB_DEVCTL_SESSION);
	CHECK_EQ(sim_reg8(MUSB_INDEX), 0);
}

static void test_enumerate_hs(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .nblocks = 4096 };
	uint32_t t0;

	setup_bus(&c);
	CHECK(cr_musb_take_events(&hc) & MUSB_INTR_CONNECT);
	t0 = sim_clock_ms();
	CHECK_EQ(cr_musb_port_reset(&hc), 0);
	CHECK(sim_clock_ms() - t0 >= 50);	/* root port reset >= 50 ms */
	CHECK_EQ(hc.speed, CR_USB_SPEED_HIGH);
	CHECK_EQ(cr_usb_enumerate(&hc), 0);
	CHECK(hc.dev != NULL);
	if (!hc.dev)
		return;
	CHECK_EQ(hc.dev->desc.idVendor, 0x1234);
	CHECK_EQ(hc.dev->desc.idProduct, 0x5678);
	CHECK_EQ(hc.dev->ep0_mps, 64);
	CHECK_EQ(hc.dev->addr, 1);
	CHECK_EQ(sim_stats()->set_address, 1);
	CHECK_EQ(sim_stats()->config, 1);
	CHECK_EQ(hc.dev->n_intf, 1);
	CHECK_EQ(hc.dev->intf[0].cls, 8);
	CHECK_EQ(hc.dev->intf[0].n_ep, 2);
	CHECK_EQ(hc.dev->intf[0].ep[0].mps, 512);
	CHECK_EQ(bound, 1);
	CHECK_EQ(dev_events, 1);
	CHECK_EQ(tmsc.max_lun, 0);
	tmsc.ready_timeout_ms = 1000;
	CHECK_EQ(cr_msc_init_lun(&tmsc, 0), 0);
	CHECK_EQ(tmsc.nblocks, 4096);
	CHECK_EQ(tmsc.blksz, 512);
	CHECK_EQ(tmsc.write_protect, 0);
	CHECK(!strcmp(tmsc.vendor, "CRTEST"));
	CHECK(!strcmp(tmsc.product, "RAMDISK"));
	CHECK_EQ(sim_stats()->addr_errors, 0);
	CHECK_EQ(sim_stats()->proto_errors, 0);
	teardown();
	CHECK_EQ(unbound, 1);
	CHECK_EQ(dev_events, 101);
}

static void check_read(uint64_t lba, uint32_t n)
{
	uint8_t *buf = malloc((size_t)n * 512);
	int ret = cr_msc_read(&tmsc, lba, n, buf);

	CHECK_EQ(ret, 0);
	CHECK(!ret && !memcmp(buf, sim_disk() + lba * 512, (size_t)n * 512));
	free(buf);
}

static void test_read_hs(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .nblocks = 4096 };

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	check_read(0, 1);
	check_read(5, 3);
	check_read(100, 128);
	check_read(1000, 300);		/* 3 commands: 128 + 128 + 44 */
	check_read(4095, 1);
	CHECK(cr_msc_read(&tmsc, 4095, 2, NULL) < 0);	/* past the end */
	CHECK_EQ(sim_stats()->toggle_errors, 0);
	CHECK_EQ(sim_stats()->proto_errors, 0);
	CHECK_EQ(sim_stats()->bot_resets, 0);
	teardown();
}

static void test_read_fs(void)
{
	struct sim_dev_cfg c = { .high_speed = 0, .nblocks = 1024 };

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	CHECK_EQ(hc.speed, CR_USB_SPEED_FULL);
	CHECK_EQ(hc.dev ? hc.dev->intf[0].ep[0].mps : 0, 64);
	check_read(0, 1);
	check_read(17, 70);
	CHECK_EQ(sim_stats()->toggle_errors, 0);
	CHECK_EQ(sim_stats()->proto_errors, 0);
	teardown();
}

static void test_write_readback(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .nblocks = 2048 };
	uint8_t wbuf[512 * 9], rbuf[512 * 9];
	size_t i;

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	for (i = 0; i < sizeof(wbuf); i++)
		wbuf[i] = (uint8_t)(i * 13 + 5);
	CHECK_EQ(cr_msc_write(&tmsc, 33, 9, wbuf), 0);
	CHECK(!memcmp(sim_disk() + 33 * 512, wbuf, sizeof(wbuf)));
	CHECK_EQ(cr_msc_read(&tmsc, 33, 9, rbuf), 0);
	CHECK(!memcmp(rbuf, wbuf, sizeof(wbuf)));
	CHECK_EQ(sim_stats()->toggle_errors, 0);
	CHECK_EQ(sim_stats()->proto_errors, 0);
	teardown();
}

static void test_write_protect(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .write_protect = 1 };
	uint8_t buf[512] = { 0 };

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	CHECK_EQ(tmsc.write_protect, 1);
	CHECK(cr_msc_write(&tmsc, 0, 1, buf) < 0);
	teardown();
}

/* BOT 6.7.2: stalled data-in, clear halt, CSW says failed, sense, retry */
static void test_stall_data_in(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	sim_faults()->stall_next_data_in = 1;
	check_read(10, 4);
	CHECK_EQ(sim_stats()->clear_halts, 1);
	CHECK_EQ(sim_stats()->bot_resets, 0);
	CHECK_EQ(tmsc.sense_key, 3);	/* the medium error was fetched */
	CHECK_EQ(tmsc.asc, 0x11);
	CHECK_EQ(sim_stats()->toggle_errors, 0);
	teardown();
}

/* BOT 6.3/5.3.4: invalid CSW -> reset recovery (reset + 2 clear halts) */
static void test_bad_csw_reset_recovery(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	sim_faults()->bad_csw_sig = 1;
	check_read(2, 2);
	CHECK_EQ(sim_stats()->bot_resets, 1);
	CHECK_EQ(sim_stats()->clear_halts, 2);
	CHECK_EQ(sim_stats()->toggle_errors, 0);
	teardown();
}

static void test_tur_not_ready_then_ready(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .tur_not_ready = 4 };

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	CHECK_EQ(tmsc.nblocks, 2048);
	teardown();

	c.tur_not_ready = 1000;		/* never becomes ready */
	setup_bus(&c);
	CHECK_EQ(bring_up(), -CR_ETIMEDOUT);
	teardown();
}

static void test_get_max_lun_stall(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .stall_get_max_lun = 1 };

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	CHECK_EQ(tmsc.max_lun, 0);
	teardown();

	c.stall_get_max_lun = 0;
	c.max_lun = 2;
	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	CHECK_EQ(tmsc.max_lun, 2);
	teardown();
}

/* device busy: NAKs the CSW for a while; the polled wait must ride it */
static void test_nak_before_csw(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .nak_before_csw = 50 };

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	check_read(7, 1);
	CHECK_EQ(sim_stats()->toggle_errors, 0);
	CHECK_EQ(sim_stats()->bot_resets, 0);
	teardown();
}

static void test_unplug_during_io(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };
	uint8_t buf[512 * 4];
	int ret;

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	sim_faults()->unplug_after_cbws = sim_stats()->cbws + 1;
	ret = cr_msc_read(&tmsc, 0, 4, buf);
	CHECK_EQ(ret, -CR_ENODEV);
	CHECK(!cr_musb_attached(&hc));
	CHECK(cr_musb_take_events(&hc) & MUSB_INTR_DISCONNECT);
	cr_usb_disconnect(&hc);
	CHECK_EQ(unbound, 1);
	CHECK(hc.dev == NULL);
}

static void test_no_device(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };

	sim_reset(&c);
	memset(&hc, 0, sizeof(hc));
	hc.base = SIM_BASE;
	cr_musb_hw_init(&hc);
	CHECK(!cr_musb_attached(&hc));
	CHECK_EQ(cr_musb_port_reset(&hc), -CR_ENODEV);
}

/* ---- hubs (USB 2.0 ch. 11) ---------------------------------------- */

/* one monitor pass as the RTOS glue does it every 100 ms */
static void monitor_pass(void)
{
	(void)cr_musb_take_events(&hc);
	if (hc.dev) {
		cr_usb_service(&hc);
		return;
	}
	if (!cr_musb_attached(&hc))
		return;
	cr_msleep(100);
	if (!cr_musb_port_reset(&hc))
		cr_usb_enumerate(&hc);
}

static uint32_t monitor_period_ms = 100;

/* run the monitor until the stick is bound or 'ms' of virtual time pass */
static int run_until_bound(uint32_t ms)
{
	uint32_t t0 = sim_clock_ms();

	while (!t_bound_any() && sim_clock_ms() - t0 < ms) {
		monitor_pass();
		cr_msleep(monitor_period_ms);
	}
	return t_bound_any();
}

static void hub_common_checks(void)
{
	CHECK_EQ(sim_stats()->addr_errors, 0);
	CHECK_EQ(sim_stats()->speed_errors, 0);
	CHECK_EQ(sim_stats()->tt_errors, 0);
	CHECK_EQ(sim_stats()->addr0_collisions, 0);
	CHECK_EQ(sim_stats()->toggle_errors, 0);
	CHECK_EQ(sim_stats()->proto_errors, 0);
	CHECK(sim_stats()->min_debounce_ms >= 100);	/* USB 2.0 7.1.7.3 */
}

/* the VF320 layout: root -> hub (1a40:0101) port 3 = stick, port 4 = a
 * second hub with nothing on it */
static void test_hub_vf320_layout(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .nblocks = 4096 };
	struct cr_usb_dev *h1;
	int hub1, hub2;

	setup_bus(&c);
	hub1 = sim_add_hub(-1, 0, 4, SIM_HIGH);
	hub2 = sim_add_hub(hub1, 4, 4, SIM_HIGH);
	(void)hub2;
	sim_move_msc(hub1, 3, 0);
	CHECK(run_until_bound(3000));
	h1 = hc.dev;
	CHECK(h1 != NULL);
	if (!h1)
		return;
	CHECK_EQ(h1->desc.bDeviceClass, 9);
	CHECK(h1->child[3] != NULL);
	CHECK(h1->child[4] != NULL);
	CHECK_EQ(h1->child[4] ? h1->child[4]->desc.bDeviceClass : 0, 9);
	CHECK_EQ(h1->child[3] ? h1->child[3]->addr : 0,
		 sim_dev_addr(sim_msc_index()));
	tmsc.ready_timeout_ms = 2000;
	CHECK_EQ(cr_msc_init_lun(&tmsc, 0), 0);
	check_read(0, 1);
	check_read(200, 130);
	hub_common_checks();
	teardown();
	CHECK_EQ(unbound, 1);
	CHECK_EQ(hc.addr_map[0] | hc.addr_map[1] | hc.addr_map[2] |
		 hc.addr_map[3], 0);	/* every address returned */
}

/* stick two hubs deep, plugged in 1.5 s after power-up, and a port whose
 * reset takes 300 ms */
static void test_hub_two_levels_late_slow(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };
	struct cr_usb_dev *h2;
	int hub1, hub2;

	setup_bus(&c);
	hub1 = sim_add_hub(-1, 0, 4, SIM_HIGH);
	hub2 = sim_add_hub(hub1, 4, 4, SIM_HIGH);
	sim_move_msc(hub2, 2, sim_clock_ms() + 1500);
	sim_port_reset_time(hub2, 2, 300);
	monitor_period_ms = 10;		/* debounce must come from the driver */
	CHECK(run_until_bound(1400) == 0);	/* not there yet */
	CHECK(run_until_bound(3000));
	monitor_period_ms = 100;
	h2 = hc.dev && hc.dev->child[4] ? hc.dev->child[4] : NULL;
	CHECK(h2 != NULL);
	CHECK(h2 && h2->child[2] != NULL);
	CHECK_EQ(h2 && h2->child[2] ? h2->child[2]->depth : 0, 2);
	tmsc.ready_timeout_ms = 2000;
	CHECK_EQ(cr_msc_init_lun(&tmsc, 0), 0);
	check_read(10, 40);
	CHECK(sim_stats()->hub_port_resets >= 2);
	hub_common_checks();
	teardown();
}

/* a reset that never completes: the port is given up after 3 tries and
 * the rest of the tree keeps working */
static void test_hub_reset_timeout(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };
	int hub1;

	setup_bus(&c);
	hub1 = sim_add_hub(-1, 0, 4, SIM_HIGH);
	sim_move_msc(hub1, 1, 0);
	sim_port_reset_time(hub1, 1, 100000);
	CHECK(run_until_bound(8000) == 0);
	CHECK(hc.dev != NULL);
	CHECK_EQ(sim_stats()->hub_port_resets, 4);	/* v4.4: 4 attempts */
	hub_common_checks();
	teardown();
}

/* full-speed stick behind the high-speed hub: transfers must carry the
 * hub's address/port so the controller issues split transactions */
static void test_hub_fs_device_via_tt(void)
{
	struct sim_dev_cfg c = { .high_speed = 0 };
	struct cr_usb_dev *d;
	int hub1, hub2;

	setup_bus(&c);
	hub1 = sim_add_hub(-1, 0, 4, SIM_HIGH);
	hub2 = sim_add_hub(hub1, 2, 4, SIM_HIGH);
	sim_move_msc(hub2, 3, 0);
	CHECK(run_until_bound(3000));
	d = hc.dev && hc.dev->child[2] ? hc.dev->child[2]->child[3] : NULL;
	CHECK(d != NULL);
	if (d) {
		CHECK_EQ(d->speed, CR_USB_SPEED_FULL);
		CHECK_EQ(d->tt_hub, hc.dev->child[2]->addr);
		CHECK_EQ(d->tt_port, 3);
		CHECK_EQ(d->intf[0].ep[0].mps, 64);
	}
	tmsc.ready_timeout_ms = 2000;
	CHECK_EQ(cr_msc_init_lun(&tmsc, 0), 0);
	check_read(3, 9);
	hub_common_checks();
	teardown();
}

/* unplug the stick behind the hub, then plug it back in */
static void test_hub_unplug_replug(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };
	int hub1;

	setup_bus(&c);
	hub1 = sim_add_hub(-1, 0, 4, SIM_HIGH);
	sim_move_msc(hub1, 3, 0);
	CHECK(run_until_bound(3000));
	sim_hub_unplug(hub1, 3);
	monitor_pass();
	CHECK_EQ(unbound, 1);
	CHECK(hc.dev && hc.dev->child[3] == NULL);
	bound = 0;
	sim_move_msc(hub1, 3, sim_clock_ms() + 200);
	CHECK(run_until_bound(3000));
	tmsc.ready_timeout_ms = 2000;
	CHECK_EQ(cr_msc_init_lun(&tmsc, 0), 0);
	check_read(0, 2);
	hub_common_checks();
	teardown();
}

/* ---- audit 2026-11-27: the real monitor pass (cr_usb_port_service) ---- */

/*
 * A device on one root port that never enumerates must not stop the
 * monitor: the VF320 runs one monitor task for both ports (hub + stick on
 * usb0, Wi-Fi on usb1).  The port is left alone until the device goes
 * away or is replugged, then tried again.
 */
static void test_port_service_gives_up_without_blocking(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };
	uint32_t t0;
	int resets;

	setup_bus(&c);
	sim_root_mute(1);
	sim_detach_at(sim_clock_ms() + 60000);	/* ends a blocking wait */
	t0 = sim_clock_ms();
	resets = sim_stats()->port_resets;
	cr_usb_port_service(&hc);
	/* 4 attempts per connection, as on hub ports (spec 9, v4.4) */
	CHECK_EQ(sim_stats()->port_resets - resets, 4);
	CHECK(hc.dev == NULL);
	CHECK(sim_clock_ms() - t0 < 5000);
	CHECK(cr_musb_attached(&hc));		/* returned with it attached */
	sim_detach_at(0);
	resets = sim_stats()->port_resets;
	cr_msleep(100);
	cr_usb_port_service(&hc);		/* given up: not retried */
	CHECK_EQ(sim_stats()->port_resets, resets);
	/* replugged between two passes: tried again, and it works now */
	sim_root_mute(0);
	sim_attach(0);
	sim_attach(1);
	cr_msleep(100);
	cr_usb_port_service(&hc);
	CHECK(hc.dev != NULL);
	CHECK_EQ(bound, 1);
	teardown();
	/* unplugged for a whole pass, then a working device */
	setup_bus(&c);
	sim_root_mute(1);
	sim_detach_at(sim_clock_ms() + 60000);
	cr_usb_port_service(&hc);		/* gives up */
	sim_detach_at(0);
	sim_attach(0);
	(void)cr_musb_take_events(&hc);		/* events consumed elsewhere */
	cr_usb_port_service(&hc);		/* sees the port empty */
	sim_root_mute(0);
	sim_attach(1);
	(void)cr_musb_take_events(&hc);
	cr_usb_port_service(&hc);
	CHECK(hc.dev != NULL);
	teardown();
}

/*
 * VBUS error is a known spurious event on this SoC: HiChip's glue drops it
 * before the MUSB core sees it (libusbdrv spec 5.5, vector 4: INTRUSB 0x80
 * alone -> nothing handled).  It must neither abort a transfer nor tear
 * down the device tree.
 */
static void test_spurious_vbus_error_ignored(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .nblocks = 4096 };
	struct cr_usb_dev *dev;

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	dev = hc.dev;
	sim_faults()->vbus_error_after_cbws = sim_stats()->cbws + 1;
	check_read(10, 8);
	cr_usb_port_service(&hc);
	CHECK(hc.dev == dev);
	CHECK_EQ(unbound, 0);
	check_read(20, 4);
	teardown();
}

/*
 * Babble in host mode: the controller ends the session and loses its FIFO
 * setup (Linux v4.4 musb_recover_from_babble, which the original runs:
 * root disconnect, FIFO configuration, session restart).  The device must
 * come back on a later pass.
 */
static void test_babble_restarts_session(void)
{
	struct sim_dev_cfg c = { .high_speed = 1, .nblocks = 4096 };
	uint8_t buf[512];
	int i;

	setup_bus(&c);
	cr_usb_port_service(&hc);
	CHECK(hc.dev != NULL);
	CHECK_EQ(bound, 1);
	tmsc.ready_timeout_ms = 2000;
	CHECK_EQ(cr_msc_init_lun(&tmsc, 0), 0);
	sim_faults()->babble_after_cbws = sim_stats()->cbws + 1;
	CHECK(cr_msc_read(&tmsc, 0, 1, buf) < 0);
	for (i = 0; i < 10 && bound < 2; i++) {
		cr_usb_port_service(&hc);
		cr_msleep(CR_USB_MONITOR_PERIOD_MS);
	}
	CHECK_EQ(unbound, 1);
	CHECK_EQ(bound, 2);
	CHECK(sim_reg8(MUSB_DEVCTL) & MUSB_DEVCTL_SESSION);
	if (hc.dev) {
		CHECK_EQ(cr_msc_init_lun(&tmsc, 0), 0);
		check_read(0, 4);
	}
	teardown();
}

/*
 * The status stage of a control transfer disables PING, as upstream
 * Linux v4.4 musb_host.c and the original (libusbdrv spec 8.6: status OUT
 * after an IN data stage writes CSR0 = 0x0842).
 */
static uint16_t status_csr0_write(void)
{
	size_t i;
	uint16_t v = 0;

	for (i = 0; i < sim_log_count(); i++) {
		const struct sim_wr *w = sim_log_get(i);

		if (w->off == MUSB_CSR0 && w->width == 2 &&
		    (w->val & MUSB_CSR0_H_STATUSPKT))
			v = (uint16_t)w->val;
	}
	return v;
}

static void test_ep0_status_stage_disables_ping(void)
{
	struct sim_dev_cfg c = { .high_speed = 1 };
	uint8_t d[18];

	setup_bus(&c);
	CHECK_EQ(bring_up(), 0);
	sim_log_start();
	CHECK_EQ(cr_usb_control(hc.dev, USB_DIR_IN, USB_REQ_GET_DESCRIPTOR,
				USB_DT_DEVICE << 8, 0, d, 18, 1000), 18);
	CHECK_EQ(status_csr0_write(), 0x0842);
	sim_log_start();
	CHECK_EQ(cr_usb_control(hc.dev, USB_DIR_OUT, USB_REQ_SET_CONFIGURATION,
				hc.dev->config_value, 0, NULL, 0, 1000), 0);
	CHECK_EQ(status_csr0_write(), 0x0860);
	teardown();
}

int main(void)
{
	RUN(test_hw_init_sequence);
	RUN(test_no_device);
	RUN(test_enumerate_hs);
	RUN(test_read_hs);
	RUN(test_read_fs);
	RUN(test_write_readback);
	RUN(test_write_protect);
	RUN(test_stall_data_in);
	RUN(test_bad_csw_reset_recovery);
	RUN(test_tur_not_ready_then_ready);
	RUN(test_get_max_lun_stall);
	RUN(test_nak_before_csw);
	RUN(test_unplug_during_io);
	RUN(test_hub_vf320_layout);
	RUN(test_hub_two_levels_late_slow);
	RUN(test_hub_reset_timeout);
	RUN(test_hub_fs_device_via_tt);
	RUN(test_hub_unplug_replug);
	RUN(test_port_service_gives_up_without_blocking);
	RUN(test_spurious_vbus_error_ignored);
	RUN(test_babble_restarts_session);
	RUN(test_ep0_status_stage_disables_ping);
	TEST_MAIN_END();
}
