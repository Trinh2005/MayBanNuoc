/*
 * test_fuzz.c - Test ngẫu nhiên và test mất điện cho lõi máy bán nước
 *
 * Mô hình "thế giới thật" chạy song song với lõi:
 *   phys[]   số sản phẩm THẬT trong từng ô
 *   in       tổng tiền khách đã thật sự đưa vào máy
 *   got      tổng tiền thối/hoàn + giá trị hàng khách đã thật sự nhận
 * Điều kiện an toàn tiền: máy luôn còn nợ khách ít nhất (in - got):
 *   credit + pending*10 >= in - got          (khách không bao giờ mất tiền)
 * Không mất điện thì phải bằng nhau đúng và tồn kho lõi == tồn kho thật.
 *
 * Phần 1: 2 triệu bước ngẫu nhiên, không mất điện.
 * Phần 2: 1 triệu bước ngẫu nhiên, cắt điện ngẫu nhiên giữa lúc ghi EEPROM.
 * Phần 3: vét cạn: cắt điện ở MỌI lần ghi của các kịch bản mua / hoàn / kẹt,
 *         với nhiều độ dài ghi dở.
 */
#include "harness.h"

static vm_t vm;
static vm_out_t out;
static fake_eeprom_t ee;
static vm_store_t st = { fe_read, fe_write, &ee };
static jmp_buf jb;

static struct {
	int phys[VM_SLOTS];
	long in, got;
	int motor;          /* ô động cơ đang chạy, 0 = tắt */
	int paying;         /* đang chờ nhả một tờ */
	int tmr[TMR__COUNT];
	long crashes, empty_runs, vends, refunds_notes, steps;
	long max_fav;       /* số tiền khách được lợi nhiều nhất do mất điện */
} w;

static unsigned long long rs = 88172645463325252ULL;
static unsigned rnd(unsigned n)
{
	rs ^= rs << 13;
	rs ^= rs >> 7;
	rs ^= rs << 17;
	return (unsigned)(rs % n);
}

static void apply_actions(void)
{
	for (int i = 0; i < out.n; i++) {
		const vm_action_t *a = &out.act[i];

		switch (a->type) {
		case ACT_MOTOR_ON:
			w.motor = a->arg;
			w.vends++;
			if (w.phys[a->arg - 1] == 0) {
				w.empty_runs++;
			}
			break;
		case ACT_MOTOR_OFF:
			w.motor = 0;
			break;
		case ACT_PAY_NOTE:
			w.paying = 1;
			break;
		case ACT_TIMER_START:
			w.tmr[a->arg] = 1;
			break;
		case ACT_TIMER_STOP:
			w.tmr[a->arg] = 0;
			break;
		default:
			break;
		}
	}
}

static void sync_after_boot(void)
{
	/* sau khi mất điện: động cơ, bộ nhả tiền và mọi timer đều dừng */
	w.motor = 0;
	w.paying = 0;
	memset(w.tmr, 0, sizeof(w.tmr));
	apply_actions();
}

static void boot(void)
{
	while (setjmp(jb)) {
		w.crashes++;        /* mất điện ngay trong lúc khởi động: thử lại */
	}
	vm_init(&vm, &st, &out);
	sync_after_boot();
}

static void check_safety(const char *where, int strict)
{
	long owes = vm.rec.credit + (long)vm.rec.pending * VM_NOTE;
	long bal = w.in - w.got;
	int inv = vm_check(&vm);

	CHECK(inv == 0, "%s: bat bien I%d sai, state %s", where, inv, vm_state_name(vm.state));
	CHECK(owes >= bal, "%s: KHACH MAT TIEN: no %ld < can tra %ld", where, owes, bal);
	if (owes - bal > w.max_fav) {
		w.max_fav = owes - bal;
	}
	if (strict) {
		CHECK(owes == bal, "%s: lech tien %ld vs %ld", where, owes, bal);
		for (int i = 0; i < VM_SLOTS; i++) {
			CHECK(vm.rec.stock[i] == w.phys[i], "%s: ton kho o %d: %u vs that %d",
			      where, i + 1, vm.rec.stock[i], w.phys[i]);
		}
	}
	if (g_fail > 20) {
		printf("Qua nhieu loi, dung.\n");
		exit(1);
	}
}

/* Đưa một sự kiện vào lõi, có thể bị cắt điện ở giữa */
static void step(uint8_t type, uint8_t arg)
{
	vm_event_t e = { type, arg };

	if (setjmp(jb)) {
		w.crashes++;
		boot();
		return;
	}
	vm_step(&vm, &e, &out);
	if (type == EV_COIN && !has_act(&out, ACT_REJECT_COIN, -1)) {
		w.in += arg;    /* chỉ khi lõi chấp nhận, tờ tiền mới rời khay giữ tạm */
	}
	apply_actions();
}

