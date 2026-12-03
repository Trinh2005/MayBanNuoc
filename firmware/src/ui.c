/*
 * ui.c - Giao diện trên LCD 240x320 và LED đồng hồ 4 số
 *
 * thread_ui chỉ ĐỌC ảnh trạng thái do thread_fsm gửi sang (ui_publish), không
 * bao giờ đụng vào lõi. LCD hỏng hay không có thì máy vẫn chạy đủ chức năng
 * (log UART + LED đồng hồ + còi).
 *
 * Bố cục (dọc):
 *   0..27    thanh tiêu đề: tên máy + trạng thái
 *   28..75   số dư (chữ lớn) + số tờ 10k để thối
 *   76..255  lưới 3x3: số ô, giá, còn bao nhiêu / HẾT / LỖI  (bảo trì: menu)
 *   256..319 dòng thông báo (màu theo loại)
 */
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>

#include "app.h"

#define C_BG     RGB565(16, 24, 40)
#define C_BAR    RGB565(20, 90, 200)
#define C_WHITE  0xFFFF
#define C_TEXT   RGB565(230, 236, 245)
#define C_DIM    RGB565(140, 150, 165)
#define C_OK     RGB565(30, 150, 80)
#define C_LOW    RGB565(230, 140, 20)
#define C_OUT    RGB565(90, 90, 95)
#define C_ERR    RGB565(200, 40, 40)
#define C_SEL    RGB565(250, 210, 40)
#define C_MSG0   RGB565(40, 52, 72)

static K_MUTEX_DEFINE(snap_lock);
static struct ui_snap shared;
uint16_t ui_lcd_id;

void ui_publish(const struct ui_snap *s)
{
	k_mutex_lock(&snap_lock, K_FOREVER);
	shared = *s;
	k_mutex_unlock(&snap_lock);
}

void ui_get(struct ui_snap *s)
{
	k_mutex_lock(&snap_lock, K_FOREVER);
	*s = shared;
	k_mutex_unlock(&snap_lock);
}

/* ---------------------------------------------------------------- LED đồng hồ */
static void update_led7(const struct ui_snap *s)
{
	char t[8];

	switch (s->state) {
	case ST_IDLE:
	case ST_CREDIT:
	case ST_VENDING:
		snprintf(t, sizeof(t), "%4u", s->rec.credit);
		break;
	case ST_PAYOUT:
		snprintf(t, sizeof(t), "-%3u", s->rec.pending * VM_NOTE);
		break;
	case ST_ADMIN_PIN:
		snprintf(t, sizeof(t), "P%.*s   ", s->pin_n, "---");
		break;
	case ST_ADMIN_LOCK:
		strcpy(t, "LLLL");
		break;
	case ST_ADMIN:
		snprintf(t, sizeof(t), "A  %u", s->menu);
		break;
	default:
		strcpy(t, "----");
		break;
	}
	led7_set_text(t);
}

/* ---------------------------------------------------------------- LCD */
static void text_wrap(int x, int y, int lines, const char *s, uint16_t fg, uint16_t bg)
{
	char line[31];
	int len = (int)strlen(s);

	for (int l = 0; l < lines && len > 0; l++) {
		int n = len > 29 ? 29 : len;

		if (n < len) {          /* ngắt ở khoảng trắng gần nhất */
			int k = n;

			while (k > 10 && s[k] != ' ') {
				k--;
			}
			if (s[k] == ' ') {
				n = k;
			}
		}
		memcpy(line, s, n);
		line[n] = 0;
		lcd_text(x, y + l * 18, line, fg, bg, 1);
		s += n;
		len -= n;
		while (*s == ' ') {
			s++;
			len--;
		}
	}
}

