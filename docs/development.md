# Development

*[Leer en español](development.es.md) · [Back to the README](../README.md)*

## Building

With the Arm GNU Toolchain 15.2.rel1 (the same one retro-go-sd uses):

    make GCC_PATH=/path/to/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/bin

Or with Docker: `make docker`. The result is `build/Cannonball.bin`.

`external/cannonball` is djyt/cannonball 27493eb with a minimal patch applied by
`tools/prepare_cannonball.py` (to regenerate it: `tools/prepare_cannonball.py /path/to/cannonball`).
The patch only changes *where* the large data lives; game logic, rendering and sound are untouched.

## How it is laid out

| What | Where | Size |
|---|---|---|
| Engine code + data | RAM_EMU | 130 KB of code, 400 KB of BSS |
| Sprites, tiles, CPU ROMs, PCM samples | External flash (`outrun.dat`) | 2.3 MB |
| Decoded road | RAM_EMU | 257 KB |
| Frame buffer (palette indices) | RAM_EMU | 140 KB |
| Tile and text RAM (`hwtiles`) | DTCM | 68 KB |

About 15 KB of RAM_EMU and 36 KB of DTCM are left free. This layout was the fastest in the
on-console benchmark (`cannonball_bench`): the road in RAM and the tiles in flash.

Port files (`src/gw/`):

- `main_cannonball.c`: firmware side (startup, conversion, input, timing, audio, menu).
- `gw_engine.cpp`: what Cannonball's `main.cpp` and SDL layer used to do.
- `romconv.cpp`: builds `outrun.dat` from the ROMs.
- `roms_gw.cpp`, `config_gw.cpp`, `utils_gw.cpp`: replace Cannonball's (no XML, no iostreams,
  ROMs read straight from flash).
- `cxx_runtime_gw.cpp`: the minimal part of libstdc++ the engine uses.
- `shim/`: replacement headers (SDL types, empty `iostream`).

## Status

- Tested in the gwemu emulator with the `external_cores` firmware (b791f15):
  - ROM conversion and copy to flash;
  - the converted data is bit-identical to what Cannonball produces;
  - front-end menu (settings saved across restarts, Spanish and German labels), back to the menu
    from the pause menu, EXIT;
  - attract mode, music selection, racing, crashing, pause menu, options, exit to menu,
    power-off, missing-ROM message and recovery from a stale flash copy.
- Also tested on the console. The earlier benchmark, on the console at 280 MHz, averaged about
  19 ms per frame against a 33 ms budget.
