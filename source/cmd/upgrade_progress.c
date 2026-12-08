#include <generated/br2_autoconf.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <hcuapi/fb.h>
#include <hcuapi/dis.h>
#include <kernel/delay.h>
#include <kernel/types.h>
#include <kernel/fb.h>
#include <hcfota.h>
#include <hcuapi/pinpad.h>
#include <hcuapi/gpio.h>
#include <dt-bindings/gpio/gpio.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/lib/libfdt/libfdt.h>
#include <backlight.h>
#include <boot_lcd.h>

#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_SCREEN
static uint32_t y_location;
static int fd = 0;
static uint8_t *fb_base = NULL;
static struct fb_fix_screeninfo fix; /* Current fix */
static struct fb_var_screeninfo var; /* Current var */
static int color_bit = 32;
static uint32_t line_width;
static uint32_t pixel_width;
static uint32_t screen_size;
static hcfb_scale_t scale_param = { 1280, 720, 1920, 800 }; // to do later...
static int bar_init_rotate = 0;

static struct dis_rect {
	uint32_t x_start;
	uint32_t x_width;
	uint32_t y_start;
	uint32_t y_hight;
} dis_rect;

static void ap_fill_color(struct dis_rect *dis_rect, uint32_t color)
{
	uint32_t i = 0;
	uint32_t j = 0;
	int16_t *fb_dis_16b = NULL;
	int32_t *fb_dis_32b = NULL;
	int8_t *fb_dis_8b = NULL;
	int ret = 0;
	uint32_t x_end = 0;
	uint32_t y_end = 0;

	fb_dis_16b = (int16_t *)fb_base;
	fb_dis_8b = (int8_t *)fb_base;
	fb_dis_32b = (int32_t *)fb_base;
	x_end = dis_rect->x_start + dis_rect->x_width;
	if (x_end > var.xres) {
		x_end = var.xres;
	}

	y_end = dis_rect->y_start + dis_rect->y_hight;
	if (y_end > var.yres) {
		y_end = var.yres;
	}

	for (j = dis_rect->y_start; j < y_end; j++) {
		for (i = dis_rect->x_start; i < x_end; i++) {
			if (color_bit == 32) {
				fb_dis_32b[j * var.xres + i] = color;
			} else if (color_bit == 16) {
				fb_dis_16b[j * var.xres + i] = color;
			} else if (color_bit == 8) {
				fb_dis_8b[j * var.xres + i] = color;
			}
		}
	}
}

/* ===================== VF320 update UI (2026-11-17) ======================
 * Drawing core shared with the host renderer: vf320_update_ui.c. Replaces the July 5x7 UI,
 * which mirrored both axes for rotate=180 and so showed left-right mirrored text: the DT also
 * sets h_flip=1, and the vendor rule (liblvgl hc-porting/fbdev.c) makes rotate=180 toggle both
 * flips, leaving a pure vertical flip on this panel.
 * A small task eases the bar towards the real hcfota progress (it reports only every ~12 %)
 * and sweeps a sheen over the fill, so the screen never looks frozen; the numbers shown are
 * never ahead of what hcfota reported. */
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "vf320_update_ui.c"

static int vf_flip_h, vf_flip_v, vf_flip_support;
static int vf_ui_on;			/* the new UI owns the framebuffer */
static int vf_result_shown;
static volatile int vf_target;		/* permille, from hcfota */
static volatile int vf_anim_run, vf_anim_alive;

static void vf_anim_task(void *arg)
{
	int shown = 0, t = 0;

	(void)arg;
	while (vf_anim_run) {
		int tgt = vf_target;
		if (shown != tgt)
			shown += (tgt - shown) / 6 + (tgt > shown ? 1 : -1);
		vf_ui_draw_progress(shown, t);
		usleep(40000);
		t += 40;
	}
	vf_anim_alive = 0;
	vTaskDelete(NULL);
}

static void vf_anim_start(void)
{
	vf_anim_run = 1;
	vf_anim_alive = 1;
	if (xTaskCreate(vf_anim_task, "vf_update_ui", 0x1000, NULL, portPRI_TASK_NORMAL, NULL) != pdTRUE) {
		vf_anim_run = 0;
		vf_anim_alive = 0;	/* no task: report_to_screen draws directly */
	}
}

static void vf_anim_stop(void)
{
	int i;

	vf_anim_run = 0;
	for (i = 0; i < 50 && vf_anim_alive; i++)
		msleep(10);
}

