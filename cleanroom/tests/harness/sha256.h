/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CR_TEST_SHA256_H
#define CR_TEST_SHA256_H
#include <stddef.h>
/* first 16 hex digits of SHA-256(data) */
void sha256_hex16(const void *data, size_t len, char out[17]);
#endif
