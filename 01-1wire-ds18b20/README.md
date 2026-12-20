# 01-1wire-ds18b20

Complete DS18B20 transaction inside one 16-bit TIM2 period, using Output Compare Toggle + DMA.

## What it does

On the default 8 MHz HSI clock, TIM2 runs with a 12 us tick (`PSC = 95`). One timer period
(`ARR = 65521`) is about 786 ms and contains the whole 1-Wire conversation:

1. Reset, Skip ROM (`0xCC`), Convert T (`0x44`).
2. 775 ms conversion wait (idle gap in the edge table).
3. Reset, Skip ROM (`0xCC`), Read Scratchpad (`0xBE`).
4. Read nine bytes, check CRC8, print the temperature on USART1 (PA9, 115200 8N1).

The CPU starts the timer, sleeps in `__WFE()` during the period, then only decodes the captured
edges and verifies the presence pulse and CRC.

## Edge generation and capture

- `PA0` is configured as alternate-function open-drain with an external 4.7 kOhm pull-up to 3.3 V.
- TIM2 channel 1 is in Toggle mode (`OC1M = 011`), `CC1P = 1` so the line idles high and each
  compare match toggles it.
- A `const` edge table in Flash holds all 212 toggles (1 us resolution is not needed; tick is
  12 us). `CCR1` receives the first edge before start; `DMA1_Channel5` streams the remaining 211
  timestamps on `CC1DE`.
- TIM2 channel 2 is mapped to TI1 (`PA0`) and captures every rising edge. `DMA1_Channel7` stores
  the timestamps in `ds_capture[108]`. The input filter is enabled.
- One-Pulse Mode stops the timer at `ARR`. `SCB_SCR_SEVONPEND` turns the pending TIM2 flag into
  a `WFE` wake-up event without enabling `TIM2_IRQn` in NVIC.
- A second timer compare channel (`CCR3 = PAUSE_TICK`) reuses the same timer settings for the
  ~765 ms pause between measurements, so the LED is visibly off between readings. The timer is
  stopped before `CCR1` reaches the last edge of the table.

## Hardware

- STM32F103C8T6 at 8 MHz HSI, no PLL.
- DS18B20 powered from 3.3 V (parasite power is not supported).
- DQ to `PA0`, 4.7 kOhm pull-up to 3.3 V.
- USART1 TX on `PA9`, 115200 8N1, for the temperature log.
- LED on `PC13`, active low (on while measuring, off during the pause).

## Build and flash

```sh
make
make program
```

`make program` uses `ST-LINK_CLI.exe`. Alternatively flash `_build/Project.hex` with any ST-LINK
tool, or open `MDK-ARM/Project.uvprojx` in Keil (Debug and Release targets are both configured for
STM32F103CB).

## Expected output

```text
DS18B20 16-bit DMA Engine Started (F103)
Temp: 24.4 C
Temp: 24.4 C
```

A new line appears about every 1.55 s (786 ms measurement + 765 ms pause). If the sensor is
missing or the bus is broken, the output is `Error`.

## Error codes

- `DS_ERR_BUSY` — timer still running or TX DMA error;
- `DS_ERR_PRESENCE` — no response or wrong presence pulse width;
- `DS_ERR_CRC` — scratchpad CRC mismatch.
