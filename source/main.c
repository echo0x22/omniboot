#define LOG_TAG "main"

#include <generated/br2_autoconf.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/unistd.h>
#include <fcntl.h>
#include <kernel/elog.h>
#include <sys/poll.h>
#include <kernel/module.h>
#include <kernel/io.h>
#include <kernel/lib/console.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/lib/libfdt/libfdt.h>
#include <nuttx/mtd/mtd.h>
#include <mtdload.h>
#include <bootm.h>
#include <showlogo.h>
#include <kernel/lib/crc32.h>
#include <upgrade.h>
#include <cpu_func.h>
#include <hcuapi/sysdata.h>
#include <hcuapi/standby.h>
#include <hcuapi/sci.h>
#include <kernel/drivers/hc_clk_gate.h>
#include <sys/ioctl.h>
#include <standby.h>
#include <backlight.h>
#include <boot_lcd.h>
#include <pq_start.h>
#include <vf320_ultra.h>
#if !defined(CONFIG_DISABLE_MOUNTPOINT)
#  include <sys/mount.h>
#endif
#include <hcuapi/gpio.h>

#include <errno.h>
#include <nuttx/fs/fs.h>
#include <kernel/completion.h>
#include <kernel/notify.h>
#include <hcuapi/sys-blocking-notify.h>
#include <hcuapi/watchdog.h>
#include <linux/minmax.h>
#include <kernel/delay.h>
#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBDEVICE)
#include <kernel/drivers/hcusb.h>
#endif
#include <kernel/ld.h>

#if defined(CONFIG_BOOT_SUPPORT_POPUP)
static void bootup_show_popup(void);
#endif
const char *fdt_get_sysmem_path(void)
{
	return "/hcrtos/memory-mapping/bootmem";
}

const char *fdt_get_stdio_path(void)
{
	return "/hcrtos/boot-stdio";
}

const char *fdt_get_fb0_path(void)
{
	return "/hcrtos/boot-fb0";
}

static unsigned long time_to_boot;
static void app_main(void *pvParameters);
int main(void)
{
	time_to_boot = sys_time_from_boot();
	xTaskCreate(app_main, (const char *)"app_main", configTASK_STACK_DEPTH, NULL, portPRI_TASK_NORMAL, NULL);

	vTaskStartScheduler();

	abort();
	return 0;
}

static int execute_from_ram = 0;
#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBDEVICE)
static int get_filesize(const char *file)
{
	struct stat sb;

	if (stat(file, &sb) == -1)
		return -1;
	return (int)sb.st_size;
}

static void remount_delay(int ms)
{
	umount("/mnt/ram0");
	msleep(ms);
	mount("/dev/ram0", "/mnt/ram0", "vfat", 0, NULL);
}

static void check_file_exist(char *filepath, const char *filename)
{
	int size_pre = 0, size = 0;
	while (1) {
		size = get_filesize(filepath);
		if (size <= 0) {
			printf("Booting from USB Device mode[port %d]...\n", CONFIG_BOOT_USBD_UPGRADE_USBD_PORT_NUM);
			printf("%s not found! Please connect PC and Target USB [port %d], then copy ===<%s>=== into U-Disk on PC!\n",
			       filename, CONFIG_BOOT_USBD_UPGRADE_USBD_PORT_NUM, filename);
			remount_delay(1000);
		} else if (size == size_pre) {
			break;
		}

		size_pre = size;
		remount_delay(100);
	}
}

static int get_file_path_in_partition(int np, char *filepath, int len, const char *name)
{
	u32 npart = 0;
	unsigned int i;

	fdt_get_property_u_32_index(np, "part-num", 0, &npart);

	for (i = 1; i <= npart; i++) {
		char strbuf[128];
		const char *partname;
		const char *filename = "null";

		memset(strbuf, 0, sizeof(strbuf));
		snprintf(strbuf, sizeof(strbuf), "part%d-label", i);
		fdt_get_property_string_index(np, strbuf, 0, &partname);
		snprintf(strbuf, sizeof(strbuf), "part%d-filename", i);
		fdt_get_property_string_index(np, strbuf, 0, &filename);
		if (!strncmp(partname, name, max(strlen(partname), strlen(name)))) {
			snprintf(filepath, len, "/mnt/ram0/%s", filename);
			check_file_exist(filepath, filename);
			return 0;
		}
	}

	return -1;
}

static int get_file_path(char *filepath, int len, const char *name)
{
	int np;
	const char *status;
	do {
		np = fdt_get_node_offset_by_path("/hcrtos/sfspi/spi_nor_flash");
		if (np < 0)
			break;

		if (!fdt_get_property_string_index(np, "status", 0, &status) &&
		    !strcmp(status, "disabled")) {
			break;
		}

		np = fdt_get_node_offset_by_path("/hcrtos/sfspi/spi_nor_flash/partitions");
		if (get_file_path_in_partition(np, filepath, len, name) == 0)
			return 0;
	} while (0);

	do {
		np = fdt_get_node_offset_by_path("/hcrtos/sfspi/spi_nand_flash");
		if (np < 0)
			break;

		if (!fdt_get_property_string_index(np, "status", 0, &status) &&
		    !strcmp(status, "disabled")) {
			break;
		}

		np = fdt_get_node_offset_by_path("/hcrtos/sfspi/spi_nand_flash/partitions");
		if (get_file_path_in_partition(np, filepath, len, name) == 0)
			return 0;
	} while (0);

	do {
		np = fdt_get_node_offset_by_path("/hcrtos/nand");
		if (np < 0)

		if (!fdt_get_property_string_index(np, "status", 0, &status) &&
		    !strcmp(status, "disabled")) {
			break;
		}

		np = fdt_get_node_offset_by_path("/hcrtos/nand/partitions");
		if (get_file_path_in_partition(np, filepath, len, name) == 0)
			return 0;
	} while (0);

	/* Then try external eMMC/SD-card devices */
	np = fdt_get_node_offset_by_path("/hcrtos/external_partitions");
	if (np < 0)
		return -1;

	if (get_file_path_in_partition(np, filepath, len, name) == 0)
		return 0;

	return -1;
}
#endif


struct usbsd_notifier {
	struct notifier_block notifier;
	int nb_partitions;
	const char *dev[30];
};

static int usbsd_notify(struct notifier_block *self, unsigned long action, void *dev)
{
	struct usbsd_notifier *nt = (struct usbsd_notifier *)self;

	if (action == SDMMC_NOTIFY_MOUNT || action == USB_MSC_NOTIFY_MOUNT) {
		if (nt->nb_partitions < 30)
			nt->dev[nt->nb_partitions++] = strdup(dev);
	}

	return NOTIFY_OK;
}

static struct usbsd_notifier usbsd_nt = {
	.notifier =
		{
			.notifier_call = usbsd_notify,
		},
	.nb_partitions = 0,
};

static int check_dev_or_file(char *devpath, int len, int is_file, int blk_index,
			     const char *prefix, const char *filename)
{
	struct stat sb;
	char strbuf[128];
	int i;

	if (!is_file) {
		snprintf(devpath, len, "/dev/mmcblk0p%d", blk_index);
		if (!stat(devpath, &sb))
			return 0;
	} else {
		for (i = 0; i < usbsd_nt.nb_partitions; i++) {
			memset(strbuf, 0, sizeof(strbuf));
			if (prefix)
				snprintf(strbuf, sizeof(strbuf), "/media/%s/%s/%s", usbsd_nt.dev[i], prefix, filename);
			else
				snprintf(strbuf, sizeof(strbuf), "/media/%s/%s", usbsd_nt.dev[i], filename);
			if (!stat(strbuf, &sb)) {
				snprintf(devpath, len, "%s", strbuf);
				return 0;
			}
		}
	}

	return -1;
}

