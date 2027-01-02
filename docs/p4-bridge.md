# Puente USB del ESP32-P4 (WTDKP4C5-S1)

El C5 demodula y manda las líneas al P4 por SDIO; el P4 las saca por USB. Para el PC es como hablar con el C5: las mismas
órdenes y las mismas tramas (`VFL` con su CRC-32), y lo que no es del puente pasa sin tocarlo.

**Probado en una 1V3 el 2026-12-30, por el USB Serial/JTAG** y con un VTX en R6: llega todo sin un solo dato dañado. El
USB da 0,96 MB/s o solo 0,27 según el puerto del PC: en este, con dos controladores USB, los del chipset son los lentos. Con
0,27 el C5 tira parte del vídeo aunque se le pidan 700 kB/s. Por el puerto bueno, en 10 s: 2288 líneas/s de 256 px
(0,66 MB/s), 10578 tramas sin daños ni pérdidas; el C5 tiró 609 líneas por CPU y se reenganchó 13 veces, sin saber por qué.
El High Speed está sin probar. Las medidas del SDIO: [sdio-speed-test.md](sdio-speed-test.md).

## Instalar

Lo fácil: el [instalador web](https://pwn3dp4nd4.com/FPV-PitScope/c5-firmware/#wtdkp4c5-s1), con Chrome o Edge en un ordenador y la
placa por el USB-C J1. Si el C5 ya sabe actualizarse, basta ese cable. Si no (la primera vez), la página lo dice sin escribir
nada y pide un adaptador serie en la UART del C5 (J7). Solo para el módulo N16R32X (P4 v3.0 o posterior).

Probado en la placa el 2027-01-02 con solo el USB-C: grabó el P4, actualizó el C5 y el vídeo va en FPV-PitScope. El camino con
adaptador desde la web está sin probar.

## Por qué USB sale

| USB del P4 | Dónde está | Qué cabe |
|---|---|---|
| USB Serial/JTAG (Full Speed, ~1 MB/s como mucho) | USB-C J1 de la versión 1V3, tal como viene | Órdenes, espectro y vídeo con límite (`VFM 2 2 256 0 0 0 700`) |
| USB 2.0 OTG (High Speed) | USB-C J1 de la 1V1; en la 1V3 hay que recablear | Todas las líneas a 256 px sin comprimir: 4,2 MB/s |

El firmware atiende los dos a la vez y contesta por el que habló el último.

**Recablear la 1V3**: quitar R31 y R32 y llevar los pines 44 (D-) y 45 (D+) del módulo a J1. Sale del esquema, no está
probado. Después J1 deja de servir para grabar el P4: queda la UART de J8. No hace falta para probar el puente a Full Speed.

## Probar

Con el USB-C J1 conectado, el adaptador en la UART del C5 (J7) y el VTX encendido. Graba los dos chips y mide:

```powershell
powershell -ExecutionPolicy Bypass -File G:\DRONE\pitscope-c5-firmware\tools\bridge_test.ps1 -Flash -Freq 5843
```

Para repetir la medida sin grabar:

```powershell
powershell -ExecutionPolicy Bypass -File G:\DRONE\pitscope-c5-firmware\tools\bridge_test.ps1 -Freq 5843
```

Para ver qué frena el USB, sin vídeo ni VTX, `-Diagnose`: manda con el controlador de ESP-IDF o directo al FIFO, y lee en el
PC a trozos pequeños o grandes.

Para comparar el vídeo normal con el comprimido (`VFMZ`) por Full Speed, `-Compressed -Seconds 5`: 256 px normal y 256, 192 y
128 px comprimidos, con la sintonía de FPV-PitScope (2 MHz por debajo del VTX y ganancia fija). De cada uno da las líneas por
segundo y guarda una imagen PNG junto a los resultados. Medido el 2026-12-30 por el puerto bueno: normal 3185 líneas/s (22 %);
comprimido, 256 px 5683 (39 %) y 192 px 8846 (61 %), por falta de CPU en el C5; 128 px, 14510: todas. Ni daños ni reenganches.

## Vídeo comprimido por el P4 (`P4JPEG`)

El C5 manda las líneas de 256 px sin comprimir y el P4 las junta en campos y los comprime con su periférico JPEG, para que
quepan por el Full Speed. **Probado en la 1V3 el 2026-12-30** (NTSC, VTX en R6, 10 s): 59,7 campos/s con todas sus líneas,
0,81 MB/s, calidad 80, comprimir un campo tarda 1 ms como mucho; ningún daño, pérdida ni reenganche. La escena apenas se
movía. Órdenes: `VFMZ 0`, `P4JPEG 850` (kB/s; `0` vuelve a las líneas) y
`VFM 2 2 256 0 0 1 0`. En lugar de `VFL` sale, por cada campo:

`VFJ <seq> <t_us> <filas> <px> <filas que faltan> <crc32> <calidad> <campo> <estado> <tip_khz> <blank_khz> <bytes>` y los `<bytes>` del JPEG gris

Estado: 2 segundo campo, 4 NTSC. La calidad se ajusta sola a los kB/s pedidos. Las filas que no llegaron repiten la de encima.
Sin enganche vertical no sale nada. El ancho debe ser múltiplo de 8; si no, salen como `VFL`. El color (`VFC`) pasa sin tocar.
`tip` y `blank` son los niveles de `VFL`, para saber cuánto se aparta el VTX. `P4?` lleva `caps P4JPEG` si el puente lo tiene, y da `jpeg_failed`, `jpeg_quality` y `jpeg_max_us`, lo que más ha tardado un campo.

Para grabar los dos chips y probarlo (con ffmpeg instalado deja también un MP4 y un PNG):

```powershell
powershell -ExecutionPolicy Bypass -File G:\DRONE\pitscope-c5-firmware\tools\bridge_test.ps1 -Flash -Jpeg -Freq 5843
```

## Vídeo decodificado en el P4 (`P4RAW` y `VFMRAW`)

**Probado en la 1V3 el 2026-12-31** (NTSC, VTX en R6) con el puente 0.4.0: buena imagen, ningún paquete perdido, el C5 a 3,4
ciclos por muestra de 6, pero el P4 solo dibujaba 7 campos por segundo con un núcleo. El 0.5.0, más ligero y con los dos
núcleos, dio 28 y 30 campos por segundo, pero perdía un 8 % de los paquetes: el P4 tardaba demasiado en volver a leer al C5.
El 0.5.1 aún perdía un 3 %, sin ir más rápido: cada
núcleo esperaba unos 600 ciclos por cada 64 bytes de la PSRAM. El 0.6.0 trabaja en memoria interna y deja la copia a la PSRAM
al DMA: **probado el 2026-12-31**, ningún paquete perdido entre los chips; en `color-detalle`, 30 campos por segundo con
calidad 60, lo que cabe por J1; en `color-fluido`, 38 con calidad 20, lo que da de sí el decodificador. El C5 no hace líneas: manda la
fase de la señal cada 0,1 µs (un byte, 10,1 MB/s por SDIO) y el P4 decodifica PAL o NTSC **en color, a 544 px y con todas las
líneas**. Un campo sale en JPEG de 544 x 240 (NTSC) o 544 x 288 (PAL): un
punto por muestra, así que más ancho no daría más detalle. Graba los dos chips y hace la prueba entera:

```powershell
powershell -ExecutionPolicy Bypass -File G:\DRONE\pitscope-c5-firmware\tools\bridge_test.ps1 -Flash -Raw -Freq 5843
```

Deja en `medidas\<fecha>-puente` un PNG y un MP4 de cada modo:

- `color-detalle`: calidad JPEG de 60 o más. Lo que no cabe por el Full Speed se quita en imágenes por segundo.
- `color-fluido`: todos los campos que se puedan, con la calidad que quepa.
- `jpeg-256`: lo de `-Jpeg`, para comparar.

Antes comprime unas barras de color conocidas para averiguar en qué orden toma los colores el codificador del P4
(`barras-*.jpg`). Qué mirar en los números:

- `lost`, `full` y `overruns`: a cero. `lost`, paquetes perdidos entre los chips; `full`, los que el decodificador no pudo tomar;
  `overruns`, capturas que el C5 no pudo atender.
- `cpb` del C5: ciclos por muestra, de los 6 que hay. Por encima de unos 5,5 no hay margen.
- `decoder_busy`: % del tiempo que hay señal por buscar (incluye las pausas por otras tareas); `cpu_*`: % de un
  núcleo que usa cada tarea. `packet_cycles`, `luma_cycles` y `colour_cycles`: lo mínimo que tarda cada parte, sin interrupciones.
  Una línea dura unos 25400 ciclos de cada núcleo.

Desde el 0.8.0 el brillo y el color se dibujan con las instrucciones vectoriales del P4 (`p4/main/pie.h` y `video_draw.c`).
**Probado en la 1V3 el 2027-01-02** (NTSC, VTX en R6, USB a 0,97 MB/s):

| | 0.7.2 | 0.8.0 |
|---|---|---|
| Ciclos por línea, como poco: brillo / color | 7287 / unos 17500 | 2150 / 4940 |
| Campos/s en H.264 a 850, 400 y 220 kB/s | 30, 39 y 40 | 55, 59 y 59 |
| Campos/s en JPEG a 850 y 220 kB/s | 31 y 40 | 35 y 60 |
| Paquetes que el decodificador no pudo tomar | de 32 a 480 | de 24 a 29 |

El decodificador ya da todos los campos de la señal: a 850 kB/s el límite es el USB. Los 24-29 paquetes (unos 5 ms) salen iguales
en todos los modos; parece cosa del arranque, sin comprobar.

En el PC esas instrucciones son las mismas operaciones en C; para saber que el chip hace lo mismo, `P4VEC`
dibuja ocho filas conocidas y da su CRC-32, que `bridge_test.py` compara con el de las pruebas del PC antes de cada medida.
- `passed`: campos que no se dibujaron porque no cabían por el USB o no daba tiempo.

| Orden | Quién | Qué hace |
|---|---|---|
| `P4RAW <kB/s> <calidad mínima> [<yuv>]` | P4 | Activa el decodificador; `P4RAW 0 0` lo quita. `yuv`: sitio de Y, U y V en la imagen (`013`) |
| `P4BARS <yuv>` | P4 | Un campo con las barras |
| `P4VEC` | P4 | CRC-32 de ocho filas conocidas y ciclos de cada parte del dibujo. No durante un vídeo |
| `P4RAW?` | P4 | Contadores de la última vez |
| `VFMRAW` | C5 | Manda los paquetes (`main/common/phase_proto.h`) hasta que llegue cualquier línea. Solo por SDIO |

Los campos salen como `VFJ`, con 8 más en el estado: en color, con el negro en 0 y el blanco en 255. Usa la PSRAM del módulo.
La idea de los códigos de 8 bits a 10 MS/s es del modo «m2» de los experimentos de ESPsoup con el P4; el código es propio.

### En H.264 (`P4H264`)

**Probado en la 1V3 el 2026-12-31** (puente 0.7.0, NTSC, VTX en R6), por un USB que daba 0,91 MB/s, sin perder paquetes entre los
chips. El de 850 kB/s no se midió, porque no cabía:

| Modo | Campos/s | MB/s | Paquetes que el decodificador no pudo tomar | Imagen |
|---|---|---|---|---|
| `h264-400` | 38,2 | 0,41 | 589 de 48655 (1,2 %) | Buena |
| `h264-220` | 41,0 | 0,23 | 154 de 48799 (0,3 %) | Buena, algo más suave |
| `jpeg-220` | 39,7 | 0,25 | 22 de 48700 | A bloques, casi sin color |

En directo, sin embargo, la imagen se paraba 1 s de vez en cuando y pasaba de nítida a borrosa una y otra vez. Medido el mismo
día, a 850 kB/s: el control de calidad de esp_h264 llevaba el QP de 10 a 40 y vuelta cada 25 imágenes, los campos pasaron de
80 kB, y el que no cupo en los 96 kB del búfer paró el codificador 1 s, su plazo. Desde el 0.7.2 el QP lo decide
`p4/main/h264_rate.c` (el mismo para los dos campos, entre 20 y el máximo) y el búfer es de 256 kB. **Probado el 2026-12-31** con la cámara quieta: ninguna parada de más de 50 ms, y

| Modo | Campos/s | MB/s | QP |
|---|---|---|---|
| `h264-850` | 30,4 | 0,84 | 22 a 28 |
| `h264-400` | 39,2 | 0,41 | 27 a 30 |
| `h264-220` | 40,2 | 0,23 | 29 a 33 |
| `jpeg-850` | 30,8 | 0,80 | calidad 60 |

Un campo tarda como mucho 3 ms. Quedan libres 10,7 kB de memoria interna para DMA, de 95,8: poco margen. El P4 comprime los mismos campos con su periférico H.264 en vez del JPEG. Cada campo de
la imagen va en su propio flujo, y cada uno se predice del suyo: en uno solo, la media línea que los separa costaba entre un 20 y un
50 % más (simulado con x264 y campos grabados con la placa). En esa simulación, con unos 0,27 MB/s se ve como el JPEG con cerca del
doble de datos; con 0,8 MB/s apenas gana, porque la mayor parte es el ruido de la señal analógica. No da más imágenes
por segundo: ahí el límite es el decodificador.

```powershell
powershell -ExecutionPolicy Bypass -File G:\DRONE\pitscope-c5-firmware\tools\bridge_test.ps1 -Flash -H264 -Freq 5843
```

Graba `h264-850`, `h264-400` y `h264-220` (kB/s) y, para comparar, `jpeg-850` y `jpeg-220`; lo que no cabe en el puerto USB se
salta. Así también sirve en los puertos del PC que solo dan 0,27 MB/s.

| Orden | Quién | Qué hace |
|---|---|---|
| `P4H264 <kB/s> <QP máximo> <yuv>` | P4 | Como `P4RAW`, en H.264; `yuv` ha de ser `102`. `P4RAW 0 0` lo quita y devuelve sus 82 kB de memoria interna |
| `P4BARS <yuv> h264` | P4 | Las barras, en H.264 |

Los campos salen como `VFH`, igual que `VFJ` pero con el QP en lugar de la calidad y con 16 más en el estado si es una imagen
entera; hay una cada 15 en cada flujo. Tras perder un campo, el flujo no vale hasta la siguiente. El flujo no dice que el negro es 0
y el blanco 255: quien lo decodifique lo ha de saber. `h264_max_us` de `P4RAW?`: lo que más ha tardado un campo; `failed` y `h264_error`: campos que no
se pudieron comprimir, y por qué; `h264_big`: los de más de 96 kB, que no se mandan.

## Resultados

`-DryRun` solo enseña lo que haría. No graba si faltan las copias de fábrica. Los resultados quedan en `medidas\<fecha>-puente`.
La última línea es `RESULT OK` o lo que no pasa:

- **USB solo** (`P4USB`): ningún bloque perdido ni dañado; por High Speed, 6 MB/s o más. Por Full Speed, 0,7 MB/s o más: si
  da menos, probar otro puerto USB del PC.
- **Vídeo**: todas las tramas que mandó el C5 llegan al PC con el CRC-32 bien; por High Speed, el C5 tira menos del 0,1 %
  de las líneas.

## Grabar a mano

Los valores de `$fw`, `$py`, `$c5` y `$p4`, el modo de grabación, la **copia de fábrica** y cómo volver a ella están en
[sdio-speed-test.md](sdio-speed-test.md) (apartados 2, 3 y 7). Cambian las carpetas:

```powershell
cd "$fw\p4\build-bridge-rev3"; & $py -m esptool --chip esp32p4 -p $p4 -b 460800 --before no-reset --after no-reset write-flash "@flash_args"
```

```powershell
cd "$fw\build-esp32c5-wtdkp4c5-s1"; & $py -m esptool --chip esp32c5 -p $c5 -b 460800 --before no-reset --after no-reset write-flash "@flash_args"
```

## Actualizar el C5 por el USB-C, sin el adaptador

Probado en la placa el 2027-01-02. El firmware del C5 se actualiza a sí mismo: recibe el fichero por el enlace de siempre, lo guarda en la
otra ranura (`ota_0` / `ota_1`), comprueba su SHA-256 y lo arranca. Hasta entonces sigue el de antes, que no se toca. El PC lo
confirma cuando lo ve responder; si no, al siguiente reinicio vuelve el anterior.

Medido: 966752 bytes en 5,3 a 9,5 s, tres envíos sin errores. Un firmware sin confirmar cede el sitio al anterior al reiniciar, y uno
confirmado se queda. Sin probar: un firmware que no arranca (solo imitado en el PC).

Hace falta el puente 0.8.1: el controlador del USB Serial/JTAG del P4 tira sin avisar lo que no cabe en su búfer, y cada trozo del
firmware ocupa entre 1024 y 2048 bytes. Con 1024 (0.8.0) el envío acababa en `ERR ota_data 0x1`; con 4096 (`USB_PORT_RX`), no.
`c5_usb.ps1 -FlashP4` graba solo el P4, por el USB-C.

La primera vez hace falta el adaptador, para poner un firmware que sepa hacerlo y el arranque que vuelve atrás:

```powershell
powershell -ExecutionPolicy Bypass -File G:\DRONE\pitscope-c5-firmware\tools\c5_usb.ps1 -Flash
```

Después, con solo el USB-C J1:

```powershell
powershell -ExecutionPolicy Bypass -File G:\DRONE\pitscope-c5-firmware\tools\c5_usb.ps1 -Write
```

Sin `-Write` solo dice qué firmware tiene. Si el C5 se queda sin ningún firmware que responda, hace falta el adaptador.

El P4 no puede grabar un C5 vacío por el SDIO: la ROM del C5 solo lo admite con GPIO 26, 27 y 28 a cero («Joint Download Boot 1», guía
de diseño de Espressif), y el P4 solo llega al GPIO 28. Probado el 2027-01-02 con `esp-serial-flasher`: no abre.

| Orden al C5 | Hace |
|---|---|
| `OTA?` | Ranura en uso, si está confirmado (`kept`) o no (`new`), huella del firmware y sitio |
| `OTA <bytes>` | Recibe un firmware (`main/common/ota_receive.h`) y lo deja para el próximo arranque |
| `OTA KEEP` | Confirma el que está en marcha |

## Compilar

En una consola con ESP-IDF (apartado 4 de la otra guía). C5; la carpeta de salida no puede existir:

```powershell
cd G:\DRONE\pitscope-c5-firmware; python tools/build_firmware.py --profile esp32c5-wtdkp4c5-s1 --version dev --output artifacts
```

El P4 del módulo N16R32X, como en la release, con `--profile esp32p4-wtdkp4c5-s1`. Para probar cambios, a mano (para un N16R32,
cambiar `rev3` por `rev1`):

```powershell
cd G:\DRONE\pitscope-c5-firmware\p4; idf.py -B build-bridge-rev3 '-DSDKCONFIG=build-bridge-rev3/sdkconfig' '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.rev3;sdkconfig.defaults.bridge' build
```

Si la carpeta es de antes de un cambio en `sdkconfig.defaults*`, borrar su `sdkconfig`: si no, manda el viejo.

## Cómo funciona

- **C5** (`esp32c5-wtdkp4c5-s1`): el SDIO es un puerto más, junto a la UART0. Por él, `TRANSPORT?` contesta `TRANSPORT SDIO 0`
  y `CAPS` añade `VFM256` y `VFMRAW`. Las tramas de vídeo salen como `VFS`: igual que `VFL`, pero con la suma de palabras de `VFMZ` en
  lugar del CRC-32. Con el CRC-32 la CPU del C5 no llega y tira un 3 % de las líneas.
- **P4** (`p4/main/bridge.c`): comprueba la suma, calcula el CRC-32 y manda `VFL`. Una trama dañada sale con el CRC mal a
  propósito, para que el PC la descarte.
- **Si el PC deja de leer** medio segundo, el puente manda `STOP` al C5 y tira lo que quede hasta que el PC vuelva a hablar.
- **Si se pierde el C5**, el puente lo vuelve a buscar sin reiniciarlo: puede que alguien lo esté grabando.

| Orden del puente | Qué hace |
|---|---|
| `P4?` | Versión, puerto USB en uso, reloj del SDIO y contadores (`bad`: tramas dañadas; `dropped`: bytes sin leer) |
| `P4USB <segundos> [direct]` | Bloques de prueba lo más deprisa que admita el USB; cualquier byte lo para. `direct`: sin el controlador de ESP-IDF, para comparar |
| `P4RESET` | Reinicia el C5 y abre el SDIO de nuevo |

## Particiones

Los dos chips tienen dos ranuras de firmware y `otadata`. El C5 usa las dos para actualizarse por el USB-C; el P4 se graba con
esptool y arranca siempre la primera. La NVS está en `0x9000`.

| Chip | Tabla | Ranuras |
|---|---|---|
| C5 (4 MB) | `partitions-wtdkp4c5-s1.csv` | 2 de 1,875 MB (el firmware ocupa 0,95 MB) |
| P4 (16 MB) | `p4/partitions.csv` | 2 de 3 MB (el puente ocupa 0,3 MB) |
