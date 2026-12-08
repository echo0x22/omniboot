#include <generated/br2_autoconf.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <kernel/types.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <kernel/module.h>
#include <kernel/lib/console.h>
#include <hcuapi/sys-blocking-notify.h>
#include <hcfota.h>
#include <kernel/completion.h>
#include <kernel/notify.h>
#include <linux/notifier.h>
#include <hcuapi/persistentmem.h>
#include <hcuapi/input.h>
#include <poll.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/lib/libfdt/libfdt.h>
#include <nuttx/drivers/ramdisk.h>
#include <fsutils/mkfatfs.h>
#include <kernel/drivers/hcusb.h>
#include <sys/mount.h>
#include <hcuapi/mmz.h>
#include <upgrade.h>
#include <sys/types.h>
#include <sys/time.h>
#include <nuttx/mtd/mtd.h>
#include <showlogo.h>
#include <dirent.h>
#include <kernel/elog.h>
#include <hcuapi/standby.h>
#include <string.h>
#include <kernel/lib/crc32.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define max(a, b) ({\
		typeof(a) _a = a;\
		typeof(b) _b = b;\
		_a > _b ? _a : _b; })

#define min(a, b) ({\
		typeof(a) _a = a;\
		typeof(b) _b = b;\
		_a < _b ? _a : _b; })

static struct completion hcfota_ready;
static struct completion udisk_connect_ready;
static struct completion upgrade_done;
static struct completion mmc_ready;
static unsigned int g_upgrade_mode;
static int do_hcfota_upgrade(unsigned int ota_mode);
static int prepare_ramdisk(void);
static void free_ramdisk(void);

static int boot_is_startup_from_external_partitions(void)
{
	int np = -1;
	u32 npart = 0;
	u32 i = 1;

	np = fdt_get_node_offset_by_path("/hcrtos/external_partitions");
	if (np < 0)
		return 0;

	fdt_get_property_u_32_index(np, "part-num", 0, &npart);
	for (i = 1; i <= npart; i++) {
		char strbuf[128];
		const char *partname = NULL;

		memset(strbuf, 0, sizeof(strbuf));
		snprintf(strbuf, sizeof(strbuf), "part%d-label", i);
		fdt_get_property_string_index(np, strbuf, 0, &partname);
		if (partname == NULL)
			continue;
		if (!strncmp(partname, "romfs", max(strlen(partname), strlen("romfs"))))
			return 1;
		else if (!strncmp(partname, "firmware", max(strlen(partname), strlen("firmware"))))
			return 1;
		else if (!strncmp(partname, "dtb", max(strlen(partname), strlen("dtb"))))
			return 1;
		else if (!strncmp(partname, "avp", max(strlen(partname), strlen("avp"))))
			return 1;
		else if (!strncmp(partname, "linux", max(strlen(partname), strlen("linux"))))
			return 1;
	}

	return 0;
}

static char wait_any_key_pressed(char *tip)
{
#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBDEVICE)
	char buf = '\0';
	struct pollfd pfd = { 0 };
	int wait_timeout = CONFIG_BOOT_USBD_UPGRADE_REQUEST_TIME;

	pfd.fd = STDIN_FILENO;
	pfd.events = POLLIN | POLLRDNORM;

	do {
		printf("%s.....%d\n",tip, wait_timeout);
		wait_timeout--;
		if (wait_timeout >= 0) {
			if (poll(&pfd, 1, 1000) > 0) {
				read(STDIN_FILENO, &buf, 1);
				return buf;
			}
		} else {
			if (poll(&pfd, 1, 0) > 0) {
				read(STDIN_FILENO, &buf, 1);
				return buf;
			}
		}
	} while (wait_timeout >= 0);
#endif
	return (char)0;
}

