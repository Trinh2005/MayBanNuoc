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
Theo nhãn in trên kit:
```
nhãn   1  2  3  ▲      chức năng   ô1  ô2  ô3  +10k
       4  5  6  ▼                  ô4  ô5  ô6  +20k
       7  8  9  ▶                  ô7  ô8  ô9  +50k
       E  0  B  ◀                  OK/LẤY TIỀN THỐI  ADMIN(giữ 2 s)  BACK  HỦY/hoàn tiền
```
**Mua nhiều món:** sau mỗi lần mua, tiền còn lại được giữ làm số dư để chọn tiếp (có thể đưa thêm tiền).
Nhấn **E** (PC: `k`) để lấy tiền thối, hoặc ◀ (PC: `h`). Bỏ đi 60 s không thao tác thì máy tự thối.
Bán món cuối cùng của cả máy hoặc đang chờ bảo trì thì thối ngay.

Trên kit: mỗi lần nhấn **một** phím, nghe tiếng "tích" là máy đã nhận (chống dội 30 ms, giữ không lặp).
Nhấn 2 phím cùng lúc bị bỏ qua. ADMIN (phím 0) phải giữ 2 s, buông sớm máy báo lỗi.

PC: `1-9` ô, `a/b/c` = 10k/20k/50k, `x` tiền lạ, `k` OK, `h` HỦY, `q` BACK, `m` ADMIN, `o/l` mở/đóng cửa,
`j`/`n` lần nhả hàng/tiền kế tiếp bị kẹt, `i` trạng thái, `g` nhật ký, `t` tự kiểm tra, `d` demo,
`p` dò phím trên kit, `z` hai lần trong 3 s = xoá dữ liệu về mặc định (nạp đầy hàng) rồi khởi động lại. Gõ được cả chuỗi, ví dụ `b4` + Send = đưa 20k rồi chọn ô 4.
Bảo trì: PIN mặc định **1234**.

## Lần đầu nạp kit – cần kiểm tra
1. Nhấn lần lượt 16 phím: log `PHIM KIT n (hang h, cot c)` phải đúng vị trí. Sai: gõ `p` trên Serial Monitor
   (máy đang chờ, không có tiền) rồi nhấn lần lượt 16 phím theo vị trí trái→phải, trên→dưới. Máy tự lập bảng,
   dùng ngay, lưu EEPROM (0x0200) và in dòng `key_of_bit[16] = {...}` để chép vào `firmware/src/keypad.c` nếu muốn.
   Lệnh `i` cho biết đang dùng bảng "mac dinh" hay "da do (EEPROM)".
2. Log `LCD: ID doc duoc 0x....`: 9341 = ILI9341 (mặc định), 85xx = ST7789 (đổi MADCTL/INVERT như trên).
   ID 0000/FFFF mà màn hình vẫn có: build thêm `-DCONFIG_VM_LCD_FORCE=y`.
3. LED đồng hồ hiện sai: thử đổi `CONFIG_VM_LED7_SEG_ACTIVE_LOW`, `CONFIG_VM_LED7_DIG_ACTIVE_LOW`, `CONFIG_VM_LED7_SEG_FIRST`.
4. Log phải báo `EEPROM AT24C512 ok` thì test mất điện (nhấn Reset khi đang nhả) mới có ý nghĩa.

## Kiểm thử trên PC
```powershell
cd D:\zp\MayBanNuoc\tests
.\run_all_tests.ps1      # 479/479 unit, 3 triệu bước ngẫu nhiên + 204 ca mất điện, mutation 20/20
```
