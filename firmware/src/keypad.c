/*
 * keypad.c - 16 phím + LED đồng hồ (7 đoạn, 4 số) trên kit BKIT ARM4
 *
 * Theo Quick Start Guide mục 5.2 (bảng 3, hình 27-28):
 *   - SPI1: PB3 SCK, PB4 MISO, PB5 MOSI; BTN_LOAD = PD3, LD_LATCH = PG6.
 *   - Phím: HAI IC dịch nối tiếp (hình 28) chỉ nối SCK, BTN_LOAD và MISO -> MCU chỉ
 *     ĐỌC, không quét hàng/cột. (Hình ghi "74HC595" nhưng cách nối là IC vào song
 *     song - ra nối tiếp, kiểu 74HC165.) Mỗi phím là một bit riêng, có điện trở kéo lên:
 *     bit = 0 là đang nhấn. BTN_LOAD = 0 chốt cả 16 phím, = 1 cho phép dịch ra MISO.
 *   - LED đồng hồ (hình 27): 74HC595 nhận qua MOSI, LD_LATCH lên 1 để chốt.
 * Mỗi 2 ms thread này làm MỘT lần trao đổi 2 byte: vừa gửi một chữ số LED (quét lần
 * lượt 4 chữ số) vừa đọc 16 phím. Chỉ thread này dùng SPI1.
 *
 * Bố trí phím theo nhãn in trên kit:
 *     nhãn:  1  2  3  ▲          chức năng:  ô1 ô2 ô3 +10k
 *            4  5  6  ▼                      ô4 ô5 ô6 +20k
 *            7  8  9  ▶                      ô7 ô8 ô9 +50k
 *            E  0  B  ◀                      OK  ADMIN(giữ 2 s)  BACK  HUY
 *
 * Quy tắc nhấn:
 *   - Chống dội 30 ms; mỗi lần nhấn chỉ sinh MỘT sự kiện (giữ không lặp lại).
 *   - Nhấn từ 2 phím trở lên cùng lúc: bỏ qua (tránh bấm nhầm khi chạm hai phím).
 *   - Mỗi phím được chấp nhận kêu "tích" ngắn.
 *   - ADMIN: giữ 2 s mới vào bảo trì; buông sớm thì báo phải giữ.
 *
 * Thứ tự bit -> vị trí phím phụ thuộc cách đi dây trên kit. Gõ 'p' trên Serial Monitor để
 * DÒ PHÍM: lần lượt nhấn 16 phím theo vị trí, chương trình tự lập bảng, dùng ngay và
 * lưu vào EEPROM (địa chỉ 0x0200) để lần sau khởi động tự nạp lại.
 */
#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/util.h>
#include <zephyr/sys/atomic.h>

#include "app.h"

#define SCAN_MS        2
#define DEBOUNCE_SCANS 15        /* 30 ms */
#define HOLD_SCANS     1000      /* 2 s */
#define NUM_KEYS       16
#define KEY_ADMIN      13        /* phím '0' */

static const struct device *const spi = DEVICE_DT_GET(DT_NODELABEL(spi1));
static const struct gpio_dt_spec btn_load = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), btn_load_gpios);
static const struct gpio_dt_spec ld_latch = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), ld_latch_gpios);

static const struct spi_config spi_cfg = {
	.frequency = 1000000,
	.operation = SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB,
};

/*
 * Bit thứ i (i = 0 là bit đọc ra đầu tiên) ứng với phím vị trí key_of_bit[i]
 * (0..15, trái sang phải, trên xuống dưới). Bảng mặc định theo code mẫu của kit;
 * nếu sai thì dùng chế độ dò phím ('p'), không cần sửa code.
 */
static const uint8_t key_of_bit_default[NUM_KEYS] = {
	4, 5, 6, 7,     3, 2, 1, 0,     12, 13, 14, 15,     11, 10, 9, 8,
};
static uint8_t key_of_bit[NUM_KEYS];
static bool keymap_from_eeprom;

#define KEYMAP_ADDR  0x0200            /* ngoài 2 trang bản ghi máy (0x0000, 0x0080) */
#define KEYMAP_MAGIC 0x32504D4Bu       /* "KMP2" (bản cũ đọc sai thứ tự byte -> bỏ) */
struct keymap_rec {
	uint32_t magic;
	uint8_t map[NUM_KEYS];
	uint16_t crc;
} __packed;

