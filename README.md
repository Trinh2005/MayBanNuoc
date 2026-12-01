# BTL CO3053 – Máy bán nước tự động: MÃ NGUỒN

Kit BKIT ARM4 (STM32F407ZGT6), Zephyr RTOS v4.4. Tài liệu (thiết kế, báo cáo, slide LaTeX) ở
`E:\Study\HK261\[CO3053] Hệ thống nhúng\MayBanNuoc\`.

```text
MayBanNuoc/
├── core/       vm_core.c/.h  – lõi C thuần: FSM, tiền, tồn kho, bảo trì, EEPROM A/B, phục hồi
├── firmware/   project Zephyr (main, keypad, lcd, ui, storage, io, uart_in, logger, selftest)
│   └── boards/ cấu hình bản chạy thử trên PC (native_sim)
├── tests/      unit test, ngẫu nhiên + mất điện, mutation test, run_all_tests.ps1, logs/
└── tools/      gen_font.py (font LCD), ui_render/ (vẽ giao diện LCD ra ảnh)
```

## Build và nạp (PowerShell)
```powershell
D:\zp\zephyrproject\.venv\Scripts\Activate.ps1
$env:ZEPHYR_BASE = "D:\zp\zephyrproject\zephyr"
cd D:\zp\MayBanNuoc\firmware
west build -p always -b stm32f4_disco .
west flash
```
Serial Monitor 115200, nhấn Reset. Nhấn `d` để chạy kịch bản demo, `?` để xem bảng phím.

Tuỳ chọn khi build (thêm sau `--`): `-DCONFIG_VM_LCD=n` tắt LCD, `-DCONFIG_VM_SENSOR_INPUTS=y` dùng X0/X1 thật,
`-DCONFIG_VM_DEMO_AT_BOOT=y` tự chạy demo, `-DCONFIG_VM_LCD_MADCTL=0x00 -DCONFIG_VM_LCD_INVERT=y` nếu LCD là ST7789.

## Phím
Kit 4x4:
```
[1] [2] [3] [+10k]
[4] [5] [6] [+20k]
[7] [8] [9] [+50k]
[ADMIN giữ 2s] [OK] [HỦY] [BACK]
```
PC: `1-9` ô, `a/b/c` = 10k/20k/50k, `x` tiền lạ, `k` OK, `h` HỦY, `q` BACK, `m` ADMIN, `o/l` mở/đóng cửa,
`j`/`n` lần nhả hàng/tiền kế tiếp bị kẹt, `i` trạng thái, `g` nhật ký, `t` tự kiểm tra, `d` demo.
Bảo trì: PIN mặc định **1234**.

## Lần đầu nạp kit – cần kiểm tra
1. Nhấn lần lượt 16 phím: log `PHIM KIT n (hang h, cot c)` phải đúng vị trí. Sai: sửa `key_of_bit` trong `firmware/src/keypad.c`.
2. Log `LCD: ID doc duoc 0x....`: 9341 = ILI9341 (mặc định), 85xx = ST7789 (đổi MADCTL/INVERT như trên).
   ID 0000/FFFF mà màn hình vẫn có: build thêm `-DCONFIG_VM_LCD_FORCE=y`.
3. LED đồng hồ hiện sai: thử đổi `CONFIG_VM_LED7_SEG_ACTIVE_LOW`, `CONFIG_VM_LED7_DIG_ACTIVE_LOW`, `CONFIG_VM_LED7_SEG_FIRST`.
4. Log phải báo `EEPROM AT24C512 ok` thì test mất điện (nhấn Reset khi đang nhả) mới có ý nghĩa.

## Kiểm thử trên PC
```powershell
cd D:\zp\MayBanNuoc\tests
.\run_all_tests.ps1      # 479/479 unit, 3 triệu bước ngẫu nhiên + 204 ca mất điện, mutation 20/20
```
