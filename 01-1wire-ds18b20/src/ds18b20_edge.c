#include "ds18b20_edge.h"

/*
 * One TIM2 period (65536 ticks x 12 us, about 786.4 ms) performs the whole
 * 1-Wire transaction:
 *
 *   reset, 0xCC, 0x44 -> 775 ms conversion wait
 *   reset, 0xCC, 0xBE -> read 9 scratchpad bytes -> CRC8 check
 *
 * Hardware data path:
 *
 *   PA0  -- TIM2 OC1 Toggle (each compare match toggles the pin)
 *        -- IC2 input capture (every rising edge)
 *
 *   DMA1_Channel5: ds_edges[]  -> TIM2->CCR1   (next edge tick, 211 edges)
 *   DMA1_Channel7: TIM2->CCR2  -> ds_capture[](low byte of 108 captures)
 *
 * ds_capture layout:
 *   [0..17]    write phase 1: reset release, presence end, 16 write rises
 *   [18..35]   write phase 2: same
 *   [36..107]  read phase: 9 bytes x 8 bits, one rising edge per slot
 *
 * The CPU only sleeps in WFE and checks the result afterwards.
 */

// ---- Timing and protocol constants ------------------------------------------

#define TIM_DIVIDER         96u     // 8 MHz / 96 = 12 us timer tick
#define FILTER              3u      // IC2 input filter

#define CMD_SKIP_ROM        0xCCu
#define CMD_CONVERT_T       0x44u
#define CMD_READ_SCRATCHPAD 0xBEu

#define SLOT_TICKS          7u      // 84 us bit slot (spec 60..120 us)
#define WRITE_ONE_TICKS     1u      // 12 us low for logic 1 (spec 1..15 us)
#define WRITE_ZERO_TICKS    6u      // 72 us low for logic 0 (spec 60..120 us)
#define READ_LOW_TICKS      1u      // 12 us master low to start a read slot
#define BYTE_TICKS          (8u * SLOT_TICKS)

#define RESET_LOW_TICKS     42u     // 504 us reset low (spec >= 480 us)
#define RESET_WAIT_TICKS    42u     // 504 us wait after release (spec >= 480 us)
#define CONVERSION_TICKS    64580u  // 774.96 ms (spec <= 750 ms, margin 3.3%)

#define SCRATCHPAD_LEN      9u

// ---- Edge table macros ------------------------------------------------------

// Reset pulse: falling edge at start, rising release after the low time.
#define DS_RESET_PULSE(start) \
    (start), (start) + RESET_LOW_TICKS

// One write bit: falling edge at start, rising edge after the 1 or 0 low time.
#define DS_WRITE_BIT(start, bit) \
    (start), (start) + ((bit) ? WRITE_ONE_TICKS : WRITE_ZERO_TICKS)

// One read bit: master pulls low for 12 us and releases. For logic 0 the
// sensor holds the line low longer; IC2 captures the actual rising edge.
#define DS_READ_BIT(start) \
    (start), (start) + READ_LOW_TICKS

// 8 bits, LSB first: each bit adds two toggles (fall and rise).
#define DS_WRITE_BYTE(start, value) \
    DS_WRITE_BIT((start) + 0 * SLOT_TICKS, ((value) >> 0) & 1), \
    DS_WRITE_BIT((start) + 1 * SLOT_TICKS, ((value) >> 1) & 1), \
    DS_WRITE_BIT((start) + 2 * SLOT_TICKS, ((value) >> 2) & 1), \
    DS_WRITE_BIT((start) + 3 * SLOT_TICKS, ((value) >> 3) & 1), \
    DS_WRITE_BIT((start) + 4 * SLOT_TICKS, ((value) >> 4) & 1), \
    DS_WRITE_BIT((start) + 5 * SLOT_TICKS, ((value) >> 5) & 1), \
    DS_WRITE_BIT((start) + 6 * SLOT_TICKS, ((value) >> 6) & 1), \
    DS_WRITE_BIT((start) + 7 * SLOT_TICKS, ((value) >> 7) & 1)

#define DS_READ_BYTE(start) \
    DS_READ_BIT((start) + 0 * SLOT_TICKS), \
    DS_READ_BIT((start) + 1 * SLOT_TICKS), \
    DS_READ_BIT((start) + 2 * SLOT_TICKS), \
    DS_READ_BIT((start) + 3 * SLOT_TICKS), \
    DS_READ_BIT((start) + 4 * SLOT_TICKS), \
    DS_READ_BIT((start) + 5 * SLOT_TICKS), \
    DS_READ_BIT((start) + 6 * SLOT_TICKS), \
    DS_READ_BIT((start) + 7 * SLOT_TICKS)

