/*
 * test_core.c - Unit test theo kịch bản cho lõi máy bán nước
 *
 * Mỗi kịch bản đưa một chuỗi sự kiện vào lõi và kiểm trạng thái, số dư, tồn kho,
 * hành động sinh ra. Sau MỌI bước đều kiểm toàn bộ bất biến (vm_check).
 * Cuối cùng in độ phủ chuyển trạng thái T1..T22.
 *
 * Build:  gcc -std=c11 -Wall -Wextra -I../core test_core.c ../core/vm_core.c -o test_core
 */
#include "harness.h"

static vm_t vm;
static vm_out_t out;
static fake_eeprom_t ee;
static vm_store_t st = { fe_read, fe_write, &ee };
static uint32_t cov[VM_TRANS_MAX + 1];

static void collect(void)
{
	for (int t = 1; t <= VM_TRANS_MAX; t++) {
		cov[t] += vm.trans_count[t];
	}
	memset(vm.trans_count, 0, sizeof(vm.trans_count));
}

static void boot_fresh(void)
{
	collect();
	fe_blank(&ee);
	vm_init(&vm, &st, &out);
}

static void reboot(void)   /* mất điện rồi có điện lại: đọc lại từ EEPROM */
{
	collect();
	vm_init(&vm, &st, &out);
}

static void ev(uint8_t t, uint8_t a)
{
	vm_event_t e = { t, a };

	vm_step(&vm, &e, &out);
	CHECK(vm_check(&vm) == 0, "bat bien I%d sai sau %s(%u), trang thai %s",
	      vm_check(&vm), vm_event_name(t), a, vm_state_name(vm.state));
}

#define COIN(v)  ev(EV_COIN, v)
#define SEL(n)   ev(EV_NUM, n)
#define DROP()   ev(EV_DROP_OK, 0)
#define NOTE()   ev(EV_NOTE_OUT, 0)
#define TMO(t)   ev(EV_TIMEOUT, t)
#define KEYOK()  ev(EV_OK, 0)
#define BACK()   ev(EV_BACK, 0)
#define CANCEL() ev(EV_CANCEL, 0)

/* trả hết các tờ đang chờ, trả về số tờ đã trả */
static int pay_all(void)
{
	int n = 0;

	while (vm.state == ST_PAYOUT && n < 100) {
		NOTE();
		n++;
	}
	return n;
}

static void login(void)
{
	ev(EV_ADMIN, 0);
	SEL(1); SEL(2); SEL(3); SEL(4);
	KEYOK();
}

/* mua trọn vẹn ô s với số tiền đưa vào 'coins' (mảng kết thúc bằng 0) */
static int buy(int s, const int *coins)
{
	for (; *coins; coins++) {
		COIN((uint8_t)*coins);
	}
	SEL((uint8_t)s);
	if (vm.state != ST_VENDING) {
		return -1;
	}
	DROP();
	if (vm.state == ST_CREDIT) {
		KEYOK();        /* mua xong: nhấn OK lấy tiền thối */
	}
	return pay_all();
}

#define TEST(name) static void name(void)
#define RUN(name) do { printf("- %s\n", #name); name(); } while (0)

/* ============================================================== khởi động */
TEST(t01_boot_blank)
{
	boot_fresh();
	CHECK(vm.state == ST_IDLE, "state %s", vm_state_name(vm.state));
	CHECK(out.msg == MSG_RECOVERED && out.msg_a == VM_RECOV_BLANK, "msg %u", out.msg);
	for (int i = 0; i < VM_SLOTS; i++) {
		CHECK(vm.rec.stock[i] == VM_SLOT_CAP, "stock %d", i);
	}
	CHECK(vm.rec.price[0] == 10 && vm.rec.price[8] == 50, "gia mac dinh");
	CHECK(ee.writes == 1, "ghi ban dau");
}