static int get_block_devpath(char *devpath, int len, const char *name)
{
	int np = -1;
	u32 npart = 0;
	u32 i = 1;
	int rc;
	int is_file = 0;

#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBDEVICE)
	if (execute_from_ram)
		return get_file_path(devpath, len, name);
#endif

	/* First try mtd devices */
	if ((rc = get_mtd_device_index_nm(name)) >= 0) {
		snprintf(devpath, len, "/dev/mtdblock%d", rc);
		return rc;
	}

	/* Then try external eMMC/SD-card devices */
	np = fdt_get_node_offset_by_path("/hcrtos/external_partitions");
	if (np < 0) {
		np = fdt_get_node_offset_by_path("/hcrtos/external_files");
		if (np < 0)
			return -1;
		is_file = 1;
		sys_register_notify((struct notifier_block *)&usbsd_nt);
	}

	fdt_get_property_u_32_index(np, "part-num", 0, &npart);
	for (i = 1; i <= npart; i++) {
		char strbuf[128];
		const char *prop = NULL;
		const char *path_prefix = NULL;
		TickType_t xTicksToWait;
		TimeOut_t xTimeOut;

		memset(strbuf, 0, sizeof(strbuf));
		snprintf(strbuf, sizeof(strbuf), "part%d-label", i);
		fdt_get_property_string_index(np, strbuf, 0, &prop);
		if (prop == NULL)
			continue;
		if (strncmp(prop, name, max(strlen(prop), strlen(name))))
			continue;

		if (is_file) {
			fdt_get_property_string_index(np, "path-prefix", 0, &path_prefix);
			memset(strbuf, 0, sizeof(strbuf));
			snprintf(strbuf, sizeof(strbuf), "part%d-filename", i);
			fdt_get_property_string_index(np, strbuf, 0, &prop);
			if (prop == NULL)
				continue;
		}

		if (!check_dev_or_file(devpath, len, is_file, i, path_prefix, prop))
			return 0;

		module_init("hc15_mmc_device");
		module_init("hcmmc_device");
		if (is_file) {
			module_init("all");
		}
		xTicksToWait = 50000;
		vTaskSetTimeOutState(&xTimeOut);
#if defined(CONFIG_BOOT_SUPPORT_POPUP)
		bool popup_showed = 0;
		TickType_t xTicksToWaitPopup = 2000;
		TimeOut_t xTimeOutPopup;
		vTaskSetTimeOutState(&xTimeOutPopup);
#endif
		while (1) {
			if (xTaskCheckForTimeOut(&xTimeOut, &xTicksToWait) != pdFALSE) {
				/* timeout */
				printf("Trying to boot %s from eMMC/SD-card\n", name);
				printf("But the eMMC/SD-card is not ready in 50 seconds\n");
				printf("Rebooting...\n");
				reset();
			}
#if defined(CONFIG_BOOT_SUPPORT_POPUP)
			if (!popup_showed) {
				if (xTaskCheckForTimeOut(&xTimeOutPopup, &xTicksToWaitPopup) != pdFALSE) {
					printf("show popup\r\n");
					bootup_show_popup();
					popup_showed = true;
				}
			}
#endif
			if (!check_dev_or_file(devpath, len, is_file, i, path_prefix, prop))
				break;
			msleep(1);
		}

		return 0;
	}

	return -1;
}

int sysdata_update_dt(void *dtb)
{
	struct sysdata sysdata = { 0 };
	int np;

	if (sys_get_sysdata(&sysdata)) {
		return -1;
	}

	np = fdt_path_offset(dtb, "/hcrtos/de-engine");
	if (np >= 0) {
		u32 tvtype = sysdata.tvtype;
		if ((int)tvtype >= 0)
			fdt_setprop_u32(dtb, np, "tvtype", tvtype);
	}

	np = fdt_path_offset(dtb, "/hcrtos/i2so");
	if (np >= 0) {
		u32 volume = sysdata.volume;
		if (volume <= 100)
			fdt_setprop_u32(dtb, np, "volume", volume);
	}

	return 0;
}

int close_watchdog(void)
{
	int ret = -1;
	int wdt_fd = -1;

	wdt_fd = open("/dev/watchdog", O_RDWR);
	if (wdt_fd < 0) {
		printf("can't open %s\n", "/dev/watchdog");
		return -1;
	}

	ret = ioctl(wdt_fd, WDIOC_STOP, 0);
	if (!ret) {
		return -1;
	}

	close(wdt_fd);
}

static void set_gpio_def_st(void)
{
	int np, num_pins, i, pin, pin_val;
	bool val;

	np = fdt_node_probe_by_path("/hcrtos/gpio-out-def");
	if (np < 0)
		return;

	num_pins = 0;
	if (fdt_get_property_data_by_name(np, "gpio-group", &num_pins) == NULL)
		num_pins = 0;

	num_pins >>= 3;

	if (num_pins == 0)
		return;

	for (i = 0; i < num_pins; i++) {
		fdt_get_property_u_32_index(np, "gpio-group", i * 2, &pin);
		fdt_get_property_u_32_index(np, "gpio-group", i * 2 + 1, &pin_val);

		val = !pin_val;
		gpio_configure(pin, GPIO_DIR_OUTPUT);
		gpio_set_output(pin, val);
	}

	return;
}

static void boot_mode_setup(void)
{
	/*
	 * Using South Bridge Timer7 register to store the boot mode flag
	 * The South Bridge Timer7 register will only be cleared by power-off
	 */
	unsigned char flag = REG8_READ(0xb8818a70);
	if (flag != STANDBY_FLAG_COLD_BOOT && flag != STANDBY_FLAG_WARM_BOOT) {
		REG8_WRITE(0xb8818a70, STANDBY_FLAG_COLD_BOOT);
		REG8_WRITE(0xb8818a71, STANDBY_BOOTUP_SLOT_UNDEF);
	} else {
		REG8_WRITE(0xb8818a70, STANDBY_FLAG_WARM_BOOT);
	}
}

static void reset_usb_mode(void)
{
#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBDEVICE)
	int usb_port = CONFIG_BOOT_USBD_UPGRADE_USBD_PORT_NUM;
	if (execute_from_ram != 0) {
		hcusb_gadget_msg_deinit();
		/* reset usb mode usbdevice to usbhost */
		hcusb_set_mode(usb_port, MUSB_HOST);
	}
#endif
}

#if defined(CONFIG_BOOT_HCRTOS_OR_HCRTOS) ||                                   \
	defined(CONFIG_BOOT_HCRTOS_OR_HCLINUX_DUALCORE) ||                     \
	defined(CONFIG_BOOT_HCLINUX_DUALCORE_OR_HCRTOS) ||                     \
	defined(CONFIG_BOOT_HCLINUX_DUALCORE_OR_HCLINUX_DUALCORE) ||           \
	defined(CONFIG_BOOT_SHOWLOGO) || defined(CONFIG_BOOT_OSDLOGO)
