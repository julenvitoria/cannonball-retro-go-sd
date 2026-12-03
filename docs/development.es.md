# Desarrollo

*[Read in English](development.md) · [Volver al README](../README.es.md)*

## Compilar

Con el Arm GNU Toolchain 15.2.rel1 (el mismo que usa retro-go-sd):

    make GCC_PATH=/ruta/a/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/bin

O con Docker: `make docker`. Sale `build/Cannonball.bin`.

`external/cannonball` es djyt/cannonball 27493eb con un parche mínimo que aplica
`tools/prepare_cannonball.py` (para regenerarlo: `tools/prepare_cannonball.py /ruta/a/cannonball`).
El parche solo cambia *dónde* viven los datos grandes; la lógica del juego, el render y el sonido
no se tocan.

## Cómo está hecho

| Qué | Dónde | Tamaño |
|---|---|---|
| Código + datos del motor | RAM_EMU | 130 KB de código, 400 KB de BSS |
| Sprites, tiles, ROMs de CPU, muestras PCM | Flash externa (`outrun.dat`) | 2,3 MB |
| Carretera decodificada | RAM_EMU | 257 KB |
| Buffer del frame (índices de paleta) | RAM_EMU | 140 KB |
| RAM de tiles y texto (`hwtiles`) | DTCM | 68 KB |

Queda unos 15 KB libres en RAM_EMU y 36 KB en DTCM. Esta disposición es la que salió mejor en el
benchmark en la consola (`cannonball_bench`): la carretera en RAM y los tiles en flash.

Ficheros del port (`src/gw/`):

- `main_cannonball.c`: lado del firmware (arranque, conversión, entrada, ritmo, audio, menú).
- `gw_engine.cpp`: lo que hacían `main.cpp` y la capa SDL de Cannonball.
- `romconv.cpp`: crea `outrun.dat` desde las ROMs.
- `roms_gw.cpp`, `config_gw.cpp`, `utils_gw.cpp`: sustituyen a los de Cannonball (sin XML, sin
  iostreams, ROMs leídas directamente de la flash).
- `cxx_runtime_gw.cpp`: la parte mínima de libstdc++ que usa el motor.
- `shim/`: cabeceras sustitutas (tipos de SDL, `iostream` vacío).

## Estado

- Probado en el emulador gwemu con el firmware `external_cores` (b791f15):
  - conversión de ROMs y copia a flash;
  - los datos convertidos son idénticos bit a bit a los que genera Cannonball;
  - menú propio (ajustes que se conservan al reiniciar, textos en español y alemán), volver al
    menú desde el menú de pausa, SALIR;
  - modo attract, selección de música, carrera, choque, menú de pausa, opciones, salir al menú,
    apagado, mensaje sin ROMs y recuperación de una copia en flash obsoleta.
- Probado también en la consola. El benchmark previo, en la consola a 280 MHz, dio unos 19 ms por
  frame de media sobre un presupuesto de 33 ms.
