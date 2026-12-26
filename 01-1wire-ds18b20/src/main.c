#include "ds18b20_edge.h"

#define PCLK2          8000000UL    // APB2 clock (default HSI 8 MHz, no PLL setup)
#define UART_BAUD      115200UL
#define LED_PIN        13U          // on-board LED on PC13, active low

static void led_set(int on) {
    GPIOC->BSRR = on ? (1UL << (LED_PIN + 16)) : (1UL << LED_PIN);
}

// Convert raw DS18B20 value (1/16 C, signed) to decimal string like "-12.3".
// Buffer must hold at least 8 bytes.
static char *ds18b20_str(int16_t temp_raw, char *buf) {
    int32_t t = temp_raw;
    char *p = buf;
    if (t < 0) {
        *p++ = '-';
        t = -t;
    }
    // tenths of a degree, rounded: raw * 10 / 16
    int32_t tenths = (t * 10 + 8) >> 4;

    if (tenths >= 1000) *p++ = '0' + tenths / 1000;
    if (tenths >= 100)  *p++ = '0' + (tenths / 100) % 10;
    *p++ = '0' + (tenths / 10) % 10;
    *p++ = '.';
    *p++ = '0' + tenths % 10;
    *p = '\0';
    return buf;
}

static void usart_init(void) {
    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN | RCC_APB2ENR_USART1EN;

    // PA9: alternate function push-pull (CNF9=10), 50 MHz (MODE9=11)
    GPIOA->CRH &= ~(GPIO_CRH_CNF9 | GPIO_CRH_MODE9);
    GPIOA->CRH |= GPIO_CRH_CNF9_1 | GPIO_CRH_MODE9_1 | GPIO_CRH_MODE9_0;

    // BRR = PCLK2 / baud in 16x oversampling fixed-point format
    USART1->BRR = (PCLK2 + (UART_BAUD / 2)) / UART_BAUD;
    USART1->CR1 = USART_CR1_TE | USART_CR1_UE;
}

static void usart_print(const char *str) {
    while (*str) {
        while (!(USART1->SR & USART_SR_TXE));
        USART1->DR = *str++;
    }
}

int main(void) {
    char msg[8];
    usart_init();
    DS18B20_Init();

    // PC13: general-purpose push-pull output (on-board LED, active low)
    RCC->APB2ENR |= RCC_APB2ENR_IOPCEN;
    GPIOC->CRH &= ~(GPIO_CRH_CNF13 | GPIO_CRH_MODE13);
    GPIOC->CRH |= GPIO_CRH_MODE13_0;

    usart_print("DS18B20 16-bit DMA Engine Started (F103)\n");

    // Both DS18B20_WaitDone() and DS18B20_Pause() put the core into WFE
    // sleep; TIM2 and DMA do the actual work without CPU help.
    while (1) {
        // TIM2 + DMA run the whole 1-Wire transaction in hardware.
        DS18B20_Start();
        led_set(1);

        // Core sleeps in __WFE() until the TIM2 update event ends the period.
        DS18B20_WaitDone();

        led_set(0);

        int16_t raw;
        if (DS18B20_GetResult(&raw) != DS_OK) {
            usart_print("Error\n");
        } else {
            ds18b20_str(raw, msg);
            usart_print("Temp: "); usart_print(msg); usart_print(" C\n");
        }

        // ~765 ms pause; the core sleeps in __WFE() until the TIM2 update event.
        DS18B20_Pause();
    }
}
