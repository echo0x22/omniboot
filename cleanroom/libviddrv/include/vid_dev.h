/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libviddrv/devices.md and
 * boot-path.md section 5
 *
 * Device registry, display / TV-encoder operation tables and the exported
 * device-tree configuration g_sysdts.  Layouts are the spec's (offsets in
 * comments are checked by static assertions on the 32-bit target).
 */
#ifndef CR_VID_DEV_H
#define CR_VID_DEV_H

#include <stdint.h>
#include <stdbool.h>

struct hc_device {			/* common header, 0x18 bytes */
	struct hc_device *next;
	uint32_t type;			/* class 31:16 | instance 15:0 */
	char name[16];
};

struct dis_device {			/* 0x60 bytes */
	struct dis_device *next;	/* 0x00 */
	uint32_t type;			/* 0x04 */
	char name[32];			/* 0x08 */
	void *priv;			/* 0x28 */
	void *priv_pip;			/* 0x2c */
	uint32_t reserved;		/* 0x30 */
	int (*open)(struct dis_device *dev, void *init_info);	/* 0x34 */
	int (*close)(struct dis_device *dev);			/* 0x38 */
	int (*ioctl)(struct dis_device *dev, uint32_t cmd,
		     uintptr_t param);				/* 0x3c */
	int (*zoom)(struct dis_device *dev, void *src, void *dst,
		    uint32_t active_mode);			/* 0x40 */
	int (*aspect_mode)(struct dis_device *dev, uint32_t tv_mode,
			   uint32_t dis_mode, uint32_t active_mode); /* 0x44 */
	int (*tvsys)(struct dis_device *dev, uint32_t tvtype,
		     uint32_t progressive);			/* 0x48 */
	int (*win_onoff)(struct dis_device *dev, uint32_t on);	/* 0x4c */
	int (*win_mode)(struct dis_device *dev, uint8_t mode,
			void *mp_callback, void *pip_callback);	/* 0x50 */
	int (*config_source_window)(struct dis_device *dev,
				    void *para);		/* 0x54 */
	int (*zoom_ext)(struct dis_device *dev, void *src, void *dst,
			uint32_t layer, uint32_t active_mode);	/* 0x58 */
	int (*win_onoff_ext)(struct dis_device *dev, uint32_t on,
			     uint32_t layer);			/* 0x5c */
};

struct tve_device {			/* 0x54 bytes */
	struct tve_device *next;	/* 0x00 */
	uint32_t type;			/* 0x04 */
	char name[32];			/* 0x08 */
	void *priv;			/* 0x28 */
	int (*open)(struct tve_device *dev);			/* 0x2c */
	int (*close)(struct tve_device *dev);			/* 0x30 */
	int (*set_tvsys)(struct tve_device *dev, uint32_t tvtype,
			 uint32_t progressive);			/* 0x34 */
	int (*register_dac)(struct tve_device *dev, uint32_t dac_type,
			    void *info);			/* 0x38 */
	int (*unregister_dac)(struct tve_device *dev, uint32_t dac_type);
								/* 0x3c */
	int (*write_wss)(struct tve_device *dev, uint16_t data);	/* 0x40 */
	int (*write_cc)(struct tve_device *dev, uint8_t f, uint16_t d);
								/* 0x44 */
	int (*write_ttx)(struct tve_device *dev, uint8_t a, uint8_t b,
			 uint8_t c);				/* 0x48 */
	int (*reset_async_fifo)(struct tve_device *dev);	/* 0x4c */
	int (*set_bootlogo_flag)(struct tve_device *dev, bool f);	/* 0x50 */
};

/* exported registry (devices.md 1) */
void *dev_alloc(const char *name, uint32_t class, uint32_t size);
int dev_register(void *dev);
void dev_free(void *dev);
void *hc_dev_get_by_type(void *start, uint32_t class);
void *hc_dev_get_by_id(uint32_t class, uint16_t n);
/* internal: by-name lookup and list printer */
void *cr_dev_get_by_name(const char *name);
void cr_dev_list(void);

/* display dispatchers (devices.md 2): exported ones keep their names */
int hc_dis_ioctl(struct dis_device *dev, uint32_t cmd, uintptr_t param);
int hc_dis_win_onoff(struct dis_device *dev, uint32_t on);
int hc_dis_win_mode(struct dis_device *dev, uint8_t mode, void *mp_cb,
		    void *pip_cb);
int cr_dis_open(struct dis_device *dev, void *init_info);
int cr_dis_close(struct dis_device *dev);
int cr_dis_zoom(struct dis_device *dev, void *src, void *dst, uint32_t m);
int cr_dis_aspect_mode(struct dis_device *dev, uint32_t tv_mode,
		       uint32_t dis_mode, uint32_t m);
int cr_dis_tvsys(struct dis_device *dev, uint32_t tvtype, uint32_t prog);
int cr_dis_config_source_window(struct dis_device *dev, void *para);
int cr_dis_zoom_ext(struct dis_device *dev, void *src, void *dst,
		    uint32_t layer, uint32_t m);
