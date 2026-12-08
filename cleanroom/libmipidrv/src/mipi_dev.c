// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libmipidrv.md
 *
 * mipi_init/mipi_exit, device-tree configuration (spec 4.1) and the
 * /dev/mipi node.  On the VF320 there is no /hcrtos/dsi0 node, so
 * mipi_init returns 0 without touching any register.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <nuttx/fs/fs.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/drivers/hc_clk_gate.h>
#include <hcuapi/gpio.h>
#include "mipi_ioctl.h"

#define DSI_NODE	"/hcrtos/dsi0"
#define TIMING_NODE	"/hcrtos/de-engine/VPInitInfo/rgb-cfg/timing-para"
#define MIPI_CLOCK_GATE	0x35

#define CR_SAME(a, b) _Static_assert((unsigned int)(a) == (b), #a)
CR_SAME(MIPI_DSI_SET_ON, CR_MIPI_DSI_SET_ON);
CR_SAME(MIPI_DSI_SET_OFF, CR_MIPI_DSI_SET_OFF);
CR_SAME(MIPI_DSI_SET_FORMAT, CR_MIPI_DSI_SET_FORMAT);
CR_SAME(MIPI_DSI_SET_CFG, CR_MIPI_DSI_SET_CFG);
CR_SAME(MIPI_DSI_INIT, CR_MIPI_DSI_INIT);
CR_SAME(MIPI_DSI_DCS_READ, CR_MIPI_DSI_DCS_READ);
CR_SAME(MIPI_DSI_DCS_WRITE, CR_MIPI_DSI_DCS_WRITE);
CR_SAME(MIPI_DSI_SEND_DCS_CMDS, CR_MIPI_DSI_SEND_DCS_CMDS);
CR_SAME(MIPI_DSI_SEND_DCS_INIT_SEQUENCE, CR_MIPI_DSI_SEND_DCS_INIT_SEQUENCE);
CR_SAME(MIPI_DSI_TIMING_INIT, CR_MIPI_DSI_TIMING_INIT);
CR_SAME(MIPI_DSI_SET_TIMING, CR_MIPI_DSI_SET_TIMING);
CR_SAME(MIPI_DSI_GET_TIMING, CR_MIPI_DSI_GET_TIMING);
CR_SAME(MIPI_DSI_GPIO_ENABLE, CR_MIPI_DSI_GPIO_ENABLE);
CR_SAME(MIPI_DSI_SET_DCS_INIT_SEQUENCE, CR_MIPI_DSI_SET_DCS_INIT_SEQUENCE);
_Static_assert(sizeof(struct mipi_display_timing) == 0x48, "timing size");

static struct cr_mipi_drv drv;

/* ---- platform hooks used by the core ---- */
void cr_mipi_gpio_out(uint32_t pin)
{
	gpio_configure((pinpad_e)pin, GPIO_DIR_OUTPUT);
}

void cr_mipi_gpio_set(uint32_t pin, uint32_t val)
{
	gpio_set_output((pinpad_e)pin, val ? true : false);
}

void cr_mipi_sleep_ms(uint32_t ms)
{
	usleep((useconds_t)ms * 1000);
}

void cr_mipi_note(const char *msg)
{
	printf("%s\n", msg);
}

/* ---- device tree ---- */
static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

/* cell 'idx' of a u32-array property; returns 0 if present */
static int dt_cell(int np, const char *name, int idx, uint32_t *out)
{
	int len = 0;
	const uint8_t *p = fdt_get_property_data_by_name(np, name, &len);

	if (!p || len < 4 * (idx + 1))
		return -1;
	*out = be32(p + 4 * idx);
	return 0;
}

static uint32_t dt_u32(int np, const char *name, uint32_t def)
{
	uint32_t v;

	return dt_cell(np, name, 0, &v) ? def : v;
}

static int dt_len(int np, const char *name)
{
	int len = 0;

	if (!fdt_get_property_data_by_name(np, name, &len))
		return -1;
	return len;
}

static void dt_gpio3(int np, const char *name, struct cr_mipi_gpio *g)
{
	uint32_t v;
	int len = dt_len(np, name);

	g->pin = CR_MIPI_NO_PIN;
	g->level = 0;
	g->valid = 0;
	if (dt_cell(np, name, 0, &g->pin))
		return;
	g->valid = len >= 8;
	if (!dt_cell(np, name, 2, &v))
		g->level = v;
}

static uint32_t dt_base(int np, int cell, uint32_t def)
{
	uint32_t v;

	return dt_cell(np, "reg", cell, &v) ? def : (v | 0xA0000000u);
}

