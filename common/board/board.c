/* SPDX-License-Identifier: MIT */
/* Pins, keys and power. Wiring: docs/spec/board.md. PA13 and PA14 are never touched. */
#include "board.h"

#include "board_hw.h"
#include "system.h"

#define SETTLE_US        100u  /* a rising key line needs it */
#define KEY_ROUNDS       5u
#define KEY_GAP_MS       3u    /* rounds span more than 10 ms of bounce */
#define OFF_HOLD_MS      1000u
#define BOUNCE_MS        200u
#define RELEASE_LIMIT_MS 30000u

void delay_us(uint32_t us)
{
    uint32_t start, cycles = us * (SystemCoreClock / 1000000u);

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    start = DWT->CYCCNT;
    /* a debugger detaching can stop the counter; a round is over one cycle, so n never ends it early */
    for (uint32_t n = 0; n < cycles && DWT->CYCCNT - start < cycles; n++) {
    }
}

void delay_ms(uint32_t ms)
{
    while (ms--)
        delay_us(1000);
}

static void out(GPIO_TypeDef *p, uint32_t n, bool high, uint32_t speed)
{
    pin_write(p, n, high); /* level first: no glitch */
    pin_setup(p, n, PIN_OUT, PULL_NONE, speed);
}

void board_init(void)
{
    static const uint8_t pc_keys[] = {3, 13, 14, 15};

    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN | RCC_AHB1ENR_GPIOCEN | RCC_AHB1ENR_GPIODEN;
    (void)RCC->AHB1ENR;

    /* chip selects high before any bus clock */
    out(PIN_FLASH_CS, true, 2);
    out(PIN_PANEL_CS, true, 2);
    out(GPIOB, 10, true, 0); /* card reader 1 */
    out(GPIOA, 2, true, 0);  /* card reader 2 */
    /* readers powered down */
    out(GPIOB, 2, false, 0);
    out(GPIOA, 3, false, 0);

    out(PIN_BACKLIGHT, false, 0);
    out(PIN_PANEL_DC, false, 2);
    out(PIN_PANEL_RESET, true, 0);
    out(PIN_PANEL_POWER, false, 0);
    out(GPIOA, 4, true, 0);   /* purpose unknown; high while running */
    out(GPIOC, 0, false, 0);  /* buzzer */
    out(GPIOB, 12, false, 0); /* LED */

    /* 125 kHz: no field */
    out(GPIOB, 3, false, 0);
    out(GPIOB, 8, false, 0);
    out(GPIOA, 15, false, 0);
    out(GPIOC, 10, false, 0);
    out(GPIOC, 11, false, 0);
    out(GPIOC, 12, false, 0);
    out(GPIOD, 2, false, 0);

    pin_setup(PIN_RED_BUTTON, PIN_IN, PULL_DOWN, 0);

    /* keypad: open drain with pull-up, all released */
    for (uint32_t i = 0; i < sizeof pc_keys; i++) {
        GPIOC->OTYPER |= 1u << pc_keys[i];
        pin_write(GPIOC, pc_keys[i], true);
        pin_setup(GPIOC, pc_keys[i], PIN_OUT, PULL_UP, 0);
    }

    delay_ms(20); /* supplies and chips */
    spi_init();
    flash_chip_init();
}

/* A key only if its line is high while nothing is pulled and low with its partner pulled low,
 * every time. A stuck line is not a key. */
static bool key_held(uint32_t drive, uint32_t sense)
{
    for (uint32_t i = 0; i < KEY_ROUNDS; i++) {
        delay_us(SETTLE_US);
        if (!pin_read(GPIOC, sense))
            return false;
        pin_write(GPIOC, drive, false);
        delay_us(SETTLE_US);
        bool low = !pin_read(GPIOC, sense);
        pin_write(GPIOC, drive, true);
        if (!low)
            return false;
        delay_ms(KEY_GAP_MS);
    }
    return true;
}

bool board_recovery_keys(void)
{
    return key_held(15, 3)     /* OTHER */
           || key_held(3, 14); /* BACK */
}

void board_standby(void)
{
    /* a pending interrupt would end the WFI at once */
    SysTick->CTRL = 0;
    for (int i = 0; i < 3; i++) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;

    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    PWR->CSR |= PWR_CSR_EWUP; /* PA0 wakes */
    PWR->CR |= PWR_CR_CWUF | PWR_CR_CSBF;
    PWR->CR |= PWR_CR_PDDS;
    SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
    __DSB();
    __WFI();
    SCB->SCR &= ~SCB_SCR_SLEEPDEEP_Msk; /* still here: it did not switch off */
    PWR->CR &= ~PWR_CR_PDDS;
}

void board_off(void)
{
    pin_write(GPIOC, 0, false); /* buzzer */
    panel_off();
    flash_chip_sleep();
    pin_write(GPIOA, 4, false);
    /* a button still held would wake it at once */
    for (uint32_t t = 0; t < RELEASE_LIMIT_MS && pin_read(PIN_RED_BUTTON); t += 10) {
        watchdog_feed();
        delay_ms(10);
    }
    watchdog_feed();
    delay_ms(BOUNCE_MS);
    board_standby();
    NVIC_SystemReset();
}

void board_poll(void)
{
    static bool released;
    static uint32_t since;

    if (!pin_read(PIN_RED_BUTTON)) {
        released = true; /* the press that switched it on does not count */
        since = 0;
    } else if (released) {
        if (!since)
            since = millis() | 1;
        else if (millis() - since > OFF_HOLD_MS)
            board_off();
    }
}

bool board_usb_vbus_sense(void)
{
    return false; /* PA9 only says that a cable is there */
}

void board_release(void)
{
    pin_write(PIN_BACKLIGHT, false);
    spi_wait_idle();
    SPI1->CR1 = 0;
    DWT->CTRL &= ~DWT_CTRL_CYCCNTENA_Msk;
}

uint32_t board_keep_ahb1(void)
{
    return 0; /* no pin holds the power on */
}