static atomic_t cal_req;               /* 1 = yêu cầu dò phím, 2 = huỷ khi đang dò */
static atomic_t cal_running;

const char *const keypad_label[NUM_KEYS] = {
	"1", "2", "3", "UP=+10k",
	"4", "5", "6", "DOWN=+20k",
	"7", "8", "9", "RIGHT=+50k",
	"E=OK", "0=ADMIN", "B=BACK", "LEFT=HUY",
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
	} else if (k == 12) {
		app_post(EV_OK, 0, SRC_KIT);       /* E */
	} else if (k == 14) {
		app_post(EV_BACK, 0, SRC_KIT);     /* B */
	} else if (k == 15) {
		app_post(EV_CANCEL, 0, SRC_KIT);   /* ◀ */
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

/*
 * Theo code mẫu led7_Scan() của kit: gửi uint16 little-endian = byte THẤP trước.
 *   byte thấp (gửi trước): chọn chữ số, tích cực mức 0: số 0 bit6, số 1 bit5, số 2 bit4,
 *                          số 3 bit7; bit3 = dấu ':' (0 = sáng); bit 0..2 giữ 1.
 *   byte cao (gửi sau)   : đoạn, tích cực mức 0: a = bit7, b = bit6 ... g = bit1, chấm = bit0
 *                          (vd. '0' = 0x03, '1' = 0x9F như bảng mẫu).
 */
static void led_word(int pos, uint8_t tx[2])
{
	static const uint8_t dig_sel[4] = { 0x40, 0x20, 0x10, 0x80 };
	uint8_t seg = led_seg[pos];      /* bit0..6 = a..g, bit7 = chấm */
	uint8_t kit = 0;

	for (int j = 0; j < 7; j++) {
		if (seg & BIT(j)) {
			kit |= (uint8_t)BIT(7 - j);
		}
	}
	if (seg & BIT(7)) {
		kit |= 0x01;
	}
	tx[0] = (uint8_t)~dig_sel[pos];  /* các số khác tắt, dấu ':' tắt */
	tx[1] = (uint8_t)~kit;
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
		/* Như code mẫu của kit: HAL_SPI_Receive(&hspi1, &u16, 2) -> byte đầu là byte THẤP */
		*raw = ((uint16_t)rx[1] << 8) | rx[0];
		if (IS_ENABLED(CONFIG_VM_LED7)) {
			gpio_pin_set_dt(&ld_latch, 1);   /* chốt chữ số LED vừa gửi */
			k_busy_wait(1);
			gpio_pin_set_dt(&ld_latch, 0);
		}
	}
	return ret;
}

/* Một lần quét: gửi chữ số LED kế tiếp, đọc 16 phím. raw: bit 15 = bit đọc ra đầu tiên */
static int scan_once(uint16_t *raw)
{
	static int pos;
	uint8_t tx[2] = { 0, 0 };

	k_msleep(SCAN_MS);
	if (IS_ENABLED(CONFIG_VM_LED7)) {
		led_word(pos, tx);
		pos = (pos + 1) & 3;
	}
	return xfer(tx, raw);
}

static inline bool bit_down(uint16_t raw, int i)
{
	return !(raw & (0x8000u >> i));
}

static int count_down(uint16_t raw)
{
	return NUM_KEYS - __builtin_popcount(raw);
}

/* ---------------------------------------------------------------- dò phím */
static bool cal_aborted(void)
{
	return atomic_cas(&cal_req, 2, 0);
}

/* Chờ buông hết phím (ổn định 60 ms). false nếu quá giờ / bị huỷ */
static bool cal_wait_release(void)
{
	int stable = 0;

	for (int t = 0; t < 20000 / SCAN_MS; t++) {
		uint16_t raw;

		if (cal_aborted()) {
			return false;
		}
		if (scan_once(&raw) != 0) {
			continue;
		}
		stable = (raw == 0xFFFF) ? stable + 1 : 0;
		if (stable >= 30) {
			return true;
		}
	}
	return false;
}

