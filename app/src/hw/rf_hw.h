/* SPDX-License-Identifier: MIT */
/* The two reader chips on SPI2 and the 125 kHz side: plat_rf_* and plat_lf_*. */
#ifndef OK_APP_RF_HW_H
#define OK_APP_RF_HW_H

void rf_hw_init(void); /* after board_init() and clock_init() */

#endif
