/* shim: đủ để biên dịch ui.c trên PC (chỉ dùng để vẽ hình giao diện) */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <string.h>
#define K_MUTEX_DEFINE(n) int n
#define k_mutex_lock(m, t) ((void)(m), 0)
#define k_mutex_unlock(m) ((void)(m))
#define K_FOREVER 0
#define K_NO_WAIT 0
#define k_msleep(x) ((void)0)
#define K_THREAD_STACK_DEFINE(n, s) static char n[s]
#define K_THREAD_STACK_SIZEOF(n) sizeof(n)
struct k_thread { int x; };
#define k_thread_create(...) 0
#define IS_ENABLED(x) 0
#define ARG_UNUSED(x) ((void)(x))
