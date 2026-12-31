/* SPDX-License-Identifier: MIT */
/* Wiring: docs/spec/board.md, lf_125k.md section 7. The capture is the hardware test's. */
#include "freq_hw.h"

#include "board_hw.h"
#include "test_hw.h"

#define PC1_CHANNEL 11u
#define SAMPLE_480  7u
#define ADC_SPIN    100000u
#define U8_SAMPLES  200u

/* PA15, PC10, PC11, PC12, PD2 */
static void tune(uint32_t bits)
{
    pin_write(GPIOA, 15, bits & 1);
    pin_write(GPIOC, 10, bits & 2);
    pin_write(GPIOC, 11, bits & 4);
    pin_write(GPIOC, 12, bits & 8);
    pin_write(GPIOD, 2, bits & 16);
}

void freq_hw_adc(bool on)
{
    if (on) {
        GPIOC->MODER |= 3u << 2; /* PC1 analog */
        ADC1->SMPR1 |= SAMPLE_480 << ADC_SMPR1_SMP11_Pos;
    } else {
        ADC1->SMPR1 &= ~ADC_SMPR1_SMP11;
        GPIOC->MODER &= ~(3u << 2);
    }
}

void freq_hw_open(void)
{
    plat_u8_pins(true);
    pin_write(GPIOB, 3, false);
    pin_write(GPIOB, 4, true);
    freq_hw_adc(true);
}

void freq_hw_close(void)
{
    freq_hw_adc(false);
    tune(0);
    pin_write(GPIOB, 4, false);
    plat_u8_pins(false);
}

void freq_hw_tune(uint32_t setting)
{
    /* 125, 175, 250, 300, 375, 500 kHz */
    static const uint8_t bits[] = {31, 1 | 16, 2, 4 | 8, 4, 8};

    tune(bits[setting]);
}

uint32_t freq_hw_level(void)
{
    ADC1->SQR3 = PC1_CHANNEL;
    ADC1->SR = 0;
    ADC1->CR2 |= ADC_CR2_SWSTART;
    for (uint32_t n = 0; n < ADC_SPIN && !(ADC1->SR & ADC_SR_EOC); n++) {
    }
    return (ADC1->SR & ADC_SR_EOC) ? ADC1->DR : 0;
}

bool freq_hw_u8_low(void)
{
    uint32_t pc8, pa10;

    plat_u8_sample(U8_SAMPLES, &pc8, &pa10);
    return pc8 < U8_SAMPLES || pa10 < U8_SAMPLES;
}

void freq_hw_capture_start(uint16_t at[64])
{
    plat_capture_start(at);
}

bool freq_hw_capture_done(void)
{
    return plat_capture_done();
}

void freq_hw_capture_stop(void)
{
    plat_capture_stop();
}
