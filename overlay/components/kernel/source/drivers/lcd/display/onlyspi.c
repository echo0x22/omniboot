/*
 * lcd-onlyspi: minimal LCD panel driver for the VF320 (HiChip D3100) projector
 * LVDS panel.
 *
 * The panel needs ONLY GPIO power / reset / standby + delays - there is NO SPI
 * command sequence. Recovered byte-for-byte from the factory bootloader's
 * onlyspi_display_init (factory VMA 0x8270e448). The 'hclinux' SDK tree shipped
 * the refactored 'univdev' driver instead (map name "lcd-univdev", spidev +
 * DTS lcd-init-sequence binding) and dropped "onlyspi", so on this board
 * lcddev's lcd_map_get("lcd-onlyspi") returned NULL ("disdev == NULL") and the
 * panel never powered up (backlight on, no image). This restores the matching
 * driver so the existing DTS node `lcd { lcd-map-name = "lcd-onlyspi" }` resolves.
 *
 * DTS node (unchanged from factory):
 *   lcd-onlyspi {
 *       spi-gpio-sck=<0x93>; spi-gpio-mosi=<0x92>; spi-gpio-cs=<0x90>;
 *       reset=<0x99>; spi-gpio-stbyb=<0x98>; default-off; status="okay";
 *   };
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <kernel/types.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/module.h>
#include <hcuapi/gpio.h>
#include <dt-bindings/gpio/gpio.h>
#include <hcuapi/pinpad.h>
#include <kernel/delay.h>

#include "../lcd_main.h"

struct onlyspi_priv {
	u32 sck;
	u32 mosi;
	u32 cs;
	u32 miso;
	u32 reset;
	u32 stbyb;
	int default_off;
};
static struct onlyspi_priv onlyspi;

static void onlyspi_pin_out(u32 pin)
{
	if (pin != PINPAD_INVALID)
		gpio_configure(pin, GPIO_DIR_OUTPUT);
}

static void onlyspi_pin_set(u32 pin, int val)
{
	if (pin != PINPAD_INVALID)
		lcd_gpio_set_output(pin, val);
}

static int onlyspi_display_init(void)
{
	printf("[VF320] lcd-onlyspi init: gpio power/reset (no spi seq)\n");

	/* 1. control pins -> output */
	onlyspi_pin_out(onlyspi.sck);
	onlyspi_pin_out(onlyspi.mosi);
	onlyspi_pin_out(onlyspi.cs);
	onlyspi_pin_out(onlyspi.stbyb);

	/* 2. park SPI lines high, STBYB high */
	onlyspi_pin_set(onlyspi.cs, 1);
	onlyspi_pin_set(onlyspi.mosi, 1);
	onlyspi_pin_set(onlyspi.sck, 1);
	onlyspi_pin_set(onlyspi.stbyb, 1);

	/* 3. reset pulse: H(500ms) -> L(500ms) -> H(500ms) */
	if (onlyspi.reset != PINPAD_INVALID) {
		onlyspi_pin_out(onlyspi.reset);
		onlyspi_pin_set(onlyspi.reset, 1);
		usleep(500000);
		onlyspi_pin_set(onlyspi.reset, 0);
		usleep(500000);
		onlyspi_pin_set(onlyspi.reset, 1);
		usleep(500000);
	}

	usleep(10000); /* 10 ms settle */

	/* 4. STBYB final = HIGH (take the panel OUT of standby) -- THE FIX.
	 *    The factory DTB marks the panel `default-off`, so the faithful port
	 *    ended STBYB = !default_off = LOW. The factory boot then RAISES STBYB
	 *    later via its LVDS power-on step ("comes up after the logo"); the
	 *    hclinux apps-bootloader has NO such step, so STBYB stayed LOW = panel
	 *    parked in standby -> dark (backlight on, LVDS/DE streaming fine, just no
	 *    panel output). Hardware-proven on 2026-06-26: toggling pad 0x98
	 *    (sys_lvds_gpio 0xb8800174 bit24) LOW killed the image on the factory
	 *    boot, HIGH restored it. So drive it HIGH unconditionally here. */
	onlyspi_pin_set(onlyspi.stbyb, 1);

	return 0;
}

static struct lcd_map_list onlyspi_map = {
	.map = {
		.lcd_init = onlyspi_display_init,
		.name = "lcd-onlyspi",
	}
};

static int onlyspi_probe(const char *node)
{
	int np = fdt_node_probe_by_path(node);

	if (np < 0)
		return 0;

	memset(&onlyspi, 0, sizeof(onlyspi));
	onlyspi.sck = PINPAD_INVALID;
	onlyspi.mosi = PINPAD_INVALID;
	onlyspi.cs = PINPAD_INVALID;
	onlyspi.miso = PINPAD_INVALID;
	onlyspi.reset = PINPAD_INVALID;
	onlyspi.stbyb = PINPAD_INVALID;

	fdt_get_property_u_32_index(np, "spi-gpio-sck", 0, &onlyspi.sck);
	fdt_get_property_u_32_index(np, "spi-gpio-mosi", 0, &onlyspi.mosi);
	fdt_get_property_u_32_index(np, "spi-gpio-cs", 0, &onlyspi.cs);
	fdt_get_property_u_32_index(np, "spi-gpio-miso", 0, &onlyspi.miso);
	fdt_get_property_u_32_index(np, "reset", 0, &onlyspi.reset);
	fdt_get_property_u_32_index(np, "spi-gpio-stbyb", 0, &onlyspi.stbyb);
	onlyspi.default_off = fdt_property_read_bool(np, "default-off");

	if (onlyspi.default_off == 0)
		onlyspi_display_init();

	onlyspi_map.map.default_off_val = onlyspi.default_off;
	lcd_map_register(&onlyspi_map);

	return 0;
}

static int onlyspi_init(void)
{
	onlyspi_probe("/hcrtos/lcd-onlyspi");
	return 0;
}

module_driver(onlyspi, onlyspi_init, NULL, 2)