#if 0
static int upgrade_detect_key(void)
{
#define MAX_UPGRADE_KEY_NUMBER 10
#define MAX_INPUT_EVENTS 5
#define UPGRADE_KEY_SAMPLE_TIMES 5
	int fds[MAX_INPUT_EVENTS] = { 0 };
	int key_value[MAX_UPGRADE_KEY_NUMBER];
	struct input_event t = {0};
	u32 nkeys = 0;
	int i, np, nfd = 0, detect = 0;
	int retry_ms = 300;

	nkeys = 0;
	for (i = 0; i < MAX_UPGRADE_KEY_NUMBER; i++)
		key_value[i] = -1;

	do {
		np = fdt_get_node_offset_by_path("/hcrtos/hcfota-upgrade");
		if (np < 0)
			break;
		const char *status = NULL;
		if (!fdt_get_property_string_index(np, "status", 0, &status) && !strcmp(status, "disabled"))
			break;
		if (fdt_get_property_data_by_name(np, "key", &nkeys) == NULL)
			nkeys = 0;
		nkeys >>= 2;
		if (nkeys == 0)
			break;
		nkeys = min((int)nkeys, MAX_UPGRADE_KEY_NUMBER);
		for (i = 0; i < (int)nkeys; i++) {
			fdt_get_property_u_32_index(np, "key", i, &key_value[i]);
		}
	} while (0);

	if (nkeys == 0)
		return 0;

	for (i = 0; i < MAX_INPUT_EVENTS; i++) {
		char path[64];
		int fd;
		memset(path, 0, sizeof(path));
		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		fds[nfd++] = fd;
	}

	if (nfd == 0)
		return 0;

	for (i = 0; i < nfd; i++) {
		if (read(fds[i], &t, sizeof(t)) != sizeof(t))
			continue;
		if (t.type != EV_KEY || !t.value)
			continue;

		for (int j = 0; j < (int)nkeys; j++) {
			if (t.code == key_value[j]) {
				detect++;
				break;
			}
		}
	}

	if (detect == 0)
		return 0;

	while (retry_ms-- && detect != UPGRADE_KEY_SAMPLE_TIMES) {
		for (i = 0; i < nfd; i++) {
			if (read(fds[i], &t, sizeof(t)) != sizeof(t))
				continue;
			if (t.type != EV_KEY || !t.value)
				continue;

			for (int j = 0; j < (int)nkeys; j++) {
				if (t.code == key_value[j]) {
					detect++;
					break;
				}
			}
			if (detect == UPGRADE_KEY_SAMPLE_TIMES)
				break;
		}

		usleep(1000);
	}

	for (i = 0; i < nfd; i++)
		close(fds[i]);

	return detect == UPGRADE_KEY_SAMPLE_TIMES ? 1 : 0;
}
#else
#define UPGRADE_KEY_MAX_NUMBER 10
#define UPGRADE_KEY_MAX_INPUT_EVENTS 5
#define UPGRADE_KEY_REPEAT_LONG_KEY_TIME 5

/*
 * if no key press is detected, then exit
 * if upgrade key is detected, press and hold the key for 5 seconds
 */
int upgrade_detect_key(void)
{
    int fds[UPGRADE_KEY_MAX_INPUT_EVENTS] = { 0 };
    int key_value[UPGRADE_KEY_MAX_NUMBER] = { 0 };
    int key_code = 0;
    struct input_event t = {0};
    u32 nkeys = 0;
    int i, np, nfd = 0, detect = 0;
    int retry_ms = 300;
    struct timeval time_now = {0};
    double start_time = 0;
    double cur_time = 0;
    int res = 0;

    /* key init */
    nkeys = 0;
    for (i = 0; i < UPGRADE_KEY_MAX_NUMBER; i++)
        key_value[i] = -1;

    do {
        np = fdt_get_node_offset_by_path("/hcrtos/hcfota-upgrade");
        if (np < 0)
            break;
        const char *status = NULL;
        if (!fdt_get_property_string_index(np, "status", 0, &status) && !strcmp(status, "disabled"))
            break;
        if (fdt_get_property_data_by_name(np, "key", &nkeys) == NULL &&
            fdt_get_property_data_by_name(np, "adc_key", &nkeys) == NULL)
            nkeys = 0;
        nkeys >>= 2;
        if (nkeys == 0)
            break;
        nkeys = min((int)nkeys, UPGRADE_KEY_MAX_NUMBER);
        for (i = 0; i < (int)nkeys; i++) {
            if (fdt_get_property_u_32_index(np, "key", i, &key_value[i]))
                fdt_get_property_u_32_index(np, "adc_key", i, &key_value[i]);
        }
    } while (0);

    if (nkeys == 0)
        return 0;

    for (i = 0; i < UPGRADE_KEY_MAX_INPUT_EVENTS; i++) {
        char path[64];
        int fd;
        memset(path, 0, sizeof(path));
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        fds[nfd++] = fd;
    }

	if (nfd == 0)
		return 0;

    /* try to read upgrade key */
    for (i = 0; i < nfd; i++) {
        if (read(fds[i], &t, sizeof(t)) != sizeof(t))
            continue;

        if (t.type == EV_SYN || !t.value){
            continue;
        }

        /* get key_code, long key's code in t.value */
        if(t.type == EV_KEY){
            key_code = t.code;
        }else if(t.type == EV_MSC){
            key_code = t.value;
        }else{
            key_code = -2;  /* key_value defaut is -1 */
        }

        for (int j = 0; j < (int)nkeys; j++) {
            if (key_code == key_value[j]) {
                detect = 1;

                gettimeofday(&time_now, NULL);
                start_time = time_now.tv_sec;

                printf("t.code=%u, t.type=%u, t.value=%ld, start_time(%llu, %lu)\n",
                        t.code, t.type, t.value, time_now.tv_sec, time_now.tv_usec);

                break;
            }
        }
	}

    /* if no key press is detected, then return */
    if (detect == 0){
        return 0;
    }else{
    /* check is long key? */
        detect = 0;
    }

    /* if upgrade key is detected, press and hold the key for 5 seconds */
    while (1) {
        for (i = 0; i < nfd; i++) {
            if (read(fds[i], &t, sizeof(t)) != sizeof(t)){
                gettimeofday(&time_now, NULL);
                cur_time = time_now.tv_sec;
                if((cur_time - start_time) >= UPGRADE_KEY_REPEAT_LONG_KEY_TIME){
                    printf("wait upgrade key timeout\n");
                    detect = 0;
                    goto end;
                }

                /* the minimum time interval between button sending is 33ms */
                usleep(10000);
                continue;
            }

            if (t.type == EV_SYN){
                continue;
            }

            /* get key_code */
            if(t.type == EV_KEY){
                key_code = t.code;
            }else if(t.type == EV_MSC){
                key_code = t.value;
            }else{
                key_code = -2;  /* key_value defaut is -1 */
            }

            for (int j = 0; j < (int)nkeys; j++) {
                if (key_code == key_value[j]) {
                    //printf("t.code=%u, t.type=%u, t.value=%ld, time(%llu, %lu)\n",
                    //        t.code, t.type, t.value, time_now.tv_sec, time_now.tv_usec);

                    gettimeofday(&time_now, NULL);
                    cur_time = time_now.tv_sec;
                    if((cur_time - start_time) >= (UPGRADE_KEY_REPEAT_LONG_KEY_TIME - 1)){
                        detect = 1;
                        printf("t.code=%u, t.type=%u, t.value=%ld, end_time(%llu, %lu)\n",
                                t.code, t.type, t.value, time_now.tv_sec, time_now.tv_usec);
                        printf("Upgrade button detected Press %ds, enter the upgrade mode\n", UPGRADE_KEY_REPEAT_LONG_KEY_TIME);
                        goto end;
                    }else{
                        /* detected key up, then exit */
                        if(t.value == 0){
                            detect = 0;
                            printf("t.code=%u, t.type=%u, t.value=%ld, end_time(%llu, %lu)\n",
                                    t.code, t.type, t.value, time_now.tv_sec, time_now.tv_usec);
                            printf("detected key up, exit detection, time is %fs\n", (cur_time - start_time));
                            goto end;
                        }
                    }

                    break;
                }
            }
        }

        /* the minimum time interval between button sending is 33ms */
        usleep(10000);
    }

end:
    for (i = 0; i < nfd; i++)
        close(fds[i]);

    return detect;
}

