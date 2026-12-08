// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for the libviddrv VF320 boot path: every
 * normative vector of specs/libviddrv/boot-path.md section 7 except the
 * licensing module (not reproduced), compared access for access: each
 * register read and write (physical address, width; values of writes and,
 * because the register model is the spec's "reads 0 until written", of
 * reads too) and each SDK service call at its position.  Allocation
 * addresses are mapped to this run's allocations; `malloc` rows (the
 * original's internal objects) are not compared.  Plus devices.md
 * behaviour and the fail-loudly paths.
 *
 * The vector files are read at run time from the spec directory (VEC_DIR).
 */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "harness/test.h"
#include "harness/regfile.h"
#include "vid_sdk.h"
#include "vid_seq.h"
#include "vid_dev.h"
#include "vid_stream.h"

#undef printf			/* the library's printf is logged (vid_sdk.h) */

TEST_GLOBALS;

#ifndef VEC_DIR
#error VEC_DIR must point to specs/libviddrv/vectors
#endif

/* ---------------- call log (positions relative to register accesses) */

struct call {
	size_t pos;		/* rf_log_count() when called */
	char svc[32];
	char args[96];
};
static struct call calls[4096];
static size_t ncalls;

static void logcall(const char *svc, const char *fmt, ...)
{
	va_list ap;

	if (ncalls >= 4096)
		return;
	calls[ncalls].pos = rf_log_count();
	snprintf(calls[ncalls].svc, sizeof(calls[0].svc), "%s", svc);
	va_start(ap, fmt);
	vsnprintf(calls[ncalls].args, sizeof(calls[0].args), fmt, ap);
	va_end(ap);
	ncalls++;
}

static char console[8192];		/* what the library printed, newest last */

int cr_test_printf(const char *fmt, ...)
{
	va_list ap;
	size_t l = strlen(console);
	int n;

	logcall("printf", "%s", fmt);
	if (l > sizeof(console) / 2) {
		memmove(console, console + l / 2, l - l / 2 + 1);
		l -= l / 2;
	}
	va_start(ap, fmt);
	vsnprintf(console + l, sizeof(console) - l, fmt, ap);
	va_end(ap);
	va_start(ap, fmt);
	n = vprintf(fmt, ap);
	va_end(ap);
	return n;
}

/* ---------------- SDK mocks */

extern int vid_test_audio_fd, vid_test_fail_mutex;
void vid_test_event(char event);

void hc_clk_enable(int clock)
{
	if (clock == 42)
		vid_test_event('g');
	logcall("hc_clk_enable", "%d", clock);
}

static void *allocs[16];
static size_t nallocs;

void *mmz_memalign(int id, size_t alignment, size_t size)
{
	void *p = aligned_alloc(alignment, (size + alignment - 1) &
				~(alignment - 1));

	logcall("mmz_memalign", "%d %zu %#zx", id, alignment, size);
	allocs[nallocs++ & 15] = p;
	return p;
}

void *memalign(size_t align, size_t size)
{
	void *p = aligned_alloc(align, (size + align - 1) & ~(align - 1));

	logcall("memalign", "%zu %zu", align, size);
	allocs[nallocs++ & 15] = p;
	return p;
}

void vPortCacheFlush(void *addr, uint32_t len)
{
	logcall("vPortCacheFlush", "%u", (unsigned int)len);
}

static void (*isrs[32])(cr_irqarg_t);
static cr_irqarg_t isr_args[32];
int xPortInterruptInstallISR(uint32_t irq, void (*isr)(cr_irqarg_t),
			     cr_irqarg_t arg)
{
	logcall("xPortInterruptInstallISR", "%u", (unsigned int)irq);
	isrs[irq & 31] = isr;
	isr_args[irq & 31] = arg;
	return 0;
}

static struct { char path[32]; const struct file_operations *f; } drv[64];
static int ndrv;
int register_driver(const char *path, const struct file_operations *fops,
		    int mode, void *priv)
{
	logcall("register_driver", "\"%s\"", path);
	CHECK_EQ(mode, 0666);
	snprintf(drv[ndrv].path, sizeof(drv[0].path), "%s", path);
	drv[ndrv++].f = fops;
	return 0;
}

int unregister_driver(const char *path)
{
	logcall("unregister_driver", "\"%s\"", path);
	return 0;
}

static const struct file_operations *fops_of(const char *path)
{
	int i;

	for (i = ndrv - 1; i >= 0; i--)
		if (!strcmp(drv[i].path, path))
			return drv[i].f;
	return NULL;
}

static int mipi_fd = -1;
int open(const char *path, int flags, ...)
{
	logcall("open", "\"%s\" %d", path, flags);
	if (!strcmp(path, "/dev/sndC0i2so")) {
		CHECK_EQ(flags, 1);
		vid_test_event('a');
		return vid_test_audio_fd;
	}
	return mipi_fd;
}

int close(int fd)
{
	if (fd == vid_test_audio_fd)
		vid_test_event('c');
	logcall("close", "%d", fd);
	return 0;
}

int usleep(unsigned int us)
{
	logcall("usleep", "%u", us);
	return 0;
}

void msleep(unsigned int ms)
{
	logcall("msleep", "%u", ms);
}

void udelay(unsigned int us)
{
	logcall("udelay", "%u", us);
}

