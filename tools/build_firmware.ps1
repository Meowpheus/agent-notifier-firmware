# Build the notifier firmware with the locally installed ESP-IDF 5.4.1.
#
# Boards:
#   matrix  Waveshare ESP32-S3-Matrix (8x8 WS2812B, GPIO14, 4 slots) [default]
#   c3      ESP32-C3 SuperMini with one onboard WS2812B (GPIO8, 1 slot)
#
# The script asks ESP-IDF's activate.py for an activation script and dot-sources
# it, so no permanent change to the user's shell profile is needed. Paths default
# to IDF_PATH / IDF_PYTHON_ENV_PATH when set, otherwise to the usual per-user
# ESP-IDF 5.4.1 install; override them with -IdfPath / -PythonEnv.
#
# Usage:
#   .\tools\build_firmware.ps1                  # ESP32-S3 matrix
#   .\tools\build_firmware.ps1 -Board c3        # ESP32-C3 single LED
#   .\tools\build_firmware.ps1 -Clean           # fullclean first
#   .\tools\build_firmware.ps1 -Board c3 -Menuconfig

[CmdletBinding()]
param(
    [ValidateSet('matrix', 'c3')]
    [string]$Board = 'matrix',
    [switch]$Clean,
    [switch]$Menuconfig,
    [string]$IdfPath = '',
    [string]$PythonEnv = ''
)

$ErrorActionPreference = 'Stop'

if (-not $IdfPath) {
    $IdfPath = if ($env:IDF_PATH) { $env:IDF_PATH } else { Join-Path $env:USERPROFILE 'esp\v5.4.1\esp-idf' }
}
if (-not $PythonEnv) {
    $PythonEnv = if ($env:IDF_PYTHON_ENV_PATH) { $env:IDF_PYTHON_ENV_PATH } else { Join-Path $env:USERPROFILE '.espressif\python_env\idf5.4_py3.11_env' }
}

if (-not (Test-Path (Join-Path $IdfPath 'tools\idf.py'))) {
    throw "ESP-IDF not found at $IdfPath"
}
$python = Join-Path $PythonEnv 'Scripts\python.exe'
if (-not (Test-Path $python)) {
    throw "ESP-IDF python environment not found at $PythonEnv"
}

$env:IDF_PATH = $IdfPath
$env:IDF_PYTHON_ENV_PATH = $PythonEnv
$env:IDF_TOOLS_PATH = Join-Path $env:USERPROFILE '.espressif'

$activateScript = (& $python (Join-Path $IdfPath 'tools\activate.py') --export 2>&1 |
    Where-Object { $_ -is [string] -and $_ -match '\.ps1$' } | Select-Object -Last 1)
if (-not $activateScript -or -not (Test-Path $activateScript)) {
    throw "activate.py did not produce an activation script"
}
. $activateScript | Out-Null

$firmwareDir = Join-Path (Split-Path -Parent $PSCommandPath) '..\firmware'
$firmwareDir = (Resolve-Path -LiteralPath $firmwareDir).Path
$isC3 = $Board.ToLowerInvariant() -eq 'c3'
$buildDirName = if ($isC3) { 'build-c3' } else { 'build' }
$buildDir = Join-Path $firmwareDir $buildDirName
if ($isC3) {
    $idfArgs = @('-B', $buildDirName,
                 '-D', 'IDF_TARGET=esp32c3',
                 '-D', 'SDKCONFIG=sdkconfig.c3',
                 '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults.c3')
} else {
    $idfArgs = @('-B', $buildDirName)
}
Push-Location $firmwareDir
try {
    if ($Clean) {
        & idf.py @idfArgs fullclean
        if ($LASTEXITCODE -ne 0) { throw "idf.py fullclean failed" }
    }
    if ($Menuconfig) {
        & idf.py @idfArgs menuconfig
        exit $LASTEXITCODE
    }
    & idf.py @idfArgs build
    $code = $LASTEXITCODE
    if ($code -eq 0) {
        Write-Host ''
        Write-Host "Firmware built: $buildDir\agent_notifier.bin" -ForegroundColor Green
        Get-ChildItem (Join-Path $buildDir 'bootloader\bootloader.bin'),
                      (Join-Path $buildDir 'partition_table\partition-table.bin'),
                      (Join-Path $buildDir 'agent_notifier.bin') -ErrorAction SilentlyContinue |
            Select-Object Name, Length | Format-Table -AutoSize
    }
    exit $code
} finally {
    Pop-Location
}
