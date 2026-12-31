# Prueba de velocidad SDIO C5 → P4 (WTDKP4C5-S1)

Mide cuánto pasa del ESP32-C5 al ESP32-P4 por el SDIO de 4 bits del módulo, y si el C5 lo aguanta mientras recibe vídeo.

**Probado en una 1V3 con el módulo N16R32X el 2026-12-30**, sin pérdidas en el SDIO: 8,87 MB/s a 20 MHz y 11,93 MB/s a 40 MHz con
bloques de prueba. En 30 s de vídeo de 256 px (modo `s`, a 40 MHz, con bloques de 2048 bytes y 4 buffers) llegaron las 473 452 líneas
enviadas, a 4,21 MB/s; el C5 tiró 100 (0,02 %) antes de enviarlas, por CPU.

| Modo | Qué manda el C5 | Qué se exige |
|---|---|---|
| a | bloques de prueba, sin nada más | ≥ 6 MB/s, sin pérdidas |
| b | lo mismo, con el PARLIO a 40 MS/s | ≥ 6 MB/s, sin pérdidas, duty 1,0000 y 0 overruns |
| c | líneas de vídeo de 256 px sin comprimir (`VFM`, `VFMSRC 2`) | todas las líneas, sin pérdidas, duty 1,0000 y 0 overruns |

En el modo c no se piden 6 MB/s porque el vídeo no los da: 15 625 líneas/s × 264 bytes son 4,1 MB/s.

El modo b lee el anillo con el motor de `VFM` en lugar del bucle de `PRUN`. Recorre todas las muestras igual que él, pero
así `PSTAT?` da también el duty, los overruns y los ciclos por byte.

## 1. Conexiones

Alimentar la placa por el USB-C J1. Adaptador USB-UART **de 3,3 V**, sin conectar sus 5 V ni sus 3,3 V.

| Adaptador | C5 (J7) | P4 (J8) |
|---|---|---|
| GND | 1 | 1 |
| TX | 4 (RXD) | 4 (RXD) |
| RX | 5 (TXD) | 5 (TXD) |

J7 y J8 pueden venir sin soldar. Las mismas señales están en J2 (C5: RXD 11, TXD 9, GND 6) y J3 (P4: RXD 9, TXD 11, GND 6).

Para la prueba hacen falta los dos puertos a la vez. Si solo hay un adaptador, va al C5: en la placa 1V3 el USB-C J1
llega al USB Serial/JTAG del P4, que admite los mismos comandos (según el esquema; sin comprobar).

No conectar nada a los GPIO 1-6, 23 y 24 del C5 (J2: 2, 4, 13, 15, 17, 19, 18 y 16): el PARLIO los mueve a 40 MHz.

## 2. Preparar la consola

Todos los comandos son de PowerShell, en la misma ventana. Cambiar los dos puertos por los de verdad:

```powershell
$c5 = 'COM5'; $p4 = 'COM6'
```

```powershell
$py = 'G:\DRONE\esp-idf\.espressif\python_env\idf6.2_py3.12_env\Scripts\python.exe'; $fw = 'G:\DRONE\pitscope-c5-firmware'; $copia = 'G:\DRONE\copia-wtdkp4c5'; New-Item -ItemType Directory -Force $copia | Out-Null
```

### Modo de grabación

Ningún chip se reinicia solo por la UART, de ahí `--no-reset`. Hay que repetir estos pasos **antes de cada comando de
esptool**.

- **P4:** mantener BOOT, pulsar y soltar EN, soltar BOOT.
- **C5:** el botón EN no lo reinicia. Unir P4_EN con GND (J3, pines 5 y 6) para parar el P4 y que no toque el reset del
  C5. Después mantener BOOT, tocar un instante C5_EN con GND (J2, pines 5 y 6) y soltar BOOT. Quitar el puente de P4_EN
  al terminar.

Para salir del modo de grabación, quitar y poner la alimentación.

## 3. Copia de fábrica (antes de grabar nada)

Con el **C5** en modo de grabación:

```powershell
& $py -m esptool --chip esp32c5 -p $c5 --before no-reset --after no-reset get-security-info
```

Si dice que Secure Boot o Flash Encryption están activos, parar: la copia no serviría para restaurar.

```powershell
& $py -m esptool --chip esp32c5 -p $c5 -b 460800 --before no-reset --after no-reset read-flash 0 ALL "$copia\c5-fabrica.bin"
```

Con el **P4** en modo de grabación (16 MB, unos 6 minutos). La línea `Chip type` dice también su revisión:

```powershell
& $py -m esptool --chip esp32p4 -p $p4 --before no-reset --after no-reset get-security-info
```

```powershell
& $py -m esptool --chip esp32p4 -p $p4 -b 460800 --before no-reset --after no-reset read-flash 0 ALL "$copia\p4-fabrica.bin"
```

Comprobar cada copia contra la flash antes de seguir (cada chip, otra vez en modo de grabación):

```powershell
& $py -m esptool --chip esp32c5 -p $c5 -b 460800 --before no-reset --after no-reset verify-flash 0 "$copia\c5-fabrica.bin"
```

```powershell
& $py -m esptool --chip esp32p4 -p $p4 -b 460800 --before no-reset --after no-reset verify-flash 0 "$copia\p4-fabrica.bin"
```

## 4. Compilar

Ya están compilados; esto es para repetirlo. En una consola nueva:

```powershell
$env:IDF_TOOLS_PATH = 'G:\DRONE\esp-idf\.espressif'; . G:\DRONE\esp-idf\export.ps1
```

C5 (la carpeta de salida no puede existir):

```powershell
cd G:\DRONE\pitscope-c5-firmware; python tools/build_firmware.py --profile esp32c5-wtdkp4c5-s1-sdiotest --version dev --output artifacts
```

