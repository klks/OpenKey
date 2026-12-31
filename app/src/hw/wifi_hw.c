/* SPDX-License-Identifier: MIT */
/* USART1 with DMA2 stream 2 into a ring, and PA14. Wiring: docs/spec/board.md */
#include "wifi_hw.h"

#include "board_hw.h"

#define WIFI_BAUD 115200u
#define UART_SPIN 100000u

static uint8_t *rx;
static uint32_t rx_size, rx_at;
static bool dma_was_on;

void plat_wifi_open(uint8_t *ring, uint32_t size)
{
    rx = ring;
    rx_size = size;
    rx_at = 0;
    dma_was_on = RCC->AHB1ENR & RCC_AHB1ENR_DMA2EN;
    RCC->APB2ENR |= RCC_APB2ENR_USART1EN;
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
    (void)RCC->AHB1ENR;
    DMA2_Stream2->CR = 0;
    for (uint32_t n = 0; n < UART_SPIN && (DMA2_Stream2->CR & DMA_SxCR_EN); n++) {
    }
    DMA2->LIFCR = 0x3Du << 16; /* stream 2 flags */
    DMA2_Stream2->PAR = (uint32_t)&USART1->DR;
    DMA2_Stream2->M0AR = (uint32_t)rx;
    DMA2_Stream2->NDTR = size;
    /* channel 4, bytes, memory up, round */
    DMA2_Stream2->CR = (4u << DMA_SxCR_CHSEL_Pos) | DMA_SxCR_MINC | DMA_SxCR_CIRC;
    DMA2_Stream2->CR |= DMA_SxCR_EN;
    GPIOB->AFR[0] = (GPIOB->AFR[0] & ~0xFF000000u) | 0x77000000u; /* PB6, PB7 AF7 */
    USART1->CR1 = 0;
    USART1->BRR = (SystemCoreClock + WIFI_BAUD / 2) / WIFI_BAUD; /* APB2 runs at the core clock */
    pin_setup(GPIOB, 6, PIN_AF, PULL_UP, 0);
    pin_setup(GPIOB, 7, PIN_AF, PULL_UP, 0);
    USART1->CR3 = USART_CR3_DMAR;
    USART1->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE; /* after the pins: no false start bit */
}

void plat_wifi_send(const char *s)
{
    for (; *s; s++) {
        for (uint32_t n = 0; n < UART_SPIN && !(USART1->SR & USART_SR_TXE); n++) {
        }
        USART1->DR = (uint8_t)*s;
    }
}

int plat_wifi_read(void)
{
    if (!rx || rx_at == (rx_size - DMA2_Stream2->NDTR) % rx_size)
        return -1;
    uint8_t c = rx[rx_at];
    rx_at = (rx_at + 1) % rx_size;
    return c;
}

void plat_wifi_close(void)
{
    if (!rx)
        return;
    for (uint32_t n = 0; n < UART_SPIN && !(USART1->SR & USART_SR_TC); n++) {
    }
    USART1->CR1 = 0;
    USART1->CR3 = 0;
    DMA2_Stream2->CR = 0;
    for (uint32_t n = 0; n < UART_SPIN && (DMA2_Stream2->CR & DMA_SxCR_EN); n++) {
    }
    pin_setup(GPIOB, 6, PIN_IN, PULL_NONE, 0);
    pin_setup(GPIOB, 7, PIN_IN, PULL_NONE, 0);
    GPIOB->AFR[0] &= ~0xFF000000u;
    RCC->APB2ENR &= ~RCC_APB2ENR_USART1EN;
    if (!dma_was_on)
        RCC->AHB1ENR &= ~RCC_AHB1ENR_DMA2EN;
    rx = 0;
}

/* The only code that touches a debug pin: PA14 as open drain, released = high. Everything of its
 * settings is put back, and a probe can connect again. */
#define PA14       14u
#define PA14_TWO   (3u << (2 * PA14))

static struct {
    uint32_t moder, pupdr, otyper;
    bool held;
} saved;

void plat_wifi_enable(bool on)
{
    if (on && !saved.held) {
        saved.moder = GPIOA->MODER & PA14_TWO;
        saved.pupdr = GPIOA->PUPDR & PA14_TWO;
        saved.otyper = GPIOA->OTYPER & (1u << PA14);
        saved.held = true;
        GPIOA->BSRR = 1u << PA14;
        GPIOA->OTYPER |= 1u << PA14;
        GPIOA->PUPDR = (GPIOA->PUPDR & ~PA14_TWO) | (1u << (2 * PA14));
        GPIOA->MODER = (GPIOA->MODER & ~PA14_TWO) | (1u << (2 * PA14));
    } else if (!on && saved.held) {
        GPIOA->MODER = (GPIOA->MODER & ~PA14_TWO) | saved.moder;
        GPIOA->PUPDR = (GPIOA->PUPDR & ~PA14_TWO) | saved.pupdr;
        GPIOA->OTYPER = (GPIOA->OTYPER & ~(1u << PA14)) | saved.otyper;
        saved.held = false;
    }
}

void plat_wifi_reset(bool low)
{
    if (saved.held)
        GPIOA->BSRR = low ? 1u << (PA14 + 16) : 1u << PA14;
}
