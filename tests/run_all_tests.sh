#!/bin/sh
# Chạy toàn bộ kiểm thử lõi trên Linux/macOS
set -e
cd "$(dirname "$0")"
gcc -std=c11 -Wall -Wextra -I../core test_core.c ../core/vm_core.c -o test_core && ./test_core | grep -E "FAIL|KET QUA|Do phu"
gcc -std=c11 -O2 -Wall -Wextra -I../core test_fuzz.c ../core/vm_core.c -o test_fuzz && ./test_fuzz
python3 mutation_test.py