/* ============================================================== nhận tiền */
TEST(t02_coins_accepted)
{
	boot_fresh();
	COIN(10);
	CHECK(vm.state == ST_CREDIT && vm.rec.credit == 10, "credit %u", vm.rec.credit);
	CHECK(vm.rec.hopper == 21, "to 10k vao hop thoi");
	CHECK(has_act(&out, ACT_TIMER_START, TMR_IDLE), "bat timer 60 s");
	COIN(20);
	COIN(50);
	CHECK(vm.rec.credit == 80 && vm.rec.cash20 == 1 && vm.rec.cash50 == 1, "credit 80");
	CHECK(vm.rec.total_in == 80, "total_in");
}

TEST(t03_coin_invalid)
{
	boot_fresh();
	COIN(30);
	CHECK(vm.state == ST_IDLE && vm.rec.credit == 0, "khong nhan 30");
	CHECK(has_act(&out, ACT_REJECT_COIN, 30) && out.msg == MSG_REJ_INVALID, "tra lai");
	COIN(5);
	CHECK(has_act(&out, ACT_REJECT_COIN, 5), "tra lai 5");
}

TEST(t04_coin_max)
{
	boot_fresh();
	COIN(50);
	COIN(50);
	CHECK(vm.rec.credit == 100, "dung 100");
	COIN(10);
	CHECK(vm.rec.credit == 100 && out.msg == MSG_REJ_MAX && has_act(&out, ACT_REJECT_COIN, 10), "vuot tran");
}

TEST(t05_rule_change)
{
	boot_fresh();
	vm.rec.hopper = 1;
	COIN(20);
	CHECK(vm.rec.credit == 0 && out.msg == MSG_REJ_CHANGE, "khong du to thoi -> tu choi 20k");
	COIN(10);
	CHECK(vm.rec.credit == 10 && vm.rec.hopper == 2, "nhan 10k");
	COIN(20);
	CHECK(vm.rec.credit == 10 && out.msg == MSG_REJ_CHANGE, "30k can 3 to > 2");
	COIN(10);
	CHECK(vm.rec.credit == 20 && vm.rec.hopper == 3, "nhan tiep 10k");
	CANCEL();
	CHECK(pay_all() == 2 && vm.state == ST_IDLE, "huy luon hoan du");
}

/* ============================================================== chọn ô */
TEST(t06_select_no_credit)
{
	boot_fresh();
	SEL(5);
	CHECK(vm.state == ST_IDLE && out.msg == MSG_NEED_MORE && out.msg_b == 30, "thieu 30");
	CHECK(!has_act(&out, ACT_MOTOR_ON, -1), "khong chay dong co");
}

TEST(t07_select_insufficient)
{
	boot_fresh();
	COIN(20);
	SEL(9);
	CHECK(vm.state == ST_CREDIT && vm.rec.credit == 20, "giu so du");
	CHECK(out.msg == MSG_NEED_MORE && out.msg_a == 9 && out.msg_b == 30, "thieu 30");
}

TEST(t08_buy_exact)
{
	boot_fresh();
	COIN(20);
	SEL(3);
	CHECK(vm.state == ST_VENDING && has_act(&out, ACT_MOTOR_ON, 3), "nha o 3");
	CHECK(vm.rec.phase == PH_VEND && vm.rec.jslot == 3, "da ghi pha 1 truoc");
	CHECK(vm.rec.stock[2] == 10, "chua tru hang khi chua roi");
	DROP();
	CHECK(vm.state == ST_IDLE && vm.rec.stock[2] == 9 && vm.rec.credit == 0, "mua xong");
	CHECK(!has_act(&out, ACT_PAY_NOTE, -1), "khong thoi");
	CHECK(vm.rec.total_sold == 20 && vm.rec.sales[2] == 1, "doanh thu");
}

TEST(t09_buy_with_change)
{
	static const int c[] = { 50, 0 };
	uint16_t h;

	boot_fresh();
	h = vm.rec.hopper;
	CHECK(buy(1, c) == 4, "thoi 4 to 10k");
	CHECK(vm.rec.hopper == h - 4 && vm.state == ST_IDLE, "hop thoi giam 4");
	CHECK(vm.rec.total_paid == 40, "da tra 40");
}