static unsigned long get_bootup_slot(void)
{
	unsigned long boot_slot = STANDBY_BOOTUP_SLOT_UNDEF;
	int fd = open("/dev/standby", O_RDWR);
	if (fd >= 0) {
		ioctl(fd, STANDBY_GET_BOOTUP_SLOT, &boot_slot);
		close(fd);
	}

	return boot_slot;
}
#else
static unsigned long get_bootup_slot(void)
{
	return 0;
}
#endif

#if defined(CONFIG_BOOT_SUPPORT_POPUP)
static int bootup_show_popup_from_part(const char *part)
{
	char devpath[64];
	int ret;

	ret = get_block_devpath(devpath, sizeof(devpath), part);
	if (ret >= 0)
		ret = mount(devpath, "/eromfs", "romfs", MS_RDONLY, NULL);

	if (ret >= 0) {
#if defined(CONFIG_BOOT_OSDLOGO)
		ret = osdlogo(2, ((char *[]){ "showlogo", "/eromfs/popup.bmp" }));
		if (ret != 0)
			ret = osdlogo(2, ((char *[]){ "showlogo", "/eromfs/popup.bmp.gz" }));
		if (ret == 0)
			return 0;
#endif

#if defined(CONFIG_BOOT_SHOWLOGO)
		ret = showlogo(2, ((char *[]){ "showlogo", "/eromfs/popup.hc" }));
		if (ret == 0) {
			wait_show_logo_finish_feed();
			return 0;
		}
#endif
		umount("/eromfs");
	}

	return ret;
}

static void bootup_show_popup(void)
{
	int ret;

	ret = bootup_show_popup_from_part("eromfs");
	if (ret == 0)
		return;

	ret = bootup_show_popup_from_part("eromfs2");
	if (ret == 0)
		return;

	ret = bootup_show_popup_from_part("eromfs3");
	if (ret == 0)
		return;
}
#endif

static void bootup_show_bootmedia(void)
{
	unsigned long feature = STANDBY_BOOTUP_SLOT_FEATURE(get_bootup_slot());
	char devpath[64];
	int ret;

	(void)feature;
	(void)ret;
	(void)devpath;

#if defined(CONFIG_BOOT_SHOWLOGO) && !defined(CONFIG_DISABLE_MOUNTPOINT)
	do {
		if (feature != STANDBY_BOOTUP_SLOT_FEATURE_LOGO_ON && feature != STANDBY_BOOTUP_SLOT_FEATURE_UNDEF)
			break;

		if (execute_from_ram != 0)
			break;

		ret = get_block_devpath(devpath, sizeof(devpath), "eromfs");
		if (ret >= 0)
			ret = mount(devpath, "/etc", "romfs", MS_RDONLY, NULL);

		if (ret >= 0) {
			struct stat sb;

			/* VF320 fast boot (2026-11-17): the logo loops on its own task from here
			 * on; the USB scan and the kernel load run in parallel (was: a blocking
			 * 3 s one-shot, then the scan). */
			if (!stat("/etc/boot_loop.264", &sb)) {
				showlogo_status_loop_start("/etc/boot_loop.264");
				ret = 0;
			} else {
				ret = -1;
			}
			if (ret < 0)
				ret = showlogo_raw_h264_silent("/etc/logo.264");
			if (ret < 0) {
				showlogo(2, ((char *[]){ "showlogo", "/etc/logo.hc" }));
				wait_show_logo();
			}
		}
	} while (0);
#endif

#if defined(CONFIG_BOOT_OSDLOGO) && !defined(CONFIG_DISABLE_MOUNTPOINT)
	do {

#if defined(CONFIG_BOOT_SHOWLOGO)
		if (feature != STANDBY_BOOTUP_SLOT_FEATURE_OSDLOGO_ON)
			break;
#else
		if (feature != STANDBY_BOOTUP_SLOT_FEATURE_OSDLOGO_ON && feature != STANDBY_BOOTUP_SLOT_FEATURE_UNDEF)
			break;
#endif

		if (execute_from_ram != 0)
			break;

		ret = get_block_devpath(devpath, sizeof(devpath), "logo");
		if (ret >= 0) {
			osdlogo(2, ((char *[]){ "showlogo", devpath }));
		}
	} while (0);
#endif
}

static void vf320_boot_status(const char *asset)
{
#if defined(CONFIG_BOOT_SHOWLOGO) && !defined(CONFIG_DISABLE_MOUNTPOINT)
	char path[64];

	if (!asset || execute_from_ram != 0)
		return;

	snprintf(path, sizeof(path), "/etc/%s", asset);
	showlogo_raw_h264_silent(path);
#else
	(void)asset;
#endif
}

#if defined(CONFIG_BOOT_HCRTOS) || \
	defined(CONFIG_BOOT_HCRTOS_OR_HCRTOS) ||  \
	defined(CONFIG_BOOT_HCRTOS_OR_HCLINUX_DUALCORE) || \
	defined(CONFIG_BOOT_HCLINUX_DUALCORE_OR_HCRTOS)
static void bootup_hcrtos(void)
{
	char devpath[64];
	int ret = get_block_devpath(devpath, sizeof(devpath), "firmware");
	printf("booting hcrtos firmware\r\n");
	if (ret >= 0) {
		showlogo_chime_async("/etc/logo.pcm");   /* into-OS chime */
		vf320_boot_status("boot_status_starting_hcrtos.264");
		reset_usb_mode();
		mtdloaduImage(2, ((char *[]){ "mtdloaduImage", devpath }));
		vf320_boot_status("boot_fadeout.264");
		/* VF320: blank the video plane + free the DIS backup frame + drain the
		 * chime BEFORE the jump, so no display/audio hw keeps writing bl-heap
		 * DRAM under the OS (this zero-scribble corrupted Linux slab). */
		showlogo_shutdown_for_os();
		if (bootm(NULL, 0, 1, ((char *[]){ "bootm" })))
			upgrade_force();
	}
}
#endif

#if defined(CONFIG_BOOT_HCLINUX_DUALCORE) || \
	defined(CONFIG_BOOT_HCRTOS_OR_HCLINUX_DUALCORE) || \
	defined(CONFIG_BOOT_HCLINUX_DUALCORE_OR_HCRTOS) || \
	defined(CONFIG_BOOT_HCLINUX_DUALCORE_OR_HCLINUX_DUALCORE)
static void bootup_hclinux_dualcore(void)
{
	char devpath[64];
	void *dtb = malloc(0x10000);
	char loadaddr[16] = { 0 };
	char dtbaddr[16] = { 0 };
	int ret;

	printf("booting hclinux dualcore firmware\r\n");

	sprintf(dtbaddr, "0x%08x", (unsigned int)dtb);
	REG8_WRITE(0xb880006b, 0x1);
	REG32_WRITE(0xb8800004, (uint32_t)dtb);

	ret = get_block_devpath(devpath, sizeof(devpath), "dtb");
	if (ret >= 0) {
		mtdloadraw(4, ((char *[]){ "mtdloadraw", dtbaddr, devpath, "0x10000" }));
		sysdata_update_dt(dtb);
		cache_flush(dtb, fdt_totalsize(dtb));
	}

	ret = get_block_devpath(devpath, sizeof(devpath), "avp");
	if (ret >= 0) {
		reset_usb_mode();
		mtdloaduImage(2, ((char *[]){ "mtdloaduImage", devpath }));
		if (bootm(NULL, 0, 1, ((char *[]){ "bootm" })))
			upgrade_force();

		if (REG8_READ(0xb880006b) != 0x2) {
			/* scpu boot fail */
			reset();
		}
	}

	ret = get_block_devpath(devpath, sizeof(devpath), "linux");
	if (ret >= 0) {
		mtdloaduImage(2, ((char *[]){ "mtdloaduImage", devpath }));
		sprintf(loadaddr, "0x%08lx", image_load_addr);
		if (bootm(NULL, 0, 4, ((char *[]){ "bootm", loadaddr, "-", dtbaddr })))
			upgrade_force();
	}
}

