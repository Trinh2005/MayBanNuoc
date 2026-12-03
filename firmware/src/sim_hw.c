/*
 * sim_hw.c - Phần cứng giả cho bản chạy trên PC (board native_sim)
 *
 * Thay cho keypad.c, io.c, storage.c, lcd.c. Dùng để chạy thử toàn bộ firmware
 * (vòng sự kiện, timer, giả lập động cơ / nhả tiền, kịch bản demo) không cần kit.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "app.h"

const char *const keypad_label[16] = {
	"1", "2", "3", "UP=+10k", "4", "5", "6", "DOWN=+20k", "7", "8", "9", "RIGHT=+50k",
	"E=OK", "0=ADMIN", "B=BACK", "LEFT=HUY",
};

int keypad_init(void) { return 0; }
void keypad_cal_start(void) { log_line("Do phim: chi co tren kit"); }
bool keypad_cal_busy(void) { return false; }
int keypad_map_save(void) { return 0; }
const char *keypad_map_source(void) { return "gia lap"; }

void led7_set_text(const char *s)
{
	static char last[5];

	if (memcmp(last, s, 4)) {
		memcpy(last, s, 4);
		log_line("  [LED dong ho] \"%.4s\"", s);
	}
}

static uint8_t mem[256];
static int rd(void *c, uint16_t a, void *b, size_t n) { ARG_UNUSED(c); memcpy(b, &mem[a], n); return 0; }
static int wr(void *c, uint16_t a, const void *b, size_t n) { ARG_UNUSED(c); memcpy(&mem[a], b, n); return 0; }
const vm_store_t eeprom_store = { rd, wr, NULL };
bool eeprom_present(void) { return false; }
int eeprom_init(void) { memset(mem, 0xFF, sizeof(mem)); return -ENODEV; }

int rtc_init(void) { return -ENODEV; }
bool rtc_now(uint32_t *s, uint8_t *h, uint8_t *m, uint8_t *x) { ARG_UNUSED(s); ARG_UNUSED(h); ARG_UNUSED(m); ARG_UNUSED(x); return false; }

void buzzer_init(void) {}
void buzzer_beep(bool ok) { ARG_UNUSED(ok); }

int outputs_init(void) { return 0; }
void out_motor(bool on)  { log_line("  [Y0 dong co] %s", on ? "BAT" : "tat"); }
void out_payout(bool on) { if (on) { log_line("  [Y1 nha to 10k]"); } }
void out_heartbeat_toggle(void) {}
int inputs_init(void) { return 0; }

int lcd_init(uint16_t *id) { if (id) *id = 0; return -ENODEV; }
void lcd_fill(int x, int y, int w, int h, uint16_t c) { ARG_UNUSED(x); ARG_UNUSED(y); ARG_UNUSED(w); ARG_UNUSED(h); ARG_UNUSED(c); }
void lcd_text(int x, int y, const char *s, uint16_t f, uint16_t b, int k) { ARG_UNUSED(x); ARG_UNUSED(y); ARG_UNUSED(s); ARG_UNUSED(f); ARG_UNUSED(b); ARG_UNUSED(k); }
void lcd_rect(int x, int y, int w, int h, uint16_t c) { ARG_UNUSED(x); ARG_UNUSED(y); ARG_UNUSED(w); ARG_UNUSED(h); ARG_UNUSED(c); }