static void draw_header(const struct ui_snap *s)
{
	static const char *const st_vn[ST__COUNT] = {
		"KHOI DONG", "SAN SANG", "DA NHAN TIEN", "DANG NHA", "TRA TIEN",
		"NGUNG", "BAO TRI", "BI KHOA", "BAO TRI",
	};

	lcd_fill(0, 0, LCD_W, 28, C_BAR);
	lcd_text(6, 6, "MAY BAN NUOC", C_WHITE, C_BAR, 1);
	const char *n = st_vn[s->state];

	lcd_text(LCD_W - 6 - 8 * (int)strlen(n), 6, n, C_SEL, C_BAR, 1);
}

static void draw_credit(const struct ui_snap *s)
{
	char t[24];

	lcd_fill(0, 28, LCD_W, 48, C_BG);
	lcd_text(6, 32, "SO DU", C_DIM, C_BG, 1);
	snprintf(t, sizeof(t), "%uk", s->rec.credit);
	lcd_text(6, 44, t, C_WHITE, C_BG, 2);
	snprintf(t, sizeof(t), "To 10k: %u", s->rec.hopper);
	lcd_text(LCD_W - 6 - 8 * (int)strlen(t), 32, t, s->rec.hopper < VM_HOPPER_LOW ? C_LOW : C_DIM, C_BG, 1);
	if (s->rec.pending) {
		snprintf(t, sizeof(t), "Dang tra %uk", s->rec.pending * VM_NOTE);
		lcd_text(LCD_W - 6 - 8 * (int)strlen(t), 54, t, C_SEL, C_BG, 1);
	} else if (s->rec.hopper < VM_HOPPER_LOW) {
		lcd_text(LCD_W - 6 - 8 * 11, 54, "TIEN VUA DU", C_LOW, C_BG, 1);
	}
}

static void draw_grid(const struct ui_snap *s)
{
	const int x0 = 4, y0 = 78, cw = 77, ch = 58, gap = 2;

	lcd_fill(0, 76, LCD_W, 180, C_BG);
	for (int i = 0; i < VM_SLOTS; i++) {
		int x = x0 + (i % 3) * (cw + gap), y = y0 + (i / 3) * (ch + gap);
		bool fault = s->rec.fault_mask & (1u << i);
		uint8_t n = s->rec.stock[i];
		uint16_t bg = fault ? C_ERR : (n == 0 ? C_OUT : (n <= VM_LOW_STOCK ? C_LOW : C_OK));
		char t[16];

		lcd_fill(x, y, cw, ch, bg);
		if (s->vend_slot == i + 1) {
			lcd_rect(x, y, cw, ch, C_SEL);
			lcd_rect(x + 1, y + 1, cw - 2, ch - 2, C_SEL);
		}
		snprintf(t, sizeof(t), "%d", i + 1);
		lcd_text(x + 4, y + 4, t, C_WHITE, bg, 2);
		snprintf(t, sizeof(t), "%uk", s->rec.price[i]);
		lcd_text(x + cw - 4 - 8 * (int)strlen(t), y + 4, t, C_WHITE, bg, 1);
		if (fault) {
			strcpy(t, "LOI");
		} else if (n == 0) {
			strcpy(t, "HET");
		} else {
			snprintf(t, sizeof(t), "con %u", n);
		}
		lcd_text(x + cw - 4 - 8 * (int)strlen(t), y + 22, t, C_WHITE, bg, 1);
		/* thanh tồn kho 10 vạch */
		for (int k = 0; k < VM_SLOT_CAP; k++) {
			lcd_fill(x + 4 + k * 7, y + ch - 10, 5, 6, k < n ? C_WHITE : RGB565(0, 0, 0));
		}
	}
}

