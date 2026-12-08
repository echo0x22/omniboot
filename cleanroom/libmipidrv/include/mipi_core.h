/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libmipidrv.md
 *
 * Internal interface of the DSI host / D-PHY core.  The public types come
 * from the SDK header hcuapi/mipi.h; host tests (CR_HOST_TEST) get an
 * identical struct layout here (0x48 bytes, spec section 4.5).
 */
#ifndef CR_MIPI_CORE_H
#define CR_MIPI_CORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef CR_HOST_TEST
typedef enum MIPI_LCD_COLOR_MODE {
	MIPI_COLOR_RGB565_0, MIPI_COLOR_RGB565_1, MIPI_COLOR_RGB565_2,
	MIPI_COLOR_RGB666_0, MIPI_COLOR_RGB666_1, MIPI_COLOR_RGB888,
} mipi_lcd_color_mode_e;
typedef enum MIPI_DRIVE_STRENGTH_E_ {
	MIPI_DRIVE_STRENGTH_MIDIMUN, MIPI_DRIVE_STRENGTH_MIDDLE,
	MIPI_DRIVE_STRENGTH_BIGGER, MIPI_DRIVE_STRENGTH_MAXIMUM,
} mipi_drive_strength_e;
struct mipi_display_timing {
	unsigned int clk_frequency;
	unsigned int h_total_len;
	unsigned int v_total_len;
	unsigned int h_active_len;
	unsigned int v_active_len;
	unsigned int h_front_len;
	unsigned int h_sync_len;
	unsigned int h_back_len;
	unsigned int v_front_len;
	unsigned int v_sync_len;
	unsigned int v_back_len;
	unsigned int packet_cfg;
	unsigned char pclk;
	unsigned char lane_num;
	mipi_lcd_color_mode_e color_mode;
	unsigned char h_sync_level;
	unsigned char v_sync_level;
	unsigned int dsi_flags;
	mipi_drive_strength_e drive_strength;
	unsigned int swap_flags;
};
#define MIPI_MAX_PACKET_SIZE 4032
#else
#include <hcuapi/mipi.h>
#endif

#define CR_MIPI_NO_PIN		0xA0
#define CR_MIPI_MAX_LCD_EN	5
#define CR_MIPI_DEFAULT_FLAGS	0x3FD

/* ioctl values, spec section 4.5 (checked against hcuapi/mipi.h) */
#define CR_MIPI_DSI_SET_ON			0x20001e00u
#define CR_MIPI_DSI_SET_OFF			0x20001e01u
#define CR_MIPI_DSI_SET_FORMAT			0x20001e02u
#define CR_MIPI_DSI_SET_CFG			0x20001e03u
#define CR_MIPI_DSI_INIT			0x20001e04u
#define CR_MIPI_DSI_DCS_READ			0xc0081e05u
#define CR_MIPI_DSI_DCS_WRITE			0x81031e06u
#define CR_MIPI_DSI_SEND_DCS_CMDS		0x8fc41e07u
#define CR_MIPI_DSI_SEND_DCS_INIT_SEQUENCE	0x20001e08u
#define CR_MIPI_DSI_TIMING_INIT			0x20001e09u
#define CR_MIPI_DSI_SET_TIMING			0x80481e0au
#define CR_MIPI_DSI_GET_TIMING			0x40481e0bu
#define CR_MIPI_DSI_GPIO_ENABLE			0x20001e0cu
#define CR_MIPI_DSI_SET_DCS_INIT_SEQUENCE	0x8fc41e0du

struct cr_mipi_gpio {
	uint32_t pin;		/* CR_MIPI_NO_PIN: none */
	uint32_t level;
	int valid;		/* enable-gpios / reset-gpios only */
};

/* Driver configuration (from the device tree / ioctls). */
struct cr_mipi_cfg {
	uintptr_t host;		/* DSI host, KSEG1; PHY = +0x100, aux = +0x200 */
	uintptr_t sysmux;
	uintptr_t rstctl;
	struct mipi_display_timing t;	/* timing + dsi,* settings */
	uint32_t src_sel;
	int dupl_2lane;
	int default_off;
	struct cr_mipi_gpio lcd_reset;
	struct cr_mipi_gpio lcd_en[CR_MIPI_MAX_LCD_EN];
	struct cr_mipi_gpio enable;
	struct cr_mipi_gpio reset;
	uint32_t init_delay_ms, reset_delay_ms, enable_delay_ms;
	uint32_t prepare_delay_ms;
	const uint8_t *init_seq;
	uint32_t init_seq_len;
	int valid;
};

/* The HAL's own copy plus the derived clocks (spec 4.3). */
struct cr_mipi_hal {
	struct cr_mipi_cfg c;
	float pclk_mhz;
	uint32_t bytes_per_pixel;
	uint32_t pclk_hz, byte_hz, lane_bps, esc_hz;
	uint32_t prediv, fbdiv;
	uint32_t byte_ps, pclk_ps, ui_ps, ref_ps, esc_ps;
	uint32_t pkt_cfg;
};

/* core (mipi_core.c) */
float cr_mipi_pclk_mhz(uintptr_t host, unsigned int code);
void cr_mipi_hal_load(struct cr_mipi_hal *h, const struct cr_mipi_cfg *c);
void cr_mipi_program_lane(const struct cr_mipi_hal *h, unsigned int base);
void cr_mipi_program_lanes(const struct cr_mipi_hal *h, unsigned int n);
int cr_mipi_bringup(struct cr_mipi_hal *h);
void cr_mipi_panel_power_up(const struct cr_mipi_cfg *c);
void cr_mipi_cmd_mode(const struct cr_mipi_hal *h);
void cr_mipi_video_mode(const struct cr_mipi_hal *h);
void cr_mipi_set_src_sel(const struct cr_mipi_cfg *c);
int cr_mipi_send_packet(uintptr_t host, uint8_t type, uint8_t len,
			uint8_t delay_ms, const uint8_t *payload);
int cr_mipi_send_list(uintptr_t host, const uint8_t *buf, uint32_t count);
int cr_mipi_dcs_read(uintptr_t host, uint8_t type, uint8_t cmd0,
		     uint8_t cmd1, uint8_t timeout, uint8_t size,
		     uint8_t *data);
int cr_mipi_enabled_flag(uintptr_t host);
void cr_mipi_set_enabled_flag(uintptr_t host);
void cr_mipi_set_format(struct cr_mipi_cfg *c, const struct cr_mipi_hal *h,
			uint32_t mode);
void cr_mipi_set_cfg(struct cr_mipi_cfg *c, struct cr_mipi_hal *h,
		     uint32_t cfg);
void cr_mipi_gpio_enable(const struct cr_mipi_cfg *c, unsigned long on);

/* Field write of R[reg][hi:lo] (spec 3.1); exposed for tests. */
void cr_mipi_fld(uintptr_t addr, unsigned int hi, unsigned int lo,
		 uint32_t val);

/* platform hooks: target glue (mipi_dev.c) or the test harness */
void cr_mipi_gpio_out(uint32_t pin);
void cr_mipi_gpio_set(uint32_t pin, uint32_t val);
void cr_mipi_sleep_ms(uint32_t ms);
void cr_mipi_note(const char *msg);	/* error/diagnostic log line */

#endif /* CR_MIPI_CORE_H */