/*
 * VF320 USB dual-boot: boot HCLINUX (dualcore) from a FAT32 USB stick carrying
 * vmlinux.uImage (+ dtb.bin + avp.uImage at /media/<dev>/...). Returns (so the
 * caller falls back to bootup_hcrtos()) if no stick is found within the timeout
 * or bootm returns after a failed kernel attempt. This path never flashes;
 * bootm can still reset internally on decompression/jump failure (see below).
 */
static const char *const vf_media_candidates[] = {
	"sda1", "sda2", "sda3", "sda4",
	"sdb1", "sdb2", "sdc1", "sdc2",
	"mmcblk0p1", "mmcblk0p2",
};

static int vf_pair_on_media(char *out, int len, const char *media,
			    const char *filename, const char *dtbname)
{
	struct stat sb;
	char dtbpath[128];

	snprintf(out, len, "/media/%s/%s", media, filename);
	snprintf(dtbpath, sizeof(dtbpath), "/media/%s/%s", media, dtbname);
	if (!stat(out, &sb) && S_ISREG(sb.st_mode) &&
	    !stat(dtbpath, &sb) && S_ISREG(sb.st_mode))
		return 0;
	return -1;
}

/* VF320: locate <filename> at the root of ANY mounted USB/SD partition.
 * The firmware-upgrade check (upgrade_detect) auto-mounts the stick at
 * /media/sdaN BEFORE try_boot_hclinux_from_usb() registers usbsd_nt, so the
 * notifier-only check_dev_or_file() never sees that partition (nb_partitions
 * stays 0) and the Linux image is missed -> the bl falls through to HCRTOS.
 * Stat the conventional mountpoints directly so the image is found no matter
 * which code path mounted the stick. Require both files on the same partition;
 * an incomplete slot must never borrow a DTB from another partition. */
static int vf_find_on_media(char *out, int len, const char *filename,
			    const char *dtbname)
{
	int i;

	/* 1) partitions our own notifier captured (mounts after registration) */
	for (i = 0; i < usbsd_nt.nb_partitions; i++) {
		if (!usbsd_nt.dev[i])
			continue;
		if (!vf_pair_on_media(out, len, usbsd_nt.dev[i], filename, dtbname))
			return 0;
	}
	/* 2) conventional mountpoints (catches pre-registration auto-mounts) */
	for (i = 0; i < (int)(sizeof(vf_media_candidates) /
				     sizeof(vf_media_candidates[0])); i++) {
		if (!vf_pair_on_media(out, len, vf_media_candidates[i],
				      filename, dtbname))
			return 0;
	}
	return -1;
}

enum vf_usb_boot_choice {
	VF_USB_BOOT_CHOICE_NONE = -1,
	VF_USB_BOOT_CHOICE_AUTO,
	VF_USB_BOOT_CHOICE_HCRTOS,
	VF_USB_BOOT_CHOICE_PREVIOUS,
	VF_USB_BOOT_CHOICE_TRIAL,
};

#define VF320_USB_BOOT_CONTROL_MAX 16
#define VF320_UART_RECOVERY_TOKEN "hcrtos\n"

struct vf_uart_recovery_state {
	size_t matched;
	int discard_line;
};

/* Consume complete UART lines without blocking the USB scan.  A malformed or
 * partial line cannot select HCRTOS; after LF, the next line starts cleanly. */
static int vf_uart_requests_hcrtos(int fd, struct vf_uart_recovery_state *state)
{
	static const char token[] = VF320_UART_RECOVERY_TOKEN;
	char buf[16];
	ssize_t n;
	int i;

	if (fd < 0)
		return 0;
	n = read(fd, buf, sizeof(buf));
	if (n <= 0)
		return 0;
	for (i = 0; i < n; i++) {
		if (state->discard_line) {
			if (buf[i] == '\n')
				state->discard_line = 0;
			continue;
		}
		if (buf[i] != token[state->matched]) {
			state->matched = 0;
			state->discard_line = buf[i] != '\n';
			continue;
		}
		state->matched++;
		if (state->matched == sizeof(token) - 1) {
			state->matched = 0;
			return 1;
		}
	}
	return 0;
}

/* Read one deliberately tiny text control. Accept only an exact keyword with
 * no terminator, one LF, or one CRLF; malformed files preserve auto mode. */
static enum vf_usb_boot_choice vf_read_usb_boot_choice(const char *media)
{
	char path[128], buf[VF320_USB_BOOT_CONTROL_MAX];
	struct stat sb;
	size_t done = 0, text_len;
	int fd;

	snprintf(path, sizeof(path), "/media/%s/vf320.boot", media);
	if (stat(path, &sb) || !S_ISREG(sb.st_mode) || sb.st_size <= 0 ||
	    sb.st_size > VF320_USB_BOOT_CONTROL_MAX)
		return VF_USB_BOOT_CHOICE_NONE;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return VF_USB_BOOT_CHOICE_NONE;
	while (done < (size_t)sb.st_size) {
		ssize_t n = read(fd, buf + done, (size_t)sb.st_size - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(fd);
			return VF_USB_BOOT_CHOICE_NONE;
		}
		done += n;
	}
	close(fd);

	text_len = done;
	if (text_len >= 2 && buf[text_len - 2] == '\r' && buf[text_len - 1] == '\n')
		text_len -= 2;
	else if (text_len >= 1 && buf[text_len - 1] == '\n')
		text_len--;
	if (text_len == 4 && !memcmp(buf, "auto", 4))
		return VF_USB_BOOT_CHOICE_AUTO;
	if (text_len == 6 && !memcmp(buf, "hcrtos", 6))
		return VF_USB_BOOT_CHOICE_HCRTOS;
	if (text_len == 8 && !memcmp(buf, "previous", 8))
		return VF_USB_BOOT_CHOICE_PREVIOUS;
	if (text_len == 5 && !memcmp(buf, "trial", 5))
		return VF_USB_BOOT_CHOICE_TRIAL;
	return VF_USB_BOOT_CHOICE_NONE;
}

/* Arm the safe next boot before a one-shot Linux trial.  Marker existence is
 * fail-closed: even a partial file left by interrupted I/O selects HCRTOS. */
static int vf_arm_trial_hcrtos(const char *media)
{
	static const char value[] = "armed\n";
	char path[128], verify[sizeof(value)];
	size_t done = 0, checked = 0;
	int fd, n;

	snprintf(path, sizeof(path), "/media/%s/vf320.trial", media);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC, 0666);
	if (fd < 0)
		return -1;
	while (done < sizeof(value) - 1) {
		ssize_t n = write(fd, value + done, sizeof(value) - 1 - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			goto fail;
		done += n;
	}
	if (fsync(fd) < 0)
		goto fail;
	if (close(fd) < 0) {
		fd = -1;
		return -1;
	}
	fd = -1;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	while (checked < sizeof(value) - 1) {
		n = read(fd, verify + checked, sizeof(value) - 1 - checked);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			goto fail;
		checked += n;
	}
	n = read(fd, verify + checked, 1);
	if (n != 0 || memcmp(verify, value, sizeof(value) - 1))
		goto fail;
	if (close(fd) < 0)
		return -1;
	return 0;

fail:
	if (fd >= 0)
		close(fd);
	return -1;
}

