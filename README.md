# PULSE-FORGE

[![Build examples](https://github.com/a5021/pulse-forge/actions/workflows/build.yml/badge.svg)](https://github.com/a5021/pulse-forge/actions/workflows/build.yml)

Play arbitrary digital waveforms with an STM32 timer: **Output Compare Toggle + DMA** as a small
hardware edge-list player.

A timer counter runs over a timeline. On every compare match (`CNT == CCRx`) the output toggles,
and DMA loads the time of the next edge. One table entry is one edge, so a whole protocol can run
without CPU intervention and with very little RAM.

Each folder is a standalone project with its own build files and CMSIS headers.

| Project | Protocol | Timer clock | Pin | What it demonstrates |
|---------|----------|-------------|-----|----------------------|
| [`01-1wire-ds18b20`](01-1wire-ds18b20/) | 1-Wire DS18B20 | HSI 8 MHz, 12 us tick | PA0 open-drain | Reset, Convert T, 775 ms wait, Read Scratchpad and CRC in one 786 ms timer period; IC2 + DMA captures the reply; CPU sleeps in `__WFE()` |

Planned next examples: software UART TX and Manchester TX.

## Hardware

All examples target the same minimal setup:

- STM32F103C8T6 board (Blue Pill or equivalent), running from the internal 8 MHz HSI oscillator
  (no PLL);
- 3.3 V logic only; PA0 is not 5 V tolerant;
- for 1-Wire: DS18B20 powered from 3.3 V, DQ on PA0 with a 4.7 kOhm pull-up to 3.3 V;
- ST-LINK for flashing;
- optional USB-UART on PA9 (115200 8N1) for status output.

## Build

Toolchain: `arm-none-eabi-gcc`.

```sh
cd 01-1wire-ds18b20
make
```

Every project produces `_build/<TARGET>.elf`, `.hex` and `.bin` in its own folder. Flash with
ST-LINK or your preferred tool. Keil project files are included with the 1-Wire example as well.

## Timing is per example

Each example uses the timer clock and tick it needs. With HSI 8 MHz and `PSC = 0` the resolution
is 0.125 us; the examples select the smallest prescaler that gives the required tick, so the
waveform still fits in the 16-bit timer period. If you move an example to another SYSCLK, recalculate
`PSC`, `ARR` and all timing constants.

## License

MIT. See [LICENSE](LICENSE).
