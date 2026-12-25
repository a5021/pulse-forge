#include "morse_hw.h"
#include <stddef.h>

/*
 * Hardware Morse generator for STM32F103 at the default 8 MHz HSI clock.
 *
 * TIM2 produces the keying envelope:
 *   PSC = 3999 -> 2 kHz tick (0.5 ms), free-running ARR = 0xFFFF.
 *   CH3 runs in Toggle mode on the internal OC3REF signal (PA2 is not used).
 *   OC3REF is routed to TRGO, and every compare match requests DMA.
 *   DMA1 Channel 1 streams edge timestamps into TIM2->CCR3; the first one is
 *   loaded by software, the rest by DMA.
 *
 * TIM3 produces the 1 kHz tone on PA6 (TIM3_CH1):
 *   PSC = 7 -> 1 MHz, ARR = 999 -> 1 ms period, CCR1 = 500 -> 50% duty.
 *   OC1M = PWM mode 2: PA6 is low while CNT < CCR1, high otherwise.
 *   Gated slave mode (SMS = 101, TS = ITR1) starts TIM3 when TIM2 OC3REF goes
 *   high and stops it when it goes low. All Morse intervals are integer
 *   milliseconds = 2 TIM2 ticks, so TIM3 stops at CNT = 0 and PA6 stays low.
 */

#define TIM2_PSC_2KHZ     3999u   // 8 MHz / 4000 = 2 kHz, 0.5 ms tick
#define TIM3_PSC_1MHZ     7u      // 8 MHz / 8 = 1 MHz, 1 us tick
#define TIM3_ARR_1MS      999u    // 1000 us period -> 1 kHz
#define TIM3_CCR_HALF     500u    // 500 us high, 500 us low

#define OC_FORCED_LOW_3   TIM_CCMR2_OC3M_2
#define OC_TOGGLE_3       (TIM_CCMR2_OC3M_1 | TIM_CCMR2_OC3M_0)

#define OC_FORCED_LOW_1   TIM_CCMR1_OC1M_2
#define OC_PWM_MODE2_1    (TIM_CCMR1_OC1M_2 | TIM_CCMR1_OC1M_1 | TIM_CCMR1_OC1M_0)

#define TICKS_PER_MS      2u      // TIM2 tick is 0.5 ms
#define LETTER_GAP_UNITS   3u
#define WORD_GAP_UNITS    7u

static const char *const morse_table[36] = {
    ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---",
    "-.-", ".-..", "--", "-.", "---", ".--.", "--.-", ".-.", "...", "-",
    "..-", "...-", ".--", "-..-", "-.--", "--..",
    "-----", ".----", "..---", "...--", "....-",
    ".....", "-....", "--...", "---..", "----."
};

static uint16_t morse_edges[MORSE_MAX_EDGES];
static uint16_t morse_dit_ms = MORSE_DEFAULT_DIT_MS;
static uint16_t morse_last_edge;
static bool morse_active;

static void oc3_set_mode(uint32_t mode) {
    TIM2->CCMR2 = (TIM2->CCMR2 & ~TIM_CCMR2_OC3M) | mode;
}

static void oc1_set_mode(uint32_t mode) {
    TIM3->CCMR1 = (TIM3->CCMR1 & ~TIM_CCMR1_OC1M) | mode;
}

static const char *morse_lookup(char c) {
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (c >= 'A' && c <= 'Z') return morse_table[c - 'A'];
    if (c >= '0' && c <= '9') return morse_table[26 + (c - '0')];
    return NULL;
}

uint16_t morse_encode(const char *str, uint16_t dit_ms,
                      uint16_t *out, uint16_t max_edges) {
    if (!str || !out || dit_ms == 0u || max_edges < 2u) return 0;

    uint32_t dit = (uint32_t)dit_ms * TICKS_PER_MS;
    uint32_t tick = 1;          // first tone starts 0.5 ms after timer start
    uint32_t n = 0;
    uint32_t gap_units = 0;
    bool started = false;

    for (const char *p = str; *p; p++) {
        if (*p == ' ') {
            gap_units = WORD_GAP_UNITS;
            continue;
        }

        const char *code = morse_lookup(*p);
        if (!code) continue;

        if (started) {
            uint32_t gap = (gap_units > LETTER_GAP_UNITS ? gap_units : LETTER_GAP_UNITS) * dit;
            tick += gap;
        }

        for (const char *symbol = code; *symbol; symbol++) {
            if (symbol != code) tick += dit;   // gap between symbols: 1 dit

            uint32_t duration = (*symbol == '-') ? 3u * dit : dit;
            uint32_t end = tick + duration;
            if (end > 0xFFFFu || n + 2u > max_edges) return 0;

            out[n++] = (uint16_t)tick;          // turn tone on
            out[n++] = (uint16_t)end;           // turn tone off
            tick = end;
        }

        started = true;
        gap_units = LETTER_GAP_UNITS;
    }

    // The completion test compares CNT with the last edge modulo 16 bits, so
    // the final tone must be shorter than half of the TIM2 period (16.384 s).
    if (n < 2u || (uint16_t)(out[n - 1u] - out[n - 2u]) >= 0x8000u) return 0;

    return (uint16_t)n;
}

