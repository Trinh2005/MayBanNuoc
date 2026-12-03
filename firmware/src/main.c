/*
 * main.c - Máy bán nước tự động trên kit BKIT ARM4 (STM32F407ZGT6), Zephyr RTOS
 *
 * thread_fsm là thread DUY NHẤT gọi vm_step(): mọi sự kiện (phím kit, phím PC,
 * timer, cảm biến, giả lập) đi qua một hàng đợi evt_q nên được xử lý tuần tự,
 * không có tranh chấp giữa "kiểm tra còn hàng" và "trừ hàng".
 */
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>

#include "app.h"

/* ---------------------------------------------------------------- hàng đợi sự kiện */
struct evt {
	uint8_t type;
	uint8_t arg;
	uint8_t src;
	uint8_t is_cmd;
};

K_MSGQ_DEFINE(evt_q, sizeof(struct evt), 32, 4);

static uint32_t dropped_events;

int app_post(uint8_t type, uint8_t arg, enum app_src src)
{
	struct evt e = { .type = type, .arg = arg, .src = (uint8_t)src, .is_cmd = 0 };

	if (k_msgq_put(&evt_q, &e, K_NO_WAIT) != 0) {
		dropped_events++;
		return -1;
	}
	return 0;
}

int app_cmd(uint8_t cmd, uint8_t arg)
{
	struct evt e = { .type = cmd, .arg = arg, .src = SRC_PC, .is_cmd = 1 };

	return k_msgq_put(&evt_q, &e, K_NO_WAIT);
}

/* ---------------------------------------------------------------- trạng thái */
static vm_t vm;
static vm_out_t out;
static struct ui_snap snap;
static bool jam_vend, jam_pay;
static const char *const src_name[] = { "kit", "pc", "timer", "gia lap", "kich ban", "cam bien" };

/* ---------------------------------------------------------------- timer của lõi */
static void tmr_cb(struct k_timer *t)
{
	app_post(EV_TIMEOUT, (uint8_t)(uintptr_t)k_timer_user_data_get(t), SRC_TIMER);
}

static struct k_timer tmr[TMR__COUNT];
static const uint32_t tmr_ms[TMR__COUNT] = {
	[TMR_IDLE] = VM_T_IDLE_MS, [TMR_MOTOR] = VM_T_MOTOR_MS,
	[TMR_NOTE] = VM_T_NOTE_MS, [TMR_LOCK] = VM_T_LOCK_MS,
};

/* ---------------------------------------------------------------- giả lập cơ cấu */
/*
 * Kit không có động cơ, cảm biến rơi hàng hay bộ nhả tiền. Y0 / Y1 mô phỏng hai
 * cơ cấu này; phản hồi (rơi hàng / đã nhả tờ) được giả lập sau một khoảng trễ.
 * Lệnh 'j' / 'n' làm lần kế tiếp bị kẹt để trình diễn đường lỗi.
 */
static void drop_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	app_post(EV_DROP_OK, 0, SRC_SIM);
}
static K_WORK_DELAYABLE_DEFINE(drop_work, drop_fn);

static void note_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	out_payout(false);
	app_post(EV_NOTE_OUT, 0, SRC_SIM);
}
static K_WORK_DELAYABLE_DEFINE(note_work, note_fn);

static void note_jam_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	out_payout(false);   /* kẹt: không báo đã nhả, lõi sẽ hết giờ TMR_NOTE */
}
static K_WORK_DELAYABLE_DEFINE(note_jam_work, note_jam_fn);

static void motor_test_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	out_motor(false);
}
static K_WORK_DELAYABLE_DEFINE(motor_test_work, motor_test_fn);

