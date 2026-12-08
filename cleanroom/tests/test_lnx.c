// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for the portable parts of liblnx (kfifo,
 * sort).  Behaviour tests from the public Linux kfifo/sort contract; no
 * spec test vectors existed when written (see STATUS.md).
 */
#include <stdlib.h>
#include <string.h>
#include "harness/test.h"
#include "lnx_compat.h"

TEST_GLOBALS;

static void test_kfifo_bytes(void)
{
	struct __kfifo f;
	uint8_t buf[16], out[32], in[32];
	unsigned int i, n;

	for (i = 0; i < sizeof(in); i++)
		in[i] = (uint8_t)(i + 1);
	CHECK_EQ(__kfifo_init(&f, buf, sizeof(buf), 1), 0);
	CHECK_EQ(f.mask, 15);
	CHECK_EQ(__kfifo_in(&f, in, 10), 10);
	CHECK_EQ(__kfifo_out(&f, out, 6), 6);
	CHECK(!memcmp(out, in, 6));
	/* wraps around the end of the 16-byte ring */
	CHECK_EQ(__kfifo_in(&f, in + 10, 20), 12);	/* 4 + 12 = full */
	CHECK_EQ(__kfifo_in(&f, in, 1), 0);
	n = __kfifo_out_peek(&f, out, 32);
	CHECK_EQ(n, 16);
	CHECK(!memcmp(out, in + 6, 16));
	CHECK_EQ(__kfifo_out(&f, out, 32), 16);
	CHECK_EQ(f.in, f.out);

	/* free-running indices across 32-bit wrap */
	f.in = f.out = 0xfffffffau;
	CHECK_EQ(__kfifo_in(&f, in, 12), 12);
	CHECK_EQ(__kfifo_out(&f, out, 12), 12);
	CHECK(!memcmp(out, in, 12));

	/* size rounding: 20 bytes -> 16 usable */
	CHECK_EQ(__kfifo_init(&f, buf, 20, 1), 0);
	CHECK_EQ(f.mask, 15);
	CHECK(__kfifo_init(&f, buf, 1, 1) < 0);
}

static void test_kfifo_elements(void)
{
	struct __kfifo f;
	uint32_t in[10], out[10];
	unsigned int i;

	for (i = 0; i < 10; i++)
		in[i] = 0x11110000u + i;
	CHECK_EQ(__kfifo_alloc(&f, 5, sizeof(uint32_t), 0), 0);
	CHECK_EQ(f.mask, 7);			/* rounded up to 8 */
	CHECK_EQ(__kfifo_in(&f, in, 6), 6);
	CHECK_EQ(__kfifo_out(&f, out, 4), 4);
	CHECK_EQ(__kfifo_in(&f, in + 6, 4), 4);	/* wraps */
	CHECK_EQ(__kfifo_out(&f, out + 4, 10), 6);
	CHECK(!memcmp(out, in, sizeof(in)));
	__kfifo_free(&f);
	CHECK(f.data == NULL);
}

static void test_kfifo_records(void)
{
	struct __kfifo f;
	uint8_t buf[64], out[64];

	CHECK_EQ(__kfifo_init(&f, buf, sizeof(buf), 1), 0);
	CHECK_EQ(__kfifo_in_r(&f, "hello", 5, 1), 5);
	CHECK_EQ(__kfifo_in_r(&f, "world!!", 7, 1), 7);
	CHECK_EQ(f.in, 5 + 1 + 7 + 1);
	CHECK_EQ(__kfifo_len_r(&f, 1), 5);
	CHECK_EQ(__kfifo_out_peek_r(&f, out, 3, 1), 3);
	CHECK(!memcmp(out, "hel", 3));
	CHECK_EQ(__kfifo_out_r(&f, out, 2, 1), 2);	/* rest dropped */
	CHECK_EQ(__kfifo_len_r(&f, 1), 7);
	CHECK_EQ(__kfifo_out_r(&f, out, 64, 1), 7);
	CHECK(!memcmp(out, "world!!", 7));
	CHECK_EQ(__kfifo_out_r(&f, out, 64, 1), 0);
	/* 2-byte headers and too-big records */
	CHECK_EQ(__kfifo_in_r(&f, buf, 300, 2), 0);
	CHECK_EQ(__kfifo_max_r(300, 1), 255);
	CHECK_EQ(__kfifo_max_r(300, 2), 300);
	CHECK_EQ(__kfifo_in_r(&f, "abc", 3, 2), 3);
	CHECK_EQ(__kfifo_len_r(&f, 2), 3);
	__kfifo_skip_r(&f, 2);
	CHECK_EQ(f.in, f.out);
}

static int cmp_int(const void *a, const void *b)
{
	int x = *(const int *)a, y = *(const int *)b;

	return x < y ? -1 : x > y;
}

static int swaps;

static void swap_int(void *a, void *b, int size)
{
	int t = *(int *)a;

	(void)size;
	*(int *)a = *(int *)b;
	*(int *)b = t;
	swaps++;
}

struct rec {
	char name[7];
	unsigned char key;
};

static int cmp_rec_r(const void *a, const void *b, const void *priv)
{
	int dir = *(const int *)priv;

	return dir * ((int)((const struct rec *)a)->key -
		      (int)((const struct rec *)b)->key);
}

static void test_sort(void)
{
	int a[1000], b[1000], i, n, dir = -1;
	struct rec r[50];

	srand(12345);
	for (n = 0; n <= 1000; n = n ? n * 3 : 1) {
		for (i = 0; i < n; i++)
			a[i] = b[i] = rand() % 100 - 50;
		sort(a, (size_t)n, sizeof(int), cmp_int, NULL);
		qsort(b, (size_t)n, sizeof(int), cmp_int);
		CHECK(!memcmp(a, b, (size_t)n * sizeof(int)));
	}
	for (i = 0; i < 300; i++)
		a[i] = 300 - i;
	swaps = 0;
	sort(a, 300, sizeof(int), cmp_int, swap_int);
	CHECK(swaps > 0);
	for (i = 1; i < 300; i++)
		CHECK(a[i - 1] <= a[i]);

	/* odd element size, generic swap, reentrant compare */
	for (i = 0; i < 50; i++) {
		r[i].key = (unsigned char)(rand() & 0xff);
		memset(r[i].name, 'a' + (r[i].key % 26), sizeof(r[i].name));
	}
	sort_r(r, 50, sizeof(r[0]), cmp_rec_r, NULL, &dir);
	for (i = 1; i < 50; i++)
		CHECK(r[i - 1].key >= r[i].key);
	for (i = 0; i < 50; i++)
		CHECK(r[i].name[3] == 'a' + (r[i].key % 26));
}

/* specs/liblnx.md section 10, vector 13 */
static void test_spec_vector13(void)
{
	struct __kfifo f;
	uint8_t buf[100];

	CHECK_EQ(__kfifo_alloc(&f, 5, 1, 0), 0);
	CHECK_EQ(f.mask, 7);
	__kfifo_free(&f);
	CHECK_EQ(__kfifo_init(&f, buf, 100, 4), 0);
	CHECK_EQ(f.mask, 15);
	CHECK_EQ(__kfifo_alloc(&f, 1, 1, 0), -22);
}

int main(void)
{
	RUN(test_spec_vector13);
	RUN(test_kfifo_bytes);
	RUN(test_kfifo_elements);
	RUN(test_kfifo_records);
	RUN(test_sort);
	TEST_MAIN_END();
}