/* 2611171204: the OSD 1:1 on the screen. boot-fb0's DT scale is a generic 1280x720 -> 1920x1080;
 * this panel's screen is 1280x720, so the update screen came out 1.5x from the top-left corner
 * and ran past the right edge and the top of the wall. The vendor's own UIs never use that DT
 * value (liblvgl fbdev.c only with "scale-enable"; osdlogo.c and tv_sys.c scale to the DIS
 * screen area, which the vendor app logged as 1280x720 on this unit), and Linux's fb node
 * says 1280 720 1280 720. DIS is only logged here, the scale is fixed 1:1. */
static void vf_fit_scale(void)
{
	struct dis_screen_info screen = { 0 };
	int disfd = open("/dev/dis", O_RDWR);

	if (disfd >= 0) {
		screen.distype = DIS_TYPE_HD;
		if (ioctl(disfd, DIS_GET_SCREEN_INFO, &screen))
			screen.area.w = screen.area.h = 0;
		close(disfd);
	}
	scale_param.h_div = scale_param.h_mul = (uint16_t)var.xres;
	scale_param.v_div = scale_param.v_mul = (uint16_t)var.yres;
	printf("VF320 update UI: osd %lux%lu 1:1 (DT scale ignored), DIS screen %ux%u\n",
	       (unsigned long)var.xres, (unsigned long)var.yres, screen.area.w, screen.area.h);
}

/* Back to the normal-boot state when the boot goes on after the update screen: the GMA layer
 * off (boot-fb0 has no default-on), so it never scans this heap buffer after bootm. */
static void vf_osd_off(void)
{
	if (fd > 0 && ioctl(fd, FBIOBLANK, FB_BLANK_NORMAL) != 0)
		printf("VF320 update UI: osd off failed\n");
}
/* =================== end VF320 update UI ==================== */

static int get_video_rotate(void)
{
	static int np = -1;
	const char *status;
	int ret = 0;
	int init_rotate = 0;

    np = fdt_get_node_offset_by_path("/hcrtos/rotate");
    if(np < 0){
        printf("%s:%d: fdt_get_node_offset_by_path failed\n", __func__, __LINE__);
        return -1;
    }

    ret = fdt_get_property_string_index(np, "status", 0, &status);
    if(ret != 0){
        printf("%s:%d: fdt_get_property_u_32_index status failed\n", __func__, __LINE__);
    }

    if(strcmp(status, "okay")){
        printf("%s:%d: rotate is disable\n", __func__, __LINE__);
        return -1;
    }

    ret = fdt_get_property_u_32_index(np, "rotate", 0, &init_rotate);
    if(ret != 0){
        printf("%s:%d: fdt_get_property_u_32_index rotate failed\n", __func__, __LINE__);
    }

    bar_init_rotate = init_rotate;
    {
        u32 v = 0;
        if (!fdt_get_property_u_32_index(np, "h_flip", 0, &v)) vf_flip_h = !!v;
        v = 0;
        if (!fdt_get_property_u_32_index(np, "v_flip", 0, &v)) vf_flip_v = !!v;
        v = 0;
        if (!fdt_get_property_u_32_index(np, "flip_support", 0, &v)) vf_flip_support = !!v;
    }

    printf("%s:%d: bar_init_rotate=%d\n", __func__, __LINE__, bar_init_rotate);

    return 0;
}

static int get_scale_param(void)
{
	static int np = -1;
	const char *status;
	u32 value = 0;
	int ret = 0;

    np = fdt_get_node_offset_by_path("/hcrtos/boot-fb0");
    if(np < 0){
        printf("%s:%d: fdt_get_node_offset_by_path failed\n", __func__, __LINE__);
        return -1;
    }

    ret = fdt_get_property_string_index(np, "status", 0, &status);
    if(ret != 0){
        printf("%s:%d: fdt_get_property_u_32_index status failed\n", __func__, __LINE__);
    }

    if(strcmp(status, "okay")){
        printf("%s:%d: rotate is disable\n", __func__, __LINE__);
        return -1;
    }

    ret = fdt_get_property_u_32_index(np, "scale", 0, &value);
    if(ret != 0){
        printf("%s:%d: fdt_get_property_u_32_index scale failed\n", __func__, __LINE__);
    }
    scale_param.h_div = (uint16_t)value;

    ret = fdt_get_property_u_32_index(np, "scale", 1, &value);
    if(ret != 0){
        printf("%s:%d: fdt_get_property_u_32_index scale failed\n", __func__, __LINE__);
    }
    scale_param.v_div = (uint16_t)value;

    ret = fdt_get_property_u_32_index(np, "scale", 2, &value);
    if(ret != 0){
        printf("%s:%d: fdt_get_property_u_32_index scale failed\n", __func__, __LINE__);
    }
    scale_param.h_mul = (uint16_t)value;

    ret = fdt_get_property_u_32_index(np, "scale", 3, &value);
    if(ret != 0){
        printf("%s:%d: fdt_get_property_u_32_index scale failed\n", __func__, __LINE__);
    }
    scale_param.v_mul = (uint16_t)value;

    printf("scale_param(%u, %u, %u, %u,)\n", scale_param.h_div, scale_param.v_div, scale_param.h_mul, scale_param.v_mul);

    return 0;
}

