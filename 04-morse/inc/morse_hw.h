#ifndef MORSE_HW_H
#define MORSE_HW_H

#include "stm32f1xx.h"
#include <stdbool.h>
#include <stdint.h>

#define MORSE_MAX_EDGES      512u
#define MORSE_DEFAULT_DIT_MS 60u

void morse_init(void);

// Encode ASCII letters, digits and spaces into toggle timestamps in 0.5 ms
// TIM2 ticks. The result always has even length (first edge turns the tone on,
// last edge turns it off). Returns the number of edges, or 0 on error/overflow.
uint16_t morse_encode(const char *str, uint16_t dit_ms,
                      uint16_t *out, uint16_t max_edges);

void morse_set_dit_ms(uint16_t dit_ms);
void morse_send_string(const char *str);
bool morse_is_busy(void);
void morse_stop(void);

#endif