#endif

unsigned long force_ota_mode = 0;

/* VF320: who may write flash, one of the VF320_FLASH_* states of upgrade.h. A writer takes
 * FREE -> WRITER: the staged update on the main task, or on the stick's mount notifier task a
 * legacy HCFOTA.bin or the persistentmem record every mount writes. The main task takes
 * FREE -> HANDOVER once it has chosen an OS. Nobody takes it from anybody else, and it changes
 * only inside taskENTER_CRITICAL() (vf320_upgrade_claim / vf320_upgrade_hold_for_os below),
 * so test and set are one step on this single core. main.c waits while it is WRITER, so that
 * no OS starts in the middle of an update, and no update starts under an OS being started. */
volatile int vf320_upgrade_busy;

/* VF320: one-shot update requested from Linux ("vf-boot fota <package>").
 *
 * Contract, all at the root of the VFBOOT partition:
 *   vf320-fota.bin   the HCFOTA package
 *   vf320.fota       request: "<size in bytes> <crc32 of the file, 8 hex>\n"
 *   vf320.fota.run   written by the loader BEFORE it touches flash
 *   vf320.fota.ok    written after a successful update (then reset)
 *   vf320.fota.fail  written when hcfota failed three times, or refused the
 *                    package version (must be newer than the installed one);
 *                    both end with " result=<hcfota code>"
 *
 * A request is acted on only when no .run marker exists and the marker could be
 * created, synced and read back: creating a file is the one stick write this
 * loader is known to make durable (same primitive as vf320.trial), so an update
 * can never repeat itself boot after boot.  Linux removes the markers when it
 * stages the next request.  The package must match the request (size, CRC32)
 * and its own HCFOTA header CRC, which hcfota_url() only reports.
 *
 * Only one update writes flash at a time: when another writer has the flash (a
 * legacy HCFOTA.bin, also one its version check will refuse), the request is left
 * alone before its .run marker exists and -EINPROGRESS is returned; the caller
 * waits while vf320_upgrade_busy is WRITER (the other update resets the board on
 * success) and calls again in the same boot.
 *
 * Returns -ENOENT without a request, -EINPROGRESS as above, 1 when the request was
 * refused (boot goes on untouched), <0 when flashing failed; does not return on
 * success. */
#define VF320_FOTA_REQUEST	"vf320.fota"
#define VF320_FOTA_PACKAGE	"vf320-fota.bin"
#define VF320_FOTA_MAX_SIZE	(16UL * 1024 * 1024)
#define VF320_FOTA_CHUNK	65536

static int vf320_fota_marker(const char *media, const char *suffix, const char *text)
{
	char path[96];
	size_t len = strlen(text), done = 0;
	struct stat sb;
	int fd;

	snprintf(path, sizeof(path), "/media/%s/" VF320_FOTA_REQUEST ".%s", media, suffix);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC, 0666);
	if (fd < 0)
		return -1;
	while (done < len) {
		ssize_t n = write(fd, text + done, len - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(fd);
			return -1;
		}
		done += n;
	}
	if (fsync(fd) < 0) {
		close(fd);
		return -1;
	}
	if (close(fd) < 0)
		return -1;
	if (stat(path, &sb) || !S_ISREG(sb.st_mode) || (size_t)sb.st_size != len)
		return -1;
	return 0;
}

