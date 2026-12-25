# 03-manchester-tx

[![Build examples](https://github.com/a5021/pulse-forge/actions/workflows/build.yml/badge.svg)](https://github.com/a5021/pulse-forge/actions/workflows/build.yml)

Manchester encoder transmitting on PA0 with TIM2 Output Compare Toggle + DMA.

## What it does

- Builds an edge table in RAM from a short byte message.
- Streams the table into `TIM2->CCR1` with `DMA1_Channel5`; TIM2 channel 1 is in Toggle mode
  and drives `PA0` as an alternate-function push-pull output.
- Runs the timer in One-Pulse Mode and sleeps in `__WFE()` while the message is sent.
- Returns the line to idle high after every message and repeats with a 100 ms pause; a TIM4
  one-pulse timer wakes the CPU from `__WFE()` at the end of the pause.

Unlike the 1-Wire example, no 750 ms wait is needed, so the whole message fits easily into one
16-bit timer period and the edge table is built at runtime instead of compile time.

## Timing

- Clock: HSI 8 MHz, no PLL.
- `PSC = 3` -> 0.5 us timer tick.
- Half-bit: 10 ticks = 5 us. Bit: 20 ticks = 10 us -> **100 kbit/s**.
- Encoding: every bit has a transition in the middle:
  - logic `1` = low, then high;
  - logic `0` = high, then low.
- Message: `PULSE-FORGE\n` (12 bytes, 96 bits, ~0.96 ms plus 10 us idle tail).
- Idle level is high; after the last bit the table forces the line high again.
- Pause between messages: 100 ms (TIM4 one-pulse timer + `__WFE()`).

## Hardware

- `PA0` — Manchester output (3.3 V push-pull), connect to a logic analyzer or Manchester receiver.
- GND common with the receiver.
- No external pull-up is required for push-pull output. PA0 is not 5 V tolerant.
- `PA9` — optional debug USART1 TX, 115200 8N1 (prints a banner at startup).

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
PULSE-FORGE Manchester TX 100 kbit/s
```

On PA0: repeated `PULSE-FORGE\n` frames, 100 kbit/s Manchester, idle high between frames with a
pause of 100 ms.
