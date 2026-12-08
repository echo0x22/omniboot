/* Host fixture transport: real local file I/O, fake scheduler/MMIO/OS jump.
 * The production USB selection/validation code is appended verbatim by Python.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <libfdt.h>
#define FDT_SW_MAGIC (~FDT_MAGIC)

static const char *fixture_root;
static void *last_dtb;
static int dtb_live;
static unsigned long image_load_addr = 0x81000000;
static char image_path[128];
static unsigned char reg8 = 0x5a;
static uint32_t reg32 = 0x12345678;
static int scan_poll;
static size_t uart_offset;
#define UART_FIXTURE_FD 12345
typedef int TickType_t;
typedef int TimeOut_t;
struct notifier_block { int unused; };
static struct { int nb_partitions; char *dev[8]; } usbsd_nt;
#define pdFALSE 0
#define REG8_WRITE(addr, value) (reg8 = (value))
#define REG32_WRITE(addr, value) (reg32 = (value))
#define REG8_READ(addr) reg8
#define REG32_READ(addr) reg32
static void vTaskSetTimeOutState(TimeOut_t *t) { *t = 0; }
/* One poll is 100 ms of fixture time and the scan window is 50 polls (the loader's 5 s).
 * Loaders before 2611171200 always scan the whole window; later ones leave once a pair is
 * found and VF320_UART_MIN_WINDOW_MS have passed, which the tick count below provides. */
static int xTaskCheckForTimeOut(TimeOut_t *t, TickType_t *wait)
{
    scan_poll = (*t)++;
    return scan_poll > 49;
}
#define pdMS_TO_TICKS(ms) (ms)
static TickType_t xTaskGetTickCount(void) { return scan_poll * 100; }
static void sys_register_notify(struct notifier_block *n) {}
static void module_init(const char *s) {}
/* The boot animation loop task. It feeds the one decoder session; every way back to the
 * caller's HCRTOS path must have stopped it, because that path plays its own clips. */
static int loop_running;
static void showlogo_status_loop_start(const char *s) { loop_running = 1; }
static void showlogo_status_loop_stop(void) { loop_running = 0; }
static void showlogo_chime_async(const char *s) {}
/* 2611171200 and later: chime decided before the side task starts, stick update request,
 * update-screen preview, loader stamp. None of it selects the OS, so the fixtures are inert:
 * no update request, an unreadable boot partition (the stamp then says DDR3-?). */
static int showlogo_chime_prepare(void) { return getenv("CHIME_MUTED") ? 0 : 1; }
static void showlogo_chime_async_prepared(const char *s, void (*pre)(void)) { if (pre) pre(); }
static void showlogo_chime_wait(int ms) {}
static void showlogo_chime_fade_out(int min_ms, int fade_ms) {}
static int showlogo_status_loop_running(void) { return loop_running; }
/* The loader's update gate (cmd/upgrade.c), inert: no update request, no other writer.
 * 2611231700 and later hold the flash from the choice of an OS to the hand-over; the hold is
 * logged so that the tests can check it comes before every step towards an OS.
 * test_flash_handover.py compiles the real gate instead. The flash states are those of
 * include/upgrade.h, which the tests put in front of this file when the source has them
 * (2611231900 and later; older sources neither define nor use them). */
#ifndef VF320_FLASH_FREE
#define VF320_FLASH_FREE 0
#define VF320_FLASH_WRITER 1
#define VF320_FLASH_HANDOVER 2
#endif
static volatile int vf320_upgrade_busy;
static int vf320_stick_fota(const char *media) { return -ENOENT; }
static int os_hold;
static void vf320_upgrade_hold_for_os(void) { os_hold = 1; vf320_upgrade_busy = VF320_FLASH_HANDOVER; puts("HOLD"); }
static void upgrade_progress_preview(int ms) {}
static int get_block_devpath(char *out, int len, const char *name) { return -1; }
static uint32_t crc32(uint32_t crc, const void *data, size_t len) { return crc; }
static void vf320_boot_status(const char *s) {}
static void showlogo_shutdown_for_linux(void) {}
static void vf320_ultra_log_boot_stage(const char *s) {}
static void vf320_ultra_log_linux_handoff(unsigned long addr, uint32_t dtb) {}
static void reset_usb_mode(void) {}
static void sysdata_update_dt(void *dtb) { printf("UPDATE_DTB %u\n", fdt_boot_cpuid_phys(dtb)); }
static void cache_flush(void *dtb, unsigned long n) { printf("FLUSH %lu\n", n); }

