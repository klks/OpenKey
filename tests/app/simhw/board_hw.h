/* SPDX-License-Identifier: MIT */
/* In place of common/board for app/src/hw/rf_hw.c on the PC: registers as plain memory. */
#ifndef OK_SIMHW_BOARD_HW_H
#define OK_SIMHW_BOARD_HW_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t MODER, OSPEEDR, PUPDR, IDR, ODR, AFR[2];
} GPIO_TypeDef;
typedef struct {
    volatile uint32_t CR1, DIER, SR, EGR, CCMR1, CCMR2, CCER, CNT, PSC, ARR, CCR1, CCR2, CCR3, CCR4;
} TIM_TypeDef;
typedef struct {
    volatile uint32_t CR1, SR, DR;
} SPI_TypeDef;
typedef struct {
    uint32_t APB1ENR;
} RCC_TypeDef;

extern GPIO_TypeDef fake_gpio[4];
extern TIM_TypeDef fake_tim3, fake_tim4;
extern uint32_t fake_tim3_latched; /* ARR as an update by EGR took it over */

static inline TIM_TypeDef *fake_tim3_use(void)
{
    if (fake_tim3.EGR & 1u) {
        fake_tim3_latched = fake_tim3.ARR;
        fake_tim3.EGR = 0;
    }
    return &fake_tim3;
}
extern SPI_TypeDef fake_spi2;
extern RCC_TypeDef fake_rcc;

#define GPIOA (&fake_gpio[0])
#define GPIOB (&fake_gpio[1])
#define GPIOC (&fake_gpio[2])
#define GPIOD (&fake_gpio[3])
#define TIM3  fake_tim3_use()
#define TIM4  (&fake_tim4)
#define SPI2  (&fake_spi2)
#define RCC   (&fake_rcc)

#define RCC_APB1ENR_TIM3EN  (1u << 1)
#define RCC_APB1ENR_TIM4EN  (1u << 2)
#define RCC_APB1ENR_SPI2EN  (1u << 14)
#define SPI_CR1_MSTR        (1u << 2)
#define SPI_CR1_BR_Pos      3
#define SPI_CR1_SPE         (1u << 6)
#define SPI_CR1_SSI         (1u << 8)
#define SPI_CR1_SSM         (1u << 9)
#define SPI_SR_RXNE         (1u << 0)
#define SPI_SR_TXE          (1u << 1)
#define SPI_SR_BSY          (1u << 7)
#define TIM_CR1_CEN         (1u << 0)
#define TIM_CR1_ARPE        (1u << 7)
#define TIM_DIER_UIE        (1u << 0)
#define TIM_DIER_CC1IE      (1u << 1)
#define TIM_DIER_CC2IE      (1u << 2)
#define TIM_SR_UIF          (1u << 0)
#define TIM_SR_CC1IF        (1u << 1)
#define TIM_SR_CC2IF        (1u << 2)
#define TIM_SR_CC2OF        (1u << 10)
#define TIM_EGR_UG          (1u << 0)
#define TIM_CCMR1_OC1M_Pos  4
#define TIM_CCMR1_CC2S_0    (1u << 8)
#define TIM_CCMR1_IC2F_Pos  12
#define TIM_CCMR2_OC3PE     (1u << 3)
#define TIM_CCMR2_OC3M_1    (1u << 5)
#define TIM_CCMR2_OC3M_2    (1u << 6)
#define TIM_CCER_CC1E       (1u << 0)
#define TIM_CCER_CC2E       (1u << 4)
#define TIM_CCER_CC2P       (1u << 5)
#define TIM_CCER_CC2NP      (1u << 7)
#define TIM_CCER_CC3E       (1u << 8)
#define TIM_CCER_CC4E       (1u << 12)
#define TIM_CCMR2_OC4M_Pos  12
#define TIM_DIER_CC4IE      (1u << 4)
#define TIM_SR_CC4IF        (1u << 4)

typedef enum { TIM3_IRQn = 29, OTG_FS_IRQn = 67 } IRQn_Type;
extern bool fake_tim3_enabled;
extern int fake_tim3_priority;

static inline void NVIC_EnableIRQ(IRQn_Type n) { if (n == TIM3_IRQn) fake_tim3_enabled = true; }
static inline void NVIC_DisableIRQ(IRQn_Type n) { if (n == TIM3_IRQn) fake_tim3_enabled = false; }
static inline void NVIC_ClearPendingIRQ(IRQn_Type n) { (void)n; }
static inline void NVIC_SetPriority(IRQn_Type n, int p) { if (n == TIM3_IRQn) fake_tim3_priority = p; }

typedef enum { PIN_IN, PIN_OUT, PIN_AF } pin_mode_t;
typedef enum { PULL_NONE, PULL_UP, PULL_DOWN } pin_pull_t;

/* the test sees every change of a pin's use */
void pin_setup(GPIO_TypeDef *p, uint32_t n, pin_mode_t mode, pin_pull_t pull, uint32_t speed);

/* the test sees every write, before it takes effect */
void pin_wrote(GPIO_TypeDef *p, uint32_t n, bool high);

static inline void pin_write(GPIO_TypeDef *p, uint32_t n, bool high)
{
    pin_wrote(p, n, high);
    p->ODR = high ? p->ODR | 1u << n : p->ODR & ~(1u << n);
}

static inline bool pin_read(GPIO_TypeDef *p, uint32_t n)
{
    return p->IDR >> n & 1u;
}

#endif