/* VF320: FREE -> WRITER for one flash writer. 0 = claimed: the writer gives it back with
 * vf320_upgrade_release() unless it resets. -EINPROGRESS = another writer has the flash, or
 * the main task holds it for an OS hand-over; the state is left alone. Not -EBUSY: that is
 * -16, the same number as HCFOTA_ERR_VERSION, which fs_mount_notify() acts on. */
static int vf320_upgrade_claim(void)
{
	int was;

	taskENTER_CRITICAL();
	was = vf320_upgrade_busy;
	if (was == VF320_FLASH_FREE)
		vf320_upgrade_busy = VF320_FLASH_WRITER;
	taskEXIT_CRITICAL();
	return was == VF320_FLASH_FREE ? 0 : -EINPROGRESS;
}

/* VF320: WRITER -> FREE, by the writer that claimed the flash and did not reset */
static void vf320_upgrade_release(void)
{
	taskENTER_CRITICAL();
	if (vf320_upgrade_busy == VF320_FLASH_WRITER)
		vf320_upgrade_busy = VF320_FLASH_FREE;
	taskEXIT_CRITICAL();
}

/* VF320: the main task has chosen an OS (Linux from the stick, or HCRTOS from flash):
 * FREE -> HANDOVER. While a writer has the flash it waits, with no time limit: a whole package
 * can take a minute to write, a writer resets the board when it succeeds and gives the flash
 * back when it fails. From then on an HCFOTA.bin on a partition mounted late is refused
 * (-EINPROGRESS) and looked at again on the next boot, instead of being written while the OS
 * loads or runs. Taken once; given back only by vf320_upgrade_release_os_hold(). */
void vf320_upgrade_hold_for_os(void)
{
	int was, waited = 0;

	for (;;) {
		taskENTER_CRITICAL();
		was = vf320_upgrade_busy;
		if (was == VF320_FLASH_FREE)
			vf320_upgrade_busy = VF320_FLASH_HANDOVER;
		taskEXIT_CRITICAL();
		if (was != VF320_FLASH_WRITER)
			return;		/* taken now, or held by this task already */
		if (!waited++)
			printf("VF320: an update is writing flash, the boot waits for it\r\n");
		usleep(100000);
	}
}

/* VF320: HANDOVER -> FREE, never a writer's WRITER: the OS the main task held the flash for
 * did not start (the recovery, upgrade_force(), and the console after a failed boot) */
void vf320_upgrade_release_os_hold(void)
{
	taskENTER_CRITICAL();
	if (vf320_upgrade_busy == VF320_FLASH_HANDOVER)
		vf320_upgrade_busy = VF320_FLASH_FREE;
	taskEXIT_CRITICAL();
}

