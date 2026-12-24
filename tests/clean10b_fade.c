/* Compile the real wait, submit accounting and 25 fps feed loop into a clock model.
 * Frame counts only. There are no audio samples, images or device descriptors. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void advance(int us);
static size_t read_clip(void *dst, size_t size, size_t count, FILE *fp);
static int showlogo_raw_h264_feed(int fd, const void *buf, uint32_t len, int32_t pts);
static void vf320_boot_status(const char *asset);
static int loop;
static int showlogo_status_loop_running(void) { return loop; }
static void showlogo_status_loop_stop(void) { loop = 0; }
#define vf320_ultra_log_boot_stage(s) ((void)0)
#define usleep(us) advance(us)
#define fread read_clip
#define ferror(fp) 0
#include "handoff.inc"

static int now, starts_at, clean_at, total, queued, video_frames, fed, begin;
static uint8_t clip[57881];
static size_t offset, reads, pieces;

static size_t read_clip(void *dst, size_t size, size_t count, FILE *fp)
{
    (void)fp;
    assert(dst == clip + offset && size == 1 && count && count <= sizeof(clip) - offset);
    if (pieces)
        assert(count <= 4096);
    ++reads;
    offset += count;
    return video_frames == -2 ? count - 1 : count;
}

static void produce(int us)
{
    now += us;
    if (!s_chime_active || now < starts_at)
        return;
    /* XFER accepts a full period once it fits, except for the last short one. */
    int available = (int)((int64_t)(now - starts_at) * VF320_CHIME_RATE / 1000000) + queued;
    while (s_chime_played < total) {
        int count = total - s_chime_played;
        if (count > VF320_CHIME_PERIOD_FRAMES)
            count = VF320_CHIME_PERIOD_FRAMES;
        if (s_chime_played + count > available)
            break;
        accepted(total, s_chime_played, count);
    }
    if (now >= clean_at) {
        assert(s_chime_played == total);
        s_chime_active = 0;
    }
}

/* The application sleeps in 10 and 40 ms intervals. The independent
 * producer keeps submitting periods while the main task sleeps. */
static void advance(int us)
{
    while (us > 1000) {
        produce(1000);
        us -= 1000;
    }
    produce(us);
}

static int showlogo_raw_h264_feed(int fd, const void *buf, uint32_t len, int32_t pts)
{
    (void)fd;
    assert(buf && len == 5 && pts == fed * 40);
    ++fed;
    return 0;
}

static void vf320_boot_status(const char *asset)
{
    uint8_t marks[18 * 5] = { 0 };
    assert(!loop && !strcmp(asset, "boot_fadeout.264") && begin < 0);
    begin = now;
    if (video_frames == 0)
        return; /* File missing. */
    reads = offset = pieces = 0;
#ifdef VF320_VIDEO_OVERLAP_FRAMES
    pieces = s_chime_active && s_chime_played > 0;
#endif
    int result = showlogo_read_raw_clip(NULL, clip, sizeof(clip));
    if (video_frames == -2) {
        assert(result == -1 && reads == 1);
        return; /* Short read. */
    }
    assert(!result && offset == sizeof(clip) && reads == (pieces ? 15 : 1));
    int feed_start = now;
    for (int i = 0; i < video_frames; i++) {
        marks[5 * i + 3] = 1;
        marks[5 * i + 4] = 9;
    }
    assert(!showlogo_raw_h264_feed_access_units(1, marks, video_frames * 5));
    assert(now == feed_start + video_frames * 40000);
}

static void simulate(const char *name, int pcm, int start_us, int periods,
                     int drain_us, int pictures)
{
    now = fed = s_chime_played = s_chime_fade_req = 0;
    begin = -1;
    starts_at = start_us;
    total = pcm;
    clean_at = start_us + (int)((1000000LL * total + VF320_CHIME_RATE - 1) /
                                 VF320_CHIME_RATE) + drain_us;
    queued = periods * VF320_CHIME_PERIOD_FRAMES;
    loop = pictures != -1;
    video_frames = pictures;
    start();
    advance(0);
    handoff();
    assert(!loop && !s_chime_cancel);
    assert(fed == (pictures >= 0 ? pictures : 0));
    if (clean_at <= 4500000) {
        assert(!s_chime_active && s_chime_played == total && now >= clean_at);
        assert(!s_chime_fade_req);
    } else {
        /* Same bounded failure path as clean10b if no transfer ever succeeds. */
        assert(s_chime_fade_req && begin == 4500000);
    }
    printf("SIM %s %d\n", name, now);
}

int main(void)
{
    /* The clean10b UART capture reports 146376 accepted frames. Setup time
     * is varied independently of the USB scan and kernel load. */
    simulate("normal",       146376,  800000, 4,  30000, 18);
    simulate("late",         146376, 1300000, 4,  30000, 18);
    simulate("slow_tail",    146376,  800000, 4, 250000, 18);
    simulate("tiny",         146376,  800000, 1,  30000, 18);
    simulate("saturated",    192000,  100000, 4,  30000, 18);
    simulate("short_chime",   12000,  800000, 4,  30000, 18);
    simulate("short_fade",   146376,  800000, 4,  30000,  3);
    simulate("missing_fade", 146376,  800000, 4,  30000,  0);
    simulate("short_read",   146376,  800000, 4,  30000, -2);
    simulate("no_loop",      146376,  800000, 4,  30000, -1);
    simulate("muted",             0,  600000, 0,      0, 18);
    simulate("done",              0,       0, 0,      0, 18);
    simulate("previous",          0,       0, 0,      0, -1);
    simulate("amp_timeout",       0, 3800000, 0,      0, 18);
    simulate("stuck",             0, 6000000, 0,      0, 18);
    return 0;
}
