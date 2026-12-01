# Chạy toàn bộ kiểm thử lõi máy bán nước trên PC (cần gcc và python trong PATH)
$ErrorActionPreference = "Stop"
$env:PATH = "C:\msys64\ucrt64\bin;" + $env:PATH
Set-Location $PSScriptRoot

Write-Host "[1/3] Unit test (29 kich ban)" -ForegroundColor Cyan
gcc -std=c11 -Wall -Wextra -I..\core test_core.c ..\core\vm_core.c -o test_core.exe
.\test_core.exe | Select-String -Pattern "FAIL|KET QUA|Do phu"

Write-Host "`n[2/3] Ngau nhien + mat dien" -ForegroundColor Cyan
gcc -std=c11 -O2 -Wall -Wextra -I..\core test_fuzz.c ..\core\vm_core.c -o test_fuzz.exe
.\test_fuzz.exe

Write-Host "`n[3/3] Mutation test (20 loi cai co y)" -ForegroundColor Cyan
python mutation_test.py
