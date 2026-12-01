/*
 * keypad.c - Ma trận 16 phím + LED đồng hồ (7 đoạn, 4 số) trên kit BKIT ARM4
 *
 * Quick Start Guide mục 5.2: cả hai dùng chung SPI1 (PB3 SCK, PB4 MISO, PB5 MOSI).
 *   - Phím: 2 IC dịch nối tiếp. BTN_LOAD (PD3) = 0 rồi 1 để chốt trạng thái phím,
 *     sau đó đọc 16 bit qua MISO. Bit = 0 nghĩa là phím đang nhấn.
 *   - LED đồng hồ: 74HC595 nhận dữ liệu qua MOSI, LD_LATCH (PG6) lên 1 để chốt.
 * Mỗi 2 ms thread này làm MỘT lần trao đổi 2 byte: vừa gửi mẫu của một chữ số
 * LED (quét lần lượt 4 chữ số) vừa đọc 16 phím. Chỉ thread này dùng SPI1.
 *
 * Bố trí phím (đúng hình 3x3 của 9 ô hàng):
 *     [1] [2] [3] [+10k]
 *     [4] [5] [6] [+20k]
 *     [7] [8] [9] [+50k]
 *     [ADMIN] [OK] [HUY] [BACK]      ADMIN phải giữ 2 giây
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/util.h>

#include "app.h"

#define SCAN_MS        2
#define DEBOUNCE_SCANS 15        /* 30 ms */
#define HOLD_SCANS     1000      /* 2 s */
#define NUM_KEYS       16
#define KEY_ADMIN      12

static const struct device *const spi = DEVICE_DT_GET(DT_NODELABEL(spi1));
static const struct gpio_dt_spec btn_load = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), btn_load_gpios);
static const struct gpio_dt_spec ld_latch = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), ld_latch_gpios);

static const struct spi_config spi_cfg = {
	.frequency = 1000000,
	.operation = SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB,
};

/*
 * Bit thứ i đọc được ứng với phím số key_of_bit[i] (0..15, trái sang phải,
 * trên xuống dưới). Theo code mẫu của kit; CHƯA kiểm chứng trên kit thật:
 * nhấn từng phím, xem log "PHIM KIT n", sai thì sửa bảng này.
 */
static const uint8_t key_of_bit[NUM_KEYS] = {
	4, 5, 6, 7,     3, 2, 1, 0,     12, 13, 14, 15,     11, 10, 9, 8,
};

const char *const keypad_label[NUM_KEYS] = {
	"1", "2", "3", "+10k",
	"4", "5", "6", "+20k",
	"7", "8", "9", "+50k",
	"ADMIN", "OK", "HUY", "BACK",
};

static void key_event(int k)
{
	static const uint8_t digit[12] = { 1, 2, 3, 0, 4, 5, 6, 0, 7, 8, 9, 0 };

	if (k < 12 && (k % 4) != 3) {
		app_post(EV_NUM, digit[k], SRC_KIT);
	} else if (k == 3) {
		app_post(EV_COIN, 10, SRC_KIT);
	} else if (k == 7) {
		app_post(EV_COIN, 20, SRC_KIT);
	} else if (k == 11) {
		app_post(EV_COIN, 50, SRC_KIT);
	} else if (k == 13) {
		app_post(EV_OK, 0, SRC_KIT);
	} else if (k == 14) {
		app_post(EV_CANCEL, 0, SRC_KIT);
	} else if (k == 15) {
		app_post(EV_BACK, 0, SRC_KIT);
	}
}

/* ---------------------------------------------------------------- LED 7 đoạn */
/* bit 0..6 = đoạn a..g, bit 7 = dấu chấm */
static uint8_t seg_of(char c)
{
	static const uint8_t num[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };

	if (c >= '0' && c <= '9') {
		return num[c - '0'];
	}
	switch (c) {
	case '-': return 0x40;
	case 'A': return 0x77;
	case 'E': return 0x79;
	case 'P': return 0x73;
	case 'H': return 0x76;
	case 'L': return 0x38;
	case 'o': return 0x5C;
	case 'n': return 0x54;
	case 'r': return 0x50;
	case 'd': return 0x5E;
	case 'C': return 0x39;
	default:  return 0x00;
	}
}

static volatile uint8_t led_seg[4];

void led7_set_text(const char *s)
{
	for (int i = 0; i < 4; i++) {
		led_seg[i] = seg_of(s[i]);
	}
}