static int sysdata_tvtype = -1;		/* -1: no tvtype in the system data */
int sys_get_sysdata_tvtype(tvtype_e *t)
{
	if (sysdata_tvtype < 0)
		return -1;
	*t = sysdata_tvtype;
	return 0;
}

static const char *dt_off[4];
static int ndt_off;
int fdt_node_probe_by_path(const char *path)
{
	static const char *const nodes[] = { "/hcrtos/de-engine",
		"/hcrtos/video-engine", "/hcrtos/viddec", "/hcrtos/hdmi" };
	int i, k;

	for (k = 0; k < ndt_off; k++)
		if (!strcmp(dt_off[k], path))
			return -1;
	for (i = 0; i < 4; i++)
		if (!strcmp(nodes[i], path))
			return 10 + i;
	return -1;
}

static uint32_t dt_tvtype = 15;
int fdt_get_property_u_32_index(int np, const char *name, int index, u32 *out)
{
	static const struct { int np; const char *n; uint32_t v; } p[] = {
		{ 10, "de4k-clock", 6 }, { 10, "de-dig-pll-clk", 400 },
		{ 10, "dual-output", 1 }, { 10, "mm-vc-fb-size", 1695744 },
		{ 10, "de4k-output", 0 }, { 10, "cvbs-output", 0 },
		{ 10, "vga-output", 0 }, { 10, "sde-en", 0 },
		{ 11, "clock", 5 }, { 11, "ve-dig-pll-clk", 500 },
		{ 11, "mm-fb-size", 0x1000000 }, { 11, "avc-vbv-size", 0x80000 },
		{ 11, "avc-extra-fb-num", 3 }, { 11, "avc-mb-nei-size", 0xf000 },
		{ 11, "avc-cmd-queue-size", 0x10000 }, { 11, "avc-mem-size", 0x31fc000 },
		{ 12, "kshm_size", 0x400000 } };
	unsigned int i;

	if (np == 10 && !strcmp(name, "tvtype")) {
		*out = dt_tvtype;
		return 0;
	}
	for (i = 0; i < sizeof(p) / sizeof(p[0]); i++)
		if (p[i].np == np && !strcmp(p[i].n, name)) {
			*out = p[i].v;
			return 0;
		}
	return -1;
}

int fdt_get_property_string_index(int np, const char *name, int index,
				  const char **out)
{
	return -1;
}

int xSemaphoreTake(void *m, unsigned int timeout)
{
	int *locked = m;
	CHECK(locked && !*locked);
	*locked = 1;
	return 1;
}

void xSemaphoreGive(void *m)
{
	int *locked = m;
	CHECK(locked && *locked);
	*locked = 0;
}

void *xSemaphoreCreateMutex(void)
{
	if (vid_test_fail_mutex) {
		vid_test_fail_mutex = 0;
		return NULL;
	}
	return calloc(1, sizeof(int));
}

void vSemaphoreDelete(void *m)
{
	CHECK(!*(int *)m);
	free(m);
}

/* library hooks for tests */
void cr_vid_de_isr(void);
void *cr_vid_vc_fb(void);
void *cr_vid_slot(int k);
void cr_vid_reset_state(void);
int cr_vid_pq_started(void);

/* ---------------- vector loading and comparison */

struct row {
	char op[8];
	char a[64];		/* address or service */
	char b[96];		/* width or arguments */
	uint32_t val;
};

static struct row *load(const char *name, size_t *n)
{
	char path[512], line[512];
	FILE *f;
	struct row *r = calloc(32768, sizeof(*r));
	size_t k = 0;

	snprintf(path, sizeof(path), "%s/%s.tsv", VEC_DIR, name);
	f = fopen(path, "r");
	if (!f) {
		printf("  cannot open %s\n", path);
		exit(2);
	}
	while (fgets(line, sizeof(line), f)) {
		char *c[7] = { 0 }, *s = line;
		int i;

		if (line[0] == '#' || !strncmp(line, "step", 4))
			continue;
		line[strcspn(line, "\n")] = 0;
		for (i = 0; i < 7; i++) {
			c[i] = s;
			s = strchr(s, '\t');
			if (!s)
				break;
			*s++ = 0;
		}
		if (!c[1])
			continue;
		snprintf(r[k].op, sizeof(r[k].op), "%s", c[1]);
		snprintf(r[k].a, sizeof(r[k].a), "%s", c[2] ? c[2] : "");
		snprintf(r[k].b, sizeof(r[k].b), "%s", c[3] ? c[3] : "");
		r[k].val = c[4] && *c[4] ? (uint32_t)strtoul(c[4], NULL, 16) : 0;
		k++;
	}
	fclose(f);
	*n = k;
	return r;
}

/* the vector's printf argument is the format with \n escaped */
static void unescape(char *d, const char *s, size_t n)
{
	size_t k = 0;

	if (*s == '"')
		s++;
	while (*s && k + 1 < n) {
		if (s[0] == '\\' && s[1] == 'n') {
			d[k++] = '\n';
			s += 2;
		} else if (s[0] == '"' && !s[1]) {
			break;
		} else {
			d[k++] = *s++;
		}
	}
	d[k] = 0;
}

