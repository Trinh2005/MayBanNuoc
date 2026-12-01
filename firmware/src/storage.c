/*
 * storage.c - EEPROM AT24C512 và RTC DS3231 trên I2C1 (PB6 SCL, PB7 SDA)
 *
 * EEPROM: ghi theo trang 128 byte, sau mỗi lần ghi chờ chip ghi xong (thăm dò
 * ACK, tối đa 20 ms). Nếu không tìm thấy EEPROM, dùng 256 byte RAM (máy vẫn
 * chạy đúng nhưng mất dữ liệu khi tắt nguồn) và báo trên log / màn hình.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>

#include "app.h"

static const struct device *const i2c = DEVICE_DT_GET(DT_NODELABEL(i2c1));
static bool ee_ok;
static uint8_t ram_mem[256];

#define EE_ADDR   CONFIG_VM_EEPROM_I2C_ADDR
#define EE_PAGE   128
#define RTC_ADDR  0x68

static int ee_read(void *ctx, uint16_t addr, void *buf, size_t len)
{
	ARG_UNUSED(ctx);
	if (!ee_ok) {
		if (addr + len > sizeof(ram_mem)) {
			return -EINVAL;
		}
		memcpy(buf, &ram_mem[addr], len);
		return 0;
	}
	uint8_t a[2] = { (uint8_t)(addr >> 8), (uint8_t)addr };

	return i2c_write_read(i2c, EE_ADDR, a, 2, buf, len);
}

static int ee_wait_ready(void)
{
	uint8_t a[2] = { 0, 0 }, d;

	for (int i = 0; i < 20; i++) {
		k_msleep(1);
		if (i2c_write_read(i2c, EE_ADDR, a, 2, &d, 1) == 0) {
			return 0;
		}
	}
	return -ETIMEDOUT;
}

static int ee_write(void *ctx, uint16_t addr, const void *buf, size_t len)
{
	const uint8_t *p = buf;

	ARG_UNUSED(ctx);
	if (!ee_ok) {
		if (addr + len > sizeof(ram_mem)) {
			return -EINVAL;
		}
		memcpy(&ram_mem[addr], buf, len);
		return 0;
	}
	while (len) {
		size_t n = EE_PAGE - (addr % EE_PAGE);
		uint8_t tx[2 + EE_PAGE];

		if (n > len) {
			n = len;
		}
		tx[0] = (uint8_t)(addr >> 8);
		tx[1] = (uint8_t)addr;
		memcpy(&tx[2], p, n);
		if (i2c_write(i2c, tx, n + 2, EE_ADDR) != 0 || ee_wait_ready() != 0) {
			return -EIO;
		}
		addr += n;
		p += n;
		len -= n;
	}
	return 0;
}

const vm_store_t eeprom_store = { ee_read, ee_write, NULL };

bool eeprom_present(void)
{
	return ee_ok;
}

int eeprom_init(void)
{
	uint8_t a[2] = { 0, 0 }, d;

	memset(ram_mem, 0xFF, sizeof(ram_mem));   /* RAM thay thế = EEPROM trống */
	if (!device_is_ready(i2c)) {
		return -ENODEV;
	}
	if (i2c_write_read(i2c, EE_ADDR, a, 2, &d, 1) != 0) {
		return -EIO;
	}
	ee_ok = true;
	return 0;
}

/* ---------------------------------------------------------------- DS3231 */
static bool rtc_ok;

static uint8_t bcd(uint8_t v)
{
	return (uint8_t)((v >> 4) * 10 + (v & 0x0F));
}

bool rtc_now(uint32_t *sec, uint8_t *hh, uint8_t *mm, uint8_t *ss)
{
	uint8_t reg = 0, t[3];

	if (!rtc_ok || i2c_write_read(i2c, RTC_ADDR, &reg, 1, t, 3) != 0) {
		return false;
	}
	uint8_t s = bcd(t[0] & 0x7F), m = bcd(t[1] & 0x7F), h = bcd(t[2] & 0x3F);

	if (sec) *sec = (uint32_t)h * 3600 + m * 60 + s;
	if (hh) *hh = h;
	if (mm) *mm = m;
	if (ss) *ss = s;
	return true;
}

int rtc_init(void)
{
	uint8_t reg = 0, t;

	if (!device_is_ready(i2c) || i2c_write_read(i2c, RTC_ADDR, &reg, 1, &t, 1) != 0) {
		return -ENODEV;
	}
	rtc_ok = true;
	return 0;
}