// ---- Transaction timeline (start tick of each phase) ------------------------

enum {
    T_FIRST             = 1,
    T_WRITE_RESET       = T_FIRST,
    T_WRITE_SKIP_ROM    = T_WRITE_RESET + RESET_LOW_TICKS + RESET_WAIT_TICKS,
    T_WRITE_CONVERT     = T_WRITE_SKIP_ROM + BYTE_TICKS,
    T_READ_RESET        = T_WRITE_CONVERT + BYTE_TICKS + CONVERSION_TICKS,
    T_READ_SKIP_ROM     = T_READ_RESET + RESET_LOW_TICKS + RESET_WAIT_TICKS,
    T_READ_COMMAND      = T_READ_SKIP_ROM + BYTE_TICKS,
    T_READ_DATA         = T_READ_COMMAND + BYTE_TICKS,
};

#define T_READ_BYTE(n) (T_READ_DATA + (n) * BYTE_TICKS)

// Pause between measurements: a shorter One-Pulse period (~765 ms) reuses
// TIM2. DS18B20_Pause() forces OC1 inactive so PA0 idles high.
#define PAUSE_TICKS         63777u  // 765.3 ms (ARR = PAUSE_TICKS - 1)

// ---- Capture array layout ---------------------------------------------------

// Each write phase (reset + 2 written bytes) gives 18 rising edges: reset
// release, presence end, then 16 data edges. The read phase gives one edge per
// bit: 9 * 8 = 72.
#define WRITE_CAPTURES      (2u + 2u * 8u)             // 18
#define READ_CAPTURE_START  (2u * WRITE_CAPTURES)      // 36
#define TOTAL_CAPTURES      (READ_CAPTURE_START + SCRATCHPAD_LEN * 8u)  // 108

// Total toggles: 2 resets x 2 edges, 4 written bytes, 9 read bytes.
#define TOTAL_EDGES         (2u * 2u + 4u * 2u * 8u + SCRATCHPAD_LEN * 2u * 8u)

#define PRESENCE_MIN_TICKS  6u      // 72 us lower bound for t_MSP+t_PDH=75..300 us
#define PRESENCE_MAX_TICKS  30u     // 360 us upper bound (12 us tick margin)
#define BIT_THRESH_TICKS    2u      // logic 1 at tick 1; logic 0 holds ~58 us -> tick 4..5

_Static_assert(T_READ_BYTE(SCRATCHPAD_LEN - 1) + 7 * SLOT_TICKS +
               READ_LOW_TICKS <= 0xFFFF,
               "last edge does not fit 16-bit ARR");
_Static_assert(PAUSE_TICKS >= 2u && PAUSE_TICKS <= 0x10000u,
               "pause period does not fit 16-bit ARR");

// ---- Compile-time edge table ------------------------------------------------

// Tick at which OC1 toggles the bus. [0] is loaded into CCR1 by DS18B20_Start();
// the rest is streamed by TX DMA on compare matches.
static const uint16_t ds_edges[] = {
    DS_RESET_PULSE(T_WRITE_RESET),
    DS_WRITE_BYTE(T_WRITE_SKIP_ROM, CMD_SKIP_ROM),
    DS_WRITE_BYTE(T_WRITE_CONVERT,  CMD_CONVERT_T),

    DS_RESET_PULSE(T_READ_RESET),
    DS_WRITE_BYTE(T_READ_SKIP_ROM, CMD_SKIP_ROM),
    DS_WRITE_BYTE(T_READ_COMMAND,  CMD_READ_SCRATCHPAD),

    DS_READ_BYTE(T_READ_BYTE(0)),
    DS_READ_BYTE(T_READ_BYTE(1)),
    DS_READ_BYTE(T_READ_BYTE(2)),
    DS_READ_BYTE(T_READ_BYTE(3)),
    DS_READ_BYTE(T_READ_BYTE(4)),
    DS_READ_BYTE(T_READ_BYTE(5)),
    DS_READ_BYTE(T_READ_BYTE(6)),
    DS_READ_BYTE(T_READ_BYTE(7)),
    DS_READ_BYTE(T_READ_BYTE(8)),
};

#define EDGES_COUNT ((uint32_t)(sizeof(ds_edges) / sizeof(ds_edges[0])))
_Static_assert(EDGES_COUNT == TOTAL_EDGES, "ds_edges size mismatch");

