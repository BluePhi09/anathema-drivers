/*
 * rtw89_acpi.c: rtw89's questions to the machine's firmware (ACPI), answered as on a machine whose firmware has none of
 * these entries: "not there". The driver then takes its own defaults.
 * For the channels that is never looser than the machine wanted: an entry could take 6 GHz or 5.9 GHz away, and this
 * project's world table (rtw89_sta.c) has neither in the first place.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include "linux/core.h"
#include "linux/acpi.h"

int rtw89_acpi_evaluate_dsm(struct rtw89_dev *rtwdev, enum rtw89_acpi_dsm_func func, struct rtw89_acpi_dsm_result *res) { return -ENOENT; }
int rtw89_acpi_evaluate_rtag(struct rtw89_dev *rtwdev, struct rtw89_acpi_rtag_result *res) { return -ENOENT; }
int rtw89_acpi_evaluate_sar(struct rtw89_dev *rtwdev, struct rtw89_sar_cfg_acpi *cfg) { return -ENOENT; }
int rtw89_acpi_evaluate_dynamic_sar_indicator(struct rtw89_dev *rtwdev, struct rtw89_sar_cfg_acpi *cfg, bool *changed) { return -ENOENT; }
/* only asked about a table rtw89_acpi_evaluate_sar() has returned */
enum rtw89_acpi_sar_subband rtw89_acpi_sar_get_subband(struct rtw89_dev *rtwdev, u32 center_freq) { return RTW89_ACPI_SAR_2GHZ_SUBBAND; }
enum rtw89_band rtw89_acpi_sar_subband_to_band(struct rtw89_dev *rtwdev, enum rtw89_acpi_sar_subband subband) { return RTW89_BAND_2G; }