void morse_init(void) {
    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN;
    RCC->AHBENR  |= RCC_AHBENR_DMA1EN;
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN | RCC_APB1ENR_TIM3EN;

    // TIM2: free-running 2 kHz timebase, channel 3 only internal OC3REF.
    TIM2->CR1 = 0;
    TIM2->PSC = TIM2_PSC_2KHZ;
    TIM2->ARR = 0xFFFF;
    TIM2->CCMR2 = 0;
    oc3_set_mode(OC_FORCED_LOW_3);
    TIM2->CCER = TIM_CCER_CC3E;              // CC3P = 0; PA2 stays input
    TIM2->CR2 = TIM_CR2_MMS_2 | TIM_CR2_MMS_1; // TRGO = OC3REF
    TIM2->DIER = 0;
    TIM2->EGR = TIM_EGR_UG;
    TIM2->SR = 0;

    // TIM3: 1 kHz 50% PWM mode 2, gated by TIM2 TRGO (ITR1).
    TIM3->CR1 = 0;
    TIM3->PSC = TIM3_PSC_1MHZ;
    TIM3->ARR = TIM3_ARR_1MS;
    TIM3->CCR1 = TIM3_CCR_HALF;
    oc1_set_mode(OC_PWM_MODE2_1);
    TIM3->CCER = TIM_CCER_CC1E;              // CC1P = 0, active high
    TIM3->SMCR = TIM_SMCR_TS_0 | TIM_SMCR_SMS_2 | TIM_SMCR_SMS_0;
    TIM3->EGR = TIM_EGR_UG;
    TIM3->SR = 0;
    TIM3->CR1 = TIM_CR1_CEN;                 // wait for gate high

    // PA6: TIM3_CH1 alternate-function push-pull, 50 MHz.
    GPIOA->CRL &= ~(GPIO_CRL_CNF6 | GPIO_CRL_MODE6);
    GPIOA->CRL |= GPIO_CRL_CNF6_1 | GPIO_CRL_MODE6_1 | GPIO_CRL_MODE6_0;

    morse_active = false;
}

void morse_set_dit_ms(uint16_t dit_ms) {
    if (dit_ms) morse_dit_ms = dit_ms;
}

void morse_send_string(const char *str) {
    morse_stop();   // also protects the edge buffer while DMA may still use it

    uint16_t count = morse_encode(str, morse_dit_ms, morse_edges, MORSE_MAX_EDGES);
    if (count < 2u || (count & 1u)) return;

    DMA1_Channel1->CPAR  = (uint32_t)&TIM2->CCR3;
    DMA1_Channel1->CMAR  = (uint32_t)&morse_edges[1];
    DMA1_Channel1->CNDTR = count - 1u;
    DMA1_Channel1->CCR   = DMA_CCR_DIR | DMA_CCR_PL_1 | DMA_CCR_MINC |
                           DMA_CCR_MSIZE_0 | DMA_CCR_PSIZE_0 | DMA_CCR_EN;

    TIM2->CNT = 0;
    TIM2->CCR3 = morse_edges[0];
    morse_last_edge = morse_edges[count - 1u];
    oc3_set_mode(OC_TOGGLE_3);
    TIM2->DIER = TIM_DIER_CC3DE;
    TIM2->SR = 0;

    TIM3->CR1 &= ~TIM_CR1_CEN;
    TIM3->CNT = 0;
    oc1_set_mode(OC_PWM_MODE2_1);
    TIM3->SR = 0;
    TIM3->CR1 |= TIM_CR1_CEN;

    morse_active = true;
    TIM2->CR1 = TIM_CR1_CEN;
}

bool morse_is_busy(void) {
    if (!morse_active) return false;

    // DMA has written the last timestamp at the previous compare match; the
    // last tone still has to finish at the final compare match.
    if (!(DMA1->ISR & DMA_ISR_TCIF1)) return true;

    // Modulo subtraction works across the 16-bit counter wrap.
    if ((uint16_t)(TIM2->CNT - morse_last_edge) >= 0x8000u) return true;

    morse_stop();
    return false;
}

void morse_stop(void) {
    TIM2->CR1 &= ~TIM_CR1_CEN;
    TIM2->DIER = 0;
    DMA1_Channel1->CCR = 0;
    DMA1->IFCR = DMA_IFCR_CGIF1;
    oc3_set_mode(OC_FORCED_LOW_3);           // OC3REF = 0, TRGO = 0

    TIM3->CR1 &= ~TIM_CR1_CEN;
    oc1_set_mode(OC_FORCED_LOW_1);           // PA6 = 0
    TIM3->CNT = 0;

    TIM2->SR = 0;
    TIM3->SR = 0;
    morse_active = false;
}