static void execute(const vm_out_t *o)
{
	for (int i = 0; i < o->n; i++) {
		const vm_action_t *a = &o->act[i];

		switch (a->type) {
		case ACT_MOTOR_ON:
			out_motor(true);
			snap.vend_slot = (int8_t)a->arg;
			if (jam_vend) {
				jam_vend = false;
				log_line("  (gia lap: o %u bi ket, khong co hang roi)", a->arg);
			} else if (!IS_ENABLED(CONFIG_VM_SENSOR_INPUTS)) {
				k_work_reschedule(&drop_work, K_MSEC(CONFIG_VM_SIM_DROP_MS));
			}
			break;
		case ACT_MOTOR_OFF:
			out_motor(false);
			snap.vend_slot = -1;
			k_work_cancel_delayable(&drop_work);
			break;
		case ACT_PAY_NOTE:
			out_payout(true);
			if (jam_pay) {
				jam_pay = false;
				log_line("  (gia lap: bo nha tien bi ket)");
				k_work_reschedule(&note_jam_work, K_MSEC(CONFIG_VM_SIM_NOTE_MS));
			} else {
				k_work_reschedule(&note_work, K_MSEC(CONFIG_VM_SIM_NOTE_MS));
			}
			break;
		case ACT_REJECT_COIN:
			log_line("  -> tra lai to %uk", a->arg);
			break;
		case ACT_TIMER_START:
			k_timer_start(&tmr[a->arg], K_MSEC(tmr_ms[a->arg]), K_NO_WAIT);
			break;
		case ACT_TIMER_STOP:
			k_timer_stop(&tmr[a->arg]);
			break;
		case ACT_BEEP_OK:
		case ACT_BEEP_ERR:
			buzzer_beep(a->type == ACT_BEEP_OK);
			break;
		case ACT_MOTOR_TEST:
			out_motor(true);
			k_work_reschedule(&motor_test_work, K_MSEC(500));
			break;
		default:
			break;
		}
	}
}

/* ---------------------------------------------------------------- nhật ký giao dịch */
#define AUDIT_N 64
static struct audit audit_ring[AUDIT_N];
static uint32_t audit_count;

void audit_add(const struct audit *a)
{
	audit_ring[audit_count % AUDIT_N] = *a;
	audit_count++;
}

int audit_get(int i, struct audit *a)
{
	if (i < 0 || (uint32_t)i >= audit_count || i >= AUDIT_N) {
		return -1;
	}
	*a = audit_ring[(audit_count - 1 - i) % AUDIT_N];
	return 0;
}

static uint32_t now_sec(void)
{
	uint32_t s;

	if (rtc_now(&s, NULL, NULL, NULL)) {
		return s;
	}
	return k_uptime_get_32() / 1000;
}

/* ---------------------------------------------------------------- ảnh trạng thái */
static uint8_t msg_kind(uint8_t m)
{
	switch (m) {
	case MSG_CREDIT: case MSG_THANKS: case MSG_ADMIN_DONE: case MSG_VENDING:
		return 1;
	case MSG_REJ_INVALID: case MSG_REJ_MAX: case MSG_REJ_CHANGE: case MSG_REJ_BUSY:
	case MSG_SOLD_OUT: case MSG_SLOT_FAULT: case MSG_NEED_MORE: case MSG_JAM_REFUND:
	case MSG_OOS: case MSG_PIN_WRONG: case MSG_LOCKED: case MSG_PAY_JAM:
		return 2;
	default:
		return 0;
	}
}

static void publish(const vm_out_t *o)
{
	snap.state = (vm_state_t)vm.state;
	snap.oos_reason = vm.oos_reason;
	snap.rec = vm.rec;
	snap.menu = vm.menu;
	snap.menu_slot = vm.menu_slot;
	snap.pin_n = vm.pin_n;
	if (o && o->msg != MSG_NONE) {
		vm_msg_text(&vm, o, snap.msg, sizeof(snap.msg));
		snap.msg_kind = msg_kind(o->msg);
	}
	snap.seq++;
	ui_publish(&snap);
}

