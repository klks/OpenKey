/* SPDX-License-Identifier: MIT */
/* The hardware test's own pins and peripherals. Wiring: docs/spec/board.md
 * PC8 and PA10 (U8), TIM1_CH3 on PA10 with DMA2 stream 6. */
#include "test_hw.h"

#include "board_hw.h"
#include "ok_layout.h"
#include "tusb.h"

#define FLASH_KB  (*(const volatile uint16_t *)0x1FFF7A22u)
#define UART_SPIN 100000u
#define EDGES     64u

uint32_t plat_flash_kb(void)
{
    return FLASH_KB;
}

const uint8_t *plat_app_flash(void)
{
    return (const uint8_t *)OK_APP_BASE;
}

uint32_t plat_spi_flash_id(void)
{
    return flash_chip_id();
}

bool plat_usb_host(void)
{
    return tud_mounted();
}

/* ---- U8 and the capture ---- */

void plat_u8_pins(bool on)
{
    pin_setup(GPIOC, 8, PIN_IN, on ? PULL_UP : PULL_NONE, 0);
    pin_setup(GPIOA, 10, PIN_IN, on ? PULL_UP : PULL_NONE, 0);
}

void plat_u8_sample(uint32_t n, uint32_t *pc8, uint32_t *pa10)
{
    uint32_t c = 0, a = 0;

    while (n--) {
        c += pin_read(GPIOC, 8);
        a += pin_read(GPIOA, 10);
        __NOP();
        __NOP();
        __NOP(); /* not in step with the carrier */
    }
    *pc8 = c;
    *pa10 = a;
}

void plat_capture_start(uint16_t at[EDGES])
{
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
    RCC->APB2ENR |= RCC_APB2ENR_TIM1EN;
    (void)RCC->APB2ENR;

    GPIOA->AFR[1] = (GPIOA->AFR[1] & ~(0xFu << 8)) | (1u << 8); /* AF1 */
    pin_setup(GPIOA, 10, PIN_AF, PULL_UP, 0);

    DMA2_Stream6->CR = 0;
    for (uint32_t n = 0; n < UART_SPIN && (DMA2_Stream6->CR & DMA_SxCR_EN); n++) {
    }
    DMA2->HIFCR = 0x3Du << 16; /* stream 6 flags */
    DMA2_Stream6->PAR = (uint32_t)&TIM1->CCR3;
    DMA2_Stream6->M0AR = (uint32_t)at;
    DMA2_Stream6->NDTR = EDGES;
    /* channel 6, 16 bit, memory up */
    DMA2_Stream6->CR = (6u << DMA_SxCR_CHSEL_Pos) | DMA_SxCR_MSIZE_0 | DMA_SxCR_PSIZE_0 | DMA_SxCR_MINC;
    DMA2_Stream6->CR |= DMA_SxCR_EN;

    TIM1->CR1 = 0;
    TIM1->PSC = 0;
    TIM1->ARR = 0xFFFF;
    TIM1->CCMR2 = TIM_CCMR2_CC3S_0; /* IC3 on TI3 */
    TIM1->CCER = TIM_CCER_CC3E;     /* rising */
    TIM1->EGR = TIM_EGR_UG;
    TIM1->SR = 0;
    TIM1->DIER = TIM_DIER_CC3DE;
    TIM1->CR1 = TIM_CR1_CEN;
}

bool plat_capture_done(void)
{
    return !DMA2_Stream6->NDTR;
}

void plat_capture_stop(void)
{
    if (!(RCC->APB2ENR & RCC_APB2ENR_TIM1EN))
        return;
    TIM1->DIER = 0;
    TIM1->CR1 = 0;
    TIM1->CCER = 0;
    DMA2_Stream6->CR = 0;
    RCC->APB2ENR &= ~RCC_APB2ENR_TIM1EN;
    RCC->AHB1ENR &= ~RCC_AHB1ENR_DMA2EN;
    pin_setup(GPIOA, 10, PIN_IN, PULL_UP, 0);
    GPIOA->AFR[1] &= ~(0xFu << 8);
}
