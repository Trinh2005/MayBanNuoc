/*
 * vm_core.c - Lõi máy bán nước tự động (xem vm_core.h)
 *
 * Bảng chuyển trạng thái (số hiệu T dùng trong báo cáo, log và đo độ phủ):
 *   T1  BOOT     -> nghỉ         khởi động bình thường
 *   T2  BOOT     -> PAYOUT       phục hồi: còn tiền của khách cần trả
 *   T3  IDLE/CREDIT --COIN hợp lệ--> CREDIT
 *   T4  (mọi trạng thái) --COIN bị từ chối--> giữ nguyên, trả lại tờ tiền
 *   T5  IDLE/CREDIT/OOS --NUM: ô hết / lỗi / thiếu tiền--> giữ nguyên, báo
 *   T6  CREDIT   --NUM: ô bán được, đủ tiền--> VENDING   (ghi pha VEND trước)
 *   T7  VENDING  --DROP_OK, còn tiền--> CREDIT          (ghi trừ hàng + trừ tiền; mua tiếp được;
 *                                                        máy hết sạch hàng thì -> PAYOUT thối ngay)
 *   T8  VENDING  --DROP_OK, hết tiền--> nghỉ
 *   T9  VENDING  --hết giờ động cơ (kẹt)--> PAYOUT        (không trừ hàng, hoàn tiền, khoá ô)
 *   T10 CREDIT   --OK (lấy tiền thối) / HỦY / 60 s không thao tác--> PAYOUT
 *   T11 CREDIT   --ADMIN / mở cửa--> PAYOUT              (hoàn tiền rồi mới vào bảo trì)
 *   T12 PAYOUT   --NOTE_OUT, còn tờ--> PAYOUT
 *   T13 PAYOUT   --NOTE_OUT, tờ cuối--> nghỉ
 *   T14 PAYOUT   --hết giờ nhả tiền (kẹt)--> OOS
 *   T15 IDLE/OOS --ADMIN / mở cửa--> ADMIN_PIN
 *   T16 ADMIN_PIN --OK, PIN đúng--> ADMIN
 *   T17 ADMIN_PIN --OK, PIN sai, còn lượt--> ADMIN_PIN
 *   T18 ADMIN_PIN --OK, sai lần thứ 3--> ADMIN_LOCK
 *   T19 ADMIN_LOCK --hết 30 s--> ADMIN_PIN
 *   T20 ADMIN_PIN/ADMIN_LOCK --BACK / đóng cửa--> nghỉ
 *   T21 ADMIN    --thao tác menu--> ADMIN
 *   T22 ADMIN    --BACK ở menu chính / đóng cửa--> nghỉ
 * "nghỉ" = ADMIN_PIN nếu đang có yêu cầu bảo trì; OOS nếu kẹt tiền, dữ liệu
 * mất hoặc cả 9 ô đều không bán được; ngược lại IDLE.
 */
#include <string.h>
#include <stdio.h>

#include "vm_core.h"

