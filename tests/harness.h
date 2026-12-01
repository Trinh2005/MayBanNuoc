/*
 * harness.h - Môi trường giả lập cho test lõi máy bán nước trên PC
 *
 *  - EEPROM giả 256 byte, có thể "cắt điện" ở lần ghi thứ k (ghi dở một phần).
 *  - Mô hình thế giới thật: số sản phẩm thật trong từng ô, tiền khách đưa,
 *    tiền / hàng khách thật sự nhận được. Dùng để kiểm "khách không bao giờ mất tiền".
 */
#ifndef HARNESS_H
#define HARNESS_H

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vm_core.h"

/* ---------------------------------------------------------------- EEPROM giả */
typedef struct {
	uint8_t mem[256];
	long writes;        /* số lần ghi đã thực hiện */
	long crash_at;      /* cắt điện ở lần ghi thứ crash_at (0 = không cắt) */
	int  torn_len;      /* số byte kịp ghi trước khi mất điện */
	jmp_buf *jb;
	int  fail_all;      /* mọi lần ghi đều báo lỗi */
} fake_eeprom_t;

static int fe_read(void *ctx, uint16_t addr, void *buf, size_t len)
{
	fake_eeprom_t *e = ctx;

	memcpy(buf, &e->mem[addr], len);
	return 0;
}

static int fe_write(void *ctx, uint16_t addr, const void *buf, size_t len)
{
	fake_eeprom_t *e = ctx;

	if (e->fail_all) {
		return -1;
	}
	e->writes++;
	if (e->crash_at && e->writes == e->crash_at) {
		size_t n = (size_t)e->torn_len < len ? (size_t)e->torn_len : len;

		memcpy(&e->mem[addr], buf, n);
		e->crash_at = 0;
		longjmp(*e->jb, 1);
	}
	memcpy(&e->mem[addr], buf, len);
	return 0;
}

static void fe_blank(fake_eeprom_t *e)
{
	memset(e, 0, sizeof(*e));
	memset(e->mem, 0xFF, sizeof(e->mem));
}

/* ---------------------------------------------------------------- kiểm tra */
static int g_fail, g_pass;

#define CHECK(cond, ...) do { \
	if (cond) { g_pass++; } else { g_fail++; \
		printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static int has_act(const vm_out_t *o, uint8_t type, int arg)
{
	for (int i = 0; i < o->n; i++) {
		if (o->act[i].type == type && (arg < 0 || o->act[i].arg == arg)) {
			return 1;
		}
	}
	return 0;
}

#endif