/* pointer values of the original run that map to this run's buffers */
static int ptr_ok(uint32_t addr, uint32_t want, uint32_t got)
{
	uint32_t fb = (uint32_t)(uintptr_t)cr_vid_vc_fb() & 0x1fffffffu;

	if (addr == 0x18809020 || addr == 0x18809024)
		return got == fb;
	if (addr == 0x18809010)
		return got == ((uint32_t)(uintptr_t)cr_vid_slot(2) & 0x1fffffffu);
	if (addr == 0x188081e4)
		return got == ((uint32_t)(uintptr_t)cr_vid_slot(4) & 0x1fffffffu) ||
		       got == ((uint32_t)(uintptr_t)cr_vid_slot(5) & 0x1fffffffu);
	return 0;
}

/*
 * Compare the accesses and calls logged since the marks (acc0, call0)
 * with the vector rows.  Returns the number of rows matched.
 */
static int compare(const char *name, const struct row *r, size_t n,
		   size_t acc0, size_t call0)
{
	size_t i, a = acc0, c = call0;
	char want[96];
	int bad = 0;

	for (i = 0; i < n && !bad; i++) {
		if (!strcmp(r[i].op, "CALL")) {
			if (!strcmp(r[i].a, "malloc"))
				continue;	/* internal objects */
			/* skip calls of this run that the vector lacks only
			 * if they are mallocs (none are logged) */
			if (c >= ncalls || calls[c].pos != a ||
			    strcmp(calls[c].svc, r[i].a)) {
				printf("  %s row %zu: CALL %s(%s) expected at "
				       "access %zu, got %s at %zu\n", name, i,
				       r[i].a, r[i].b, a - acc0,
				       c < ncalls ? calls[c].svc : "(none)",
				       c < ncalls ? calls[c].pos - acc0 : 0);
				bad = 1;
				break;
			}
			if (!strcmp(r[i].a, "printf")) {
				unescape(want, r[i].b, sizeof(want));
				if (strcmp(want, calls[c].args))
					bad = 1;
			} else if (!strcmp(r[i].a, "vPortCacheFlush")) {
				const char *sp = strchr(r[i].b, ' ');

				if (!sp || strcmp(sp + 1, calls[c].args))
					bad = 1;
			} else if (!strcmp(r[i].a, "xPortInterruptInstallISR")) {
				if (strtoul(r[i].b, NULL, 0) !=
				    strtoul(calls[c].args, NULL, 0))
					bad = 1;
			} else if (!strcmp(r[i].a, "mmz_memalign")) {
				unsigned long z, al, sz, z2, al2, sz2;

				sscanf(r[i].b, "%lu %lu %li", &z, &al, (long *)&sz);
				sscanf(calls[c].args, "%lu %lu %li", &z2, &al2,
				       (long *)&sz2);
				if (z != z2 || al != al2 || sz != sz2)
					bad = 1;
			} else if (strcmp(r[i].b, calls[c].args)) {
				bad = 1;
			}
			if (bad)
				printf("  %s row %zu: CALL %s args \"%s\", got "
				       "\"%s\"\n", name, i, r[i].a, r[i].b,
				       calls[c].args);
			c++;
			continue;
		}
		{
			const struct rf_access *x = rf_log(a);
			uint32_t addr = (uint32_t)strtoul(r[i].a, NULL, 16);
			unsigned int w = (unsigned int)strtoul(r[i].b, NULL, 0);
			int isw = !strcmp(r[i].op, "W");

			if (!x) {
				printf("  %s row %zu: %s %s missing (only %zu "
				       "accesses)\n", name, i, r[i].op, r[i].a,
				       a - acc0);
				bad = 1;
				break;
			}
			if (x->write != isw ||
			    ((uint32_t)x->addr & 0x1fffffffu) != addr ||
			    x->width != w ||
			    (x->val != r[i].val &&
			     !(isw && ptr_ok(addr, r[i].val, x->val)))) {
				printf("  %s row %zu: want %s %#x/%u=%#x, got %s "
				       "%#lx/%u=%#x\n", name, i, r[i].op, addr,
				       w, r[i].val, x->write ? "W" : "R",
				       (unsigned long)x->addr & 0x1fffffff,
				       x->width, (unsigned int)x->val);
				bad = 1;
				break;
			}
			a++;
		}
	}
	if (!bad && a != rf_log_count()) {
		printf("  %s: %zu extra accesses\n", name, rf_log_count() - a);
		bad = 1;
	}
	if (!bad && c != ncalls) {
		size_t k;

		for (k = c; k < ncalls; k++)
			if (strcmp(calls[k].svc, "printf"))
				break;
		if (k < ncalls) {
			printf("  %s: extra call %s(%s)\n", name, calls[k].svc,
			       calls[k].args);
			bad = 1;
		}
	}
	cr_test_checks++;
	if (bad)
		cr_test_failures++;
	return !bad;
}

static void run_vec(const char *name, void (*fn)(void))
{
	size_t n, acc0, call0;
	struct row *r = load(name, &n);

	acc0 = rf_log_count();
	call0 = ncalls;
	fn();
	if (compare(name, r, n, acc0, call0))
		printf("  ok %s (%zu rows)\n", name, n);
	free(r);
}

/* ---------------- scenario helpers */

static void mark(void)
{
	rf_log_clear();
	ncalls = 0;
}

static int dis_ioctl(unsigned int cmd, void *arg)
{
	const struct file_operations *f = fops_of("/dev/dis");
	int r;

	f->open(NULL);
	r = f->ioctl(NULL, (int)cmd, (unsigned long)arg);
	f->close(NULL);
	return r;
}

/* SYS +0x00 of the VF320 (live dump); the spec's vectors are recorded with
 * it since 2026-11-28 (boot-path.md 3) */
