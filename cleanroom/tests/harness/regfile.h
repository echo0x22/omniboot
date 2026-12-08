/* SPDX-License-Identifier: GPL-2.0-only */
/* clean-room test harness: flat register file with access log (host) */
#ifndef CR_TEST_REGFILE_H
#define CR_TEST_REGFILE_H

#include <stddef.h>
#include <stdint.h>

#define RF_LOG_MAX 16384

struct rf_access {
	int write;
	unsigned int width;	/* bytes */
	uintptr_t addr;
	uint32_t val;
};

void rf_reset(void);
void rf_poke32(uintptr_t a, uint32_t v);	/* no log */
uint32_t rf_peek32(uintptr_t a);		/* no log */
void rf_log_clear(void);
size_t rf_log_count(void);
const struct rf_access *rf_log(size_t i);

/* Optional device model: called before every read (it may rf_poke32 the
 * value to be returned) and after every write. NULL = plain registers. */
typedef void (*rf_hook_fn)(int write, unsigned int width, uintptr_t addr,
			   uint32_t val);
extern rf_hook_fn rf_hook;

#endif
