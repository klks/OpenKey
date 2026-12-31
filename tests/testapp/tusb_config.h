/* SPDX-License-Identifier: MIT */
#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

#define CFG_TUSB_MCU             OPT_MCU_STM32F4
#define CFG_TUSB_OS              OPT_OS_NONE
#define CFG_TUD_ENABLED          1
#define CFG_TUD_ENDPOINT0_SIZE   64
#define CFG_TUD_CDC              1
#define CFG_TUD_CDC_RX_BUFSIZE   64
#define CFG_TUD_CDC_TX_BUFSIZE   256

#endif