#define VF320_CHIP_WORD	0x1600ab01u
static uint32_t chip_word = VF320_CHIP_WORD;

static void vf320_rf_reset(void)
{
	rf_reset();
	rf_poke32(0xb8800000u, chip_word);
}

static void frame(uint32_t status)
{
	rf_poke32(0xb8808004u, status);
	cr_vid_de_isr();
}

void cr_vid_reset_all(void);

static void boot(void)
{
	CHECK_EQ(viddec_driver_exit(), 0);
	cr_vid_reset_all();
	ndrv = 0;
	vf320_rf_reset();
	mark();
	CHECK_EQ(viddec_driver_init(), 0);
	CHECK_EQ(llav_dis_init(), 0);
	CHECK_EQ(pq_init(), 0);
	CHECK_EQ(llav_hdmi_init(), 0);
	CHECK_EQ(llav_vdec_init(), 0);
}

/* each init entry, in the SDK's order, on one boot */
static void s_viddec(void) { CHECK_EQ(viddec_driver_init(), 0); }
static void s_dis(void) { CHECK_EQ(llav_dis_init(), 0); }
static void s_pq(void) { CHECK_EQ(pq_init(), 0); }
static void s_hdmi(void) { CHECK_EQ(llav_hdmi_init(), 0); }
static void s_vdec(void) { CHECK_EQ(llav_vdec_init(), 0); }

static struct dis_tvsys tvsys;
static struct dis_screen_info scr;

static void s_get_tvsys(void)
{
	memset(&tvsys, 0, sizeof(tvsys));
	tvsys.distype = DIS_TYPE_HD;
	tvsys.layer = DIS_LAYER_MAIN;
	CHECK_EQ(dis_ioctl(DIS_GET_TVSYS, &tvsys), 0);
}

static void s_get_screen(void)
{
	memset(&scr, 0, sizeof(scr));
	scr.distype = DIS_TYPE_HD;
	CHECK_EQ(dis_ioctl(DIS_GET_SCREEN_INFO, &scr), 0);
}

static void s_set_tvsys(void)
{
	struct dis_tvsys t = { DIS_TYPE_HD, DIS_LAYER_MAIN, 15, 1 };

	CHECK_EQ(dis_ioctl(DIS_SET_TVSYS, &t), 0);
}

static void s_zoom(void)
{
	struct dis_zoom z = { DIS_TYPE_HD, DIS_LAYER_MAIN, { 0, 0, 1920, 1080 },
			      { 0, 0, 1280, 720 },
			      DIS_SCALE_ACTIVE_IMMEDIATELY };

	CHECK_EQ(dis_ioctl(DIS_SET_ZOOM, &z), 0);
}

static void s_backup(void)
{
	CHECK_EQ(dis_ioctl(DIS_BACKUP_MP, (void *)(uintptr_t)DIS_TYPE_HD), -14);
}

static void s_free_backup(void)
{
	CHECK_EQ(dis_ioctl(DIS_FREE_BACKUP_MP, (void *)(uintptr_t)DIS_TYPE_HD),
		 0);
}

static void win(int on)
{
	struct dis_win_onoff w = { DIS_TYPE_HD, DIS_LAYER_MAIN, on != 0 };

	CHECK_EQ(dis_ioctl(DIS_SET_WIN_ONOFF, &w), 0);
}

static void s_win_on(void) { win(1); }
static void s_win_off(void) { win(0); }
static void s_frames(void) { frame(0x81014); frame(0x1014); }
static void s_frames_vblank(void) { frame(0x81414); frame(0x1414); }

static void s_pq_start(void)
{
	const struct file_operations *f = fops_of("/dev/pq");

	CHECK_EQ(f->open(NULL), 0);
	CHECK_EQ(f->ioctl(NULL, (int)PQ_START, 0), 0);
	CHECK_EQ(f->close(NULL), 0);
}

static void with_isr(const char *name, void (*ioctl_fn)(void))
{
	char isr_name[96];

	boot();
	mark();
	run_vec(name, ioctl_fn);
	snprintf(isr_name, sizeof(isr_name), "%s+isr", name);
	mark();
	run_vec(isr_name, s_frames);
}

static void t_init_vectors(void)
{
	cr_vid_reset_all();
	ndrv = 0;
	vf320_rf_reset();
	mark();
	run_vec("init_viddec_driver_init", s_viddec);
	mark();
	run_vec("init_llav_dis_init", s_dis);
	mark();
	run_vec("init_pq_init", s_pq);
	mark();
	run_vec("init_llav_hdmi_init", s_hdmi);
	mark();
	run_vec("init_llav_vdec_init", s_vdec);
	CHECK_EQ(g_sysdts.ve.clock, 5);
	CHECK_EQ(g_sysdts.ve.ve_dig_pll_clk, 500);
	CHECK_EQ(g_sysdts.ve.mm_fb_size, 0x1000000);
	CHECK_EQ(g_sysdts.de.dual_output, 1);
	CHECK_EQ(g_sysdts.de.mm_vc_fb_size, 1695744);
	CHECK_EQ(g_sysdts.de.tvtype, 15);
	CHECK(fops_of("/dev/dis") && fops_of("/dev/pq") &&
	      fops_of("/dev/viddec"));
}

