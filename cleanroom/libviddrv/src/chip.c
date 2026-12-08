// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/chip.md
 *
 * Chip family, package, DDR and CPU clock decoding, CP0 Count based
 * microsecond differences.  Register reads follow the spec's access
 * counts (DDR override halfword and 0xb8801000 read twice; the 1512 PLL
 * setting re-read per candidate).
 */
#include "cr_io.h"
#include "vid_chip.h"

#define SYS_CHIP	0xB8800000u
#define SYS_CLKSEL	0xB8800070u
#define SYS_PLL1512	0xB8800380u
#define SYS_DDR_OVR	0xB880048Au
#define DDR_CFG		0xB8801000u

#define FAMILY_1512	0x10000u
#define FAMILY_1600	0x10001u

uint32_t hc_sys_get_chip_id(void)
{
	return (cr_rd32(SYS_CHIP) >> 16) == 0x1600 ? FAMILY_1600 : FAMILY_1512;
}

int32_t hc_sys_hd_is_enabled(void)
{
	return 1;
}

uint32_t cr_vid_package(void)
{
	return (cr_rd32(SYS_CHIP) >> 8) & 7;
}

/* byte 2 of the per-package table entries of the spec */
int cr_vid_adac_enabled(void)
{
	static const uint8_t adac[8] = { 0, 1, 0, 0, 1, 1, 1, 1 };

	if (hc_sys_get_chip_id() != FAMILY_1512)
		return 0;
	return adac[cr_vid_package()];
}

int hc_sys_ic_get_ddr_info(uint32_t *size_mb, uint32_t *type, uint32_t *mhz)
{
	static const uint32_t ddr_mhz[5] = { 800, 1066, 1333, 1600, 600 };
	uint32_t family = hc_sys_get_chip_id();
	uint32_t sel = (cr_rd32(SYS_CLKSEL) >> 4) & 7;
	uint32_t m = sel < 5 ? ddr_mhz[sel] : sel;	/* 5..7: defect kept */
	uint16_t ovr;

	if ((int16_t)cr_rd16(SYS_DDR_OVR) < 0) {
		ovr = cr_rd16(SYS_DDR_OVR) & 0x7FFF;
		if (family == FAMILY_1512)
			m = ovr * 12u;
		else if (family == FAMILY_1600)
			m = ovr * 24u;
		else
			cr_log("ddr: unknown chip\n");
	}
	*type = 2 + ((cr_rd32(DDR_CFG) >> 23) & 1);
	*size_mb = 16u << (cr_rd32(DDR_CFG) & 7);
	*mhz = m;
	return 0;
}

static uint32_t cpu_1512(uint32_t sel)
{
	static const struct { uint32_t pll, mhz; } t[] = {
		{ 0x80ef0900, 648 }, { 0x81030900, 702 }, { 0x81170900, 756 },
		{ 0x812b0900, 810 }, { 0x813f0900, 864 }, { 0x81530900, 918 },
	};
	unsigned int i;

	switch (sel) {
	case 0: return 594;
	case 1: return 396;
	case 2: return 297;
	case 7:
		for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
			if (cr_rd32(SYS_PLL1512) == t[i].pll)
				return t[i].mhz;
		return 0;
	default: return 198;
	}
}

static uint32_t cpu_1600(uint32_t sel)
{
	static const uint32_t t[7] = { 594, 396, 297, 450, 900, 1188, 198 };

	return sel < 7 ? t[sel] : cr_vid_dt_cpu_pll_mhz();
}

uint32_t hc_sys_get_cpu_clock(void)
{
	uint32_t family = hc_sys_get_chip_id();
	uint32_t sel = (cr_rd32(SYS_CLKSEL) >> 8) & 7;

	return family == FAMILY_1600 ? cpu_1600(sel) : cpu_1512(sel);
}

/* CP0 Count runs at half the CPU clock */
UINT32 get_us_diff(UINT32 start, UINT32 end)
{
	uint32_t d = start < end ? end - start : ~(start - end);

	return d / (hc_sys_get_cpu_clock() * 1000u / 2000u);
}