int cr_dis_win_onoff_ext(struct dis_device *dev, uint32_t on,
			 uint32_t layer);

/* TV encoder dispatchers (devices.md 3) */
int cr_tve_open(struct tve_device *dev);
int cr_tve_close(struct tve_device *dev);
int cr_tve_set_tvsys(struct tve_device *dev, uint32_t tvtype, uint32_t p);
int cr_tve_register_dac(struct tve_device *dev, uint32_t type, void *info);
int cr_tve_unregister_dac(struct tve_device *dev, uint32_t type);
int cr_tve_write_wss(struct tve_device *dev, uint16_t data);
int cr_tve_reset_async_fifo(struct tve_device *dev);
int cr_tve_set_bootlogo_flag(struct tve_device *dev, bool f);

/* ---- g_sysdts (boot-path.md 5), 0x2b4 bytes ---- */
struct sysdts_ve {			/* 0x40 */
	uint32_t clock, ve_dig_pll_clk, dynamic_resolution_support,
		 video_in_support, mm_fb_size, mm_vbv_size, mm_mf_size,
		 mm_vin_fb_size, avc_extra_fb_num, avc_mb_nei_size,
		 avc_cmd_queue_size, avc_vbv_size, avc_mem_size,
		 avc_mem_full_use, ve_scale_disable,
		 ve_dynamic_contrast_disable;
};

struct sysdts_timing {			/* 0x4c */
	uint32_t b_enable, output_clock, h_total_len, v_total_len,
		 h_active_len, v_active_len, h_front_len, h_sync_len,
		 h_back_len, v_front_len, v_sync_len, v_back_len,
		 h_sync_level, v_sync_level, frame_rate, h_display_len,
		 v_display_len, active_polarity, dpll_clock_reg_value;
};

struct sysdts_rgb_cfg {			/* 0x70 */
	uint32_t b_rgb_enable, b_hdmi_enable, rgb_mode, prgb_mode,
		 srgb_order, srgb_ch_sel, lcd_width, b_disable_ejtag,
		 b_dlpc_enale;
	struct sysdts_timing timing_para;
};

struct sysdts_de {			/* 0xe0 */
	uint32_t dual_output;		/* 0x00 */
	uint32_t mm_vc_fb_size;		/* 0x04 */
	uint32_t de4k_clock;		/* 0x08 */
	uint32_t de_dig_pll_clk;	/* 0x0c */
	uint32_t de4k_output;		/* 0x10 */
	uint32_t tvtype;		/* 0x14 */
	uint32_t cvbs_output;		/* 0x18 */
	uint32_t vga_output;		/* 0x1c */
	uint32_t vga_output_only;	/* 0x20 */
	void *vga_hsync;		/* 0x24 */
	void *vga_vsync;		/* 0x28 */
	uint32_t vga_rgb_dac_r, vga_rgb_dac_g, vga_rgb_dac_b;	/* 0x2c */
	uint32_t bt1220_output;		/* 0x38 */
	struct sysdts_rgb_cfg rgb_cfg;	/* 0x3c */
	uint8_t sde_mode;		/* 0xac */
	uint8_t sde_gain_present_flag;	/* 0xad */
	uint8_t dither_mode;		/* 0xae */
	uint8_t dither_temporal;	/* 0xaf */
	int16_t sde_hor_gain_pct[11];	/* 0xb0 */
	int16_t sde_ver_gain_pct[11];	/* 0xc6 */
	uint32_t dual_de_enable;	/* 0xdc */
};

struct sysdts {
	struct sysdts_ve ve;		/* 0x000 */
	struct sysdts_de de;		/* 0x040 */
	struct sysdts_de de4k;		/* 0x120 */
	uint8_t hdmi[0xc];		/* 0x200 */
	uint8_t hdmi_rx[0x10];		/* 0x20c */
	uint8_t dvp_vin[0x5c];		/* 0x21c */
	uint8_t lvds[0x38];		/* 0x278 */
	uint8_t cvbs_in[0x4];		/* 0x2b0 */
};

extern struct sysdts g_sysdts;

/* init entries called by the SDK module table (avinit.c) */
int viddec_driver_init(void);
int viddec_driver_exit(void);
int llav_dis_init(void);
int pq_init(void);
int llav_hdmi_init(void);
int llav_vdec_init(void);

/* display classes used here */
#define VID_CLASS_DIS	0x01030000u
#define VID_CLASS_TVE	0x01040000u	/* not given by the spec (QUESTIONS #37) */

/* DIS device ioctl that registers the one-shot vblank callback (PQ) */
#define VID_DIS_IOCTL_VBLANK_CB	0x39u
struct vid_vblank_cb {
	void (*fn)(void *arg);
	void *arg;
};

#endif /* CR_VID_DEV_H */
