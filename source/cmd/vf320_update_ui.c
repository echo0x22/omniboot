/* VF320 update screen (2026-11-17): drawing core, shared by the loader (upgrade_progress.c)
 * and the host renderer (tools/render_update_ui.c). Integer only (the 74Kc has no FPU).
 *
 * Logical canvas 1280x720, y down. The panel shows the OSD framebuffer flipped: the DT says
 * rotate=180 + h_flip=1, which the vendor LVGL port (liblvgl hc-porting/fbdev.c:1710) turns
 * into "toggle both flips", i.e. a pure vertical flip. vf_ui.fx/fy carry that per pixel, so
 * what is drawn here is what the viewer reads.
 *
 * Look: the boot splash's warm glow on plane black, the VF320 wordmark in Ink, the status
 * line in Lux, a 4 px capsule bar (Amber -> Lux) with a soft glowing head and a slow sheen,
 * tabular percent digits in Dim. Colours: docs/linux/ui/LUXMENU_DESIGN.md section 6. */
#include "vf320_update_art.h"

#define VF_W		1280
#define VF_H		720
#define VF_RGB(r, g, b)	(((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
#define VF_INK		VF_RGB(0xff, 0xf0, 0xda)
#define VF_LUX		VF_RGB(0xff, 0xd6, 0x96)
#define VF_AMBER	VF_RGB(0xf5, 0xa6, 0x3c)
#define VF_DIM		VF_RGB(0xbe, 0xac, 0x94)
#define VF_LINE		VF_RGB(0x46, 0x3d, 0x33)
#define VF_CORAL	VF_RGB(0xff, 0x7a, 0x5c)
#define VF_WALL_R	5
#define VF_WALL_G	4
#define VF_WALL_B	3
#define VF_GLOW_R	0x4a	/* added at the glow centre; the splash glow, dimmed for reading */
#define VF_GLOW_G	0x2a
#define VF_GLOW_B	0x0b
#define VF_GLOW_CX	640
#define VF_GLOW_CY	250
#define VF_GLOW_RX	720
#define VF_GLOW_RY	470

#define VF_MARK_Y	196	/* top of the "VF320" line box */
#define VF_STATUS_Y	338
#define VF_BAR_X	360
#define VF_BAR_W	560
#define VF_BAR_Y	402
#define VF_BAR_H	4
#define VF_PCT_Y	420
#define VF_HEAD_R	18	/* head glow radius */
#define VF_SHEEN_W	72
#define VF_SHEEN_MS	1600

static struct {
	uint32_t *fb;
	int stride;		/* pixels per row */
	int fx, fy;		/* mirror x / y when writing */
	uint32_t gx[VF_W];	/* glow falloff terms, Q16 */
	uint32_t gy[VF_H];
	int pct_shown;
	int status_w;		/* width of the status line currently drawn */
} vf_ui;

static const uint8_t vf_bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

static void vf_ui_setup(uint32_t *fb, int stride, int fx, int fy)
{
	int i;

	vf_ui.fb = fb;
	vf_ui.stride = stride;
	vf_ui.fx = fx;
	vf_ui.fy = fy;
	vf_ui.pct_shown = -1;
	vf_ui.status_w = 0;
	for (i = 0; i < VF_W; i++) {
		int d = i - VF_GLOW_CX;
		vf_ui.gx[i] = (uint32_t)(((int64_t)d * d << 16) / ((int64_t)VF_GLOW_RX * VF_GLOW_RX));
	}
	for (i = 0; i < VF_H; i++) {
		int d = i - VF_GLOW_CY;
		vf_ui.gy[i] = (uint32_t)(((int64_t)d * d << 16) / ((int64_t)VF_GLOW_RY * VF_GLOW_RY));
	}
}

/* Background at (x, y) in 8.8 per channel (before dithering). */
static void vf_bg88(int x, int y, int *r, int *g, int *b)
{
	uint32_t t = vf_ui.gx[x] + vf_ui.gy[y];
	int w = 0;

	if (t < 65536) {
		uint32_t u = 65536 - t;
		w = (int)((u * (u >> 8)) >> 16);	/* (1-t)^2, Q8 */
	}
	*r = (VF_WALL_R << 8) + VF_GLOW_R * w;
	*g = (VF_WALL_G << 8) + VF_GLOW_G * w;
	*b = (VF_WALL_B << 8) + VF_GLOW_B * w;
}

static inline void vf_put(int x, int y, uint32_t rgb)
{
	if (x < 0 || x >= VF_W || y < 0 || y >= VF_H)
		return;
	if (vf_ui.fx)
		x = VF_W - 1 - x;
	if (vf_ui.fy)
		y = VF_H - 1 - y;
	vf_ui.fb[(size_t)y * vf_ui.stride + x] = 0xff000000u | rgb;
}

