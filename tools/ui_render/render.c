/* render.c - vẽ giao diện LCD của firmware (ui.c) ra file ảnh PPM để đưa vào báo cáo */
#include <stdio.h>
#include "../../firmware/src/ui.c"
#include "../../firmware/src/font8x16.h"

static uint16_t fb[LCD_H][LCD_W];
void lcd_fill(int x, int y, int w, int h, uint16_t c)
{ for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) if (i >= 0 && i < LCD_W && j >= 0 && j < LCD_H) fb[j][i] = c; }
void lcd_rect(int x, int y, int w, int h, uint16_t c)
{ lcd_fill(x, y, w, 1, c); lcd_fill(x, y + h - 1, w, 1, c); lcd_fill(x, y, 1, h, c); lcd_fill(x + w - 1, y, 1, h, c); }
void lcd_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int k)
{
	for (; *s && x + 8 * k <= LCD_W; s++, x += 8 * k) {
		const uint8_t *g = font8x16[(*s < 32 || *s > 126 ? '?' : *s) - 32];
		for (int r = 0; r < 16 * k; r++) for (int c = 0; c < 8 * k; c++)
			lcd_fill(x + c, y + r, 1, 1, (g[r / k] & (0x80 >> (c / k))) ? fg : bg);
	}
}
void led7_set_text(const char *s) { (void)s; }
void log_line(const char *f, ...) { (void)f; }
int lcd_init(uint16_t *id) { (void)id; return 0; }

static void save(const char *name)
{
	FILE *f = fopen(name, "wb");
	fprintf(f, "P6 %d %d 255\n", LCD_W, LCD_H);
	for (int y = 0; y < LCD_H; y++) for (int x = 0; x < LCD_W; x++) {
		uint16_t c = fb[y][x];
		uint8_t px[3] = { (uint8_t)((c >> 8) & 0xF8), (uint8_t)((c >> 3) & 0xFC), (uint8_t)((c << 3) & 0xF8) };
		fwrite(px, 1, 3, f);
	}
	fclose(f);
}

static void scene(struct ui_snap *s, const char *name)
{
	draw_header(s); draw_credit(s);
	if (s->state == ST_ADMIN || s->state == ST_ADMIN_PIN || s->state == ST_ADMIN_LOCK) draw_admin(s); else draw_grid(s);
	draw_msg(s); save(name);
}

int main(void)
{
	static struct ui_snap s;
	vm_defaults(&s.rec);
	s.vend_slot = -1;
	s.state = ST_CREDIT; s.rec.credit = 70; s.rec.hopper = 18;
	s.rec.stock[8] = 0; s.rec.stock[4] = 2; s.rec.stock[1] = 7; s.rec.stock[6] = 4; s.rec.fault_mask = 1u << 2;
	strcpy(s.msg, "O 9 da HET - chon o khac"); s.msg_kind = 2;
	scene(&s, "lcd_khach.ppm");

	s.state = ST_VENDING; s.vend_slot = 5; strcpy(s.msg, "Dang nha san pham o 5..."); s.msg_kind = 1;
	scene(&s, "lcd_nha_hang.ppm");

	s.state = ST_ADMIN; s.rec.credit = 0; s.menu = 1; s.vend_slot = -1; s.rec.cash20 = 6; s.rec.cash50 = 9; s.rec.total_sold = 520;
	strcpy(s.msg, "NAP HANG: chon o (1-9) de nap day, OK = nap day ca 9 o"); s.msg_kind = 0;
	scene(&s, "lcd_bao_tri.ppm");

	s.state = ST_OOS; s.menu = 0; memset(s.rec.stock, 0, sizeof(s.rec.stock)); s.rec.fault_mask = 0;
	strcpy(s.msg, "NGUNG PHUC VU: HET HANG - LIEN HE BAO TRI"); s.msg_kind = 2;
	scene(&s, "lcd_het_hang.ppm");
	return 0;
}
