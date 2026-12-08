// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/boot-path.md (sections
 * 1 and 5)
 *
 * g_sysdts and the video-engine part of the device tree (llav_vdec_init),
 * the HDMI TX entry (disabled node only), and the loader file operations.
 */
#include "vid_stream.h"
#include "vid_dev.h"
#include <fcntl.h>

struct sysdts g_sysdts;

static void *viddec_mutex;
static uint32_t viddec_kshm_size;
static unsigned int viddec_opens;

static uint32_t dt_u32(int np, const char *name, uint32_t def)
{
	u32 v;

	return fdt_get_property_u_32_index(np, name, 0, &v) ? def : v;
}

int llav_vdec_init(void)
{
	struct sysdts_ve *ve = &g_sysdts.ve;
	int np = fdt_node_probe_by_path("/hcrtos/video-engine");
	uint32_t r, chip;

	if (np < 0)
		return 0;		/* missing or disabled */
	memset(ve, 0, sizeof(*ve));
	ve->clock = dt_u32(np, "clock", 0xffffffffu);
	ve->ve_dig_pll_clk = dt_u32(np, "ve-dig-pll-clk", 0xffffffffu);
	ve->dynamic_resolution_support =
		dt_u32(np, "dynamic-resolution-support", 0);
	ve->video_in_support = dt_u32(np, "video-in-support", 0);
	ve->mm_fb_size = dt_u32(np, "mm-fb-size", 0);
	ve->mm_vbv_size = dt_u32(np, "mm-vbv-size", 0);
	ve->mm_mf_size = dt_u32(np, "mm-mf-size", 0);
	ve->mm_vin_fb_size = dt_u32(np, "mm-vin-fb-size", 0);
	ve->avc_extra_fb_num = dt_u32(np, "avc-extra-fb-num", 0);
	ve->avc_mb_nei_size = dt_u32(np, "avc-mb-nei-size", 0);
	ve->avc_cmd_queue_size = dt_u32(np, "avc-cmd-queue-size", 0);
	ve->avc_vbv_size = dt_u32(np, "avc-vbv-size", 0);
	ve->avc_mem_size = dt_u32(np, "avc-mem-size", 0);
	ve->avc_mem_full_use = dt_u32(np, "avc-mem-full-use", 0);
	ve->ve_scale_disable = dt_u32(np, "ve-scale-disable", 0);
	ve->ve_dynamic_contrast_disable =
		dt_u32(np, "ve-dynamic-contrast-disable", 0);
	hc_clk_enable(10);
	hc_clk_enable(27);
	/* reset release (boot-path.md 5): SYS +0x80 bits 1..3 and +0x84 bit 31
	 * cleared, the other bits kept (keep masks of the vector) */
	r = cr_rd32(VID_SYS + 0x80);
	cr_wr32(VID_SYS + 0x80, r & ~0x0000000eu);
	r = cr_rd32(VID_SYS + 0x84);
	cr_wr32(VID_SYS + 0x84, r & ~0x80000000u);
	(void)cr_rd32(VID_SYS);
	chip = cr_rd32(VID_SYS);
	if ((chip >> 16) != 0x1600u)
		return 0;		/* the HC16xx part follows */
	/* video-engine PLL from ve-dig-pll-clk (MHz): N = (MHz * 10 - 24) / 24,
	 * f = 2.4 MHz * (N + 1), bit 31 enable, low half kept */
	if (ve->ve_dig_pll_clk != 0xffffffffu) {
		r = cr_rd32(VID_SYS + 0x3a0);
		cr_wr32(VID_SYS + 0x3a0, (r & 0x0000ffffu) | 0x80000000u |
			((ve->ve_dig_pll_clk * 10u - 24u) / 24u & 0x7fffu) << 16);
	}
	/* video-engine clock select [26:24] := DT clock (VF320: 5) */
	if (ve->clock != 0xffffffffu) {
		r = cr_rd32(VID_SYS + 0x7c);
		cr_wr32(VID_SYS + 0x7c, (r & ~0x07000000u) | (ve->clock & 7u) << 24);
	}
	return 0;
}

