/* Host fixture for the loader's staged update (vf320_stick_fota): real local file I/O on a
 * fixture directory that stands for /media, a fake flasher. The production code is appended
 * verbatim by test_stick_fota.py.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define HCFOTA_ERR_VERSION (-16)

static const char *fixture_root;
static int flash_attempts;

static const char *map_path(const char *path, char *out)
{
    if (strncmp(path, "/media/", 7)) abort();
    snprintf(out, 1024, "%s/%s", fixture_root, path + 7);
    return out;
}
static int fixture_stat(const char *path, struct stat *sb)
{
    char mapped[1024];
    return stat(map_path(path, mapped), sb);
}
static int fixture_open(const char *path, int flags, ...)
{
    char mapped[1024];
    mode_t mode = 0;
    va_list ap;

    if (strstr(path, "/vf320.fota.run") && getenv("FAIL_RUN_MARKER")) { errno = EIO; return -1; }
    if (flags & O_CREAT) {
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
        return open(map_path(path, mapped), flags, mode);
    }
    return open(map_path(path, mapped), flags);
}
static int fixture_unlink(const char *path)
{
    char mapped[1024];
    return unlink(map_path(path, mapped));
}
/* CRC-32 as the loader's kernel/lib/crc32.h (zlib polynomial, running value in and out) */
static uint32_t crc32(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = data;
    int k;

    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (k = 0; k < 8; k++)
            crc = crc >> 1 ^ (0xedb88320u & -(crc & 1));
    }
    return ~crc;
}
static void showlogo_shutdown_for_os(void) { puts("SCREEN logo off"); }
static void upgrade_progress_begin(void) {}
static void upgrade_progress_exit(int ret) { (void)ret; }
static int upgrade_progress_report(void) { return 0; }
/* The flasher sees the request state at its first call: by then the .run marker must exist.
 * FLASH_RESULT = what every attempt returns; POWER_LOSS = the machine dies inside attempt 1. */
static int hcfota_url(const char *url, void *report, unsigned long arg);
/* The flash states of include/upgrade.h, which test_stick_fota.py puts in front of this file
 * when the source has them (2611231900 and later; older sources neither define nor use them). */
#ifndef VF320_FLASH_FREE
#define VF320_FLASH_FREE 0
#define VF320_FLASH_WRITER 1
#define VF320_FLASH_HANDOVER 2
#endif
/* the state a writer must still hold when it resets (2611231700 and later) */
extern volatile int vf320_upgrade_busy;
static void reset(void) { printf("RESET busy=%d\n", (int)vf320_upgrade_busy); fflush(stdout); exit(0); }
/* FreeRTOS critical section (2611231600 and later claim vf320_upgrade_busy inside one): the
 * depth must be back at 0 whenever anything else runs, and is checked by the flasher and by
 * the persistentmem writer. critical_sections counts the sections entered. */
static int critical_depth, critical_sections;
#define taskENTER_CRITICAL() ((void)critical_depth++, (void)critical_sections++)
#define taskEXIT_CRITICAL() ((void)(critical_depth-- > 0 || (abort(), 0)))
/* The vendor HCFOTA.bin path (usb_mmc_upgrade_entry, the mount notifier's): its SDK calls */
#define BR2_EXTERNAL_HCFOTA_FILENAME "HCFOTA.bin"
#define MS_RDONLY 1
struct completion { int done; };
static struct completion hcfota_ready, upgrade_done;
static void complete(struct completion *c) { c->done++; }
/* ... and the mount notifier itself (fs_mount_notify): after every mount it writes the OTA
 * detect mode into persistentmem, a NOR flash write, logged here with the state it ran under */
struct notifier_block { int unused; };
#define NOTIFY_OK 0
#define USB_MSC_NOTIFY_MOUNT 7
#define HCFOTA_REBOOT_OTA_DETECT_NONE 0
static unsigned int g_upgrade_mode;
static int set_ota_detect_mode(unsigned long mode)
{
    printf("PERSISTENTMEM mode=%lu busy=%d critical=%d\n", mode, (int)vf320_upgrade_busy, critical_depth);
    return 0;
}
static void upgrade_progress_show_result(int ret) { (void)ret; }
static int get_mtd_device_index_nm(const char *name) { (void)name; return -1; }
static int mount(const char *s, const char *t, const char *f, unsigned long m, const void *d)
{ (void)s; (void)t; (void)f; (void)m; (void)d; return -1; }
static void showlogo_chime_blocking(const char *path) { (void)path; }
#define usleep(us) ((void)0)
#define stat(path, sb) fixture_stat(path, sb)
#define open fixture_open
#define unlink fixture_unlink