#if 0
static void fill_progress_bar(uint32_t len, uint32_t color)
{
	struct dis_rect show_rect;
	uint32_t dis_color = color;

	show_rect.x_start = 0;
	show_rect.x_width = len;
	show_rect.y_start = y_location / 2;
	show_rect.y_hight = y_location / 10;

	//printf("x(%lu, %lu), y(%lu, %lu)\n", show_rect.x_start, show_rect.x_width, show_rect.y_start, show_rect.y_hight);

	ap_fill_color(&show_rect, dis_color);
}
#else
static void fill_progress_bar(uint32_t len, uint32_t color)
{
	struct dis_rect show_rect = {0};
	uint32_t dis_color = color;

    switch(bar_init_rotate){
        case 0:
            show_rect.x_start = 0;
            show_rect.x_width = len;
            show_rect.y_start = var.yres / 2;
            show_rect.y_hight = var.yres / 10;
        break;

        case 90:
            show_rect.x_width = var.xres/10;
            show_rect.x_start = var.xres / 2 - (show_rect.x_width / 2);
            show_rect.y_start = var.yres-len;
            show_rect.y_hight = len;
        break;

        case 180:
            show_rect.x_start = var.xres-len;
            show_rect.x_width = len;
            show_rect.y_start = var.yres / 2;
            show_rect.y_hight = var.yres / 10;
        break;

        case 270:
            show_rect.x_width = var.xres / 10;
			show_rect.x_start = var.xres / 2 - (show_rect.x_width / 2);
            show_rect.y_start = 0;
            show_rect.y_hight = len;
        break;

        default:
            printf("%s:%d: unkow value, bar_init_rotate=%d\n", __func__, __LINE__, bar_init_rotate);
    }

	//printf("x(%lu, %lu), y(%lu, %lu)\n", show_rect.x_start, show_rect.x_width, show_rect.y_start, show_rect.y_hight);

	ap_fill_color(&show_rect,dis_color);
}
#endif