static int vf_find_usb_trial_marker(char *media, int len)
{
	struct stat sb;
	char path[128];
	int i;

	for (i = 0; i < usbsd_nt.nb_partitions; i++) {
		if (!usbsd_nt.dev[i])
			continue;
		snprintf(path, sizeof(path), "/media/%s/vf320.trial", usbsd_nt.dev[i]);
		if (!stat(path, &sb)) {
			snprintf(media, len, "%s", usbsd_nt.dev[i]);
			return 0;
		}
	}
	for (i = 0; i < (int)(sizeof(vf_media_candidates) /
				     sizeof(vf_media_candidates[0])); i++) {
		snprintf(path, sizeof(path), "/media/%s/vf320.trial",
			 vf_media_candidates[i]);
		if (!stat(path, &sb)) {
			snprintf(media, len, "%s", vf_media_candidates[i]);
			return 0;
		}
	}
	return -1;
}

static int vf_find_usb_boot_choice(char *media, int len,
				   enum vf_usb_boot_choice *choice)
{
	int i;

	for (i = 0; i < usbsd_nt.nb_partitions; i++) {
		if (!usbsd_nt.dev[i])
			continue;
		*choice = vf_read_usb_boot_choice(usbsd_nt.dev[i]);
		if (*choice != VF_USB_BOOT_CHOICE_NONE) {
			snprintf(media, len, "%s", usbsd_nt.dev[i]);
			return 0;
		}
	}
	for (i = 0; i < (int)(sizeof(vf_media_candidates) /
				     sizeof(vf_media_candidates[0])); i++) {
		*choice = vf_read_usb_boot_choice(vf_media_candidates[i]);
		if (*choice != VF_USB_BOOT_CHOICE_NONE) {
			snprintf(media, len, "%s", vf_media_candidates[i]);
			return 0;
		}
	}
	return -1;
}

#define VF320_USB_DTB_MAX 0x10000

/* SDK libfdt only checks magic/version. Bound every header section before
 * sysdata_update_dt() or cache_flush() sees this externally supplied tree.
 * USB Linux uses dtc's v17 layout; older layouts have no size_dt_struct. */
static int vf_usb_dtb_header_ok(const void *dtb, size_t bytes)
{
	uint32_t total, off, size;
	uint32_t struct_start, struct_end, strings_start, strings_end, reserve_start;

	if (bytes < sizeof(struct fdt_header) || fdt_magic(dtb) != FDT_MAGIC ||
	    fdt_check_header(dtb) || fdt_version(dtb) != 17)
		return 0;
	total = fdt_totalsize(dtb);
	if (total < sizeof(struct fdt_header) || total > bytes)
		return 0;
	off = fdt_off_dt_struct(dtb);
	size = fdt_size_dt_struct(dtb);
	if (off < sizeof(struct fdt_header) || (off & 3) || off > total ||
	    size < 16 || size > total - off)
		return 0;
	struct_start = off;
	struct_end = off + size;
	off = fdt_off_dt_strings(dtb);
	size = fdt_size_dt_strings(dtb);
	if (off < sizeof(struct fdt_header) || off > total || size > total - off)
		return 0;
	strings_start = off;
	strings_end = off + size;
	if (size && struct_start < strings_end && strings_start < struct_end)
		return 0;
	off = fdt_off_mem_rsvmap(dtb);
	if (off < sizeof(struct fdt_header) || (off & 7) || off > total ||
	    sizeof(struct fdt_reserve_entry) > total - off)
		return 0;
	reserve_start = off;
	/* Require a bounded reservation terminator, including for an empty map. */
	while (sizeof(struct fdt_reserve_entry) <= total - off) {
		const struct fdt_reserve_entry *entry = (const void *)((const char *)dtb + off);
		off += sizeof(*entry);
		if ((reserve_start < struct_end && struct_start < off) ||
		    (strings_start != strings_end && reserve_start < strings_end && strings_start < off))
			return 0;
		if (!entry->address && !entry->size)
			return 1;
	}
	return 0;
}

static int vf_load_usb_dtb(const char *path, void *dtb)
{
	struct stat sb;
	size_t done = 0;
	int fd;

	if (stat(path, &sb) || !S_ISREG(sb.st_mode) ||
	    sb.st_size < (off_t)sizeof(struct fdt_header) ||
	    sb.st_size > VF320_USB_DTB_MAX)
		return -1;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	while (done < (size_t)sb.st_size) {
		ssize_t n = read(fd, (char *)dtb + done, (size_t)sb.st_size - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(fd);
			return -1;
		}
		done += n;
	}
	close(fd);
	if (!vf_usb_dtb_header_ok(dtb, done))
		return -1;
	sysdata_update_dt(dtb);
	cache_flush(dtb, fdt_totalsize(dtb));
	return 0;
}

/* VF320: the LCD backlight ENABLE is the AC6955F BT-chip PC7 GPIO. HCRTOS asserts
 * it at runtime (bluetooth_set_gpio_backlight); the dual-boot Linux path has no BT
 * stack so the panel stays dark. Replicate the bl's proven uart1 setup and write the
 * exact AC6955F frame to set PC7=1 (cmd 0xC6, value 1) before booting Linux.
 * Frame: AC69 | frame_len=10 | frame_id=0 | cmd 0xC6 | cmd_len 1 | val 1 | cksum 0x01E7. */
static void vf320_bt_backlight_on(void)
{
	static const unsigned char pkt[10] = {
		0xAC, 0x69, 0x0A, 0x00, 0x00, 0xC6, 0x01, 0x01, 0xE7, 0x01
	};
	struct sci_setting set;
	int fd, w = -1, i;
	fd = open("/dev/uart1", O_RDWR);
	printf("VF320-BL: backlight open(/dev/uart1)=%d\r\n", fd);
	if (fd < 0)
		return;
	set.bits_mode = bits_mode_default;
	set.parity_mode = PARITY_NONE;
	ioctl(fd, SCIIOC_SET_BAUD_RATE_115200, NULL);
	ioctl(fd, SCIIOC_SET_SETTING, &set);
	usleep(200000);   /* let the AC6955F uart/chip settle before commands */
	for (i = 0; i < 3; i++) {
		w = write(fd, pkt, sizeof(pkt));
		usleep(100000);
	}
	printf("VF320-BL: backlight PC7=1 wrote=%d (x3)\r\n", w);
	close(fd);
}

/* VF320 reverse-engineering aid: dump memory / register ranges requested on the
 * stick while the loader's own H.264 status clip is playing (video plane and
 * decoder live).  VFBOOT:/vf320.dump holds lines "<hex phys addr> <hex length>";
 * the answer goes to vf320.dump.out as records "VFD1", u32 addr, u32 len, data.
 * One shot: nothing is read unless the output file could be created first, so a
 * range that hangs the bus cannot hang every following boot.  Reads only. */