// Rising-edge timestamps captured by IC2 into RAM via DMA. Only the low byte
// of each 16-bit timestamp is stored; decoding uses deltas below 256 ticks.
static volatile uint8_t ds_capture[TOTAL_CAPTURES] __attribute__((aligned(4)));

// ---- Helpers ----------------------------------------------------------------

// Dallas/Maxim CRC8, polynomial x^8 + x^5 + x^4 + 1 (reflected value 0x8C).
static uint8_t crc8_update(uint8_t crc, uint8_t data) {
    crc ^= data;
    for (uint8_t bit = 0; bit < 8; bit++)
        crc = (crc & 1) ? (uint8_t)((crc >> 1) ^ 0x8C) : (uint8_t)(crc >> 1);
    return crc;
}

static void wait_update(void) {
    while (!(TIM2->SR & TIM_SR_UIF)) {
        __WFE();
    }
}

// ---- Public API -------------------------------------------------------------

void DS18B20_Init(void) {
    // Pending TIM2 flags wake WFE through SEVONPEND, without an IRQ handler.
    SCB->SCR |= SCB_SCR_SEVONPEND_Msk;

    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN;
    RCC->AHBENR  |= RCC_AHBENR_DMA1EN;
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;

    TIM2->PSC = TIM_DIVIDER - 1;
    TIM2->ARR = 0xFFFF;         // full 16-bit period, ends at counter wrap
    TIM2->EGR = TIM_EGR_UG;     // load the PSC shadow right away
    TIM2->SR = 0;               // clear the update flag raised by UG

    // OC1 toggle mode (011), IC2 mapped on TI1 (10), filter = FILTER.
    TIM2->CCMR1 = TIM_CCMR1_OC1M_1 | TIM_CCMR1_OC1M_0 |
                  TIM_CCMR1_CC2S_1 | (FILTER << TIM_CCMR1_IC2F_Pos);

    // CC1P=1: the bus idles high and each compare match pulls it low.
    // Configure before PA0 becomes AF so the line never glitches low.
    TIM2->CCER = TIM_CCER_CC1E | TIM_CCER_CC1P | TIM_CCER_CC2E;

    // PA0: alternate-function open-drain, 50 MHz.
    GPIOA->CRL &= ~(GPIO_CRL_CNF0 | GPIO_CRL_MODE0);
    GPIOA->CRL |= GPIO_CRL_CNF0_1 | GPIO_CRL_CNF0_0 | GPIO_CRL_MODE0_1 | GPIO_CRL_MODE0_0;
}

void DS18B20_Start(void) {
    // Clear DMA flags for channels 5 and 7.
    DMA1->IFCR = DMA_IFCR_CTCIF5 | DMA_IFCR_CTEIF5 |
                 DMA_IFCR_CTCIF7 | DMA_IFCR_CTEIF7;
    TIM2->DIER = 0;

    // First edge goes straight to CCR1; restore the full 16-bit period that a
    // preceding DS18B20_Pause() shortened, and restore OC1 Toggle mode (011).
    TIM2->ARR = 0xFFFF;
    TIM2->CCR1 = ds_edges[0];
    TIM2->CNT = 0;
    TIM2->CCMR1 = (TIM2->CCMR1 & ~TIM_CCMR1_OC1M) |
                  TIM_CCMR1_OC1M_1 | TIM_CCMR1_OC1M_0;

    // TX DMA: stream the remaining edge timestamps into CCR1 (16-bit units).
    DMA1_Channel5->CCR   = 0;
    DMA1_Channel5->CPAR  = (uint32_t)&TIM2->CCR1;
    DMA1_Channel5->CMAR  = (uint32_t)&ds_edges[1];
    DMA1_Channel5->CNDTR = EDGES_COUNT - 1;
    DMA1_Channel5->CCR   = DMA_CCR_DIR | DMA_CCR_PL_1 | DMA_CCR_MINC |
                           DMA_CCR_MSIZE_0 | DMA_CCR_PSIZE_0 | DMA_CCR_EN;

    // RX DMA: store the low byte of each CCR2 capture into ds_capture[]
    // (16-bit peripheral read, 8-bit memory write).
    DMA1_Channel7->CCR   = 0;
    DMA1_Channel7->CPAR  = (uint32_t)&TIM2->CCR2;
    DMA1_Channel7->CMAR  = (uint32_t)ds_capture;
    DMA1_Channel7->CNDTR = TOTAL_CAPTURES;
    DMA1_Channel7->CCR   = DMA_CCR_MINC | DMA_CCR_PSIZE_0 |
                           DMA_CCR_EN;

    TIM2->SR = 0;

    // CC1DE/CC2DE trigger the DMAs; UIE raises UIF when the OPM period ends.
    TIM2->DIER = TIM_DIER_CC1DE | TIM_DIER_CC2DE | TIM_DIER_UIE;
    NVIC_ClearPendingIRQ(TIM2_IRQn);

    TIM2->CR1 = TIM_CR1_CEN | TIM_CR1_OPM;
}