static int init_progress_bar(void)
{
	int ret = 0;

	get_video_rotate();
    get_scale_param();

	fd = open("/dev/fb0", O_RDWR);
	if (fd < 0) {
		printf("Couldn't open /dev/fb0\n");
		return -1;
	}

	if (ioctl(fd, FBIOGET_VSCREENINFO, &var) == -1)
		printf("Error reading variable information");

	if (color_bit == 16) {
		var.bits_per_pixel = 16;
		var.red.length = 5;
		var.green.length = 6;
		var.blue.length = 5;
		var.yres_virtual = var.yres;
	} else if (color_bit == 32) {
		var.yoffset = 0;
		var.xoffset = 0;
		var.transp.length = 8;
		var.bits_per_pixel = 32;
		var.red.length = 8;
		var.green.length = 8;
		var.blue.length = 8;
		var.yres_virtual = var.yres;
	}
	if (ioctl(fd, FBIOPUT_VSCREENINFO, &var) == -1) {
		printf("Error reading variable information");
		return -1;
	}

	ioctl(fd, FBIOGET_FSCREENINFO, &fix);
	line_width = var.xres * var.bits_per_pixel / 8;
	pixel_width = var.bits_per_pixel / 8;
	screen_size = var.xres * var.yres * var.bits_per_pixel / 8;
	y_location = var.yres;

	vf_fit_scale();
	if (ioctl(fd, HCFBIOSET_SCALE, &scale_param) != 0) {
		printf("ioctl(set scale param)");
		return -1;
	}

	ioctl(fd, HCFBIOSET_MMAP_CACHE, HCFB_MMAP_NO_CACHE);
	fb_base = (unsigned char *)mmap(
		NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (fb_base == MAP_FAILED) {
		printf("can't mmap\n");
		return -1;
	}

	memset(fb_base, 0x00, fix.smem_len);
	//Make sure that the display is on.
	if (ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK) != 0) {
		printf("%s:%d\n", __func__, __LINE__);
	}

    //printf("var.xres=%lu, var.yres=%lu\n", var.xres, var.yres);

    if ((bar_init_rotate == 0 || bar_init_rotate == 180) && var.xres == VF_W && var.yres == VF_H &&
        var.bits_per_pixel == 32) {
        /* VF320: per-pixel flips as the vendor LVGL port derives them: rotate=180 toggles
         * both; on this board (rotate=180, h_flip=1) that leaves a vertical flip only. */
        int rot = bar_init_rotate == 180;
        int stride = fix.line_length >= VF_W * 4 ? (int)(fix.line_length / 4) : VF_W;

        vf_ui_setup((uint32_t *)fb_base, stride, vf_flip_h ^ rot, vf_flip_v ^ rot);
        printf("VF320 update UI: rotate=%d h_flip=%d v_flip=%d flip_support=%d -> fx=%d fy=%d\n",
               bar_init_rotate, vf_flip_h, vf_flip_v, vf_flip_support, vf_flip_h ^ rot, vf_flip_v ^ rot);
        vf_ui_draw_static();
        vf_ui_on = 1;
        vf_anim_start();
    }else{
        fill_progress_bar(var.yres, 0xffffffff);
    }

#if defined(CONFIG_BOOT_LCD)
	open_boot_lcd_init(1,((char *[]){"boot_lcd"}));
#endif

#if defined(CONFIG_BOOT_BACKLIGHT)
    open_lcd_backlight(1,((char *[]){"backlight"}));
#endif

	return 0;
}

static int exit_progress_bar(void)
{
	if (fb_base != NULL)
		munmap(fb_base, fix.smem_len);
}

#endif

#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_LED
#define LED_OFF 0
#define LED_ON 1
#define LED_BLINK 2

typedef struct pinpad_gpio {
	pinpad_e padctl;
	bool active;
} pinpad_gpio_s;

pinpad_gpio_s led_gpio;

static TaskHandle_t show_led_t = { 0 };
static int led_flag = LED_OFF;

static void show_led(uint32_t time)
{
	gpio_set_output(led_gpio.padctl, GPIO_ACTIVE_HIGH);
	msleep(time);
	gpio_set_output(led_gpio.padctl, GPIO_ACTIVE_LOW);
	msleep(time);
}

static void show_led_main(void *pvParameters)
{
	while (1) {
		if (led_flag == LED_BLINK)
			show_led(700);
		else if (led_flag == LED_ON) {
			gpio_set_output(led_gpio.padctl, led_gpio.active);
			vTaskDelete(NULL);
		} else if (led_flag == LED_OFF)
			gpio_set_output(led_gpio.padctl, !led_gpio.active);
		msleep(1);
	}
}

static int led_init(void)
{
	u32 tmpVal = 0;
	int ret = 0;

	int np = fdt_node_probe_by_path("/hcrtos/upgrade_led");
	if (np < 0) {
		printf("no find led gpio\n");
		return -1;
	}

	led_gpio.padctl = PINPAD_INVALID;
	led_gpio.active = GPIO_ACTIVE_LOW;

	ret = fdt_get_property_u_32_index(np, "led-gpio", 0, &tmpVal);
	if (ret == 0)
		led_gpio.padctl = (pinpad_e)tmpVal;

	ret = fdt_get_property_u_32_index(np, "led-gpio", 1, &tmpVal);
	if (ret == 0)
		led_gpio.active = (pinpad_e)tmpVal;

	if (led_gpio.padctl != PINPAD_INVALID) {
		gpio_configure(led_gpio.padctl, GPIO_DIR_OUTPUT);
		gpio_set_output(led_gpio.padctl, GPIO_ACTIVE_HIGH);
	}

	xTaskCreate(show_led_main, (const char *)"show_led_main",
		    configTASK_STACK_DEPTH, NULL, portPRI_TASK_NORMAL,
		    (TaskHandle_t *)&show_led_t);

	return 0;
}
#endif

void upgrade_progress_init(void)
{
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_SCREEN
	init_progress_bar();
#endif
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_LED
	led_init();
#endif
}

static int progress_init = 0;

/* VF320: show the update screen now (before the first hcfota progress event). */
void upgrade_progress_begin(void)
{
	if (progress_init == 0) {
		progress_init = 1;
		upgrade_progress_init();
	}
}