P4, uno de los dos según el módulo:

| Módulo | Chip | Variante |
|---|---|---|
| WT01P4C5-S1-N16R32 | anterior a v3.0 | `rev1` |
| WT01P4C5-S1-N16R32X | v3.0 o posterior | `rev3` |

```powershell
cd G:\DRONE\pitscope-c5-firmware\p4; idf.py -B build-rev1 '-DSDKCONFIG=build-rev1/sdkconfig' '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.rev1' build
```

```powershell
cd G:\DRONE\pitscope-c5-firmware\p4; idf.py -B build-rev3 '-DSDKCONFIG=build-rev3/sdkconfig' '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.rev3' build
```

## 5. Grabar

**C5**, en modo de grabación:

```powershell
cd "$fw\build-esp32c5-wtdkp4c5-s1-sdiotest"; & $py -m esptool --chip esp32c5 -p $c5 -b 460800 --before no-reset --after no-reset write-flash "@flash_args"
```

**P4**, en modo de grabación. Si la variante no es la del chip, esptool se niega; no usar `--force`:

```powershell
cd "$fw\p4\build-rev3"; & $py -m esptool --chip esp32p4 -p $p4 -b 460800 --before no-reset --after no-reset write-flash "@flash_args"
```

(Es la del módulo N16R32X; para un N16R32, `build-rev1`.) Al final, quitar el puente de P4_EN y volver a alimentar la placa.

## 6. Medir

Todo seguido, sin escribir comandos: busca los dos puertos, alterna medidas con y sin envío, hace una larga y lo guarda en
`medidas\<fecha>`. Con `-Flash` graba antes los dos chips (P4 `build-rev3`), y con `-DryRun` solo enseña lo que haría:

```powershell
powershell -ExecutionPolicy Bypass -File G:\DRONE\pitscope-c5-firmware\tools\sdio_test.ps1 -Freq 5843
```

A mano:

Primero algo corto, sin vídeo:

```powershell
cd $fw; & $py tools\sdio_speed.py --c5 $c5 --p4 $p4 --modes ab --clocks 20000 40000 --blocks 2048 --buffers 16
```

Si sale bien, el barrido entero (unos 10 minutos), con un VTX emitiendo vídeo en la frecuencia de `--freq`:

```powershell
cd $fw; & $py tools\sdio_speed.py --c5 $c5 --p4 $p4 --freq 5800 --out sdio.md
```

Barre 20, 40 y 50 MHz, bloques de 1024, 2048 y 3584 bytes, y 4, 8 y 16 buffers. Se cambia con `--clocks`, `--blocks`
(512 a 4092, múltiplo de 4), `--buffers` (1 a 32) y `--seconds`.

El modo `s` es el c con una suma de comprobación más barata que el CRC-32 en cada trama (la de `VFMZ`; la trama se llama
`VFS` en vez de `VFL`). Necesita el firmware del P4 que la conoce.

El modo `n` (`--modes n`) es el c sin transporte: el C5 demodula y tira las tramas. Dice cuántas líneas da el receptor
por sí solo, para saber si las que faltan en el c son culpa del SDIO. Las columnas `bs`, `lp` y `heap` dicen con qué
memoria trabajó el vídeo: `bs` 0 es que no cupo el BitScrambler y demoduló la CPU, y `lp` distinto de 0, que algún buffer
quedó en la LP SRAM, que es lenta. Todo lo que dicen los chips queda en `sdio-raw.log`.

### Si algo falla

| Síntoma | Qué probar |
|---|---|
| `P4: LINK down` | El P4 no encuentra el C5. En la UART del P4, `RESETPIN 54` y `CLK 20000`: el software del fabricante usa el GPIO 54 para el reset, y el datasheet del módulo el 13. |
| `C5: no answer to SYNC 1` | TX y RX cruzados, o el C5 sigue en modo de grabación. |
| `ERR sdio_config` o `ERR vfm_memory` | No hay memoria en el C5 para tantos buffers, o para ellos y el vídeo a la vez. Es de esperar en las combinaciones más grandes; el barrido sigue. `SDIO?` en la UART del C5 dice cuánta queda. |
| Errores de `crc` o `ioerr` solo a 40 o 50 MHz | Repetir con `--phase 0`, `1` y `3` (por defecto 2, el valor de la prueba P4 + C5 de ESP-IDF). |
| `no video` en el modo c | El C5 no engancha la señal: revisar `--freq` y la distancia al VTX. |
| `no BitScrambler (memory)` | No quedó memoria para él: menos `--buffers` o bloques más pequeños. |
| `C5 dropped ... lines` | La CPU del C5 no llega. Comparar con el modo `n`. |
| `bufwait` alto en `STAT?` del P4 | El límite es la comprobación en el P4, no el SDIO. |

50 MHz es la velocidad máxima de SDIO y no la garantiza nadie en este módulo.

## 7. Volver a la fábrica

**C5**, en modo de grabación:

```powershell
& $py -m esptool --chip esp32c5 -p $c5 -b 460800 --before no-reset --after no-reset write-flash --flash-size keep 0 "$copia\c5-fabrica.bin"
```

**P4**, en modo de grabación:

```powershell
& $py -m esptool --chip esp32p4 -p $p4 -b 460800 --before no-reset --after no-reset write-flash --flash-size keep 0 "$copia\p4-fabrica.bin"
```

Si se perdieran las copias, Wireless-Tag publica imágenes de fábrica en `firmware/` de
[wireless-tag-com/WTDKP4C5-S1](https://github.com/wireless-tag-com/WTDKP4C5-S1): se graban también en 0, pero no
tienen por qué ser la misma versión.
