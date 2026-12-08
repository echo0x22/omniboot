/* SPDX-License-Identifier: GPL-2.0-only */
/* clean-room test harness: minimal assertion helpers (host only) */
#ifndef CR_TEST_H
#define CR_TEST_H

#include <stdio.h>

extern int cr_test_failures;
extern int cr_test_checks;

#define CHECK(cond) do {						\
	cr_test_checks++;						\
	if (!(cond)) {							\
		cr_test_failures++;					\
		printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);\
	}								\
} while (0)

#define CHECK_EQ(a, b) do {						\
	long long _a = (long long)(a), _b = (long long)(b);		\
	cr_test_checks++;						\
	if (_a != _b) {							\
		cr_test_failures++;					\
		printf("  FAIL %s:%d: %s == %s (%lld != %lld)\n",	\
		       __FILE__, __LINE__, #a, #b, _a, _b);		\
	}								\
} while (0)

#define RUN(fn) do {							\
	int _f = cr_test_failures;					\
	fn();								\
	printf("%s %s\n", cr_test_failures == _f ? "PASS" : "FAIL", #fn);\
} while (0)

#define TEST_MAIN_END()							\
	printf("%d checks, %d failures\n", cr_test_checks,		\
	       cr_test_failures);					\
	return cr_test_failures ? 1 : 0

#define TEST_GLOBALS int cr_test_failures, cr_test_checks

#endif
