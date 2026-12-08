// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/devices.md
 *
 * Device registry (one singly-linked list of objects that start with the
 * common header) and the display / TV-encoder dispatchers.
 */
#include "vid_sdk.h"
#include "vid_dev.h"

#ifndef CR_HOST_TEST
_Static_assert(sizeof(struct hc_device) == 0x18, "hc_device");
_Static_assert(sizeof(struct dis_device) == 0x60, "dis_device");
_Static_assert(sizeof(struct tve_device) == 0x54, "tve_device");
_Static_assert(offsetof(struct dis_device, win_onoff_ext) == 0x5c, "dis");
_Static_assert(offsetof(struct tve_device, set_bootlogo_flag) == 0x50, "tve");
_Static_assert(sizeof(struct sysdts) == 0x2b4, "g_sysdts");
_Static_assert(offsetof(struct sysdts, de) + offsetof(struct sysdts_de,
	       dual_de_enable) == 0x40 + 0xdc, "sysdts_de");
_Static_assert(offsetof(struct sysdts_de, sde_mode) == 0xac, "sde_mode");
_Static_assert(offsetof(struct sysdts, cvbs_in) == 0x2b0, "cvbs_in");
#endif

static struct hc_device *dev_head;

static const char *dname(const void *d)
{
	return ((const struct hc_device *)d)->name;
}

void *cr_dev_get_by_name(const char *name)
{
	struct hc_device *d;

	for (d = dev_head; d; d = d->next)
		if (!strcmp(d->name, name))
			return d;
	return NULL;
}

void *dev_alloc(const char *name, uint32_t class, uint32_t size)
{
	struct hc_device *d = malloc(size), *p;
	uint16_t n = 0;

	if (!d) {
		printf("hld_dev_alloc: error - device %s not enough memory\n",
		       name);
		return NULL;
	}
	if (cr_dev_get_by_name(name)) {
		printf("hld_dev_alloc: error - device %s same name!\n", name);
		free(d);
		return NULL;
	}
	memset(d, 0, size);
	for (p = dev_head; p; p = p->next)
		if ((p->type & 0xffff0000u) == (class & 0xffff0000u))
			n++;
	d->type = (class & 0xffff0000u) | n;
	strcpy(d->name, name);		/* no length limit, as specified */
	return d;
}

int dev_register(void *dev)
{
	struct hc_device *d = dev, *p;

	d->next = NULL;
	if (!dev_head) {
		dev_head = d;
		return 0;
	}
	if (cr_dev_get_by_name(d->name)) {
		printf("hld_dev_add error: device %s same name!\n", d->name);
		return -6;
	}
	for (p = dev_head; p->next; p = p->next)
		;
	p->next = d;
	return 0;
}

void dev_free(void *dev)
{
	struct hc_device *d = dev, *p;

	if (!d)
		return;
	if (dev_head && !strcmp(dev_head->name, dname(d))) {
		dev_head = d->next;
	} else {
		for (p = dev_head; p && p->next; p = p->next)
			if (!strcmp(p->next->name, dname(d))) {
				p->next = d->next;
				break;
			}
	}
	free(d);
}

void *hc_dev_get_by_type(void *start, uint32_t class)
{
	struct hc_device *d = start ? start : dev_head;

	for (; d; d = d->next)
		if ((d->type & 0xffff0000u) == (class & 0xffff0000u))
			return d;
	return NULL;
}

void *hc_dev_get_by_id(uint32_t class, uint16_t n)
{
	struct hc_device *d;

	for (d = dev_head; d; d = d->next)
		if (d->type == ((class & 0xffff0000u) | n))
			return d;
	return NULL;
}

void cr_dev_list(void)
{
	struct hc_device *d;

	for (d = dev_head; d; d = d->next)
		printf("Name: %16s; Type: 0x%08lx; Address: 0x%p\n", d->name,
		       (unsigned long)d->type, (void *)d);
}

/* ---- display dispatchers (devices.md 2) ---- */

