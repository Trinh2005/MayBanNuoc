/*
 * uart_in.c - Phím gõ trên Serial Monitor (USART1, 115200)
 *
 * Ngắt nhận ký tự chỉ đổi ký tự thành sự kiện và đưa vào hàng đợi (K_NO_WAIT).
 */
#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>

#include "app.h"

/* ---------------------------------------------------------------- phím Serial Monitor */
static const struct device *const uart_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

void app_key_char(char c, enum app_src src)
{
	if (c >= 'A' && c <= 'Z') {
		c = (char)(c - 'A' + 'a');
	}
	if (c >= '1' && c <= '9') {
		app_post(EV_NUM, (uint8_t)(c - '0'), src);
		return;
	}
	switch (c) {
	case 'a': app_post(EV_COIN, 10, src); break;
	case 'b': app_post(EV_COIN, 20, src); break;
	case 'c': app_post(EV_COIN, 50, src); break;
	case 'x': app_post(EV_COIN, 30, src); break;   /* tờ tiền lạ */
	case 'k': app_post(EV_OK, 0, src); break;
	case 'h': app_post(EV_CANCEL, 0, src); break;
	case 'q': app_post(EV_BACK, 0, src); break;
	case 'm': app_post(EV_ADMIN, 0, src); break;
	case 'o': app_post(EV_DOOR_OPEN, 0, src); break;
	case 'l': app_post(EV_DOOR_CLOSE, 0, src); break;
	case 'j': app_cmd(CMD_JAM_VEND, 0); break;
	case 'n': app_cmd(CMD_JAM_PAY, 0); break;
	case 'i': app_cmd(CMD_INFO, 0); break;
	case 'g': app_cmd(CMD_LOG_DUMP, 0); break;
	case 't': app_cmd(CMD_SELFTEST, 0); break;
	case 'd': app_cmd(CMD_DEMO, 0); break;
	case 'p': app_cmd(CMD_KEY_CAL, 0); break;
	case 'z': app_cmd(CMD_FACTORY, 0); break;      /* xoá dữ liệu (gõ 2 lần) */      /* dò phím trên kit */
	case '?': app_cmd(CMD_HELP, 0); break;
	default:
		if (c > ' ' && c <= '~') {   /* bỏ qua Enter, khoảng trắng */
			app_cmd(CMD_BAD_KEY, (uint8_t)c);
		}
		break;
	}
}

static void uart_isr(const struct device *dev, void *user_data)
{
	uint8_t c;

	ARG_UNUSED(user_data);
	if (!uart_irq_update(dev)) {
		return;
	}
	while (uart_irq_rx_ready(dev) && uart_fifo_read(dev, &c, 1) == 1) {
		app_key_char((char)c, SRC_PC);
	}
}

static int uart_in_init(void)
{
	if (!device_is_ready(uart_dev)) {
		return -ENODEV;
	}
	uart_irq_callback_user_data_set(uart_dev, uart_isr, NULL);
	uart_irq_rx_enable(uart_dev);
	return 0;
}
SYS_INIT(uart_in_init, APPLICATION, 90);