TEST(t09b_buy_many_then_change)
{
	boot_fresh();
	COIN(50);
	SEL(1);                 /* 10k */
	DROP();
	CHECK(vm.state == ST_CREDIT && vm.rec.credit == 40, "mua xong: giu so du 40k, chua thoi");
	CHECK(!has_act(&out, ACT_PAY_NOTE, -1), "khong tu thoi sau khi mua");
	CHECK(has_act(&out, ACT_TIMER_START, TMR_IDLE), "dem lai 60 s");
	SEL(3);                 /* 20k */
	CHECK(vm.state == ST_VENDING, "mua mon thu hai bang so du");
	DROP();
	CHECK(vm.state == ST_CREDIT && vm.rec.credit == 20, "con 20k");
	COIN(10);
	CHECK(vm.rec.credit == 30, "dua them tien duoc");
	KEYOK();                /* E = lay tien thoi */
	CHECK(vm.state == ST_PAYOUT && vm.rec.pending == 3 && out.msg == MSG_CHANGE, "OK: thoi 30k");
	CHECK(pay_all() == 3 && vm.state == ST_IDLE, "thoi xong");
	CHECK(vm.rec.stock[0] == 9 && vm.rec.stock[2] == 9 && vm.rec.total_sold == 30, "ban 2 mon");
	COIN(20);
	SEL(1);
	DROP();
	TMO(TMR_IDLE);          /* bỏ đi không lấy tiền: 60 s sau tự thối */
	CHECK(vm.state == ST_PAYOUT && vm.rec.pending == 1, "het 60 s tu thoi");
	pay_all();
}

/* ============================================================== hết hàng */
TEST(t10_sold_out_keeps_credit)
{
	static const int c[] = { 10, 0 };

	boot_fresh();
	for (int i = 0; i < VM_SLOT_CAP; i++) {
		buy(2, c);
	}
	CHECK(vm.rec.stock[1] == 0, "o 2 het");
	COIN(20);
	SEL(2);
	CHECK(vm.state == ST_CREDIT && vm.rec.credit == 20, "het hang: giu nguyen so du");
	CHECK(out.msg == MSG_SOLD_OUT && out.msg_a == 2, "bao HET");
	CHECK(!has_act(&out, ACT_MOTOR_ON, -1), "khong chay dong co");
	SEL(1);
	CHECK(vm.state == ST_VENDING, "chon o khac duoc");
	DROP();
	KEYOK();
	pay_all();
	CHECK(vm.state == ST_IDLE && vm.rec.stock[0] == 9, "mua o 1");
}

TEST(t11_sold_out_no_credit)
{
	boot_fresh();
	vm.rec.stock[6] = 0;
	SEL(7);
	CHECK(vm.state == ST_IDLE && out.msg == MSG_SOLD_OUT && out.msg_a == 7, "het hang khi chua dua tien");
}

TEST(t12_last_unit)
{
	static const int c[] = { 50, 0 };

	boot_fresh();
	vm.rec.stock[8] = 1;
	buy(9, c);
	CHECK(vm.rec.stock[8] == 0, "ban don vi cuoi");
	COIN(50);
	SEL(9);
	CHECK(out.msg == MSG_SOLD_OUT && vm.state == ST_CREDIT, "ngay sau do bao HET");
}

TEST(t13_all_sold_out)
{
	static const int c[] = { 50, 0 };

	boot_fresh();
	for (int i = 0; i < VM_SLOTS; i++) {
		vm.rec.stock[i] = (i == 4) ? 1 : 0;
	}
	buy(5, c);
	CHECK(vm.state == ST_OOS && vm.oos_reason == VM_OOS_SOLD_OUT, "het ca 9 o -> ngung phuc vu");
	COIN(20);
	CHECK(vm.rec.credit == 0 && has_act(&out, ACT_REJECT_COIN, 20), "khong nhan tien khi het");
	SEL(5);
	CHECK(out.msg == MSG_SOLD_OUT && vm.state == ST_OOS, "chon o van bao HET");
}