/* VF320: final state on screen right away (the legacy path plays its chime after this). */
void upgrade_progress_show_result(int ret)
{
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_SCREEN
	if (!vf_ui_on || vf_result_shown)
		return;
	vf_anim_stop();
	vf_ui_draw_result(ret, HCFOTA_ERR_VERSION);
	vf_result_shown = 1;
	printf("VF320 update UI: result %d\n", ret);
#else
	(void)ret;
#endif
}

void upgrade_progress_exit(int is_err)
{
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_SCREEN
	if (vf_ui_on) {
		upgrade_progress_show_result(is_err);
		/* let it be read: success resets next, the others hand the screen back */
		msleep(!is_err ? 1500 : is_err == HCFOTA_ERR_VERSION ? 2500 : 4000);
		if (is_err) {
			vf_ui_clear_transparent();
			vf_osd_off();
		}
		vf_ui_on = 0;
	}
	exit_progress_bar();
	fb_base = NULL;
#endif
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_LED
	if (is_err)
		led_flag = LED_ON;
	else
		led_flag = LED_OFF;
#endif
}

/* VF320 2611171204: VFBOOT:/vf320.preview-update (main.c). The update screen exactly as an update
 * draws it (same fb setup, scale and drawing code) for ~ms: the bar runs to 100 %, then "Update
 * complete". Nothing is flashed; afterwards the OSD is cleared and switched off and the boot
 * goes on. The screen during a real update is drawn by the loader installed at that time, so
 * this is the only way to look at a new loader's screen right after flashing it. */
void upgrade_progress_preview(int ms)
{
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_SCREEN
	int run = ms > 2500 ? ms - 1500 : 1000, t;

	if (progress_init)
		return;		/* an update already owns the screen */
	upgrade_progress_begin();
	if (vf_ui_on) {
		for (t = 0; t <= run; t += 100) {
			vf_target = t * 1000 / run;
			if (!vf_anim_alive)
				vf_ui_draw_progress(vf_target, t);
			msleep(100);
		}
		msleep(300);	/* the eased bar catches up with 100 % */
		upgrade_progress_show_result(0);
		msleep(ms - run - 300 > 0 ? ms - run - 300 : 500);
		vf_ui_clear_transparent();
		vf_ui_on = 0;
		vf_result_shown = 0;
		vf_target = 0;
	}
	vf_osd_off();
	exit_progress_bar();
	fb_base = NULL;
	progress_init = 0;
	printf("VF320 update UI: preview done\n");
#else
	(void)ms;
#endif
}

static void upgrade_progress_report_to_serial(unsigned long param)
{
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_SERIAL
	printf("\n");
	unsigned char progress_sign[100 + 1];
	int per = param;
	int i;

	for (i = 0; i < 100; i++) {
		if (i < per) {
			progress_sign[i] = '=';
		} else if (per == i) {
			progress_sign[i] = '>';
		} else {
			progress_sign[i] = ' ';
		}
	}

	progress_sign[sizeof(progress_sign) - 1] = '\0';

	printf("\033[1A");
	fflush(stdout);
	printf("\033[K");
	fflush(stdout);
	printf("Upgrading: [%s] %3d%%", progress_sign, per);
	fflush(stdout);
#endif
}

static void upgrade_progress_report_to_screen(unsigned long param)
{
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_SCREEN
	if (vf_ui_on) {
		vf_target = (int)(param > 100 ? 100 : param) * 10;
		if (!vf_anim_alive && !vf_result_shown)
			vf_ui_draw_progress(vf_target, 0);	/* no animation task */
	} else if (fb_base != NULL) {
		fill_progress_bar(var.yres * param / 100, 0xff0000ff);
	}
#endif
}

static void upgrade_progress_report_to_led(unsigned long param)
{
#ifdef CONFIG_BOOT_UPGRADE_SHOW_WITH_LED
	if (param < 100) {
		led_flag = LED_BLINK;
	} else if (param >= 100) {
		led_flag = LED_OFF;
	}
#endif
}

int upgrade_progress_report(hcfota_report_event_e event, unsigned long param, unsigned long usrdata)
{
	upgrade_progress_begin();

	if (event != HCFOTA_REPORT_EVENT_UPGRADE_PROGRESS)
		return 0;

	upgrade_progress_report_to_serial(param);
	upgrade_progress_report_to_screen(param);
	upgrade_progress_report_to_led(param);
	return 0;
}
