/*
 * ath10k_names.h: put before every file of this backend. The station code, the stand-ins for Linux's functions and the IOKit side are
 * rtw89's, compiled a second time from the same sources (../rtw89): with these names both fit into one kext. The list is what nm finds
 * defined in rtw89_lnx.o, rtw89_sta.o, rtw89_xnu.o and rtw89_watch.o; a name that is missing here is defined twice, and the linker says so.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ATH10K_NAMES_H
#define ATH10K_NAMES_H
#define RTW_LOG_NAME "ath10k"
#define ANX_RTW_PROTECTS false			/* protected management frames and WPA3: the firmware decides, and it isn't known before the first start (powerOn() in Ath10kBackend.cpp) */
#define RTW_CARD_SEALS_MGMT 1			/* the firmware seals and opens them */
#define rtw_sta_protect a10_rtw_sta_protect
#define rtw_sta_set_mgmt_key a10_rtw_sta_set_mgmt_key
/* fields ath10k uses and Realtek's drivers don't (../rtw89/rtw89_80211.h). The station code sees them too: the same layout everywhere */
#define RTW_MORE_FIELDS
#define RTW_MORE_CHANNEL int max_antenna_gain;
#define RTW_MORE_REQUEST int dfs_region;
#define RTW_MORE_WIPHY u32 hw_version, max_ap_assoc_sta, max_sched_scan_plans, max_sched_scan_plan_interval, max_sched_scan_plan_iterations, probe_resp_offload, \
	software_iftypes; int n_cipher_suites, max_data_retry_count; const u32 *cipher_suites; const struct ieee80211_regdomain *regd;