static void read_dsi_node(int np, struct cr_mipi_cfg *c)
{
	static const char *const swap_props[5] = {
		"clock-swap-enable", "data0-swap-enable", "data1-swap-enable",
		"data2-swap-enable", "data3-swap-enable",
	};
	const uint8_t *seq;
	uint32_t v;
	int i, len, n;

	c->host = dt_base(np, 0, 0xB884A000u);
	c->sysmux = dt_base(np, 2, 0xB8800444u);
	c->rstctl = dt_base(np, 4, 0xB8800080u);

	seq = fdt_get_property_data_by_name(np, "panel-init-sequence", &len);
	if (seq && len > 0) {
		c->init_seq = seq;
		c->init_seq_len = (uint32_t)len;
	}

	c->lcd_reset.pin = dt_u32(np, "lcd-reset-gpios-rtos", CR_MIPI_NO_PIN);
	c->lcd_reset.level = 0;		/* the level cell is never applied */
	for (i = 0; i < CR_MIPI_MAX_LCD_EN; i++)
		c->lcd_en[i].pin = CR_MIPI_NO_PIN;
	len = dt_len(np, "lcd-enable-gpios-rtos");
	n = len > 0 ? len / 8 : 0;
	if (n > CR_MIPI_MAX_LCD_EN)
		n = CR_MIPI_MAX_LCD_EN;
	for (i = 0; i < n; i++) {
		if (!dt_cell(np, "lcd-enable-gpios-rtos", 2 * i, &v))
			c->lcd_en[i].pin = v;
		if (!dt_cell(np, "lcd-enable-gpios-rtos", 2 * i + 1, &v))
			c->lcd_en[i].level = v;
	}
	dt_gpio3(np, "enable-gpios", &c->enable);
	dt_gpio3(np, "reset-gpios", &c->reset);

	c->init_delay_ms = dt_u32(np, "init-delay-ms", 0);
	c->reset_delay_ms = dt_u32(np, "reset-delay-ms", 0);
	c->enable_delay_ms = dt_u32(np, "enable-delay-ms", 0);
	c->prepare_delay_ms = dt_u32(np, "prepare-delay-ms", 0);
	c->t.clk_frequency = dt_u32(np, "clock-frequency", 0);
	c->t.lane_num = (unsigned char)dt_u32(np, "dsi,lanes", 4);
	c->t.color_mode = (mipi_lcd_color_mode_e)dt_u32(np, "dsi,format",
							MIPI_COLOR_RGB888);
	c->t.packet_cfg = dt_u32(np, "dsi,cfg", 0x1C);
	c->t.dsi_flags = dt_u32(np, "dsi,flags", CR_MIPI_DEFAULT_FLAGS);
	c->src_sel = dt_u32(np, "src-sel", 0);
	c->t.drive_strength =
		(mipi_drive_strength_e)dt_u32(np, "mipi-drive-strength", 2);
	c->default_off = fdt_property_read_bool(np, "default-off");
	c->dupl_2lane = fdt_property_read_bool(np, "dupl-2lane-en");
	c->t.swap_flags = 0;
	for (i = 0; i < 5; i++)
		if (fdt_property_read_bool(np, swap_props[i]))
			c->t.swap_flags |= 1u << i;
	if (!dt_cell(np, "dsi,swap", 0, &v))
		c->t.swap_flags = v;
}

static int read_timing_node(struct mipi_display_timing *t)
{
	int np = fdt_get_node_offset_by_path(TIMING_NODE);

	if (np < 0 || !dt_u32(np, "b-enable", 0))
		return -1;
	t->h_active_len = dt_u32(np, "h-active-len", 0);
	t->h_back_len = dt_u32(np, "h-back-len", 0);
	t->h_front_len = dt_u32(np, "h-front-len", 0);
	t->h_sync_len = dt_u32(np, "h-sync-len", 0);
	t->h_total_len = dt_u32(np, "h-total-len", 0);
	t->v_active_len = dt_u32(np, "v-active-len", 0);
	t->v_back_len = dt_u32(np, "v-back-len", 0);
	t->v_front_len = dt_u32(np, "v-front-len", 0);
	t->v_sync_len = dt_u32(np, "v-sync-len", 0);
	t->v_total_len = dt_u32(np, "v-total-len", 0);
	t->h_sync_level = (unsigned char)dt_u32(np, "h-sync-level", 0);
	t->v_sync_level = (unsigned char)dt_u32(np, "v-sync-level", 0);
	t->pclk = (unsigned char)dt_u32(np, "output-clock", 0);
	return 0;
}

/* ---- /dev/mipi ---- */
static int mipi_dev_ioctl(struct file *filep, int cmd, unsigned long arg)
{
	return cr_mipi_ioctl(&drv, (unsigned int)cmd, arg);
}

static const struct file_operations mipi_fops = {
	.open = dummy_open,
	.close = dummy_close,
	.read = dummy_read,
	.write = dummy_write,
	.ioctl = mipi_dev_ioctl,
};

int mipi_init(void)
{
	uint8_t *keep = drv.seq_buf;	/* allocated once per driver life */
	int np;

	memset(&drv, 0, sizeof(drv));
	drv.seq_buf = keep;
	np = fdt_node_probe_by_path(DSI_NODE);
	if (np < 0)
		return 0;

	read_dsi_node(np, &drv.cfg);
	if (read_timing_node(&drv.cfg.t)) {
		printf("mipi: %s missing or disabled\n", TIMING_NODE);
		return 0;
	}
	drv.cfg.valid = 1;
	if (drv.cfg.default_off)
		printf("mipi default off : %d\n", drv.cfg.default_off);
	if (drv.cfg.dupl_2lane)
		printf("dupl 2lane is enabled\n");

	cr_mipi_hal_load(&drv.hal, &drv.cfg);
	hc_clk_enable((enum CLOCK_GATE)MIPI_CLOCK_GATE);
	cr_mipi_start(&drv);
	return register_driver("/dev/mipi", &mipi_fops, 0666, NULL);
}

void mipi_exit(void)
{
	unregister_driver("/dev/mipi");
}
