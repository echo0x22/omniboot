// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libavsync.md
 *
 * /dev/avsync0 and /dev/avsync1 (spec sections 5 and 6).
 */
#include <nuttx/fs/fs.h>
#include "avsync_core.h"

/* the spec's command values must be the SDK header's */
#define CR_SAME(a, b) _Static_assert((unsigned int)(a) == (b), #a)
CR_SAME(AVSYNC_GET_STC, CR_AVSYNC_GET_STC);
CR_SAME(AVSYNC_GET_STC_MS, CR_AVSYNC_GET_STC_MS);
CR_SAME(AVSYNC_SET_STC, CR_AVSYNC_SET_STC);
CR_SAME(AVSYNC_SET_STC_MS, CR_AVSYNC_SET_STC_MS);
CR_SAME(AVSYNC_SET_AUD_UPDATE_THRESH, CR_AVSYNC_SET_AUD_UPDATE_THRESH);
CR_SAME(AVSYNC_SET_AUD_UPDATE_DELAY_THRESH,
	CR_AVSYNC_SET_AUD_UPDATE_DELAY_THRESH);
CR_SAME(AVSYNC_SET_AUD_SYNC_THRESH, CR_AVSYNC_SET_AUD_SYNC_THRESH);
CR_SAME(AVSYNC_SET_AUD_SYNC_STC_VALID_THRESH,
	CR_AVSYNC_SET_AUD_SYNC_STC_VALID_THRESH);
CR_SAME(AVSYNC_SET_AUD_SYNC_DELAY_THRESH,
	CR_AVSYNC_SET_AUD_SYNC_DELAY_THRESH);
CR_SAME(AVSYNC_ENABLE_AUD_HOLD, CR_AVSYNC_ENABLE_AUD_HOLD);
CR_SAME(AVSYNC_SET_VID_UPDATE_THRESH, CR_AVSYNC_SET_VID_UPDATE_THRESH);
CR_SAME(AVSYNC_GET_AUD_SYNC_THRESH, CR_AVSYNC_GET_AUD_SYNC_THRESH);
CR_SAME(AVSYNC_PAUSE_STC, CR_AVSYNC_PAUSE_STC);
CR_SAME(AVSYNC_SET_STC_RATE, CR_AVSYNC_SET_STC_RATE);
CR_SAME(AVSYNC_GET_STC_RATE, CR_AVSYNC_GET_STC_RATE);
CR_SAME(AVSYNC_SET_VIDEO_DELAY_MS, CR_AVSYNC_SET_VIDEO_DELAY_MS);
CR_SAME(AVSYNC_GET_VIDEO_DELAY_MS, CR_AVSYNC_GET_VIDEO_DELAY_MS);

static int avsync0_ioctl(struct file *filep, int cmd, unsigned long arg)
{
	return cr_avsync_ioctl(AVSYNC_STCID_0, (unsigned int)cmd, arg);
}

static int avsync1_ioctl(struct file *filep, int cmd, unsigned long arg)
{
	return cr_avsync_ioctl(AVSYNC_STCID_1, (unsigned int)cmd, arg);
}

static const struct file_operations avsync0_fops = {
	.open = dummy_open,
	.close = dummy_close,
	.read = dummy_read,
	.write = dummy_write,
	.ioctl = avsync0_ioctl,
};

static const struct file_operations avsync1_fops = {
	.open = dummy_open,
	.close = dummy_close,
	.read = dummy_read,
	.write = dummy_write,
	.ioctl = avsync1_ioctl,
};

int avsync_driver_init(void)
{
	register_driver("/dev/avsync0", &avsync0_fops, 0666, NULL);
	register_driver("/dev/avsync1", &avsync1_fops, 0666, NULL);
	return 0;
}

int avsync_driver_exit(void)
{
	unregister_driver("/dev/avsync0");
	unregister_driver("/dev/avsync1");
	return 0;
}