int cr_dis_open(struct dis_device *dev, void *init_info)
{
	return dev ? dev->open(dev, init_info) : -9;
}

int cr_dis_close(struct dis_device *dev)
{
	return dev ? dev->close(dev) : -9;
}

int hc_dis_ioctl(struct dis_device *dev, uint32_t cmd, uintptr_t param)
{
	return dev ? dev->ioctl(dev, cmd, param) : -9;
}

int cr_dis_zoom(struct dis_device *dev, void *src, void *dst, uint32_t m)
{
	if (!dev || !dev->zoom)
		return -9;
	return dev->zoom(dev, src, dst, m);
}

int cr_dis_aspect_mode(struct dis_device *dev, uint32_t tv_mode,
		       uint32_t dis_mode, uint32_t m)
{
	if (!dev || !dev->aspect_mode)
		return -9;
	return dev->aspect_mode(dev, tv_mode, dis_mode, m);
}

int cr_dis_tvsys(struct dis_device *dev, uint32_t tvtype, uint32_t prog)
{
	if (!dev || !dev->tvsys)
		return -9;
	return dev->tvsys(dev, tvtype, prog);
}

int hc_dis_win_onoff(struct dis_device *dev, uint32_t on)
{
	if (!dev || !dev->win_onoff)
		return -9;
	return dev->win_onoff(dev, on);
}

int hc_dis_win_mode(struct dis_device *dev, uint8_t mode, void *mp_cb,
		    void *pip_cb)
{
	if (!dev || !dev->win_mode)
		return -9;
	return dev->win_mode(dev, mode, mp_cb, pip_cb);
}

int cr_dis_config_source_window(struct dis_device *dev, void *para)
{
	if (!dev)
		return -9;
	if (!dev->config_source_window)
		return 1;
	return dev->config_source_window(dev, para);
}

int cr_dis_zoom_ext(struct dis_device *dev, void *src, void *dst,
		    uint32_t layer, uint32_t m)
{
	if (!dev || !dev->zoom_ext)
		return -9;
	return dev->zoom_ext(dev, src, dst, layer, m);
}

int cr_dis_win_onoff_ext(struct dis_device *dev, uint32_t on, uint32_t layer)
{
	if (!dev || !dev->win_onoff_ext)
		return -9;
	return dev->win_onoff_ext(dev, on, layer);
}

/* ---- TV encoder dispatchers (devices.md 3) ---- */

static int tve_dac_allowed(void)
{
	return g_sysdts.de.cvbs_output || g_sysdts.de.vga_output;
}

int cr_tve_open(struct tve_device *dev)
{
	return dev ? dev->open(dev) : -9;
}

int cr_tve_close(struct tve_device *dev)
{
	return dev ? dev->close(dev) : -9;
}

int cr_tve_set_tvsys(struct tve_device *dev, uint32_t tvtype, uint32_t p)
{
	if (!dev || !dev->set_tvsys || !tve_dac_allowed())
		return -9;
	return dev->set_tvsys(dev, tvtype, p);
}

int cr_tve_register_dac(struct tve_device *dev, uint32_t type, void *info)
{
	if (!dev || !dev->register_dac || !tve_dac_allowed())
		return -9;
	return dev->register_dac(dev, type, info);
}

int cr_tve_unregister_dac(struct tve_device *dev, uint32_t type)
{
	if (!dev || !dev->unregister_dac || !tve_dac_allowed())
		return -9;
	return dev->unregister_dac(dev, type);
}

int cr_tve_write_wss(struct tve_device *dev, uint16_t data)
{
	if (!dev || !dev->write_wss)
		return -9;
	return dev->write_wss(dev, data);
}

int cr_tve_reset_async_fifo(struct tve_device *dev)
{
	if (!dev || !dev->reset_async_fifo)
		return -9;
	return dev->reset_async_fifo(dev);
}

int cr_tve_set_bootlogo_flag(struct tve_device *dev, bool f)
{
	if (!dev || !dev->set_bootlogo_flag)
		return -9;
	return dev->set_bootlogo_flag(dev, f);
}
