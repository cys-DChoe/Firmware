# 현장 굽기 (윈도우 PowerShell): .\field_flash.ps1 [펌웨어 .elf]   — 키트 폴더 안에서 실행 (12/7)
# 하는 일은 field_flash.sh 와 같음: STLINK 확인 → SWAP_BANK 확인 · 되돌림(물어봄) → 굽고 확인 → 다시 켬
param([string]$Fw = "")
$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot
$Cli = $env:STM32_PRG_CLI
if (-not $Cli) { $Cli = "C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe" }
if (-not (Test-Path $Cli)) { Write-Host "STM32CubeProgrammer 가 없음 — 설치 뒤 다시 (순서표 0번)"; exit 1 }

if (-not $Fw) {
  $fws = @(Get-ChildItem firmware\*.elf)
  if ($fws.Count -ne 1) { Write-Host "firmware 폴더에 .elf 가 $($fws.Count) 개 — 구울 파일을 적어 주셈"; exit 1 }
  $Fw = $fws[0].FullName
}
if (-not (Test-Path $Fw)) { Write-Host "파일이 없음: $Fw"; exit 1 }
$name = Split-Path $Fw -Leaf
if (Test-Path SHA256SUMS) {
  $line = Get-Content SHA256SUMS | Where-Object { $_ -match " $([regex]::Escape($name))$" }
  if ($line) {
    $want = ($line -split ' ')[0]
    $have = (Get-FileHash $Fw -Algorithm SHA256).Hash.ToLower()
    if ($want -ne $have) { Write-Host "파일이 깨졌음 (해시 다름) — 다시 받을 것"; exit 1 }
  }
}
Write-Host "구울 파일: $name"

function Read-Ob { (& $Cli -c port=SWD mode=UR -ob displ 2>&1 | Out-String) -replace "$([char]27)\[[0-9;]*m", "" }
function Get-Swap($t) { if ($t -match "SWAP_BANK\s*:\s*(0x[0-9A-Fa-f]+)") { $Matches[1] } else { "" } }
$ob = Read-Ob
$s = Get-Swap $ob
if (-not $s) { Write-Host "보드를 못 읽음 — STLINK USB · 10핀 방향(빨간 줄 = 1번 네모 패드) · 보드 전원(배터리)을 확인"; exit 1 }
if ($s -ne "0x0") {
  Write-Host "은행이 바뀌어 있음 (SWAP_BANK = $s, 원격 갱신을 받은 보드). 이대로 구우면 플래시가 깨질 수 있음."
  $ans = Read-Host "되돌리고 구울까? (y 입력)"
  if ($ans -ne "y") { Write-Host "안 구움"; exit 1 }
  & $Cli -c port=SWD mode=UR -ob SWAP_BANK=0 | Out-Null
  Start-Sleep 3
  $s = Get-Swap (Read-Ob)
  if ($s -ne "0x0") { Write-Host "되돌리기 실패 (SWAP_BANK = $s) — 안 구움. 유섭님께 연락"; exit 1 }
  Write-Host "되돌림 완료"
}
& $Cli -c port=SWD mode=UR reset=HWrst -w $Fw -v -rst
if ($LASTEXITCODE -ne 0) { Write-Host "굽기 실패 — 순서표 '안 될 때' 참고"; exit 1 }
Write-Host "`n완료. 순서표 6번대로 LED 를 확인하셈 (빨강 4번 반복 = 다른 판 펌웨어)."
