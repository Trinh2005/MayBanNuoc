/*
 * io.c - Ngoại vi đơn giản: Y0/Y1/LED3, còi PF8, ngõ vào X0/X1
 */
#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>

#include "app.h"

/* ---------------------------------------------------------------- ngõ ra */
static const struct gpio_dt_spec led3 = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
static const struct gpio_dt_spec y0 = GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios);
static const struct gpio_dt_spec y1 = GPIO_DT_SPEC_GET(DT_ALIAS(led2), gpios);

int outputs_init(void)
{
	if (!gpio_is_ready_dt(&led3) || !gpio_is_ready_dt(&y0) || !gpio_is_ready_dt(&y1)) {
		return -ENODEV;
	}
	gpio_pin_configure_dt(&led3, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&y0, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&y1, GPIO_OUTPUT_INACTIVE);
	return 0;
}

void out_motor(bool on)  { gpio_pin_set_dt(&y0, on); }
void out_payout(bool on) { gpio_pin_set_dt(&y1, on); }
void out_heartbeat_toggle(void) { gpio_pin_toggle_dt(&led3); }

/* ---------------------------------------------------------------- còi (PF8) */
static const struct gpio_dt_spec buzzer = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), buzzer_gpios);
static K_SEM_DEFINE(beep_sem, 0, 1);
static volatile uint8_t beep_kind;   /* 0 = tích phím, 1 = tốt, 2 = lỗi */

void buzzer_init(void)
{
	if (gpio_is_ready_dt(&buzzer)) {
		gpio_pin_configure_dt(&buzzer, GPIO_OUTPUT_INACTIVE);
	}
}

void buzzer_beep(bool ok)
{
	if (IS_ENABLED(CONFIG_VM_BUZZER)) {
		beep_kind = ok ? 1 : 2;
		k_sem_give(&beep_sem);
	}
}

/* Tiếng "tích" ngắn khi một phím trên kit được chấp nhận */
void buzzer_click(void)
{
	if (IS_ENABLED(CONFIG_VM_BUZZER)) {
		if (k_sem_count_get(&beep_sem) == 0) {   /* không đè lên tiếng báo đang chờ */
			beep_kind = 0;
			k_sem_give(&beep_sem);
		}
	}
}

static void tone(int half_us, int ms)
{
	for (int t = 0; t < ms * 1000; t += 2 * half_us) {
		gpio_pin_set_dt(&buzzer, 1);
		k_busy_wait(half_us);
		gpio_pin_set_dt(&buzzer, 0);
		k_busy_wait(half_us);
	}
}

/* Thread ưu tiên thấp nhất: tạo sóng vuông bằng GPIO (dùng được cho còi chủ động và thụ động) */
static void thread_buzzer(void *a, void *b, void *c)
{
	ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);
	while (1) {
		k_sem_take(&beep_sem, K_FOREVER);
		if (!gpio_is_ready_dt(&buzzer)) {
			continue;
		}
		if (beep_kind == 0) {
			tone(125, 15);         /* 4 kHz, 15 ms: tích phím */
		} else if (beep_kind == 1) {
			tone(250, 60);         /* 2 kHz, 60 ms */
		} else {
			tone(500, 120);        /* 1 kHz: hai tiếng trầm */
			k_msleep(60);
			tone(500, 120);
		}
	}
}
K_THREAD_DEFINE(buzzer_tid, 512, thread_buzzer, NULL, NULL, NULL, 14, 0, 0);

/* ---------------------------------------------------------------- ngõ vào X0 / X1 */
#ifdef CONFIG_VM_SENSOR_INPUTS
static const struct gpio_dt_spec x0 = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), drop_gpios);
static const struct gpio_dt_spec x1 = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), door_gpios);

/* Quét 10 ms, phải giữ mức 3 lần liên tiếp (30 ms) mới tính: lọc xung nhiễu */
static void thread_inputs(void *a, void *b, void *c)
{
	int c0 = 0, c1 = 0;
	bool s0 = false, s1 = false;

	ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);
	s1 = gpio_pin_get_dt(&x1) > 0;
	if (s1) {
		app_post(EV_DOOR_OPEN, 0, SRC_SENSOR);
	}
	while (1) {
		k_msleep(10);
		bool v0 = gpio_pin_get_dt(&x0) > 0, v1 = gpio_pin_get_dt(&x1) > 0;

		c0 = (v0 != s0) ? c0 + 1 : 0;
		if (c0 >= 3) {
			s0 = v0;
			c0 = 0;
			if (s0) {
				app_post(EV_DROP_OK, 0, SRC_SENSOR);
			}
		}
		c1 = (v1 != s1) ? c1 + 1 : 0;
		if (c1 >= 3) {
			s1 = v1;
			c1 = 0;
			app_post(s1 ? EV_DOOR_OPEN : EV_DOOR_CLOSE, 0, SRC_SENSOR);
		}
	}
}
K_THREAD_DEFINE(inputs_tid, 768, thread_inputs, NULL, NULL, NULL, 7, 0, K_TICKS_FOREVER);
#endif

int inputs_init(void)
{
#ifdef CONFIG_VM_SENSOR_INPUTS
	if (!gpio_is_ready_dt(&x0) || !gpio_is_ready_dt(&x1)) {
		return -ENODEV;
	}
	gpio_pin_configure_dt(&x0, GPIO_INPUT);
	gpio_pin_configure_dt(&x1, GPIO_INPUT);
	k_thread_start(inputs_tid);
#endif
	return 0;
}

