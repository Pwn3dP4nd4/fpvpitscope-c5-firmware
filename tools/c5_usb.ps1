# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
#
# Actualiza el firmware del C5 de la WTDKP4C5-S1 por el USB-C J1, sin el adaptador serie (ver docs/p4-bridge.md):
#   powershell -ExecutionPolicy Bypass -File tools\c5_usb.ps1 [-Flash | -FlashP4] [-Write | -Test] [-DryRun]
# Sin -Write ni -Test solo dice que firmware tiene el C5.
param(
    [switch]$Flash,             # graba antes los dos chips, el C5 por el adaptador: hace falta una vez, para que sepa actualizarse
    [switch]$FlashP4,           # graba antes solo el puente del P4, por el USB-C: no hace falta el adaptador
    [switch]$Write,             # actualiza el C5 con el firmware compilado
    [switch]$Test,              # pone otro firmware sin confirmarlo (debe volver el de antes), lo pone otra vez y acaba con el compilado
    [switch]$DryRun,            # solo ensena lo que haria
    [string]$C5, [string]$P4,   # puertos para grabar, si no se encuentran solos
    [string]$Port,              # puerto USB del P4, si no se encuentra solo
    [string]$Python = 'G:\DRONE\esp-idf\.espressif\python_env\idf6.2_py3.12_env\Scripts\python.exe',
    [string]$Backup = 'G:\DRONE\copia-wtdkp4c5'
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot
. "$PSScriptRoot\board_ports.ps1"
$built = 'build-esp32c5-wtdkp4c5-s1\esp_sdr.bin'
$other = 'build-esp32c5-wtdkp4c5-s1\esp_sdr-prueba.bin'     # el mismo, compilado con -DPROJECT_VER=prueba-ota

if ($Flash) { Write-Bridge $C5 $P4 } elseif ($FlashP4) { Write-BridgeP4 $P4 }
if (-not $Port) { $Port = @(Get-Ports $UsbId.P4Fast) + @(Get-Ports $UsbId.P4) | Select-Object -First 1 }
if (-not $Port) { throw 'No encuentro el puerto USB del P4. Conecta el USB-C J1, o indicalo con -Port COMx.' }

$steps = @(, @($built))
if ($Write) { $steps = @(, @('--write', $built)) }
if ($Test) { $steps = @('--go-back', $other), @('--write', $other), @('--write', $built) }
foreach ($step in $steps) {
    if (Invoke-Python $repo (@('tools\c5_usb.py', '--port', $Port) + $step)) {
        Write-Host "`nAlgo no pasa: mira la linea RESULT." -ForegroundColor Yellow
        exit 1
    }
}
Write-Host "`nTerminado." -ForegroundColor Green
