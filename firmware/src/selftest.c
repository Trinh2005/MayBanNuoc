/*
 * selftest.c - Tự kiểm tra lõi ngay trên kit (phím t)
 *
 * Chạy một bản lõi RIÊNG với bộ nhớ RAM giả, không đụng tới máy đang chạy.
 * Kiểm các tình huống chính: mua có thối, hết hàng giữ số dư, kẹt hoàn tiền,
 * mất điện giữa lúc nhả hàng, dữ liệu hỏng, luật tờ 10k, PIN.
 */
#include <string.h>

#include <zephyr/kernel.h>

#include "app.h"

static uint8_t mem[256];
static int fails, passes;

static int rd(void *c, uint16_t a, void *b, size_t n) { ARG_UNUSED(c); memcpy(b, &mem[a], n); return 0; }
static int wr(void *c, uint16_t a, const void *b, size_t n) { ARG_UNUSED(c); memcpy(&mem[a], b, n); return 0; }
static const vm_store_t ram = { rd, wr, NULL };
static vm_t t;
static vm_out_t o;

static void ev(uint8_t type, uint8_t arg)
{
	vm_event_t e = { type, arg };

	vm_step(&t, &e, &o);
	if (vm_check(&t)) {
		fails++;
		log_line("  SAI bat bien I%d sau %s", vm_check(&t), vm_event_name(type));
	}
}

static void pay_all(void)
{
	for (int i = 0; i < 20 && t.state == ST_PAYOUT; i++) {
		ev(EV_NOTE_OUT, 0);
	}
}

#define EXPECT(c, name) do { if (c) { passes++; } else { fails++; log_line("  SAI: %s", name); } } while (0)

int selftest_run(void)
{
	fails = passes = 0;
	memset(mem, 0xFF, sizeof(mem));
	vm_init(&t, &ram, &o);
	EXPECT(t.state == ST_IDLE && t.rec.stock[0] == 10, "khoi dong EEPROM trong");

	ev(EV_COIN, 50); ev(EV_NUM, 1); ev(EV_DROP_OK, 0);
	EXPECT(t.state == ST_PAYOUT && t.rec.pending == 4, "mua o 1 (10k) bang 50k -> thoi 4 to");
	pay_all();
	EXPECT(t.state == ST_IDLE && t.rec.stock[0] == 9, "mua xong, o 1 con 9");

	t.rec.stock[1] = 0;
	ev(EV_COIN, 20); ev(EV_NUM, 2);
	EXPECT(t.state == ST_CREDIT && t.rec.credit == 20 && o.msg == MSG_SOLD_OUT, "o HET: giu so du, khong nha");

	ev(EV_NUM, 3); ev(EV_TIMEOUT, TMR_MOTOR);
	EXPECT(t.rec.stock[2] == 10 && (t.rec.fault_mask & 4) && t.state == ST_PAYOUT, "ket: khong tru hang, khoa o, hoan");
	pay_all();

	ev(EV_COIN, 50); ev(EV_NUM, 4);
	vm_init(&t, &ram, &o);                   /* mất điện lúc đang nhả */
	EXPECT(t.state == ST_PAYOUT && t.rec.pending == 5 && (t.rec.fault_mask & 8), "mat dien khi nha: hoan 50k, khoa o 4");
	pay_all();

	ev(EV_COIN, 30);
	EXPECT(t.rec.credit == 0 && o.msg == MSG_REJ_INVALID, "tu choi tien la");
	t.rec.hopper = 0;
	ev(EV_COIN, 20);
	EXPECT(t.rec.credit == 0 && o.msg == MSG_REJ_CHANGE, "het to 10k: tu choi 20k");
	ev(EV_COIN, 10);
	EXPECT(t.rec.credit == 10, "van nhan to 10k");
	ev(EV_CANCEL, 0); pay_all();

	ev(EV_ADMIN, 0); ev(EV_NUM, 9); ev(EV_NUM, 9); ev(EV_NUM, 9); ev(EV_NUM, 9); ev(EV_OK, 0);
	EXPECT(t.state == ST_ADMIN_PIN && o.msg == MSG_PIN_WRONG, "sai PIN");
	ev(EV_NUM, 1); ev(EV_NUM, 2); ev(EV_NUM, 3); ev(EV_NUM, 4); ev(EV_OK, 0);
	EXPECT(t.state == ST_ADMIN, "dung PIN");
	ev(EV_BACK, 0);

	mem[VM_REC_ADDR_A + 9] ^= 0xFF;
	mem[VM_REC_ADDR_B + 9] ^= 0xFF;
	vm_init(&t, &ram, &o);
	EXPECT(t.state == ST_OOS && vm_all_unavailable(&t), "EEPROM hong ca hai: coi nhu het hang");

	log_line("  tu kiem tra: %d/%d muc dat", passes, passes + fails);
	return fails;
}
