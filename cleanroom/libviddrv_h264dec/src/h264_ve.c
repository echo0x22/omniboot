// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv_h264dec.md (3.2, 4.1,
 * 4.3) and specs/libviddrv_h264dec_playback.md (1.1, 2.4, 5)
 *
 * The VE command-queue engine: interrupt unmask and enable, queue start,
 * completion interrupt, the stop sequence and reset pulse A. One queue runs
 * at a time; the caller serializes.
 */
#include "h264dec.h"
#include "h264_os.h"
#include "cr_io.h"

#define SYS		0xb8800000u
#define SYS_IRQ_MASK0	(SYS + 0x28)
#define SYS_RESET	(SYS + 0x80)
#define VE_TOP		0xb8802000u
#define VE_CORE		0xb8802200u
#define SCALER		0xb8802400u
#define CMDQ_CTRL	(VE_TOP + 0xc0)
#define CMDQ_LENGTH	(VE_TOP + 0xc4)
#define CMDQ_START	(VE_TOP + 0xc8)
#define CMDQ_INT	(VE_TOP + 0xcc)
#define CTRL_STATE	(VE_CORE + 0x88)
#define MB_COUNT	(VE_CORE + 0x8c)
#define MBA		(VE_CORE + 0x90)

#define ST_ERROR	(1u << 1)
#define ST_PA_ERROR	(1u << 6)
#define ST_BUSY_MASK	0x0017ff00u
#define STOP_WAIT_US	50000u

/* At instance creation: word read-modify-write of interrupt bank 0. */
void h264_ve_unmask(void)
{
	cr_wr32(SYS_IRQ_MASK0, cr_rd32(SYS_IRQ_MASK0) | 2);
}

void h264_ve_enable(void)
{
	cr_wr32(VE_TOP, 1);
}

/* Reset pulse A (3.2): byte pulse with interrupts off, byte unmask, the
 * core must then be idle, VE re-enabled. */
int h264_ve_reset_a(void)
{
	int idle;

	h264_os_irq_disable();
	cr_wr8(SYS_RESET, 2);
	cr_udelay(50);
	cr_wr8(SYS_RESET, 0);
	cr_wr8(SYS_IRQ_MASK0, (uint8_t)(cr_rd8(SYS_IRQ_MASK0) | 2));
	h264_os_irq_enable();
	idle = !(cr_rd32(CTRL_STATE) & ST_BUSY_MASK);
	cr_wr32(VE_TOP, 1);
	return idle ? 0 : -1;	/* the original asserts on a busy core */
}

int h264_ve_kick(struct h264_ve *ve, const struct h264_q *q, uint32_t pic_mbs,
		 uint32_t height_mbs)
{
	if (!ve || !q || !q->used || q->used > q->size || (q->used & 7) ||
	    (ve->queue_phys & 255) || ve->busy)
		return -1;
	ve->busy = 1;
	ve->done = 0;
	ve->pic_mbs = pic_mbs;
	ve->height_mbs = height_mbs;
	cr_wr32(CMDQ_CTRL, (ve->queue_phys & 0x0fffff00u) | 0x10000000u);
	cr_wr32(CMDQ_LENGTH, q->used / 8);
	cr_wr32(CMDQ_START, 1);
	ve->kicks++;
	return 0;
}

/* Interrupt half (4.3, playback 2.4). Returns 0 when not the queue's. */
int h264_ve_isr(struct h264_ve *ve)
{
	if (!(cr_rd32(CMDQ_INT) & 1))
		return 0;
	cr_wr32(CMDQ_CTRL, 0);
	cr_wr32(CTRL_STATE, 7);
	cr_wr32(CMDQ_INT, 1);
	ve->state = cr_rd32(CTRL_STATE);
	ve->mbs = cr_rd16(MB_COUNT);
	ve->mba_y = cr_rd8(MBA);
	ve->done = 1;
	return 1;
}

/* Task half: judge the finished picture (no error, the last macroblock
 * row reached at least a third of the picture, at least half of its
 * macroblocks) and recover the core after a failure. 1 = failed. */
int h264_ve_complete(struct h264_ve *ve)
{
	int failed;

	if (!ve || !ve->busy || !ve->done)
		return -1;
	ve->busy = 0;
	failed = (ve->state & (ST_ERROR | ST_PA_ERROR)) ||
		 ve->mba_y < ve->height_mbs / 3 || 2 * ve->mbs < ve->pic_mbs;
	if (!failed)
		return 0;
	ve->errors++;
	(void)h264_ve_reset_a();
	return 1;
}

/* A queue that never completed: stop it and reset the core. */
void h264_ve_timeout(struct h264_ve *ve)
{
	cr_wr32(CMDQ_CTRL, 0);
	ve->busy = 0;
	ve->done = 0;
	ve->errors++;
	(void)h264_ve_reset_a();
}

/* Stop (decore 6, release): wait up to 50 ms for the core to go idle,
 * then reset pulse A. */
int h264_ve_stop(void)
{
	uint32_t waited = 0;

	while ((cr_rd32(CTRL_STATE) & ST_BUSY_MASK) && waited < STOP_WAIT_US) {
		cr_udelay(100);
		waited += 100;
	}
	(void)cr_rd32(CTRL_STATE);
	return h264_ve_reset_a();
}

/* Secondary scaler (playback spec 10.2, first table): copy Y and C
 * addresses, output line width, orientation word, before the kick; the copy
 * is a tile-mode-1 picture of the same size (10.3). */
void h264_ve_scaler(uint32_t y, uint32_t c, uint32_t width, uint32_t orient)
{
	cr_wr32(SCALER + 0x30, y);
	cr_wr32(SCALER + 0x34, c);
	cr_wr32(SCALER + 0x00, width);
	cr_wr32(SCALER + 0x04, orient);
}

#define ORIENT_ROT180	0x08000000u	/* playback spec 10.2 */
#define ORIENT_MIRROR	0x10000000u	/* left-right */

uint32_t h264_orientation(uint32_t rotate, uint32_t mirror)
{
	uint32_t o = 0;

	if (rotate == 2)			/* ROTATE_TYPE_180 */
		o ^= ORIENT_ROT180;
	if (mirror == 1)			/* MIRROR_TYPE_LEFTRIGHT */
		o ^= ORIENT_MIRROR;
	else if (mirror == 2)	/* UPDOWN: 10.2 "Quirk", the may-be-fixed form */
		o ^= ORIENT_ROT180 | ORIENT_MIRROR;
	return o;
}