/* ---------------------------------------------------------------- in thông tin */
static void print_info(void)
{
	const vm_rec_t *r = &vm.rec;

	log_line("==== TRANG THAI: %s%s ====", vm_state_name(vm.state),
		 vm.state == ST_OOS ? " (ngung phuc vu)" : "");
	for (int row = 0; row < 3; row++) {
		char line[96];
		int n = 0;

		for (int c = 0; c < 3; c++) {
			int s = row * 3 + c;
			const char *f = (r->fault_mask & (1u << s)) ? "LOI" : (r->stock[s] ? "   " : "HET");

			n += snprintf(line + n, sizeof(line) - n, " [o%d %2uk con %2u %s]", s + 1,
				      r->price[s], r->stock[s], f);
		}
		log_line("%s", line);
	}
	log_line(" so du %uk | no khach %u to | hop thoi %u to | ket 20k x%u, 50k x%u",
		 r->credit, r->pending, r->hopper, r->cash20, r->cash50);
	log_line(" tong nhan %luk = ban %luk + tra %luk + so du %uk + no %uk",
		 (unsigned long)r->total_in, (unsigned long)r->total_sold,
		 (unsigned long)r->total_paid, r->credit, r->pending * VM_NOTE);
	log_line(" bat bien: %s | EEPROM: %s (seq %lu, loi ghi %u) | RTC: %s | LCD: %s (ID %04X)",
		 vm_check(&vm) ? "SAI" : "dung", snap.eeprom_ok ? "AT24C512" : "RAM (khong luu)",
		 (unsigned long)r->seq, vm.save_errors, snap.rtc_ok ? "DS3231" : "khong co",
		 snap.lcd_ok ? "co" : "khong", snap.lcd_id);
	log_line(" ban do phim kit: %s (go 'p' de do lai)", keypad_map_source());

	char cov[2][100];
	int covered = 0;

	for (int h = 0; h < 2; h++) {
		int n = 0;

		cov[h][0] = 0;
		for (int t = 1 + h * 11; t <= 11 + h * 11; t++) {
			covered += vm.trans_count[t] > 0;
			n += snprintf(cov[h] + n, sizeof(cov[h]) - n, " T%d:%u", t, vm.trans_count[t]);
		}
	}
	log_line(" do phu %d/22 chuyen:%s", covered, cov[0]);
	log_line("                    %s", cov[1]);
	if (dropped_events) {
		log_line(" CANH BAO: da bo %lu su kien do hang doi day", (unsigned long)dropped_events);
	}
}

static void print_help(void)
{
	log_line("==== BANG PHIM ====");
	log_line(" Kit:  1 2 3 = o 1-3 | 4 5 6 = o 4-6 | 7 8 9 = o 7-9");
	log_line("       UP = +10k | DOWN = +20k | RIGHT = +50k");
	log_line("       E = OK / LAY TIEN THOI | 0 = ADMIN (giu 2 s) | B = BACK | LEFT = HUY/hoan tien");
	log_line(" Mua duoc nhieu mon: so du con lai giu nguyen; nhan E de lay tien thoi (60 s khong thao tac tu thoi).");
	log_line(" PC: 1-9 chon o | a/b/c = dua 10k/20k/50k | x = tien la | k = OK");
	log_line("     h = HUY | q = BACK | m = ADMIN | o/l = mo/dong cua bao tri");
	log_line("     j = lan nha hang ke tiep bi ket | n = lan nha tien ke tiep bi ket");
	log_line("     i = trang thai | g = nhat ky | t = tu kiem tra | d = kich ban demo | ? = bang nay");
	log_line("     z z = XOA DU LIEU, ve mac dinh (go z hai lan trong 3 s; may khoi dong lai)");
	log_line("     p = DO PHIM tren kit (nhan lan luot 16 phim neu so phim bao sai vi tri)");
	log_line(" Co the go nhieu ky tu mot lan, vd 'b4' = dua 20k roi chon o 4.");
	log_line(" Kit: moi lan nhan 1 phim (nhan 2 phim cung luc bi bo qua), nghe tieng tich la nhan duoc.");
	log_line(" Bao tri: PIN mac dinh 1234. Menu: 1 nap hang 2 gia 3 ket 4 to 10k 5 thong ke");
	log_line("          6 nhat ky 7 thu dong co 8 doi PIN 9 xoa loi");
}