/* ============================================================== kẹt */
TEST(t14_jam_refund)
{
	boot_fresh();
	COIN(50);
	SEL(6);
	TMO(TMR_MOTOR);
	CHECK(has_act(&out, ACT_MOTOR_OFF, -1), "tat dong co");
	CHECK(vm.state == ST_PAYOUT && vm.rec.pending == 5, "hoan 50k");
	CHECK(vm.rec.stock[5] == 10, "KHONG tru hang khi ket");
	CHECK(vm.rec.fault_mask & (1u << 5), "khoa o 6");
	CHECK(out.msg == MSG_JAM_REFUND, "bao ket");
	pay_all();
	COIN(50);
	SEL(6);
	CHECK(out.msg == MSG_SLOT_FAULT && vm.state == ST_CREDIT, "o loi khong ban");
	ev(EV_DROP_OK, 0);
	CHECK(vm.state == ST_CREDIT && vm.rec.stock[5] == 10, "DROP_OK lac bi bo qua");
}

TEST(t15_cancel_and_idle_timeout)
{
	boot_fresh();
	COIN(20);
	COIN(10);
	CANCEL();
	CHECK(vm.state == ST_PAYOUT && out.msg == MSG_REFUND && out.msg_b == 30, "huy hoan 30");
	CHECK(pay_all() == 3 && vm.state == ST_IDLE, "tra 3 to");
	COIN(50);
	TMO(TMR_IDLE);
	CHECK(vm.state == ST_PAYOUT && out.msg == MSG_TIMEOUT_REFUND, "60 s tu hoan");
	pay_all();
	CANCEL();
	CHECK(vm.state == ST_IDLE, "huy khi khong co tien: khong lam gi");
}

TEST(t16_pay_jam)
{
	boot_fresh();
	COIN(50);
	CANCEL();
	NOTE();
	TMO(TMR_NOTE);
	CHECK(vm.state == ST_OOS && vm.oos_reason == VM_OOS_PAY_JAM, "ket tien thoi");
	CHECK(vm.rec.pending == 4 && (vm.rec.flags & FL_PAY_JAM), "con no 4 to");
	COIN(10);
	CHECK(has_act(&out, ACT_REJECT_COIN, 10), "khong nhan tien");
	login();
	CHECK(vm.state == ST_ADMIN, "vao bao tri");
	SEL(9);
	KEYOK();
	CHECK(vm.rec.pending == 0 && !(vm.rec.flags & FL_PAY_JAM), "xoa ket, ghi da tra tay");
	BACK();
	BACK();
	CHECK(vm.state == ST_IDLE, "phuc vu lai");
}

/* ============================================================== bảo trì */
TEST(t17_pin)
{
	boot_fresh();
	ev(EV_ADMIN, 0);
	CHECK(vm.state == ST_ADMIN_PIN, "nhap PIN");
	SEL(9); SEL(9); SEL(9); SEL(9); KEYOK();
	CHECK(vm.state == ST_ADMIN_PIN && out.msg == MSG_PIN_WRONG && out.msg_a == 2, "sai 1");
	KEYOK();
	CHECK(out.msg == MSG_PIN_WRONG && out.msg_a == 1, "sai 2 (thieu so)");
	SEL(1); KEYOK();
	CHECK(vm.state == ST_ADMIN_LOCK && has_act(&out, ACT_TIMER_START, TMR_LOCK), "khoa");
	SEL(1); SEL(2); SEL(3); SEL(4); KEYOK();
	CHECK(vm.state == ST_ADMIN_LOCK, "dang khoa: bo qua");
	TMO(TMR_LOCK);
	CHECK(vm.state == ST_ADMIN_PIN, "het khoa");
	SEL(1); SEL(2); ev(EV_CANCEL, 0); SEL(1); SEL(2); SEL(3); SEL(4); KEYOK();
	CHECK(vm.state == ST_ADMIN, "PIN dung");
	BACK();
	CHECK(vm.state == ST_IDLE, "thoat");
}