/* Môi trường phản hồi: hàng rơi / kẹt, nhả tiền / kẹt tiền */
static void env_motor(int jam_pct)
{
	int s = w.motor;

	if (w.phys[s - 1] > 0 && (int)rnd(100) >= jam_pct) {
		w.phys[s - 1]--;
		w.got += vm.rec.jprice;      /* hàng đã rơi ra tay khách */
		w.motor = 0;
		step(EV_DROP_OK, 0);
	} else {
		w.motor = 0;
		step(EV_TIMEOUT, TMR_MOTOR);
	}
}

static void env_pay(int jam_pct)
{
	w.paying = 0;
	if ((int)rnd(1000) >= jam_pct) {
		w.got += VM_NOTE;            /* tờ 10k đã ra tay khách */
		w.refunds_notes++;
		step(EV_NOTE_OUT, 0);
	} else {
		step(EV_TIMEOUT, TMR_NOTE);
	}
}

static void user_event(void)
{
	static const uint8_t coins[] = { 10, 10, 20, 50, 30, 10, 20, 50 };
	unsigned r = rnd(100);

	if (vm.state == ST_ADMIN_PIN && r < 70) {
		static const uint8_t pin[] = { 1, 2, 3, 4 };

		for (int i = 0; i < 4; i++) {
			step(EV_NUM, (r < 60) ? pin[i] : (uint8_t)(1 + rnd(9)));
		}
		step(EV_OK, 0);
		return;
	}
	if (vm.state == ST_ADMIN) {
		uint8_t n = (uint8_t)(1 + rnd(9));

		if (r < 25) {
			step(EV_BACK, 0);
		} else if (r < 45) {
			/* thợ thật sự nạp hàng vào ô trước khi bấm */
			if (vm.menu == 1) {
				for (int i = 0; i < VM_SLOTS; i++) {
					w.phys[i] = VM_SLOT_CAP;
				}
			}
			if (vm.menu == 9 && (vm.rec.flags & FL_PAY_JAM)) {
				w.got += (long)vm.rec.pending * VM_NOTE;  /* trả tay */
			}
			step(EV_OK, 0);
		} else {
			if (vm.menu == 1) {
				w.phys[n - 1] = VM_SLOT_CAP;
			}
			if (vm.menu == 8 || vm.menu == 6) {
				step(EV_BACK, 0);   /* không đổi PIN trong fuzz */
				return;
			}
			step(EV_NUM, n);
		}
		return;
	}
	if (r < 40) {
		step(EV_COIN, coins[rnd(sizeof(coins))]);
	} else if (r < 80) {
		step(EV_NUM, (uint8_t)(1 + rnd(9)));
	} else if (r < 86) {
		step(EV_CANCEL, 0);
	} else if (r < 89 && w.tmr[TMR_IDLE]) {
		step(EV_TIMEOUT, TMR_IDLE);
	} else if (r < 91) {
		step(EV_ADMIN, 0);
	} else if (r < 92) {
		step(EV_DOOR_OPEN, 0);
	} else if (r < 94) {
		step(EV_DOOR_CLOSE, 0);
	} else if (r < 96 && w.tmr[TMR_LOCK]) {
		step(EV_TIMEOUT, TMR_LOCK);
	} else if (r < 97) {
		step(EV_BACK, 0);
	} else if (r < 98 && !w.motor) {
		/* nhiễu cảm biến khi động cơ không chạy (khi động cơ chạy, cảm biến
		 * báo rơi giả thì lõi không phân biệt được: tầng driver phải lọc xung) */
		step(EV_DROP_OK, 0);
	} else {
		step(EV_OK, 0);
	}
}

static void world_reset(void)
{
	memset(&w, 0, sizeof(w));
	for (int i = 0; i < VM_SLOTS; i++) {
		w.phys[i] = VM_SLOT_CAP;
	}
	fe_blank(&ee);
	ee.jb = &jb;
	boot();
}

static void run_random(long steps, int crash_pct_x1000, int strict)
{
	world_reset();
	for (long i = 0; i < steps; i++) {
		w.steps++;
		if (crash_pct_x1000 && !ee.crash_at && (int)rnd(1000) < crash_pct_x1000) {
			ee.crash_at = ee.writes + 1 + rnd(3);
			ee.torn_len = (int)rnd(sizeof(vm_rec_t) + 1);
		}
		if (w.motor && rnd(100) < 60) {
			env_motor(3);
		} else if (w.paying && rnd(100) < 70) {
			env_pay(2);
		} else {
			user_event();
		}
		check_safety(strict ? "ngau nhien" : "ngau nhien + mat dien", strict && !w.crashes);
	}
}