static inline int vf_clamp8(int v)
{
	return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* Pixel = background blended towards col by a (0..256), with ordered dither for the glow. */
static void vf_pix(int x, int y, uint32_t col, int a)
{
	int r, g, b, d;

	if (x < 0 || x >= VF_W || y < 0 || y >= VF_H)
		return;
	vf_bg88(x, y, &r, &g, &b);
	d = vf_bayer[(y & 3) * 4 + (x & 3)] * 16;
	r = (r + d) >> 8;
	g = (g + d) >> 8;
	b = (b + d) >> 8;
	if (a > 0) {
		r += ((int)((col >> 16) & 255) - r) * a >> 8;
		g += ((int)((col >> 8) & 255) - g) * a >> 8;
		b += ((int)(col & 255) - b) * a >> 8;
	}
	vf_put(x, y, VF_RGB(vf_clamp8(r), vf_clamp8(g), vf_clamp8(b)));
}

static void vf_bg_rect(int x0, int y0, int w, int h)
{
	int x, y;

	for (y = y0; y < y0 + h; y++)
		for (x = x0; x < x0 + w; x++)
			vf_pix(x, y, 0, 0);
}

/* Blend an RLE alpha mask with its top-left at (x0, y0); background pixels are left alone. */
static void vf_art(const struct vf320_art *art, int x0, int y0, uint32_t col)
{
	uint32_t i;
	int x = 0, y = 0;

	for (i = 0; i < art->n && y < art->h; i++) {
		uint8_t b = art->rle[i];
		int run, a;

		if (b < 0x80) {
			run = b + 1;
			a = 0;
		} else {
			run = ((b >> 4) & 7) + 1;
			a = (b & 15) * 17;
		}
		while (run-- > 0 && y < art->h) {
			if (a)
				vf_pix(x0 + x, y0 + y, col, a + (a >> 7));
			if (++x == art->w) {
				x = 0;
				y++;
			}
		}
	}
}

static void vf_art_centered(const struct vf320_art *art, int y0, uint32_t col)
{
	vf_art(art, (VF_W - art->w) / 2, y0, col);
}

static const struct vf320_art *vf_glyph(char c)
{
	unsigned i;

	for (i = 0; i < sizeof(vf320_glyph_art) / sizeof(vf320_glyph_art[0]); i++)
		if (vf320_glyph_art[i].c == c)
			return &vf320_glyph_art[i].a;
	return 0;
}

/* Centred text from the glyph cells ("37%", "-5"); clears its strip first. */
static void vf_cells(const char *s, int y0, uint32_t col)
{
	int w = 0, x;
	const char *p;

	for (p = s; *p; p++) {
		const struct vf320_art *g = vf_glyph(*p);
		if (g)
			w += g->w;
	}
	vf_bg_rect(VF_W / 2 - 4 * VF320_GLYPH_CELL_W, y0, 8 * VF320_GLYPH_CELL_W, VF320_GLYPH_H);
	x = (VF_W - w) / 2;
	for (p = s; *p; p++) {
		const struct vf320_art *g = vf_glyph(*p);
		if (g) {
			vf_art(g, x, y0, col);
			x += g->w;
		}
	}
}

static void vf_percent(int pct)
{
	char s[8];
	int i = 0;

	if (pct == vf_ui.pct_shown)
		return;
	vf_ui.pct_shown = pct;
	if (pct >= 100)
		s[i++] = '1', s[i++] = '0', s[i++] = '0';
	else {
		if (pct >= 10)
			s[i++] = (char)('0' + pct / 10);
		s[i++] = (char)('0' + pct % 10);
	}
	s[i++] = '%';
	s[i] = 0;
	vf_cells(s, VF_PCT_Y, VF_DIM);
}

static void vf_status(const struct vf320_art *art, uint32_t col)
{
	int w = vf_ui.status_w > art->w ? vf_ui.status_w : art->w;

	vf_bg_rect((VF_W - w) / 2 - 2, VF_STATUS_Y, w + 4, art->h);
	vf_art_centered(art, VF_STATUS_Y, col);
	vf_ui.status_w = art->w;
}

/* The bar region: track, fill (Amber->Lux), sheen over the fill, glowing head.
 * permille 0..1000; t_ms drives the sheen. */
static void vf_bar(int permille, int t_ms, int sheen)
{
	int fw = VF_BAR_W * (permille < 0 ? 0 : permille > 1000 ? 1000 : permille) / 1000;
	int hx = VF_BAR_X + fw, hy2 = 2 * VF_BAR_Y + VF_BAR_H;	/* head centre, y in halves */
	int sx = VF_BAR_X - VF_SHEEN_W + (fw + 2 * VF_SHEEN_W) * (t_ms % VF_SHEEN_MS) / VF_SHEEN_MS;
	int x, y;

	for (y = VF_BAR_Y - VF_HEAD_R; y < VF_BAR_Y + VF_BAR_H + VF_HEAD_R; y++) {
		for (x = VF_BAR_X - VF_HEAD_R - 2; x < VF_BAR_X + VF_BAR_W + VF_HEAD_R + 2; x++) {
			int r, g, b, d, a = 0, in_bar, cap = 256;
			uint32_t col = 0;

			vf_bg88(x, y, &r, &g, &b);
			d = vf_bayer[(y & 3) * 4 + (x & 3)] * 16;
			r = (r + d) >> 8;
			g = (g + d) >> 8;
			b = (b + d) >> 8;
			in_bar = y >= VF_BAR_Y && y < VF_BAR_Y + VF_BAR_H &&
				 x >= VF_BAR_X && x < VF_BAR_X + VF_BAR_W;
			if (in_bar) {
				/* capsule ends: soften the outer columns, more on the outer rows */
				int edge_x = x == VF_BAR_X || x == VF_BAR_X + VF_BAR_W - 1;
				int edge_y = y == VF_BAR_Y || y == VF_BAR_Y + VF_BAR_H - 1;
				if (edge_x)
					cap = edge_y ? 64 : 160;
				if (x < VF_BAR_X + fw) {
					int k = (x - VF_BAR_X) * 256 / VF_BAR_W;	/* Amber -> Lux */
					int cr = 0xf5 + (0xff - 0xf5) * k / 256;
					int cg = 0xa6 + (0xd6 - 0xa6) * k / 256;
					int cb = 0x3c + (0x96 - 0x3c) * k / 256;
					if (sheen) {
						int dx = x - sx;
						if (dx < 0)
							dx = -dx;
						if (dx < VF_SHEEN_W) {
							int s = (VF_SHEEN_W - dx) * 256 / VF_SHEEN_W;
							s = s * s >> 9;		/* up to +50 % towards white */
							cr += (255 - cr) * s >> 8;
							cg += (255 - cg) * s >> 8;
							cb += (255 - cb) * s >> 8;
						}
					}
					col = VF_RGB(cr, cg, cb);
				} else {
					col = VF_LINE;
				}
				a = cap;
			}
			if (a) {
				r += ((int)((col >> 16) & 255) - r) * a >> 8;
				g += ((int)((col >> 8) & 255) - g) * a >> 8;
				b += ((int)(col & 255) - b) * a >> 8;
			}
			if (fw > 0) {
				/* head glow: (1 - d^2/R^2)^2 * 0.6, Lux, added on top */
				int dx = x - hx, dy2 = 2 * y + 1 - hy2;
				int d2 = dx * dx * 4 + dy2 * dy2;	/* in quarter pixels^2 */
				int r2 = 4 * VF_HEAD_R * VF_HEAD_R;
				if (d2 < r2) {
					int u = (r2 - d2) * 256 / r2;
					int ga = (u * u >> 8) * 154 >> 8;
					r += (0xff - r) * ga >> 8;
					g += (0xd6 - g < 0 ? 0 : 0xd6 - g) * ga >> 8;
					b += (0x96 - b < 0 ? 0 : 0x96 - b) * ga >> 8;
				}
			}
			vf_put(x, y, VF_RGB(vf_clamp8(r), vf_clamp8(g), vf_clamp8(b)));
		}
	}
}

/* Whole screen: background, wordmark, "Updating · do not power off", empty bar, 0 %. */
static void vf_ui_draw_static(void)
{
	vf_bg_rect(0, 0, VF_W, VF_H);
	vf_art_centered(&ART_WORDMARK, VF_MARK_Y, VF_INK);
	vf_status(&ART_UPDATING, VF_LUX);
	vf_bar(0, 0, 0);
	vf_percent(0);
}

/* One animation step; permille is the eased progress. */
static void vf_ui_draw_progress(int permille, int t_ms)
{
	vf_bar(permille, t_ms, 1);
	vf_percent((permille + 5) / 10);
}

/* Final state: 0 = success, version_err = "already installed", anything else = failed. */
static void vf_ui_draw_result(int ret, int version_err)
{
	if (!ret) {
		vf_bar(1000, 0, 0);
		vf_percent(100);
		vf_status(&ART_DONE, VF_LUX);
	} else if (ret == version_err) {
		vf_bar(0, 0, 0);
		vf_cells("", VF_PCT_Y, VF_DIM);
		vf_status(&ART_SAME, VF_DIM);
	} else {
		char s[8];
		int i = 0, v = ret < 0 ? -ret : ret;

		s[i++] = '-';
		if (v >= 100)
			s[i++] = (char)('0' + v / 100 % 10);
		if (v >= 10)
			s[i++] = (char)('0' + v / 10 % 10);
		s[i++] = (char)('0' + v % 10);
		s[i] = 0;
		vf_ui.pct_shown = -1;
		vf_cells(s, VF_PCT_Y, VF_CORAL);
		vf_status(&ART_FAILED, VF_CORAL);
	}
}

/* Hand the plane back: fully transparent, so the boot animation underneath shows again. */
static void vf_ui_clear_transparent(void)
{
	int y;

	for (y = 0; y < VF_H; y++) {
		uint32_t *row = vf_ui.fb + (size_t)y * vf_ui.stride;
		int x;
		for (x = 0; x < VF_W; x++)
			row[x] = 0;
	}
}