/* ------------------------------------------------------------------ CRC16 */
uint16_t vm_crc16(const void *data, size_t len)
{
	/* CRC-16/CCITT-FALSE: đa thức 0x1021, giá trị đầu 0xFFFF */
	const uint8_t *p = data;
	uint16_t crc = 0xFFFF;

	while (len--) {
		crc ^= (uint16_t)(*p++) << 8;
		for (int i = 0; i < 8; i++) {
			crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

#define REC_CRC_LEN (sizeof(vm_rec_t) - sizeof(uint16_t))

/* ------------------------------------------------------------------ tiện ích */
static void act(vm_out_t *o, uint8_t type, uint8_t arg)
{
	if (o->n < VM_MAX_ACTIONS) {
		o->act[o->n].type = type;
		o->act[o->n].arg = arg;
		o->n++;
	}
}

static void msg(vm_out_t *o, uint8_t m, uint8_t a, uint8_t b)
{
	o->msg = m;
	o->msg_a = a;
	o->msg_b = b;
}

static void trans(vm_t *vm, vm_out_t *o, uint8_t t)
{
	o->transition = t;
	if (t < sizeof(vm->trans_count) / sizeof(vm->trans_count[0])) {
		vm->trans_count[t]++;
	}
}

static bool slot_ok(int s)
{
	return s >= 1 && s <= VM_SLOTS;
}

bool vm_slot_available(const vm_t *vm, int s)
{
	return slot_ok(s) && vm->rec.stock[s - 1] > 0 && !(vm->rec.fault_mask & (1u << (s - 1)));
}

bool vm_all_unavailable(const vm_t *vm)
{
	for (int s = 1; s <= VM_SLOTS; s++) {
		if (vm_slot_available(vm, s)) {
			return false;
		}
	}
	return true;
}

void vm_defaults(vm_rec_t *r)
{
	static const uint8_t def_price[VM_SLOTS] = { 10, 10, 20, 20, 30, 30, 40, 40, 50 };

	memset(r, 0, sizeof(*r));
	r->magic = VM_REC_MAGIC;
	for (int i = 0; i < VM_SLOTS; i++) {
		r->stock[i] = VM_SLOT_CAP;
		r->price[i] = def_price[i];
	}
	r->hopper = 20;
	r->pin[0] = 1;
	r->pin[1] = 2;
	r->pin[2] = 3;
	r->pin[3] = 4;
}

/* ------------------------------------------------------------------ lưu trữ */
static bool rec_valid(const vm_rec_t *r)
{
	return r->magic == VM_REC_MAGIC && r->crc == vm_crc16(r, REC_CRC_LEN);
}

static bool all_ff(const void *p, size_t n)
{
	const uint8_t *b = p;

	for (size_t i = 0; i < n; i++) {
		if (b[i] != 0xFF) {
			return false;
		}
	}
	return true;
}

/*
 * Ghi bản lưu: tăng seq, tính CRC, ghi vào trang (seq lẻ -> B, chẵn -> A), đọc
 * lại để kiểm. Trang còn lại giữ nguyên trạng thái trước đó.
 */
static bool save(vm_t *vm, vm_out_t *o)
{
	vm_rec_t chk;
	uint16_t addr;

	if (o) {
		o->saved = true;
	}
	if (!vm->store || !vm->store->write) {
		return true;
	}
	vm->rec.seq++;
	vm->rec.crc = vm_crc16(&vm->rec, REC_CRC_LEN);
	addr = (vm->rec.seq & 1u) ? VM_REC_ADDR_B : VM_REC_ADDR_A;

	if (vm->store->write(vm->store->ctx, addr, &vm->rec, sizeof(vm->rec)) != 0) {
		vm->save_errors++;
		return false;
	}
	if (vm->store->read) {
		if (vm->store->read(vm->store->ctx, addr, &chk, sizeof(chk)) != 0 ||
		    memcmp(&chk, &vm->rec, sizeof(chk)) != 0) {
			vm->save_errors++;
			return false;
		}
	}
	return true;
}

/* ------------------------------------------------------------------ trạng thái nghỉ */
static uint8_t rest_state(vm_t *vm)
{
	vm->oos_reason = 0;
	if (vm->admin_req) {
		return ST_ADMIN_PIN;
	}
	if (vm->rec.flags & FL_PAY_JAM) {
		vm->oos_reason = VM_OOS_PAY_JAM;
	} else if (vm->rec.flags & FL_DATA_LOST) {
		vm->oos_reason = VM_OOS_DATA;
	} else if (vm_all_unavailable(vm)) {
		vm->oos_reason = VM_OOS_SOLD_OUT;
	}
	return vm->oos_reason ? ST_OOS : ST_IDLE;
}

static void enter_admin_pin(vm_t *vm, vm_out_t *o)
{
	vm->state = ST_ADMIN_PIN;
	vm->pin_n = 0;
	msg(o, MSG_PIN, 0, 0);
}

/* Về trạng thái nghỉ và đặt thông báo phù hợp (nếu chưa có thông báo quan trọng hơn) */
static void go_rest(vm_t *vm, vm_out_t *o, bool keep_msg)
{
	uint8_t st = rest_state(vm);

	if (st == ST_ADMIN_PIN) {
		enter_admin_pin(vm, o);
		return;
	}
	vm->state = st;
	if (!keep_msg) {
		if (st == ST_OOS) {
			msg(o, MSG_OOS, vm->oos_reason, 0);
		} else {
			msg(o, MSG_WELCOME, 0, 0);
		}
	}
}

/* Bắt đầu trả 'notes' tờ 10k (thối hoặc hoàn). Gọi sau khi đã ghi bản lưu. */
static void start_payout(vm_t *vm, vm_out_t *o)
{
	vm->state = ST_PAYOUT;
	act(o, ACT_PAY_NOTE, 0);
	act(o, ACT_TIMER_START, TMR_NOTE);
}

/* Hoàn toàn bộ số dư: đổi credit thành số tờ còn phải trả, ghi, rồi bắt đầu trả */
static void refund_all(vm_t *vm, vm_out_t *o)
{
	vm->rec.pending = (uint8_t)(vm->rec.pending + vm->rec.credit / VM_NOTE);
	vm->rec.credit = 0;
	vm->rec.phase = PH_PAYOUT;
	save(vm, o);
	start_payout(vm, o);
}

/* ------------------------------------------------------------------ khởi động */
void vm_init(vm_t *vm, const vm_store_t *store, vm_out_t *o)
{
	vm_rec_t a, b;
	bool va = false, vb = false, blank = false;
	uint8_t recov = 0;

	memset(vm, 0, sizeof(*vm));
	memset(o, 0, sizeof(*o));
	vm->store = store;
	vm->state = ST_BOOT;

	if (store && store->read &&
	    store->read(store->ctx, VM_REC_ADDR_A, &a, sizeof(a)) == 0 &&
	    store->read(store->ctx, VM_REC_ADDR_B, &b, sizeof(b)) == 0) {
		va = rec_valid(&a);
		vb = rec_valid(&b);
		blank = all_ff(&a, sizeof(a)) && all_ff(&b, sizeof(b));
	}

	if (va && vb) {
		vm->rec = (a.seq >= b.seq) ? a : b;
	} else if (va || vb) {
		vm->rec = va ? a : b;
		/* bản kia không hợp lệ: có thể là lần ghi bị mất điện giữa chừng */
		if (!(va ? all_ff(&b, sizeof(b)) : all_ff(&a, sizeof(a)))) {
			recov = VM_RECOV_ONE_COPY;
			/* Ghi lại ngay: seq+1 rơi vào trang của bản hỏng -> hai bản lại hợp lệ,
			 * thông báo chỉ hiện ở lần khởi động này. */
			save(vm, o);
		}
	} else if (blank || !store) {
		/* EEPROM mới tinh: máy vừa được nạp hàng đầy ở xưởng */
		vm_defaults(&vm->rec);
		recov = VM_RECOV_BLANK;
		save(vm, o);
	} else {
		/* Cả hai bản đều hỏng: KHÔNG tin số liệu tồn kho -> coi như hết hàng */
		vm_defaults(&vm->rec);
		memset(vm->rec.stock, 0, sizeof(vm->rec.stock));
		vm->rec.flags |= FL_DATA_LOST;
		recov = VM_RECOV_CORRUPT;
		save(vm, o);
		save(vm, o);    /* ghi cả hai trang, xoá dữ liệu rác (vd. của chương trình khác) */
	}

	/* Phục hồi giao dịch dở dang */
	if (vm->rec.phase == PH_VEND) {
		/*
		 * Mất điện khi động cơ đang chạy: không biết sản phẩm đã rơi chưa.
		 * Ưu tiên khách: hoàn toàn bộ số dư, KHÔNG trừ hàng và khoá ô đó để
		 * người bảo trì kiểm tra lại số lượng thực tế.
		 */
		if (slot_ok(vm->rec.jslot)) {
			vm->rec.fault_mask |= (uint16_t)(1u << (vm->rec.jslot - 1));
		}
		vm->pay_reason = MSG_REFUND;
		msg(o, MSG_RECOVERED, VM_RECOV_VEND, vm->rec.credit);
		trans(vm, o, 2);
		refund_all(vm, o);
		return;
	}
	if (vm->rec.phase == PH_PAYOUT && !(vm->rec.flags & FL_PAY_JAM)) {
		if (vm->rec.pending > 0) {
			vm->pay_reason = MSG_REFUND;
			msg(o, MSG_RECOVERED, VM_RECOV_PAYOUT, (uint8_t)(vm->rec.pending * VM_NOTE));
			trans(vm, o, 2);
			start_payout(vm, o);
			return;
		}
		vm->rec.phase = PH_NONE;
		save(vm, o);
	}
	if (vm->rec.credit > 0) {
		/* Mất điện khi khách đã bỏ tiền nhưng chưa mua: trả lại tiền */
		vm->pay_reason = MSG_REFUND;
		msg(o, MSG_RECOVERED, VM_RECOV_CREDIT, vm->rec.credit);
		trans(vm, o, 2);
		refund_all(vm, o);
		return;
	}

	go_rest(vm, o, false);
	if (recov) {
		msg(o, MSG_RECOVERED, recov, 0);
	}
	trans(vm, o, 1);
}

/* ------------------------------------------------------------------ khách hàng */
static void on_coin(vm_t *vm, uint8_t v, vm_out_t *o)
{
	uint16_t credit2, hopper2;

	if (vm->state != ST_IDLE && vm->state != ST_CREDIT) {
		act(o, ACT_REJECT_COIN, v);
		act(o, ACT_BEEP_ERR, 0);
		if (vm->state == ST_OOS) {
			msg(o, MSG_OOS, vm->oos_reason, 0);
		} else {
			msg(o, MSG_REJ_BUSY, v, 0);
		}
		trans(vm, o, 4);
		return;
	}
	if (vm->door_open) {
		act(o, ACT_REJECT_COIN, v);
		act(o, ACT_BEEP_ERR, 0);
		msg(o, MSG_REJ_BUSY, v, 0);
		trans(vm, o, 4);
		return;
	}
	if (v != 10 && v != 20 && v != 50) {
		act(o, ACT_REJECT_COIN, v);
		act(o, ACT_BEEP_ERR, 0);
		msg(o, MSG_REJ_INVALID, v, 0);
		trans(vm, o, 4);
		return;
	}
	credit2 = (uint16_t)(vm->rec.credit + v);
	hopper2 = (uint16_t)(vm->rec.hopper + (v == 10 ? 1 : 0));
	if (credit2 > VM_MAX_CREDIT) {
		act(o, ACT_REJECT_COIN, v);
		act(o, ACT_BEEP_ERR, 0);
		msg(o, MSG_REJ_MAX, v, vm->rec.credit);
		trans(vm, o, 4);
		return;
	}
	/*
	 * Luật R: số dư sau khi nhận phải hoàn trả được bằng tờ 10k đang có.
	 * Nhờ vậy HỦY luôn hoàn đủ, và mua xong luôn thối đủ (tiền thối <= số dư).
	 */
	if (credit2 / VM_NOTE > hopper2) {
		act(o, ACT_REJECT_COIN, v);
		act(o, ACT_BEEP_ERR, 0);
		msg(o, MSG_REJ_CHANGE, v, 0);
		trans(vm, o, 4);
		return;
	}

	vm->rec.credit = (uint8_t)credit2;
	vm->rec.hopper = hopper2;
	if (v == 20) {
		vm->rec.cash20++;
	} else if (v == 50) {
		vm->rec.cash50++;
	}
	vm->rec.total_in += v;
	save(vm, o);

	vm->state = ST_CREDIT;
	act(o, ACT_BEEP_OK, 0);
	act(o, ACT_TIMER_START, TMR_IDLE);
	msg(o, MSG_CREDIT, vm->rec.credit, v);
	trans(vm, o, 3);
}

static void on_select(vm_t *vm, uint8_t s, vm_out_t *o)
{
	uint8_t price;

	if (!slot_ok(s)) {
		return;
	}
	if (vm->state == ST_CREDIT) {
		act(o, ACT_TIMER_START, TMR_IDLE);  /* có thao tác: tính lại 60 s */
	}
	if (vm->rec.fault_mask & (1u << (s - 1))) {
		act(o, ACT_BEEP_ERR, 0);
		msg(o, MSG_SLOT_FAULT, s, 0);
		trans(vm, o, 5);
		return;
	}
	if (vm->rec.stock[s - 1] == 0) {
		/* Ô đã HẾT: không chạy động cơ, không trừ tiền, số dư giữ nguyên */
		act(o, ACT_BEEP_ERR, 0);
		msg(o, MSG_SOLD_OUT, s, 0);
		trans(vm, o, 5);
		return;
	}
	price = vm->rec.price[s - 1];
	if (vm->state != ST_CREDIT || vm->rec.credit < price) {
		act(o, ACT_BEEP_ERR, 0);
		msg(o, MSG_NEED_MORE, s, (uint8_t)(price - (vm->state == ST_CREDIT ? vm->rec.credit : 0)));
		trans(vm, o, 5);
		return;
	}

	/* Pha 1: ghi ý định mua TRƯỚC khi chạy động cơ */
	vm->rec.phase = PH_VEND;
	vm->rec.jslot = s;
	vm->rec.jprice = price;
	if (!save(vm, o)) {
		/* Không ghi được bộ nhớ: không dám nhả hàng, giữ nguyên số dư */
		vm->rec.phase = PH_NONE;
		act(o, ACT_BEEP_ERR, 0);
		msg(o, MSG_OOS, VM_OOS_DATA, 0);
		trans(vm, o, 5);
		return;
	}
	vm->state = ST_VENDING;
	act(o, ACT_TIMER_STOP, TMR_IDLE);
	act(o, ACT_MOTOR_ON, s);
	act(o, ACT_TIMER_START, TMR_MOTOR);
	msg(o, MSG_VENDING, s, 0);
	trans(vm, o, 6);
}

static void on_drop_ok(vm_t *vm, vm_out_t *o)
{
	uint8_t s = vm->rec.jslot;

	act(o, ACT_MOTOR_OFF, 0);
	act(o, ACT_TIMER_STOP, TMR_MOTOR);

	/* Pha 2 (commit): trừ hàng, trừ tiền. Tiền còn lại GIỮ làm số dư: khách mua tiếp
	 * được; chỉ thối khi khách nhấn OK (lấy tiền thối) / HỦY hoặc 60 s không thao tác. */
	vm->rec.stock[s - 1]--;
	vm->rec.sales[s - 1]++;
	vm->rec.total_sold += vm->rec.jprice;
	vm->rec.credit = (uint8_t)(vm->rec.credit - vm->rec.jprice);
	vm->rec.phase = PH_NONE;
	save(vm, o);

	act(o, ACT_BEEP_OK, 0);
	msg(o, MSG_THANKS, vm->rec.credit, s);
	if (vm->rec.credit && (vm_all_unavailable(vm) || vm->admin_req)) {
		/* Bán món cuối cùng của cả máy, hoặc bảo trì đang chờ: không mua tiếp -> thối ngay */
		vm->pay_reason = MSG_THANKS;
		refund_all(vm, o);
		trans(vm, o, 7);
	} else if (vm->rec.credit) {
		vm->state = ST_CREDIT;
		act(o, ACT_TIMER_START, TMR_IDLE);
		trans(vm, o, 7);
	} else {
		go_rest(vm, o, true);
		trans(vm, o, 8);
	}
}

static void on_motor_timeout(vm_t *vm, vm_out_t *o)
{
	uint8_t s = vm->rec.jslot, amount = vm->rec.credit;

	/* Kẹt: KHÔNG trừ hàng, khoá ô, hoàn toàn bộ tiền */
	act(o, ACT_MOTOR_OFF, 0);
	vm->rec.fault_mask |= (uint16_t)(1u << (s - 1));
	act(o, ACT_BEEP_ERR, 0);
	msg(o, MSG_JAM_REFUND, s, amount);
	vm->pay_reason = MSG_JAM_REFUND;
	refund_all(vm, o);
	trans(vm, o, 9);
}

static void on_note_out(vm_t *vm, vm_out_t *o)
{
	act(o, ACT_TIMER_STOP, TMR_NOTE);
	if (vm->rec.pending == 0) {
		return;
	}
	vm->rec.pending--;
	if (vm->rec.hopper > 0) {
		vm->rec.hopper--;
	}
	vm->rec.total_paid += VM_NOTE;
	if (vm->rec.pending == 0) {
		vm->rec.phase = PH_NONE;
	}
	save(vm, o);

	if (vm->rec.pending) {
		act(o, ACT_PAY_NOTE, 0);
		act(o, ACT_TIMER_START, TMR_NOTE);
		trans(vm, o, 12);
	} else {
		go_rest(vm, o, true);
		trans(vm, o, 13);
	}
}

static void on_note_timeout(vm_t *vm, vm_out_t *o)
{
	vm->rec.flags |= FL_PAY_JAM;
	save(vm, o);
	vm->state = ST_OOS;
	vm->oos_reason = VM_OOS_PAY_JAM;
	act(o, ACT_BEEP_ERR, 0);
	msg(o, MSG_PAY_JAM, vm->rec.pending, 0);
	trans(vm, o, 14);
}

static void customer_refund(vm_t *vm, vm_out_t *o, uint8_t reason, uint8_t t)
{
	uint8_t amount = vm->rec.credit;

	act(o, ACT_TIMER_STOP, TMR_IDLE);
	msg(o, reason, 0, amount);
	vm->pay_reason = reason;
	refund_all(vm, o);
	trans(vm, o, t);
}

static void request_admin(vm_t *vm, vm_out_t *o)
{
	switch (vm->state) {
	case ST_IDLE:
	case ST_OOS:
		vm->admin_req = true;
		enter_admin_pin(vm, o);
		trans(vm, o, 15);
		break;
	case ST_CREDIT:
		vm->admin_req = true;
		customer_refund(vm, o, MSG_REFUND, 11);
		break;
	case ST_VENDING:
	case ST_PAYOUT:
		vm->admin_req = true;   /* vào bảo trì ngay khi giao dịch xong */
		break;
	default:
		break;
	}
}

/* ------------------------------------------------------------------ bảo trì */
static void admin_exit(vm_t *vm, vm_out_t *o, uint8_t t)
{
	vm->admin_req = false;
	vm->menu = 0;
	vm->menu_slot = 0;
	vm->pin_n = 0;
	act(o, ACT_TIMER_STOP, TMR_LOCK);
	go_rest(vm, o, false);
	trans(vm, o, t);
}

static void on_pin(vm_t *vm, const vm_event_t *ev, vm_out_t *o)
{
	switch (ev->type) {
	case EV_NUM:
		if (vm->pin_n < VM_PIN_LEN && ev->arg >= 1 && ev->arg <= 9) {
			vm->pin_buf[vm->pin_n++] = ev->arg;
		}
		msg(o, MSG_PIN, vm->pin_n, 0);
		break;
	case EV_CANCEL:
		vm->pin_n = 0;
		msg(o, MSG_PIN, 0, 0);
		break;
	case EV_OK:
		if (vm->pin_n == VM_PIN_LEN && memcmp(vm->pin_buf, vm->rec.pin, VM_PIN_LEN) == 0) {
			vm->pin_wrong = 0;
			vm->pin_n = 0;
			vm->menu = 0;
			vm->state = ST_ADMIN;
			act(o, ACT_BEEP_OK, 0);
			msg(o, MSG_ADMIN, 0, 0);
			trans(vm, o, 16);
			break;
		}
		vm->pin_n = 0;
		vm->pin_wrong++;
		act(o, ACT_BEEP_ERR, 0);
		if (vm->pin_wrong >= VM_PIN_TRIES) {
			vm->pin_wrong = 0;
			vm->state = ST_ADMIN_LOCK;
			act(o, ACT_TIMER_START, TMR_LOCK);
			msg(o, MSG_LOCKED, 0, 0);
			trans(vm, o, 18);
		} else {
			msg(o, MSG_PIN_WRONG, (uint8_t)(VM_PIN_TRIES - vm->pin_wrong), 0);
			trans(vm, o, 17);
		}
		break;
	case EV_BACK:
	case EV_DOOR_CLOSE:
		admin_exit(vm, o, 20);
		break;
	default:
		break;
	}
}

static void admin_done(vm_t *vm, vm_out_t *o, uint8_t item, uint8_t arg)
{
	save(vm, o);
	act(o, ACT_BEEP_OK, 0);
	msg(o, MSG_ADMIN_DONE, item, arg);
	trans(vm, o, 21);
}

static void on_admin(vm_t *vm, const vm_event_t *ev, vm_out_t *o)
{
	uint8_t n = ev->arg;

	if (ev->type == EV_DOOR_CLOSE) {
		admin_exit(vm, o, 22);
		return;
	}
	if (ev->type == EV_BACK || ev->type == EV_CANCEL) {
		if (vm->menu == 2 && vm->menu_slot) {
			vm->menu_slot = 0;
			msg(o, MSG_ADMIN, 2, 0);
		} else if (vm->menu == 8 && vm->pin_n) {
			vm->pin_n = 0;
			msg(o, MSG_ADMIN, 8, 0);
		} else if (vm->menu) {
			vm->menu = 0;
			msg(o, MSG_ADMIN, 0, 0);
		} else if (ev->type == EV_BACK) {
			admin_exit(vm, o, 22);
		}
		return;
	}

	switch (vm->menu) {
	case 0: /* menu chính */
		if (ev->type == EV_NUM && n >= 1 && n <= 9) {
			vm->menu = n;
			vm->menu_slot = 0;
			vm->pin_n = 0;
			msg(o, MSG_ADMIN, n, 0);
		}
		break;

	case 1: /* bổ sung hàng: số ô -> đầy ô đó; OK -> đầy tất cả */
		if (ev->type == EV_NUM && slot_ok(n)) {
			vm->rec.stock[n - 1] = VM_SLOT_CAP;
			vm->rec.fault_mask &= (uint16_t)~(1u << (n - 1));
			vm->rec.flags &= (uint8_t)~FL_DATA_LOST;
			admin_done(vm, o, 1, n);
		} else if (ev->type == EV_OK) {
			for (int i = 0; i < VM_SLOTS; i++) {
				vm->rec.stock[i] = VM_SLOT_CAP;
			}
			vm->rec.fault_mask = 0;
			vm->rec.flags &= (uint8_t)~FL_DATA_LOST;
			admin_done(vm, o, 1, 0);
		}
		break;

	case 2: /* đặt giá: chọn ô, rồi phím 1..5 = 10k..50k */
		if (ev->type != EV_NUM) {
			break;
		}
		if (!vm->menu_slot) {
			if (slot_ok(n)) {
				vm->menu_slot = n;
				msg(o, MSG_ADMIN, 2, n);
			}
		} else if (n >= 1 && n <= 5) {
			vm->rec.price[vm->menu_slot - 1] = (uint8_t)(n * 10);
			admin_done(vm, o, 2, vm->menu_slot);
			vm->menu_slot = 0;
		} else {
			act(o, ACT_BEEP_ERR, 0);
		}
		break;

	case 3: /* két tiền: OK = đã rút hết tiền trong két */
		if (ev->type == EV_OK) {
			vm->rec.cash20 = 0;
			vm->rec.cash50 = 0;
			admin_done(vm, o, 3, 0);
		}
		break;

	case 4: /* hộp tờ 10k: OK = nạp đầy; phím d = đặt còn d*10 tờ */
		if (ev->type == EV_OK) {
			vm->rec.hopper = VM_HOPPER_FULL;
			admin_done(vm, o, 4, VM_HOPPER_FULL);
		} else if (ev->type == EV_NUM && n >= 1 && n <= 9) {
			/* không cho đặt thấp hơn số tờ còn nợ khách (khi đang kẹt tiền) */
			vm->rec.hopper = (uint16_t)(n * 10 > vm->rec.pending ? n * 10 : vm->rec.pending);
			admin_done(vm, o, 4, (uint8_t)(n * 10));
		}
		break;

	case 5: /* thống kê: OK = xoá số lượng bán theo ô */
		if (ev->type == EV_OK) {
			memset(vm->rec.sales, 0, sizeof(vm->rec.sales));
			admin_done(vm, o, 5, 0);
		}
		break;

	case 7: /* chạy thử động cơ một ô (không trừ hàng) */
		if (ev->type == EV_NUM && slot_ok(n)) {
			act(o, ACT_MOTOR_TEST, n);
			msg(o, MSG_ADMIN_DONE, 7, n);
			trans(vm, o, 21);
		}
		break;

	case 8: /* đổi PIN: 4 chữ số rồi OK */
		if (ev->type == EV_NUM && vm->pin_n < VM_PIN_LEN) {
			vm->pin_buf[vm->pin_n++] = n;
			msg(o, MSG_ADMIN, 8, vm->pin_n);
		} else if (ev->type == EV_OK && vm->pin_n == VM_PIN_LEN) {
			memcpy(vm->rec.pin, vm->pin_buf, VM_PIN_LEN);
			vm->pin_n = 0;
			admin_done(vm, o, 8, 0);
		}
		break;

	case 9: /* xoá lỗi: mở khoá các ô, xử lý kẹt tiền */
		if (ev->type == EV_OK) {
			vm->rec.fault_mask = 0;
			if (vm->rec.flags & FL_PAY_JAM) {
				/* Người bảo trì đã trả tay số tiền còn nợ khách */
				uint8_t p = vm->rec.pending;

				vm->rec.total_paid += (uint32_t)p * VM_NOTE;
				vm->rec.hopper = (uint16_t)(vm->rec.hopper > p ? vm->rec.hopper - p : 0);
				vm->rec.pending = 0;
				vm->rec.phase = PH_NONE;
				vm->rec.flags &= (uint8_t)~FL_PAY_JAM;
			}
			admin_done(vm, o, 9, 0);
		}
		break;

	default: /* 6 = nhật ký: chỉ xem */
		break;
	}
}

/* ------------------------------------------------------------------ bộ phân phối */
void vm_step(vm_t *vm, const vm_event_t *ev, vm_out_t *o)
{
	memset(o, 0, sizeof(*o));

	/* Sự kiện cửa: cập nhật cờ trước */
	if (ev->type == EV_DOOR_OPEN) {
		vm->door_open = true;
	} else if (ev->type == EV_DOOR_CLOSE) {
		vm->door_open = false;
	}

	/* Tiền đưa vào: một chỗ xử lý cho mọi trạng thái */
	if (ev->type == EV_COIN) {
		on_coin(vm, ev->arg, o);
		return;
	}

	switch (vm->state) {
	case ST_IDLE:
	case ST_CREDIT:
		switch (ev->type) {
		case EV_NUM:
			on_select(vm, ev->arg, o);
			break;
		case EV_OK:     /* lấy tiền thối: xong mua, trả hết số dư */
			if (vm->state == ST_CREDIT) {
				customer_refund(vm, o, MSG_CHANGE, 10);
			}
			break;
		case EV_CANCEL:
			if (vm->state == ST_CREDIT) {
				customer_refund(vm, o, MSG_REFUND, 10);
			}
			break;
		case EV_TIMEOUT:
			if (ev->arg == TMR_IDLE && vm->state == ST_CREDIT) {
				customer_refund(vm, o, MSG_TIMEOUT_REFUND, 10);
			}
			break;
		case EV_ADMIN:
		case EV_DOOR_OPEN:
			request_admin(vm, o);
			break;
		case EV_DOOR_CLOSE:
			vm->admin_req = false;
			break;
		default:
			break;
		}
		break;

	case ST_VENDING:
		if (ev->type == EV_DROP_OK) {
			on_drop_ok(vm, o);
		} else if (ev->type == EV_TIMEOUT && ev->arg == TMR_MOTOR) {
			on_motor_timeout(vm, o);
		} else if (ev->type == EV_ADMIN || ev->type == EV_DOOR_OPEN) {
			request_admin(vm, o);
		}
		break;

	case ST_PAYOUT:
		if (ev->type == EV_NOTE_OUT) {
			on_note_out(vm, o);
		} else if (ev->type == EV_TIMEOUT && ev->arg == TMR_NOTE) {
			on_note_timeout(vm, o);
		} else if (ev->type == EV_ADMIN || ev->type == EV_DOOR_OPEN) {
			request_admin(vm, o);
		}
		break;

	case ST_OOS:
		if (ev->type == EV_NUM) {
			act(o, ACT_BEEP_ERR, 0);
			if (slot_ok(ev->arg) && vm->rec.stock[ev->arg - 1] == 0) {
				msg(o, MSG_SOLD_OUT, ev->arg, 0);
			} else {
				msg(o, MSG_OOS, vm->oos_reason, 0);
			}
			trans(vm, o, 5);
		} else if (ev->type == EV_ADMIN || ev->type == EV_DOOR_OPEN) {
			request_admin(vm, o);
		}
		break;

	case ST_ADMIN_PIN:
		on_pin(vm, ev, o);
		break;

	case ST_ADMIN_LOCK:
		if (ev->type == EV_TIMEOUT && ev->arg == TMR_LOCK) {
			vm->state = ST_ADMIN_PIN;
			vm->pin_n = 0;
			msg(o, MSG_PIN, 0, 0);
			trans(vm, o, 19);
		} else if (ev->type == EV_BACK || ev->type == EV_DOOR_CLOSE) {
			admin_exit(vm, o, 20);
		}
		break;

	case ST_ADMIN:
		on_admin(vm, ev, o);
		break;

	default:
		break;
	}
}

/* ------------------------------------------------------------------ bất biến */
int vm_check(const vm_t *vm)
{
	const vm_rec_t *r = &vm->rec;

	/* I1: tồn kho trong [0, 10], giá là bội của 10 trong [10, 50] */
	for (int i = 0; i < VM_SLOTS; i++) {
		if (r->stock[i] > VM_SLOT_CAP) {
			return 1;
		}
		if (r->price[i] < VM_PRICE_MIN || r->price[i] > VM_PRICE_MAX || r->price[i] % 10) {
			return 1;
		}
	}
	/* I2: đang nhả hàng thì ô đó phải còn hàng, không lỗi, đủ tiền */
	if (vm->state == ST_VENDING) {
		if (r->phase != PH_VEND || !vm_slot_available(vm, r->jslot) || r->credit < r->jprice) {
			return 2;
		}
	}
	/* I3: bảo toàn tiền */
	if (r->total_in != r->total_sold + r->total_paid + r->credit + (uint32_t)r->pending * VM_NOTE) {
		return 3;
	}
	/* I4: luôn đủ tờ 10k để trả số dư và số còn nợ */
	if ((uint32_t)r->credit / VM_NOTE + r->pending > r->hopper) {
		return 4;
	}
	/* I5: trạng thái khớp với số liệu */
	switch (vm->state) {
	case ST_IDLE:
		if (r->credit || r->pending || r->phase != PH_NONE) {
			return 5;
		}
		break;
	case ST_CREDIT:
		if (!r->credit || r->phase != PH_NONE || r->pending) {
			return 5;
		}
		break;
	case ST_PAYOUT:
		if (r->phase != PH_PAYOUT || !r->pending || r->credit) {
			return 5;
		}
		break;
	case ST_OOS:
		if (r->credit || (r->pending && !(r->flags & FL_PAY_JAM))) {
			return 5;
		}
		break;
	case ST_ADMIN_PIN:
	case ST_ADMIN_LOCK:
	case ST_ADMIN:
		if (r->credit || (r->pending && !(r->flags & FL_PAY_JAM))) {
			return 5;
		}
		break;
	default:
		break;
	}
	/* I6: số dư là bội của 10 và không vượt trần */
	if (r->credit > VM_MAX_CREDIT || r->credit % VM_NOTE) {
		return 6;
	}
	return 0;
}

/* ------------------------------------------------------------------ tên, chữ */
const char *vm_state_name(uint8_t st)
{
	static const char *const n[ST__COUNT] = {
		"BOOT", "IDLE", "CREDIT", "VENDING", "PAYOUT", "OOS",
		"ADMIN_PIN", "ADMIN_LOCK", "ADMIN",
	};
	return st < ST__COUNT ? n[st] : "?";
}

const char *vm_event_name(uint8_t ev)
{
	static const char *const n[EV__COUNT] = {
		"-", "COIN", "NUM", "OK", "CANCEL", "BACK", "ADMIN", "DOOR_OPEN",
		"DOOR_CLOSE", "DROP_OK", "NOTE_OUT", "TIMEOUT",
	};
	return ev < EV__COUNT ? n[ev] : "?";
}

const char *vm_action_name(uint8_t a)
{
	static const char *const n[ACT__COUNT] = {
		"-", "MOTOR_ON", "MOTOR_OFF", "PAY_NOTE", "REJECT_COIN", "TIMER_START",
		"TIMER_STOP", "BEEP_OK", "BEEP_ERR", "MOTOR_TEST",
	};
	return a < ACT__COUNT ? n[a] : "?";
}

int vm_msg_text(const vm_t *vm, const vm_out_t *o, char *buf, size_t len)
{
	static const char *const oos[] = {
		"", "HET HANG - LIEN HE BAO TRI", "KET TIEN THOI - LIEN HE BAO TRI",
		"LOI DU LIEU - LIEN HE BAO TRI",
	};
	static const char *const menu[] = {
		"MENU: 1 Nap hang 2 Gia 3 Ket 4 Tien thoi 5 Thong ke 6 Nhat ky 7 Thu dong co 8 Doi PIN 9 Xoa loi",
		"NAP HANG: chon o (1-9) de nap day, OK = nap day ca 9 o",
		"DAT GIA: chon o (1-9)",
		"KET TIEN: OK = da rut het tien trong ket",
		"TIEN THOI: OK = nap day 50 to, phim d = con d*10 to",
		"THONG KE: OK = xoa so luong ban",
		"NHAT KY: xem tren man hinh / UART",
		"THU DONG CO: chon o (1-9)",
		"DOI PIN: nhap 4 so roi OK",
		"XOA LOI: OK = mo khoa o loi, xu ly ket tien",
	};
	uint8_t a = o->msg_a, b = o->msg_b;

	switch (o->msg) {
	case MSG_WELCOME:      return snprintf(buf, len, "Moi dua tien (10k/20k/50k) va chon o 1-9");
	case MSG_CREDIT:       return snprintf(buf, len, "Da nhan %uk. So du %uk - chon o, E = thoi tien", b, a);
	case MSG_REJ_INVALID:  return snprintf(buf, len, "Tien khong hop le - da tra lai");
	case MSG_REJ_MAX:      return snprintf(buf, len, "Toi da %uk - da tra lai to %uk", VM_MAX_CREDIT, a);
	case MSG_REJ_CHANGE:   return snprintf(buf, len, "Khong du tien thoi - vui long dua to 10k");
	case MSG_REJ_BUSY:     return snprintf(buf, len, "May dang ban - da tra lai to %uk", a);
	case MSG_SOLD_OUT:     return snprintf(buf, len, "O %u da HET - chon o khac", a);
	case MSG_SLOT_FAULT:   return snprintf(buf, len, "O %u dang loi - chon o khac", a);
	case MSG_NEED_MORE:    return snprintf(buf, len, "O %u: con thieu %uk", a, b);
	case MSG_VENDING:      return snprintf(buf, len, "Dang nha san pham o %u...", a);
	case MSG_THANKS:       return a ? snprintf(buf, len, "Lay SP o %u. Con %uk: mua tiep, E = thoi tien", b, a)
				        : snprintf(buf, len, "Cam on! Nhan san pham o %u", b);
	case MSG_CHANGE:       return snprintf(buf, len, "Tra tien thoi %uk - cam on quy khach", b);
	case MSG_JAM_REFUND:   return snprintf(buf, len, "O %u bi ket - hoan lai %uk", a, b);
	case MSG_REFUND:       return snprintf(buf, len, "Hoan lai %uk", b);
	case MSG_TIMEOUT_REFUND: return snprintf(buf, len, "Qua 60 s khong chon - hoan lai %uk", b);
	case MSG_RECOVERED: {
		static const char *const r[] = { "", "con tien cua khach -> hoan lai",
			"mat dien khi dang nha hang -> hoan tien, khoa o",
			"mat dien khi dang tra tien -> tra tiep", "EEPROM moi -> nap mac dinh",
			"EEPROM hong ca hai ban -> coi nhu het hang", "mot ban luu hong -> dung ban con lai" };
		return snprintf(buf, len, "Khoi dong lai: %s", a < 7 ? r[a] : "?");
	}
	case MSG_OOS:          return snprintf(buf, len, "NGUNG PHUC VU: %s", a < 4 ? oos[a] : "?");
	case MSG_PIN:          return snprintf(buf, len, "BAO TRI - nhap PIN: %.*s", a, "****");
	case MSG_PIN_WRONG:    return snprintf(buf, len, "Sai PIN - con %u lan", a);
	case MSG_LOCKED:       return snprintf(buf, len, "Sai PIN 3 lan - khoa 30 s");
	case MSG_ADMIN:
		if (a == 2 && b) {
			return snprintf(buf, len, "DAT GIA o %u (hien %uk): phim 1-5 = 10k-50k", b, vm->rec.price[b - 1]);
		}
		if (a == 8 && b) {
			return snprintf(buf, len, "DOI PIN: %.*s", b, "****");
		}
		return snprintf(buf, len, "%s", a < 10 ? menu[a] : "?");
	case MSG_ADMIN_DONE:   return snprintf(buf, len, "Da thuc hien muc %u (%u)", a, b);
	case MSG_PAY_JAM:      return snprintf(buf, len, "KET BO NHA TIEN - con no khach %uk", (unsigned)a * VM_NOTE);
	default:
		buf[0] = 0;
		return 0;
	}
}
