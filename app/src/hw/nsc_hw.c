/* SPDX-License-Identifier: MIT */
/* plat_nsc_*: the signal of reader 1 at PA8, TIM1_CH1 at 84 MHz, both edges by DMA2 stream 1.
 * docs/spec/nsck.md section 3, board.md section 1. All is put back as it was. */
#include "board_hw.h"
#include "plat.h"

#define PA8      8u
#define TWO      (3u << (2 * PA8))
#define DMA_SPIN 10000u
#define FILTER   5u /* 16 clocks: 190 ns */

static struct {
    bool on;
    uint32_t n, moder, pupdr, ospeedr, afr, ahb1, apb2;
} c;

void plat_nsc_capture(uint16_t *at, uint32_t n)
{
    plat_nsc_stop();
    c.on = true;
    c.n = n;
    c.moder = GPIOA->MODER & TWO;
    c.pupdr = GPIOA->PUPDR & TWO;
    c.ospeedr = GPIOA->OSPEEDR & TWO;
    c.afr = GPIOA->AFR[1] & 0xFu;
    c.ahb1 = RCC->AHB1ENR & RCC_AHB1ENR_DMA2EN;
    c.apb2 = RCC->APB2ENR & RCC_APB2ENR_TIM1EN;
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
    RCC->APB2ENR |= RCC_APB2ENR_TIM1EN;
    (void)RCC->APB2ENR;
    GPIOA->AFR[1] = (GPIOA->AFR[1] & ~0xFu) | 1u;
    pin_setup(GPIOA, PA8, PIN_AF, PULL_UP, 0);

    DMA2_Stream1->CR = 0;
    for (uint32_t i = 0; i < DMA_SPIN && (DMA2_Stream1->CR & DMA_SxCR_EN); i++) {
    }
    DMA2->LIFCR = 0x3Du << 6; /* stream 1 flags */
    DMA2_Stream1->PAR = (uint32_t)&TIM1->CCR1;
    DMA2_Stream1->M0AR = (uint32_t)at;
    DMA2_Stream1->NDTR = n;
    DMA2_Stream1->CR = (6u << DMA_SxCR_CHSEL_Pos) | DMA_SxCR_MSIZE_0 | DMA_SxCR_PSIZE_0 | DMA_SxCR_MINC;
    DMA2_Stream1->CR |= DMA_SxCR_EN;

    TIM1->CR1 = 0;
    TIM1->CCER = 0;
    TIM1->PSC = 0;
    TIM1->ARR = 0xFFFF;
    TIM1->CCMR1 = TIM_CCMR1_CC1S_0 | (FILTER << TIM_CCMR1_IC1F_Pos);
    TIM1->CCER = TIM_CCER_CC1E | TIM_CCER_CC1P | TIM_CCER_CC1NP; /* both edges */
    TIM1->EGR = TIM_EGR_UG;
    TIM1->SR = 0;
    TIM1->DIER = TIM_DIER_CC1DE;
    TIM1->CR1 = TIM_CR1_CEN;
}

uint32_t plat_nsc_captured(void)
{
    return c.on ? c.n - DMA2_Stream1->NDTR : 0;
}

void plat_nsc_stop(void)
{
    if (!c.on)
        return;
    c.on = false;
    TIM1->DIER = 0;
    TIM1->CR1 = 0;
    TIM1->CCER = 0;
    TIM1->CCMR1 = 0;
    DMA2_Stream1->CR = 0;
    GPIOA->MODER = (GPIOA->MODER & ~TWO) | c.moder;
    GPIOA->PUPDR = (GPIOA->PUPDR & ~TWO) | c.pupdr;
    GPIOA->OSPEEDR = (GPIOA->OSPEEDR & ~TWO) | c.ospeedr;
    GPIOA->AFR[1] = (GPIOA->AFR[1] & ~0xFu) | c.afr;
    if (!c.apb2)
        RCC->APB2ENR &= ~RCC_APB2ENR_TIM1EN;
    if (!c.ahb1)
        RCC->AHB1ENR &= ~RCC_AHB1ENR_DMA2EN;
}