static void draw_admin(const struct ui_snap *s)
{
	char t[40];
	const vm_rec_t *r = &s->rec;

	lcd_fill(0, 76, LCD_W, 180, C_BG);
	if (s->state == ST_ADMIN_PIN || s->state == ST_ADMIN_LOCK) {
		lcd_text(6, 90, "CHE DO BAO TRI", C_SEL, C_BG, 1);
		lcd_text(6, 120, s->state == ST_ADMIN_LOCK ? "Bi khoa 30 giay" : "Nhap PIN (phim 1-9), E = OK", C_TEXT, C_BG, 1);
		snprintf(t, sizeof(t), "%.*s", s->pin_n, "****");
		lcd_text(6, 150, t, C_WHITE, C_BG, 2);
		lcd_text(6, 200, "<- = xoa   B = thoat", C_DIM, C_BG, 1);
		return;
	}
	lcd_text(6, 80, "BAO TRI - menu", C_SEL, C_BG, 1);
	static const char *const items[9] = {
		"1 Nap hang", "2 Dat gia", "3 Ket tien", "4 To 10k", "5 Thong ke",
		"6 Nhat ky", "7 Thu dong co", "8 Doi PIN", "9 Xoa loi",
	};
	for (int i = 0; i < 9; i++) {
		lcd_text(6 + (i % 2) * 118, 100 + (i / 2) * 18, items[i],
			 s->menu == i + 1 ? C_SEL : C_TEXT, C_BG, 1);
	}
	snprintf(t, sizeof(t), "Ket: 20k x%u  50k x%u", r->cash20, r->cash50);
	lcd_text(6, 196, t, C_DIM, C_BG, 1);
	snprintf(t, sizeof(t), "Doanh thu %luk  10k x%u", (unsigned long)r->total_sold, r->hopper);
	lcd_text(6, 214, t, C_DIM, C_BG, 1);
	int n = 0;

	for (int i = 0; i < VM_SLOTS && n < (int)sizeof(t) - 4; i++) {
		n += snprintf(t + n, sizeof(t) - n, "%u ", r->stock[i]);
	}
	lcd_text(6, 232, "Ton:", C_DIM, C_BG, 1);
	lcd_text(46, 232, t, C_TEXT, C_BG, 1);
}

static void draw_msg(const struct ui_snap *s)
{
	uint16_t bg = s->msg_kind == 2 ? C_ERR : (s->msg_kind == 1 ? C_OK : C_MSG0);

	lcd_fill(0, 256, LCD_W, 64, bg);
	text_wrap(4, 262, 3, s->msg, C_WHITE, bg);
}

static void thread_ui(void *a, void *b, void *c)
{
	static struct ui_snap s;
	uint32_t last = UINT32_MAX;
	bool lcd = (bool)(uintptr_t)a;

	ARG_UNUSED(b); ARG_UNUSED(c);
	while (1) {
		k_msleep(50);
		ui_get(&s);
		if (s.seq == last) {
			continue;
		}
		last = s.seq;
		update_led7(&s);
		if (!lcd) {
			continue;
		}
		draw_header(&s);
		draw_credit(&s);
		if (s.state == ST_ADMIN || s.state == ST_ADMIN_PIN || s.state == ST_ADMIN_LOCK) {
			draw_admin(&s);
		} else {
			draw_grid(&s);
		}
		draw_msg(&s);
	}
}

K_THREAD_STACK_DEFINE(ui_stack, 2048);
static struct k_thread ui_thread;

int ui_init(void)
{
	uint16_t id = 0;
	int ret = 0;

	if (IS_ENABLED(CONFIG_VM_LCD)) {
		ret = lcd_init(&id);
		ui_lcd_id = id;
		log_line("LCD: ID doc duoc 0x%04X (%s)", id,
			 id == 0x9341 ? "ILI9341" : (id >> 8) == 0x85 ? "ST7789" : "khong ro chip");
	} else {
		ret = -ENOTSUP;
	}
	k_thread_create(&ui_thread, ui_stack, K_THREAD_STACK_SIZEOF(ui_stack), thread_ui,
			(void *)(uintptr_t)(ret == 0 || IS_ENABLED(CONFIG_VM_LCD_FORCE)), NULL, NULL,
			10, 0, K_NO_WAIT);
	return ret;
}
