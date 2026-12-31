/* SPDX-License-Identifier: MIT */
#include "board.h"
#include "boot.h"
#include "ok_layout.h"
#include "recovery.h"
#include "system.h"

/* Everything back to reset state, then into the app. */
static void __attribute__((noreturn)) start_app(void)
{
    const uint32_t *vec = (const uint32_t *)OK_APP_BASE;
    uint32_t sp = vec[0], entry = vec[1];
    uint32_t keep = board_keep_ahb1();

    __disable_irq();
    SysTick->CTRL = 0;
    SysTick->VAL = 0;
    for (int i = 0; i < 3; i++) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;
    board_release();
    clock_reset();

    RCC->AHB1RSTR = (RCC_AHB1RSTR_GPIOARST | RCC_AHB1RSTR_GPIOBRST | RCC_AHB1RSTR_GPIOCRST |
                     RCC_AHB1RSTR_GPIODRST | RCC_AHB1RSTR_GPIOERST | RCC_AHB1RSTR_GPIOHRST |
                     RCC_AHB1RSTR_CRCRST | RCC_AHB1RSTR_DMA1RST | RCC_AHB1RSTR_DMA2RST) & ~keep;
    RCC->AHB2RSTR = RCC_AHB2RSTR_OTGFSRST;
    RCC->APB1RSTR = RCC_APB1RSTR_TIM2RST | RCC_APB1RSTR_TIM3RST | RCC_APB1RSTR_TIM4RST |
                    RCC_APB1RSTR_TIM5RST | RCC_APB1RSTR_WWDGRST | RCC_APB1RSTR_SPI2RST |
                    RCC_APB1RSTR_SPI3RST | RCC_APB1RSTR_USART2RST | RCC_APB1RSTR_I2C1RST |
                    RCC_APB1RSTR_I2C2RST | RCC_APB1RSTR_I2C3RST | RCC_APB1RSTR_PWRRST;
    RCC->APB2RSTR = RCC_APB2RSTR_TIM1RST | RCC_APB2RSTR_USART1RST | RCC_APB2RSTR_USART6RST |
                    RCC_APB2RSTR_ADCRST | RCC_APB2RSTR_SDIORST | RCC_APB2RSTR_SPI1RST |
                    RCC_APB2RSTR_SPI4RST | RCC_APB2RSTR_SYSCFGRST | RCC_APB2RSTR_TIM9RST |
                    RCC_APB2RSTR_TIM10RST | RCC_APB2RSTR_TIM11RST;
    RCC->AHB1RSTR = 0;
    RCC->AHB2RSTR = 0;
    RCC->APB1RSTR = 0;
    RCC->APB2RSTR = 0;
    RCC->AHB1ENR = keep;
    RCC->AHB2ENR = 0;
    RCC->APB1ENR = 0;
    RCC->APB2ENR = 0;

    SCB->VTOR = OK_APP_BASE;
    __DSB();
    __ISB();
    __set_CONTROL(0);
    __ISB();
    __asm volatile("msr msp, %0\n"
                   "cpsie i\n"
                   "bx %1\n" : : "r"(sp), "r"(entry));
    __builtin_unreachable();
}

int main(void)
{
    /* 1. first of all: a watchdog woke a switched-off unit */
    uint32_t csr = RCC->CSR;
    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    bool was_off = (csr & RCC_CSR_IWDGRSTF) && (PWR->CSR & PWR_CSR_SBF);
    RCC->CSR |= RCC_CSR_RMVF;
    if (was_off)
        board_standby();
    PWR->CR |= PWR_CR_CSBF; /* left set, a later watchdog reset would look like "was off" */

    ok_boot_in_t in = {0};
    backup_enable();
    in.recovery_asked = RTC->BKP0R == OK_RECOVERY_REQUEST;
    RTC->BKP0R = 0;
    RTC->BKP1R = csr;

    board_init();
    if (board_recovery_keys())
        in.recovery_asked = true;

    clock_init();

    ok_boot_action_t action = ok_boot_run(&in);
    if (action == OK_BOOT_RECOVERY)
        recovery_run();
    watchdog_start(WATCHDOG_APP_RELOAD); /* every app must feed it */
    start_app();
}
