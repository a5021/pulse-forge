# 04-morse

[![Build examples](https://github.com/a5021/pulse-forge/actions/workflows/build.yml/badge.svg)](https://github.com/a5021/pulse-forge/actions/workflows/build.yml)

Hardware Morse generator for STM32F103: TIM2 builds the keying envelope, TIM3
generates the 1 kHz tone, and DMA streams edge timestamps. The CPU only runs a
non-blocking superloop.

## What it does

`main()` repeatedly sends **SOS** (`... --- ...`) with a 60 ms dit, waits
2.000 s without blocking, and starts again.

- **TIM2** runs from HSI 8 MHz with `PSC = 3999` -> 2 kHz tick (0.5 ms),
  free-running `ARR = 0xFFFF`.
- TIM2 channel 3 is used internally in **Toggle** mode (`OC3M = 011`). Its
  `OC3REF` signal is routed to `TRGO` (`MMS = 110`) and to DMA
  (`CC3DE = 1`). The physical TIM2_CH3 pin is not used.
- **DMA1 Channel 1** writes edge timestamps into `TIM2->CCR3`: the first edge
  is loaded by software, the rest by DMA.
- **TIM3** (`PSC = 7`, `ARR = 999`, `CCR1 = 500`) runs in PWM mode 2 and makes
  a 1 kHz 50% square wave on **PA6** (TIM3_CH1).
- TIM3 is a **gated slave** (`SMS = 101`, `TS = 001`, trigger `ITR1` from TIM2
  TRGO): `OC3REF` high enables counting, low stops it. All Morse intervals are
  integer milliseconds, i.e. a whole number of 1 ms TIM3 periods, so TIM3
  stops at `CNT = 0` and PA6 stays low.
- **TIM4** is a 2 s one-pulse timer used by `main()` as a non-blocking pause;
  `main` polls `UIF` instead of calling a blocking delay.

## Timing

| Parameter | Value |
|---|---|
| System / timer clock | HSI 8 MHz, APB1 /1 |
| TIM2 tick | 0.5 ms (2 kHz) |
| TIM3 tone | 1 kHz, 50% duty |
| Dit | 60 ms |
| Dash | 180 ms |
| Gap inside letter | 60 ms |
| Gap between letters | 180 ms |
| Gap between words | 420 ms |
| SOS duration | 1.62 s |
| Pause after SOS | 2.000 s |

The tone pitch follows the HSI accuracy (roughly ±1..2%), but the relative
alignment between TIM2 envelope and TIM3 tone is exact because both timers use
the same 8 MHz clock.

## Hardware

- STM32F103C8T6 (Blue Pill or equivalent), HSI 8 MHz, no external crystal
  required.
- **PA6** -> passive piezo buzzer or small speaker, preferably through a
  transistor driver or a current-limiting resistor. PA6 is a 3.3 V
  push-pull output; do not drive a 5 V/8 Ohm speaker directly.
- `PA9` — optional debug USART1 TX, 115200 8N1 (prints a banner at startup).
- Observe PA6 with an oscilloscope or logic analyzer, or listen to the piezo.
- Frequencies are not audio-quality precise due to HSI tolerance; 1 kHz is
  nominal. Use HSE + PLL if exact pitch is required.

## Module API (`inc/morse_hw.h`)

```c
void morse_init(void);
uint16_t morse_encode(const char *str, uint16_t dit_ms,
                      uint16_t *out, uint16_t max_edges);
void morse_set_dit_ms(uint16_t dit_ms);
void morse_send_string(const char *str);
bool morse_is_busy(void);
void morse_stop(void);
```

- `morse_encode()` supports ASCII letters A-Z (case-insensitive), digits 0-9
  and spaces. Unknown characters are skipped. It fills an even-length array of
  TIM2 timestamps; returns 0 on invalid input, if the buffer is too small
  (`MORSE_MAX_EDGES = 512`, enough for a few dozen characters), or if the
  timeline does not fit the 16-bit TIM2 counter (the final tone must be shorter
  than 16.384 s).
- `morse_send_string()` aborts any current transmission, encodes the string
  into the internal buffer and starts it without blocking.
- `morse_is_busy()` returns `true` until the final tone ends. Completion is
  detected after DMA `TCIF1` once TIM2 has passed the last edge; then the
  timer is stopped and `OC3REF` is forced low so a later wrap cannot replay
  the last edge.
- `morse_stop()` stops TIM2, TIM3 and DMA, forces both compare outputs inactive
  and guarantees PA6 low even when aborting in the middle of a tone.

## Build and flash

```sh
make
make program
```

Or flash `_build/Project.hex` with any ST-LINK tool. `make program` uses
`ST-LINK_CLI.exe`.

## Expected output

Debug UART on PA9:

```text
PULSE-FORGE Morse TX 1 kHz SOS
```

On PA6, repeating bursts:

1. three 60 ms dots with 60 ms gaps (`S`);
2. three 180 ms dashes with 60 ms gaps (`O`);
3. three 60 ms dots with 60 ms gaps (`S`);
4. 180 ms between letters and 2.000 s silence after the last tone.

All tone bursts are 1 kHz square waves.