TEST(t18_admin_while_credit)
{
	boot_fresh();
	COIN(20);
	ev(EV_ADMIN, 0);
	CHECK(vm.state == ST_PAYOUT && vm.rec.pending == 2, "hoan tien truoc");
	pay_all();
	CHECK(vm.state == ST_ADMIN_PIN, "roi moi vao PIN");
}

TEST(t19_admin_menu)
{
	static const int c[] = { 50, 0 };

	boot_fresh();
	buy(1, c);
	buy(9, c);
	login();
	/* 1: nạp hàng */
	SEL(1); SEL(1);
	CHECK(vm.rec.stock[0] == 10, "nap o 1");
	KEYOK();
	CHECK(vm.rec.stock[8] == 10, "nap day ca 9 o");
	BACK();
	/* 2: giá */
	SEL(2); SEL(4); SEL(5);
	CHECK(vm.rec.price[3] == 50, "gia o 4 = 50k");
	SEL(4); SEL(7);
	CHECK(vm.rec.price[3] == 50 && has_act(&out, ACT_BEEP_ERR, -1), "phim 7 khong hop le");
	BACK(); BACK();
	/* 3: két */
	SEL(3); KEYOK();
	CHECK(vm.rec.cash50 == 0, "rut ket");
	BACK();
	/* 4: hộp thối */
	SEL(4); KEYOK();
	CHECK(vm.rec.hopper == VM_HOPPER_FULL, "nap day hop thoi");
	SEL(3);
	CHECK(vm.rec.hopper == 30, "dat 30 to");
	BACK();
	/* 5: thống kê */
	SEL(5); KEYOK();
	CHECK(vm.rec.sales[0] == 0 && vm.rec.total_sold == 60, "xoa thong ke theo o, giu tong");
	BACK();
	/* 7: chạy thử động cơ */
	SEL(7); SEL(3);
	CHECK(has_act(&out, ACT_MOTOR_TEST, 3) && vm.rec.stock[2] == 10, "thu dong co khong tru hang");
	BACK();
	/* 8: đổi PIN */
	SEL(8); SEL(5); SEL(6); SEL(7); SEL(8); KEYOK();
	BACK(); BACK();
	CHECK(vm.state == ST_IDLE, "thoat");
	login();
	CHECK(vm.state == ST_ADMIN_PIN, "PIN cu khong con dung");
	ev(EV_CANCEL, 0);
	SEL(5); SEL(6); SEL(7); SEL(8); KEYOK();
	CHECK(vm.state == ST_ADMIN, "PIN moi");
	reboot();
	ev(EV_ADMIN, 0); SEL(5); SEL(6); SEL(7); SEL(8); KEYOK();
	CHECK(vm.state == ST_ADMIN, "PIN moi con sau khi mat dien");
}

TEST(t20_door)
{
	boot_fresh();
	ev(EV_DOOR_OPEN, 0);
	CHECK(vm.state == ST_ADMIN_PIN, "mo cua -> PIN");
	ev(EV_DOOR_CLOSE, 0);
	CHECK(vm.state == ST_IDLE, "dong cua -> phuc vu");
	COIN(20);
	ev(EV_DOOR_OPEN, 0);
	CHECK(vm.state == ST_PAYOUT, "mo cua khi co tien -> hoan");
	COIN(10);
	CHECK(has_act(&out, ACT_REJECT_COIN, 10), "cua mo: khong nhan tien");
	pay_all();
	CHECK(vm.state == ST_ADMIN_PIN, "xong -> PIN");
	ev(EV_DOOR_CLOSE, 0);
	CHECK(vm.state == ST_IDLE, "dong cua");
	/* mở cửa, thoát PIN bằng BACK nhưng cửa VẪN mở: không được nhận tiền */
	ev(EV_DOOR_OPEN, 0);
	BACK();
	CHECK(vm.state == ST_IDLE && vm.door_open, "cua van mo");
	COIN(20);
	CHECK(vm.rec.credit == 0 && has_act(&out, ACT_REJECT_COIN, 20), "cua mo: tu choi tien");
	ev(EV_DOOR_CLOSE, 0);
	COIN(20);
	CHECK(vm.rec.credit == 20, "dong cua: nhan tien lai");
}

