/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room test harness (host only)
 *
 * A behavioural model of an MUSB host controller register file (public
 * MUSB programming model) with one emulated USB device behind its root
 * port: a Bulk-Only mass-storage stick backed by a RAM disk (USB MSC BOT
 * 1.0, SCSI SPC/SBC).  Transfers complete synchronously unless the device
 * NAKs.  The model checks protocol details the driver must get right
 * (data toggles, addressing, CBW/CSW framing) and counts violations.
 */
#ifndef CR_TEST_SIM_H
#define CR_TEST_SIM_H

#include <stdint.h>
#include <stddef.h>

#define SIM_BASE	0x100000u

struct sim_dev_cfg {
	int high_speed;		/* 1: HS (bulk mps 512), 0: FS (64) */
	uint8_t max_lun;
	int stall_get_max_lun;
	uint32_t nblocks;
	int write_protect;
	int tur_not_ready;	/* TUR fails this many times first */
	int nak_before_csw;	/* NAK the CSW IN token this many times */
	uint32_t sector_size;	/* 0: 512 */
	uint8_t tur_key, tur_asc, tur_ascq;	/* TUR always fails with this */
	int rc_unit_attention;	/* READ CAPACITY: CHECK CONDITION 6/29/00 */
	int read_fail;		/* fail this many READ(10)s: MEDIUM ERROR */
	unsigned int bulk_latency_us;	/* bulk IN: REQPKT -> packet time */
};

struct sim_stats {
	int toggle_errors;	/* packet with wrong DATA0/1 */
	int addr_errors;	/* token to an address nobody owns */
	int proto_errors;	/* malformed CBW, wrong-phase traffic */
	int bot_resets;
	int clear_halts;
	int port_resets;
	int cbws;
	int set_address;	/* last address assigned */
	int config;
	unsigned int max_nak_streak;
	int speed_errors;	/* TYPE speed field wrong for the device */
	int tt_errors;		/* hub address/port registers wrong */
	int addr0_collisions;	/* two devices answering one address */
	int hub_port_resets;
	int hub_status_reads;
	uint32_t min_debounce_ms;	/* shortest connect -> port reset */
};

/* fault injection, each fires once */
struct sim_faults {
	int stall_next_data_in;	/* stall the data stage of the next IN cmd */
	int bad_csw_sig;	/* corrupt the next CSW signature */
	int unplug_after_cbws;	/* unplug when this many CBWs were seen */
	int vbus_error_after_cbws;	/* raise a (spurious) VBUS error there */
	int babble_after_cbws;	/* babble there: the core drops the session */
	int short_read_next;	/* next READ(10) sends half its data, then a
				 * CSW with the true residue (1) or 0 (2) */
};

void sim_reset(const struct sim_dev_cfg *cfg);

/* topology (after sim_reset, which puts the stick on the root port):
 * speed 1 low, 2 full, 3 high */
#define SIM_LOW		1
#define SIM_FULL	2
#define SIM_HIGH	3
int sim_add_dev(int kind, int parent, int port, int speed);
int sim_add_hub(int parent, int port, int nports, int speed); /* -1 root */
void sim_move_msc(int hub, int port, uint32_t appear_ms); /* 0: now */
void sim_port_reset_time(int hub, int port, uint32_t ms);
void sim_hub_unplug(int hub, int port);
int sim_dev_addr(int idx);
int sim_msc_index(void);
void sim_attach(int attached);
void sim_root_mute(int mute);	/* root device attached but never answers */
void sim_detach_at(uint32_t ms);	/* root port detaches at that time */
struct sim_stats *sim_stats(void);
struct sim_faults *sim_faults(void);
uint8_t *sim_disk(void);	/* NULL for a sparse (large) disk */
uint8_t *sim_sector0(void);	/* sector 0 of a sparse disk */
uint8_t sim_read_byte(uint64_t lba, uint32_t off);
size_t sim_cbw_count(void);
const uint8_t *sim_cbw(size_t i);	/* 31-byte CBWs as received */
size_t sim_setup_count(void);
const uint8_t *sim_setup(size_t i);	/* 8-byte SETUP packets */
void sim_logs_clear(void);
void sim_cfg_read_fail(int n);
uint8_t sim_reg8(unsigned int off);	/* raw peek, no side effects */

/* virtual clock (ms), advanced by the delay primitives */
uint32_t sim_clock_ms(void);

/* register write log for sequence checks */
struct sim_wr {
	unsigned int off;
	unsigned int width;
	uint32_t val;
};
void sim_log_start(void);
size_t sim_log_count(void);
const struct sim_wr *sim_log_get(size_t i);

#endif