int vf320_stick_fota(const char *media)
{
	char req[96], pkg[96], run[96], line[40], text[40];
	unsigned long want_size, want_crc, got = 0;
	uint32_t crc = 0, crc_hdr = 0, stored = 0;
	struct stat sb;
	uint8_t *buf;
	char *end, *p;
	int fd, ret, attempt;
	ssize_t n;

	snprintf(req, sizeof(req), "/media/%s/" VF320_FOTA_REQUEST, media);
	if (stat(req, &sb) || !S_ISREG(sb.st_mode))
		return -ENOENT;
	printf("VF320 fota: request found on %s\r\n", media);
	if (sb.st_size <= 0 || sb.st_size >= (off_t)sizeof(line)) {
		printf("VF320 fota: malformed request -> ignored\r\n");
		return 1;
	}
	snprintf(run, sizeof(run), "/media/%s/" VF320_FOTA_REQUEST ".run", media);
	if (!stat(run, &sb)) {
		printf("VF320 fota: %s exists, request was already used -> ignored\r\n", run);
		return 1;
	}

	fd = open(req, O_RDONLY);
	if (fd < 0)
		return 1;
	memset(line, 0, sizeof(line));
	n = read(fd, line, sizeof(line) - 1);
	close(fd);
	if (n <= 0)
		return 1;
	want_size = strtoul(line, &end, 10);
	if (end == line || *end != ' ')
		goto malformed;
	p = end + 1;
	want_crc = strtoul(p, &end, 16);
	if (end - p != 8)
		goto malformed;
	if (*end == '\r')
		end++;
	if (*end == '\n')
		end++;
	if (*end)
		goto malformed;

	snprintf(pkg, sizeof(pkg), "/media/%s/" VF320_FOTA_PACKAGE, media);
	if (stat(pkg, &sb) || !S_ISREG(sb.st_mode) || (unsigned long)sb.st_size != want_size ||
	    want_size < 0x1000 || want_size > VF320_FOTA_MAX_SIZE) {
		printf("VF320 fota: %s missing or not %lu bytes -> ignored\r\n", pkg, want_size);
		return 1;
	}
	buf = malloc(VF320_FOTA_CHUNK);
	if (!buf)
		return 1;
	fd = open(pkg, O_RDONLY);
	if (fd < 0) {
		free(buf);
		return 1;
	}
	while (got < want_size) {
		n = read(fd, buf, VF320_FOTA_CHUNK);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		crc = crc32(crc, buf, n);
		if (!got) {
			if (n < 4)
				break;
			memcpy(&stored, buf, 4);	/* HCFOTA header CRC, little endian like us */
			memset(buf, 0, 4);
		}
		crc_hdr = crc32(crc_hdr, buf, n);
		got += n;
	}
	close(fd);
	free(buf);
	if (got != want_size || crc != (uint32_t)want_crc || crc_hdr != stored) {
		printf("VF320 fota: verify FAILED read=%lu/%lu crc=%08lx want=%08lx hcfota=%08lx stored=%08lx -> ignored\r\n",
		       got, want_size, (unsigned long)crc, want_crc,
		       (unsigned long)crc_hdr, (unsigned long)stored);
		return 1;
	}
	printf("VF320 fota: package verified (%lu bytes, crc %08lx)\r\n", want_size, want_crc);

	/* before the .run marker: a refused claim leaves the request untouched */
	if (vf320_upgrade_claim()) {
		printf("VF320 fota: another update is writing flash -> request looked at again after it\r\n");
		return -EINPROGRESS;
	}
	snprintf(text, sizeof(text), "%lu %08lx\n", want_size, want_crc);
	if (vf320_fota_marker(media, "run", text)) {
		vf320_upgrade_release();
		printf("VF320 fota: cannot write the .run marker -> NOT flashing\r\n");
		return 1;
	}
	unlink(req);	/* courtesy only: the .run marker is what stops a repeat */

	showlogo_shutdown_for_os();
	/* VF320 2026-11-17: the update screen goes up now, not at the first progress event
	 * (hcfota re-reads and checks the whole package before it reports anything). */
	upgrade_progress_begin();
	for (attempt = 1; attempt <= 3; attempt++) {
		ret = hcfota_url(pkg, upgrade_progress_report, 0);
		printf("VF320 fota: attempt %d result=%d\r\n", attempt, ret);
		/* hcfota refuses a package that is not newer than the installed
		 * version before it writes anything: retrying cannot help. */
		if (!ret || ret == HCFOTA_ERR_VERSION)
			break;
	}
	upgrade_progress_exit(ret);
	snprintf(text, sizeof(text), "%lu %08lx result=%d\n", want_size, want_crc, ret);
	vf320_fota_marker(media, ret ? "fail" : "ok", text);
	if (ret)
		vf320_upgrade_release();	/* on success it stays WRITER until the reset below */
	if (ret == HCFOTA_ERR_VERSION) {
		printf("VF320 fota: package version is not newer than the installed one; nothing written\r\n");
		return ret;
	}
	if (ret) {
		printf("VF320 fota: FAILED (%d); flash may be inconsistent, boot continues\r\n", ret);
		return ret < 0 ? ret : -EIO;
	}
	printf("VF320 fota: done -> reset\r\n");
	usleep(200000);
	reset();
	vf320_upgrade_release();	/* not reached: reset() does not return */
	return 0;

malformed:
	printf("VF320 fota: malformed request -> ignored\r\n");
	return 1;
}

static unsigned long upgrade_all_modes(void)
{
	unsigned long ota_mode = 0;

	ota_mode |= hcfota_reboot_ota_detect_mode_priority(HCFOTA_REBOOT_OTA_DETECT_USB_HOST, 0);
	ota_mode |= hcfota_reboot_ota_detect_mode_priority(HCFOTA_REBOOT_OTA_DETECT_SD, 1);
	ota_mode |= hcfota_reboot_ota_detect_mode_priority(HCFOTA_REBOOT_OTA_DETECT_NETWORK, 2);
	ota_mode |= hcfota_reboot_ota_detect_mode_priority(HCFOTA_REBOOT_OTA_DETECT_USB_DEVICE, 3);

	return ota_mode;
}

int upgrade_force(void)
{
	/* VF320: the OS the main task held the flash for did not start: recovery may write */
	vf320_upgrade_release_os_hold();
	return do_hcfota_upgrade(upgrade_all_modes());
}

static unsigned long get_ota_detect_mode(void)
{
	int fd;
	struct persistentmem_node_create new_node;
	struct persistentmem_node node;
	struct sysdata sysdata = { 0 };

	fd = open("/dev/persistentmem", O_SYNC | O_RDWR);
	if (fd < 0) {
		printf("open /dev/persistentmem failed\n");
		return HCFOTA_REBOOT_OTA_DETECT_NONE;
	}

	node.id = PERSISTENTMEM_NODE_ID_SYSDATA;
	node.offset = 0;
	node.size = sizeof(struct sysdata);
	node.buf = &sysdata;
	if (ioctl(fd, PERSISTENTMEM_IOCTL_NODE_GET, &node) < 0) {
		printf("No systemdata found in /dev/persistentmem\n");
		close(fd);
		return upgrade_all_modes();
	}

	close(fd);

	if (sysdata.firmware_version == 0 || sysdata.ota_doing)
		return upgrade_all_modes();

	return sysdata.ota_detect_modes;
}