static void *fixture_malloc(size_t n)
{
    if (getenv("FAIL_ALLOC")) return NULL;
    last_dtb = calloc(1, n);
    if (last_dtb) dtb_live++;
    return last_dtb;
}
static void fixture_free(void *p)
{
    if (p == last_dtb) { dtb_live--; last_dtb = NULL; }
    free(p);
}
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
static int failed_fd = -1;
static int trial_fd = -1;
static int trial_read_fd = -1;
static int fixture_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    va_list ap;
    if (!strcmp(path, "/dev/uart0")) {
        if ((flags & O_ACCMODE) != O_RDONLY || !(flags & O_NONBLOCK)) abort();
        return getenv("UART_OPEN_FAIL") ? -1 : UART_FIXTURE_FD;
    }
    char mapped[1024];
    if (strstr(path, "/vf320.trial") && (flags & O_ACCMODE) == O_WRONLY &&
        getenv("FAIL_TRIAL_OPEN")) {
        errno = EIO;
        return -1;
    }
    if (strstr(path, "/vf320.trial") && (flags & O_ACCMODE) == O_RDONLY &&
        getenv("FAIL_TRIAL_READBACK")) {
        errno = EIO;
        return -1;
    }
    if (flags & O_CREAT) {
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    int fd = (flags & O_CREAT) ? open(map_path(path, mapped), flags, mode) :
                                open(map_path(path, mapped), flags);
    if (strstr(path, "/vf320.trial") && (flags & O_ACCMODE) == O_WRONLY)
        trial_fd = fd;
    if (strstr(path, "/vf320.trial") && (flags & O_ACCMODE) == O_RDONLY)
        trial_read_fd = fd;
    const char *fail = getenv("FAIL_READ");
    if (fail && !strcmp(strrchr(path, '/') + 1, fail)) failed_fd = fd;
    return fd;
}
static ssize_t fixture_write(int fd, const void *buf, size_t length)
{
    if (fd == trial_fd && getenv("FAIL_TRIAL_WRITE")) { errno = EIO; return -1; }
    return write(fd, buf, length);
}
static int fixture_fsync(int fd)
{
    if (fd == trial_fd && getenv("FAIL_TRIAL_FSYNC")) { errno = EIO; return -1; }
    return fsync(fd);
}
static ssize_t fixture_read(int fd, void *buf, size_t length)
{
    static int interrupted;
    if (fd == UART_FIXTURE_FD) {
        const char *input = getenv("UART_INPUT");
        const char *delayed = getenv("UART_AT_POLL");
        size_t available;
        if (!input || (delayed && scan_poll < atoi(delayed)))
            return 0;
        available = strlen(input) - uart_offset;
        if (!available)
            return 0;
        if (length > available)
            length = available;
        if (getenv("UART_CHUNK") && length > 1)
            length = 1;
        memcpy(buf, input + uart_offset, length);
        uart_offset += length;
        return length;
    }
    if (fd == failed_fd) { errno = EIO; return -1; }
    if (getenv("READ_EINTR") && !interrupted++) { errno = EINTR; return -1; }
    if (getenv("READ_EOF")) return 0;
    if (getenv("READ_CHUNK") && length > 7) length = 7;
    return read(fd, buf, length);
}
static int fixture_unlink(const char *path)
{
    char mapped[1024];
    return unlink(map_path(path, mapped));
}
static int fixture_close(int fd)
{
    if (fd == UART_FIXTURE_FD) return 0;
    if (failed_fd == fd) failed_fd = -1;
    if (fd == trial_fd) {
        int fail = getenv("FAIL_TRIAL_CLOSE") != NULL;
        trial_fd = -1;
        close(fd);
        if (fail) { errno = EIO; return -1; }
        return 0;
    }
    if (fd == trial_read_fd) {
        trial_read_fd = -1;
        printf("MARKER armed\n");
    }
    return close(fd);
}
static int mtdloaduImage(int argc, char **argv)
{
    char mapped[1024], data[8] = {0};
    int fd = open(map_path(argv[1], mapped), O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, data, sizeof(data));
    close(fd);
    if (n <= 0 || !memcmp(data, "LOADFAIL", 8)) return -1;
    snprintf(image_path, sizeof(image_path), "%s", argv[1]);
    return 0;
}
/* Old path uses mtdloadraw; match its file-length and read-error behavior.
 * last_dtb avoids only the legacy MIPS pointer narrowing on a 64-bit host. */
static int mtdloadraw(int argc, char **argv)
{
    struct stat sb;
    if (fixture_stat(argv[2], &sb)) return -1;
    size_t length = strtoul(argv[3], NULL, 0);
    if (sb.st_size < (off_t)length) length = sb.st_size;
    int fd = fixture_open(argv[2], O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = fixture_read(fd, last_dtb, length);
    fixture_close(fd);
    return n > 0 && n == (ssize_t)length ? 0 : -1;
}
static int bootm(void *cmd, int flags, int argc, char *const argv[])
{
    if (argc == 4)
        printf("ATTEMPT %s %u\n", image_path, fdt_boot_cpuid_phys(last_dtb));
    else
        printf("AVP_BOOT %s\n", image_path);
    return -1; /* Returned Linux failure must let the caller try RTOS. */
}
#define stat(...) fixture_stat(__VA_ARGS__)
#define open fixture_open
#define read fixture_read
#define write fixture_write
#define fsync fixture_fsync
#define close fixture_close
#define unlink fixture_unlink
#define malloc fixture_malloc
#define free fixture_free
#define usleep(...) ((void)0)