static void t_ioctl_vectors(void)
{
	static const uint8_t tv[16] = { 1, 0, 0, 0, 1, 0, 0, 0, 15, 0, 0, 0,
					1, 0, 0, 0 };
	static const uint8_t si[12] = { 1, 0, 0, 0, 0, 0, 0, 0, 0, 5, 0xd0,
					2 };

	boot();
	mark();
	run_vec("ioctl_DIS_GET_TVSYS", s_get_tvsys);
	CHECK(!memcmp(&tvsys, tv, 16));
	mark();
	run_vec("ioctl_DIS_GET_SCREEN_INFO", s_get_screen);
	CHECK(!memcmp(&scr, si, 12));

	with_isr("ioctl_DIS_SET_TVSYS_15p", s_set_tvsys);
	with_isr("ioctl_DIS_SET_ZOOM_full", s_zoom);
	with_isr("ioctl_DIS_BACKUP_MP_HD", s_backup);
	with_isr("ioctl_DIS_FREE_BACKUP_MP_HD", s_free_backup);
	with_isr("ioctl_DIS_SET_WIN_ONOFF_off", s_win_off);
	with_isr("ioctl_DIS_SET_WIN_ONOFF_on", s_win_on);

	/* PQ_START: window already on and the write-back running */
	boot();
	win(1);
	s_frames();
	mark();
	run_vec("ioctl_PQ_START", s_pq_start);
	CHECK_EQ(cr_vid_pq_started(), 0);
	mark();
	run_vec("ioctl_PQ_START+vblank_isr", s_frames_vblank);
	CHECK_EQ(cr_vid_pq_started(), 1);

	/* steady state after everything */
	mark();
	run_vec("de_isr_2_frames_after_all", s_frames);
}

static void t_registry(void)
{
	struct dis_device *hd = hc_dev_get_by_type(NULL, VID_CLASS_DIS);
	struct dis_device *sd;
	void *x, *y;
	int dummy;

	CHECK(hd != NULL);
	CHECK_EQ(hd->type & 0xffff, 0);
	sd = hc_dev_get_by_type(hd->next, VID_CLASS_DIS);
	CHECK(sd != NULL && sd != hd);
	CHECK_EQ(sd->type & 0xffff, 1);
	CHECK(hc_dev_get_by_id(VID_CLASS_DIS, 1) == sd);
	CHECK(hc_dev_get_by_type(hd, VID_CLASS_DIS) == hd);	/* inclusive */
	/* duplicate names */
	x = dev_alloc("t_dup", 0x05000000u, 0x18);
	CHECK(x != NULL);
	CHECK_EQ(dev_register(x), 0);
	CHECK(dev_alloc("t_dup", 0x05000000u, 0x18) == NULL);
	y = dev_alloc("t_dup2", 0x05000000u, 0x18);
	CHECK_EQ(((struct hc_device *)y)->type, 0x05000001u);
	strcpy(((struct hc_device *)y)->name, "t_dup");
	CHECK_EQ(dev_register(y), -6);
	strcpy(((struct hc_device *)y)->name, "t_dup2");
	CHECK_EQ(dev_register(y), 0);
	CHECK(cr_dev_get_by_name("t_dup2") == y);
	dev_free(x);
	CHECK(cr_dev_get_by_name("t_dup") == NULL);
	CHECK(cr_dev_get_by_name("t_dup2") == y);
	dev_free(y);
	dev_free(NULL);
	/* dispatchers: NULL device and missing operations */
	CHECK_EQ(hc_dis_ioctl(NULL, 0, 0), -9);
	CHECK_EQ(hc_dis_win_onoff(NULL, 1), -9);
	CHECK_EQ(hc_dis_win_mode(NULL, 1, NULL, NULL), -9);
	CHECK_EQ(hc_dis_win_mode(hd, 2, NULL, NULL), -1);	/* main layer only */
	CHECK_EQ(cr_dis_config_source_window(hd, &dummy), 1);
	CHECK_EQ(cr_dis_aspect_mode(hd, 0, 0, 0), -9);
	CHECK_EQ(cr_tve_set_tvsys(hc_dev_get_by_type(NULL, VID_CLASS_TVE),
				  15, 1), -9);	/* no CVBS/VGA output */
	CHECK_EQ(cr_tve_open(hc_dev_get_by_type(NULL, VID_CLASS_TVE)), 0);
}

static size_t n_writes_since(void)
{
	size_t i, k = 0;

	for (i = 0; i < rf_log_count(); i++)
		k += rf_log(i)->write ? 1 : 0;
	return k;
}