static void print_audit(void)
{
	struct audit a;

	log_line("==== NHAT KY (moi nhat truoc) ====");
	for (int i = 0; i < 20 && audit_get(i, &a) == 0; i++) {
		log_line(" %02lu:%02lu:%02lu %-10s %3u  %s -> %s  T%u  so du %uk",
			 (unsigned long)(a.t / 3600 % 24), (unsigned long)(a.t / 60 % 60),
			 (unsigned long)(a.t % 60), vm_event_name(a.ev), a.arg,
			 vm_state_name(a.state_from), vm_state_name(a.state_to), a.trans, a.credit);
	}
}

/* ---------------------------------------------------------------- kịch bản demo */
static const struct { uint8_t type, arg; uint16_t wait_ms; const char *say; } demo[] = {
	{ EV_NONE, 0, 500, "1) Dua 20k + 50k, mua o 5 (30k) roi o 1 (10k) bang so du, E -> thoi 30k" },
	{ EV_COIN, 20, 800, NULL }, { EV_COIN, 50, 800, NULL }, { EV_NUM, 5, 2500, NULL },
	{ EV_NUM, 1, 2500, NULL }, { EV_OK, 0, 3500, NULL },
	{ EV_NONE, 0, 300, "2) Chon o 9 khi chua dua tien -> bao thieu" },
	{ EV_NUM, 9, 1500, NULL },
	{ EV_NONE, 0, 300, "3) Dua 30k (tien la) -> tra lai" },
	{ EV_COIN, 30, 1500, NULL },
	{ EV_NONE, 0, 300, "4) Ket dong co o 3 -> khong tru hang, hoan tien, khoa o" },
	{ EV_COIN, 20, 800, NULL }, { 0xFE, 0, 0, NULL }, { EV_NUM, 3, 6000, NULL },
	{ EV_NONE, 0, 300, "5) Chon o 3 dang loi -> bao loi, giu so du; HUY -> hoan" },
	{ EV_COIN, 10, 800, NULL }, { EV_NUM, 3, 1500, NULL }, { EV_CANCEL, 0, 2000, NULL },
	{ EV_NONE, 0, 300, "6) Vao bao tri: PIN 1234, menu 1 nap lai o 3 (mo khoa o)" },
	{ EV_ADMIN, 0, 1000, NULL }, { EV_NUM, 1, 300, NULL }, { EV_NUM, 2, 300, NULL },
	{ EV_NUM, 3, 300, NULL }, { EV_NUM, 4, 300, NULL }, { EV_OK, 0, 1200, NULL },
	{ EV_NUM, 1, 1000, NULL }, { EV_NUM, 3, 1200, NULL }, { EV_BACK, 0, 800, NULL },
	{ EV_BACK, 0, 1500, NULL },
	{ EV_NONE, 0, 300, "7) Mua lai o 3 sau khi nap" },
	{ EV_COIN, 20, 800, NULL }, { EV_NUM, 3, 2500, NULL },
#define BUY9 { EV_COIN, 50, 400, NULL }, { EV_NUM, 9, 1300, NULL }
	{ EV_NONE, 0, 300, "8) Ban het 10 chai o 9 (50k): dem nguoc tren man hinh" },
	BUY9, BUY9, BUY9, BUY9, BUY9, BUY9, BUY9, BUY9, BUY9, BUY9,
	{ EV_NONE, 0, 300, "9) Dua 50k, chon o 9 da HET -> giu so du; mua o 8 (40k), E -> thoi 10k" },
	{ EV_COIN, 50, 800, NULL }, { EV_NUM, 9, 2000, NULL }, { EV_NUM, 8, 2500, NULL },
	{ EV_OK, 0, 2000, NULL },
	{ EV_NONE, 0, 0, "Het kich ban demo. Thu: dua tien roi nhan Reset luc dang nha hang." },
};

