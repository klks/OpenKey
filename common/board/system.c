/* SPDX-License-Identifier: MIT */
#include "system.h"

#define HSE_TIMEOUT 200000u /* loops, far beyond a crystal's start time */
#define SPIN        100000u
#define LSI_SPIN    1000000u /* the watchdog registers update on the slow clock */

static void wait_for(const volatile uint32_t *reg, uint32_t mask, uint32_t value)
{
    for (uint32_t n = 0; n < SPIN && (*reg & mask) != value; n++) {
    }
}

uint32_t SystemCoreClock = 16000000u;

static volatile uint32_t ticks;

void SysTick_Handler(void)
{
    ticks++;
}

uint32_t millis(void)
{
    return ticks;
}

uint32_t tusb_time_millis_api(void)
{
    return ticks;
}

void tick_init(void)
{
    SysTick_Config(SystemCoreClock / 1000u);
}

void clock_init(void)
{
    uint32_t src, m, n;

    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    PWR->CR = (PWR->CR & ~PWR_CR_VOS) | PWR_CR_VOS_1; /* scale 2: up to 84 MHz */

    RCC->CR |= RCC_CR_HSEON;
    for (n = 0; n < HSE_TIMEOUT && !(RCC->CR & RCC_CR_HSERDY); n++) {
    }
    if (RCC->CR & RCC_CR_HSERDY) {
        src = RCC_PLLCFGR_PLLSRC_HSE;
        m = 8; /* 8 MHz / 8 */
    } else {
        src = 0; /* HSI: the app still starts, USB cannot work */
        m = 16;
    }

    /* 1 MHz * 336; /4 = 84 MHz, /7 = 48 MHz. With HSE: 0x07415408 */
    RCC->PLLCFGR = src | (m << RCC_PLLCFGR_PLLM_Pos) | (336u << RCC_PLLCFGR_PLLN_Pos) |
                   (1u << RCC_PLLCFGR_PLLP_Pos) | (7u << RCC_PLLCFGR_PLLQ_Pos);
    RCC->CR |= RCC_CR_PLLON;
    wait_for(&RCC->CR, RCC_CR_PLLRDY, RCC_CR_PLLRDY);
    if (!(RCC->CR & RCC_CR_PLLRDY))
        return; /* stay on HSI */

    FLASH->ACR = FLASH_ACR_LATENCY_2WS | FLASH_ACR_PRFTEN | FLASH_ACR_ICEN | FLASH_ACR_DCEN;
    wait_for(&FLASH->ACR, FLASH_ACR_LATENCY, FLASH_ACR_LATENCY_2WS);
    RCC->CFGR = RCC_CFGR_PPRE1_DIV2; /* APB1 max 42 MHz */
    RCC->CFGR |= RCC_CFGR_SW_PLL;
    wait_for(&RCC->CFGR, RCC_CFGR_SWS, RCC_CFGR_SWS_PLL);
    SystemCoreClock = 84000000u;
}

void clock_reset(void)
{
    RCC->CR |= RCC_CR_HSION;
    wait_for(&RCC->CR, RCC_CR_HSIRDY, RCC_CR_HSIRDY);
    RCC->CFGR = 0;
    wait_for(&RCC->CFGR, RCC_CFGR_SWS, 0);
    RCC->CR &= ~(RCC_CR_PLLON | RCC_CR_HSEON | RCC_CR_CSSON);
    wait_for(&RCC->CR, RCC_CR_PLLRDY, 0);
    RCC->PLLCFGR = 0x24003010u; /* reset value */
    RCC->CIR = 0;
    FLASH->ACR = 0;
    SystemCoreClock = 16000000u;
}

void watchdog_start(uint32_t reload)
{
    DBGMCU->APB1FZ |= DBGMCU_APB1_FZ_DBG_IWDG_STOP; /* a halted CPU is not reset */
    IWDG->KR = 0xCCCC;
    IWDG->KR = 0x5555;
    IWDG->PR = 6; /* /256 */
    IWDG->RLR = reload;
    for (uint32_t n = 0; n < LSI_SPIN && (IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)); n++) {
    }
    IWDG->KR = 0xAAAA;
}

void watchdog_feed(void)
{
    IWDG->KR = 0xAAAA;
}

void usb_hw_init(void)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
    (void)RCC->AHB1ENR;
    /* PA11 DM, PA12 DP: alternate function 10, fastest. Only these bits change. */
    GPIOA->AFR[1] = (GPIOA->AFR[1] & ~((0xFu << 12) | (0xFu << 16))) | (10u << 12) | (10u << 16);
    GPIOA->OSPEEDR |= (3u << 22) | (3u << 24);
    GPIOA->MODER = (GPIOA->MODER & ~((3u << 22) | (3u << 24))) | (2u << 22) | (2u << 24);
    RCC->AHB2ENR |= RCC_AHB2ENR_OTGFSEN;
    (void)RCC->AHB2ENR;
}

void usb_serial(char out[25])
{
    const uint32_t *uid = (const uint32_t *)UID_BASE;

    for (int i = 0; i < 24; i++)
        out[i] = "0123456789ABCDEF"[(uid[i / 8] >> (28 - 4 * (i % 8))) & 15];
    out[24] = 0;
}

void backup_enable(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    (void)RCC->APB1ENR;
    PWR->CR |= PWR_CR_DBP;
}
