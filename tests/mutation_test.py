"""mutation_test.py - Cài cố ý từng lỗi vào core/vm_core.c và kiểm bộ test có bắt được không.

Chạy:  python mutation_test.py     (cần gcc trong PATH)
Mỗi lỗi: chép vm_core.c, sửa một chỗ, build test_core + test_fuzz, chạy.
Lỗi "bị bắt" nếu ít nhất một chương trình test báo thất bại.
"""
import os, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.join(HERE, '..', 'core')
EXE = '.exe' if os.name == 'nt' else ''

MUTANTS = [
    ("Bo kiem tra o HET khi chon",            "if (vm->rec.stock[s - 1] == 0) {", "if (0) {"),
    ("Bo kiem tra o LOI khi chon",            "if (vm->rec.fault_mask & (1u << (s - 1))) {\n\t\tact(o, ACT_BEEP_ERR, 0);\n\t\tmsg(o, MSG_SLOT_FAULT", "if (0) {\n\t\tact(o, ACT_BEEP_ERR, 0);\n\t\tmsg(o, MSG_SLOT_FAULT"),
    ("Chap nhan thieu 10k",                   "vm->rec.credit < price", "vm->rec.credit + 10 < price"),
    ("Bo luat R (du to 10k de hoan)",         "if (credit2 / VM_NOTE > hopper2) {", "if (0) {"),
    ("Tran so du 200k thay vi 100k",          "if (credit2 > VM_MAX_CREDIT) {", "if (credit2 > 200) {"),
    ("Khong tru hang khi ban",                "\tvm->rec.stock[s - 1]--;\n", "\n"),
    ("Ket dong co nhung khong khoa o",        "\tvm->rec.fault_mask |= (uint16_t)(1u << (s - 1));\n\tact(o, ACT_BEEP_ERR, 0);\n\tmsg(o, MSG_JAM_REFUND", "\tact(o, ACT_BEEP_ERR, 0);\n\tmsg(o, MSG_JAM_REFUND"),
    ("Ket dong co van tru hang",              "\tvm->rec.fault_mask |= (uint16_t)(1u << (s - 1));\n\tact(o, ACT_BEEP_ERR", "\tvm->rec.stock[s - 1]--;\n\tvm->rec.fault_mask |= (uint16_t)(1u << (s - 1));\n\tact(o, ACT_BEEP_ERR"),
    ("Khong ghi pha VEND truoc dong co",      "\tvm->rec.phase = PH_VEND;\n", "\tvm->rec.phase = PH_NONE;\n"),
    ("Phuc hoi VEND khong khoa o",            "\t\t\tvm->rec.fault_mask |= (uint16_t)(1u << (vm->rec.jslot - 1));\n\t\t}\n\t\tvm->pay_reason = MSG_REFUND;", "\t\t}\n\t\tvm->pay_reason = MSG_REFUND;"),
    ("Phuc hoi: khong hoan so du",            "\tif (vm->rec.credit > 0) {\n\t\t/* Mất điện", "\tif (0) {\n\t\t/* Mất điện"),
    ("Khong kiem CRC",                        "r->crc == vm_crc16(r, REC_CRC_LEN)", "1"),
    ("Chon ban luu cu hon",                   "(a.seq >= b.seq) ? a : b", "(a.seq >= b.seq) ? b : a"),
    ("Hong ca hai ban van tin ton kho",       "\t\tmemset(vm->rec.stock, 0, sizeof(vm->rec.stock));\n", "\n"),
    ("Quen cong tong tien da tra",            "\tvm->rec.total_paid += VM_NOTE;\n", "\n"),
    ("Hoan tien chia sai menh gia",           "vm->rec.pending + vm->rec.credit / VM_NOTE", "vm->rec.pending + vm->rec.credit / 20"),
    ("Moi PIN deu dung",                      "memcmp(vm->pin_buf, vm->rec.pin, VM_PIN_LEN) == 0", "1"),
    ("Het ca 9 o van phuc vu",                "} else if (vm_all_unavailable(vm)) {", "} else if (0) {"),
    ("Cua mo van nhan tien",                  "\tif (vm->door_open) {", "\tif (0) {"),
    ("60 s khong hoan tien",                  "customer_refund(vm, o, MSG_TIMEOUT_REFUND, 10);", ";"),
]


def run(cmd, cwd):
    return subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300).returncode


def main():
    src = open(os.path.join(CORE, 'vm_core.c'), encoding='utf-8').read()
    caught = 0
    tmp = tempfile.mkdtemp()
    shutil.copy(os.path.join(CORE, 'vm_core.h'), tmp)
    for f in ('harness.h', 'test_core.c', 'test_fuzz.c'):
        shutil.copy(os.path.join(HERE, f), tmp)
    print("=== Mutation test: cai %d loi vao vm_core.c ===" % len(MUTANTS))
    for i, (name, old, new) in enumerate(MUTANTS, 1):
        if src.count(old) != 1:
            print("  M%02d %-40s  KHONG AP DUNG DUOC (tim thay %d cho)" % (i, name, src.count(old)))
            continue
        open(os.path.join(tmp, 'vm_core.c'), 'w', encoding='utf-8').write(src.replace(old, new))
        ok = True
        for t, args in (('test_core', []), ('test_fuzz', ['300000', '200000'])):
            if run(['gcc', '-std=c11', '-O2', '-I.', t + '.c', 'vm_core.c', '-o', t + EXE], tmp) != 0:
                print("  M%02d %-40s  loi build" % (i, name)); ok = None; break
            if run([os.path.join(tmp, t + EXE)] + args, tmp) != 0:
                ok = False; break
        if ok is False:
            caught += 1
            print("  M%02d %-40s  BI BAT" % (i, name))
        elif ok:
            print("  M%02d %-40s  ** LOT LUOI **" % (i, name))
    shutil.rmtree(tmp, ignore_errors=True)
    print("KET QUA: %d/%d loi bi phat hien" % (caught, len(MUTANTS)))
    return 0 if caught == len(MUTANTS) else 1


if __name__ == '__main__':
    sys.exit(main())
