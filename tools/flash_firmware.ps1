# Flash the notifier firmware to an ESP32-S3-Matrix or ESP32-C3 SuperMini.
#
# The firmware must be built first: .\tools\build_firmware.ps1
# This script calls the ESP-IDF environment's esptool directly. The BLE bridge
# never opens the serial port, so flashing works while the DSH plugin is
# running; the board resets and the bridge reconnects a few seconds later.
#
# Stop anything else that owns the port first: a serial monitor, the Arduino
# IDE's serial viewer, or another terminal.
#
# Usage:
#   .\tools\flash_firmware.ps1 -Board c3 -Port COM10 -Monitor 8
#   .\tools\flash_firmware.ps1 -Board c3 -Port COM10 -Erase
#   .\tools\flash_firmware.ps1               # S3 matrix, COM7 by default

[CmdletBinding()]
param(
    [ValidateSet('matrix', 'c3')]
    [string]$Board = 'matrix',
    [string]$Port = '',
    [int]$Baud = 460800,
    [switch]$Erase,
    [int]$Monitor = 0,
    [string]$PythonEnv = ''
)

$ErrorActionPreference = 'Stop'

if (-not $PythonEnv) {
    $PythonEnv = if ($env:IDF_PYTHON_ENV_PATH) { $env:IDF_PYTHON_ENV_PATH } else { Join-Path $env:USERPROFILE '.espressif\python_env\idf5.4_py3.11_env' }
}

$root = Split-Path -Parent $PSCommandPath
$isC3 = $Board.ToLowerInvariant() -eq 'c3'
$chip = if ($isC3) { 'esp32c3' } else { 'esp32s3' }
$buildDirName = if ($isC3) { 'build-c3' } else { 'build' }
$buildDir = Join-Path (Split-Path -Parent $root) "firmware\$buildDirName"
if (-not $Port) {
    $Port = if ($isC3) { 'COM10' } else { 'COM7' }
}
$python = Join-Path $PythonEnv 'Scripts\python.exe'
if (-not (Test-Path $python)) {
    throw "ESP-IDF python environment not found at $PythonEnv"
}
$flashArgsPath = Join-Path $buildDir 'flash_args'
if (-not (Test-Path $flashArgsPath)) {
    $buildHint = if ($isC3) { '.\tools\build_firmware.ps1 -Board c3' } else { '.\tools\build_firmware.ps1' }
    throw "Firmware is not built yet: $flashArgsPath is missing. Run $buildHint first."
}

if (-not (Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match "\($Port\)" })) {
    Write-Warning "$Port is not currently enumerated by Windows; trying anyway."
}

if ($Erase) {
    Write-Host "Erasing $Port..." -ForegroundColor Cyan
    Push-Location $buildDir
    try {
        & $python -m esptool --chip $chip --port $Port erase_flash
    } finally {
        Pop-Location
    }
    if ($LASTEXITCODE -ne 0) { throw 'erase_flash failed' }
}

$esptoolArgs = @('-m', 'esptool', '--chip', $chip, '--port', $Port, '--baud', "$Baud",
                 '--before', 'default_reset', '--after', 'hard_reset', 'write_flash')
# flash_args has one option per line, but an option line can hold several
# whitespace-separated tokens; split each line so esptool sees real arguments.
$flashText = Get-Content -LiteralPath $flashArgsPath -Raw
$esptoolArgs += @($flashText -split '\s+' | Where-Object { $_ -ne '' })

Write-Host "Flashing $Port..." -ForegroundColor Cyan
Push-Location $buildDir
try {
    & $python @esptoolArgs
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}
if ($code -ne 0) {
    throw "esptool write_flash failed with exit code $code"
}
Write-Host 'Flashed. The board reboots with all slots off; notifierd will repaint them.' -ForegroundColor Green

if ($Monitor -gt 0) {
    Write-Host "Reading serial output for $Monitor s (Ctrl+C to stop early)..." -ForegroundColor Cyan
    $deadline = (Get-Date).AddSeconds($Monitor)
    $serial = [System.IO.Ports.SerialPort]::new($Port, 115200)
    $serial.DtrEnable = $false
    $serial.RtsEnable = $false
    $serial.ReadTimeout = 1000
    $serial.Open()
    try {
        while ((Get-Date) -lt $deadline) {
            try {
                Write-Output $serial.ReadLine()
            } catch [TimeoutException] {
                # No line arrived in the last second; keep waiting.
            }
        }
    } finally {
        $serial.Close()
    }
}