static int set_ota_detect_mode(unsigned long mode)
{
	int fd;
	struct persistentmem_node node;
	struct sysdata sysdata = { 0 };

	fd = open("/dev/persistentmem", O_SYNC | O_RDWR);
	if (fd < 0) {
		printf("open /dev/persistentmem failed\n");
		return -1;
	}

	sysdata.ota_detect_modes = mode;
	node.id = PERSISTENTMEM_NODE_ID_SYSDATA;
	node.offset = offsetof(struct sysdata, ota_detect_modes);
	node.size = sizeof(sysdata.ota_detect_modes);
	node.buf = &sysdata.ota_detect_modes;
	if (ioctl(fd, PERSISTENTMEM_IOCTL_NODE_PUT, &node) < 0) {
		printf("put sysdata failed\n");
		close(fd);
		return -1;
	}

	return 0;
}

#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBHOST) || defined(CONFIG_BOOT_UPGRADE_SUPPORT_SD)
static int usb_mmc_upgrade_entry(void *dev)
{
	char fota_path[512] = { 0 };
	struct stat st;
	int ret = -ENOENT;

	snprintf(fota_path, sizeof(fota_path), "/media/%s/%s", (char *)dev, BR2_EXTERNAL_HCFOTA_FILENAME);
	if (stat(fota_path, &st) == -1)
		return ret;

	/* VF320: main task must not start an OS while flash is written, and a staged update
	 * (vf320_stick_fota) must not be writing at the same time; once the main task holds
	 * the flash for an OS hand-over, this file waits for the next boot */
	if (vf320_upgrade_claim()) {
		printf("==> %s: flash busy (another update, or an OS is starting), not started\n", fota_path);
		return -EINPROGRESS;
	}
	complete(&hcfota_ready);
	printf("==> upgrade from = %s\n", fota_path);
	/* VF320: stop the boot-logo decoder/display BEFORE flashing, so the update
	 * screen is clean and no AV hw writes DRAM while flash is being written. */
	showlogo_shutdown_for_os();
	ret = hcfota_url(fota_path, upgrade_progress_report, 0);
	upgrade_progress_show_result(ret);	/* VF320: result on screen while the chime plays */
	if (ret == 0) {
		/* VF320: update-done chime (mount the FRESH eromfs for logo.pcm) */
		int mtd = get_mtd_device_index_nm("eromfs");
		if (mtd >= 0) {
			char blk[32];
			snprintf(blk, sizeof(blk), "/dev/mtdblock%d", mtd);
			if (!mount(blk, "/etc", "romfs", MS_RDONLY, NULL))
				showlogo_chime_blocking("/etc/logo.pcm");
		}
	}
	upgrade_progress_exit(ret);
	if (ret)
		vf320_upgrade_release();	/* on success the caller resets, still the WRITER */

	return ret;
}

static int mmc_connect_notify(struct notifier_block *self, unsigned long action, void *dev)
{
    //printf("%s:%d: action=%lu, dev=%s\n", __func__, __LINE__, action, (char *)dev);

	if (action == SDMMC_NOTIFY_CONNECT && !strncmp(dev, "mmcblk0boot0", max(strlen(dev), strlen("mmcblk0boot0")))) {
		complete(&mmc_ready);
	}

	return NOTIFY_OK;
}

static int fs_mount_notify(struct notifier_block *self, unsigned long action,
			   void *dev)
{
	char system_data_path[64] = { 0 };
	int upgrade = -1;

	if (action != USB_MSC_NOTIFY_MOUNT)
		return NOTIFY_OK;

	printf("%s:%d ota mode = %d, forcing USB/SD upgrade check\n", __func__, __LINE__, g_upgrade_mode);
	if (strncmp((void *)dev, "sd", 2) == 0) {
		/* U-disk devices found, e.g sda1/sdb1/etc */
		upgrade = usb_mmc_upgrade_entry(dev);
	} else if (strncmp((void *)dev, "mmc", 3) == 0) {
		/* eMMC/SD-card devices found, e.g mmcblk0 */
		upgrade = usb_mmc_upgrade_entry(dev);
	}

	/* VF320: set_ota_detect_mode() appends a record to persistentmem in NOR flash (and erases a
	 * block when its log is full); a bootm or reset in the middle can cost the sysdata, with it
	 * the version the update check compares against. So it is a flash writer too: done with the
	 * flash claimed, and left out while another writer has it or the main task holds it for an
	 * OS hand-over (this loader, CONFIG_BOOT_AUTO_UPGRADE, never reads the mode back). A
	 * successful HCFOTA.bin above still has the flash and resets below. */
	if (upgrade == 0) {
		set_ota_detect_mode(HCFOTA_REBOOT_OTA_DETECT_NONE);
	} else if (!vf320_upgrade_claim()) {
		set_ota_detect_mode(HCFOTA_REBOOT_OTA_DETECT_NONE);
		vf320_upgrade_release();
	} else {
		printf("%s:%d:%s flash busy, OTA detect mode not written\n", __func__, __LINE__, (char *)dev);
	}

	if (upgrade == 0) {
		printf("%s:%d: upgrade success, just reboot to launch new firmware\n", __func__, __LINE__);
		/* upgrade success, just reboot to launch new firmware */
		reset();
	} else if (upgrade == -ENOENT) {
		/* No firmware to upgrade */
		printf("%s:%d:%s No firmware found\n", __func__, __LINE__, (char *)dev);
	} else if (upgrade == -EINPROGRESS) {
		/* VF320: a staged update or an OS hand-over owns the flash; HCFOTA.bin is looked
		 * at again on the next boot */
		printf("%s:%d:%s flash busy, HCFOTA.bin skipped\n", __func__, __LINE__, (char *)dev);
	} else if (upgrade == HCFOTA_ERR_VERSION) {
		/* Firmware version check fail */
		printf("%s:%d:%s version check fail, just launch from old firmware\n", __func__, __LINE__, (char *)dev);
		complete(&upgrade_done);
	} else if (upgrade < 0) {
		/* upgrade fail */
		printf("%s:%d: upgrade fail, please retry plug-out-in U disk/sd\n", __func__, __LINE__);
	}

	return NOTIFY_OK;
}
static struct notifier_block fs_mount = {
       .notifier_call = fs_mount_notify,
       .priority = 5,
};
static struct notifier_block mmc_connect = {
       .notifier_call = mmc_connect_notify,
       .priority = 5,
};