/* Chờ đúng MỘT phím được nhấn ổn định; trả về chỉ số bit, -1 nếu quá giờ / huỷ */
static int cal_wait_press(void)
{
	int last = -1, stable = 0;

	for (int t = 0; t < 20000 / SCAN_MS; t++) {
		uint16_t raw;
		int bit = -1;

		if (cal_aborted()) {
			return -1;
		}
		if (scan_once(&raw) != 0 || raw == 0x0000) {
			continue;
		}
		if (count_down(raw) == 1) {
			for (int i = 0; i < NUM_KEYS; i++) {
				if (bit_down(raw, i)) {
					bit = i;
				}
			}
		}
		stable = (bit >= 0 && bit == last) ? stable + 1 : 0;
		last = bit;
		if (stable >= DEBOUNCE_SCANS) {
			return bit;
		}
	}
	return -1;
}

static void keymap_print(void)
{
	log_line("  key_of_bit[16] = { %d, %d, %d, %d,  %d, %d, %d, %d,  %d, %d, %d, %d,  %d, %d, %d, %d };",
		 key_of_bit[0], key_of_bit[1], key_of_bit[2], key_of_bit[3],
		 key_of_bit[4], key_of_bit[5], key_of_bit[6], key_of_bit[7],
		 key_of_bit[8], key_of_bit[9], key_of_bit[10], key_of_bit[11],
		 key_of_bit[12], key_of_bit[13], key_of_bit[14], key_of_bit[15]);
}

static void run_calibration(void)
{
	uint8_t map[NUM_KEYS];
	uint16_t used = 0;

	atomic_set(&cal_running, 1);
	log_line("==== DO PHIM: nhan lan luot 16 phim THEO VI TRI (trai->phai, tren->duoi) ====");
	log_line("     Moi phim 20 s; go 'p' lan nua de huy. Trong luc do, phim khong dieu khien may.");

	for (int k = 0; k < NUM_KEYS; k++) {
		int bit;

		if (!cal_wait_release()) {
			goto abort;
		}
		log_line("DO PHIM %2d/16: nhan phim HANG %d, COT %d (se la '%s')", k + 1, k / 4 + 1,
			 k % 4 + 1, keypad_label[k]);
		while (1) {
			bit = cal_wait_press();
			if (bit < 0) {
				goto abort;
			}
			if (!(used & BIT(bit))) {
				break;
			}
			log_line("  phim nay (bit %d) da gan cho vi tri khac - buong ra, nhan phim HANG %d, COT %d",
				 bit, k / 4 + 1, k % 4 + 1);
			buzzer_beep(false);
			if (!cal_wait_release()) {
				goto abort;
			}
		}
		used |= BIT(bit);
		map[bit] = (uint8_t)k;
		buzzer_click();
		log_line("  -> bit %d = '%s'", bit, keypad_label[k]);
	}

	memcpy(key_of_bit, map, sizeof(map));
	keymap_from_eeprom = false;
	log_line("DO PHIM XONG - ban do moi da dung ngay. Bang de chep vao keypad.c (neu muon):");
	keymap_print();
	app_cmd(CMD_KEYMAP_SAVE, 0);    /* thread FSM ghi EEPROM (chỉ một thread dùng I2C) */
	buzzer_beep(true);
	cal_wait_release();             /* không để phím cuối thành một lần nhấn thật */
	atomic_set(&cal_running, 0);
	return;

abort:
	log_line("DO PHIM: da huy / qua gio - giu ban do cu");
	buzzer_beep(false);
	atomic_set(&cal_running, 0);
}