TEST(t21_admin_during_vend)
{
	boot_fresh();
	COIN(50);
	SEL(1);
	ev(EV_ADMIN, 0);
	CHECK(vm.state == ST_VENDING, "khong cat ngang luc nha hang");
	DROP();
	pay_all();
	CHECK(vm.state == ST_ADMIN_PIN && vm.rec.stock[0] == 9, "xong giao dich roi vao PIN");
}

/* ============================================================== mất điện */
TEST(t22_recover_credit)
{
	boot_fresh();
	COIN(50);
	COIN(20);
	reboot();
	CHECK(vm.state == ST_PAYOUT && vm.rec.pending == 7, "khoi dong lai: hoan 70k");
	CHECK(out.msg == MSG_RECOVERED && out.msg_a == VM_RECOV_CREDIT, "bao phuc hoi");
	pay_all();
	CHECK(vm.state == ST_IDLE, "xong");
}

TEST(t23_recover_vend)
{
	boot_fresh();
	COIN(50);
	SEL(4);
	reboot();
	CHECK(vm.state == ST_PAYOUT && vm.rec.pending == 5, "mat dien khi nha: hoan du");
	CHECK(vm.rec.stock[3] == 10 && (vm.rec.fault_mask & (1u << 3)), "khong tru hang, khoa o 4");
	pay_all();
	SEL(4);
	CHECK(out.msg == MSG_SLOT_FAULT, "o 4 cho bao tri kiem tra");
}

TEST(t24_recover_payout)
{
	boot_fresh();
	COIN(50);
	SEL(1);
	DROP();
	KEYOK();
	NOTE();
	reboot();
	CHECK(vm.state == ST_PAYOUT && vm.rec.pending == 3, "tra tiep 3 to");
	CHECK(pay_all() == 3 && vm.rec.total_paid == 40, "du 40k");
}

TEST(t25_corrupt_both)
{
	boot_fresh();
	ee.mem[VM_REC_ADDR_A + 10] ^= 0x55;
	ee.mem[VM_REC_ADDR_B + 10] ^= 0x55;
	ee.mem[VM_REC_ADDR_B] = 0x12;
	reboot();
	CHECK(vm.state == ST_OOS && vm.oos_reason == VM_OOS_DATA, "hong ca hai -> ngung");
	CHECK(vm.rec.stock[0] == 0 && vm_all_unavailable(&vm), "khong tin so lieu: coi nhu het");
	SEL(1);
	CHECK(!has_act(&out, ACT_MOTOR_ON, -1), "khong bao gio nha hang");
	login();
	SEL(1); KEYOK(); BACK(); BACK();
	CHECK(vm.state == ST_IDLE, "nap hang xong phuc vu lai");
}

TEST(t26_one_copy_torn)
{
	boot_fresh();
	COIN(20);   /* ghi lần 2 */
	CANCEL();   /* ghi lần 3 */
	pay_all();  /* ghi lần 4, 5 */
	memset(&ee.mem[(vm.rec.seq & 1) ? VM_REC_ADDR_B : VM_REC_ADDR_A], 0x00, 20);
	reboot();
	CHECK(vm.rec.seq == 5, "dung ban con lai (seq 4) roi ghi lai ngay (seq 5)");
	CHECK(out.msg == MSG_RECOVERED || vm.state == ST_PAYOUT, "co bao phuc hoi");
	{
		vm_rec_t a, b;

		memcpy(&a, &ee.mem[VM_REC_ADDR_A], sizeof(a));
		memcpy(&b, &ee.mem[VM_REC_ADDR_B], sizeof(b));
		CHECK(a.crc == vm_crc16(&a, sizeof(vm_rec_t) - 2) &&
		      b.crc == vm_crc16(&b, sizeof(vm_rec_t) - 2), "ca hai ban hop le lai sau khoi dong");
	}
	reboot();
	CHECK(out.msg != MSG_RECOVERED || out.msg_a != VM_RECOV_ONE_COPY, "lan khoi dong sau khong bao hong nua");
	CHECK(vm.state == ST_PAYOUT && vm.rec.pending == 1, "ban truoc: con no 1 to -> tra tiep");
	pay_all();
	CHECK(vm.state == ST_IDLE, "xong");
}