static void t_fail_loudly(void)
{
	struct dis_tvsys t = { DIS_TYPE_HD, DIS_LAYER_MAIN, 7, 1 };
	struct dis_win_onoff w = { DIS_TYPE_SD, DIS_LAYER_MAIN, 1 };
	const struct file_operations *v;
	struct file fd = {0};
	struct video_config cfg = { .codec_id = HC_AVCODEC_ID_H264,
		.decode_mode = VDEC_WORK_MODE_KSHM, .pic_width = 1280, .pic_height = 720,
		.frame_rate = 25000, .quick_mode = 3, .kshm_size = 0x200000 };

	boot();
	mark();
	CHECK_EQ(dis_ioctl(DIS_SET_TVSYS, &t), -1);	/* other tvtype */
	CHECK_EQ(dis_ioctl(DIS_SET_WIN_ONOFF, &w), -1);	/* SD path */
	CHECK_EQ(dis_ioctl(0x40040e30u, &t), -1);		/* unknown */
	CHECK_EQ(n_writes_since(), 0);
	v = fops_of("/dev/viddec");
	CHECK_EQ(v->open(&fd), 0);
	CHECK_EQ(v->ioctl(&fd, VIDDEC_INIT, (unsigned long)&cfg), -ENOSYS);
	CHECK_EQ(v->ioctl(&fd, VIDDEC_START, 0), 0);
	CHECK_EQ(v->close(&fd), 0);
	CHECK_EQ(n_writes_since(), 0);
	/* non-VF320 device trees: nothing touched, /dev/dis not registered */
	dt_tvtype = 7;
	cr_vid_reset_all();
	vf320_rf_reset();
	mark();
	CHECK_EQ(llav_dis_init(), -1);
	CHECK_EQ(rf_log_count(), 0);
	dt_tvtype = 15;
	/* MIPI present: pq_init refuses */
	mipi_fd = 5;
	CHECK_EQ(pq_init(), -1);
	mipi_fd = -1;
	/* HDMI TX enabled */
	ndt_off = 0;
	CHECK_EQ(llav_hdmi_init(), -1);
	ndt_off = 1;
	/* video engine disabled */
	dt_off[ndt_off++] = "/hcrtos/video-engine";
	mark();
	CHECK_EQ(llav_vdec_init(), 0);
	CHECK_EQ(rf_log_count(), 0);
	ndt_off--;
}

/*
 * open() as the SDK does it before calling the driver: NuttX
 * inode_checkflags() (components/kernel/source/third_party/nuttx/fs/vfs/
 * fs_open.c) refuses O_RDONLY on a driver without .read and every write mode
 * on one without .write, with -EACCES. The loader opens /dev/pq O_WRONLY
 * (cmd/pq_start.c), /dev/dis O_WRONLY and O_RDWR (cmd/showlogo.c) and
 * /dev/viddec O_RDWR; newlib's O_RDONLY/O_WRONLY/O_RDWR are 0/1/2.
 */
static int nuttx_open(const char *path, int oflags, struct file *filep)
{
	const struct file_operations *f = fops_of(path);

	if (!f)
		return -ENOENT;
	if (((oflags & 3) == 0 && !f->read) || ((oflags & 3) != 0 && !f->write))
		return -EACCES;
	return f->open ? f->open(filep) : 0;
}

/* The file operations the original drivers register (black-box run of the
 * original in the re/ emulation harness, 28 Nov): open, close, read, write
 * and ioctl on all three, no seek or poll. Their read and write return 0 on
 * /dev/dis and /dev/pq; /dev/viddec read returns -1. */
static void t_open_flags(void)
{
	static const char *const nodes[] = { "/dev/dis", "/dev/pq", "/dev/viddec" };
	const struct file_operations *f;
	char buf[16] = { 0x5a };
	struct file fd = {0};
	unsigned int i;
	int mode;

	boot();
	for (i = 0; i < 3; i++) {
		f = fops_of(nodes[i]);
		CHECK(f != NULL);
		if (!f)
			continue;
		CHECK(f->open && f->close && f->read && f->write && f->ioctl);
		CHECK(!f->seek && !f->poll);
		for (mode = 0; mode < 3; mode++) {
			int rc = nuttx_open(nodes[i], mode, &fd);

			if (rc != 0)
				printf("  open(\"%s\", %d) = %d\n", nodes[i], mode, rc);
			CHECK_EQ(rc, 0);
			if (rc == 0)
				CHECK_EQ(f->close(&fd), 0);
		}
	}
	/* the loader never reads or writes these nodes; no side effects */
	for (i = 0; i < 2; i++) {
		f = fops_of(nodes[i]);
		if (!f || !f->read || !f->write)
			continue;
		mark();
		CHECK_EQ(f->read(NULL, buf, sizeof(buf)), 0);
		CHECK_EQ(f->write(NULL, buf, sizeof(buf)), 0);
		CHECK_EQ(rf_log_count(), 0);
		CHECK_EQ(buf[0], 0x5a);
	}
	f = fops_of("/dev/viddec");
	if (f && f->read) {
		CHECK_EQ(f->open(&fd), 0);
		CHECK_EQ(f->read(&fd, buf, sizeof(buf)), -1);
		CHECK_EQ(f->close(&fd), 0);
	}
}

/* Console lines the original prints at boot on the VF320 (UART of every
 * vendor-library boot, e.g. the FOTA boot log of 2611272200, and
 * black-box runs of pq_init and /dev/pq open, 28 Nov): "pq_init 561", and
 * "pq rgb cfg:1 1 1" whatever SYS +0x44c reads; with a tvtype in the
 * system data, "from sysdata:tvtype is 15". */
static void t_boot_console(void)
{
	const struct file_operations *f;

	console[0] = 0;
	boot();
	CHECK(strstr(console, "pq_init 561\n") != NULL);
	f = fops_of("/dev/pq");
	if (f) {
		rf_poke32(0xb880044cu, 0x00120000u);
		CHECK_EQ(f->open(NULL), 0);
		CHECK(strstr(console, "pq rgb cfg:1 1 1\n") != NULL);
		CHECK_EQ(f->close(NULL), 0);
	}
	console[0] = 0;
	sysdata_tvtype = 15;
	boot();
	sysdata_tvtype = -1;
	CHECK(strstr(console, "from sysdata:tvtype is 15\n") != NULL);
	CHECK(strstr(console, "get tvtype in sysdata fail") == NULL);
}