#define RTW_MORE_CONF int dynamic_ps_timeout; u16 listen_interval;
#define RTW_MORE_HW u16 max_listen_interval, offchannel_tx_hw_queue, weight_multiplier; u64 netdev_features;
#define RTW_MORE_BSS_CONF u16 assoc_capability; bool enable_beacon, ftm_responder, hidden_ssid, use_cts_prot, use_short_preamble; int mcast_rate[NUM_NL80211_BANDS], txpower;
#define RTW_MORE_VIF u8 cab_queue, hw_queue[4]; u32 offload_flags;
#define RTW_MORE_VIF_CFG u8 ssid[32]; size_t ssid_len;
#define RTW_MORE_LINK_STA int smps_mode; struct { int type; s16 power; } txpwr;
#define RTW_MORE_STA u8 max_sp, uapsd_queues; bool tdls_initiator;
#define RTW_MORE_SURVEY u64 time, time_busy, time_rx, time_tx;
#define RTW_MORE_STATION_INFO u64 rx_duration; struct rate_info rxrate; u32 tx_retries, tx_failed;
#define RTW_MORE_TID_CFG int noack, rtscts, txrate_type; u8 retry_long, retry_short; struct cfg80211_bitrate_mask txrate_mask;
#define RTW_MORE_IFACE_COMB bool beacon_int_infra_match, radar_detect_widths, radar_detect_regions; u32 beacon_int_min_gcd;
#define RTW_MORE_TX_STATUS u32 flags;
#define rtw89_fw_images a10_rtw89_fw_images
#define rtw_address_speaks a10_rtw_address_speaks
#define rtw_address_told a10_rtw_address_told
#define rtw_command_number a10_rtw_command_number
#define rtw_devm a10_rtw_devm
#define rtw_devm_free_all a10_rtw_devm_free_all
#define rtw_firmware_silent a10_rtw_firmware_silent
#define rtw_firmware_scans a10_rtw_firmware_scans
#define rtw_first_sta a10_rtw_first_sta
#define rtw_kzalloc a10_rtw_kzalloc
#define rtw_lnx_interrupt a10_rtw_lnx_interrupt
#define rtw_lnx_receive_all a10_rtw_lnx_receive_all
#define rtw_lnx_reserve a10_rtw_lnx_reserve
#define rtw_lnx_start a10_rtw_lnx_start
#define rtw_lnx_stop a10_rtw_lnx_stop
#define rtw_lnx_worker a10_rtw_lnx_worker
#define rtw_mute a10_rtw_mute
#define rtw_napi_add a10_rtw_napi_add
#define rtw_napi_forget a10_rtw_napi_forget
#define rtw_os_alloc a10_rtw_os_alloc
#define rtw_os_bar a10_rtw_os_bar
#define rtw_os_bar_len a10_rtw_os_bar_len
#define rtw_os_bus_master a10_rtw_os_bus_master
#define rtw_os_cfg_read a10_rtw_os_cfg_read
#define rtw_os_cfg_write a10_rtw_os_cfg_write
#define rtw_os_delay_us a10_rtw_os_delay_us
#define rtw_os_dma_alloc a10_rtw_os_dma_alloc
#define rtw_os_dma_free a10_rtw_os_dma_free
#define rtw_os_firmware a10_rtw_os_firmware
#define rtw_os_free a10_rtw_os_free
#define rtw_os_kick a10_rtw_os_kick
#define rtw_os_lock a10_rtw_os_lock
#define rtw_os_log a10_rtw_os_log
#define rtw_os_now_ns a10_rtw_os_now_ns
#define rtw_os_random a10_rtw_os_random
#define rtw_os_machine a10_rtw_os_machine
#define rtw_os_self a10_rtw_os_self
#define rtw_os_sleep_us a10_rtw_os_sleep_us
#define rtw_os_unlock a10_rtw_os_unlock
#define rtw_os_wait a10_rtw_os_wait
#define rtw_os_wake a10_rtw_os_wake
#define rtw_skb_free_all a10_rtw_skb_free_all
#define rtw_skb_outstanding a10_rtw_skb_outstanding
#define rtw_sta_assoc_body a10_rtw_sta_assoc_body
#define rtw_sta_associated a10_rtw_sta_associated
#define rtw_sta_authenticated a10_rtw_sta_authenticated
#define rtw_sta_authorize a10_rtw_sta_authorize
#define rtw_sta_channel_rule a10_rtw_sta_channel_rule
#define rtw_sta_drop a10_rtw_sta_drop
#define rtw_sta_get a10_rtw_sta_get
#define rtw_sta_info a10_rtw_sta_info
#define rtw_sta_join a10_rtw_sta_join
#define rtw_sta_leave a10_rtw_sta_leave
#define rtw_sta_numbers_lost a10_rtw_sta_numbers_lost
#define rtw_sta_poll a10_rtw_sta_poll
#define rtw_sta_start_anew a10_rtw_sta_start_anew
#define rtw_want_start a10_rtw_want_start
#define rtw_sta_numbers_lost a10_rtw_sta_numbers_lost
#define rtw_sta_probe a10_rtw_sta_probe
#define rtw_sta_radio_off a10_rtw_sta_radio_off
#define rtw_sta_remove a10_rtw_sta_remove
#define rtw_sta_scan a10_rtw_sta_scan
#define rtw_sta_scan_abort a10_rtw_sta_scan_abort
#define rtw_sta_set_key a10_rtw_sta_set_key
#define rtw_sta_start a10_rtw_sta_start
#define rtw_sta_stop a10_rtw_sta_stop
#define rtw_sta_tx a10_rtw_sta_tx
#define rtw_sta_tx_mgmt a10_rtw_sta_tx_mgmt
#define rtw_sta_wait_begin a10_rtw_sta_wait_begin
#define rtw_sta_waiting a10_rtw_sta_waiting
#define rtw_take_back a10_rtw_take_back
#define rtw_tx_idle a10_rtw_tx_idle
#define rtw_watch_start a10_rtw_watch_start
#define rtw_wiphy a10_rtw_wiphy
#define rtw_wiphy_held a10_rtw_wiphy_held
#define rtw_work_cancel a10_rtw_work_cancel
#define rtw_work_flush a10_rtw_work_flush
#define rtw_works_forget a10_rtw_works_forget
#define rtw_work_init a10_rtw_work_init
#define rtw_work_queue a10_rtw_work_queue
#define rtw_xnu_attach a10_rtw_xnu_attach
#define rtw_xnu_counts a10_rtw_xnu_counts
#define rtw_xnu_detach a10_rtw_xnu_detach
#define rtw_xnu_kick a10_rtw_xnu_kick
#define rtw_xnu_reserve a10_rtw_xnu_reserve
#define rtw_xnu_run a10_rtw_xnu_run
#ifdef __cplusplus
#define Rtw89Backend Ath10kBackend
#define AnxRtw89Target AnxAth10kTarget
#define anxwifi_rtw89_create ath10k_only_rtw89_create	/* not used */
#else	/* (IOKit has methods of these names) */
#define rtw_pci_driver_rtw89_8852ce_driver ath10k_pci_driver_any
#define rtw_pci_driver_rtw89_8852ae_driver ath10k_pci_driver_any
#define alloc_workqueue a10_alloc_workqueue
#define bitmap_fill a10_bitmap_fill
#define bitmap_or a10_bitmap_or
#define bitmap_weight a10_bitmap_weight
#define cfg80211_bss_iter a10_cfg80211_bss_iter
#define cfg80211_calculate_bitrate a10_cfg80211_calculate_bitrate
#define cfg80211_chandef_create a10_cfg80211_chandef_create
#define cfg80211_find_elem a10_cfg80211_find_elem
#define cfg80211_get_ies_channel_number a10_cfg80211_get_ies_channel_number
#define complete a10_complete
#define complete_all a10_complete_all
#define dev_alloc_skb a10_dev_alloc_skb
#define devm_free_irq a10_devm_free_irq
#define devm_kfree a10_devm_kfree
#define devm_request_threaded_irq a10_devm_request_threaded_irq
#define dma_alloc_coherent a10_dma_alloc_coherent
#define dma_free_coherent a10_dma_free_coherent
#define dma_map_single a10_dma_map_single
#define find_next_bit a10_find_next_bit
#define find_next_zero_bit a10_find_next_zero_bit
#define flush_workqueue a10_flush_workqueue
#define get_random_mask_addr a10_get_random_mask_addr
#define ieee80211_alloc_hw a10_ieee80211_alloc_hw
#define ieee80211_beacon_loss a10_ieee80211_beacon_loss
#define ieee80211_channel_to_frequency a10_ieee80211_channel_to_frequency
#define ieee80211_connection_loss a10_ieee80211_connection_loss
#define ieee80211_find_sta a10_ieee80211_find_sta
#define ieee80211_free_hw a10_ieee80211_free_hw
#define ieee80211_free_txskb a10_ieee80211_free_txskb
#define ieee80211_frequency_to_channel a10_ieee80211_frequency_to_channel
#define ieee80211_hdrlen a10_ieee80211_hdrlen
#define ieee80211_iterate_active_interfaces_atomic a10_ieee80211_iterate_active_interfaces_atomic
#define ieee80211_iterate_stations_atomic a10_ieee80211_iterate_stations_atomic
#define ieee80211_iter_keys_rcu a10_ieee80211_iter_keys_rcu
#define ieee80211_next_txq a10_ieee80211_next_txq
#define ieee80211_nullfunc_get a10_ieee80211_nullfunc_get
#define ieee80211_probereq_get a10_ieee80211_probereq_get
#define ieee80211_pspoll_get a10_ieee80211_pspoll_get
#define ieee80211_register_hw a10_ieee80211_register_hw
#define ieee80211_restart_hw a10_ieee80211_restart_hw
#define ieee80211_return_txq a10_ieee80211_return_txq
#define ieee80211_rx_napi a10_ieee80211_rx_napi
#define ieee80211_scan_completed a10_ieee80211_scan_completed
#define ieee80211_schedule_txq a10_ieee80211_schedule_txq
#define ieee80211_start_tx_ba_session a10_ieee80211_start_tx_ba_session
#define ieee80211_stop_queues a10_ieee80211_stop_queues
#define ieee80211_stop_tx_ba_cb_irqsafe a10_ieee80211_stop_tx_ba_cb_irqsafe
#define ieee80211_stop_tx_ba_session a10_ieee80211_stop_tx_ba_session
#define ieee80211_tx_dequeue_ni a10_ieee80211_tx_dequeue_ni
#define ieee80211_txq_get_depth a10_ieee80211_txq_get_depth
#define ieee80211_txq_schedule_start a10_ieee80211_txq_schedule_start
#define ieee80211_tx_status_ni a10_ieee80211_tx_status_ni
#define ieee80211_unregister_hw a10_ieee80211_unregister_hw
#define ieee80211_wake_queues a10_ieee80211_wake_queues
#define kfree a10_kfree
#define kfree_skb a10_kfree_skb
#define kmemdup a10_kmemdup
#define memchr_inv a10_memchr_inv
#define napi_complete_done a10_napi_complete_done
#define napi_disable a10_napi_disable
#define napi_enable a10_napi_enable
#define napi_schedule a10_napi_schedule
#define napi_synchronize a10_napi_synchronize
#define pcie_capability_clear_word a10_pcie_capability_clear_word
#define pcie_capability_read_word a10_pcie_capability_read_word
#define pcie_capability_set_word a10_pcie_capability_set_word
#define pci_find_ext_capability a10_pci_find_ext_capability
#define release_firmware a10_release_firmware
#define request_firmware a10_request_firmware
#define scnprintf a10_scnprintf
#define skb_copy a10_skb_copy
#define skb_push a10_skb_push
#define skb_put a10_skb_put
#define sort a10_sort
#define wait_for_completion_timeout a10_wait_for_completion_timeout
#define wiphy_delayed_work_flush a10_wiphy_delayed_work_flush
#define wiphy_lock a10_wiphy_lock
#define wiphy_rfkill_set_hw_state a10_wiphy_rfkill_set_hw_state
#define wiphy_unlock a10_wiphy_unlock
/* (these four are rtw88's own additions too) */
#define ieee80211_stop_queue a10_ieee80211_stop_queue
#define ieee80211_wake_queue a10_ieee80211_wake_queue
#define mutex_lock a10_mutex_lock
#define mutex_unlock a10_mutex_unlock
#endif
#endif
