/*
 * logger.c - Thread ghi log ra USART1 (115200). Thread ưu tiên thấp nhất (trừ còi)
 * là nơi DUY NHẤT gọi printk trong lúc chạy, nên in log không làm trễ xử lý sự kiện.
 */
#include <stdarg.h>
#include <stdio.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "app.h"

struct log_msg {
	uint32_t t_ms;
	char text[124];
};

K_MSGQ_DEFINE(log_q, sizeof(struct log_msg), 24, 4);
static uint32_t log_lost;

void log_line(const char *fmt, ...)
{
	struct log_msg m;
	va_list ap;

	m.t_ms = k_uptime_get_32();
	va_start(ap, fmt);
	vsnprintf(m.text, sizeof(m.text), fmt, ap);
	va_end(ap);
	if (k_msgq_put(&log_q, &m, K_NO_WAIT) != 0) {
		log_lost++;
	}
}

void log_raw(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vprintk(fmt, ap);
	va_end(ap);
}

static void thread_logger(void *a, void *b, void *c)
{
	struct log_msg m;
	uint32_t lost_seen = 0;

	ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);
	while (1) {
		k_msgq_get(&log_q, &m, K_FOREVER);
		printk("[%6u.%03u] %s\r\n", m.t_ms / 1000, m.t_ms % 1000, m.text);
		if (log_lost != lost_seen) {
			printk("[ ... mat %u dong log do in qua nhanh ]\r\n", log_lost - lost_seen);
			lost_seen = log_lost;
		}
	}
}
K_THREAD_DEFINE(logger_tid, 1536, thread_logger, NULL, NULL, NULL, 12, 0, 0);
