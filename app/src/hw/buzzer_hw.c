/* SPDX-License-Identifier: MIT */
/* The buzzer on PC0, a pin without a timer output: TIM2 and its interrupt make the square wave. */
#include "buzzer_hw.h"

#include "board_hw.h"
#include "sound.h"

#define PRIORITY 2u /* below the 125 kHz capture (0) and USB (1) */

void buzzer_init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
    (void)RCC->APB1ENR;
    TIM2->PSC = 83; /* 1 us */
    NVIC_SetPriority(TIM2_IRQn, PRIORITY);
    NVIC_EnableIRQ(TIM2_IRQn);
}

static void quiet(void)
{
    TIM2->DIER = 0;
    TIM2->CR1 = 0;
    pin_write(GPIOC, 0, false);
}

/* the pin, and the time until the next change */
static bool next(void)
{
    bool high;
    uint32_t us = sound_tick(&high);

    pin_write(GPIOC, 0, high);
    if (us)
        TIM2->ARR = us - 1;
    return us;
}

void TIM2_IRQHandler(void)
{
    TIM2->SR = 0;
    if (!next())
        quiet();
}

void plat_tone_start(void)
{
    quiet();
    TIM2->EGR = TIM_EGR_UG; /* loads the prescaler */
    if (!next())
        return;
    TIM2->SR = 0;
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    TIM2->DIER = TIM_DIER_UIE;
    TIM2->CR1 = TIM_CR1_CEN;
}

void plat_tone_stop(void)
{
    quiet();
    TIM2->SR = 0;
    NVIC_ClearPendingIRQ(TIM2_IRQn);
}

bool plat_tone_running(void)
{
    return TIM2->CR1 & TIM_CR1_CEN;
}