#define VF320_DUMP_MAX_TOTAL	(24u * 1024 * 1024)
#define VF320_DUMP_CHUNK	0x10000u
static int vf320_stick_dump(const char *media)
{
	char req[96], out[96], text[1024];
	uint32_t total = 0, hdr[3];
	struct stat sb;
	uint32_t *buf;
	char *p, *e;
	int fd, ofd, n, ranges = 0;

	snprintf(req, sizeof(req), "/media/%s/vf320.dump", media);
	if (stat(req, &sb) || !S_ISREG(sb.st_mode))
		return -ENOENT;
	snprintf(out, sizeof(out), "/media/%s/vf320.dump.out", media);
	ofd = open(out, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC, 0666);
	if (ofd < 0) {
		printf("VF320 dump: %s exists, request already served\r\n", out);
		return 1;
	}
	fsync(ofd);
	fd = open(req, O_RDONLY);
	n = fd >= 0 ? read(fd, text, sizeof(text) - 1) : -1;
	if (fd >= 0)
		close(fd);
	buf = malloc(VF320_DUMP_CHUNK);
	if (n <= 0 || !buf) {
		close(ofd);
		free(buf);
		return 1;
	}
	text[n] = 0;
	for (p = text; *p; ) {
		uint32_t addr = strtoul(p, &e, 16), len, done;

		if (e == p)
			break;
		p = e;
		len = strtoul(p, &e, 16);
		if (e == p)
			break;
		p = e;
		while (*p == '\r' || *p == '\n' || *p == ' ')
			p++;
		addr &= ~3u;
		len = (len + 3) & ~3u;
		if (!len || addr >= 0x20000000u || len > VF320_DUMP_MAX_TOTAL - total)
			continue;
		printf("VF320 dump: 0x%08lx + 0x%lx\r\n", (unsigned long)addr, (unsigned long)len);
		hdr[0] = 0x31444656;	/* "VFD1" */
		hdr[1] = addr;
		hdr[2] = len;
		write(ofd, hdr, sizeof(hdr));
		for (done = 0; done < len; ) {
			uint32_t part = len - done < VF320_DUMP_CHUNK ? len - done : VF320_DUMP_CHUNK, i;
			volatile uint32_t *src = (volatile uint32_t *)(0xa0000000u | (addr + done));

			for (i = 0; i < part / 4; i++)	/* uncached: what the hardware sees */
				buf[i] = src[i];
			if (write(ofd, buf, part) != (ssize_t)part)
				break;
			done += part;
		}
		total += len;
		ranges++;
	}
	fsync(ofd);
	close(ofd);
	free(buf);
	printf("VF320 dump: %d ranges, %lu bytes -> %s\r\n", ranges, (unsigned long)total, out);
	return 0;
}

/* VF320 2611171204: VFBOOT:/vf320.preview-update = show the update screen for ~5 s over the boot
 * logo, then boot on as usual. A real update's screen is drawn by the loader installed at that
 * time, so this is how a freshly flashed loader's screen is checked. One shot: the marker is
 * removed before the screen goes up. Nothing is flashed. */
#define VF320_PREVIEW_MS	5000
static int vf320_stick_preview_update(const char *media)
{
	char path[96];
	struct stat sb;

	snprintf(path, sizeof(path), "/media/%s/vf320.preview-update", media);
	if (stat(path, &sb))
		return -ENOENT;
	if (unlink(path))
		printf("VF320: cannot remove %s (shown again next boot)\r\n", path);
	printf("VF320: %s -> update screen preview, %d ms, nothing flashed\r\n", path, VF320_PREVIEW_MS);
	upgrade_progress_preview(VF320_PREVIEW_MS);
	return 0;
}

/* VF320 (2026-11-17): VFBOOT:/vf320.loader = "OmniBoot <version> · DDR3-<MHz>", rewritten only
 * when it differs; Linux copies it to /etc/luxmips/loader for the menu. The version is the
 * HCFOTA package version this build is packaged as; the DDR speed is read back from the boot
 * partition itself (CRC32 of its DDR init area 0x100..0x3000 against the vendor
 * hc16xx_ddr3_128M_*MHz.abs blobs), so a repackaged region can never mislabel itself. */
#define VF320_LOADER_VERSION 2611231902UL	/* = the HCFOTA package version of this build */
static const struct { uint32_t crc; const char *mhz; } vf_ddr_sig[] = {
	{ 0x7d060e1fu, "600" }, { 0xac217884u, "800" }, { 0xb7349d2cu, "1066" },
	{ 0x27a9745au, "1200" }, { 0x670db6dfu, "1333" }, { 0x9ebc1188u, "1600" },
};

static const char *vf320_ddr_mhz(void)
{
	char devpath[64];
	const char *mhz = "?";
	uint8_t *buf;
	int fd, i;

	if (get_block_devpath(devpath, sizeof(devpath), "boot") < 0)
		return mhz;
	buf = malloc(0x3000);
	if (!buf)
		return mhz;
	fd = open(devpath, O_RDONLY);
	if (fd >= 0) {
		if (read(fd, buf, 0x3000) == 0x3000) {
			uint32_t c = crc32(0, buf + 0x100, 0x3000 - 0x100);
			for (i = 0; i < (int)(sizeof(vf_ddr_sig) / sizeof(vf_ddr_sig[0])); i++)
				if (vf_ddr_sig[i].crc == c)
					mhz = vf_ddr_sig[i].mhz;
		}
		close(fd);
	}
	free(buf);
	return mhz;
}

static void vf320_loader_stamp(const char *media)
{
	char path[96], want[80], have[80];
	int fd, n, len;

	len = snprintf(want, sizeof(want), "OmniBoot %lu \xc2\xb7 DDR3-%s\n",
		       (unsigned long)VF320_LOADER_VERSION, vf320_ddr_mhz());
	snprintf(path, sizeof(path), "%s/vf320.loader", media);
	fd = open(path, O_RDONLY);
	if (fd >= 0) {
		n = read(fd, have, sizeof(have));
		close(fd);
		if (n == len && !memcmp(have, want, len))
			return;
	}
	unlink(path);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (fd < 0)
		return;
	n = write(fd, want, len);
	fsync(fd);
	close(fd);
	printf("VF320: %s <- %.*s (%d)\r\n", path, len - 1, want, n);
}

/* The UART "hcrtos" override is read during the scan: keep that window at least this long
 * even when the stick is found at once (it mounts ~0.3 s after the scan starts). */
#define VF320_UART_MIN_WINDOW_MS 1000