static int usb_connect_notify(struct notifier_block *self, unsigned long action,
			      void *dev)
{
	if (action == USB_MSC_DEV_NOTIFY_CONNECT)
		complete(&udisk_connect_ready);
	return NOTIFY_OK;
}
static struct notifier_block udisk_connect = {
       .notifier_call = usb_connect_notify,
       .priority = 5,
};
#endif

static int do_hcfota_upgrade(unsigned int ota_mode)
{
	int i = 0;
	unsigned long usbhost_detect_timeout;
	char *execlude_usb[] = {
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

	char *execlude_mmc[] = {
		/* mmc/sd support */
		"hc15_mmc_device",
		"hcmmc_device",
		};

	if (ota_mode == HCFOTA_REBOOT_OTA_DETECT_NONE)
		return 0;

	/* do upgrade */
 	for (i = 0; i < 8; i++) {
		g_upgrade_mode = hcfota_reboot_get_ota_detect_mode_priority(ota_mode, i);

		switch (g_upgrade_mode) {
#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBDEVICE)
		case HCFOTA_REBOOT_OTA_DETECT_USB_DEVICE: {
			if (module_init2("all", 2, execlude_mmc) != 0) {
				break;
			}

			if (prepare_ramdisk() != 0) {
				printf("fail to prepare ramdisk for usb device connection\n");
				break;
			}

			if (upgrade_from_usb_device() == 0) {
				printf("usb device mode upgrade success, reseting!\n");
				reset();
			} else {
				free_ramdisk();
			}

			break;
		}
#endif

#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBHOST)
		case HCFOTA_REBOOT_OTA_DETECT_USB_HOST: {
			if (boot_is_startup_from_external_partitions()) {
				init_completion(&mmc_ready);
				sys_register_notify(&mmc_connect);
				module_init("hc15_mmc_device");
				module_init("hcmmc_device");
				if (wait_for_completion_timeout(&mmc_ready, CONFIG_BOOT_HCFOTA_TIMEOUT) == 0) {
					printf("mmc device not found!\n");
					break;
				}
			}
			init_completion(&hcfota_ready);
			init_completion(&udisk_connect_ready);
			init_completion(&upgrade_done);
			sys_register_notify(&fs_mount);
			sys_register_notify(&udisk_connect);
			if (module_init2("all", 2, execlude_mmc) != 0) {
				break;
			}

			usbhost_detect_timeout = CONFIG_BOOT_UPGRADE_SUPPORT_USBHOST_DETECT_TIMEOUT;
			if (force_ota_mode == ota_mode)
				usbhost_detect_timeout += 10000; //10s: set enough time to detect when force upgrade mode

			if (wait_for_completion_timeout(&udisk_connect_ready, usbhost_detect_timeout) == 0) {
				printf("usbhost check device timeout!\n");
				break;
			}
			if (wait_for_completion_timeout(&hcfota_ready, CONFIG_BOOT_HCFOTA_TIMEOUT) == 0) {
				printf("usbhost upgrade timeout!\n");
				break;
			}
			wait_for_completion(&upgrade_done);
			break;
		}
#endif

#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_SD)
		case HCFOTA_REBOOT_OTA_DETECT_SD: {
			if (boot_is_startup_from_external_partitions()) {
				printf("Do not support upgrade into eMMC/SD-card from eMMC/SD-card");
				printf("Please try to upgrade into eMMC/SD-card from U-Disk");
				break;
			}

			init_completion(&hcfota_ready);
			init_completion(&upgrade_done);
			sys_register_notify(&fs_mount);
			if (module_init2("all", 7, execlude_usb) != 0) {
				break;
			}
			if (wait_for_completion_timeout(&hcfota_ready, CONFIG_BOOT_HCFOTA_TIMEOUT) == 0) {
				printf("sd/emmc upgrade timeout\n");
				break;
			}
			wait_for_completion(&upgrade_done);
			break;
		}
#endif

#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_NETWORK)
		case HCFOTA_REBOOT_OTA_DETECT_NETWORK: {
			printf("Not support upgrade from network!\n");
			break;
		}
#endif
		default:
			break;
		}
	}

	return 0;
}

#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBDEVICE)
static void *buffer = NULL;
static int is_mmz = 0;
static int make_ramdisk(int minor, uint32_t nsectors, uint16_t sectsize, uint8_t rdflags)
{
	int ret = 0;

	buffer = mmz_malloc(0, sectsize * nsectors);
	if (buffer == NULL) {
		printf("Not enough memory from MMZ, try system memory!\n");
		buffer = malloc(sectsize * nsectors);
		if (!buffer) {
			printf("Not enough memory from system, quit!\n");
			return -ENOMEM;
		}
	} else {
		is_mmz = 1;
	}
	memset(buffer, 0, sectsize * nsectors);
	ret = ramdisk_register(minor, buffer, nsectors, sectsize, rdflags);
	if (ret < 0) {
		if (is_mmz)
			mmz_free(0, buffer);
		else
			free(buffer);
		return ret;
	}

	return 0;
}

static void free_ramdisk(void)
{
	if (buffer != NULL) {
		if (is_mmz)
			mmz_free(0, buffer);
		else
			free(buffer);
	}
}

static int prepare_ramdisk(void)
{
	struct fat_format_s fmt = FAT_FORMAT_INITIALIZER;
	int usb_port = CONFIG_BOOT_USBD_UPGRADE_USBD_PORT_NUM;
	int ret = 0;
	char *path[] = { "/dev/ram0", };
	char *execlude_mmc[] = {
		/* mmc/sd support */
		"hc15_mmc_device",
		"hcmmc_device",
		};

	if (module_init2("all", 2, execlude_mmc) != 0) {
		return -1;
	}

	ret = make_ramdisk(0, 36864, 512, RDFLAG_WRENABLED | RDFLAG_FUNLINK);
	if (ret < 0) {
		printf("error make ramdisk\n");
		return ret;
	}

	ret = mkfatfs("/dev/ram0", &fmt);
	if (ret < 0) {
		printf("error mkfatfs\n");
		return ret;
	}

	mount("/dev/ram0", "/mnt/ram0", "vfat", 0, NULL);

	hcusb_set_mode(usb_port, MUSB_PERIPHERAL);
	hcusb_gadget_msg_specified_init(get_udc_name(usb_port), path, 1);

	return 0;
}
#else
static int prepare_ramdisk(void)
{
	return -1;
}
#endif

int upgrade_detect(int *execute_from_ram)
{
	force_ota_mode = upgrade_all_modes();

#if defined(CONFIG_BOOT_AUTO_UPGRADE)
	unsigned int ota_mode = HCFOTA_REBOOT_OTA_DETECT_NONE;

#if defined(CONFIG_BOOT_UPGRADE_SUPPORT_USBHOST)
	ota_mode |= HCFOTA_REBOOT_OTA_DETECT_USB_HOST;
#elif defined(CONFIG_BOOT_UPGRADE_SUPPORT_SD)
	ota_mode |= HCFOTA_REBOOT_OTA_DETECT_SD;
#endif

#ifdef CONFIG_BOOT_STANDBY
	int fd_standby;
	standby_bootup_mode_e temp = 0;
	fd_standby = open("/dev/standby", O_RDWR);
	if (fd_standby < 0) {
		log_e("Open /dev/standby failed!\n");
		return -ENODEV;
	}
	ioctl(fd_standby, STANDBY_GET_BOOTUP_MODE, &temp);
	log_d("STANDBY_GET_BOOTUP_MODE temp =%d\n", temp);
	if (temp == STANDBY_BOOTUP_COLD_BOOT)
		do_hcfota_upgrade(ota_mode);
	close(fd_standby);
#else
	do_hcfota_upgrade(ota_mode);
#endif

#else
	char ch;

	*execute_from_ram = false;

	if (upgrade_detect_key()) {
		return upgrade_force();
	}

	do_hcfota_upgrade(get_ota_detect_mode());

	ch = wait_any_key_pressed("Press 'r' to EXECUTE or 'space/enter key' to UPGRADE from usb device mode");
	if (ch == 0) {
		return 0;
	} else if (ch == 114 || ch == 82) {
		if (prepare_ramdisk() == 0) {
			*execute_from_ram = true;
		}
		return 0;
	} else if (ch == 32 || ch == 13) {
		unsigned long ota_mode = 0;
		ota_mode |= hcfota_reboot_ota_detect_mode_priority(HCFOTA_REBOOT_OTA_DETECT_USB_DEVICE, 0);
		return do_hcfota_upgrade(ota_mode);
	}

#endif
	return 0;
}