void DS18B20_WaitDone(void) {
    // The hardware runs the whole transaction; UIF wakes WFE via SEVONPEND.
    wait_update();
}

void DS18B20_Pause(void) {
    // Stop DMA requests, then force OC1 inactive: with CC1P = 1, PA0 idles
    // high even if an earlier DMA error left the output low. Complete the
    // pause as a shorter One-Pulse period; UIE wakes WFE and OPM stops at wrap.
    TIM2->DIER = 0;
    TIM2->CCMR1 = (TIM2->CCMR1 & ~TIM_CCMR1_OC1M) | TIM_CCMR1_OC1M_2;
    TIM2->CCR1 = PAUSE_TICKS;   // above ARR: no compare match during pause
    TIM2->ARR = PAUSE_TICKS - 1u;
    TIM2->SR = 0;
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    TIM2->DIER = TIM_DIER_UIE;
    TIM2->CR1 = TIM_CR1_CEN | TIM_CR1_OPM;
    wait_update();
}

// ---- Result decoding --------------------------------------------------------

static DS_STATUS check_transaction(void) {
    if ((TIM2->CR1 & TIM_CR1_CEN) || !(TIM2->SR & TIM_SR_UIF) ||
        (DMA1->ISR & (DMA_ISR_TEIF5 | DMA_ISR_TEIF7)) ||
        !(DMA1->ISR & DMA_ISR_TCIF5) || DMA1_Channel5->CNDTR != 0)
        return DS_ERR_BUSY;

    // All 108 rising edges must arrive. Without a sensor the presence edge is
    // missing and RX DMA stops short.
    if (!(DMA1->ISR & DMA_ISR_TCIF7) || DMA1_Channel7->CNDTR != 0)
        return DS_ERR_PRESENCE;

    return DS_OK;
}

static int presence_valid(void) {
    // Second write phase: capture [WRITE_CAPTURES] is the master's reset
    // release, [WRITE_CAPTURES + 1] is the end of the sensor's presence
    // pulse. The total width is t_MSP + t_PDH = 75..300 us.
    uint8_t reset_release = ds_capture[WRITE_CAPTURES];
    uint8_t presence_end = ds_capture[WRITE_CAPTURES + 1];
    uint32_t width = (uint8_t)(presence_end - reset_release);

    return width >= PRESENCE_MIN_TICKS && width <= PRESENCE_MAX_TICKS;
}

static DS_STATUS decode_scratchpad(int16_t *raw) {
    const volatile uint8_t *edge = &ds_capture[READ_CAPTURE_START];
    uint8_t slot = (uint8_t)T_READ_DATA;
    uint8_t crc = 0;
    uint8_t lo = 0;
    uint8_t hi = 0;

    // Scratchpad: [0..1] temperature, [2..7] config/alarm, [8] CRC8.
    for (uint32_t byte_idx = 0; byte_idx < SCRATCHPAD_LEN; byte_idx++) {
        uint8_t byte = 0;
        for (uint32_t bit_idx = 0; bit_idx < 8; bit_idx++) {
            // Early rising edge means the sensor released the bus: logic 1.
            uint32_t edge_delta = (uint8_t)(*edge++ - slot);
            if (edge_delta < BIT_THRESH_TICKS)
                byte |= (uint8_t)(1u << bit_idx);
            slot += SLOT_TICKS;
        }

        if (byte_idx < SCRATCHPAD_LEN - 1)
            crc = crc8_update(crc, byte);
        else if (byte != crc)
            return DS_ERR_CRC;

        if (byte_idx == 0)
            lo = byte;
        else if (byte_idx == 1)
            hi = byte;
    }

    *raw = (int16_t)(lo | (hi << 8));
    return DS_OK;
}

DS_STATUS DS18B20_GetResult(int16_t *raw) {
    DS_STATUS status = check_transaction();
    if (status != DS_OK)
        return status;

    if (!presence_valid())
        return DS_ERR_PRESENCE;

    return decode_scratchpad(raw);
}
