/*
 * vm_core.h - Lõi máy bán nước tự động (C thuần, không phụ thuộc Zephyr)
 *
 * Toàn bộ logic nghiệp vụ nằm ở đây: máy trạng thái, tiền, tồn kho, chế độ
 * bảo trì, lưu trữ an toàn (hai bản A/B + CRC16 + số thứ tự) và phục hồi sau
 * mất điện. Firmware Zephyr và chương trình test trên PC dùng chung file này.
 *
 * Đơn vị tiền: nghìn đồng (k). Máy nhận tờ 10k, 20k, 50k; chỉ thối bằng tờ 10k.
 *
 * Cách dùng:
 *   vm_init(&vm, &store, now)       đọc EEPROM, phục hồi, sinh hành động khởi động
 *   vm_step(&vm, &ev, &out)         đưa một sự kiện vào, nhận danh sách hành động
 * Lõi không tự chạy động cơ hay hẹn giờ: nó chỉ trả về hành động (ACT_*) để
 * tầng phần cứng thực hiện. Mọi thay đổi cần nhớ được ghi xuống bộ nhớ TRƯỚC khi
 * hành động tương ứng được trả về (ghi trước, làm sau).
 */
#ifndef VM_CORE_H
#define VM_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ hằng số */
#define VM_SLOTS          9     /* lưới 3x3 */
#define VM_SLOT_CAP       10    /* mỗi ô chứa tối đa 10 sản phẩm */
#define VM_MAX_CREDIT     100   /* số dư tối đa (k) */
#define VM_NOTE           10    /* tờ thối duy nhất (k) */
#define VM_PRICE_MIN      10
#define VM_PRICE_MAX      50
#define VM_LOW_STOCK      2     /* còn <= 2 thì báo "sắp hết" */
#define VM_HOPPER_FULL    50    /* nạp đầy hộp tờ 10k = 50 tờ */
#define VM_HOPPER_LOW     5
#define VM_PIN_LEN        4
#define VM_PIN_TRIES      3

/* Thời gian (ms) – tầng phần cứng hẹn giờ theo ACT_TIMER_START */
#define VM_T_IDLE_MS      60000 /* không thao tác 60 s -> tự hoàn tiền */
#define VM_T_MOTOR_MS     3000  /* quá 3 s chưa thấy rơi hàng -> kẹt */
#define VM_T_NOTE_MS      2000  /* quá 2 s chưa nhả xong một tờ -> kẹt tiền */
#define VM_T_LOCK_MS      30000 /* nhập sai PIN 3 lần -> khoá 30 s */

/* Địa chỉ trong EEPROM (AT24C512, trang 128 byte) */
#define VM_REC_ADDR_A     0x0000
#define VM_REC_ADDR_B     0x0080
#define VM_REC_MAGIC      0x4D424E31u /* "MBN1" */

/* ------------------------------------------------------------------ kiểu */
typedef enum {
	ST_BOOT = 0,
	ST_IDLE,        /* chờ khách, số dư 0 */
	ST_CREDIT,      /* khách đã bỏ tiền */
	ST_VENDING,     /* đang nhả hàng (giao dịch pha 1 đã ghi) */
	ST_PAYOUT,      /* đang trả tiền (thối hoặc hoàn) */
	ST_OOS,         /* ngừng phục vụ */
	ST_ADMIN_PIN,   /* nhập PIN bảo trì */
	ST_ADMIN_LOCK,  /* khoá do nhập sai PIN */
	ST_ADMIN,       /* menu bảo trì */
	ST__COUNT
} vm_state_t;

typedef enum {
	EV_NONE = 0,
	EV_COIN,        /* arg = mệnh giá (k); khác 10/20/50 = tiền lạ */
	EV_NUM,         /* arg = 1..9: chọn ô (khách) hoặc chữ số (bảo trì) */
	EV_OK,
	EV_CANCEL,      /* HỦY / hoàn tiền */
	EV_BACK,
	EV_ADMIN,       /* giữ phím ADMIN 2 s */
	EV_DOOR_OPEN,   /* X1: cửa bảo trì mở */
	EV_DOOR_CLOSE,
	EV_DROP_OK,     /* X0: cảm biến thấy sản phẩm rơi */
	EV_NOTE_OUT,    /* bộ nhả tiền báo đã nhả xong một tờ 10k */
	EV_TIMEOUT,     /* arg = vm_timer_t */
	EV__COUNT
} vm_event_type_t;

