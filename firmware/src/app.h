/*
 * app.h - Khai báo dùng chung của firmware máy bán nước (Zephyr, BKIT ARM4)
 *
 * Kiến trúc hướng sự kiện:
 *   ISR UART, thread quét phím, k_timer, bộ giả lập động cơ / nhả tiền
 *        --(app_post, K_NO_WAIT)--> evt_q --> thread_fsm (DUY NHẤT gọi vm_step)
 *   thread_fsm thực hiện hành động (Y0, Y1, còi, timer) rồi chép ảnh trạng thái
 *   cho thread_ui (LCD, LED 7 đoạn) và đẩy dòng log cho thread_logger (UART).
 */
#ifndef APP_H
#define APP_H

#include <stdbool.h>
#include <stdint.h>

#include "vm_core.h"

/* ---------------------------------------------------------------- sự kiện */
enum app_src { SRC_KIT = 0, SRC_PC, SRC_TIMER, SRC_SIM, SRC_SCRIPT, SRC_SENSOR };

/* Đưa một sự kiện vào hàng đợi (gọi được từ ISR). Trả 0 nếu thành công. */
int app_post(uint8_t type, uint8_t arg, enum app_src src);

/* Lệnh phụ trợ (không phải sự kiện của máy bán hàng) */
enum app_cmd {
	CMD_INFO = 1,     /* in trạng thái đầy đủ */
	CMD_HELP,
	CMD_SELFTEST,
	CMD_DEMO,
	CMD_JAM_VEND,     /* lần nhả hàng kế tiếp bị kẹt */
	CMD_JAM_PAY,      /* lần nhả tiền kế tiếp bị kẹt */
	CMD_LOG_DUMP,     /* in nhật ký giao dịch */
	CMD_BAD_KEY,
	CMD_KEY_CAL,      /* bắt đầu / huỷ dò phím trên kit */
	CMD_KEYMAP_SAVE,  /* lưu bản đồ phím vừa dò vào EEPROM */
	CMD_FACTORY,      /* 'z' hai lần: xoá dữ liệu máy, khởi động lại */
};
int app_cmd(uint8_t cmd, uint8_t arg);

/* Một ký tự từ Serial Monitor hoặc mã phím trên kit -> sự kiện / lệnh */
void app_key_char(char c, enum app_src src);

/* ---------------------------------------------------------------- ảnh trạng thái cho UI */
struct ui_snap {
	uint32_t seq;          /* tăng mỗi lần đổi */
	vm_state_t state;
	uint8_t oos_reason;
	vm_rec_t rec;
	uint8_t menu, menu_slot, pin_n;
	char msg[96];          /* câu thông báo gần nhất */
	uint8_t msg_kind;      /* 0 thường, 1 tốt, 2 lỗi */
	int8_t vend_slot;      /* ô đang nhả, -1 nếu không */
	bool eeprom_ok, lcd_ok, rtc_ok;
	uint16_t lcd_id;
};
void ui_publish(const struct ui_snap *s);
void ui_get(struct ui_snap *s);
int ui_init(void);         /* khởi động LCD + thread UI */
extern uint16_t ui_lcd_id;  /* ID chip LCD đọc được */

/* ---------------------------------------------------------------- nhật ký */
void log_line(const char *fmt, ...);   /* gọi từ thread (không từ ISR) */
void log_raw(const char *fmt, ...);    /* in thẳng, dùng lúc khởi động */

/* nhật ký giao dịch trong RAM (xem ở menu bảo trì mục 6) */
struct audit {
	uint32_t t;        /* giây (RTC nếu có, ngược lại thời gian chạy) */
	uint8_t ev, arg, state_from, state_to, trans;
	uint8_t credit;
};
void audit_add(const struct audit *a);
int  audit_get(int idx_from_newest, struct audit *a);   /* 0 = mới nhất */

/* ---------------------------------------------------------------- phần cứng */
int  keypad_init(void);
void keypad_cal_start(void);           /* dò thứ tự 16 phím (gọi lần nữa = huỷ) */
bool keypad_cal_busy(void);
int  keypad_map_save(void);            /* chỉ gọi từ thread FSM */
const char *keypad_map_source(void);
void led7_set_text(const char *s4);    /* 4 ký tự: 0-9, '-', ' ', 'P', 'E', 'A' ... */

int  eeprom_init(void);
extern const vm_store_t eeprom_store;  /* AT24C512 qua I2C1; RAM nếu không có */
bool eeprom_present(void);

int  rtc_init(void);
bool rtc_now(uint32_t *sec_of_day, uint8_t *hh, uint8_t *mm, uint8_t *ss);

void buzzer_init(void);
void buzzer_beep(bool ok);
void buzzer_click(void);

int  outputs_init(void);
void out_motor(bool on);   /* Y0 */
void out_payout(bool on);  /* Y1 */
void out_heartbeat_toggle(void);

int  inputs_init(void);    /* X0 = cảm biến rơi hàng, X1 = công tắc cửa (tuỳ chọn) */

/* ---------------------------------------------------------------- LCD (lcd.c) */
#define LCD_W 240
#define LCD_H 320
int  lcd_init(uint16_t *id_out);
void lcd_fill(int x, int y, int w, int h, uint16_t color);
void lcd_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale);
void lcd_rect(int x, int y, int w, int h, uint16_t color);

#define RGB565(r, g, b) (uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

/* ---------------------------------------------------------------- tự kiểm tra trên kit */
int selftest_run(void);    /* trả số lỗi */

/* Bảng chữ của phím trên kit (keypad.c), dùng để in bảng phím */
extern const char *const keypad_label[16];

#endif /* APP_H */
