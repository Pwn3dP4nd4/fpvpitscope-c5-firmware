# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
#
# Los puertos de la WTDKP4C5-S1 y como se graba, para sdio_test.ps1 y bridge_test.ps1.
# Usa $Python, $Backup y $DryRun de quien lo carga.
$UsbId = @{
    C5     = 'VID_1A86&PID_55D3'     # adaptador CH343
    P4     = 'VID_303A&PID_1001'     # USB Serial/JTAG
    P4Fast = 'VID_303A&PID_4001'     # TinyUSB CDC del puente, en el USB 2.0 rapido
}

function Get-Ports($usbId) {
    Get-CimInstance Win32_PnPEntity | Where-Object { $_.DeviceID -match $usbId -and $_.Name -match '\((COM\d+)\)' } |
        ForEach-Object { [regex]::Match($_.Name, 'COM\d+').Value }
}

function Find-Port($name, $usbId) {
    $found = @(Get-Ports $usbId)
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
