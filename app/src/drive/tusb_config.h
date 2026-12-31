/* SPDX-License-Identifier: MIT */
#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

#define CFG_TUSB_MCU             OPT_MCU_STM32F4
#define CFG_TUSB_OS              OPT_OS_NONE
#define CFG_TUD_ENABLED          1
#define CFG_TUD_ENDPOINT0_SIZE   64
#define CFG_TUD_CDC              1
#define CFG_TUD_CDC_RX_BUFSIZE   64
#define CFG_TUD_CDC_TX_BUFSIZE   512
#define CFG_TUD_CDC_TX_OVERWRITABLE_IF_NOT_CONNECTED 0 /* a slow terminal must not lose lines */
#define CFG_TUD_MSC              1
#define CFG_TUD_MSC_EP_BUFSIZE   4096 /* one drive sector */

#endif
