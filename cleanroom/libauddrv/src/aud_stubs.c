// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libauddrv.md (section 12)
 *
 * /dev/auddec and /dev/audsink.  The spec gives their interface and init
 * behaviour only; the decoder thread, buffering, plugin loading and the
 * ioctls are not specified.  This implementation registers both devices
 * so that the SDK module table links and initialises, and every use of
 * them fails loudly: open() prints why and returns -ENOSYS.  Nothing in
 * the VF320 loader opens either device (showlogo.c keeps its audio
 * decoder path disabled); the chime goes straight to /dev/sndC0i2so.
 *
 * Deviations, all deliberate and listed in STATUS.md: no mutexes and no
 * "audsink" thread are created (they would serve unspecified code), and
 * the optional /hcrtos/auddec "kshm_size" property is not read.
 *
 * The capture side (i2si, i2si0-2, pcmi0, tdmi, pdmi0, spin, pcmo DAIs and
 * every capture platform driver/device object) is not provided at all: a
 * configuration that enables any of it fails at link time with an
 * undefined reference to the missing *_init / *_platform_driver symbol.
 */
#include <stdio.h>
#include <errno.h>
#include "aud_sdk.h"

int aud_stub_open(const char *dev)
{
	printf("%s: not implemented in the clean-room libauddrv "
	       "(decoder/sink framework unspecified)\n", dev);
	return -ENOSYS;
}

#ifndef CR_HOST_TEST

static int auddec_open(struct file *filep)
{
	return aud_stub_open("/dev/auddec");
}

static int audsink_open(struct file *filep)
{
	return aud_stub_open("/dev/audsink");
}

static int stub_close(struct file *filep)
{
	return 0;
}

static const struct file_operations auddec_fops = {
	.open = auddec_open,
	.close = stub_close,
};

static const struct file_operations audsink_fops = {
	.open = audsink_open,
	.close = stub_close,
};

#define AUDDEC_FOPS	(&auddec_fops)
#define AUDSINK_FOPS	(&audsink_fops)

#else

#define AUDDEC_FOPS	((const void *)"auddec")
#define AUDSINK_FOPS	((const void *)"audsink")

#endif

int auddec_driver_init(void)
{
	return register_driver("/dev/auddec", AUDDEC_FOPS, 0666, NULL);
}

int auddec_driver_exit(void)
{
	return unregister_driver("/dev/auddec");
}

int audsink_driver_init(void)
{
	return register_driver("/dev/audsink", AUDSINK_FOPS, 0666, NULL);
}