static K_SEM_DEFINE(demo_sem, 0, 1);

static void thread_demo(void *a, void *b, void *c)
{
	ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);

	while (1) {
		k_sem_take(&demo_sem, K_FOREVER);
		for (size_t i = 0; i < ARRAY_SIZE(demo); i++) {
			if (demo[i].say) {
				log_line("---- DEMO %s", demo[i].say);
			}
			if (demo[i].type == 0xFE) {
				jam_vend = true;
			} else if (demo[i].type != EV_NONE) {
				app_post(demo[i].type, demo[i].arg, SRC_SCRIPT);
			}
			k_msleep(demo[i].wait_ms);
		}
		app_cmd(CMD_INFO, 0);
	}
}
K_THREAD_DEFINE(demo_tid, 1024, thread_demo, NULL, NULL, NULL, 8, 0, 0);

/* ---------------------------------------------------------------- lệnh phụ trợ */
static void handle_cmd(const struct evt *e)
{
	switch (e->type) {
	case CMD_INFO:      print_info(); break;
	case CMD_HELP:      print_help(); break;
	case CMD_LOG_DUMP:  print_audit(); break;
	case CMD_JAM_VEND:  jam_vend = true; log_line("Lan nha hang ke tiep se bi KET"); break;
	case CMD_JAM_PAY:   jam_pay = true; log_line("Lan nha tien ke tiep se bi KET"); break;
	case CMD_DEMO:      log_line("Chay kich ban demo..."); k_sem_give(&demo_sem); break;
	case CMD_SELFTEST: {
		int fails = selftest_run();

		log_line("TU KIEM TRA: %s (%d loi)", fails ? "CO LOI" : "DAT", fails);
		break;
	}
	case CMD_KEY_CAL:
		if (!keypad_cal_busy() && vm.state != ST_IDLE && vm.state != ST_OOS) {
			log_line("Chi do phim khi may dang cho khach (khong co tien, khong o bao tri)");
		} else {
			keypad_cal_start();
		}
		break;
	case CMD_KEYMAP_SAVE: keypad_map_save(); break;
	case CMD_FACTORY: {
		static int64_t first;
		int64_t now = k_uptime_get();

		if (vm.state != ST_IDLE && vm.state != ST_OOS) {
			log_line("Chi xoa du lieu khi may dang cho (khong co tien, khong o bao tri)");
		} else if (first == 0 || now - first > 3000) {
			first = now;
			log_line("Go 'z' them lan nua trong 3 s de XOA DU LIEU (nap day hang, gia mac dinh)");
		} else {
			static const uint8_t ff[64] = { [0 ... 63] = 0xFF };
			int err = 0;

			for (uint16_t a = 0; a < 0x100; a += sizeof(ff)) {
				err |= eeprom_store.write(NULL, a, ff, sizeof(ff));
			}
			log_line("XOA DU LIEU: %s - khoi dong lai...", err ? "LOI GHI EEPROM" : "xong");
			k_msleep(200);
			sys_reboot(SYS_REBOOT_COLD);
		}
		break;
	}
	case CMD_BAD_KEY:   log_line("Phim '%c' khong dung. Nhan ? de xem bang phim", e->arg); break;
	default: break;
	}
}

/* ---------------------------------------------------------------- watchdog */
static const struct device *wdt;
static int wdt_ch = -1;

static void watchdog_start(void)
{
#if DT_HAS_COMPAT_STATUS_OKAY(st_stm32_watchdog)
	struct wdt_timeout_cfg cfg = { .window = { .min = 0, .max = 3000 }, .flags = WDT_FLAG_RESET_SOC };

	wdt = DEVICE_DT_GET(DT_COMPAT_GET_ANY_STATUS_OKAY(st_stm32_watchdog));
	if (!device_is_ready(wdt)) {
		wdt = NULL;
		return;
	}
	wdt_ch = wdt_install_timeout(wdt, &cfg);
	if (wdt_ch < 0 || wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG) < 0) {
		wdt = NULL;
	}
