// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/boot-path.md (section 4)
 *
 * PQ on the VF320: pq_init only registers /dev/pq (there is no MIPI-DSI
 * device); open enables the PQ clock and reads the RGB routing word;
 * PQ_START registers a one-shot DE vblank callback that programs the PQ
 * block with the built-in defaults and routes the panel source through PQ
 * (the spec's normative sequence, replayed from a generated table).  The
 * MIPI variant of pq_init is given by the spec "for reference only" and
 * fails loudly here.
 */
#include "vid_sdk.h"
#include "vid_dev.h"

int cr_vid_run_pq_vblank(void);

static int pq_started;

static void pq_vblank(void *arg)
{
	if (cr_vid_run_pq_vblank())
		printf("pq: vblank programming failed\n");
	pq_started = 1;
}

static int pq_open(struct file *filep)
{
	uint32_t a, b, c;

	hc_clk_enable(70);
	a = cr_rd32(VID_SYS + 0x44c);
	b = cr_rd32(VID_SYS + 0x44c);
	c = cr_rd32(VID_SYS + 0x44c);
	(void)a;
	(void)b;
	(void)c;
	/* The routing flags are not specified. The original prints 1 1 1 for
	 * every value of the word (black-box run with 16 values including 0
	 * and all ones, 28 Nov; the same line on the VF320's UART). */
	printf("pq rgb cfg:%d %d %d\n", 1, 1, 1);
	return 0;
}

static int pq_close(struct file *filep)
{
	return 0;
}

static int pq_ioctl(struct file *filep, int cmd, unsigned long arg)
{
	static struct vid_vblank_cb cb = { pq_vblank, NULL };
	struct dis_device *dis;

	if ((uint32_t)cmd != PQ_START) {
		printf("pq: ioctl 0x%08x not implemented (clean-room "
		       "libviddrv, VF320 boot path only)\n", (unsigned int)cmd);
		return -1;
	}
	printf("pq_reg_vblank_cb\n");
	dis = hc_dev_get_by_type(NULL, VID_CLASS_DIS);
	if (!dis)
		return -1;
	return hc_dis_ioctl(dis, VID_DIS_IOCTL_VBLANK_CB, (uintptr_t)&cb) ?
	       -1 : 0;
}

/* No data moves through /dev/pq; read and write exist for open()'s access
 * check (the loader opens it O_WRONLY, cmd/pq_start.c) and return 0, as the
 * original's do. */
static ssize_t pq_read(struct file *filep, char *buf, size_t n)
{
	return 0;
}

static ssize_t pq_write(struct file *filep, const char *buf, size_t n)
{
	return 0;
}

static const struct file_operations pq_fops = {
	.open = pq_open,
	.close = pq_close,
	.read = pq_read,
	.write = pq_write,
	.ioctl = pq_ioctl,
};

int pq_init(void)
{
	int fd;

	/* the original's line: "pq_init 561" on every VF320 boot log */
	printf("%s %d\n", "pq_init", 561);
	fd = open("/dev/mipi", 2);
	if (fd > 0) {
		/* MIPI-DSI panel: PQ is initialised at boot by the original.
		 * Not specified beyond a reference outline. */
		printf("pq_init: MIPI-DSI configuration not implemented "
		       "(clean-room libviddrv, VF320 boot path only)\n");
		close(fd);
		return -1;
	}
	/* descriptor 0 counts as failure, as in the original */
	return register_driver("/dev/pq", &pq_fops, 0666, NULL);
}

#ifdef CR_HOST_TEST
int cr_vid_pq_started(void)
{
	return pq_started;
}
#endif
