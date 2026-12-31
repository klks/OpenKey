/* SPDX-License-Identifier: MIT */
#include "hw.h"

#include "board.h"
#include "board_hw.h"
#include "buzzer_hw.h"
#include "input.h"
#include "ok_layout.h"
#include "ok_spi.h"
#include "plat.h"
#include "sound.h"
#include "system.h"
#include "test_hw.h"
#include "tusb.h"

#define SETTLE_US        100u /* a rising key line needs it */
#define BATTERY_EVERY_MS 2000u
#define BATTERY_SAMPLES  5u
#define VREFINT_MV       1210u
#define ADC_SPIN         100000u
#define STACK_FILL       0xC0DEC0DEu
#define PWM_PERIOD       840u /* 84 MHz / 840 = 100 kHz */

extern uint32_t _ebss, _estack;

extern const ok_image_header_t app_header;

static uint32_t battery_mv, battery_at, lit_percent;
static bool hung, battery_read;

/* ---- keys ---- */

#define LINES 4u
static const uint8_t line_pin[LINES] = {3, 13, 14, 15}; /* PC */

/* key[pulled low][reads low] */
static const int8_t matrix[LINES][LINES] = {
    /* sense: PC3, PC13, PC14, PC15 */
    {-1, K_LEFT, K_BACK, K_EDIT},          /* PC3 low */
    {K_DETECT, -1, K_C, K_READ},           /* PC13 low */
    {K_SIMULATE, K_UP, -1, K_WRITE},       /* PC14 low */
    {K_OTHER, K_OK, K_DOWN, -1},           /* PC15 low */
};

static uint32_t lows(void)
{
    uint32_t m = 0;

    for (uint32_t i = 0; i < LINES; i++) {
        if (!pin_read(GPIOC, line_pin[i]))
            m |= 1u << i;
    }
    return m;
}

uint32_t hw_keys(void)
{
    uint32_t keys = 0;

    delay_us(SETTLE_US);
    uint32_t idle = lows(); /* low with nothing pulled: RIGHT on PC13, else a stuck line */
    if (idle & (1u << 1))
        keys |= 1u << K_RIGHT;
    for (uint32_t d = 0; d < LINES; d++) {
        pin_write(GPIOC, line_pin[d], false);
        delay_us(SETTLE_US);
        uint32_t m = lows() & ~idle;
        pin_write(GPIOC, line_pin[d], true);
        delay_us(SETTLE_US);
        for (uint32_t s = 0; s < LINES; s++) {
            if (s != d && (m & (1u << s)))
                keys |= 1u << matrix[d][s];
        }
    }
    if (pin_read(PIN_RED_BUTTON))
        keys |= 1u << K_POWER;
    return keys;
}

/* ---- battery ---- */

static uint32_t convert(uint32_t channel)
{
    ADC1->SQR3 = channel;
    ADC1->SR = 0;
    ADC1->CR2 |= ADC_CR2_SWSTART;
    for (uint32_t n = 0; n < ADC_SPIN && !(ADC1->SR & ADC_SR_EOC); n++) {
    }
    return (ADC1->SR & ADC_SR_EOC) ? ADC1->DR : 0;
}

static uint32_t average(uint32_t channel)
{
    uint32_t sum = 0;

    convert(channel); /* the first one is thrown away */
    for (uint32_t i = 0; i < BATTERY_SAMPLES; i++) {
        delay_ms(1);
        sum += convert(channel);
    }
    return sum / BATTERY_SAMPLES;
}

/* mV = pin * 2 (divider), with the supply taken from VREFINT */
static void measure(void)
{
    uint32_t ref = average(17), pin = average(12);

    battery_mv = ref ? pin * VREFINT_MV * 2u / ref : 0;
}

uint32_t plat_supply_mv(void)
{
    uint32_t ref = average(17);

    return ref ? VREFINT_MV * 4095u / ref : 0;
}

/* ---- backlight ---- */

/* PA1 as TIM5_CH2 while lit; off it is a plain low output, which board_off() relies on */
static void backlight_init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_TIM5EN;
    (void)RCC->APB1ENR;
    TIM5->ARR = PWM_PERIOD - 1;
    TIM5->CCMR1 = TIM_CCMR1_OC2M_2 | TIM_CCMR1_OC2M_1 | TIM_CCMR1_OC2PE; /* PWM mode 1 */
    TIM5->CCER = TIM_CCER_CC2E;
    TIM5->EGR = TIM_EGR_UG;
    TIM5->CR1 = TIM_CR1_ARPE | TIM_CR1_CEN;
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~(0xFu << 4)) | (2u << 4);
}