#endif
}

static void wdt_kick(void)
{
	if (wdt) {
		wdt_feed(wdt, wdt_ch);
	}
}

/* ---------------------------------------------------------------- vòng xử lý */
static void log_step(const struct evt *e, uint8_t from)
{
	char text[96];
	char t[12] = "";

	vm_msg_text(&vm, &out, text, sizeof(text));
	if (!text[0] && e->type == EV_NOTE_OUT) {
		snprintf(text, sizeof(text), "da tra 1 to 10k, con %uk", vm.rec.pending * VM_NOTE);
	}
	if (out.transition) {
		snprintf(t, sizeof(t), "T%u", out.transition);
	}
	log_line("%-10s %3u (%-8s) | %-10s -> %-10s %-3s | so du %3uk | %s",
		 vm_event_name(e->type), e->arg, src_name[e->src], vm_state_name(from),
		 vm_state_name(vm.state), t, vm.rec.credit, text);
}

int main(void)
{
	int err = 0;

	log_raw("\r\n\r\n==== MAY BAN NUOC TU DONG - BTL CO3053 - BKIT ARM4 + Zephyr ====\r\n");

	if (outputs_init()) err |= 1;
	buzzer_init();
	snap.eeprom_ok = eeprom_init() == 0;
	snap.rtc_ok = rtc_init() == 0;
	if (keypad_init()) err |= 2;
	if (inputs_init()) err |= 4;

	for (int i = 0; i < TMR__COUNT; i++) {
		k_timer_init(&tmr[i], tmr_cb, NULL);
		k_timer_user_data_set(&tmr[i], (void *)(uintptr_t)i);
	}

	snap.vend_slot = -1;
	vm_init(&vm, &eeprom_store, &out);
	execute(&out);
	vm_msg_text(&vm, &out, snap.msg, sizeof(snap.msg));
	snap.msg_kind = msg_kind(out.msg);

	snap.lcd_ok = ui_init() == 0;
	snap.lcd_id = ui_lcd_id;
	publish(&out);

	log_line("Khoi dong: %s | %s", vm_state_name(vm.state), snap.msg);
	log_line("EEPROM %s, RTC %s, LCD %s, phim kit %s",
		 snap.eeprom_ok ? "AT24C512 ok" : "KHONG CO -> luu trong RAM",
		 snap.rtc_ok ? "DS3231 ok" : "khong co", snap.lcd_ok ? "ok" : "khong co",
		 (err & 2) ? "LOI (dung phim PC)" : "ok");
	print_help();

	watchdog_start();
	if (IS_ENABLED(CONFIG_VM_SELFTEST_AT_BOOT)) {
		app_cmd(CMD_SELFTEST, 0);
	}
	if (IS_ENABLED(CONFIG_VM_DEMO_AT_BOOT)) {
		app_cmd(CMD_DEMO, 0);
	}

	/* thread_fsm chính là thread main */
	while (1) {
		struct evt e;

		wdt_kick();
		if (k_msgq_get(&evt_q, &e, K_MSEC(500)) != 0) {
			out_heartbeat_toggle();
			continue;
		}
		if (e.is_cmd) {
			handle_cmd(&e);
			continue;
		}

		vm_event_t ve = { e.type, e.arg };
		uint8_t from = vm.state;

		vm_step(&vm, &ve, &out);
		execute(&out);

		if (out.transition || out.msg != MSG_NONE) {
			log_step(&e, from);
		}
		if (out.transition) {
			struct audit a = {
				.t = now_sec(), .ev = e.type, .arg = e.arg, .state_from = from,
				.state_to = vm.state, .trans = out.transition, .credit = vm.rec.credit,
			};
			audit_add(&a);
		}
		if (vm_check(&vm)) {
			log_line("!!! BAT BIEN I%d SAI - bao loi cho nhom phat trien", vm_check(&vm));
		}
		publish(&out);
	}
	return 0;
}