static int try_boot_hclinux_from_usb(void)
{
	char vmpath[128], dtbpath[128], avppath[128], media[64], control_media[64];
	static const char *const kernels[] = { "vmlinux.uImage", "vmlinux.uImage.prev" };
	static const char *const dtbs[] = { "dtb.bin", "dtb_prev.bin" };
	enum vf_usb_boot_choice choice;
	struct stat sb;
	unsigned char old_flag;
	uint32_t old_dtb;
	int slot, first_slot = 0, avp_started = 0, force_hcrtos = 0, uart_fd;
	int arm_trial = 0, fota_checked = 0, dump_checked = 0, preview_checked = 0, fota, i;
	char trial_media[64] = { 0 };
	struct vf_uart_recovery_state uart_state = { 0 };
	void *dtb;
	char loadaddr[16] = { 0 };
	char dtbaddr[2 * sizeof(unsigned long) + 3] = { 0 };
	/* The real fix for the boot "freeze": the "checking USB" status now ANIMATES
	 * on a side task while we poll, so the logo never freezes (the freeze was the
	 * held last-frame during this wait, NOT the wait length). With the animation
	 * running we can afford a proper 4s window for a stick to enumerate+mount. */
	TickType_t xTicksToWait = pdMS_TO_TICKS(5000);	/* only the no-stick (HCRTOS) path waits this long */
	TickType_t scan_start;
	TimeOut_t xTimeOut;
	int found = 0;

	showlogo_status_loop_start("/etc/boot_status_check_usb.264");

	/* bring up USB host + the auto-mount notifier (mounts at /media/sdaN) */
	sys_register_notify((struct notifier_block *)&usbsd_nt);
	module_init("all");
	uart_fd = open("/dev/uart0", O_RDONLY | O_NONBLOCK);

	vf320_ultra_log_boot_stage("usb-scan-start");

	scan_start = xTaskGetTickCount();
	vTaskSetTimeOutState(&xTimeOut);
	while (xTaskCheckForTimeOut(&xTimeOut, &xTicksToWait) == pdFALSE) {
		/* A legacy HCFOTA.bin on the stick is flashed from the mount notifier:
		 * never start an OS under it. */
		while (vf320_upgrade_busy == VF320_FLASH_WRITER)
			usleep(100000);
		/* One-shot update staged by Linux ("vf-boot fota"); resets on success.
		 * Looked at once per boot, on the first partition that carries a request. */
		fota = -ENOENT;
		for (i = 0; !fota_checked && i < (int)(sizeof(vf_media_candidates) /
						       sizeof(vf_media_candidates[0])); i++) {
			fota = vf320_stick_fota(vf_media_candidates[i]);
			if (fota == -EINPROGRESS)
				break;
			if (fota != -ENOENT)
				fota_checked = 1;
		}
		if (fota == -EINPROGRESS) {
			/* another writer took the flash first (a legacy HCFOTA.bin, also a stale one
			 * its version check refuses): once it is done (it resets on success) look at
			 * the request again, in this boot and in a fresh scan window */
			while (vf320_upgrade_busy == VF320_FLASH_WRITER)
				usleep(100000);
			vTaskSetTimeOutState(&xTimeOut);
			xTicksToWait = pdMS_TO_TICKS(5000);
			continue;
		}
		for (i = 0; !dump_checked && i < (int)(sizeof(vf_media_candidates) /
						       sizeof(vf_media_candidates[0])); i++) {
			if (vf320_stick_dump(vf_media_candidates[i]) != -ENOENT)
				dump_checked = 1;
		}
		for (i = 0; !preview_checked && i < (int)(sizeof(vf_media_candidates) /
							  sizeof(vf_media_candidates[0])); i++) {
			if (vf320_stick_preview_update(vf_media_candidates[i]) != -ENOENT) {
				preview_checked = 1;
				/* the preview used up the scan window: give the scan a fresh one */
				vTaskSetTimeOutState(&xTimeOut);
				xTicksToWait = pdMS_TO_TICKS(5000);
			}
		}
		if (vf_uart_requests_hcrtos(uart_fd, &uart_state)) {
			printf("VF320: UART requests HCRTOS\r\n");
			force_hcrtos = 1;
			break;
		}
		if (!vf_find_usb_trial_marker(control_media, sizeof(control_media))) {
			printf("VF320: /media/%s/vf320.trial forces HCRTOS\r\n",
			       control_media);
			force_hcrtos = 1;
			break;
		}
		choice = VF_USB_BOOT_CHOICE_NONE;
		if (!vf_find_usb_boot_choice(control_media, sizeof(control_media), &choice) &&
		    choice == VF_USB_BOOT_CHOICE_HCRTOS) {
			printf("VF320: /media/%s/vf320.boot requests HCRTOS\r\n",
			       control_media);
			force_hcrtos = 1;
			break;
		}
		if (choice == VF_USB_BOOT_CHOICE_PREVIOUS) {
			if (!vf_pair_on_media(vmpath, sizeof(vmpath), control_media,
					      kernels[1], dtbs[1])) {
				first_slot = 1;
				found = 1;
				arm_trial = 0;
			}
		} else if (choice == VF_USB_BOOT_CHOICE_TRIAL) {
			if (!vf_pair_on_media(vmpath, sizeof(vmpath), control_media,
					      kernels[0], dtbs[0])) {
				first_slot = 0;
				found = 1;
				arm_trial = 1;
				snprintf(trial_media, sizeof(trial_media), "%s", control_media);
			}
		} else if (!vf_find_on_media(vmpath, sizeof(vmpath), kernels[0], dtbs[0]) ||
			   !vf_find_on_media(vmpath, sizeof(vmpath), kernels[1], dtbs[1])) {
			first_slot = 0;
			found = 1;
			arm_trial = 0;
		}
		/* VF320 fast boot: go as soon as the stick is there (the fota/dump checks above
		 * already ran on it); was: always the full scan window. */
		if (found && (xTaskGetTickCount() - scan_start) >= pdMS_TO_TICKS(VF320_UART_MIN_WINDOW_MS))
			break;
		found = 0;
		usleep(100000);
	}
	if (uart_fd >= 0)
		close(uart_fd);
	/* VF320: an OS comes next (Linux below, or HCRTOS after the return): no update may write
	 * flash under it. Wait for one that is still writing (it resets on success), then hold
	 * the flash through the hand-over; upgrade_force() gives it back for the recovery path. */
	vf320_upgrade_hold_for_os();
	if (!force_hcrtos && found && arm_trial && vf_arm_trial_hcrtos(trial_media)) {
		printf("VF320: trial arm failed -> HCRTOS\r\n");
		force_hcrtos = 1;
	}
	if (force_hcrtos || !found) {
		showlogo_status_loop_stop();   /* cut the animation + release the decoder */
		return 0; /* no Linux stick -> HCRTOS */
	}

	/* caught a stick: the logo keeps looping while the kernel loads */
	printf("VF320: hclinux USB stick found (%s) -> booting Linux\r\n", vmpath);
	vf320_ultra_log_boot_stage("stick-found");

	/* Keep both attempts and the optional AVP on this selected partition. */
	snprintf(media, sizeof(media), "%.*s", (int)(strrchr(vmpath, '/') - vmpath), vmpath);
	vf320_loader_stamp(media);
	/* chime decision (VFBOOT:/vf320.chime) on this task, which owns the stick; then the
	 * AC6955F backlight frames and the chime run on one side task (same UART, serial) */
	/* a playing chime's amp bring-up sends the backlight frame (C6=1) itself; the separate
	 * backlight frames (0.6 s) only when muted */
	showlogo_chime_async_prepared("/etc/logo.pcm",
				      showlogo_chime_prepare() > 0 ? NULL : vf320_bt_backlight_on);
	dtb = malloc(VF320_USB_DTB_MAX);
	if (!dtb) {
		printf("VF320: no memory for the DTB -> fallback HCRTOS\r\n");
		showlogo_status_loop_stop();	/* the HCRTOS path feeds its own clips to the decoder */
		return 0;
	}
	snprintf(dtbaddr, sizeof(dtbaddr), "0x%08lx", (unsigned long)dtb);
	old_flag = REG8_READ(0xb880006b);
	old_dtb = REG32_READ(0xb8800004);

	for (slot = first_slot; slot < 2; slot++) {
		snprintf(vmpath, sizeof(vmpath), "%s/%s", media, kernels[slot]);
		snprintf(dtbpath, sizeof(dtbpath), "%s/%s", media, dtbs[slot]);
		if (stat(vmpath, &sb) || !S_ISREG(sb.st_mode))
			continue;
		/* Missing/invalid dtb_prev.bin skips the previous slot. Never reuse
		 * the current tree with a previous kernel, even on this partition. */
		if (vf_load_usb_dtb(dtbpath, dtb)) {
			printf("VF320: %s missing/invalid -> skip %s\r\n", dtbpath, kernels[slot]);
			continue;
		}
		REG8_WRITE(0xb880006b, 0x1);
		REG32_WRITE(0xb8800004, (uint32_t)dtb);

		/* AVP is shared by the two slots and optional for mainline Linux.
		 * Once started it may retain the DTB pointer until the OS handoff. */
		snprintf(avppath, sizeof(avppath), "%s/avp.uImage", media);
		if (!avp_started && !stat(avppath, &sb) && S_ISREG(sb.st_mode)) {
			reset_usb_mode();
			if (!mtdloaduImage(2, ((char *[]){ "mtdloaduImage", avppath }))) {
				avp_started = 1;
				bootm(NULL, 0, 1, ((char *[]){ "bootm" }));
				if (REG8_READ(0xb880006b) != 0x2)
					printf("VF320: avp(scpu) did not ack 0xb880006b, continuing\r\n");
			}
		}

		printf("VF320: trying %s + %s\r\n", vmpath, dtbpath);
		if (mtdloaduImage(2, ((char *[]){ "mtdloaduImage", vmpath }))) {
			printf("VF320: %s load failed\r\n", kernels[slot]);
			continue;
		}
		sprintf(loadaddr, "0x%08lx", image_load_addr);
		vf320_ultra_log_boot_stage("kernel-loaded");
		/* Keep the loop on screen until the chime ends naturally, then play the 0.72 s
		 * fade-out to black so OmniBoot hands Linux a clean black video plane. */
		showlogo_chime_wait(4500);
		showlogo_chime_fade_out(0, 0);
		if (showlogo_status_loop_running()) {
			showlogo_status_loop_stop();		/* cut the loop cleanly */
			vf320_boot_status("boot_fadeout.264");	/* 0.72 s smooth fade to black */
		}
		/* VF320: keep DIS output alive for Linux fb; stop only BL AV DMA users. */
		showlogo_shutdown_for_linux();
		vf320_ultra_log_linux_handoff(image_load_addr, (uint32_t)dtb);
		bootm(NULL, 0, 4, ((char *[]){ "bootm", loadaddr, "-", dtbaddr }));
		printf("VF320: %s bootm returned (failed)\r\n", kernels[slot]);
	}

	/* Returned load/CRC/bootm failures reach the next pair, then HCRTOS.
	 * bootm may reset internally on decompression failure or a returned kernel;
	 * those failures cannot reach this rollback code (pull stick -> HCRTOS).
	 * Do not free a DTB possibly still referenced by the optional AVP core. */
	if (!avp_started) {
		REG8_WRITE(0xb880006b, old_flag);
		REG32_WRITE(0xb8800004, old_dtb);
		free(dtb);
	}
	printf("VF320: hclinux boot failed -> fallback HCRTOS\r\n");
	/* when no attempt got as far as the hand-off (missing/invalid DTB, kernel load failure)
	 * the loop is still feeding the decoder: cut it before the HCRTOS path plays its clips */
	showlogo_status_loop_stop();
	return 0;
}
#endif

