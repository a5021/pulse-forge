# 02-usart-tx

[![Build examples](https://github.com/a5021/pulse-forge/actions/workflows/build.yml/badge.svg)](https://github.com/a5021/pulse-forge/actions/workflows/build.yml)

Software UART transmitter on PA0 using TIM2 Output Compare Toggle + DMA.

## What it does

- Converts a string into a list of edge times in RAM, one bit at a time:
  start bit, eight data bits LSB first, stop bit.
- Streams the edge list into `TIM2->CCR1` with `DMA1_Channel5`; TIM2 channel 1 toggles `PA0`
  (alternate-function push-pull, idle high).
- Runs the timer in One-Pulse Mode and sleeps in `__WFE()` while the whole string is transmitted.
- Repeats the string with a 500 ms pause; a TIM4 one-pulse timer wakes the CPU from `__WFE()` at
  the end of the pause.

## Timing

- Clock: HSI 8 MHz, no PLL.
- `PSC = 7` -> 1 us timer tick.
- Bit time: 104 ticks = 104 us -> **9615 baud** (+0.16% from 9600, well inside UART tolerance).
- Format: 8N1, idle high, start bit low, data LSB first, stop bit high.
- Message: `PULSE-FORGE UART\r\n` (18 bytes, ~18.7 ms plus 100 us idle tail).
- Pause between messages: 500 ms (TIM4 one-pulse timer + `__WFE()`).
- At 1 us tick one 16-bit timer period can hold up to about 63 characters at this baud rate;
  longer strings need to be split into several periods.

## Hardware

- `PA0` — UART TX output (3.3 V push-pull) to the RX pin of a 3.3 V USB-UART adapter.
- GND common between board and adapter.
- Do not connect to 5 V logic; PA0 is not 5 V tolerant.
- `PA9` — optional debug USART1 TX, 115200 8N1 (banner at startup only).

## Build and flash

```sh
make
make program
```

`make program` uses `ST-LINK_CLI.exe`. Alternatively flash `_build/Project.hex` with any ST-LINK
tool.

## Expected output

Debug UART on PA9:

```text
PULSE-FORGE software UART TX 9600 8N1
```

On PA0, at 9600 8N1 (in a terminal connected to the adapter):

```text
PULSE-FORGE UART
```