typedef enum {
	TMR_IDLE = 0, TMR_MOTOR, TMR_NOTE, TMR_LOCK, TMR__COUNT
} vm_timer_t;

typedef struct {
	uint8_t type;   /* vm_event_type_t */
	uint8_t arg;
} vm_event_t;

typedef enum {
	ACT_NONE = 0,
	ACT_MOTOR_ON,     /* arg = ô 1..9 */
	ACT_MOTOR_OFF,
	ACT_PAY_NOTE,     /* nhả MỘT tờ 10k; chờ EV_NOTE_OUT */
	ACT_REJECT_COIN,  /* trả lại tờ tiền vừa đưa vào */
	ACT_TIMER_START,  /* arg = vm_timer_t */
	ACT_TIMER_STOP,   /* arg = vm_timer_t */
	ACT_BEEP_OK,
	ACT_BEEP_ERR,
	ACT_MOTOR_TEST,   /* arg = ô: chạy thử động cơ trong bảo trì, không trừ hàng */
	ACT__COUNT
} vm_action_type_t;

typedef struct {
	uint8_t type;
	uint8_t arg;
} vm_action_t;

/* Thông báo hiển thị cho khách / người bảo trì (tầng giao diện đổi ra chữ) */
typedef enum {
	MSG_NONE = 0,
	MSG_WELCOME,        /* Mời bỏ tiền, chọn ô */
	MSG_CREDIT,         /* Đã nhận a k */
	MSG_REJ_INVALID,    /* Tiền không hợp lệ */
	MSG_REJ_MAX,        /* Vượt 100k */
	MSG_REJ_CHANGE,     /* Không đủ tiền thối, chỉ nhận tờ 10k */
	MSG_REJ_BUSY,       /* Đang bận / cửa mở */
	MSG_SOLD_OUT,       /* a = ô: ô đã HẾT */
	MSG_SLOT_FAULT,     /* a = ô: ô đang lỗi */
	MSG_NEED_MORE,      /* a = ô, b = còn thiếu (k) */
	MSG_VENDING,        /* a = ô */
	MSG_THANKS,         /* a = tiền thối (k) */
	MSG_JAM_REFUND,     /* a = ô bị kẹt, b = tiền hoàn (k) */
	MSG_REFUND,         /* b = tiền hoàn (k) */
	MSG_TIMEOUT_REFUND, /* b = tiền hoàn (k) */
	MSG_RECOVERED,      /* sau mất điện: a = lý do (VM_RECOV_*) */
	MSG_OOS,            /* a = lý do (VM_OOS_*) */
	MSG_PIN,            /* a = số chữ số đã nhập */
	MSG_PIN_WRONG,      /* a = số lần còn lại */
	MSG_LOCKED,
	MSG_ADMIN,          /* a = mục menu đang mở (0 = menu chính), b = phụ */
	MSG_ADMIN_DONE,     /* a = mục vừa thực hiện, b = tham số */
	MSG_PAY_JAM,        /* kẹt bộ nhả tiền */
	MSG_CHANGE,         /* khách nhấn OK lấy tiền thối: b = số tiền (k) */
	MSG__COUNT
} vm_msg_t;

enum { VM_OOS_SOLD_OUT = 1, VM_OOS_PAY_JAM = 2, VM_OOS_DATA = 3 };
enum { VM_RECOV_CREDIT = 1, VM_RECOV_VEND = 2, VM_RECOV_PAYOUT = 3,
       VM_RECOV_BLANK = 4, VM_RECOV_CORRUPT = 5, VM_RECOV_ONE_COPY = 6 };

/* Giai đoạn giao dịch được ghi trong bản lưu (journal) */
enum { PH_NONE = 0, PH_VEND = 1, PH_PAYOUT = 2 };

/* Cờ trong bản lưu */
#define FL_PAY_JAM   0x01u
#define FL_DATA_LOST 0x02u

/*
 * Bản ghi lưu trong EEPROM. Ghi luân phiên vào hai trang A/B, mỗi lần tăng seq.
 * Khi đọc lại chọn bản hợp lệ (magic + CRC) có seq lớn nhất. Một lần ghi bị
 * hỏng giữa chừng chỉ làm hỏng một bản; bản kia vẫn là trạng thái trước đó.
 */
