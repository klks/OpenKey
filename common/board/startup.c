/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <string.h>

#include "stm32f4xx.h"

extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss, _estack;
int main(void);

void Reset_Handler(void)
{
    memcpy(&_sdata, &_sidata, (size_t)((char *)&_edata - (char *)&_sdata));
    memset(&_sbss, 0, (size_t)((char *)&_ebss - (char *)&_sbss));
    main();
    NVIC_SystemReset();
}

static void Default_Handler(void)
{
    NVIC_SystemReset();
}

#define DEFAULT __attribute__((weak, alias("Default_Handler")))
void SysTick_Handler(void) DEFAULT;
void OTG_FS_IRQHandler(void) DEFAULT;
void TIM3_IRQHandler(void) DEFAULT;
void TIM2_IRQHandler(void) DEFAULT;

#pragma GCC diagnostic ignored "-Woverride-init"

__attribute__((section(".isr_vector"), used))
static const uintptr_t vectors[16 + 85] = {
    [0] = (uintptr_t)&_estack,
    [1] = (uintptr_t)Reset_Handler,
    [2 ... 16 + 84] = (uintptr_t)Default_Handler,
    [15] = (uintptr_t)SysTick_Handler,
    [16 + OTG_FS_IRQn] = (uintptr_t)OTG_FS_IRQHandler,
    [16 + TIM2_IRQn] = (uintptr_t)TIM2_IRQHandler,
    [16 + TIM3_IRQn] = (uintptr_t)TIM3_IRQHandler,
};