/* Đưa máy về trạng thái yên (hết giao dịch dở) và kiểm kết quả cuối */
static void drain(void)
{
	for (int k = 0; k < 200 && (vm.state == ST_VENDING || vm.state == ST_PAYOUT); k++) {
		if (w.motor) {
			env_motor(0);
		} else if (w.paying) {
			env_pay(0);
		} else {
			break;
		}
	}
}

typedef void (*scenario_fn)(void);

static void sc_buy_change(void)
{
	step(EV_COIN, 50);
	step(EV_COIN, 20);
	step(EV_NUM, 3);
}

static void sc_cancel(void)
{
	step(EV_COIN, 20);
	step(EV_COIN, 50);
	step(EV_CANCEL, 0);
}

static void sc_jam(void)
{
	step(EV_COIN, 50);
	step(EV_NUM, 9);
	if (w.motor) {
		w.motor = 0;
		step(EV_TIMEOUT, TMR_MOTOR);
	}
}

static void sc_last_unit(void)
{
	/* ô 1 chỉ còn 1 sản phẩm (ghi thẳng vào EEPROM giả, không tính là lần ghi) */
	vm.rec.stock[0] = 1;
	w.phys[0] = 1;
	vm.rec.seq++;
	vm.rec.crc = vm_crc16(&vm.rec, sizeof(vm.rec) - 2);
	memcpy(&ee.mem[(vm.rec.seq & 1) ? VM_REC_ADDR_B : VM_REC_ADDR_A], &vm.rec, sizeof(vm.rec));
	step(EV_COIN, 50);
	step(EV_NUM, 1);
	if (w.motor) {
		env_motor(0);
	}
	step(EV_COIN, 20);
	step(EV_NUM, 1);
}

static void run_exhaustive(const char *name, scenario_fn fn)
{
	static const int torn[] = { 0, 1, 8, 40, (int)sizeof(vm_rec_t) - 1, (int)sizeof(vm_rec_t) };
	long total_writes;
	int cases = 0;

	/* đếm số lần ghi của kịch bản khi không mất điện */
	world_reset();
	ee.writes = 0;
	fn();
	drain();
	total_writes = ee.writes;

	for (long k = 1; k <= total_writes; k++) {
		for (unsigned t = 0; t < sizeof(torn) / sizeof(torn[0]); t++) {
			world_reset();
			ee.writes = 0;
			ee.crash_at = k;
			ee.torn_len = torn[t];
			fn();
			drain();
			check_safety(name, 0);
			/* sau khi xong: không còn nợ, khách nhận đủ, không kẹt ở giữa */
			CHECK(vm.state != ST_VENDING && vm.state != ST_PAYOUT,
			      "%s k=%ld torn=%d: ket o %s", name, k, torn[t], vm_state_name(vm.state));
			CHECK(w.in - w.got <= vm.rec.credit, "%s k=%ld torn=%d: khach mat tien", name, k, torn[t]);
			for (int i = 0; i < VM_SLOTS; i++) {
				int faulted = (vm.rec.fault_mask >> i) & 1;

				CHECK(faulted || vm.rec.stock[i] == w.phys[i],
				      "%s k=%ld torn=%d: o %d ton kho %u, that %d, khong khoa",
				      name, k, torn[t], i + 1, vm.rec.stock[i], w.phys[i]);
			}
			cases++;
		}
	}
	printf("  %-22s %ld lan ghi x 6 kieu ghi do = %d truong hop mat dien\n", name, total_writes, cases);
}

int main(int argc, char **argv)
{
	long n1 = argc > 1 ? atol(argv[1]) : 2000000;
	long n2 = argc > 2 ? atol(argv[2]) : 1000000;

	printf("=== Test ngau nhien + mat dien ===\n");

	run_random(n1, 0, 1);
	printf("Phan 1: %ld buoc ngau nhien, %ld lan nha hang, %ld to tra ra, %ld lan chay o rong\n",
	       w.steps, w.vends, w.refunds_notes, w.empty_runs);
	CHECK(w.empty_runs == 0, "co lan chay dong co o o rong");

	run_random(n2, 20, 0);
	printf("Phan 2: %ld buoc, %ld lan mat dien, khach khong mat dong nao; may chiu thiet %ldk "
	       "(trung binh %.1fk/lan mat dien, luon nghieng ve khach)\n",
	       w.steps, w.crashes, w.max_fav, w.crashes ? (double)w.max_fav / w.crashes : 0.0);

	printf("Phan 3: vet can mat dien\n");
	run_exhaustive("mua co tien thoi", sc_buy_change);
	run_exhaustive("huy hoan tien", sc_cancel);
	run_exhaustive("ket dong co", sc_jam);
	run_exhaustive("ban don vi cuoi", sc_last_unit);

	printf("KET QUA: %d/%d kiem tra dat\n", g_pass, g_pass + g_fail);
	return g_fail ? 1 : 0;
}