TEST(t27_save_fail_no_vend)
{
	boot_fresh();
	COIN(20);
	ee.fail_all = 1;
	SEL(3);
	CHECK(vm.state == ST_CREDIT && !has_act(&out, ACT_MOTOR_ON, -1), "khong ghi duoc -> khong nha hang");
	CHECK(vm.rec.credit == 20 && vm.rec.phase == PH_NONE, "giu so du");
	ee.fail_all = 0;
	SEL(3);
	CHECK(vm.state == ST_VENDING, "ghi lai duoc thi ban");
}

TEST(t28_spurious)
{
	boot_fresh();
	DROP();
	NOTE();
	TMO(TMR_MOTOR);
	TMO(TMR_NOTE);
	CHECK(vm.state == ST_IDLE && vm.rec.total_paid == 0, "su kien lac bi bo qua");
}

TEST(t29_all_faulted_oos)
{
	boot_fresh();
	vm.rec.hopper = 100;
	for (int s = 1; s <= VM_SLOTS; s++) {
		COIN(50);
		SEL((uint8_t)s);
		TMO(TMR_MOTOR);
		pay_all();
	}
	CHECK(vm.state == ST_OOS && vm.oos_reason == VM_OOS_SOLD_OUT, "ca 9 o loi -> ngung");
	CHECK(vm.rec.total_in == vm.rec.total_paid, "hoan du tat ca");
	ev(EV_DOOR_OPEN, 0);
	CHECK(vm.state == ST_ADMIN_PIN, "mo cua tu OOS");
	ev(EV_DOOR_CLOSE, 0);
	CHECK(vm.state == ST_OOS, "dong cua van OOS");
}

int main(void)
{
	printf("=== Unit test loi may ban nuoc ===\n");
	RUN(t01_boot_blank);
	RUN(t02_coins_accepted);
	RUN(t03_coin_invalid);
	RUN(t04_coin_max);
	RUN(t05_rule_change);
	RUN(t06_select_no_credit);
	RUN(t07_select_insufficient);
	RUN(t08_buy_exact);
	RUN(t09_buy_with_change);
	RUN(t09b_buy_many_then_change);
	RUN(t10_sold_out_keeps_credit);
	RUN(t11_sold_out_no_credit);
	RUN(t12_last_unit);
	RUN(t13_all_sold_out);
	RUN(t14_jam_refund);
	RUN(t15_cancel_and_idle_timeout);
	RUN(t16_pay_jam);
	RUN(t17_pin);
	RUN(t18_admin_while_credit);
	RUN(t19_admin_menu);
	RUN(t20_door);
	RUN(t21_admin_during_vend);
	RUN(t22_recover_credit);
	RUN(t23_recover_vend);
	RUN(t24_recover_payout);
	RUN(t25_corrupt_both);
	RUN(t26_one_copy_torn);
	RUN(t27_save_fail_no_vend);
	RUN(t28_spurious);
	RUN(t29_all_faulted_oos);
	collect();

	int covered = 0;
	printf("Do phu chuyen trang thai:");
	for (int t = 1; t <= 22; t++) {
		printf(" T%d:%u", t, cov[t]);
		covered += cov[t] > 0;
	}
	printf("\nKET QUA: %d/%d kiem tra dat, 29 kich ban, phu %d/22 chuyen\n",
	       g_pass, g_pass + g_fail, covered);
	return (g_fail || covered < 22) ? 1 : 0;
}
