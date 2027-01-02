# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 pitscope-c5 contributors
#
# Los puertos de la WTDKP4C5-S1 y como se graba, para sdio_test.ps1, bridge_test.ps1 y c5_usb.ps1.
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

# Solo el puente del P4, por su USB: no hace falta el adaptador
function Write-BridgeP4($P4) {
    if (-not $P4) { $P4 = Find-Port 'P4' $UsbId.P4 }
    Write-Host "Grabar: P4 en $P4"
    Write-Firmware 'esp32p4' $P4 "$repo\p4\build-bridge-rev3" 'p4-fabrica.bin' @()
    if (-not $DryRun) { Start-Sleep 6 }                        # el puerto USB vuelve a aparecer y el P4 abre el SDIO
}

# El puente compilado, en los dos chips: el C5 por el adaptador serie y el P4 por su USB. Usa $repo de quien lo carga.
function Write-Bridge($C5, $P4) {
    if (-not $C5) { $C5 = Find-Port 'C5' $UsbId.C5 }
    if (-not $P4) { $P4 = Find-Port 'P4' $UsbId.P4 }
    Write-Host "Grabar: C5 en $C5, P4 en $P4"
    # El P4 se queda parado mientras se graba el C5: su puente no toca el SDIO entre medias
    Write-Firmware 'esp32p4' $P4 "$repo\p4\build-bridge-rev3" 'p4-fabrica.bin' @('--after', 'no-reset')
    Write-Firmware 'esp32c5' $C5 "$repo\build-esp32c5-wtdkp4c5-s1" 'c5-fabrica.bin' @('-b', '460800')
    if (Invoke-Python $repo @('-m', 'esptool', '--chip', 'esp32p4', '-p', $P4, 'flash-id')) { throw 'El P4 no arranca: pulsa su boton EN.' }
    if (-not $DryRun) { Start-Sleep 6 }                        # el puerto USB vuelve a aparecer y el P4 abre el SDIO
}