/*
 * The display and video-engine clocks on the VF320 (HC16xx), whatever the
 * SYS words hold before (2026-11-28 hang: the clean library programmed the
 * other chip's clock values, which select the switched-off DE PLL as the
 * output clock: SYS +0x78[11:8] = 7). Bits outside the original's fields
 * keep their value (keep masks of the vectors).
 */
static void t_hc16xx_clocks(void)
{
	static const uint32_t pre78[] = { 0, 0xc0030000u, 0xffffffffu, 0x00000f00u };
	unsigned int i, k, w3c8;
	uint32_t v;

	for (i = 0; i < sizeof(pre78) / sizeof(pre78[0]); i++) {
		cr_vid_reset_all();
		ndrv = 0;
		vf320_rf_reset();
		rf_poke32(0xb8800078u, pre78[i]);
		rf_poke32(0xb8800390u, 0x00810900u);	/* DE PLL off (live) */
		mark();
		CHECK_EQ(llav_dis_init(), 0);
		v = rf_peek32(0xb8800078u);
		CHECK_EQ(v, (pre78[i] & 0xff82f0ffu) | 0x00080d00u);
		CHECK_EQ((v >> 8) & 0xf, 0xd);		/* 66 MHz panel clock */
		CHECK((v >> 8 & 0xf) != 7);		/* never the DE PLL */
		CHECK_EQ(rf_peek32(0xb8800390u), 0x00810900u);
		for (k = 0, w3c8 = 0; k < rf_log_count(); k++)
			if (rf_log(k)->write &&
			    (rf_log(k)->addr & 0x1fffffffu) == 0x188003c8u)
				w3c8++;
		CHECK_EQ(w3c8, 0);			/* not on the HC16xx */
		CHECK_EQ(rf_peek32(0xb8808080u), 0x00120702u);
	}
	/* video engine: resets released, PLL enabled at 499.2 MHz, clock 5 */
	vf320_rf_reset();
	rf_poke32(0xb8800080u, 0xffffffffu);
	rf_poke32(0xb8800084u, 0xffffffffu);
	rf_poke32(0xb88003a0u, 0x00810900u);
	rf_poke32(0xb880007cu, 0x00000080u);
	CHECK_EQ(llav_vdec_init(), 0);
	CHECK_EQ(rf_peek32(0xb8800080u), 0xfffffff1u);
	CHECK_EQ(rf_peek32(0xb8800084u), 0x7fffffffu);
	CHECK_EQ(rf_peek32(0xb88003a0u), 0x80cf0900u);
	CHECK_EQ(rf_peek32(0xb880007cu), 0x05000080u);
}

/* The display sequences are the HC16xx ones: on any other chip word the
 * library prints why and writes nothing. */
static void t_chip_guard(void)
{
	size_t k, writes = 0;

	console[0] = 0;
	chip_word = 0;
	cr_vid_reset_all();
	ndrv = 0;
	vf320_rf_reset();
	mark();
	CHECK_EQ(llav_dis_init(), -1);
	for (k = 0; k < rf_log_count(); k++)
		writes += rf_log(k)->write ? 1 : 0;
	CHECK_EQ(writes, 0);
	CHECK(strstr(console, "is not an HC16xx") != NULL);
	chip_word = VF320_CHIP_WORD;
}

/* DE-SD status shares DE_INTR with no enable (boot-path.md 2.1): served
 * first, cleared, line meet moved to the other field, DE-HD left for the
 * next entry. Without the clear the interrupt never ends (clean9b hang). */
struct sd_acc { int write; uint32_t addr, val; };

static size_t sd_log(struct sd_acc *out, size_t max)
{
	size_t k, n = 0;

	for (k = 0; k < rf_log_count() && n < max; k++) {
		const struct rf_access *a = rf_log(k);
		uint32_t pa = (uint32_t)a->addr & 0x1fffffffu;

		if (pa == 0x18800000u)		/* the accessors' chip-word reads */
			continue;
		out[n].write = a->write;
		out[n].addr = pa;
		out[n].val = a->val;
		n++;
	}
	return n;
}