#if defined(CONFIG_BOOT_HCLINUX_SINGLECORE)
static void bootup_hclinux_singlecore(void)
{
	char devpath[64];
	void *dtb = malloc(0x10000);
	char loadaddr[16] = { 0 };
	char dtbaddr[16] = { 0 };

	sprintf(dtbaddr, "0x%08x", (unsigned int)dtb);
	ret = get_block_devpath(devpath, sizeof(devpath), "dtb");
	if (ret >= 0) {
		mtdloadraw(4, ((char *[]){ "mtdloadraw", dtbaddr, devpath, "0x10000" }));
		sysdata_update_dt(dtb);
		cache_flush(dtb, fdt_totalsize(dtb));
	}

	ret = get_block_devpath(devpath, sizeof(devpath), "linux");
	if (ret >= 0) {
		reset_usb_mode();
		mtdloaduImage(2, ((char *[]){ "mtdloaduImage", devpath }));
		sprintf(loadaddr, "0x%08lx", image_load_addr);
		if (bootm(NULL, 0, 4, ((char *[]){ "bootm", loadaddr, "-", dtbaddr })))
			upgrade_force();
	}
}
#endif

static void app_main(void *pvParameters)
{
	int ret;
	bool is_mmc = 0;
	char devpath[64];
	char *excludes[] = {
		/* mmc/sd support */
		"hc15_mmc_device",
		"hcmmc_device",
		/* usb support */
		"usb",
		"musb_driver",
		"hc16xx_driver",
		"hcdisk_driver",
		"usb_storage_driver",
		/* usb gadget support */
		"mass_storage",
		/* usb host support */
		"usb_core",
		};

	boot_mode_setup();

	hc_clk_disable_all();

	set_gpio_def_st();

	assert(module_init2("all", 9, excludes) == 0);
	printf("time to boot: %ld\r\n", time_to_boot);

	/* Set default time zone is GMT+8 */
	setenv("TZ", CONFIG_APP_TIMEZONE, 1);
	tzset();

	upgrade_detect(&execute_from_ram);

#if defined(CONFIG_BOOT_STANDBY)
	boot_enter_standby(1, ((char *[]){ "standby" }));
#endif

#if defined(CONFIG_BOOT_PQ_START)
	open_pq_start(1, ((char *[]){ "pq_start" }));
#endif

#if defined(CONFIG_BOOT_LCD)
	open_boot_lcd_init(1,((char *[]){"boot_lcd"}));
#endif

#if defined(CONFIG_BOOT_BACKLIGHT)
	open_lcd_backlight(1,((char *[]){"backlight"}));
#endif

	bootup_show_bootmedia();

#if defined(CONFIG_BOOT_HCRTOS)
	bootup_hcrtos();
#elif defined(CONFIG_BOOT_HCLINUX_DUALCORE)
	bootup_hclinux_dualcore();
#elif defined(CONFIG_BOOT_HCLINUX_SINGLECORE)
	bootup_hclinux_singlecore();
#elif defined(CONFIG_BOOT_HCRTOS_OR_HCRTOS)
#error "Not support yet"
#elif defined(CONFIG_BOOT_HCRTOS_OR_HCLINUX_DUALCORE)
	/* VF320: boot Linux from a USB stick if present (vmlinux.uImage on a FAT32
	 * stick). try_boot_hclinux_from_usb() returns ONLY if no stick is found or
	 * Linux fails to boot -> we then fall through to the proven HCRTOS firmware
	 * on the main flash. Pull the stick to force HCRTOS. */
	try_boot_hclinux_from_usb();
	bootup_hcrtos();
	/* VF320: no OS started; the console comes up, a stick's HCFOTA.bin may write again */
	vf320_upgrade_release_os_hold();
#elif defined(CONFIG_BOOT_HCLINUX_DUALCORE_OR_HCRTOS)
#error "Not support yet"
#elif defined(CONFIG_BOOT_HCLINUX_DUALCORE_OR_HCLINUX_DUALCORE)
#error "Not support yet"
#endif

	assert(module_init("all") == 0);

	console_init();
	/* Console loop */
	console_start();

	/* Program should not run to here. */
	for (;;);

	/* Delete current thread. */
	vTaskDelete(NULL);
}