int llav_hdmi_init(void)
{
	if (fdt_node_probe_by_path("/hcrtos/hdmi") < 0)
		return 0;		/* status = "disabled" on the VF320 */
	printf("llav_hdmi_init: HDMI TX not implemented (clean-room "
	       "libviddrv, VF320 boot path only)\n");
	return -1;
}

static int viddec_open(struct file *filep)
{
	struct vid_stream *s;

	if (!filep)
		return -EINVAL;
	xSemaphoreTake(viddec_mutex, portMAX_DELAY);
	s = vid_stream_open(viddec_kshm_size, cr_vid_file_priv(filep));
	if (s) {
		if (!viddec_opens) {
			int fd = open("/dev/sndC0i2so", O_WRONLY);
			if (fd >= 0)
				close(fd);
			else
				hc_clk_enable(42);
		}
		filep->f_priv = s;
		viddec_opens++;
	}
	xSemaphoreGive(viddec_mutex);
	return s ? 0 : -ENOMEM;
}

static int viddec_close(struct file *filep)
{
	xSemaphoreTake(viddec_mutex, portMAX_DELAY);
	if (filep->f_priv) {
		vid_stream_close(filep->f_priv);
		filep->f_priv = NULL;
		viddec_opens--;
	}
	xSemaphoreGive(viddec_mutex);
	return 0;
}

static ssize_t viddec_write(struct file *filep, const char *buf, size_t len)
{
	int rc;

	xSemaphoreTake(viddec_mutex, portMAX_DELAY);
	rc = vid_stream_write(filep->f_priv, buf, len);
	xSemaphoreGive(viddec_mutex);
	return rc;
}

/* No output is read through /dev/viddec. The original registers a read that
 * returns -1 before and after VIDDEC_INIT (black-box run, 28 Nov); having it
 * keeps open(O_RDONLY) accepted as there (NuttX inode_checkflags). */
static ssize_t viddec_read(struct file *filep, char *buf, size_t len)
{
	return -1;
}

static int viddec_ioctl(struct file *filep, int cmd, unsigned long arg)
{
	int rc;

	xSemaphoreTake(viddec_mutex, portMAX_DELAY);
	rc = vid_stream_ioctl(filep->f_priv, (unsigned int)cmd, arg);
	xSemaphoreGive(viddec_mutex);
	return rc;
}

static const struct file_operations viddec_fops = {
	.open = viddec_open,
	.close = viddec_close,
	.read = viddec_read,
	.write = viddec_write,
	.ioctl = viddec_ioctl,
};

int viddec_driver_init(void)
{
	int np, rc;

	if (viddec_mutex)
		return -EBUSY;
	np = fdt_node_probe_by_path("/hcrtos/viddec");
	viddec_kshm_size = np < 0 ? 0 : dt_u32(np, "kshm_size", 0);
	viddec_mutex = xSemaphoreCreateMutex();
	if (!viddec_mutex)
		return -1;
	/* INIT reports -ENOSYS when no codec plugin is linked. */
	rc = register_driver("/dev/viddec", &viddec_fops, 0666,
			     (void *)cr_vid_plugin_output());
	if (rc < 0) {
		vSemaphoreDelete(viddec_mutex);
		viddec_mutex = NULL;
	}
	return rc;
}

int viddec_driver_exit(void)
{
	int rc;

	if (!viddec_mutex)
		return 0;
	xSemaphoreTake(viddec_mutex, portMAX_DELAY);
	rc = viddec_opens ? -EBUSY : unregister_driver("/dev/viddec");
	xSemaphoreGive(viddec_mutex);
	if (!rc) {
		vSemaphoreDelete(viddec_mutex);
		viddec_mutex = NULL;
	}
	return rc;
}