/* ---------------------------------------------------------------- quét bình thường */
static void thread_keypad(void *p1, void *p2, void *p3)
{
	uint16_t count[NUM_KEYS] = { 0 };
	bool stuck_reported = false;
	bool chord_reported = false;

	ARG_UNUSED(p1); ARG_UNUSED(p2); ARG_UNUSED(p3);

	while (1) {
		uint16_t raw;
		int n_down;

		if (atomic_cas(&cal_req, 1, 0)) {
			run_calibration();
			memset(count, 0, sizeof(count));
			continue;
		}
		if (scan_once(&raw) != 0) {
			continue;
		}
		if (raw == 0x0000) {    /* cả 16 phím cùng "nhấn": MISO kẹt ở 0 */
			if (!stuck_reported) {
				log_line("CANH BAO: phim doc ra 0x0000 (MISO/BTN_LOAD?) - bo qua");
				stuck_reported = true;
			}
			continue;
		}
		n_down = count_down(raw);
		if (n_down == 0) {
			chord_reported = false;
		}

		for (int i = 0; i < NUM_KEYS; i++) {
			int k = key_of_bit[i];

			if (!bit_down(raw, i)) {
				if (k == KEY_ADMIN && count[k] >= DEBOUNCE_SCANS && count[k] < HOLD_SCANS &&
				    n_down == 0) {
					log_line("PHIM KIT ADMIN: buong som - phai GIU 2 giay de vao bao tri");
					buzzer_beep(false);
				}
				count[k] = 0;
				continue;
			}
			if (count[k] < 0xFFFF) {
				count[k]++;
			}
			if (n_down > 1) {
				/* nhiều phím cùng lúc: không sinh sự kiện, ADMIN phải giữ lại từ đầu */
				if (count[k] >= DEBOUNCE_SCANS && !chord_reported) {
					log_line("PHIM KIT: dang nhan %d phim cung luc - bo qua (raw 0x%04X)",
						 n_down, raw);
					chord_reported = true;
				}
				if (count[k] >= DEBOUNCE_SCANS) {
					count[k] = HOLD_SCANS + 1;   /* đánh dấu: đợi buông hẳn */
				}
				continue;
			}
			if (count[k] == DEBOUNCE_SCANS) {
				log_line("PHIM KIT %d (hang %d, cot %d) = %s  (raw 0x%04X)", k + 1, k / 4 + 1,
					 k % 4 + 1, keypad_label[k], raw);
				buzzer_click();
				if (k == KEY_ADMIN) {
					log_line("  giu tiep ADMIN 2 giay de vao bao tri...");
				} else {
					key_event(k);
				}
			} else if (k == KEY_ADMIN && count[k] == HOLD_SCANS) {
				buzzer_beep(true);
				app_post(EV_ADMIN, 0, SRC_KIT);
			}
		}
	}
}

K_THREAD_DEFINE(keypad_tid, 1024, thread_keypad, NULL, NULL, NULL, 6, 0, K_TICKS_FOREVER);

void keypad_cal_start(void)
{
	/* gọi lại khi đang dò = huỷ */
	atomic_set(&cal_req, atomic_get(&cal_running) ? 2 : 1);
}

bool keypad_cal_busy(void)
{
	return atomic_get(&cal_running) != 0;
}

/* Gọi từ thread FSM (thread duy nhất dùng EEPROM) */
int keypad_map_save(void)
{
	struct keymap_rec r = { .magic = KEYMAP_MAGIC };
	int ret;

	if (!eeprom_present()) {
		log_line("Ban do phim: khong co EEPROM - chi dung den khi tat may");
		return -ENODEV;
	}
	memcpy(r.map, key_of_bit, NUM_KEYS);
	r.crc = vm_crc16(&r, offsetof(struct keymap_rec, crc));
	ret = eeprom_store.write(NULL, KEYMAP_ADDR, &r, sizeof(r));
	log_line("Ban do phim: %s EEPROM 0x%04X", ret == 0 ? "da luu vao" : "LOI ghi", KEYMAP_ADDR);
	if (ret == 0) {
		keymap_from_eeprom = true;
	}
	return ret;
}

/* Bảng chỉ hợp lệ khi là một hoán vị của 0..15 */
static bool keymap_valid(const uint8_t *m)
{
	uint16_t seen = 0;

	for (int i = 0; i < NUM_KEYS; i++) {
		if (m[i] >= NUM_KEYS || (seen & BIT(m[i]))) {
			return false;
		}
		seen |= BIT(m[i]);
	}
	return true;
}

static void keymap_load(void)
{
	struct keymap_rec r;

	memcpy(key_of_bit, key_of_bit_default, NUM_KEYS);
	keymap_from_eeprom = false;
	if (!eeprom_present() || eeprom_store.read(NULL, KEYMAP_ADDR, &r, sizeof(r)) != 0) {
		return;
	}
	if (r.magic == KEYMAP_MAGIC && r.crc == vm_crc16(&r, offsetof(struct keymap_rec, crc)) &&
	    keymap_valid(r.map)) {
		memcpy(key_of_bit, r.map, NUM_KEYS);
		keymap_from_eeprom = true;
	}
}

const char *keypad_map_source(void)
{
	return keymap_from_eeprom ? "da do (EEPROM)" : "mac dinh";
}

int keypad_init(void)
{
	keymap_load();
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
