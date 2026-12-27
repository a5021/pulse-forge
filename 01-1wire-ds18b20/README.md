# 01-1wire-ds18b20

[![Build examples](https://github.com/a5021/pulse-forge/actions/workflows/build.yml/badge.svg)](https://github.com/a5021/pulse-forge/actions/workflows/build.yml)

Complete DS18B20 transaction inside one 16-bit TIM2 period, using Output Compare Toggle + DMA.

> **Demo project.** This is a demonstration of the 1-Wire receive/capture path
> with TIM2 Toggle + DMA, not a complete DS18B20 driver. The timer output and
> TX DMA generate the request waveform, while IC2 and RX DMA capture the sensor
> reply into `ds_capture[]`; `DS18B20_GetResult()` then checks the presence
> response timing, decodes the 9-byte scratchpad and verifies CRC8.

## Scope of the demo

- One DS18B20 on the bus, `Skip ROM` only; no ROM search or multi-sensor
  addressing.
- 12-bit worst-case conversion timing; the resolution register is not written.
- Fixed command sequence and fixed timing for 8 MHz HSI.
- No alarm/configuration writes, parasite power or error recovery.
- Intended as a readable example of the capture and decode path, not as a
  production sensor library.

## What it does

On the default 8 MHz HSI clock, TIM2 runs with a 12 us tick (`PSC = 95`). One full 16-bit timer
period (`ARR = 0xFFFF`) is about 786.4 ms and contains the whole 1-Wire conversation:

1. Reset, Skip ROM (`0xCC`), Convert T (`0x44`).
2. 775 ms conversion wait (idle gap in the edge table).
3. Reset, Skip ROM (`0xCC`), Read Scratchpad (`0xBE`).
4. Read nine bytes, check CRC8, print the temperature on USART1 (PA9, 115200 8N1).

The CPU starts the timer, sleeps in `__WFE()` during the period, then only decodes the captured
edges and verifies the presence response timing and CRC.

## Edge generation and capture

- `PA0` is configured as alternate-function open-drain with an external 4.7 kOhm pull-up to 3.3 V.
- TIM2 channel 1 is in Toggle mode (`OC1M = 011`), `CC1P = 1` so the line idles high and each
  compare match toggles it.
- A `const` edge table in Flash holds all 212 toggles (1 us resolution is not needed; tick is
  12 us). `CCR1` receives the first edge before start; `DMA1_Channel5` streams the remaining 211
  timestamps on `CC1DE`.
- TIM2 channel 2 is mapped to TI1 (`PA0`) and captures every rising edge. `DMA1_Channel7` stores
  the low byte of each timestamp in `ds_capture[108]` (16-bit `CCR2` read, 8-bit memory write;
  decoding only needs deltas below 256 ticks). The input filter is enabled.
- `DS18B20_GetResult()` decodes the scratchpad on the fly and feeds each byte to CRC8, so no
  separate 9-byte scratchpad buffer is needed.
- One-Pulse Mode stops the timer on the update event after `ARR`. `SCB_SCR_SEVONPEND` turns the pending TIM2 flag into
  a `WFE` wake-up event without enabling `TIM2_IRQn` in NVIC.
- A second One-Pulse period with `ARR = PAUSE_TICKS - 1` (~765 ms) reuses TIM2 for the pause
  between measurements, so the LED is visibly off between readings. During the pause OC1 is
  forced inactive (PA0 released high), `CC1DE`/`CC2DE` are disabled and only `UIE` wakes `WFE`;
  OPM stops at wrap with `CNT = 0`.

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
STM32F103C8).

If `ST-LINK_CLI.exe` is unavailable, `openocd` can flash the same image:

```sh
openocd -f interface/stlink.cfg -c "adapter speed 1000" -f target/stm32f1x.cfg \
  -c "reset_config srst_only connect_assert_srst; init; \
      program _build/Project.hex verify; reset run; shutdown"
```

### STM32CubeIDE

The STM32CubeIDE project is in `STM32CubeIDE/` (`.project` and `.cproject`).
Open `STM32CubeIDE` as an existing project, select `Debug` or `Release`, and build.
It uses linked `src/`, `inc/` and `stm32f103x8_flash.ld`; no CubeMX `.ioc` file or
HAL is used. Output goes to `STM32CubeIDE/Debug/` or `STM32CubeIDE/Release/`
(`01-1wire-ds18b20.elf`, `.map` and `.list`).

### VS Code

Open `01-1wire-ds18b20` in VS Code and install the recommended C/C++ extension
(`ms-vscode.cpptools`). The tasks in `.vscode/tasks.json` call the existing Makefile:

- `Build 01` (`Ctrl+Shift+B`) — `make`;
- `Build 01 (Debug)` — `make clean debug`;
- `Clean 01` — `make clean`;
- `Flash 01` — builds and flashes `_build/Project.hex` with `openocd`.

For debugging, install the recommended Cortex-Debug extension and start
`Debug 01 (OpenOCD)` from Run and Debug (`F5`). It builds the debug ELF into
`_build/Project.elf` first, then programs and debugs the target through OpenOCD.
Use `Clean 01` before a normal `Build 01` after a debug build.

No CMake or extra build settings are used.

## Expected output

```text
DS18B20 16-bit DMA Engine Started (F103)
Temp: 24.4 C
Temp: 24.4 C
```

A new line appears about every 1.55 s (786.4 ms measurement + 765.3 ms pause). If the sensor is
missing or the bus is broken, the output is `Error`.

## Error codes

- `DS_ERR_BUSY` — timer still running, DMA error, or TX DMA not complete;
- `DS_ERR_PRESENCE` — no response or wrong presence response timing;
- `DS_ERR_CRC` — scratchpad CRC mismatch.

## Using under an RTOS

The TIM2 + DMA transaction is hardware-driven, so the driver can be used from
a task in any RTOS. Replace the bare-metal sleep/wakeup scheme with the RTOS
blocking primitives:

- Replace `DS18B20_WaitDone()` with a waiting loop that polls `UIF` and blocks
  the task between checks, for example in FreeRTOS:
  ```c
  while (!(TIM2->SR & TIM_SR_UIF)) {
      vTaskDelay(1);   // CMSIS-RTOS: osDelay(1), Zephyr: k_msleep(1), etc.
  }
  ```
- No `TIM2_IRQHandler` is required. Do not enable `TIM2_IRQn` in NVIC; remove
  `__WFE()`, `SEVONPEND` and pending-bit handling. `UIF` stays set until the
  next `DS18B20_Start()`.
- Replace `DS18B20_Pause()` with the RTOS delay (`vTaskDelay`, `osDelay`,
  `k_sleep`, ...), or drop the pause for continuous readings.
- Call `DS18B20_Start()`, the wait loop and `DS18B20_GetResult()` as one
  sequence, protected by a mutex or owned by a single sensor task.
- Result latency is up to one RTOS tick after the hardware period ends. It
  does not affect the generated waveform.
- Keep the 8 MHz HSI clock, or recalculate `PSC`, `ARR` and all timing
  constants.
- If tickless idle or auto-sleep can stop the timer clock (Stop mode), prevent
  it during the transaction: TIM2 stops when its clock stops.