typedef struct __attribute__((packed)) {
	uint32_t magic;
	uint32_t seq;
	uint8_t  stock[VM_SLOTS];
	uint8_t  price[VM_SLOTS];   /* k */
	uint16_t fault_mask;        /* bit (ô-1) = ô lỗi, không bán */
	uint16_t sales[VM_SLOTS];   /* đã bán từ lần xoá thống kê */
	uint16_t hopper;            /* số tờ 10k trong hộp thối */
	uint16_t cash20, cash50;    /* số tờ trong két */
	uint8_t  credit;            /* số dư khách (k) */
	uint8_t  pending;           /* số tờ 10k còn phải trả */
	uint8_t  phase;             /* PH_* */
	uint8_t  jslot;             /* ô đang nhả (PH_VEND) */
	uint8_t  jprice;            /* giá của ô đó tại lúc bắt đầu */
	uint8_t  flags;             /* FL_* */
	uint8_t  pin[VM_PIN_LEN];   /* chữ số 1..9 */
	uint32_t total_in;          /* tổng tiền khách đưa vào (k) */
	uint32_t total_sold;        /* tổng doanh thu (k) */
	uint32_t total_paid;        /* tổng tiền đã trả ra (thối + hoàn) (k) */
	uint16_t crc;
} vm_rec_t;

/* Hàm truy cập bộ nhớ lâu dài: trả 0 nếu thành công */
typedef struct {
	int (*read)(void *ctx, uint16_t addr, void *buf, size_t len);
	int (*write)(void *ctx, uint16_t addr, const void *buf, size_t len);
	void *ctx;
} vm_store_t;

#define VM_MAX_ACTIONS 10

typedef struct {
	vm_action_t act[VM_MAX_ACTIONS];
	uint8_t n;
	uint8_t msg;       /* vm_msg_t */
	uint8_t msg_a, msg_b;
	uint8_t transition; /* số hiệu chuyển trạng thái T1.., 0 = không đổi gì */
	bool    saved;     /* có ghi bộ nhớ trong bước này */
} vm_out_t;

typedef struct {
	vm_rec_t rec;               /* phần cần nhớ khi mất điện */
	const vm_store_t *store;
	uint8_t state;              /* vm_state_t */
	uint8_t oos_reason;
	bool admin_req;             /* đã yêu cầu vào bảo trì, chờ xong giao dịch */
	bool door_open;
	uint8_t pin_buf[VM_PIN_LEN];
	uint8_t pin_n;
	uint8_t pin_wrong;
	uint8_t menu;               /* 0 = menu chính, 1..9 = mục */
	uint8_t menu_slot;          /* ô đang chọn trong mục 2 (đặt giá) */
	uint8_t pay_reason;         /* MSG_THANKS / MSG_REFUND / ... của lượt trả hiện tại */
	uint8_t save_errors;        /* số lần ghi bộ nhớ thất bại */
	uint16_t trans_count[40];   /* đếm số lần mỗi chuyển T1..Tn đã xảy ra */
} vm_t;

/* ------------------------------------------------------------------ API */
void vm_defaults(vm_rec_t *rec);
void vm_init(vm_t *vm, const vm_store_t *store, vm_out_t *out);
void vm_step(vm_t *vm, const vm_event_t *ev, vm_out_t *out);

/* Kiểm tra mọi bất biến; trả 0 nếu đúng, ngược lại mã bất biến bị vi phạm */
int  vm_check(const vm_t *vm);

/* Ô có bán được không (còn hàng và không lỗi) */
bool vm_slot_available(const vm_t *vm, int slot);
bool vm_all_unavailable(const vm_t *vm);

uint16_t vm_crc16(const void *data, size_t len);

const char *vm_state_name(uint8_t st);
const char *vm_event_name(uint8_t ev);
const char *vm_action_name(uint8_t act);

/* Đổi thông báo ra câu tiếng Việt không dấu (dùng cho UART và LCD) */
int vm_msg_text(const vm_t *vm, const vm_out_t *out, char *buf, size_t len);

#define VM_TRANS_MAX 30

#ifdef __cplusplus
}
#endif
#endif /* VM_CORE_H */