void hw_backlight(uint32_t percent)
{
    if (percent == lit_percent)
        return;
    lit_percent = percent;
    if (percent) {
        TIM5->CCR2 = percent * PWM_PERIOD / 100u;
        pin_setup(PIN_BACKLIGHT, PIN_AF, PULL_NONE, 0);
    } else {
        pin_write(PIN_BACKLIGHT, false);
        pin_setup(PIN_BACKLIGHT, PIN_OUT, PULL_NONE, 0);
    }
}

void hw_init(void)
{
    pin_setup(GPIOA, 9, PIN_IN, PULL_DOWN, 0); /* USB cable */
    GPIOC->MODER |= 3u << 4;                   /* PC2 analog */
    RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;
    (void)RCC->APB2ENR;
    ADC->CCR = ADC_CCR_ADCPRE_0 | ADC_CCR_TSVREFE; /* 84 MHz / 4 */
    ADC1->SMPR1 = (7u << ADC_SMPR1_SMP12_Pos) | (7u << ADC_SMPR1_SMP17_Pos);
    ADC1->CR2 = ADC_CR2_ADON;
    delay_us(20);
    backlight_init();
    buzzer_init();
}

void hw_step(uint32_t now)
{
    if (battery_read && now - battery_at < BATTERY_EVERY_MS)
        return;
    battery_at = now;
    battery_read = true;
    if (!plat_usb_power()) /* the pin shows the charger otherwise */
        measure();
    else
        battery_mv = 0;
}

/* ---- the rest of plat.h ---- */

uint32_t plat_millis(void)
{
    return millis();
}

bool plat_usb_power(void)
{
    return pin_read(GPIOA, 9);
}

uint32_t plat_battery_mv(void)
{
    if (!battery_mv && !plat_usb_power())
        measure(); /* the cable just went */
    return battery_mv;
}

const char *plat_reset_reason(void)
{
    uint32_t csr = RTC->BKP1R; /* kept by the bootloader */

    if (csr & RCC_CSR_PORRSTF)
        return "power-on";
    if (csr & (RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF))
        return "watchdog";
    if (csr & RCC_CSR_SFTRSTF)
        return "restart";
    if (csr & RCC_CSR_LPWRRSTF)
        return "low-power";
    if (csr & RCC_CSR_BORRSTF)
        return "brown-out";
    if (csr & RCC_CSR_PINRSTF)
        return "reset pin";
    return "wake-up";
}

uint32_t plat_chip_id(void)
{
    return DBGMCU->IDCODE;
}

const char *plat_serial(void)
{
    static char serial[25];

    usb_serial(serial);
    return serial;
}

uint32_t plat_version(void)
{
    return *(const volatile uint32_t *)&app_header.version;
}

uint32_t plat_build_time(void)
{
    return *(const volatile uint32_t *)&app_header.build_time;
}

void plat_app_header(ok_image_header_t *h)
{
    const volatile uint32_t *from = (const volatile uint32_t *)&app_header;
    uint32_t *to = (uint32_t *)h;

    for (uint32_t i = 0; i < sizeof *h / 4; i++)
        to[i] = from[i];
}

void hw_stack_paint(void)
{
    for (uint32_t *p = &_ebss; p < (uint32_t *)__get_MSP() - 16; p++)
        *p = STACK_FILL;
}

void plat_stack(uint32_t *now, uint32_t *worst)
{
    const uint32_t *p = &_ebss;

    while (p < &_estack && *p == STACK_FILL)
        p++;
    *now = (uint32_t)&_estack - __get_MSP();
    *worst = (uint32_t)((const char *)&_estack - (const char *)p);
}

static void leave(void)
{
    plat_tone_stop();
    tud_disconnect();
    for (uint32_t t = millis(); millis() - t < 100;) {
    }
}

void plat_reboot(void)
{
    leave();
    NVIC_SystemReset();
}

void plat_recovery(void)
{
    backup_enable();
    RTC->BKP0R = OK_RECOVERY_REQUEST;
    plat_reboot();
}

void plat_off(void)
{
    leave();
    hw_backlight(0);
    board_off();
    NVIC_SystemReset(); /* it did not switch off */
}

void plat_hang(void)
{
    hung = true;
}

bool hw_hung(void)
{
    return hung;
}

bool hw_flash_ok(void)
{
    uint8_t b;

    return ok_spi_read(0, &b, 1);
}
