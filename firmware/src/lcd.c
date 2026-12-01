/*
 * lcd.c - LCD TFT 240x320 của kit BKIT ARM4, giao tiếp song song 16 bit qua FSMC
 *
 * Quick Start Guide mục 5.3 (Bảng 4): D0..D15 trên PD14 PD15 PD0 PD1 PE7..PE15
 * PD8 PD9 PD10; RD = PD4 (NOE), WR = PD5 (NWE), CS = PD7 (NE1), RS = PE3 (A19),
 * RESET = PC13, đèn nền BLK = PA8.
 *
 * FSMC bank 1, vùng NE1 bắt đầu ở 0x60000000. Bus 16 bit nên chân A19 ứng với
 * bit 20 của địa chỉ: ghi vào 0x60000000 -> RS = 0 (lệnh), 0x60100000 -> RS = 1
 * (dữ liệu). Zephyr chưa có driver cho kiểu nối này nên cấu hình thẳng thanh ghi.
 *
 * Chip điều khiển: chỉ dùng lệnh chuẩn MIPI DCS (chạy với ILI9341 và ST7789).
 * Đọc ID bằng lệnh 0xD3 (ILI93xx) rồi 0x04 (ST77xx) để in ra log.
 */
#include <zephyr/kernel.h>
#include <soc.h>

#include "app.h"
#include "font8x16.h"

#define LCD_CMD  (*(volatile uint16_t *)0x60000000u)
#define LCD_DATA (*(volatile uint16_t *)0x60100000u)

static void pin_af12(GPIO_TypeDef *port, uint32_t pins)
{
	for (int p = 0; p < 16; p++) {
		if (!(pins & (1u << p))) {
			continue;
		}
		port->MODER = (port->MODER & ~(3u << (2 * p))) | (2u << (2 * p));
		port->OSPEEDR |= 3u << (2 * p);
		port->OTYPER &= ~(1u << p);
		port->PUPDR &= ~(3u << (2 * p));
		port->AFR[p >> 3] = (port->AFR[p >> 3] & ~(0xFu << (4 * (p & 7)))) | (12u << (4 * (p & 7)));
	}
}

static void pin_out(GPIO_TypeDef *port, int p, int v)
{
	port->MODER = (port->MODER & ~(3u << (2 * p))) | (1u << (2 * p));
	port->BSRR = v ? (1u << p) : (1u << (p + 16));
}

static void fsmc_setup(void)
{
	RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOCEN | RCC_AHB1ENR_GPIODEN | RCC_AHB1ENR_GPIOEEN;
	RCC->AHB3ENR |= RCC_AHB3ENR_FSMCEN;
	(void)RCC->AHB3ENR;

	/* PD0 1 4 5 7 8 9 10 14 15, PE3 7..15 */
	pin_af12(GPIOD, BIT(0) | BIT(1) | BIT(4) | BIT(5) | BIT(7) | BIT(8) | BIT(9) | BIT(10) | BIT(14) | BIT(15));
	pin_af12(GPIOE, BIT(3) | BIT(7) | BIT(8) | BIT(9) | BIT(10) | BIT(11) | BIT(12) | BIT(13) | BIT(14) | BIT(15));

	/*
	 * SRAM/NOR, bus 16 bit, cho phép ghi. Thời gian chậm, an toàn cho cả đọc ID
	 * (HCLK 168 MHz: ADDSET 15 + DATAST 60 chu kỳ ~ 0,45 us mỗi lần truy cập).
	 */
	FSMC_Bank1->BTCR[0] = FSMC_BCR1_MBKEN | FSMC_BCR1_MWID_0 | FSMC_BCR1_WREN;
	FSMC_Bank1->BTCR[1] = (15u << FSMC_BTR1_ADDSET_Pos) | (60u << FSMC_BTR1_DATAST_Pos) |
			      (1u << FSMC_BTR1_BUSTURN_Pos);
}

static void cmd(uint16_t c)  { LCD_CMD = c; }
static void dat(uint16_t d)  { LCD_DATA = d; }
static uint16_t rd(void)     { return LCD_DATA; }

static void window(int x0, int y0, int x1, int y1)
{
	cmd(0x2A); dat(x0 >> 8); dat(x0 & 0xFF); dat(x1 >> 8); dat(x1 & 0xFF);
	cmd(0x2B); dat(y0 >> 8); dat(y0 & 0xFF); dat(y1 >> 8); dat(y1 & 0xFF);
	cmd(0x2C);
}

int lcd_init(uint16_t *id_out)
{
	uint16_t id;

	fsmc_setup();

	pin_out(GPIOA, 8, 1);       /* bật đèn nền */
	pin_out(GPIOC, 13, 0);      /* reset cứng */
	k_msleep(20);
	GPIOC->BSRR = BIT(13);
	k_msleep(120);

	/* Đọc ID: ILI9341 trả 0x00 0x93 0x41 sau byte giả; ST7789 qua lệnh 0x04: 0x85 0x85 0x52 */
	cmd(0xD3);
	(void)rd(); (void)rd();
	id = (uint16_t)((rd() & 0xFF) << 8);
	id |= rd() & 0xFF;
	if (id != 0x9341) {
		uint16_t a, b;

		cmd(0x04);
		(void)rd(); a = rd() & 0xFF; (void)rd(); b = rd() & 0xFF;
		if (a == 0x85) {
			id = (uint16_t)((a << 8) | b);
		}
	}
	if (id_out) {
		*id_out = id;
	}

	cmd(0x01);                  /* reset mềm */
	k_msleep(150);
	cmd(0x11);                  /* ra khỏi chế độ ngủ */
	k_msleep(120);
	cmd(0x3A); dat(0x55);       /* 16 bit/điểm ảnh, RGB565 */
	cmd(0x36); dat(CONFIG_VM_LCD_MADCTL);
	if (IS_ENABLED(CONFIG_VM_LCD_INVERT)) {
		cmd(0x21);
	}
	cmd(0x29);                  /* bật hiển thị */
	lcd_fill(0, 0, LCD_W, LCD_H, 0x0000);

	/* Không có LCD thì bus đọc ra toàn 0 hoặc toàn 1 */
	return (id == 0x0000 || id == 0xFFFF) ? -ENODEV : 0;
}

void lcd_fill(int x, int y, int w, int h, uint16_t color)
{
	if (w <= 0 || h <= 0) {
		return;
	}
	window(x, y, x + w - 1, y + h - 1);
	for (int i = w * h; i > 0; i--) {
		dat(color);
	}
}

void lcd_rect(int x, int y, int w, int h, uint16_t c)
{
	lcd_fill(x, y, w, 1, c);
	lcd_fill(x, y + h - 1, w, 1, c);
	lcd_fill(x, y, 1, h, c);
	lcd_fill(x + w - 1, y, 1, h, c);
}

void lcd_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale)
{
	for (; *s && x + 8 * scale <= LCD_W; s++, x += 8 * scale) {
		char c = (*s < 32 || *s > 126) ? '?' : *s;
		const uint8_t *g = font8x16[c - 32];

		window(x, y, x + 8 * scale - 1, y + 16 * scale - 1);
		for (int row = 0; row < 16 * scale; row++) {
			uint8_t bits = g[row / scale];

			for (int col = 0; col < 8 * scale; col++) {
				dat((bits & (0x80 >> (col / scale))) ? fg : bg);
			}
		}
	}
}
