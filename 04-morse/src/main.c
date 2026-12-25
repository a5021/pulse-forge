#include "morse_hw.h"

/*
 * Send SOS (... --- ...) with a 2 s pause, repeating without blocking delays.
 * HSI 8 MHz is the reset clock; TIM2, TIM3 and TIM4 all run at 8 MHz.
 * PA9 is an optional debug USART1 TX (115200 8N1) for the startup banner.
 */

#define PCLK2       8000000UL
#define UART_BAUD   115200UL

#define PAUSE_PSC   249u    // 8 MHz / 250 = 32 kHz, 31.25 us tick
#define PAUSE_ARR   63999u  // 64000 ticks = 2.000 s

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

static void pause_timer_init(void) {
    RCC->APB1ENR |= RCC_APB1ENR_TIM4EN;
    TIM4->PSC = PAUSE_PSC;
    TIM4->ARR = PAUSE_ARR;
    TIM4->EGR = TIM_EGR_UG;
    TIM4->SR = 0;
}

static void pause_timer_start(void) {
    TIM4->SR = 0;
    TIM4->CNT = 0;
    TIM4->CR1 = TIM_CR1_CEN | TIM_CR1_OPM;
}

int main(void) {
    usart_init();
    morse_init();
    pause_timer_init();
    morse_set_dit_ms(60);

    usart_print("PULSE-FORGE Morse TX 1 kHz SOS\n");

    bool sending = false;
    bool waiting = false;

    morse_send_string("SOS");
    sending = true;

    while (1) {
        if (sending) {
            if (!morse_is_busy()) {
                sending = false;
                pause_timer_start();
                waiting = true;
            }
        } else if (waiting) {
            if (TIM4->SR & TIM_SR_UIF) {
                TIM4->SR = 0;
                waiting = false;
                morse_send_string("SOS");
                sending = true;
            }
        }
    }
}