static void t_sd_status(void)
{
	static const struct sd_acc lm[] = {
		{ 0, 0x18809808u, 1 }, { 0, 0x18809808u, 1 }, { 0, 0x18809808u, 1 },
		{ 1, 0x18809808u, 1 },
		{ 0, 0x18809800u, 3 }, { 1, 0x18809800u, 0x40000003u },
		{ 0, 0x18809800u, 0x40000003u }, { 1, 0x18809800u, 3 },
		{ 0, 0x1880980cu, 0x001c0000u }, { 1, 0x1880980cu, 0x01230000u },
	};
	struct sd_acc got[64];
	size_t n, k;

	boot();
	CHECK_EQ(rf_peek32(0xb8809800u), 3);		/* SD raster started */
	CHECK_EQ(rf_peek32(0xb880980cu), 0x001c0000u);	/* line meet 28 */
	/* line meet in the top field, a DE-HD event pending as well */
	rf_poke32(0xb8808004u, (rf_peek32(0xb8808004u) & 0xff) | 0x1000);
	rf_poke32(0xb8809808u, 1);
	mark();
	cr_vid_de_isr();
	n = sd_log(got, 64);
	CHECK_EQ(n, sizeof(lm) / sizeof(lm[0]));
	for (k = 0; k < n && k < sizeof(lm) / sizeof(lm[0]); k++) {
		CHECK_EQ(got[k].write, lm[k].write);
		CHECK_EQ(got[k].addr, lm[k].addr);
		CHECK_EQ(got[k].val, lm[k].val);
	}
	/* bottom field: back to 28 */
	rf_poke32(0xb8809808u, 1);
	mark();
	cr_vid_de_isr();
	CHECK_EQ(rf_peek32(0xb880980cu), 0x001c0000u);
	/* vblank only: cleared, nothing else */
	rf_poke32(0xb8809808u, 2);
	mark();
	cr_vid_de_isr();
	n = sd_log(got, 64);
	CHECK_EQ(n, 4);
	CHECK_EQ(got[3].write, 1);
	CHECK_EQ(got[3].addr, 0x18809808u);
	CHECK_EQ(got[3].val, 2);
	CHECK_EQ(rf_peek32(0xb880980cu), 0x001c0000u);
	/* SD idle: DE-HD is served and acknowledged */
	rf_poke32(0xb8809808u, 0);
	mark();
	cr_vid_de_isr();
	n = sd_log(got, 64);
	for (k = 0; k < n; k++)
		if (got[k].write && got[k].addr == 0x18808004u)
			break;
	CHECK(k < n);
	cr_vid_reset_state();
}

/* an unexpected DMA interrupt switches the DMA interrupts off and clears
 * the done status instead of returning with the line asserted
 * (boot-path.md 2.2, "Required of an implementation") */
void cr_vid_dma_isr(void);

static void t_dma_isr(void)
{
	size_t k, ack = 0;

	boot();
	rf_poke32(0xb880f040u, 0xffffffffu);	/* bytes 0x41-0x43 enabled */
	rf_poke32(0xb880f044u, 0x0000ff00u);	/* done status 0x47 = 0xff... */
	rf_poke32(0xb880f044u, 0xff000000u);
	mark();
	cr_vid_dma_isr();
	CHECK_EQ(rf_peek32(0xb880f040u) & 0xffffff00u, 0);
	CHECK(rf_log_count() >= 4);
	for (k = 0; k < rf_log_count(); k++)	/* the value read, written back */
		if (rf_log(k)->write && rf_log(k)->width == 1 &&
		    (rf_log(k)->addr & 0x1fffffffu) == 0x1880f047u &&
		    rf_log(k)->val == 0xff)
			ack++;
	CHECK_EQ(ack, 1);
}

/* The device does not start from zeros: with the random register values of
 * vectors/preset/preset.tsv before the boot, every read-modify-write must
 * keep the same bits as the original (boot-path.md 7, keep column). */
static void t_preset_vectors(void)
{
	char path[512], line[256];
	unsigned long a, v;
	size_t np = 0;
	FILE *f;

	CHECK_EQ(viddec_driver_exit(), 0);
	cr_vid_reset_all();
	ndrv = 0;
	vf320_rf_reset();
	snprintf(path, sizeof(path), "%s/preset/preset.tsv", VEC_DIR);
	f = fopen(path, "r");
	CHECK(f != NULL);
	if (!f)
		return;
	while (fgets(line, sizeof(line), f))
		if (line[0] != '#' && sscanf(line, "%lx %lx", &a, &v) == 2) {
			rf_poke32((uintptr_t)(a | 0xa0000000ul), (uint32_t)v);
			np++;
		}
	fclose(f);
	CHECK(np >= 30);
	mark();
	s_viddec();
	mark();
	run_vec("preset/init_llav_dis_init", s_dis);
	mark();
	s_pq();
	s_hdmi();
	mark();
	run_vec("preset/init_llav_vdec_init", s_vdec);
	cr_vid_reset_all();
	ndrv = 0;
}

void test_vid_stream(const struct file_operations *ops);
void test_vid_play(const struct file_operations *ops);

static void t_stream(void)
{
	CHECK_EQ(viddec_driver_init(), -EBUSY);
	test_vid_stream(fops_of("/dev/viddec"));
	CHECK_EQ(viddec_driver_exit(), 0);
}

/* for the playback programs */
void vid_test_boot(void)
{
	boot();
}

void vid_test_pq_start(void)
{
	s_pq_start();
	frame(0x81414);		/* PQ programmed at the first vblank */
}

const struct file_operations *vid_test_fops(const char *path)
{
	return fops_of(path);
}

static void t_play(void)
{
	CHECK_EQ(viddec_driver_init(), 0);
	test_vid_play(fops_of("/dev/viddec"));
}

void test_vid_playback(void);

static void t_playback(void)
{
	test_vid_playback();
	CHECK_EQ(viddec_driver_exit(), 0);
}

int main(void)
{
	ndt_off = 1;
	dt_off[0] = "/hcrtos/hdmi";	/* status = "disabled" on the VF320 */
	RUN(t_init_vectors);
	RUN(t_preset_vectors);
	RUN(t_hc16xx_clocks);
	RUN(t_chip_guard);
	RUN(t_sd_status);
	RUN(t_dma_isr);
	RUN(t_ioctl_vectors);
	RUN(t_registry);
	RUN(t_fail_loudly);
	RUN(t_stream);
	RUN(t_play);
	RUN(t_playback);
	RUN(t_open_flags);	/* last: the playback traces keep their heap layout */
	RUN(t_boot_console);
	TEST_MAIN_END();
}
