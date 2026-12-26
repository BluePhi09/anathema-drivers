/*
 * ar9300_freebsd_inc.h: the switches of Atheros's hardware layer, and the few types its files expect from the system around them.
 * FreeBSD's file of this name carries no licence. This one is made anew from what the layer's own files (ISC) ask for, with this
 * driver's choices.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef _ANX_AR9300_FREEBSD_INC_H_
#define _ANX_AR9300_FREEBSD_INC_H_

/* the two register maps that name the registers of the PCI chips */
#define AH_SUPPORT_OSPREY 1
#define AH_SUPPORT_POSEIDON 1

/* AR9485 and QCA9565 choose between two antennas with one receiver */
#define ATH_ANT_DIV_COMB 1

/*
 * ar9300_set_interrupts counts every "off" and never counts back (that half is compiled out in it), so with the count believed the
 * card would stay silent after the first "off".
 */
#define HAL_INTR_REFCOUNT_DISABLE 1

#define REMOVE_PKT_LOG 1

/*
 * Not defined, and so off (some files ask with #ifdef, so 0 would switch them on):
 *   ATH_BT_COEX, ATH_SUPPORT_MCI, ATH_SUPPORT_AIC: sharing the antenna with Bluetooth, left out of the first version; the files
 *     ar9300_mci.c and ar9300_aic.c are not built.
 *   AH_SUPPORT_WRITE_EEPROM: the card's own memory is only ever read.
 *   ATH_SUPPORT_PAPRD (needs training frames), ATH_SUPPORT_SPECTRAL, ATH_SUPPORT_RAW_ADC_CAPTURE, radar: files not built.
 *   ATH_WOW, ATH_WOW_OFFLOAD: waking the PC by a frame.
 *   ATH_SUPPORT_CAL_REUSE, ATH_SUPPORT_CRDC, ATH_SUPPORT_KEYPLUMB_WAR, ATH_LOW_POWER_ENABLE, ATH_PCIE_ERROR_MONITOR,
 *   ATH_TRAFFIC_FAST_RECOVER, ATH_GEN_RANDOMNESS, UMAC_SUPPORT_SMARTANTENNA, __PKT_SERIOUS_ERRORS__, AH_PRIVATE_DIAG,
 *   AH_NEED_TX_DATA_SWAP, AH_NEED_RX_DATA_SWAP (a PC and the card have the same byte order).
 */

typedef int os_atomic_t;
#define OS_ATOMIC_READ(p) __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define OS_ATOMIC_INC(p) ((void)__atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST))
#define OS_ATOMIC_DEC(p) ((void)__atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST))

/* how the receivers save power (802.11n SM power save); the numbers are only ever compared in ar9300_set_sm_power_mode */
typedef enum { HAL_SMPS_DEFAULT, HAL_SMPS_SW_CTRL_LOW_PWR, HAL_SMPS_SW_CTRL_HIGH_PWR, HAL_SMPS_HW_CTRL } HAL_SMPS_MODE;

/* how far the access point is, as ar9300_chk_rssi_update_tx_pwr sorts it; a new card's memory is zero and must mean NONE */
typedef enum { HAL_RSSI_TX_POWER_NONE, HAL_RSSI_TX_POWER_SHORT, HAL_RSSI_TX_POWER_MIDDLE, HAL_RSSI_TX_POWER_LONG } HAL_RSSI_TX_POWER;

/* a mark in a key's type for a mode this driver has not (it must share no bit with AH_KEYTYPE_MASK) */
#define HAL_KEY_PROXY_STA_MASK 0x10

/* what ar9300_get_vow_stats fills */
typedef struct { u_int32_t tx_frame_count, rx_frame_count, rx_clear_count, cycle_count, ext_cycle_count; } HAL_VOWSTATS;

/* what the layer runs on: ar9300_attach_hw_platform knows the real chip only */
#define HAL_TRUE_CHIP 1

/* a promise asked for in front of ar9300_attach's body that nothing here has to keep: every register access goes out as it is written */
#define HAL_NO_INTERSPERSED_READS do { } while (0)

/* the noise floor of the card's calibration as the spectral scan wants it; the spectral scan isn't built and nobody else asks */
#define NOISE_PWR_DBM_2_INT(p) (p)

/* the radar tables are not built, only their names stand in ar9300.h */
struct dfs_pulse;
struct dfs_bin5pulse;

#endif
