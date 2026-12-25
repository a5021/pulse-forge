#include "stm32f1xx.h"
#include <stdint.h>

/*
 * Software UART transmitter on PA0 using TIM2 Output Compare Toggle + DMA.
 *
 * Clock: HSI 8 MHz, TIM2 PSC = 7 -> 1 us tick.
 * Format: 8N1, 104 ticks per bit = 104 us -> 9615 baud (+0.16% from 9600).
 * Idle high, start bit low, 8 data bits LSB first, stop bit high.
 *
 * The whole message is converted into a list of edge times in RAM, then TX DMA
 * streams it into CCR1 while TIM2 toggles PA0. TIM2 runs in one-pulse mode; the
 * CPU sleeps in WFE until the message is sent. Between messages TIM4 runs a
 * one-pulse 500 ms pause, also with the CPU in WFE.
 */

#define PCLK2            8000000UL
#define UART_BAUD        115200UL

#define TIM_PSC          7u         // 8 MHz / 8 = 1 MHz, 1 us tick
#define BIT_TICKS        104u       // 104 us -> 9615 baud (9600 +0.16%)
#define END_GAP_TICKS    100u       // idle tail after the last stop bit
#define MAX_EDGES        512u
#define PAUSE_MS         500u       // pause between messages

static uint16_t edges[MAX_EDGES];
static uint32_t edge_count;
static uint32_t duration_ticks;

static const uint8_t message[] = "PULSE-FORGE UART\r\n";

static void usart_init(void) {
    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN | RCC_APB2ENR_USART1EN;

    // PA9: alternate function push-pull, 50 MHz.
    GPIOA->CRH &= ~(GPIO_CRH_CNF9 | GPIO_CRH_MODE9);
    GPIOA->CRH |= GPIO_CRH_CNF9_1 | GPIO_CRH_MODE9_1 | GPIO_CRH_MODE9_0;

    USART1->BRR = (PCLK2 + UART_BAUD / 2) / UART_BAUD;
    USART1->CR1 = USART_CR1_TE | USART_CR1_UE;
}

static void usart_print(const char *str) {
    while (*str) {
        while (!(USART1->SR & USART_SR_TXE)) {
        }
        USART1->DR = *str++;
    }
}

static void timer_init(void) {
    // Pending TIM2 flags wake WFE through SEVONPEND, without an IRQ handler.
    SCB->SCR |= SCB_SCR_SEVONPEND_Msk;

    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN;
    RCC->AHBENR  |= RCC_AHBENR_DMA1EN;
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;

    TIM2->PSC = TIM_PSC;
    TIM2->EGR = TIM_EGR_UG;     // load the PSC shadow right away

    // OC1 toggle mode (011).
    TIM2->CCMR1 = TIM_CCMR1_OC1M_1 | TIM_CCMR1_OC1M_0;

    // CC1P = 1: idle level is high, each compare match toggles PA0.
    TIM2->CCER = TIM_CCER_CC1E | TIM_CCER_CC1P;

    // PA0: alternate-function push-pull, 50 MHz.
    GPIOA->CRL &= ~(GPIO_CRL_CNF0 | GPIO_CRL_MODE0);
    GPIOA->CRL |= GPIO_CRL_CNF0_1 | GPIO_CRL_MODE0_1 | GPIO_CRL_MODE0_0;
}

static void pause_timer_init(void) {
    RCC->APB1ENR |= RCC_APB1ENR_TIM4EN;
    TIM4->PSC = 7999u;          // 8 MHz / 8000 = 1 kHz, 1 ms tick
    TIM4->EGR = TIM_EGR_UG;     // load the PSC shadow right away
    TIM4->SR = 0;
}

static void pause_ms(uint16_t ms) {
    TIM4->SR = 0;
    TIM4->CNT = 0;
    TIM4->ARR = (uint16_t)(ms - 1u);
    TIM4->DIER = TIM_DIER_UIE;
    NVIC_ClearPendingIRQ(TIM4_IRQn);
    TIM4->CR1 = TIM_CR1_CEN | TIM_CR1_OPM;
    while (TIM4->CR1 & TIM_CR1_CEN) {
        __WFE();
    }
    TIM4->DIER = 0;
}

static void emit(uint32_t *n, uint32_t tick, int *level, int next) {
    if (*level != next) {
        edges[(*n)++] = (uint16_t)tick;
        *level = next;
    }
}

static void build_uart(const uint8_t *data, uint32_t len) {
    uint32_t n = 0;
    uint32_t tick = 1;
    int level = 1;              // idle high

    for (uint32_t i = 0; i < len; i++) {
        // Start bit: low for one bit time.
        emit(&n, tick, &level, 0);
        tick += BIT_TICKS;

        // 8 data bits, LSB first.
        for (uint32_t bit = 0; bit < 8; bit++) {
            emit(&n, tick, &level, (data[i] >> bit) & 1);
            tick += BIT_TICKS;
        }

        // Stop bit: high for one bit time.
        emit(&n, tick, &level, 1);
        tick += BIT_TICKS;
    }

    edge_count = n;
    duration_ticks = tick;
}

static void transmit(void) {
    DMA1->IFCR = DMA_IFCR_CTCIF5 | DMA_IFCR_CTEIF5;
    TIM2->DIER = 0;

    TIM2->CCR1 = edges[0];
    TIM2->ARR  = (uint16_t)(duration_ticks + END_GAP_TICKS);

    // TX DMA: stream the remaining edge timestamps into CCR1.
    DMA1_Channel5->CCR   = 0;
    DMA1_Channel5->CPAR  = (uint32_t)&TIM2->CCR1;
    DMA1_Channel5->CMAR  = (uint32_t)&edges[1];
    DMA1_Channel5->CNDTR = edge_count - 1;
    DMA1_Channel5->CCR   = DMA_CCR_DIR | DMA_CCR_PL_1 | DMA_CCR_MINC |
                           DMA_CCR_MSIZE_0 | DMA_CCR_PSIZE_0 | DMA_CCR_EN;

    TIM2->SR = 0;
    TIM2->DIER = TIM_DIER_CC1DE | TIM_DIER_UIE;
    NVIC_ClearPendingIRQ(TIM2_IRQn);

    TIM2->CR1 = TIM_CR1_CEN | TIM_CR1_OPM;
    while (TIM2->CR1 & TIM_CR1_CEN) {
        __WFE();
    }
}

int main(void) {
    usart_init();
    timer_init();
    pause_timer_init();
    build_uart(message, sizeof(message) - 1);

    usart_print("PULSE-FORGE software UART TX 9600 8N1\n");

    while (1) {
        transmit();
        pause_ms(PAUSE_MS);
    }
}