static void led_word(int pos, uint8_t tx[2])
{
	uint8_t seg = led_seg[pos];
	uint8_t dig = (uint8_t)BIT(pos);

	if (IS_ENABLED(CONFIG_VM_LED7_SEG_ACTIVE_LOW)) {
		seg = (uint8_t)~seg;
	}
	if (IS_ENABLED(CONFIG_VM_LED7_DIG_ACTIVE_LOW)) {
		dig = (uint8_t)~dig;
	}
	if (IS_ENABLED(CONFIG_VM_LED7_SEG_FIRST)) {
		tx[0] = seg;
		tx[1] = dig;
	} else {
		tx[0] = dig;
		tx[1] = seg;
	}
}

/* ---------------------------------------------------------------- quét */
static int xfer(const uint8_t tx[2], uint16_t *raw)
{
	uint8_t rx[2];
	struct spi_buf tb = { .buf = (void *)tx, .len = 2 };
	struct spi_buf rb = { .buf = rx, .len = 2 };
	struct spi_buf_set ts = { .buffers = &tb, .count = 1 };
	struct spi_buf_set rs = { .buffers = &rb, .count = 1 };
	int ret;

	gpio_pin_set_dt(&btn_load, 0);    /* chốt trạng thái 16 phím */
	k_busy_wait(1);
	gpio_pin_set_dt(&btn_load, 1);

	ret = spi_transceive(spi, &spi_cfg, &ts, &rs);
	if (ret == 0) {
		*raw = ((uint16_t)rx[0] << 8) | rx[1];
		if (IS_ENABLED(CONFIG_VM_LED7)) {
			gpio_pin_set_dt(&ld_latch, 1);   /* chốt chữ số LED vừa gửi */
			k_busy_wait(1);
			gpio_pin_set_dt(&ld_latch, 0);
		}
	}
	return ret;
}

static void thread_keypad(void *p1, void *p2, void *p3)
{
	uint16_t count[NUM_KEYS] = { 0 };
	bool stuck_reported = false;
	int pos = 0;

	ARG_UNUSED(p1); ARG_UNUSED(p2); ARG_UNUSED(p3);

	while (1) {
		uint8_t tx[2] = { 0, 0 };
		uint16_t raw;

		k_msleep(SCAN_MS);
		if (IS_ENABLED(CONFIG_VM_LED7)) {
			led_word(pos, tx);
			pos = (pos + 1) & 3;
		}
		if (xfer(tx, &raw) != 0) {
			continue;
		}
		if (raw == 0x0000) {    /* cả 16 phím cùng "nhấn": MISO kẹt ở 0 */
			if (!stuck_reported) {
				log_line("CANH BAO: ma tran phim doc ra 0x0000 - bo qua");
				stuck_reported = true;
			}
			continue;
		}

		for (int i = 0; i < NUM_KEYS; i++) {
			int k = key_of_bit[i];
			bool down = !(raw & (0x8000u >> i));

			if (!down) {
				if (k == KEY_ADMIN && count[k] >= DEBOUNCE_SCANS && count[k] < HOLD_SCANS) {
					log_line("PHIM KIT ADMIN: phai GIU 2 giay de vao bao tri");
				}
				count[k] = 0;
				continue;
			}
			if (count[k] < 0xFFFF) {
				count[k]++;
			}
			if (count[k] == DEBOUNCE_SCANS) {
				log_line("PHIM KIT %d (hang %d, cot %d) = %s  (raw 0x%04X)", k + 1, k / 4 + 1,
					 k % 4 + 1, keypad_label[k], raw);
				if (k != KEY_ADMIN) {
					key_event(k);
				}
			} else if (k == KEY_ADMIN && count[k] == HOLD_SCANS) {
				app_post(EV_ADMIN, 0, SRC_KIT);
			}
		}
	}
}

K_THREAD_DEFINE(keypad_tid, 1024, thread_keypad, NULL, NULL, NULL, 6, 0, K_TICKS_FOREVER);

int keypad_init(void)
{
	if (!device_is_ready(spi) || !gpio_is_ready_dt(&btn_load) || !gpio_is_ready_dt(&ld_latch)) {
		return -ENODEV;
	}
	if (gpio_pin_configure_dt(&btn_load, GPIO_OUTPUT_ACTIVE) < 0 ||
	    gpio_pin_configure_dt(&ld_latch, GPIO_OUTPUT_INACTIVE) < 0) {
		return -EIO;
	}
	led7_set_text("----");
	k_thread_start(keypad_tid);
	return 0;
}
