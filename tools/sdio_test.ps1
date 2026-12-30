# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
#
# Prueba completa del SDIO C5 -> P4 con una sola orden (ver docs/sdio-speed-test.md):
#   powershell -ExecutionPolicy Bypass -File tools\sdio_test.ps1 [-Flash] [-Freq 5843] [-Solo larga] [-DryRun]
# Busca los dos puertos, graba los dos chips si se pide -Flash y hace las medidas seguidas. Todo queda en medidas\<fecha>.
param(
    [int]$Freq = 5843,          # MHz del VTX (5843 = R6)
    [switch]$Flash,             # graba antes los firmwares de prueba compilados
    [ValidateSet('alternada', 'larga')][string]$Solo,   # solo una de las dos medidas
    [switch]$DryRun,            # solo ensena lo que haria
    [string]$C5, [string]$P4,   # puertos, si no se encuentran solos
    [string]$Python = 'G:\DRONE\esp-idf\.espressif\python_env\idf6.2_py3.12_env\Scripts\python.exe',
    [string]$Backup = 'G:\DRONE\copia-wtdkp4c5'
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot

function Find-Port($name, $usbId) {
    $found = @(Get-CimInstance Win32_PnPEntity | Where-Object { $_.DeviceID -match $usbId -and $_.Name -match '\((COM\d+)\)' } |
        ForEach-Object { [regex]::Match($_.Name, 'COM\d+').Value })
    if ($found.Count -ne 1) { throw "$name`: se esperaba un puerto y hay $($found.Count) ($($found -join ', ')). Conectalo, o indicalo con -$name COMx." }
    $found[0]
}

function Invoke-Python($dir, $arguments) {
    Write-Host "> python $($arguments -join ' ')" -ForegroundColor DarkGray
    if ($DryRun) { return 0 }
    Push-Location $dir
    try { & $Python -u @arguments | Out-Host; return $LASTEXITCODE } finally { Pop-Location }
}

function Write-Firmware($chip, $port, $dir, $factory, $extra) {
    if (-not (Test-Path (Join-Path $Backup $factory))) { throw "No esta la copia de fabrica $factory en $Backup; no grabo." }
    $code = Invoke-Python $dir (@('-m', 'esptool', '--chip', $chip, '-p', $port) + $extra + @('write-flash', '@flash_args'))
    if ($code) { throw "No se ha podido grabar el $chip." }
}

if (-not $C5) { $C5 = Find-Port 'C5' 'VID_1A86&PID_55D3' }     # adaptador CH343
if (-not $P4) { $P4 = Find-Port 'P4' 'VID_303A&PID_1001' }     # USB Serial/JTAG
Write-Host "C5 en $C5, P4 en $P4, VTX en $Freq MHz"

if ($Flash) {
    Write-Firmware 'esp32c5' $C5 "$repo\build-esp32c5-wtdkp4c5-s1-sdiotest" 'c5-fabrica.bin' @('-b', '460800')
    Write-Firmware 'esp32p4' $P4 "$repo\p4\build-rev3" 'p4-fabrica.bin' @()
    if (-not $DryRun) { Start-Sleep 5 }                        # el puerto USB del P4 vuelve a aparecer
}

$out = Join-Path $repo ('medidas\' + (Get-Date -Format 'yyyy-MM-dd_HHmmss'))
if (-not $DryRun) { New-Item -ItemType Directory -Force $out | Out-Null }
$runs = @(
    @{ name = 'alternada'; about = 'sin envio y con envio, alternados';  arguments = @('--modes', 'nsnsns', '--buffers', '4', '8') },
    @{ name = 'larga';     about = 'con envio, 30 segundos seguidos'; arguments = @('--modes', 's', '--buffers', '4', '--seconds', '30') }
)
foreach ($run in $runs) {
    if ($Solo -and $run.name -ne $Solo) { continue }
    Write-Host "`n== $($run.name): $($run.about)" -ForegroundColor Cyan
    # salida 1: alguna medida no pasa; se sigue con la siguiente
    [void](Invoke-Python $repo (@('tools\sdio_speed.py', '--c5', $C5, '--p4', $P4, '--clocks', '40000', '--blocks', '2048', '--freq', "$Freq",
        '--out', "$out\$($run.name).md", '--raw', "$out\$($run.name).log") + $run.arguments))
    if (-not $DryRun -and -not (Test-Path "$out\$($run.name).md")) { throw "La medida $($run.name) no ha llegado al final: mira el error de arriba." }
}
Write-Host "`nTerminado. Resultados en $out" -ForegroundColor Green
