#ifndef DS18B20_EDGE_H
#define DS18B20_EDGE_H

/*
 * DS18B20 engine for STM32F103 at 8 MHz HSI: TIM2 + DMA generate the 1-Wire
 * waveform and capture the response during one timer period (~786.4 ms).
 *
 * Hardware:
 *   - one DS18B20; DQ on PA0 with 4.7 kOhm pull-up to 3.3 V;
 *   - sensor powered from 3.3 V (parasite power is not supported);
 *   - PA0 is not 5 V tolerant, do not pull DQ above 3.3 V.
 *
 * Typical use:
 *   DS18B20_Init();
 *   DS18B20_Start();
 *   DS18B20_WaitDone();             // WFE sleep for the whole measurement
 *   int16_t raw;
 *   if (DS18B20_GetResult(&raw) == DS_OK) {
 *       // raw is signed temperature in 1/16 C: 400 = 25.0 C
 *   }
 *   DS18B20_Pause();                // optional ~765 ms pause
 */

#include "stm32f1xx.h"
#include <stdint.h>

typedef enum {
    DS_OK = 0,
    DS_ERR_BUSY,      // timer still running, DMA error, or TX DMA incomplete
    DS_ERR_PRESENCE,  // no sensor response or wrong presence response timing
    DS_ERR_CRC,       // scratchpad CRC mismatch
} DS_STATUS;

void DS18B20_Init(void);
void DS18B20_Start(void);
void DS18B20_WaitDone(void);
void DS18B20_Pause(void);

DS_STATUS DS18B20_GetResult(int16_t *raw);

#endif
