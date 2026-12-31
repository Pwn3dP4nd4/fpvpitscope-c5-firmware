# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
#
# Prueba del puente USB de la WTDKP4C5-S1 con una sola orden (ver docs/p4-bridge.md):
#   powershell -ExecutionPolicy Bypass -File tools\bridge_test.ps1 [-Flash] [-Freq 5843] [-Diagnose | -Compressed | -Jpeg | -Raw | -H264] [-DryRun]
# Busca los puertos, graba los dos chips si se pide -Flash y mide el USB y el video. Todo queda en medidas\<fecha>.
param(
    [int]$Freq = 5843,          # MHz del VTX (5843 = R6)
    [int]$Seconds = 10,         # de cada una de las dos medidas
    [switch]$Flash,             # graba antes los firmwares compilados
    [switch]$Diagnose,          # solo el USB, mandado y leido de dos maneras: que lo frena
    [switch]$Compressed,        # video normal y comprimido, con una imagen de cada uno
    [switch]$Jpeg,              # 256 px comprimidos por el P4, con su video
    [switch]$Raw,               # 544 px en color decodificados por el P4, y los 256 px de -Jpeg para comparar
    [switch]$H264,              # lo de -Raw en H.264, con cada vez menos datos, y en JPEG para comparar
    [switch]$DryRun,            # solo ensena lo que haria
    [string]$C5, [string]$P4,   # puertos para grabar, si no se encuentran solos
    [string]$Port,              # puerto USB por el que medir, si no se encuentra solo
    [string]$Python = 'G:\DRONE\esp-idf\.espressif\python_env\idf6.2_py3.12_env\Scripts\python.exe',
    [string]$Backup = 'G:\DRONE\copia-wtdkp4c5'
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot
. "$PSScriptRoot\board_ports.ps1"

if ($Flash) {
    if (-not $C5) { $C5 = Find-Port 'C5' $UsbId.C5 }
    if (-not $P4) { $P4 = Find-Port 'P4' $UsbId.P4 }
    Write-Host "Grabar: C5 en $C5, P4 en $P4"
    # El P4 se queda parado mientras se graba el C5: su puente no toca el SDIO entre medias
    Write-Firmware 'esp32p4' $P4 "$repo\p4\build-bridge-rev3" 'p4-fabrica.bin' @('--after', 'no-reset')
    Write-Firmware 'esp32c5' $C5 "$repo\build-esp32c5-wtdkp4c5-s1" 'c5-fabrica.bin' @('-b', '460800')
    if (Invoke-Python $repo @('-m', 'esptool', '--chip', 'esp32p4', '-p', $P4, 'flash-id')) { throw 'El P4 no arranca: pulsa su boton EN.' }
    if (-not $DryRun) { Start-Sleep 6 }                        # el puerto USB vuelve a aparecer y el P4 abre el SDIO
}

# El USB 2.0 rapido si la placa lo tiene en un conector; si no, el USB Serial/JTAG
if (-not $Port) { $Port = @(Get-Ports $UsbId.P4Fast) + @(Get-Ports $UsbId.P4) | Select-Object -First 1 }
if (-not $Port) { throw 'No encuentro el puerto USB del P4. Conecta el USB-C J1, o indicalo con -Port COMx.' }
Write-Host "Medir por $Port, VTX en $Freq MHz"

$out = Join-Path $repo ('medidas\' + (Get-Date -Format 'yyyy-MM-dd_HHmmss') + '-puente')
if (-not $DryRun) { New-Item -ItemType Directory -Force $out | Out-Null }
$run = @('tools\bridge_test.py', '--port', $Port, '--freq', "$Freq", '--seconds', "$Seconds", '--out', "$out\puente.txt")
if ($Diagnose) { $run += '--diagnose' }
if ($Compressed) { $run += '--compressed' }
if ($Jpeg) { $run += '--jpeg' }
if ($Raw) { $run += '--raw' }
if ($H264) { $run += '--h264' }
$code = Invoke-Python $repo $run
if (-not $DryRun -and -not (Test-Path "$out\puente.txt")) { throw 'La medida no ha llegado al final: mira el error de arriba.' }
if ($code) { Write-Host "`nAlgo no pasa: mira la linea RESULT. Resultados en $out" -ForegroundColor Yellow }
else { Write-Host "`nTerminado. Resultados en $out" -ForegroundColor Green }
